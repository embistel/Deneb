#pragma once
#include <string>
#include <vector>

namespace deneb {

// Supported images in a folder, sorted like Explorer (StrCmpLogicalW). Full paths.
std::vector<std::wstring> ListImages(const std::wstring& dir);
// Index of path in list (case-insensitive), or -1.
int FindPath(const std::vector<std::wstring>& list, const std::wstring& path);

} // namespace deneb
