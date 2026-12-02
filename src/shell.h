#pragma once
#include <string>

namespace deneb {

// Per-user shell registration (HKCU, no admin rights):
//  - ProgID "Deneb.Image" with open command and icon
//  - "Open with" entries for every supported extension (+ .gz)
//  - default handler only for extensions no other program has claimed (e.g. .jph, .j2c, .jxl);
//    Windows protects user choices for claimed types (.jpg/.png): pick Deneb once via "Open with > Always".
bool RegisterShell(std::wstring& report);
bool UnregisterShell(std::wstring& report);

} // namespace deneb
