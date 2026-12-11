#include "thumb/badge.h"

#include "codec/codec.h"
#include "util.h"
#include "xmp.h"

#include <windows.h>

#include <algorithm>
#include <mutex>
#include <unordered_map>

namespace deneb {

ThumbMarks ReadFileMarks(const std::wstring& path)
{
    ThumbMarks m;
    bool found = false;
    m.exif = !ReadExifLines(path, 0, found).empty();
    const std::string packet = ReadXmpPacket(path);
    Xmp xmp;
    if (!packet.empty() && xmp.Parse(packet)) m.tags = xmp.Tags().size();
    return m;
}

namespace {
struct Stamp {
    uint64_t size = 0, time = 0, sidecar = 0;
    bool operator==(const Stamp& o) const { return size == o.size && time == o.time && sidecar == o.sidecar; }
};
struct Known {
    Stamp stamp;
    OverlayMark mark = OverlayMark::None;
};
std::mutex g_knownLock;
std::unordered_map<std::wstring, Known> g_known;  // lower-case path
constexpr size_t kKnownMax = 16384;              // forgotten all at once past this (a few MB at most)

uint64_t Time(const FILETIME& t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; }

// The newest of the sidecars ReadXmpSidecar looks for (name.ext.xmp, name.xmp); 0: none.
uint64_t SidecarTime(const std::wstring& path)
{
    uint64_t t = 0;
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (GetFileAttributesExW((path + L".xmp").c_str(), GetFileExInfoStandard, &a)) t = Time(a.ftLastWriteTime);
    const size_t dot = path.find_last_of(L'.'), slash = path.find_last_of(L"\\/");
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash) &&
        GetFileAttributesExW((path.substr(0, dot) + L".xmp").c_str(), GetFileExInfoStandard, &a))
        t = std::max(t, Time(a.ftLastWriteTime));
    return t;
}

OverlayMark MarkOf(const ThumbMarks& m) { return m.tags ? OverlayMark::InfoPlus : m.exif ? OverlayMark::Info : OverlayMark::None; }

OverlayMark ReadMark(const std::wstring& path)
{
    try {
        return MarkOf(ReadFileMarks(path));
    } catch (...) {
        return OverlayMark::None;
    }
}

// Inside Explorer a fault must not take it down: a mapped file on a drive that went away (an in-page error), or
// a header the readers got wrong, is a file without a badge.
OverlayMark ReadMarkGuarded(const std::wstring* path)
{
    __try {
        return ReadMark(*path);
    } __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR || GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
                    ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return OverlayMark::None;
    }
}

bool Remote(const std::wstring& path)
{
    if (path.size() >= 2 && (path[0] == L'\\' || path[0] == L'/') && (path[1] == L'\\' || path[1] == L'/')) {
        // \\?\C:\... is a local path written long; \\server\share and \\?\UNC\... are not.
        return !(path.size() >= 7 && path[2] == L'?' && path[3] == L'\\' && path[5] == L':');
    }
    if (path.size() >= 3 && path[1] == L':') {
        const wchar_t root[] = {path[0], L':', L'\\', 0};
        return GetDriveTypeW(root) == DRIVE_REMOTE;
    }
    return false;
}
}  // namespace

OverlayMark FileOverlay(const wchar_t* path)
{
    if (!path || !*path) return OverlayMark::None;
    const std::wstring p = path;
    if (!IsSupportedFileName(p) || Remote(p)) return OverlayMark::None;
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &a)) return OverlayMark::None;
    constexpr DWORD kSkip = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN |
                            FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
    if (a.dwFileAttributes & kSkip) return OverlayMark::None;
    const Stamp stamp{(uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow, Time(a.ftLastWriteTime), SidecarTime(p)};
    const std::wstring key = ToLower(p);
    {
        std::lock_guard lk(g_knownLock);
        const auto it = g_known.find(key);
        if (it != g_known.end() && it->second.stamp == stamp) return it->second.mark;
    }
    const OverlayMark mark = ReadMarkGuarded(&p);
    std::lock_guard lk(g_knownLock);
    if (g_known.size() >= kKnownMax) g_known.clear();
    g_known[key] = Known{stamp, mark};
    return mark;
}

} // namespace deneb
