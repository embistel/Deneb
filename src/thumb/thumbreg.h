#pragma once
// Per-user (HKCU) registration of the Explorer thumbnail provider and of the badge's icon overlays. Shared by
// DenebThumb.dll (regsvr32) and Deneb.exe (--register-thumbnails / --unregister-thumbnails).
#include <windows.h>

#include <string>

namespace deneb {

// {37717472-7288-4EBB-B3D9-4877A6374F0C}
inline constexpr CLSID kThumbnailClsid = {0x37717472, 0x7288, 0x4EBB, {0xB3, 0xD9, 0x48, 0x77, 0xA6, 0x37, 0x4F, 0x0C}};
// The badge's overlays (badge.h): the info sign (EXIF), and with a "+" (point tags).
// {597D1E3E-D0EA-4AAF-9087-FB8C8861EEEA}
inline constexpr CLSID kOverlayInfoClsid = {0x597D1E3E, 0xD0EA, 0x4AAF, {0x90, 0x87, 0xFB, 0x8C, 0x88, 0x61, 0xEE, 0xEA}};
// {2CD95E88-FD27-4F83-BF86-8DB767115611}
inline constexpr CLSID kOverlayInfoPlusClsid = {0x2CD95E88, 0xFD27, 0x4F83, {0xBF, 0x86, 0x8D, 0xB7, 0x67, 0x11, 0x56, 0x11}};

// Registers dllPath for Deneb's extensions. Where another program (or Windows) already has a thumbnail
// handler, it is kept unless Deneb is the user's default app for that extension; a per-user handler that
// gets replaced is saved and put back by UnregisterThumbnailProvider. JPEG's extensions are taken over from
// their handler, which DenebThumb asks first (ThumbnailDelegate). The badge's overlays are registered too
// (Explorer loads overlays when it starts: they show after it restarts). report lists what was registered.
bool RegisterThumbnailProvider(const std::wstring& dllPath, std::wstring& report);
// The thumbnail handler a JPEG (.jpg .jpeg .jpe .jfif) is passed to first, as a CLSID string: the one Explorer
// had for the extension when Deneb took it over (Windows' own), or that Explorer has now where Deneb has not.
// Empty for other extensions, and where there is no other handler: Deneb then makes the thumbnail itself.
std::wstring ThumbnailDelegate(const std::wstring& ext);
// For extensions whose default app has since become Deneb: makes Deneb's handler the one Explorer uses.
// Does nothing unless the thumbnail provider is registered per user. Returns true if anything changed.
bool RefreshThumbnailProvider();

// The Explorer badge (the icon overlays of badge.h): Explorer reads overlay identifiers from HKLM only, once, when
// it starts, and creates their classes from HKLM only (not the per-user ones Register/UnregisterThumbnailProvider
// write), so turning it on or off needs administrator rights (SetExplorerBadge: a Win32 error, ERROR_ACCESS_DENIED
// without them) and shows after Explorer restarts. dllPath: this user's DenebThumb.dll (another user of the PC,
// who cannot read it, gets no badge).
bool ExplorerBadgeOn();
long SetExplorerBadge(bool on, const std::wstring& dllPath);
void UnregisterThumbnailProvider();

} // namespace deneb
