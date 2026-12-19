#include "codec/yuv420.h"

#include "util.h"

#include <libyuv/convert_argb.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <new>
#include <vector>

namespace deneb {

const libyuv::YuvConstants* LibyuvConstants(uint32_t matrix, bool full, YuvFixed* k)
{
    switch (matrix) {
    case 1:  // BT.709
        if (k) *k = full ? YuvFixed{16320, 32, 119, 12, 30, 101} : YuvFixed{18997, -1160, 128, 14, 34, 115};
        return full ? &libyuv::kYvuF709Constants : &libyuv::kYvuH709Constants;
    case 5:  // BT.470BG
    case 6:  // BT.601
    case 2:  // unspecified
        if (k) *k = full ? YuvFixed{16320, 32, 113, 22, 46, 90} : YuvFixed{18997, -1160, 128, 25, 52, 102};
        return full ? &libyuv::kYvuJPEGConstants : &libyuv::kYvuI601Constants;
    case 9:  // BT.2020 NCL
        if (k) *k = full ? YuvFixed{16320, 32, 120, 11, 37, 94} : YuvFixed{19003, -1160, 128, 12, 42, 107};
        return full ? &libyuv::kYvuV2020Constants : &libyuv::kYvu2020Constants;
    default:
        return nullptr;
    }
}

bool I420ToRgbaBands(const uint8_t* yp, int ys, const uint8_t* up, int us, const uint8_t* vp, int vs, uint32_t w, uint32_t h,
                     const libyuv::YuvConstants* k, Image& out)
{
    const size_t stride = out.RowBytes(), rowBytes = size_t(w) * 4;
    auto convert = [&](uint32_t y0, uint32_t rows, uint8_t* dst, size_t dstStride) {
        // (V before U: the Yvu constants make ABGR, which is RGBA in memory)
        return libyuv::I420ToARGBMatrixFilter(yp + size_t(y0) * ys, ys, vp + size_t(y0 / 2) * vs, vs, up + size_t(y0 / 2) * us, us,
                                              dst, int(dstStride), k, int(w), int(rows), libyuv::kFilterBilinear) == 0;
    };
    // Bands of an even number of rows (a band starts on a chroma row), two a thread so that a slower core takes fewer,
    // of 32 rows at least.
    const uint32_t bands = std::clamp<uint32_t>(2 * MaxThreads(), 1, std::max<uint32_t>(1, h / 32));
    const uint32_t step = ((h + bands - 1) / bands + 1) & ~1u;
    const uint32_t n = (h + step - 1) / step;
    if (n <= 1) return convert(0, h, out.Row(0), stride);
    std::atomic<bool> ok{true};
    ParallelFor(n, [&](size_t i) {
        const uint32_t y0 = uint32_t(i) * step;
        if (!convert(y0, std::min(step, h - y0), out.Row(y0), stride)) ok = false;
    });
    // libyuv takes a band's first and last rows for the picture's edge rows, their chroma from the nearer chroma row
    // alone: at each edge b between bands, rows b - 1 and b made again as the whole picture has them. Three rows from
    // b - 2 (libyuv's first one an edge row again), the second and third kept.
    ParallelFor(n - 1, [&](size_t i) {
        const uint32_t b = uint32_t(i + 1) * step;  // (< h: even, at least 2)
        try {
            std::vector<uint8_t> rows(rowBytes * 3);
            if (!convert(b - 2, 3, rows.data(), rowBytes)) { ok = false; return; }
            std::memcpy(out.Row(b - 1), rows.data() + rowBytes, rowBytes);
            std::memcpy(out.Row(b), rows.data() + 2 * rowBytes, rowBytes);
        } catch (const std::bad_alloc&) {
            ok = false;
        }
    });
    return ok;
}

} // namespace deneb
