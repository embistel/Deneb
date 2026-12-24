#pragma once
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>

namespace deneb {

// The file on a handle of its own: the parts are read from it as they are asked for, with nothing of it mapped (a drive
// taken away is then an error, not a fault), and it can be renamed, replaced or deleted meanwhile. Overlapped: Windows takes the
// reads of a plain handle one after another, and many threads reading small parts wait for each other.
struct SharedFile {
    HANDLE h = INVALID_HANDLE_VALUE;
    uint64_t size = 0;
    ~SharedFile() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    bool Open(const std::wstring& path)
    {
        h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
        LARGE_INTEGER n{};
        if (h == INVALID_HANDLE_VALUE || !GetFileSizeEx(h, &n)) return false;
        size = uint64_t(n.QuadPart);
        return true;
    }
    bool ReadAt(uint64_t at, void* dst, size_t n) const
    {
        struct Event {
            HANDLE h = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            ~Event() { if (h) CloseHandle(h); }
        };
        thread_local const Event done;
        if (!done.h) return false;
        uint8_t* d = static_cast<uint8_t*>(dst);
        while (n) {
            OVERLAPPED ov{};
            ov.Offset = DWORD(at);
            ov.OffsetHigh = DWORD(at >> 32);
            ov.hEvent = done.h;
            DWORD got = 0;
            const DWORD want = DWORD(std::min<size_t>(n, size_t(64) << 20));
            if (!ReadFile(h, d, want, nullptr, &ov) && GetLastError() != ERROR_IO_PENDING) return false;
            if (!GetOverlappedResult(h, &ov, &got, TRUE) || !got) return false;
            d += got;
            at += got;
            n -= got;
        }
        return true;
    }
};

} // namespace deneb
