#include "keymap.h"

#include "util.h"

#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <iterator>

namespace deneb {

namespace {

struct Named { const wchar_t* name; uint32_t vk; };
// The first name of a key is the one shown in menus.
const Named kNames[] = {
    {L"Tab", VK_TAB}, {L"Enter", VK_RETURN}, {L"Space", VK_SPACE},
    {L"Esc", VK_ESCAPE}, {L"Delete", VK_DELETE}, 
    {L"Backspace", VK_BACK}, {L"Home", VK_HOME}, {L"End", VK_END},
    {L"PageUp", VK_PRIOR}, {L"PageDown", VK_NEXT}, 
    {L"Left", VK_LEFT}, {L"Right", VK_RIGHT}, {L"Up", VK_UP}, {L"Down", VK_DOWN},
    {L"Insert", VK_INSERT}, {L"WheelUp", Keymap::WheelUp}, {L"WheelDown", Keymap::WheelDown},
    {L"Menu", VK_APPS},  // the Menu (application) key, beside the right Ctrl
    {L"Plus", VK_OEM_PLUS}, {L"Minus", VK_OEM_MINUS}, {L"Comma", VK_OEM_COMMA}, {L"Period", VK_OEM_PERIOD},
    {L"Slash", VK_OEM_2}, {L"Backslash", VK_OEM_5}, {L"Semicolon", VK_OEM_1}, {L"Quote", VK_OEM_7},
    {L"Backtick", VK_OEM_3}, {L"LeftBracket", VK_OEM_4}, {L"RightBracket", VK_OEM_6},
    {L"NumpadPlus", VK_ADD}, {L"NumpadMinus", VK_SUBTRACT}, {L"NumpadMultiply", VK_MULTIPLY}, {L"NumpadDivide", VK_DIVIDE},
};

std::wstring Trim(const std::wstring& s)
{
    const size_t a = s.find_first_not_of(L" \t"), b = s.find_last_not_of(L" \t");
    return a == std::wstring::npos ? std::wstring() : s.substr(a, b - a + 1);
}

bool Is(const std::wstring& s, const wchar_t* name) { return _wcsicmp(s.c_str(), name) == 0; }

bool ParseKeyName(const std::wstring& t, uint32_t& vk)
{
    if (t.size() == 1) {
        const wchar_t c = towupper(t[0]);
        if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')) { vk = c; return true; }
        switch (c) {
        case L',': vk = VK_OEM_COMMA; return true;
        case L'.': vk = VK_OEM_PERIOD; return true;
        case L'/': vk = VK_OEM_2; return true;
        case L'-': vk = VK_OEM_MINUS; return true;
        case L'=': vk = VK_OEM_PLUS; return true;
        }
        return false;
    }
    wchar_t* end = nullptr;
    if ((t[0] == L'F' || t[0] == L'f') && t.size() <= 3) {
        const long n = wcstol(t.c_str() + 1, &end, 10);
        if (*end == 0 && n >= 1 && n <= 24) { vk = VK_F1 + uint32_t(n) - 1; return true; }
    }
    if (t.size() == 7 && !_wcsnicmp(t.c_str(), L"Numpad", 6) && t[6] >= L'0' && t[6] <= L'9') { vk = VK_NUMPAD0 + uint32_t(t[6] - L'0'); return true; }
    static const struct { const wchar_t* prefix; uint32_t base; } kButtonNames[] = {{L"3DButton", Keymap::Button3d}, {L"PadButton", Keymap::ButtonPad}};
    for (const auto& b : kButtonNames) {
        const size_t n = wcslen(b.prefix);
        if (t.size() <= n || _wcsnicmp(t.c_str(), b.prefix, n) != 0) continue;
        const long i = wcstol(t.c_str() + n, &end, 10);
        if (*end == 0 && i >= 1 && i <= long(Keymap::kButtons)) { vk = b.base + uint32_t(i) - 1; return true; }
    }
    for (const Named& n : kNames)
        if (Is(t, n.name)) { vk = n.vk; return true; }
    return false;
}

std::wstring KeyName(uint32_t vk)
{
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::wstring(1, wchar_t(vk));
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return L"Numpad" + std::to_wstring(vk - VK_NUMPAD0);
    if (vk >= Keymap::Button3d && vk < Keymap::Button3d + Keymap::kButtons) return L"3DButton" + std::to_wstring(vk - Keymap::Button3d + 1);
    if (vk >= Keymap::ButtonPad && vk < Keymap::ButtonPad + Keymap::kButtons) return L"PadButton" + std::to_wstring(vk - Keymap::ButtonPad + 1);
    for (const Named& n : kNames)
        if (n.vk == vk) return n.name;
    return L"?";
}

// "^+F5" -> (vk, mods): ^ Ctrl, + Shift, ! Alt in front (as AutoHotkey has them), then the key; false when not understood.
bool ReadChord(const std::wstring& text, uint32_t& vk, unsigned& mods)
{
    mods = 0;
    size_t pos = 0;
    for (; pos < text.size(); ++pos) {
        if (text[pos] == L'^') mods |= Keymap::Ctrl;
        else if (text[pos] == L'+') mods |= Keymap::Shift;
        else if (text[pos] == L'!') mods |= Keymap::Alt;
        else break;
    }
    return ParseKeyName(text.substr(pos), vk);
}

std::wstring ShowChord(uint32_t vk, unsigned mods)
{
    std::wstring s;
    if (mods & Keymap::Ctrl) s += L"Ctrl+";
    if (mods & Keymap::Shift) s += L"Shift+";
    if (mods & Keymap::Alt) s += L"Alt+";
    return s + KeyName(vk);
}

std::wstring StripMnemonic(const std::wstring& label)
{
    std::wstring s;
    for (wchar_t c : label)
        if (c != L'&') s += c;
    return s;
}

// Next to Deneb.exe when Deneb.ini or deneb_keys.ini is there (portable use), otherwise %APPDATA%\Deneb.
std::wstring Path()
{
    wchar_t buf[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
    const std::wstring dir = DirectoryOf(std::wstring(buf, n));
    const std::wstring portable = dir + L"\\deneb_keys.ini";
    if (GetFileAttributesW(portable.c_str()) != INVALID_FILE_ATTRIBUTES || GetFileAttributesW((dir + L"\\Deneb.ini").c_str()) != INVALID_FILE_ATTRIBUTES)
        return portable;
    const DWORD m = GetEnvironmentVariableW(L"APPDATA", buf, DWORD(std::size(buf)));
    if (m == 0 || m >= std::size(buf)) return portable;
    return std::wstring(buf, m) + L"\\Deneb\\deneb_keys.ini";
}

const char kHeader[] =
    "; Deneb keyboard shortcuts: one [section] per menu (Alt+Space), one line per menu item; [Config]: settings.\r\n"
    ";   item name = key, key ...      e.g.  Full screen=F11, Enter      (empty: no key)\r\n"
    "; Keys: A-Z 0-9 F1-F24 Numpad0-9 Tab Enter Space Esc Delete Backspace Insert Home End PageUp PageDown\r\n"
    ";       Left Right Up Down Plus Minus Comma Period Slash Menu, and the mouse wheel: WheelUp WheelDown\r\n"
    ";       A 3D mouse's buttons: 3DButton1 .. 3DButton32; a joystick's or gamepad's: PadButton1 .. PadButton32\r\n"
    "; In front: ^ Ctrl, + Shift, ! Alt  (^c  ^+c  !Enter).\r\n"
    "; A key given to two items goes to the first one in this file. Items missing here are added at launch.\r\n"
    "; [Mouse] RButton=ROI: a right drag on the image selects; RButton=Menu: a right click opens the menu instead.\r\n"
    "\r\n";

} // namespace

const std::wstring& Keymap::FilePath()
{
    static const std::wstring path = Path();
    return path;
}

std::wstring Keymap::ItemName(const std::wstring& label) { return StripMnemonic(label); }

bool Keymap::ParseChord(const std::wstring& text, uint32_t& vk, unsigned& mods) { return ReadChord(text, vk, mods); }

std::wstring Keymap::ChordText(uint32_t vk, unsigned mods) { return ShowChord(vk, mods); }

std::wstring Keymap::ChordIni(uint32_t vk, unsigned mods)
{
    const std::wstring name = KeyName(vk);
    if (name == L"?") return {};
    return std::wstring(mods & Ctrl ? L"^" : L"") + (mods & Shift ? L"+" : L"") + (mods & Alt ? L"!" : L"") + name;
}

void Keymap::Load(std::vector<KeyCommand> commands)
{
    entries_.clear();
    bindings_.clear();
    const std::wstring path = Path();
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        CreateDirectoryW(DirectoryOf(path).c_str(), nullptr);  // %APPDATA%\Deneb
        HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD w;
            WriteFile(f, kHeader, DWORD(sizeof(kHeader) - 1), &w, nullptr);
            CloseHandle(f);
        }
    }
    static const wchar_t kMissing[] = L"\x01<missing>";
    for (KeyCommand& c : commands) {
        const std::wstring name = StripMnemonic(c.label);
        wchar_t buf[256];
        GetPrivateProfileStringW(c.section.c_str(), name.c_str(), kMissing, buf, DWORD(std::size(buf)), path.c_str());
        std::wstring keys;
        const auto oldDefault = [&] {
            for (size_t at = 0; at <= c.wasDefaults.size() && !c.wasDefaults.empty();) {
                const size_t bar = std::min(c.wasDefaults.find(L'|', at), c.wasDefaults.size());
                if (keys == c.wasDefaults.substr(at, bar - at)) return true;
                at = bar + 1;
            }
            return false;
        };
        if (wcscmp(buf, kMissing) == 0) {
            keys = c.defaults;
            if (!c.wasItem.empty()) {
                GetPrivateProfileStringW(c.wasSection.c_str(), c.wasItem.c_str(), kMissing, buf, DWORD(std::size(buf)), path.c_str());
                if (wcscmp(buf, kMissing) != 0) {
                    keys = buf;
                    if (oldDefault()) keys = c.defaults;
                    WritePrivateProfileStringW(c.wasSection.c_str(), c.wasItem.c_str(), nullptr, path.c_str());
                }
            }
            WritePrivateProfileStringW(c.section.c_str(), name.c_str(), keys.c_str(), path.c_str());
        } else {
            keys = buf;
            if (oldDefault()) {
                keys = c.defaults;
                WritePrivateProfileStringW(c.section.c_str(), name.c_str(), keys.c_str(), path.c_str());
            }
        }
        Entry e;
        bool first = true;
        size_t pos = 0;
        while (pos <= keys.size()) {
            size_t comma = keys.find(L',', pos);
            if (comma == std::wstring::npos) comma = keys.size();
            const std::wstring chord = Trim(keys.substr(pos, comma - pos));
            pos = comma + 1;
            uint32_t vk;
            unsigned mods;
            if (chord.empty() || !ParseChord(chord, vk, mods)) continue;
            const uint32_t k = vk << 8 | mods;
            if (std::any_of(bindings_.begin(), bindings_.end(), [&](const auto& b) { return b.first == k; })) continue;  // taken
            bindings_.emplace_back(k, c.id);
            if (first) e.first = ChordText(vk, mods);
            first = false;
        }
        e.cmd = std::move(c);
        entries_.push_back(std::move(e));
    }
}

void Keymap::Drop(const wchar_t* section, const wchar_t* item)
{
    const std::wstring path = Path();
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    wchar_t buf[8];
    GetPrivateProfileStringW(section, item, L"\x01", buf, DWORD(std::size(buf)), path.c_str());
    if (buf[0] != L'\x01') WritePrivateProfileStringW(section, item, nullptr, path.c_str());  // the line is there
}

void Keymap::DropSection(const wchar_t* section)
{
    const std::wstring path = Path();
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    WritePrivateProfileStringW(section, nullptr, nullptr, path.c_str());
}

bool Keymap::Has(const wchar_t* section, const wchar_t* item)
{
    const std::wstring path = Path();
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    wchar_t buf[8];
    GetPrivateProfileStringW(section, item, L"\x01", buf, DWORD(std::size(buf)), path.c_str());
    return buf[0] != L'\x01';
}

void Keymap::AddKeys(const wchar_t* section, const wchar_t* item, const wchar_t* key)
{
    const std::wstring path = Path();
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    static const wchar_t kMissing[] = L"\x01<missing>";
    wchar_t buf[256];
    GetPrivateProfileStringW(section, item, kMissing, buf, DWORD(std::size(buf)), path.c_str());
    if (wcscmp(buf, kMissing) == 0) return;
    uint32_t vk, wantVk;
    unsigned mods, wantMods;
    if (!ParseChord(key, wantVk, wantMods)) return;
    const std::wstring keys = Trim(buf);
    for (size_t pos = 0; pos <= keys.size();) {
        const size_t comma = std::min(keys.find(L',', pos), keys.size());
        if (ParseChord(Trim(keys.substr(pos, comma - pos)), vk, mods) && vk == wantVk && mods == wantMods) return;  // has it
        pos = comma + 1;
    }
    const std::wstring line = keys.empty() ? std::wstring(key) : keys + L", " + key;
    WritePrivateProfileStringW(section, item, line.c_str(), path.c_str());
}

void Keymap::Merge(const wchar_t* section, const wchar_t* from, const wchar_t* into)
{
    const std::wstring path = Path();
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    static const wchar_t kMissing[] = L"\x01<missing>";
    wchar_t buf[256];
    GetPrivateProfileStringW(section, from, kMissing, buf, DWORD(std::size(buf)), path.c_str());
    if (wcscmp(buf, kMissing) == 0) return;
    const std::wstring keys = Trim(buf);
    for (size_t pos = 0; pos < keys.size();) {
        const size_t comma = std::min(keys.find(L',', pos), keys.size());
        const std::wstring key = Trim(keys.substr(pos, comma - pos));
        if (!key.empty()) AddKeys(section, into, key.c_str());
        pos = comma + 1;
    }
    WritePrivateProfileStringW(section, from, nullptr, path.c_str());
}

void Keymap::Rename(const wchar_t* section, const wchar_t* from, const wchar_t* into)
{
    const std::wstring path = Path();
    if (!Has(section, from)) return;
    wchar_t buf[256];
    GetPrivateProfileStringW(section, from, L"", buf, DWORD(std::size(buf)), path.c_str());
    if (!Has(section, into)) WritePrivateProfileStringW(section, into, Trim(buf).c_str(), path.c_str());
    WritePrivateProfileStringW(section, from, nullptr, path.c_str());
}

std::wstring Keymap::Value(const wchar_t* section, const wchar_t* item, const wchar_t* fallback)
{
    const std::wstring path = Path();
    static const wchar_t kMissing[] = L"\x01<missing>";
    wchar_t buf[256];
    GetPrivateProfileStringW(section, item, kMissing, buf, DWORD(std::size(buf)), path.c_str());
    if (wcscmp(buf, kMissing) != 0) return Trim(buf);
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) WritePrivateProfileStringW(section, item, fallback, path.c_str());
    return fallback;
}

uint32_t Keymap::Find(uint32_t vk, unsigned mods) const
{
    const uint32_t k = vk << 8 | mods;
    for (const auto& b : bindings_)
        if (b.first == k) return b.second;
    return 0;
}

std::wstring Keymap::MenuText(uint32_t id) const
{
    for (const Entry& e : entries_)
        if (e.cmd.id == id) return e.first.empty() ? e.cmd.label : e.cmd.label + L"\t" + e.first;
    return std::wstring();
}

std::vector<Keymap::Chord> Keymap::Keys(uint32_t id) const
{
    std::vector<Chord> keys;
    for (const auto& b : bindings_)
        if (b.second == id) keys.push_back({b.first >> 8, b.first & 0xFF});
    return keys;
}

std::wstring Keymap::Name(uint32_t id) const
{
    for (const Entry& e : entries_)
        if (e.cmd.id == id) return StripMnemonic(e.cmd.label);
    return std::wstring();
}

} // namespace deneb
