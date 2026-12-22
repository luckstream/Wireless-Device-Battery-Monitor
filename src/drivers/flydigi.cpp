// Flydigi Vader 5 Pro (37D7:2401) and Apex 5 (37D7:2501), vendor collection FFA0:0001.
// Protocol reference: SDL/src/joystick/hidapi/SDL_hidapi_flydigi.c and
// https://github.com/HeyOkay/HaloBattery/issues/191 (Windows hardware traces).
// Apex 5 model ID 135 is not in SDL's table; it was seen on a real Apex 5 on the 2.4 GHz receiver.
// Only architecture/info queries are sent; no controller takeover or configuration writes.
#include "drivers.h"

namespace {
constexpr USHORT kVid = 0x37D7;

struct Model {
    USHORT pid;
    BYTE reportId;                      // output report ID for commands (0 = unnumbered)
    BYTE ids[6];                        // model IDs accepted from the info reply (data[5]); 0 = unused
    const wchar_t* name;
    int step = 20, maxLevel = 5;        // percent per level step, highest step
};

// Vader 5 Pro uses unnumbered output reports; Apex 5 uses report 03 (SDL FLYDIGI_V2_CMD_REPORT_ID).
const Model kModels[] = {
    { 0x2401, 0x00, { 130 }, L"Flydigi Vader 5 Pro" },
    { 0x2501, 0x03, { 128, 129, 133, 134, 135 }, L"Flydigi Apex 5" },
    // Apex 6 / Apex 6 Pro (2502; model ids 149, 150, 152 Phantom Blade Zero): unnumbered output reports, level
    // 0..10 in tens of percent (SDL's USB_PRODUCT_FLYDIGI_V2_APEX6).
    { 0x2502, 0x00, { 149, 150, 152 }, L"Flydigi Apex 6", 10, 10 },
};

bool Reply(HidDev& d, BYTE command, std::vector<BYTE>& reply) {
    const ULONGLONG end = GetTickCount64() + 800;
    while (GetTickCount64() < end) {
        const int remaining = (int)(end - GetTickCount64());
        if (remaining <= 0 || d.Read(reply, remaining) < 0) return false;
        // HidDev strips a zero report ID. Some firmware retains a numbered input ID.
        if (reply.size() >= 4 && reply[0] == 0x04 && reply[1] == 0x5A && reply[2] == 0xA5)
            reply.erase(reply.begin());
        if (reply.size() >= 5 && reply[0] == 0x5A && reply[1] == 0xA5 && reply[2] == command)
            return true;
    }
    return false;
}

bool KnownId(const Model& m, BYTE id) {
    for (BYTE k : m.ids)
        if (k != 0 && k == id) return true;
    return false;
}

void PollModel(PollContext& ctx, const Model& m) {
    if (ctx.IsClaimed(kVid, m.pid)) return;
    for (const HidColl* c : ctx.Find(kVid, m.pid, [](const HidColl& c) {
             return c.page() == 0xFFA0 && c.usage() == 1 && c.inLen() >= 12 && c.outLen() >= 6;
         })) {
        HidDev d;
        if (!d.Open(*c)) continue;
        d.Flush();
        std::vector<BYTE> r;
        if (!d.Write({ m.reportId, 0x5A, 0xA5, 0x07, 0, 0 })) continue;
        bool modern = Reply(d, 0x07, r) && r[3] == 1 && r[4] == 0;
        if (!d.Write({ m.reportId, 0x5A, 0xA5, 0x01, 2, 0 }) || !Reply(d, 0x01, r)) continue;
        if (r.size() < 12 || !KnownId(m, r[5])) continue;  // confirmed model identity
        const int level = r[11] & 0x0F;
        const int state = r[11] >> 4;
        if (state > 2 || level > m.maxLevel) continue;
        const int connection = r[6];
        if (modern ? (connection > 1) : (connection != 1 && connection != 2)) continue;
        DeviceStatus s;
        s.key = ctx.StableKey(L"flydigi:" + Hex4(m.pid));
        s.name = m.pid == 0x2502 && r[5] != 149 ? L"Flydigi Apex 6 Pro" : m.name;
        s.kind = DeviceKind::Gamepad;
        s.via = connection == (modern ? 1 : 2) ? L"2.4 GHz receiver" : L"USB cable";
        s.percent = state == 2 ? 100 : level * m.step;
        s.full = state == 2;
        s.charging = state == 1;
        ctx.Add(s, kVid, m.pid);
    }
}
}  // namespace

void PollDuneFox(PollContext& ctx);  // appended Dune Fox section, defined below

void PollFlydigi(PollContext& ctx) {
    for (const Model& m : kModels) PollModel(ctx, m);
    PollDuneFox(ctx);
}

// ============================================================================
// Flydigi Dune Fox (沙漠狐) — appended section, kept separate from the
// Vader/Apex driver above so the existing 37D7 polling is unchanged.
//
// The Dune Fox enumerates on the PC as a spoofed Xbox 360 controller:
//   USB\VID_045E&PID_028E  (instance path e.g. FLYDIGI_XINPUT_86).
// Because 045E:028E is ALSO a genuine Xbox 360 id, we must NOT claim every
// device at that id. We only proceed when the product string or the device
// instance path actually mentions "flydigi", so real Xbox pads are left alone.
//
// Battery transport: the Xbox 360 wireless receiver exposes a vendor-defined
// collection (usage page 0xFF00, usage 0x000F) carrying a battery feature
// report (report id 0x0F). This is the read-only battery channel used by the
// Xbox 360 HID stack; it is NOT the Flydigi FFA0:0001 command protocol used
// by Vader/Apex above.
//
// IMPORTANT / VERIFY ON REAL HARDWARE: the exact request bytes and the reply
// layout below follow the community-reverse-engineered Xbox 360 battery
// convention (request {0F,00,00}; reply byte[1] = controller-0 level 0..100,
// 0xFF = no battery). This has NOT been confirmed against a captured Dune Fox
// trace. If the tray shows no level, capture the receiver with Wireshark +
// USBPcap while the vendor app reads battery, and adjust kBatteryReportId /
// the reply offset & mask here. Nothing in this section writes to the device.
// ============================================================================
namespace {
constexpr USHORT kDuneVid = 0x045E;
constexpr USHORT kDunePid = 0x028E;
constexpr BYTE   kBatteryReportId = 0x0F;

// Case-insensitive substring helpers (ASCII only; no extra includes needed).
bool ContainsFlydigiW(const wchar_t* s) {
    if (!s) return false;
    const char* needle = "flydigi";
    size_t len = 0;
    const wchar_t* p = s;
    while (*p) { ++len; ++p; }
    for (size_t i = 0; i + 7 <= len; ++i) {
        bool ok = true;
        for (size_t j = 0; j < 7; ++j) {
            wchar_t ch = s[i + j];
            char lc = (char)((ch >= 'A' && ch <= 'Z') ? (ch + 32) : ch);
            if (lc != needle[j]) { ok = false; break; }
        }
        if (ok) return true;
    }
    return false;
}

bool ContainsFlydigiA(const char* s) {
    if (!s) return false;
    const char* needle = "flydigi";
    size_t len = 0;
    const char* p = s;
    while (*p) { ++len; ++p; }
    for (size_t i = 0; i + 7 <= len; ++i) {
        bool ok = true;
        for (size_t j = 0; j < 7; ++j) {
            char ch = s[i + j];
            char lc = (char)((ch >= 'A' && ch <= 'Z') ? (ch + 32) : ch);
            if (lc != needle[j]) { ok = false; break; }
        }
        if (ok) return true;
    }
    return false;
}

// True only if a Flydigi-branded device sits at 045E:028E (product string or
// instance path mentions flydigi). Guards against claiming real Xbox 360 pads.
bool IsFlydigiAt045E() {
    hid_device_info* devs = hid_enumerate(kDuneVid, kDunePid);
    bool found = false;
    for (hid_device_info* cur = devs; cur; cur = cur->next) {
        if (ContainsFlydigiW(cur->product_string) || ContainsFlydigiA(cur->path)) {
            found = true;
            break;
        }
    }
    hid_free_enumeration(devs);
    return found;
}

void PollDuneFox(PollContext& ctx) {
    if (ctx.IsClaimed(kDuneVid, kDunePid)) return;
    if (!IsFlydigiAt045E()) return;  // not a Flydigi pad -> leave it to other drivers

    // Xbox 360 battery lives on the vendor collection 0xFF00:000F.
    for (const HidColl* c : ctx.Find(kDuneVid, kDunePid, [](const HidColl& c) {
             return c.page() == 0xFF00 && c.usage() == 0x000F;
         })) {
        HidDev d;
        if (!d.Open(*c)) continue;
        d.Flush();

        // Read-only battery feature-report query. Request: report id + 2 zero bytes.
        if (!d.Write({ kBatteryReportId, 0x00, 0x00 })) continue;

        std::vector<BYTE> r;
        const ULONGLONG end = GetTickCount64() + 800;
        bool got = false;
        while (GetTickCount64() < end) {
            const int remaining = (int)(end - GetTickCount64());
            if (remaining <= 0 || d.Read(r, remaining) < 0) break;
            // Accept either a numbered (0x0F) or stripped reply.
            if (!r.empty() && (r[0] == kBatteryReportId || r.size() >= 2)) { got = true; break; }
        }
        if (!got || r.size() < 2) continue;

        // Controller-0 level. Skip the report-id byte if present.
        size_t off = (r[0] == kBatteryReportId) ? 1 : 0;
        if (r.size() <= off) continue;
        int level = r[off];
        if (level == 0xFF) continue;          // no battery / empty slot
        if (level < 0 || level > 100) continue;  // reject implausible values

        DeviceStatus s;
        s.key = ctx.StableKey(L"flydigi:" + Hex4(kDunePid));
        s.name = L"Flydigi Dune Fox";
        s.kind = DeviceKind::Gamepad;
        s.via = L"2.4 GHz receiver";
        s.percent = level;
        s.full = (level >= 100);
        s.charging = false;  // Xbox 360 battery report carries no charge flag
        ctx.Add(s, kDuneVid, kDunePid);
    }
}
}  // namespace
