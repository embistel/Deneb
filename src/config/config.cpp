// deneb_config.exe - Deneb's settings in pages: Performance, UI, Image (Deneb.ini) and Keys (deneb_keys.ini).
// It lives next to Deneb.exe and finds the files where Deneb does (settings.cpp and keymap.cpp are compiled in, with
// their rules). Only what was changed is written, a key at a time, as Deneb writes them: other Deneb windows may write
// theirs meanwhile. A Deneb window takes the changes when it starts, or with Alt+Space > Config > Reload config.
// The keys' list and their defaults come from Deneb.exe itself (--list-keys), so they are always that version's.
#include "config_ids.h"
#include "keymap.h"
#include "settings.h"
#include "util.h"

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <imm.h>
#include <windowsx.h>

#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <string>
#include <vector>

using namespace deneb;

namespace {

constexpr UINT WM_APP_CHORD = WM_APP + 1;  // the capture box to its page: a key pressed (wParam vk, lParam mods)
const wchar_t kCaptureClass[] = L"DenebKeyCapture";

using Chord = std::pair<uint32_t, unsigned>;  // (vk, Keymap::Ctrl | Shift | Alt)

struct KeyItem {
    std::wstring section, name, defaults;  // as Deneb.exe --list-keys gives them
    std::vector<Chord> was, now;           // in the file (its defaults while it has no line), and as edited here
};

// Wheel zoom per notch, as Deneb's Config > Wheel zoom has them (0: the zoom levels).
const double kWheelSteps[] = {2.0, 0, 1.25, 1.1};
const wchar_t* const kWheelLabels[] = {L"Coarse: ×2 per notch", L"Levels: 100, 150, 200, 300% … (default)",
                                       L"Smooth: ×1.25 per notch", L"Fine: ×1.1 per notch"};

struct Model {
    Settings was, now;
    std::wstring rbuttonWas, rbutton;  // deneb_keys.ini [Mouse] RButton: ROI or Menu
    std::wstring editorWas, editor;    // Deneb.ini [External] editor, as written there
    std::wstring profileWas, profile;  // Deneb.ini [View] display-profile, as written there
    std::vector<KeyItem> keys;
    std::wstring keysError;            // why there is no list
    HWND capture = nullptr;            // the Keys page's capture box, once it is made
    int sel = -1;                      // the item the Keys page edits (index in keys)
    bool filling = false;              // controls being set: no change reported
} g;

std::wstring Trim(const std::wstring& s)
{
    const size_t a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
    return a == std::wstring::npos ? std::wstring() : s.substr(a, b - a + 1);
}

std::wstring ExeDir()
{
    wchar_t buf[MAX_PATH * 4];
    return DirectoryOf(std::wstring(buf, GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)))));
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

std::wstring ShownText(const std::vector<Chord>& chords)
{
    std::wstring s;
    for (const Chord& c : chords) s += (s.empty() ? L"" : L", ") + Keymap::ChordText(c.first, c.second);
    return s;
}

// The [Browse] keys are a keymap of their own (the list's, before the others); every other section is one keymap,
// where a key given to two items is the first one's (in the order Deneb lists them).
bool SameScope(const KeyItem& a, const KeyItem& b) { return (a.section == L"Browse") == (b.section == L"Browse"); }

std::wstring SectionTitle(const std::wstring& s)
{
    if (s == L"Instance") return L"Keys in no menu";
    if (s == L"Menu") return L"Window menu";
    if (s == L"Browse") return L"Browse list (Up / Down opens it)";
    std::wstring t;
    for (wchar_t c : s) t += c == L'/' ? std::wstring(L" > ") : std::wstring(1, c);
    return t;
}

std::wstring ItemTitle(const KeyItem& k) { return SectionTitle(k.section) + L" > " + k.name; }

// Deneb.exe --list-keys: section, item and default keys, a line each.
bool LoadKeyList(std::wstring& err)
{
    const std::wstring exe = ExeDir() + L"\\Deneb.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        err = L"Deneb.exe is not next to deneb_config.exe: the keys cannot be listed.";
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
        wchar_t value[512];
        GetPrivateProfileStringW(k.section.c_str(), k.name.c_str(), kMissing, value, DWORD(std::size(value)), path.c_str());
        k.was = k.now = ParseKeys(wcscmp(value, kMissing) == 0 ? k.defaults : value);
        g.keys.push_back(std::move(k));
    }
    if (g.keys.empty()) err = L"Deneb.exe listed no keys (an older Deneb?).";
    return !g.keys.empty();
}

// ------------------------------------------------------------------------------------------------ model
void LoadModel()
{
    g.was.Load();  // as Deneb reads it (a key missing from the file is added with its default)
    g.now = g.was;
    g.editor = g.editorWas = IniValue(L"External", L"editor");
    g.profile = g.profileWas = IniValue(L"View", L"display-profile");
    // deneb_keys.ini, created as Deneb creates it (its header) when it is not there yet.
    if (GetFileAttributesW(Keymap::FilePath().c_str()) == INVALID_FILE_ATTRIBUTES) {
        Keymap k;
        k.Load({});
    }
    const std::wstring rb = Keymap::Value(L"Mouse", L"RButton", L"ROI");
    g.rbutton = g.rbuttonWas = _wcsnicmp(rb.c_str(), L"Menu", 4) == 0 ? L"Menu" : L"ROI";
    if (!LoadKeyList(g.keysError)) g.keys.clear();
}

// Every changed value written, a key at a time (Apply and OK, from each page that was opened: once is enough).
void SaveModel()
{
    const Settings& n = g.now;
    const Settings& w = g.was;
    const struct { const wchar_t* key; bool changed; } keys[] = {
        {L"max-threads", n.maxThreads != w.maxThreads},
        {L"gpu-decode", n.gpuDecode != w.gpuDecode},
        {L"gpu-busy", n.gpuBusyPercent != w.gpuBusyPercent},
        {L"vram-budget", n.vramBudgetMB != w.vramBudgetMB},
        {L"ram-budget", n.ramBudgetMB != w.ramBudgetMB},
        {L"wheel-zoom", n.wheelStep != w.wheelStep},
        {L"remember-position", n.rememberPosition != w.rememberPosition},
        {L"resize-window-on-next", n.resizeOnNext != w.resizeOnNext},
        {L"tool-bar", n.toolBar != w.toolBar},
        {L"point-tags", n.pointTags != w.pointTags},
        {L"status-panel", n.statusPanel != w.statusPanel},
        {L"info", n.info != w.info},
        {L"grid", n.grid != w.grid},
        {L"values", n.values != w.values},
        {L"debug_info", n.debugInfo != w.debugInfo},
        {L"filter", n.filter != w.filter},
        {L"background", n.background != w.background},
        {L"confirm-delete", n.confirmDelete != w.confirmDelete},
        {L"color-management", n.colorManagement != w.colorManagement},
        {L"raw-develop", n.rawDevelop != w.rawDevelop},
        {L"camera-color", n.cameraColor != w.cameraColor},
        {L"lens-correction", n.lensCorrection != w.lensCorrection},
        {L"save-quality", n.saveQuality != w.saveQuality},
        {L"save-as-xmp", n.saveAsXmp != w.saveAsXmp},
        {L"auto-levels", n.autoStretch != w.autoStretch},
    };
    for (const auto& k : keys)
        if (k.changed) n.Save(k.key);
    g.was = g.now;
    if (g.editor != g.editorWas) SetIniValue(L"External", L"editor", g.editor);
    if (g.profile != g.profileWas) SetIniValue(L"View", L"display-profile", g.profile);
    g.editorWas = g.editor;
    g.profileWas = g.profile;
    const std::wstring& keysPath = Keymap::FilePath();
    if (g.rbutton != g.rbuttonWas) WritePrivateProfileStringW(L"Mouse", L"RButton", g.rbutton.c_str(), keysPath.c_str());
    g.rbuttonWas = g.rbutton;
    for (KeyItem& k : g.keys)
        if (k.now != k.was) {
            WritePrivateProfileStringW(k.section.c_str(), k.name.c_str(), IniText(k.now).c_str(), keysPath.c_str());
            k.was = k.now;
        }
}

// ------------------------------------------------------------------------------------------------ page helpers
void Changed(HWND page)
{
    if (!g.filling) PropSheet_Changed(GetParent(page), page);
}

void SetCheck(HWND page, int id, bool on) { CheckDlgButton(page, id, on ? BST_CHECKED : BST_UNCHECKED); }
bool Checked(HWND page, int id) { return IsDlgButtonChecked(page, id) == BST_CHECKED; }

void SetSpin(HWND page, int id, int lo, int hi, int value)
{
    SendDlgItemMessageW(page, id, UDM_SETRANGE32, WPARAM(lo), LPARAM(hi));
    SendDlgItemMessageW(page, id, UDM_SETPOS32, 0, LPARAM(value));
}

// The number in a spin's box, held to its range.
int SpinValue(HWND page, int id)
{
    int lo = 0, hi = 0;
    SendDlgItemMessageW(page, id, UDM_GETRANGE32, WPARAM(&lo), LPARAM(&hi));
    BOOL bad = FALSE;
    const int v = int(SendDlgItemMessageW(page, id, UDM_GETPOS32, 0, LPARAM(&bad)));
    return std::clamp(v, lo, hi);
}

void ShowFiles(HWND page)
{
    SetDlgItemTextW(page, IDC_FILES, (L"Files: " + SettingsPath() + L", " + Keymap::FilePath()).c_str());
}

std::wstring Text(HWND page, int id)
{
    const HWND h = GetDlgItem(page, id);
    std::wstring s(size_t(GetWindowTextLengthW(h)) + 1, L'\0');
    s.resize(size_t(GetWindowTextW(h, s.data(), int(s.size()))));
    return Trim(s);
}

// An open-file box for a program or an ICC profile: the file chosen, quoted when it is a program; empty: none chosen.
std::wstring Browse(HWND page, const std::wstring& current, bool program)
{
    wchar_t file[MAX_PATH * 4] = L"";
    std::wstring start = current;
    if (start.size() >= 2 && start.front() == L'"') start = start.substr(1, start.find(L'"', 1) - 1);
    wcsncpy_s(file, start.c_str(), _TRUNCATE);
    OPENFILENAMEW of{sizeof(of)};
    of.hwndOwner = page;
    of.lpstrFile = file;
    of.nMaxFile = DWORD(std::size(file));
    of.lpstrFilter = program ? L"Programs (*.exe)\0*.exe\0All files\0*.*\0" : L"ICC profiles (*.icc, *.icm)\0*.icc;*.icm\0All files\0*.*\0";
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&of)) return {};
    return program ? L"\"" + std::wstring(file) + L"\"" : std::wstring(file);
}

// ------------------------------------------------------------------------------------------------ Performance
void PerformanceShowEnabled(HWND page)
{
    const bool but = Checked(page, IDC_THREADS_BUT), gpu = Checked(page, IDC_GPU_DECODE), busy = gpu && Checked(page, IDC_GPU_BUSY);
    for (int id : {IDC_THREADS_BUT_N, IDC_THREADS_BUT_SPIN}) EnableWindow(GetDlgItem(page, id), but);
    for (int id : {IDC_THREADS_EXACT_N, IDC_THREADS_EXACT_SPIN}) EnableWindow(GetDlgItem(page, id), !but);
    EnableWindow(GetDlgItem(page, IDC_GPU_BUSY), gpu);
    for (int id : {IDC_GPU_BUSY_N, IDC_GPU_BUSY_SPIN, IDC_GPU_BUSY_UNIT}) EnableWindow(GetDlgItem(page, id), busy);
}

void PerformanceNote(HWND page)
{
    const int hw = int(HardwareThreads());
    const int n = Checked(page, IDC_THREADS_BUT) ? std::max(1, hw - SpinValue(page, IDC_THREADS_BUT_SPIN))
                                                 : std::min(hw, SpinValue(page, IDC_THREADS_EXACT_SPIN));
    wchar_t text[160];
    swprintf(text, std::size(text), L"This PC has %d hardware threads: Deneb would use %d. Default: all but 1.", hw, n);
    SetDlgItemTextW(page, IDC_THREADS_NOTE, text);
}

void PerformanceInit(HWND page)
{
    const Settings& s = g.now;
    const int hw = int(HardwareThreads());
    const bool but = s.maxThreads <= 0;
    CheckRadioButton(page, IDC_THREADS_BUT, IDC_THREADS_EXACT, but ? IDC_THREADS_BUT : IDC_THREADS_EXACT);
    SetSpin(page, IDC_THREADS_BUT_SPIN, 0, std::max(0, hw - 1), but ? std::min(-s.maxThreads, hw - 1) : 1);
    SetSpin(page, IDC_THREADS_EXACT_SPIN, 1, hw, but ? std::max(1, hw - 1) : std::min(s.maxThreads, hw));
    SetCheck(page, IDC_GPU_DECODE, s.gpuDecode);
    SetCheck(page, IDC_GPU_BUSY, s.gpuBusyPercent > 0);
    SetSpin(page, IDC_GPU_BUSY_SPIN, 10, 100, s.gpuBusyPercent > 0 ? int(s.gpuBusyPercent) : 70);
    SetSpin(page, IDC_VRAM_SPIN, 16, 65536, int(s.vramBudgetMB));
    // As Deneb's Config > Memory budget: Auto, the sizes up to four fifths of this PC's memory, the file's own size.
    const HWND ram = GetDlgItem(page, IDC_RAM);
    const uint64_t physical = PhysicalMemoryBytes();
    const auto add = [&](const std::wstring& text, uint32_t mb) {
        const int i = ComboBox_AddString(ram, text.c_str());
        ComboBox_SetItemData(ram, i, mb);
        if (mb == s.ramBudgetMB) ComboBox_SetCurSel(ram, i);
    };
    add(L"Auto (" + MemorySizeText(RamBudgetBytes(0, physical)) + L")", 0);
    bool listed = s.ramBudgetMB == 0;
    for (uint32_t gb : kRamSizesGB) {
        if (physical && (uint64_t(gb) << 30) > physical / 5 * 4) break;
        add(std::to_wstring(gb) + L" GB", gb * 1024);
        listed = listed || s.ramBudgetMB == gb * 1024;
    }
    if (!listed) add(MemorySizeText(uint64_t(s.ramBudgetMB) << 20) + L" (Deneb.ini)", s.ramBudgetMB);
    PerformanceShowEnabled(page);
    PerformanceNote(page);
}

void PerformanceCollect(HWND page)
{
    Settings& s = g.now;
    s.maxThreads = Checked(page, IDC_THREADS_BUT) ? -SpinValue(page, IDC_THREADS_BUT_SPIN) : SpinValue(page, IDC_THREADS_EXACT_SPIN);
    s.gpuDecode = Checked(page, IDC_GPU_DECODE);
    // Off while the GPU codec is off too: a busy mark only matters to it, and it keeps its value meanwhile.
    s.gpuBusyPercent = Checked(page, IDC_GPU_BUSY) ? uint32_t(SpinValue(page, IDC_GPU_BUSY_SPIN)) : 0;
    s.vramBudgetMB = uint32_t(SpinValue(page, IDC_VRAM_SPIN));
    const HWND ram = GetDlgItem(page, IDC_RAM);
    if (const int i = ComboBox_GetCurSel(ram); i >= 0) s.ramBudgetMB = uint32_t(ComboBox_GetItemData(ram, i));
}

// ------------------------------------------------------------------------------------------------ UI
void UiInit(HWND page)
{
    const Settings& s = g.now;
    CheckRadioButton(page, IDC_RBUTTON_ROI, IDC_RBUTTON_MENU, g.rbutton == L"Menu" ? IDC_RBUTTON_MENU : IDC_RBUTTON_ROI);
    const HWND wheel = GetDlgItem(page, IDC_WHEEL);
    int at = -1;
    for (size_t i = 0; i < std::size(kWheelSteps); ++i) {
        ComboBox_AddString(wheel, kWheelLabels[i]);
        if (kWheelSteps[i] == s.wheelStep) at = int(i);
    }
    if (at < 0) {  // a factor typed into Deneb.ini: kept, as the last entry
        wchar_t text[64];
        swprintf(text, std::size(text), L"×%.4g per notch (Deneb.ini)", s.wheelStep);
        at = ComboBox_AddString(wheel, text);
    }
    ComboBox_SetCurSel(wheel, at);
    SetCheck(page, IDC_REMEMBER_POS, s.rememberPosition);
    SetCheck(page, IDC_RESIZE_ON_NEXT, s.resizeOnNext);
    SetCheck(page, IDC_TOOL_BAR, s.toolBar);
    SetCheck(page, IDC_POINT_TAGS, s.pointTags);
    SetCheck(page, IDC_STATUS_PANEL, s.statusPanel);
    SetCheck(page, IDC_INFO_PANEL, s.info);
    SetCheck(page, IDC_GRID, s.grid);
    SetCheck(page, IDC_VALUES, s.values);
    SetCheck(page, IDC_DEBUG_INFO, s.debugInfo);
    const HWND filter = GetDlgItem(page, IDC_FILTER), background = GetDlgItem(page, IDC_BACKGROUND);
    for (uint32_t i = 0; i < 5; ++i) ComboBox_AddString(filter, FilterLabel(ZoomFilter(i)));
    ComboBox_SetCurSel(filter, int(s.filter));
    for (uint32_t i = 0; i < 4; ++i) ComboBox_AddString(background, BackgroundLabel(Background(i)));
    ComboBox_SetCurSel(background, int(s.background));
    SetCheck(page, IDC_CONFIRM_DELETE, s.confirmDelete);
    SetDlgItemTextW(page, IDC_EDITOR, g.editor.c_str());
}

void UiCollect(HWND page)
{
    Settings& s = g.now;
    g.rbutton = Checked(page, IDC_RBUTTON_MENU) ? L"Menu" : L"ROI";
    const int wheel = ComboBox_GetCurSel(GetDlgItem(page, IDC_WHEEL));
    if (wheel >= 0 && wheel < int(std::size(kWheelSteps))) s.wheelStep = kWheelSteps[wheel];  // else the file's own factor stays
    s.rememberPosition = Checked(page, IDC_REMEMBER_POS);
    s.resizeOnNext = Checked(page, IDC_RESIZE_ON_NEXT);
    s.toolBar = Checked(page, IDC_TOOL_BAR);
    s.pointTags = Checked(page, IDC_POINT_TAGS);
    s.statusPanel = Checked(page, IDC_STATUS_PANEL);
    s.info = Checked(page, IDC_INFO_PANEL);
    s.grid = Checked(page, IDC_GRID);
    s.values = Checked(page, IDC_VALUES);
    s.debugInfo = Checked(page, IDC_DEBUG_INFO);
    s.filter = ZoomFilter(std::max(0, ComboBox_GetCurSel(GetDlgItem(page, IDC_FILTER))));
    s.background = Background(std::max(0, ComboBox_GetCurSel(GetDlgItem(page, IDC_BACKGROUND))));
    s.confirmDelete = Checked(page, IDC_CONFIRM_DELETE);
    g.editor = Text(page, IDC_EDITOR);
}

// ------------------------------------------------------------------------------------------------ Image
void ImageInit(HWND page)
{
    const Settings& s = g.now;
    SetCheck(page, IDC_COLOR_MANAGEMENT, s.colorManagement);
    SetDlgItemTextW(page, IDC_DISPLAY_PROFILE, g.profile.c_str());
    SetCheck(page, IDC_RAW_DEVELOP, s.rawDevelop);
    SetCheck(page, IDC_CAMERA_COLOR, s.cameraColor);
    SetCheck(page, IDC_LENS, s.lensCorrection);
    SetSpin(page, IDC_QUALITY_SPIN, 1, 100, int(s.saveQuality));
    SetCheck(page, IDC_SAVE_XMP, s.saveAsXmp);
    const HWND levels = GetDlgItem(page, IDC_AUTO_LEVELS);  // as View > Auto levels
    ComboBox_AddString(levels, L"Auto stretch (default)");
    ComboBox_AddString(levels, L"Min .. max");
    ComboBox_SetCurSel(levels, s.autoStretch ? 0 : 1);
}

void ImageCollect(HWND page)
{
    Settings& s = g.now;
    s.colorManagement = Checked(page, IDC_COLOR_MANAGEMENT);
    g.profile = Text(page, IDC_DISPLAY_PROFILE);
    s.rawDevelop = Checked(page, IDC_RAW_DEVELOP);
    s.cameraColor = Checked(page, IDC_CAMERA_COLOR);
    s.lensCorrection = Checked(page, IDC_LENS);
    s.saveQuality = uint32_t(SpinValue(page, IDC_QUALITY_SPIN));
    s.saveAsXmp = Checked(page, IDC_SAVE_XMP);
    s.autoStretch = ComboBox_GetCurSel(GetDlgItem(page, IDC_AUTO_LEVELS)) != 1;
}

// ------------------------------------------------------------------------------------------------ Keys
int RowOf(HWND list, int item)
{
    LVFINDINFOW f{};
    f.flags = LVFI_PARAM;
    f.lParam = item;
    return int(SendMessageW(list, LVM_FINDITEMW, WPARAM(-1), LPARAM(&f)));
}

void UpdateRow(HWND list, int item)
{
    const int row = RowOf(list, item);
    if (row < 0) return;
    std::wstring keys = ShownText(g.keys[size_t(item)].now);
    ListView_SetItemText(list, row, 1, keys.data());
}

// The list: the items whose name, menu or keys have every word of the Find box, under their menu.
void FillList(HWND page)
{
    const HWND list = GetDlgItem(page, IDC_LIST);
    std::wstring find = Text(page, IDC_FIND);
    for (wchar_t& c : find) c = wchar_t(towlower(c));
    std::vector<std::wstring> words;
    for (size_t at = 0; at < find.size();) {
        const size_t sp = std::min(find.find(L' ', at), find.size());
        if (sp > at) words.push_back(find.substr(at, sp - at));
        at = sp + 1;
    }
    g.filling = true;
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(list);
    ListView_RemoveAllGroups(list);
    std::vector<std::wstring> groups;
    int row = 0, selRow = -1;
    for (size_t i = 0; i < g.keys.size(); ++i) {
        const KeyItem& k = g.keys[i];
        std::wstring hay = SectionTitle(k.section) + L" " + k.name + L" " + ShownText(k.now) + L" " + IniText(k.now);
        for (wchar_t& c : hay) c = wchar_t(towlower(c));
        bool match = true;
        for (const std::wstring& w : words) match = match && hay.find(w) != std::wstring::npos;
        if (!match) continue;
        auto group = std::find(groups.begin(), groups.end(), k.section);
        if (group == groups.end()) {
            std::wstring header = SectionTitle(k.section);
            LVGROUP gr{sizeof(gr)};
            gr.mask = LVGF_HEADER | LVGF_GROUPID;
            gr.pszHeader = header.data();
            gr.iGroupId = int(groups.size());
            ListView_InsertGroup(list, -1, &gr);
            groups.push_back(k.section);
            group = groups.end() - 1;
        }
        std::wstring name = k.name, keys = ShownText(k.now), defaults = ShownText(ParseKeys(k.defaults));
        LVITEMW it{};
        it.mask = LVIF_TEXT | LVIF_PARAM | LVIF_GROUPID;
        it.iItem = row;
        it.pszText = name.data();
        it.lParam = LPARAM(i);
        it.iGroupId = int(group - groups.begin());
        const int at = int(SendMessageW(list, LVM_INSERTITEMW, 0, LPARAM(&it)));
        ListView_SetItemText(list, at, 1, keys.data());
        ListView_SetItemText(list, at, 2, defaults.data());
        if (int(i) == g.sel) selRow = at;
        ++row;
    }
    if (selRow >= 0) {
        ListView_SetItemState(list, selRow, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(list, selRow, FALSE);
    }
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, TRUE);
    g.filling = false;
}

// What the selected item's keys do: one given to an item above it (in the same keymap) is that one's.
std::wstring ClashNote(int item)
{
    const KeyItem& k = g.keys[size_t(item)];
    std::wstring note;
    for (const Chord& c : k.now)
        for (size_t j = 0; j < g.keys.size(); ++j) {
            const KeyItem& o = g.keys[j];
            if (int(j) == item || !SameScope(k, o) || std::find(o.now.begin(), o.now.end(), c) == o.now.end()) continue;
            note += Keymap::ChordText(c.first, c.second) + (int(j) < item ? L" goes to " : L" is also on ") + ItemTitle(o) +
                    (int(j) < item ? L" (above), not here. " : L", which leaves it to this one. ");
        }
    return note;
}

void ShowItem(HWND page, const std::wstring& note = {})
{
    const bool on = g.sel >= 0;
    SetDlgItemTextW(page, IDC_ACTION, on ? ItemTitle(g.keys[size_t(g.sel)]).c_str() : L"Pick an item in the list.");
    const HWND chords = GetDlgItem(page, IDC_CHORDS);
    ListBox_ResetContent(chords);
    if (on)
        for (const Chord& c : g.keys[size_t(g.sel)].now) ListBox_AddString(chords, Keymap::ChordText(c.first, c.second).c_str());
    for (int id : {IDC_CHORDS, IDC_CAPTURE, IDC_CLEAR, IDC_DEFAULT}) EnableWindow(GetDlgItem(page, id), on);
    EnableWindow(GetDlgItem(page, IDC_REMOVE), on && ListBox_GetCount(chords) > 0);
    std::wstring text = note;
    if (on) text += ClashNote(g.sel);
    if (!g.keysError.empty()) text = g.keysError;
    SetDlgItemTextW(page, IDC_KEY_NOTE, text.c_str());
}

// The item's keys are now `chords`: a key another item of the same keymap had is taken from it (said in the note).
void SetChords(HWND page, std::vector<Chord> chords)
{
    if (g.sel < 0) return;
    KeyItem& k = g.keys[size_t(g.sel)];
    const HWND list = GetDlgItem(page, IDC_LIST);
    std::wstring note;
    for (const Chord& c : chords) {
        if (std::find(k.now.begin(), k.now.end(), c) != k.now.end()) continue;  // had it: nothing taken
        for (size_t j = 0; j < g.keys.size(); ++j) {
            KeyItem& o = g.keys[j];
            const auto at = std::find(o.now.begin(), o.now.end(), c);
            if (int(j) == g.sel || !SameScope(k, o) || at == o.now.end()) continue;
            o.now.erase(at);
            UpdateRow(list, int(j));
            note += Keymap::ChordText(c.first, c.second) + L" taken from " + ItemTitle(o) + L". ";
        }
    }
    k.now = std::move(chords);
    UpdateRow(list, g.sel);
    ShowItem(page, note);
    Changed(page);
}

void AddChord(HWND page, uint32_t vk, unsigned mods)
{
    if (g.sel < 0) return;
    if (Keymap::ChordIni(vk, mods).empty()) {
        ShowItem(page, L"Deneb has no name for that key: it cannot be given. ");
        return;
    }
    std::vector<Chord> chords = g.keys[size_t(g.sel)].now;
    if (std::find(chords.begin(), chords.end(), Chord{vk, mods}) != chords.end()) {
        ShowItem(page, Keymap::ChordText(vk, mods) + L" is this item's already. ");
        return;
    }
    chords.push_back({vk, mods});
    SetChords(page, std::move(chords));
}

void KeysInit(HWND page)
{
    const HWND list = GetDlgItem(page, IDC_LIST);
    ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    SendMessageW(list, LVM_ENABLEGROUPVIEW, TRUE, 0);
    RECT r;
    GetClientRect(list, &r);
    const int w = r.right - r.left - GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(list));
    const struct { const wchar_t* title; int part; } cols[] = {{L"Action", 46}, {L"Keys", 30}, {L"Default", 24}};
    for (int i = 0; i < 3; ++i) {
        LVCOLUMNW c{};
        c.mask = LVCF_TEXT | LVCF_WIDTH;
        c.pszText = const_cast<wchar_t*>(cols[i].title);
        c.cx = w * cols[i].part / 100;
        ListView_InsertColumn(list, i, &c);
    }
    g.capture = GetDlgItem(page, IDC_CAPTURE);
    ImmAssociateContext(g.capture, nullptr);  // keys, not a Korean or Japanese input method's letters
    FillList(page);
    ShowItem(page);
}

// ------------------------------------------------------------------------------------------------ the capture box
// Takes every key (Tab, Enter, Esc, Alt+... too: the program's message loop sends them here while it has the focus)
// and the wheel, and tells its page the key pressed with Ctrl / Shift / Alt.
LRESULT CALLBACK CaptureProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    auto mods = [] {
        return unsigned((GetKeyState(VK_CONTROL) < 0 ? Keymap::Ctrl : 0) | (GetKeyState(VK_SHIFT) < 0 ? Keymap::Shift : 0) |
                        (GetKeyState(VK_MENU) < 0 ? Keymap::Alt : 0));
    };
    switch (msg) {
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS | DLGC_WANTCHARS | DLGC_WANTARROWS | DLGC_WANTTAB;
    case WM_LBUTTONDOWN:
        SetFocus(h);
        return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE:
        InvalidateRect(h, nullptr, TRUE);
        return 0;
    case WM_SETFONT:
        SetWindowLongPtrW(h, GWLP_USERDATA, LONG_PTR(wp));
        if (lp) InvalidateRect(h, nullptr, TRUE);
        return 0;
    case WM_GETFONT:
        return LRESULT(GetWindowLongPtrW(h, GWLP_USERDATA));
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        const UINT vk = UINT(wp);
        if (vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN || vk == VK_PROCESSKEY ||
            (lp & (1 << 30)))  // a modifier alone, or the key repeating
            return 0;
        SendMessageW(GetParent(h), WM_APP_CHORD, vk, mods());
        return 0;
    }
    case WM_KEYUP:
    case WM_SYSKEYUP:
    case WM_CHAR:
    case WM_SYSCHAR:
    case WM_DEADCHAR:
    case WM_SYSDEADCHAR:
        return 0;  // no beep, no menu (F10, Alt)
    case WM_MOUSEWHEEL: {
        if (WindowFromPoint(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}) != h) break;  // turned elsewhere
        const unsigned m = ((GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) ? Keymap::Ctrl : 0) | ((GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) ? Keymap::Shift : 0) |
                           (GetKeyState(VK_MENU) < 0 ? Keymap::Alt : 0);
        SendMessageW(GetParent(h), WM_APP_CHORD, GET_WHEEL_DELTA_WPARAM(wp) > 0 ? Keymap::WheelUp : Keymap::WheelDown, m);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        const HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        const bool focus = GetFocus() == h, enabled = IsWindowEnabled(h);
        FillRect(dc, &r, GetSysColorBrush(enabled ? COLOR_WINDOW : COLOR_BTNFACE));
        const HGDIOBJ old = SelectObject(dc, HGDIOBJ(GetWindowLongPtrW(h, GWLP_USERDATA)));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(focus ? COLOR_WINDOWTEXT : COLOR_GRAYTEXT));
        const wchar_t* text = !enabled ? L"" : focus ? L"Press the key (or turn the wheel)" : L"Click here, then press a key";
        DrawTextW(dc, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (focus) {
            InflateRect(&r, -2, -2);
            DrawFocusRect(dc, &r);
        }
        SelectObject(dc, old);
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ------------------------------------------------------------------------------------------------ the pages
using InitFn = void (*)(HWND);
using CollectFn = void (*)(HWND);
struct PageFns { InitFn init; CollectFn collect; };

INT_PTR PageCommon(HWND page, UINT msg, WPARAM wp, LPARAM lp, const PageFns& fns)
{
    switch (msg) {
    case WM_INITDIALOG:
        g.filling = true;
        fns.init(page);
        ShowFiles(page);
        g.filling = false;
        return TRUE;
    case WM_NOTIFY: {
        const NMHDR* n = reinterpret_cast<const NMHDR*>(lp);
        if (n->code == PSN_APPLY) {
            if (fns.collect) fns.collect(page);
            SaveModel();
            SetWindowLongPtrW(page, DWLP_MSGRESULT, PSNRET_NOERROR);
            return TRUE;
        }
        if (n->code == UDN_DELTAPOS) Changed(page);
        break;
    }
    case WM_COMMAND: {
        const int code = HIWORD(wp);
        if (code == BN_CLICKED || code == EN_CHANGE || code == CBN_SELCHANGE) Changed(page);
        break;
    }
    }
    return FALSE;
}

INT_PTR CALLBACK PerformanceProc(HWND page, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_COMMAND && (HIWORD(wp) == BN_CLICKED || HIWORD(wp) == EN_CHANGE) && !g.filling) {
        PerformanceShowEnabled(page);
        PerformanceNote(page);
    }
    return PageCommon(page, msg, wp, lp, {PerformanceInit, PerformanceCollect});
}

INT_PTR CALLBACK UiProc(HWND page, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_COMMAND && LOWORD(wp) == IDC_EDITOR_BROWSE && HIWORD(wp) == BN_CLICKED) {
        const std::wstring exe = Browse(page, Text(page, IDC_EDITOR), true);
        if (!exe.empty()) SetDlgItemTextW(page, IDC_EDITOR, exe.c_str());
        return TRUE;
    }
    return PageCommon(page, msg, wp, lp, {UiInit, UiCollect});
}

INT_PTR CALLBACK ImageProc(HWND page, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_COMMAND && LOWORD(wp) == IDC_DISPLAY_PROFILE_BROWSE && HIWORD(wp) == BN_CLICKED) {
        const std::wstring icc = Browse(page, Text(page, IDC_DISPLAY_PROFILE), false);
        if (!icc.empty()) SetDlgItemTextW(page, IDC_DISPLAY_PROFILE, icc.c_str());
        return TRUE;
    }
    return PageCommon(page, msg, wp, lp, {ImageInit, ImageCollect});
}

INT_PTR CALLBACK KeysProc(HWND page, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_APP_CHORD:
        AddChord(page, uint32_t(wp), unsigned(lp));
        return TRUE;
    case WM_NOTIFY: {
        const NMHDR* n = reinterpret_cast<const NMHDR*>(lp);
        if (n->idFrom == IDC_LIST && n->code == LVN_ITEMCHANGED && !g.filling) {
            const NMLISTVIEW* v = reinterpret_cast<const NMLISTVIEW*>(lp);
            if ((v->uChanged & LVIF_STATE) && (v->uNewState & LVIS_SELECTED) && !(v->uOldState & LVIS_SELECTED)) {
                LVITEMW it{};
                it.mask = LVIF_PARAM;
                it.iItem = v->iItem;
                ListView_GetItem(n->hwndFrom, &it);
                g.sel = int(it.lParam);
                ShowItem(page);
            }
            return TRUE;
        }
        if (n->code == PSN_APPLY) {
            SaveModel();
            SetWindowLongPtrW(page, DWLP_MSGRESULT, PSNRET_NOERROR);
            return TRUE;
        }
        break;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_FIND:
            if (HIWORD(wp) == EN_CHANGE && !g.filling) FillList(page);
            return TRUE;
        case IDC_CHORDS:
            if (HIWORD(wp) == LBN_SELCHANGE) EnableWindow(GetDlgItem(page, IDC_REMOVE), ListBox_GetCurSel(GetDlgItem(page, IDC_CHORDS)) >= 0);
            return TRUE;
        case IDC_REMOVE:
            if (g.sel >= 0) {
                std::vector<Chord> chords = g.keys[size_t(g.sel)].now;
                const int at = ListBox_GetCurSel(GetDlgItem(page, IDC_CHORDS));
                const size_t i = at >= 0 ? size_t(at) : chords.size() - 1;  // none picked: the last one
                if (i < chords.size()) chords.erase(chords.begin() + ptrdiff_t(i));
                SetChords(page, std::move(chords));
            }
            return TRUE;
        case IDC_CLEAR:
            SetChords(page, {});
            return TRUE;
        case IDC_DEFAULT:
            if (g.sel >= 0) SetChords(page, ParseKeys(g.keys[size_t(g.sel)].defaults));
            return TRUE;
        case IDC_ALL_DEFAULT:
            for (KeyItem& k : g.keys) k.now = ParseKeys(k.defaults);
            FillList(page);
            ShowItem(page, L"Every item has its default keys again (written with OK or Apply). ");
            Changed(page);
            return TRUE;
        }
        break;
    case WM_INITDIALOG:
        g.filling = true;
        KeysInit(page);
        ShowFiles(page);
        g.filling = false;
        return TRUE;
    }
    return FALSE;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_UPDOWN_CLASS | ICC_TAB_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = CaptureProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
    wc.lpszClassName = kCaptureClass;
    RegisterClassExW(&wc);

    LoadModel();

    const DLGPROC procs[] = {PerformanceProc, UiProc, ImageProc, KeysProc};
    PROPSHEETPAGEW pages[4] = {};
    for (int i = 0; i < 4; ++i) {
        pages[i].dwSize = sizeof(pages[i]);
        pages[i].hInstance = inst;
        pages[i].pszTemplate = MAKEINTRESOURCEW(IDD_PERFORMANCE + i);
        pages[i].pfnDlgProc = procs[i];
    }
    int start = 0;
    for (int i = 1; i < __argc; ++i)
        if (!_wcsicmp(__wargv[i], L"--keys")) start = 3;
    PROPSHEETHEADERW h{sizeof(h)};
    h.dwFlags = PSH_PROPSHEETPAGE | PSH_MODELESS | PSH_USEICONID | PSH_NOCONTEXTHELP;
    h.hInstance = inst;
    h.pszIcon = MAKEINTRESOURCEW(1);
    h.pszCaption = L"Deneb settings";
    h.nPages = 4;
    h.nStartPage = UINT(start);
    h.ppsp = pages;
    const HWND sheet = reinterpret_cast<HWND>(PropertySheetW(&h));
    if (!sheet) return 1;
    // Modeless, so that the capture box has the keys the sheet would take for itself (Ctrl+Tab, Ctrl+PageDown switch
    // pages; Enter, Esc close it), and the wheel turned over it (over the list, the wheel scrolls the list).
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        const bool key = msg.message >= WM_KEYFIRST && msg.message <= WM_KEYLAST;
        const bool wheel = msg.message == WM_MOUSEWHEEL &&
                           WindowFromPoint(POINT{GET_X_LPARAM(msg.lParam), GET_Y_LPARAM(msg.lParam)}) == g.capture;
        if (g.capture && GetFocus() == g.capture && (key || wheel)) {
            msg.hwnd = g.capture;
            DispatchMessageW(&msg);
        } else if (!PropSheet_IsDialogMessage(sheet, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!PropSheet_GetCurrentPageHwnd(sheet)) {  // OK or Cancel (or the X)
            DestroyWindow(sheet);
            break;
        }
    }
    return 0;
}
