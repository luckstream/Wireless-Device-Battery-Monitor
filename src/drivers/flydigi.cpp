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

void PollFlydigi(PollContext& ctx) {
    for (const Model& m : kModels) PollModel(ctx, m);
}
#include "flydigi.h"
#include <hidapi.h>
#include <string>
#include <algorithm>

// 伪装成 Xbox 360 的 VID/PID
#define XBOX_VID 0x045E 
#define XBOX_PID 0x028E 
// 假设的电量查询 Report ID (需根据实际抓包调整)
#define FLYDIGI_BATTERY_REPORT_ID 0x03 

void PollFlydigi(std::vector<DeviceStatus>& out) {
    // 1. 枚举 Xbox 360 伪装设备
    hid_device_info* devs = hid_enumerate(XBOX_VID, XBOX_PID);
    hid_device_info* cur = devs;

    while (cur) {
        hid_device* handle = hid_open_path(cur->path);
        if (handle) {
            // 2. 读取产品字符串进行精准过滤
            wchar_t product_str[255];
            if (hid_get_product_string(handle, product_str, 255) > 0) {
                std::wstring w_product(product_str);
                // 检查是否包含 "Flydigi" 或 "飞智"
                if (w_product.find(L"Flydigi") != std::wstring::npos || 
                    w_product.find(L"飞智") != std::wstring::npos) {
                    
                    DeviceStatus status;
                    status.name = "Flydigi Dune Fox";
                    status.percent = -1;
                    status.charging = false;

                    // 3. 执行方案 A：发送 Feature Report 查询电量
                    unsigned char buf[64];
                    memset(buf, 0, sizeof(buf));
                    buf[0] = FLYDIGI_BATTERY_REPORT_ID; 

                    if (hid_send_feature_report(handle, buf, sizeof(buf)) > 0) {
                        memset(buf, 0, sizeof(buf));
                        buf[0] = FLYDIGI_BATTERY_REPORT_ID;
                        if (hid_get_feature_report(handle, buf, sizeof(buf)) > 1) {
                            // 4. 解析电量 (假设在第2字节，最高位表示充电)
                            uint8_t battery_data = buf[1];
                            status.charging = (battery_data & 0x80) != 0;
                            status.percent = std::min(100, (int)(battery_data & 0x7F));
                        }
                    }

                    // 5. 如果方案 A 失败，可在此处加入方案 B (XInput API) 作为降级
                    if (status.percent >= 0) {
                        out.push_back(status);
                    }
                }
            }
            hid_close(handle);
        }
        cur = cur->next;
    }
    hid_free_enumeration(devs);
}
