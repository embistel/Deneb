#include "controller.h"

#include <hidsdi.h>

#include <algorithm>
#include <climits>

namespace deneb {

namespace {
constexpr USHORT kPageGeneric = 0x01, kPageButton = 0x09;
constexpr USHORT kUsageJoystick = 0x04, kUsageGamepad = 0x05, kUsageMultiAxis = 0x08;  // multi-axis: the 3D mice
constexpr USHORT kUsageX = 0x30, kUsageWheel = 0x38;  // X Y Z Rx Ry Rz Slider Dial Wheel: InputAxis' order

float Fixed(const uint8_t* p)
{
    const int16_t v = int16_t(uint16_t(p[0]) | uint16_t(p[1]) << 8);
    return std::clamp(v / Controllers::kFullScale, -1.0f, 1.0f);
}
}  // namespace

bool Controllers::Register(HWND hwnd, bool spaceMouse, bool joystick)
{
    const USHORT usages[3] = {kUsageMultiAxis, kUsageJoystick, kUsageGamepad};
    const bool on[3] = {spaceMouse, joystick, joystick};
    bool ok = true;
    for (int i = 0; i < 3; ++i) {
        RAWINPUTDEVICE rid{};
        rid.usUsagePage = kPageGeneric;
        rid.usUsage = usages[i];
        // Only while the window is in front (no RIDEV_INPUTSINK): another program's view is never moved.
        rid.dwFlags = on[i] ? RIDEV_DEVNOTIFY : RIDEV_REMOVE;
        rid.hwndTarget = on[i] ? hwnd : nullptr;
        if (!RegisterRawInputDevices(&rid, 1, sizeof(rid)) && on[i]) ok = false;  // (removing one never there fails)
    }
    devices_.clear();
    return ok;
}

Controllers::Device& Controllers::Find(HANDLE device)
{
    if (const auto it = devices_.find(device); it != devices_.end()) return it->second;
    Device& d = devices_[device];
    RID_DEVICE_INFO info{};
    info.cbSize = sizeof(info);
    UINT size = sizeof(info);
    if (!device || GetRawInputDeviceInfoW(device, RIDI_DEVICEINFO, &info, &size) == UINT(-1) || info.dwType != RIM_TYPEHID ||
        info.hid.usUsagePage != kPageGeneric)
        return d;
    const USHORT usage = info.hid.usUsage;
    if (usage == kUsageMultiAxis) d.kind = kInput3dMouse;
    else if (usage == kUsageJoystick || usage == kUsageGamepad) d.kind = kInputJoystick;
    else return d;
    UINT ppSize = 0;
    GetRawInputDeviceInfoW(device, RIDI_PREPARSEDDATA, nullptr, &ppSize);
    if (ppSize) {
        d.preparsed.resize(ppSize);
        if (GetRawInputDeviceInfoW(device, RIDI_PREPARSEDDATA, d.preparsed.data(), &ppSize) == UINT(-1)) d.preparsed.clear();
    }
    if (!d.preparsed.empty()) {
        const auto pp = PHIDP_PREPARSED_DATA(d.preparsed.data());
        HIDP_CAPS caps{};
        if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS && caps.NumberInputValueCaps) {
            std::vector<HIDP_VALUE_CAPS> vc(caps.NumberInputValueCaps);
            USHORT n = caps.NumberInputValueCaps;
            if (HidP_GetValueCaps(HidP_Input, vc.data(), &n, pp) == HIDP_STATUS_SUCCESS) {
                for (USHORT i = 0; i < n; ++i) {
                    const HIDP_VALUE_CAPS& c = vc[i];
                    if (c.UsagePage != kPageGeneric) continue;
                    const USHORT lo = c.IsRange ? c.Range.UsageMin : c.NotRange.Usage, hi = c.IsRange ? c.Range.UsageMax : lo;
                    for (uint32_t u = lo; u <= hi; ++u) {
                        if (u < kUsageX || u > kUsageWheel) continue;  // the hat switch, buttons' values ...: not axes
                        if (std::any_of(d.axes.begin(), d.axes.end(), [&](const Axis& a) { return a.usage == u; })) continue;
                        LONG mn = c.LogicalMin, mx = c.LogicalMax;
                        if (mx <= mn) {  // a maximum read as negative (65535 written in two bytes): an unsigned field
                            mn = 0;
                            mx = c.BitSize >= 31 ? LONG_MAX : LONG((1u << c.BitSize) - 1);
                        }
                        d.axes.push_back({USHORT(u), c.LinkCollection, mn, mx, c.BitSize});
                    }
                }
            }
        }
    }
    if (!d.preparsed.empty()) d.buttons = HidP_MaxUsageListLength(HidP_Input, kPageButton, PHIDP_PREPARSED_DATA(d.preparsed.data()));
    d.caps = d.kind == kInput3dMouse && (info.hid.dwVendorId == 0x256F || info.hid.dwVendorId == 0x046D);
    d.fixed = d.axes.empty() && d.caps;
    d.ok = !d.axes.empty() || d.fixed;
    return d;
}

std::vector<HANDLE> Controllers::Connected()
{
    std::vector<HANDLE> out;
    UINT n = 0;
    if (GetRawInputDeviceList(nullptr, &n, sizeof(RAWINPUTDEVICELIST)) != 0 || !n) return out;
    std::vector<RAWINPUTDEVICELIST> list(n);
    n = GetRawInputDeviceList(list.data(), &n, sizeof(RAWINPUTDEVICELIST));
    if (n == UINT(-1)) return out;
    for (UINT i = 0; i < n; ++i)
        if (list[i].dwType == RIM_TYPEHID && Find(list[i].hDevice).ok) out.push_back(list[i].hDevice);
    return out;
}

bool Controllers::Describe(HANDLE device, ControllerInfo& out)
{
    const Device& d = Find(device);
    if (!d.ok) return false;
    out.kind = d.kind;
    out.axes = d.fixed ? 0x3Fu : 0u;
    for (const Axis& a : d.axes) out.axes |= 1u << (a.usage - kUsageX);
    out.name.clear();
    UINT len = 0;
    GetRawInputDeviceInfoW(device, RIDI_DEVICENAME, nullptr, &len);
    if (len) {
        std::wstring path(len, L'\0');
        if (GetRawInputDeviceInfoW(device, RIDI_DEVICENAME, path.data(), &len) != UINT(-1)) {
            // No access asked for: enough for its strings, and never refused for a device another program holds.
            const HANDLE f = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (f != INVALID_HANDLE_VALUE) {
                wchar_t name[128] = {};
                if (HidD_GetProductString(f, name, sizeof(name) - sizeof(wchar_t))) out.name = name;
                CloseHandle(f);
            }
        }
    }
    while (!out.name.empty() && out.name.back() == L' ') out.name.pop_back();
    return true;
}

bool Controllers::ParseFixed(const uint8_t* data, size_t size, ControllerReport& out)
{
    if (size >= 2 && data[0] == 3) {  // the buttons
        out.buttons = 0;
        for (size_t i = 1; i < std::min<size_t>(size, 5); ++i) out.buttons |= uint32_t(data[i]) << (8 * (i - 1));
        out.hasButtons = true;
        return true;
    }
    if (size < 7) return false;
    int first;
    if (data[0] == 1) first = 0;       // the translation; 13 bytes: the rotation after it
    else if (data[0] == 2) first = 3;  // the rotation (the older devices send it on its own)
    else return false;
    const int count = data[0] == 1 && size >= 13 ? 6 : 3;
    for (int i = 0; i < count; ++i) {
        out.axis[first + i] = Fixed(data + 1 + 2 * i);
        out.has |= 1u << (first + i);
    }
    return true;
}

bool Controllers::Parse(HRAWINPUT input, ControllerReport& out)
{
    UINT size = 0;
    if (GetRawInputData(input, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) != 0 || size < sizeof(RAWINPUTHEADER)) return false;
    buffer_.resize(size);
    if (GetRawInputData(input, RID_INPUT, buffer_.data(), &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) return false;
    const auto* raw = reinterpret_cast<const RAWINPUT*>(buffer_.data());
    if (raw->header.dwType != RIM_TYPEHID) return false;
    const Device& d = Find(raw->header.hDevice);
    if (!d.ok) return false;
    out = {};
    out.device = raw->header.hDevice;
    out.kind = d.kind;
    const RAWHID& hid = raw->data.hid;
    const size_t each = hid.dwSizeHid, have = size - size_t(hid.bRawData - buffer_.data());
    if (!each) return false;
    const auto pp = PHIDP_PREPARSED_DATA(const_cast<uint8_t*>(d.preparsed.data()));
    bool any = false;
    for (DWORD r = 0; r < hid.dwCount && (r + 1) * each <= have; ++r) {
        const BYTE* report = hid.bRawData + r * each;
        if (d.fixed) {
            any |= ParseFixed(report, each, out);
            continue;
        }
        for (const Axis& a : d.axes) {
            ULONG value = 0;
            // Another report ID than the one this axis is in: it keeps what it had.
            if (HidP_GetUsageValue(HidP_Input, kPageGeneric, a.link, a.usage, &value, pp, PCHAR(const_cast<BYTE*>(report)),
                                   ULONG(each)) != HIDP_STATUS_SUCCESS)
                continue;
            LONG v = LONG(value);
            if (a.min < 0 && a.bits > 0 && a.bits < 32 && ((value >> (a.bits - 1)) & 1)) v = LONG(value | ~((1ul << a.bits) - 1));
            const double t = d.caps && a.min < 0 ? v / double(kFullScale)  // some declare +-500 and reach +-350
                                                 : (double(v) - a.min) / (double(a.max) - a.min) * 2.0 - 1.0;
            const int i = a.usage - kUsageX;
            out.axis[i] = float(std::clamp(t, -1.0, 1.0));
            out.has |= 1u << i;
            any = true;
        }
        if (d.buttons) {  // a report without them (another report ID) leaves them as they were
            usages_.resize(d.buttons);
            ULONG n = d.buttons;
            if (HidP_GetUsages(HidP_Input, kPageButton, 0, PUSAGE(usages_.data()), &n, pp, PCHAR(const_cast<BYTE*>(report)), ULONG(each)) ==
                HIDP_STATUS_SUCCESS) {
                out.buttons = 0;
                for (ULONG k = 0; k < n; ++k)
                    if (usages_[k] >= 1 && usages_[k] <= 32) out.buttons |= 1u << (usages_[k] - 1);
                out.hasButtons = true;
                any = true;
            }
        }
    }
    return any;
}

} // namespace deneb
