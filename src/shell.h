#pragma once
#include <string>
#include <vector>

namespace deneb {

// Per-user shell registration (HKCU, no admin rights):
//  - ProgID "Deneb.Image" with open command and icon
//  - "Open with" entries for every supported extension (+ .gz)
//  - default handler only for extensions no other program has claimed (e.g. .jph, .j2c, .jxl);
//    Windows protects user choices for claimed types (.jpg/.png): pick Deneb once via "Open with > Always".
//  - .gz: an "Open with Deneb" context-menu verb always; the double-click default only when gzDefault
//    is set and no other program owns .gz (Luciora frames are *.bmp.gz).
// RegisterShell leaves the types the user took Deneb off in deneb_config (LinkTypes); UnregisterShell forgets those.
bool RegisterShell(std::wstring& report, bool gzDefault = false);
bool UnregisterShell(std::wstring& report);

// Every type Deneb can be associated with: the extensions it opens (codec/extensions.h), then "gz".
std::vector<std::wstring> AssociableTypes();

// How a type (an extension, without its dot) stands for the current user.
struct TypeState {
    bool linked = false;  // associated with Deneb: in its "Open with" list and in Windows' Default apps under Deneb
    bool deneb = false;   // a double-click opens Deneb
    bool chosen = false;  // the user chose the app a double-click opens (Open with > Always, Default apps): Windows
                          // lets only the user change that
    bool asks = false;    // no app is set, or several want it and none was chosen: Windows asks which one
    std::wstring app;     // the app a double-click opens when it is not Deneb, by its name (empty: none, or it asks)
};
TypeState QueryType(const std::wstring& ext);

// deneb_config's File types page: Deneb (exe, the Deneb.exe the types open in) associated with the types in link, and
// taken off those in unlink. A type linked gets Deneb as its per-user default too, unless the user chose another app
// for it (Windows keeps that choice); the per-user default it replaces is kept and put back when the type is unlinked.
// Unlinking also takes back the user's own choice of Deneb, so the type opens in what Windows had before. The types
// unlinked are remembered, and RegisterShell (the installer's) leaves them. Once no type is linked, Deneb leaves
// Windows' lists. Windows is told once. False when a registry write failed.
bool LinkTypes(const std::wstring& exe, const std::vector<std::wstring>& link, const std::vector<std::wstring>& unlink);

// The Deneb.exe the types linked to Deneb open in (Deneb.Image's open command); empty when none is.
std::wstring RegisteredExe();

} // namespace deneb
