#include "settings.h"

#include "util.h"

#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <iterator>

namespace deneb {

namespace {
const wchar_t* const kSection = L"View";
const wchar_t* const kFilterNames[] = {L"nearest", L"linear", L"catmull-rom", L"mitchell", L"lanczos", L"bicubic"};
static_assert(std::size(kFilterNames) == kZoomFilterCount);
const wchar_t* const kZoomInNames[] = {L"values", L"grid", L"nearest", L"linear", L"smooth", L"upscaled"};  // ZoomIn
static_assert(std::size(kZoomInNames) == kZoomInCount);
const wchar_t* const kUpscaleNames[] = {L"off", L"manual", L"auto"};  // UpscaleMode
const wchar_t* const kUpscaleModelNames[kUpscaleModels] = {L"fast", L"detailed"};  // UpscaleModel
const wchar_t* const kBackgroundNames[] = {L"dark", L"black", L"gray", L"white"};
const wchar_t* const kFitNames[] = {L"crop", L"stretch", L"inside"};  // ResizeFit
const wchar_t* const kEnlargeNames[] = {L"filter", L"fast", L"detailed"};  // EnlargeWith
const wchar_t* const kSortNames[] = {L"name", L"date", L"size"};       // browseSort
const wchar_t* const kEdgeNames[] = {L"left", L"right", L"top", L"bottom"};  // Edge
const wchar_t* const kStatusStyleNames[] = {L"bar", L"island"};  // StatusStyle
const wchar_t* const kAdjustStyleNames[] = {L"pads", L"classic"};  // AdjustStyle
const wchar_t* const kToolBarNames[] = {L"off", L"on", L"pointer"};  // ToolBarMode
const wchar_t* const kCornerNames[] = {L"top-left", L"top-right", L"bottom-left", L"bottom-right"};  // Corner
const wchar_t* const kNextFrameNames[] = {L"left", L"right", L"above", L"below"};  // continuous-next, as Edge has them
const wchar_t* const kGamutNames[] = {L"clip", L"fit"};  // out-of-gamut
const wchar_t* const kKeys[] = {L"filter", L"zoom-in", L"smooth-filter", L"upscale", L"upscale-key", L"upscale-auto", L"info", L"status-panel", L"status-style", L"pointer-value", L"background", L"wheel-zoom", L"gpu-decode", L"igpu", L"raw-develop",
                                L"camera-color", L"confirm-delete", L"tool-bar", L"adjust-style", L"tool-bar-edge", L"file-slider", L"frame-slider", L"thumbnail-spacing", L"slider-hover", L"info-hover", L"point-tags", L"auto-stretch", L"fits-auto-color", L"save-quality", L"save-at-once", L"save-as-xmp", L"vram-budget",
                                L"max-threads", L"debug_info", L"color-management", L"display-colors", L"display-profile", L"out-of-gamut", L"remember-position", L"window-position",
                                L"window-size", L"window-last-size", L"title-bar", L"fit-upscale", L"navigator", L"navigator-corner", L"continuous-frames", L"continuous-next",
                                L"resize-window-on-next", L"open-full-screen", L"loop-folder", L"ram-budget", L"gpu-busy", L"lens-correction", L"browse-sort",
                                L"levels-auto-clip", L"levels-hint", L"histogram-range",
                                L"3d-mouse", L"3d-mouse-pan-x", L"3d-mouse-pan-y", L"3d-mouse-zoom", L"3d-mouse-handle-x",
                                L"3d-mouse-handle-y", L"3d-mouse-hue", L"3d-mouse-saturation", L"3d-mouse-browse",
                                L"3d-mouse-frames", L"3d-mouse-colormap", L"3d-mouse-speed", L"3d-mouse-dead-zone",
                                L"joystick", L"joystick-pan-x", L"joystick-pan-y", L"joystick-zoom", L"joystick-handle-x",
                                L"joystick-handle-y", L"joystick-hue", L"joystick-saturation", L"joystick-browse",
                                L"joystick-frames", L"joystick-colormap", L"joystick-speed", L"joystick-dead-zone"};
const wchar_t* const kInputNames[] = {L"3d-mouse", L"joystick"};  // InputKind
const wchar_t* const kInputFields[] = {L"pan-x", L"pan-y", L"zoom", L"handle-x", L"handle-y", L"hue", L"saturation", L"browse",
                                       L"frames", L"colormap", L"speed", L"dead-zone"};  // InputAction, then the speed and the dead zone
static_assert(std::size(kInputFields) == kActCount + 2, "an action's key in Deneb.ini for each InputAction");
const wchar_t* const kAxisIni[] = {L"none", L"x", L"y", L"z", L"rx", L"ry", L"rz", L"slider", L"dial", L"wheel"};  // InputAxis

// Resolved once. %APPDATA% comes from the environment, not SHGetKnownFolderPath: shell32 is delay-loaded and stays
// off the start-up path. Every value is ASCII, so the file stays a plain .ini (no UTF-16 BOM needed).
const std::wstring& Path()
{
    static const std::wstring path = [] {
        wchar_t buf[MAX_PATH * 4];
        const DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
        const std::wstring portable = DirectoryOf(std::wstring(buf, n)) + L"\\Deneb.ini";
        if (GetFileAttributesW(portable.c_str()) != INVALID_FILE_ATTRIBUTES) return portable;
        const DWORD m = GetEnvironmentVariableW(L"APPDATA", buf, DWORD(std::size(buf)));
        if (m == 0 || m >= std::size(buf)) return portable;
        return std::wstring(buf, m) + L"\\Deneb\\Deneb.ini";
    }();
    return path;
}

std::wstring Trim(const std::wstring& s)
{
    const size_t a = s.find_first_not_of(L" \t"), b = s.find_last_not_of(L" \t");
    return a == std::wstring::npos ? std::wstring() : s.substr(a, b - a + 1);
}

bool Is(const std::wstring& s, const wchar_t* name) { return _wcsicmp(s.c_str(), name) == 0; }

template <size_t N>
bool Lookup(const wchar_t* const (&names)[N], const std::wstring& v, uint32_t& out)
{
    for (size_t i = 0; i < N; ++i)
        if (Is(v, names[i])) { out = uint32_t(i); return true; }
    return false;
}

// key is one of the game controllers' (InputKey): which device, which field (-1: on / off).
bool InputField(const std::wstring& key, uint32_t& kind, int& field)
{
    for (uint32_t k = 0; k < kInputKinds; ++k)
        for (int f = -1; f < int(std::size(kInputFields)); ++f)
            if (Is(key, InputKey(InputKind(k), f).c_str())) {
                kind = k;
                field = f;
                return true;
            }
    return false;
}

void ParsePercent(const std::wstring& v, uint32_t lo, uint32_t hi, uint32_t& out)
{
    std::wstring t = v;
    while (!t.empty() && (t.back() == L'%' || t.back() == L' ')) t.pop_back();
    wchar_t* end = nullptr;
    const unsigned long n = wcstoul(t.c_str(), &end, 10);
    if (end != t.c_str() && *end == 0 && n >= lo && n <= hi) out = uint32_t(n);
}

// "levels" (the zoom ladder) or a factor per notch, 1.01..4 ("1.25", "x1.25"); anything else keeps the old value.
void ParseWheelStep(const std::wstring& v, double& out)
{
    if (Is(v, L"levels")) { out = 0; return; }
    const wchar_t* s = v.c_str() + (!v.empty() && (v[0] == L'x' || v[0] == L'X') ? 1 : 0);
    wchar_t* end = nullptr;
    const double f = wcstod(s, &end);
    if (end != s && *end == 0 && f >= 1.01 && f <= 4) out = f;
}

// The levels' Auto clip, a percent 0.01..5 ("0.1", "0.1%"); anything else keeps the old value.
void ParseClip(const std::wstring& v, double& out)
{
    std::wstring t = v;
    while (!t.empty() && (t.back() == L'%' || t.back() == L' ')) t.pop_back();
    wchar_t* end = nullptr;
    const double p = wcstod(t.c_str(), &end);
    if (end != t.c_str() && *end == 0 && p >= 0.01 && p <= 5) out = p;
}

// Megabytes of video memory one image may keep, 16..65536 ("128", "128 MB"); anything else keeps the old value.
void ParseMegabytes(const std::wstring& v, uint32_t& out)
{
    wchar_t* end = nullptr;
    const unsigned long n = wcstoul(v.c_str(), &end, 10);
    if (end == v.c_str()) return;
    while (*end == L' ') ++end;
    if ((*end == 0 || !_wcsicmp(end, L"mb")) && n >= 16 && n <= 65536) out = uint32_t(n);
}

// The memory budget: "auto" (0), or a size in MB ("6000", "6000 MB") or GB ("16 GB", "1.5GB"), at least 512 MB; anything
// else keeps the old value. (The top is the computer's memory, applied where it is used: RamBudgetBytes.)
void ParseRamBudget(const std::wstring& v, uint32_t& out)
{
    if (!_wcsicmp(v.c_str(), L"auto")) {
        out = 0;
        return;
    }
    wchar_t* end = nullptr;
    const double n = wcstod(v.c_str(), &end);
    if (end == v.c_str() || !(n > 0)) return;
    while (*end == L' ') ++end;
    double mb = n;
    if (!_wcsicmp(end, L"gb")) mb = n * 1024;
    else if (*end && _wcsicmp(end, L"mb")) return;
    if (mb >= 512 && mb <= 64.0 * 1024 * 1024) out = uint32_t(mb + 0.5);
}

// CPU threads: "max" every hardware thread, "max-N" all but N (1..1023), "N" that many (1..1024); anything else keeps
// the old value. "auto" and "0", what earlier versions wrote, are max-1: true when the value was one of them.
bool ParseThreads(const std::wstring& value, int32_t& out)
{
    std::wstring v;
    for (const wchar_t c : value)
        if (c != L' ' && c != L'\t') v += c;  // "max - 1" too
    if (Is(v, L"auto") || v == L"0") {
        out = -1;
        return true;
    }
    const bool fromMax = v.size() >= 3 && !_wcsnicmp(v.c_str(), L"max", 3);
    if (fromMax && v.size() == 3) {
        out = 0;
        return false;
    }
    const wchar_t* s = v.c_str() + (fromMax ? 4 : 0);
    if (fromMax && v[3] != L'-') return false;
    wchar_t* end = nullptr;
    const unsigned long n = wcstoul(s, &end, 10);
    if (end != s && *end == 0 && n >= 1 && n <= (fromMax ? 1023ul : 1024ul)) out = fromMax ? -int32_t(n) : int32_t(n);
    return false;
}

// The GPU's busy mark, 10..100 ("70", "70%"), or "off" (0: never busy); anything else keeps the old value.
void ParseBusy(const std::wstring& v, uint32_t& out)
{
    if (Is(v, L"off") || Is(v, L"never")) { out = 0; return; }
    wchar_t* end = nullptr;
    const unsigned long n = wcstoul(v.c_str(), &end, 10);
    if (end == v.c_str()) return;
    while (*end == L' ') ++end;
    if ((*end == 0 || (end[0] == L'%' && end[1] == 0)) && n >= 10 && n <= 100) out = uint32_t(n);
}

// JPEG / WebP quality, 1..100; anything else keeps the old value.
void ParseQuality(const std::wstring& v, uint32_t& out)
{
    wchar_t* end = nullptr;
    const unsigned long n = wcstoul(v.c_str(), &end, 10);
    if (end != v.c_str() && *end == 0 && n >= 1 && n <= 100) out = uint32_t(n);
}

// The thumbnails' spacing, percent, 60..200 (a % after it or not); anything else keeps the old value.
void ParseSpacing(const std::wstring& v, uint32_t& out)
{
    wchar_t* end = nullptr;
    const unsigned long n = wcstoul(v.c_str(), &end, 10);
    const std::wstring rest = Trim(end);
    if (end != v.c_str() && (rest.empty() || rest == L"%") && n >= 60 && n <= 200) out = uint32_t(n);
}

void ParseBool(const std::wstring& v, bool& out)
{
    if (v == L"1" || Is(v, L"on") || Is(v, L"true") || Is(v, L"yes")) out = true;
    else if (v == L"0" || Is(v, L"off") || Is(v, L"false") || Is(v, L"no")) out = false;
}

// A point "x,y" in screen pixels (either may be negative: a monitor left of or above the main one); empty or anything
// else: none.
void ParsePoint(const std::wstring& v, bool& set, int& x, int& y)
{
    int a = 0, b = 0;
    wchar_t rest = 0;
    set = swscanf_s(v.c_str(), L"%d , %d %c", &a, &b, &rest, 1) == 2;
    if (set) { x = a; y = b; }
}

// A window's size "1280x800" (or "1280,800"), each side 100..32767; anything else keeps the old value. True: it was one.
bool ParseSize(const std::wstring& v, int& w, int& h)
{
    int a = 0, b = 0;
    wchar_t by = 0;
    if (swscanf_s(v.c_str(), L"%d %c %d", &a, &by, 1, &b) != 3 || !wcschr(L"xX*,\u00D7", by)) return false;
    if (a < 100 || b < 100 || a > 32767 || b > 32767) return false;
    w = a;
    h = b;
    return true;
}

// The last window's size: "1280x800", with ",maximized" after it when it was; empty or anything else: none.
void ParseLastSize(const std::wstring& v, int& w, int& h, bool& maximized)
{
    const size_t at = v.rfind(L',');
    maximized = at != std::wstring::npos && Is(Trim(v.substr(at + 1)), L"maximized");
    if (!ParseSize(maximized ? Trim(v.substr(0, at)) : v, w, h)) w = h = 0, maximized = false;
}
}

namespace {

// The whole of Deneb.ini as text: UTF-16 (with its byte-order mark, as Windows writes a "Unicode" .ini), else UTF-8
// when it is valid UTF-8 (Notepad's default), else the ANSI code page. utf16: which it was.
std::wstring ReadIniText(const std::wstring& path, bool* utf16 = nullptr)
{
    if (utf16) *utf16 = false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    std::string bytes;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 20)) {
        bytes.resize(size_t(size.QuadPart));
        DWORD got = 0;
        if (!ReadFile(f, bytes.data(), DWORD(bytes.size()), &got, nullptr)) got = 0;
        bytes.resize(got);
    }
    CloseHandle(f);
    std::wstring text;
    if (bytes.size() >= 2 && uint8_t(bytes[0]) == 0xFF && uint8_t(bytes[1]) == 0xFE) {
        text.assign(reinterpret_cast<const wchar_t*>(bytes.data() + 2), (bytes.size() - 2) / 2);
        if (utf16) *utf16 = true;
    } else {
        const size_t skip = bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
        const char* s = bytes.data() + skip;
        const int n = int(bytes.size() - skip);
        UINT cp = CP_UTF8;
        int w = n ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, n, nullptr, 0) : 0;
        if (n && w == 0) {
            cp = CP_ACP;
            w = MultiByteToWideChar(CP_ACP, 0, s, n, nullptr, 0);
        }
        text.resize(size_t(w));
        if (w) MultiByteToWideChar(cp, 0, s, n, text.data(), w);
    }
    return text;
}

// The keys and values of one [section] of that text, in the file's order (comments and blank lines left out).
std::vector<std::pair<std::wstring, std::wstring>> IniSection(const std::wstring& text, const wchar_t* section)
{
    std::vector<std::pair<std::wstring, std::wstring>> out;
    bool inSection = false;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find(L'\n', at);
        if (end == std::wstring::npos) end = text.size();
        std::wstring line = Trim(text.substr(at, end - at));
        at = end + 1;
        if (!line.empty() && line.back() == L'\r') line = Trim(line.substr(0, line.size() - 1));
        if (line.empty() || line[0] == L';') continue;
        if (line[0] == L'[') {
            const size_t close = line.find(L']');
            inSection = close != std::wstring::npos && Is(Trim(line.substr(1, close - 1)), section);
            continue;
        }
        const size_t eq = line.find(L'=');
        if (inSection && eq != std::wstring::npos) out.emplace_back(Trim(line.substr(0, eq)), Trim(line.substr(eq + 1)));
    }
    return out;
}

// A value may have letters the ANSI code page does not (and the file may be UTF-8, which Windows would write ANSI
// into): before one is written, the file becomes UTF-16, which Windows reads and writes as it is.
void UnicodeFor(const std::wstring& value)
{
    bool ascii = true;
    for (wchar_t c : value) ascii = ascii && c < 0x80;
    if (ascii) return;
    const std::wstring& path = Path();
    bool utf16 = false;
    const std::wstring text = ReadIniText(path, &utf16);
    if (utf16) return;
    CreateDirectoryW(DirectoryOf(path).c_str(), nullptr);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        std::wstring body = L"\xFEFF" + text;
        DWORD wrote = 0;
        WriteFile(f, body.data(), DWORD(body.size() * sizeof(wchar_t)), &wrote, nullptr);
        CloseHandle(f);
    }
}

const wchar_t* const kRecentSection = L"Recent folders";
const wchar_t* const kSlotSection = L"Folder slots";
const wchar_t* const kSizeSection = L"Resize";
const wchar_t* const kSaveAsSection = L"Save as";
constexpr uint32_t kDefaultHistory = 10, kMaxHistory = 100;
// The sizes Save as offers before any has been used: common screens, then scales, so the list shows that a
// size may be a percentage too.
const wchar_t* const kFormulaSection = L"Band maths";
const wchar_t* const kPresetFormulas[] = {L"(b4-b1)/(b4+b1)", L"b1/b2", L"10*log10(b1)", L"sqrt(b1^2+b2^2)", L"b1*3.28084"};
const wchar_t* const kPresetSizes[] = {L"800,600", L"1024,768", L"1280,720", L"1920,1080", L"3840,2160", L"75%", L"50%", L"25%"};

// A list kept as numbered keys of a section (1=..., 2=...), in their order, without repeats (case ignored), at
// most `history` (the section's history key, 1..100; else the default) long. Other keys go to `other`.
std::vector<std::wstring> NumberedList(const wchar_t* section, uint32_t& history,
                                       std::vector<std::pair<std::wstring, std::wstring>>* other = nullptr)
{
    history = kDefaultHistory;
    std::vector<std::pair<uint32_t, std::wstring>> numbered;
    for (const auto& [key, value] : IniSection(ReadIniText(Path()), section)) {
        wchar_t* end = nullptr;
        const unsigned long n = wcstoul(key.c_str(), &end, 10);
        if (Is(key, L"history")) {
            const unsigned long h = wcstoul(value.c_str(), &end, 10);
            if (end != value.c_str() && *end == 0 && h >= 1 && h <= kMaxHistory) history = uint32_t(h);
        } else if (!key.empty() && end != key.c_str() && *end == 0 && !value.empty()) {
            numbered.emplace_back(uint32_t(n), value);
        } else if (other) {
            other->emplace_back(key, value);
        }
    }
    std::stable_sort(numbered.begin(), numbered.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<std::wstring> list;
    for (auto& [n, item] : numbered) {
        bool seen = false;
        for (const std::wstring& f : list) seen = seen || _wcsicmp(f.c_str(), item.c_str()) == 0;
        if (!seen && list.size() < history) list.push_back(std::move(item));
    }
    return list;
}

// item to the front of list (where it was before goes), cut to history.
void ToFront(std::vector<std::wstring>& list, const std::wstring& item, uint32_t history)
{
    for (auto it = list.begin(); it != list.end();)
        it = _wcsicmp(it->c_str(), item.c_str()) == 0 ? list.erase(it) : std::next(it);
    list.insert(list.begin(), item);
    if (list.size() > history) list.resize(history);
}

}  // namespace

const std::wstring& SettingsPath() { return Path(); }

std::wstring IniValue(const wchar_t* section, const wchar_t* key)
{
    for (const auto& [k, value] : IniSection(ReadIniText(Path()), section))
        if (Is(k, key)) return value;
    return {};
}

void SetIniValue(const wchar_t* section, const wchar_t* key, const std::wstring& value)
{
    UnicodeFor(value);
    CreateDirectoryW(DirectoryOf(Path()).c_str(), nullptr);
    WritePrivateProfileStringW(section, key, value.c_str(), Path().c_str());
}

// ASCII, so read as the [View] keys are: GetPrivateProfileString takes any of the file's encodings.
std::string LoadJpegStripTuning()
{
    wchar_t buf[512];
    const DWORD n = GetPrivateProfileStringW(L"Tuning", L"jpeg-strips", L"", buf, DWORD(std::size(buf)), Path().c_str());
    return WideToUtf8(std::wstring_view(buf, n));
}

void SaveJpegStripTuning(const std::string& text) { SetIniValue(L"Tuning", L"jpeg-strips", Utf8ToWide(text)); }

bool UpscalerInstalled()
{
    static const bool there = [] {
        wchar_t buf[MAX_PATH * 4];
        const DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
        return GetFileAttributesW((DirectoryOf(std::wstring(buf, n)) + L"\\" + kUpscaleDll).c_str()) != INVALID_FILE_ATTRIBUTES;
    }();
    return there;
}

double LoadUpscaleSpeed(const std::string& gpu)
{
    wchar_t buf[256];
    const DWORD n = GetPrivateProfileStringW(L"Tuning", L"upscale-speed", L"", buf, DWORD(std::size(buf)), Path().c_str());
    const std::wstring text(buf, n);
    const size_t at = text.find(L' ');
    if (at == std::wstring::npos || text.substr(at + 1) != Utf8ToWide(gpu)) return 0;
    const double speed = _wtof(text.c_str());
    return speed > 0 && speed < 1e15 ? speed : 0;
}

void SaveUpscaleSpeed(const std::string& gpu, double speed)
{
    wchar_t buf[256];
    swprintf(buf, std::size(buf), L"%.3g %ls", speed, Utf8ToWide(gpu).c_str());
    SetIniValue(L"Tuning", L"upscale-speed", buf);
}

std::wstring ExternalEditor()
{
    const std::wstring& path = Path();
    for (const auto& [key, value] : IniSection(ReadIniText(path), L"External"))
        if (Is(key, L"editor")) return value;
    WritePrivateProfileStringW(L"External", L"editor", L"", path.c_str());
    return {};
}

void SetExternalEditor(const std::wstring& exe)
{
    UnicodeFor(exe);
    WritePrivateProfileStringW(L"External", L"editor", (L"\"" + exe + L"\"").c_str(), Path().c_str());
}

std::wstring DisplayProfileOverride()
{
    for (const auto& [key, value] : IniSection(ReadIniText(Path()), kSection))
        if (Is(key, L"display-profile")) {
            std::wstring v = value;
            if (v.size() >= 2 && v.front() == L'"' && v.back() == L'"') v = v.substr(1, v.size() - 2);
            wchar_t expanded[MAX_PATH * 4];
            const DWORD n = ExpandEnvironmentStringsW(v.c_str(), expanded, DWORD(std::size(expanded)));
            return n > 0 && n <= std::size(expanded) ? std::wstring(expanded) : v;
        }
    return {};
}

RecentFolders LoadRecentFolders()
{
    RecentFolders r;
    std::vector<std::pair<std::wstring, std::wstring>> other;
    r.folders = NumberedList(kRecentSection, r.history, &other);
    for (const auto& [key, value] : other) {
        if (Is(key, L"last-move")) r.move = value;
        else if (Is(key, L"last-copy")) r.copy = value;
        else if (Is(key, L"last-save")) r.save = value;
    }
    return r;
}

// stored: the section is in the file (else the slots are the recent folders).
static FolderSlots ReadFolderSlots(bool& stored)
{
    FolderSlots s;
    bool found = false;
    for (const auto& [key, value] : IniSection(ReadIniText(Path()), kSlotSection)) {
        found = true;
        if (Is(key, L"pinned")) {
            for (wchar_t c : value)
                if (c >= L'1' && c < L'1' + kSlotCount) s.pinned[c - L'1'] = true;
            continue;
        }
        wchar_t* end = nullptr;
        const unsigned long n = wcstoul(key.c_str(), &end, 10);
        if (end != key.c_str() && *end == 0 && n >= 1 && n <= static_cast<unsigned long>(kSlotCount)) s.folder[n - 1] = value;
    }
    if (!found) {  // none yet: the recent folders, newest first
        uint32_t history = 0;
        const std::vector<std::wstring> recent = NumberedList(kRecentSection, history);
        for (size_t i = 0; i < recent.size() && i < size_t(kSlotCount); ++i) s.folder[i] = recent[i];
    }
    // A folder in two slots (the file edited by hand) stays in the first.
    for (int i = 0; i < kSlotCount; ++i)
        for (int j = 0; j < i && !s.folder[i].empty(); ++j)
            if (_wcsicmp(s.folder[i].c_str(), s.folder[j].c_str()) == 0) s.folder[i].clear();
    for (int i = 0; i < kSlotCount; ++i) s.pinned[i] = s.pinned[i] && !s.folder[i].empty();
    stored = found;
    return s;
}

FolderSlots LoadFolderSlots()
{
    bool stored = false;
    return ReadFolderSlots(stored);
}

void SaveFolderSlots(const FolderSlots& s)
{
    std::wstring pinned;
    for (int i = 0; i < kSlotCount; ++i)
        if (s.pinned[i] && !s.folder[i].empty()) pinned += (pinned.empty() ? L"" : L",") + std::to_wstring(i + 1);
    // The section as a whole (pinned= even when none is, so the section is there and the recent folders do not fill
    // it again).
    std::wstring section = L"pinned=" + pinned + L'\0';
    for (int i = 0; i < kSlotCount; ++i)
        if (!s.folder[i].empty()) section += std::to_wstring(i + 1) + L'=' + s.folder[i] + L'\0';
    section += L'\0';
    UnicodeFor(section);
    WritePrivateProfileSectionW(kSlotSection, section.c_str(), Path().c_str());
}

void PutInSlot(FolderSlots& s, int i, const std::wstring& folder, bool pinned)
{
    if (i < 0 || i >= kSlotCount) return;
    for (int j = 0; j < kSlotCount; ++j)
        if (j != i && !folder.empty() && _wcsicmp(s.folder[j].c_str(), folder.c_str()) == 0) {
            s.folder[j].clear();
            s.pinned[j] = false;
        }
    s.folder[i] = folder;
    s.pinned[i] = pinned && !folder.empty();
}

void RememberFolder(const std::wstring& folder, FolderUse use)
{
    const std::wstring& path = Path();
    // The slots as they were shown (read before the recent folders change: with no section yet they come from those,
    // and are written as they are now, so the numbers stay when the recent folders change order).
    bool stored = false;
    FolderSlots slots = ReadFolderSlots(stored);
    RecentFolders r = LoadRecentFolders();
    ToFront(r.folders, folder, r.history);
    bool slotted = false;
    for (int i = 0; i < kSlotCount; ++i) slotted = slotted || _wcsicmp(slots.folder[i].c_str(), folder.c_str()) == 0;
    if (slotted && !stored) SaveFolderSlots(slots);
    if (!slotted) {
        // The first empty slot, else the one not pinned whose folder is furthest down the recent list (not in it at
        // all: older still; of two such, the higher number).
        int at = -1;
        for (int i = 0; i < kSlotCount && at < 0; ++i)
            if (slots.folder[i].empty()) at = i;
        if (at < 0)
            for (int i = 0, oldest = -1; i < kSlotCount; ++i) {
                if (slots.pinned[i]) continue;
                int rank = int(r.folders.size());
                for (size_t k = 0; k < r.folders.size(); ++k)
                    if (_wcsicmp(r.folders[k].c_str(), slots.folder[i].c_str()) == 0) {
                        rank = int(k);
                        break;
                    }
                if (rank >= oldest) {
                    oldest = rank;
                    at = i;
                }
            }
        if (at >= 0) {  // (all nine pinned: none)
            PutInSlot(slots, at, folder, false);
            SaveFolderSlots(slots);
        }
    }
    (use == FolderUse::Move ? r.move : use == FolderUse::Save ? r.save : r.copy) = folder;
    // The section as a whole, so a folder that fell off the end goes from the file too.
    std::wstring section = L"history=" + std::to_wstring(r.history) + L'\0' + L"last-move=" + r.move + L'\0' + L"last-copy=" + r.copy +
                           L'\0' + L"last-save=" + r.save + L'\0';
    for (size_t i = 0; i < r.folders.size(); ++i) section += std::to_wstring(i + 1) + L'=' + r.folders[i] + L'\0';
    section += L'\0';
    UnicodeFor(section);  // a folder name may have letters the ANSI code page does not
    WritePrivateProfileSectionW(kRecentSection, section.c_str(), path.c_str());
}

RecentSizes LoadRecentSizes()
{
    RecentSizes r;
    std::vector<std::pair<std::wstring, std::wstring>> other;
    r.sizes = NumberedList(kSizeSection, r.history, &other);
    if (r.sizes.empty())
        for (const wchar_t* s : kPresetSizes)
            if (r.sizes.size() < r.history) r.sizes.push_back(s);
    for (const auto& [key, value] : other) {
        uint32_t i;
        if (Is(key, L"fit") && Lookup(kFitNames, value, i)) r.fit = ResizeFit(i);
        if (Is(key, L"enlarge") && UpscalerInstalled() && Lookup(kEnlargeNames, value, i)) r.enlarge = EnlargeWith(i);
    }
    return r;
}

void RememberSize(const std::wstring& size, ResizeFit fit, EnlargeWith enlarge)
{
    RecentSizes r = LoadRecentSizes();
    if (!size.empty()) ToFront(r.sizes, size, r.history);
    // The section as a whole (the presets too, once one size has been used), so a size that fell off the end goes
    // from the file. Sizes are ASCII (digits, ',', '%'), as the rest of the file can be.
    std::wstring section = L"history=" + std::to_wstring(r.history) + L'\0' + L"fit=" + kFitNames[uint32_t(fit)] + L'\0';
    if (UpscalerInstalled()) section += std::wstring(L"enlarge=") + kEnlargeNames[uint32_t(enlarge)] + L'\0';
    for (size_t i = 0; i < r.sizes.size(); ++i) section += std::to_wstring(i + 1) + L'=' + r.sizes[i] + L'\0';
    section += L'\0';
    CreateDirectoryW(DirectoryOf(Path()).c_str(), nullptr);
    WritePrivateProfileSectionW(kSizeSection, section.c_str(), Path().c_str());
}

LastSaveType LoadSaveType()
{
    LastSaveType t;
    wchar_t buf[32];
    if (GetPrivateProfileStringW(kSaveAsSection, L"type", L"", buf, DWORD(std::size(buf)), Path().c_str())) t.ext = Trim(buf);
    if (GetPrivateProfileStringW(kSaveAsSection, L"lossless", L"", buf, DWORD(std::size(buf)), Path().c_str())) ParseBool(Trim(buf), t.lossless);
    return t;
}

void RememberSaveType(const LastSaveType& type)
{
    const LastSaveType was = LoadSaveType();
    if (Is(was.ext, type.ext.c_str()) && was.lossless == type.lossless) return;
    std::wstring section = L"type=" + type.ext + L'\0' + L"lossless=" + (type.lossless ? L"on" : L"off") + L'\0';
    section += L'\0';
    CreateDirectoryW(DirectoryOf(Path()).c_str(), nullptr);
    WritePrivateProfileSectionW(kSaveAsSection, section.c_str(), Path().c_str());
}

std::vector<std::wstring> LoadFormulas()
{
    uint32_t history = 0;
    std::vector<std::wstring> list = NumberedList(kFormulaSection, history);
    if (list.empty()) list.assign(std::begin(kPresetFormulas), std::end(kPresetFormulas));
    return list;
}

void RememberFormula(const std::wstring& formula)
{
    uint32_t history = 0;
    std::vector<std::wstring> list = NumberedList(kFormulaSection, history);
    if (list.empty()) list.assign(std::begin(kPresetFormulas), std::end(kPresetFormulas));
    ToFront(list, formula, history);
    std::wstring section = L"history=" + std::to_wstring(history) + L'\0';  // (ASCII: the parser takes nothing else)
    for (size_t i = 0; i < list.size(); ++i) section += std::to_wstring(i + 1) + L'=' + list[i] + L'\0';
    section += L'\0';
    CreateDirectoryW(DirectoryOf(Path()).c_str(), nullptr);
    WritePrivateProfileSectionW(kFormulaSection, section.c_str(), Path().c_str());
}

namespace {
const wchar_t* const kQuickSection = L"Quick colour";
const wchar_t* const kQuickCurveKeys[] = {L"curve", L"curve-r", L"curve-g", L"curve-b", L"curve-k"};
static_assert(std::size(kQuickCurveKeys) == sizeof(QuickColorText::curves) / sizeof(QuickColorText::curves[0]));
}

QuickColorText LoadQuickColor()
{
    QuickColorText q;
    wchar_t buf[2048];
    if (GetPrivateProfileStringW(kQuickSection, L"adjust", L"", buf, DWORD(std::size(buf)), Path().c_str())) q.adjust = Trim(buf);
    for (size_t i = 0; i < std::size(q.curves); ++i)
        if (GetPrivateProfileStringW(kQuickSection, kQuickCurveKeys[i], L"", buf, DWORD(std::size(buf)), Path().c_str())) q.curves[i] = Trim(buf);
    return q;
}

void SaveQuickColor(const QuickColorText& q)
{
    // The section as a whole: a curve the new one has not goes from the file. ASCII only, as the rest of the file.
    std::wstring section = L"adjust=" + q.adjust + L'\0';
    for (size_t i = 0; i < std::size(q.curves); ++i)
        if (!q.curves[i].empty()) section += std::wstring(kQuickCurveKeys[i]) + L'=' + q.curves[i] + L'\0';
    section += L'\0';
    CreateDirectoryW(DirectoryOf(Path()).c_str(), nullptr);
    WritePrivateProfileSectionW(kQuickSection, section.c_str(), Path().c_str());
}

std::wstring ColorPresetFolder() { return DirectoryOf(Path()) + L"\\Colour presets"; }
std::wstring ColorPresetPath(const std::wstring& name) { return ColorPresetFolder() + L"\\" + name + L".ini"; }

std::vector<std::wstring> ColorPresetNames()
{
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW fd{};
    const HANDLE h = FindFirstFileW((ColorPresetFolder() + L"\\*.ini").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return names;
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN)) continue;
        const std::wstring file = fd.cFileName;
        // (the pattern takes a longer extension that starts with it too, by the file's short name)
        if (file.size() > 4 && Is(file.substr(file.size() - 4), L".ini")) names.push_back(file.substr(0, file.size() - 4));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) {
        return CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, a.c_str(), int(a.size()), b.c_str(),
                               int(b.size()), nullptr, nullptr, 0) == CSTR_LESS_THAN;
    });
    return names;
}

std::wstring ColorPresetName(const std::wstring& typed) { return Trim(typed); }

std::wstring ColorPresetNameWrong(const std::wstring& typed)
{
    const std::wstring name = Trim(typed);
    if (name.empty()) return L"It needs a name:";
    if (name.size() > 100) return L"A shorter name, please (100 letters at most):";
    for (const wchar_t c : name)
        if (c < 0x20 || wcschr(L"\\/:*?\"<>|", c)) return L"A name without \\ / : * ? \" < > | (it is a file's):";
    if (name.back() == L'.') return L"A name that does not end in a full stop (it is a file's):";
    // The devices' names, which are no file's whatever comes after a dot.
    const std::wstring stem = Trim(name.substr(0, name.find(L'.')));
    bool device = Is(stem, L"CON") || Is(stem, L"PRN") || Is(stem, L"AUX") || Is(stem, L"NUL");
    if (stem.size() == 4 && stem[3] >= L'1' && stem[3] <= L'9') device |= Is(stem.substr(0, 3), L"COM") || Is(stem.substr(0, 3), L"LPT");
    return device ? L"Another name, please (Windows keeps that one for itself):" : std::wstring();
}

bool LoadColorPreset(const std::wstring& path, ColorPresetText& p)
{
    p = ColorPresetText{};
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    const std::wstring text = ReadIniText(path);
    bool any = false;
    for (const wchar_t* section : {L"Colour", L"Stretch", L"Colour map"})  // (a preset without a colour edit has [Colour] all the same)
        for (const auto& [key, value] : IniSection(text, section)) {
            any = true;
            std::wstring* to = nullptr;
            if (Is(section, L"Colour")) {
                if (Is(key, L"adjust")) to = &p.colour.adjust;
                for (size_t i = 0; i < std::size(kQuickCurveKeys); ++i)
                    if (Is(key, kQuickCurveKeys[i])) to = &p.colour.curves[i];
            } else if (Is(section, L"Stretch")) {
                to = Is(key, L"stretch") ? &p.stretch : Is(key, L"window") ? &p.window : Is(key, L"midtones") ? &p.midtones
                     : Is(key, L"of") ? &p.of : Is(key, L"transform") ? &p.transform : nullptr;
            } else {
                to = Is(key, L"map") ? &p.map : Is(key, L"shape") ? &p.shape : Is(key, L"relief") ? &p.relief : nullptr;
            }
            if (to) *to = value;
        }
    return any;
}

bool SaveColorPreset(const std::wstring& path, const ColorPresetText& p, std::string& err)
{
    std::wstring text = L"; A colour preset of Deneb (Adjust > Colour presets). Its name is this file's.\r\n[Colour]\r\n";
    const auto line = [&](const wchar_t* key, const std::wstring& value) {
        if (!value.empty()) text += std::wstring(key) + L'=' + value + L"\r\n";
    };
    text += L"adjust=" + p.colour.adjust + L"\r\n";
    for (size_t i = 0; i < std::size(p.colour.curves); ++i) line(kQuickCurveKeys[i], p.colour.curves[i]);
    if (!p.stretch.empty()) {
        text += L"\r\n; of a gray image, or one channel: full, min-max, stf, or window (each channel's low,high)\r\n[Stretch]\r\n";
        line(L"stretch", p.stretch);
        line(L"window", p.window);
        line(L"midtones", p.midtones);
        line(L"of", p.of);
        line(L"transform", p.transform);
    }
    if (!p.map.empty()) {
        text += L"\r\n[Colour map]\r\n";
        line(L"map", p.map);
        line(L"shape", p.shape);
        line(L"relief", p.relief);
    }
    CreateDirectoryW(DirectoryOf(DirectoryOf(path)).c_str(), nullptr);
    CreateDirectoryW(DirectoryOf(path).c_str(), nullptr);
    const std::string bytes = WideToUtf8(text);
    return WriteFileSafely(path, err, [&](const std::wstring& tmp) { return WriteWholeFile(tmp, bytes.data(), bytes.size(), err); });
}

uint64_t PhysicalMemoryBytes()
{
    MEMORYSTATUSEX ms{sizeof(ms)};
    return GlobalMemoryStatusEx(&ms) ? ms.ullTotalPhys : 0;
}

uint64_t RamBudgetBytes(uint32_t ramBudgetMB, uint64_t physical)
{
    constexpr uint64_t GB = uint64_t(1) << 30;
    if (!ramBudgetMB) return physical ? std::clamp<uint64_t>(physical * 2 / 5, GB, 12 * GB) : 3 * GB;
    const uint64_t set = uint64_t(ramBudgetMB) << 20;
    return physical ? std::min(set, physical / 5 * 4) : set;
}

std::wstring MemorySizeText(uint64_t bytes)
{
    wchar_t buf[32];
    if (bytes < (uint64_t(1) << 30)) swprintf(buf, 32, L"%u MB", unsigned(bytes >> 20));
    else if (bytes % (uint64_t(1) << 30) == 0) swprintf(buf, 32, L"%u GB", unsigned(bytes >> 30));
    else swprintf(buf, 32, L"%.1f GB", double(bytes) / double(uint64_t(1) << 30));
    return buf;
}

bool ParseFilter(const std::wstring& name, ZoomFilter& out)
{
    uint32_t i;
    if (!Lookup(kFilterNames, Trim(name), i)) return false;
    out = ZoomFilter(i);
    return true;
}

bool ParseZoomIn(const std::wstring& name, ZoomIn& out)
{
    uint32_t i;
    if (!Lookup(kZoomInNames, Trim(name), i)) return false;
    out = ZoomIn(i);
    return true;
}

bool SmoothFilter(ZoomFilter f)
{
    return std::find(std::begin(kSmoothFilters), std::end(kSmoothFilters), f) != std::end(kSmoothFilters);
}

const wchar_t* ZoomInLabel(ZoomIn z)
{
    static const wchar_t* const labels[kZoomInCount] = {L"Grid and values", L"Grid", L"Nearest neighbour", L"Linear", L"Smooth", L"Upscaled"};
    return labels[uint32_t(z) < kZoomInCount ? uint32_t(z) : 0];
}

bool ParseBackground(const std::wstring& name, Background& out)
{
    uint32_t i;
    if (!Lookup(kBackgroundNames, Trim(name), i)) return false;
    out = Background(i);
    return true;
}

const wchar_t* FilterLabel(ZoomFilter f)
{
    static const wchar_t* const labels[] = {L"Nearest neighbour", L"Linear", L"Catmull-Rom (sharp)", L"Mitchell-Netravali (soft)", L"Lanczos (sharpest)", L"Bicubic (crisp)"};
    return labels[uint32_t(f) < std::size(labels) ? uint32_t(f) : 0];
}

const wchar_t* BackgroundLabel(Background b)
{
    static const wchar_t* const labels[] = {L"Dark", L"Black", L"Gray", L"White"};
    return labels[uint32_t(b) < std::size(labels) ? uint32_t(b) : 0];
}

uint32_t BackgroundColor(Background b)
{
    switch (b) {
    case Background::Black: return 0xFF000000u;
    case Background::Gray: return 0xFF808080u;
    case Background::White: return 0xFFFFFFFFu;
    default: return 0xFF1B1C1Eu;
    }
}

const wchar_t* EdgeName(Edge e) { return kEdgeNames[std::min(uint32_t(e), 3u)]; }

int Settings::PutEdge(int part, Edge e)
{
    if (part < 0 || part > 2) return -1;
    const Edge was = PartEdge(part);
    if (was == e) return -1;
    int other = -1;
    for (int p = 0; p < 3; ++p)
        if (p != part && PartEdge(p) == e) other = p;
    PartEdge(part) = e;
    if (other >= 0) PartEdge(other) = was;
    return other;
}

unsigned Settings::SpreadEdges()
{
    static const Edge kDefault[3] = {Edge::Right, Edge::Left, Edge::Bottom};  // as the members start
    unsigned moved = 0;
    for (int p = 1; p < 3; ++p) {
        const auto taken = [&](Edge e) {
            for (int q = 0; q < p; ++q)
                if (PartEdge(q) == e) return true;
            return false;
        };
        if (!taken(PartEdge(p))) continue;
        Edge e = kDefault[p];
        for (uint32_t i = 0; taken(e) && i < 4; ++i) e = Edge(i);  // at most two taken: one of the four is free
        PartEdge(p) = e;
        moved |= 1u << p;
    }
    return moved;
}

std::wstring AxisBindIni(const AxisBind& b)
{
    if (b.axis == InputAxis::None) return L"none";
    return (b.invert ? L"-" : L"") + std::wstring(kAxisIni[std::min(uint32_t(b.axis), kInputAxes)]);
}

bool ParseAxisBind(const std::wstring& text, AxisBind& out)
{
    std::wstring t = Trim(text);
    const bool invert = !t.empty() && t[0] == L'-';
    if (invert) t = Trim(t.substr(1));
    uint32_t i;
    if (!Lookup(kAxisIni, t, i)) return false;
    out = {InputAxis(i), i != 0 && invert};
    return true;
}

const wchar_t* InputAxisName(InputAxis a)
{
    static const wchar_t* const names[] = {L"None", L"X", L"Y", L"Z", L"Rx", L"Ry", L"Rz", L"Slider", L"Dial", L"Wheel"};
    return names[std::min(uint32_t(a), kInputAxes)];
}

std::wstring InputKey(InputKind k, int field)
{
    std::wstring key = kInputNames[k < kInputKinds ? k : 0];
    if (field >= 0 && field < int(std::size(kInputFields))) key += L"-" + std::wstring(kInputFields[field]);
    return key;
}

void Settings::Load()
{
    wchar_t buf[8192];
    const DWORD n = GetPrivateProfileSectionW(kSection, buf, DWORD(std::size(buf)), Path().c_str());
    bool seen[std::size(kKeys)] = {};
    bool threadsUpgrade = false;
    std::wstring oldAutoLevels;
    bool oldDominant = false, oldGrid = zoomIn <= ZoomIn::Grid, oldValues = true;
    for (const wchar_t* p = buf; p < buf + n && *p; p += wcslen(p) + 1) {
        const wchar_t* eq = wcschr(p, L'=');
        if (!eq) continue;
        const std::wstring key = Trim(std::wstring(p, eq)), value = Trim(std::wstring(eq + 1));
        for (size_t k = 0; k < std::size(kKeys); ++k)
            if (Is(key, kKeys[k])) seen[k] = true;
        uint32_t i;
        if (Is(key, L"filter")) { if (Lookup(kFilterNames, value, i)) filter = ZoomFilter(i); }
        else if (Is(key, L"zoom-in")) ParseZoomIn(value, zoomIn);
        else if (Is(key, L"smooth-filter")) { if (Lookup(kFilterNames, value, i) && SmoothFilter(ZoomFilter(i))) smoothFilter = ZoomFilter(i); }
        else if (Is(key, L"upscale")) { if (Lookup(kUpscaleNames, value, i)) upscale = UpscaleMode(i); }
        else if (Is(key, L"upscale-key")) { if (Lookup(kUpscaleModelNames, value, i)) upscaleKey = UpscaleModel(i); }
        else if (Is(key, L"upscale-auto")) { if (Lookup(kUpscaleModelNames, value, i)) upscaleAuto = UpscaleModel(i); }
        else if (Is(key, L"grid")) ParseBool(value, oldGrid);
        else if (Is(key, L"values")) ParseBool(value, oldValues);
        else if (Is(key, L"info")) ParseBool(value, info);
        else if (Is(key, L"status-panel")) ParseBool(value, statusPanel);
        else if (Is(key, L"status-style")) { if (Lookup(kStatusStyleNames, value, i)) statusStyle = StatusStyle(i); }
        else if (Is(key, L"pointer-value")) ParseBool(value, pointerValue);
        else if (Is(key, L"background")) { if (Lookup(kBackgroundNames, value, i)) background = Background(i); }
        else if (Is(key, L"wheel-zoom")) ParseWheelStep(value, wheelStep);
        else if (Is(key, L"gpu-decode")) ParseBool(value, gpuDecode);
        else if (Is(key, L"igpu")) ParseBool(value, igpu);
        else if (Is(key, L"raw-develop")) ParseBool(value, rawDevelop);
        else if (Is(key, L"camera-color")) ParseBool(value, cameraColor);
        else if (Is(key, L"confirm-delete")) ParseBool(value, confirmDelete);
        else if (Is(key, L"color-management")) ParseBool(value, colorManagement);
        else if (Is(key, L"display-colors")) { if (Lookup(kMonitorColorNames, value, i)) monitorColors = MonitorColors(i); }
        else if (Is(key, L"out-of-gamut")) { if (Lookup(kGamutNames, value, i)) fitGamut = i != 0; }
        else if (Is(key, L"lens-correction")) ParseBool(value, lensCorrection);
        else if (Is(key, L"tool-bar")) { if (Lookup(kToolBarNames, value, i)) toolBar = ToolBarMode(i); }
        else if (Is(key, L"adjust-style")) { if (Lookup(kAdjustStyleNames, value, i)) adjustStyle = AdjustStyle(i); }
        else if (Is(key, L"tool-bar-edge")) { if (Lookup(kEdgeNames, value, i)) toolBarEdge = Edge(i); }
        else if (Is(key, L"file-slider")) { if (Lookup(kEdgeNames, value, i)) fileSlider = Edge(i); }
        else if (Is(key, L"frame-slider")) { if (Lookup(kEdgeNames, value, i)) frameSlider = Edge(i); }
        else if (Is(key, L"thumbnail-spacing")) ParseSpacing(value, thumbSpacing);
        else if (Is(key, L"slider-hover")) ParseBool(value, sliderHover);
        else if (Is(key, L"info-hover")) ParseBool(value, infoHover);
        else if (Is(key, L"point-tags")) ParseBool(value, pointTags);
        else if (Is(key, L"auto-stretch")) { if (Is(value, L"stf")) stretchStf = true; else if (Is(value, L"min-max")) stretchStf = false; }
        else if (Is(key, L"fits-auto-color")) ParseBool(value, fitsAutoColor);
        else if (Is(key, L"auto-levels")) oldAutoLevels = value;  // auto-stretch until 1.7.2: stretch | min-max
        else if (Is(key, L"save-quality")) ParseQuality(value, saveQuality);
        else if (Is(key, L"save-at-once")) { if (value.size() == 1 && value[0] >= L'1' && value[0] <= L'4') saveAtOnce = uint32_t(value[0] - L'0'); }
        else if (Is(key, L"save-as-xmp")) ParseBool(value, saveAsXmp);
        else if (Is(key, L"remember-position")) ParseBool(value, rememberPosition);
        else if (Is(key, L"window-position")) ParsePoint(value, windowPosSet, windowX, windowY);
        else if (Is(key, L"window-size")) {
            if (Is(value, L"image")) windowSize = WindowSize::Image;
            else if (Is(value, L"last")) windowSize = WindowSize::Last;
            else if (ParseSize(value, windowW, windowH)) windowSize = WindowSize::Fixed;
        }
        else if (Is(key, L"window-last-size")) ParseLastSize(value, lastW, lastH, lastMaximized);
        else if (Is(key, L"title-bar")) ParseBool(value, titleBar);
        else if (Is(key, L"fit-upscale")) ParseBool(value, fitUpscale);
        else if (Is(key, L"navigator")) ParseBool(value, navigator);
        else if (Is(key, L"navigator-corner")) { if (Lookup(kCornerNames, value, i)) navigatorCorner = Corner(i); }
        else if (Is(key, L"continuous-frames")) ParseBool(value, continuous);
        else if (Is(key, L"continuous-next")) { if (Lookup(kNextFrameNames, value, i)) nextFrame = Edge(i); }
        else if (Is(key, L"resize-window-on-next")) ParseBool(value, resizeOnNext);
        else if (Is(key, L"open-full-screen")) ParseBool(value, openFullScreen);
        else if (Is(key, L"loop-folder")) ParseBool(value, loopFolder);
        else if (Is(key, L"vram-budget")) ParseMegabytes(value, vramBudgetMB);
        else if (Is(key, L"ram-budget")) ParseRamBudget(value, ramBudgetMB);
        else if (Is(key, L"max-threads")) threadsUpgrade = ParseThreads(value, maxThreads);
        else if (Is(key, L"gpu-busy")) ParseBusy(value, gpuBusyPercent);
        else if (Is(key, L"browse-sort")) { if (Lookup(kSortNames, value, i)) browseSort = i; }
        else if (Is(key, L"debug_info")) ParseBool(value, debugInfo);
        else if (Is(key, L"levels-auto-clip")) ParseClip(value, levelsAutoClip);
        else if (Is(key, L"levels-hint")) ParseBool(value, levelsHint);
        else if (Is(key, L"histogram-range")) { if (Is(value, L"full")) histogramFull = true; else if (Is(value, L"data")) histogramFull = false; }
        else if (Is(key, L"3d-mouse-dominant")) oldDominant = true;  // "Strongest axes only" until 1.7.6: gone
        else if (int f; InputField(key, i, f)) {
            InputDevice& d = input[i];
            if (f < 0) ParseBool(value, d.on);
            else if (f < int(kActCount)) ParseAxisBind(value, d.act[f]);
            else if (f == int(kActCount)) ParsePercent(value, 10, 400, d.speed);
            else ParsePercent(value, 0, 50, d.deadZone);
        }
    }
    if (threadsUpgrade) Save(L"max-threads");  // once: "auto" as max-1, so the file shows the form to edit
    // The 3D mouse's "Strongest axes only" (every axis acts at once now): its line goes.
    if (oldDominant) WritePrivateProfileStringW(kSection, L"3d-mouse-dominant", nullptr, Path().c_str());
    // A's auto stretch was its auto levels until 1.7.2 (auto-levels=stretch | min-max): the line becomes auto-stretch.
    if (!oldAutoLevels.empty()) {
        for (size_t k = 0; k < std::size(kKeys); ++k)
            if (Is(kKeys[k], L"auto-stretch") && !seen[k]) {
                if (Is(oldAutoLevels, L"stretch")) stretchStf = true;
                else if (Is(oldAutoLevels, L"min-max")) stretchStf = false;
            }
        WritePrivateProfileStringW(kSection, L"auto-levels", nullptr, Path().c_str());
    }
    // A file from before the handle axes (when hue and saturation had a panel of their own, U) has the 3D mouse's
    // saturation on its tilt forward, which now pans: one that still holds that first default takes today's (the push
    // down) once.
    const auto seenKey = [&](const wchar_t* name) {
        for (size_t k = 0; k < std::size(kKeys); ++k)
            if (Is(name, kKeys[k])) return seen[k];
        return false;
    };
    if (!seenKey(L"3d-mouse-handle-x") && input[kInput3dMouse].act[kActSaturation] == AxisBind{InputAxis::Rx, false}) {
        input[kInput3dMouse].act[kActSaturation] = DefaultInput(kInput3dMouse).act[kActSaturation];
        Save(L"3d-mouse-saturation");
    }
    // A file from before the colour map's axis has the 3D mouse's frames on its twist: one that still holds that first
    // default takes today's (none) once.
    if (!seenKey(L"3d-mouse-colormap") && input[kInput3dMouse].act[kActFrames] == AxisBind{InputAxis::Rz, true}) {
        input[kInput3dMouse].act[kActFrames] = DefaultInput(kInput3dMouse).act[kActFrames];
        Save(L"3d-mouse-frames");
    }
    // The pixel grid and the pixel values were on or off each, and the filter smoothed zooming in with the grid off, until
    // zoom-in had them all: what they made of it. Their lines stay, for an earlier Deneb.
    if (!seenKey(L"zoom-in"))
        zoomIn = oldGrid ? (oldValues ? ZoomIn::Values : ZoomIn::Grid)
                         : filter == ZoomFilter::Nearest ? ZoomIn::Nearest : filter == ZoomFilter::Linear ? ZoomIn::Linear : ZoomIn::Smooth;
    if (!seenKey(L"smooth-filter") && SmoothFilter(filter)) smoothFilter = filter;
    // Upscaling left out in the setup, or taken away since: the file's lines stay as they are, for when it is there again.
    if (!UpscalerInstalled()) {
        upscale = UpscaleMode::Off;
        if (zoomIn == ZoomIn::Upscaled) zoomIn = ZoomIn::Smooth;
    }
    // The icon bar and the sliders an edge each: a file edited by hand may give two of them one edge.
    if (const unsigned moved = SpreadEdges())
        for (int p = 0; p < 3; ++p)
            if (moved & (1u << p)) Save(p == 0 ? L"tool-bar-edge" : p == 1 ? L"file-slider" : L"frame-slider");
    // A setting missing from the file (no file yet, or one written by an older version) is added with its default,
    // so every option can be found and edited there.
    for (size_t k = 0; k < std::size(kKeys); ++k)
        if (!seen[k]) Save(kKeys[k]);
    wchar_t history[16];
    for (const wchar_t* section : {kRecentSection, kSizeSection})
        if (!GetPrivateProfileStringW(section, L"history", L"", history, DWORD(std::size(history)), Path().c_str()))
            WritePrivateProfileStringW(section, L"history", std::to_wstring(kDefaultHistory).c_str(), Path().c_str());
}

bool Settings::Take(const Settings& from, const wchar_t* key)
{
    uint32_t k = 0;
    int f = 0;
    if (Is(key, L"filter")) filter = from.filter;
    else if (Is(key, L"zoom-in")) zoomIn = from.zoomIn;
    else if (Is(key, L"smooth-filter")) smoothFilter = from.smoothFilter;
    else if (Is(key, L"upscale")) upscale = from.upscale;
    else if (Is(key, L"upscale-key")) upscaleKey = from.upscaleKey;
    else if (Is(key, L"upscale-auto")) upscaleAuto = from.upscaleAuto;
    else if (Is(key, L"info")) info = from.info;
    else if (Is(key, L"status-panel")) statusPanel = from.statusPanel;
    else if (Is(key, L"status-style")) statusStyle = from.statusStyle;
    else if (Is(key, L"pointer-value")) pointerValue = from.pointerValue;
    else if (Is(key, L"background")) background = from.background;
    else if (Is(key, L"wheel-zoom")) wheelStep = from.wheelStep;
    else if (Is(key, L"gpu-decode")) gpuDecode = from.gpuDecode;
    else if (Is(key, L"igpu")) igpu = from.igpu;
    else if (Is(key, L"raw-develop")) rawDevelop = from.rawDevelop;
    else if (Is(key, L"camera-color")) cameraColor = from.cameraColor;
    else if (Is(key, L"confirm-delete")) confirmDelete = from.confirmDelete;
    else if (Is(key, L"color-management")) colorManagement = from.colorManagement;
    else if (Is(key, L"display-colors")) monitorColors = from.monitorColors;
    else if (Is(key, L"out-of-gamut")) fitGamut = from.fitGamut;
    else if (Is(key, L"lens-correction")) lensCorrection = from.lensCorrection;
    else if (Is(key, L"tool-bar")) toolBar = from.toolBar;
    else if (Is(key, L"adjust-style")) adjustStyle = from.adjustStyle;
    else if (Is(key, L"tool-bar-edge")) toolBarEdge = from.toolBarEdge;
    else if (Is(key, L"file-slider")) fileSlider = from.fileSlider;
    else if (Is(key, L"frame-slider")) frameSlider = from.frameSlider;
    else if (Is(key, L"thumbnail-spacing")) thumbSpacing = from.thumbSpacing;
    else if (Is(key, L"slider-hover")) sliderHover = from.sliderHover;
    else if (Is(key, L"info-hover")) infoHover = from.infoHover;
    else if (Is(key, L"point-tags")) pointTags = from.pointTags;
    else if (Is(key, L"auto-stretch")) stretchStf = from.stretchStf;
    else if (Is(key, L"fits-auto-color")) fitsAutoColor = from.fitsAutoColor;
    else if (Is(key, L"save-quality")) saveQuality = from.saveQuality;
    else if (Is(key, L"save-at-once")) saveAtOnce = from.saveAtOnce;
    else if (Is(key, L"save-as-xmp")) saveAsXmp = from.saveAsXmp;
    else if (Is(key, L"remember-position")) rememberPosition = from.rememberPosition;
    else if (Is(key, L"window-position")) {
        windowPosSet = from.windowPosSet;
        windowX = from.windowX;
        windowY = from.windowY;
    }
    else if (Is(key, L"window-size")) {
        windowSize = from.windowSize;
        windowW = from.windowW;
        windowH = from.windowH;
    }
    else if (Is(key, L"window-last-size")) {
        lastW = from.lastW;
        lastH = from.lastH;
        lastMaximized = from.lastMaximized;
    }
    else if (Is(key, L"title-bar")) titleBar = from.titleBar;
    else if (Is(key, L"fit-upscale")) fitUpscale = from.fitUpscale;
    else if (Is(key, L"navigator")) navigator = from.navigator;
    else if (Is(key, L"navigator-corner")) navigatorCorner = from.navigatorCorner;
    else if (Is(key, L"continuous-frames")) continuous = from.continuous;
    else if (Is(key, L"continuous-next")) nextFrame = from.nextFrame;
    else if (Is(key, L"resize-window-on-next")) resizeOnNext = from.resizeOnNext;
    else if (Is(key, L"open-full-screen")) openFullScreen = from.openFullScreen;
    else if (Is(key, L"loop-folder")) loopFolder = from.loopFolder;
    else if (Is(key, L"vram-budget")) vramBudgetMB = from.vramBudgetMB;
    else if (Is(key, L"ram-budget")) ramBudgetMB = from.ramBudgetMB;
    else if (Is(key, L"max-threads")) maxThreads = from.maxThreads;
    else if (Is(key, L"debug_info")) debugInfo = from.debugInfo;
    else if (Is(key, L"gpu-busy")) gpuBusyPercent = from.gpuBusyPercent;
    else if (Is(key, L"browse-sort")) browseSort = from.browseSort;
    else if (Is(key, L"levels-auto-clip")) levelsAutoClip = from.levelsAutoClip;
    else if (Is(key, L"levels-hint")) levelsHint = from.levelsHint;
    else if (Is(key, L"histogram-range")) histogramFull = from.histogramFull;
    else if (InputField(key, k, f)) {
        if (f < 0) input[k].on = from.input[k].on;
        else if (f < int(kActCount)) input[k].act[f] = from.input[k].act[f];
        else if (f == int(kActCount)) input[k].speed = from.input[k].speed;
        else input[k].deadZone = from.input[k].deadZone;
    }
    else return false;
    return true;
}

void Settings::Save(const wchar_t* key) const
{
    const std::wstring& path = Path();
    auto put = [&](const wchar_t* k) {
        const wchar_t* v = nullptr;
        if (Is(k, L"filter")) v = kFilterNames[uint32_t(filter)];
        else if (Is(k, L"zoom-in")) v = kZoomInNames[uint32_t(zoomIn)];
        else if (Is(k, L"smooth-filter")) v = kFilterNames[uint32_t(smoothFilter)];
        else if (Is(k, L"upscale")) v = UpscalerInstalled() ? kUpscaleNames[uint32_t(upscale)] : nullptr;  // (null: no line)
        else if (Is(k, L"upscale-key")) v = UpscalerInstalled() ? kUpscaleModelNames[upscaleKey] : nullptr;
        else if (Is(k, L"upscale-auto")) v = UpscalerInstalled() ? kUpscaleModelNames[upscaleAuto] : nullptr;
        else if (Is(k, L"info")) v = info ? L"on" : L"off";
        else if (Is(k, L"status-panel")) v = statusPanel ? L"on" : L"off";
        else if (Is(k, L"status-style")) v = kStatusStyleNames[uint32_t(statusStyle)];
        else if (Is(k, L"pointer-value")) v = pointerValue ? L"on" : L"off";
        else if (Is(k, L"background")) v = kBackgroundNames[uint32_t(background)];
        else if (Is(k, L"gpu-decode")) v = gpuDecode ? L"on" : L"off";
        else if (Is(k, L"igpu")) v = igpu ? L"on" : L"off";
        else if (Is(k, L"raw-develop")) v = rawDevelop ? L"on" : L"off";
        else if (Is(k, L"camera-color")) v = cameraColor ? L"on" : L"off";
        else if (Is(k, L"confirm-delete")) v = confirmDelete ? L"on" : L"off";
        else if (Is(k, L"color-management")) v = colorManagement ? L"on" : L"off";
        else if (Is(k, L"display-colors")) v = kMonitorColorNames[uint32_t(monitorColors)];
        else if (Is(k, L"out-of-gamut")) v = kGamutNames[fitGamut];
        else if (Is(k, L"lens-correction")) v = lensCorrection ? L"on" : L"off";
        else if (Is(k, L"display-profile")) v = L"";  // only ever written empty, when missing: the user's path stays
        else if (Is(k, L"tool-bar")) v = kToolBarNames[uint32_t(toolBar)];
        else if (Is(k, L"adjust-style")) v = kAdjustStyleNames[uint32_t(adjustStyle)];
        else if (Is(k, L"tool-bar-edge")) v = EdgeName(toolBarEdge);
        else if (Is(k, L"file-slider")) v = EdgeName(fileSlider);
        else if (Is(k, L"frame-slider")) v = EdgeName(frameSlider);
        else if (Is(k, L"slider-hover")) v = sliderHover ? L"on" : L"off";
        else if (Is(k, L"info-hover")) v = infoHover ? L"on" : L"off";
        else if (Is(k, L"point-tags")) v = pointTags ? L"on" : L"off";
        else if (Is(k, L"auto-stretch")) v = stretchStf ? L"stf" : L"min-max";
        else if (Is(k, L"fits-auto-color")) v = fitsAutoColor ? L"on" : L"off";
        else if (Is(k, L"save-as-xmp")) v = saveAsXmp ? L"on" : L"off";
        else if (Is(k, L"remember-position")) v = rememberPosition ? L"on" : L"off";
        else if (Is(k, L"title-bar")) v = titleBar ? L"on" : L"off";
        else if (Is(k, L"fit-upscale")) v = fitUpscale ? L"on" : L"off";
        else if (Is(k, L"navigator")) v = navigator ? L"on" : L"off";
        else if (Is(k, L"navigator-corner")) v = kCornerNames[uint32_t(navigatorCorner)];
        else if (Is(k, L"continuous-frames")) v = continuous ? L"on" : L"off";
        else if (Is(k, L"continuous-next")) v = kNextFrameNames[uint32_t(nextFrame)];
        else if (Is(k, L"resize-window-on-next")) v = resizeOnNext ? L"on" : L"off";
        else if (Is(k, L"open-full-screen")) v = openFullScreen ? L"on" : L"off";
        else if (Is(k, L"loop-folder")) v = loopFolder ? L"on" : L"off";
        else if (Is(k, L"debug_info")) v = debugInfo ? L"1" : L"0";
        else if (Is(k, L"browse-sort")) v = kSortNames[std::min(browseSort, 2u)];
        else if (Is(k, L"levels-hint")) v = levelsHint ? L"on" : L"off";
        else if (Is(k, L"histogram-range")) v = histogramFull ? L"full" : L"data";
        wchar_t step[32];
        if (Is(k, L"window-position")) {
            if (windowPosSet) swprintf(step, std::size(step), L"%d,%d", windowX, windowY);
            v = windowPosSet ? step : L"";
        }
        if (Is(k, L"window-size")) {
            if (windowSize == WindowSize::Fixed) swprintf(step, std::size(step), L"%dx%d", windowW, windowH);
            v = windowSize == WindowSize::Fixed ? step : windowSize == WindowSize::Last ? L"last" : L"image";
        }
        if (Is(k, L"window-last-size")) {
            if (lastW > 0) swprintf(step, std::size(step), L"%dx%d%ls", lastW, lastH, lastMaximized ? L",maximized" : L"");
            v = lastW > 0 ? step : L"";
        }
        if (Is(k, L"thumbnail-spacing")) {
            swprintf(step, std::size(step), L"%u", thumbSpacing);
            v = step;
        }
        if (Is(k, L"save-quality")) {
            swprintf(step, std::size(step), L"%u", saveQuality);
            v = step;
        }
        if (Is(k, L"save-at-once")) {
            swprintf(step, std::size(step), L"%u", saveAtOnce);
            v = step;
        }
        if (Is(k, L"vram-budget")) {
            swprintf(step, std::size(step), L"%u", vramBudgetMB);
            v = step;
        }
        if (Is(k, L"ram-budget")) {
            if (ramBudgetMB % 1024 == 0) swprintf(step, std::size(step), L"%u GB", ramBudgetMB / 1024);
            else swprintf(step, std::size(step), L"%u MB", ramBudgetMB);
            v = ramBudgetMB ? step : L"auto";
        }
        if (Is(k, L"gpu-busy")) {
            swprintf(step, std::size(step), L"%u", gpuBusyPercent);
            v = gpuBusyPercent ? step : L"off";
        }
        if (Is(k, L"max-threads")) {
            if (maxThreads > 0) swprintf(step, std::size(step), L"%d", maxThreads);
            else if (maxThreads < 0) swprintf(step, std::size(step), L"max-%d", -maxThreads);
            v = maxThreads ? step : L"max";
        }
        if (Is(k, L"levels-auto-clip")) {
            swprintf(step, std::size(step), L"%g%%", levelsAutoClip);
            v = step;
        }
        if (Is(k, L"wheel-zoom")) {
            if (wheelStep > 0) swprintf(step, std::size(step), L"%.4g", wheelStep);
            v = wheelStep > 0 ? step : L"levels";
        }
        std::wstring text;
        uint32_t kind = 0;
        if (int f = 0; InputField(k, kind, f)) {
            const InputDevice& d = input[kind];
            if (f < 0) text = d.on ? L"on" : L"off";
            else if (f < int(kActCount)) text = AxisBindIni(d.act[f]);
            else text = std::to_wstring(f == int(kActCount) ? d.speed : d.deadZone);
            v = text.c_str();
        }
        if (v) WritePrivateProfileStringW(kSection, k, v, path.c_str());
    };
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        CreateDirectoryW(DirectoryOf(path).c_str(), nullptr);  // %APPDATA%\Deneb
        for (const wchar_t* k : kKeys) put(k);                 // a new file lists every setting, ready to edit
        WritePrivateProfileStringW(L"External", L"editor", L"", path.c_str());
        WritePrivateProfileStringW(kRecentSection, L"history", std::to_wstring(kDefaultHistory).c_str(), path.c_str());
        WritePrivateProfileStringW(kSizeSection, L"history", std::to_wstring(kDefaultHistory).c_str(), path.c_str());
    } else {
        put(key);
    }
}

} // namespace deneb
