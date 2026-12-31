#include "thumb/thumbreg.h"

#include <shlobj.h>
#include <shlwapi.h>

#include <algorithm>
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
    L"pgm", L"ppm", L"pbm", L"pnm", L"pam", L"jls", L"tga", L"psd", L"svg", L"svgz", L"fit", L"fits", L"fts", L"fz", L"gz",
    L"dcm", L"dicom", L"cbz", L"cbr", L"cb7", L"cbt", L"ora",
    // Windows' own handler for these needs a codec from the Store (AV1 / HEVC Video Extension), often not installed
    L"avif", L"avifs", L"heic", L"heif", L"hif",
    L"dng", L"cr2", L"cr3", L"crw", L"nef", L"nrw", L"arw", L"srf", L"sr2",
    L"orf", L"ori", L"rw2", L"rwl", L"raf", L"pef", L"ptx", L"srw",
    L"iiq", L"cap", L"3fr", L"fff", L"mrw", L"mdc", L"x3f",
    L"mef", L"mos", L"erf", L"dcr", L"kdc", L"k25", L"sti", L"bay", L"ari",
};
// JPEG, PNG, JPEG XR: Deneb takes these over from the handler Explorer has for them (Windows' own), recorded as their
// delegate (kDelegateKey), and passes each file on to it: Deneb makes the thumbnail only when the delegate cannot, as
// for 65501..65535 px a side (libjpeg's limit, Windows' with it), 12-bit or lossless JPEG, or when the file is HDR
// (a PQ / HLG PNG, a float JPEG XR: Windows shows their raw signal), tone-mapped.
const wchar_t* kWrapped[] = {L"jpg", L"jpeg", L"jpe", L"jfif", L"png", L"jxr", L"wdp", L"hdp"};
const wchar_t* kDelegateKey = L"Software\\Deneb\\ThumbnailDelegate";
// Deneb made these in 1.5.15 (to draw a badge in): Windows' own again, the badge now an overlay. (PNG came back as
// a wrapped type.)
const wchar_t* kRetired[] = {L"webp", L"tif", L"tiff"};
// The badge's icon overlays: their class and their name among Explorer's overlay identifiers.
struct OverlayReg {
    const wchar_t* clsid;
    const wchar_t* name;
};
const OverlayReg kOverlays[] = {
    {L"{597D1E3E-D0EA-4AAF-9087-FB8C8861EEEA}", L"DenebInfo"},
    {L"{2CD95E88-FD27-4F83-BF86-8DB767115611}", L"DenebInfoPlus"},
};
const wchar_t* kOverlayIds = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\ShellIconOverlayIdentifiers";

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

// Takes Deneb's handler off an extension: the per-user handler it replaced back, the perceived type it set gone.
void RemoveExtension(const std::wstring& ext)
{
    const std::wstring key = L"Software\\Classes\\." + ext;
    const std::wstring dotExt = L"." + ext;
    if (IsOurs(GetValue(HKEY_CURRENT_USER, key + L"\\" + kThumbShellEx))) {
        RegDeleteTreeW(HKEY_CURRENT_USER, (key + L"\\" + kThumbShellEx).c_str());
        const std::wstring previous = GetValue(HKEY_CURRENT_USER, kPreviousKey, dotExt.c_str());
        if (!previous.empty()) SetValue(HKEY_CURRENT_USER, key + L"\\" + kThumbShellEx, nullptr, previous);
    }
    DeleteValue(HKEY_CURRENT_USER, kPreviousKey, dotExt.c_str());
    DeleteValue(HKEY_CURRENT_USER, kDelegateKey, dotExt.c_str());
    if (GetValue(HKEY_CURRENT_USER, key, L"PerceivedType") == L"image" && ext != L"gz")
        DeleteValue(HKEY_CURRENT_USER, key, L"PerceivedType");
}

// Takes a JPEG, PNG or JPEG XR extension over (kWrapped): Deneb's registration of it taken off first (1.5.15's, or an earlier one of
// this kind), the handler Explorer then resolves is recorded as the delegate, and Deneb's handler goes in at the
// extension's own key. Kept when a handler above that key (the default app's ProgID) would still win.
Outcome WrapExtension(const std::wstring& ext)
{
    RemoveExtension(ext);
    const std::wstring key = L"Software\\Classes\\." + ext;
    const std::wstring dotExt = L"." + ext;
    const std::wstring effective = EffectiveHandler(ext);
    const std::wstring mine = GetValue(HKEY_CURRENT_USER, key + L"\\" + kThumbShellEx);
    if (!mine.empty()) SetValue(HKEY_CURRENT_USER, kPreviousKey, dotExt.c_str(), mine);
    if (!effective.empty() && !IsOurs(effective) && !SetValue(HKEY_CURRENT_USER, kDelegateKey, dotExt.c_str(), effective)) return Outcome::Failed;
    if (!SetValue(HKEY_CURRENT_USER, key + L"\\" + kThumbShellEx, nullptr, kClsidText)) return Outcome::Failed;
    if (!IsOurs(EffectiveHandler(ext))) {
        RemoveExtension(ext);
        return Outcome::Kept;
    }
    return Outcome::Registered;
}

// The overlays' classes, per user as the thumbnail provider's: for deneb-cli and other programs' file dialogs.
// Explorer itself creates them from HKLM only, where SetExplorerBadge puts them with their identifiers.
bool RegisterOverlays(const std::wstring& dllPath)
{
    bool ok = true;
    for (const OverlayReg& o : kOverlays) {
        const std::wstring c = std::wstring(L"Software\\Classes\\CLSID\\") + o.clsid;
        ok = SetValue(HKEY_CURRENT_USER, c, nullptr, std::wstring(L"Deneb badge: ") + o.name) &&
             SetValue(HKEY_CURRENT_USER, c + L"\\InprocServer32", nullptr, dllPath) &&
             SetValue(HKEY_CURRENT_USER, c + L"\\InprocServer32", L"ThreadingModel", L"Apartment") && ok;
        RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(kOverlayIds) + L"\\" + o.name).c_str());  // never read there
    }
    return ok;
}

void UnregisterOverlays()
{
    for (const OverlayReg& o : kOverlays) {
        RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(kOverlayIds) + L"\\" + o.name).c_str());
        RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(L"Software\\Classes\\CLSID\\") + o.clsid).c_str());
    }
}
}

namespace {
std::wstring MachineClass(const OverlayReg& o) { return std::wstring(L"Software\\Classes\\CLSID\\") + o.clsid; }

std::wstring MachineValue(const std::wstring& key, const wchar_t* name = nullptr)
{
    wchar_t buf[MAX_PATH * 2];
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, buf, &size) != ERROR_SUCCESS)
        return {};
    return buf;
}

LSTATUS SetMachineValue(const std::wstring& key, const wchar_t* name, const std::wstring& value)
{
    HKEY h;
    LSTATUS s = RegCreateKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &h, nullptr);
    if (s != ERROR_SUCCESS) return s;
    s = RegSetValueExW(h, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), DWORD((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(h);
    return s;
}

LSTATUS DeleteMachineTree(const std::wstring& key)
{
    HKEY h;
    LSTATUS s = RegOpenKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, &h);
    if (s == ERROR_FILE_NOT_FOUND) return ERROR_SUCCESS;
    if (s != ERROR_SUCCESS) return s;
    s = RegDeleteTreeW(h, nullptr);
    RegCloseKey(h);
    if (s == ERROR_SUCCESS) s = RegDeleteKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), KEY_WOW64_64KEY, 0);
    return s == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : s;
}
}  // namespace

bool ExplorerBadgeOn()
{
    for (const OverlayReg& o : kOverlays) {
        if (_wcsicmp(MachineValue(std::wstring(kOverlayIds) + L"\\" + o.name).c_str(), o.clsid) != 0) return false;
        if (MachineValue(MachineClass(o) + L"\\InprocServer32").empty()) return false;
    }
    return true;
}

long SetExplorerBadge(bool on, const std::wstring& dllPath)
{
    for (const OverlayReg& o : kOverlays) {
        const std::wstring id = std::wstring(kOverlayIds) + L"\\" + o.name;
        LSTATUS s = ERROR_SUCCESS;
        if (on) {
            if (s == ERROR_SUCCESS) s = SetMachineValue(MachineClass(o), nullptr, std::wstring(L"Deneb badge: ") + o.name);
            if (s == ERROR_SUCCESS) s = SetMachineValue(MachineClass(o) + L"\\InprocServer32", nullptr, dllPath);
            if (s == ERROR_SUCCESS) s = SetMachineValue(MachineClass(o) + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
            if (s == ERROR_SUCCESS) s = SetMachineValue(id, nullptr, o.clsid);
        } else {
            s = DeleteMachineTree(id);
            if (s == ERROR_SUCCESS) s = DeleteMachineTree(MachineClass(o));
        }
        if (s != ERROR_SUCCESS) return s;
    }
    return ERROR_SUCCESS;
}

bool RegisterThumbnailProvider(const std::wstring& dllPath, std::wstring& report)
{
    bool ok = SetValue(HKEY_CURRENT_USER, Clsid(), nullptr, L"Deneb thumbnail provider") &&
              SetValue(HKEY_CURRENT_USER, Clsid() + L"\\InprocServer32", nullptr, dllPath) &&
              SetValue(HKEY_CURRENT_USER, Clsid() + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
    for (const wchar_t* e : kRetired) RemoveExtension(e);
    ok = RegisterOverlays(dllPath) && ok;
    std::wstring done, tookOver, kept, wrapped;
    for (const wchar_t* e : kWrapped) {
        switch (WrapExtension(e)) {
        case Outcome::Registered: wrapped += std::wstring(L" .") + e; break;
        case Outcome::Kept: kept += std::wstring(L" .") + e; break;
        default: ok = false; break;
        }
    }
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
    if (!wrapped.empty()) report += L"\n(Windows makes the thumbnails, Deneb those Windows cannot, for:" + wrapped + L")";
    if (!tookOver.empty()) report += L"\n(Deneb is the default app, so it now makes the thumbnails for:" + tookOver + L")";
    if (!kept.empty()) report += L"\n(kept another program's thumbnails for:" + kept + L")";
    if (!ExplorerBadgeOn()) report += L"\nExplorer badge (EXIF, point tags): off (Deneb.exe --explorer-badge on)";
    return ok;
}

std::wstring ThumbnailDelegate(const std::wstring& ext)
{
    if (std::none_of(std::begin(kWrapped), std::end(kWrapped), [&](const wchar_t* e) { return _wcsicmp(e, ext.c_str()) == 0; }))
        return {};
    std::wstring d = GetValue(HKEY_CURRENT_USER, kDelegateKey, (L"." + ext).c_str());
    if (d.empty()) d = EffectiveHandler(ext);  // not taken over (deneb-cli dllthumb): the handler Explorer uses
    return IsOurs(d) ? std::wstring() : d;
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
    for (const wchar_t* e : kExtensions) RemoveExtension(e);
    for (const wchar_t* e : kRetired) RemoveExtension(e);
    for (const wchar_t* e : kWrapped) RemoveExtension(e);
    UnregisterOverlays();
    RegDeleteTreeW(HKEY_CURRENT_USER, kPreviousKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, kDelegateKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, Clsid().c_str());
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

} // namespace deneb
