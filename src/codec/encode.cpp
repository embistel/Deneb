// Encoders used by Save / Copy: PNG (Deneb's own, deflated by libdeflate), TIFF (libtiff, its strips by libdeflate),
// lossless HTJ2K .jph (OpenJPH), and the lossy ones, JPEG (libjpeg-turbo, its strips on every thread) and WebP (libwebp);
// JPEG XL (libjxl), lossless or at a quality, and BMP.
// PNG, TIFF and JPH keep the native precision (8/16-bit; float is saved as TIFF float); JPEG, WebP and BMP are 8-bit,
// JPEG XL 8/16-bit. PNG carries the image's CICP colour (cICP) and the source file's ICC profile and EXIF; TIFF, JPEG,
// WebP and JPEG XL its ICC profile and EXIF (see SourceMeta in codec.h); BMP none of them. CMYK (cmyk.h) stays CMYK in
// TIFF and JPEG; PNG, WebP, JPEG XL, BMP and JPH get the sRGB it is shown as.
#include "codec/codec.h"
#include "codec/jxlencgpu.h"
#include "arch.h"
#include "cmyk.h"
#include "geo.h"
#include "util.h"

#include <windows.h>

#include <cstdio>  // jpeglib.h needs FILE
#include <jpeglib.h>
#include <jxl/codestream_header.h>
#include <jxl/color_encoding.h>
#include <jxl/encode.h>
#include <libdeflate.h>
#include <openjph/ojph_codestream.h>
#include <openjph/ojph_file.h>
#include <openjph/ojph_mem.h>
#include <openjph/ojph_params.h>
#include <tiffio.h>
#include <webp/encode.h>
#include <webp/mux.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <csetjmp>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <optional>
#include <utility>
#include <vector>

namespace deneb {

// libdeflate's level for PNG and TIFF (1 quickest .. 12 smallest).
static constexpr int kDeflateLevel = 6;

// A camera RAW's mosaic (one sample a pixel) is developed before it is written: the developed image carries the
// colour tag, format and source times of the mosaic. CMYK inks (cmyk.h) go to a format that has no CMYK (PNG, WebP,
// JPH) as the sRGB they are shown as (their profile is not written with them: they are sRGB now).
static bool DevelopIfRaw(const Image& img, ImagePtr& developed)
{
    if (img.IsCmyk()) {
        developed = CmykToRgbImage(img);
        return developed != nullptr;
    }
    if (!img.IsRawBayer()) return true;
    developed = DevelopRawImage(img);
    return developed != nullptr;
}

namespace {
// Interleaved copy without the RGB padding channel: returns channels written (CMYK: its four inks).
uint32_t PackedChannels(const Image& img) { return img.srcChannels == 3 && !img.IsCmyk() ? 3 : img.channels; }

#if DENEB_NEON
// n pixels of four samples to three without the last, a register at a time; how many pixels are done.
inline uint32_t DropFourth(const uint8_t* s, uint32_t n, uint8_t* dst)
{
    uint32_t x = 0;
    for (; x + 16 <= n; x += 16) {
        const uint8x16x4_t v = vld4q_u8(s + size_t(x) * 4);
        uint8x16x3_t three;
        three.val[0] = v.val[0]; three.val[1] = v.val[1]; three.val[2] = v.val[2];
        vst3q_u8(dst + size_t(x) * 3, three);
    }
    return x;
}
inline uint32_t DropFourth(const uint16_t* s, uint32_t n, uint16_t* dst)
{
    uint32_t x = 0;
    for (; x + 8 <= n; x += 8) {
        const uint16x8x4_t v = vld4q_u16(s + size_t(x) * 4);
        uint16x8x3_t three;
        three.val[0] = v.val[0]; three.val[1] = v.val[1]; three.val[2] = v.val[2];
        vst3q_u16(dst + size_t(x) * 3, three);
    }
    return x;
}
#endif

template <typename T>
void PackRow(const Image& img, uint32_t y, T* dst)
{
    const T* s = reinterpret_cast<const T*>(img.Row(y));
    const uint32_t oc = PackedChannels(img), ic = img.channels;
    if (oc == ic) {
        std::memcpy(dst, s, size_t(img.width) * ic * sizeof(T));
        return;
    }
    uint32_t x = 0;
#if DENEB_NEON
    if constexpr (sizeof(T) <= 2)
        if (ic == 4 && oc == 3) x = DropFourth(s, img.width, dst);
#endif
    for (; x < img.width; ++x)
        for (uint32_t c = 0; c < oc; ++c) dst[size_t(x) * oc + c] = s[size_t(x) * ic + c];
}
}

// The ICC profile of meta that img can carry, trimmed to the size its header gives (JPEG segments may pad it).
static size_t FittingIcc(const SourceMeta* meta, const Image& img)
{
    return meta && IccFits(meta->icc, img) ? ReadBE32(meta->icc.data()) : 0;
}

// The EXIF of meta for a re-encoded image of img's size (PatchExifForSave), into exif, with meta's orientation (an
// EXIF of that tag alone when there is none); empty when there is nothing to write.
static void SavedExif(const SourceMeta* meta, const Image& img, Buffer& exif)
{
    exif.Clear();
    if (!meta) return;
    if (!meta->exif.empty()) {
        exif.Resize(meta->exif.size());
        std::memcpy(exif.data(), meta->exif.data(), exif.size());
        PatchExifForSave(exif, img.width, img.height, meta->reframed);
    }
    if (meta->orientation > 1 && meta->orientation <= 8 && !SetExifTiffOrientation(exif, meta->orientation)) {
        exif.Clear();
        SetExifTiffOrientation(exif, meta->orientation);
    }
}

namespace {
// Row y of img as 8-bit samples into dst: gray (outCh 1), RGB (3) or RGBA (4). 9..16-bit samples are scaled to 8
// bits (rounded); where the image has alpha and outCh has none (1, 3), it is laid over white. outCh 1 only for a
// gray image.
template <typename T>
void Row8T(const Image& img, uint32_t y, uint32_t outCh, uint8_t* dst)
{
    const T* s = reinterpret_cast<const T*>(img.Row(y));
    const uint32_t ic = img.channels, sc = img.srcChannels;
    const bool alpha = sc == 2 || sc == 4, gray = sc <= 2;
    const uint32_t vmax = sizeof(T) == 1 ? 255u : (1u << std::clamp<uint32_t>(img.bitDepth, 1, 16)) - 1;
    const auto to8 = [vmax](uint32_t v) -> uint32_t {
        if constexpr (sizeof(T) == 1) return v;
        else return (std::min(v, vmax) * 255u + vmax / 2) / vmax;
    };
    uint32_t x = 0;
#if DENEB_NEON
    if constexpr (sizeof(T) == 1)
        if (outCh == 3 && sc == 3 && ic == 4) {
            x = DropFourth(s, img.width, dst);
            s += size_t(x) * 4;
            dst += size_t(x) * 3;
        }
#endif
    for (; x < img.width; ++x, s += ic) {
        uint32_t r, g, b;
        if (gray) r = g = b = to8(s[0]);
        else { r = to8(s[0]); g = to8(s[1]); b = to8(s[2]); }
        const uint32_t a = alpha ? to8(s[sc - 1]) : 255u;
        if (outCh == 4) {
            dst[0] = uint8_t(r); dst[1] = uint8_t(g); dst[2] = uint8_t(b); dst[3] = uint8_t(a);
            dst += 4;
            continue;
        }
        if (a < 255) {
            const uint32_t white = 255u * (255u - a);
            r = (r * a + white + 127) / 255; g = (g * a + white + 127) / 255; b = (b * a + white + 127) / 255;
        }
        if (outCh == 1) {
            *dst++ = uint8_t(r);
        } else {
            dst[0] = uint8_t(r); dst[1] = uint8_t(g); dst[2] = uint8_t(b);
            dst += 3;
        }
    }
}

void Row8(const Image& img, uint32_t y, uint32_t outCh, uint8_t* dst)
{
    if (img.type == PixelType::U8) Row8T<uint8_t>(img, y, outCh, dst);
    else Row8T<uint16_t>(img, y, outCh, dst);
}

// What 8-bit JPEG and WebP cannot hold (empty: img can go).
std::string Lossy8Refusal(const Image& img, const char* format)
{
    if (img.type == PixelType::F32) return Format("%s cannot store float samples (save as TIFF)", format);
    if (img.color.IsHdr()) return Format("8-bit %s cannot hold an HDR image (save as PNG, which keeps it)", format);
    return {};
}
}  // namespace

namespace {
// libdeflate's compressor of this thread, at the level PNG and TIFF are written with (a megabyte or so of tables, made
// once a thread). Null: no memory.
libdeflate_compressor* ThreadDeflater()
{
    struct Holder {
        libdeflate_compressor* z = libdeflate_alloc_compressor(kDeflateLevel);
        ~Holder() { libdeflate_free_compressor(z); }
    };
    thread_local Holder holder;
    if (!holder.z) holder.z = libdeflate_alloc_compressor(kDeflateLevel);
    return holder.z;
}

void PutBE32(uint8_t* p, uint32_t v)
{
    p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v);
}

// A PNG chunk of n bytes of data at p (12 bytes more: its length, type and CRC).
void PutPngChunk(uint8_t* p, const char* type, const void* data, size_t n)
{
    PutBE32(p, uint32_t(n));
    std::memcpy(p + 4, type, 4);
    if (n) std::memcpy(p + 8, data, n);
    PutBE32(p + 8 + n, libdeflate_crc32(0, p + 4, 4 + n));
}

// A PNG's rows filtered, each with the filter whose bytes, taken as signed, add up to least (the PNG specification's
// advice, and libpng's and libspng's choice). bpp: bytes of a pixel, the filters' unit.
class PngFilter {
public:
    PngFilter(size_t rowBytes, size_t bpp) : n_(rowBytes), bpp_(bpp), stride_((rowBytes + 2 * kPad + 31) & ~size_t(31)), mem_(stride_ * 6)
    {
        std::memset(mem_.data(), 0, mem_.size());  // (the pixels left of a row and the row above the first are zero)
    }
    uint8_t* Row() { return Line(now_); }         // the next row goes here
    uint8_t* Above() { return Line(now_ ^ 1); }   // the one above it (for a part's first)
    // The filter type and the row filtered into dst (rowBytes + 1); the row is then the one above.
    void Write(uint8_t* dst)
    {
        const uint8_t* const row = Line(now_);
        const uint8_t* const up = Line(now_ ^ 1);
#if DENEB_NEON
        uint64x2_t sums[5];
        for (uint64x2_t& s : sums) s = vdupq_n_u64(0);
        uint8_t* const tried[4] = {Line(2), Line(3), Line(4), Line(5)};
        for (size_t i = 0; i < n_; i += 16) {
            const uint8x16_t x = vld1q_u8(row + i), a = vld1q_u8(row + i - bpp_), b = vld1q_u8(up + i), c = vld1q_u8(up + i - bpp_);
            uint8x16_t f[5] = {x, vsubq_u8(x, a), vsubq_u8(x, b), vsubq_u8(x, vhaddq_u8(a, b)), vsubq_u8(x, Paeth(a, b, c))};
            for (int k = 1; k < 5; ++k) vst1q_u8(tried[k - 1] + i, f[k]);
            if (n_ - i < 16) {  // the row's end: the bytes past it do not count
                const uint8x16_t in = vcltq_u8(vld1q_u8(kRamp), vdupq_n_u8(uint8_t(n_ - i)));
                for (uint8x16_t& v : f) v = vandq_u8(v, in);
            }
            for (int k = 0; k < 5; ++k)
                sums[k] = vpadalq_u32(sums[k], vpaddlq_u16(vpaddlq_u8(vreinterpretq_u8_s8(vabsq_s8(vreinterpretq_s8_u8(f[k]))))));
        }
#else
        const __m256i zero = _mm256_setzero_si256(), one = _mm256_set1_epi8(1);
        __m256i sums[5] = {zero, zero, zero, zero, zero};
        uint8_t* const tried[4] = {Line(2), Line(3), Line(4), Line(5)};
        for (size_t i = 0; i < n_; i += 32) {
            __m256i x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i));
            const __m256i a = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + i - bpp_));
            const __m256i b = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(up + i));
            const __m256i c = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(up + i - bpp_));
            // (a + b) / 2 rounded down: the average rounds up
            const __m256i mean = _mm256_sub_epi8(_mm256_avg_epu8(a, b), _mm256_and_si256(_mm256_xor_si256(a, b), one));
            __m256i f[5] = {x, _mm256_sub_epi8(x, a), _mm256_sub_epi8(x, b), _mm256_sub_epi8(x, mean), _mm256_sub_epi8(x, Paeth(a, b, c))};
            for (int k = 1; k < 5; ++k) _mm256_storeu_si256(reinterpret_cast<__m256i*>(tried[k - 1] + i), f[k]);
            if (n_ - i < 32) {  // the row's end: the bytes past it do not count
                const __m256i in = _mm256_cmpgt_epi8(_mm256_set1_epi8(char(n_ - i)), Ramp());
                for (__m256i& v : f) v = _mm256_and_si256(v, in);
            }
            for (int k = 0; k < 5; ++k) sums[k] = _mm256_add_epi64(sums[k], _mm256_sad_epu8(_mm256_abs_epi8(f[k]), zero));
        }
#endif
        int best = 0;
        uint64_t least = ~uint64_t(0);
        for (int k = 0; k < 5; ++k) {
#if DENEB_NEON
            const uint64_t sum = vaddvq_u64(sums[k]);
#else
            alignas(32) uint64_t v[4];
            _mm256_store_si256(reinterpret_cast<__m256i*>(v), sums[k]);
            const uint64_t sum = v[0] + v[1] + v[2] + v[3];
#endif
            if (sum < least) least = sum, best = k;
        }
        dst[0] = uint8_t(best);
        std::memcpy(dst + 1, best ? tried[best - 1] : row, n_);
        now_ ^= 1;
    }

private:
    static constexpr size_t kPad = 32;
    // Paeth's predictor: of a (left), b (above) and c (above left) the one nearest a + b - c, in that order when alike.
#if DENEB_NEON
    static constexpr uint8_t kRamp[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    // (In bytes: the distances to a and to b fit one, and one to c that does not is never the least at 255 either.)
    static uint8x16_t Paeth(uint8x16_t a, uint8x16_t b, uint8x16_t c)
    {
        const uint8x16_t pa = vabdq_u8(b, c), pb = vabdq_u8(a, c);
        const uint8x16_t pc = vqmovn_high_u16(vqmovn_u16(vabdq_u16(vaddl_u8(vget_low_u8(a), vget_low_u8(b)), vshll_n_u8(vget_low_u8(c), 1))),
                                              vabdq_u16(vaddl_high_u8(a, b), vshll_high_n_u8(c, 1)));
        const uint8x16_t isA = vandq_u8(vcleq_u8(pa, pb), vcleq_u8(pa, pc));
        return vbslq_u8(isA, a, vbslq_u8(vcleq_u8(pb, pc), b, c));
    }
#else
    static __m256i Ramp()
    {
        return _mm256_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29,
                                30, 31);
    }
    static __m256i Paeth(__m256i a, __m256i b, __m256i c)
    {
        const __m256i zero = _mm256_setzero_si256();
        const auto half = [](__m256i a16, __m256i b16, __m256i c16) {
            const __m256i p = _mm256_sub_epi16(b16, c16), q = _mm256_sub_epi16(a16, c16);
            const __m256i pa = _mm256_abs_epi16(p), pb = _mm256_abs_epi16(q), pc = _mm256_abs_epi16(_mm256_add_epi16(p, q));
            const __m256i least = _mm256_min_epi16(pc, _mm256_min_epi16(pa, pb));
            return _mm256_blendv_epi8(_mm256_blendv_epi8(c16, b16, _mm256_cmpeq_epi16(least, pb)), a16, _mm256_cmpeq_epi16(least, pa));
        };
        return _mm256_packus_epi16(half(_mm256_unpacklo_epi8(a, zero), _mm256_unpacklo_epi8(b, zero), _mm256_unpacklo_epi8(c, zero)),
                                   half(_mm256_unpackhi_epi8(a, zero), _mm256_unpackhi_epi8(b, zero), _mm256_unpackhi_epi8(c, zero)));
    }
#endif
    uint8_t* Line(size_t k) { return mem_.data() + k * stride_ + kPad; }
    const size_t n_, bpp_, stride_;
    Buffer mem_;  // two rows (this one and the one above), then the four filters' results
    size_t now_ = 0;
};
}  // namespace

bool EncodePng(const Image& img, Buffer& out, std::string& err, const SourceMeta* meta, Progress* progress)
{
    if (img.IsRawBayer() || img.IsCmyk()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "PNG encode: the RAW could not be developed"; return false; }
        return EncodePng(*developed, out, err, meta, progress);
    }
    if (img.type == PixelType::F32) { err = "PNG cannot store float samples (save as TIFF)"; return false; }
    const uint32_t oc = PackedChannels(img);
    const bool wide = img.type == PixelType::U16;
    const size_t bps = wide ? 2 : 1;
    const size_t rowBytes = size_t(img.width) * oc * bps;
    // CICP colour (an HDR, BT.2020, Display P3 or sRGB tag of the source) goes into cICP. Its transfer function
    // reads samples as fractions of the full range, so 10/12-bit samples (Deneb keeps them as they are, 0..1023)
    // are scaled to 16 bits; without a tag they stay as they are, with sBIT, as before. Samples above the
    // significant bits (a PNG whose sBIT describes samples already scaled) are written as they are, with sBIT.
    const ColorInfo& c = img.color;
    const bool cicp = c.Tagged();
    const uint32_t bits = std::clamp<uint32_t>(img.bitDepth, 1, 16);
    const uint32_t vmax = (1u << bits) - 1;
    bool stretch = false;
    if (cicp && wide && bits < 16) {  // the largest sample (on every thread, in bands of rows) says which it is
        const uint32_t bands = (img.height + 63) / 64;
        std::vector<uint16_t> peaks(bands, 0);
        ParallelFor(bands, [&](size_t b) {
            uint16_t m = 0;
            for (uint32_t y = uint32_t(b) * 64, y1 = std::min(img.height, y + 64); y < y1; ++y) {
                const uint16_t* r = reinterpret_cast<const uint16_t*>(img.Row(y));
                for (uint32_t x = 0; x < img.width; ++x)
                    for (uint32_t c = 0; c < oc; ++c) m = std::max(m, r[size_t(x) * img.channels + c]);
            }
            peaks[b] = m;
        });
        stretch = *std::max_element(peaks.begin(), peaks.end()) <= vmax;
    }
    // The chunks before the image data: the source's ICC profile (when it is one these pixels can carry), its EXIF
    // (orientation 1: the pixels are written as shown), and the significant bits of samples not stretched.
    const uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> head(signature, signature + 8);
    const auto chunk = [&head](const char* type, const void* data, size_t n) {
        const size_t at = head.size();
        head.resize(at + 12 + n);
        PutPngChunk(head.data() + at, type, data, n);
    };
    uint8_t ihdr[13] = {};
    PutBE32(ihdr, img.width);
    PutBE32(ihdr + 4, img.height);
    ihdr[8] = uint8_t(wide ? 16 : 8);
    ihdr[9] = uint8_t(oc == 1 ? 0 : oc == 2 ? 4 : oc == 3 ? 2 : 6);
    chunk("IHDR", ihdr, sizeof(ihdr));
    if (cicp) {  // matrix 0 and full range: the samples are RGB (or gray), decoded to the full range
        const uint8_t v[4] = {uint8_t(c.primaries), uint8_t(c.transfer), 0, 1};
        chunk("cICP", v, sizeof(v));
    }
    if (const size_t n = FittingIcc(meta, img)) {
        static constexpr char kName[] = "ICC profile";  // with its NUL, then the compression method (0)
        std::vector<uint8_t> data(sizeof(kName) + 1 + compressBound(uLong(n)));
        std::memcpy(data.data(), kName, sizeof(kName));
        uLongf packed = uLongf(data.size() - sizeof(kName) - 1);
        if (compress2(data.data() + sizeof(kName) + 1, &packed, meta->icc.data(), uLong(n), 6) == Z_OK)
            chunk("iCCP", data.data(), sizeof(kName) + 1 + packed);
    }
    if (wide && bits < 16 && !stretch) {
        const uint8_t v[4] = {uint8_t(bits), uint8_t(bits), uint8_t(bits), uint8_t(bits)};
        chunk("sBIT", v, oc);
    }
    Buffer exif;
    SavedExif(meta, img, exif);
    if (!exif.empty()) chunk("eXIf", exif.data(), exif.size());

    // The image data: one zlib stream, made in parts of about a megabyte of rows on every thread, each filtered and
    // deflated by itself (libdeflate, whose parts end at a byte: ports/libdeflate) and in an IDAT of its own. It costs a
    // part of the ratio only where the 32 KB before a part would have been looked back to.
    struct Part {
        Buffer data;        // the whole IDAT chunk
        uint32_t adler = 1;
        uint64_t raw = 0;
    };
    const uint32_t partRows = uint32_t(std::clamp<uint64_t>((uint64_t(1) << 20) / (rowBytes + 1), 1, img.height));
    const size_t count = (size_t(img.height) + partRows - 1) / partRows;
    std::vector<Part> parts(count);
    std::atomic<bool> stop{false}, failed{false};
    if (progress) progress->SetTotal(img.height);
    const auto packRow = [&](uint32_t y, uint8_t* dst) {  // as the file has it: 16-bit samples big-endian
        if (!wide) {
            PackRow<uint8_t>(img, y, dst);
            return;
        }
        uint16_t* s = reinterpret_cast<uint16_t*>(dst);
        PackRow<uint16_t>(img, y, s);
        const size_t n = size_t(img.width) * oc;
        if (stretch)
            for (size_t i = 0; i < n; ++i) s[i] = uint16_t((uint32_t(s[i]) * 65535u + vmax / 2) / vmax);
        size_t i = 0;
#if DENEB_NEON
        for (; i + 8 <= n; i += 8) vst1q_u8(dst + i * 2, vrev16q_u8(vld1q_u8(dst + i * 2)));
#endif
        for (; i < n; ++i) s[i] = uint16_t(s[i] << 8 | s[i] >> 8);
    };
    ParallelFor(count, [&](size_t k) {
        if (stop) return;
        if (progress && progress->Cancelled()) { stop = true; return; }
        try {
            libdeflate_compressor* const z = ThreadDeflater();
            const uint32_t y0 = uint32_t(k) * partRows, rows = std::min(partRows, img.height - y0);
            const bool last = k + 1 == count;
            PngFilter filter(rowBytes, oc * bps);
            if (y0) packRow(y0 - 1, filter.Above());
            Part& part = parts[k];
            part.raw = uint64_t(rows) * (rowBytes + 1);
            Buffer raw(part.raw), made;
            for (uint32_t r = 0; r < rows; ++r) {
                packRow(y0 + r, filter.Row());
                filter.Write(raw.data() + size_t(r) * (rowBytes + 1));
            }
            part.adler = libdeflate_adler32(1, raw.data(), raw.size());
            // [length "IDAT"] [zlib's header] data [Adler-32, put in below] [CRC]
            const size_t front = 8 + (k ? 0 : 2), room = libdeflate_deflate_compress_bound(z, raw.size()) + 16;
            made.Resize(front + room + 8);
            uint8_t* const p = made.data();
            // (a part that is not the last has a megabyte, or a row wider than that; a short one is an image's last)
            const size_t n = z ? last ? libdeflate_deflate_compress(z, raw.data(), raw.size(), p + front, room)
                                      : libdeflate_deflate_compress_part(z, raw.data(), raw.size(), p + front, room)
                               : 0;
            if (!n) { stop = failed = true; return; }
            std::memcpy(p + 4, "IDAT", 4);
            if (!k) p[8] = 0x78, p[9] = 0x9C;
            const size_t body = front - 8 + n + (last ? 4 : 0);
            PutBE32(p, uint32_t(body));
            if (!last) PutBE32(p + 8 + body, libdeflate_crc32(0, p + 4, 4 + body));
            part.data.Resize(8 + body + 4);  // (no larger than it is: a huge image has thousands of them)
            std::memcpy(part.data.data(), p, part.data.size());
            if (progress) progress->Add(rows);
        } catch (const std::bad_alloc&) {
            stop = failed = true;
        }
    });
    if (failed) { err = "PNG encode: out of memory"; return false; }
    if (stop || (progress && progress->Cancelled())) { err = "cancelled"; return false; }
    uint32_t adler = parts[0].adler;
    size_t total = head.size() + parts[0].data.size() + 12;
    for (size_t k = 1; k < count; ++k) {
        adler = uint32_t(adler32_combine(adler, parts[k].adler, z_off_t(parts[k].raw % 65521)));  // (only its remainder counts)
        total += parts[k].data.size();
    }
    {  // the stream's Adler-32 ends the last IDAT
        Buffer& d = parts.back().data;
        PutBE32(d.data() + d.size() - 8, adler);
        PutBE32(d.data() + d.size() - 4, libdeflate_crc32(0, d.data() + 4, d.size() - 8));
    }
    out.Resize(total);
    std::memcpy(out.data(), head.data(), head.size());
    std::vector<size_t> at(count);
    size_t next = head.size();
    for (size_t k = 0; k < count; ++k) {
        at[k] = next;
        next += parts[k].data.size();
    }
    ParallelFor(count, [&](size_t k) {
        std::memcpy(out.data() + at[k], parts[k].data.data(), parts[k].data.size());
        parts[k].data.Clear();
    });
    PutPngChunk(out.data() + next, "IEND", nullptr, 0);
    return true;
}

namespace {
// GeoTIFF's tags and GDAL's, which libtiff does not know.
void AddGeoFields(TIFF* tif)
{
    static const TIFFFieldInfo kFields[] = {
        {33550, -1, -1, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1, const_cast<char*>("ModelPixelScale")},
        {33922, -1, -1, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1, const_cast<char*>("ModelTiepoint")},
        {34264, -1, -1, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1, const_cast<char*>("ModelTransformation")},
        {34735, -1, -1, TIFF_SHORT, FIELD_CUSTOM, 1, 1, const_cast<char*>("GeoKeyDirectory")},
        {34736, -1, -1, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1, const_cast<char*>("GeoDoubleParams")},
        {34737, -1, -1, TIFF_ASCII, FIELD_CUSTOM, 1, 1, const_cast<char*>("GeoAsciiParams")},
        {42112, -1, -1, TIFF_ASCII, FIELD_CUSTOM, 1, 0, const_cast<char*>("GDALMetadata")},
        {42113, -1, -1, TIFF_ASCII, FIELD_CUSTOM, 1, 0, const_cast<char*>("GDALNoData")},
    };
    TIFFMergeFieldInfo(tif, kFields, uint32_t(std::size(kFields)));
}

// A map's place on the earth, of the pixels written (Image::geo follows them through a crop, a turn and a resize).
void SetGeoTags(TIFF* tif, const Image& img)
{
    std::vector<uint32_t> bands;
    for (uint32_t c = 0; c < (img.srcChannels >= 3 ? 3u : 1u); ++c) bands.push_back(img.BandOf(c));
    const GeoTiffTags t = MakeGeoTiffTags(*img.geo, bands);
    const auto numbers = [&](uint32_t tag, const auto& v) {
        if (!v.empty() && v.size() <= 65535) TIFFSetField(tif, tag, uint16_t(v.size()), v.data());
    };
    numbers(33550, t.scale);
    numbers(33922, t.tie);
    numbers(34264, t.matrix);
    numbers(34735, t.keys.directory);
    numbers(34736, t.keys.doubles);
    if (!t.keys.ascii.empty() && t.keys.ascii.size() < 65535)  // (with its count: some files have NULs in it)
        TIFFSetField(tif, 34737, uint16_t(t.keys.ascii.size() + 1), t.keys.ascii.c_str());
    if (!t.metadata.empty()) TIFFSetField(tif, 42112, t.metadata.c_str());
    if (img.type == PixelType::F32) {  // undefined samples (a gray map's nodata is NaN here) said to be that
        std::atomic<bool> any{false};
        const size_t n = size_t(img.width) * img.channels;
        ParallelRange(img.height, 16, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1 && !any; ++y) {
                const float* p = reinterpret_cast<const float*>(img.Row(uint32_t(y)));
                for (size_t i = 0; i < n; ++i)
                    if (std::isnan(p[i])) { any = true; break; }
            }
        });
        if (any) TIFFSetField(tif, 42113, "nan");
    }
}
}  // namespace

// A row of n samples (oc a pixel) as a TIFF's predictor leaves it for its compression (TIFFTAG_PREDICTOR): integers as
// the difference to the pixel before (2); floats with their bytes parted, the highest of every sample first, and those as
// differences (3; planes: room for a row).
static void TiffPredict(uint8_t* row, size_t n, uint32_t oc, PixelType type, uint8_t* planes)
{
#if DENEB_NEON
    // From the end, a register at a time: what a sample is taken from is not changed yet. The rest is left to the loops.
    const auto bytes = [oc](uint8_t* p, size_t& left) {
        for (; left >= size_t(oc) + 16; left -= 16) vst1q_u8(p + left - 16, vsubq_u8(vld1q_u8(p + left - 16), vld1q_u8(p + left - 16 - oc)));
    };
    if (type == PixelType::U8) {
        bytes(row, n);
    } else if (type == PixelType::U16) {
        uint16_t* const v = reinterpret_cast<uint16_t*>(row);
        for (; n >= size_t(oc) + 8; n -= 8) vst1q_u16(v + n - 8, vsubq_u16(vld1q_u16(v + n - 8), vld1q_u16(v + n - 8 - oc)));
    }
#endif
    if (type == PixelType::U8) {
        for (size_t i = n; i-- > oc;) row[i] = uint8_t(row[i] - row[i - oc]);
    } else if (type == PixelType::U16) {
        uint16_t* const v = reinterpret_cast<uint16_t*>(row);
        for (size_t i = n; i-- > oc;) v[i] = uint16_t(v[i] - v[i - oc]);
    } else {
        std::memcpy(planes, row, n * 4);
        size_t i = 0, all = n * 4;
#if DENEB_NEON
        for (; i + 16 <= n; i += 16) {
            const uint8x16x4_t v = vld4q_u8(planes + i * 4);
            for (size_t b = 0; b < 4; ++b) vst1q_u8(row + (3 - b) * n + i, v.val[b]);
        }
#endif
        for (; i < n; ++i)
            for (size_t b = 0; b < 4; ++b) row[(3 - b) * n + i] = planes[i * 4 + b];
#if DENEB_NEON
        bytes(row, all);
#endif
        for (i = all; i-- > oc;) row[i] = uint8_t(row[i] - row[i - oc]);
    }
}

bool EncodeTiff(const Image& img, const std::wstring& path, std::string& err, const SourceMeta* meta, Progress* progress)
{
    if (img.IsRawBayer()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "TIFF: the RAW could not be developed"; return false; }
        return EncodeTiff(*developed, path, err, meta, progress);
    }
    // (a BigTIFF where the offsets of a classic one, 4 GB, might not do)
    const bool big = uint64_t(img.width) * img.height * PackedChannels(img) * BytesPerSample(img.type) > uint64_t(3900) << 20;
    TIFF* tif = TIFFOpenW(path.c_str(), big ? "w8" : "w");
    if (!tif) { err = "TIFF: cannot create file"; return false; }
    if (img.geo) AddGeoFields(tif);
    const uint32_t oc = PackedChannels(img);
    const uint16_t bps = uint16_t(BytesPerSample(img.type) * 8);
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, img.width);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, img.height);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(oc));
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps);
    TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, uint16_t(img.type == PixelType::F32 ? SAMPLEFORMAT_IEEEFP : SAMPLEFORMAT_UINT));
    // CMYK: its four inks as they are (cmyk.h; 0 no ink), with their profile
    const bool cmyk = img.IsCmyk();
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, uint16_t(cmyk ? PHOTOMETRIC_SEPARATED : oc >= 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK));
    if (cmyk) TIFFSetField(tif, TIFFTAG_INKSET, uint16_t(INKSET_CMYK));
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
    TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t(COMPRESSION_ADOBE_DEFLATE));
    TIFFSetField(tif, TIFFTAG_PREDICTOR, uint16_t(img.type == PixelType::F32 ? 3 : 2));
    // Strips of about 256 KB, each deflated by itself (below), and inflated so by a reader: on every thread.
    const size_t rowBytes = size_t(img.width) * oc * (bps / 8);
    const uint32_t stripRows = uint32_t(std::clamp<uint64_t>((uint64_t(256) << 10) / rowBytes, 1, img.height));
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, stripRows);
    if (!cmyk && (oc == 2 || oc == 4)) {
        uint16_t extra = EXTRASAMPLE_UNASSALPHA;
        TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, uint16_t(1), &extra);
    }
    if (const size_t n = FittingIcc(meta, img)) TIFFSetField(tif, TIFFTAG_ICCPROFILE, uint32_t(n), meta->icc.data());
    if (meta && !meta->xmp.empty()) TIFFSetField(tif, TIFFTAG_XMLPACKET, uint32_t(meta->xmp.size()), meta->xmp.data());
    if (meta && meta->orientation > 1 && meta->orientation <= 8) TIFFSetField(tif, TIFFTAG_ORIENTATION, uint16_t(meta->orientation));
    if (img.geo) SetGeoTags(tif, img);
    bool ok = true, cancelled = false;
    if (progress) progress->SetTotal(img.height);
    // A few dozen megabytes of strips at a time, made on every thread and written in their order.
    const uint32_t strips = uint32_t((uint64_t(img.height) + stripRows - 1) / stripRows);
    const uint32_t atOnce = uint32_t(std::clamp<uint64_t>((uint64_t(64) << 20) / (rowBytes * stripRows), 1, strips));
    std::vector<Buffer> made(atOnce);
    for (uint32_t s0 = 0; s0 < strips && ok; s0 += atOnce) {
        const uint32_t n = std::min(atOnce, strips - s0);
        std::atomic<bool> failed{false};
        ParallelFor(n, [&](size_t k) {
            if (failed || (progress && progress->Cancelled())) return;
            try {
                const uint32_t y0 = (s0 + uint32_t(k)) * stripRows, rows = std::min(stripRows, img.height - y0);
                Buffer raw(rowBytes * rows), planes(bps == 32 ? rowBytes : 0);
                for (uint32_t r = 0; r < rows; ++r) {
                    uint8_t* const row = raw.data() + r * rowBytes;
                    if (img.type == PixelType::U8) PackRow<uint8_t>(img, y0 + r, row);
                    else if (img.type == PixelType::U16) PackRow<uint16_t>(img, y0 + r, reinterpret_cast<uint16_t*>(row));
                    else PackRow<float>(img, y0 + r, reinterpret_cast<float*>(row));
                    TiffPredict(row, size_t(img.width) * oc, oc, img.type, planes.data());
                }
                libdeflate_compressor* const z = ThreadDeflater();
                made[k].Resize(z ? libdeflate_zlib_compress_bound(z, raw.size()) : 0);  // (kept for the next ones)
                const size_t size = z ? libdeflate_zlib_compress(z, raw.data(), raw.size(), made[k].data(), made[k].size()) : 0;
                if (!size) failed = true;
                made[k].Resize(size);
                if (progress) progress->Add(rows);
            } catch (const std::bad_alloc&) {
                failed = true;
            }
        });
        if (progress && progress->Cancelled()) ok = !(cancelled = true);
        else if (failed) ok = false;
        for (uint32_t k = 0; k < n && ok; ++k) ok = TIFFWriteRawStrip(tif, s0 + k, made[k].data(), tmsize_t(made[k].size())) >= 0;
    }
    TIFFClose(tif);
    if (!ok) err = cancelled ? "cancelled" : "TIFF: write failed";
    if (!ok || !meta || meta->exif.empty()) return ok;
    Buffer exif;
    SavedExif(meta, img, exif);
    return exif.empty() || AddTiffExif(path, exif, err);
}

// ---- JPEG, on every thread
// libjpeg encodes on one thread, and for Huffman tables made for the image it keeps all of its coefficients in memory. But a
// restart marker stands after every row of blocks, so that a strip of rows is a JPEG of its own: each strip is encoded with
// the standard tables and its symbols counted; the tables are made of what all strips count, and every strip has its codes
// put in place of the standard ones. The file is the one libjpeg writes, byte for byte.
extern "C" void jpeg_gen_optimal_table(j_compress_ptr cinfo, JHUFF_TBL* htbl, long freq[]);  // libjpeg's own (its jchuff.h)

namespace {
struct JpegEncoder {  // libjpeg's side: its errors, and its output into out (which outlives a longjmp)
    jpeg_compress_struct ci{};
    jpeg_error_mgr errors{};
    jpeg_destination_mgr dest{};
    jmp_buf jb;
    char msg[JMSG_LENGTH_MAX] = {};
    std::vector<uint8_t>& out;

    explicit JpegEncoder(std::vector<uint8_t>& o) : out(o)
    {
        ci.err = jpeg_std_error(&errors);
        ci.client_data = this;
        errors.error_exit = [](j_common_ptr c) {
            JpegEncoder& e = *static_cast<JpegEncoder*>(c->client_data);
            (*c->err->format_message)(c, e.msg);
            longjmp(e.jb, 1);
        };
        dest.init_destination = [](j_compress_ptr c) { static_cast<JpegEncoder*>(c->client_data)->Room(0); };
        dest.empty_output_buffer = [](j_compress_ptr c) -> boolean {
            JpegEncoder& e = *static_cast<JpegEncoder*>(c->client_data);
            e.Room(e.out.size());  // (called with all of it written)
            return TRUE;
        };
        dest.term_destination = [](j_compress_ptr) {};
    }
    ~JpegEncoder() { jpeg_destroy_compress(&ci); }
    JpegEncoder(const JpegEncoder&) = delete;
    size_t Written() const { return out.size() - dest.free_in_buffer; }

private:
    void Room(size_t written)
    {
        bool ok = true;
        try {
            out.resize(std::max<size_t>(written * 2, std::max<size_t>(out.size(), 4096)));
        } catch (const std::exception&) {
            ok = false;  // (out of libjpeg by its own way, not by an exception through it)
        }
        if (!ok) {
            std::strcpy(msg, "out of memory");
            longjmp(jb, 1);
        }
        dest.next_output_byte = out.data() + written;
        dest.free_in_buffer = out.size() - written;
    }
};

struct JpegCounts {
    uint32_t n[2][2][256] = {};  // by DC / AC, table (0 luma, 1 chroma), symbol
};
struct JpegCodes {  // a table's codes, by symbol
    uint16_t code[256] = {};
    uint8_t length[256] = {};  // 0: none
    JpegCodes() = default;
    explicit JpegCodes(const JHUFF_TBL& t)
    {
        uint32_t c = 0, k = 0;
        for (int l = 1; l <= 16; ++l, c <<= 1)
            for (int i = 0; i < t.bits[l]; ++i, ++c, ++k) {
                code[t.huffval[k]] = uint16_t(c);
                length[t.huffval[k]] = uint8_t(l);
            }
    }
};
struct JpegReading {  // the table by the next bits of the stream: symbol << 8 | length
    static constexpr int kFast = 10;
    uint16_t fast[1 << kFast] = {};
    int32_t last[18] = {}, offset[17] = {};  // by length: the last code, left-aligned in 16 bits, +1; its place in huffval
    const JHUFF_TBL& t;
    explicit JpegReading(const JHUFF_TBL& table) : t(table)
    {
        uint32_t c = 0;
        int k = 0;
        for (int l = 1; l <= 16; ++l, c <<= 1) {
            offset[l] = k - int(c);
            for (int i = 0; i < t.bits[l]; ++i, ++c, ++k)
                if (l <= kFast)
                    for (uint32_t f = 0; f < 1u << (kFast - l); ++f) fast[(c << (kFast - l)) + f] = uint16_t(t.huffval[k] << 8 | l);
            last[l] = int32_t(c << (16 - l));
        }
        last[17] = 1 << 17;
    }
    uint32_t At(uint32_t bits16) const
    {
        if (const uint32_t f = fast[bits16 >> (16 - kFast)]) return f;
        int l = kFast + 1;
        while (int32_t(bits16) >= last[l]) ++l;
        if (l > 16) return 0;
        return uint32_t(t.huffval[(offset[l] + int(bits16 >> (16 - l))) & 255]) << 8 | uint32_t(l);
    }
};

struct JpegBlocks {  // of an MCU, in their order: the table of each
    uint8_t table[10] = {};
    int n = 0;
    uint32_t mcus = 0;  // in a row of them, between two restart markers
};

// A strip's symbols, one row of MCUs after another: symbol(dc / ac, table, symbol, its further bits, how many), and
// rowEnd() after each row. False: not a stream as libjpeg writes it.
template <class Symbol, class RowEnd>
bool ReadJpegScan(const uint8_t* p, const uint8_t* const end, const JpegBlocks& blocks, const JpegReading (&read)[2][2], const Symbol& symbol, const RowEnd& rowEnd)
{
    while (p < end) {
        uint64_t acc = 0;  // the next bits, from the highest on
        int have = 0;
        const auto fill = [&] {
            while (have <= 56) {
                uint32_t b = 0;  // (nothing but the marker follows: zeros, which are looked at but not used)
                if (p < end) {
                    b = *p;
                    if (b != 0xFF) ++p;
                    else if (p + 1 < end && p[1] == 0) p += 2;
                    else b = 0;
                }
                acc |= uint64_t(b) << (56 - have);
                have += 8;
            }
        };
        for (uint32_t m = 0; m < blocks.mcus; ++m)
            for (int b = 0; b < blocks.n; ++b) {
                const int t = blocks.table[b];
                for (int k = 0; k < 64;) {
                    const int ac = k ? 1 : 0;
                    if (have < 32) fill();
                    const uint32_t at = read[ac][t].At(uint32_t(acc >> 48)), length = at & 255, s = at >> 8, extra = s & 15;
                    if (!length) return false;
                    acc <<= length;
                    symbol(ac, t, s, extra ? uint32_t(acc >> (64 - extra)) : 0u, extra);
                    acc <<= extra;
                    have -= int(length + extra);
                    if (!ac) k = 1;
                    else if (extra) k += int(s >> 4) + 1;
                    else if (s == 0xF0) k += 16;
                    else break;
                }
            }
        if (!rowEnd()) return false;
        if (p < end) {
            if (p + 1 >= end || p[0] != 0xFF || p[1] < 0xD0 || p[1] > 0xD7) return false;
            p += 2;
        }
    }
    return true;
}

// Where a JPEG's compressed data begin, behind its scan's header (0: nowhere before end).
size_t JpegScanAt(const std::vector<uint8_t>& b, size_t end)
{
    for (size_t at = 2; at + 4 <= end && b[at] == 0xFF;) {
        const size_t next = at + 2 + (size_t(b[at + 2]) << 8 | b[at + 3]);
        if (b[at + 1] == 0xDA) return next <= end ? next : 0;
        at = next;
    }
    return 0;
}

struct JpegTables {  // the codes of a file's tables, out of its head
    JpegCodes codes[2][2];
    JpegTables(const std::vector<uint8_t>& head, size_t end)
    {
        for (size_t at = 2; at + 4 <= end;) {
            const size_t next = at + 2 + (size_t(head[at + 2]) << 8 | head[at + 3]);
            if (head[at + 1] == 0xC4)
                for (size_t p = at + 4; p + 17 <= next;) {
                    JHUFF_TBL t{};
                    size_t n = 0;
                    for (int l = 1; l <= 16; ++l) n += t.bits[l] = head[p + l];
                    std::memcpy(t.huffval, &head[p + 17], std::min<size_t>(n, 256));
                    codes[head[p] >> 4 & 1][head[p] & 1] = JpegCodes(t);
                    p += 17 + n;
                }
            at = next;
        }
    }
};

// Codes put after one another as JPEG has them: an FF byte followed by a 0.
struct JpegWriting {
    uint8_t* d;
    uint64_t acc = 0;
    int have = 0;
    void Put(uint32_t v, uint32_t n)
    {
        acc = acc << n | v;
        have += int(n);
        if (have >= 32) Bytes(have / 8);
    }
    void Bytes(int n)
    {
        for (; n > 0; --n) {
            have -= 8;
            const uint8_t b = uint8_t(acc >> have);
            *d++ = b;
            if (b == 0xFF) *d++ = 0;
        }
    }
    void End()  // filled up with ones to a whole byte
    {
        if (const int over = have & 7) Put((1u << (8 - over)) - 1, uint32_t(8 - over));
        Bytes(have / 8);
    }
};
}  // namespace

bool EncodeJpeg(const Image& img, int quality, Buffer& out, std::string& err, const SourceMeta* meta, Progress* progress)
{
    if (img.IsRawBayer()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "JPEG: the RAW could not be developed"; return false; }
        return EncodeJpeg(*developed, quality, out, err, meta, progress);
    }
    if (err = Lossy8Refusal(img, "JPEG"); !err.empty()) return false;
    if (img.width > 65535 || img.height > 65535) {  // the SOF fields; ports/libjpeg-turbo lifts libjpeg's 65500
        err = Format("JPEG is at most 65535 px a side, and this is %u x %u (save as PNG, TIFF or JPH)", img.width, img.height);
        return false;
    }
    // CMYK stays CMYK (cmyk.h): its inks at 8 bits, stored inverted as Adobe writes them (the Adobe marker says so),
    // with their profile.
    const bool cmyk = img.IsCmyk();
    const bool gray = img.srcChannels <= 2;
    const uint32_t oc = cmyk ? 4 : gray ? 1 : 3;
    Buffer exif;
    SavedExif(meta, img, exif);
    const size_t iccBytes = FittingIcc(meta, img);
    std::vector<uint8_t> marker;  // APP1: "Exif\0\0" and the TIFF structure, when it fits a segment
    if (!exif.empty() && FitExif(exif, 65533 - 6)) {
        marker.assign({'E', 'x', 'i', 'f', 0, 0});
        marker.insert(marker.end(), exif.data(), exif.data() + exif.size());
    }
    const auto rowAt = [&](uint32_t y, uint8_t* row) {
        if (!cmyk) return Row8(img, y, oc, row);
        const size_t n = size_t(img.width) * 4;
        if (img.type == PixelType::U8) {
            const uint8_t* s = img.Row(y);
            for (size_t i = 0; i < n; ++i) row[i] = uint8_t(255 - s[i]);
        } else {
            const uint16_t* s = reinterpret_cast<const uint16_t*>(img.Row(y));
            const uint32_t top = uint32_t(img.NominalMax());
            for (size_t i = 0; i < n; ++i) row[i] = uint8_t(255 - (std::min<uint32_t>(s[i], top) * 255u + top / 2) / top);
        }
    };
    const auto setUp = [&](jpeg_compress_struct& ci, uint32_t rows) {
        ci.image_width = img.width;
        ci.image_height = rows;
        ci.input_components = int(oc);
        ci.in_color_space = cmyk ? JCS_CMYK : gray ? JCS_GRAYSCALE : JCS_RGB;
        jpeg_set_defaults(&ci);  // (CMYK: kept as CMYK, every ink at full resolution, the Adobe marker on)
        jpeg_set_quality(&ci, std::clamp(quality, 1, 100), TRUE);
        if (!gray && !cmyk && quality >= 90) ci.comp_info[0].h_samp_factor = ci.comp_info[0].v_samp_factor = 1;  // 4:4:4
        ci.restart_in_rows = 1;  // (Deneb decodes the file on every core by them, too)
    };
    std::mutex whyMutex;
    std::string why;
    const auto failed = [&](const char* msg) {
        std::lock_guard lk(whyMutex);
        if (why.empty()) why = std::string("JPEG encode: ") + msg;
        return false;
    };
    // The rows [y0, y1) as a JPEG, with the tables ci has; or the file up to its compressed data (head), for which one row
    // is enough: tables of what was counted, the markers. size: how much of bytes it is.
    const auto encode = [&](std::vector<uint8_t>& bytes, size_t& size, uint32_t y0, uint32_t y1, const JpegCounts* head) {
        std::vector<uint8_t> row(size_t(img.width) * oc);
        JSAMPROW rows[1] = {row.data()};
        JpegEncoder e(bytes);
        if (setjmp(e.jb)) return failed(e.msg);
        jpeg_create_compress(&e.ci);
        e.ci.dest = &e.dest;
        setUp(e.ci, head ? img.height : y1 - y0);
        // An Exif file starts with its APP1; a CMYK one has no JFIF (it is not YCbCr or gray), only Adobe's marker
        e.ci.write_JFIF_header = !cmyk && marker.empty() ? TRUE : FALSE;
        for (int i = 0; i < 4 && head; ++i) {
            const uint32_t* const counted = head->n[i / 2][i % 2];
            uint64_t all = 0;
            for (int s = 0; s < 256; ++s) all += counted[s];
            if (!all) continue;
            int down = 0;  // (libjpeg adds them up in 32 bits)
            while (all >> down > uint64_t(1) << 29) ++down;
            long n[257] = {};
            for (int s = 0; s < 256; ++s)
                if (counted[s]) n[s] = long(std::max(counted[s] >> down, 1u));
            jpeg_gen_optimal_table(&e.ci, i / 2 ? e.ci.ac_huff_tbl_ptrs[i % 2] : e.ci.dc_huff_tbl_ptrs[i % 2], n);
        }
        jpeg_start_compress(&e.ci, TRUE);
        if (head && !marker.empty()) jpeg_write_marker(&e.ci, JPEG_APP0 + 1, marker.data(), unsigned(marker.size()));
        if (head && iccBytes) jpeg_write_icc_profile(&e.ci, meta->icc.data(), unsigned(iccBytes));
        for (uint32_t y = y0; y < y1; ++y) {
            rowAt(y, row.data());
            jpeg_write_scanlines(&e.ci, rows, 1);
        }
        if (!head) jpeg_finish_compress(&e.ci);
        size = e.Written();
        return true;
    };
    // The standard tables, and what an MCU is made of.
    JHUFF_TBL standard[2][2];
    JpegBlocks blocks;
    uint32_t mcuHeight = 8;
    const auto look = [&] {
        std::vector<uint8_t> none;
        JpegEncoder e(none);
        if (setjmp(e.jb)) return failed(e.msg);
        jpeg_create_compress(&e.ci);
        setUp(e.ci, img.height);
        uint32_t mcuWidth = 8;
        for (int c = 0; c < e.ci.num_components; ++c) {
            const jpeg_component_info& i = e.ci.comp_info[c];
            mcuWidth = std::max(mcuWidth, uint32_t(8 * i.h_samp_factor));
            mcuHeight = std::max(mcuHeight, uint32_t(8 * i.v_samp_factor));
            for (int b = 0; b < i.h_samp_factor * i.v_samp_factor; ++b) blocks.table[blocks.n++] = uint8_t(i.ac_tbl_no);
        }
        blocks.mcus = (img.width + mcuWidth - 1) / mcuWidth;
        for (int t = 0; t < 2; ++t) {
            standard[0][t] = *e.ci.dc_huff_tbl_ptrs[t];
            standard[1][t] = *e.ci.ac_huff_tbl_ptrs[t];
        }
        return true;
    };
    if (!look()) { err = why; return false; }
    const JpegReading read[2][2] = {{JpegReading(standard[0][0]), JpegReading(standard[0][1])}, {JpegReading(standard[1][0]), JpegReading(standard[1][1])}};

    // Strips of a multiple of eight rows of MCUs (the restart markers count to eight), of some thousands of them.
    const uint32_t stripMcus = 8 * std::max(1u, (512 + blocks.mcus - 1) / blocks.mcus), stripRows = stripMcus * mcuHeight;
    const uint32_t strips = (img.height + stripRows - 1) / stripRows, mcuRows = (img.height + mcuHeight - 1) / mcuHeight;
    struct Strip {
        std::vector<uint8_t> bytes;  // as libjpeg wrote it
        size_t scan = 0, end = 0;    // its compressed data in there
        JpegCounts counts;
        Buffer made;                 // with the image's own codes
        size_t size = 0;
    };
    if (progress) progress->SetTotal(img.height);
    try {
        std::vector<Strip> all(strips);
        std::atomic<bool> bad{false};
        const auto eachStrip = [&](const auto& work) {
            ParallelFor(strips, [&](size_t i) {
                if (bad || (progress && progress->Cancelled())) return;
                try {
                    if (!work(all[i], uint32_t(i))) bad = true;
                } catch (const std::exception& e) {
                    failed(e.what());
                    bad = true;
                }
            });
            if (progress && progress->Cancelled()) { err = "cancelled"; return false; }
            if (bad) { err = why.empty() ? "JPEG encode: not what libjpeg writes" : why; return false; }
            return true;
        };
        if (!eachStrip([&](Strip& s, uint32_t i) {
                const uint32_t y0 = i * stripRows, y1 = std::min(img.height, y0 + stripRows);
                if (!encode(s.bytes, s.end, y0, y1, nullptr)) return false;
                s.scan = JpegScanAt(s.bytes, s.end);
                s.end -= 2;  // (the end marker)
                uint32_t rows = 0;
                const bool whole = s.scan && ReadJpegScan(s.bytes.data() + s.scan, s.bytes.data() + s.end, blocks, read,
                    [&](int ac, int t, uint32_t symbol, uint32_t, uint32_t) { ++s.counts.n[ac][t][symbol]; }, [&] { ++rows; return true; });
                if (progress) progress->Add(y1 - y0);
                return whole && rows == std::min(stripMcus, mcuRows - i * stripMcus);
            })) return false;
        JpegCounts counts;
        for (const Strip& s : all)
            for (size_t k = 0; k < sizeof counts.n / 4; ++k) (&counts.n[0][0][0])[k] += (&s.counts.n[0][0][0])[k];
        std::vector<uint8_t> head;
        size_t headBytes = 0;
        if (!encode(head, headBytes, 0, 1, &counts)) { err = why; return false; }
        headBytes = JpegScanAt(head, headBytes);
        if (!headBytes) { err = "JPEG encode: no scan"; return false; }
        const JpegTables own(head, headBytes);
        if (!eachStrip([&](Strip& s, uint32_t i) {
                uint64_t bits = 0;
                for (int k = 0; k < 4; ++k)
                    for (uint32_t c = 0; c < 256; ++c) bits += uint64_t(s.counts.n[k / 2][k % 2][c]) * (own.codes[k / 2][k % 2].length[c] + (c & 15));
                s.made.Resize(size_t(bits / 8) * 2 + size_t(stripMcus) * 4 + 16);  // (were every byte an FF)
                JpegWriting w{s.made.data()};
                uint32_t row = i * stripMcus;
                ReadJpegScan(s.bytes.data() + s.scan, s.bytes.data() + s.end, blocks, read,
                    [&](int ac, int t, uint32_t symbol, uint32_t further, uint32_t n) {
                        const JpegCodes& c = own.codes[ac][t];
                        w.Put(uint32_t(c.code[symbol]) << n | further, c.length[symbol] + n);
                    },
                    [&] {
                        w.End();
                        if (++row < mcuRows) {
                            *w.d++ = 0xFF;
                            *w.d++ = uint8_t(0xD0 + ((row - 1) & 7));
                        }
                        return true;
                    });
                s.size = size_t(w.d - s.made.data());
                std::vector<uint8_t>().swap(s.bytes);
                return true;
            })) return false;
        size_t total = headBytes + 2;
        std::vector<size_t> at(strips);
        for (uint32_t i = 0; i < strips; ++i) at[i] = std::exchange(total, total + all[i].size) - 2;
        out.Resize(total);
        std::memcpy(out.data(), head.data(), headBytes);
        ParallelFor(strips, [&](size_t i) { std::memcpy(out.data() + at[i], all[i].made.data(), all[i].size); });
        out.data()[total - 2] = 0xFF;
        out.data()[total - 1] = 0xD9;
    } catch (const std::exception& e) {
        err = std::string("JPEG encode: ") + e.what();
        return false;
    }
    return true;
}

bool EncodeWebp(const Image& img, int quality, bool lossless, Buffer& out, std::string& err, const SourceMeta* meta, Progress* progress)
{
    if (img.IsRawBayer() || img.IsCmyk()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "WebP: the RAW could not be developed"; return false; }
        return EncodeWebp(*developed, quality, lossless, out, err, meta, progress);
    }
    if (err = Lossy8Refusal(img, "WebP"); !err.empty()) return false;
    if (img.width > WEBP_MAX_DIMENSION || img.height > WEBP_MAX_DIMENSION) {
        err = Format("WebP is at most %d px a side, and this is %u x %u (save as PNG, TIFF, JPH or JPEG)", WEBP_MAX_DIMENSION,
                     img.width, img.height);
        return false;
    }
    const bool alpha = img.srcChannels == 2 || img.srcChannels == 4;
    const uint32_t oc = alpha ? 4 : 3;
    WebPConfig config;
    if (!WebPConfigInit(&config)) { err = "WebP: library version mismatch"; return false; }
    config.lossless = lossless ? 1 : 0;
    // libwebp encodes in one thread, so its methods (0 quickest .. 6) are the time a file takes. Lossy at 2: 2.5 times as
    // quick as its default, 4, for a file up to 5 % larger and 0.3 dB more error (two photos), and one pass at any size (from
    // 3 on it starts over when a large image's modes do not fit their 512 KB). Lossless at 1, trying the least it can
    // (quality 0): 2.5 times as quick as 4 at 75, up to 7 % larger.
    config.quality = lossless ? 0.0f : float(std::clamp(quality, 1, 100));
    config.method = lossless ? 1 : 2;
    config.thread_level = 1;
    WebPPicture pic;
    if (!WebPPictureInit(&pic)) { err = "WebP: library version mismatch"; return false; }
    pic.width = int(img.width);
    pic.height = int(img.height);
    pic.use_argb = lossless ? 1 : 0;
    bool imported = false;
    {
        // The 8-bit pixels, on every core, then taken in by libwebp (and freed: it keeps its own copy).
        const size_t stride = size_t(img.width) * oc;
        std::vector<uint8_t> px(stride * img.height);
        ParallelRange(img.height, 64, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1; ++y) Row8(img, uint32_t(y), oc, px.data() + y * stride);
        });
        imported = alpha ? WebPPictureImportRGBA(&pic, px.data(), int(stride)) : WebPPictureImportRGB(&pic, px.data(), int(stride));
    }
    if (!imported) {
        WebPPictureFree(&pic);
        err = "WebP: out of memory";
        return false;
    }
    WebPMemoryWriter writer;
    WebPMemoryWriterInit(&writer);
    pic.writer = WebPMemoryWrite;
    pic.custom_ptr = &writer;
    struct Hook {
        Progress* progress;
        int at = 0;
    } hook{progress};
    pic.user_data = &hook;
    pic.progress_hook = [](int percent, const WebPPicture* p) -> int {
        Hook& h = *static_cast<Hook*>(p->user_data);
        if (!h.progress) return 1;
        if (percent > h.at) {
            h.progress->Add(uint64_t(percent - h.at));
            h.at = percent;
        }
        return h.progress->Cancelled() ? 0 : 1;
    };
    if (progress) progress->SetTotal(100);
    const bool encoded = WebPEncode(&config, &pic) != 0;
    const WebPEncodingError code = pic.error_code;
    WebPPictureFree(&pic);
    if (!encoded) {
        WebPMemoryWriterClear(&writer);
        err = code == VP8_ENC_ERROR_USER_ABORT ? "cancelled" : Format("WebP encode: error %d", int(code));
        return false;
    }
    // The ICC profile and EXIF as chunks of the extended format (WebPMux writes VP8X and its flags).
    Buffer exif;
    SavedExif(meta, img, exif);
    const size_t iccBytes = FittingIcc(meta, img);
    if (exif.empty() && !iccBytes) {
        out.Resize(writer.size);
        std::memcpy(out.data(), writer.mem, writer.size);
        WebPMemoryWriterClear(&writer);
        return true;
    }
    WebPMux* mux = WebPMuxNew();
    const WebPData image{writer.mem, writer.size};
    WebPMuxError e = mux ? WebPMuxSetImage(mux, &image, 0) : WEBP_MUX_MEMORY_ERROR;
    if (e == WEBP_MUX_OK && iccBytes) {
        const WebPData icc{meta->icc.data(), iccBytes};
        e = WebPMuxSetChunk(mux, "ICCP", &icc, 0);
    }
    if (e == WEBP_MUX_OK && !exif.empty()) {
        const WebPData tiff{exif.data(), exif.size()};
        e = WebPMuxSetChunk(mux, "EXIF", &tiff, 0);
    }
    WebPData assembled;
    WebPDataInit(&assembled);
    if (e == WEBP_MUX_OK) e = WebPMuxAssemble(mux, &assembled);
    if (mux) WebPMuxDelete(mux);
    WebPMemoryWriterClear(&writer);
    if (e != WEBP_MUX_OK) {
        WebPDataClear(&assembled);
        err = Format("WebP: metadata not written (mux error %d)", int(e));
        return false;
    }
    out.Resize(assembled.size);
    std::memcpy(out.data(), assembled.bytes, assembled.size);
    WebPDataClear(&assembled);
    return true;
}

// Channel c of a row of n pixels (ch samples each) as OpenJPH takes it: 32-bit integers.
template <typename T>
static void Widen(const T* row, uint32_t n, uint32_t ch, uint32_t c, int32_t* dst)
{
    uint32_t x = 0;
#if DENEB_NEON
    const auto put = [&](uint16x8_t v) {
        vst1q_s32(dst + x, vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(v))));
        vst1q_s32(dst + x + 4, vreinterpretq_s32_u32(vmovl_high_u16(v)));
        x += 8;
    };
    if (ch == 4 || ch == 1) {
        while (x + 16 <= n) {
            const T* const s = row + size_t(x) * ch;
            if constexpr (sizeof(T) == 1) {
                const uint8x16_t v = ch == 1 ? vld1q_u8(s) : vld4q_u8(s).val[c];
                put(vmovl_u8(vget_low_u8(v)));
                put(vmovl_high_u8(v));
            } else {
                put(ch == 1 ? vld1q_u16(s) : vld4q_u16(s).val[c]);
            }
        }
    }
#endif
    for (; x < n; ++x) dst[x] = row[size_t(x) * ch + c];
}

bool EncodeJph(const Image& img, Buffer& out, std::string& err, Progress* progress)
{
    if (img.IsRawBayer() || img.IsCmyk()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "JPH export: the RAW could not be developed"; return false; }
        return EncodeJph(*developed, out, err, progress);
    }
    if (img.type == PixelType::F32) { err = "JPH export supports 8/16-bit integer images"; return false; }
    const uint32_t nc = PackedChannels(img);
    const uint32_t bits = img.type == PixelType::U8 ? 8 : std::clamp<uint32_t>(img.bitDepth, 9, 16);
    try {
        ojph::codestream cs;
        ojph::param_siz siz = cs.access_siz();
        siz.set_image_extent(ojph::point(img.width, img.height));
        siz.set_num_components(nc);
        for (uint32_t c = 0; c < nc; ++c) siz.set_component(c, ojph::point(1, 1), bits, false);
        siz.set_image_offset(ojph::point(0, 0));
        siz.set_tile_size(ojph::size(std::min(img.width, 4096u), std::min(img.height, 4096u)));
        siz.set_tile_offset(ojph::point(0, 0));
        ojph::param_cod cod = cs.access_cod();
        cod.set_reversible(true);
        cod.set_color_transform(nc >= 3);
        cod.set_num_decomposition(5);
        cod.set_block_dims(64, 64);
        cod.set_progression_order("RPCL");
        cs.set_planar(false);
        ojph::mem_outfile mf;
        mf.open();
        cs.write_headers(&mf);
        ojph::ui32 next = 0;
        ojph::line_buf* line = cs.exchange(nullptr, next);
        if (progress) progress->SetTotal(img.height);
        for (uint32_t y = 0; y < img.height; ++y) {
            for (uint32_t c = 0; c < nc; ++c) {
                if (img.type == PixelType::U8) Widen(img.Row(y), img.width, img.channels, next, line->i32);
                else Widen(reinterpret_cast<const uint16_t*>(img.Row(y)), img.width, img.channels, next, line->i32);
                line = cs.exchange(line, next);
            }
            if (progress) {
                progress->Add(1);
                if (progress->Cancelled()) { err = "cancelled"; return false; }
            }
        }
        cs.flush();
        WrapJphBoxes(out, img.width, img.height, nc, bits, mf.get_data(), size_t(mf.tell()));
        cs.close();
        return true;
    } catch (const std::exception& e) {
        err = std::string("JPH encode: ") + e.what();
        return false;
    }
}

void WrapJphBoxes(Buffer& out, uint32_t width, uint32_t height, uint32_t components, uint32_t precision,
                  const uint8_t* codestream, size_t bytes)
{
    out.Resize(85 + bytes);  // 12 (signature) + 20 (ftyp) + 8 + 22 + 15 (jp2h) + 8 (jp2c)
    uint8_t* p = out.data();
    auto put32 = [&](uint32_t v) { p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v); p += 4; };
    auto type = [&](const char* t) { std::memcpy(p, t, 4); p += 4; };
    put32(12); type("jP  "); put32(0x0D0A870A);
    put32(20); type("ftyp"); type("jph "); put32(0); type("jph ");
    put32(8 + 22 + 15); type("jp2h");
    put32(22); type("ihdr"); put32(height); put32(width);
    *p++ = uint8_t(components >> 8); *p++ = uint8_t(components); *p++ = uint8_t(precision - 1); *p++ = 7; *p++ = 0; *p++ = 0;
    put32(15); type("colr"); *p++ = 1; *p++ = 0; *p++ = 0; put32(components >= 3 ? 16 : 17);
    put32(uint32_t(bytes + 8)); type("jp2c");
    std::memcpy(p, codestream, bytes);
}

namespace {
// Deneb's threads as libjxl's parallel runner, as many of them for each step as the thread that encodes may use then
// (MaxThreads: a file of a batch gets more when fewer are left). A cancel stops the encoding at the next step (it ends
// with an error).
JxlParallelRetCode JxlRunner(void* progress, void* opaque, JxlParallelRunInit init, JxlParallelRunFunction func, uint32_t start, uint32_t end)
{
    if (progress && static_cast<Progress*>(progress)->Cancelled()) return JXL_PARALLEL_RET_RUNNER_ERROR;
    if (start >= end) return start == end ? JXL_PARALLEL_RET_SUCCESS : JXL_PARALLEL_RET_RUNNER_ERROR;
    const uint32_t total = end - start, threads = std::min(total, MaxThreads());
    if (const JxlParallelRetCode ret = init(opaque, threads)) return ret;
    std::atomic<uint32_t> next{0};
    std::atomic<bool> failed{false};
    ParallelFor(threads, [&](size_t id) {
        while (!failed) {  // large pieces first, then smaller ones, so that all end together
            const uint32_t seen = next.load(std::memory_order_relaxed);
            if (seen >= total) break;
            const uint32_t n = std::max((total - seen) / (threads * 4), 1u), at = next.fetch_add(n, std::memory_order_relaxed);
            try {
                for (uint32_t i = at; i < std::min(at + n, total); ++i) func(opaque, start + i, id);
            } catch (const std::exception&) {
                failed = true;  // (no memory: libjxl's own vectors throw, and on a thread of the pool nothing else catches it)
            }
        }
    });
    return failed ? JXL_PARALLEL_RET_RUNNER_ERROR : JXL_PARALLEL_RET_SUCCESS;
}

// libjxl's memory: blocks a batch keeps from file to file (TakeBlock), as libjxl allocates several times its picture.
constexpr size_t kJxlBlockHead = 64;  // the block's size, before what libjxl gets
void* JxlAlloc(void*, size_t n)
{
    try {
        size_t size = 0;
        uint8_t* const p = static_cast<uint8_t*>(TakeBlock(n + kJxlBlockHead, size));
        std::memcpy(p, &size, sizeof size);
        return p + kJxlBlockHead;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}
void JxlFree(void*, void* at)
{
    if (!at) return;
    uint8_t* const p = static_cast<uint8_t*>(at) - kJxlBlockHead;
    size_t size = 0;
    std::memcpy(&size, p, sizeof size);
    GiveBlock(p, size);
}

// An image as libjxl asks for it, a part (up to 2048 x 2048 and its border) at a time: the image's own memory, or a copy
// of the part where its samples lie otherwise (a gray image stored as RGBA).
struct JxlSource {
    const Image& img;
    uint32_t colors, oc;  // the samples libjxl gets of a pixel: the colours (1 or 3), then the alpha when it has one
    bool direct;
    JxlPixelFormat format;
    std::vector<Buffer> parts;  // copies, until libjxl gives them back

    JxlSource(const Image& i, uint32_t colorSamples, bool alpha)
        : img(i), colors(colorSamples), oc(colorSamples + (alpha ? 1 : 0)), direct(i.channels == i.srcChannels || (i.channels == 4 && i.srcChannels == 3))
    {
        // (An RGB image is stored as RGBA: the fourth sample is left out by Deneb's libjxl, as the file has no alpha.)
        format = {direct ? i.channels : oc, i.type == PixelType::U8 ? JXL_TYPE_UINT8 : JXL_TYPE_UINT16, JXL_NATIVE_ENDIAN, 0};
    }
    const void* At(size_t x, size_t y, size_t w, size_t h, size_t* rowBytes)
    {
        const size_t bps = BytesPerSample(img.type);
        if (direct) {
            *rowBytes = img.RowBytes();
            return img.Row(uint32_t(y)) + x * img.channels * bps;
        }
        try {
            Buffer part(w * h * oc * bps);
            ParallelRange(uint32_t(h), 64, [&](size_t y0, size_t y1) {
                for (size_t r = y0; r < y1; ++r) {
                    const uint8_t* s = img.Row(uint32_t(y + r)) + x * img.channels * bps;
                    uint8_t* d = part.data() + r * w * oc * bps;
                    for (size_t i = 0; i < w; ++i, s += img.channels * bps, d += oc * bps) {
                        std::memcpy(d, s, colors * bps);
                        if (oc > colors) std::memcpy(d + colors * bps, s + (img.srcChannels - 1) * bps, bps);
                    }
                }
            });
            *rowBytes = w * oc * bps;
            parts.push_back(std::move(part));
            return parts.back().data();
        } catch (const std::exception&) {
            return nullptr;
        }
    }
    void Release(const void* p) { std::erase_if(parts, [p](const Buffer& b) { return b.data() == p; }); }
    JxlChunkedFrameInputSource Callbacks()
    {
        return {this,
                [](void* o, JxlPixelFormat* f) { *f = static_cast<JxlSource*>(o)->format; },
                [](void* o, size_t x, size_t y, size_t w, size_t h, size_t* rowBytes) { return static_cast<JxlSource*>(o)->At(x, y, w, h, rowBytes); },
                [](void* o, size_t, JxlPixelFormat* f) { *f = static_cast<JxlSource*>(o)->format; },
                [](void*, size_t, size_t, size_t, size_t, size_t, size_t*) -> const void* { return nullptr; },  // (none but the alpha beside the colours)
                [](void* o, const void* p) { static_cast<JxlSource*>(o)->Release(p); }};
    }
};

// The file as libjxl writes it (its header after the pixels), in one growing buffer.
struct JxlSink {
    Buffer file;
    size_t at = 0, used = 0;
    Progress* progress = nullptr;

    void* Room(size_t* size)
    {
        if (progress && progress->Cancelled()) return nullptr;
        const size_t want = at + std::max<size_t>(*size, 1);
        if (want > file.size()) {
            try {
                Buffer more(std::max(want, file.size() * 2));
                if (used) std::memcpy(more.data(), file.data(), used);
                file = std::move(more);
            } catch (const std::bad_alloc&) {
                return nullptr;
            }
        }
        *size = file.size() - at;
        return file.data() + at;
    }
    JxlEncoderOutputProcessor Callbacks()
    {
        return {this,
                [](void* o, size_t* size) { return static_cast<JxlSink*>(o)->Room(size); },
                [](void* o, size_t written) {
                    JxlSink& s = *static_cast<JxlSink*>(o);
                    s.at += written;
                    s.used = std::max(s.used, s.at);
                },
                [](void* o, uint64_t position) { static_cast<JxlSink*>(o)->at = size_t(position); },
                [](void*, uint64_t) {}};
    }
};
}  // namespace

bool EncodeJxl(const Image& img, int quality, bool lossless, Buffer& out, std::string& err, const SourceMeta* meta, Progress* progress)
{
    if (img.IsRawBayer() || img.IsCmyk()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "JPEG XL: the RAW could not be developed"; return false; }
        return EncodeJxl(*developed, quality, lossless, out, err, meta, progress);
    }
    if (img.type == PixelType::F32) { err = "JPEG XL cannot store float samples (save as TIFF)"; return false; }
    const bool alpha = img.srcChannels == 2 || img.srcChannels == 4, gray = img.srcChannels <= 2;
    const uint32_t colors = gray ? 1 : 3, oc = colors + (alpha ? 1 : 0);
    // At the precision of their type, as JPH declares them: 10..16-bit samples in their 16-bit container make a JXL
    // of that many bits, written as they are (libjxl's FROM_CODESTREAM: 4095 is white in a 12-bit file), on every core.
    // (A PNG's sBIT can say 12 of samples already scaled to 16 bits: the largest sample tells, and they are 16.)
    const uint32_t bits = img.type == PixelType::U8 ? 8 : std::clamp<uint32_t>(img.bitDepth, 9, 16);
    std::atomic<bool> over{false};  // a sample does not fit its image's bits
    if (img.type == PixelType::U16 && bits < 16) {
        ParallelRange(img.height, 64, [&](size_t y0, size_t y1) {
            const uint32_t ic = img.channels, last = img.srcChannels - 1;
            uint32_t all = 0;
            for (size_t y = y0; y < y1; ++y) {
                const uint16_t* s = reinterpret_cast<const uint16_t*>(img.Row(uint32_t(y)));
                for (uint32_t x = 0; x < img.width; ++x, s += ic) {
                    for (uint32_t c = 0; c < colors; ++c) all |= s[c];
                    if (alpha) all |= s[last];
                }
            }
            if (all >> bits) over = true;
        });
    }
    const uint32_t depth = over ? 16 : bits;
    const JxlMemoryManager memory{nullptr, JxlAlloc, JxlFree};
    JxlSource source(img, colors, alpha);
    JxlSink sink;
    sink.progress = progress;
    JxlEncoder* enc = JxlEncoderCreate(&memory);
    if (!enc) { err = "JPEG XL encode: out of memory"; return false; }
    struct Guard {
        JxlEncoder* enc;
        ~Guard() { JxlEncoderDestroy(enc); }
    } guard{enc};
    const auto fail = [&](const char* what) {
        err = Format("JPEG XL encode: %s (libjxl error %d)", what, int(JxlEncoderGetError(enc)));
        return false;
    };
    if (JxlEncoderSetParallelRunner(enc, JxlRunner, progress) != JXL_ENC_SUCCESS) return fail("the threads");
    // The room most files need (the pages of it not written cost nothing).
    sink.file.Resize(size_t(64) * 1024 + size_t(img.width) * img.height * oc * BytesPerSample(img.type) / (lossless ? 1 : 3));
    if (JxlEncoderSetOutputProcessor(enc, sink.Callbacks()) != JXL_ENC_SUCCESS) return fail("the output");
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = img.width;
    info.ysize = img.height;
    info.bits_per_sample = depth;
    info.exponent_bits_per_sample = 0;
    info.num_color_channels = colors;
    info.num_extra_channels = alpha ? 1 : 0;
    info.uses_original_profile = lossless ? JXL_TRUE : JXL_FALSE;  // lossy: libjxl's XYB
    // The turn kept in the orientation tag (the pixels not turned), as a TIFF's or a PNG's tag keeps it.
    info.orientation = meta && meta->orientation >= 1 && meta->orientation <= 8 ? JxlOrientation(meta->orientation) : JXL_ORIENT_IDENTITY;
    if (alpha) {
        info.alpha_bits = depth;
        info.alpha_exponent_bits = 0;
        info.alpha_premultiplied = JXL_FALSE;
    }
    if (img.color.peakNits > 0 && img.color.IsHdr()) info.intensity_target = img.color.peakNits;
    if (JxlEncoderSetBasicInfo(enc, &info) != JXL_ENC_SUCCESS) return fail("the image's header");
    const int level = JxlEncoderGetRequiredCodestreamLevel(enc);  // (a huge image needs level 10)
    if (level < 0) { err = Format("JPEG XL cannot hold an image this large (%u x %u): save as TIFF", img.width, img.height); return false; }
    if (level > 5 && JxlEncoderSetCodestreamLevel(enc, level) != JXL_ENC_SUCCESS) return fail("the codestream level");
    if (alpha) {
        JxlExtraChannelInfo ci;
        JxlEncoderInitExtraChannelInfo(JXL_CHANNEL_ALPHA, &ci);
        ci.bits_per_sample = depth;
        ci.exponent_bits_per_sample = 0;
        if (JxlEncoderSetExtraChannelInfo(enc, 0, &ci) != JXL_ENC_SUCCESS) return fail("the alpha channel");
    }
    // The source's ICC profile, EXIF and XMP (libspng, libwebp's mux and libtiff have the same of SourceMeta). The
    // ICC profile and the boxes need the container format around the codestream.
    Buffer exif;
    SavedExif(meta, img, exif);
    const size_t iccBytes = FittingIcc(meta, img);
    const char* const xmp = meta && !meta->xmp.empty() ? meta->xmp.c_str() : nullptr;
    const bool boxes = !exif.empty() || xmp;
    if ((iccBytes || boxes) && JxlEncoderUseContainer(enc, JXL_TRUE) != JXL_ENC_SUCCESS) return fail("the container");
    if (iccBytes) {
        if (JxlEncoderSetICCProfile(enc, meta->icc.data(), iccBytes) != JXL_ENC_SUCCESS) return fail("the ICC profile");
    } else {
        // No profile: the image's CICP colour where it has one (BT.2020, Display P3, PQ, HLG, linear ...), else sRGB.
        JxlColorEncoding ce;
        JxlColorEncodingSetToSRGB(&ce, gray ? JXL_TRUE : JXL_FALSE);
        const ColorInfo& c = img.color;
        if (c.Tagged()) {
            switch (c.primaries) {
            case ColorInfo::kBT709: ce.primaries = JXL_PRIMARIES_SRGB; break;
            case ColorInfo::kBT2020: ce.primaries = JXL_PRIMARIES_2100; break;
            case ColorInfo::kDciP3: ce.primaries = JXL_PRIMARIES_P3, ce.white_point = JXL_WHITE_POINT_DCI; break;
            case ColorInfo::kDisplayP3: ce.primaries = JXL_PRIMARIES_P3; break;
            default: break;
            }
            switch (c.transfer) {
            case 1: ce.transfer_function = JXL_TRANSFER_FUNCTION_709; break;
            case ColorInfo::kLinear: ce.transfer_function = JXL_TRANSFER_FUNCTION_LINEAR; break;
            case ColorInfo::kSrgb: ce.transfer_function = JXL_TRANSFER_FUNCTION_SRGB; break;
            case ColorInfo::kPQ: ce.transfer_function = JXL_TRANSFER_FUNCTION_PQ; break;
            case ColorInfo::kHLG: ce.transfer_function = JXL_TRANSFER_FUNCTION_HLG; break;
            case 4:
            case 5: ce.transfer_function = JXL_TRANSFER_FUNCTION_GAMMA, ce.gamma = 1.0f / c.transfer; break;
            default: break;
            }
        }
        if (JxlEncoderSetColorEncoding(enc, &ce) != JXL_ENC_SUCCESS) return fail("the colour");
    }
    if (boxes && JxlEncoderUseBoxes(enc) != JXL_ENC_SUCCESS) return fail("the metadata");
    if (!exif.empty()) {  // the Exif box: 4 bytes, the offset to the TIFF structure (0), then the structure
        std::vector<uint8_t> box(exif.size() + 4, 0);
        std::memcpy(box.data() + 4, exif.data(), exif.size());
        if (JxlEncoderAddBox(enc, "Exif", box.data(), box.size(), JXL_TRUE) != JXL_ENC_SUCCESS) return fail("the EXIF");
    }
    if (xmp && JxlEncoderAddBox(enc, "xml ", reinterpret_cast<const uint8_t*>(xmp), std::strlen(xmp), JXL_TRUE) != JXL_ENC_SUCCESS)
        return fail("the XMP");
    JxlEncoderFrameSettings* fs = JxlEncoderFrameSettingsCreate(enc, nullptr);
    if (!fs) return fail("the frame");
    if (lossless) {
        if (JxlEncoderSetFrameLossless(fs, JXL_TRUE) != JXL_ENC_SUCCESS) return fail("lossless");
        // At effort 3 (libjxl's scale, 1 quickest .. 9 slowest): a photo within a few per cent of the file its default
        // 7 makes, in a fortieth of the time (1 MP: 46 ms against 1.8 s, 2 % larger).
        if (JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_EFFORT, 3) != JXL_ENC_SUCCESS) return fail("the effort");
    } else {
        // Lossy at 5: half the default's time (45 MP: 48 s of processor time against 92), the file up to 1.5 % smaller and
        // the decoded photo within 0.3 dB of its. 3 and 4 are twice as quick again, but by the photo their files are up to
        // 25 % larger or their error 1.5 dB more.
        if (JxlEncoderSetFrameDistance(fs, JxlEncoderDistanceFromQuality(float(std::clamp(quality, 1, 100)))) != JXL_ENC_SUCCESS)
            return fail("the quality");
        if (JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_EFFORT, 5) != JXL_ENC_SUCCESS) return fail("the effort");
    }
    const JxlBitDepth bd{JXL_BIT_DEPTH_FROM_CODESTREAM, 0, 0};  // the samples as they are
    JxlEncoderSetFrameBitDepth(fs, &bd);
    // The whole of it: the pixels taken from the image as they are needed, the file into sink. (Lossy: with the graphics
    // card, where a job has it ready.)
    std::optional<jxlencgpu::Search> search;
    if (!lossless) search.emplace();
    const JxlEncoderStatus st = JxlEncoderAddChunkedFrame(fs, JXL_TRUE, source.Callbacks());
    if (progress && progress->Cancelled()) { err = "cancelled"; return false; }
    if (st != JXL_ENC_SUCCESS) return fail("encoding");
    out = std::move(sink.file);
    out.Resize(sink.used);
    return true;
}

bool EncodeBmp(const Image& img, Buffer& out, std::string& err, Progress* /*progress*/)
{
    if (img.IsRawBayer() || img.IsCmyk()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "BMP: the RAW could not be developed"; return false; }
        return EncodeBmp(*developed, out, err);
    }
    if (err = Lossy8Refusal(img, "BMP"); !err.empty()) return false;
    // Gray alone: 8 bits and a palette of 256 greys. Else 24 bits (BGR), 32 with an alpha (BGRA: a V5 header, whose
    // masks say where the alpha is).
    const uint32_t outCh = img.srcChannels == 1 ? 1 : img.srcChannels == 3 ? 3 : 4;
    const uint32_t bpp = outCh * 8, dib = bpp == 32 ? 124 : 40;  // BITMAPV5HEADER, BITMAPINFOHEADER
    const size_t offset = 14 + dib + (bpp == 8 ? 256 * 4 : 0);
    const size_t rowBytes = (size_t(img.width) * bpp + 31) / 32 * 4, imageBytes = rowBytes * img.height;
    if (offset + imageBytes > 0xFFFFFFFFull) {
        err = Format("BMP is at most 4 GB, and this is %u x %u at %u bits (save as PNG, TIFF, JPH or JPEG XL)", img.width, img.height, bpp);
        return false;
    }
    out.Resize(offset + imageBytes);
    uint8_t* p = out.data();
    const auto put16 = [&](uint32_t v) { *p++ = uint8_t(v); *p++ = uint8_t(v >> 8); };
    const auto put32 = [&](uint32_t v) { put16(v & 0xFFFF); put16(v >> 16); };
    // BITMAPFILEHEADER.
    *p++ = 'B';
    *p++ = 'M';
    put32(uint32_t(out.size()));
    put32(0);
    put32(uint32_t(offset));
    // The DIB header: the image its bottom row first (a positive height), uncompressed, no resolution given.
    put32(dib);
    put32(img.width);
    put32(img.height);
    put16(1);
    put16(bpp);
    put32(bpp == 32 ? 3 : 0);  // BI_BITFIELDS (the masks are this header's own), BI_RGB
    put32(uint32_t(imageBytes));
    put32(0);
    put32(0);
    put32(bpp == 8 ? 256 : 0);
    put32(0);
    if (bpp == 32) {
        put32(0x00FF0000);
        put32(0x0000FF00);
        put32(0x000000FF);
        put32(0xFF000000);     // B, G, R, A: where each is in a pixel's DWORD
        put32(0x57696E20);     // LCS_WINDOWS_COLOR_SPACE: sRGB, whose primaries follow
        const uint32_t xyz[9] = {20972, 10813, 983, 9830, 19661, 3277, 4915, 1966, 25887};
        for (uint32_t v : xyz) put32(v);
        put32(0);
        put32(0);
        put32(0);              // the gammas: that colour space has none of its own here
        put32(4);              // LCS_GM_IMAGES
        put32(0);
        put32(0);              // no profile: none embedded
        put32(0);
    }
    if (bpp == 8)
        for (uint32_t i = 0; i < 256; ++i) {  // an RGBQUAD: blue, green, red, reserved: the grey i
            *p++ = uint8_t(i);
            *p++ = uint8_t(i);
            *p++ = uint8_t(i);
            *p++ = 0;
        }
    // The rows bottom-up, each padded to 4 bytes (the padding zero), as BGR(A): the RGB(A) rows Row8 makes turned.
    uint8_t* const bits = out.data() + offset;
    const size_t used = size_t(img.width) * outCh;
    ParallelRange(img.height, 64, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            uint8_t* row = bits + size_t(img.height - 1 - y) * rowBytes;
            Row8(img, uint32_t(y), outCh, row);
            size_t x = 0;
#if DENEB_NEON
            for (; outCh == 3 && x + 48 <= used; x += 48) {
                uint8x16x3_t v = vld3q_u8(row + x);
                std::swap(v.val[0], v.val[2]);
                vst3q_u8(row + x, v);
            }
            for (; outCh == 4 && x + 64 <= used; x += 64) {
                uint8x16x4_t v = vld4q_u8(row + x);
                std::swap(v.val[0], v.val[2]);
                vst4q_u8(row + x, v);
            }
#endif
            if (outCh >= 3)
                for (; x < used; x += outCh) std::swap(row[x], row[x + 2]);
            std::memset(row + used, 0, rowBytes - used);
        }
    });
    return true;
}

} // namespace deneb
