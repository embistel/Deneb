#include "shell.h"

#include "codec/extensions.h"
#include "util.h"

#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <iterator>

#pragma comment(lib, "shlwapi.lib")

namespace deneb {

namespace {
const wchar_t* kProgId = L"Deneb.Image";
const wchar_t* kClasses = L"Software\\Classes\\";
const wchar_t* kGzVerb = L"SystemFileAssociations\\.gz\\shell\\Deneb.Open";
// Windows' Default apps: Deneb with every type it opens (Set defaults by app > Deneb > Manage, and each type's list
// in Choose default apps by file type), where the user can give it a type another program has.
const wchar_t* kCapabilities = L"Software\\Deneb\\Capabilities";
const wchar_t* kRegisteredApps = L"Software\\RegisteredApplications";
// The per-user default LinkTypes replaced for a type (value ".ext": that ProgID), put back when the type is unlinked.
const wchar_t* kPreviousKey = L"Software\\Deneb\\AssocPrevious";
// The types the user took Deneb off in deneb_config (value ".ext"), which RegisterShell leaves.
const wchar_t* kOffKey = L"Software\\Deneb\\AssocOff";
// The user's choice of app for a type, as Windows keeps it (UserChoice, and since 2025 UserChoiceLatest).
const wchar_t* kFileExts = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\.";

bool SetString(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value)
{
    HKEY h;
    if (RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS) return false;
    LSTATUS s = RegSetValueExW(h, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), DWORD((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(h);
    return s == ERROR_SUCCESS;
}

bool SetEmpty(HKEY root, const std::wstring& key, const wchar_t* name)
{
    HKEY h;
    if (RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS) return false;
    LSTATUS s = RegSetValueExW(h, name, 0, REG_NONE, nullptr, 0);
    RegCloseKey(h);
    return s == ERROR_SUCCESS;
}

std::wstring GetString(HKEY root, const std::wstring& key, const wchar_t* name)
{
    wchar_t buf[512];
    DWORD size = sizeof(buf);
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return {};
    return buf;
}

std::wstring GetDefault(HKEY root, const std::wstring& key) { return GetString(root, key, nullptr); }

bool HasValue(HKEY root, const std::wstring& key, const wchar_t* name)
{
    return RegGetValueW(root, key.c_str(), name, RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

void DeleteValue(HKEY root, const std::wstring& key, const wchar_t* name)
{
    HKEY h;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) return;
    RegDeleteValueW(h, name);
    RegCloseKey(h);
}

bool IsDeneb(const std::wstring& progId)
{
    return !_wcsicmp(progId.c_str(), kProgId) || !_wcsicmp(progId.c_str(), L"Applications\\Deneb.exe");
}

// The ProgID the user chose for the type in Windows (Open with > Always, Default apps); empty: none. Windows 11 keeps
// it in UserChoiceLatest where it has that key, and reads it from there first.
std::wstring UserChoice(const std::wstring& ext)
{
    const std::wstring k = kFileExts + ext;
    const std::wstring latest = GetString(HKEY_CURRENT_USER, k + L"\\UserChoiceLatest\\ProgId", L"ProgId");
    return latest.empty() ? GetString(HKEY_CURRENT_USER, k + L"\\UserChoice", L"ProgId") : latest;
}

std::wstring ExePath()
{
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
    return std::wstring(buf, n);
}

std::wstring AppKey(const std::wstring& exe) { return std::wstring(kClasses) + L"Applications\\" + FileNameOf(exe); }

// Deneb.Image, Deneb under Applications, and Deneb in Windows' Default apps, all opening exe.
bool RegisterApp(const std::wstring& exe)
{
    const std::wstring prog = std::wstring(kClasses) + kProgId, open = L"\"" + exe + L"\" \"%1\"";
    bool ok = SetString(HKEY_CURRENT_USER, prog, nullptr, L"Deneb image") &&
              SetString(HKEY_CURRENT_USER, prog + L"\\DefaultIcon", nullptr, L"\"" + exe + L"\",0") &&
              SetString(HKEY_CURRENT_USER, prog + L"\\shell\\open\\command", nullptr, open) &&
              SetString(HKEY_CURRENT_USER, prog + L"\\shell\\open", L"FriendlyAppName", L"Deneb");
    const std::wstring app = AppKey(exe);
    SetString(HKEY_CURRENT_USER, app + L"\\shell\\open\\command", nullptr, open);
    SetString(HKEY_CURRENT_USER, app, L"FriendlyAppName", L"Deneb");
    SetString(HKEY_CURRENT_USER, kCapabilities, L"ApplicationName", L"Deneb");
    SetString(HKEY_CURRENT_USER, kCapabilities, L"ApplicationDescription", L"Fast GPU image viewer");
    SetString(HKEY_CURRENT_USER, kCapabilities, L"ApplicationIcon", L"\"" + exe + L"\",0");
    SetString(HKEY_CURRENT_USER, kRegisteredApps, L"Deneb", kCapabilities);
    return ok;
}

void UnregisterApp(const std::wstring& exe)
{
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(kClasses) + kProgId).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, AppKey(exe).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kCapabilities);
    DeleteValue(HKEY_CURRENT_USER, kRegisteredApps, L"Deneb");
}

// Deneb in the type's "Open with" list and under Deneb in Default apps; for .gz the "Open with Deneb" verb as well.
bool ListType(const std::wstring& exe, const std::wstring& ext)
{
    const std::wstring dot = L"." + ext;
    bool ok = SetEmpty(HKEY_CURRENT_USER, kClasses + dot + L"\\OpenWithProgids", kProgId);
    SetEmpty(HKEY_CURRENT_USER, AppKey(exe) + L"\\SupportedTypes", dot.c_str());
    SetString(HKEY_CURRENT_USER, std::wstring(kCapabilities) + L"\\FileAssociations", dot.c_str(), kProgId);
    if (ext == L"gz") {  // right-click "Open with Deneb" on every .gz
        const std::wstring verb = std::wstring(kClasses) + kGzVerb;
        SetString(HKEY_CURRENT_USER, verb, L"MUIVerb", L"Open with Deneb");
        SetString(HKEY_CURRENT_USER, verb, L"Icon", L"\"" + exe + L"\",0");
        SetString(HKEY_CURRENT_USER, verb + L"\\command", nullptr, L"\"" + exe + L"\" \"%1\"");
    }
    return ok;
}

// Deneb as the type's per-user default (HKCU\Software\Classes\.ext); the default it replaces is kept to give back.
bool TakeDefault(const std::wstring& ext)
{
    const std::wstring dot = L"." + ext, key = kClasses + dot, was = GetDefault(HKEY_CURRENT_USER, key);
    if (was == kProgId) return true;
    if (!was.empty()) SetString(HKEY_CURRENT_USER, kPreviousKey, dot.c_str(), was);
    return SetString(HKEY_CURRENT_USER, key, nullptr, kProgId);
}

// The type's per-user default given back: the one TakeDefault replaced, or none.
void GiveBackDefault(const std::wstring& ext)
{
    const std::wstring dot = L"." + ext, key = kClasses + dot;
    if (GetDefault(HKEY_CURRENT_USER, key) == kProgId) {
        const std::wstring previous = GetString(HKEY_CURRENT_USER, kPreviousKey, dot.c_str());
        if (previous.empty()) DeleteValue(HKEY_CURRENT_USER, key, nullptr);
        else SetString(HKEY_CURRENT_USER, key, nullptr, previous);
    }
    DeleteValue(HKEY_CURRENT_USER, kPreviousKey, dot.c_str());
}

// Deneb taken off the type: its lists, its per-user default, and the user's own choice of Deneb.
void UnlistType(const std::wstring& exe, const std::wstring& ext)
{
    const std::wstring dot = L"." + ext;
    DeleteValue(HKEY_CURRENT_USER, kClasses + dot + L"\\OpenWithProgids", kProgId);
    DeleteValue(HKEY_CURRENT_USER, AppKey(exe) + L"\\SupportedTypes", dot.c_str());
    DeleteValue(HKEY_CURRENT_USER, std::wstring(kCapabilities) + L"\\FileAssociations", dot.c_str());
    if (ext == L"gz") RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(kClasses) + kGzVerb).c_str());
    GiveBackDefault(ext);
    // Chosen in Windows (Open with > Always, Default apps): the choice is the user's, but it is Deneb they chose and
    // Deneb they take off now. Without it Windows goes back to its older choice, or to the type's default.
    const std::wstring k = kFileExts + ext;
    if (IsDeneb(GetString(HKEY_CURRENT_USER, k + L"\\UserChoiceLatest\\ProgId", L"ProgId")))
        RegDeleteTreeW(HKEY_CURRENT_USER, (k + L"\\UserChoiceLatest").c_str());
    if (IsDeneb(GetString(HKEY_CURRENT_USER, k + L"\\UserChoice", L"ProgId")))
        RegDeleteKeyW(HKEY_CURRENT_USER, (k + L"\\UserChoice").c_str());
}

bool Listed(const std::wstring& ext) { return HasValue(HKEY_CURRENT_USER, kClasses + (L"." + ext) + L"\\OpenWithProgids", kProgId); }
}

std::vector<std::wstring> AssociableTypes()
{
    std::vector<std::wstring> out;
    for (const wchar_t* const* e = kExtensions; *e; ++e) out.push_back(*e);
    out.push_back(L"gz");
    return out;
}

bool RegisterShell(std::wstring& report, bool gzDefault)
{
    const std::wstring exe = ExePath();
    bool ok = RegisterApp(exe);
    std::wstring claimed, taken, off;
    for (const std::wstring& ext : AssociableTypes()) {
        const std::wstring dot = L"." + ext, key = kClasses + dot;
        if (HasValue(HKEY_CURRENT_USER, kOffKey, dot.c_str())) {  // taken off in deneb_config: left so
            off += L" " + dot;
            continue;
        }
        ok &= ListType(exe, ext);
        const std::wstring current = GetDefault(HKEY_CLASSES_ROOT, dot);
        if (ext == L"gz") {
            // Double-click only when asked and .gz is unowned.
            if (gzDefault && (current.empty() || current == kProgId) && UserChoice(ext).empty()) {
                SetString(HKEY_CURRENT_USER, key, nullptr, kProgId);
                taken += L" .gz";
            } else if (!gzDefault) {
                GiveBackDefault(ext);  // re-install with "leave .gz alone": undo a .gz default set earlier
            }
            continue;
        }
        if ((current.empty() || current == kProgId) && UserChoice(ext).empty()) {
            SetString(HKEY_CURRENT_USER, key, nullptr, kProgId);
            taken += L" " + dot;
        } else {
            claimed += L" " + dot;
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    report = L"Deneb registered for the current user.\n\nDefault viewer for:" + (taken.empty() ? L" (none)" : taken) +
             L"\n\nAdded to \"Open with\" for:" + (claimed.empty() ? L" (none)" : claimed) +
             L"\n\nFor those, right-click a file > Open with > Choose another app > Deneb > Always, or in Windows' "
             L"Default apps: Set defaults by app > Deneb > Manage.";
    if (!off.empty()) report += L"\n\nLeft alone, as Deneb's settings (File types) took Deneb off them:" + off;
    return ok;
}

bool UnregisterShell(std::wstring& report)
{
    const std::wstring exe = ExePath();
    for (const std::wstring& ext : AssociableTypes()) UnlistType(exe, ext);
    UnregisterApp(exe);
    RegDeleteTreeW(HKEY_CURRENT_USER, kPreviousKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, kOffKey);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    report = L"Deneb file associations removed for the current user.";
    return true;
}

TypeState QueryType(const std::wstring& ext)
{
    TypeState t;
    const std::wstring dot = L"." + ext;
    t.linked = Listed(ext);
    wchar_t buf[512];
    DWORD n = DWORD(std::size(buf));
    // The ProgID a double-click runs, as Explorer finds it (the user's choice first). "Unknown": none, or several
    // programs list the type and none was chosen, and Windows asks.
    const std::wstring prog = SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_PROGID, dot.c_str(), nullptr, buf, &n)) ? buf : L"";
    t.deneb = IsDeneb(prog);
    t.chosen = !UserChoice(ext).empty();
    t.asks = prog.empty() || !_wcsicmp(prog.c_str(), L"Unknown");
    if (!t.deneb && !t.asks) {
        n = DWORD(std::size(buf));
        if (SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_FRIENDLYAPPNAME, dot.c_str(), L"open", buf, &n))) t.app = buf;
    }
    return t;
}

bool LinkTypes(const std::wstring& exe, const std::vector<std::wstring>& link, const std::vector<std::wstring>& unlink)
{
    bool ok = true;
    if (!link.empty()) ok = RegisterApp(exe);
    for (const std::wstring& ext : link) {
        ok &= ListType(exe, ext);
        if (UserChoice(ext).empty()) ok &= TakeDefault(ext);
        DeleteValue(HKEY_CURRENT_USER, kOffKey, (L"." + ext).c_str());
    }
    for (const std::wstring& ext : unlink) {
        UnlistType(exe, ext);
        ok &= SetEmpty(HKEY_CURRENT_USER, kOffKey, (L"." + ext).c_str());
    }
    bool any = false;
    for (const std::wstring& ext : AssociableTypes()) any = any || Listed(ext);
    if (!any) UnregisterApp(exe);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
}

std::wstring RegisteredExe()
{
    const std::wstring cmd = GetDefault(HKEY_CURRENT_USER, std::wstring(kClasses) + kProgId + L"\\shell\\open\\command");
    const size_t q = cmd.size() > 1 && cmd[0] == L'"' ? cmd.find(L'"', 1) : std::wstring::npos;
    return q == std::wstring::npos ? std::wstring() : cmd.substr(1, q - 1);
}

} // namespace deneb
