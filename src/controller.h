#pragma once
// Game controllers read straight from their HID reports through Raw Input: a 3D mouse (3Dconnexion SpaceMouse,
// SpaceNavigator and their kin: HID multi-axis controllers, usage page 1 usage 8) and joysticks and gamepads (usages
// 4 and 5). No SDK and nothing to install. The window registers for the kinds that are turned on and is sent WM_INPUT
// while it is in front; Parse turns a report into the device's axes, read through the device's own description of
// its reports (the HID parser, HidP_*), so any of them works: X Y Z Rx Ry Rz, Slider, Dial, Wheel, each from -1 to 1
// about its centre.
//
// A 3D mouse's axes as 3Dconnexion's devices give them: X right, Y pulled toward the user, Z pushed down; about Rx
// positive tilted forward (the cap's top away from the user), about Ry positive tilted left (the top to the left: the
// way a push right tilts it is negative, checked on a SpaceMouse), about Rz positive twisted counter-clockwise seen
// from above. A gamepad's: the left stick X Y (down positive), the right stick Rx Ry, the two triggers on Z.
#include "settings.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace deneb {

struct ControllerReport {
    HANDLE device = nullptr;
    InputKind kind = kInput3dMouse;
    float axis[kInputAxes] = {};  // X Y Z Rx Ry Rz Slider Dial Wheel (InputAxis - 1), -1..1
    uint32_t has = 0;             // bit i: axis i was in the report (the others keep what the last report said)
    uint32_t buttons = 0;         // bit i: button i + 1 held (a 3D mouse's two: 0 the left, 1 the right)
    bool hasButtons = false;      // the report had the buttons (else they are as the last one that had them said)
};

// What a device is, for its line in the settings: its kind, the axes it has (bit i: axis i), the name it gives itself.
struct ControllerInfo {
    InputKind kind = kInput3dMouse;
    uint32_t axes = 0;
    std::wstring name;  // empty: it gives none
};

class Controllers {
public:
    // Registers hwnd for the kinds turned on, and takes the others away (WM_INPUT_DEVICE_CHANGE comes too, so a
    // device pulled out stops moving the view). False: Raw Input refused it.
    bool Register(HWND hwnd, bool spaceMouse, bool joystick);
    // A WM_INPUT's data: true when it is a report of a controller with axes (out filled with what it held).
    bool Parse(HRAWINPUT input, ControllerReport& out);
    void Forget(HANDLE device) { devices_.erase(device); }
    // The controllers plugged in now, registered for or not.
    std::vector<HANDLE> Connected();
    // What a device is. False: no controller with axes.
    bool Describe(HANDLE device, ControllerInfo& out);
    // A 3Dconnexion device's report by its fixed layout (the report ID first): report 1 the translation (13 bytes:
    // the rotation after it), 2 the rotation, 3 the buttons (a bit each). For a device whose description gives no axes.
    static bool ParseFixed(const uint8_t* data, size_t size, ControllerReport& out);
    static constexpr float kFullScale = 350.0f;  // a 3D mouse's counts at full deflection
private:
    struct Axis {
        USHORT usage, link;
        LONG min, max;
        ULONG bits;
    };
    struct Device {
        bool ok = false;
        InputKind kind = kInput3dMouse;
        bool fixed = false;  // a 3Dconnexion device read by its fixed layout
        bool caps = false;   // a 3Dconnexion device: full deflection is kFullScale, whatever range it declares
        std::vector<uint8_t> preparsed;
        std::vector<Axis> axes;
        ULONG buttons = 0;  // the most buttons a report can have held (HID's button page), 0 none
    };
    Device& Find(HANDLE device);
    std::unordered_map<HANDLE, Device> devices_;
    std::vector<uint8_t> buffer_;
    std::vector<USHORT> usages_;  // the buttons held, as HidP_GetUsages lists them
};

} // namespace deneb
