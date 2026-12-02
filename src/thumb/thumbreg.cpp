#include "thumb/thumbreg.h"

#include <shlobj.h>

#include <vector>

namespace deneb {

namespace {
const wchar_t* kClsidText = L"{37717472-7288-4EBB-B3D9-4877A6374F0C}";
const wchar_t* kThumbShellEx = L"ShellEx\\{e357fccd-a995-4576-b01f-234630154e96}";  // IThumbnailProvider
const wchar_t* kExtensions[] = {
    L"jph", L"jhc", L"j2c", L"j2k", L"jpc", L"jp2", L"jpx", L"jpf", L"jxl", L"qoi", L"exr", L"hdr", L"pic", L"pfm",
    L"pgm", L"ppm", L"pbm", L"pnm", L"pam", L"jls", L"tga", L"psd", L"gz",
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

// Another program's thumbnail handler for this extension (machine-wide or per user), if any.
bool OtherHandler(const std::wstring& ext)
{
    for (const std::wstring& k : {L"." + ext + L"\\" + kThumbShellEx, L"SystemFileAssociations\\." + ext + L"\\" + kThumbShellEx}) {
        const std::wstring v = GetValue(HKEY_CLASSES_ROOT, k);
        if (!v.empty() && _wcsicmp(v.c_str(), kClsidText) != 0) return true;
    }
    return false;
}
}

bool RegisterThumbnailProvider(const std::wstring& dllPath, std::wstring& report)
{
    const std::wstring clsid = std::wstring(L"Software\\Classes\\CLSID\\") + kClsidText;
    bool ok = SetValue(HKEY_CURRENT_USER, clsid, nullptr, L"Deneb thumbnail provider") &&
              SetValue(HKEY_CURRENT_USER, clsid + L"\\InprocServer32", nullptr, dllPath) &&
              SetValue(HKEY_CURRENT_USER, clsid + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
    std::wstring done, skipped;
    for (const wchar_t* e : kExtensions) {
        const std::wstring ext = e;
        if (OtherHandler(ext)) { skipped += L" ." + ext; continue; }
        const std::wstring key = L"Software\\Classes\\." + ext;
        ok &= SetValue(HKEY_CURRENT_USER, key + L"\\" + kThumbShellEx, nullptr, kClsidText);
        if (ext != L"gz" && GetValue(HKEY_CLASSES_ROOT, L"." + ext, L"PerceivedType").empty())
            SetValue(HKEY_CURRENT_USER, key, L"PerceivedType", L"image");
        done += L" ." + ext;
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    report = L"Explorer thumbnails:" + done + (skipped.empty() ? L"" : L"\n(kept another program's thumbnails for:" + skipped + L")");
    return ok;
}

void UnregisterThumbnailProvider()
{
    for (const wchar_t* e : kExtensions) {
        const std::wstring key = std::wstring(L"Software\\Classes\\.") + e;
        if (_wcsicmp(GetValue(HKEY_CURRENT_USER, key + L"\\" + kThumbShellEx).c_str(), kClsidText) == 0)
            RegDeleteTreeW(HKEY_CURRENT_USER, (key + L"\\" + kThumbShellEx).c_str());
        if (GetValue(HKEY_CURRENT_USER, key, L"PerceivedType") == L"image" && std::wstring(e) != L"gz") {
            HKEY h;
            if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_WRITE, &h) == ERROR_SUCCESS) {
                RegDeleteValueW(h, L"PerceivedType");
                RegCloseKey(h);
            }
        }
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(L"Software\\Classes\\CLSID\\") + kClsidText).c_str());
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

} // namespace deneb
