#include "thumb/thumbreg.h"

#include <shlobj.h>
#include <shlwapi.h>

#include <vector>

#pragma comment(lib, "shlwapi.lib")

namespace deneb {

namespace {
const wchar_t* kClsidText = L"{37717472-7288-4EBB-B3D9-4877A6374F0C}";
const wchar_t* kThumbIid = L"{e357fccd-a995-4576-b01f-234630154e96}";  // IThumbnailProvider
const wchar_t* kThumbShellEx = L"ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}";
const wchar_t* kProgId = L"Deneb.Image";  // shell.cpp
// The per-user handler Deneb replaced for an extension (value name ".ext"), put back on unregister.
const wchar_t* kPreviousKey = L"Software\\Deneb\\ThumbnailPrevious";
const wchar_t* kExtensions[] = {
    L"jph", L"jhc", L"j2c", L"j2k", L"jpc", L"jp2", L"jpx", L"jpf", L"jxl", L"qoi", L"exr", L"hdr", L"pic", L"pfm",
    L"pgm", L"ppm", L"pbm", L"pnm", L"pam", L"jls", L"tga", L"psd", L"svg", L"svgz", L"gz",
    // Windows makes these itself: Deneb's (with the EXIF and point-tag badge) only where Deneb is the default app.
    L"jpg", L"jpeg", L"jpe", L"jfif", L"png", L"webp", L"tif", L"tiff",
};

bool SetValue(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value)
{
    HKEY h;
    if (RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS) return false;
    const LSTATUS s = RegSetValueExW(h, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
        DWORD((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(h);
    return s == ERROR_SUCCESS;
}

std::wstring GetValue(HKEY root, const std::wstring& key, const wchar_t* name = nullptr)
{
    wchar_t buf[512];
    DWORD size = sizeof(buf);
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return {};
    return buf;
}

void DeleteValue(HKEY root, const std::wstring& key, const wchar_t* name)
{
    HKEY h;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_WRITE, &h) != ERROR_SUCCESS) return;
    RegDeleteValueW(h, name);
    RegCloseKey(h);
}

bool IsOurs(const std::wstring& clsid) { return _wcsicmp(clsid.c_str(), kClsidText) == 0; }

std::wstring Assoc(ASSOCSTR what, const std::wstring& ext, const wchar_t* extra)
{
    wchar_t buf[512];
    DWORD n = DWORD(std::size(buf));
    if (FAILED(AssocQueryStringW(ASSOCF_NONE, what, (L"." + ext).c_str(), extra, buf, &n))) return {};
    return buf;
}

// The thumbnail handler Explorer resolves for the extension (default app's ProgID, extension key,
// SystemFileAssociations, ...), and whether the default app is Deneb (UserChoice included).
std::wstring EffectiveHandler(const std::wstring& ext) { return Assoc(ASSOCSTR_SHELLEXTENSION, ext, kThumbIid); }
bool DenebIsDefault(const std::wstring& ext) { return _wcsicmp(Assoc(ASSOCSTR_PROGID, ext, nullptr).c_str(), kProgId) == 0; }

// Another program's thumbnail handler registered for this extension (machine-wide, per user or Windows' own).
bool OtherHandler(const std::wstring& ext)
{
    for (const std::wstring& k : {L"." + ext + L"\\" + kThumbShellEx, L"SystemFileAssociations\\." + ext + L"\\" + kThumbShellEx}) {
        const std::wstring v = GetValue(HKEY_CLASSES_ROOT, k);
        if (!v.empty() && !IsOurs(v)) return true;
    }
    return false;
}

enum class Outcome { Registered, TookOver, Kept, Failed };

// Registers Deneb for one extension: where no other handler exists, or where Deneb is the user's default
// app (then Deneb's thumbnails win, e.g. over a Windows handler whose codec is not installed). A per-user
// value of another program is saved first so unregistering can put it back.
Outcome RegisterExtension(const std::wstring& ext)
{
    const std::wstring key = L"Software\\Classes\\." + ext;
    const std::wstring effective = EffectiveHandler(ext);
    if (IsOurs(effective)) return Outcome::Registered;
    const bool other = !effective.empty() || OtherHandler(ext);
    if (other && !DenebIsDefault(ext)) return Outcome::Kept;
    const std::wstring mine = GetValue(HKEY_CURRENT_USER, key + L"\\" + kThumbShellEx);
    if (!mine.empty() && !IsOurs(mine)) SetValue(HKEY_CURRENT_USER, kPreviousKey, (L"." + ext).c_str(), mine);
    if (!SetValue(HKEY_CURRENT_USER, key + L"\\" + kThumbShellEx, nullptr, kClsidText)) return Outcome::Failed;
    if (ext != L"gz" && GetValue(HKEY_CLASSES_ROOT, L"." + ext, L"PerceivedType").empty())
        SetValue(HKEY_CURRENT_USER, key, L"PerceivedType", L"image");
    return other ? Outcome::TookOver : Outcome::Registered;
}

std::wstring Clsid() { return std::wstring(L"Software\\Classes\\CLSID\\") + kClsidText; }
}

bool RegisterThumbnailProvider(const std::wstring& dllPath, std::wstring& report)
{
    bool ok = SetValue(HKEY_CURRENT_USER, Clsid(), nullptr, L"Deneb thumbnail provider") &&
              SetValue(HKEY_CURRENT_USER, Clsid() + L"\\InprocServer32", nullptr, dllPath) &&
              SetValue(HKEY_CURRENT_USER, Clsid() + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
    std::wstring done, tookOver, kept;
    for (const wchar_t* e : kExtensions) {
        const std::wstring ext = e;
        switch (RegisterExtension(ext)) {
        case Outcome::Registered: done += L" ." + ext; break;
        case Outcome::TookOver: done += L" ." + ext; tookOver += L" ." + ext; break;
        case Outcome::Kept: kept += L" ." + ext; break;
        case Outcome::Failed: ok = false; break;
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    report = L"Explorer thumbnails:" + done;
    if (!tookOver.empty()) report += L"\n(Deneb is the default app, so it now makes the thumbnails for:" + tookOver + L")";
    if (!kept.empty()) report += L"\n(kept another program's thumbnails for:" + kept + L")";
    return ok;
}

bool RefreshThumbnailProvider()
{
    // Only where the installer set thumbnails up and the handler is still there.
    const std::wstring dll = GetValue(HKEY_CURRENT_USER, Clsid() + L"\\InprocServer32");
    if (dll.empty() || GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    bool changed = false;
    for (const wchar_t* e : kExtensions) {
        const std::wstring ext = e;
        if (!DenebIsDefault(ext) || IsOurs(EffectiveHandler(ext))) continue;
        const Outcome o = RegisterExtension(ext);
        changed |= o == Outcome::Registered || o == Outcome::TookOver;
    }
    if (changed) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return changed;
}

void UnregisterThumbnailProvider()
{
    for (const wchar_t* e : kExtensions) {
        const std::wstring key = std::wstring(L"Software\\Classes\\.") + e;
        const std::wstring dotExt = std::wstring(L".") + e;
        if (IsOurs(GetValue(HKEY_CURRENT_USER, key + L"\\" + kThumbShellEx))) {
            RegDeleteTreeW(HKEY_CURRENT_USER, (key + L"\\" + kThumbShellEx).c_str());
            const std::wstring previous = GetValue(HKEY_CURRENT_USER, kPreviousKey, dotExt.c_str());
            if (!previous.empty()) SetValue(HKEY_CURRENT_USER, key + L"\\" + kThumbShellEx, nullptr, previous);
        }
        DeleteValue(HKEY_CURRENT_USER, kPreviousKey, dotExt.c_str());
        if (GetValue(HKEY_CURRENT_USER, key, L"PerceivedType") == L"image" && std::wstring(e) != L"gz")
            DeleteValue(HKEY_CURRENT_USER, key, L"PerceivedType");
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, kPreviousKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, Clsid().c_str());
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

} // namespace deneb
