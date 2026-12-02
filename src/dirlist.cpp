#include "dirlist.h"

#include "codec/codec.h"

#include <windows.h>
#include <shlwapi.h>

#include <algorithm>

namespace deneb {

std::vector<std::wstring> ListImages(const std::wstring& dir)
{
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
        FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return {};
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (IsSupportedFileName(fd.cFileName)) names.emplace_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) { return StrCmpLogicalW(a.c_str(), b.c_str()) < 0; });
    for (auto& n : names) n = dir + L"\\" + n;
    return names;
}

int FindPath(const std::vector<std::wstring>& list, const std::wstring& path)
{
    for (size_t i = 0; i < list.size(); ++i)
        if (CompareStringOrdinal(list[i].c_str(), int(list[i].size()), path.c_str(), int(path.size()), TRUE) == CSTR_EQUAL)
            return int(i);
    return -1;
}

} // namespace deneb
