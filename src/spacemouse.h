#pragma once
// 3D mouse (3Dconnexion SpaceMouse, SpaceNavigator and their kin) read straight from its HID reports through Raw
// Input: no 3DxWare SDK, nothing to install. The window registers for the HID multi-axis controllers (usage page 1,
// usage 8) and is sent WM_INPUT while it is in front; Parse turns a report into the cap's state.
//
// The cap's axes as the device reports them (3Dconnexion's HID layout): X right, Y pulled toward the user, Z pushed
// down; about +-350 at full deflection. Its rotation about the same axes: about X positive tilted forward (its top
// away from the user), about Z positive twisted counter-clockwise seen from above. Report 1 is the translation (on
// newer devices followed by the rotation in the same report), report 2 the rotation, report 3 the buttons.
#include <windows.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace deneb {

struct SpaceState {
    float t[3] = {};          // translation X Y Z, -1..1 (full deflection), as reported
    float r[3] = {};          // rotation about X Y Z, -1..1
    uint32_t buttons = 0;
    bool hasT = false, hasR = false, hasButtons = false;  // which of them the report held
};

class SpaceMouse {
public:
    // Registers hwnd for the multi-axis controllers' input (only while it is the foreground window). False: Raw
    // Input refused it (nothing else changes).
    bool Register(HWND hwnd);
    // A WM_INPUT's data: true when it is a report of a 3Dconnexion device (out updated with what it held).
    bool Parse(HRAWINPUT input, SpaceState& out);
    // One report's bytes (the report ID first): what Parse does with each report of a WM_INPUT.
    static bool ParseReport(const uint8_t* data, size_t size, SpaceState& out);

    static constexpr float kFullScale = 350.0f;  // the counts of full deflection
private:
    bool Known(HANDLE device);  // a 3Dconnexion device (vendor 0x256F, or Logitech's 0x046D of the older ones)
    std::unordered_map<HANDLE, bool> known_;
    std::vector<uint8_t> buffer_;
};

} // namespace deneb
