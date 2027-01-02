// deneb_config.exe - Deneb's settings and its help: Deneb.ini and deneb_keys.ini in a window of their own. Pages on the
// left, a card for each setting on the right with a line on what it does; a card opens for more (what each choice does,
// its key, its default, where Deneb has it too). The Keys & help page (F1 here; in Deneb the quick help) has everything Deneb
// does by topic (guide.h), with its keys, and gives an action other keys. Drawn with Direct2D in Deneb's dark colours; the boxes that take
// text are edit controls. It lives next to Deneb.exe and finds the files where Deneb does (settings.cpp and
// keymap.cpp are compiled in, with their rules). Only what was changed is written, a key at a time, as Deneb writes
// them: other Deneb windows may write theirs meanwhile. Apply and OK then tell the open Deneb windows which keys were
// written (settings.h, kConfigChanged), and each takes those at once. The keys' list and their defaults come from
// Deneb.exe itself (--list-keys), so they are always that version's. The File types page links the types Deneb opens to
// the Deneb.exe beside it, in the registry for this user (shell.cpp, as Deneb.exe --register does), on Apply and OK.
// One window for each copy of Deneb: started again, it brings the open one to the front, on the page asked for.
//   deneb_config.exe [--keys | --page performance|view|mouse|input|colour|raw|files|types|keys]
//   deneb_config.exe --check-guide   Deneb's actions with no line in guide.h, and lines with no action; their number
#include "codec/extensions.h"
#include "controller.h"
#include "keymap.h"
#include "settings.h"
#include "shell.h"
#include "thumb/thumbreg.h"
#include "util.h"

#include <windows.h>
#include <windowsx.h>
#include <appmodel.h>
#include <commctrl.h>
#include <commdlg.h>
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <imm.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef DENEB_VERSION
#define DENEB_VERSION ""
#endif

using namespace deneb;

namespace {

using Chord = std::pair<uint32_t, unsigned>;  // (vk, Keymap::Ctrl | Shift | Alt)

struct KeyItem {
    std::wstring section, name, defaults;  // as Deneb.exe --list-keys gives them
    std::vector<Chord> was, now, def;      // in the file (its defaults while it has no line), as edited here, the defaults
    // The 3D mouse's and the joystick's axes (kAxisWays): the action (kActPanX ..) this row is a way of, -1 none, and
    // which way: +1 its positive one (right, down, in, next, clockwise, up), -1 the other. Keyless: an axis's alone (a
    // row of its own; Deneb has no command for it), no key or button.
    int act = -1, sign = 0;
    // A pan's second axis (settings.h's Handle X / Y: a 3D mouse's tilt, added to its push): on the pan's row, after
    // the first; -1 none.
    int act2 = -1;
    bool keyless = false;
    int guide = -1;      // its row of kGuide (guide.h); -1: none, listed under its menu
    bool fixed = false;  // what the mouse does, from guide.h: no keys, nothing to change (after Deneb's items)
};

// Everything a page sets: Deneb.ini's settings, and the three values written as text.
struct State {
    Settings s;
    std::wstring rbutton = L"ROI";  // deneb_keys.ini [Mouse] RButton: ROI or Menu
    std::wstring editor, profile;   // Deneb.ini [External] editor, [View] display-profile, as written there
    bool badge = false;             // the Explorer badge, as the registry has it (ExplorerBadgeOn)
};

// A file type of the File types page: Deneb's or not (linked: in its Open with list and under Deneb in Default apps).
struct TypeItem {
    std::wstring ext;     // without its dot
    int group = 0;        // in kExtensionGroups; .gz the one after them
    bool was = false, now = false;  // linked in Windows, as ticked here
    TypeState st;         // as Windows has it
};

struct Model {
    State was, now, def;  // in the files, as edited here, and the defaults
    std::vector<KeyItem> keys;
    std::wstring keysError;  // why there is no list
    std::vector<TypeItem> types;
    bool typesRead = false;  // their state read from the registry (the first time the page is shown)
    std::wstring typesNote;  // what the last Apply could not change
} g;

std::wstring Trim(const std::wstring& s)
{
    const size_t a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
    return a == std::wstring::npos ? std::wstring() : s.substr(a, b - a + 1);
}

std::wstring Lower(std::wstring s)
{
    for (wchar_t& c : s) c = wchar_t(towlower(c));
    return s;
}

std::vector<std::wstring> Words(const std::wstring& text)
{
    std::vector<std::wstring> out;
    const std::wstring t = Lower(text);
    for (size_t at = 0; at < t.size();) {
        const size_t sp = std::min(t.find(L' ', at), t.size());
        if (sp > at) out.push_back(t.substr(at, sp - at));
        at = sp + 1;
    }
    return out;
}

bool HasAll(const std::wstring& hay, const std::vector<std::wstring>& words)
{
    const std::wstring h = Lower(hay);
    for (const std::wstring& w : words)
        if (h.find(w) == std::wstring::npos) return false;
    return true;
}

std::wstring ExeDir()
{
    wchar_t buf[MAX_PATH * 4];
    return DirectoryOf(std::wstring(buf, GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)))));
}

std::wstring WindowText(HWND h)
{
    std::wstring s(size_t(GetWindowTextLengthW(h)) + 1, L'\0');
    s.resize(size_t(GetWindowTextW(h, s.data(), int(s.size()))));
    return s;
}

// ------------------------------------------------------------------------------------------------ keys
std::vector<Chord> ParseKeys(const std::wstring& text)
{
    std::vector<Chord> out;
    for (size_t pos = 0; pos <= text.size();) {
        const size_t comma = std::min(text.find(L',', pos), text.size());
        const std::wstring t = Trim(text.substr(pos, comma - pos));
        pos = comma + 1;
        uint32_t vk;
        unsigned mods;
        if (!t.empty() && Keymap::ParseChord(t, vk, mods) && std::find(out.begin(), out.end(), Chord{vk, mods}) == out.end())
            out.push_back({vk, mods});
    }
    return out;
}

std::wstring IniText(const std::vector<Chord>& chords)
{
    std::wstring s;
    for (const Chord& c : chords) s += (s.empty() ? L"" : L", ") + Keymap::ChordIni(c.first, c.second);
    return s;
}

// A key as its keycap shows it, where that reads better than its name in the file.
std::wstring KeyFace(uint32_t vk)
{
    static const struct {
        uint32_t vk;
        const wchar_t* face;
    } kFaces[] = {
        {VK_LEFT, L"←"}, {VK_RIGHT, L"→"}, {VK_UP, L"↑"}, {VK_DOWN, L"↓"}, {VK_PRIOR, L"Page Up"}, {VK_NEXT, L"Page Down"},
        {Keymap::WheelUp, L"Wheel up"}, {Keymap::WheelDown, L"Wheel down"}, {VK_APPS, L"Menu key"},
        {VK_OEM_PLUS, L"+"}, {VK_OEM_MINUS, L"−"}, {VK_ADD, L"Numpad +"}, {VK_SUBTRACT, L"Numpad −"}, {VK_MULTIPLY, L"Numpad *"},
        {VK_DIVIDE, L"Numpad /"}, {VK_OEM_2, L"/"}, {VK_OEM_5, L"\\"}, {VK_OEM_4, L"["}, {VK_OEM_6, L"]"},
    };
    for (const auto& f : kFaces)
        if (f.vk == vk) return f.face;
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return L"Numpad " + std::to_wstring(vk - VK_NUMPAD0);
    return Keymap::ChordText(vk, 0);
}

// A chord's parts as its keycaps show them: the modifiers, then the key (a controller's button by its device).
std::vector<std::wstring> KeyParts(const Chord& c)
{
    std::vector<std::wstring> p;
    if (c.second & Keymap::Ctrl) p.push_back(L"Ctrl");
    if (c.second & Keymap::Shift) p.push_back(L"Shift");
    if (c.second & Keymap::Alt) p.push_back(L"Alt");
    if (Keymap::IsButton(c.first)) {
        const bool pad = c.first >= Keymap::ButtonPad;
        p.push_back((pad ? L"Pad button " : L"3D button ") + std::to_wstring(c.first - (pad ? Keymap::ButtonPad : Keymap::Button3d) + 1));
    } else {
        p.push_back(KeyFace(c.first));
    }
    return p;
}

std::wstring ChordName(const Chord& c)
{
    std::wstring s;
    for (const std::wstring& p : KeyParts(c)) s += (s.empty() ? L"" : L"+") + p;
    return s;
}

std::wstring ShownText(const std::vector<Chord>& chords)
{
    std::wstring s;
    for (const Chord& c : chords) s += (s.empty() ? L"" : L", ") + ChordName(c);
    return s;
}

// The [Browse] keys are a keymap of their own (the list's, before the others); every other section is one keymap,
// where a key given to two items is the first one's (in the order Deneb lists them).
bool SameScope(const KeyItem& a, const KeyItem& b) { return (a.section == L"Browse") == (b.section == L"Browse"); }

std::wstring SectionTitle(const std::wstring& s)
{
    if (s == L"Instance") return L"In no menu";
    if (s == L"Menu") return L"Window menu";
    if (s == L"Browse") return L"Browse list";
    if (s == L"Controllers") return L"3D mouse and joystick axes";
    std::wstring t;
    for (wchar_t c : s) t += c == L'/' ? std::wstring(L" › ") : std::wstring(1, c);
    return t;
}

// Deneb.exe --list-keys: section, item and default keys, a line each.
bool LoadKeyList(std::wstring& err)
{
    const std::wstring exe = ExeDir() + L"\\Deneb.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        err = L"Deneb.exe is not next to deneb_config.exe, so the keys cannot be listed.";
        return false;
    }
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        err = L"The keys cannot be listed (no pipe).";
        return false;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + exe + L"\" --list-keys";
    const BOOL started = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!started) {
        CloseHandle(rd);
        err = L"Deneb.exe could not be started to list the keys (error " + std::to_wstring(GetLastError()) + L").";
        return false;
    }
    std::string out;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(rd, buf, sizeof(buf), &got, nullptr) && got) out.append(buf, got);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    const std::wstring text = Utf8ToWide(out);
    const std::wstring& path = Keymap::FilePath();
    static const wchar_t kMissing[] = L"\x01<missing>";
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find(L'\n', at);
        if (end == std::wstring::npos) end = text.size();
        std::wstring line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        const size_t t1 = line.find(L'\t'), t2 = t1 == std::wstring::npos ? t1 : line.find(L'\t', t1 + 1);
        if (t2 == std::wstring::npos) continue;
        KeyItem k;
        k.section = line.substr(0, t1);
        k.name = line.substr(t1 + 1, t2 - t1 - 1);
        k.defaults = line.substr(t2 + 1);
        k.def = ParseKeys(k.defaults);
        wchar_t value[512];
        GetPrivateProfileStringW(k.section.c_str(), k.name.c_str(), kMissing, value, DWORD(std::size(value)), path.c_str());
        k.was = k.now = wcscmp(value, kMissing) == 0 ? k.def : ParseKeys(value);
        g.keys.push_back(std::move(k));
    }
    if (g.keys.empty()) err = L"Deneb.exe listed no keys (an older Deneb?).";
    return !g.keys.empty();
}

// The 3D mouse's and the joystick's axes are given with the keys: each action of settings.h (kActPanX ..) a row a way.
// Those Deneb has keys for are those keys' rows (Pan left: Shift+A, and the push that pans left); the others are rows
// of their own (3D mouse & joystick axes), an axis's alone. An action takes one axis of each device, which does both
// its ways: the row of the other way shows it too. A pan takes two, added up: its own and its second (a 3D mouse's
// push and its tilt), which H tells apart.
struct AxisWay {
    uint32_t act;
    int sign;
    const wchar_t* name;  // the [Instance] key's row, or its own
    bool keyless;
    int act2 = -1;        // a pan's second axis
};
const AxisWay kAxisWays[] = {
    {kActPanX, -1, L"Pan left", false, kActHandleX}, {kActPanX, +1, L"Pan right", false, kActHandleX},
    {kActPanY, -1, L"Pan up", false, kActHandleY}, {kActPanY, +1, L"Pan down", false, kActHandleY},
    {kActZoom, +1, L"Zoom in", false}, {kActZoom, -1, L"Zoom out", false},
    {kActBrowse, -1, L"Browse: previous image", false}, {kActBrowse, +1, L"Browse: next image", false},
    {kActFrames, -1, L"Previous frame", false}, {kActFrames, +1, L"Next frame", false},
    {kActHue, +1, L"Hue clockwise", true}, {kActHue, -1, L"Hue counter-clockwise", true},
    {kActSaturation, +1, L"Saturation up", true}, {kActSaturation, -1, L"Saturation down", true},
    {kActColorMap, -1, L"Colour map: vary left", true}, {kActColorMap, +1, L"Colour map: vary right", true},
};
// What an action's axis does, under the key editor (settings.h has it at length).
const wchar_t* const kActAbout[kActCount] = {
    L"Pans the view: two axes of each device, added up, such as a 3D mouse's push and its tilt. With Brightness / Contrast or the "
    L"colour circle open they move its handle; with the tone levels open the first brings in the end opposite the push, the second "
    L"moves the middle handle.",
    L"Pans the view: two axes of each device, added up, such as a 3D mouse's push and its tilt. With Brightness / Contrast or the "
    L"colour circle open they move its handle; with the tone levels open the first takes the shadows and highlights up or down "
    L"together, the second the midtone contrast.",
    L"Zooms at the window's centre. Not while a colour panel is open.",
    L"",  // (a pan's second axis: on the pan's row)
    L"",
    L"With the colour circle open the hue, round the ring; with the tone levels the curve turned (clockwise: the shadows up, the "
    L"highlights down).",
    L"With the colour circle open the saturation; with the tone levels, up brings both ends in about the middle handle, down takes them "
    L"out.",
    L"Through the folder's list, as the key held, faster the further. Not while a colour panel is open.",
    L"An animation's frames or a file's pages, faster the further. Not while a colour panel is open.",
    L"The colour map a gray view is drawn with, as the colour bar dragged with the right button. Not while a colour panel is open.",
};

// Each action's ways on their rows: the keys' rows Deneb listed, the others added after them.
void AttachAxisRows()
{
    for (const AxisWay& w : kAxisWays) {
        auto it = std::find_if(g.keys.begin(), g.keys.end(), [&](const KeyItem& k) { return !w.keyless && k.section == L"Instance" && k.name == w.name; });
        if (it == g.keys.end()) {  // its own row (or a Deneb.exe from before its keys)
            KeyItem k;
            k.section = L"Controllers";
            k.name = w.name;
            k.keyless = true;
            g.keys.push_back(std::move(k));
            it = g.keys.end() - 1;
        }
        it->act = int(w.act);
        it->sign = w.sign;
        it->act2 = w.act2;
    }
}

// The actions a row's axes go to: its own, and a pan's second after it.
std::vector<int> RowActs(const KeyItem& k)
{
    std::vector<int> v;
    if (k.act >= 0) v.push_back(k.act);
    if (k.act2 >= 0) v.push_back(k.act2);
    return v;
}

// A way of an axis as the hand moves it (controller.h has a 3D mouse's signs; a gamepad's sticks are down positive).
std::wstring AxisWayText(int kind, InputAxis a, bool positive)
{
    static const wchar_t* const kNames[kInputKinds][kInputAxes][2] = {
        {{L"Push left", L"Push right"}, {L"Push forward", L"Pull back"}, {L"Pull up", L"Push down"},
         {L"Tilt back", L"Tilt forward"}, {L"Tilt right", L"Tilt left"}, {L"Twist clockwise", L"Twist counter-clockwise"},
         {L"Slider −", L"Slider +"}, {L"Dial −", L"Dial +"}, {L"Wheel −", L"Wheel +"}},
        {{L"Stick left", L"Stick right"}, {L"Stick up", L"Stick down"}, {L"Z −", L"Z +"},
         {L"Right stick left", L"Right stick right"}, {L"Right stick up", L"Right stick down"}, {L"Rz −", L"Rz +"},
         {L"Slider −", L"Slider +"}, {L"Dial −", L"Dial +"}, {L"Wheel −", L"Wheel +"}},
    };
    if (a == InputAxis::None || uint32_t(a) > kInputAxes) return L"";
    return kNames[kind][uint32_t(a) - 1][positive ? 1 : 0];
}

const wchar_t* DeviceName(int kind) { return kind == kInput3dMouse ? L"3D mouse" : L"Joystick"; }

// The axes on a row: each device's that its actions take (a pan's two), as the hand moves it this row's way.
struct AxisChip {
    int kind, act;
    std::wstring text;
};
std::vector<AxisChip> AxisChips(const KeyItem& k)
{
    std::vector<AxisChip> out;
    for (int kind = 0; kind < kInputKinds; ++kind)
        for (const int act : RowActs(k)) {
            const AxisBind& b = g.now.s.input[kind].act[size_t(act)];
            if (b.axis != InputAxis::None && uint32_t(b.axis) <= kInputAxes)
                out.push_back({kind, act, AxisWayText(kind, b.axis, (b.invert ? -k.sign : k.sign) > 0)});
        }
    return out;
}

// The row of an action's way, a pan's second axis on the pan's (-1: none).
int RowOf(int act, int sign)
{
    for (size_t i = 0; i < g.keys.size(); ++i)
        if ((g.keys[i].act == act || g.keys[i].act2 == act) && g.keys[i].sign == sign) return int(i);
    return -1;
}

bool AxesDefault(const KeyItem& k)
{
    for (int kind = 0; kind < kInputKinds; ++kind)
        for (const int act : RowActs(k))
            if (!(g.now.s.input[kind].act[size_t(act)] == g.def.s.input[kind].act[size_t(act)])) return false;
    return true;
}
bool RowDefault(const KeyItem& k) { return k.now == k.def && AxesDefault(k); }
bool RowEmpty(const KeyItem& k) { return k.now.empty() && AxisChips(k).empty(); }

// ------------------------------------------------------------------------------------------------ the settings
enum Id : int {
    kThreads, kSaveAtOnce, kGpu, kIgpu, kGpuBusy, kVram, kRam,                   // Performance
    kBackground, kFilter, kZoomIn, kSmooth, kUpscale, kUpscaleKey, kUpscaleAuto, kContinuous, kNextFrame, kStatus, kStatusStyle, kPointer, kInfo, kDebug, kNavigator, kNavCorner, kToolBar, kAdjustStyle, kPointTags,  // View
    kBarEdge, kFileEdge, kFrameEdge, kThumbSpacing, kSliderHover, kInfoHover,                       // (Layout)
    kRButton, kWheel, kRememberPos, kWindowSize, kResizeOnNext, kFitUpscale, kTitleBar, kFullScreen, kLoopFolder,  // Mouse & window
    k3dOn, k3dPanX, k3dPanY, k3dZoom, k3dHandleX, k3dHandleY, k3dHue, k3dSat, k3dBrowse, k3dFrames, k3dMap, k3dSpeed,  // 3D mouse
    k3dDead,                                                                                             // & joystick
    kJoyOn, kJoyPanX, kJoyPanY, kJoyZoom, kJoyHandleX, kJoyHandleY, kJoyHue, kJoySat, kJoyBrowse, kJoyFrames, kJoyMap, kJoySpeed,
    kJoyDead,
    kColorMgmt, kMonitor, kProfile, kGamut, kAutoStretch, kLevelsClip, kFitsColor,                  // Colour
    kRawDevelop, kCameraColor, kLens,                                            // Camera RAW
    kConfirmDelete, kEditor, kQuality, kSaveXmp, kBadge,                         // Files & saving
    kIdCount
};

#include "guide.h"

constexpr int kGuideCount = int(std::size(kGuide));
int gGuideItem[kGuideCount];  // each row's item in g.keys (-1: this Deneb.exe has no such action)

// An action as the page and the notes have it: guide.h's title, else its name in the menu.
std::wstring RowTitle(const KeyItem& k) { return k.guide >= 0 && kGuide[k.guide].title ? kGuide[k.guide].title : k.name; }
const wchar_t* RowAbout(const KeyItem& k) { return k.guide >= 0 ? kGuide[k.guide].about : nullptr; }
const wchar_t* RowHands(const KeyItem& k) { return k.guide >= 0 ? kGuide[k.guide].hands : nullptr; }
std::wstring Quoted(const KeyItem& k) { return L"“" + RowTitle(k) + L"”"; }

// guide.h's rows given to Deneb's items by their names; its rows of what the mouse does added after those, as items
// without keys.
void AttachGuide()
{
    for (int r = 0; r < kGuideCount; ++r) {
        const GuideRow& w = kGuide[r];
        gGuideItem[r] = -1;
        if (!w.section) {
            KeyItem k;
            k.name = w.title;
            k.guide = r;
            k.fixed = true;
            gGuideItem[r] = int(g.keys.size());
            g.keys.push_back(std::move(k));
            continue;
        }
        const auto it = std::find_if(g.keys.begin(), g.keys.end(), [&](const KeyItem& k) { return k.guide < 0 && k.section == w.section && k.name == w.name; });
        if (it == g.keys.end()) continue;
        it->guide = r;
        gGuideItem[r] = int(it - g.keys.begin());
    }
}

// How a setting is set: Threads is a slider of threads and how it is kept; GpuBusy an on / off with a slider under it.
enum class Kind : uint8_t { Toggle, Segments, Dropdown, Slider, Stepper, Swatches, Path, Threads, GpuBusy };

enum Page : int { kPerformance, kView, kMouse, kInput, kColour, kRaw, kFiles, kTypes, kKeys, kPageCount, kSearch = kPageCount };

struct PageInfo {
    wchar_t icon;  // Segoe Fluent Icons / Segoe MDL2 Assets
    const wchar_t* name;
    const wchar_t* subtitle;
};

const PageInfo kPages[kPageCount] = {
    {0xEC4A, L"Performance", L"How much of this PC Deneb may use to open and show images fast."},
    {0xE7B3, L"View", L"What is shown on and around the image."},
    {0xE962, L"Mouse & window", L"How Deneb answers the mouse, and where its window opens."},
    {0xE7FC, L"3D mouse & joystick", L"On or off, how fast and how lightly. What their axes and buttons do is on the Keys & help page."},
    {0xE790, L"Colour", L"How colours are shown, how gray images are stretched, and how a colour FITS opens."},
    {0xE722, L"Camera RAW", L"How raw files from cameras open."},
    {0xE8B7, L"Files & saving", L"Deleting, opening in another program, and saving."},
    {0xE7AC, L"File types", L"Which files open in Deneb when you double-click them."},
    {0xE765, L"Keys & help", L"Everything Deneb does, with its keys. Click an action to change them."},
};

struct Item {
    Id id;
    Page page;
    Kind kind;
    wchar_t icon;
    const wchar_t* group;  // the heading over it on its page
    const wchar_t* title;
    const wchar_t* desc;   // the line under the title
    const wchar_t* help;   // more, when the card is opened: a paragraph a line, the part of one before a '|' bold
    const wchar_t* where;  // the menu Deneb has it in too (nullptr: none)
    const wchar_t* ini;    // its key in Deneb.ini
    Id needs;              // works while this one is on (kIdCount: always)
    const wchar_t* cmd = nullptr;  // the action that sets it: section, tab, name of deneb_keys.ini (nullptr: none)
};

// In the order of Id.
const Item kItems[kIdCount] = {
    {kThreads, kPerformance, Kind::Threads, 0xE950, L"Processor", L"CPU threads",
     L"How many threads Deneb opens and processes images on at once.",
     L"More threads open a large image sooner.\nLeave N free:| follows the PC Deneb runs on, right for a portable "
     L"Deneb carried between PCs. One left free keeps the mouse, music and other programs smooth while Deneb "
     L"works.\nExactly N:| stays the same on every PC.\nWith 4 threads or fewer,| using all of them is a little faster.",
     nullptr, L"max-threads", kIdCount},
    {kSaveAtOnce, kPerformance, Kind::Segments, 0xE74E, L"Processor", L"Files saved at once",
     L"How many images Save to a folder makes at the same time.",
     L"4:| the quickest, and the most memory: some 0.3 to 0.5 GB for each 45-megapixel image, more for a lossless "
     L"WebP.\nFewer:| less memory, and the PC stays freer for other programs.\nWhen memory is short| Deneb makes fewer "
     L"at once by itself.",
     nullptr, L"save-at-once", kIdCount},
    {kGpu, kPerformance, Kind::Toggle, 0xE964, L"Graphics card", L"GPU codec",
     L"Decode JPEG 2000, JPEG and JPEG XL on this PC's graphics card and integrated GPU.",
     L"On:| an NVIDIA card decodes JPEG 2000 and JPEG, for large images many times faster than the CPU and with the "
     L"same pixels. An integrated GPU helps too, as the next setting says.\nOff:| the CPU decodes everything.\nOn a PC "
     L"with neither| this changes nothing.",
     nullptr, L"gpu-decode", kIdCount, L"Config\tGPU codec (JPEG 2000 decode + save)"},
    {kIgpu, kPerformance, Kind::Toggle, 0xE7F8, L"Graphics card", L"Integrated GPU",
     L"Let the integrated GPU decode JPEG and finish large JPEG XL images.",
     L"On:| the integrated GPU (Intel UHD Graphics and the like) decodes photos with its JPEG engine, and takes the "
     L"last steps of JPEG XL images of 8 megapixels and more. A lossy JPEG XL may then differ from the CPU's by a "
     L"level or two on screen.\nOff:| nvJPEG or the CPU decodes JPEG, the CPU alone JPEG XL.\nWhat you save or copy| "
     L"is the same either way: it is decoded on the CPU.\nOn a PC without such a GPU| this changes nothing.",
     nullptr, L"igpu", kGpu},
    {kGpuBusy, kPerformance, Kind::GpuBusy, 0xE9D9, L"Graphics card", L"Make way for busy GPU work",
     L"Decode on the CPU while another program (an AI job, a game) keeps the GPU busy.",
     L"On:| when other programs keep the GPU at this level or more, and the CPU is less busy than the GPU, the image "
     L"is decoded on the CPU, so neither job slows the other down.\nOff:| always on the GPU.",
     nullptr, L"gpu-busy", kGpu},
    {kVram, kPerformance, Kind::Stepper, 0xE8B3, L"Graphics card", L"Video memory per image",
     L"An image larger than this goes to the graphics card in tiles.",
     L"A larger image is kept there as a small overview and the tiles on screen, loaded as you pan and zoom. 128 MB "
     L"holds a 24-megapixel 8-bit image whole.\nMore:| fewer images go in tiles, on a card with memory to "
     L"spare.\nLess:| leaves the memory to other programs.",
     nullptr, L"vram-budget", kIdCount},
    {kRam, kPerformance, Kind::Dropdown, 0xF156, L"Memory", L"Memory for decoded images",
     L"Room for the images read ahead, a file's pages and an animation's frames.",
     L"The files next to the one on screen are decoded ahead of time, so they open at once.\nAuto:| two fifths of this "
     L"PC's memory, from 1 to 12 GB.\nMore:| helps long DICOM series and 4K animations.\nLess:| leaves memory to other "
     L"programs; pages are then decoded again when they come back.",
     nullptr, L"ram-budget", kIdCount},

    {kBackground, kView, Kind::Swatches, 0xE793, L"Around the image", L"Background",
     L"The colour around the image and behind its transparent parts.",
     L"Dark:| easy on the eyes, and most photos stand out on it.\nBlack:| for astronomy and night scenes.\nGray:| "
     L"neutral, for judging colour and tone.\nWhite:| shows dark logos and line art.",
     nullptr, L"background", kIdCount},
    {kFilter, kView, Kind::Dropdown, 0xE71C, L"Around the image", L"Zoom filter",
     L"How the image is smoothed when it is shown smaller than 100 %.",
     L"Catmull-Rom:| sharp and clean, the default.\nMitchell:| softer, with fewer halos.\nBicubic:| crisper than Catmull-Rom.\nLanczos:| the sharpest; hard "
     L"edges may ring.\nLinear:| soft and simple.\nNearest neighbour:| no smoothing, every pixel as it is. The key "
     L"goes to it and back.",
     nullptr, L"filter", kIdCount, L"Config/Zoom filter\tNearest neighbour"},
    {kZoomIn, kView, Kind::Dropdown, 0xE80A, L"Zoomed in", L"Look of the image",
     L"From its bare pixels to the finest picture of them, one step at a time.",
     L"Its key goes to the next step, with Shift to the one before.\nGrid and values:| from 800 % up a line round each pixel, "
     L"and its value on it: R, G and B, or the one of a gray image, in the file's own bit depth.\nGrid:| the lines "
     L"alone.\nNearest neighbour:| the pixels as they are, without lines.\nLinear:| blended, soft.\nSmooth:| blended with "
     L"a finer filter, the next setting's.",
     L"View › Zoomed in", L"zoom-in", kIdCount, L"View/Zoomed in\tNext step"},
    {kSmooth, kView, Kind::Dropdown, 0xE71C, L"Zoomed in", L"Smooth filter",
     L"What Smooth blends the pixels with.",
     L"Mitchell:| the softest, almost without halos.\nCatmull-Rom:| sharp and clean, the default.\nBicubic:| crisper, with "
     L"thin halos at edges, as many image editors have it.\nLanczos:| looks farthest around each pixel, the finest detail; "
     L"hard edges may ring.",
     L"View › Zoomed in", L"smooth-filter", kIdCount},
    {kUpscale, kView, Kind::Segments, 0xE740, L"Zoomed in", L"Upscaling",
     L"When a small neural network draws what is on screen finer, with Upscaled above.",
     L"From 150 % up what is on screen is drawn 4 times finer, Smooth until that is ready; past 400 % the smooth filter "
     L"enlarges it. The key goes straight to Upscaled, and back to the look before.\nAutomatic:| each view once it rests, where the "
     L"graphics card does it within 0.4 seconds; of gray images only JPEG files, others may be measurements.\nManual:| a view when you press the key, however long "
     L"it takes.\nOff:| never, for a slow PC.\nOnly on screen:| what is saved, copied or measured stays the file's. For 8-bit "
     L"pictures; DICOM and FITS images are never upscaled.\nThe network:| WinkyUpscaler 2, changed for "
     L"Deneb. Copyright 2026 Luca Castelli (zyromay / Winky, getwinky.me), github.com/zyromay/WinkyUpscaler-2, under the "
     L"Apache License 2.0: DenebUpscale-LICENSE.txt in Deneb's folder.",
     nullptr, L"upscale", kIdCount, L"View/Zoomed in\tUpscaled"},
    {kUpscaleKey, kView, Kind::Segments, 0xE765, L"Zoomed in", L"Upscaled with the key",
     L"The network a view gets when you ask for it, however long that takes.",
     L"One press goes to Upscaled and makes the view with this network; there already, with a view that has less than that, it "
     L"makes it now.\nFast:| finer in a few milliseconds on a good graphics card, in about a second on an integrated one.\nDetailed:| "
     L"lines and textures closer to the picture's own, 5 times the work; Fast's picture is shown until it is there.",
     nullptr, L"upscale-key", kUpscale, L"View/Zoomed in\tUpscaled"},
    {kUpscaleAuto, kView, Kind::Segments, 0xE9F5, L"Zoomed in", L"Upscaled by itself, at most",
     L"How far Automatic goes with each view that rests.",
     L"Detailed:| from 300 % up, where the screen shows most of the detail it draws, and the graphics card does it within a second; "
     L"Fast first when it takes longer than a moment. From 150 % to 300 % Fast alone, which looks much the same there for a "
     L"fifth of the work.\nFast:| always Fast alone: less work for the graphics card, for a laptop on battery. The key "
     L"still goes as far as the setting above says, at any zoom.",
     nullptr, L"upscale-auto", kUpscale},
    {kContinuous, kView, Kind::Toggle, 0xE8FD, L"Continuous frames", L"Continuous frames",
     L"The images before and after joined to the one on screen, as one long strip.",
     L"For line-scan frames, whose files go on where the one before ends, and for the pages of a comic book. Up to two frames "
     L"either way are drawn in full; zoomed out further, the ones beyond come as thumbnails, a little darker the further away. "
     L"Pan along the strip, and the frame in the middle of the window is the one the panels and tools are for.\nIn a file of many "
     L"pages| the pages are joined, and the frames of an animation while it is paused.",
     L"View › Continuous frames", L"continuous-frames", kIdCount, L"View\tContinuous frames"},
    {kNextFrame, kView, Kind::Segments, 0xE74B, L"Continuous frames", L"Next frame",
     L"The side of the image the next one is joined at.",
     L"Below, for a camera whose lines are rows of the image and come from top to bottom. Right or Left where they are columns. The "
     L"frame before is on the other side.",
     L"View › Next frame", L"continuous-next", kContinuous},
    {kStatus, kView, Kind::Toggle, 0xE8A1, L"Panels", L"Status panel",
     L"The bar at the bottom: the file, its size and format, the zoom and what the stretch does.",
     L"The key shows and hides it while you view. This is how every Deneb window has it, the open ones too.",
     L"View › Status panel", L"status-panel", kIdCount, L"View\tStatus panel"},
    {kStatusStyle, kView, Kind::Segments, 0xE90E, L"Panels", L"Status panel style",
     L"A bar across the window, or a small island over the image.",
     L"Bar:| the window's whole width, with everything it can say.\nIsland:| a rounded panel at the middle of the bottom, "
     L"no wider than its text, so more of the image is seen: the file, its place in the folder, the zoom, and what you "
     L"have changed or selected. The image's size, format and decoder are in the info panel.",
     nullptr, L"status-style", kStatus},
    {kPointer, kView, Kind::Toggle, 0xEF3C, L"Panels", L"Value under the pointer",
     L"Show the pointer's image coordinates and the pixel's value in the status panel.",
     L"On:| the right end of the status panel follows the pointer: the pixel's coordinates (x, y) and its value, in "
     L"the file's own bit depth.\nOff:| the panel keeps still while the mouse moves. Zoomed in, Grid and values still "
     L"writes each value on its pixel.",
     nullptr, L"pointer-value", kStatus},
    {kInfo, kView, Kind::Toggle, 0xE946, L"Panels", L"Info panel",
     L"The file's details, EXIF and XMP, open from the start.",
     L"The file, its size and format, then the camera, exposure, lens, date and place, the rating and the rest of its "
     L"XMP. The key shows and hides it while you view. This is how every Deneb window has it, the open ones too.",
     L"View › Info panel", L"info", kIdCount, L"View\tInfo panel"},
    {kDebug, kView, Kind::Toggle, 0xEBE8, L"Panels", L"Debug lines in the info panel",
     L"Add technical lines: colour, bytes, value range, timing, GPU and cache.",
     L"For checking how a file was read: its colour handling, the bytes in memory, the range of its values, how long "
     L"decoding took and where (CPU or GPU), and what the cache holds.",
     nullptr, L"debug_info", kIdCount},
    {kNavigator, kView, Kind::Toggle, 0xE744, L"Panels", L"Navigator",
     L"The whole image small in a corner, while you are zoomed in past the window.",
     L"The part on screen is outlined in it. Press anywhere on it to go there, or drag the outline to move over the "
     L"image: on a very large one, the quickest way about.\nWhile the whole image is in the window| there is nothing to "
     L"show, and it stays away.",
     L"View › Navigator", L"navigator", kIdCount, L"View\tNavigator"},
    {kNavCorner, kView, Kind::Segments, 0xE707, L"Panels", L"Navigator's corner",
     L"Where in the window the navigator is.",
     L"Where another panel is in that corner already, it stands beside it, or goes to another corner.",
     nullptr, L"navigator-corner", kNavigator},
    {kToolBar, kView, Kind::Segments, 0xE9E9, L"Panels", L"Adjust tool icons",
     L"The icons that open the adjust and measure tools and turn the image.",
     L"Always:| they stay on the image.\nAt the pointer:| they are away until the pointer rests at their edge of the window "
     L"(Layout › Icon bar), go as it leaves them, and stay while a tool is open.\nNever:| the tools still open with their "
     L"keys and from the Adjust and Measure menus.",
     nullptr, L"tool-bar", kIdCount, L"Config\tView adjust tools"},
    {kAdjustStyle, kView, Kind::Segments, 0xE790, L"Panels", L"Adjust panel style",
     L"Brightness, tone levels and colour as pads, or as a slider for each value.",
     L"Pads:| brightness and contrast on a square, the tone levels on a strip, the colours in a circle: two or more values "
     L"with one drag.\nClassic:| a slider for each value: brightness and contrast; exposure, black, gamma, white, shadows, midtones and "
     L"highlights; temperature, tint, red, green, blue, hue and saturation. The curves keep their square.",
     nullptr, L"adjust-style", kIdCount},
    {kPointTags, kView, Kind::Toggle, 0xE8EC, L"Panels", L"Point tags and focus points",
     L"Show the tags marked on an image, and where the camera focused.",
     L"Point tags:| numbered marks with a short label, on spots of an image or as rectangles, kept in its XMP.\nAF:| the first tag of a photo whose "
     L"camera records where it focused, with green frames there: most of Canon, Sony, Fujifilm, Panasonic, Olympus and OM System, "
     L"Nikon Z, phones. A label makes it a tag of the file.\nThe tag tool always shows them; this shows them the rest of the time too.",
     L"View › Show point tags and focus points", L"point-tags", kIdCount, L"View\tShow point tags and focus points"},
    {kBarEdge, kView, Kind::Segments, 0xE9E9, L"Layout", L"Icon bar",
     L"The edge of the window the tool icons go along. The colour bar takes the opposite one.",
     L"A tool's panel opens beside its icon.\nAn edge each:| the icon bar and the two sliders never share one. Pick an "
     L"edge another of them has, and the two swap.",
     nullptr, L"tool-bar-edge", kIdCount},
    {kFileEdge, kView, Kind::Segments, 0xE8B9, L"Layout", L"File slider",
     L"The edge the folder's thumbnails come along when you browse.",
     L"The folder's images as thumbnails, the one on screen in the middle. Drag them, or the round scroll bar beside "
     L"them to go through a long folder fast.\nAn edge each:| pick the edge the icon bar or the frame slider has, and "
     L"the two swap.",
     nullptr, L"file-slider", kIdCount},
    {kFrameEdge, kView, Kind::Segments, 0xE786, L"Layout", L"Frame slider",
     L"The edge an animation's frames or a file's pages come along.",
     L"Stepping through frames or pages brings them in as thumbnails, with a round scroll bar for long animations.\nAn "
     L"edge each:| pick the edge the icon bar or the file slider has, and the two swap.",
     nullptr, L"frame-slider", kIdCount},
    {kThumbSpacing, kView, Kind::Slider, 0xE784, L"Layout", L"Thumbnail spacing",
     L"How far apart the thumbnails of both sliders stand.",
     L"Less:| more of the folder at once. The thumbnails close up until they nearly touch, and below about 90 % those "
     L"as long as their place get smaller too.\nMore:| each one with more room round it.\n100 %| is as Deneb comes. A "
     L"slider that is up follows as soon as you apply.",
     nullptr, L"thumbnail-spacing", kIdCount},
    {kSliderHover, kView, Kind::Toggle, 0xE962, L"Layout", L"Sliders at the pointer",
     L"Bring a slider up when the pointer rests at its edge of the window.",
     L"On:| rest the pointer at a slider's edge for a moment and it comes up; it goes again when the pointer leaves "
     L"it.\nOff:| only the keys bring the sliders up.",
     nullptr, L"slider-hover", kIdCount, L"Config/Layout\tSliders at the pointer (rest it at their edge)"},
    {kInfoHover, kView, Kind::Toggle, 0xE946, L"Layout", L"Info panel at the pointer",
     L"Show what the info panel has while the pointer is at the window's free edge.",
     L"The icon bar and the two sliders have an edge each; the fourth one is this panel's: the top, as Deneb comes.\nOn:| push "
     L"the pointer to that edge and the panel comes up by it, with the file's rating to click; it goes again when the pointer "
     L"leaves it.\nOff:| only its key shows the info panel.",
     nullptr, L"info-hover", kIdCount},

    {kRButton, kMouse, Kind::Segments, 0xE962, L"Mouse", L"Right button",
     L"What the right mouse button does on the image.",
     L"Select a region:| a right drag marks a region to copy, crop, measure or adjust. The menu is on the Menu key, "
     L"Alt+Space and the title-bar icon.\nOpen the menu:| a right click opens the menu, and Shift+drag selects a "
     L"region.",
     nullptr, L"RButton", kIdCount},
    {kWheel, kMouse, Kind::Dropdown, 0xE8A3, L"Mouse", L"Wheel zoom",
     L"How far one notch of the mouse wheel zooms.",
     L"Zoom levels:| 100, 150, 200, 300 % and so on, so 100 % is never more than a notch or two away.\n×2, ×1.25, "
     L"×1.1:| the zoom times that, each notch.\nEither way| Fine zoom goes by ×1.1, and a precision touchpad zooms "
     L"smoothly.",
     nullptr, L"wheel-zoom", kIdCount},
    {kRememberPos, kMouse, Kind::Toggle, 0xE7B7, L"Window", L"Remember window position",
     L"Open a new window where the last one was closed.",
     L"On:| the window's top-left corner goes where the last Deneb window was when it closed, on that monitor while it "
     L"is connected. Its size is what the setting below says.\nOff:| each window opens in the middle of the monitor the "
     L"pointer is on.",
     nullptr, L"remember-position", kIdCount, L"Config\tRemember window position"},
    {kWindowSize, kMouse, Kind::Dropdown, 0xE799, L"Window", L"Window size",
     L"How large a new window opens.",
     L"Fitted to the image:| as large as the image at 100 %, or smaller to fit the screen; without an image, 60 % of the "
     L"screen each way.\nAs the last window was:| the size the last Deneb window had when it closed, maximized if it was "
     L"so.\nA fixed size:| always that one, with an image or without, but never larger than the screen. It is the "
     L"picture's area in pixels, without the frame. For another size, write it in Deneb.ini: window-size=1100x700.",
     nullptr, L"window-size", kIdCount},
    {kResizeOnNext, kMouse, Kind::Toggle, 0xE9A6, L"Window", L"Fit the window on Next / Previous",
     L"Resize the window to each image as you move through a folder.",
     L"On:| each image you go to sizes the window as opening a file does: 100 %, or smaller to fit the screen. Not "
     L"while the window is maximized or full screen.\nOff:| the window stays as it is. Fit window to image, in the "
     L"View menu, does it once.",
     nullptr, L"resize-window-on-next", kIdCount, L"Config\tResize window to image on Next / Previous"},
    {kFitUpscale, kMouse, Kind::Toggle, 0xEB9F, L"Window", L"Enlarge small images to the window",
     L"Fit images smaller than the window to it as well.",
     L"On:| every image is as large as the window allows when it opens, on Next and Previous, and as the window's size "
     L"changes: what Fit to window does for one image. Reset zoom still takes a small one to 100 %.\nOff:| a small image "
     L"opens at 100 %.\nHow it looks enlarged| is up to Zoomed in, on the View page: Smooth, or Upscaled where AI "
     L"upscaling is installed. While the window's size comes from the image, there is little to enlarge: this is for a "
     L"maximized or full-screen window, or one with a size of its own (Window size above).",
     nullptr, L"fit-upscale", kIdCount, L"Config\tEnlarge small images to the window"},
    {kTitleBar, kMouse, Kind::Toggle, 0xE737, L"Window", L"Title bar",
     L"Show the window's title bar.",
     L"On:| an ordinary window.\nOff:| the image has the whole window. The pointer at the top brings up a strip with the "
     L"title and the three buttons: drag it to move the window, double-click it to maximize. The edges still size the "
     L"window, and while the whole image is in view, dragging the image moves the window too. Alt+Space opens the window "
     L"menu as ever.",
     L"View › Title bar", L"title-bar", kIdCount, L"View\tTitle bar"},
    {kFullScreen, kMouse, Kind::Toggle, 0xE740, L"Window", L"Open in full screen",
     L"Open each new window full screen.",
     L"The window covers the monitor it opens on, with no frame or title bar. The full-screen key or Esc brings the "
     L"window back, at the size Window size gives it.",
     nullptr, L"open-full-screen", kIdCount},
    {kLoopFolder, kMouse, Kind::Toggle, 0xE8EE, L"Folder", L"Loop through the folder",
     L"Next after the last image goes to the first; Previous before the first, to the last.",
     L"On:| Next and Previous go round at the folder's ends, in the browse list too. A key held down keeps going round.\nOff:| "
     L"they stop at the first and the last image.",
     nullptr, L"loop-folder", kIdCount},

    {k3dOn, kInput, Kind::Toggle, 0xE962, L"3D mouse", L"Use a 3D mouse",
     L"Pan, zoom and work the colour panels with a 3Dconnexion SpaceMouse or the like.",
     L"Read from the device itself, with or without 3Dconnexion's driver, while Deneb's window is in front.\nOver the "
     L"image:| push or tilt the cap to pan, press it down to zoom in, pull it up to zoom out.\nWith a colour panel "
     L"open| the cap works that panel alone: it moves the handle, and in the colour circle a press raises the "
     L"saturation and a twist turns the hue.\nThe buttons:| the left one resets the open panel, the right one slows "
     L"the cap to a quarter, and back.\nTo change any of it,| pick the action on the Keys & help page, click Add an "
     L"input, and move the cap that way or press a button.",
     nullptr, L"3d-mouse", kIdCount, L"Config\t3D mouse"},
    {k3dPanX, kInput, Kind::Dropdown, 0xE72A, L"3D mouse", L"Pan left / right",
     L"The axis that pans the view sideways.",
     L"Positive pans the view to the right: the image's right part comes in. With B or J open it moves the "
     L"panel's handle across instead, with H the end opposite the push comes in (positive: the black point right). How far the axis is pushed is how fast it goes. Reversed turns it "
     L"the other way; None leaves the action off. With "
     L"the list open, push the device the positive way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"3d-mouse-pan-x", k3dOn},
    {k3dPanY, kInput, Kind::Dropdown, 0xE74B, L"3D mouse", L"Pan up / down",
     L"The axis that pans the view up and down.",
     L"Positive pans the view down: the image's lower part comes in. With B or J open it moves the panel's "
     L"handle up or down instead, with H the shadows and highlights together (negative: up). How far the axis is pushed is how fast it goes. Reversed turns it "
     L"the other way; None leaves the action off. With "
     L"the list open, push the device the positive way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"3d-mouse-pan-y", k3dOn},
    {k3dZoom, kInput, Kind::Dropdown, 0xE71E, L"3D mouse", L"Zoom",
     L"The axis that zooms in and out, at the window's centre.",
     L"Positive zooms in. Not while the brightness, levels or colour panel (B, H, J) is open: the controls are "
     L"the panel's alone then. How far the axis is pushed is how fast "
     L"it goes. Reversed turns it the other way; None leaves the action off. With "
     L"the list open, push the device the positive way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"3d-mouse-zoom", k3dOn},
    {k3dHandleX, kInput, Kind::Dropdown, 0xE72A, L"3D mouse", L"Tilt left / right",
     L"A second axis added to Pan left / right: the cap's tilt sideways.",
     L"It pans the view as Pan left / right does, the two added up; with B or J open it moves the panel's handle "
     L"across with it (with H open: the mid handle across, positive darker midtones). Positive goes right. "
     L"A 3D mouse's cap tilts a little whenever it is "
     L"pushed and moves a little whenever it is tilted: the tilt the same way as the push makes the two add up "
     L"instead of working against each other. How far the axis is pushed is how fast it goes. Reversed turns it "
     L"the other way; None leaves the action off. With the list open, push the device the positive way: the "
     L"axis it moves is marked, and Enter takes it.",
     nullptr, L"3d-mouse-handle-x", k3dOn},
    {k3dHandleY, kInput, Kind::Dropdown, 0xE74B, L"3D mouse", L"Tilt up / down",
     L"A second axis added to Pan up / down: the cap's tilt forward and back.",
     L"It pans the view as Pan up / down does, the two added up; with B or J open it moves the panel's handle up or "
     L"down with it (with H open: the midtone contrast, negative more). Positive goes down. A 3D mouse's cap tilts a little whenever it is "
     L"pushed and moves a little whenever it is tilted: the tilt the same way as the push makes the two add up "
     L"instead of working against each other. How far the axis is pushed is how fast it goes. Reversed turns it "
     L"the other way; None leaves the action off. With the list open, push the device the positive way: the "
     L"axis it moves is marked, and Enter takes it.",
     nullptr, L"3d-mouse-handle-y", k3dOn},
    {k3dHue, kInput, Kind::Dropdown, 0xE790, L"3D mouse", L"Hue (J panel)",
     L"The axis that turns the hue round the J panel's ring.",
     L"Positive turns it clockwise. Only while the colour panel (J) is open; with the tone levels (H) it turns the "
     L"curve (positive: clockwise, the shadows up and the highlights down). How far the axis is "
     L"pushed is how fast it goes. Reversed turns it the other way; None leaves the action off. With "
     L"the list open, push the device the positive way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"3d-mouse-hue", k3dOn},
    {k3dSat, kInput, Kind::Dropdown, 0xE706, L"3D mouse", L"Saturation (J panel)",
     L"The axis that makes colours more saturated or grayer.",
     L"Positive raises the saturation. Only while the colour panel (J) is open; with the tone levels (H) it draws "
     L"both ends in about the mid handle (negative: out). How far the axis "
     L"is pushed is how fast it goes. Reversed turns it the other way; None leaves the action off. With "
     L"the list open, push the device the positive way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"3d-mouse-saturation", k3dOn},
    {k3dBrowse, kInput, Kind::Dropdown, 0xE8B9, L"3D mouse", L"Next / previous image",
     L"The axis that steps through the folder's images.",
     L"Positive goes to the next image. Pushed, it steps once, as a key does; held, it goes on, the faster the further "
     L"it is pushed (about 2 to 20 images a second), through the folder's list as Down and Up do, and the image is "
     L"opened when the axis is let go. Not while a colour panel (B, H, J) is open. Reversed turns it the other "
     L"way; None leaves the action off. With the list open, push the device the positive way: the axis it moves is "
     L"marked, and Enter takes it.",
     nullptr, L"3d-mouse-browse", k3dOn},
    {k3dFrames, kInput, Kind::Dropdown, 0xE786, L"3D mouse", L"Next / previous frame",
     L"The axis that steps through an animation's frames or a multi-page file's pages.",
     L"Positive goes to the next frame (a playing animation pauses) or page. Pushed, it steps once, as Period does; "
     L"held, it goes on, the faster the further it is pushed (about 2 to 30 frames a second), each frame shown before "
     L"the next. Not while a colour panel (B, H, J) is open. Reversed turns it the other way; None leaves the "
     L"action off. With the list open, push the device the positive way: the axis it moves is marked, and Enter "
     L"takes it.",
     nullptr, L"3d-mouse-frames", k3dOn},
    {k3dMap, kInput, Kind::Dropdown, 0xE771, L"3D mouse", L"Colour map variation",
     L"The axis that varies the colour map a gray image is shown with, as the colour bar dragged with the right button.",
     L"Positive goes as the bar dragged to the right: Gray and Inferno lighter (a gamma), Viridis's hues further apart, "
     L"the Log helix turning faster. It stops a moment where the map is as it is. Only on a gray image or a channel "
     L"shown alone, and not while a colour panel (B, H, J) is open. How far the axis is pushed is how fast it goes. "
     L"Reversed turns it the other way; None leaves the action off. With the list open, push the device the positive "
     L"way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"3d-mouse-colormap", k3dOn},
    {k3dSpeed, kInput, Kind::Slider, 0xEC4A, L"3D mouse", L"Speed",
     L"How fast every action goes at full deflection.",
     L"100 %| at a full push: about 1600 pixels, two doublings of the zoom, half a turn of the hue, 20 images or 30 "
     L"frames a second.\nA light touch| goes much slower: the speed grows with the square of how far an axis is pushed.",
     nullptr, L"3d-mouse-speed", k3dOn},
    {k3dDead, kInput, Kind::Slider, 0xE769, L"3D mouse", L"Dead zone",
     L"How far an axis may be off its centre and still be at rest.",
     L"A cap at rest never reads quite 0.\nRaise it| when the view creeps with the cap let go.\nLower it| for a "
     L"lighter touch. The bars under Use a 3D mouse show it shaded about their centres.",
     nullptr, L"3d-mouse-dead-zone", k3dOn},

    {kJoyOn, kInput, Kind::Toggle, 0xE7FC, L"Joystick / gamepad", L"Use a joystick or gamepad",
     L"Pan, zoom, step through images and work the colour circle with a joystick or a gamepad.",
     L"Any joystick or gamepad Windows sees as a game controller, while Deneb's window is in front.\nOver the image:| "
     L"the left stick pans, the triggers zoom, and the right stick steps through the folder (across) and through "
     L"frames or pages (up and down).\nIn the colour circle| the right stick turns the hue and, pushed up, raises the "
     L"saturation.\nGamepads differ:| an Xbox pad has its right stick on Rx and Ry and the triggers on Z; others have "
     L"the right stick on Z and Rz.\nTo change any of it,| pick the action on the Keys & help page, click Add an "
     L"input, and move the stick that way or press a button.",
     nullptr, L"joystick", kIdCount, L"Config\tJoystick / gamepad"},
    {kJoyPanX, kInput, Kind::Dropdown, 0xE72A, L"Joystick / gamepad", L"Pan left / right",
     L"The axis that pans the view sideways.",
     L"Positive pans the view to the right: the image's right part comes in. With B or J open it moves the "
     L"panel's handle across instead, with H the end opposite the push comes in (positive: the black point right). How far the axis is pushed is how fast it goes. Reversed turns it "
     L"the other way; None leaves the action off. With "
     L"the list open, push the device the positive way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"joystick-pan-x", kJoyOn},
    {kJoyPanY, kInput, Kind::Dropdown, 0xE74B, L"Joystick / gamepad", L"Pan up / down",
     L"The axis that pans the view up and down.",
     L"Positive pans the view down: the image's lower part comes in. With B or J open it moves the panel's "
     L"handle up or down instead, with H the shadows and highlights together (negative: up). How far the axis is pushed is how fast it goes. Reversed turns it "
     L"the other way; None leaves the action off. With "
     L"the list open, push the device the positive way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"joystick-pan-y", kJoyOn},
    {kJoyZoom, kInput, Kind::Dropdown, 0xE71E, L"Joystick / gamepad", L"Zoom",
     L"The axis that zooms in and out, at the window's centre.",
     L"Positive zooms in. Not while the brightness, levels or colour panel (B, H, J) is open: the controls are "
     L"the panel's alone then. How far the axis is pushed is how fast "
     L"it goes. Reversed turns it the other way; None leaves the action off. With "
     L"the list open, push the device the positive way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"joystick-zoom", kJoyOn},
    {kJoyHandleX, kInput, Kind::Dropdown, 0xE72A, L"Joystick / gamepad", L"Pan left / right, second axis",
     L"A second axis added to Pan left / right.",
     L"It pans the view as Pan left / right does, the two added up; with B or J open it moves the panel's handle "
     L"across with it (with H open: the mid handle across, positive darker midtones). Positive goes right. "
     L"How far the axis is pushed is how fast it goes. "
     L"Reversed turns it the other way; None leaves the action off. With the list open, push the device the "
     L"positive way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"joystick-handle-x", kJoyOn},
    {kJoyHandleY, kInput, Kind::Dropdown, 0xE74B, L"Joystick / gamepad", L"Pan up / down, second axis",
     L"A second axis added to Pan up / down.",
     L"It pans the view as Pan up / down does, the two added up; with B or J open it moves the panel's handle up or "
     L"down with it (with H open: the midtone contrast, negative more). Positive goes down. How far the axis is pushed is how fast it goes. "
     L"Reversed turns it the other way; None leaves the action off. With the list open, push the device the "
     L"positive way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"joystick-handle-y", kJoyOn},
    {kJoyHue, kInput, Kind::Dropdown, 0xE790, L"Joystick / gamepad", L"Hue (J panel)",
     L"The axis that turns the hue round the J panel's ring.",
     L"Positive turns it clockwise. Only while the colour panel (J) is open; with the tone levels (H) it turns the "
     L"curve (positive: clockwise, the shadows up and the highlights down). How far the axis is "
     L"pushed is how fast it goes. Reversed turns it the other way; None leaves the action off. With "
     L"the list open, push the device the positive way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"joystick-hue", kJoyOn},
    {kJoySat, kInput, Kind::Dropdown, 0xE706, L"Joystick / gamepad", L"Saturation (J panel)",
     L"The axis that makes colours more saturated or grayer.",
     L"Positive raises the saturation. Only while the colour panel (J) is open; with the tone levels (H) it draws "
     L"both ends in about the mid handle (negative: out). How far the axis "
     L"is pushed is how fast it goes. Reversed turns it the other way; None leaves the action off. With "
     L"the list open, push the device the positive way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"joystick-saturation", kJoyOn},
    {kJoyBrowse, kInput, Kind::Dropdown, 0xE8B9, L"Joystick / gamepad", L"Next / previous image",
     L"The axis that steps through the folder's images.",
     L"Positive goes to the next image. Pushed, it steps once, as a key does; held, it goes on, the faster the further "
     L"it is pushed (about 2 to 20 images a second), through the folder's list as Down and Up do, and the image is "
     L"opened when the axis is let go. Not while a colour panel (B, H, J) is open. Reversed turns it the other "
     L"way; None leaves the action off. With the list open, push the device the positive way: the axis it moves is "
     L"marked, and Enter takes it.",
     nullptr, L"joystick-browse", kJoyOn},
    {kJoyFrames, kInput, Kind::Dropdown, 0xE786, L"Joystick / gamepad", L"Next / previous frame",
     L"The axis that steps through an animation's frames or a multi-page file's pages.",
     L"Positive goes to the next frame (a playing animation pauses) or page. Pushed, it steps once, as Period does; "
     L"held, it goes on, the faster the further it is pushed (about 2 to 30 frames a second), each frame shown before "
     L"the next. Not while a colour panel (B, H, J) is open. Reversed turns it the other way; None leaves the "
     L"action off. With the list open, push the device the positive way: the axis it moves is marked, and Enter "
     L"takes it.",
     nullptr, L"joystick-frames", kJoyOn},
    {kJoyMap, kInput, Kind::Dropdown, 0xE771, L"Joystick / gamepad", L"Colour map variation",
     L"The axis that varies the colour map a gray image is shown with, as the colour bar dragged with the right button.",
     L"Positive goes as the bar dragged to the right: Gray and Inferno lighter (a gamma), Viridis's hues further apart, "
     L"the Log helix turning faster. It stops a moment where the map is as it is. Only on a gray image or a channel "
     L"shown alone, and not while a colour panel (B, H, J) is open. How far the axis is pushed is how fast it goes. "
     L"Reversed turns it the other way; None leaves the action off. With the list open, push the device the positive "
     L"way: the axis it moves is marked, and Enter takes it.",
     nullptr, L"joystick-colormap", kJoyOn},
    {kJoySpeed, kInput, Kind::Slider, 0xEC4A, L"Joystick / gamepad", L"Speed",
     L"How fast every action goes at full deflection.",
     L"100 %| at a full push: about 1600 pixels, two doublings of the zoom, half a turn of the hue, 20 images or 30 "
     L"frames a second.\nA light touch| goes much slower: the speed grows with the square of how far an axis is pushed.",
     nullptr, L"joystick-speed", kJoyOn},
    {kJoyDead, kInput, Kind::Slider, 0xE769, L"Joystick / gamepad", L"Dead zone",
     L"How far an axis may be off its centre and still be at rest.",
     L"A stick let go rests a little off its centre.\nRaise it| when the view creeps with the sticks let go.\nLower "
     L"it| for a lighter touch. The bars under Use a joystick or gamepad show it shaded about their centres.",
     nullptr, L"joystick-dead-zone", kJoyOn},

    {kColorMgmt, kColour, Kind::Toggle, 0xE790, L"Colour management", L"Colour management",
     L"Show images in their true colours on this monitor, from their colour profiles.",
     L"On:| as Photoshop or a browser does, each image's colour profile is converted to the monitor's. A wide-gamut "
     L"photo looks right on any monitor, and an sRGB one is not oversaturated on a wide-gamut screen.\nOff:| the "
     L"values go to the monitor as they are stored.",
     nullptr, L"color-management", kIdCount, L"Config\tColour management (the monitor's profile)"},
    {kMonitor, kColour, Kind::Dropdown, 0xE7F4, L"Colour management", L"Monitor colours",
     L"Which colours the monitor shows: what images are converted to.",
     L"As Windows has it:| the profile set for the monitor in Windows, the best choice after a calibration.\nWhat the monitor "
     L"says:| the red, green and blue it reports itself, for a wide-gamut screen Windows has no profile for, where "
     L"colours look too strong.\nsRGB, Display P3, Adobe RGB:| when the monitor is set to that mode in its own "
     L"menu.\nIn HDR| or with Windows' automatic colour management Windows converts: there this only says how far beyond "
     L"sRGB pictures in such colours may go, as Windows has it: as far as the monitor says it can.",
     nullptr, L"display-colors", kColorMgmt},
    {kProfile, kColour, Kind::Path, 0xE8A5, L"Colour management", L"Monitor profile",
     L"An ICC profile of the monitor, used instead of the setting above.",
     L"Leave it empty| for the monitor colours chosen above.\nPick an .icc or .icm file| when you have one Windows does not "
     L"know about: from the monitor's maker, or made by a calibration.",
     nullptr, L"display-profile", kColorMgmt},
    {kGamut, kColour, Kind::Segments, 0xE790, L"Colour management", L"Colours beyond the monitor",
     L"What becomes of colours the monitor cannot show, in HDR and wide-gamut pictures.",
     L"Fit:| they are brought in softly, with the colours near them, so a petal or a sunset keeps its shades and its "
     L"hue.\nClip:| each stops at the nearest edge, as most programs do: the rest is a touch more vivid, but strong colours run "
     L"together.\nPictures whose colours all fit| look the same either way, and so do HDR pictures on an HDR screen.",
     nullptr, L"out-of-gamut", kIdCount},
    {kAutoStretch, kColour, Kind::Segments, 0xE9D2, L"Gray images", L"Auto stretch",
     L"How Auto stretch spreads a gray image's values over the screen.",
     L"STF:| the screen transfer function of astronomy programs, for linear data: the background dark and the faint "
     L"detail lifted.\nMin .. max:| the darkest value black, the lightest white.\nThe key| turns the stretch on and "
     L"off while you view. Only the view changes, never the file.",
     L"View › Colour map › Auto", L"auto-stretch", kIdCount, L"View/Colour map\tAuto stretch"},
    {kLevelsClip, kColour, Kind::Segments, 0xE9D2, L"Tone levels", L"Auto button",
     L"How much of the image the tone levels' Auto lets go to black, and as much to white.",
     L"0.1 %:| keeps nearly every tone.\n0.5 %:| gives more contrast.\nOf the selected region| when there is one. A "
     L"right-click on Auto steps through the three.\nUnlike Auto stretch| this is an adjustment, kept with the file.",
     L"Tone levels › Auto · right-click", L"levels-auto-clip", kIdCount},
    {kFitsColor, kColour, Kind::Toggle, 0xE9D2, L"Colour FITS", L"Open with auto colour",
     L"Open a colour FITS picture with its auto colour, as a gray one opens stretched.",
     L"A colour FITS picture (a debayered frame, or red, green and blue planes) holds linear values: as stored it is "
     L"dark, its sky often green.\nOn:| it opens with what Auto colour gives it: each colour's sky brought to the same "
     L"gray, the faint detail lifted. This is an adjustment, not a stretch: Undo takes it off, and the file stays as "
     L"it is unless you save it.\nOff:| it opens as stored.",
     nullptr, L"fits-auto-color", kIdCount, L"Adjust\tAuto colour on open (colour FITS)"},

    {kRawDevelop, kRaw, Kind::Toggle, 0xE91B, L"Developing", L"Develop RAW files",
     L"Develop the sensor data. Off: show the camera's own preview picture, much faster.",
     L"On:| Deneb develops the sensor data: slower, but at its full bit depth, for pixel values and "
     L"adjustments.\nOff:| the picture the camera put in the file, at once.\nFor one file,| Redevelop RAW in the View "
     L"menu develops it without changing this.",
     nullptr, L"raw-develop", kIdCount, L"Config\tDevelop RAW (off: the camera's embedded picture)"},
    {kCameraColor, kRaw, Kind::Toggle, 0xE771, L"Developing", L"Camera colour",
     L"Match a developed RAW's colour and tone to the camera's own picture.",
     L"On:| the colour and tone of the picture the camera made, as you saw it on the camera's screen.\nOff:| LibRaw's "
     L"own colour, often flatter.",
     nullptr, L"camera-color", kRawDevelop, L"Config\tCamera colour for RAW (matched to its own picture)"},
    {kLens, kRaw, Kind::Toggle, 0xE93C, L"Developing", L"Lens correction",
     L"Straighten the lens's distortion as the camera does in its own picture.",
     L"On:| with the correction the camera wrote into the file: Sony, Fujifilm, Nikon Z, Panasonic, Leica, Canon CR3, "
     L"and DNGs that carry one.\nOff:| the picture as the lens drew it on the sensor.\nThe lens icon| on the status "
     L"panel shows whether a RAW was corrected.",
     L"View › Lens correction", L"lens-correction", kRawDevelop, L"View\tLens correction (camera RAW)"},

    {kConfirmDelete, kFiles, Kind::Toggle, 0xE74D, L"Files", L"Ask before deleting",
     L"Delete asks first. The file goes to the Recycle Bin either way.",
     L"Off:| the file goes at once, and the next image takes its place. It can still be restored from the Recycle Bin.",
     nullptr, L"confirm-delete", kIdCount, L"Config\tAsk before deleting"},
    {kEditor, kFiles, Kind::Path, 0xE70F, L"Files", L"External editor",
     L"The program an image is handed to (Photoshop, GIMP …).",
     L"It gets the file as it is on disk: a crop or adjustment not saved yet is not in it.\nEmpty:| Deneb asks for the "
     L"program the first time.",
     L"File › Open in external editor", L"editor", kIdCount, L"File\tOpen in external editor"},
    {kQuality, kFiles, Kind::Slider, 0xE734, L"Saving", L"JPEG, WebP and JPEG XL quality",
     L"The quality Save and Save as write JPEG, WebP and lossy JPEG XL files at.",
     L"90:| looks the same as the original for nearly every photo.\n75 to 85:| saves space, with little to see.\n95 to "
     L"100:| for archiving.\nPNG, TIFF, JPH and BMP| have no quality: they keep every value (a BMP 8-bit). Save as can change it for one "
     L"file.",
     L"Save as › Quality", L"save-quality", kIdCount},
    {kSaveXmp, kFiles, Kind::Toggle, 0xE8A5, L"Saving", L"Keep colour edits in XMP",
     L"Save as keeps a colour adjustment beside the pixels instead of in them.",
     L"On:| an adjustment of the whole image goes into the new file's XMP and the pixels stay as they were. Deneb and "
     L"Lightroom show it adjusted, and it can be changed or taken off later.\nOff:| it is applied to the pixels.\nSave "
     L"as| can change it for one file.",
     L"Save as › Colour adjustment", L"save-as-xmp", kIdCount},
    {kBadge, kFiles, Kind::Toggle, 0xE946, L"Explorer", L"Explorer badge",
     L"Mark images that have EXIF or point tags on their icons in Explorer.",
     L"On:| the info sign on images with EXIF, with a + when they have point tags, in every view, small icons and Details "
     L"too.\nWindows asks| for administrator rights when you apply it.\nExplorer shows the change| once it restarts: sign "
     L"out and in, or restart Windows.",
     nullptr, L"explorer-badge", kIdCount, L"Config\tExplorer badge (EXIF, point tags)"},
};

// The game controller settings: which kind an item is of, which action (k3dPanX .. k3dMap, kJoyPanX ..).
static_assert(k3dMap - k3dPanX + 1 == kActCount && kJoyMap - kJoyPanX + 1 == kActCount, "an axis choice for each action");
InputKind InputOf(Id id) { return id >= kJoyOn ? kInputJoystick : kInput3dMouse; }
uint32_t ActOf(Id id) { return uint32_t(id - (id >= kJoyOn ? kJoyPanX : k3dPanX)); }
// Upscaling is not there when it was left out in the setup (UpscalerInstalled): its card, its step and the links to them.
bool Here(int id) { return (id != kUpscale && id != kUpscaleKey && id != kUpscaleAuto) || UpscalerInstalled(); }
bool IsAxisChoice(int id) { return id >= 0 && id < kIdCount && kItems[id].page == kInput && kItems[id].kind == Kind::Dropdown; }
// The cards that show a kind's device live, its axes moving under the switch: the kind, or -1.
int MeterOf(int id) { return id == k3dOn ? kInput3dMouse : id == kJoyOn ? kInputJoystick : -1; }

// Each kind's device as it is now: the one that moved last, else the first plugged in. Read here whether Deneb uses
// the kind or not (this window is in front, so no Deneb window takes the device meanwhile).
struct Live {
    HANDLE device = nullptr;
    std::wstring name;
    uint32_t axes = 0;  // the axes it has (bit i: InputAxis i + 1)
    float axis[kInputAxes] = {};
    int count = 0;      // of this kind plugged in
    bool moved = false; // an axis past the dead zone since it was found
};
Controllers gControllers;
Live gLive[kInputKinds];
// A test's device (WM_APP + 15, as Deneb takes it): one for each kind, every axis of a 3D mouse.
constexpr uintptr_t kTestDevice = 0xDE7E0;
bool IsTestDevice(HANDLE h) { return uintptr_t(h) - kTestDevice < kInputKinds; }

// A slider's range and step, and its value as shown.
struct SliderRange {
    int lo, hi, step;
};
SliderRange RangeOf(int id)
{
    switch (id) {
    case k3dSpeed: case kJoySpeed: return {10, 400, 10};
    case k3dDead: case kJoyDead: return {0, 50, 1};
    case kThumbSpacing: return {60, 200, 5};
    default: return {1, 100, 1};
    }
}
std::wstring SliderText(int id, int v)
{
    const bool percent = id == k3dSpeed || id == kJoySpeed || id == k3dDead || id == kJoyDead || id == kThumbSpacing;
    return std::to_wstring(v) + (percent ? L" %" : L"");
}

// A fixed window size as a choice's value (above the WindowSize ones: a side is 100 at least).
int FixedSize(int w, int h) { return w << 16 | h; }

int Get(Id id, const State& st)
{
    const Settings& s = st.s;
    switch (id) {
    case kThreads: return s.maxThreads;
    case kSaveAtOnce: return int(s.saveAtOnce);
    case kGpu: return s.gpuDecode;
    case kIgpu: return s.igpu;
    case kGpuBusy: return int(s.gpuBusyPercent);
    case kVram: return int(s.vramBudgetMB);
    case kRam: return int(s.ramBudgetMB);
    case kBackground: return int(s.background);
    case kFilter: return int(s.filter);
    case kZoomIn: return int(s.zoomIn);
    case kSmooth: return int(s.smoothFilter);
    case kUpscale: return int(s.upscale);
    case kUpscaleKey: return int(s.upscaleKey);
    case kUpscaleAuto: return int(s.upscaleAuto);
    case kStatus: return s.statusPanel;
    case kStatusStyle: return int(s.statusStyle);
    case kPointer: return s.pointerValue;
    case kInfo: return s.info;
    case kDebug: return s.debugInfo;
    case kToolBar: return int(s.toolBar);
    case kAdjustStyle: return int(s.adjustStyle);
    case kPointTags: return s.pointTags;
    case kBarEdge: return int(s.toolBarEdge);
    case kFileEdge: return int(s.fileSlider);
    case kFrameEdge: return int(s.frameSlider);
    case kThumbSpacing: return int(s.thumbSpacing);
    case kSliderHover: return s.sliderHover;
    case kInfoHover: return s.infoHover;
    case kRButton: return st.rbutton == L"Menu";
    case kWheel: return int(std::lround(s.wheelStep * 1000));
    case kRememberPos: return s.rememberPosition;
    case kWindowSize: return s.windowSize == WindowSize::Fixed ? FixedSize(s.windowW, s.windowH) : int(s.windowSize);
    case kFitUpscale: return s.fitUpscale;
    case kTitleBar: return s.titleBar;
    case kNavigator: return s.navigator;
    case kNavCorner: return int(s.navigatorCorner);
    case kContinuous: return s.continuous;
    case kNextFrame: return int(s.nextFrame);
    case kResizeOnNext: return s.resizeOnNext;
    case kFullScreen: return s.openFullScreen;
    case kLoopFolder: return s.loopFolder;
    case k3dOn: case kJoyOn: return s.input[InputOf(id)].on;
    case k3dPanX: case k3dPanY: case k3dZoom: case k3dHandleX: case k3dHandleY: case k3dHue: case k3dSat: case k3dBrowse:
    case k3dFrames: case k3dMap: case kJoyPanX: case kJoyPanY: case kJoyZoom: case kJoyHandleX: case kJoyHandleY:
    case kJoyHue: case kJoySat: case kJoyBrowse: case kJoyFrames: case kJoyMap: {
        const AxisBind& b = s.input[InputOf(id)].act[ActOf(id)];
        return int(b.axis) * 2 + (b.invert ? 1 : 0);
    }
    case k3dSpeed: case kJoySpeed: return int(s.input[InputOf(id)].speed);
    case k3dDead: case kJoyDead: return int(s.input[InputOf(id)].deadZone);
    case kColorMgmt: return s.colorManagement;
    case kMonitor: return int(s.monitorColors);
    case kGamut: return s.fitGamut;
    case kAutoStretch: return s.stretchStf;
    case kLevelsClip: return int(std::lround(s.levelsAutoClip * 100));
    case kFitsColor: return s.fitsAutoColor;
    case kRawDevelop: return s.rawDevelop;
    case kCameraColor: return s.cameraColor;
    case kLens: return s.lensCorrection;
    case kConfirmDelete: return s.confirmDelete;
    case kQuality: return int(s.saveQuality);
    case kSaveXmp: return s.saveAsXmp;
    case kBadge: return st.badge;
    default: return 0;
    }
}

double gCustomWheel = 0;   // a wheel factor Deneb.ini had that is not among the choices (kept as a choice of its own)
int gCustomWheelKey = -1;  // its Get(kWheel)

void Set(Id id, State& st, int v)
{
    Settings& s = st.s;
    switch (id) {
    case kThreads: s.maxThreads = v; break;
    case kSaveAtOnce: s.saveAtOnce = uint32_t(std::clamp(v, 1, 4)); break;
    case kGpu: s.gpuDecode = v != 0; break;
    case kIgpu: s.igpu = v != 0; break;
    case kGpuBusy: s.gpuBusyPercent = uint32_t(v); break;
    case kVram: s.vramBudgetMB = uint32_t(v); break;
    case kRam: s.ramBudgetMB = uint32_t(v); break;
    case kBackground: s.background = Background(v); break;
    case kFilter: s.filter = ZoomFilter(v); break;
    case kZoomIn: s.zoomIn = ZoomIn(v); break;
    case kSmooth: s.smoothFilter = ZoomFilter(v); break;
    case kUpscale: s.upscale = UpscaleMode(std::clamp(v, 0, 2)); break;
    case kUpscaleKey: s.upscaleKey = v ? kUpscaleDetailed : kUpscaleFast; break;
    case kUpscaleAuto: s.upscaleAuto = v ? kUpscaleDetailed : kUpscaleFast; break;
    case kStatus: s.statusPanel = v != 0; break;
    case kStatusStyle: s.statusStyle = v ? StatusStyle::Island : StatusStyle::Bar; break;
    case kPointer: s.pointerValue = v != 0; break;
    case kInfo: s.info = v != 0; break;
    case kDebug: s.debugInfo = v != 0; break;
    case kToolBar: s.toolBar = ToolBarMode(std::clamp(v, 0, 2)); break;
    case kAdjustStyle: s.adjustStyle = v ? AdjustStyle::Classic : AdjustStyle::Pads; break;
    case kPointTags: s.pointTags = v != 0; break;
    case kBarEdge: s.toolBarEdge = Edge(std::clamp(v, 0, 3)); break;
    case kFileEdge: s.fileSlider = Edge(std::clamp(v, 0, 3)); break;
    case kFrameEdge: s.frameSlider = Edge(std::clamp(v, 0, 3)); break;
    case kThumbSpacing: s.thumbSpacing = uint32_t(std::clamp(v, 60, 200)); break;
    case kSliderHover: s.sliderHover = v != 0; break;
    case kInfoHover: s.infoHover = v != 0; break;
    case kRButton: st.rbutton = v ? L"Menu" : L"ROI"; break;
    case kWheel: s.wheelStep = v == gCustomWheelKey ? gCustomWheel : v / 1000.0; break;
    case kRememberPos: s.rememberPosition = v != 0; break;
    case kWindowSize:
        s.windowSize = v > int(WindowSize::Fixed) ? WindowSize::Fixed : WindowSize(v);
        if (s.windowSize == WindowSize::Fixed) {
            s.windowW = v >> 16;
            s.windowH = v & 0xFFFF;
        }
        break;
    case kFitUpscale: s.fitUpscale = v != 0; break;
    case kTitleBar: s.titleBar = v != 0; break;
    case kNavigator: s.navigator = v != 0; break;
    case kNavCorner: s.navigatorCorner = Corner(std::clamp(v, 0, 3)); break;
    case kContinuous: s.continuous = v != 0; break;
    case kNextFrame: s.nextFrame = Edge(std::clamp(v, 0, 3)); break;
    case kResizeOnNext: s.resizeOnNext = v != 0; break;
    case kFullScreen: s.openFullScreen = v != 0; break;
    case kLoopFolder: s.loopFolder = v != 0; break;
    case k3dOn: case kJoyOn: s.input[InputOf(id)].on = v != 0; break;
    case k3dPanX: case k3dPanY: case k3dZoom: case k3dHandleX: case k3dHandleY: case k3dHue: case k3dSat: case k3dBrowse:
    case k3dFrames: case k3dMap: case kJoyPanX: case kJoyPanY: case kJoyZoom: case kJoyHandleX: case kJoyHandleY:
    case kJoyHue: case kJoySat: case kJoyBrowse: case kJoyFrames: case kJoyMap:
        s.input[InputOf(id)].act[ActOf(id)] = {InputAxis(std::clamp(v / 2, 0, int(kInputAxes))), v >= 2 && (v & 1)};
        break;
    case k3dSpeed: case kJoySpeed: s.input[InputOf(id)].speed = uint32_t(std::clamp(v, 10, 400)); break;
    case k3dDead: case kJoyDead: s.input[InputOf(id)].deadZone = uint32_t(std::clamp(v, 0, 50)); break;
    case kColorMgmt: s.colorManagement = v != 0; break;
    case kMonitor: s.monitorColors = MonitorColors(std::clamp(v, 0, 4)); break;
    case kGamut: s.fitGamut = v != 0; break;
    case kAutoStretch: s.stretchStf = v != 0; break;
    case kLevelsClip: s.levelsAutoClip = std::clamp(v, 1, 500) / 100.0; break;
    case kFitsColor: s.fitsAutoColor = v != 0; break;
    case kRawDevelop: s.rawDevelop = v != 0; break;
    case kCameraColor: s.cameraColor = v != 0; break;
    case kLens: s.lensCorrection = v != 0; break;
    case kConfirmDelete: s.confirmDelete = v != 0; break;
    case kQuality: s.saveQuality = uint32_t(v); break;
    case kSaveXmp: s.saveAsXmp = v != 0; break;
    case kBadge: st.badge = v != 0; break;
    default: break;
    }
}

const std::wstring* Str(Id id, const State& st) { return id == kEditor ? &st.editor : id == kProfile ? &st.profile : nullptr; }
std::wstring* Str(Id id, State& st) { return id == kEditor ? &st.editor : id == kProfile ? &st.profile : nullptr; }

bool Same(Id id, const State& a, const State& b)
{
    if (const std::wstring* s = Str(id, a)) return *s == *Str(id, b);
    return Get(id, a) == Get(id, b);
}

bool Changed(int id) { return !Same(Id(id), g.now, g.was); }
bool NotDefault(int id) { return !Same(Id(id), g.now, g.def); }
bool KeyChanged(const KeyItem& k) { return k.now != k.was; }

int Pending()
{
    int n = 0;
    for (int id = 0; id < kIdCount; ++id) n += Changed(id);
    for (const KeyItem& k : g.keys) n += KeyChanged(k);
    for (const TypeItem& t : g.types) n += t.now != t.was;
    return n;
}

// Running from the Microsoft Store package: Windows lists Deneb for its types from the package's manifest, so nothing is
// linked from here, nor the Explorer badge set.
const bool gPackaged = IsPackaged();

std::wstring DenebExe() { return ExeDir() + L"\\Deneb.exe"; }

bool HaveDeneb() { return GetFileAttributesW(DenebExe().c_str()) != INVALID_FILE_ATTRIBUTES; }

// Off while the setting it needs is off (the GPU busy mark without the GPU codec, camera colour without developing).
bool Disabled(int id)
{
    if (id == kBadge) return gPackaged || !HaveDeneb();
    if (id == kUpscaleAuto) return Get(kUpscale, g.now) != int(UpscaleMode::Auto);
    return kItems[id].needs != kIdCount && !Get(kItems[id].needs, g.now);
}

int Hw()
{
    static const int hw = std::max(1, int(HardwareThreads()));
    return hw;
}

// The threads a max-threads value comes to on this PC.
int ThreadsUsed(int maxThreads) { return maxThreads <= 0 ? std::max(1, Hw() + maxThreads) : std::min(maxThreads, Hw()); }

struct Opt {
    int value;
    std::wstring label, desc;
    uint32_t color = 0;  // a swatch's
};
std::vector<Opt> gOpts[kIdCount];
int gBusyLast = 70;  // the GPU busy mark it comes back with when it is turned on again

int OptIndex(int id, int v)
{
    for (size_t i = 0; i < gOpts[id].size(); ++i)
        if (gOpts[id][i].value == v) return int(i);
    return -1;
}

std::wstring ValueText(int id, const State& st)
{
    if (const std::wstring* s = Str(Id(id), st))
        return !s->empty() ? *s : id == kProfile ? L"empty (the monitor colours chosen above)" : L"empty (Deneb asks the first time)";
    const int v = Get(Id(id), st);
    switch (kItems[id].kind) {
    case Kind::Toggle: return v ? L"On" : L"Off";
    case Kind::GpuBusy: return v ? std::to_wstring(v) + L" %" : L"Off";
    case Kind::Threads: return v == 0 ? L"All threads" : v < 0 ? L"All but " + std::to_wstring(-v) : std::to_wstring(v) + L" threads";
    case Kind::Stepper: return MemorySizeText(uint64_t(v) << 20);
    case Kind::Slider: return SliderText(id, v);
    default: {
        const int i = OptIndex(id, v);
        return i >= 0 ? gOpts[id][size_t(i)].label : std::to_wstring(v);
    }
    }
}

std::wstring NeedText(int id)
{
    if (id == kBadge) return Disabled(id) ? L"Needs the installed Deneb (DenebSetup), not the Microsoft Store's." : L"";
    if (id == kUpscaleAuto) return Disabled(id) ? L"Works while “Upscaling” is Automatic." : L"";
    return Disabled(id) ? L"Works while “" + std::wstring(kItems[kItems[id].needs].title) + L"” is on." : std::wstring();
}

std::wstring WhereText(int id)
{
    const Item& it = kItems[id];
    std::wstring s = it.where ? L"In Deneb: " + std::wstring(it.where) + L"     " : std::wstring();
    if (id == kRButton) return s + L"deneb_keys.ini: [Mouse] RButton";
    if (id == kEditor) return s + L"Deneb.ini: [External] editor";
    if (id == kBadge) return L"Deneb.exe --explorer-badge on | off";
    return s + L"Deneb.ini: " + it.ini;
}

std::array<std::wstring, 2> ThreadModes()
{
    const int used = ThreadsUsed(g.now.s.maxThreads), free = Hw() - used;
    return {free ? L"Leave " + std::to_wstring(free) + L" free" : std::wstring(L"Use all of them"), L"Exactly " + std::to_wstring(used)};
}

void BuildOptions()
{
    static const wchar_t* const kBg[] = {L"Dark", L"Black", L"Gray", L"White"};
    for (uint32_t i = 0; i < 4; ++i) gOpts[kBackground].push_back({int(i), kBg[i], L"", BackgroundColor(Background(i)) & 0xFFFFFF});
    gOpts[kFilter] = {
        {int(ZoomFilter::CatmullRom), L"Catmull-Rom", L"Sharp and clean (default)"},
        {int(ZoomFilter::Mitchell), L"Mitchell", L"Softer, with fewer halos"},
        {int(ZoomFilter::Bicubic), L"Bicubic", L"Crisper than Catmull-Rom"},
        {int(ZoomFilter::Lanczos), L"Lanczos", L"The sharpest; may ring at hard edges"},
        {int(ZoomFilter::Linear), L"Linear", L"Soft and simple"},
        {int(ZoomFilter::Nearest), L"Nearest neighbour", L"No smoothing: every pixel as it is"},
    };
    static const wchar_t* const kZoomInHint[kZoomInCount] = {L"Each pixel outlined, its value on it", L"Each pixel outlined",
        L"The pixels as they are", L"Blended, soft", L"Blended with the filter below", L"Drawn finer by a neural network"};
    for (uint32_t i = 0; i < kZoomInCount; ++i)
        if (ZoomIn(i) != ZoomIn::Upscaled || UpscalerInstalled()) gOpts[kZoomIn].push_back({int(i), ZoomInLabel(ZoomIn(i)), kZoomInHint[i]});
    gOpts[kSmooth] = {
        {int(ZoomFilter::Mitchell), L"Mitchell", L"The softest, almost without halos"},
        {int(ZoomFilter::CatmullRom), L"Catmull-Rom", L"Sharp and clean (default)"},
        {int(ZoomFilter::Bicubic), L"Bicubic", L"Crisper, thin halos"},
        {int(ZoomFilter::Lanczos), L"Lanczos", L"The finest detail; may ring at hard edges"},
    };
    gOpts[kRButton] = {{0, L"Select a region"}, {1, L"Open the menu"}};
    for (const int id : {int(kBarEdge), int(kFileEdge), int(kFrameEdge)})
        gOpts[id] = {{int(Edge::Left), L"Left"}, {int(Edge::Right), L"Right"}, {int(Edge::Top), L"Top"}, {int(Edge::Bottom), L"Bottom"}};
    static const wchar_t* const kAxisHint[2][kInputAxes] = {
        {L"push sideways", L"push forward / back", L"push down / pull up", L"tilt forward / back", L"tilt sideways", L"twist",
         L"", L"", L""},
        {L"stick across", L"stick up / down", L"triggers, or a second stick", L"right stick across", L"right stick up / down",
         L"twist, or a second stick", L"throttle", L"", L""},
    };
    for (int id = k3dPanX; id <= kJoyMap; ++id) {
        if (id > k3dMap && id < kJoyPanX) continue;
        const int kind = InputOf(Id(id));
        gOpts[id].push_back({0, L"None"});
        for (uint32_t a = 1; a <= kInputAxes; ++a)
            for (int rev = 0; rev < 2; ++rev) {
                std::wstring label = InputAxisName(InputAxis(a));
                if (rev) label += L" reversed";
                if (*kAxisHint[kind][a - 1]) label += L" · " + std::wstring(kAxisHint[kind][a - 1]);
                gOpts[id].push_back({int(a * 2 + rev), label});
            }
    }
    gOpts[kWheel] = {
        {0, L"Zoom levels", L"100, 150, 200, 300 % … (default)"},
        {2000, L"×2 per notch", L"Big steps"},
        {1250, L"×1.25 per notch", L"Medium steps"},
        {1100, L"×1.1 per notch", L"Small steps"},
    };
    if (const int wk = Get(kWheel, g.was); OptIndex(kWheel, wk) < 0) {  // a factor typed into Deneb.ini: kept, as the last choice
        gCustomWheel = g.was.s.wheelStep;
        gCustomWheelKey = wk;
        wchar_t text[64];
        swprintf(text, std::size(text), L"×%.4g per notch", gCustomWheel);
        gOpts[kWheel].push_back({wk, text, L"As Deneb.ini has it"});
    }
    gOpts[kWindowSize] = {
        {int(WindowSize::Image), L"Fitted to the image", L"100 %, or smaller to fit the screen (default)"},
        {int(WindowSize::Last), L"As the last window was", L"Its size when it closed"},
    };
    static constexpr int kSizes[][2] = {{1024, 768}, {1280, 800}, {1600, 900}, {1920, 1080}, {2560, 1440}};
    const auto fixedSize = [](int w, int h, const wchar_t* hint) {
        gOpts[kWindowSize].push_back({FixedSize(w, h), std::to_wstring(w) + L" × " + std::to_wstring(h), hint});
    };
    for (const auto& z : kSizes) fixedSize(z[0], z[1], L"Always");
    if (OptIndex(kWindowSize, Get(kWindowSize, g.was)) < 0) fixedSize(g.was.s.windowW, g.was.s.windowH, L"As Deneb.ini has it");
    gOpts[kNavCorner] = {{int(Corner::TopLeft), L"Top left"}, {int(Corner::TopRight), L"Top right"},
                         {int(Corner::BottomLeft), L"Bottom left"}, {int(Corner::BottomRight), L"Bottom right"}};
    gOpts[kNextFrame] = {{int(Edge::Bottom), L"Below"}, {int(Edge::Right), L"Right"}, {int(Edge::Top), L"Above"}, {int(Edge::Left), L"Left"}};
    gOpts[kSaveAtOnce] = {{1, L"1"}, {2, L"2"}, {3, L"3"}, {4, L"4"}};
    gOpts[kStatusStyle] = {{int(StatusStyle::Bar), L"Bar"}, {int(StatusStyle::Island), L"Island"}};
    gOpts[kUpscale] = {{int(UpscaleMode::Auto), L"Automatic"}, {int(UpscaleMode::Manual), L"Manual"}, {int(UpscaleMode::Off), L"Off"}};
    gOpts[kUpscaleKey] = gOpts[kUpscaleAuto] = {{int(kUpscaleFast), L"Fast"}, {int(kUpscaleDetailed), L"Detailed"}};
    gOpts[kToolBar] = {{int(ToolBarMode::On), L"Always"}, {int(ToolBarMode::Pointer), L"At the pointer"}, {int(ToolBarMode::Off), L"Never"}};
    gOpts[kAdjustStyle] = {{int(AdjustStyle::Pads), L"Pads"}, {int(AdjustStyle::Classic), L"Classic"}};
    gOpts[kMonitor] = {
        {int(MonitorColors::Windows), L"As Windows has it", L"The monitor's profile in Windows (default)"},
        {int(MonitorColors::Edid), L"What the monitor says", L"The colours it reports itself"},
        {int(MonitorColors::Srgb), L"sRGB", L"The standard of the web"},
        {int(MonitorColors::DisplayP3), L"Display P3", L"Newer laptops and phones"},
        {int(MonitorColors::AdobeRgb), L"Adobe RGB", L"Photo and print monitors"},
    };
    gOpts[kGamut] = {{1, L"Fit"}, {0, L"Clip"}};
    gOpts[kAutoStretch] = {{1, L"STF"}, {0, L"Min .. max"}};
    gOpts[kLevelsClip] = {{10, L"0.1 %"}, {20, L"0.2 %"}, {50, L"0.5 %"}};
    if (const int clip = Get(kLevelsClip, g.was); OptIndex(kLevelsClip, clip) < 0) {  // another share typed into Deneb.ini
        wchar_t text[32];
        swprintf(text, std::size(text), L"%g %%", clip / 100.0);
        gOpts[kLevelsClip].push_back({clip, text, L"As Deneb.ini has it"});
    }
    // Auto, the sizes up to four fifths of this PC's memory, the file's own size.
    const uint64_t physical = PhysicalMemoryBytes();
    gOpts[kRam].push_back({0, L"Auto (" + MemorySizeText(RamBudgetBytes(0, physical)) + L")", L"Two fifths of this PC's memory (default)"});
    for (uint32_t gb : kRamSizesGB) {
        if (physical && (uint64_t(gb) << 30) > physical / 5 * 4) break;
        gOpts[kRam].push_back({int(gb * 1024), std::to_wstring(gb) + L" GB"});
    }
    if (const int mb = Get(kRam, g.was); OptIndex(kRam, mb) < 0)
        gOpts[kRam].push_back({mb, MemorySizeText(uint64_t(mb) << 20), L"As Deneb.ini has it"});
    if (g.was.s.gpuBusyPercent) gBusyLast = int(g.was.s.gpuBusyPercent);
}

// ------------------------------------------------------------------------------------------------ reading, writing
int gCmdKey[kIdCount];  // each setting's action in g.keys (Item::cmd), -1 none

void AttachCommands()
{
    for (int id = 0; id < kIdCount; ++id) {
        const std::wstring cmd = kItems[id].cmd ? kItems[id].cmd : L"";
        const auto it = std::find_if(g.keys.begin(), g.keys.end(), [&](const KeyItem& k) { return !cmd.empty() && k.section + L"\t" + k.name == cmd; });
        gCmdKey[id] = it == g.keys.end() ? -1 : int(it - g.keys.begin());
    }
}

void LoadModel()
{
    g.was.s.Load();  // as Deneb reads it (a key missing from the file is added with its default)
    if (!UpscalerInstalled()) g.def.s.upscale = g.was.s.upscale, g.def.s.upscaleKey = g.was.s.upscaleKey, g.def.s.upscaleAuto = g.was.s.upscaleAuto;
    g.was.editor = IniValue(L"External", L"editor");
    g.was.profile = IniValue(L"View", L"display-profile");
    // deneb_keys.ini, created as Deneb creates it (its header) when it is not there yet.
    if (GetFileAttributesW(Keymap::FilePath().c_str()) == INVALID_FILE_ATTRIBUTES) {
        Keymap k;
        k.Load({});
    }
    const std::wstring rb = Keymap::Value(L"Mouse", L"RButton", L"ROI");
    g.was.rbutton = _wcsnicmp(rb.c_str(), L"Menu", 4) == 0 ? L"Menu" : L"ROI";
    g.was.badge = ExplorerBadgeOn();
    g.now = g.was;
    if (!LoadKeyList(g.keysError)) {
        g.keys.clear();
    } else {
        AttachAxisRows();
        AttachGuide();
    }
    AttachCommands();
}

// The Explorer badge as it is set here: Deneb.exe does it, asking for administrator rights (Windows' UAC). Then as it
// is: off again when that was refused.
void ApplyBadge()
{
    const std::wstring exe = DenebExe();
    SHELLEXECUTEINFOW se{sizeof(se)};
    se.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    se.lpFile = exe.c_str();
    se.lpParameters = g.now.badge ? L"--explorer-badge on --quiet" : L"--explorer-badge off --quiet";
    se.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&se) && se.hProcess) {
        WaitForSingleObject(se.hProcess, INFINITE);
        CloseHandle(se.hProcess);
    }
    const bool on = ExplorerBadgeOn();
    if (on != g.now.badge)
        MessageBoxW(GetActiveWindow(), L"The Explorer badge stays as it was: changing it needs administrator rights.", L"Deneb settings", MB_ICONWARNING);
    g.now.badge = on;
}

// Every changed value written, a key at a time (Apply and OK). Returns the keys written, as Deneb is told them:
// Deneb.ini's own, "editor", and "keys" for anything of deneb_keys.ini.
std::vector<std::wstring> SaveModel()
{
    std::vector<std::wstring> written;
    bool keys = false;
    const std::wstring& keysPath = Keymap::FilePath();
    for (int id = 0; id < kIdCount; ++id) {
        if (!Changed(id)) continue;
        if (id == kRButton) {
            WritePrivateProfileStringW(L"Mouse", L"RButton", g.now.rbutton.c_str(), keysPath.c_str());
            keys = true;
            continue;
        }
        if (id == kBadge) {
            ApplyBadge();
            continue;
        }
        if (id == kEditor) SetIniValue(L"External", L"editor", g.now.editor);
        else if (id == kProfile) SetIniValue(L"View", L"display-profile", g.now.profile);
        else g.now.s.Save(kItems[id].ini);
        written.push_back(kItems[id].ini);
    }
    g.was = g.now;
    for (KeyItem& k : g.keys)
        if (KeyChanged(k)) {
            WritePrivateProfileStringW(k.section.c_str(), k.name.c_str(), IniText(k.now).c_str(), keysPath.c_str());
            k.was = k.now;
            keys = true;
        }
    if (keys) written.push_back(L"keys");
    return written;
}

// The open Deneb windows told which keys were written (settings.h, kConfigChanged); how many took them. A window
// that uses another Deneb.ini (a portable Deneb elsewhere) leaves them, and one that does not answer within a second
// (hung) is left out.
int TellDeneb(const std::vector<std::wstring>& written, HWND from)
{
    if (written.empty()) return 0;
    std::wstring text = SettingsPath();
    for (const std::wstring& k : written) text += L"\n" + k;
    struct Told {
        COPYDATASTRUCT cd;
        HWND from;
        int n;
    } told{{kConfigChanged, DWORD(text.size() * sizeof(wchar_t)), text.data()}, from, 0};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            Told& t = *reinterpret_cast<Told*>(lp);
            wchar_t cls[64];
            DWORD_PTR took = 0;
            if (GetClassNameW(h, cls, int(std::size(cls))) && !wcscmp(cls, kViewerWindowClass) &&
                SendMessageTimeoutW(h, WM_COPYDATA, WPARAM(t.from), LPARAM(&t.cd), SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &took) && took)
                ++t.n;
            return TRUE;
        },
        LPARAM(&told));
    return told.n;
}

// ------------------------------------------------------------------------------------------------ file types
// Types are ticked here and linked on Apply; not in the Store package, nor without a Deneb.exe beside this program.
bool CanTick()
{
    static const bool can = !gPackaged && HaveDeneb();
    return can;
}

constexpr int kTypeGroupCount = int(std::size(kExtensionGroups)) + 1;  // and .gz

const wchar_t* TypeGroupName(int group) { return group < kTypeGroupCount - 1 ? kExtensionGroups[group].name : L"Compressed"; }

// The list, in kExtensions' order and groups, .gz last (Luciora's frames are .bmp.gz); nothing read yet.
void BuildTypes()
{
    int group = 0, left = kExtensionGroups[0].count;
    for (const wchar_t* const* e = kExtensions; *e; ++e) {
        while (left == 0 && group + 1 < kTypeGroupCount - 1) left = kExtensionGroups[++group].count;
        g.types.push_back({*e, group});
        --left;
    }
    g.types.push_back({L"gz", kTypeGroupCount - 1});
}

// Each type's state as Windows has it now. all: what is ticked follows it, changes not applied included (after Apply);
// otherwise only the types not changed here follow it (back from Windows' Default apps).
void ReadTypes(bool all)
{
    for (TypeItem& t : g.types) {
        t.st = QueryType(t.ext);
        if (gPackaged) t.st.deneb = t.st.deneb || t.st.app == L"Deneb";  // the package's own ProgID
        const bool linked = gPackaged ? t.st.deneb : t.st.linked || t.st.deneb;
        if (all || t.now == t.was) t.now = linked;
        t.was = linked;
    }
    g.typesRead = true;
}

// Apply and OK: the types ticked linked to the Deneb.exe beside this program, those unticked taken off it.
void ApplyTypes()
{
    std::vector<std::wstring> link, unlink;
    for (const TypeItem& t : g.types)
        if (t.now != t.was) (t.now ? link : unlink).push_back(t.ext);
    if (link.empty() && unlink.empty()) return;
    g.typesNote = LinkTypes(DenebExe(), link, unlink) ? L"" : L"Windows did not take every change; the types are shown as they are now.";
    RefreshThumbnailProvider();  // Explorer's thumbnails for the types Deneb now opens (where DenebThumb is set up)
    ReadTypes(true);
}

int TypesOpenedByDeneb()
{
    int n = 0;
    for (const TypeItem& t : g.types) n += t.st.deneb;
    return n;
}

// The types that are Deneb's but open in another app on a double-click, or where Windows asks which app.
std::vector<int> TypesElsewhere()
{
    std::vector<int> out;
    for (size_t i = 0; i < g.types.size(); ++i)
        if (const TypeItem& t = g.types[i]; (gPackaged || t.was) && !t.st.deneb) out.push_back(int(i));
    return out;
}

// A type's app is a link to Windows' Default apps, where the user can give the type to Deneb: where Deneb is listed for
// it there.
bool ChoosableApp(int i)
{
    const TypeItem& t = g.types[size_t(i)];
    return !t.st.deneb && (gPackaged || (t.was && t.now));
}

// ------------------------------------------------------------------------------------------------ colours, drawing
namespace col {
constexpr uint32_t side = 0x111219;        // the sidebar and the title bar
constexpr uint32_t bg = 0x16171E;          // the pages
constexpr uint32_t card = 0x1D1F28;
constexpr uint32_t cardHover = 0x22252F;
constexpr uint32_t stroke = 0x2A2D39;
constexpr uint32_t panel = 0x1A1B23;       // the key editor
constexpr uint32_t ctrl = 0x272A35;        // a control's face, the text boxes
constexpr uint32_t ctrlHover = 0x30333F;
constexpr uint32_t ctrlStroke = 0x3A3D4B;
constexpr uint32_t popup = 0x23252F;
constexpr uint32_t text = 0xECEEF5;
constexpr uint32_t text2 = 0xA2A7B8;
constexpr uint32_t text3 = 0x6C7184;
constexpr uint32_t accent = 0x7C9BFF;      // Deneb's star blue: links, marks, focus
constexpr uint32_t accentFill = 0x4D6CEB;  // filled: OK, a switch on, the chosen part
constexpr uint32_t accentHover = 0x5C79F0;
constexpr uint32_t accentSoft = 0x252C48;  // the chosen row, the page in the list
constexpr uint32_t navHover = 0x1C1E27;
constexpr uint32_t white = 0xFFFFFF;
constexpr uint32_t warn = 0xF0B45C;
constexpr uint32_t good = 0x6FD49A;
constexpr uint32_t keycap = 0x2E3140;
constexpr uint32_t keycapEdge = 0x1F2129;
constexpr uint32_t keycapStroke = 0x454A5C;
constexpr uint32_t thumb = 0x3B3E4D;
} // namespace col

COLORREF Gdi(uint32_t rgb) { return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }

D2D1_COLOR_F Col(uint32_t rgb, float a = 1)
{
    return {((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a};
}

uint32_t Mix(uint32_t a, uint32_t b, float t)
{
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        const float x = float((a >> sh) & 255), y = float((b >> sh) & 255);
        out |= uint32_t(std::lround(x + (y - x) * t)) << sh;
    }
    return out;
}

D2D1_RECT_F R(float x, float y, float w, float h) { return {x, y, x + w, y + h}; }
float Wd(const D2D1_RECT_F& r) { return r.right - r.left; }
float Ht(const D2D1_RECT_F& r) { return r.bottom - r.top; }
float Cx(const D2D1_RECT_F& r) { return (r.left + r.right) / 2; }
float Cy(const D2D1_RECT_F& r) { return (r.top + r.bottom) / 2; }
D2D1_RECT_F Inset(const D2D1_RECT_F& r, float dx, float dy) { return {r.left + dx, r.top + dy, r.right - dx, r.bottom - dy}; }
bool In(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
bool Empty(const D2D1_RECT_F& r) { return r.right <= r.left || r.bottom <= r.top; }

ID2D1Factory* gD2D;
IDWriteFactory* gDW;
ID2D1DCRenderTarget* gRT;      // one for every window: bound to the DC of the one painting
ID2D1SolidColorBrush* gBrush;
ID2D1SolidColorBrush* gLead;   // the bold leads' in a paragraph
ID2D1StrokeStyle* gDash;
ID2D1Bitmap* gLogo;
HBRUSH gEditBrush;
std::wstring gTextFont = L"Segoe UI", gTitleFont = L"Segoe UI", gIconFont = L"Segoe MDL2 Assets";

enum Fam { kFamText, kFamTitle, kFamIcon };

struct Fmt {
    float size;
    int weight, fam;
    IDWriteTextFormat* f;
    IDWriteInlineObject* dots;
};
std::vector<Fmt> gFormats;

bool HasFont(const wchar_t* family)
{
    IDWriteFontCollection* fc = nullptr;
    if (FAILED(gDW->GetSystemFontCollection(&fc, FALSE))) return false;
    UINT32 i = 0;
    BOOL ok = FALSE;
    fc->FindFamilyName(family, &i, &ok);
    fc->Release();
    return ok != FALSE;
}

const Fmt& Format(float size, int weight, int fam)
{
    for (const Fmt& f : gFormats)
        if (f.size == size && f.weight == weight && f.fam == fam) return f;
    Fmt f{size, weight, fam, nullptr, nullptr};
    const std::wstring& family = fam == kFamIcon ? gIconFont : fam == kFamTitle ? gTitleFont : gTextFont;
    gDW->CreateTextFormat(family.c_str(), nullptr, DWRITE_FONT_WEIGHT(weight), DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                          size, L"en-us", &f.f);
    if (f.f) gDW->CreateEllipsisTrimmingSign(f.f, &f.dots);
    gFormats.push_back(f);
    return gFormats.back();
}

enum : unsigned { kLeft = 0, kCenter = 1, kRight = 2, kMiddle = 4, kWrap = 8, kDots = 16 };

IDWriteTextLayout* MakeLayout(const std::wstring& s, float size, int weight, float w, float h, unsigned flags, int fam = kFamText)
{
    const Fmt& f = Format(size, weight, fam);
    IDWriteTextLayout* l = nullptr;
    if (!f.f || FAILED(gDW->CreateTextLayout(s.c_str(), UINT32(s.size()), f.f, std::max(w, 1.f), std::max(h, 1.f), &l))) return nullptr;
    l->SetWordWrapping((flags & kWrap) ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    l->SetTextAlignment((flags & kCenter) ? DWRITE_TEXT_ALIGNMENT_CENTER : (flags & kRight) ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    l->SetParagraphAlignment((flags & kMiddle) ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    if ((flags & kDots) && f.dots) {
        const DWRITE_TRIMMING t{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        l->SetTrimming(&t, f.dots);
    }
    return l;
}

D2D1_SIZE_F Measure(const std::wstring& s, float size, int weight = 400, float maxW = 4000, bool wrap = false, int fam = kFamText)
{
    D2D1_SIZE_F out{0, 0};
    if (IDWriteTextLayout* l = MakeLayout(s, size, weight, maxW, 4000, wrap ? kWrap : 0, fam)) {
        DWRITE_TEXT_METRICS m;
        if (SUCCEEDED(l->GetMetrics(&m))) out = {m.widthIncludingTrailingWhitespace, m.height};
        l->Release();
    }
    return out;
}

void Label(const std::wstring& s, const D2D1_RECT_F& r, float size, int weight, uint32_t c, unsigned flags = 0, float a = 1, int fam = kFamText)
{
    if (s.empty() || Wd(r) <= 0) return;
    if (IDWriteTextLayout* l = MakeLayout(s, size, weight, Wd(r), std::max(Ht(r), 1.f), flags, fam)) {
        gBrush->SetColor(Col(c, a));
        gRT->DrawTextLayout({r.left, r.top}, l, gBrush, (flags & kDots) ? D2D1_DRAW_TEXT_OPTIONS_CLIP : D2D1_DRAW_TEXT_OPTIONS_NONE);
        l->Release();
    }
}

// A text's width on one line, kept: the keycaps and titles of a page are measured again at each layout.
float WidthOf(const std::wstring& s, float size, int weight)
{
    static std::unordered_map<std::wstring, float> known;
    const auto [it, fresh] = known.try_emplace(s + L'\x01' + wchar_t(int(size * 10)) + wchar_t(weight), 0.f);
    if (fresh) it->second = Measure(s, size, weight).width;
    return it->second;
}

// A setting's help: a paragraph a line, the part of one before a '|' bold and brighter. Its height; drawn when `draw`.
float Paragraphs(const wchar_t* text, const D2D1_RECT_F& r, bool draw, float a = 1)
{
    float y = r.top;
    for (const wchar_t* p = text; *p;) {
        const wchar_t* end = wcschr(p, L'\n');
        if (!end) end = p + wcslen(p);
        std::wstring line(p, end);
        const size_t bar = line.find(L'|');
        if (bar != std::wstring::npos) line.erase(bar, 1);
        if (y > r.top) y += 6;
        if (IDWriteTextLayout* l = MakeLayout(line, 13, 400, Wd(r), 4000, kWrap)) {
            if (bar != std::wstring::npos) l->SetFontWeight(DWRITE_FONT_WEIGHT(600), {0, UINT32(bar)});
            if (draw) {
                gBrush->SetColor(Col(col::text2, a));
                gLead->SetColor(Col(col::text, a));
                if (bar != std::wstring::npos) l->SetDrawingEffect(gLead, {0, UINT32(bar)});
                gRT->DrawTextLayout({r.left, y}, l, gBrush);
            }
            DWRITE_TEXT_METRICS m;
            if (SUCCEEDED(l->GetMetrics(&m))) y += m.height;
            l->Release();
        }
        p = *end ? end + 1 : end;
    }
    return y - r.top;
}

void Glyph(wchar_t glyph, float cx, float cy, float size, uint32_t c, float a = 1)
{
    const wchar_t s[2] = {glyph, 0};
    Label(s, {cx - size, cy - size, cx + size, cy + size}, size, 400, c, kCenter | kMiddle, a, kFamIcon);
}

void FillR(const D2D1_RECT_F& r, uint32_t c, float a = 1)
{
    gBrush->SetColor(Col(c, a));
    gRT->FillRectangle(r, gBrush);
}

void FillRound(const D2D1_RECT_F& r, float rad, uint32_t c, float a = 1)
{
    if (Empty(r)) return;
    gBrush->SetColor(Col(c, a));
    gRT->FillRoundedRectangle({r, rad, rad}, gBrush);
}

void StrokeRound(const D2D1_RECT_F& r, float rad, uint32_t c, float w = 1, float a = 1, ID2D1StrokeStyle* style = nullptr)
{
    if (Empty(r)) return;
    gBrush->SetColor(Col(c, a));
    gRT->DrawRoundedRectangle({Inset(r, w / 2, w / 2), rad, rad}, gBrush, w, style);
}

void Disc(float cx, float cy, float rad, uint32_t c, float a = 1)
{
    gBrush->SetColor(Col(c, a));
    gRT->FillEllipse({{cx, cy}, rad, rad}, gBrush);
}

void Ring(float cx, float cy, float rad, uint32_t c, float w = 1, float a = 1)
{
    gBrush->SetColor(Col(c, a));
    gRT->DrawEllipse({{cx, cy}, rad - w / 2, rad - w / 2}, gBrush, w);
}

// ------------------------------------------------------------------------------------------------ the window's state
enum Zone : uint8_t {
    zNone,
    // the main window: the sidebar, the header, the key editor, the footer
    zNav, zSearchEdit, zKeyFindEdit, zKeysResetAll, zFolderLink, zKeyChipX, zKeyCapture, zKeyDefault, zKeyClear, zKeyClose, zCancel,
    zApply, zOk,
    zTypesAll, zTypesNone,
    // the view under the header (zones from zCard on)
    zCard, zControl, zSub, zChevron, zClear, zPathEdit, zCardKey, zResetLink, zScroll,
    // the Keys & help page: the topics' list (a focus stop), a topic's settings, the actions (a focus stop)
    zTopic, zTopicSetting, zKeyList, zKeyRow,
    // the File types page: Default apps, a group's Select all / Clear, a type, its app (a link), the types (a focus stop)
    zTypeWin, zTypeGroup, zTypeChip, zTypeApp, zTypeGrid, zSearchTypesLink,
};

struct Hit {
    Zone z = zNone;
    int a = -1, b = -1;
    bool operator==(const Hit&) const = default;
};

// What gives an action, drawn on its row: a key, a controller's axis, what the mouse does, or that nothing does.
struct Cap {
    enum What : uint8_t { Key, Axis, Hand, None } what = Key;
    Chord key{};
    AxisChip axis{};
    std::wstring text;  // the mouse's; "No key"
    float x = 0, cy = 0, w = 0;
};

// A card's parts, in the view's content (DIPs from the top of the page, not scrolled).
struct CardBox {
    int id = 0;
    D2D1_RECT_F card{}, title{}, desc{}, need{}, ctrl{}, sub{}, subLabel{}, clear{}, chevron{}, help{}, def{}, reset{}, where{};
    D2D1_RECT_F keys{}, keyLine{}, keyLink{};  // the keys beside the title; when opened, the line on them and its link
    std::vector<Cap> caps, lineCaps;           // those keys
    std::vector<D2D1_RECT_F> parts, subParts;  // the segments, swatches, stepper buttons; the threads' modes
    float rowH = 0, base = 0, fullH = 0, titleW = 0;
};

struct Heading {
    std::wstring text;
    wchar_t icon;
    D2D1_RECT_F r;
};

// An action's row, and a topic's rows on a card under its title, what holds for all of them, and links to its settings.
struct KeyRow {
    int item = 0;  // in g.keys
    D2D1_RECT_F r{}, title{}, about{};
    std::vector<Cap> caps;
};

struct KeyGroup {
    std::wstring title;
    int topic = -1;  // in kTopics; -1: a menu's items with no row in guide.h
    std::vector<KeyRow> rows;
    float headY = 0;
    D2D1_RECT_F intro{}, card{};
    std::vector<std::pair<int, D2D1_RECT_F>> links;  // settings
};

// A group of the File types page: its heading, its Select all / Clear link, the card its types are on.
struct TypeGroupBox {
    int group = 0, first = 0, count = 0;  // its types: g.types[first, first + count)
    D2D1_RECT_F head{}, link{}, card{};
};

constexpr float kSideW = 248, kHeadH = 108, kFootH = 68;
constexpr UINT_PTR kAnimTimer = 1;

struct Ui {
    HWND main = nullptr, view = nullptr, pop = nullptr, search = nullptr, keyFind = nullptr, pathEdit[2] = {};
    HFONT editFont = nullptr;
    int editH = 20;            // an edit control's height, pixels
    UINT dpi = 96;
    float s = 1;               // pixels per DIP
    float W = 0, H = 0, viewW = 0, viewH = 0;
    int page = kPerformance, lastPage = kPerformance;
    std::wstring keyQuery;
    // the view
    std::vector<CardBox> cards;
    std::vector<Heading> heads;
    std::vector<KeyGroup> groups;                          // the actions: the page's, or those a search found
    std::vector<std::pair<int, D2D1_RECT_F>> topicChips;   // the list of topics at the page's top
    int growing = -1;                                      // the card being opened, kept in sight as it grows
    float contentH = 0, scroll = 0, scrollTo = 0;
    bool open[kIdCount] = {};
    float openT[kIdCount] = {}, knob[kIdCount] = {};
    // the main window's parts
    D2D1_RECT_F searchBox{}, nav[kPageCount]{}, folderLink{}, keyFindBox{}, resetAll{}, cancel{}, apply{}, ok{}, editor{}, capture{},
        keyDefault{}, keyClear{}, keyClose{}, keyNoteBox{};
    std::vector<D2D1_RECT_F> chips, chipX;
    std::vector<int> chipKind, chipAct;  // each chip's: -1 a key, else the device kind of an axis and its action
    // input
    Hit hoverM, hoverV, press, focus, drag;
    bool cues = false;         // focus marks drawn: the keyboard was used
    bool trackM = false, trackV = false;
    float dragY0 = 0, dragScroll0 = 0;
    // keys
    int sel = -1, lastSel = -1;  // the action chosen (its keys in the editor under the list), and the one before
    bool rowClick = false;       // the last click in the view was on an action's row (a double-click's first)
    bool capturing = false;
    // While capturing: each kind's axes when it began (an axis is taken as it goes half way from there), and whether
    // the next push may be taken (after one is, the axes come back first).
    float capRest[kInputKinds][kInputAxes] = {};
    bool capArmed[kInputKinds] = {};
    std::wstring keyNote;
    std::wstring edgeNote;  // Layout: the part that gave its edge up ("Frame slider moved to the left")
    // file types
    D2D1_RECT_F typesAll{}, typesNone{};               // the header's Select all / Clear all
    D2D1_RECT_F typeCard{}, typeTitle{}, typeDesc{}, typeNote{}, typeWin{};  // the card on top, its Default apps button
    std::vector<TypeGroupBox> typeGroups;
    std::vector<D2D1_RECT_F> typeChips, typeApps;      // each type's, and its app's name under it
    int typeCur = -1;                                  // the type the keyboard is on
    D2D1_RECT_F typesLink{};                           // a search's link to the page
    std::wstring typesQuery;                           // what that link is for: an extension, or "*"
    // the drop-down list
    int popId = -1, popHot = -1;
    std::vector<D2D1_RECT_F> popRows;
    float popW = 0, popH = 0;
    bool popFrame = false;     // its border is drawn here (no rounded corners from DWM)
    // the rest
    bool animating = false, saved = false;
    int told = 0;  // the open Deneb windows the last Apply reached
    ULONGLONG tick = 0;
} ui;

bool KeysPage() { return ui.page == kKeys; }
bool TypesPage() { return ui.page == kTypes; }
bool Searching() { return ui.page == kSearch; }

HWND PathEdit(int id) { return ui.pathEdit[id == kEditor ? 1 : 0]; }

const CardBox* FindCard(int id)
{
    for (const CardBox& c : ui.cards)
        if (c.id == id) return &c;
    return nullptr;
}

bool Hot(Zone z, int a = -1, int b = -2)
{
    const Hit& h = z >= zCard ? ui.hoverV : ui.hoverM;
    return h.z == z && h.a == a && (b == -2 || h.b == b);
}

bool Focused(Zone z, int a = -1) { return ui.cues && ui.focus.z == z && ui.focus.a == a; }

void FocusRing(const D2D1_RECT_F& r, float rad) { StrokeRound(Inset(r, -3, -3), rad + 3, col::accent, 2); }

void InvalidateAll()
{
    InvalidateRect(ui.main, nullptr, FALSE);
    InvalidateRect(ui.view, nullptr, FALSE);
}

// ------------------------------------------------------------------------------------------------ layout
// A keycap's size: on the rows and in the editor, and beside a card's title.
struct CapSize {
    float h, font, pad, least, plus;  // its height, its text's size, the room beside that, its least width, the + between two
};
constexpr CapSize kCap{23, 12, 16, 26, 14}, kCapSmall{19, 11, 12, 21, 11};

float KeycapWidth(const std::wstring& s, const CapSize& z = kCap) { return std::max(z.least, WidthOf(s, z.font, 600) + z.pad); }

float ChordWidth(const Chord& c, const CapSize& z = kCap)
{
    float w = 0;
    const auto parts = KeyParts(c);
    for (size_t i = 0; i < parts.size(); ++i) w += KeycapWidth(parts[i], z) + (i ? z.plus : 0.f);
    return w;
}

// An axis on a row: its device (3D, Pad), then the way the hand moves it.
float AxisChipWidth(const AxisChip& c)
{
    return WidthOf(c.kind == kInput3dMouse ? L"3D" : L"Pad", 10.5f, 700) + WidthOf(c.text, 12, 600) + 26;
}

// What gives an action: its keys, the controllers' axes, what the mouse always does.
std::vector<Cap> CapsOf(const KeyItem& k)
{
    std::vector<Cap> out;
    for (const Chord& c : k.now) {
        out.push_back({Cap::Key, c});
        out.back().w = ChordWidth(c);
    }
    for (const AxisChip& a : AxisChips(k)) {
        out.push_back({Cap::Axis, {}, a});
        out.back().w = AxisChipWidth(a);
    }
    if (const wchar_t* h = RowHands(k)) {
        const std::wstring all = h;
        for (size_t at = 0; at < all.size();) {
            const size_t comma = std::min(all.find(L',', at), all.size());
            const std::wstring t = Trim(all.substr(at, comma - at));
            out.push_back({Cap::Hand, {}, {}, t});
            out.back().w = WidthOf(t, 12, 400) + 22;
            at = comma + 1;
        }
    }
    if (out.empty()) {
        const std::wstring t = k.keyless ? L"No axis" : L"No key";
        out.push_back({Cap::None, {}, {}, t});
        out.back().w = WidthOf(t, 12.5f, 400) + 4;
    }
    return out;
}

float SegWidth(const std::wstring& s) { return Measure(s, 13, 600).width + 30; }

float ControlWidth(int id)
{
    switch (kItems[id].kind) {
    case Kind::Toggle:
    case Kind::GpuBusy: return 100;
    case Kind::Segments: {
        float w = 6;
        for (const Opt& o : gOpts[id]) w += SegWidth(o.label);
        return w;
    }
    case Kind::Dropdown: return 264;
    case Kind::Slider:
    case Kind::Threads: return 284;
    case Kind::Stepper: return 154;
    case Kind::Swatches: return 76 + 4 * 30 + 3 * 10;
    case Kind::Path: return 108;
    }
    return 0;
}

// A slider's track in its control (the value is written at the right).
D2D1_RECT_F Track(const D2D1_RECT_F& r) { return {r.left + 10, r.top, r.right - 86, r.bottom}; }

int SliderAt(const D2D1_RECT_F& r, float x, int lo, int hi)
{
    const D2D1_RECT_F t = Track(r);
    const float f = std::clamp((x - t.left) / std::max(1.f, Wd(t)), 0.f, 1.f);
    return lo + int(std::lround(f * float(hi - lo)));
}

CardBox LayoutCard(int id, float x, float y, float cw)
{
    const Item& it = kItems[id];
    CardBox c;
    c.id = id;
    const float ctrlW = ControlWidth(id);
    const float right = x + cw - 54;  // the chevron's column after it
    const float tx = x + 58;
    const float tw = std::max(170.f, right - ctrlW - 28 - tx);
    const D2D1_SIZE_F ts = Measure(it.title, 14.5f, 600, tw, true), ds = Measure(it.desc, 12.5f, 400, tw, true);
    const std::wstring need = NeedText(id);
    const D2D1_SIZE_F ns = need.empty() ? D2D1_SIZE_F{0, 0} : Measure(need, 12, 400, tw, true);
    const float block = ts.height + 3 + ds.height + (need.empty() ? 0 : 5 + ns.height);
    c.rowH = std::max(70.f, block + 30);
    float ty = y + (c.rowH - block) / 2;
    c.titleW = std::min(tw, WidthOf(it.title, 14.5f, 600));
    c.title = R(tx, ty, tw, ts.height);
    const int key = gCmdKey[id];
    if (key >= 0 && WidthOf(it.title, 14.5f, 600) <= tw) {  // its keys beside the title, two at most
        float kx = tx + c.titleW + 22;
        for (const Chord& k : g.keys[size_t(key)].now) {
            const float w = ChordWidth(k, kCapSmall);
            if (c.caps.size() == 2 || kx + w > tx + tw) break;
            c.caps.push_back({Cap::Key, k, {}, {}, kx, ty + ts.height / 2, w});
            c.keys = {tx + c.titleW + 18, ty - 3, kx + w + 4, ty + ts.height + 3};
            kx += w + 8;
        }
    }
    ty += ts.height + 3;
    c.desc = R(tx, ty, tw, ds.height);
    ty += ds.height + 5;
    if (!need.empty()) c.need = R(tx, ty, tw, ns.height);
    const float mid = y + c.rowH / 2;
    c.ctrl = R(right - ctrlW, mid - 17, ctrlW, 34);
    c.chevron = R(x + cw - 46, mid - 16, 32, 32);
    switch (it.kind) {
    case Kind::Segments: {
        float px = c.ctrl.left + 3;
        for (const Opt& o : gOpts[id]) {
            const float w = SegWidth(o.label);
            c.parts.push_back(R(px, c.ctrl.top + 3, w, 28));
            px += w;
        }
        break;
    }
    case Kind::Swatches:
        for (int i = 0; i < 4; ++i) c.parts.push_back(R(c.ctrl.left + 76 + 40.f * float(i), mid - 15, 30, 30));
        break;
    case Kind::Stepper:
        c.parts.push_back(R(c.ctrl.left, c.ctrl.top, 40, 34));
        c.parts.push_back(R(c.ctrl.right - 40, c.ctrl.top, 40, 34));
        break;
    default: break;
    }
    float base = y + c.rowH;
    if (it.kind == Kind::Threads || it.kind == Kind::GpuBusy || it.kind == Kind::Path) {
        const float smid = base + 12;  // a row under the first, the control at the text's left
        if (it.kind == Kind::Path) {
            c.sub = R(tx, smid - 18, x + cw - 20 - tx, 36);
            c.clear = R(c.sub.right - 34, smid - 14, 28, 28);
        } else if (it.kind == Kind::Threads) {
            const auto modes = ThreadModes();
            c.subLabel = R(tx, smid - 10, 76, 20);
            const float w0 = SegWidth(modes[0]), w1 = SegWidth(modes[1]), px = tx + 76;
            c.sub = R(px, smid - 17, w0 + w1 + 6, 34);
            c.subParts = {R(px + 3, smid - 14, w0, 28), R(px + 3 + w0, smid - 14, w1, 28)};
        } else {
            c.subLabel = R(tx, smid - 10, 100, 20);
            c.sub = R(tx + 100, smid - 17, 284, 34);
        }
        base = smid + 18 + 16;
    }
    if (MeterOf(id) >= 0) {  // the device's line, its axes under it
        c.subLabel = R(tx, base, x + cw - 20 - tx, 18);
        c.sub = R(tx, base + 28, x + cw - 20 - tx, 62);  // (two actions on one axis: a line each)
        base = c.sub.bottom + 16;
    }
    c.base = base;
    // Opened: what it is for, its key, its default, where else it is.
    const float hw = cw - 58 - 34;
    float oy = base + 14;
    c.help = R(tx, oy, hw, Paragraphs(it.help, R(tx, oy, hw, 1), false));
    oy = c.help.bottom + 14;
    if (key >= 0) {
        c.keyLine = R(tx, oy, hw, 20);
        const std::vector<Chord>& now = g.keys[size_t(key)].now;
        float kx = tx + WidthOf(now.empty() ? L"Key: none" : L"Key:", 12.5f, 400) + (now.empty() ? 18.f : 8.f);
        const wchar_t* link = now.empty() ? L"Give it one" : L"Change";
        const float lw = WidthOf(link, 12.5f, 600) + 2;
        for (const Chord& k : now) {
            const float w = ChordWidth(k, kCapSmall);
            if (kx + w + 18 + lw > tx + hw) break;
            c.lineCaps.push_back({Cap::Key, k, {}, {}, kx, oy + 10, w});
            kx += w + 8;
        }
        c.keyLink = R(kx + (now.empty() ? 0.f : 10.f), oy + 1, lw, 18);
        oy += 26;
    }
    const float dw = std::min(hw, Measure(L"Default: " + ValueText(id, g.def), 12.5f, 400).width);
    c.def = R(tx, oy, dw + 2, 18);
    c.reset = R(tx + dw + 18, oy, Measure(L"Reset to default", 12.5f, 600).width + 2, 18);
    oy += 22;
    const D2D1_SIZE_F ws = Measure(WhereText(id), 12, 400, hw, true);
    c.where = R(tx, oy, hw, ws.height);
    oy += ws.height + 18;
    c.fullH = oy - y;
    const float closedH = base - y;
    c.card = R(x, y, cw, closedH + (c.fullH - closedH) * ui.openT[id]);
    return c;
}

std::vector<int> VisibleIds()
{
    std::vector<int> out;
    const std::vector<std::wstring> words = Words(WindowText(ui.search));
    for (int id = 0; id < kIdCount; ++id) {
        if (IsAxisChoice(id) || !Here(id)) continue;  // (the axes are given on the Keys & help page, with the keys)
        const Item& it = kItems[id];
        if (!Searching()) {
            if (it.page == ui.page) out.push_back(id);
            continue;
        }
        std::wstring hay = std::wstring(it.title) + L" " + it.desc + L" " + it.help + L" " + (it.where ? it.where : L"") + L" " +
                           it.ini + L" " + it.group + L" " + kPages[it.page].name;
        for (const Opt& o : gOpts[id]) hay += L" " + o.label + L" " + o.desc;
        if (HasAll(hay, words)) out.push_back(id);
    }
    return out;
}

// A search for a file type offers the File types page: for an extension Deneb opens ("jpg", ".jpg"), returned, or for
// the words of file associations ("*"); empty for anything else.
std::wstring TypesQuery()
{
    const std::vector<std::wstring> words = Words(WindowText(ui.search));
    if (words.empty()) return {};
    if (words.size() == 1) {
        const std::wstring w = words[0][0] == L'.' ? words[0].substr(1) : words[0];
        for (const TypeItem& t : g.types)
            if (t.ext == w) return w;
    }
    for (const std::wstring& w : words)
        if (w.size() < 3) return {};  // not while the first letters are typed
    return HasAll(L"file types associate associations link unlink open with double-click default apps extensions register", words) ? L"*"
                                                                                                                                 : L"";
}

std::wstring TypesLinkText()
{
    return ui.typesQuery == L"*" ? L"Which files open in Deneb? See File types" : L"Open ." + ui.typesQuery + L" files in Deneb: see File types";
}

float LayoutKeyGroups(float x, float y, float w, bool page);

void LayoutCards()
{
    ui.cards.clear();
    ui.heads.clear();
    ui.topicChips.clear();
    ui.typesLink = {};
    ui.typesQuery.clear();
    const float x = 32, cw = std::min(ui.viewW - 64, 940.f);
    float y = 4;
    int lastPage = -1;
    const wchar_t* lastGroup = nullptr;
    for (int id : VisibleIds()) {
        const Item& it = kItems[id];
        const bool head = Searching() ? it.page != lastPage : (!lastGroup || wcscmp(lastGroup, it.group) != 0);
        if (head) {
            if (lastPage >= 0) y += 22;
            ui.heads.push_back({Searching() ? kPages[it.page].name : it.group, Searching() ? kPages[it.page].icon : wchar_t(0), R(x + 2, y, cw, 22)});
            y += 32;
            lastPage = it.page;
            lastGroup = it.group;
        } else {
            y += 6;
        }
        ui.cards.push_back(LayoutCard(id, x, y, cw));
        y = ui.cards.back().card.bottom;
    }
    if (Searching()) {
        if (!ui.groups.empty()) {  // the actions found after the settings
            if (!ui.cards.empty()) y += 26;
            ui.heads.push_back({kPages[kKeys].name, kPages[kKeys].icon, R(x + 2, y, cw, 22)});
            y = LayoutKeyGroups(x, y + 30, cw, false);
        } else if (ui.cards.empty()) {
            y = 96;
        }
        ui.typesQuery = TypesQuery();
        if (!ui.typesQuery.empty()) {
            ui.typesLink = R(x + 2, y + 14, Measure(TypesLinkText(), 13, 600).width + 4, 22);
            y = ui.typesLink.bottom;
        }
    }
    ui.contentH = y + 28;
}

// ------------------------------------------------------------------------------------------------ the File types page
std::wstring TypesTitle()
{
    return L"Deneb opens " + std::to_wstring(TypesOpenedByDeneb()) + L" of " + std::to_wstring(g.types.size()) + L" file types";
}

std::wstring TypesDesc()
{
    if (gPackaged)
        return L"This copy of Deneb is a Microsoft Store package: Windows lists it for every type here, and you choose the app each "
               L"type opens in, in Windows' Default apps. Under each type is the app a double-click opens it in; click it to go "
               L"there.";
    if (!HaveDeneb()) return L"Deneb.exe is not beside this program, so no type can be given to it from here.";
    return L"A ticked type is Deneb's: Deneb is in its Open with list and in Windows' Default apps, and opens it on a double-click "
           L"unless another app was chosen for it in Windows, or several apps want it and Windows asks. Only you can choose there: "
           L"click the app under a type, or Default apps, and pick Deneb for the type. Ticks are written on Apply.";
}

// In amber under that: the types that need the user in Windows, what the last Apply could not do, and another Deneb.exe
// the types open in now.
std::wstring TypesNote()
{
    std::wstring s = g.typesNote;
    const std::vector<int> away = TypesElsewhere();
    if (!away.empty()) {
        std::wstring list;
        // On a line of its own. No line may break before a '.' after a space (Unicode line breaking), so a zero-width
        // space between the types lets a narrow window wrap the list; a no-break space keeps the dots on the last type.
        for (size_t k = 0; k < away.size() && k < 10; ++k) list += (k == 0 ? L"\n." : L" \u200B.") + g.types[size_t(away[k])].ext;
        list += away.size() > 10 ? L"\u00A0…" : L"";
        const std::wstring n = std::to_wstring(away.size());
        s += (s.empty() ? L"" : L" ") + n + (gPackaged ? L"" : L" ticked") + (away.size() == 1 ? L" type opens" : L" types open") +
             L" in another app, or Windows asks which:" + list;
    }
    if (CanTick()) {
        const std::wstring reg = RegisteredExe();
        if (!reg.empty() && _wcsicmp(reg.c_str(), DenebExe().c_str()) != 0)
            s += (s.empty() ? L"" : L"\n") + std::wstring(L"Deneb's types open ") + reg + L" now; once a type is added here, they all open " +
                 DenebExe() + L".";
    }
    return s;
}

// What is written under a type: the app a double-click opens it in, or what Apply does with it.
std::wstring AppText(int i)
{
    const TypeItem& t = g.types[size_t(i)];
    if (t.now != t.was) return t.now ? L"Apply: add" : L"Apply: remove";
    if (t.st.deneb) return L"Deneb";
    if (t.st.asks) return L"Windows asks";
    return t.st.app.empty() ? L"Another app" : t.st.app;
}

int TickedIn(const TypeGroupBox& b)
{
    int n = 0;
    for (int k = 0; k < b.count; ++k) n += g.types[size_t(b.first + k)].now;
    return n;
}

std::wstring GroupLinkText(const TypeGroupBox& b) { return !CanTick() ? L"" : TickedIn(b) == b.count ? L"Clear" : L"Select all"; }

std::wstring GroupCountText(const TypeGroupBox& b)
{
    return CanTick() ? std::to_wstring(TickedIn(b)) + L" of " + std::to_wstring(b.count) : std::to_wstring(b.count);
}

struct TypeTexts {
    std::wstring title, desc, note;
} gTypeTexts;  // the card's, as laid out

void LayoutTypes()
{
    if (!g.typesRead) ReadTypes(true);
    ui.cards.clear();
    ui.heads.clear();
    ui.topicChips.clear();
    ui.typesLink = {};
    ui.typeGroups.clear();
    ui.typeChips.assign(g.types.size(), {});
    ui.typeApps.assign(g.types.size(), {});
    const float x = 32, cw = std::min(ui.viewW - 64, 940.f);
    float y = 4;
    // The card on top: how many types open in Deneb, Windows' rule, the Default apps button.
    gTypeTexts = {TypesTitle(), TypesDesc(), TypesNote()};
    const float tx = x + 58, btnW = 132, tw = std::max(170.f, cw - 58 - btnW - 44);
    const D2D1_SIZE_F ts = Measure(gTypeTexts.title, 14.5f, 600, tw, true), ds = Measure(gTypeTexts.desc, 12.5f, 400, tw, true);
    float ty = y + 18;
    ui.typeTitle = R(tx, ty, tw, ts.height);
    ty += ts.height + 4;
    ui.typeDesc = R(tx, ty, tw, ds.height);
    ty += ds.height;
    ui.typeNote = {};
    if (!gTypeTexts.note.empty()) {
        const float nh = Measure(gTypeTexts.note, 12, 400, tw, true).height;
        ui.typeNote = R(tx, ty + 8, tw, nh);
        ty += 8 + nh;
    }
    ui.typeCard = R(x, y, cw, std::max(76.f, ty + 18 - y));
    ui.typeWin = R(x + cw - 20 - btnW, y + 18, btnW, 34);
    y = ui.typeCard.bottom + 26;
    // A heading and a card of types for each group, the types in rows.
    const float pad = 12, gap = 8, chipH = 48;
    const int cols = std::max(1, int((cw - 2 * pad + gap) / (112 + gap)));
    const float chipW = (cw - 2 * pad - gap * float(cols - 1)) / float(cols);
    for (size_t i = 0; i < g.types.size();) {
        TypeGroupBox b;
        b.group = g.types[i].group;
        b.first = int(i);
        while (i < g.types.size() && g.types[i].group == b.group) ++i;
        b.count = int(i) - b.first;
        b.head = R(x + 2, y, cw - 4, 22);
        if (const std::wstring link = GroupLinkText(b); !link.empty()) {
            const float lw = Measure(link, 12.5f, 600).width + 4;
            b.link = R(x + cw - 6 - lw, y, lw, 22);
        }
        y += 32;
        const int rows = (b.count + cols - 1) / cols;
        b.card = R(x, y, cw, 2 * pad + chipH * float(rows) + gap * float(rows - 1));
        for (int k = 0; k < b.count; ++k) {
            const D2D1_RECT_F c = R(x + pad + float(k % cols) * (chipW + gap), y + pad + float(k / cols) * (chipH + gap), chipW, chipH);
            const size_t t = size_t(b.first + k);
            ui.typeChips[t] = c;
            const float ax = CanTick() ? c.left + 36 : c.left + 12;
            ui.typeApps[t] = R(ax, c.top + 27, std::min(c.right - 8 - ax, Measure(AppText(int(t)), 11.5f, 400).width + 2), 16);
        }
        y = b.card.bottom + 22;
        ui.typeGroups.push_back(b);
    }
    ui.contentH = y + 6;
    if (ui.typeCur >= int(g.types.size())) ui.typeCur = -1;
}

// The actions listed, by topic in guide.h's order, those it has no row for after them under their menu: on the Keys &
// help page the ones that have every word of its Find box (in their title, name, text, topic, menu, keys, axes), on the
// Search page those that have every word searched for.
void BuildKeyGroups()
{
    ui.groups.clear();
    const std::vector<std::wstring> words = Words(Searching() ? WindowText(ui.search) : ui.keyQuery);
    const auto add = [&](int item, int topic, const std::wstring& title) {
        const KeyItem& k = g.keys[size_t(item)];
        std::wstring hay = title + L" " + RowTitle(k) + L" " + k.name + L" " + ShownText(k.now) + L" " + IniText(k.now);
        if (!k.fixed) hay += L" " + SectionTitle(k.section);
        if (RowAbout(k)) hay += std::wstring(L" ") + RowAbout(k);
        if (RowHands(k)) hay += std::wstring(L" ") + RowHands(k);
        for (const AxisChip& a : AxisChips(k)) hay += std::wstring(L" ") + DeviceName(a.kind) + L" " + a.text;
        if (!HasAll(hay, words)) return;
        if (ui.groups.empty() || ui.groups.back().topic != topic || ui.groups.back().title != title) {
            ui.groups.push_back({title});
            ui.groups.back().topic = topic;
        }
        ui.groups.back().rows.push_back({item});
    };
    if (g.keys.empty()) return;
    for (int r = 0; r < kGuideCount; ++r)
        if (gGuideItem[r] >= 0) add(gGuideItem[r], kGuide[r].topic, kTopics[kGuide[r].topic].title);
    for (size_t i = 0; i < g.keys.size(); ++i)
        if (g.keys[i].guide < 0) add(int(i), -1, SectionTitle(g.keys[i].section));
}

// A row: its title and what it does at the left, what gives it at the right (in lines, when it is much).
void LayoutKeyRow(KeyRow& row, float x, float y, float w)
{
    const KeyItem& k = g.keys[size_t(row.item)];
    row.caps = CapsOf(k);
    const float right = x + w - 16, most = std::max(200.f, w * 0.5f), gap = 10, lineH = 30;
    float capsW = 0, lineW = 0;
    int lines = 1;
    std::vector<float> widths;
    for (Cap& c : row.caps) {
        if (lineW > 0 && lineW + gap + c.w > most) {
            widths.push_back(lineW);
            lineW = 0;
            ++lines;
        }
        c.x = lineW > 0 ? lineW + gap : 0;
        lineW = c.x + c.w;
        c.cy = float(lines - 1);  // its line, for now
        capsW = std::max(capsW, lineW);
    }
    widths.push_back(lineW);
    const std::wstring title = RowTitle(k);
    const float tx = x + 28, tw = std::max(120.f, right - capsW - 24 - tx);
    const float titleH = WidthOf(title, 13.5f, 600) <= tw ? 19 : Measure(title, 13.5f, 600, tw, true).height;
    float aboutH = 0;
    if (const wchar_t* about = RowAbout(k)) {
        static std::unordered_map<const wchar_t*, std::pair<float, float>> known;  // each text's height at the width it had
        auto& [atW, h] = known[about];
        if (atW != tw) {
            h = Measure(about, 12.5f, 400, tw, true).height;
            atW = tw;
        }
        aboutH = h + 2;
    }
    const float h = std::max({38.f, titleH + aboutH + 18, float(lines) * lineH + 8});
    row.r = R(x, y, w, h);
    const float ty = y + (h - titleH - aboutH) / 2;
    row.title = R(tx, ty, tw, titleH);
    row.about = R(tx, ty + titleH + 2, tw, std::max(0.f, aboutH - 2));
    for (Cap& c : row.caps) {
        const int line = int(c.cy);
        c.x += right - widths[size_t(line)];
        c.cy = y + h / 2 + (float(line) - float(lines - 1) / 2) * lineH;
    }
}

// The topics from y down: titles and rows, on the page itself (`page`) what holds for a topic and its settings too.
// The end's y.
float LayoutKeyGroups(float x, float y, float w, bool page)
{
    for (KeyGroup& gr : ui.groups) {
        gr.headY = y;
        gr.links.clear();
        gr.intro = {};
        if (page && gr.topic >= 0) {
            const GuideTopic& t = kTopics[gr.topic];
            float lw = 0;
            for (const Id id : t.settings)
                if (id != kIdCount && Here(id)) lw += 20 + WidthOf(kItems[id].title, 12.5f, 600) + 18;
            const bool beside = WidthOf(gr.title, 15, 600) + 24 + lw <= w;  // the links at the title's right, else under it
            if (!beside && lw > 0) y += 24;
            float lx = beside ? x + w - lw + 14 : x + 2;
            for (const Id id : t.settings) {
                if (id == kIdCount || !Here(id)) continue;
                const float one = 20 + WidthOf(kItems[id].title, 12.5f, 600) + 2;
                gr.links.push_back({int(id), R(lx, y + 1, one, 22)});
                lx += one + 16;
            }
            y += 26;
            if (t.intro) {
                gr.intro = R(x + 2, y, w - 4, Measure(t.intro, 12.5f, 400, w - 4, true).height);
                y = gr.intro.bottom + 2;
            }
            y += 6;
        } else {
            y += 28;
        }
        const float top = y;
        for (KeyRow& row : gr.rows) {
            LayoutKeyRow(row, x, y, w);
            y = row.r.bottom;
        }
        gr.card = R(x, top, w, y - top);
        y += page ? 26.f : 18.f;
    }
    return y;
}

void LayoutKeys()
{
    ui.cards.clear();
    ui.heads.clear();
    ui.topicChips.clear();
    ui.typesLink = {};
    const float x = 32, w = std::min(ui.viewW - 64, 940.f);
    float y = 4;
    if (Trim(ui.keyQuery).empty() && !ui.groups.empty()) {  // the topics, to go to one
        float cx = x;
        for (const KeyGroup& gr : ui.groups) {
            if (gr.topic < 0) continue;
            const float cw = WidthOf(kTopics[gr.topic].chip, 12.5f, 400) + 24;
            if (cx > x && cx + cw > x + w) {
                cx = x;
                y += 36;
            }
            ui.topicChips.push_back({gr.topic, R(cx, y, cw, 28)});
            cx += cw + 8;
        }
        y += 28 + 22;
    }
    ui.contentH = LayoutKeyGroups(x, y, w, true) + 4;
}

float MaxScroll() { return std::max(0.f, ui.contentH - ui.viewH); }

// The line under the action's keys: a key two actions have, what the last change did, or what can be given.
struct EditorText {
    wchar_t glyph = 0;
    uint32_t color = col::text3;
    std::wstring text;
};

EditorText EditorNote()
{
    const KeyItem& k = g.keys[size_t(ui.sel)];
    std::wstring clash;
    for (const Chord& c : k.now)
        for (size_t j = 0; j < g.keys.size(); ++j) {
            const KeyItem& o = g.keys[j];
            if (int(j) == ui.sel || !SameScope(k, o) || std::find(o.now.begin(), o.now.end(), c) == o.now.end()) continue;
            clash += ChordName(c) + (int(j) < ui.sel ? L" does " + Quoted(o) + L", which has it too and comes first. "
                                                     : L" is on " + Quoted(o) + L" too, but does this one. ");
        }
    if (!clash.empty()) return {0xE7BA, col::warn, ui.keyNote + clash};
    if (!ui.keyNote.empty()) return {0xE946, col::text2, ui.keyNote};
    if (k.act < 0)
        return {0, col::text3, L"Click “Add an input”, then press a key, with Ctrl, Shift or Alt if you like, turn the wheel, or press a button of a 3D "
                               L"mouse or a joystick. A key another action had moves here."};
    return {0, col::text3, std::wstring(kActAbout[k.act]) + (k.keyless ? L" “Add an axis”: push, tilt or twist the 3D mouse, or move a stick, this row's way."
                                                                       : L" “Add an input”: a key, a button, or an axis moved this row's way.")};
}

// The editor under the list, while an action is chosen: as high as its keys and its line need.
void LayoutEditor()
{
    ui.chips.clear();
    ui.chipX.clear();
    ui.chipKind.clear();
    ui.chipAct.clear();
    ui.editor = ui.capture = ui.keyDefault = ui.keyClear = ui.keyClose = ui.keyNoteBox = {};
    if (!KeysPage() || ui.sel < 0) return;
    const float x0 = kSideW + 32, x1 = ui.W - 32;
    float x = x0, y = 70;  // from the editor's top, for now
    const auto place = [&](float w) {
        if (x > x0 && x + w > x1) {
            x = x0;
            y += 48;
        }
        const D2D1_RECT_F r = R(x, y, w, 40);
        x += w + 10;
        return r;
    };
    const KeyItem& k = g.keys[size_t(ui.sel)];
    const auto chip = [&](float w, int kind, int act) {
        const D2D1_RECT_F r = place(w + 22 + 30);
        ui.chips.push_back(r);
        ui.chipX.push_back(R(r.right - 34, r.top + 6, 28, 28));
        ui.chipKind.push_back(kind);
        ui.chipAct.push_back(act);
    };
    for (const Chord& c : k.now) chip(ChordWidth(c), -1, -1);
    for (const AxisChip& a : AxisChips(k)) chip(AxisChipWidth(a), a.kind, a.act);
    ui.capture = place(std::min(330.f, x1 - x0));
    y += 40 + 12;
    const float noteH = std::max(34.f, Measure(EditorNote().text, 12.5f, 400, x1 - x0 - 24, true).height);
    ui.keyNoteBox = R(x0 + 24, y, x1 - x0 - 24, noteH);
    ui.keyClose = R(x1 - 30, 17, 32, 32);
    ui.keyClear = R(ui.keyClose.left - 10 - 104, 17, 104, 32);
    ui.keyDefault = R(ui.keyClear.left - 10 - 132, 17, 132, 32);
    const float h = y + noteH + 14, top = ui.H - kFootH - h;
    ui.editor = R(kSideW, top, ui.W - kSideW, h);
    const auto down = [&](D2D1_RECT_F& r) { r = R(r.left, r.top + top, Wd(r), Ht(r)); };
    for (D2D1_RECT_F& r : ui.chips) down(r);
    for (D2D1_RECT_F& r : ui.chipX) down(r);
    for (D2D1_RECT_F* r : {&ui.capture, &ui.keyNoteBox, &ui.keyClose, &ui.keyClear, &ui.keyDefault}) down(*r);
}

void LayoutMain()
{
    RECT rc;
    GetClientRect(ui.main, &rc);
    ui.W = float(rc.right) / ui.s;
    ui.H = float(rc.bottom) / ui.s;
    ui.searchBox = R(16, 84, kSideW - 32, 36);
    for (int p = 0; p < kPageCount; ++p) ui.nav[p] = R(12, 136 + 44.f * float(p), kSideW - 24, 40);
    ui.folderLink = R(24, ui.H - 56, Measure(L"Open the settings folder", 12.5f, 600).width + 2, 20);
    const float x1 = ui.W - 32;
    ui.ok = R(x1 - 104, ui.H - kFootH + 17, 104, 34);
    ui.apply = R(ui.ok.left - 10 - 104, ui.ok.top, 104, 34);
    ui.cancel = R(ui.apply.left - 10 - 104, ui.ok.top, 104, 34);
    const float findW = std::clamp(x1 - kSideW - 32 - 104 - 12 - 16 - WidthOf(kPages[kKeys].name, 28, 600) - 12, 200.f, 300.f);
    ui.keyFindBox = R(x1 - findW, 28, findW, 36);
    ui.resetAll = R(ui.keyFindBox.left - 12 - 104, 28, 104, 36);
    ui.typesNone = TypesPage() && CanTick() ? R(x1 - 112, 28, 112, 36) : D2D1_RECT_F{};
    ui.typesAll = TypesPage() && CanTick() ? R(ui.typesNone.left - 10 - 112, 28, 112, 36) : D2D1_RECT_F{};
    LayoutEditor();
    ui.viewW = ui.W - kSideW;
    ui.viewH = std::max(0.f, ui.H - kHeadH - kFootH - Ht(ui.editor));
}

void LayoutView()
{
    if (KeysPage()) LayoutKeys();
    else if (TypesPage()) LayoutTypes();
    else LayoutCards();
    ui.scrollTo = std::clamp(ui.scrollTo, 0.f, MaxScroll());
    ui.scroll = std::clamp(ui.scroll, 0.f, MaxScroll());
}

void PlaceEdit(HWND e, const D2D1_RECT_F& box, bool show, float left, float right)
{
    if (!show) {
        if (IsWindowVisible(e)) {
            if (GetFocus() == e) SetFocus(ui.main);
            ShowWindow(e, SW_HIDE);
        }
        return;
    }
    const int x = int(std::lround(left * ui.s)), r = int(std::lround(right * ui.s)), cy = int(std::lround(Cy(box) * ui.s));
    SetWindowPos(e, nullptr, x, cy - ui.editH / 2, std::max(1, r - x), ui.editH, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void PlaceEdits()
{
    PlaceEdit(ui.search, ui.searchBox, true, ui.searchBox.left + 36, ui.searchBox.right - 10);
    PlaceEdit(ui.keyFind, ui.keyFindBox, KeysPage(), ui.keyFindBox.left + 36, ui.keyFindBox.right - 10);
    for (int id : {kProfile, kEditor}) {
        const HWND e = PathEdit(id);
        const CardBox* c = KeysPage() ? nullptr : FindCard(id);
        if (!c) {
            PlaceEdit(e, {}, false, 0, 0);
            continue;
        }
        D2D1_RECT_F b = c->sub;
        b.top -= ui.scroll;
        b.bottom -= ui.scroll;
        PlaceEdit(e, b, true, b.left + 12, b.right - 40);
        EnableWindow(e, !Disabled(id));
    }
}

void Relayout()
{
    LayoutMain();
    SetWindowPos(ui.view, nullptr, int(std::lround(kSideW * ui.s)), int(std::lround(kHeadH * ui.s)), int(std::lround(ui.viewW * ui.s)),
                 int(std::lround(ui.viewH * ui.s)), SWP_NOZORDER | SWP_NOACTIVATE);
    LayoutView();
    PlaceEdits();
    InvalidateAll();
}

// ------------------------------------------------------------------------------------------------ animation
void Animate()
{
    if (ui.animating) return;
    ui.animating = true;
    ui.tick = GetTickCount64();
    SetTimer(ui.main, kAnimTimer, 10, nullptr);
}

float KnobTarget(int id)
{
    const Kind k = kItems[id].kind;
    return (k == Kind::Toggle || k == Kind::GpuBusy) && Get(Id(id), g.now) ? 1.f : 0.f;
}

Hit HitView(float x, float y);
void EnsureVisible(float top, float bottom);

void Tick()
{
    const ULONGLONG now = GetTickCount64();
    const float dt = std::min(0.05f, float(now - ui.tick) / 1000.f);
    ui.tick = now;
    const auto step = [&](float& v, float to, float rate, float snap) {
        if (v == to) return false;
        v += (to - v) * (1 - std::exp(-rate * dt));
        if (std::fabs(to - v) < snap) v = to;
        return true;
    };
    bool moved = false, opened = false;
    for (int id = 0; id < kIdCount; ++id) {
        moved |= step(ui.knob[id], KnobTarget(id), 20, 0.004f);
        opened |= step(ui.openT[id], ui.open[id] ? 1.f : 0.f, 15, 0.003f);
    }
    const bool scrolled = step(ui.scroll, ui.scrollTo, 18, 0.4f);
    if (opened) {
        LayoutView();
        if (const CardBox* c = ui.growing >= 0 ? FindCard(ui.growing) : nullptr) EnsureVisible(c->card.top, c->card.bottom);
    } else {
        ui.growing = -1;
    }
    if (opened || scrolled) {
        PlaceEdits();
        POINT p;
        GetCursorPos(&p);
        ScreenToClient(ui.view, &p);
        if (ui.drag.z == zNone && ui.press.z == zNone) ui.hoverV = HitView(float(p.x) / ui.s, float(p.y) / ui.s);
    }
    InvalidateRect(ui.view, nullptr, FALSE);
    if (!moved && !opened && !scrolled) {
        KillTimer(ui.main, kAnimTimer);
        ui.animating = false;
    }
}

void ScrollTo(float y)
{
    ui.scrollTo = std::clamp(y, 0.f, MaxScroll());
    Animate();
}

// ------------------------------------------------------------------------------------------------ painting
void DropRT()
{
    if (gLogo) gLogo->Release();
    if (gBrush) gBrush->Release();
    if (gLead) gLead->Release();
    if (gRT) gRT->Release();
    gLogo = nullptr;
    gBrush = gLead = nullptr;
    gRT = nullptr;
}

// Drawn by the CPU: this window opens half a second sooner than with a Direct3D device made for it first. A
// page takes it some 14 ms at the window's own size, 27 ms at 2500 x 1500 (7 and 10 ms with the device).
bool EnsureRT()
{
    if (gRT) return true;
    const D2D1_RENDER_TARGET_PROPERTIES p =
        D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
                                     float(ui.dpi), float(ui.dpi));
    if (FAILED(gD2D->CreateDCRenderTarget(&p, &gRT))) return false;
    gRT->CreateSolidColorBrush(Col(0), &gBrush);
    gRT->CreateSolidColorBrush(Col(0), &gLead);
    if (gBrush && gLead) return true;
    DropRT();
    return false;
}

template <class F>
void PaintWith(HWND h, F draw)
{
    PAINTSTRUCT ps;
    const HDC dc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    if (rc.right > 0 && rc.bottom > 0 && EnsureRT() && SUCCEEDED(gRT->BindDC(dc, &rc))) {
        gRT->BeginDraw();
        gRT->SetTransform(D2D1::Matrix3x2F::Identity());
        draw();
        if (gRT->EndDraw() == D2DERR_RECREATE_TARGET) {
            DropRT();
            InvalidateRect(h, nullptr, FALSE);
        }
    }
    EndPaint(h, &ps);
}

// Deneb's icon at 36 DIPs, from the icon resource (its alpha premultiplied).
ID2D1Bitmap* Logo()
{
    if (gLogo) return gLogo;
    const int px = int(std::lround(36 * ui.s));
    const HICON icon = HICON(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, px, px, LR_DEFAULTCOLOR));
    ICONINFO ii{};
    if (!icon || !GetIconInfo(icon, &ii)) return nullptr;
    std::vector<uint32_t> bits(size_t(px) * size_t(px));
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), px, -px, 1, 32, BI_RGB};
    const HDC dc = GetDC(nullptr);
    const bool ok = ii.hbmColor && GetDIBits(dc, ii.hbmColor, 0, UINT(px), bits.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    bool alpha = false;
    for (uint32_t p : bits) alpha = alpha || (p >> 24);
    for (uint32_t& p : bits) {
        const uint32_t a = alpha ? p >> 24 : 255;
        const auto pm = [&](int sh) { return ((((p >> sh) & 255) * a + 127) / 255) << sh; };
        p = (a << 24) | pm(16) | pm(8) | pm(0);
    }
    if (ok)
        gRT->CreateBitmap(D2D1::SizeU(UINT32(px), UINT32(px)), bits.data(), UINT32(px * 4),
                          D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), float(ui.dpi),
                                                 float(ui.dpi)),
                          &gLogo);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    DestroyIcon(icon);
    return gLogo;
}

void PaintButton(const D2D1_RECT_F& r, const std::wstring& text, bool hot, bool primary, float a = 1)
{
    if (primary) {
        FillRound(r, 6, hot ? col::accentHover : col::accentFill, a);
        Label(text, r, 13, 600, col::white, kCenter | kMiddle, a);
    } else {
        FillRound(r, 6, hot ? col::ctrlHover : col::ctrl, a);
        StrokeRound(r, 6, col::ctrlStroke, 1, a);
        Label(text, r, 13, 400, col::text, kCenter | kMiddle, a);
    }
}

void PaintToggle(const D2D1_RECT_F& r, float t, bool on, bool hot, float a)
{
    const float mid = Cy(r);
    Label(on ? L"On" : L"Off", R(r.left, r.top, Wd(r) - 56, Ht(r)), 13, 400, col::text2, kRight | kMiddle, a);
    const D2D1_RECT_F sw = R(r.right - 44, mid - 11, 44, 22);
    if (t < 1) {
        FillRound(sw, 11, hot ? col::ctrlHover : col::ctrl, a * (1 - t));
        StrokeRound(sw, 11, col::text3, 1.2f, a * (1 - t));
    }
    if (t > 0) FillRound(sw, 11, hot ? col::accentHover : col::accentFill, a * t);
    Disc(sw.left + 11 + 22 * t, mid, hot ? 7.5f : 7, Mix(col::text2, col::white, t), a);
}

void PaintSegments(const D2D1_RECT_F& r, const std::vector<D2D1_RECT_F>& parts, const std::vector<std::wstring>& labels, int sel,
                   Zone zone, int id, float a)
{
    FillRound(r, 7, col::ctrl, a);
    StrokeRound(r, 7, col::ctrlStroke, 1, a);
    for (size_t i = 0; i < parts.size() && i < labels.size(); ++i) {
        const bool on = int(i) == sel;
        if (on) FillRound(parts[i], 5, col::accentFill, a);
        else if (Hot(zone, id, int(i))) FillRound(parts[i], 5, col::ctrlHover, a);
        Label(labels[i], parts[i], 13, on ? 600 : 400, on ? col::white : col::text, kCenter | kMiddle, a);
    }
}

void PaintSlider(const D2D1_RECT_F& r, int v, int lo, int hi, const std::wstring& value, bool hot, float a)
{
    const D2D1_RECT_F t = Track(r);
    const float mid = Cy(r), f = hi > lo ? float(v - lo) / float(hi - lo) : 0;
    const float tx = t.left + std::clamp(f, 0.f, 1.f) * Wd(t);
    FillRound(R(t.left, mid - 2, Wd(t), 4), 2, col::ctrlStroke, a);
    FillRound(R(t.left, mid - 2, tx - t.left, 4), 2, col::accentFill, a);
    Disc(tx, mid, 10, col::thumb, a);
    Ring(tx, mid, 10, col::ctrlStroke, 1, a);
    Disc(tx, mid, hot ? 6.5f : 5.5f, col::accent, a);
    Label(value, R(r.right - 74, r.top, 74, Ht(r)), 13, 600, col::text, kRight | kMiddle, a);
}

void PaintDropdown(const D2D1_RECT_F& r, const std::wstring& text, bool hot, bool open, float a)
{
    FillRound(r, 6, hot || open ? col::ctrlHover : col::ctrl, a);
    StrokeRound(r, 6, open ? col::accent : col::ctrlStroke, 1, a);
    Label(text, R(r.left + 12, r.top, Wd(r) - 46, Ht(r)), 13, 400, col::text, kMiddle | kDots, a);
    Glyph(0xE70D, r.right - 18, Cy(r), 10, col::text2, a);
}

// A key and its modifiers as keycaps: Ctrl + Shift + S.
void DrawChord(const Chord& c, float x, float cy, float a = 1, bool warn = false, const CapSize& z = kCap)
{
    const auto parts = KeyParts(c);
    const float top = cy - (z.h + 1) / 2;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) {
            Label(L"+", R(x, cy - 10, z.plus, 20), z.font - 0.5f, 400, col::text3, kCenter | kMiddle, a);
            x += z.plus;
        }
        const float w = KeycapWidth(parts[i], z);
        FillRound(R(x, top, w, z.h + 2), 5, col::keycapEdge, a);
        FillRound(R(x, top, w, z.h), 5, col::keycap, a);
        StrokeRound(R(x, top, w, z.h), 5, warn ? col::warn : col::keycapStroke, 1, a);
        Label(parts[i], R(x, top, w, z.h), z.font, 600, warn ? col::warn : col::text, kCenter | kMiddle, a);
        x += w;
    }
}

void DrawAxisChip(const AxisChip& c, float x, float cy, float a = 1)
{
    const wchar_t* dev = c.kind == kInput3dMouse ? L"3D" : L"Pad";
    const float w = AxisChipWidth(c), dw = Measure(dev, 10.5f, 700).width;
    const D2D1_RECT_F r = R(x, cy - 12, w, 24);
    FillRound(r, 12, col::accentSoft, a);
    StrokeRound(r, 12, col::accent, 1, a * 0.55f);
    Label(dev, R(x + 10, r.top, dw + 2, 24), 10.5f, 700, col::accent, kMiddle, a);
    Label(c.text, R(x + 16 + dw, r.top, w - dw - 22, 24), 12, 600, col::text, kMiddle, a);
}

// A key this item has that goes to another one above it (in the same keymap): this one never gets it.
bool Shadowed(int item, const Chord& c)
{
    const KeyItem& k = g.keys[size_t(item)];
    for (int j = 0; j < item; ++j) {
        const KeyItem& o = g.keys[size_t(j)];
        if (SameScope(k, o) && std::find(o.now.begin(), o.now.end(), c) != o.now.end()) return true;
    }
    return false;
}

// What gives an action, at its place on the row: a key that goes to another action in amber; the mouse's in an outline.
void DrawCap(const Cap& c, int item)
{
    switch (c.what) {
    case Cap::Key: DrawChord(c.key, c.x, c.cy, 1, Shadowed(item, c.key)); break;
    case Cap::Axis: DrawAxisChip(c.axis, c.x, c.cy); break;
    case Cap::Hand: {
        const D2D1_RECT_F r = R(c.x, c.cy - 12, c.w, 24);
        StrokeRound(r, 12, col::keycapStroke);
        Label(c.text, r, 12, 400, col::text2, kCenter | kMiddle);
        break;
    }
    case Cap::None: Label(c.text, R(c.x, c.cy - 12, c.w, 24), 12.5f, 400, col::text3, kMiddle); break;
    }
}

void PaintControl(const CardBox& c)
{
    const int id = c.id;
    const Item& it = kItems[id];
    const float a = Disabled(id) ? 0.38f : 1.f;
    const int v = Get(Id(id), g.now);
    switch (it.kind) {
    case Kind::Toggle: PaintToggle(c.ctrl, ui.knob[id], v != 0, Hot(zControl, id), a); break;
    case Kind::GpuBusy: {
        PaintToggle(c.ctrl, ui.knob[id], v != 0, Hot(zControl, id), a);
        const float sa = a * (v ? 1.f : 0.38f);
        Label(L"Make way at", c.subLabel, 13, 400, col::text2, kMiddle, sa);
        const int at = v ? v : gBusyLast;
        PaintSlider(c.sub, at, 10, 100, std::to_wstring(at) + L" % busy", Hot(zSub, id), sa);
        break;
    }
    case Kind::Threads: {
        const int used = ThreadsUsed(v);
        PaintSlider(c.ctrl, used, 1, Hw(), std::to_wstring(used) + L" of " + std::to_wstring(Hw()), Hot(zControl, id), a);
        Label(L"Saved as", c.subLabel, 13, 400, col::text2, kMiddle, a);
        const auto modes = ThreadModes();
        PaintSegments(c.sub, c.subParts, {modes[0], modes[1]}, v <= 0 ? 0 : 1, zSub, id, a);
        break;
    }
    case Kind::Segments: {
        std::vector<std::wstring> labels;
        for (const Opt& o : gOpts[id]) labels.push_back(o.label);
        PaintSegments(c.ctrl, c.parts, labels, OptIndex(id, v), zControl, id, a);
        break;
    }
    case Kind::Dropdown: PaintDropdown(c.ctrl, ValueText(id, g.now), Hot(zControl, id), ui.popId == id, a); break;
    case Kind::Slider: {
        const SliderRange r = RangeOf(id);
        PaintSlider(c.ctrl, v, r.lo, r.hi, SliderText(id, v), Hot(zControl, id), a);
        break;
    }
    case Kind::Stepper: {
        FillRound(c.ctrl, 6, col::ctrl, a);
        StrokeRound(c.ctrl, 6, col::ctrlStroke, 1, a);
        for (int i = 0; i < 2; ++i) {
            const bool can = i ? v < 65536 : v > 16;
            if (can && Hot(zControl, id, i)) FillRound(Inset(c.parts[size_t(i)], 2, 2), 5, col::ctrlHover, a);
            Glyph(i ? 0xE710 : 0xE738, Cx(c.parts[size_t(i)]), Cy(c.ctrl), 11, col::text, a * (can ? 1.f : 0.35f));
        }
        FillR(R(c.parts[0].right, c.ctrl.top + 7, 1, 20), col::ctrlStroke, a);
        FillR(R(c.parts[1].left - 1, c.ctrl.top + 7, 1, 20), col::ctrlStroke, a);
        Label(MemorySizeText(uint64_t(v) << 20), {c.parts[0].right, c.ctrl.top, c.parts[1].left, c.ctrl.bottom}, 13, 600, col::text,
              kCenter | kMiddle, a);
        break;
    }
    case Kind::Swatches: {
        const int at = OptIndex(id, v);
        if (at >= 0) Label(gOpts[id][size_t(at)].label, R(c.ctrl.left, c.ctrl.top, 64, Ht(c.ctrl)), 13, 400, col::text2, kRight | kMiddle, a);
        for (size_t i = 0; i < c.parts.size() && i < gOpts[id].size(); ++i) {
            const D2D1_RECT_F& p = c.parts[i];
            if (int(i) == at) StrokeRound(Inset(p, -4, -4), 10, col::accent, 2, a);
            else if (Hot(zControl, id, int(i))) StrokeRound(Inset(p, -3, -3), 9, col::text3, 1, a);
            FillRound(p, 7, gOpts[id][i].color, a);
            StrokeRound(p, 7, col::ctrlStroke, 1, a);
        }
        break;
    }
    case Kind::Path: {
        PaintButton(c.ctrl, L"Browse…", Hot(zControl, id), false, a);
        const bool focus = GetFocus() == PathEdit(id);
        FillRound(c.sub, 6, col::ctrl, a);
        StrokeRound(c.sub, 6, focus ? col::accent : col::ctrlStroke, 1, a);
        if (focus) FillRound(R(c.sub.left + 3, c.sub.bottom - 2.5f, Wd(c.sub) - 6, 2), 1, col::accent);
        if (!Str(Id(id), g.now)->empty()) {
            if (Hot(zClear, id)) FillRound(c.clear, 5, col::ctrlHover, a);
            Glyph(0xE711, Cx(c.clear), Cy(c.clear), 10, col::text2, a);
        }
        break;
    }
    }
    if (Focused(zControl, id)) FocusRing(it.kind == Kind::Toggle || it.kind == Kind::GpuBusy ? R(c.ctrl.right - 44, Cy(c.ctrl) - 11, 44, 22) : c.ctrl,
                                         it.kind == Kind::Toggle || it.kind == Kind::GpuBusy ? 11.f : 7.f);
    if (Focused(zSub, id)) FocusRing(c.sub, 7);
}

// A kind's device and its axes, live: a bar each from its centre with the dead zone shaded about it, and under it the
// actions the axis drives. Drawn whether the kind is on or off: what an axis does is seen before it is turned on.
void PaintMeter(const CardBox& c, int kind)
{
    const Live& L = gLive[kind];
    const InputDevice& dev = g.now.s.input[kind];
    std::wstring line;
    if (!L.device) {
        line = kind == kInput3dMouse ? L"No 3D mouse found. Plug one in and its axes move here."
                                     : L"No joystick or gamepad found. Plug one in and its axes move here.";
    } else {
        line = !L.name.empty() ? L.name : IsTestDevice(L.device) ? L"Test device" : kind == kInput3dMouse ? L"A 3D mouse" : L"A game controller";
        if (L.count > 1) line += L" and " + std::to_wstring(L.count - 1) + L" more";
        line += L"  ·  what its axes and buttons do is on the Keys & help page";
    }
    Label(line, c.subLabel, 12.5f, 400, L.device ? col::text2 : col::text3, kMiddle | kDots);
    static const wchar_t* const kAct[kActCount] = {L"Pan ↔", L"Pan ↕", L"Zoom", L"Pan ↔", L"Pan ↕", L"Hue", L"Saturation",
                                                   L"Browse", L"Frames", L"Colour map"};
    const float gap = 14, w = (Wd(c.sub) - gap * float(kInputAxes - 1)) / float(kInputAxes);
    const float dead = float(dev.deadZone) / 100.f;
    for (uint32_t i = 0; i < kInputAxes; ++i) {
        const D2D1_RECT_F cell = R(c.sub.left + (w + gap) * float(i), c.sub.top, w, Ht(c.sub));
        const bool has = L.device && ((L.axes >> i) & 1);
        const float a = has ? 1.f : 0.35f, v = has ? std::clamp(L.axis[i], -1.f, 1.f) : 0.f;
        const bool past = std::fabs(v) > dead;
        Label(InputAxisName(InputAxis(i + 1)), R(cell.left, cell.top, w, 16), 12, 600, past ? col::text : col::text2, kCenter | kMiddle, a);
        const D2D1_RECT_F bar = R(cell.left, cell.top + 20, w, 8);
        const float mid = Cx(bar), half = Wd(bar) / 2;
        FillRound(bar, 4, col::ctrlStroke, a);
        if (dead > 0) FillR(R(mid - half * dead, bar.top, half * dead * 2, Ht(bar)), col::text3, a * 0.55f);
        if (v != 0) {
            const float x = mid + half * v;
            FillRound(R(std::min(mid, x), bar.top, std::fabs(x - mid), Ht(bar)), 4, past ? col::accentFill : col::text3, a);
        }
        FillR(R(mid - 0.5f, bar.top - 2, 1, Ht(bar) + 4), col::text2, a);
        std::wstring does;
        for (int k = 0; k < kActCount; ++k)
            if (uint32_t(dev.act[k].axis) == i + 1) {
                if (!does.empty()) does += L"\n";
                does += kAct[k];
                if (dev.act[k].invert) does += L" rev.";
            }
        Label(does.empty() ? L"–" : does, R(cell.left - gap / 2, cell.top + 32, w + gap, 32), 11.5f, does.empty() ? 400 : 600,
              does.empty() ? col::text3 : dev.on ? col::accent : col::text2, kCenter, a);
    }
}

void PaintCard(const CardBox& c)
{
    const int id = c.id;
    const Item& it = kItems[id];
    const bool hot = ui.hoverV.z >= zCard && ui.hoverV.z <= zResetLink && ui.hoverV.a == id;
    FillRound(c.card, 8, hot ? col::cardHover : col::card);
    StrokeRound(c.card, 8, col::stroke);
    gRT->PushAxisAlignedClip(Inset(c.card, 1, 1), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const float mid = c.card.top + c.rowH / 2;
    Glyph(it.icon, c.card.left + 29, mid, 18, Disabled(id) ? col::text3 : col::text2);
    Label(it.title, c.title, 14.5f, 600, Disabled(id) ? col::text2 : col::text, kWrap);
    if (NotDefault(id)) Disc(c.title.left + c.titleW + 9, c.title.top + Ht(c.title) / 2 + 0.5f, 3.5f, col::accent);
    for (const Cap& k : c.caps) DrawChord(k.key, k.x, k.cy, 1, Shadowed(gCmdKey[id], k.key), kCapSmall);
    Label(it.desc, c.desc, 12.5f, 400, col::text2, kWrap);
    if (!Empty(c.need)) Label(NeedText(id), c.need, 12, 400, col::warn, kWrap);
    PaintControl(c);
    if (const int kind = MeterOf(id); kind >= 0) PaintMeter(c, kind);
    if (Hot(zChevron, id)) FillRound(c.chevron, 6, col::ctrlHover);
    Glyph(ui.open[id] ? 0xE70E : 0xE70D, Cx(c.chevron), Cy(c.chevron), 11, col::text2);
    if (Focused(zChevron, id)) FocusRing(c.chevron, 6);
    if (const float a = ui.openT[id]; a > 0.001f) {
        FillR(R(c.title.left, c.base, c.card.right - 20 - c.title.left, 1), col::stroke, a);
        Paragraphs(it.help, c.help, true, a);
        if (!Empty(c.keyLine)) {
            Label(g.keys[size_t(gCmdKey[id])].now.empty() ? L"Key: none" : L"Key:", c.keyLine, 12.5f, 400, col::text3, kMiddle, a);
            for (const Cap& k : c.lineCaps) DrawChord(k.key, k.x, k.cy, a, Shadowed(gCmdKey[id], k.key), kCapSmall);
            Label(g.keys[size_t(gCmdKey[id])].now.empty() ? L"Give it one" : L"Change", c.keyLink, 12.5f, 600,
                  Hot(zCardKey, id) ? col::text : col::accent, kMiddle, a);
        }
        Label(L"Default: " + ValueText(id, g.def), c.def, 12.5f, 400, col::text3, kDots, a);
        if (NotDefault(id)) Label(L"Reset to default", c.reset, 12.5f, 600, Hot(zResetLink, id) ? col::text : col::accent, 0, a);
        Label(WhereText(id), c.where, 12, 400, col::text3, kWrap, a);
    }
    gRT->PopAxisAlignedClip();
}

D2D1_RECT_F ScrollThumb()
{
    if (ui.contentH <= ui.viewH + 0.5f) return {};
    const float th = std::max(36.f, ui.viewH * ui.viewH / ui.contentH);
    const float ty = ui.scroll / MaxScroll() * (ui.viewH - th);
    return R(ui.viewW - 13, ty + 3, 10, th - 6);
}

// The topics and their rows, on the page itself or among a search's results.
void PaintKeyGroups()
{
    const float top = ui.scroll, bottom = ui.scroll + ui.viewH;
    const bool page = KeysPage();
    for (const KeyGroup& gr : ui.groups) {
        if (gr.card.bottom < top || gr.headY > bottom) continue;
        const float x = gr.card.left;
        Label(gr.title, R(x + 2, gr.headY, Wd(gr.card), page ? 24.f : 22.f), page ? 15.f : 13.f, 600, page ? col::text : col::text2, kMiddle);
        for (const auto& [id, r] : gr.links) {
            const uint32_t c = Hot(zTopicSetting, id) ? col::text : col::accent;
            Glyph(0xE713, r.left + 7, Cy(r), 12, c);
            Label(kItems[id].title, R(r.left + 20, r.top, Wd(r) - 20, Ht(r)), 12.5f, 600, c, kMiddle);
        }
        if (!Empty(gr.intro)) Label(kTopics[gr.topic].intro, gr.intro, 12.5f, 400, col::text2, kWrap);
        FillRound(gr.card, 8, col::card);
        StrokeRound(gr.card, 8, col::stroke);
        for (size_t i = 0; i < gr.rows.size(); ++i) {
            const KeyRow& row = gr.rows[i];
            if (row.r.bottom < top || row.r.top > bottom) continue;
            const KeyItem& k = g.keys[size_t(row.item)];
            const bool sel = row.item == ui.sel;
            if (i) FillR(R(row.r.left + 16, row.r.top, Wd(row.r) - 32, 1), col::stroke, 0.8f);
            if (sel) {
                FillRound(Inset(row.r, 4, 3), 6, col::accentSoft);
                FillRound(R(row.r.left + 4, Cy(row.r) - 8, 3, 16), 1.5f, col::accent);
            } else if (Hot(zKeyRow, row.item)) {
                FillRound(Inset(row.r, 4, 3), 6, col::cardHover);
            }
            if (!RowDefault(k)) Disc(row.r.left + 17, row.title.top + 9.5f, 3.5f, col::accent);
            Label(RowTitle(k), row.title, 13.5f, 600, col::text, kWrap);
            if (const wchar_t* about = RowAbout(k)) Label(about, row.about, 12.5f, 400, col::text2, kWrap);
            for (const Cap& c : row.caps) DrawCap(c, row.item);
            if (sel && Focused(zKeyList)) FocusRing(Inset(row.r, 4, 3), 6);
        }
    }
}

void PaintKeys()
{
    if (!g.keysError.empty() || ui.groups.empty()) {
        const std::wstring text = !g.keysError.empty() ? g.keysError : L"No action matches “" + Trim(ui.keyQuery) + L"”.";
        Glyph(!g.keysError.empty() ? 0xE7BA : 0xE721, ui.viewW / 2, 70, 30, col::text3);
        Label(text, R(40, 100, ui.viewW - 80, 60), 14, 400, col::text2, kCenter | kWrap);
        return;
    }
    for (const auto& [topic, r] : ui.topicChips) {
        const bool hot = Hot(zTopic, topic);
        FillRound(r, 14, hot ? col::ctrlHover : col::ctrl);
        StrokeRound(r, 14, col::ctrlStroke);
        Label(kTopics[topic].chip, r, 12.5f, 400, col::text, kCenter | kMiddle);
        if (Focused(zTopic, topic)) FocusRing(r, 14);
    }
    PaintKeyGroups();
}

// A type: its tick, its extension, and under it the app a double-click opens it in (a link to choose another, in
// amber, where that is not Deneb).
void PaintTypeChip(int i)
{
    const TypeItem& t = g.types[size_t(i)];
    const D2D1_RECT_F& r = ui.typeChips[size_t(i)];
    const bool hot = CanTick() && (Hot(zTypeChip, i) || Hot(zTypeApp, i));
    if (t.now && CanTick()) {
        FillRound(r, 6, hot ? Mix(col::accentSoft, col::accent, 0.08f) : col::accentSoft);
        StrokeRound(r, 6, Mix(col::accentSoft, col::accent, 0.45f));
    } else {
        FillRound(r, 6, hot ? col::ctrlHover : col::ctrl);
        StrokeRound(r, 6, col::ctrlStroke);
    }
    float tx = r.left + 12;
    if (CanTick()) {
        const D2D1_RECT_F box = R(r.left + 12, r.top + 10, 16, 16);
        if (t.now) {
            FillRound(box, 3, col::accentFill);
            Glyph(0xE73E, Cx(box), Cy(box), 10, col::white);
        } else {
            StrokeRound(box, 3, hot ? col::text2 : col::text3, 1.2f);
        }
        tx = r.left + 36;
    }
    Label(L"." + t.ext, R(tx, r.top + 6, r.right - 14 - tx, 22), 13.5f, 600, t.now || !CanTick() ? col::text : col::text2, kDots);
    uint32_t c = col::text3;
    if (t.now != t.was) c = col::accent;
    else if (t.st.deneb) c = col::good;
    else if (ChoosableApp(i)) c = Hot(zTypeApp, i) ? col::text : col::warn;
    Label(AppText(i), ui.typeApps[size_t(i)], 11.5f, 400, c, kDots);
    if (t.now != t.was) Disc(r.right - 9, r.top + 9, 3, col::accent);
    if (Focused(zTypeGrid) && ui.typeCur == i) FocusRing(r, 6);
}

void PaintTypes()
{
    const float top = ui.scroll, bottom = ui.scroll + ui.viewH;
    if (const D2D1_RECT_F& c = ui.typeCard; c.bottom >= top) {
        FillRound(c, 8, col::card);
        StrokeRound(c, 8, col::stroke);
        Glyph(0xE7AC, c.left + 29, ui.typeTitle.top + 11, 18, col::text2);
        Label(gTypeTexts.title, ui.typeTitle, 14.5f, 600, col::text, kWrap);
        Label(gTypeTexts.desc, ui.typeDesc, 12.5f, 400, col::text2, kWrap);
        if (!Empty(ui.typeNote)) Label(gTypeTexts.note, ui.typeNote, 12, 400, col::warn, kWrap);
        PaintButton(ui.typeWin, L"Default apps", Hot(zTypeWin), false);
        if (Focused(zTypeWin)) FocusRing(ui.typeWin, 6);
    }
    for (size_t gi = 0; gi < ui.typeGroups.size(); ++gi) {
        const TypeGroupBox& b = ui.typeGroups[gi];
        if (b.card.bottom < top || b.head.top > bottom) continue;
        const std::wstring name = TypeGroupName(b.group);
        const float nw = Measure(name, 13, 600).width;
        Label(name, b.head, 13, 600, col::text, kMiddle);
        Label(GroupCountText(b), R(b.head.left + nw + 10, b.head.top, 120, Ht(b.head)), 12, 400, col::text3, kMiddle);
        if (!Empty(b.link)) Label(GroupLinkText(b), b.link, 12.5f, 600, Hot(zTypeGroup, int(gi)) ? col::text : col::accent, kMiddle);
        FillRound(b.card, 8, col::card);
        StrokeRound(b.card, 8, col::stroke);
        for (int k = 0; k < b.count; ++k) {
            const D2D1_RECT_F& r = ui.typeChips[size_t(b.first + k)];
            if (r.bottom >= top && r.top <= bottom) PaintTypeChip(b.first + k);
        }
    }
}

void PaintView()
{
    FillR(R(0, 0, ui.viewW, ui.viewH), col::bg);
    gRT->SetTransform(D2D1::Matrix3x2F::Translation(0, -ui.scroll));
    if (KeysPage()) {
        PaintKeys();
    } else if (TypesPage()) {
        PaintTypes();
    } else {
        for (const Heading& h : ui.heads) {
            float hx = h.r.left;
            if (h.icon) {
                Glyph(h.icon, hx + 8, Cy(h.r), 14, col::accent);
                hx += 26;
            }
            Label(h.text, R(hx, h.r.top, Wd(h.r), Ht(h.r)), 13, 600, col::text, kMiddle);
        }
        for (const CardBox& c : ui.cards)
            if (c.card.bottom >= ui.scroll && c.card.top <= ui.scroll + ui.viewH) PaintCard(c);
        if (Searching()) {
            PaintKeyGroups();
            if (ui.cards.empty() && ui.groups.empty()) {
                Glyph(0xE721, ui.viewW / 2, 34, 30, col::text3);
                Label(L"Nothing matches “" + Trim(WindowText(ui.search)) + L"”.", R(32, 62, ui.viewW - 64, 24), 14, 400, col::text2, kCenter);
                const float tw = Wd(ui.typesLink);
                ui.typesLink.left = (ui.viewW - tw) / 2;
                ui.typesLink.right = ui.typesLink.left + tw;
            }
            if (!ui.typesQuery.empty()) {
                Label(TypesLinkText(), ui.typesLink, 13, 600, Hot(zSearchTypesLink) ? col::text : col::accent, kMiddle);
                if (Focused(zSearchTypesLink)) FocusRing(ui.typesLink, 4);
            }
        }
    }
    gRT->SetTransform(D2D1::Matrix3x2F::Identity());
    if (ui.scroll > 0.5f) {  // a shade under the header once the page is scrolled
        ID2D1GradientStopCollection* stops = nullptr;
        const D2D1_GRADIENT_STOP s[2] = {{0, Col(0, 0.45f)}, {1, Col(0, 0)}};
        if (SUCCEEDED(gRT->CreateGradientStopCollection(s, 2, &stops))) {
            ID2D1LinearGradientBrush* lb = nullptr;
            if (SUCCEEDED(gRT->CreateLinearGradientBrush({{0, 0}, {0, 12}}, stops, &lb))) {
                gRT->FillRectangle(R(0, 0, ui.viewW, 12), lb);
                lb->Release();
            }
            stops->Release();
        }
    }
    if (const D2D1_RECT_F t = ScrollThumb(); !Empty(t)) {
        const bool hot = ui.hoverV.z == zScroll || ui.drag.z == zScroll;
        FillRound(hot ? t : Inset(t, 2, 0), hot ? 5.f : 3.f, col::white, hot ? 0.34f : 0.16f);
    }
}

void PaintEditor()
{
    const D2D1_RECT_F& e = ui.editor;
    FillR(e, col::panel);
    FillR(R(e.left, e.top, Wd(e), 1), col::stroke);
    if (Empty(e)) return;
    const float x0 = e.left + 32;
    const KeyItem& k = g.keys[size_t(ui.sel)];
    const float titleW = ui.keyDefault.left - x0 - 16;
    Label(RowTitle(k), R(x0, e.top + 14, titleW, 26), 17, 600, col::text, kDots | kMiddle);
    Label(k.keyless ? SectionTitle(k.section)
                    : (k.section == L"Instance" || k.section == L"Browse" ? SectionTitle(k.section) : SectionTitle(k.section) + L" › " + k.name) +
                          L"   ·   deneb_keys.ini: [" + k.section + L"]",
          R(x0, e.top + 41, titleW, 18), 12, 400, col::text3, kDots);
    const bool canDefault = !RowDefault(k), canClear = !RowEmpty(k);
    PaintButton(ui.keyDefault, L"Reset to default", canDefault && Hot(zKeyDefault), false, canDefault ? 1.f : 0.4f);
    PaintButton(ui.keyClear, L"Remove all", canClear && Hot(zKeyClear), false, canClear ? 1.f : 0.4f);
    if (Focused(zKeyDefault)) FocusRing(ui.keyDefault, 6);
    if (Focused(zKeyClear)) FocusRing(ui.keyClear, 6);
    if (Hot(zKeyClose)) FillRound(ui.keyClose, 6, col::ctrlHover);
    Glyph(0xE711, Cx(ui.keyClose), Cy(ui.keyClose), 11, col::text2);
    const std::vector<AxisChip> axes = AxisChips(k);
    for (size_t i = 0; i < ui.chips.size() && i < k.now.size() + axes.size(); ++i) {
        const D2D1_RECT_F& c = ui.chips[i];
        FillRound(c, 8, col::ctrl);
        StrokeRound(c, 8, col::ctrlStroke);
        if (i < k.now.size()) DrawChord(k.now[i], c.left + 11, Cy(c), 1, Shadowed(ui.sel, k.now[i]));
        else DrawAxisChip(axes[i - k.now.size()], c.left + 11, Cy(c));
        if (Hot(zKeyChipX, ui.sel, int(i))) FillRound(ui.chipX[i], 5, col::ctrlHover);
        Glyph(0xE711, Cx(ui.chipX[i]), Cy(ui.chipX[i]), 10, col::text2);
    }
    const D2D1_RECT_F& cap = ui.capture;
    if (ui.capturing) {
        FillRound(cap, 8, col::accentSoft);
        StrokeRound(cap, 8, col::accent, 1.5f);
        Glyph(0xE765, cap.left + 22, Cy(cap), 14, col::accent);
        const wchar_t* prompt = k.keyless ? L"Push, tilt or twist the cap, or move a stick…"
                                : k.act >= 0 ? L"Press a key or a button, or move an axis…" : L"Press a key or a button, or turn the wheel…";
        Label(prompt, R(cap.left + 42, cap.top, Wd(cap) - 50, Ht(cap)), 13, 600, col::accent, kMiddle | kDots);
    } else {
        FillRound(cap, 8, Hot(zKeyCapture) ? col::ctrlHover : col::panel);
        StrokeRound(cap, 8, col::text3, 1.2f, 1, gDash);
        Glyph(0xE710, cap.left + 22, Cy(cap), 12, col::text2);
        Label(k.keyless ? L"Add an axis" : L"Add an input", R(cap.left + 42, cap.top, Wd(cap) - 50, Ht(cap)), 13, 600, col::text, kMiddle);
    }
    if (Focused(zKeyCapture)) FocusRing(cap, 8);
    const EditorText note = EditorNote();
    if (note.glyph) Glyph(note.glyph, x0 + 8, ui.keyNoteBox.top + 9, 13, note.color);
    Label(note.text, note.glyph ? ui.keyNoteBox : R(x0, ui.keyNoteBox.top, Wd(ui.keyNoteBox) + 24, Ht(ui.keyNoteBox)), 12.5f, 400, note.color, kWrap);
}

void PaintMain()
{
    FillR(R(0, 0, ui.W, ui.H), col::bg);
    FillR(R(0, 0, kSideW, ui.H), col::side);
    // The sidebar: Deneb, the search box, the pages, the files.
    if (ID2D1Bitmap* b = Logo()) gRT->DrawBitmap(b, R(22, 24, 36, 36));
    Label(L"Deneb", R(70, 21, kSideW - 80, 24), 17, 600, col::text, 0, 1, kFamTitle);
    Label(L"Settings", R(70, 44, kSideW - 80, 18), 12.5f, 400, col::text2);
    const bool sf = GetFocus() == ui.search;
    FillRound(ui.searchBox, 6, col::ctrl);
    StrokeRound(ui.searchBox, 6, sf ? col::accent : col::ctrlStroke);
    if (sf) FillRound(R(ui.searchBox.left + 3, ui.searchBox.bottom - 2.5f, Wd(ui.searchBox) - 6, 2), 1, col::accent);
    Glyph(0xE721, ui.searchBox.left + 19, Cy(ui.searchBox), 13, col::text3);
    for (int p = 0; p < kPageCount; ++p) {
        const D2D1_RECT_F& n = ui.nav[p];
        const bool on = ui.page == p;
        if (on) FillRound(n, 6, col::accentSoft);
        else if (Hot(zNav, p)) FillRound(n, 6, col::navHover);
        if (on) FillRound(R(n.left, Cy(n) - 9, 3, 18), 1.5f, col::accent);
        Glyph(kPages[p].icon, n.left + 25, Cy(n), 16, on ? col::accent : col::text2);
        Label(kPages[p].name, R(n.left + 50, n.top, Wd(n) - 56, Ht(n)), 13.5f, on ? 600 : 400, on ? col::text : col::text2, kMiddle | kDots);
        if (Focused(zNav, p)) FocusRing(n, 6);
    }
    const std::wstring note = L"Apply and OK change the Deneb windows that are open at once.";
    const float noteH = Measure(note, 11.5f, 400, kSideW - 48, true).height;
    Label(note, R(24, ui.folderLink.top - 12 - noteH, kSideW - 48, noteH), 11.5f, 400, col::text3, kWrap);
    Label(L"Open the settings folder", ui.folderLink, 12.5f, 600, Hot(zFolderLink) ? col::text : col::accent, kMiddle);
    Label(L"Deneb " DENEB_VERSION, R(24, ui.H - 32, kSideW - 48, 18), 11.5f, 400, col::text3);
    // The header.
    const float hx = kSideW + 32, titleW = (KeysPage() ? ui.resetAll.left : !Empty(ui.typesAll) ? ui.typesAll.left : ui.W - 32) - hx - 16;
    std::wstring title, subtitle;
    if (Searching()) {
        title = L"Search";
        size_t actions = 0;
        for (const KeyGroup& gr : ui.groups) actions += gr.rows.size();
        const size_t n = ui.cards.size();
        const std::wstring q = L"“" + Trim(WindowText(ui.search)) + L"”";
        const auto count = [](size_t c, const wchar_t* what) { return std::to_wstring(c) + L" " + what + (c == 1 ? L"" : L"s"); };
        subtitle = !n && !actions ? L"Nothing matches " + q
                                  : (n ? count(n, L"setting") : L"") + (n && actions ? L" and " : L"") + (actions ? count(actions, L"action") : L"") +
                                        (n + actions == 1 ? L" matches " : L" match ") + q;
    } else {
        title = kPages[ui.page].name;
        subtitle = kPages[ui.page].subtitle;
    }
    Label(title, R(hx, 22, titleW, 42), 28, 600, col::text, kDots | kMiddle, 1, kFamTitle);
    Label(subtitle, R(hx, 68, ui.W - hx - 32, 22), 13.5f, 400, col::text2, kDots);
    if (KeysPage()) {
        const bool kf = GetFocus() == ui.keyFind;
        FillRound(ui.keyFindBox, 6, col::ctrl);
        StrokeRound(ui.keyFindBox, 6, kf ? col::accent : col::ctrlStroke);
        if (kf) FillRound(R(ui.keyFindBox.left + 3, ui.keyFindBox.bottom - 2.5f, Wd(ui.keyFindBox) - 6, 2), 1, col::accent);
        Glyph(0xE721, ui.keyFindBox.left + 19, Cy(ui.keyFindBox), 13, col::text3);
        const bool can = !g.keys.empty();
        PaintButton(ui.resetAll, L"Reset keys", can && Hot(zKeysResetAll), false, can ? 1.f : 0.4f);
        if (Focused(zKeysResetAll)) FocusRing(ui.resetAll, 6);
        PaintEditor();
    }
    if (!Empty(ui.typesAll)) {
        PaintButton(ui.typesAll, L"Select all", Hot(zTypesAll), false);
        PaintButton(ui.typesNone, L"Clear all", Hot(zTypesNone), false);
        if (Focused(zTypesAll)) FocusRing(ui.typesAll, 6);
        if (Focused(zTypesNone)) FocusRing(ui.typesNone, 6);
    }
    // The footer.
    FillR(R(kSideW, ui.H - kFootH, ui.W - kSideW, kFootH), col::bg);
    FillR(R(kSideW, ui.H - kFootH, ui.W - kSideW, 1), col::stroke);
    const int n = Pending();
    const D2D1_RECT_F st = R(hx, ui.H - kFootH, ui.cancel.left - hx - 16, kFootH);
    if (n) {
        const std::wstring count = std::to_wstring(n) + (n == 1 ? L" change" : L" changes") + L" not saved yet";
        if (ui.edgeNote.empty()) {
            Disc(hx + 4, Cy(st), 4, col::accent);
            Label(count, Inset(st, 16, 0), 13, 600, col::text, kMiddle | kDots);
        } else {  // and under it the part that gave its edge up
            Disc(hx + 4, Cy(st) - 10, 4, col::accent);
            Label(count, R(st.left + 16, Cy(st) - 21, Wd(st) - 16, 22), 13, 600, col::text, kMiddle | kDots);
            Label(ui.edgeNote, R(st.left + 16, Cy(st) + 1, Wd(st) - 16, 20), 12, 400, col::text2, kMiddle | kDots);
        }
    } else if (ui.saved) {
        Glyph(0xE73E, hx + 7, Cy(st), 13, col::good);
        const std::wstring done = !ui.told ? L"Saved."
                                  : ui.told == 1 ? L"Saved, and the open Deneb window took it."
                                                 : L"Saved, and the " + std::to_wstring(ui.told) + L" open Deneb windows took it.";
        Label(done, R(st.left + 22, st.top, Wd(st) - 22, Ht(st)), 12.5f,
              400, col::text2, kMiddle | kDots);
    } else {
        Label(L"No changes yet", st, 12.5f, 400, col::text3, kMiddle);
    }
    PaintButton(ui.cancel, L"Cancel", Hot(zCancel), false);
    PaintButton(ui.apply, L"Apply", n && Hot(zApply), false, n ? 1.f : 0.4f);
    PaintButton(ui.ok, L"OK", Hot(zOk), true);
    if (Focused(zCancel)) FocusRing(ui.cancel, 6);
    if (Focused(zApply)) FocusRing(ui.apply, 6);
    if (Focused(zOk)) FocusRing(ui.ok, 6);
}

void PaintPopup()
{
    FillR(R(0, 0, ui.popW, ui.popH), col::popup);
    if (ui.popFrame) StrokeRound(R(0, 0, ui.popW, ui.popH), 0, col::ctrlStroke);
    if (ui.popId < 0) return;
    const int v = Get(Id(ui.popId), g.now);
    const auto& opts = gOpts[ui.popId];
    for (size_t i = 0; i < ui.popRows.size() && i < opts.size(); ++i) {
        const D2D1_RECT_F& r = ui.popRows[i];
        const bool on = opts[i].value == v, hot = int(i) == ui.popHot;
        if (hot) FillRound(r, 6, col::ctrlHover);
        if (on) FillRound(R(r.left + 2, Cy(r) - 9, 3, 18), 1.5f, col::accent);
        if (opts[i].desc.empty()) {
            Label(opts[i].label, R(r.left + 16, r.top, Wd(r) - 52, Ht(r)), 13.5f, on ? 600 : 400, col::text, kMiddle | kDots);
        } else {
            Label(opts[i].label, R(r.left + 16, r.top + 8, Wd(r) - 52, 20), 13.5f, on ? 600 : 400, col::text, kDots);
            Label(opts[i].desc, R(r.left + 16, r.top + 28, Wd(r) - 52, 18), 12, 400, col::text2, kDots);
        }
        if (on) Glyph(0xE73E, r.right - 20, Cy(r), 12, col::accent);
    }
}

// ------------------------------------------------------------------------------------------------ changing things
void ValueChanged()
{
    ui.saved = false;
    LayoutView();
    LayoutEditor();
    PlaceEdits();
    InvalidateAll();
    Animate();
}

void SetValue(int id, int v)
{
    if (Get(Id(id), g.now) == v) return;
    ui.edgeNote.clear();
    if (id == kBarEdge || id == kFileEdge || id == kFrameEdge) {
        // An edge each: the part that had it takes the edge this one leaves (Settings::PutEdge), said in the footer.
        static const wchar_t* const kWords[4] = {L"left", L"right", L"top", L"bottom"};
        const int other = g.now.s.PutEdge(id - kBarEdge, Edge(std::clamp(v, 0, 3)));
        if (other >= 0)
            ui.edgeNote = std::wstring(kItems[kBarEdge + other].title) + L" moved to the " +
                          kWords[uint32_t(g.now.s.PartEdge(other))];
    } else {
        Set(Id(id), g.now, v);
    }
    ValueChanged();
}

void SetThreadsUsed(int used)
{
    const int v = Get(kThreads, g.now);
    SetValue(kThreads, v <= 0 ? -(Hw() - used) : used);
}

void SetThreadsMode(int exact)
{
    const int used = ThreadsUsed(Get(kThreads, g.now));
    SetValue(kThreads, exact ? used : -(Hw() - used));
}

void ToggleBusy()
{
    const int v = Get(kGpuBusy, g.now);
    if (v) gBusyLast = v;
    SetValue(kGpuBusy, v ? 0 : gBusyLast);
}

void StepVram(int dir)
{
    std::vector<int> sizes;
    for (int mb = 16; mb <= 65536; mb *= 2) sizes.push_back(mb);
    const int file = Get(kVram, g.was);
    if (std::find(sizes.begin(), sizes.end(), file) == sizes.end()) sizes.insert(std::lower_bound(sizes.begin(), sizes.end(), file), file);
    const int cur = Get(kVram, g.now);
    if (dir > 0) {
        const auto next = std::upper_bound(sizes.begin(), sizes.end(), cur);
        if (next != sizes.end()) SetValue(kVram, *next);
    } else {
        const auto at = std::lower_bound(sizes.begin(), sizes.end(), cur);
        if (at != sizes.begin()) SetValue(kVram, *(at - 1));
    }
}

// An open-file box for a program or an ICC profile: the file chosen, quoted when it is a program; empty: none chosen.
std::wstring BrowseFile(const std::wstring& current, bool program)
{
    wchar_t file[MAX_PATH * 4] = L"";
    std::wstring start = current;
    if (start.size() >= 2 && start.front() == L'"') start = start.substr(1, start.find(L'"', 1) - 1);
    wcsncpy_s(file, start.c_str(), _TRUNCATE);
    OPENFILENAMEW of{sizeof(of)};
    of.hwndOwner = ui.main;
    of.lpstrFile = file;
    of.nMaxFile = DWORD(std::size(file));
    of.lpstrFilter = program ? L"Programs (*.exe)\0*.exe\0All files\0*.*\0" : L"ICC profiles (*.icc, *.icm)\0*.icc;*.icm\0All files\0*.*\0";
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&of)) return {};
    return program ? L"\"" + std::wstring(file) + L"\"" : std::wstring(file);
}

void BrowsePath(int id)
{
    const std::wstring f = BrowseFile(*Str(Id(id), g.now), id == kEditor);
    if (!f.empty()) SetWindowTextW(PathEdit(id), f.c_str());
}

void ResetToDefault(int id)
{
    if (Str(Id(id), g.now)) SetWindowTextW(PathEdit(id), L"");
    else SetValue(id, Get(Id(id), g.def));
}

void EnsureVisible(float top, float bottom)
{
    float to = ui.scrollTo;
    if (bottom + 12 > to + ui.viewH) to = bottom + 12 - ui.viewH;
    if (top - 12 < to) to = top - 12;
    if (to != ui.scrollTo) ScrollTo(to);
}

void ToggleOpen(int id)
{
    ui.open[id] = !ui.open[id];
    ui.growing = ui.open[id] ? id : -1;
    Animate();
}

void ClosePopup()
{
    if (ui.popId < 0) return;
    ui.popId = -1;
    ShowWindow(ui.pop, SW_HIDE);
    if (GetCapture() == ui.pop) ReleaseCapture();
    InvalidateRect(ui.view, nullptr, FALSE);
}

void OpenPopup(int id)
{
    const CardBox* c = FindCard(id);
    if (!c) return;
    ui.popRows.clear();
    const float w = std::max(Wd(c->ctrl), 300.f);
    float y = 6;
    for (const Opt& o : gOpts[id]) {
        const float h = o.desc.empty() ? 36.f : 52.f;
        ui.popRows.push_back(R(6, y, w - 12, h));
        y += h;
    }
    ui.popW = w;
    ui.popH = y + 6;
    const int pw = int(std::lround(w * ui.s)), ph = int(std::lround(ui.popH * ui.s));
    POINT below{LONG(std::lround(c->ctrl.right * ui.s)) - pw, LONG(std::lround((c->ctrl.bottom - ui.scroll + 4) * ui.s))};
    POINT above{below.x, LONG(std::lround((c->ctrl.top - ui.scroll - 4) * ui.s)) - ph};
    ClientToScreen(ui.view, &below);
    ClientToScreen(ui.view, &above);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(ui.view, MONITOR_DEFAULTTONEAREST), &mi);
    POINT at = below.y + ph <= mi.rcWork.bottom || above.y < mi.rcWork.top ? below : above;
    at.x = std::clamp(at.x, mi.rcWork.left, std::max(mi.rcWork.left, LONG(mi.rcWork.right - pw)));
    ui.popId = id;
    ui.popHot = OptIndex(id, Get(Id(id), g.now));
    SetWindowPos(ui.pop, HWND_TOP, at.x, at.y, pw, ph, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(ui.pop, nullptr, FALSE);
    SetCapture(ui.pop);
    InvalidateRect(ui.view, nullptr, FALSE);
}

void ChoosePopup(int i)
{
    const int id = ui.popId;
    ClosePopup();
    if (id >= 0 && i >= 0 && i < int(gOpts[id].size())) SetValue(id, gOpts[id][size_t(i)].value);
}

// ------------------------------------------------------------------------------------------------ the controllers, live
void InvalidateCard(int id)
{
    const CardBox* c = KeysPage() ? nullptr : FindCard(id);
    if (!c || c->card.bottom < ui.scroll || c->card.top > ui.scroll + ui.viewH) return;
    const RECT r{LONG(std::floor(c->card.left * ui.s)) - 1, LONG(std::floor((c->card.top - ui.scroll) * ui.s)) - 1,
                 LONG(std::ceil(c->card.right * ui.s)) + 1, LONG(std::ceil((c->card.bottom - ui.scroll) * ui.s)) + 1};
    InvalidateRect(ui.view, &r, FALSE);
}

void InvalidateMeter(int kind) { InvalidateCard(kind == kInput3dMouse ? k3dOn : kJoyOn); }

void ShowDevice(int kind, HANDLE device)
{
    Live& L = gLive[kind];
    L.device = device;
    L.name.clear();
    L.axes = 0;
    L.moved = false;
    std::fill(std::begin(L.axis), std::end(L.axis), 0.f);
    ControllerInfo info;
    if (IsTestDevice(device)) L.axes = 0x3F;
    else if (device && gControllers.Describe(device, info)) {
        L.name = info.name;
        L.axes = info.axes;
    }
}

// Which controllers are plugged in: at the start, and when one comes or goes. A device shown that is still there stays.
void FindControllers()
{
    int count[kInputKinds] = {};
    HANDLE first[kInputKinds] = {};
    bool still[kInputKinds] = {};
    for (const HANDLE h : gControllers.Connected()) {
        ControllerInfo info;
        if (!gControllers.Describe(h, info)) continue;
        if (!count[info.kind]++) first[info.kind] = h;
        if (h == gLive[info.kind].device) still[info.kind] = true;
    }
    for (int k = 0; k < kInputKinds; ++k) {
        gLive[k].count = count[k];
        if (!still[k] && !IsTestDevice(gLive[k].device)) ShowDevice(k, first[k]);
        InvalidateMeter(k);
    }
}

void AddChord(uint32_t vk, unsigned mods);
void AddAxis(int kind, int axis, bool positive);
unsigned Mods();

std::unordered_map<HANDLE, uint32_t> gButtons;  // each device's buttons held, as last reported

// Capturing an input on the Keys & help page, an axis of the kind moved: the one gone furthest from where it was when the
// capture began, once it is half way, taken the way it went; then the axes come back before another is taken.
void CaptureAxis(int kind)
{
    const Live& L = gLive[kind];
    int best = -1;
    float bd = 0;
    for (uint32_t i = 0; i < kInputAxes; ++i) {
        const float d = L.axis[i] - ui.capRest[kind][i];
        if ((!L.axes || ((L.axes >> i) & 1)) && std::fabs(d) > std::fabs(bd)) {
            best = int(i);
            bd = d;
        }
    }
    if (!ui.capArmed[kind]) {
        if (std::fabs(bd) < 0.2f) ui.capArmed[kind] = true;
        return;
    }
    if (best < 0 || std::fabs(bd) < 0.5f) return;
    ui.capArmed[kind] = false;
    AddAxis(kind, best, bd > 0);
}

// A report: its axes on the card; capturing an input on the Keys & help page, a button pressed or an axis pushed is taken.
void OnController(const ControllerReport& r)
{
    if (r.hasButtons) {
        uint32_t& was = gButtons[r.device];
        const uint32_t pressed = r.buttons & ~was;
        was = r.buttons;
        if (pressed && ui.capturing && ui.sel >= 0 && KeysPage()) {
            uint32_t i = 0;
            while (!((pressed >> i) & 1)) ++i;
            AddChord((r.kind == kInput3dMouse ? Keymap::Button3d : Keymap::ButtonPad) + i, Mods());
        }
        if (!r.has) return;
    }
    Live& L = gLive[r.kind];
    const float dead = float(g.now.s.input[r.kind].deadZone) / 100.f;
    if (r.device != L.device) {  // another device of the kind: shown once it is moved (some send reports at rest too)
        float most = 0;
        for (uint32_t i = 0; i < kInputAxes; ++i)
            if ((r.has >> i) & 1) most = std::max(most, std::fabs(r.axis[i]));
        if (most <= std::max(dead, 0.25f)) return;
        ShowDevice(r.kind, r.device);
        if (IsTestDevice(r.device)) L.count = std::max(L.count, 1);
    }
    bool changed = false;
    for (uint32_t i = 0; i < kInputAxes; ++i)
        if ((r.has >> i) & 1) {
            changed |= std::fabs(L.axis[i] - r.axis[i]) > 0.002f;
            L.axis[i] = r.axis[i];
            if (std::fabs(r.axis[i]) > dead && !L.moved) {
                L.moved = true;
                changed = true;
            }
        }
    if (changed) InvalidateMeter(r.kind);
    if (ui.capturing && ui.sel >= 0 && KeysPage()) CaptureAxis(r.kind);
}

// A page or a search left: no action chosen, the actions listed those of where it goes.
void PageChanged()
{
    ui.sel = -1;
    ui.capturing = false;
    ui.scroll = ui.scrollTo = 0;
    ui.hoverV = {};
    BuildKeyGroups();
    Relayout();
}

void SelectPage(int p)
{
    ClosePopup();
    ui.lastPage = p;
    if (GetWindowTextLengthW(ui.search)) {
        SetWindowTextW(ui.search, L"");  // EN_CHANGE takes it to lastPage
        return;
    }
    if (ui.page == p) return;
    ui.page = p;
    PageChanged();
}

void OnSearch()
{
    const bool any = !Trim(WindowText(ui.search)).empty();
    ClosePopup();
    if (any && !Searching()) {
        ui.lastPage = ui.page;
        ui.page = kSearch;
    } else if (!any && Searching()) {
        ui.page = ui.lastPage;
    }
    PageChanged();
}

// A topic's link to one of its settings: the setting's page, its card opened.
void ShowSetting(int id)
{
    SelectPage(kItems[id].page);
    ui.open[id] = true;
    ui.openT[id] = 1;
    LayoutView();
    if (const CardBox* c = FindCard(id)) ScrollTo(c->card.top - 40);
    ui.focus = {zControl, id};
    PlaceEdits();
    InvalidateAll();
}

// ------------------------------------------------------------------------------------------------ the file types
void TypesChanged()
{
    ui.saved = false;
    LayoutView();
    InvalidateAll();
}

void SelectType(int i)
{
    if (g.types.empty() || ui.typeChips.size() != g.types.size()) return;
    ui.typeCur = std::clamp(i, 0, int(g.types.size()) - 1);
    const D2D1_RECT_F& r = ui.typeChips[size_t(ui.typeCur)];
    EnsureVisible(r.top, r.bottom);
    InvalidateRect(ui.view, nullptr, FALSE);
}

// The keyboard a row up or down: the type above or below, the nearest across.
void TypeRow(int dir)
{
    if (ui.typeCur < 0 || ui.typeChips.size() != g.types.size()) {
        SelectType(0);
        return;
    }
    const D2D1_RECT_F& c = ui.typeChips[size_t(ui.typeCur)];
    int best = -1;
    float bestDy = 0, bestDx = 0;
    for (size_t i = 0; i < ui.typeChips.size(); ++i) {
        const D2D1_RECT_F& r = ui.typeChips[i];
        if (dir > 0 ? r.top <= c.top + 1 : r.top >= c.top - 1) continue;
        const float dy = std::fabs(r.top - c.top), dx = std::fabs(Cx(r) - Cx(c));
        if (best < 0 || dy < bestDy - 1 || (dy < bestDy + 1 && dx < bestDx)) {
            best = int(i);
            bestDy = dy;
            bestDx = dx;
        }
    }
    if (best >= 0) SelectType(best);
}

void ToggleType(int i)
{
    if (!CanTick() || i < 0 || size_t(i) >= g.types.size()) return;
    g.types[size_t(i)].now = !g.types[size_t(i)].now;
    ui.typeCur = i;
    TypesChanged();
}

void TickAll(bool on)
{
    if (!CanTick()) return;
    for (TypeItem& t : g.types) t.now = on;
    TypesChanged();
}

// A group's link: every type of it ticked, or all of them cleared once they are.
void TickGroup(int gi)
{
    if (!CanTick() || gi < 0 || size_t(gi) >= ui.typeGroups.size()) return;
    const TypeGroupBox b = ui.typeGroups[size_t(gi)];
    const bool on = TickedIn(b) < b.count;
    for (int k = 0; k < b.count; ++k) g.types[size_t(b.first + k)].now = on;
    TypesChanged();
}

// The types as Windows has them now (back from its Default apps or its choice of app), those changed here kept.
void RefreshTypes()
{
    if (!TypesPage() || !g.typesRead) return;
    ReadTypes(false);
    LayoutView();
    InvalidateAll();
}

// Deneb's own page of Windows' Default apps (Windows 11), each type it is listed for there with its app, where the user
// gives a type to Deneb (Windows 10 and 11 keep that in Settings: the shell's "Open with" box, asked for it by a
// program, only says so). Windows that does not know the page opens Default apps. RefreshTypes reads the types again
// when this window is back in front.
void OpenDefaultApps()
{
    std::wstring uri = L"ms-settings:defaultapps?registeredAppUser=Deneb";
    if (gPackaged) {
        // This program has no package identity of its own (IsPackaged, util.h). The package's folder has its full name, and
        // Deneb is its application "Deneb" (AppxManifest.xml).
        wchar_t family[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1];
        UINT32 n = UINT32(std::size(family));
        uri = PackageFamilyNameFromFullName(FileNameOf(ExeDir()).c_str(), &n, family) == ERROR_SUCCESS
                  ? L"ms-settings:defaultapps?registeredAUMID=" + std::wstring(family) + L"!Deneb"
                  : L"ms-settings:defaultapps";
    }
    ShellExecuteW(ui.main, nullptr, uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void FocusStop(const Hit& h);

// A search's link: the page, on the type searched for.
void OpenTypesFromSearch()
{
    const std::wstring q = ui.typesQuery;
    SelectPage(kTypes);
    for (size_t i = 0; i < g.types.size(); ++i)
        if (g.types[i].ext == q) {
            ui.typeCur = int(i);
            ui.cues = true;
            FocusStop({zTypeGrid});
            // Its group from the heading down, the type still in sight in a group taller than the view.
            for (const TypeGroupBox& b : ui.typeGroups)
                if (int(i) >= b.first && int(i) < b.first + b.count) ScrollTo(b.head.top - 12);
            if (i < ui.typeChips.size()) EnsureVisible(ui.typeChips[i].top, ui.typeChips[i].bottom);
        }
}

// ------------------------------------------------------------------------------------------------ the keys
void KeysChanged()
{
    ui.saved = false;
    Relayout();
}

// Said under the action's keys.
void KeyNote(const std::wstring& note)
{
    ui.keyNote = note;
    Relayout();
}

void OnKeyFind()
{
    ui.keyQuery = WindowText(ui.keyFind);
    BuildKeyGroups();
    ui.scroll = ui.scrollTo = 0;
    LayoutView();
    InvalidateAll();
}

std::vector<int> KeyOrder()
{
    std::vector<int> out;
    for (const KeyGroup& gr : ui.groups)
        for (const KeyRow& row : gr.rows)
            if (!g.keys[size_t(row.item)].fixed) out.push_back(row.item);
    return out;
}

const KeyRow* FindRow(int item, float* head = nullptr)
{
    for (const KeyGroup& gr : ui.groups)
        for (const KeyRow& row : gr.rows)
            if (row.item == item) {
                if (head) *head = &row == gr.rows.data() ? gr.headY : row.r.top;  // the topic's title with its first row
                return &row;
            }
    return nullptr;
}

void EnsureKeyVisible(int item)
{
    float top = 0;
    if (const KeyRow* row = FindRow(item, &top)) EnsureVisible(top, row->r.bottom);
}

// An action chosen (-1: none): its keys in the editor, which the list makes room for.
void SelectKey(int item)
{
    if (ui.sel != item) ui.keyNote.clear();
    if (ui.sel >= 0) ui.lastSel = ui.sel;
    ui.sel = item;
    ui.capturing = false;
    Relayout();
    if (item >= 0) EnsureKeyVisible(item);
}

// An action's row on the Keys & help page, ready for other keys: from a setting's card, or a search.
void OpenKey(int item)
{
    if (item < 0) return;
    SelectPage(kKeys);
    if (GetWindowTextLengthW(ui.keyFind)) SetWindowTextW(ui.keyFind, L"");
    SelectKey(g.keys[size_t(item)].fixed ? -1 : item);
    if (const KeyRow* row = FindRow(item)) ScrollTo(Cy(row->r) - ui.viewH * 0.4f);
    ui.focus = {zKeyList};
    SetFocus(ui.main);
    InvalidateAll();
}

// The keyboard a page up or down the list: the action as far away as the view is high.
void KeyPage(int dir)
{
    const KeyRow* from = FindRow(ui.sel);
    const std::vector<int> order = KeyOrder();
    if (order.empty()) return;
    int to = dir > 0 ? order.back() : order.front();
    if (from) {
        const float y = from->r.top + float(dir) * std::max(60.f, ui.viewH - 60);
        for (size_t i = 0; i < order.size(); ++i) {
            const int item = order[dir > 0 ? i : order.size() - 1 - i];
            if (const float top = FindRow(item)->r.top; dir > 0 ? top >= y : top <= y) {
                to = item;
                break;
            }
        }
    }
    SelectKey(to);
}

void ScrollToTopic(int topic)
{
    for (const KeyGroup& gr : ui.groups)
        if (gr.topic == topic) ScrollTo(gr.headY - 10);
}

void KeyStep(int delta, bool toEnd = false)
{
    const std::vector<int> order = KeyOrder();
    if (order.empty()) return;
    int i = int(std::find(order.begin(), order.end(), ui.sel) - order.begin());
    if (i >= int(order.size())) i = delta > 0 ? -1 : int(order.size());
    i = toEnd ? (delta > 0 ? int(order.size()) - 1 : 0) : std::clamp(i + delta, 0, int(order.size()) - 1);
    SelectKey(order[size_t(i)]);
}

// The list focused with none chosen: the one chosen last, else the first in sight.
void EnterKeyList()
{
    const std::vector<int> order = KeyOrder();
    if (order.empty()) return;
    int to = std::find(order.begin(), order.end(), ui.lastSel) != order.end() ? ui.lastSel : -1;
    for (const int item : order)
        if (to < 0 && FindRow(item)->r.top >= ui.scrollTo) to = item;
    SelectKey(to < 0 ? order.back() : to);
}

// The item's keys are now `chords`: a key another item of the same keymap had is taken from it (said in the note).
void SetChords(std::vector<Chord> chords)
{
    if (ui.sel < 0) return;
    KeyItem& k = g.keys[size_t(ui.sel)];
    std::wstring note;
    for (const Chord& c : chords) {
        if (std::find(k.now.begin(), k.now.end(), c) != k.now.end()) continue;  // had it: nothing taken
        for (size_t j = 0; j < g.keys.size(); ++j) {
            KeyItem& o = g.keys[j];
            const auto at = std::find(o.now.begin(), o.now.end(), c);
            if (int(j) == ui.sel || !SameScope(k, o) || at == o.now.end()) continue;
            o.now.erase(at);
            note += ChordName(c) + L" taken from " + Quoted(o) + L". ";
        }
    }
    k.now = std::move(chords);
    ui.keyNote = note;
    KeysChanged();
}

void AddChord(uint32_t vk, unsigned mods)
{
    if (ui.sel < 0) return;
    if (g.keys[size_t(ui.sel)].keyless) {
        KeyNote(L"This one is an axis's alone: push, tilt or twist the 3D mouse, or move a stick, the way it goes. ");
        return;
    }
    if (Keymap::ChordIni(vk, mods).empty()) {
        KeyNote(L"Deneb has no name for that key, so it cannot be given. ");
        return;
    }
    std::vector<Chord> chords = g.keys[size_t(ui.sel)].now;
    if (std::find(chords.begin(), chords.end(), Chord{vk, mods}) != chords.end()) {
        KeyNote(ChordName({vk, mods}) + L" is this action's already. ");
        return;
    }
    chords.push_back({vk, mods});
    SetChords(std::move(chords));
}

// The other way's row of the action of row k: an axis does both (its title, or empty).
std::wstring OtherWay(const KeyItem& k)
{
    const int o = k.act < 0 ? -1 : RowOf(k.act, -k.sign);
    return o < 0 ? std::wstring() : Quoted(g.keys[size_t(o)]);
}

// An axis moved this row's way (capturing): the row's action takes it, for the device's kind. A pan takes two: the axis
// goes where it is already (turned this way), else to the first free one, else in place of the second. Other actions
// that have the axis keep it (Zoom and Saturation share the push down: the one rests while the other's panel is open).
void AddAxis(int kind, int axis, bool positive)
{
    if (ui.sel < 0) return;
    const KeyItem& k = g.keys[size_t(ui.sel)];
    if (k.act < 0) {
        KeyNote(L"An axis pans, zooms, browses, steps frames or works a panel: give it to one of those rows (Pan left, Zoom in, Hue clockwise "
                L"…). ");
        return;
    }
    const std::vector<int> acts = RowActs(k);
    AxisBind* const set = g.now.s.input[kind].act;
    const AxisBind b{InputAxis(axis + 1), positive != (k.sign > 0)};
    const std::wstring way = std::wstring(DeviceName(kind)) + L" " + AxisWayText(kind, b.axis, positive);
    if (std::any_of(acts.begin(), acts.end(), [&](int a) { return set[a] == b; })) {
        KeyNote(way + L" is this action's already. ");
        return;
    }
    int slot = -1;
    for (const int a : acts)
        if (slot < 0 && set[a].axis == b.axis) slot = a;
    for (const int a : acts)
        if (slot < 0 && set[a].axis == InputAxis::None) slot = a;
    const bool full = slot < 0;
    if (full) slot = acts.back();
    AxisBind& cur = set[slot];
    std::wstring note;
    if (cur.axis != InputAxis::None)
        note += AxisWayText(kind, cur.axis, (cur.invert ? -k.sign : k.sign) > 0) + L" gave way to it" +
                (!full ? L". " : acts.size() > 1 ? L": a pan takes two axes of each device. " : L": an action takes one axis of each device. ");
    cur = b;
    if (const std::wstring o = OtherWay(k); !o.empty()) note += o + L" has " + AxisWayText(kind, b.axis, !positive) + L". ";
    for (uint32_t act = 0; act < kActCount; ++act) {
        const AxisBind& ob = g.now.s.input[kind].act[act];
        if (std::find(acts.begin(), acts.end(), int(act)) != acts.end() || ob.axis != b.axis) continue;
        const int row = RowOf(int(act), (ob.invert ? -1 : 1) * (positive ? 1 : -1));
        if (row >= 0) note += way + L" is " + Quoted(g.keys[size_t(row)]) + L" too. ";
    }
    ui.keyNote = note;
    KeysChanged();
}

// A chip of the editor off: a key, or an axis (both ways of its action).
void RemoveChip(int i)
{
    if (ui.sel < 0) return;
    const KeyItem& k = g.keys[size_t(ui.sel)];
    const int n = int(ui.chipKind.size());
    if (i < 0) i = n - 1;  // the last one
    if (i < 0 || i >= n) return;
    if (const int kind = ui.chipKind[size_t(i)], act = ui.chipAct[size_t(i)]; kind >= 0) {
        if (act < 0) return;
        AxisBind& b = g.now.s.input[kind].act[size_t(act)];
        const std::wstring way = AxisWayText(kind, b.axis, (b.invert ? -k.sign : k.sign) > 0);
        b = {};
        const std::wstring o = OtherWay(k);
        ui.keyNote = std::wstring(DeviceName(kind)) + L" " + way + L" off" + (o.empty() ? L"" : L", here and on " + o) + L". ";
        KeysChanged();
        return;
    }
    std::vector<Chord> chords = k.now;
    if (i >= int(chords.size())) return;
    chords.erase(chords.begin() + i);
    SetChords(std::move(chords));
}

// Reset to default / Remove all: the row's keys, and its action's axes (the other way's row with them).
void ResetRow()
{
    if (ui.sel < 0) return;
    const KeyItem& k = g.keys[size_t(ui.sel)];
    for (const int act : RowActs(k))
        for (int kind = 0; kind < kInputKinds; ++kind) g.now.s.input[kind].act[size_t(act)] = g.def.s.input[kind].act[size_t(act)];
    SetChords(k.def);
}

void ClearRow()
{
    if (ui.sel < 0) return;
    const KeyItem& k = g.keys[size_t(ui.sel)];
    for (const int act : RowActs(k))
        for (int kind = 0; kind < kInputKinds; ++kind) g.now.s.input[kind].act[size_t(act)] = {};
    SetChords({});
}

void ResetAllKeys()
{
    for (KeyItem& k : g.keys) k.now = k.def;
    for (int kind = 0; kind < kInputKinds; ++kind)
        std::copy(std::begin(g.def.s.input[kind].act), std::end(g.def.s.input[kind].act), std::begin(g.now.s.input[kind].act));
    ui.keyNote = L"Every action has its default keys and axes again. ";
    KeysChanged();
}

void StartCapture()
{
    if (ui.sel < 0) return;
    ui.capturing = true;
    for (int kind = 0; kind < kInputKinds; ++kind) {
        std::copy(std::begin(gLive[kind].axis), std::end(gLive[kind].axis), std::begin(ui.capRest[kind]));
        ui.capArmed[kind] = true;
    }
    ui.focus = {zKeyCapture};
    SetFocus(ui.main);
    InvalidateRect(ui.main, nullptr, FALSE);
}

void StopCapture()
{
    if (!ui.capturing) return;
    ui.capturing = false;
    InvalidateRect(ui.main, nullptr, FALSE);
}

unsigned Mods()
{
    return unsigned((GetKeyState(VK_CONTROL) < 0 ? Keymap::Ctrl : 0) | (GetKeyState(VK_SHIFT) < 0 ? Keymap::Shift : 0) |
                    (GetKeyState(VK_MENU) < 0 ? Keymap::Alt : 0));
}

// ------------------------------------------------------------------------------------------------ OK, Apply, Cancel
// The settings written and the open Deneb windows told (how many took them), the file types linked; Apply, OK.
int SaveAll(HWND from)
{
    const int told = TellDeneb(SaveModel(), from);
    ApplyTypes();
    return told;
}

void Apply()
{
    if (!Pending()) return;
    ui.told = SaveAll(ui.main);
    ui.saved = true;
    LayoutView();
    Relayout();
}

void OpenFolder()
{
    const std::wstring args = L"/select,\"" + SettingsPath() + L"\"";
    ShellExecuteW(ui.main, nullptr, L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

// ------------------------------------------------------------------------------------------------ focus and keys
std::vector<Hit> Stops()
{
    std::vector<Hit> s;
    s.push_back({zSearchEdit});
    s.push_back({zNav, Searching() ? ui.lastPage : ui.page});
    if (KeysPage()) {
        s.push_back({zKeyFindEdit});
        if (!g.keys.empty()) s.push_back({zKeysResetAll});
        if (!ui.topicChips.empty()) s.push_back({zTopic, ui.focus.z == zTopic ? ui.focus.a : ui.topicChips.front().first});
        if (!KeyOrder().empty()) s.push_back({zKeyList});
        if (ui.sel >= 0) {
            s.push_back({zKeyCapture});
            if (!RowDefault(g.keys[size_t(ui.sel)])) s.push_back({zKeyDefault});
            if (!RowEmpty(g.keys[size_t(ui.sel)])) s.push_back({zKeyClear});
        }
    } else if (TypesPage()) {
        if (CanTick()) {
            s.push_back({zTypesAll});
            s.push_back({zTypesNone});
        }
        s.push_back({zTypeWin});
        if (CanTick() && !g.types.empty()) s.push_back({zTypeGrid});
    } else {
        for (const CardBox& c : ui.cards) {
            const Item& it = kItems[c.id];
            if (!Disabled(c.id)) {
                if (it.kind == Kind::Path) s.push_back({zPathEdit, c.id});
                s.push_back({zControl, c.id});
                if (it.kind == Kind::Threads || (it.kind == Kind::GpuBusy && Get(kGpuBusy, g.now))) s.push_back({zSub, c.id});
            }
            s.push_back({zChevron, c.id});
        }
        if (Searching() && !KeyOrder().empty()) s.push_back({zKeyList});
        if (Searching() && !ui.typesQuery.empty()) s.push_back({zSearchTypesLink});
    }
    s.push_back({zCancel});
    if (Pending()) s.push_back({zApply});
    s.push_back({zOk});
    return s;
}

Hit EditStop(HWND h)
{
    if (h == ui.search) return {zSearchEdit};
    if (h == ui.keyFind) return {zKeyFindEdit};
    if (h == ui.pathEdit[0]) return {zPathEdit, kProfile};
    if (h == ui.pathEdit[1]) return {zPathEdit, kEditor};
    return {};
}

void FocusStop(const Hit& h)
{
    ui.focus = h;
    HWND want = ui.main;
    if (h.z == zSearchEdit) want = ui.search;
    else if (h.z == zKeyFindEdit) want = ui.keyFind;
    else if (h.z == zPathEdit) want = PathEdit(h.a);
    if (h.z >= zCard && h.a >= 0 && h.z != zTopic)
        if (const CardBox* c = FindCard(h.a)) EnsureVisible(c->card.top, std::min(c->card.bottom, c->card.top + ui.viewH - 24));
    if (h.z == zTopic) ScrollTo(0);
    if (h.z == zKeyList && ui.sel < 0) EnterKeyList();
    else if (h.z == zKeyList) EnsureKeyVisible(ui.sel);
    if (h.z == zSearchTypesLink) EnsureVisible(ui.typesLink.top, ui.typesLink.bottom);
    if (h.z == zTypeWin) EnsureVisible(ui.typeCard.top, ui.typeWin.bottom);
    if (h.z == zTypeGrid) SelectType(ui.typeCur < 0 ? 0 : ui.typeCur);
    SetFocus(want);
    if (want != ui.main) SendMessageW(want, EM_SETSEL, 0, -1);
    InvalidateAll();
}

void MoveFocus(int dir)
{
    const std::vector<Hit> s = Stops();
    const Hit cur = GetFocus() != ui.main && EditStop(GetFocus()).z != zNone ? EditStop(GetFocus()) : ui.focus;
    int i = -1;
    for (size_t j = 0; j < s.size(); ++j)
        if (s[j].z == cur.z && (s[j].a == cur.a || cur.z == zNav || cur.z == zTopic)) i = int(j);
    const int n = int(s.size());
    i = i < 0 ? (dir > 0 ? 0 : n - 1) : (i + dir + n) % n;
    ui.cues = true;
    FocusStop(s[size_t(i)]);
}

bool KeyOnControl(int id, bool sub, UINT vk, bool alt)
{
    const Item& it = kItems[id];
    if (Disabled(id)) return false;
    const int v = Get(Id(id), g.now);
    const bool act = vk == VK_SPACE || vk == VK_RETURN;
    const int horiz = vk == VK_RIGHT ? 1 : vk == VK_LEFT ? -1 : 0;
    const int any = vk == VK_RIGHT || vk == VK_UP ? 1 : vk == VK_LEFT || vk == VK_DOWN ? -1 : 0;
    const int page = vk == VK_PRIOR ? 10 : vk == VK_NEXT ? -10 : 0;
    const auto slide = [&](int cur, int lo, int hi, int stepBy) {
        int to = cur + any * stepBy + page;
        if (vk == VK_HOME) to = lo;
        if (vk == VK_END) to = hi;
        return std::clamp(to, lo, hi);
    };
    const bool slideKey = any || page || vk == VK_HOME || vk == VK_END;
    if (sub) {
        if (it.kind == Kind::Threads && horiz) SetThreadsMode(horiz > 0);
        else if (it.kind == Kind::GpuBusy && v && slideKey) SetValue(kGpuBusy, slide(v, 10, 100, 5));
        else return false;
        return true;
    }
    switch (it.kind) {
    case Kind::Toggle:
        if (!act) return false;
        SetValue(id, !v);
        return true;
    case Kind::GpuBusy:
        if (!act) return false;
        ToggleBusy();
        return true;
    case Kind::Segments:
    case Kind::Swatches: {
        if (!horiz) return false;
        const int i = std::clamp(OptIndex(id, v) + horiz, 0, int(gOpts[id].size()) - 1);
        SetValue(id, gOpts[id][size_t(i)].value);
        return true;
    }
    case Kind::Dropdown: {
        if (act || (alt && vk == VK_DOWN)) {
            OpenPopup(id);
            return true;
        }
        const int d = vk == VK_DOWN || vk == VK_RIGHT ? 1 : vk == VK_UP || vk == VK_LEFT ? -1 : 0;
        if (!d) return false;
        const int i = std::clamp(OptIndex(id, v) + d, 0, int(gOpts[id].size()) - 1);
        SetValue(id, gOpts[id][size_t(i)].value);
        return true;
    }
    case Kind::Slider: {
        if (!slideKey) return false;
        const SliderRange r = RangeOf(id);
        SetValue(id, slide(v, r.lo, r.hi, r.step));
        return true;
    }
    case Kind::Threads:
        if (!slideKey) return false;
        SetThreadsUsed(slide(ThreadsUsed(v), 1, Hw(), 1));
        return true;
    case Kind::Stepper:
        if (!any) return false;
        StepVram(any);
        return true;
    case Kind::Path:
        if (!act) return false;
        BrowsePath(id);
        return true;
    }
    return false;
}

// A page asked for by name: the Keys & help page's Find box is ready to be typed into.
void GoToPage(int p)
{
    SelectPage(p);
    FocusStop(p == kKeys && g.keysError.empty() ? Hit{zKeyFindEdit} : Hit{zNav, p});
}

bool OnKey(UINT vk, bool alt)
{
    const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    if (ui.popId >= 0) {
        const int n = int(gOpts[ui.popId].size());
        switch (vk) {
        case VK_UP: ui.popHot = std::max(0, ui.popHot - 1); break;
        case VK_DOWN: ui.popHot = std::min(n - 1, ui.popHot + 1); break;
        case VK_HOME: ui.popHot = 0; break;
        case VK_END: ui.popHot = n - 1; break;
        case VK_RETURN:
        case VK_SPACE: ChoosePopup(ui.popHot); return true;
        case VK_ESCAPE:
        case VK_TAB: ClosePopup(); return true;
        default: return alt ? false : true;
        }
        InvalidateRect(ui.pop, nullptr, FALSE);
        return true;
    }
    if (alt) return ui.focus.z == zControl && vk == VK_DOWN && KeyOnControl(ui.focus.a, false, vk, true);
    if (vk == VK_TAB && ctrl) {
        const int p = Searching() ? ui.lastPage : ui.page;
        SelectPage((p + (shift ? kPageCount - 1 : 1)) % kPageCount);
        ui.focus = {zNav, ui.page};
        return true;
    }
    if (vk == VK_TAB) {
        MoveFocus(shift ? -1 : 1);
        return true;
    }
    if (ctrl && vk == 'F') {
        FocusStop(KeysPage() ? Hit{zKeyFindEdit} : Hit{zSearchEdit});
        return true;
    }
    if (ctrl && vk == 'S') {
        Apply();
        return true;
    }
    if (vk == VK_F1) {
        GoToPage(kKeys);
        return true;
    }
    if (vk == VK_ESCAPE && KeysPage() && ui.sel >= 0) {  // the editor first, then the window
        SelectKey(-1);
        ui.focus = {zKeyList};
        return true;
    }
    if (vk == VK_ESCAPE) {
        PostMessageW(ui.main, WM_CLOSE, 0, 0);
        return true;
    }
    const bool act = vk == VK_SPACE || vk == VK_RETURN;
    const Hit& f = ui.focus;
    bool done = false;
    switch (f.z) {
    case zNav:
        if (vk == VK_UP || vk == VK_DOWN) {
            const int p = std::clamp((Searching() ? ui.lastPage : ui.page) + (vk == VK_DOWN ? 1 : -1), 0, kPageCount - 1);
            SelectPage(p);
            ui.focus = {zNav, p};
            done = true;
        } else if (act) {
            SelectPage(f.a);
            done = true;
        }
        break;
    case zControl:
    case zSub: done = KeyOnControl(f.a, f.z == zSub, vk, false); break;
    case zChevron:
        if (act) ToggleOpen(f.a);
        done = act;
        break;
    case zKeyList:
        if (vk == VK_UP || vk == VK_DOWN) KeyStep(vk == VK_DOWN ? 1 : -1);
        else if (vk == VK_PRIOR || vk == VK_NEXT) KeyPage(vk == VK_NEXT ? 1 : -1);
        else if (vk == VK_HOME || vk == VK_END) KeyStep(vk == VK_END ? 1 : -1, true);
        else if (act && Searching()) OpenKey(ui.sel);
        else if (act) StartCapture();
        else break;
        done = true;
        break;
    case zTopic: {
        const auto at = std::find_if(ui.topicChips.begin(), ui.topicChips.end(), [&](const auto& c) { return c.first == ui.focus.a; });
        if (at == ui.topicChips.end()) break;
        if (vk == VK_RIGHT && at + 1 != ui.topicChips.end()) ui.focus.a = (at + 1)->first;
        else if (vk == VK_LEFT && at != ui.topicChips.begin()) ui.focus.a = (at - 1)->first;
        else if (act) ScrollToTopic(ui.focus.a);
        else break;
        done = true;
        break;
    }
    case zKeyCapture:
        if (act) StartCapture();
        else if (vk == VK_DELETE || vk == VK_BACK) RemoveChip(-1);
        else break;
        done = true;
        break;
    case zTypeGrid: {
        const int n = int(g.types.size());
        if (vk == VK_LEFT || vk == VK_RIGHT) SelectType(ui.typeCur + (vk == VK_RIGHT ? 1 : -1));
        else if (vk == VK_UP || vk == VK_DOWN) TypeRow(vk == VK_DOWN ? 1 : -1);
        else if (vk == VK_HOME || vk == VK_END) SelectType(vk == VK_HOME ? 0 : n - 1);
        else if (act) ToggleType(ui.typeCur);
        else break;
        done = true;
        break;
    }
    default:
        if (!act) break;
        done = true;
        switch (f.z) {
        case zKeysResetAll: ResetAllKeys(); break;
        case zKeyDefault: ResetRow(); break;
        case zKeyClear: ClearRow(); break;
        case zSearchTypesLink: OpenTypesFromSearch(); break;
        case zTypesAll: TickAll(true); break;
        case zTypesNone: TickAll(false); break;
        case zTypeWin: OpenDefaultApps(); break;
        case zCancel: DestroyWindow(ui.main); break;
        case zApply: Apply(); break;
        case zOk:
            SaveAll(ui.main);
            DestroyWindow(ui.main);
            break;
        default: done = false; break;
        }
    }
    if (!done && (vk == VK_PRIOR || vk == VK_NEXT)) {  // nothing focused takes them: the page scrolls
        ScrollTo(ui.scrollTo + (vk == VK_NEXT ? 1.f : -1.f) * std::max(60.f, ui.viewH - 60));
        return true;
    }
    if (done) {
        ui.cues = true;
        InvalidateAll();
    }
    return done;
}

// ------------------------------------------------------------------------------------------------ the mouse
Hit HitMain(float x, float y)
{
    for (int p = 0; p < kPageCount; ++p)
        if (In(ui.nav[p], x, y)) return {zNav, p};
    if (In(ui.folderLink, x, y)) return {zFolderLink};
    if (In(ui.cancel, x, y)) return {zCancel};
    if (In(ui.apply, x, y) && Pending()) return {zApply};
    if (In(ui.ok, x, y)) return {zOk};
    if (In(ui.searchBox, x, y)) return {zSearchEdit};
    if (In(ui.typesAll, x, y)) return {zTypesAll};
    if (In(ui.typesNone, x, y)) return {zTypesNone};
    if (KeysPage()) {
        if (In(ui.keyFindBox, x, y)) return {zKeyFindEdit};
        if (In(ui.resetAll, x, y) && !g.keys.empty()) return {zKeysResetAll};
        if (ui.sel >= 0) {
            const KeyItem& k = g.keys[size_t(ui.sel)];
            for (size_t i = 0; i < ui.chipX.size(); ++i)
                if (In(ui.chipX[i], x, y)) return {zKeyChipX, ui.sel, int(i)};
            if (In(ui.capture, x, y)) return {zKeyCapture};
            if (In(ui.keyClose, x, y)) return {zKeyClose};
            if (In(ui.keyDefault, x, y) && !RowDefault(k)) return {zKeyDefault};
            if (In(ui.keyClear, x, y) && !RowEmpty(k)) return {zKeyClear};
        }
    }
    return {};
}

// The topics' links and rows; a row of what the mouse does only in a search, where a click goes to its place on the page.
Hit HitKeyGroups(float x, float cy)
{
    for (const KeyGroup& gr : ui.groups) {
        for (const auto& [id, r] : gr.links)
            if (In(r, x, cy)) return {zTopicSetting, id};
        if (!In(gr.card, x, cy)) continue;
        for (const KeyRow& row : gr.rows)
            if (In(row.r, x, cy) && (Searching() || !g.keys[size_t(row.item)].fixed)) return {zKeyRow, row.item};
    }
    return {};
}

Hit HitView(float x, float y)
{
    if (const D2D1_RECT_F t = ScrollThumb(); !Empty(t) && In(Inset(t, -3, 0), x, y)) return {zScroll};
    const float cy = y + ui.scroll;
    if (KeysPage()) {
        for (const auto& [topic, r] : ui.topicChips)
            if (In(r, x, cy)) return {zTopic, topic};
        return HitKeyGroups(x, cy);
    }
    if (TypesPage()) {
        if (In(ui.typeWin, x, cy)) return {zTypeWin};
        for (size_t gi = 0; gi < ui.typeGroups.size(); ++gi)
            if (In(ui.typeGroups[gi].link, x, cy)) return {zTypeGroup, int(gi)};
        for (size_t i = 0; i < ui.typeChips.size(); ++i) {
            if (!In(ui.typeChips[i], x, cy)) continue;
            if (ChoosableApp(int(i)) && In(ui.typeApps[i], x, cy)) return {zTypeApp, int(i)};
            return CanTick() ? Hit{zTypeChip, int(i)} : Hit{};
        }
        return {};
    }
    if (Searching() && !ui.typesQuery.empty() && In(ui.typesLink, x, cy)) return {zSearchTypesLink};
    for (const CardBox& c : ui.cards) {
        if (!In(c.card, x, cy)) continue;
        const int id = c.id;
        const Item& it = kItems[id];
        if (In(c.chevron, x, cy)) return {zChevron, id};
        if (!Disabled(id)) {
            if (it.kind == Kind::Path && !Str(Id(id), g.now)->empty() && In(c.clear, x, cy)) return {zClear, id};
            if (In(c.ctrl, x, cy)) {
                int b = -1;
                for (size_t i = 0; i < c.parts.size(); ++i)
                    if (In(c.parts[i], x, cy)) b = int(i);
                return {zControl, id, b};
            }
            const bool subOn = it.kind == Kind::Threads || (it.kind == Kind::GpuBusy && Get(kGpuBusy, g.now));
            if (subOn && In(c.sub, x, cy)) {
                int b = -1;
                for (size_t i = 0; i < c.subParts.size(); ++i)
                    if (In(c.subParts[i], x, cy)) b = int(i);
                return {zSub, id, b};
            }
        }
        if (ui.openT[id] > 0.5f && NotDefault(id) && In(c.reset, x, cy)) return {zResetLink, id};
        if (In(c.keys, x, cy) || (ui.openT[id] > 0.5f && In(c.keyLink, x, cy))) return {zCardKey, id};
        if (it.kind == Kind::Path && In(c.sub, x, cy)) return {zPathEdit, id};
        return {zCard, id};
    }
    return Searching() ? HitKeyGroups(x, cy) : Hit{};
}

bool IsSlider(const Hit& h)
{
    if (h.a < 0 || h.a >= kIdCount) return false;
    const Kind k = kItems[h.a].kind;
    return (h.z == zControl && (k == Kind::Slider || k == Kind::Threads)) || (h.z == zSub && k == Kind::GpuBusy);
}

void DragSlider(float x)
{
    const CardBox* c = FindCard(ui.drag.a);
    if (!c) return;
    const Kind k = kItems[c->id].kind;
    if (ui.drag.z == zSub) SetValue(kGpuBusy, SliderAt(c->sub, x, 10, 100));
    else if (k == Kind::Threads) SetThreadsUsed(SliderAt(c->ctrl, x, 1, Hw()));
    else {
        const SliderRange r = RangeOf(c->id);
        const int v = SliderAt(c->ctrl, x, r.lo, r.hi);
        SetValue(c->id, std::clamp(r.lo + (v - r.lo + r.step / 2) / r.step * r.step, r.lo, r.hi));
    }
}

Hit FocusOf(const Hit& h)
{
    switch (h.z) {
    case zNav: case zControl: case zSub: case zChevron: case zTopic: return {h.z, h.a};
    case zKeyRow: return {zKeyList};
    case zTypeChip: case zTypeApp: return {zTypeGrid};
    case zKeysResetAll: case zKeyCapture: case zKeyDefault: case zKeyClear: case zCancel: case zApply: case zOk:
    case zSearchTypesLink: case zTypesAll: case zTypesNone: case zTypeWin:
        return {h.z};
    default: return {};
    }
}

void ClickView(const Hit& h)
{
    switch (h.z) {
    case zCard:
    case zChevron: ToggleOpen(h.a); break;
    case zControl: {
        const Kind k = kItems[h.a].kind;
        if (k == Kind::Toggle) SetValue(h.a, !Get(Id(h.a), g.now));
        else if (k == Kind::GpuBusy) ToggleBusy();
        else if ((k == Kind::Segments || k == Kind::Swatches) && h.b >= 0) SetValue(h.a, gOpts[h.a][size_t(h.b)].value);
        else if (k == Kind::Dropdown) OpenPopup(h.a);
        else if (k == Kind::Stepper && h.b >= 0) StepVram(h.b ? 1 : -1);
        else if (k == Kind::Path) BrowsePath(h.a);
        break;
    }
    case zSub:
        if (kItems[h.a].kind == Kind::Threads && h.b >= 0) SetThreadsMode(h.b);
        break;
    case zClear: SetWindowTextW(PathEdit(h.a), L""); break;
    case zPathEdit: SetFocus(PathEdit(h.a)); break;
    case zResetLink: ResetToDefault(h.a); break;
    case zCardKey: OpenKey(gCmdKey[h.a]); break;
    case zKeyRow: OpenKey(h.a); break;
    case zTopic: ScrollToTopic(h.a); break;
    case zTopicSetting: ShowSetting(h.a); break;
    case zSearchTypesLink: OpenTypesFromSearch(); break;
    case zTypeWin: OpenDefaultApps(); break;
    case zTypeGroup: TickGroup(h.a); break;
    case zTypeChip: ToggleType(h.a); break;
    case zTypeApp:
        ui.typeCur = h.a;
        OpenDefaultApps();
        break;
    default: break;
    }
}

void ClickMain(const Hit& h)
{
    switch (h.z) {
    case zNav: SelectPage(h.a); break;
    case zFolderLink: OpenFolder(); break;
    case zCancel: DestroyWindow(ui.main); break;
    case zApply: Apply(); break;
    case zOk:
        SaveAll(ui.main);
        DestroyWindow(ui.main);
        break;
    case zTypesAll: TickAll(true); break;
    case zTypesNone: TickAll(false); break;
    case zKeysResetAll: ResetAllKeys(); break;
    case zKeyChipX: RemoveChip(h.b); break;
    case zKeyCapture: StartCapture(); break;
    case zKeyDefault: ResetRow(); break;
    case zKeyClear: ClearRow(); break;
    case zKeyClose: SelectKey(-1); break;
    case zSearchEdit: SetFocus(ui.search); break;
    case zKeyFindEdit: SetFocus(ui.keyFind); break;
    default: break;
    }
}

void Track(HWND h, bool& tracking)
{
    if (tracking) return;
    TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
    tracking = TrackMouseEvent(&t) != FALSE;
}

// The wheel over the view scrolls it; over the key box while it listens, it is a key.
bool Wheel(WPARAM wp, LPARAM lp)
{
    ClosePopup();
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    const int delta = GET_WHEEL_DELTA_WPARAM(wp);
    POINT m = p;
    ScreenToClient(ui.main, &m);
    if (ui.capturing && In(ui.capture, float(m.x) / ui.s, float(m.y) / ui.s)) {
        const unsigned mods = ((GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) ? Keymap::Ctrl : 0) | ((GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) ? Keymap::Shift : 0) |
                              (GetKeyState(VK_MENU) < 0 ? Keymap::Alt : 0);
        AddChord(delta > 0 ? Keymap::WheelUp : Keymap::WheelDown, mods);
        return true;
    }
    RECT vr;
    GetWindowRect(ui.view, &vr);
    if (!PtInRect(&vr, p)) return false;
    ScrollTo(ui.scrollTo - float(delta) / WHEEL_DELTA * 72);
    return true;
}

// ------------------------------------------------------------------------------------------------ fonts, DPI
void MakeEditFont()
{
    if (ui.editFont) DeleteObject(ui.editFont);
    const int h = -int(std::lround(13.5f * ui.s));
    ui.editFont = CreateFontW(h, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH, gTextFont.c_str());
    const HDC dc = GetDC(ui.main);
    const HGDIOBJ old = SelectObject(dc, ui.editFont);
    wchar_t face[LF_FACESIZE] = L"";
    GetTextFaceW(dc, LF_FACESIZE, face);
    if (_wcsicmp(face, gTextFont.c_str()) != 0) {  // not known to GDI under that name
        SelectObject(dc, old);
        DeleteObject(ui.editFont);
        ui.editFont = CreateFontW(h, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        SelectObject(dc, ui.editFont);
    }
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(ui.main, dc);
    ui.editH = tm.tmHeight + 2;
    for (HWND e : {ui.search, ui.keyFind, ui.pathEdit[0], ui.pathEdit[1]})
        if (e) SendMessageW(e, WM_SETFONT, WPARAM(ui.editFont), TRUE);
}

void SetDpi(UINT dpi)
{
    ui.dpi = dpi;
    ui.s = float(dpi) / 96.f;
    if (gRT) gRT->SetDpi(float(dpi), float(dpi));
    if (gLogo) gLogo->Release();
    gLogo = nullptr;
    MakeEditFont();
}

LRESULT EditColours(WPARAM wp, LPARAM lp)
{
    const HDC dc = HDC(wp);
    SetTextColor(dc, Gdi(IsWindowEnabled(HWND(lp)) ? col::text : col::text3));
    SetBkColor(dc, Gdi(col::ctrl));
    return LRESULT(gEditBrush);
}

// ------------------------------------------------------------------------------------------------ the windows
const wchar_t kMainClass[] = L"DenebConfig", kViewClass[] = L"DenebConfigView", kPopClass[] = L"DenebConfigList";
constexpr UINT kShowWindow = WM_APP + 16;  // from another start of this program: the page (wParam); answered with 1

// Ctrl+Backspace / Ctrl+Delete in a box: the word before / after the caret off, as in a browser (Windows' own edit
// box types a DEL character, a box, for Ctrl+Backspace): the spaces next to the caret with it, a word being a run of
// letters and digits or of other marks (a path's "\" and "." each stop it). A selection: just that.
void DeleteWord(HWND h, bool back)
{
    DWORD a = 0, b = 0;
    SendMessageW(h, EM_GETSEL, WPARAM(&a), LPARAM(&b));
    if (a == b) {
        const int len = GetWindowTextLengthW(h);
        std::wstring t(size_t(len) + 1, L'\0');
        t.resize(size_t(GetWindowTextW(h, t.data(), len + 1)));
        const auto word = [](wchar_t c) { return std::iswalnum(c) || c == L'_'; };
        size_t i = std::min<size_t>(a, t.size());
        if (back) {
            while (i > 0 && std::iswspace(t[i - 1])) --i;
            if (i > 0)
                for (const bool w = word(t[i - 1]); i > 0 && !std::iswspace(t[i - 1]) && word(t[i - 1]) == w;) --i;
            a = DWORD(i);
        } else {
            if (i < t.size())
                for (const bool w = word(t[i]); i < t.size() && !std::iswspace(t[i]) && word(t[i]) == w;) ++i;
            while (i < t.size() && std::iswspace(t[i])) ++i;
            b = DWORD(i);
        }
        if (a == b) return;
        SendMessageW(h, EM_SETSEL, a, b);
    }
    SendMessageW(h, EM_REPLACESEL, TRUE, LPARAM(L""));  // (undoable; EN_CHANGE as typing gives)
}

LRESULT CALLBACK EditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR)
{
    switch (msg) {
    case WM_KEYDOWN: {
        const bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (ctrl && GetKeyState(VK_MENU) >= 0 && (wp == VK_BACK || wp == VK_DELETE)) {
            DeleteWord(h, wp == VK_BACK);
            return 0;
        }
        if (wp == VK_TAB || wp == VK_F1 || (ctrl && (wp == 'F' || wp == 'S'))) {
            OnKey(UINT(wp), false);
            return 0;
        }
        if ((h == ui.search || h == ui.keyFind) && (wp == VK_PRIOR || wp == VK_NEXT)) {
            ScrollTo(ui.scrollTo + (wp == VK_NEXT ? 1.f : -1.f) * std::max(60.f, ui.viewH - 60));
            return 0;
        }
        if (wp == VK_ESCAPE) {
            if ((h == ui.search || h == ui.keyFind) && GetWindowTextLengthW(h)) SetWindowTextW(h, L"");
            else PostMessageW(ui.main, WM_CLOSE, 0, 0);
            return 0;
        }
        if (h == ui.keyFind && (wp == VK_RETURN || wp == VK_DOWN)) {
            ui.cues = true;
            FocusStop({zKeyList});
            return 0;
        }
        if (h == ui.search && (wp == VK_RETURN || wp == VK_DOWN) && (!ui.cards.empty() || !KeyOrder().empty())) {
            ui.cues = true;
            FocusStop(!ui.cards.empty() ? Hit{zControl, ui.cards.front().id} : Hit{zKeyList});
            return 0;
        }
        break;
    }
    case WM_CHAR:
        // No beep (Ctrl+F, Ctrl+S too); no DEL character for Ctrl+Backspace (DeleteWord has done it).
        if (wp == L'\t' || wp == L'\r' || wp == L'\n' || wp == 27 || wp == 6 || wp == 19 || wp == 0x7F) return 0;
        break;
    case WM_SETFOCUS:
        ui.focus = EditStop(h);
        InvalidateAll();
        break;
    case WM_KILLFOCUS:
        InvalidateAll();
        break;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

HWND MakeEdit(HWND parent, const wchar_t* cue)
{
    const HWND e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowSubclass(e, EditProc, 1, 0);
    SendMessageW(e, EM_SETCUEBANNER, TRUE, LPARAM(cue));  // (focused too, until something is typed)
    SendMessageW(e, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    return e;
}

LRESULT CALLBACK PopProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: PaintWith(h, PaintPopup); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_MOUSEMOVE: {
        const float x = float(GET_X_LPARAM(lp)) / ui.s, y = float(GET_Y_LPARAM(lp)) / ui.s;
        int hot = ui.popHot;
        for (size_t i = 0; i < ui.popRows.size(); ++i)
            if (In(ui.popRows[i], x, y)) hot = int(i);
        if (hot != ui.popHot) {
            ui.popHot = hot;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        const float x = float(GET_X_LPARAM(lp)) / ui.s, y = float(GET_Y_LPARAM(lp)) / ui.s;
        if (x < 0 || y < 0 || x >= ui.popW || y >= ui.popH) ClosePopup();  // a click outside the list
        return 0;
    }
    case WM_LBUTTONUP: {
        const float x = float(GET_X_LPARAM(lp)) / ui.s, y = float(GET_Y_LPARAM(lp)) / ui.s;
        for (size_t i = 0; i < ui.popRows.size(); ++i)
            if (In(ui.popRows[i], x, y)) {
                ChoosePopup(int(i));
                break;
            }
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (HWND(lp) != h) ClosePopup();
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK ViewProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: PaintWith(h, PaintView); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: return EditColours(wp, lp);
    case WM_COMMAND:
        if (HIWORD(wp) == EN_CHANGE)
            for (int id : {kProfile, kEditor})
                if (HWND(lp) == PathEdit(id)) {
                    const std::wstring t = Trim(WindowText(HWND(lp)));
                    if (t != *Str(Id(id), g.now)) {
                        *Str(Id(id), g.now) = t;
                        ui.saved = false;
                        InvalidateAll();
                    }
                }
        return 0;
    case WM_MOUSEMOVE: {
        const float x = float(GET_X_LPARAM(lp)) / ui.s, y = float(GET_Y_LPARAM(lp)) / ui.s;
        Track(h, ui.trackV);
        if (ui.drag.z == zScroll) {
            const D2D1_RECT_F t = ScrollThumb();
            const float range = ui.viewH - (Ht(t) + 6);
            if (range > 0) {
                ui.scroll = ui.scrollTo = std::clamp(ui.dragScroll0 + (y - ui.dragY0) / range * MaxScroll(), 0.f, MaxScroll());
                PlaceEdits();
                InvalidateRect(h, nullptr, FALSE);
            }
        } else if (ui.drag.z != zNone) {
            DragSlider(x);
        } else {
            const Hit hit = HitView(x, y);
            if (!(hit == ui.hoverV)) {
                ui.hoverV = hit;
                InvalidateRect(h, nullptr, FALSE);
            }
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        ui.trackV = false;
        if (ui.hoverV.z != zNone) {
            ui.hoverV = {};
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        const float x = float(GET_X_LPARAM(lp)) / ui.s, y = float(GET_Y_LPARAM(lp)) / ui.s;
        StopCapture();
        ui.cues = false;
        const Hit hit = HitView(x, y);
        if (msg == WM_LBUTTONDOWN) ui.rowClick = hit.z == zKeyRow;
        if (hit.z != zPathEdit) SetFocus(ui.main);
        if (const Hit f = FocusOf(hit); f.z != zNone) ui.focus = f;
        if (hit.z == zScroll) {
            ui.drag = hit;
            ui.dragY0 = y;
            ui.dragScroll0 = ui.scroll;
            SetCapture(h);
        } else if (IsSlider(hit)) {
            ui.drag = hit;
            SetCapture(h);
            DragSlider(x);
        } else if (KeysPage() && msg == WM_LBUTTONDBLCLK && ui.rowClick) {
            // The row the first click chose (the list may have scrolled to make room since), or put away.
            if (ui.sel < 0) SelectKey(ui.lastSel);
            StartCapture();
        } else if (KeysPage() && hit.z == zKeyRow) {
            SelectKey(hit.a == ui.sel ? -1 : hit.a);
        } else {
            ui.press = hit;
            SetCapture(h);
        }
        InvalidateAll();
        return 0;
    }
    case WM_LBUTTONUP: {
        const float x = float(GET_X_LPARAM(lp)) / ui.s, y = float(GET_Y_LPARAM(lp)) / ui.s;
        const Hit press = ui.press;
        ui.press = ui.drag = {};
        if (GetCapture() == h) ReleaseCapture();
        if (press.z != zNone && HitView(x, y) == press) ClickView(press);
        InvalidateAll();
        return 0;
    }
    case WM_CAPTURECHANGED:
        ui.press = ui.drag = {};
        return 0;
    case WM_MOUSEWHEEL:
        if (Wheel(wp, lp)) return 0;
        break;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && (ui.hoverV.z == zResetLink || ui.hoverV.z == zCardKey || ui.hoverV.z == zTopicSetting || ui.hoverV.z == zSearchTypesLink ||
                                       ui.hoverV.z == zTypeGroup || ui.hoverV.z == zTypeApp)) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK MainProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: PaintWith(h, PaintMain); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        if (ui.view) {
            ClosePopup();
            Relayout();
        }
        return 0;
    case WM_MOVE:
        ClosePopup();
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* m = reinterpret_cast<MINMAXINFO*>(lp);
        const float s = float(GetDpiForWindow(h)) / 96.f;
        m->ptMinTrackSize = {LONG(900 * s), LONG(640 * s)};  // every page in the list above the note and the folder link
        return 0;
    }
    case WM_DPICHANGED: {
        SetDpi(HIWORD(wp));
        const RECT* r = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        Relayout();
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) {
            ClosePopup();
            for (int k = 0; k < kInputKinds; ++k) {  // no reports come while another window is in front: none held
                std::fill(std::begin(gLive[k].axis), std::end(gLive[k].axis), 0.f);
                InvalidateMeter(k);
            }
        } else {
            RefreshTypes();  // back from Windows' Default apps, perhaps
        }
        break;
    case WM_INPUT: {  // a game controller's report (the only raw input registered)
        ControllerReport r;
        if (gControllers.Parse(reinterpret_cast<HRAWINPUT>(lp), r)) OnController(r);
        break;  // DefWindowProc frees the input
    }
    case WM_INPUT_DEVICE_CHANGE:
        if (wp == GIDC_REMOVAL) {
            gControllers.Forget(reinterpret_cast<HANDLE>(lp));
            gButtons.erase(reinterpret_cast<HANDLE>(lp));
        }
        FindControllers();
        return 0;
    case WM_APP + 15: {  // a test's controller, as Deneb takes it: wParam X Y Z, lParam Rx Ry Rz (16 bits each, a 3D
                         // mouse's counts), wParam's bit 48 a joystick
        ControllerReport r;
        r.kind = (uint64_t(wp) >> 48) & 1 ? kInputJoystick : kInput3dMouse;
        r.device = reinterpret_cast<HANDLE>(kTestDevice + r.kind);
        for (int i = 0; i < 3; ++i) {
            r.axis[i] = std::clamp(int16_t(uint16_t(uint64_t(wp) >> (16 * i))) / Controllers::kFullScale, -1.0f, 1.0f);
            r.axis[3 + i] = std::clamp(int16_t(uint16_t(uint64_t(lp) >> (16 * i))) / Controllers::kFullScale, -1.0f, 1.0f);
        }
        r.has = 0x3F;
        OnController(r);
        return 0;
    }
    case kShowWindow:  // started again: to the front, on the page asked for (-1 none) unless a box is open over it
        if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
        SetForegroundWindow(GetLastActivePopup(h));
        if (int(wp) >= 0 && int(wp) < kPageCount && IsWindowEnabled(h)) GoToPage(int(wp));
        return 1;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: return EditColours(wp, lp);
    case WM_COMMAND:
        if (HIWORD(wp) == EN_CHANGE && HWND(lp) == ui.search) OnSearch();
        else if (HIWORD(wp) == EN_CHANGE && HWND(lp) == ui.keyFind) OnKeyFind();
        return 0;
    case WM_TIMER:
        if (wp == kAnimTimer) Tick();
        return 0;
    case WM_KILLFOCUS:
        StopCapture();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_SETFOCUS:
        InvalidateAll();
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (ui.capturing) {  // every key is one to give, Tab, Enter, Esc and Alt+... too
            const UINT vk = UINT(wp);
            if (vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN || vk == VK_PROCESSKEY || (lp & (1 << 30)))
                return 0;  // a modifier alone, or the key repeating
            AddChord(vk, Mods());
            return 0;
        }
        if (OnKey(UINT(wp), msg == WM_SYSKEYDOWN)) return 0;
        break;
    case WM_KEYUP:
    case WM_SYSKEYUP:
    case WM_CHAR:
    case WM_SYSCHAR:
    case WM_DEADCHAR:
    case WM_SYSDEADCHAR:
        if (ui.capturing) return 0;  // no beep, no menu (F10, Alt)
        if (msg == WM_CHAR) return 0;
        break;
    case WM_MOUSEMOVE: {
        Track(h, ui.trackM);
        const Hit hit = HitMain(float(GET_X_LPARAM(lp)) / ui.s, float(GET_Y_LPARAM(lp)) / ui.s);
        if (!(hit == ui.hoverM)) {
            ui.hoverM = hit;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        ui.trackM = false;
        if (ui.hoverM.z != zNone) {
            ui.hoverM = {};
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        const Hit hit = HitMain(float(GET_X_LPARAM(lp)) / ui.s, float(GET_Y_LPARAM(lp)) / ui.s);
        if (hit.z != zKeyCapture) StopCapture();
        ui.cues = false;
        if (hit.z != zSearchEdit && hit.z != zKeyFindEdit) SetFocus(h);
        if (const Hit f = FocusOf(hit); f.z != zNone) ui.focus = f;
        ui.press = hit;
        SetCapture(h);
        InvalidateAll();
        return 0;
    }
    case WM_LBUTTONUP: {
        const Hit press = ui.press;
        ui.press = {};
        if (GetCapture() == h) ReleaseCapture();
        if (press.z != zNone && HitMain(float(GET_X_LPARAM(lp)) / ui.s, float(GET_Y_LPARAM(lp)) / ui.s) == press) ClickMain(press);
        if (IsWindow(h)) InvalidateAll();
        return 0;
    }
    case WM_MOUSEWHEEL:
        if (Wheel(wp, lp)) return 0;
        break;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && HWND(wp) == h && ui.hoverM.z == zFolderLink) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_CLOSE:
        if (Pending()) {
            const int n = Pending();
            const std::wstring text = L"Save " + std::to_wstring(n) + (n == 1 ? L" change" : L" changes") + L" to Deneb's settings before closing?";
            const int a = MessageBoxW(h, text.c_str(), L"Deneb settings", MB_YESNOCANCEL | MB_ICONQUESTION);
            if (a == IDCANCEL) return 0;
            if (a == IDYES) SaveAll(h);
        }
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int PageFromArg(const wchar_t* a)
{
    static const wchar_t* const names[] = {L"performance", L"view", L"mouse", L"input", L"colour", L"raw", L"files", L"types", L"keys"};
    static_assert(std::size(names) == kPageCount);
    for (int p = 0; p < kPageCount; ++p)
        if (!_wcsicmp(a, names[p])) return p;
    if (!_wcsicmp(a, L"color")) return kColour;
    return -1;
}

std::wstring ExePath(HANDLE process)
{
    wchar_t buf[MAX_PATH * 4];
    DWORD n = DWORD(std::size(buf));
    return QueryFullProcessImageNameW(process, 0, buf, &n) ? std::wstring(buf, n) : std::wstring();
}

// The window this very program has open already (another copy's, which has its own Deneb.ini, is not it), told to come
// to the front on `page`; false when there is none, or it does not answer.
bool ShowOpenWindow(int page)
{
    const std::wstring mine = ExePath(GetCurrentProcess());
    for (HWND h = nullptr; (h = FindWindowExW(nullptr, h, kMainClass, nullptr)) != nullptr;) {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        const HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!p) continue;
        const std::wstring its = ExePath(p);
        CloseHandle(p);
        if (its.empty() || _wcsicmp(its.c_str(), mine.c_str()) != 0) continue;
        AllowSetForegroundWindow(pid);
        DWORD_PTR took = 0;
        if (SendMessageTimeoutW(h, kShowWindow, WPARAM(page), 0, SMTO_ABORTIFHUNG, 2000, &took) && took == 1) return true;
    }
    return false;
}

// --check-guide: guide.h held against the actions this Deneb.exe lists. What does not match is written out; how much.
int CheckGuide()
{
    std::wstring out = g.keysError;
    int n = g.keysError.empty() ? 0 : 1;
    const auto say = [&](const std::wstring& what) {
        out += what + L"\n";
        ++n;
    };
    if (!n) {
        for (const KeyItem& k : g.keys)
            if (k.guide < 0) say(L"no line in guide.h: " + k.section + L"\t" + k.name);
        for (int r = 0; r < kGuideCount; ++r) {
            if (gGuideItem[r] < 0 && (UpscalerInstalled() || wcscmp(kGuide[r].name, L"Upscaled") != 0)) say(L"no such action: " + std::wstring(kGuide[r].section) + L"\t" + kGuide[r].name);
            if (r && kGuide[r].topic < kGuide[r - 1].topic) say(L"out of its topic: " + std::wstring(kGuide[r].title ? kGuide[r].title : kGuide[r].name));
        }
        for (int id = 0; id < kIdCount; ++id)
            if (kItems[id].cmd && gCmdKey[id] < 0 && Here(id)) say(L"no such action, of the setting " + std::wstring(kItems[id].title) + L": " + kItems[id].cmd);
        if (!n) out = std::to_wstring(g.keys.size()) + L" rows, " + std::to_wstring(kTopicCount) + L" topics: every action has its line\n";
    }
    const std::string text = WideToUtf8(out);
    DWORD wrote = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text.data(), DWORD(text.size()), &wrote, nullptr);
    return n;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show)
{
    int page = -1;
    bool check = false;
    for (int i = 1; i < __argc; ++i) {
        if (!_wcsicmp(__wargv[i], L"--keys")) page = kKeys;
        else if (!_wcsicmp(__wargv[i], L"--page") && i + 1 < __argc) page = PageFromArg(__wargv[++i]);
        else if (!_wcsicmp(__wargv[i], L"--check-guide")) check = true;
    }
    if (check) {
        LoadModel();
        return CheckGuide();
    }
    // One at a time from here to its window: Settings opened twice finds the first one's.
    const HANDLE turn = CreateMutexW(nullptr, FALSE, L"Local\\DenebConfigStart");
    if (turn) WaitForSingleObject(turn, 5000);
    if (ShowOpenWindow(page)) return 0;

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &gD2D)) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&gDW)))) {
        MessageBoxW(nullptr, L"Direct2D is not available.", L"Deneb settings", MB_ICONERROR);
        return 1;
    }
    gFormats.reserve(64);
    if (HasFont(L"Segoe UI Variable Text")) gTextFont = L"Segoe UI Variable Text";
    if (HasFont(L"Segoe UI Variable Display")) gTitleFont = L"Segoe UI Variable Display";
    if (HasFont(L"Segoe Fluent Icons")) gIconFont = L"Segoe Fluent Icons";
    const D2D1_STROKE_STYLE_PROPERTIES dash = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                                         D2D1_LINE_JOIN_ROUND, 10, D2D1_DASH_STYLE_DASH);
    gD2D->CreateStrokeStyle(dash, nullptr, 0, &gDash);
    gEditBrush = CreateSolidBrush(Gdi(col::ctrl));
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);  // the shell's association queries, its choice of app

    LoadModel();
    BuildTypes();
    BuildOptions();
    BuildKeyGroups();
    for (int id = 0; id < kIdCount; ++id) ui.knob[id] = KnobTarget(id);
    if (page >= 0) ui.page = page;
    ui.lastPage = ui.page;

    const HICON big = HICON(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
    const HICON smallIcon = HICON(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = MainProc;
    wc.hInstance = inst;
    wc.hIcon = big;
    wc.hIconSm = smallIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kMainClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = ViewProc;
    wc.hIcon = wc.hIconSm = nullptr;
    wc.lpszClassName = kViewClass;
    RegisterClassExW(&wc);
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = PopProc;
    wc.lpszClassName = kPopClass;
    RegisterClassExW(&wc);

    // The window in the middle of the monitor the pointer is on, sized for its DPI.
    POINT pt;
    GetCursorPos(&pt);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    ui.main = CreateWindowExW(0, kMainClass, L"Deneb settings", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, mi.rcWork.left, mi.rcWork.top, 200, 200,
                              nullptr, nullptr, inst, nullptr);
    if (!ui.main) return 1;
    SetDpi(GetDpiForWindow(ui.main));
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(ui.main, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    const COLORREF caption = Gdi(col::side);
    DwmSetWindowAttribute(ui.main, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
    ImmAssociateContext(ui.main, nullptr);  // keys, not a Korean or Japanese input method's letters
    ui.view = CreateWindowExW(0, kViewClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 10, 10, ui.main, nullptr, inst, nullptr);
    ui.pop = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, kPopClass, L"", WS_POPUP, 0, 0, 10, 10, ui.main, nullptr, inst, nullptr);
    const int round = 3;  // DWMWCP_ROUNDSMALL
    ui.popFrame = FAILED(DwmSetWindowAttribute(ui.pop, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof(round)));
    const COLORREF border = Gdi(col::ctrlStroke);
    DwmSetWindowAttribute(ui.pop, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof(border));
    ui.search = MakeEdit(ui.main, L"Search settings and help");
    ui.keyFind = MakeEdit(ui.main, L"Find an action or a key");
    ui.pathEdit[0] = MakeEdit(ui.view, L"Empty: the monitor colours chosen above");
    ui.pathEdit[1] = MakeEdit(ui.view, L"Empty: Deneb asks for the program the first time");
    MakeEditFont();
    SetWindowTextW(ui.pathEdit[0], g.now.profile.c_str());
    SetWindowTextW(ui.pathEdit[1], g.now.editor.c_str());

    RECT r{0, 0, LONG(1100 * ui.s), LONG(780 * ui.s)};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, ui.dpi);
    const int ww = std::min(int(r.right - r.left), int((mi.rcWork.right - mi.rcWork.left) * 94 / 100));
    const int wh = std::min(int(r.bottom - r.top), int((mi.rcWork.bottom - mi.rcWork.top) * 94 / 100));
    SetWindowPos(ui.main, nullptr, (mi.rcWork.left + mi.rcWork.right - ww) / 2, (mi.rcWork.top + mi.rcWork.bottom - wh) / 2, ww, wh,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    Relayout();
    gControllers.Register(ui.main, true, true);  // both kinds, on or off in Deneb: their axes are shown either way
    FindControllers();
    ui.focus = {zNav, ui.page};
    EnsureRT();  // ready to paint as it shows: no white window first
    ShowWindow(ui.main, show);
    SetFocus(page == kKeys ? ui.keyFind : ui.main);
    if (turn) {
        ReleaseMutex(turn);
        CloseHandle(turn);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
