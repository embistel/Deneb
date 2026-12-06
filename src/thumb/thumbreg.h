#pragma once
// Per-user (HKCU) registration of the Explorer thumbnail provider. Shared by DenebThumb.dll
// (regsvr32) and Deneb.exe (--register-thumbnails / --unregister-thumbnails).
#include <windows.h>

#include <string>

namespace deneb {

// {37717472-7288-4EBB-B3D9-4877A6374F0C}
inline constexpr CLSID kThumbnailClsid = {0x37717472, 0x7288, 0x4EBB, {0xB3, 0xD9, 0x48, 0x77, 0xA6, 0x37, 0x4F, 0x0C}};

// Registers dllPath for Deneb's extensions. Where another program (or Windows) already has a thumbnail
// handler, it is kept unless Deneb is the user's default app for that extension; a per-user handler that
// gets replaced is saved and put back by UnregisterThumbnailProvider. report lists what was registered.
bool RegisterThumbnailProvider(const std::wstring& dllPath, std::wstring& report);
// For extensions whose default app has since become Deneb: makes Deneb's handler the one Explorer uses.
// Does nothing unless the thumbnail provider is registered per user. Returns true if anything changed.
bool RefreshThumbnailProvider();
void UnregisterThumbnailProvider();

} // namespace deneb
