#include "settings.h"

#include "util.h"

#include <windows.h>

#include <cwchar>
#include <iterator>

namespace deneb {

namespace {
const wchar_t* const kSection = L"View";
const wchar_t* const kFilterNames[] = {L"nearest", L"linear", L"catmull-rom", L"mitchell", L"lanczos"};
const wchar_t* const kBackgroundNames[] = {L"dark", L"black", L"gray", L"white"};
const wchar_t* const kKeys[] = {L"filter", L"grid", L"values", L"info", L"status-panel", L"background", L"wheel-zoom", L"gpu-decode",
                                L"confirm-delete", L"tool-bar", L"vram-budget", L"max-threads"};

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

// "levels" (the zoom ladder) or a factor per notch, 1.01..4 ("1.25", "x1.25"); anything else keeps the old value.
void ParseWheelStep(const std::wstring& v, double& out)
{
    if (Is(v, L"levels")) { out = 0; return; }
    const wchar_t* s = v.c_str() + (!v.empty() && (v[0] == L'x' || v[0] == L'X') ? 1 : 0);
    wchar_t* end = nullptr;
    const double f = wcstod(s, &end);
    if (end != s && *end == 0 && f >= 1.01 && f <= 4) out = f;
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

// CPU threads: "auto" (or 0) = every hardware thread but one, else 1..1024; anything else keeps the old value.
void ParseThreads(const std::wstring& v, uint32_t& out)
{
    if (Is(v, L"auto")) { out = 0; return; }
    wchar_t* end = nullptr;
    const unsigned long n = wcstoul(v.c_str(), &end, 10);
    if (end != v.c_str() && *end == 0 && n <= 1024) out = uint32_t(n);
}

void ParseBool(const std::wstring& v, bool& out)
{
    if (v == L"1" || Is(v, L"on") || Is(v, L"true") || Is(v, L"yes")) out = true;
    else if (v == L"0" || Is(v, L"off") || Is(v, L"false") || Is(v, L"no")) out = false;
}
}

std::wstring ExternalEditor()
{
    const std::wstring& path = Path();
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
    // The text: UTF-16 (with its byte-order mark, as Windows writes a "Unicode" .ini), else UTF-8 when it is valid
    // UTF-8 (Notepad's default), else the ANSI code page.
    std::wstring text;
    if (bytes.size() >= 2 && uint8_t(bytes[0]) == 0xFF && uint8_t(bytes[1]) == 0xFE) {
        text.assign(reinterpret_cast<const wchar_t*>(bytes.data() + 2), (bytes.size() - 2) / 2);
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
    bool inSection = false, found = false;
    std::wstring value;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find(L'\n', at);
        if (end == std::wstring::npos) end = text.size();
        std::wstring line = Trim(text.substr(at, end - at));
        at = end + 1;
        if (!line.empty() && line.back() == L'\r') line = Trim(line.substr(0, line.size() - 1));
        if (line.empty() || line[0] == L';') continue;
        if (line[0] == L'[') {
            const size_t close = line.find(L']');
            inSection = close != std::wstring::npos && Is(Trim(line.substr(1, close - 1)), L"External");
            continue;
        }
        const size_t eq = line.find(L'=');
        if (inSection && eq != std::wstring::npos && Is(Trim(line.substr(0, eq)), L"editor")) {
            value = Trim(line.substr(eq + 1));
            found = true;
            break;
        }
    }
    if (!found) WritePrivateProfileStringW(L"External", L"editor", L"", path.c_str());
    return value;
}

bool ParseFilter(const std::wstring& name, ZoomFilter& out)
{
    uint32_t i;
    if (!Lookup(kFilterNames, Trim(name), i)) return false;
    out = ZoomFilter(i);
    return true;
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
    static const wchar_t* const labels[] = {L"Nearest neighbour", L"Linear", L"Catmull-Rom (sharp)", L"Mitchell-Netravali (soft)", L"Lanczos (sharpest)"};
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

void Settings::Load()
{
    wchar_t buf[2048];
    const DWORD n = GetPrivateProfileSectionW(kSection, buf, DWORD(std::size(buf)), Path().c_str());
    bool seen[std::size(kKeys)] = {};
    for (const wchar_t* p = buf; p < buf + n && *p; p += wcslen(p) + 1) {
        const wchar_t* eq = wcschr(p, L'=');
        if (!eq) continue;
        const std::wstring key = Trim(std::wstring(p, eq)), value = Trim(std::wstring(eq + 1));
        for (size_t k = 0; k < std::size(kKeys); ++k)
            if (Is(key, kKeys[k])) seen[k] = true;
        uint32_t i;
        if (Is(key, L"filter")) { if (Lookup(kFilterNames, value, i)) filter = ZoomFilter(i); }
        else if (Is(key, L"grid")) ParseBool(value, grid);
        else if (Is(key, L"values")) ParseBool(value, values);
        else if (Is(key, L"info")) ParseBool(value, info);
        else if (Is(key, L"status-panel")) ParseBool(value, statusPanel);
        else if (Is(key, L"background")) { if (Lookup(kBackgroundNames, value, i)) background = Background(i); }
        else if (Is(key, L"wheel-zoom")) ParseWheelStep(value, wheelStep);
        else if (Is(key, L"gpu-decode")) ParseBool(value, gpuDecode);
        else if (Is(key, L"confirm-delete")) ParseBool(value, confirmDelete);
        else if (Is(key, L"tool-bar")) ParseBool(value, toolBar);
        else if (Is(key, L"vram-budget")) ParseMegabytes(value, vramBudgetMB);
        else if (Is(key, L"max-threads")) ParseThreads(value, maxThreads);
    }
    // A setting missing from the file (no file yet, or one written by an older version) is added with its default,
    // so every option can be found and edited there.
    for (size_t k = 0; k < std::size(kKeys); ++k)
        if (!seen[k]) Save(kKeys[k]);
}

void Settings::Save(const wchar_t* key) const
{
    const std::wstring& path = Path();
    auto put = [&](const wchar_t* k) {
        const wchar_t* v = nullptr;
        if (Is(k, L"filter")) v = kFilterNames[uint32_t(filter)];
        else if (Is(k, L"grid")) v = grid ? L"on" : L"off";
        else if (Is(k, L"values")) v = values ? L"on" : L"off";
        else if (Is(k, L"info")) v = info ? L"on" : L"off";
        else if (Is(k, L"status-panel")) v = statusPanel ? L"on" : L"off";
        else if (Is(k, L"background")) v = kBackgroundNames[uint32_t(background)];
        else if (Is(k, L"gpu-decode")) v = gpuDecode ? L"on" : L"off";
        else if (Is(k, L"confirm-delete")) v = confirmDelete ? L"on" : L"off";
        else if (Is(k, L"tool-bar")) v = toolBar ? L"on" : L"off";
        wchar_t step[16];
        if (Is(k, L"vram-budget")) {
            swprintf(step, std::size(step), L"%u", vramBudgetMB);
            v = step;
        }
        if (Is(k, L"max-threads")) {
            swprintf(step, std::size(step), L"%u", maxThreads);
            v = maxThreads ? step : L"auto";
        }
        if (Is(k, L"wheel-zoom")) {
            if (wheelStep > 0) swprintf(step, std::size(step), L"%.4g", wheelStep);
            v = wheelStep > 0 ? step : L"levels";
        }
        if (v) WritePrivateProfileStringW(kSection, k, v, path.c_str());
    };
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        CreateDirectoryW(DirectoryOf(path).c_str(), nullptr);  // %APPDATA%\Deneb
        for (const wchar_t* k : kKeys) put(k);                 // a new file lists every setting, ready to edit
        WritePrivateProfileStringW(L"External", L"editor", L"", path.c_str());
    } else {
        put(key);
    }
}

} // namespace deneb
