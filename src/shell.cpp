#include "shell.h"

#include "codec/codec.h"

#include <windows.h>
#include <shlobj.h>

namespace deneb {

namespace {
const wchar_t* kProgId = L"Deneb.Image";
const wchar_t* kClasses = L"Software\\Classes\\";
const wchar_t* kGzVerb = L"SystemFileAssociations\\.gz\\shell\\Deneb.Open";
// Windows' Default apps: Deneb with every type it opens (Set defaults by app > Deneb > Manage, and each type's list
// in Choose default apps by file type), where the user can give it a type another program has.
const wchar_t* kCapabilities = L"Software\\Deneb\\Capabilities";
const wchar_t* kRegisteredApps = L"Software\\RegisteredApplications";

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

std::wstring GetDefault(HKEY root, const std::wstring& key)
{
    wchar_t buf[512];
    DWORD size = sizeof(buf);
    if (RegGetValueW(root, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return {};
    return buf;
}

bool HasUserChoice(const std::wstring& ext)
{
    HKEY h;
    std::wstring k = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\." + ext + L"\\UserChoice";
    if (RegOpenKeyExW(HKEY_CURRENT_USER, k.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    RegCloseKey(h);
    return true;
}

std::wstring ExePath()
{
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
    return std::wstring(buf, n);
}
}

bool RegisterShell(std::wstring& report, bool gzDefault)
{
    const std::wstring exe = ExePath();
    const std::wstring prog = std::wstring(kClasses) + kProgId;
    bool ok = SetString(HKEY_CURRENT_USER, prog, nullptr, L"Deneb image") &&
              SetString(HKEY_CURRENT_USER, prog + L"\\DefaultIcon", nullptr, L"\"" + exe + L"\",0") &&
              SetString(HKEY_CURRENT_USER, prog + L"\\shell\\open\\command", nullptr, L"\"" + exe + L"\" \"%1\"") &&
              SetString(HKEY_CURRENT_USER, prog + L"\\shell\\open", L"FriendlyAppName", L"Deneb");
    const std::wstring app = std::wstring(kClasses) + L"Applications\\" + FileNameOf(exe);
    SetString(HKEY_CURRENT_USER, app + L"\\shell\\open\\command", nullptr, L"\"" + exe + L"\" \"%1\"");
    SetString(HKEY_CURRENT_USER, app, L"FriendlyAppName", L"Deneb");
    std::wstring claimed, taken;
    std::vector<std::wstring> exts;
    for (const wchar_t* const* e = SupportedExtensions(); *e; ++e) exts.push_back(*e);
    exts.push_back(L"gz");
    SetString(HKEY_CURRENT_USER, kCapabilities, L"ApplicationName", L"Deneb");
    SetString(HKEY_CURRENT_USER, kCapabilities, L"ApplicationDescription", L"Fast GPU image viewer");
    SetString(HKEY_CURRENT_USER, kCapabilities, L"ApplicationIcon", L"\"" + exe + L"\",0");
    SetString(HKEY_CURRENT_USER, kRegisteredApps, L"Deneb", kCapabilities);
    for (const auto& ext : exts) {
        const std::wstring key = std::wstring(kClasses) + L"." + ext;
        ok &= SetEmpty(HKEY_CURRENT_USER, key + L"\\OpenWithProgids", kProgId);
        SetEmpty(HKEY_CURRENT_USER, app + L"\\SupportedTypes", (L"." + ext).c_str());
        SetString(HKEY_CURRENT_USER, std::wstring(kCapabilities) + L"\\FileAssociations", (L"." + ext).c_str(), kProgId);
        if (ext == L"gz") {
            // Right-click "Open with Deneb" on every .gz; double-click only when asked and .gz is unowned.
            const std::wstring verb = std::wstring(kClasses) + kGzVerb;
            SetString(HKEY_CURRENT_USER, verb, L"MUIVerb", L"Open with Deneb");
            SetString(HKEY_CURRENT_USER, verb, L"Icon", L"\"" + exe + L"\",0");
            SetString(HKEY_CURRENT_USER, verb + L"\\command", nullptr, L"\"" + exe + L"\" \"%1\"");
            const std::wstring current = GetDefault(HKEY_CLASSES_ROOT, L".gz");
            if (gzDefault && (current.empty() || current == kProgId) && !HasUserChoice(ext)) {
                SetString(HKEY_CURRENT_USER, key, nullptr, kProgId);
                taken += L" .gz";
            } else if (!gzDefault && GetDefault(HKEY_CURRENT_USER, key) == kProgId) {
                // Re-install with "leave .gz alone": undo a .gz default set by an earlier install.
                HKEY h;
                if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_WRITE, &h) == ERROR_SUCCESS) {
                    RegDeleteValueW(h, nullptr);
                    RegCloseKey(h);
                }
            }
            continue;
        }
        const std::wstring current = GetDefault(HKEY_CLASSES_ROOT, L"." + ext);
        if ((current.empty() || current == kProgId) && !HasUserChoice(ext)) {
            SetString(HKEY_CURRENT_USER, key, nullptr, kProgId);
            taken += L" ." + ext;
        } else {
            claimed += L" ." + ext;
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    report = L"Deneb registered for the current user.\n\nDefault viewer for:" + (taken.empty() ? L" (none)" : taken) +
             L"\n\nAdded to \"Open with\" for:" + (claimed.empty() ? L" (none)" : claimed) +
             L"\n\nFor those, right-click a file > Open with > Choose another app > Deneb > Always, or in Windows' "
             L"Default apps: Set defaults by app > Deneb > Manage.";
    return ok;
}

bool UnregisterShell(std::wstring& report)
{
    const std::wstring exe = ExePath();
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(kClasses) + kProgId).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(kClasses) + L"Applications\\" + FileNameOf(exe)).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(kClasses) + kGzVerb).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kCapabilities);
    if (HKEY h; RegOpenKeyExW(HKEY_CURRENT_USER, kRegisteredApps, 0, KEY_WRITE, &h) == ERROR_SUCCESS) {
        RegDeleteValueW(h, L"Deneb");
        RegCloseKey(h);
    }
    std::vector<std::wstring> exts;
    for (const wchar_t* const* e = SupportedExtensions(); *e; ++e) exts.push_back(*e);
    exts.push_back(L"gz");
    for (const auto& ext : exts) {
        const std::wstring key = std::wstring(kClasses) + L"." + ext;
        HKEY h;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, (key + L"\\OpenWithProgids").c_str(), 0, KEY_WRITE, &h) == ERROR_SUCCESS) {
            RegDeleteValueW(h, kProgId);
            RegCloseKey(h);
        }
        if (GetDefault(HKEY_CURRENT_USER, key) == kProgId && RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_WRITE, &h) == ERROR_SUCCESS) {
            RegDeleteValueW(h, nullptr);
            RegCloseKey(h);
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    report = L"Deneb file associations removed for the current user.";
    return true;
}

} // namespace deneb
