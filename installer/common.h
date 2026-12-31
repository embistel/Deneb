#pragma once
// What the setup (setup.cpp) and the uninstaller (uninstall.cpp) share: where Deneb is installed, and taking it off again.
#include <windows.h>
#include <knownfolders.h>
#include <objbase.h>
#include <restartmanager.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <iterator>
#include <string>
#include <vector>

namespace {
const wchar_t* kTitle = L"Deneb Setup";
const wchar_t* kUninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Deneb";

std::wstring SelfPath()
{
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
    return std::wstring(buf, n);
}

std::wstring KnownFolder(REFKNOWNFOLDERID id)
{
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}

std::wstring InstallDir() { return KnownFolder(FOLDERID_UserProgramFiles) + L"\\Deneb"; }

// Explorer's EXIF / point-tag badge is on: its overlay identifiers are in HKLM (src/thumb/thumbreg.cpp).
bool ExplorerBadgeOn()
{
    const wchar_t* const names[] = {L"DenebInfo", L"DenebInfoPlus"};
    for (const wchar_t* n : names) {
        HKEY k;
        const std::wstring key = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\ShellIconOverlayIdentifiers\\") + n;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return false;
        RegCloseKey(k);
    }
    // and its classes there (Explorer creates overlays from HKLM's classes only); the first's stands for both
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Classes\\CLSID\\{597D1E3E-D0EA-4AAF-9087-FB8C8861EEEA}\\InprocServer32", 0,
            KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS)
        return false;
    RegCloseKey(k);
    return true;
}
bool InInstallDir(const std::wstring& path)
{
    const std::wstring dir = InstallDir() + L"\\";
    return path.size() > dir.size() && _wcsnicmp(path.c_str(), dir.c_str(), dir.size()) == 0;
}
std::wstring StartMenuLink() { return KnownFolder(FOLDERID_Programs) + L"\\Deneb.lnk"; }
std::wstring DesktopLink() { return KnownFolder(FOLDERID_Desktop) + L"\\Deneb.lnk"; }

// Explorer's thumbnail host (dllhost.exe) keeps the DenebThumb.dll it loaded for as long as it runs, days on end: an
// upgrade only renames that file aside (RemoveFile), and the host goes on making thumbnails with the old code (a new
// format's files then get Windows' own thumbnail, or none). Ended here, Explorer starts another on its next
// thumbnail, with the new DLL. Asked of Windows' Restart Manager, which knows the programs that hold a file: of those
// holding DenebThumb.dll (or one renamed aside), only a dllhost.exe is ended, and Explorer, which may have it for the
// badge, never; a thumbnail it was making is asked for again.
void EndThumbnailHosts(const std::wstring& dir)
{
    std::vector<std::wstring> files;
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW((dir + L"\\DenebThumb.dll*").c_str(), &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do files.push_back(dir + L"\\" + fd.cFileName);
    while (FindNextFileW(hf, &fd));
    FindClose(hf);
    std::vector<LPCWSTR> names;
    for (const auto& f : files) names.push_back(f.c_str());

    DWORD session = 0;
    wchar_t key[CCH_RM_SESSION_KEY + 1] = {};
    if (RmStartSession(&session, 0, key) != ERROR_SUCCESS) return;
    wchar_t windows[MAX_PATH] = {};
    GetWindowsDirectoryW(windows, MAX_PATH);
    bool ours = false, safe = RmRegisterResources(session, UINT(names.size()), names.data(), 0, nullptr, 0, nullptr) == ERROR_SUCCESS &&
        RmAddFilter(session, (std::wstring(windows) + L"\\explorer.exe").c_str(), nullptr, nullptr, RmNoShutdown) == ERROR_SUCCESS;
    std::vector<RM_PROCESS_INFO> held(16);
    UINT need = 0, count = UINT(held.size());
    DWORD reasons = 0, got = safe ? RmGetList(session, &need, &count, held.data(), &reasons) : ERROR_CANCELLED;
    if (got == ERROR_MORE_DATA) {
        held.resize(size_t(need) + 8);
        count = UINT(held.size());
        got = RmGetList(session, &need, &count, held.data(), &reasons);
    }
    for (UINT i = 0; got == ERROR_SUCCESS && i < count; ++i) {
        wchar_t path[MAX_PATH * 4] = {};
        DWORD n = DWORD(std::size(path));
        if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, held[i].Process.dwProcessId)) {
            QueryFullProcessImageNameW(p, 0, path, &n);
            CloseHandle(p);
        }
        if (_wcsicmp(PathFindFileNameW(path), L"dllhost.exe") == 0) ours = true;
        else if (RmAddFilter(session, nullptr, &held[i].Process, nullptr, RmNoShutdown) != ERROR_SUCCESS) safe = false;
    }
    if (ours && safe) RmShutdown(session, RmForceShutdown, nullptr);
    RmEndSession(session);
}

DWORD RunAndWait(const std::wstring& exe, const std::wstring& args, DWORD waitMs = 30000)
{
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return DWORD(-1);
    WaitForSingleObject(pi.hProcess, waitMs);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

void DeleteTree(const std::wstring& dir)
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            const std::wstring p = dir + L"\\" + name;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) DeleteTree(p);
            else if (!DeleteFileW(p.c_str())) MoveFileExW(p.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!RemoveDirectoryW(dir.c_str())) MoveFileExW(dir.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}

bool Uninstall(bool quiet)
{
    const std::wstring dir = InstallDir();
    const std::wstring exe = dir + L"\\Deneb.exe";
    // The uninstaller lives in the folder it deletes: run from a temporary copy.
    const std::wstring self = SelfPath();
    if (InInstallDir(self)) {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        const std::wstring copy = std::wstring(tmp) + L"DenebUninstall.exe";
        if (CopyFileW(self.c_str(), copy.c_str(), FALSE)) {
            std::wstring cmd = L"\"" + copy + L"\" /uninstall" + (quiet ? L" /S" : L"");
            STARTUPINFOW si{sizeof(si)};
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(copy.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                return true;
            }
        }
    }
    if (!quiet && MessageBoxW(nullptr, L"Remove Deneb and its file associations?", kTitle, MB_YESNO | MB_ICONQUESTION) != IDYES) return false;
    if (GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES) {
        // The badge's identifiers in HKLM (Windows asks for administrator rights). Left by a silent uninstall: with
        // the classes gone they find nothing, and Explorer passes over them.
        if (!quiet && ExplorerBadgeOn()) RunAndWait(exe, L"--explorer-badge off --quiet", 600000);  // the UAC prompt
        RunAndWait(exe, L"--unregister --quiet");
        RunAndWait(exe, L"--unregister-thumbnails --quiet");
    }
    EndThumbnailHosts(dir);  // so the thumbnail DLL can go with the folder
    DeleteFileW(StartMenuLink().c_str());
    DeleteFileW(DesktopLink().c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey);
    DeleteTree(dir);
    MoveFileExW(self.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    if (!quiet) MessageBoxW(nullptr, L"Deneb has been removed.", kTitle, MB_ICONINFORMATION);
    return true;
}
}
