// The entry point of Deneb.exe and of DenebThumb.dll (/ENTRY, CMakeLists.txt): the CPU is checked before anything
// else in them runs. Every other source is compiled for AVX2 (/arch:AVX2 on deneb_core), the static initialisers the
// C runtime runs before wWinMain among them, so on a CPU without it the first such instruction ended the program with
// an illegal instruction exception and nothing said why. This file is compiled without AVX2, /GS and /GL
// (CMakeLists.txt): it runs before the C runtime has started, its /GS cookie among the rest.
#include <windows.h>

#include "cpucheck.h"

#ifdef DENEB_CPUCHECK_DLL

extern "C" BOOL WINAPI _DllMainCRTStartup(HINSTANCE, DWORD, LPVOID);

namespace {
bool g_refused = false;
}

// Explorer (or the process that makes its thumbnails) loading the DLL on such a CPU: the load fails, so there are no
// thumbnails from it, and the process goes on.
extern "C" BOOL WINAPI DenebDllEntry(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH && !deneb::CpuHasAvx2()) g_refused = true;
    if (g_refused) return FALSE;  // (the DLL_PROCESS_DETACH that follows goes nowhere: the C runtime never started)
    return _DllMainCRTStartup(instance, reason, reserved);
}

#else

extern "C" DWORD wWinMainCRTStartup(LPVOID);

extern "C" DWORD DenebEntry(LPVOID peb)
{
    if (!deneb::CpuHasAvx2()) {
        MessageBoxW(nullptr, deneb::kNeedsAvx2, L"Deneb", MB_ICONERROR);
        ExitProcess(1);
    }
    return wWinMainCRTStartup(peb);
}

#endif
