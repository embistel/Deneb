#include "spacemouse.h"

#include <algorithm>

namespace deneb {

namespace {
constexpr USHORT kUsagePageGeneric = 0x01;
constexpr USHORT kUsageMultiAxis = 0x08;  // HID multi-axis controller: the 3D mice

float Axis(const uint8_t* p)
{
    const int16_t v = int16_t(uint16_t(p[0]) | uint16_t(p[1]) << 8);
    return std::clamp(v / SpaceMouse::kFullScale, -1.0f, 1.0f);
}
}  // namespace

bool SpaceMouse::Register(HWND hwnd)
{
    RAWINPUTDEVICE rid{};
    rid.usUsagePage = kUsagePageGeneric;
    rid.usUsage = kUsageMultiAxis;
    rid.dwFlags = 0;  // only while the window is in front: another program's view is never moved
    rid.hwndTarget = hwnd;
    return RegisterRawInputDevices(&rid, 1, sizeof(rid)) != FALSE;
}

bool SpaceMouse::Known(HANDLE device)
{
    if (!device) return false;
    if (const auto it = known_.find(device); it != known_.end()) return it->second;
    RID_DEVICE_INFO info{};
    info.cbSize = sizeof(info);
    UINT size = sizeof(info);
    bool ok = GetRawInputDeviceInfoW(device, RIDI_DEVICEINFO, &info, &size) != UINT(-1) && info.dwType == RIM_TYPEHID &&
              (info.hid.dwVendorId == 0x256F || info.hid.dwVendorId == 0x046D) && info.hid.usUsagePage == kUsagePageGeneric &&
              info.hid.usUsage == kUsageMultiAxis;
    known_[device] = ok;
    return ok;
}

bool SpaceMouse::ParseReport(const uint8_t* data, size_t size, SpaceState& out)
{
    if (size < 2) return false;
    switch (data[0]) {
    case 1:  // translation; 13 bytes: the rotation after it (SpaceMouse Wireless, Pro Wireless, Enterprise ...)
        if (size < 7) return false;
        for (int i = 0; i < 3; ++i) out.t[i] = Axis(data + 1 + 2 * i);
        out.hasT = true;
        if (size >= 13) {
            for (int i = 0; i < 3; ++i) out.r[i] = Axis(data + 7 + 2 * i);
            out.hasR = true;
        }
        return true;
    case 2:  // rotation (the older devices send it on its own)
        if (size < 7) return false;
        for (int i = 0; i < 3; ++i) out.r[i] = Axis(data + 1 + 2 * i);
        out.hasR = true;
        return true;
    case 3: {  // buttons: a bit each, the first in the lowest bit
        uint32_t b = 0;
        for (size_t i = 1; i < size && i <= 4; ++i) b |= uint32_t(data[i]) << (8 * (i - 1));
        out.buttons = b;
        out.hasButtons = true;
        return true;
    }
    default:
        return false;
    }
}

bool SpaceMouse::Parse(HRAWINPUT input, SpaceState& out)
{
    UINT size = 0;
    if (GetRawInputData(input, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) != 0 || size < sizeof(RAWINPUTHEADER)) return false;
    buffer_.resize(size);
    if (GetRawInputData(input, RID_INPUT, buffer_.data(), &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) return false;
    const auto* raw = reinterpret_cast<const RAWINPUT*>(buffer_.data());
    if (raw->header.dwType != RIM_TYPEHID || !Known(raw->header.hDevice)) return false;
    const RAWHID& hid = raw->data.hid;
    const size_t each = hid.dwSizeHid, have = size - (reinterpret_cast<const uint8_t*>(hid.bRawData) - buffer_.data());
    if (!each) return false;
    bool any = false;
    for (DWORD i = 0; i < hid.dwCount && (i + 1) * each <= have; ++i) any |= ParseReport(hid.bRawData + i * each, each, out);
    return any;
}

} // namespace deneb
