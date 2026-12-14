#pragma once
// Keyboard shortcuts of the window menu items, kept in deneb_keys.ini (next to Deneb.exe when Deneb.ini or
// deneb_keys.ini is there, otherwise %APPDATA%\Deneb\deneb_keys.ini):
//     [View]                      one section per (sub)menu: "Config/Background" for a submenu of Config,
//     Fit to window=F             "Menu" for the items of the window menu itself
//     Full screen=F11, Enter      item name = keys, comma separated; ^ Ctrl, + Shift, ! Alt in front (^+F5); empty = no key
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

    void Load(std::vector<KeyCommand> commands);       // reads the .ini, creating it or adding what is missing
    // Deletes an item an earlier version wrote that no longer exists (call before Load): its keys are free again.
    static void Drop(const wchar_t* section, const wchar_t* item);
    uint32_t Find(uint32_t vk, unsigned mods) const;   // the command bound to this key, 0 for none
    std::wstring MenuText(uint32_t id) const;          // "&Fit to window\tF": the label and its first key

private:
    struct Entry {
        KeyCommand cmd;
        std::wstring first;  // the first key as text
    };
    std::vector<Entry> entries_;
    std::vector<std::pair<uint32_t, uint32_t>> bindings_;  // (vk << 8 | mods, command id)
};

} // namespace deneb
