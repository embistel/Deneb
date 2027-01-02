// PNG via libspng (8/16-bit, sBIT significant bits, palette -> gray when the palette is gray). The image data of a
// large non-interlaced image (8 or 16 bits a sample, or 8-bit palette indices; no tRNS colour key) is inflated at
// once by libdeflate, more than twice zlib's speed, and its rows are unfiltered and converted on every thread at once:
// each row follows the one above it a block behind (a wavefront), as its Up, Average and Paeth filters read that row.
// libspng reads the chunks before the image data either way, and decodes every other image and any whose data does
// not come out whole (a damaged or short stream, a filter type it does not know) as before.
#include "codec/codec.h"
#include "arch.h"
#include "color.h"
#include "light.h"

#include <libdeflate.h>
#include <spng.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <memory>

namespace deneb {

namespace {

// How a row of the file, unfiltered, becomes a row of the decoded image.
enum class PngConv {
    Copy,         // the same bytes (8-bit gray, gray + alpha, RGBA)
    Swap16,       // 16-bit samples, big-endian to the host's (gray, gray + alpha, RGBA)
    Rgb8,         // RGB to RGBA, alpha 255
    Rgb16,        // 16-bit RGB to RGBA, alpha 65535
    Palette,      // 8-bit indices to RGBA through the palette (its tRNS alpha)
    PaletteGray,  // 8-bit indices to gray through a palette of grays (its red)
};

struct PngRows {
    uint32_t width = 0, height = 0;
    size_t bpp = 0;     // bytes of a pixel in the file: the filters' unit
    size_t row = 0;     // bytes of a row in the file, without its filter type
    size_t outBpp = 0;  // bytes of a pixel decoded
    PngConv conv = PngConv::Copy;
    uint8_t palette[256][4] = {};  // Palette / PaletteGray: r g b a; an index past the palette's end is black, as libspng has it
};

constexpr size_t kPngFastMinBytes = size_t(256) << 10;  // smaller images: libspng (a few rows in flight, no big buffer)

#if DENEB_NEON
// A pixel of B bytes (at most 8), and back. The load reads 4 or 8 bytes, past the pixel: the lanes beyond it are never
// stored (the buffers have 8 bytes to spare at their end).
template <size_t B>
inline uint8x8_t LoadPixel(const uint8_t* p)
{
    if constexpr (B <= 4) {
        uint32_t v;
        std::memcpy(&v, p, 4);
        return vcreate_u8(v);
    } else {
        return vld1_u8(p);
    }
}

template <size_t B>
inline void StorePixel(uint8_t* p, uint8x8_t v)
{
    const uint64_t r = vget_lane_u64(vreinterpret_u64_u8(v), 0);
    std::memcpy(p, &r, B);
}

// Sub, Average and Paeth a pixel at a time, its bytes side by side: each pixel waits on the one to its left, so the
// bytes of a pixel are what can go at once. NEON has the sums of bytes the filters are made of (an average rounded
// down, a difference's size), so little is widened. x0 and x1 fall between pixels.
template <size_t B>
void UnfilterPixels(uint8_t type, uint8_t* cur, const uint8_t* up, size_t x0, size_t x1)
{
    uint8x8_t a = vdup_n_u8(0), c = a;  // left, upper left (0 left of the first pixel)
    if (x0 >= B) {
        a = LoadPixel<B>(cur + x0 - B);
        c = LoadPixel<B>(up + x0 - B);
    }
    if (type == 1) {
        for (size_t i = x0; i < x1; i += B) {
            a = vadd_u8(LoadPixel<B>(cur + i), a);
            StorePixel<B>(cur + i, a);
        }
    } else if (type == 3) {
        for (size_t i = x0; i < x1; i += B) {
            a = vadd_u8(LoadPixel<B>(cur + i), vhadd_u8(a, LoadPixel<B>(up + i)));
            StorePixel<B>(cur + i, a);
        }
    } else {
        for (size_t i = x0; i < x1; i += B) {
            const uint8x8_t b = LoadPixel<B>(up + i);
            const uint16x8_t pa = vabdl_u8(b, c), pb = vabdl_u8(a, c), pc = vabdq_u16(vaddl_u8(a, b), vshll_n_u8(c, 1));
            const uint8x8_t left = vmovn_u16(vandq_u16(vcleq_u16(pa, pb), vcleq_u16(pa, pc))), above = vmovn_u16(vcleq_u16(pb, pc));
            a = vadd_u8(LoadPixel<B>(cur + i), vbsl_u8(left, a, vbsl_u8(above, b, c)));
            StorePixel<B>(cur + i, a);
            c = b;
        }
    }
}
#else
// A pixel of B bytes (at most 8) as 16-bit lanes, and back. The load reads 4 or 8 bytes, past the pixel: the lanes
// beyond it are never stored (the buffers have 8 bytes to spare at their end).
template <size_t B>
inline __m128i LoadPixel(const uint8_t* p)
{
    if constexpr (B <= 4) {
        uint32_t v;
        std::memcpy(&v, p, 4);
        return _mm_cvtepu8_epi16(_mm_cvtsi32_si128(int(v)));
    } else {
        uint64_t v;
        std::memcpy(&v, p, 8);
        return _mm_cvtepu8_epi16(_mm_cvtsi64_si128(int64_t(v)));
    }
}

template <size_t B>
inline void StorePixel(uint8_t* p, __m128i v)
{
    const uint64_t r = uint64_t(_mm_cvtsi128_si64(_mm_packus_epi16(v, v)));
    std::memcpy(p, &r, B);
}

// Sub, Average and Paeth a pixel at a time, its bytes side by side (as libpng's SSE2 filters do): each pixel waits on
// the one to its left, so the bytes of a pixel are what can go at once. x0 and x1 fall between pixels.
template <size_t B>
void UnfilterPixels(uint8_t type, uint8_t* cur, const uint8_t* up, size_t x0, size_t x1)
{
    const __m128i bytes = _mm_set1_epi16(0xFF);
    __m128i a = _mm_setzero_si128(), c = a;  // left, upper left (0 left of the first pixel)
    if (x0 >= B) {
        a = LoadPixel<B>(cur + x0 - B);
        c = LoadPixel<B>(up + x0 - B);
    }
    if (type == 1) {
        for (size_t i = x0; i < x1; i += B) {
            a = _mm_and_si128(_mm_add_epi16(LoadPixel<B>(cur + i), a), bytes);
            StorePixel<B>(cur + i, a);
        }
    } else if (type == 3) {
        for (size_t i = x0; i < x1; i += B) {
            const __m128i b = LoadPixel<B>(up + i);
            a = _mm_and_si128(_mm_add_epi16(LoadPixel<B>(cur + i), _mm_srli_epi16(_mm_add_epi16(a, b), 1)), bytes);
            StorePixel<B>(cur + i, a);
        }
    } else {
        for (size_t i = x0; i < x1; i += B) {
            const __m128i b = LoadPixel<B>(up + i);
            const __m128i pa0 = _mm_sub_epi16(b, c), pb0 = _mm_sub_epi16(a, c);
            const __m128i pa = _mm_abs_epi16(pa0), pb = _mm_abs_epi16(pb0), pc = _mm_abs_epi16(_mm_add_epi16(pa0, pb0));
            const __m128i least = _mm_min_epi16(pc, _mm_min_epi16(pa, pb));
            const __m128i pred = _mm_blendv_epi8(_mm_blendv_epi8(c, b, _mm_cmpeq_epi16(least, pb)), a, _mm_cmpeq_epi16(least, pa));
            a = _mm_and_si128(_mm_add_epi16(LoadPixel<B>(cur + i), pred), bytes);
            StorePixel<B>(cur + i, a);
            c = b;
        }
    }
}

#endif

// Bytes x0 to x1 of a row unfiltered in place (B: bytes a pixel; up: the row above, already unfiltered).
template <size_t B>
void UnfilterSpan(uint8_t type, uint8_t* cur, const uint8_t* up, size_t x0, size_t x1)
{
    if constexpr (B >= 3) {
        if (type == 1 || type == 3 || type == 4) {
            UnfilterPixels<B>(type, cur, up, x0, x1);
            return;
        }
    }
    size_t i = x0;
    switch (type) {
    case 0:
        return;
    case 1:  // Sub
        if (i < B) i = B;
        for (; i < x1; ++i) cur[i] = uint8_t(cur[i] + cur[i - B]);
        return;
    case 2:  // Up
        for (; i < x1; ++i) cur[i] = uint8_t(cur[i] + up[i]);
        return;
    case 3:  // Average
        for (; i < x1 && i < B; ++i) cur[i] = uint8_t(cur[i] + (up[i] >> 1));
        for (; i < x1; ++i) cur[i] = uint8_t(cur[i] + ((cur[i - B] + up[i]) >> 1));
        return;
    default:  // Paeth (the first pixel's left and upper left are 0: the one above)
        for (; i < x1 && i < B; ++i) cur[i] = uint8_t(cur[i] + up[i]);
        for (; i < x1; ++i) {
            const int a = cur[i - B], b = up[i], c = up[i - B];
            const int pa = std::abs(b - c), pb = std::abs(a - c), pc = std::abs(a + b - 2 * c);
            cur[i] = uint8_t(cur[i] + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c));
        }
        return;
    }
}

using UnfilterFn = void (*)(uint8_t, uint8_t*, const uint8_t*, size_t, size_t);

UnfilterFn UnfilterFor(size_t bpp)
{
    switch (bpp) {
    case 1: return UnfilterSpan<1>;
    case 2: return UnfilterSpan<2>;
    case 3: return UnfilterSpan<3>;
    case 4: return UnfilterSpan<4>;
    case 6: return UnfilterSpan<6>;
    case 8: return UnfilterSpan<8>;
    default: return nullptr;
    }
}

// Pixels p0 to p1 of an unfiltered row into the decoded row.
void ConvertSpan(const PngRows& f, const uint8_t* s, uint8_t* d, size_t p0, size_t p1)
{
    switch (f.conv) {
    case PngConv::Copy:
        std::memcpy(d + p0 * f.outBpp, s + p0 * f.bpp, (p1 - p0) * f.bpp);
        return;
    case PngConv::Swap16: {
        const size_t n = (p1 - p0) * f.bpp / 2;
        const uint8_t* q = s + p0 * f.bpp;
        uint16_t* o = reinterpret_cast<uint16_t*>(d + p0 * f.outBpp);
        size_t i = 0;
#if DENEB_NEON
        for (; i + 8 <= n; i += 8) vst1q_u16(o + i, vreinterpretq_u16_u8(vrev16q_u8(vld1q_u8(q + 2 * i))));
#endif
        for (; i < n; ++i) o[i] = uint16_t((q[2 * i] << 8) | q[2 * i + 1]);
        return;
    }
    case PngConv::Rgb8: {
        size_t p = p0;
#if DENEB_NEON
        uint8x16x4_t to;
        to.val[3] = vdupq_n_u8(255);
        for (; p + 16 <= p1; p += 16) {
            const uint8x16x3_t rgb = vld3q_u8(s + p * 3);
            to.val[0] = rgb.val[0], to.val[1] = rgb.val[1], to.val[2] = rgb.val[2];
            vst4q_u8(d + p * 4, to);
        }
#endif
        for (; p < p1; ++p) {
            const uint8_t* q = s + p * 3;
            uint8_t* o = d + p * 4;
            o[0] = q[0];
            o[1] = q[1];
            o[2] = q[2];
            o[3] = 255;
        }
        return;
    }
    case PngConv::Rgb16: {
        size_t p = p0;
#if DENEB_NEON
        uint16x8x4_t to;
        to.val[3] = vdupq_n_u16(65535);
        for (; p + 8 <= p1; p += 8) {
            const uint16x8x3_t rgb = vld3q_u16(reinterpret_cast<const uint16_t*>(s + p * 6));
            for (int c = 0; c < 3; ++c) to.val[c] = vreinterpretq_u16_u8(vrev16q_u8(vreinterpretq_u8_u16(rgb.val[c])));
            vst4q_u16(reinterpret_cast<uint16_t*>(d + p * 8), to);
        }
#endif
        for (; p < p1; ++p) {
            const uint8_t* q = s + p * 6;
            uint16_t* o = reinterpret_cast<uint16_t*>(d + p * 8);
            o[0] = uint16_t((q[0] << 8) | q[1]);
            o[1] = uint16_t((q[2] << 8) | q[3]);
            o[2] = uint16_t((q[4] << 8) | q[5]);
            o[3] = 65535;
        }
        return;
    }
    case PngConv::Palette:
        for (size_t p = p0; p < p1; ++p) std::memcpy(d + p * 4, f.palette[s[p]], 4);
        return;
    case PngConv::PaletteGray:
        for (size_t p = p0; p < p1; ++p) d[p] = f.palette[s[p]][0];
        return;
    }
}

// The zlib stream of the image data: the IDAT chunks' payloads, one after another (one chunk: where it lies).
bool PngImageData(const uint8_t* data, size_t size, const uint8_t*& z, size_t& zsize, Buffer& joined)
{
    size_t first = 0, total = 0, count = 0;
    for (size_t p = 8; p + 12 <= size;) {
        const uint32_t len = ReadBE32(data + p);
        if (len > size - p - 12) return false;  // a chunk past the end of the file
        const bool idat = !std::memcmp(data + p + 4, "IDAT", 4);
        if (idat) {
            if (!count) first = p;
            total += len;
            ++count;
        } else if (count) {
            break;
        }
        p += size_t(len) + 12;
    }
    if (!count) return false;
    if (count == 1) {
        z = data + first + 8;
        zsize = total;
        return true;
    }
    joined.Resize(total);
    uint8_t* o = joined.data();
    for (size_t p = first, n = 0; n < count; ++n) {
        const uint32_t len = ReadBE32(data + p);
        std::memcpy(o, data + p + 8, len);
        o += len;
        p += size_t(len) + 12;
    }
    z = joined.data();
    zsize = total;
    return true;
}

// A row's blocks done, and how many threads sleep waiting for more (each row's on a cache line of its own).
struct alignas(64) RowProgress {
    std::atomic<uint32_t> done{0};
    std::atomic<uint32_t> sleepers{0};
};

void MarkDone(RowProgress& r, uint32_t blocks)
{
    r.done.store(blocks, std::memory_order_seq_cst);
    if (r.sleepers.load(std::memory_order_seq_cst)) r.done.notify_all();
}

// Spins: the block above is usually a few microseconds from done, and a thread woken from sleep would hold up every
// row below its own (sleeping there made the rows take twice as long). It sleeps only after some milliseconds, when the
// thread it waits for has lost its core to another program.
void WaitFor(RowProgress& r, uint32_t want)
{
    for (unsigned spins = 0; r.done.load(std::memory_order_acquire) < want; ++spins) {
        if (spins < (1u << 20)) {
            _mm_pause();
            continue;
        }
        r.sleepers.fetch_add(1, std::memory_order_seq_cst);
        const uint32_t seen = r.done.load(std::memory_order_seq_cst);
        if (seen < want) r.done.wait(seen, std::memory_order_seq_cst);
        r.sleepers.fetch_sub(1, std::memory_order_seq_cst);
    }
}

// Touches each 4 KB page of [p, p + n) on every thread: a fresh buffer's pages are then made while nothing waits on
// them (in libdeflate's one thread, or in a row that the rows below follow, they cost more).
void TouchPages(uint8_t* p, size_t n)
{
    ParallelRange(n, size_t(1) << 20, [p](size_t b, size_t e) {
        for (size_t i = b; i < e; i += 4096) p[i] = 0;
    });
}

// Decodes the image data into dst (f.width * f.outBpp bytes a row). False: libspng is to decode it (why says why).
bool DecodePngRows(const uint8_t* data, size_t size, const PngRows& f, uint8_t* dst, std::string& why)
{
    const UnfilterFn unfilter = UnfilterFor(f.bpp);
    if (!unfilter) return false;
    const size_t stride = f.row + 1, total = stride * f.height, outRow = size_t(f.width) * f.outBpp;
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms) && total > ms.ullAvailPhys / 4) { why = "too large to inflate at once"; return false; }
    const uint8_t* z = nullptr;
    size_t zsize = 0;
    Buffer joined;
    if (!PngImageData(data, size, z, zsize, joined)) { why = "image data not whole"; return false; }
    // zlib's header: deflate, a window of 32 KB at most, no preset dictionary (the Adler-32 at the end is not checked,
    // as libspng does not check it when CRCs are ignored).
    if (zsize < 3 || (z[0] & 0x0F) != 8 || (z[0] >> 4) > 7 || ((z[0] << 8) | z[1]) % 31 || (z[1] & 0x20)) {
        why = "not a zlib stream";
        return false;
    }
    libdeflate_decompressor* dec = libdeflate_alloc_decompressor();
    if (!dec) return false;
    const double t0 = NowMs();
    Buffer rows(total + 8);  // (LoadPixel's spare bytes)
    TouchPages(rows.data(), total);
    // One thread inflates while the others touch the decoded image's pages.
    size_t got = 0;
    libdeflate_result r = LIBDEFLATE_BAD_DATA;
    double inflateMs = 0;
    const size_t outBytes = outRow * f.height, chunk = size_t(4) << 20;
    ParallelFor(1 + (outBytes + chunk - 1) / chunk, [&](size_t i) {
        if (i == 0) {
            const double t = NowMs();
            r = libdeflate_deflate_decompress_ex(dec, z + 2, zsize - 2, rows.data(), total, nullptr, &got);
            inflateMs = NowMs() - t;
            return;
        }
        uint8_t* p = dst + (i - 1) * chunk;
        const size_t n = std::min(chunk, outBytes - (i - 1) * chunk);
        for (size_t k = 0; k < n; k += 4096) p[k] = 0;
    });
    libdeflate_free_decompressor(dec);
    if (r != LIBDEFLATE_SUCCESS || got != total) {
        why = r == LIBDEFLATE_SUCCESS ? "image data short" : r == LIBDEFLATE_INSUFFICIENT_SPACE ? "image data long" : "deflate stream damaged";
        return false;
    }
    const double t1 = NowMs();

    // The wavefront: each worker takes the next row and goes along it a block at a time, a block once the row above has
    // that block done (rows filtered None or Sub do not wait). Blocks of a few hundred pixels: enough of them in a row
    // for every worker to have one at once. The calling thread takes rows too, at the pool's priority meanwhile: below
    // it (a viewer's loader, the pool above normal) the rows waiting for its row would keep it off the cores.
    const unsigned workers = unsigned(std::min<size_t>(MaxThreads(), f.height));
    size_t block = f.row / (size_t(workers) * 2 + 1);
    block = std::clamp<size_t>(block, 512, size_t(64) << 10);
    block = std::max(f.bpp, block / f.bpp * f.bpp);
    const uint32_t blocks = uint32_t((f.row + block - 1) / block);
    std::unique_ptr<RowProgress[]> progress(new RowProgress[f.height]);
    std::unique_ptr<uint8_t[]> zero(new uint8_t[f.row + 8]());  // the row above the first
    std::atomic<uint32_t> next{0};
    std::atomic<bool> bad{false};
    const HANDLE self = GetCurrentThread();
    const int priority = GetThreadPriority(self), poolPriority = WorkerPriority();
    const bool raise = workers > 1 && !ThreadSerial() && priority != THREAD_PRIORITY_ERROR_RETURN && priority != poolPriority &&
                       SetThreadPriority(self, poolPriority);
    ParallelFor(workers, [&](size_t) {
        for (;;) {
            const uint32_t y = next.fetch_add(1, std::memory_order_relaxed);
            if (y >= f.height) return;
            uint8_t* line = rows.data() + size_t(y) * stride;
            const uint8_t type = line[0];
            if (type > 4) {  // libspng refuses it
                bad.store(true, std::memory_order_relaxed);
                MarkDone(progress[y], blocks);
                continue;
            }
            uint8_t* cur = line + 1;
            const uint8_t* up = y ? cur - stride : zero.get();
            const bool waits = y && type >= 2;
            uint8_t* out = dst + size_t(y) * outRow;
            for (uint32_t b = 0; b < blocks; ++b) {
                const size_t x0 = size_t(b) * block, x1 = std::min(f.row, x0 + block);
                if (waits) WaitFor(progress[y - 1], b + 1);
                unfilter(type, cur, up, x0, x1);
                ConvertSpan(f, cur, out, x0 / f.bpp, x1 / f.bpp);
                MarkDone(progress[y], b + 1);
            }
        }
    });
    if (raise) SetThreadPriority(self, priority);
    if (bad.load()) { why = "unknown filter type"; return false; }
    if (LogEnabled())
        Log("png: %ux%u inflated at once in %.1f ms (%.1f MB from %.1f MB; %.1f ms with the pages), rows unfiltered on %u threads in %.1f ms (%u blocks of %zu bytes a row)",
            f.width, f.height, inflateMs, total / 1e6, zsize / 1e6, t1 - t0, workers, NowMs() - t1, blocks, block);
    return true;
}

// sBIT's significant bits as the 16-bit image's depth: only when its samples are still on that scale (a 12-bit
// camera's values as they are, 0..4095). The PNG standard has them scaled to the full 16 bits, sBIT saying how many
// of the bits mean something (Special K's 11-bit HDR captures): then a sample is past 2^bits - 1 (the image's
// maximum, from the stats an open makes anyway) and the depth stays 16 — the full range is white, not 2^bits - 1.
bool SbitFits(Image& img, uint32_t bits)
{
    return bits >= 1 && bits < 16 && !AnyColorAtLeast(img, double(1u << bits));
}

// The CICP colour of iCCP's profile, from its cicp tag (a profile made for PQ or HLG, as libjxl writes one), inflating
// no more of the profile than the header, the tag table and that tag.
bool IccpCicp(const uint8_t* body, uint32_t len, ColorInfo& c)
{
    uint32_t name = 0;
    while (name < len && name < 80 && body[name]) ++name;
    if (name + 2 >= len || body[name + 1] != 0) return false;  // keyword, null, compression method 0 (zlib)
    const uint8_t* z = body + name + 2;
    const size_t zn = len - name - 2;
    std::vector<uint8_t> icc;
    size_t need = 132;
    for (int pass = 0; pass < 3; ++pass) {
        if (!ZlibPrefix(z, zn, need, icc)) return false;
        size_t more = need;
        if (IccCicpTag(icc.data(), icc.size(), c, &more)) return true;
        if (more <= icc.size()) return false;  // no tag, or the profile ends before it
        need = more;
    }
    return false;
}

} // namespace

bool PngHdrHeader(const uint8_t* head, size_t size, size_t& need)
{
    // As DecodePng reads them: cICP decides; without one, iCCP's cicp tag when it says PQ or HLG.
    need = 0;
    static const uint8_t kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (size < 8 || std::memcmp(head, kSignature, 8) != 0) return false;
    bool iccpHdr = false;
    for (size_t p = 8;;) {
        if (p + 8 > size) { need = p + 8; return false; }
        const uint32_t len = ReadBE32(head + p);
        const uint8_t* type = head + p + 4;
        if (!std::memcmp(type, "IDAT", 4)) return iccpHdr;
        const bool cicp = !std::memcmp(type, "cICP", 4), iccp = !std::memcmp(type, "iCCP", 4);
        if ((cicp || iccp) && len > size - p - 8) { need = p + 12 + size_t(len); return false; }
        if (cicp) return len == 4 && (head[p + 9] == ColorInfo::kPQ || head[p + 9] == ColorInfo::kHLG);
        if (iccp) {
            ColorInfo tag;
            iccpHdr = IccpCicp(head + p + 8, len, tag) && tag.IsHdr();
        }
        p += size_t(len) + 12;
    }
}

bool DecodePng(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    spng_ctx* ctx = spng_ctx_new(0);
    if (!ctx) { err = "PNG: out of memory"; return false; }
    struct Guard { spng_ctx* c; ~Guard() { spng_ctx_free(c); } } guard{ctx};
    spng_set_crc_action(ctx, SPNG_CRC_USE, SPNG_CRC_USE);
    spng_set_image_limits(ctx, 1u << 30, 1u << 30);
    spng_set_chunk_limits(ctx, 1u << 30, 1u << 30);
    spng_set_png_buffer(ctx, data, size);
    spng_ihdr ihdr{};
    int r = spng_get_ihdr(ctx, &ihdr);
    if (r) { err = std::string("PNG: ") + spng_strerror(r); return false; }

    spng_trns trns{};
    const bool hasTrns = spng_get_trns(ctx, &trns) == 0;
    uint32_t bits = ihdr.bit_depth;
    spng_sbit sbit{};
    const bool hasSbit = spng_get_sbit(ctx, &sbit) == 0;

    const bool grayType = ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE || ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE_ALPHA;
    bool grayPalette = false;
    spng_plte plte{};
    const bool hasPlte = ihdr.color_type == SPNG_COLOR_TYPE_INDEXED && spng_get_plte(ctx, &plte) == 0;
    if (hasPlte && !hasTrns) {
        grayPalette = plte.n_entries > 0;
        for (uint32_t i = 0; i < plte.n_entries && grayPalette; ++i)
            grayPalette = plte.entries[i].red == plte.entries[i].green && plte.entries[i].red == plte.entries[i].blue;
    }

    // The image data inflated at once and unfiltered on every thread (DecodePngRows), into dst as conv makes it.
    std::string slow;  // why libspng decoded it instead (logged)
    bool fast = false;
    auto decodeFast = [&](PngConv conv, size_t outBpp, uint8_t* dst) {
        if (ihdr.interlace_method != 0) { slow = "interlaced"; return false; }
        static constexpr uint8_t kChannels[7] = {1, 0, 3, 1, 2, 0, 4};
        PngRows f;
        f.width = ihdr.width;
        f.height = ihdr.height;
        f.bpp = size_t(kChannels[ihdr.color_type]) * ihdr.bit_depth / 8;
        f.row = size_t(ihdr.width) * f.bpp;
        f.outBpp = outBpp;
        f.conv = conv;
        if (size_t(f.row + 1) * f.height < kPngFastMinBytes) return false;
        if (conv == PngConv::Palette || conv == PngConv::PaletteGray) {
            for (uint32_t i = 0; i < 256; ++i) {
                if (i < plte.n_entries) {
                    f.palette[i][0] = plte.entries[i].red;
                    f.palette[i][1] = plte.entries[i].green;
                    f.palette[i][2] = plte.entries[i].blue;
                }
                f.palette[i][3] = hasTrns && i < trns.n_type3_entries ? trns.type3_alpha[i] : 255;
            }
        }
        fast = DecodePngRows(data, size, f, dst, slow);
        return fast;
    };

    if (grayType && ihdr.bit_depth == 16) {
        // Native 16-bit gray(+alpha); SPNG_FMT_PNG is host-endian (SPNG_FMT_RAW would be big-endian).
        const bool alpha = ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE_ALPHA;
        out.Allocate(ihdr.width, ihdr.height, alpha ? 2 : 1, PixelType::U16, 16);
        if (!decodeFast(PngConv::Swap16, alpha ? 4 : 2, out.pixels.data())) {
            r = spng_decode_image(ctx, out.pixels.data(), out.TotalBytes(), SPNG_FMT_PNG, 0);
            if (r) { err = std::string("PNG: ") + spng_strerror(r); return false; }
        }
        if (hasSbit && SbitFits(out, sbit.grayscale_bits)) bits = sbit.grayscale_bits;
        out.bitDepth = bits;
    } else if ((grayType && !hasTrns) || grayPalette) {
        const bool alpha = ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE_ALPHA;
        if (alpha) {
            out.Allocate(ihdr.width, ihdr.height, 2, PixelType::U8, 8);
            if (!decodeFast(PngConv::Copy, 2, out.pixels.data()))
                r = spng_decode_image(ctx, out.pixels.data(), out.TotalBytes(), SPNG_FMT_GA8, 0);
        } else if (grayPalette) {
            out.Allocate(ihdr.width, ihdr.height, 1, PixelType::U8, 8);
            if (ihdr.bit_depth != 8 || !decodeFast(PngConv::PaletteGray, 1, out.pixels.data())) {
                // Decode RGB8, keep the red channel.
                Buffer tmp(size_t(ihdr.width) * ihdr.height * 3);
                r = spng_decode_image(ctx, tmp.data(), tmp.size(), SPNG_FMT_RGB8, 0);
                if (!r) {
                    const size_t n = size_t(ihdr.width) * ihdr.height;
                    for (size_t i = 0; i < n; ++i) out.pixels.data()[i] = tmp.data()[i * 3];
                }
            }
            if (!r) out.details = "palette (gray)";
        } else {
            out.Allocate(ihdr.width, ihdr.height, 1, PixelType::U8, 8);
            if (ihdr.bit_depth != 8 || !decodeFast(PngConv::Copy, 1, out.pixels.data()))
                r = spng_decode_image(ctx, out.pixels.data(), out.TotalBytes(), SPNG_FMT_G8, 0);
            if (hasSbit && sbit.grayscale_bits >= 1 && sbit.grayscale_bits < 8 && ihdr.bit_depth == 8) out.bitDepth = 8;
        }
        if (r) { err = std::string("PNG: ") + spng_strerror(r); return false; }
        if (ihdr.bit_depth < 8 && !grayPalette) out.details = Format("%u-bit gray", ihdr.bit_depth);
    } else {
        const bool wide = ihdr.bit_depth == 16;
        out.Allocate(ihdr.width, ihdr.height, 4, wide ? PixelType::U16 : PixelType::U8, wide ? 16 : 8);
        const bool alpha = ihdr.color_type == SPNG_COLOR_TYPE_TRUECOLOR_ALPHA || ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE_ALPHA || hasTrns;
        out.srcChannels = alpha ? 4 : 3;
        // RGB, RGBA and 8-bit palette images (a colour key, tRNS on RGB or gray, is left to libspng).
        PngConv conv = PngConv::Copy;
        bool fits = false;
        if (ihdr.color_type == SPNG_COLOR_TYPE_TRUECOLOR && !hasTrns) {
            conv = wide ? PngConv::Rgb16 : PngConv::Rgb8;
            fits = true;
        } else if (ihdr.color_type == SPNG_COLOR_TYPE_TRUECOLOR_ALPHA) {
            conv = wide ? PngConv::Swap16 : PngConv::Copy;
            fits = true;
        } else if (ihdr.color_type == SPNG_COLOR_TYPE_INDEXED && hasPlte && ihdr.bit_depth == 8) {
            conv = PngConv::Palette;
            fits = true;
        }
        if (!fits || !decodeFast(conv, wide ? 8 : 4, out.pixels.data())) {
            r = spng_decode_image(ctx, out.pixels.data(), out.TotalBytes(), wide ? SPNG_FMT_RGBA16 : SPNG_FMT_RGBA8, SPNG_DECODE_TRNS);
            if (r) { err = std::string("PNG: ") + spng_strerror(r); return false; }
        }
        if (wide && hasSbit) {
            const uint32_t sb = std::max({sbit.red_bits, sbit.green_bits, sbit.blue_bits});
            if (SbitFits(out, sb)) out.bitDepth = sb;
        }
        if (ihdr.color_type == SPNG_COLOR_TYPE_INDEXED) out.details = "palette";
        if (grayType) CollapseGrayRGB(out);
    }
    if (!fast && !slow.empty() && LogEnabled()) Log("png: %ux%u decoded by libspng: %s", ihdr.width, ihdr.height, slow.c_str());
    // Chunks before the image data (libspng 0.7 does not expose these):
    //  acTL  animated PNG: only the default image was decoded; say so (callers that must not lose data check it)
    //  cICP  CICP colour (PQ/HLG/BT.2020); without one, the cicp tag of iCCP's profile when it says PQ or HLG (an SDR
    //        profile is drawn as a profile: colorprofile.h)
    //  cLLI / mDCV  content light level / mastering display peak (PNG 3rd edition; cLLi / mDCv as its drafts named them)
    //  eXIf  its orientation tag, followed as a JPEG's is (a still image: an animation's frames are not turned)
    float masteringPeak = 0;
    int orientation = 1;
    bool haveCicp = false;
    const uint8_t* iccp = nullptr;
    uint32_t iccpLen = 0;
    for (size_t p = 8; p + 8 <= size;) {
        const uint32_t len = ReadBE32(data + p);
        const uint8_t* type = data + p + 4;
        if (!std::memcmp(type, "IDAT", 4) || len > size - p - 8) break;
        const uint8_t* body = data + p + 8;
        if (!std::memcmp(type, "acTL", 4)) {
            out.animated = true;
            out.frameCount = len >= 8 ? ReadBE32(body) : 0;
            out.details += out.details.empty() ? "animated" : ", animated";
            if (out.frameCount) out.details += Format(", %u frames", out.frameCount);
        } else if (!std::memcmp(type, "cICP", 4) && len == 4) {
            out.color.primaries = body[0];
            out.color.transfer = body[1];
            out.color.matrix = body[2];
            out.color.fullRange = body[3] != 0;
            haveCicp = true;
        } else if (!std::memcmp(type, "iCCP", 4)) {
            iccp = body;
            iccpLen = len;
        } else if ((!std::memcmp(type, "cLLI", 4) || !std::memcmp(type, "cLLi", 4)) && len == 8 && ReadBE32(body)) {
            out.color.peakNits = ReadBE32(body) / 10000.0f;
        } else if ((!std::memcmp(type, "mDCV", 4) || !std::memcmp(type, "mDCv", 4)) && len == 24) {
            masteringPeak = ReadBE32(body + 16) / 10000.0f;
        } else if (!std::memcmp(type, "eXIf", 4)) {
            Buffer exif;
            if (TakeExif(body, len, exif)) orientation = ExifTiffOrientation(exif.data(), exif.size());
        }
        p += size_t(len) + 12;
    }
    if (!haveCicp && iccp) {
        ColorInfo tag;
        if (IccpCicp(iccp, iccpLen, tag) && tag.IsHdr()) {
            out.color.primaries = tag.primaries;
            out.color.transfer = tag.transfer;
            out.color.matrix = tag.matrix;
            out.color.fullRange = tag.fullRange;
        }
    }
    if (out.color.peakNits <= 0 && masteringPeak > 0) out.color.peakNits = masteringPeak;
    if (orientation != 1 && !out.animated) {
        ApplyOrientation(out, orientation);
        out.orientation = orientation;
    }
    out.format = "PNG";
    out.decoder = fast ? "libdeflate" : "libspng";
    return true;
}

void PngLightTags(const uint8_t* data, size_t size, LightTags& tags)
{
    // cLLI and mDCV (cLLi and mDCv as the drafts of the PNG 3rd edition named them), before the image data.
    for (size_t p = 8; p + 8 <= size;) {
        const uint32_t len = ReadBE32(data + p);
        const uint8_t* type = data + p + 4;
        if (!std::memcmp(type, "IDAT", 4) || len > size - p - 8) break;
        const uint8_t* body = data + p + 8;
        if ((!std::memcmp(type, "cLLI", 4) || !std::memcmp(type, "cLLi", 4)) && len == 8) {
            tags.maxCll = float(ReadBE32(body) / 10000.0);
            tags.maxFall = float(ReadBE32(body + 4) / 10000.0);
        } else if ((!std::memcmp(type, "mDCV", 4) || !std::memcmp(type, "mDCv", 4)) && len == 24) {
            uint16_t v[8];
            for (int i = 0; i < 8; ++i) v[i] = ReadBE16(body + 2 * i);
            SetMastering(tags, v, v + 6, ReadBE32(body + 16), ReadBE32(body + 20));
        } else if (!std::memcmp(type, "mDCV", 4) && len == 40) {  // as Special K writes it: every number in 32 bits
            uint16_t v[8];
            for (int i = 0; i < 8; ++i) v[i] = uint16_t(std::min<uint32_t>(ReadBE32(body + 4 * i), 65535));
            SetMastering(tags, v, v + 6, ReadBE32(body + 32), ReadBE32(body + 36));
        }
        p += size_t(len) + 12;
    }
}

void PngSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta)
{
    spng_ctx* ctx = spng_ctx_new(0);
    if (!ctx) return;
    struct Guard { spng_ctx* c; ~Guard() { spng_ctx_free(c); } } guard{ctx};
    spng_set_crc_action(ctx, SPNG_CRC_USE, SPNG_CRC_USE);
    spng_set_chunk_limits(ctx, 1u << 30, 1u << 30);
    spng_set_png_buffer(ctx, data, size);
    spng_ihdr ihdr{};
    if (spng_get_ihdr(ctx, &ihdr)) return;  // reads the chunks before the image data, and no further
    spng_iccp iccp{};
    if (!spng_get_iccp(ctx, &iccp) && iccp.profile && iccp.profile_len) {
        meta.icc.Resize(iccp.profile_len);
        std::memcpy(meta.icc.data(), iccp.profile, iccp.profile_len);
    } else {
        // No profile: gAMA and cHRM say what the colours are, when neither an sRGB nor a cICP chunk does (the
        // order of the PNG specification). A gamma near 2.2 with sRGB's primaries (or none) is sRGB and stays as
        // stored, as almost every PNG with a gAMA chunk is; another (1.0: linear, 1.8) or other primaries are made a
        // profile for colour management.
        uint8_t srgbIntent = 0;
        uint32_t gama = 0;
        spng_chrm_int chrm{};
        bool cicp = false;
        for (size_t p = 8; p + 8 <= size;) {  // (libspng 0.7 does not expose cICP)
            const uint32_t len = ReadBE32(data + p);
            if (!std::memcmp(data + p + 4, "IDAT", 4) || len > size - p - 8) break;
            if (!std::memcmp(data + p + 4, "cICP", 4)) cicp = true;
            p += size_t(len) + 12;
        }
        if (!cicp && spng_get_srgb(ctx, &srgbIntent) && !spng_get_gama_int(ctx, &gama) && gama > 0) {
            const double g = 100000.0 / gama;  // decoding exponent: gAMA 45455 is 2.2
            double white[2] = {0.3127, 0.3290}, prim[6] = {0.64, 0.33, 0.30, 0.60, 0.15, 0.06};
            bool srgbPrim = true;
            if (!spng_get_chrm_int(ctx, &chrm)) {
                const uint32_t v[8] = {chrm.white_point_x, chrm.white_point_y, chrm.red_x, chrm.red_y, chrm.green_x,
                                       chrm.green_y, chrm.blue_x, chrm.blue_y};
                double xy[8];
                for (int i = 0; i < 8; ++i) xy[i] = v[i] / 100000.0;
                const double ref[8] = {0.3127, 0.3290, 0.64, 0.33, 0.30, 0.60, 0.15, 0.06};
                bool sane = xy[1] > 0 && xy[3] > 0 && xy[5] > 0 && xy[7] > 0;
                for (int i = 0; i < 8; ++i) srgbPrim = srgbPrim && std::fabs(xy[i] - ref[i]) < 0.01;
                if (sane && !srgbPrim) {
                    white[0] = xy[0];
                    white[1] = xy[1];
                    std::memcpy(prim, xy + 2, sizeof(prim));
                } else {
                    srgbPrim = true;
                }
            }
            const bool gray = ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE || ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE_ALPHA;
            if ((g < 2.1 || g > 2.3 || (!srgbPrim && !gray)) && g > 0.2 && g < 5.0) {
                const std::string desc = gray ? Format("Gray, gamma %.2f (PNG gAMA)", g)
                                              : Format(srgbPrim ? "sRGB primaries, gamma %.2f (PNG gAMA)" : "PNG cHRM primaries, gamma %.2f", g);
                meta.icc = MakeGammaIcc(white, gray ? nullptr : prim, g, desc.c_str());
            }
        }
    }
    spng_exif exif{};
    if (!spng_get_exif(ctx, &exif) && exif.data && exif.length)
        TakeExif(reinterpret_cast<const uint8_t*>(exif.data), exif.length, meta.exif);
}

} // namespace deneb
