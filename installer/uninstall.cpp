// Uninstall.exe - removes Deneb, for "Apps & features" and for a double-click in the install folder. The setup installs it
// with the other files.
//
//   Uninstall.exe        asks, then removes Deneb
//   Uninstall.exe /S     removes it without asking
// (/uninstall, which the entry in "Apps & features" gives as well, changes nothing: up to the first 1.8.1 this was the
// setup itself without its files, which needed to be told. It called itself DenebSetup.exe in its file information and held
// the code to unpack files it did not have; Defender stopped that of 1.8.1 as a trojan: docs/dev/release.md.)
#include "common.h"

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool silent = false;
    for (int i = 1; i < argc; ++i)
        if (!lstrcmpiW(argv[i], L"/S") || !lstrcmpiW(argv[i], L"/silent")) silent = true;
    LocalFree(argv);
    return Uninstall(silent) ? 0 : 1;
}
