// TIFF / BigTIFF via libtiff from memory. Integer samples of 8 to 64 bits (odd depths unpacked), 16/24/32/64-bit
// floats, complex samples (their amplitude), gray/RGB with any number of extra bands, a 16-bit palette; strips or
// tiles, contiguous or planar. Compressed strips/tiles decode in parallel (one TIFF handle per thread), uncompressed
// ones are read straight from the file's bytes on every thread. CMYK of four 8- or 16-bit inks is read the same way
// and kept as inks (cmyk.h). An 8-bit palette and samples of 1 to 4 bits are looked up in a table, in parallel too.
// Anything else (CMYK with extra samples or a mask, YCbCr subsampling ...) falls back to libtiff's RGBA path.
// JPEG strips/tiles are shared with nvJPEG and the integrated GPU's JPEG engine while the CPU's threads would need longer
// for what is left than the GPU for a batch; JPEG 2000 ones with nvJPEG2000 in the same way.
//
// What GeoTIFF writers put round the picture: the reduced-resolution IFDs and masks of a page are not pages (an
// overview is read in its place when a smaller picture will do; a mask becomes its alpha), GDAL_NODATA marks undefined
// samples (NaN, or transparent pixels of an RGB picture), and tiles a sparse file leaves out are undefined.
// A page too large for the memory is read a part at a time (codec/tifftiles.cpp): Image::tiles.
#include "arch.h"
#include "codec/bandmath.h"
#include "codec/codec.h"
#include "codec/igpu.h"
#include "codec/nvj2k.h"
#include "codec/nvjpg.h"
#include "codec/tiffdir.h"
#include "cmyk.h"
#include "util.h"

#include <windows.h>
#include <tiffio.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace deneb {

namespace {
struct Mem {
    const uint8_t* d;
    size_t n;
    toff_t pos;
};
tmsize_t MemRead(thandle_t h, void* buf, tmsize_t size)
{
    auto* m = static_cast<Mem*>(h);
    if (m->pos >= m->n) return 0;
    tmsize_t k = std::min<tmsize_t>(size, tmsize_t(m->n - m->pos));
    std::memcpy(buf, m->d + m->pos, size_t(k));
    m->pos += toff_t(k);
    return k;
}
tmsize_t MemWrite(thandle_t, void*, tmsize_t) { return 0; }
toff_t MemSeek(thandle_t h, toff_t off, int whence)
{
    auto* m = static_cast<Mem*>(h);
    toff_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? m->pos : toff_t(m->n);
    m->pos = base + off;
    return m->pos;
}
int MemClose(thandle_t) { return 0; }
toff_t MemSize(thandle_t h) { return toff_t(static_cast<Mem*>(h)->n); }
int MemMap(thandle_t h, void** base, toff_t* size)
{
    auto* m = static_cast<Mem*>(h);
    *base = const_cast<uint8_t*>(m->d);
    *size = toff_t(m->n);
    return 1;
}
void MemUnmap(thandle_t, void*, toff_t) {}

struct Handle {
    Mem mem;
    TIFF* tif = nullptr;
    Handle(const uint8_t* d, size_t n) : mem{d, n, 0}
    {
        tif = TIFFClientOpen("memory", "rm", &mem, MemRead, MemWrite, MemSeek, MemClose, MemSize, MemMap, MemUnmap);
    }
    ~Handle() { if (tif) TIFFClose(tif); }
    Handle(const Handle&) = delete;
};

thread_local std::string t_tiffError;
void TiffErrorHandler(const char* module, const char* fmt, va_list ap)
{
    char buf[512];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    if (t_tiffError.empty()) t_tiffError = std::string(module ? module : "TIFF") + ": " + buf;
}
void TiffWarningHandler(const char*, const char*, va_list) {}

float HalfToFloat(uint16_t h)
{
    const uint32_t sign = (h & 0x8000u) << 16, ex = (h >> 10) & 0x1Fu, man = h & 0x3FFu;
    if (ex == 0) {  // zero / subnormal
        float m = std::ldexp(float(man), -24);
        return sign ? -m : m;
    }
    uint32_t f = ex == 31 ? sign | 0x7F800000u | (man << 13) : sign | ((ex + 112u) << 23) | (man << 13);
    float v;
    std::memcpy(&v, &f, 4);
    return v;
}

// GDAL's 24-bit float: 1 sign bit, 7 exponent bits (bias 63), 16 mantissa bits.
float Float24ToFloat(uint32_t v)
{
    const uint32_t e = (v >> 16) & 0x7Fu, m = v & 0xFFFFu;
    float f;
    if (e == 0) f = std::ldexp(float(m), -62 - 16);
    else if (e == 127) f = m ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
    else f = std::ldexp(1.0f + float(m) / 65536.0f, int(e) - 63);
    return (v & 0x800000u) ? -f : f;
}

// RGB made RGBA, opaque: sixteen 8-bit pixels (eight 16-bit ones) a step by byte shuffles, reading only the n
// pixels given. swap: 16-bit samples stored big-endian.
void RgbToRgba8(const uint8_t* s, uint8_t* d, size_t n)
{
    size_t x = 0;
#if DENEB_NEON
    uint8x16x4_t to;
    to.val[3] = vdupq_n_u8(255);
    for (; x + 16 <= n; x += 16, s += 48, d += 64) {
        const uint8x16x3_t rgb = vld3q_u8(s);
        to.val[0] = rgb.val[0], to.val[1] = rgb.val[1], to.val[2] = rgb.val[2];
        vst4q_u8(d, to);
    }
#else
    const __m128i pick = _mm_setr_epi8(0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1);
    const __m128i opaque = _mm_set1_epi32(int(0xFF000000u));
    for (; x + 16 <= n; x += 16, s += 48, d += 64) {
        const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s));
        const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 16));
        const __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 32));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(d), _mm_or_si128(_mm_shuffle_epi8(a, pick), opaque));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(d + 16), _mm_or_si128(_mm_shuffle_epi8(_mm_alignr_epi8(b, a, 12), pick), opaque));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(d + 32), _mm_or_si128(_mm_shuffle_epi8(_mm_alignr_epi8(c, b, 8), pick), opaque));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(d + 48), _mm_or_si128(_mm_shuffle_epi8(_mm_srli_si128(c, 4), pick), opaque));
    }
#endif
    for (; x < n; ++x, s += 3, d += 4) {
        d[0] = s[0];
        d[1] = s[1];
        d[2] = s[2];
        d[3] = 255;
    }
}

void RgbToRgba16(const uint8_t* s, uint16_t* out, size_t n, bool swap)
{
    uint8_t* d = reinterpret_cast<uint8_t*>(out);
    size_t x = 0;
#if DENEB_NEON
    uint16x8x4_t px;
    px.val[3] = vdupq_n_u16(65535);
    for (; x + 8 <= n; x += 8, s += 48, d += 64) {
        const uint16x8x3_t rgb = vld3q_u16(reinterpret_cast<const uint16_t*>(s));
        for (int c = 0; c < 3; ++c) px.val[c] = swap ? vreinterpretq_u16_u8(vrev16q_u8(vreinterpretq_u8_u16(rgb.val[c]))) : rgb.val[c];
        vst4q_u16(reinterpret_cast<uint16_t*>(d), px);
    }
#else
    const __m128i pick = swap ? _mm_setr_epi8(1, 0, 3, 2, 5, 4, -1, -1, 7, 6, 9, 8, 11, 10, -1, -1)
                              : _mm_setr_epi8(0, 1, 2, 3, 4, 5, -1, -1, 6, 7, 8, 9, 10, 11, -1, -1);
    const __m128i opaque = _mm_set1_epi64x(int64_t(0xFFFF000000000000ull));
    for (; x + 8 <= n; x += 8, s += 48, d += 64) {
        const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s));
        const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 16));
        const __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 32));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(d), _mm_or_si128(_mm_shuffle_epi8(a, pick), opaque));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(d + 16), _mm_or_si128(_mm_shuffle_epi8(_mm_alignr_epi8(b, a, 12), pick), opaque));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(d + 32), _mm_or_si128(_mm_shuffle_epi8(_mm_alignr_epi8(c, b, 8), pick), opaque));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(d + 48), _mm_or_si128(_mm_shuffle_epi8(_mm_srli_si128(c, 4), pick), opaque));
    }
#endif
    for (; x < n; ++x, s += 6, d += 8) {
        uint16_t v[4];
        std::memcpy(v, s, 6);
        for (int c = 0; c < 3; ++c)
            if (swap) v[c] = _byteswap_ushort(v[c]);
        v[3] = 65535;
        std::memcpy(d, v, 8);
    }
}

void Copy16(const uint8_t* s, uint16_t* d, size_t n, bool swap)
{
    if (!swap) {
        std::memcpy(d, s, n * 2);
        return;
    }
    const __m128i pick = _mm_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14);
    size_t i = 0;
    for (; i + 8 <= n; i += 8)
        _mm_storeu_si128(reinterpret_cast<__m128i*>(d + i), _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 2 * i)), pick));
    for (; i < n; ++i) {
        uint16_t v;
        std::memcpy(&v, s + 2 * i, 2);
        d[i] = _byteswap_ushort(v);
    }
}

void SetTiffHandlers()
{
    static const bool s_init = [] {
        TIFFSetErrorHandler(TiffErrorHandler);
        TIFFSetWarningHandler(TiffWarningHandler);
        return true;
    }();
    (void)s_init;
}

using Level = TiffLevel;
using Page = TiffPage;

// Most bytes of a page's pixels in memory: a quarter of the computer's (at least 2 GB). A larger page is read in tiles as
// they are shown, or from an overview. DENEB_TIFF_BUDGET_MB: another budget, to try that with files of any size.
uint64_t MemoryBudget()
{
    static const uint64_t s_budget = [] {
        wchar_t mb[32] = {};
        const DWORD n = GetEnvironmentVariableW(L"DENEB_TIFF_BUDGET_MB", mb, 32);
        if (n && n < 32)
            if (const uint64_t v = std::wcstoull(mb, nullptr, 10)) return v << 20;
        MEMORYSTATUSEX ms{sizeof(ms)};
        const uint64_t total = GlobalMemoryStatusEx(&ms) ? ms.ullTotalPhys : (uint64_t(8) << 30);
        return std::max<uint64_t>(total / 4, uint64_t(2) << 30);
    }();
    return s_budget;
}

constexpr uint64_t kMostBase = uint64_t(512) << 20;  // most bytes of the picture kept in memory of a page read in tiles
// Most bytes of a page with overviews decoded whole just to be looked at (DecodeOptions::tilesWhenLarge), however much memory
// there is: some half a second's work.
uint64_t MostWhole() { return std::min(MemoryBudget(), uint64_t(2) << 30); }

// GDAL_NODATA's text as a number ("nan", "-inf", "-3.4028234663852886e+38", MSVC's "-1.#INF" ...).
bool ParseNodata(const std::string& s, double& v)
{
    if (s.empty()) return false;
    if (s.find("#INF") != std::string::npos) {
        v = s[0] == '-' ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity();
        return true;
    }
    char* end = nullptr;
    v = std::strtod(s.c_str(), &end);
    return end != s.c_str();
}

// ---- samples: what a sample is in the file, read as a number
enum class Src : uint8_t { U8, I8, U16, I16, U32, I32, U64, I64, F16, F24, F32, F64, CI16, CI32, CF32, CF64 };

size_t SrcBytes(Src s)
{
    switch (s) {
    case Src::U8: case Src::I8: return 1;
    case Src::U16: case Src::I16: case Src::F16: return 2;
    case Src::F24: return 3;
    case Src::U32: case Src::I32: case Src::F32: case Src::CI16: return 4;
    case Src::U64: case Src::I64: case Src::F64: case Src::CI32: case Src::CF32: return 8;
    case Src::CF64: return 16;
    }
    return 1;
}

template <typename T>
T LoadSwapped(const uint8_t* p, bool swap)
{
    uint8_t b[sizeof(T)];
    std::memcpy(b, p, sizeof(T));
    if (swap) std::reverse(b, b + sizeof(T));
    T v;
    std::memcpy(&v, b, sizeof(T));
    return v;
}

uint32_t Load24(const uint8_t* p, bool swap)
{
    return swap ? uint32_t(p[2]) | uint32_t(p[1]) << 8 | uint32_t(p[0]) << 16 : uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16;
}

// The sample at p: its own type for integers and floats, the amplitude (double) of a complex one.
template <Src S>
auto Read(const uint8_t* p, bool swap)
{
    if constexpr (S == Src::U8) return p[0];
    else if constexpr (S == Src::I8) return int8_t(p[0]);
    else if constexpr (S == Src::U16) return LoadSwapped<uint16_t>(p, swap);
    else if constexpr (S == Src::I16) return LoadSwapped<int16_t>(p, swap);
    else if constexpr (S == Src::U32) return LoadSwapped<uint32_t>(p, swap);
    else if constexpr (S == Src::I32) return LoadSwapped<int32_t>(p, swap);
    else if constexpr (S == Src::U64) return LoadSwapped<uint64_t>(p, swap);
    else if constexpr (S == Src::I64) return LoadSwapped<int64_t>(p, swap);
    else if constexpr (S == Src::F16) return HalfToFloat(LoadSwapped<uint16_t>(p, swap));
    else if constexpr (S == Src::F24) return Float24ToFloat(Load24(p, swap));
    else if constexpr (S == Src::F32) return LoadSwapped<float>(p, swap);
    else if constexpr (S == Src::F64) return LoadSwapped<double>(p, swap);
    else if constexpr (S == Src::CI16) return std::hypot(double(LoadSwapped<int16_t>(p, swap)), double(LoadSwapped<int16_t>(p + 2, swap)));
    else if constexpr (S == Src::CI32) return std::hypot(double(LoadSwapped<int32_t>(p, swap)), double(LoadSwapped<int32_t>(p + 4, swap)));
    else if constexpr (S == Src::CF32) return std::hypot(double(LoadSwapped<float>(p, swap)), double(LoadSwapped<float>(p + 4, swap)));
    else return std::hypot(LoadSwapped<double>(p, swap), LoadSwapped<double>(p + 8, swap));
}

// A complex sample's two parts.
template <Src S>
void ReadParts(const uint8_t* p, bool swap, double& re, double& im)
{
    if constexpr (S == Src::CI16) re = LoadSwapped<int16_t>(p, swap), im = LoadSwapped<int16_t>(p + 2, swap);
    else if constexpr (S == Src::CI32) re = LoadSwapped<int32_t>(p, swap), im = LoadSwapped<int32_t>(p + 4, swap);
    else if constexpr (S == Src::CF32) re = LoadSwapped<float>(p, swap), im = LoadSwapped<float>(p + 4, swap);
    else re = LoadSwapped<double>(p, swap), im = LoadSwapped<double>(p + 8, swap);
}

// What a complex sample is shown as besides its amplitude. No signal at all (0 + 0i, a radar scene's margins) has no
// phase and no dB: undefined.
double OfComplex(BandOp op, double re, double im)
{
    if (op == BandOp::Intensity) return re * re + im * im;
    if (re == 0 && im == 0) return std::numeric_limits<double>::quiet_NaN();
    return op == BandOp::Phase ? std::atan2(im, re) : 10.0 * std::log10(re * re + im * im);
}

struct Convert {
    bool swap = false;
    bool nodata = false;   // compare with nd (F32 output)
    double nd = 0;
    bool invert = false;   // MinIsWhite (integer output)
    uint32_t invertMax = 0;
    float scale = 1.0f;    // float output: times this (an integer alpha sample to 0..1)
    BandOp op = BandOp::Pick;  // complex samples: Db, Phase, Intensity, else the amplitude
};

// n samples src (stride ss bytes) to dst (stride ds elements) as O: uint8_t, uint16_t or float.
template <Src S, typename O>
void Run(const uint8_t* src, size_t ss, O* dst, size_t ds, uint32_t n, const Convert& k)
{
    constexpr bool kComplex = S == Src::CI16 || S == Src::CI32 || S == Src::CF32 || S == Src::CF64;
    if constexpr (kComplex) {
        if (k.op != BandOp::Pick) {
            for (uint32_t i = 0; i < n; ++i, src += ss, dst += ds) {
                double re, im;
                ReadParts<S>(src, k.swap, re, im);
                *dst = O(OfComplex(k.op, re, im));
            }
            return;
        }
    }
    for (uint32_t i = 0; i < n; ++i, src += ss, dst += ds) {
        const auto v = Read<S>(src, k.swap);
        if constexpr (std::is_same_v<O, float>) {
            float f = float(v) * k.scale;
            if constexpr (!kComplex) {
                using V = std::remove_cv_t<decltype(v)>;
                if (k.nodata && (std::is_floating_point_v<V> ? double(V(k.nd)) == double(v) : double(v) == k.nd))
                    f = std::numeric_limits<float>::quiet_NaN();
            }
            *dst = f;
        } else {
            const O o = O(v);
            *dst = k.invert ? O(k.invertMax - o) : o;
        }
    }
}

template <typename O>
void RunAny(Src s, const uint8_t* src, size_t ss, O* dst, size_t ds, uint32_t n, const Convert& k)
{
    switch (s) {
#define DENEB_SRC(x) case Src::x: Run<Src::x, O>(src, ss, dst, ds, n, k); break;
    DENEB_SRC(U8) DENEB_SRC(I8) DENEB_SRC(U16) DENEB_SRC(I16) DENEB_SRC(U32)
    DENEB_SRC(I32) DENEB_SRC(U64) DENEB_SRC(I64) DENEB_SRC(F16) DENEB_SRC(F24) DENEB_SRC(F32) DENEB_SRC(F64)
    DENEB_SRC(CI16) DENEB_SRC(CI32) DENEB_SRC(CF32) DENEB_SRC(CF64)
#undef DENEB_SRC
    }
}

// The values a source type holds (integers only; floats hold any).
bool InRange(Src s, double v)
{
    if (v != std::floor(v)) return s == Src::F16 || s == Src::F24 || s == Src::F32 || s == Src::F64;
    switch (s) {
    case Src::U8: return v >= 0 && v <= 255;
    case Src::I8: return v >= -128 && v <= 127;
    case Src::U16: return v >= 0 && v <= 65535;
    case Src::I16: return v >= -32768 && v <= 32767;
    case Src::U32: return v >= 0 && v <= 4294967295.0;
    case Src::I32: return v >= -2147483648.0 && v <= 2147483647.0;
    case Src::U64: return v >= 0;
    default: return true;
    }
}

// Unpacks n samples of bps bits (a big-endian bit stream, as TIFF packs odd depths) from the start of a row.
template <typename T>
void UnpackBits(const uint8_t* p, uint32_t bps, bool sign, size_t n, T* out)
{
    uint64_t pos = 0;
    for (size_t i = 0; i < n; ++i) {
        uint64_t v = 0;
        for (uint32_t got = 0; got < bps;) {
            const uint64_t byte = pos >> 3;
            const uint32_t off = uint32_t(pos & 7), take = std::min<uint32_t>(8 - off, bps - got);
            v = (v << take) | ((p[byte] >> (8 - off - take)) & ((1u << take) - 1));
            pos += take;
            got += take;
        }
        if (sign && bps < 64 && (v >> (bps - 1)) & 1) v |= ~uint64_t(0) << bps;
        out[i] = T(v);
    }
}

// The fields of one IFD and how its samples become Deneb's.
struct Plan {
    uint32_t w = 0, h = 0;
    uint16_t spp = 1, bps = 1, sf = SAMPLEFORMAT_UINT, photo = PHOTOMETRIC_MINISBLACK, planar = PLANARCONFIG_CONTIG,
             comp = COMPRESSION_NONE, fill = FILLORDER_MSB2LSB;
    bool direct = false;    // read here (else libtiff's RGBA path)
    bool rgb = false;
    bool palette16 = false; // a 16-bit palette: indexes to RGB
    bool table = false;     // not direct, but one sample of 1, 2, 4 or 8 bits a pixel: a palette or a gray scale looked up
    bool bits = false;      // an odd depth, unpacked first
    bool alphaSample = false;  // the first extra sample is alpha (ExtraSamples 1 or 2)
    bool complex = false;
    bool jpegYcc = false;   // JPEG strips / tiles of YCbCr, read as RGB
    Src src = Src::U8;
    bool cmyk = false;      // four inks, kept as inks
    uint32_t colorCh = 1;   // colour samples used: 1 or 3 (4: inks)
    uint32_t band[4] = {0, 1, 2, 3};  // the sample (band, 0-based) of each colour channel
    uint32_t picked = 0;    // the bands asked for and taken (DecodeOptions::bands), 0: the file's own way
    BandOp op = BandOp::Pick;  // of complex samples
    std::shared_ptr<const BandFormula> formula;  // band maths: one channel of it
    bool multiBand = false; // bands the file's own way leaves out (NIR, a stack's others): bands can be picked
    PixelType type = PixelType::U8;
    uint32_t bitDepth = 8;
    bool nodata = false;    // samples equal to nd are undefined
    double nd = 0;
};

bool MakePlan(TIFF* tif, bool nodataGiven, double nd, Plan& p, std::string& err, uint32_t bands = 0)
{
    TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &p.w);
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &p.h);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &p.spp);
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &p.bps);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLEFORMAT, &p.sf);
    TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &p.planar);
    TIFFGetFieldDefaulted(tif, TIFFTAG_COMPRESSION, &p.comp);
    TIFFGetFieldDefaulted(tif, TIFFTAG_FILLORDER, &p.fill);
    const bool photoGiven = TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &p.photo) != 0;
    if (!photoGiven) p.photo = p.spp >= 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK;
    if (!p.w || !p.h) { err = "TIFF: no image size"; return false; }
    if (p.photo == PHOTOMETRIC_YCBCR && p.comp == COMPRESSION_JPEG) {
        TIFFSetField(tif, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB);
        p.photo = PHOTOMETRIC_RGB;
        p.jpegYcc = true;
    }
    const uint16_t sf = p.sf == SAMPLEFORMAT_VOID ? SAMPLEFORMAT_UINT : p.sf;
    bool known = true;
    switch (sf) {
    case SAMPLEFORMAT_UINT:
    case SAMPLEFORMAT_INT: {
        const bool s = sf == SAMPLEFORMAT_INT;
        switch (p.bps) {
        case 8: p.src = s ? Src::I8 : Src::U8; break;
        case 16: p.src = s ? Src::I16 : Src::U16; break;
        case 32: p.src = s ? Src::I32 : Src::U32; break;
        case 64: p.src = s ? Src::I64 : Src::U64; break;
        default:  // other depths above 8 bits (24 too, as GDAL writes it): a bit stream, unpacked to 32 or 64 bits first
            known = p.bps > 8 && p.bps < 64;
            p.bits = true;
            p.src = p.bps <= 32 ? (s ? Src::I32 : Src::U32) : (s ? Src::I64 : Src::U64);
        }
        break;
    }
    case SAMPLEFORMAT_IEEEFP:
        p.src = p.bps == 16 ? Src::F16 : p.bps == 24 ? Src::F24 : p.bps == 32 ? Src::F32 : Src::F64;
        known = p.bps == 16 || p.bps == 24 || p.bps == 32 || p.bps == 64;
        break;
    case SAMPLEFORMAT_COMPLEXINT:
        p.src = p.bps == 32 ? Src::CI16 : Src::CI32;
        known = p.bps == 32 || p.bps == 64;
        p.complex = true;
        break;
    case SAMPLEFORMAT_COMPLEXIEEEFP:
        p.src = p.bps == 64 ? Src::CF32 : Src::CF64;
        known = p.bps == 64 || p.bps == 128;
        p.complex = true;
        break;
    default: known = false;
    }
    p.palette16 = p.photo == PHOTOMETRIC_PALETTE && p.bps == 16 && sf == SAMPLEFORMAT_UINT;
    uint16_t inkset = INKSET_CMYK;
    TIFFGetFieldDefaulted(tif, TIFFTAG_INKSET, &inkset);
    p.cmyk = p.photo == PHOTOMETRIC_SEPARATED && inkset == INKSET_CMYK && p.spp == 4 && (p.bps == 8 || p.bps == 16) &&
             sf == SAMPLEFORMAT_UINT;
    p.direct = known && p.spp >= 1 && p.bps >= 8 &&
               (p.cmyk || p.photo == PHOTOMETRIC_MINISBLACK || p.photo == PHOTOMETRIC_MINISWHITE || p.photo == PHOTOMETRIC_RGB || p.palette16);
    p.table = !p.direct && photoGiven && p.spp == 1 && sf == SAMPLEFORMAT_UINT && (p.bps == 1 || p.bps == 2 || p.bps == 4 || p.bps == 8) &&
              (p.photo == PHOTOMETRIC_PALETTE || p.photo == PHOTOMETRIC_MINISBLACK || p.photo == PHOTOMETRIC_MINISWHITE);
    if (!p.direct) return true;
    p.rgb = p.photo == PHOTOMETRIC_RGB && p.spp >= 3;
    p.colorCh = p.cmyk ? 4 : p.rgb || p.palette16 ? 3 : 1;
    const uint32_t fileColor = p.cmyk ? 4 : p.rgb ? 3 : 1;
    // Alpha only where the file says so: GeoTIFF's extra samples are bands (NIR, SAR VH, ...), ExtraSamples 0.
    uint16_t extra = 0;
    uint16_t* types = nullptr;
    if (p.spp > fileColor && TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &extra, &types) && extra && types)
        p.alphaSample = types[0] == EXTRASAMPLE_ASSOCALPHA || types[0] == EXTRASAMPLE_UNASSALPHA;
    // Bands asked for (each in the page): one shown grey, or three as R, G, B; no alpha then. Only a page with bands
    // its own way leaves out: an RGB(A) photo is shown as it is whatever was picked for a multi-band one.
    p.multiBand = !p.palette16 && p.spp > fileColor + (p.alphaSample ? 1u : 0u);
    const BandOp op = BandOpOf(bands);
    if (op == BandOp::Index && p.photo == PHOTOMETRIC_RGB && p.spp >= 4 && !p.alphaSample && p.multiBand) {
        // An index whose bands no name tells (TiffBandsFor): a fourth band beside RGB is the near infrared.
        const BandIndexInfo& i = IndexInfo(BandIndex((bands & 0xFF) - 1));
        const auto bandOf = [](BandRole r) { return r == BandRole::Red ? 1 : r == BandRole::Green ? 2 : r == BandRole::Blue ? 3 : r == BandRole::Nir ? 4 : 0; };
        std::string e;
        if (const int a = bandOf(i.a), b = bandOf(i.b); a && b) bands = IndexPick(BandIndex((bands & 0xFF) - 1), uint32_t(a), uint32_t(b));
    }
    if (const auto f = BandFormulaOf(bands); f && !p.cmyk && !p.palette16 &&
                                             std::all_of(f->Bands().begin(), f->Bands().end(), [&](uint32_t b) { return b < p.spp; })) {
        p.formula = f;
        p.picked = bands;
        p.alphaSample = p.rgb = false;
        p.colorCh = 1;
        p.band[0] = f->Bands()[0];
    }
    if (p.complex && (op == BandOp::Db || op == BandOp::Phase || op == BandOp::Intensity)) {
        const uint32_t b = std::max(1u, bands & 0xFF);
        if (b <= p.spp) {
            p.op = op;
            p.picked = PackOp(op, p.spp > 1 ? b : 0);
            p.alphaSample = p.rgb = false;
            p.colorCh = 1;
            p.band[0] = b - 1;
        }
    }
    if (op != BandOp::Pick) bands = 0;
    const uint32_t b1 = bands & 0xFF, b2 = bands >> 8 & 0xFF, b3 = bands >> 16 & 0xFF;
    const bool same = p.rgb && b1 == 1 && b2 == 2 && b3 == 3;  // (its own RGB already)
    if (bands && p.multiBand && !same && b1 && b1 <= p.spp && (!b2 || (b2 <= p.spp && b3 && b3 <= p.spp))) {
        p.picked = bands;
        p.alphaSample = false;
        p.band[0] = b1 - 1;
        if (b2) {
            p.rgb = true;
            p.colorCh = 3;
            p.band[1] = b2 - 1, p.band[2] = b3 - 1;
        } else {
            p.rgb = false;
            p.colorCh = 1;
        }
    }
    p.nodata = nodataGiven && !std::isnan(nd) && !p.complex && !p.palette16 && !p.cmyk && InRange(p.src, nd);
    p.nd = nd;
    // U8 / U16 kept as they are (and odd depths up to 16 bits as U16); the rest, and a gray page with undefined
    // samples (as FITS BLANK), as float with NaN. An RGB page's undefined pixels become transparent instead.
    const bool small = !p.complex && (p.src == Src::U8 || p.src == Src::U16 || (p.bits && p.bps <= 16 && sf == SAMPLEFORMAT_UINT));
    const bool toFloat = !small || p.formula || (p.nodata && !p.rgb && !p.palette16);
    p.type = toFloat ? PixelType::F32 : p.src == Src::U8 ? PixelType::U8 : PixelType::U16;
    p.bitDepth = toFloat ? 32 : p.src == Src::U8 ? 8 : p.bits ? p.bps : 16;
    return true;
}

// Which bands there are and are shown, for the picture's reader.
void SayBands(const Plan& p, Image& out)
{
    if (!p.direct) return;
    out.bandPick = p.picked;
    out.bandCount = p.multiBand ? p.spp : 0;
    out.mathBands = p.cmyk || p.palette16 ? 0 : p.spp;
    out.complexSamples = p.complex;
}

// New memory's pages made on every thread, each a run of its own, before tiles are written into it. A tile's row is less
// than a page, so tiles side by side share each one, and their threads all asking for the same new page wait for one
// another: 303 MB of a mask in 512x512 tiles took 32 threads 170 ms (8 of them 75); with the pages made first, 21.
void TouchPages(uint8_t* p, size_t n)
{
    if (n < (size_t(4) << 20)) return;
    ParallelRange(n, size_t(1) << 20, [&](size_t b, size_t e) {
        for (size_t i = b; i < e; i += 4096) *const_cast<volatile uint8_t*>(p + i) = 0;
    });
}

// The pixels of a mask IFD (1 or 8 bits) as 0 or 255, w x h; false when it is not one. Its strips / tiles are
// decoded side by side when there are many (one TIFF handle per thread). anyMasked: a pixel is 0 (a mask that
// leaves every pixel visible, as GDAL writes for a picture with no hole, need not be drawn).
bool ReadMask(const uint8_t* data, size_t size, uint32_t dir, uint32_t w, uint32_t h, Buffer& m, bool& anyMasked,
              const std::atomic<bool>* cancel)
{
    Handle hm(data, size);
    TIFF* t = hm.tif;
    if (!t || !TIFFSetDirectory(t, tdir_t(dir))) return false;
    uint32_t mw = 0, mh = 0;
    uint16_t spp = 1, bps = 1, photo = PHOTOMETRIC_MINISBLACK;
    TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &mw);
    TIFFGetField(t, TIFFTAG_IMAGELENGTH, &mh);
    TIFFGetFieldDefaulted(t, TIFFTAG_SAMPLESPERPIXEL, &spp);
    TIFFGetFieldDefaulted(t, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetField(t, TIFFTAG_PHOTOMETRIC, &photo);
    if (mw != w || mh != h || spp != 1 || (bps != 1 && bps != 8)) return false;
    const bool tiled = TIFFIsTiled(t) != 0;
    uint32_t tw = w, th = 0;
    if (tiled) {
        TIFFGetField(t, TIFFTAG_TILEWIDTH, &tw);
        TIFFGetField(t, TIFFTAG_TILELENGTH, &th);
    } else {
        TIFFGetFieldDefaulted(t, TIFFTAG_ROWSPERSTRIP, &th);
        th = std::min(th, h);
    }
    if (!tw || !th) return false;
    const tmsize_t chunkBytes = tiled ? TIFFTileSize(t) : TIFFStripSize(t);
    const size_t rowBytes = (size_t(tw) * bps + 7) / 8;
    if (chunkBytes <= 0 || size_t(chunkBytes) < rowBytes) return false;
    m.Resize(size_t(w) * h);
    if (tiled && tw < w) TouchPages(m.data(), m.size());
    const uint32_t chunks = tiled ? TIFFNumberOfTiles(t) : TIFFNumberOfStrips(t), across = tiled ? (w + tw - 1) / tw : 1;
    const bool invert = photo == PHOTOMETRIC_MINISWHITE;
    std::vector<uint64_t> counts(chunks);
    for (uint32_t c = 0; c < chunks; ++c) counts[c] = TIFFGetStrileByteCount(t, c);
    // a byte of eight 1-bit samples as eight of 0 or 255 (the first in the top bit)
    static const std::vector<uint64_t> kEight = [] {
        std::vector<uint64_t> t(256);
        for (uint32_t v = 0; v < 256; ++v)
            for (uint32_t b = 0; b < 8; ++b)
                if (v >> (7 - b) & 1) t[v] |= uint64_t(255) << (8 * b);
        return t;
    }();
    const uint8_t flip = invert ? 255 : 0;
    std::atomic<bool> masked{false};
    // chunk c from buf (r bytes; null: left out of a sparse file, masked) into m
    const auto store = [&](uint32_t c, const uint8_t* buf, size_t r) {
        const uint32_t x0 = tiled ? (c % across) * tw : 0, y0 = tiled ? (c / across) * th : c * th;
        const uint32_t cw = std::min(tw, w > x0 ? w - x0 : 0), ch = std::min(th, h > y0 ? h - y0 : 0);
        uint8_t all = 255;
        for (uint32_t yy = 0; yy < ch; ++yy) {
            uint8_t* d = m.data() + size_t(y0 + yy) * w + x0;
            if (!buf || size_t(yy + 1) * rowBytes > r) { std::memset(d, 0, cw); all = 0; continue; }
            const uint8_t* s = buf + size_t(yy) * rowBytes;
            if (bps == 8)
                for (uint32_t x = 0; x < cw; ++x) all &= d[x] = ((s[x] >= 128) != invert) ? 255 : 0;
            else {
                uint32_t x = 0;
                for (; x + 8 <= cw; x += 8) {
                    const uint8_t v = uint8_t(s[x >> 3] ^ flip);
                    all &= v == 255 ? 255 : 0;
                    std::memcpy(d + x, &kEight[v], 8);
                }
                for (; x < cw; ++x) all &= d[x] = ((((s[x >> 3] >> (7 - (x & 7))) & 1) != 0) != invert) ? 255 : 0;
            }
        }
        if (cw && ch && !all) masked = true;
    };
    std::atomic<uint32_t> next{0};
    std::atomic<bool> failed{false};
    const auto work = [&](TIFF* tt) {
        Buffer buf{size_t(chunkBytes)};
        uint32_t c;
        while ((c = next.fetch_add(1)) < chunks && !failed) {
            if (cancel && *cancel) { failed = true; return; }
            if (!counts[c]) { store(c, nullptr, 0); continue; }
            const tmsize_t r = tiled ? TIFFReadEncodedTile(tt, c, buf.data(), chunkBytes) : TIFFReadEncodedStrip(tt, c, buf.data(), chunkBytes);
            if (r < 0) { failed = true; return; }
            store(c, buf.data(), size_t(r));
        }
    };
    if (chunks >= 8 && uint64_t(w) * h >= (uint64_t(1) << 20)) {
        ParallelFor(std::min<size_t>(MaxThreads(), chunks), [&](size_t) {
            Handle local(data, size);
            if (!local.tif || !TIFFSetDirectory(local.tif, tdir_t(dir))) { failed = true; return; }
            work(local.tif);
        });
    } else work(t);
    anyMasked = masked;
    return !failed;
}

// alpha = alpha * mask (the mask 0..255), over the image's alpha channel (its last).
void ApplyMask(Image& img, const Buffer& m)
{
    const uint32_t a = img.channels - 1, oc = img.channels;
    ParallelRange(img.height, 64, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const uint8_t* mr = m.data() + y * img.width;
            uint8_t* row = img.Row(uint32_t(y));
            for (uint32_t x = 0; x < img.width; ++x) {
                const uint32_t mv = mr[x];
                if (mv == 255) continue;
                const size_t i = size_t(x) * oc + a;
                if (img.type == PixelType::U8) row[i] = uint8_t(row[i] * mv / 255);
                else if (img.type == PixelType::U16) reinterpret_cast<uint16_t*>(row)[i] = uint16_t(reinterpret_cast<uint16_t*>(row)[i] * mv / 255);
                else reinterpret_cast<float*>(row)[i] *= float(mv) / 255.0f;
            }
        }
    });
}

// A page of one sample of 1 to 8 bits a pixel (Plan::table), looked up as libtiff's RGBA reader does it, but its strips /
// tiles on every thread: RGBA, or gray when every colour of the table is (unless a mask needs the alpha). False: not
// read whole (a damaged strip, a palette missing): libtiff's reader then shows what there is.
bool DecodeTable(const uint8_t* data, size_t size, TIFF* tif, uint32_t dir, const Plan& p, bool hasMask, Image& out, const DecodeOptions* opt)
{
    const uint32_t w = p.w, h = p.h, levels = 1u << p.bps, perByte = 8 / p.bps;
    uint32_t color[256];
    bool gray = true;
    if (p.photo == PHOTOMETRIC_PALETTE) {
        uint16_t *r = nullptr, *g = nullptr, *b = nullptr;
        if (!TIFFGetField(tif, TIFFTAG_COLORMAP, &r, &g, &b) || !r || !g || !b) return false;
        uint32_t shift = 0;  // (a map of values below 256 throughout: an old writer's 8-bit one)
        for (uint32_t i = 0; i < levels; ++i)
            if (r[i] >= 256 || g[i] >= 256 || b[i] >= 256) shift = 8;
        for (uint32_t i = 0; i < levels; ++i) {
            const uint32_t cr = r[i] >> shift, cg = g[i] >> shift, cb = b[i] >> shift;
            color[i] = cr | cg << 8 | cb << 16 | 0xFF000000u;
            gray = gray && cr == cg && cg == cb;
        }
    } else {
        for (uint32_t i = 0; i < levels; ++i) {
            const uint32_t v = (p.photo == PHOTOMETRIC_MINISWHITE ? levels - 1 - i : i) * 255 / (levels - 1);
            color[i] = v * 0x010101u | 0xFF000000u;
        }
    }
    gray = gray && !hasMask;
    const bool tiled = TIFFIsTiled(tif) != 0;
    uint32_t tw = w, th = 0;
    if (tiled) {
        TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tw);
        TIFFGetField(tif, TIFFTAG_TILELENGTH, &th);
    } else {
        TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &th);
        th = std::min(th, h);
    }
    if (!tw || !th) return false;
    const size_t rowBytes = (size_t(tw) * p.bps + 7) / 8;
    const tmsize_t chunkBytes = tiled ? TIFFTileSize(tif) : TIFFStripSize(tif);
    if (chunkBytes <= 0 || size_t(chunkBytes) < rowBytes * th) return false;
    const uint32_t across = tiled ? (w + tw - 1) / tw : 1, chunks = tiled ? TIFFNumberOfTiles(tif) : TIFFNumberOfStrips(tif);
    if (chunks < uint64_t(across) * ((h + th - 1) / th)) return false;
    std::vector<uint64_t> offsets(chunks), counts(chunks);
    for (uint32_t c = 0; c < chunks; ++c) {
        offsets[c] = TIFFGetStrileOffset(tif, c);
        counts[c] = TIFFGetStrileByteCount(tif, c);
    }
    out.Allocate(w, h, gray ? 1 : 4, PixelType::U8, 8);
    if (tiled && tw < w) TouchPages(out.pixels.data(), out.pixels.size());
    // rows [r0, r1) of chunk c from buf (null: left out of a sparse file: index 0)
    const auto store = [&](uint32_t c, const uint8_t* buf, uint32_t r0, uint32_t r1) {
        const uint32_t x0 = tiled ? (c % across) * tw : 0, y0 = (tiled ? c / across : c) * th;
        if (x0 >= w || y0 >= h) return;
        const uint32_t cw = std::min(tw, w - x0);
        r1 = std::min(r1, h - y0);
        const uint32_t bps = p.bps, mask = levels - 1;
        for (uint32_t yy = r0; yy < r1; ++yy) {
            const uint8_t* s = buf ? buf + size_t(yy) * rowBytes : nullptr;
            uint8_t* row = out.Row(y0 + yy) + size_t(x0) * (gray ? 1 : 4);
            const auto run = [&](auto* o, auto of) {
                if (!s) for (uint32_t x = 0; x < cw; ++x) o[x] = of(0);
                else if (bps == 8) for (uint32_t x = 0; x < cw; ++x) o[x] = of(s[x]);
                else for (uint32_t x = 0; x < cw; ++x) o[x] = of(s[x / perByte] >> (8 - bps * (x % perByte + 1)) & mask);
            };
            if (gray) run(row, [&](uint32_t i) { return uint8_t(color[i]); });
            else run(reinterpret_cast<uint32_t*>(row), [&](uint32_t i) { return color[i]; });
        }
    };
    const auto rowsOf = [&](uint32_t c) {
        const uint32_t y0 = (tiled ? c / across : c) * th;
        return y0 < h ? std::min(th, h - y0) : 0u;
    };
    const bool large = uint64_t(w) * h >= (uint64_t(1) << 20);
    if (p.comp == COMPRESSION_NONE && p.fill == FILLORDER_MSB2LSB) {  // straight from the file's bytes
        struct Item { uint32_t c, r0, r1; };
        std::vector<Item> items;
        for (uint32_t c = 0; c < chunks; ++c) {
            const uint32_t rows = rowsOf(c);
            const uint64_t need = uint64_t(rowBytes) * rows;
            if (counts[c] && (offsets[c] >= size || need > size - offsets[c] || counts[c] < need)) return false;
            for (uint32_t r = 0; r < rows; r += 64) items.push_back({c, r, std::min(rows, r + 64)});
        }
        const auto run = [&](size_t b, size_t e) {
            for (size_t i = b; i < e; ++i) store(items[i].c, counts[items[i].c] ? data + offsets[items[i].c] : nullptr, items[i].r0, items[i].r1);
        };
        if (large) ParallelRange(items.size(), 1, run);
        else run(0, items.size());
        out.decoder = "libtiff (in place)";
    } else {
        std::atomic<uint32_t> next{0};
        std::atomic<bool> failed{false};
        // (short strips by the handful: neighbours' rows share memory pages)
        const uint32_t step = std::max(1u, std::min(64 / std::max(th, 1u), chunks / (MaxThreads() * 8)));
        const auto work = [&](TIFF* t) {
            Buffer buf{size_t(chunkBytes)};
            uint32_t b;
            while ((b = next.fetch_add(step)) < chunks && !failed)
                for (uint32_t c = b; c < std::min(chunks, b + step); ++c) {
                    if (!counts[c]) { store(c, nullptr, 0, th); continue; }
                    const tmsize_t r = tiled ? TIFFReadEncodedTile(t, c, buf.data(), chunkBytes) : TIFFReadEncodedStrip(t, c, buf.data(), chunkBytes);
                    if (r < 0 || size_t(r) < rowBytes * rowsOf(c)) { failed = true; return; }
                    store(c, buf.data(), 0, th);
                }
        };
        const bool parallel = large && chunks > 1;
        if (parallel) {
            ParallelFor(std::min<size_t>(MaxThreads(), chunks), [&](size_t) {
                Handle local(data, size);
                if (!local.tif || (dir > 0 && !TIFFSetDirectory(local.tif, tdir_t(dir)))) { failed = true; return; }
                work(local.tif);
            });
        } else work(tif);
        if (failed) return false;
        out.decoder = parallel ? "libtiff (parallel)" : "libtiff";
    }
    if (gray) out.isGray = true;
    else {
        out.srcChannels = hasMask ? 4 : 3;
        if (!hasMask && !(opt && opt->part)) CollapseGrayRGB(out);
    }
    return true;
}

std::vector<Page> PagesOfData(const uint8_t* data, size_t size)
{
    return TiffPagesOf(ScanTiffIfds([&](uint64_t at, void* dst, size_t n) {
        if (at > size || n > size - at) return false;
        std::memcpy(dst, data + at, n);
        return true;
    }, size));
}

// A strip or tile compressed as JPEG 2000 (34712), w x h at most, by Deneb's own JPEG 2000 path on the CPU: its
// samples (channels per pixel, of 8 or 16 bits) into out, rows rowBytes apart.
bool DecodeJ2kSamples(const uint8_t* d, size_t n, uint32_t w, uint32_t h, uint32_t channels, uint32_t bps, uint8_t* out,
                      size_t rowBytes, std::string& err)
{
    Image img;
    DecodeOptions opt;
    opt.j2kPath = CpuGpu::ForceCpu;
    opt.igpu = false;
    opt.computeStats = false;
    if (!DecodeJpeg2000(d, n, img, err, opt)) return false;
    const PixelType want = bps == 8 ? PixelType::U8 : PixelType::U16;
    if (img.width > w || img.height > h || (bps != 8 && bps != 16) || img.type != want || img.IsRawBayer()) {
        err = "TIFF: a JPEG 2000 strip/tile unlike the image";
        return false;
    }
    const uint32_t take = std::min(channels, img.srcChannels ? img.srcChannels : img.channels);
    const size_t b = bps / 8;
    for (uint32_t y = 0; y < img.height; ++y) {
        const uint8_t* s = img.Row(y);
        uint8_t* o = out + size_t(y) * rowBytes;
        for (uint32_t x = 0; x < img.width; ++x)
            std::memcpy(o + size_t(x) * channels * b, s + size_t(x) * img.PixelBytes(), take * b);
    }
    return true;
}
}

namespace {
// The strips / tiles still to decode, shared by the CPU's threads, which take them from the front, and the GPUs' lanes,
// which take batches from the back.
class Share {
public:
    explicit Share(uint32_t n) : v_(uint64_t(n)) {}
    bool Front(uint32_t step, uint32_t& b, uint32_t& e)
    {
        uint64_t v = v_.load();
        for (;;) {
            const uint32_t lo = uint32_t(v >> 32), hi = uint32_t(v);
            if (lo >= hi) return false;
            b = lo;
            e = std::min(hi, lo + step);
            if (v_.compare_exchange_weak(v, uint64_t(e) << 32 | hi)) return true;
        }
    }
    // Those taken from the front so far, and those left.
    uint32_t Taken() const { return uint32_t(v_.load() >> 32); }
    uint32_t Left() const { const uint64_t v = v_.load(); return uint32_t(v) - std::min(uint32_t(v), uint32_t(v >> 32)); }
    // n at once, while keep more than that are left.
    bool Back(uint32_t n, uint32_t keep, uint32_t& b, uint32_t& e)
    {
        uint64_t v = v_.load();
        for (;;) {
            const uint32_t lo = uint32_t(v >> 32), hi = uint32_t(v);
            if (hi - lo < n + keep) return false;
            b = hi - n;
            e = hi;
            if (v_.compare_exchange_weak(v, uint64_t(lo) << 32 | b)) return true;
        }
    }
private:
    std::atomic<uint64_t> v_;  // front << 32 | back
};

// A JPEG strip / tile as a GPU decoder sees it: a baseline JPEG of w x h, gray or YCbCr by its component numbers.
struct JpegKind {
    uint32_t w = 0, h = 0, nc = 0, hs = 0, vs = 0;
    bool operator==(const JpegKind& o) const { return w == o.w && h == o.h && nc == o.nc && hs == o.hs && vs == o.vs; }
};

// The strip / tile d with the file's JPEGTables (t: their bytes without SOI and EOI) put in: a whole JPEG, in out. False:
// one for the CPU (progressive, 12 bits, RGB, damaged at an end ...).
bool WholeJpeg(const uint8_t* d, size_t n, const uint8_t* t, size_t tn, std::vector<uint8_t>& out, JpegKind& k)
{
    while (n > 4 && d[n - 1] == 0) --n;  // (padding)
    if (n < 8 || d[0] != 0xFF || d[1] != 0xD8 || d[n - 2] != 0xFF || d[n - 1] != 0xD9) return false;
    bool frame = false;
    for (size_t p = 2; p + 4 <= n;) {
        if (d[p] != 0xFF) return false;
        const uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }
        const size_t len = size_t(d[p + 2]) << 8 | d[p + 3];
        if (len < 2 || p + 2 + len > n) return false;
        const uint8_t* s = d + p + 4;
        if (m == 0xC0) {
            if (len < 8 || s[0] != 8) return false;
            k.h = uint32_t(s[1]) << 8 | s[2];
            k.w = uint32_t(s[3]) << 8 | s[4];
            k.nc = s[5];
            if ((k.nc != 1 && k.nc != 3) || len < 8 + 3 * size_t(k.nc)) return false;
            k.hs = k.nc == 1 ? 1 : s[7] >> 4;
            k.vs = k.nc == 1 ? 1 : s[7] & 15;
            if (k.nc == 3 && (s[6] != 1 || s[9] != 2 || s[12] != 3 || s[10] != 0x11 || s[13] != 0x11)) return false;
            frame = true;
        } else if ((m >= 0xC1 && m <= 0xCF && m != 0xC4 && m != 0xC8) || m == 0xD9) {
            return false;
        } else if (m == 0xEE && len >= 14 && !std::memcmp(s, "Adobe", 5) && s[11] != 1) {
            return false;
        } else if (m == 0xDA) {
            if (!frame || s[0] != k.nc) return false;  // (one scan of every component)
            out.resize(n + tn);
            std::memcpy(out.data(), d, 2);
            if (tn) std::memcpy(out.data() + 2, t, tn);
            std::memcpy(out.data() + 2 + tn, d + 2, n - 2);
            return true;
        }
        p += 2 + len;
    }
    return false;
}

// Threads beside the pool's, one a GPU lane (each mostly waits for its GPU): joined at the end whatever happens.
struct LaneThreads {
    std::vector<std::thread> threads;
    ~LaneThreads() { Join(); }
    void Join()
    {
        for (std::thread& t : threads) t.join();
        threads.clear();
    }
};
}

bool WantsTiffPreview(const uint8_t* data, size_t size, uint32_t page, uint32_t side)
{
    const std::vector<Page> pages = PagesOfData(data, size);
    if (page >= pages.size()) return false;
    const Page& p = pages[page];
    const uint64_t full = uint64_t(p.full.w) * p.full.h;
    if (full < (uint64_t(64) << 20)) return false;  // (whole in some 50 ms)
    const Level* l = TiffLevelFor(p, side);
    return l && uint64_t(l->w) * l->h <= std::min<uint64_t>(full / 4, uint64_t(64) << 20);
}

bool TiffThumbIsCheap(const uint8_t* data, size_t size, uint32_t page, uint32_t side)
{
    const std::vector<Page> pages = PagesOfData(data, size);
    if (page >= pages.size()) return false;
    const Level* l = TiffLevelFor(pages[page], side);
    if (!l) l = &pages[page].full;
    return uint64_t(l->w) * l->h <= 100'000'000;
}

uint64_t TiffMemoryBudget() { return MemoryBudget(); }

uint64_t TiffDecodedBytes(const std::function<bool(uint64_t at, void* dst, size_t n)>& read, uint64_t size)
{
    std::string err;
    TiffParts parts;
    TiffParts::Shape s;
    if (!parts.FirstShape(read, size, s) || !s.w || !s.h) return 0;
    const bool rgb = (s.photo == 2 && s.spp >= 3) || s.photo == 3 || s.photo == 5 || s.photo == 6;
    uint64_t sample = s.bps <= 8 && s.sf <= 1 ? 1 : s.bps <= 16 && s.sf <= 1 ? 2 : 4;
    const uint64_t px = uint64_t(s.w) * s.h;
    if (px < (uint64_t(256) << 20)) return px * (rgb ? 4 : 1) * sample;
    // A large one: read in tiles when it is too large for the memory, its overview all there is of it then.
    TiffParts whole;
    std::string why;
    if (!whole.Open(read, size, err, true) || whole.Pages().empty()) return px * (rgb ? 4 : 1) * sample;
    const TiffPage& p = whole.Pages()[0];
    if (!p.nodata.empty() && !rgb && s.photo != 3) sample = 4;  // (floats, where the samples without data are NaN)
    const uint64_t bytes = px * (rgb ? 4 : 1) * sample;
    if (bytes <= MostWhole() || !whole.CanCut(p.full, why)) return bytes;
    uint64_t base = 0;
    for (const TiffLevel& l : p.overviews)
        if (const uint64_t b = uint64_t(l.w) * l.h * (rgb ? 4 : 1) * sample; b <= kMostBase && TiffLevelFits(p, l)) base = std::max(base, b);
    return base ? base : bytes;  // (without one it is made of all the pixels: as much work as decoding them)
}

uint32_t TiffPageDirectory(const uint8_t* data, size_t size, uint32_t page)
{
    const std::vector<Page> pages = PagesOfData(data, size);
    return page < pages.size() ? pages[page].full.dir : page;
}

bool TiffWicMayHelp(const uint8_t* data, size_t size)
{
    SetTiffHandlers();
    t_tiffError.clear();
    Handle h(data, size);
    if (!h.tif) return true;  // (WIC may read a header libtiff cannot)
    uint16_t comp = COMPRESSION_NONE, sf = SAMPLEFORMAT_UINT, bps = 1;
    TIFFGetFieldDefaulted(h.tif, TIFFTAG_COMPRESSION, &comp);
    TIFFGetFieldDefaulted(h.tif, TIFFTAG_SAMPLEFORMAT, &sf);
    TIFFGetFieldDefaulted(h.tif, TIFFTAG_BITSPERSAMPLE, &bps);
    // WIC's TIFF codec: none, CCITT, LZW, old and new JPEG, Deflate, PackBits; integers and floats up to 32 bits
    static const uint16_t kWic[] = {COMPRESSION_NONE, COMPRESSION_CCITTRLE, COMPRESSION_CCITTFAX3, COMPRESSION_CCITTFAX4,
                                    COMPRESSION_LZW, COMPRESSION_OJPEG, COMPRESSION_JPEG, COMPRESSION_ADOBE_DEFLATE,
                                    COMPRESSION_DEFLATE, COMPRESSION_PACKBITS};
    const bool codec = std::find(std::begin(kWic), std::end(kWic), comp) != std::end(kWic);
    const bool samples = (sf == SAMPLEFORMAT_UINT || sf == SAMPLEFORMAT_INT || sf == SAMPLEFORMAT_IEEEFP || sf == SAMPLEFORMAT_VOID) && bps <= 32;
    return codec && samples;
}

void TiffSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta, uint32_t page)
{
    // The ICC profile (and EXIF) of the page on screen. libtiff reads the directory, not the strips.
    SetTiffHandlers();
    t_tiffError.clear();
    Handle h(data, size);
    if (!h.tif) return;
    const uint32_t dir = TiffPageDirectory(data, size, page);
    if (dir > 0 && !TIFFSetDirectory(h.tif, tdir_t(dir))) return;
    uint32_t count = 0;
    void* icc = nullptr;
    if (TIFFGetField(h.tif, TIFFTAG_ICCPROFILE, &count, &icc) && icc && count) {
        meta.icc.Resize(count);
        std::memcpy(meta.icc.data(), icc, count);
    }
    if (meta.wantExif) TiffOwnExif(data, size, dir, meta.exif);
}

bool TiffWriteXmp(const std::wstring& path, const std::string& packet, std::string& err)
{
    // On a copy, put in place of the file once it is whole: a failure leaves the file as it was.
    return WriteFileSafely(path, err, [&](const std::wstring& tmp) {
        if (!CopyFileW(path.c_str(), tmp.c_str(), FALSE)) {
            err = "cannot copy the file";
            return false;
        }
        SetFileAttributesW(tmp.c_str(), FILE_ATTRIBUTE_NORMAL);
        SetTiffHandlers();
        t_tiffError.clear();
        TIFF* tif = TIFFOpenW(tmp.c_str(), "r+");
        if (!tif) {
            err = t_tiffError.empty() ? "TIFF: cannot open the file for writing" : t_tiffError;
            return false;
        }
        bool ok = TIFFSetField(tif, TIFFTAG_XMLPACKET, uint32_t(packet.size()), packet.data()) == 1;
        ok = ok && TIFFRewriteDirectory(tif) == 1;
        TIFFClose(tif);
        if (!ok) err = t_tiffError.empty() ? "TIFF: cannot write the directory" : t_tiffError;
        return ok;
    });
}

bool TiffSetOrientation(const std::wstring& path, int o, std::string& err)
{
    SetTiffHandlers();
    t_tiffError.clear();
    TIFF* tif = TIFFOpenW(path.c_str(), "r+");
    if (!tif) {
        err = t_tiffError.empty() ? "TIFF: cannot open the file for writing" : t_tiffError;
        return false;
    }
    bool ok = TIFFSetField(tif, TIFFTAG_ORIENTATION, uint16_t(o)) == 1;
    ok = ok && TIFFRewriteDirectory(tif) == 1;
    TIFFClose(tif);
    if (!ok) err = t_tiffError.empty() ? "TIFF: cannot write the directory" : t_tiffError;
    return ok;
}

bool DecodeTiff(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    return DecodeTiffPage(data, size, 0, out, err);
}

bool DecodeTiffPage(const uint8_t* data, size_t size, uint32_t page, Image& out, std::string& err, uint64_t maxPixels,
                    uint32_t bands, const DecodeOptions* opt)
{
    SetTiffHandlers();
    t_tiffError.clear();
    Handle h(data, size);
    if (!h.tif) { err = t_tiffError.empty() ? "TIFF: cannot open" : t_tiffError; return false; }
    TIFF* tif = h.tif;
    // The pages: every IFD but the overviews and masks of another (a file whose chain cannot be walked here: every
    // IFD libtiff finds). The first page is read exactly as a single-page file; a later one is switched to before
    // any of its fields is read.
    const std::vector<Page> pages = PagesOfData(data, size);
    const uint32_t pageCount = pages.empty() ? uint32_t(TIFFNumberOfDirectories(tif)) : uint32_t(pages.size());
    if (page >= std::max(pageCount, 1u)) {
        err = Format("TIFF: no page %u (the file has %u)", page + 1, pageCount);
        return false;
    }
    Level level{page, 0, 0, -1};
    double nd = 0;
    bool ndGiven = false;
    if (!pages.empty()) {
        level = pages[page].full;
        ndGiven = ParseNodata(pages[page].nodata, nd);
    }
    if (level.dir > 0 && !TIFFSetDirectory(tif, tdir_t(level.dir))) {
        err = t_tiffError.empty() ? Format("TIFF: no page %u (the file has %u)", page + 1, pageCount) : t_tiffError;
        return false;
    }
    Plan p;
    if (!MakePlan(tif, ndGiven, nd, p, err, bands)) return false;
    // The orientation tag (as EXIF's, which copies it), the page's (an overview may not repeat it): the pixels are
    // read as stored, then turned (libtiff's RGBA reader would flip them, but not turn them a quarter).
    uint16_t orient = ORIENTATION_TOPLEFT;
    TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &orient);
    if (orient < 1 || orient > 8) orient = ORIENTATION_TOPLEFT;
    const bool part = opt && opt->part;
    const std::atomic<bool>* cancel = opt ? opt->cancel : nullptr;
    // Too large for the memory: read in tiles as they are shown, with an overview in memory. Without that (or too large for
    // maxPixels), or when a smaller picture is all that is asked for (fitSide): an overview in its place.
    std::string levelNote;
    uint32_t fullW = 0, fullH = 0;  // (an overview's: the page's size)
    {
        const auto bytesOf = [](const Plan& q) {
            uint64_t ch = q.direct ? (q.colorCh == 3 ? 4 : q.colorCh + (q.alphaSample ? 1 : 0)) : 4;
            if (q.formula && q.planar == PLANARCONFIG_SEPARATE) ch += q.formula->Bands().size();  // (its bands beside it)
            return uint64_t(q.w) * q.h * ch * (q.direct ? BytesPerSample(q.type) : 1);
        };
        uint64_t budget = opt && opt->memoryBudget ? opt->memoryBudget : MemoryBudget();
        // (to be looked at: no more than half of what is free now, as a JPEG)
        if (opt && opt->tilesWhenLarge && !opt->memoryBudget) budget = std::min(budget, std::max(FreeMemory() / 2, uint64_t(64) << 20));
        const auto fits = [&](uint64_t px, uint64_t bytes) { return maxPixels ? px <= maxPixels : bytes <= budget; };
        const uint64_t fullPx = uint64_t(p.w) * p.h, perPixel = std::max<uint64_t>(1, bytesOf(p) / std::max<uint64_t>(fullPx, 1));
        const Level* take = nullptr;
        if (opt && opt->fitSide && !pages.empty()) {
            take = TiffLevelFor(pages[page], opt->fitSide);
            if (take && !fits(uint64_t(take->w) * take->h, uint64_t(take->w) * take->h * perPixel)) take = nullptr;
        }
        const bool reduced = take != nullptr;
        const bool tooLarge = !fits(fullPx, bytesOf(p));
        const bool overBudget = !tooLarge && opt && opt->tilesWhenLarge && !maxPixels && bytesOf(p) > BudgetFor(bytesOf(p), opt->viewBudget);
        const bool byChoice = !tooLarge && opt && opt->tilesWhenLarge && !maxPixels && bytesOf(p) > MostWhole() && !pages.empty() &&
                              !pages[page].overviews.empty();
        if (!take && (tooLarge || overBudget || byChoice) && !pages.empty()) {
            if (!maxPixels && opt && !part && !opt->sourcePath.empty()) {
                std::string why;
                if (std::shared_ptr<TileReader> tiles = OpenTiffTiles(opt->sourcePath, data, size, page, p.picked, why)) {
                    // (its overview: up to 512 MB, or as much as the page may take)
                    uint32_t shift = 0;
                    if (ImagePtr base = tiles->Base(std::min<uint64_t>(overBudget ? BudgetFor(bytesOf(p), opt->viewBudget) : budget, kMostBase), byChoice && !overBudget, shift, err, cancel, opt->progress)) {
                        out = std::move(*base);
                        out.fullWidth = tiles->Width();
                        out.fullHeight = tiles->Height();
                        out.scale = double(uint64_t(1) << shift);
                        out.orientation = orient;
                        out.page = page;
                        out.pageCount = pageCount > 1 ? pageCount : 0;
                        out.format = "TIFF";
                        if (pageCount > 1) out.details += Format(", page %u/%u", page + 1, pageCount);
                        out.details += Format(", 1/%llu of %ux%u in memory, tiles from the file", (unsigned long long)(uint64_t(1) << shift), p.w, p.h);
                        out.tiles = std::move(tiles);
                        SayBands(p, out);
                        return true;
                    }
                    if (cancel && *cancel) { err = "cancelled"; return false; }
                    why = err;
                    err.clear();
                }
                Log("TIFF: %ux%u not in tiles: %s", p.w, p.h, why.c_str());
            }
            for (const Level& l : pages[page].overviews) {
                if (!tooLarge) break;
                const uint64_t px = uint64_t(l.w) * l.h;
                if (fits(px, px * perPixel)) { take = &l; break; }
            }
        }
        if (take && TIFFSetDirectory(tif, tdir_t(take->dir))) {
            Plan q;
            if (!MakePlan(tif, ndGiven, nd, q, err, bands)) return false;
            if (reduced && take->padW && !q.direct) {  // (what pads it can be left out only there: the page itself then)
                if (!TIFFSetDirectory(tif, tdir_t(level.dir))) { err = t_tiffError; return false; }
            } else {
                if (take->padW && q.direct) q.w = take->w, q.h = take->h;  // (its last tiles read as any cut by the edge are)
                levelNote = Format("overview %ux%u of %ux%u", q.w, q.h, p.w, p.h);
                if (reduced) fullW = p.w, fullH = p.h;
                p = q;
                level = *take;
            }
        }
        if (levelNote.empty() && maxPixels && fullPx > maxPixels) {
            err = Format("TIFF: page %u is %ux%u, too large here", page + 1, p.w, p.h);
            return false;
        }
    }
    const uint32_t w = p.w, ht = p.h;
    const double tMask = NowMs();
    Buffer mask;
    bool anyMasked = false;
    const bool maskRead = level.mask >= 0 && ReadMask(data, size, uint32_t(level.mask), w, ht, mask, anyMasked, cancel);
    const bool hasMask = maskRead && (anyMasked || part);
    if (!hasMask) mask.Clear();
    const double tPixels = NowMs();
    if (p.cmyk && hasMask) p.cmyk = p.direct = false;  // (four inks leave no sample for an alpha)
    uint32_t bandsShown = 0;

    if (p.direct) {
        const bool alphaOut = p.alphaSample || hasMask || (p.nodata && p.rgb);
        out.Allocate(w, ht, p.cmyk ? 3 : p.colorCh + (alphaOut ? 1 : 0), p.type, p.bitDepth);  // (inks: looking like RGB)
        const uint32_t oc = out.channels;
        const bool pad = !alphaOut && p.colorCh == 3;  // RGB kept as RGBA: the fourth sample is left opaque
        const uint32_t alphaCh = alphaOut || pad ? p.colorCh : UINT32_MAX;
        const size_t ob = BytesPerSample(p.type), pixelBytes = out.PixelBytes();
        const bool tiled = TIFFIsTiled(tif) != 0;
        uint32_t tw = w, th = 0;
        if (tiled) {
            TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tw);
            TIFFGetField(tif, TIFFTAG_TILELENGTH, &th);
        } else {
            TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &th);
            th = std::min(th, ht);
        }
        if (!tw || !th) { err = "TIFF: bad strip/tile size"; return false; }
        if (tiled && tw < w) TouchPages(out.pixels.data(), out.pixels.size());
        const bool separate = p.planar == PLANARCONFIG_SEPARATE && p.spp > 1;
        const uint32_t nChunks = tiled ? TIFFNumberOfTiles(tif) : TIFFNumberOfStrips(tif);
        const uint32_t tilesAcross = tiled ? (w + tw - 1) / tw : 1;
        const uint32_t chunksPerPlane = separate ? std::max(1u, nChunks / p.spp) : nChunks;
        const uint32_t spc = separate ? 1 : p.spp;  // samples per pixel within a chunk
        const size_t rowBytes = (uint64_t(tw) * spc * p.bps + 7) / 8;
        const tmsize_t libChunk = tiled ? TIFFTileSize(tif) : TIFFStripSize(tif);
        if (libChunk <= 0) { err = t_tiffError.empty() ? "TIFF: bad strip/tile size" : t_tiffError; return false; }
        const size_t chunkBytes = std::max<size_t>(size_t(libChunk), rowBytes * th);
        const size_t sb = p.bits ? (p.bps <= 32 ? 4 : 8) : SrcBytes(p.src);  // bytes of a sample as read
        uint16_t* cmap[3] = {};
        if (p.palette16 && !TIFFGetField(tif, TIFFTAG_COLORMAP, &cmap[0], &cmap[1], &cmap[2])) { err = "TIFF: palette without a colour map"; return false; }
        bandsShown = (p.palette16 ? 1 : p.colorCh) + (p.alphaSample ? 1 : 0);
        // 8- or 16-bit samples as they are, each of the pixel's kept in its place (or RGB made RGBA): whole rows.
        bool wholePixels = !separate && !p.palette16 && !p.bits && !p.nodata && !hasMask && p.photo != PHOTOMETRIC_MINISWHITE &&
                           ((p.type == PixelType::U8 && p.src == Src::U8) || (p.type == PixelType::U16 && p.src == Src::U16)) &&
                           p.spp == p.colorCh + (p.alphaSample ? 1u : 0u);
        for (uint32_t d = 0; d < p.colorCh; ++d) wholePixels = wholePixels && p.band[d] == d;
        // The same but for a mask's alpha: RGB made RGBA, then the mask's row put over it where it hides something.
        bool maskedRgb = hasMask && p.colorCh == 3 && p.spp == 3 && !p.alphaSample && !separate && !p.palette16 && !p.bits && !p.nodata &&
                         ((p.type == PixelType::U8 && p.src == Src::U8) || (p.type == PixelType::U16 && p.src == Src::U16));
        for (uint32_t d = 0; d < 3; ++d) maskedRgb = maskedRgb && p.band[d] == d;
        const auto maskRow = [&](uint8_t* row, uint32_t x0, uint32_t y, uint32_t cw) {
            const uint8_t* mr = mask.data() + size_t(y) * w + x0;
            uint32_t x = 0;
            const auto put = [&](uint32_t i) {
                if (p.type == PixelType::U8) row[size_t(i) * 4 + 3] = mr[i];
                else reinterpret_cast<uint16_t*>(row)[size_t(i) * 4 + 3] = mr[i] ? 65535 : 0;
            };
            for (; x + 8 <= cw; x += 8) {
                uint64_t v;
                std::memcpy(&v, mr + x, 8);
                if (v != ~uint64_t(0))
                    for (uint32_t i = x; i < x + 8; ++i) put(i);
            }
            for (; x < cw; ++x) put(x);
        };
        const uint32_t fileColor = p.cmyk ? 4 : p.rgb ? 3 : 1;
        const uint32_t alphaSampleIndex = fileColor;  // (the first extra sample)
        const bool swapped = TIFFIsByteSwapped(tif) != 0;
        std::vector<Buffer> planes;  // band maths over planes kept apart: each of its bands whole, w x ht floats
        if (p.formula && separate)
            for (size_t i = 0; i < p.formula->Bands().size(); ++i) planes.emplace_back(size_t(w) * ht * sizeof(float));
        // The rows [r0, r1) of chunk c, from buf (its rows rowBytes apart; null: a chunk the file leaves out).
        // fileBytes: straight from the file, in its byte order. rgba: an RGB chunk with a fourth byte a pixel, as the
        // iGPU gives it.
        const auto storeRows = [&](uint32_t c, const uint8_t* buf, uint32_t r0, uint32_t r1, bool fileBytes, bool rgba = false) {
            const uint32_t plane = separate ? c / chunksPerPlane : 0, idx = c % chunksPerPlane;
            const uint32_t x0 = tiled ? (idx % tilesAcross) * tw : 0, y0 = tiled ? (idx / tilesAcross) * th : idx * th;
            if (x0 >= w || y0 >= ht) return;
            const uint32_t cw = std::min(tw, w - x0), chh = std::min(th, ht - y0);
            r1 = std::min(r1, chh);
            // destination channel d <- chunk sample s
            uint32_t dst[5], srcS[5], nMap = 0;
            if (p.palette16) {
                if (!separate || plane == 0) { dst[nMap] = 0; srcS[nMap++] = 0; }
                if (p.alphaSample && (separate ? plane == 1 : true)) { dst[nMap] = alphaCh; srcS[nMap++] = separate ? 0 : 1; }
            } else {
                for (uint32_t d = 0; d < p.colorCh; ++d)
                    if (!separate || plane == p.band[d]) { dst[nMap] = d; srcS[nMap++] = separate ? 0 : p.band[d]; }
                if (p.alphaSample && (!separate || plane == alphaSampleIndex)) { dst[nMap] = alphaCh; srcS[nMap++] = separate ? 0 : alphaSampleIndex; }
            }
            const bool fillAlpha = (alphaOut || pad) && !p.alphaSample && (!separate || plane == (p.palette16 ? 0 : p.band[0]));
            if (p.formula) nMap = 0;
            if (!nMap && !fillAlpha && !p.formula) return;
            Convert k;
            k.op = p.op;
            k.swap = fileBytes && swapped && !p.bits;
            k.nodata = p.nodata && p.type == PixelType::F32;
            k.nd = p.nd;
            k.invert = p.photo == PHOTOMETRIC_MINISWHITE && p.type != PixelType::F32;
            k.invertMax = p.type == PixelType::U8 ? 255u : (1u << p.bitDepth) - 1u;
            thread_local std::vector<uint64_t> unpacked;
            thread_local std::vector<float> values;  // band maths: a row of each of its bands, then of the result
            for (uint32_t yy = r0; yy < r1; ++yy) {
                uint8_t* row = out.Row(y0 + yy) + size_t(x0) * pixelBytes;
                const uint8_t* src = buf ? buf + size_t(yy) * (rgba ? size_t(tw) * 4 : rowBytes) : nullptr;
                if (rgba) {
                    if ((wholePixels && pad) || maskedRgb) {
                        std::memcpy(row, src, size_t(cw) * 4);
                        if (maskedRgb) maskRow(row, x0, y0 + yy, cw);
                        continue;
                    }
                    unpacked.resize((size_t(cw) * 3 + 7) / 8);
                    uint8_t* q = reinterpret_cast<uint8_t*>(unpacked.data());
                    for (uint32_t x = 0; x < cw; ++x, q += 3) std::memcpy(q, src + size_t(x) * 4, 3);
                    src = reinterpret_cast<const uint8_t*>(unpacked.data());
                }
                if (src && p.bits) {  // odd depths: to 32 / 64-bit samples first
                    unpacked.resize(size_t(cw) * spc);
                    if (sb == 4) UnpackBits(src, p.bps, p.sf == SAMPLEFORMAT_INT, size_t(cw) * spc, reinterpret_cast<uint32_t*>(unpacked.data()));
                    else UnpackBits(src, p.bps, p.sf == SAMPLEFORMAT_INT, size_t(cw) * spc, unpacked.data());
                    src = reinterpret_cast<const uint8_t*>(unpacked.data());
                }
                if (p.formula) {
                    const std::vector<uint32_t>& use = p.formula->Bands();
                    const float absent = p.nodata ? std::numeric_limits<float>::quiet_NaN() : 0.0f;
                    const auto rowOf = [&](size_t i, float* d) {
                        if (src) RunAny(p.src, src + (separate ? 0 : size_t(use[i]) * sb), size_t(spc) * sb, d, 1, cw, k);
                        else std::fill_n(d, cw, absent);
                    };
                    if (separate) {
                        for (size_t i = 0; i < use.size(); ++i)
                            if (plane == use[i]) rowOf(i, reinterpret_cast<float*>(planes[i].data()) + size_t(y0 + yy) * w + x0);
                    } else {
                        values.resize(size_t(cw) * (use.size() + 1));
                        const float* in[256];
                        for (size_t i = 0; i < use.size(); ++i) {
                            rowOf(i, values.data() + i * cw);
                            in[i] = values.data() + i * cw;
                        }
                        float* const res = values.data() + use.size() * cw;
                        p.formula->Run(in, cw, res);
                        float* d = reinterpret_cast<float*>(row);
                        for (uint32_t x = 0; x < cw; ++x, d += oc) *d = res[x];
                    }
                }
                if (src && maskedRgb) {
                    if (p.type == PixelType::U8) RgbToRgba8(src, row, cw);
                    else RgbToRgba16(src, reinterpret_cast<uint16_t*>(row), cw, k.swap);
                    maskRow(row, x0, y0 + yy, cw);
                    continue;
                }
                if (src && wholePixels) {
                    if (p.type == PixelType::U8) {
                        if (pad) RgbToRgba8(src, row, cw);
                        else std::memcpy(row, src, size_t(cw) * oc);
                    } else if (pad) RgbToRgba16(src, reinterpret_cast<uint16_t*>(row), cw, k.swap);
                    else Copy16(src, reinterpret_cast<uint16_t*>(row), size_t(cw) * oc, k.swap);
                    continue;
                }
                for (uint32_t m = 0; m < nMap; ++m) {
                    uint8_t* d = row + size_t(dst[m]) * ob;
                    if (!src) {  // left out of the file: the nodata value (NaN in float; then transparent), else 0, as GDAL
                        const bool undefined = p.nodata && dst[m] != alphaCh;
                        const float f = undefined ? std::numeric_limits<float>::quiet_NaN() : 0.0f;
                        const uint16_t u = undefined ? uint16_t(p.nd) : 0;
                        for (uint32_t x = 0; x < cw; ++x) {
                            uint8_t* q = d + size_t(x) * pixelBytes;
                            if (p.type == PixelType::F32) std::memcpy(q, &f, 4);
                            else if (p.type == PixelType::U16) std::memcpy(q, &u, 2);
                            else *q = uint8_t(u);
                        }
                        continue;
                    }
                    const uint8_t* s = src + size_t(srcS[m]) * sb;
                    const size_t ss = size_t(spc) * sb;
                    if (p.palette16 && dst[m] == 0) {
                        uint16_t* o = reinterpret_cast<uint16_t*>(d);
                        for (uint32_t x = 0; x < cw; ++x, s += ss, o += oc) {
                            const uint16_t i = Read<Src::U16>(s, k.swap);
                            o[0] = cmap[0][i];
                            o[1] = cmap[1][i];
                            o[2] = cmap[2][i];
                        }
                        continue;
                    }
                    Convert ka = k;
                    if (dst[m] == alphaCh) {  // alpha: as stored, but 0..1 in a float picture (from 8 to 16 bits; a wider
                        ka.nodata = ka.invert = false;  // integer's, of no known scale, as stored: opaque from 1)
                        if (p.sf != SAMPLEFORMAT_IEEEFP && !p.complex && p.bps <= 16)
                            ka.scale = float(1.0 / double((uint64_t(1) << (p.sf == SAMPLEFORMAT_INT ? p.bps - 1 : p.bps)) - 1));
                    }
                    if (p.type == PixelType::U8) RunAny(p.src, s, ss, d, oc, cw, ka);
                    else if (p.type == PixelType::U16) RunAny(p.src, s, ss, reinterpret_cast<uint16_t*>(d), oc, cw, ka);
                    else RunAny(p.src, s, ss, reinterpret_cast<float*>(d), oc, cw, ka);
                }
                if (fillAlpha) {  // opaque, but where the mask hides a pixel or a sparse file leaves out a nodata one
                    uint8_t* d = row + size_t(alphaCh) * ob;
                    const bool on = buf || !p.nodata;
                    const uint8_t* mr = hasMask ? mask.data() + size_t(y0 + yy) * w + x0 : nullptr;
                    if (p.type == PixelType::U8) {
                        for (uint32_t x = 0; x < cw; ++x, d += pixelBytes) *d = on ? (mr ? mr[x] : 255) : 0;
                    } else if (p.type == PixelType::U16) {
                        for (uint32_t x = 0; x < cw; ++x, d += pixelBytes) {
                            const uint16_t v = on && (!mr || mr[x]) ? 65535 : 0;
                            std::memcpy(d, &v, 2);
                        }
                    } else {
                        for (uint32_t x = 0; x < cw; ++x, d += pixelBytes) {
                            const float v = on && (!mr || mr[x]) ? 1.0f : 0.0f;
                            std::memcpy(d, &v, 4);
                        }
                    }
                }
            }
        };

        // Planar files: only the planes shown are read (a 13-band Sentinel-2 stack's first).
        const auto planeUsed = [&](uint32_t c) {
            if (!separate) return true;
            const uint32_t plane = c / chunksPerPlane;
            if (p.palette16) return plane < 1 || (p.alphaSample && plane == alphaSampleIndex);
            if (p.formula) return std::find(p.formula->Bands().begin(), p.formula->Bands().end(), plane) != p.formula->Bands().end();
            for (uint32_t d = 0; d < p.colorCh; ++d)
                if (plane == p.band[d]) return true;
            return p.alphaSample && plane == alphaSampleIndex;
        };
        // Where each chunk is, read once (libtiff may load the arrays lazily, which is not for several threads).
        std::vector<uint64_t> offsets(nChunks), counts(nChunks);
        for (uint32_t c = 0; c < nChunks; ++c) {
            offsets[c] = TIFFGetStrileOffset(tif, c);
            counts[c] = TIFFGetStrileByteCount(tif, c);
        }
        const auto rowsOf = [&](uint32_t c) {
            const uint32_t idx = c % chunksPerPlane, y0 = tiled ? (idx / tilesAcross) * th : idx * th;
            return y0 < ht ? std::min(th, ht - y0) : 0u;
        };
        // Uncompressed: the rows straight from the file's bytes (when they are all there), on every thread.
        const bool fromFile = p.comp == COMPRESSION_NONE && p.fill == FILLORDER_MSB2LSB;
        const auto inFile = [&](uint32_t c) {
            const uint64_t need = uint64_t(rowBytes) * rowsOf(c);
            return counts[c] && offsets[c] < size && need <= size - offsets[c] && counts[c] >= need;
        };
        const bool large = uint64_t(w) * ht >= (uint64_t(1) << 20);
        std::atomic<bool> failed{false};
        bool parallel = false, done = false;
        if (fromFile) {
            // work items of at most 64 rows, so one strip of the whole picture is shared too
            struct Item { uint32_t c, r0, r1; };
            std::vector<Item> items;
            bool allThere = true;
            for (uint32_t c = 0; c < nChunks; ++c) {
                if (!planeUsed(c)) continue;
                if (counts[c] && !inFile(c)) { allThere = false; break; }
                const uint32_t rows = rowsOf(c);
                for (uint32_t r = 0; r < rows; r += 64) items.push_back({c, r, std::min(rows, r + 64)});
            }
            if (allThere) {
                parallel = large && items.size() > 1;
                const auto doItem = [&](const Item& it) {
                    if (cancel && *cancel) return;
                    storeRows(it.c, counts[it.c] ? data + offsets[it.c] : nullptr, it.r0, it.r1, true);
                };
                if (parallel) {
                    ChunkQueue q(items.size(), std::max<size_t>(1, items.size() / (MaxThreads() * 8)));
                    ParallelFor(std::min<size_t>(MaxThreads(), items.size()), [&](size_t) {
                        size_t b, e;
                        while (q.Take(b, e))
                            for (size_t i = b; i < e; ++i) doItem(items[i]);
                    });
                } else for (const Item& it : items) doItem(it);
                done = true;
            }
        }
        std::mutex errMutex;
        std::string chunkErr;  // (a decoder's own, from any thread)
        std::atomic<uint32_t> byNvjpeg{0}, byIgpu{0}, byNvj2k{0};  // strips / tiles each GPU decoded
        Progress* const progress = opt ? opt->progress : nullptr;
        if (progress && !done) progress->SetTotal(separate ? uint64_t(chunksPerPlane) * (p.formula ? p.formula->Bands().size() : p.colorCh + (p.alphaSample ? 1 : 0)) : nChunks);
        if (!done) {
            // JPEG XL and JPEG 2000 strips / tiles, which libtiff has no codec for: decoded here, from the file's bytes
            const bool ownJxl = p.comp == 50002 || p.comp == 52546, ownJ2k = p.comp == 34712;
            parallel = p.comp != COMPRESSION_NONE && nChunks >= 8 && large;
            const auto readChunk = [&](TIFF* t, uint32_t c, Buffer& buf) {
                if (!planeUsed(c)) return true;
                if (cancel && *cancel) return false;
                if (progress) progress->Add(1);
                if (!counts[c]) { storeRows(c, nullptr, 0, th, false); return true; }  // (a sparse file's)
                if (ownJxl || ownJ2k) {
                    std::string e;
                    bool ok = offsets[c] < size && counts[c] <= size - offsets[c];
                    if (!ok) e = "TIFF: strip/tile past the end of the file";
                    else if (ownJxl)
                        ok = DecodeJxlSamples(data + offsets[c], size_t(counts[c]), tw, th, spc, uint32_t(p.bps / 8),
                                              p.sf == SAMPLEFORMAT_IEEEFP, buf.data(), rowBytes, !parallel && large, e);
                    else ok = DecodeJ2kSamples(data + offsets[c], size_t(counts[c]), tw, th, spc, p.bps, buf.data(), rowBytes, e);
                    if (!ok) {
                        std::lock_guard lk(errMutex);
                        if (chunkErr.empty()) chunkErr = e;
                        return false;
                    }
                    storeRows(c, buf.data(), 0, th, false);
                    return true;
                }
                const tmsize_t r = tiled ? TIFFReadEncodedTile(t, c, buf.data(), tmsize_t(chunkBytes))
                                         : TIFFReadEncodedStrip(t, c, buf.data(), tmsize_t(chunkBytes));
                if (r < 0) return false;
                storeRows(c, buf.data(), 0, th, false);
                return true;
            };
            if (parallel) {
                const size_t workers = std::min<size_t>(MaxThreads(), nChunks);
                const unsigned j2kThreads = std::max(1u, unsigned(MaxThreads() / workers));
                const uint32_t dir = level.dir;
                std::vector<uint32_t> order;  // the chunks to read
                order.reserve(nChunks);
                for (uint32_t c = 0; c < nChunks; ++c)
                    if (planeUsed(c)) order.push_back(c);
                Share share{uint32_t(order.size())};
                // short strips by the handful: neighbours' rows share memory pages
                const uint32_t step = std::max(1u, std::min(64 / std::max(th, 1u), uint32_t(order.size() / (workers * 8))));
                const auto openLocal = [&](Handle& local) {
                    if (!local.tif || (dir > 0 && !TIFFSetDirectory(local.tif, tdir_t(dir)))) { failed = true; return false; }
                    if (p.jpegYcc) TIFFSetField(local.tif, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB);
                    return true;
                };
                const uint64_t chunkPx = uint64_t(tw) * th;
                const uint8_t* tables = nullptr;
                uint32_t tablesN = 0;
                JpegKind kind;  // the first tile's: the others are like it, or the CPU's
                const auto inside = [&](uint32_t c) { return counts[c] && offsets[c] < size && counts[c] <= size - offsets[c]; };
                const CpuGpu jpegPath = opt ? JpegPathOf(*opt) : CpuGpu::ForceCpu, j2kPath = opt ? opt->j2kPath : CpuGpu::ForceCpu;
                bool jpegGpu = false;
                if (p.comp == COMPRESSION_JPEG && p.bps == 8 && jpegPath != CpuGpu::ForceCpu && (p.jpegYcc ? spc == 3 : spc == 1)) {
                    void* t = nullptr;
                    if (TIFFGetField(tif, TIFFTAG_JPEGTABLES, &tablesN, &t) && t && tablesN >= 4) {
                        tables = static_cast<const uint8_t*>(t);
                        const bool whole = tables[0] == 0xFF && tables[1] == 0xD8 && tables[tablesN - 2] == 0xFF && tables[tablesN - 1] == 0xD9;
                        jpegGpu = whole;
                        tables += 2;
                        tablesN -= 4;
                    } else {
                        tablesN = 0;
                        jpegGpu = true;
                    }
                    std::vector<uint8_t> first;
                    size_t i = 0;
                    while (i < order.size() && !inside(order[i])) ++i;
                    jpegGpu = jpegGpu && i < order.size() &&
                              WholeJpeg(data + offsets[order[i]], size_t(counts[order[i]]), tables, tablesN, first, kind) &&
                              kind.w == tw && kind.h == th && kind.nc == spc;
                }
                // A lane's loop: batches of n tiles made whole JPEGs, a slot the GPU cannot have filled with another's.
                // It takes one only while the CPU, at the rate it has gone so far (until that is known: 90 MP/s a
                // thread, an i9-14900HX's), needs longer for the tiles left than the lane for the batch (as its last
                // ones took, in this file or one before): nobody waits for a GPU at the end, and a CPU of many cores
                // mostly does without them. Forced (deneb-cli --gpu, --igpu): the first batch whatever it takes.
                const double tStart = NowMs();
                const auto cpuMs = [&](uint32_t tiles, double kpxPerMs = 90) {
                    const uint32_t taken = share.Taken();
                    const double ms = NowMs() - tStart;
                    const double perMs = taken > workers * 2 && ms > 1 ? (taken - double(workers)) / ms : kpxPerMs * 1e3 * double(workers) / double(chunkPx);
                    return tiles / perMs;
                };
                const auto jpegLane = [&](uint32_t n, bool forced, std::atomic<float>& msPerMp, auto&& decode, auto&& cpu, bool rgba, std::atomic<uint32_t>& by) {
                    std::vector<std::vector<uint8_t>> whole(n);
                    std::vector<const uint8_t*> ptr(n);
                    std::vector<size_t> len(n);
                    std::vector<bool> ok(n);
                    uint32_t b, e;
                    for (;;) {
                        const uint32_t left = share.Left();
                        const double mp = double(chunkPx) * n / 1e6;
                        if (failed || left < n || (!forced && cpuMs(left - n) < msPerMp * mp * 1.5) || !share.Back(n, 0, b, e)) return;
                        forced = false;
                        const double tBatch = NowMs();
                        uint32_t good = n;
                        for (uint32_t i = 0; i < n; ++i) {
                            const uint32_t c = order[b + i];
                            JpegKind k;
                            ok[i] = inside(c) && WholeJpeg(data + offsets[c], size_t(counts[c]), tables, tablesN, whole[i], k) && k == kind;
                            if (ok[i]) good = i;
                        }
                        const uint8_t* px = nullptr;
                        if (good < n) {
                            for (uint32_t i = 0; i < n; ++i) {
                                const auto& j = whole[ok[i] ? i : good];
                                ptr[i] = j.data();
                                len[i] = j.size();
                            }
                            std::string e2;
                            px = decode(ptr.data(), len.data(), n, e2);
                            if (!px) Log("TIFF: %u JPEG tiles left to the CPU (%s)", n, e2.c_str());
                        }
                        for (uint32_t i = 0; i < n && !failed; ++i) {
                            if (px && ok[i]) {
                                storeRows(order[b + i], px + size_t(i) * chunkPx * (rgba ? 4 : spc), 0, th, false, rgba);
                                if (progress) progress->Add(1);
                                ++by;
                            } else cpu(order[b + i]);
                        }
                        if (good < n && !px) return;  // (a GPU that failed once is left alone)
                        msPerMp = float((msPerMp + (NowMs() - tBatch) / mp) / 2);
                    }
                };
                // ms a million pixels in a batch (measured: RTX 4060 Laptop, woken from idle, 128 tiles of 512x512 in 90 ms;
                // UHD Graphics, 8 of them in 20), then learned.
                static std::atomic<float> s_nvjpegMs{2.7f}, s_igpuMs{9.5f};
                const auto batchOf = [&](uint64_t px) { return uint32_t(std::clamp<uint64_t>(px / chunkPx, 1, 256)); };
                const bool v2 = kind.hs == 2 && kind.vs == 2, engineKind = kind.nc == 1 || v2 || (kind.hs == 2 && kind.vs == 1);
                std::unique_ptr<nvj2k::TileLanes> j2k;
                // The GPUs take tiles too, each on threads of its own: the time of one decoder alone is about the same
                // on the CPU, nvJPEG and the iGPU's engine, so they share the picture. A tile a GPU does not decode is
                // read by its lane as the CPU's threads read them.
                LaneThreads lanes;  // (after all its threads use: joined first)
                const auto addLane = [&](auto body) {
                    lanes.threads.emplace_back([&, body] {
                        // (above the pool's threads, which take every core: it mostly waits, and its GPU for it)
                        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
                        try {
                            std::unique_ptr<Handle> local;  // for the tiles a GPU leaves
                            Buffer buf;
                            body([&](uint32_t c) {
                                if (!local) {
                                    local = std::make_unique<Handle>(data, size);
                                    if (!openLocal(*local)) return;
                                    buf.Resize(chunkBytes);
                                    SetThreadLimit(1);
                                }
                                if (!failed && !readChunk(local->tif, c, buf)) failed = true;
                            });
                        } catch (const std::exception&) {  // (std::bad_alloc)
                            failed = true;
                        }
                    });
                };
                if (jpegGpu && jpegPath != CpuGpu::ForceIgpu) {
                    if (jpegPath == CpuGpu::ForceGpu && opt->jpegPath == CpuGpu::ForceGpu) {
                        nvj2k::StartInit();
                        nvj2k::WaitReady(30000);
                    }
                    // (a batch takes 20 ms and little more for each tile: 32 of 512x512 go at 0.4 GP/s, 128 at 1)
                    const uint32_t n = std::min(128u, batchOf(32 << 20));
                    if (nvj2k::GetState() == nvj2k::State::Ready && order.size() >= n)
                        for (int k = 0; k < nvjpg::kTileLanes; ++k)
                            addLane([&, k, n](auto&& cpu) {
                                nvjpg::TileLane lane(k, tw, th, spc == 1, n);
                                if (!lane.Ok()) { Log("TIFF: no nvJPEG lane (%s)", lane.Why().c_str()); return; }
                                jpegLane(n, jpegPath == CpuGpu::ForceGpu && opt->jpegPath == CpuGpu::ForceGpu, s_nvjpegMs, [&](auto d, auto s, uint32_t, std::string& e) { return lane.Decode(d, s, e); },
                                         cpu, false, byNvjpeg);
                            });
                }
                if (jpegGpu && engineKind && jpegPath != CpuGpu::ForceGpu) {
                    if (jpegPath == CpuGpu::ForceIgpu) {
                        igpu::StartInit();
                        igpu::WaitReady(30000);
                    }
                    const uint32_t n = std::min(8u, batchOf(16 << 20));  // (frame by frame: 1.6 ms one of 512x512)
                    if (igpu::GetState() == igpu::State::Ready && order.size() >= n)
                        addLane([&, n](auto&& cpu) {
                            igpu::Tiles tiles(tw, th, spc == 1, v2);
                            if (!tiles.Ok()) return;
                            jpegLane(n, jpegPath == CpuGpu::ForceIgpu, s_igpuMs, [&](auto d, auto s, uint32_t count, std::string& e) { return tiles.Decode(d, s, count, e); }, cpu,
                                     spc == 3, byIgpu);
                        });
                }
                if (ownJ2k && (p.bps == 8 || p.bps == 16) && j2kPath != CpuGpu::ForceCpu && j2kPath != CpuGpu::ForceIgpu) {
                    if (j2kPath == CpuGpu::ForceGpu) {
                        nvj2k::StartInit();
                        nvj2k::WaitReady(30000);
                    }
                    if (order.size() >= 16) j2k = std::make_unique<nvj2k::TileLanes>();
                    if (j2k && j2k->Ok())
                        for (int k = 0; k < nvj2k::kTileLanes; ++k)
                            addLane([&, k](auto&& cpu) {
                                // (as jpegLane's rule: not the last tiles, which the CPU has sooner; a thread of an
                                // i9-14900HX decodes 4.7 MP/s, RTX 4060 Laptop a 512x512 tile in 50 ms a lane)
                                static std::atomic<float> s_msPerMp{190.0f};
                                const double mp = double(chunkPx) / 1e6;
                                uint32_t b, e, bad = 0;
                                while (!failed && bad < 2 && (j2kPath == CpuGpu::ForceGpu || cpuMs(share.Left(), 4.7) > s_msPerMp * mp) &&
                                       share.Back(1, 0, b, e)) {
                                    const double tTile = NowMs();
                                    const uint32_t c = order[b];
                                    std::string e2;
                                    const uint8_t* px = inside(c) ? j2k->Decode(k, data + offsets[c], size_t(counts[c]), tw, th, spc, p.bps / 8, e2) : nullptr;
                                    if (px) {
                                        storeRows(c, px, 0, th, false);
                                        if (progress) progress->Add(1);
                                        ++byNvj2k;
                                        s_msPerMp = float(s_msPerMp * 0.75 + (NowMs() - tTile) / mp * 0.25);
                                    } else {
                                        if (counts[c]) ++bad;  // (not one for it: the CPU has the rest)
                                        cpu(c);
                                    }
                                }
                            });
                }
                ParallelFor(workers, [&](size_t) {
                    Handle local(data, size);
                    if (!openLocal(local)) return;
                    // A JPEG 2000 tile's own threads: this worker's share of them (one, but for a few large tiles).
                    struct Limit {
                        unsigned before = ThreadLimit();
                        ~Limit() { SetThreadLimit(before); }
                    } limit;
                    if (ownJ2k) SetThreadLimit(j2kThreads);
                    Buffer buf{chunkBytes};
                    uint32_t b, e;
                    while (!failed && share.Front(step, b, e))
                        for (uint32_t i = b; i < e; ++i)
                            if (!readChunk(local.tif, order[i], buf)) { failed = true; return; }
                });
                const double tCpu = NowMs();
                lanes.Join();
                if (byNvjpeg || byIgpu || byNvj2k) Log("TIFF: the GPUs' last tiles %.1f ms after the CPU's", NowMs() - tCpu);
            } else {
                Buffer buf{chunkBytes};
                for (uint32_t c = 0; c < nChunks && !failed; ++c)
                    if (!readChunk(tif, c, buf)) failed = true;
            }
        }
        if (cancel && *cancel) { err = "cancelled"; return false; }
        if (failed) { err = !chunkErr.empty() ? chunkErr : t_tiffError.empty() ? "TIFF: read error" : t_tiffError; return false; }
        if (!planes.empty()) {
            ParallelRange(ht, 64, [&](size_t y0, size_t y1) {
                std::vector<float> res(w);
                const float* in[256];
                for (size_t y = y0; y < y1; ++y) {
                    for (size_t i = 0; i < planes.size(); ++i) in[i] = reinterpret_cast<const float*>(planes[i].data()) + y * w;
                    p.formula->Run(in, w, res.data());
                    float* d = reinterpret_cast<float*>(out.Row(uint32_t(y)));
                    for (uint32_t x = 0; x < w; ++x, d += oc) *d = res[x];
                }
            });
            planes.clear();
        }
        // An RGB page's undefined pixels (every colour sample the nodata value; NaN once in float): transparent.
        if (p.nodata && p.rgb) {
            const double v = p.nd;
            ParallelRange(ht, 64, [&](size_t y0, size_t y1) {
                for (size_t y = y0; y < y1; ++y) {
                    uint8_t* row = out.Row(uint32_t(y));
                    for (uint32_t x = 0; x < w; ++x) {
                        uint8_t* px = row + size_t(x) * pixelBytes;
                        if (p.type == PixelType::U8) {
                            if (px[0] == v && px[1] == v && px[2] == v) px[3] = 0;
                        } else if (p.type == PixelType::U16) {
                            uint16_t* q = reinterpret_cast<uint16_t*>(px);
                            if (q[0] == v && q[1] == v && q[2] == v) q[3] = 0;
                        } else {
                            float* q = reinterpret_cast<float*>(px);
                            if (std::isnan(q[0]) && std::isnan(q[1]) && std::isnan(q[2])) q[3] = 0;
                        }
                    }
                }
            });
        }
        out.decoder = done ? "libtiff (in place)" : parallel ? "libtiff (parallel)" : "libtiff";
        if (byNvjpeg || byIgpu)  // (IsGpuJpegDecoder: a level or so from libjpeg-turbo's pixels)
            out.decoder = std::string("libtiff + ") + (byNvjpeg && byIgpu ? "nvJPEG + iGPU" : byNvjpeg ? "nvJPEG" : "JPEG engine (iGPU)");
        if (byNvj2k) out.decoder = "OpenJPEG + nvJPEG2000";
        if (byNvjpeg || byIgpu || byNvj2k)
            Log("TIFF: of %u strips / tiles nvJPEG decoded %u, the iGPU's engine %u, nvJPEG2000 %u", nChunks, byNvjpeg.load(), byIgpu.load(), byNvj2k.load());
        if (p.cmyk) {
            uint32_t count = 0;
            void* icc = nullptr;
            if (!TIFFGetField(tif, TIFFTAG_ICCPROFILE, &count, &icc) || !icc) count = 0;
            out.cmyk = CmykTable::For(static_cast<const uint8_t*>(icc), count);
        }
    } else if (p.table && DecodeTable(data, size, tif, level.dir, p, hasMask, out, opt)) {
        // (a palette, or a gray scale of 1 to 4 bits)
    } else {
        t_tiffError.clear();  // (DecodeTable's)
        // Generic path: libtiff converts to 8-bit RGBA (handles palette, CMYK, YCbCr, 1/2/4-bit, ...).
        out.Allocate(w, ht, 4, PixelType::U8, 8);
        uint16_t stored = ORIENTATION_TOPLEFT;  // (this IFD's own: the rows as they are, turned below)
        TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &stored);
        if (!TIFFReadRGBAImageOriented(tif, w, ht, reinterpret_cast<uint32_t*>(out.pixels.data()), stored, 0)) {
            err = t_tiffError.empty() ? "TIFF: unsupported layout" : t_tiffError;
            return false;
        }
        uint16_t extra = 0;
        uint16_t* extraTypes = nullptr;
        TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &extra, &extraTypes);
        const bool alpha = extra && extraTypes && (extraTypes[0] == EXTRASAMPLE_ASSOCALPHA || extraTypes[0] == EXTRASAMPLE_UNASSALPHA);
        out.srcChannels = alpha || hasMask ? 4 : 3;
        if (extra && !alpha) {  // an unspecified extra sample, which libtiff takes as alpha: opaque
            for (uint32_t y = 0; y < ht; ++y) {
                uint8_t* row = out.Row(y);
                for (uint32_t x = 0; x < w; ++x) row[size_t(x) * 4 + 3] = 255;
            }
        }
        if (!hasMask && !part && (p.photo == PHOTOMETRIC_PALETTE || p.photo == PHOTOMETRIC_MINISBLACK || p.photo == PHOTOMETRIC_MINISWHITE ||
                         p.photo == PHOTOMETRIC_LOGL)) CollapseGrayRGB(out);
        out.decoder = "libtiff (RGBA)";
    }
    if (hasMask && (!p.direct || p.alphaSample)) ApplyMask(out, mask);  // (else written with the samples)
    if (orient != ORIENTATION_TOPLEFT) {
        ApplyOrientation(out, orient);
        out.orientation = orient;
    }
    if (fullW) {  // a smaller picture was enough: it says of what
        out.scale = double(fullW) / w;
        out.fullWidth = OrientationSwaps(orient) ? fullH : fullW;
        out.fullHeight = OrientationSwaps(orient) ? fullW : fullH;
    }
    if (LogEnabled() && !part) Log("TIFF: %ux%u, mask %.1f ms, pixels %.1f ms", w, ht, tPixels - tMask, NowMs() - tPixels);
    const uint16_t comp = p.comp;
    static const char* kComp[] = {"", "none", "CCITT RLE", "CCITT G3", "CCITT G4", "LZW", "OJPEG", "JPEG"};
    std::string details = comp < 8 ? kComp[comp] : comp == COMPRESSION_ADOBE_DEFLATE || comp == COMPRESSION_DEFLATE ? "deflate"
                                               : comp == COMPRESSION_ZSTD ? "zstd" : comp == COMPRESSION_LZMA ? "lzma"
                                               : comp == COMPRESSION_WEBP ? "webp" : comp == COMPRESSION_PACKBITS ? "packbits"
                                               : comp == COMPRESSION_LERC ? "LERC" : comp == 50001 ? "WebP"
                                               : comp == 50002 || comp == 52546 ? "JPEG XL" : comp == 34712 ? "JPEG 2000"
                                               : Format("compression %u", comp);
    const auto add = [&](const std::string& s) { details += (details.empty() ? "" : ", ") + s; };
    if (pageCount > 1) add(Format("page %u/%u", page + 1, pageCount));
    if (!levelNote.empty()) add(levelNote);
    else if (!pages.empty() && !pages[page].overviews.empty()) add(Format("%zu overviews", pages[page].overviews.size()));
    if (p.photo == PHOTOMETRIC_MINISWHITE) add("min-is-white");
    if (p.cmyk) add("CMYK");
    if (p.complex) add(p.op == BandOp::Db ? "complex (dB)" : p.op == BandOp::Phase ? "complex (phase, radians)" :
                       p.op == BandOp::Intensity ? "complex (intensity)" : "complex (amplitude)");
    if (p.direct && p.bits) add(Format("%u-bit samples", p.bps));
    if (p.palette16) add("16-bit palette");
    if (p.formula) add(BandPickText(p.picked) + (p.spp > 1 ? Format(" (%u bands)", p.spp) : std::string()));
    else if (p.picked && (p.op == BandOp::Pick || p.spp > 1)) {
        const uint32_t b2 = p.op == BandOp::Pick ? p.picked >> 8 & 0xFF : 0;
        add(b2 ? Format("bands %u, %u, %u of %u as RGB", p.band[0] + 1, p.band[1] + 1, p.band[2] + 1, p.spp)
               : Format("band %u of %u", p.band[0] + 1, p.spp));
    } else if (p.direct && p.spp > bandsShown) add(Format("%u bands", p.spp));
    SayBands(p, out);
    if (hasMask) add("mask");
    else if (maskRead) add("mask (all visible)");
    if (p.nodata) add(Format("nodata %g", p.nd));
    out.page = page;
    out.pageCount = pageCount > 1 ? pageCount : 0;
    out.details = details;
    out.format = "TIFF";
    return true;
}

} // namespace deneb
