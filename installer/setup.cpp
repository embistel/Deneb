// DenebSetup.exe - per-user installer / uninstaller (no administrator rights; only the Explorer badge, which it
// offers after an interactive install, asks for them: Deneb.exe --explorer-badge).
// The files to install are this executable's resource "PAYLOAD", zstd-compressed (see pack.cpp).
//
//   DenebSetup.exe                 interactive install
//   DenebSetup.exe /S              silent install: with file associations the first time, over an installed Deneb with
//                                  what was chosen then (associations, .gz, AI upscaling, the desktop shortcut)
//   DenebSetup.exe /S /noassoc     silent install without file associations (/assoc: with them)
//   DenebSetup.exe /S /nogz        silent install, but leave the .gz double-click alone (/gz: take it)
//   DenebSetup.exe /S /upscale     silent install with AI upscaling, the part left out by default (/noupscale: without it;
//                                  neither: as it is installed now, so without it the first time)
//   DenebSetup.exe /uninstall [/S] remove Deneb
// One of those files is Uninstall.exe (uninstall.cpp), which "Apps & features" runs.
#include <windows.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <zstd.h>

#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "../src/cpucheck.h"
#include "common.h"

namespace {
const wchar_t* kUninstaller = L"Uninstall.exe";

struct Payload {
    std::wstring version;
    struct File {
        std::wstring name;
        size_t offset, size;
    };
    std::vector<File> files;
    std::vector<uint8_t> data;
};

std::wstring Widen(const std::string& s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

bool ReadPayload(Payload& pl, std::wstring& err)
{
    HRSRC res = FindResourceW(nullptr, L"PAYLOAD", RT_RCDATA);
    HGLOBAL loaded = res ? LoadResource(nullptr, res) : nullptr;
    const void* packed = loaded ? LockResource(loaded) : nullptr;
    const size_t len = packed ? SizeofResource(nullptr, res) : 0;
    if (!len) { err = L"this installer has no payload (build it with deneb-pack)"; return false; }
    const unsigned long long raw = ZSTD_getFrameContentSize(packed, len);
    if (raw == ZSTD_CONTENTSIZE_ERROR || raw == ZSTD_CONTENTSIZE_UNKNOWN) { err = L"corrupt payload"; return false; }
    pl.data.resize(size_t(raw));
    if (ZSTD_isError(ZSTD_decompress(pl.data.data(), pl.data.size(), packed, len))) { err = L"corrupt payload"; return false; }
    // Layout: u16 versionLen, version, u32 count, then per file: u16 nameLen, name (UTF-8), u64 size, bytes.
    size_t p = 0;
    auto need = [&](size_t n) { return p + n <= pl.data.size(); };
    if (!need(2)) { err = L"corrupt payload"; return false; }
    uint16_t vl;
    std::memcpy(&vl, &pl.data[p], 2); p += 2;
    if (!need(vl)) { err = L"corrupt payload"; return false; }
    pl.version = Widen(std::string(reinterpret_cast<const char*>(&pl.data[p]), vl)); p += vl;
    uint32_t count;
    if (!need(4)) { err = L"corrupt payload"; return false; }
    std::memcpy(&count, &pl.data[p], 4); p += 4;
    for (uint32_t i = 0; i < count; ++i) {
        uint16_t nl;
        uint64_t fs;
        if (!need(2)) { err = L"corrupt payload"; return false; }
        std::memcpy(&nl, &pl.data[p], 2); p += 2;
        if (!need(nl + 8)) { err = L"corrupt payload"; return false; }
        std::wstring name = Widen(std::string(reinterpret_cast<const char*>(&pl.data[p]), nl)); p += nl;
        std::memcpy(&fs, &pl.data[p], 8); p += 8;
        if (!need(size_t(fs))) { err = L"corrupt payload"; return false; }
        pl.files.push_back({name, p, size_t(fs)});
        p += size_t(fs);
    }
    return true;
}

// AI upscaling is a part of its own, which the user asks for: DenebUpscale.dll and the licence of the network in it. Deneb
// shows nothing of it when that DLL is not beside it (UpscalerInstalled, src/settings.cpp).
const wchar_t* const kUpscaleLicense = L"DenebUpscale-LICENSE.txt";
bool OfUpscaling(const std::wstring& name) { return _wcsnicmp(name.c_str(), L"DenebUpscale", 12) == 0; }
bool UpscalingInstalled() { return GetFileAttributesW((InstallDir() + L"\\DenebUpscale.dll").c_str()) != INVALID_FILE_ATTRIBUTES; }

// What an installed Deneb was given, for a silent install over it (an update by script asks nothing, and must not undo the
// user's answers). "Install only" is kept in the uninstall key since 1.8.1; before that, and when every type was taken off
// Deneb since, its class is missing.
const wchar_t* const kAssociateValue = L"Associate";
bool DenebInstalled() { return GetFileAttributesW((InstallDir() + L"\\Deneb.exe").c_str()) != INVALID_FILE_ATTRIBUTES; }
bool AssociatedNow()
{
    DWORD chosen = 1, n = sizeof(chosen);
    if (RegGetValueW(HKEY_CURRENT_USER, kUninstallKey, kAssociateValue, RRF_RT_REG_DWORD, nullptr, &chosen, &n) == ERROR_SUCCESS && !chosen) return false;
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\Deneb.Image", 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    RegCloseKey(k);
    return true;
}
bool GzOpensDeneb()
{
    wchar_t prog[64] = {};
    DWORD n = sizeof(prog);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Classes\\.gz", nullptr, RRF_RT_REG_SZ, nullptr, prog, &n) == ERROR_SUCCESS &&
        !_wcsicmp(prog, L"Deneb.Image");
}

// A running program cannot be deleted, but it can be renamed: moved aside as *.old<tick>, which the next install
// deletes (deleting on reboot needs administrator rights).
void RemoveFile(const std::wstring& path)
{
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES || DeleteFileW(path.c_str())) return;
    std::wstring old = path + L".old" + std::to_wstring(GetTickCount64());
    if (MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}

// Camera RAW extensions whose default app is another program's (Windows lets only the user change that), as
// ".cr2 .nef ...", with that program's name; empty when Deneb has them or no program does.
std::wstring RawTypesOwnedElsewhere(std::wstring& owner)
{
    static const wchar_t* const kRaw[] = {L"cr2", L"cr3", L"nef", L"arw", L"dng", L"rw2", L"raf", L"orf", L"pef", L"srw"};
    std::wstring list;
    for (const wchar_t* e : kRaw) {
        const std::wstring ext = std::wstring(L".") + e;
        wchar_t buf[512];
        DWORD n = DWORD(std::size(buf));
        if (FAILED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_PROGID, ext.c_str(), nullptr, buf, &n)) ||
            _wcsicmp(buf, L"Deneb.Image") == 0)
            continue;
        list += (list.empty() ? L"" : L" ") + ext;
        n = DWORD(std::size(buf));
        if (owner.empty() && SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_FRIENDLYAPPNAME, ext.c_str(), nullptr, buf, &n)))
            owner = buf;
    }
    return list;
}

bool WriteFileReplacing(const std::wstring& path, const uint8_t* data, size_t size, std::wstring& err)
{
    RemoveFile(path);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = L"cannot write " + path; return false; }
    DWORD put = 0;
    size_t done = 0;
    bool ok = true;
    while (done < size && ok) {
        ok = WriteFile(h, data + done, DWORD(std::min<size_t>(size - done, 1u << 30)), &put, nullptr) && put;
        done += put;
    }
    CloseHandle(h);
    if (!ok) err = L"write failed: " + path;
    return ok;
}

bool MakeShortcut(const std::wstring& link, const std::wstring& target, const std::wstring& dir)
{
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) return false;
    sl->SetPath(target.c_str());
    sl->SetWorkingDirectory(dir.c_str());
    sl->SetDescription(L"Deneb image viewer");
    sl->SetIconLocation(target.c_str(), 0);
    IPersistFile* pf = nullptr;
    bool ok = SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf))) && SUCCEEDED(pf->Save(link.c_str(), TRUE));
    if (pf) pf->Release();
    sl->Release();
    return ok;
}

void SetRegString(HKEY key, const wchar_t* name, const std::wstring& v)
{
    RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(v.c_str()), DWORD((v.size() + 1) * sizeof(wchar_t)));
}

enum class Associate { Yes, No, Keep };  // Keep: neither registered nor taken off, as they are

bool Install(const Payload& pl, Associate associate, bool gzDefault, bool upscaling, std::wstring& err)
{
    const std::wstring dir = InstallDir();
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    EndThumbnailHosts(dir);  // the thumbnail DLL free, and an older one renamed aside by an earlier upgrade
    // Files that were in use during an earlier upgrade were renamed to *.old<tick>; "delete on reboot"
    // needs admin rights, so remove whatever is no longer in use now.
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW((dir + L"\\*.old*").c_str(), &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    uint64_t total = 0;
    for (const auto& f : pl.files) {
        std::wstring target = dir + L"\\" + f.name;
        if (OfUpscaling(f.name) && !upscaling) {
            RemoveFile(target);  // (of an install that had it)
            continue;
        }
        const size_t slash = target.find_last_of(L'\\');
        SHCreateDirectoryExW(nullptr, target.substr(0, slash).c_str(), nullptr);
        if (!WriteFileReplacing(target, pl.data.data() + f.offset, f.size, err)) return false;
        total += f.size;
    }
    EndThumbnailHosts(dir);  // one that loaded the old DLL again meanwhile
    // Before 1.4.0 a whole copy of the installer stayed here as DenebSetup.exe, which looked like a leftover.
    const std::wstring uninstaller = dir + L"\\" + kUninstaller;
    RemoveFile(dir + L"\\DenebSetup.exe");
    const std::wstring exe = dir + L"\\Deneb.exe";
    MakeShortcut(StartMenuLink(), exe, dir);

    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstallKey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        SetRegString(k, L"DisplayName", L"Deneb image viewer");
        SetRegString(k, L"DisplayVersion", pl.version);
        SetRegString(k, L"Publisher", L"Luciora");
        SetRegString(k, L"DisplayIcon", exe + L",0");
        SetRegString(k, L"InstallLocation", dir);
        SetRegString(k, L"URLInfoAbout", L"https://github.com/embistel/Deneb");
        SetRegString(k, L"UninstallString", L"\"" + uninstaller + L"\" /uninstall");
        SetRegString(k, L"QuietUninstallString", L"\"" + uninstaller + L"\" /uninstall /S");
        DWORD one = 1, kb = DWORD(total / 1024);
        RegSetValueExW(k, L"NoModify", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), 4);
        RegSetValueExW(k, L"NoRepair", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), 4);
        RegSetValueExW(k, L"EstimatedSize", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&kb), 4);
        const DWORD chosen = associate == Associate::Yes;
        RegSetValueExW(k, kAssociateValue, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&chosen), 4);
        RegCloseKey(k);
    }
    if (associate == Associate::Yes) RunAndWait(exe, gzDefault ? L"--register --gz --quiet" : L"--register --quiet");
    else if (associate == Associate::No) RunAndWait(exe, L"--unregister --quiet");
    RunAndWait(exe, L"--register-thumbnails --quiet");  // Explorer thumbnails in either mode
    return true;
}

// The links of the install dialog: the licence of the upscaling network, which is in the payload, and its project's page.
HRESULT CALLBACK OnInstallDialog(HWND hwnd, UINT msg, WPARAM, LPARAM lp, LONG_PTR payload)
{
    if (msg != TDN_HYPERLINK_CLICKED) return S_OK;
    std::wstring open = reinterpret_cast<const wchar_t*>(lp);
    if (open == L"license") {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        open = std::wstring(tmp) + kUpscaleLicense;
        const Payload& pl = *reinterpret_cast<const Payload*>(payload);
        std::wstring err;
        for (const auto& f : pl.files)
            if (f.name == kUpscaleLicense && !WriteFileReplacing(open, pl.data.data() + f.offset, f.size, err)) return S_OK;
    }
    ShellExecuteW(hwnd, L"open", open.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return S_OK;
}

}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool silent = false, uninstall = false, assoc = false, noassoc = false, gz = false, nogz = false, upscaling = UpscalingInstalled();
    for (int i = 1; i < argc; ++i) {
        if (!lstrcmpiW(argv[i], L"/S") || !lstrcmpiW(argv[i], L"/silent")) silent = true;
        if (!lstrcmpiW(argv[i], L"/uninstall")) uninstall = true;
        if (!lstrcmpiW(argv[i], L"/assoc")) assoc = true;
        if (!lstrcmpiW(argv[i], L"/noassoc")) noassoc = true;
        if (!lstrcmpiW(argv[i], L"/gz")) gz = true;
        if (!lstrcmpiW(argv[i], L"/nogz")) nogz = true;
        if (!lstrcmpiW(argv[i], L"/upscale")) upscaling = true;
        if (!lstrcmpiW(argv[i], L"/noupscale")) upscaling = false;
    }
    LocalFree(argv);
    if (uninstall) return Uninstall(silent) ? 0 : 1;

    Payload pl;
    std::wstring err;
    if (!ReadPayload(pl, err)) {
        if (!silent) MessageBoxW(nullptr, err.c_str(), kTitle, MB_ICONERROR);
        return 2;
    }
    // Deneb is compiled for AVX2 (src/cpucheck.h): on a CPU without it, nothing is installed. (Not before an
    // uninstall above: what is there can always be removed.)
    if (!deneb::CpuHasAvx2()) {
        if (!silent) MessageBoxW(nullptr, deneb::kNeedsAvx2, kTitle, MB_ICONERROR);
        return 4;
    }
    const bool update = DenebInstalled();
    Associate associate = noassoc ? Associate::No : assoc || !update || AssociatedNow() ? Associate::Yes : Associate::Keep;
    bool gzDefault = !nogz && (gz || !update || GzOpensDeneb());
    if (!silent) {
        const std::wstring dir = InstallDir();
        const std::wstring main = L"Install Deneb " + pl.version;
        const std::wstring content =
            L"Fast GPU image viewer for Luciora: JPH (HTJ2K), JP2/J2K, JPEG XL, AVIF, HEIC, WebP, JPEG, PNG, TIFF, "
            L"EXR, QOI, JPEG-LS, camera RAW, .gz and more. Adds Explorer thumbnails for .jph, .jp2, .jxl, .avif, .heic, .exr, .qoi, "
            L".bmp.gz, camera RAW (.cr2 .nef .arw .dng ...), ...\n\n"
            L"Installs for the current user into\n" + dir + L"\n(no administrator rights needed).";
        TASKDIALOG_BUTTON buttons[] = {
            {100, L"Install and associate image files\nDeneb becomes the viewer for .jph .j2c .jp2 .jxl, camera RAW and other types no app has "
                  L"claimed yet, and is added to \"Open with\" for the rest (.jpg, .png, ...)."},
            {101, L"Install only\nNo file associations; use \"Open with\" or drag files onto Deneb."},
        };
        TASKDIALOGCONFIG tc{sizeof(tc)};
        tc.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
        tc.dwCommonButtons = TDCBF_CANCEL_BUTTON;
        tc.pszWindowTitle = kTitle;
        tc.hMainIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
        tc.dwFlags |= TDF_USE_HICON_MAIN;
        tc.pszMainInstruction = main.c_str();
        tc.pszContent = content.c_str();
        tc.pButtons = buttons;
        tc.cButtons = 2;
        TASKDIALOG_BUTTON radios[] = {
            {200, L"Double-clicking .gz files (e.g. frame.bmp.gz) opens Deneb, if no other program owns .gz"},
            {201, L"Leave .gz double-click alone (right-click > \"Open with Deneb\" is still added)"},
        };
        tc.pRadioButtons = radios;
        tc.cRadioButtons = 2;
        tc.nDefaultRadioButton = 200;
        // AI upscaling, unticked unless it is installed: whose network it is, and under which licence, below.
        size_t bytes = 0;
        for (const auto& f : pl.files) bytes += OfUpscaling(f.name) ? f.size : 0;
        wchar_t offer[256];
        swprintf(offer, std::size(offer), L"Also install AI upscaling (%.1f MB): zoomed in from 150 %% up, a neural network draws the image finer, and files are made larger with it. "
            L"For a PC with a fast graphics card.", double(bytes) / 1048576);
        if (bytes) {
            tc.pszVerificationText = offer;
            tc.pszFooterIcon = TD_INFORMATION_ICON;
            tc.pszFooter = L"AI upscaling is optional: left out, Deneb installs and shows nothing of it. It is WinkyUpscaler 2 (models Fast and Detailed), "
                L"changed for Deneb. Copyright 2026 Luca Castelli (zyromay / Winky). "
                L"<a href=\"license\">Apache License 2.0</a>   <a href=\"https://github.com/zyromay/WinkyUpscaler-2\">Project page</a>";
            tc.dwFlags |= TDF_ENABLE_HYPERLINKS | (upscaling ? TDF_VERIFICATION_FLAG_CHECKED : 0);
            tc.pfCallback = OnInstallDialog;
            tc.lpCallbackData = reinterpret_cast<LONG_PTR>(&pl);
        }
        int button = 0;
        BOOL verify = FALSE;
        int radio = 200;
        if (FAILED(TaskDialogIndirect(&tc, &button, &radio, &verify)) || (button != 100 && button != 101)) return 1;
        associate = button == 100 ? Associate::Yes : Associate::No;
        gzDefault = radio == 200;
        upscaling = verify != FALSE;
    }
    const bool hadDesktop = GetFileAttributesW(DesktopLink().c_str()) != INVALID_FILE_ATTRIBUTES;
    if (!Install(pl, associate, gzDefault, upscaling, err)) {
        if (!silent) MessageBoxW(nullptr, (L"Installation failed: " + err).c_str(), kTitle, MB_ICONERROR);
        return 3;
    }
    bool badgeNow = false;
    if (!silent && !ExplorerBadgeOn()) {
        const int answer = MessageBoxW(nullptr,
            L"Show a badge on images in Explorer?\n\n"
            L"The info sign on images with EXIF, with a + when they have point tags, in every view (small icons and "
            L"Details too).\n\n"
            L"Windows asks for administrator rights for it, once. Settings > Files & saving in Deneb turns it off.",
            kTitle, MB_YESNO | MB_ICONQUESTION);
        if (answer == IDYES) badgeNow = RunAndWait(InstallDir() + L"\\Deneb.exe", L"--explorer-badge on --quiet", 600000) == 0;
    }
    if (!silent) {
        std::wstring msg = L"Deneb " + pl.version + L" is installed" + (upscaling ? L", with AI upscaling (U, zoomed in)" : L"") + L". Start menu: Deneb.";
        if (badgeNow) msg += L"\n\nExplorer shows the badge once it restarts: sign out and in, or restart Windows.";
        if (associate == Associate::Yes)
            msg += L"\n\nFor types another app already owns (.jpg, .png, ...): right-click a file > Open with > "
                   L"Choose another app > Deneb > Always.";
        msg += L"\n\nOpen Deneb now?";
        TASKDIALOGCONFIG tc{sizeof(tc)};
        tc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | (hadDesktop ? TDF_VERIFICATION_FLAG_CHECKED : 0);
        tc.dwCommonButtons = TDCBF_YES_BUTTON | TDCBF_NO_BUTTON;
        tc.pszWindowTitle = kTitle;
        tc.pszMainIcon = TD_INFORMATION_ICON;
        tc.pszContent = msg.c_str();
        tc.pszVerificationText = L"Create a desktop shortcut";
        int button = 0;
        BOOL desktop = FALSE;
        TaskDialogIndirect(&tc, &button, nullptr, &desktop);
        const std::wstring exe = InstallDir() + L"\\Deneb.exe";
        if (desktop) MakeShortcut(DesktopLink(), exe, InstallDir());
        else DeleteFileW(DesktopLink().c_str());
        if (button == IDYES) {
            ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        // Camera RAW another program opens: Windows lets only the user give those types to Deneb, in its Default apps
        // (where --register lists Deneb with every type it opens).
        std::wstring owner;
        const std::wstring raw = associate == Associate::Yes ? RawTypesOwnedElsewhere(owner) : std::wstring();
        if (!raw.empty()) {
            const std::wstring ask = L"Camera RAW files (" + raw + L") open in " + (owner.empty() ? L"another app" : owner) +
                L".\n\nWindows lets only you change that. Open Windows' Default apps to choose Deneb for them?\n\n"
                L"There: Choose default apps by file type, or Set defaults by app > Deneb > Manage.";
            if (MessageBoxW(nullptr, ask.c_str(), kTitle, MB_YESNO | MB_ICONQUESTION) == IDYES)
                ShellExecuteW(nullptr, L"open", L"ms-settings:defaultapps", nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
    return 0;
}
