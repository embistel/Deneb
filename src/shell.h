#pragma once
#include <string>

namespace deneb {

// Per-user shell registration (HKCU, no admin rights):
//  - ProgID "Deneb.Image" with open command and icon
//  - "Open with" entries for every supported extension (+ .gz)
//  - default handler only for extensions no other program has claimed (e.g. .jph, .j2c, .jxl);
//    Windows protects user choices for claimed types (.jpg/.png): pick Deneb once via "Open with > Always".
//  - .gz: an "Open with Deneb" context-menu verb always; the double-click default only when gzDefault
//    is set and no other program owns .gz (Luciora frames are *.bmp.gz).
bool RegisterShell(std::wstring& report, bool gzDefault = false);
bool UnregisterShell(std::wstring& report);

} // namespace deneb
