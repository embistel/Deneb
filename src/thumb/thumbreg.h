#pragma once
// Per-user (HKCU) registration of the Explorer thumbnail provider. Shared by DenebThumb.dll
// (regsvr32) and Deneb.exe (--register-thumbnails / --unregister-thumbnails).
#include <windows.h>

#include <string>

namespace deneb {

// {37717472-7288-4EBB-B3D9-4877A6374F0C}
inline constexpr CLSID kThumbnailClsid = {0x37717472, 0x7288, 0x4EBB, {0xB3, 0xD9, 0x48, 0x77, 0xA6, 0x37, 0x4F, 0x0C}};

// Registers dllPath for the extensions Windows has no thumbnail handler for (an existing handler of
// another program is never replaced). report lists what was registered.
bool RegisterThumbnailProvider(const std::wstring& dllPath, std::wstring& report);
void UnregisterThumbnailProvider();

} // namespace deneb
