#pragma once
// Keyboard shortcuts of the window menu items, kept in deneb_keys.ini (next to Deneb.exe when Deneb.ini or
// deneb_keys.ini is there, otherwise %APPDATA%\Deneb\deneb_keys.ini):
//     [View]                      one section per (sub)menu: "View/Colour map" for a submenu of View, "Config" and
//                                 "Config/Background" .. for the settings a key can be given (in no menu),
//     Fit to window=F             "Menu" for the items of the window menu itself
//     Full screen=F11, Enter      item name = keys, comma separated; ^ Ctrl, + Shift, ! Alt in front (^+F5); empty = no key
//     [Instance]                  the keys that are in no menu; the mouse wheel is two keys too, WheelUp and
//     Zoom in=Plus, WheelUp       WheelDown (+WheelDown: Shift and the wheel down), and a controller's buttons:
//                                 a 3D mouse's 3DButton1 .., a joystick's or gamepad's PadButton1 .. (HID 1 .. 32)
//     [Mouse]                     what the right button does on the image: ROI (a right drag selects) or Menu
//     RButton=ROI                 (a right click opens the menu of File .. Measure)
// Items missing from the file are added with their default keys at launch.
#include <cstdint>
#include <string>
#include <vector>

namespace deneb {

struct KeyCommand {
    uint32_t id;           // the menu command (WM_SYSCOMMAND id)
    std::wstring section;  // the .ini section
    std::wstring label;    // as the menu shows it, '&' marks the mnemonic; the .ini names the item without it
    std::wstring defaults; // default keys, "F11, Enter"
    // Where the item was in an earlier version ([wasSection] wasItem=...): the first time it is missing from its own
    // section, the keys written there move here, and that line goes.
    std::wstring wasSection = {}, wasItem = {};
    // The defaults of an earlier version: an item that still holds exactly these (never changed by its user) takes
    // the new defaults once. "F1, H, Slash" -> "F1, Slash" frees H. Several earlier ones: "|" between them.
    std::wstring wasDefaults = {};
};

class Keymap {
public:
    enum : unsigned { Ctrl = 1, Shift = 2, Alt = 4 };
    // The wheel as two keys ("WheelUp", "WheelDown"), above every virtual-key code a WM_KEYDOWN can carry; so are a
    // controller's buttons, a key each: a 3D mouse's "3DButton1" .. "3DButton32" and a joystick's or gamepad's
    // "PadButton1" .. (HID buttons 1 .. 32), with the modifiers held on the keyboard as a key has them.
    enum : uint32_t { WheelUp = 0x101, WheelDown = 0x102, Button3d = 0x110, ButtonPad = 0x130, kButtons = 32 };
    static bool IsButton(uint32_t vk) { return vk >= Button3d && vk < ButtonPad + kButtons; }

    void Load(std::vector<KeyCommand> commands);       // reads the .ini, creating it or adding what is missing
    // Deletes an item an earlier version wrote that no longer exists (call before Load): its keys are free again.
    static void Drop(const wchar_t* section, const wchar_t* item);
    // Deletes a section an earlier version wrote, with every item in it (a menu that is no more).
    static void DropSection(const wchar_t* section);
    static bool Has(const wchar_t* section, const wchar_t* item);  // the file has this item's line
    // Two items made one (call before Load): the keys of from go to the end of into's line (each once; nothing when
    // that line is not there: Load writes into's defaults), and from's line goes.
    static void Merge(const wchar_t* section, const wchar_t* from, const wchar_t* into);
    // An item under another name (call before Load): its line goes on as into's, whatever keys it has. Nothing when into is there.
    static void Rename(const wchar_t* section, const wchar_t* from, const wchar_t* into);
    // Adds a key at the end of an item's line once (call before Load): for a file from before the key was among the
    // item's defaults. Nothing when the line is not there (Load writes the defaults, the key with them) or has it.
    static void AddKeys(const wchar_t* section, const wchar_t* item, const wchar_t* key);
    // A setting that is not a key ([Mouse] RButton=ROI): the file's value, or fallback, written there when the line is
    // missing (call after Load, which creates the file).
    static std::wstring Value(const wchar_t* section, const wchar_t* item, const wchar_t* fallback);
    uint32_t Find(uint32_t vk, unsigned mods) const;   // the command bound to this key, 0 for none
    std::wstring MenuText(uint32_t id) const;          // "&Fit to window\tF": the label and its first key
    struct Chord { uint32_t vk = 0; unsigned mods = 0; };
    std::vector<Chord> Keys(uint32_t id) const;        // the keys that run it, in the file's order (none: empty)
    std::wstring Name(uint32_t id) const;              // its label without '&' ("Fit to window")

    // For deneb_config.exe, which edits the file with the same rules.
    static const std::wstring& FilePath();             // deneb_keys.ini, wherever Deneb.exe next to this program finds it
    static std::wstring ItemName(const std::wstring& label);  // the .ini name of a menu label: '&' left out
    // "^+F5" -> (vk, mods): ^ Ctrl, + Shift, ! Alt in front, then the key's name; false when not understood.
    static bool ParseChord(const std::wstring& text, uint32_t& vk, unsigned& mods);
    static std::wstring ChordText(uint32_t vk, unsigned mods);  // as menus show it: "Ctrl+Shift+F5"
    static std::wstring ChordIni(uint32_t vk, unsigned mods);   // as the file has it: "^+F5"; empty for a key with no name

private:
    struct Entry {
        KeyCommand cmd;
        std::wstring first;  // the first key as text
    };
    std::vector<Entry> entries_;
    std::vector<std::pair<uint32_t, uint32_t>> bindings_;  // (vk << 8 | mods, command id)
};

} // namespace deneb
