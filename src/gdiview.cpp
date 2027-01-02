#include "gdiview.h"

#include "cmyk.h"
#include "simd.h"
#include "stretch.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace deneb {

namespace {

inline void FillRow(uint32_t* dst, int width, uint32_t value)
{
    const __m256i v = _mm256_set1_epi32(int(value));
    int x = 0;
    for (; x + 8 <= width; x += 8) _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + x), v);
    for (; x < width; ++x) dst[x] = value;
}

// 8- and 16-bit gathers read whole 32-bit words; on narrow images whose last row does not end on a 4-byte boundary,
// that last row falls back to the scalar loop so nothing is read past img.pixels.
inline bool SafeWordGather(const Image& img, uint32_t sy)
{
    if (img.PixelBytes() >= 4) return true;
    const size_t rb = img.RowBytes();
    const size_t padded = (rb + 3) & ~size_t(3);
    return size_t(sy) * rb + padded <= img.pixels.size();
}

template <typename T, uint32_t Ch>
void RenderManagedRow(const uint8_t* row, const int32_t* xs, int width, uint32_t* dst, uint32_t background,
    bool gray, const ColorTables& tables, bool safeGather)
{
    int x = 0;
    if (safeGather) {
        const __m256i kNeg1 = _mm256_set1_epi32(-1), kZero = _mm256_setzero_si256();
        const __m256i vBg = _mm256_set1_epi32(int(background));
        if (gray) {
            for (; x + 8 <= width; x += 8) {
                const __m256i sx = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(xs + x));
                const __m256i valid = _mm256_cmpgt_epi32(sx, kNeg1);
                if (_mm256_testz_si256(valid, valid)) {
                    _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + x), vBg);
                    continue;
                }
                const simd::Codes8<T, Ch> c = simd::GatherCodes<T, Ch>(row, _mm256_max_epi32(sx, kZero));
                const __m256i px = tables.MapBGRA8(c.c[0], c.c[0], c.c[0]);
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + x), _mm256_blendv_epi8(vBg, px, valid));
            }
        } else if constexpr (Ch >= 3) {
            for (; x + 8 <= width; x += 8) {
                const __m256i sx = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(xs + x));
                const __m256i valid = _mm256_cmpgt_epi32(sx, kNeg1);
                if (_mm256_testz_si256(valid, valid)) {
                    _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + x), vBg);
                    continue;
                }
                const simd::Codes8<T, Ch> c = simd::GatherCodes<T, Ch>(row, _mm256_max_epi32(sx, kZero));
                const __m256i px = tables.MapBGRA8(c.c[0], c.c[1], c.c[2]);
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + x), _mm256_blendv_epi8(vBg, px, valid));
            }
        }
    }
    const T* src = reinterpret_cast<const T*>(row);
    const uint32_t c1 = gray ? 0 : 1, c2 = gray ? 0 : 2;
    for (; x < width; ++x) {
        const int32_t sx = xs[x];
        if (sx < 0) { dst[x] = background; continue; }
        const size_t i = size_t(sx) * Ch;
        dst[x] = tables.MapBGRA(src[i], src[i + c1], src[i + c2]);
    }
}

template <typename T>
void DispatchManagedRow(const Image& img, const uint8_t* row, const int32_t* xs, int width, uint32_t* dst,
    uint32_t background, bool gray, const ColorTables& tables, bool safeGather)
{
    switch (img.channels) {
    case 1: RenderManagedRow<T, 1>(row, xs, width, dst, background, gray, tables, safeGather); break;
    case 2: RenderManagedRow<T, 2>(row, xs, width, dst, background, gray, tables, safeGather); break;
    default: RenderManagedRow<T, 4>(row, xs, width, dst, background, gray, tables, safeGather); break;
    }
}

// A linear float row (scRGB): eight pixels at a time through ColorTables' tone curve and encode, sampled at xs.
template <uint32_t Ch>
void RenderLinearRow(const float* row, const int32_t* xs, int width, uint32_t* dst, uint32_t background, bool gray,
    const ColorTables& tables)
{
    int x = 0;
    const __m256i kNeg1 = _mm256_set1_epi32(-1), kZero = _mm256_setzero_si256(), kCh = _mm256_set1_epi32(int(Ch));
    const __m256i vBg = _mm256_set1_epi32(int(background));
    const uint32_t c1 = gray ? 0 : 1, c2 = gray ? 0 : 2;
    for (; x + 8 <= width; x += 8) {
        const __m256i sx = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(xs + x));
        const __m256i valid = _mm256_cmpgt_epi32(sx, kNeg1);
        if (_mm256_testz_si256(valid, valid)) {
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + x), vBg);
            continue;
        }
#if DENEB_NEON
        if constexpr (Ch == 4) {
            if (!gray) {
                __m256 r, g, b;
                simd::GatherRgb(row, _mm256_max_epi32(sx, kZero), r, g, b);
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + x), _mm256_blendv_epi8(vBg, tables.MapLinear8(r, g, b), valid));
                continue;
            }
        }
#endif
        const __m256i i = _mm256_mullo_epi32(_mm256_max_epi32(sx, kZero), kCh);
        const __m256 r = _mm256_i32gather_ps(row, i, 4);
        const __m256 g = gray ? r : _mm256_i32gather_ps(row + c1, i, 4);
        const __m256 b = gray ? r : _mm256_i32gather_ps(row + c2, i, 4);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + x), _mm256_blendv_epi8(vBg, tables.MapLinear8(r, g, b), valid));
    }
    for (; x < width; ++x) {
        const int32_t sx = xs[x];
        if (sx < 0) { dst[x] = background; continue; }
        const size_t i = size_t(sx) * Ch;
        dst[x] = tables.MapLinear(row[i], row[i + c1], row[i + c2]);
    }
}

void DispatchLinearRow(const Image& img, const uint8_t* row, const int32_t* xs, int width, uint32_t* dst,
    uint32_t background, bool gray, const ColorTables& tables)
{
    const float* f = reinterpret_cast<const float*>(row);
    switch (img.channels) {
    case 1: RenderLinearRow<1>(f, xs, width, dst, background, gray, tables); break;
    case 2: RenderLinearRow<2>(f, xs, width, dst, background, gray, tables); break;
    case 3: RenderLinearRow<3>(f, xs, width, dst, background, gray, tables); break;
    default: RenderLinearRow<4>(f, xs, width, dst, background, gray, tables); break;
    }
}

// PQ / HLG / BT.2020 images: the shader's colour transform on the CPU (SDR output). Integer images go through
// ColorTables (tabulated transfer, tone curve and encode, AVX2 for non-HLG), linear float images (scRGB) through its
// tone curve and encode (AVX2), other float images through the exact per-pixel function.
void RenderManagedBGRA(const Image& img, const ViewState& v, const std::vector<int32_t>& xs, const std::vector<int32_t>& ys,
    int width, uint32_t background, std::vector<uint32_t>& out, bool wide, bool hdrMonitor)
{
    OutputInfo output;
    output.hdrMonitor = hdrMonitor;
    const ColorTransform ct = MakeColorTransform(img, output, wide);
    const uint32_t ch = img.channels;
    const bool gray = img.srcChannels <= 2;
    std::unique_ptr<ColorTables> tables;
    if (img.type != PixelType::F32) {
        uint32_t maxCode = img.type == PixelType::U8 ? 255 : 65535;
        if (img.statsValid && img.type == PixelType::U16) {
            float m = 0;
            for (uint32_t c = 0; c < std::min(gray ? 1u : 3u, ch); ++c) m = std::max(m, img.maxV[c]);
            maxCode = uint32_t(m);
        }
        tables = std::make_unique<ColorTables>(ct, v.lo, v.hi, maxCode);
    } else if (ct.transfer == SignalTransfer::Linear) {
        tables = std::make_unique<ColorTables>(ct, v.lo, v.hi, 0);  // (no decode table: the samples are light)
    }
    const bool linearFloat = tables && img.type == PixelType::F32;
    const bool vecTables = tables && !linearFloat && tables->VectorMap() && (ch == 1 || ch == 2 || ch == 4);
    float inv[3];
    for (int c = 0; c < 3; ++c) {
        const float r = v.hi[c] - v.lo[c];
        inv[c] = std::fabs(r) > 1e-20f ? 1.0f / r : 1e20f;
    }
    const uint32_t c1 = gray ? 0 : 1, c2 = gray ? 0 : 2;
    const int32_t* xsPtr = xs.data();
    ParallelRange(ys.size(), 16, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const int32_t sy = ys[y];
            uint32_t* dst = out.data() + y * size_t(width);
            if (sy < 0) { FillRow(dst, width, background); continue; }
            const uint8_t* row = img.Row(uint32_t(sy));
            if (linearFloat) {
                DispatchLinearRow(img, row, xsPtr, width, dst, background, gray, *tables);
                continue;
            }
            if (vecTables) {
                const bool safe = SafeWordGather(img, uint32_t(sy));
                if (img.type == PixelType::U8)
                    DispatchManagedRow<uint8_t>(img, row, xsPtr, width, dst, background, gray, *tables, safe);
                else
                    DispatchManagedRow<uint16_t>(img, row, xsPtr, width, dst, background, gray, *tables, safe);
                continue;
            }
            for (int x = 0; x < width; ++x) {
                const int32_t sx = xsPtr[x];
                if (sx < 0) { dst[x] = background; continue; }
                const size_t i = size_t(sx) * ch;
                if (img.type == PixelType::U8) {
                    dst[x] = tables->MapBGRA(row[i], row[i + c1], row[i + c2]);
                } else if (img.type == PixelType::U16) {
                    const uint16_t* r16 = reinterpret_cast<const uint16_t*>(row);
                    dst[x] = tables->MapBGRA(r16[i], r16[i + c1], r16[i + c2]);
                } else {
                    const float* rf = reinterpret_cast<const float*>(row);
                    const float s[3] = {(rf[i] - v.lo[0]) * inv[0], (rf[i + c1] - v.lo[1]) * inv[1], (rf[i + c2] - v.lo[2]) * inv[2]};
                    float o[3];
                    ApplyColorTransform(ct, s, o);
                    auto q = [](float f) { return uint32_t(std::clamp(f, 0.0f, 1.0f) * 255.0f + 0.5f); };
                    dst[x] = 0xFF000000u | (q(o[0]) << 16) | (q(o[1]) << 8) | q(o[2]);
                }
            }
        }
    });
}

#pragma float_control(precise, on, push)
#pragma fp_contract(off)
inline __m256i Map255(__m256 s, __m256 lo, __m256 inv, __m256 vZero, __m256 v255, __m256 vHalf)
{
    const __m256 v = simd::Clamp(_mm256_mul_ps(_mm256_sub_ps(s, lo), inv), vZero, v255);
    return _mm256_cvttps_epi32(_mm256_add_ps(v, vHalf));
}

inline uint32_t Map255Scalar(float s, float lo, float inv)
{
    return uint32_t(std::clamp((s - lo) * inv, 0.0f, 255.0f) + 0.5f);
}

template <typename T, uint32_t Ch>
void RenderRow(const uint8_t* row, const int32_t* xs, int width, uint32_t* dst, uint32_t background,
    bool gray, uint32_t grayCh, int lutChannel, const float lo[4], const float inv[4], bool safeGather)
{
    int x = 0;
    if (safeGather) {
        const __m256i kNeg1 = _mm256_set1_epi32(-1), kZero = _mm256_setzero_si256();
        const __m256i vBg = _mm256_set1_epi32(int(background));
        const __m256 vZero = _mm256_setzero_ps(), v255 = _mm256_set1_ps(255.0f), vHalf = _mm256_set1_ps(0.5f);
        if (gray) {
            const __m256 vLo = _mm256_set1_ps(lo[lutChannel]), vInv = _mm256_set1_ps(inv[lutChannel]);
            for (; x + 8 <= width; x += 8) {
                const __m256i sx = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(xs + x));
                const __m256i valid = _mm256_cmpgt_epi32(sx, kNeg1);
                if (_mm256_testz_si256(valid, valid)) {
                    _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + x), vBg);
                    continue;
                }
                const __m256i s = _mm256_max_epi32(sx, kZero);
                const __m256i g = Map255(simd::GatherChannel<T, Ch>(row, s, grayCh), vLo, vInv, vZero, v255, vHalf);
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + x), _mm256_blendv_epi8(vBg, simd::Bgra(g, g, g), valid));
            }
        } else if constexpr (Ch >= 3) {
            const __m256 lo0 = _mm256_set1_ps(lo[0]), inv0 = _mm256_set1_ps(inv[0]);
            const __m256 lo1 = _mm256_set1_ps(lo[1]), inv1 = _mm256_set1_ps(inv[1]);
            const __m256 lo2 = _mm256_set1_ps(lo[2]), inv2 = _mm256_set1_ps(inv[2]);
            for (; x + 8 <= width; x += 8) {
                const __m256i sx = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(xs + x));
                const __m256i valid = _mm256_cmpgt_epi32(sx, kNeg1);
                if (_mm256_testz_si256(valid, valid)) {
                    _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + x), vBg);
                    continue;
                }
                const __m256i s = _mm256_max_epi32(sx, kZero);
                __m256 f0, f1, f2;
                if constexpr (std::is_same_v<T, float>) {
                    const float* p = reinterpret_cast<const float*>(row);
#if DENEB_NEON
                    simd::GatherRgb(p, s, f0, f1, f2);
#else
                    const __m256i i = _mm256_slli_epi32(s, 2);
                    f0 = _mm256_i32gather_ps(p, i, 4);
                    f1 = _mm256_i32gather_ps(p + 1, i, 4);
                    f2 = _mm256_i32gather_ps(p + 2, i, 4);
#endif
                } else {
                    const simd::Codes8<T, Ch> c = simd::GatherCodes<T, Ch>(row, s);
                    f0 = _mm256_cvtepi32_ps(c.c[0]);
                    f1 = _mm256_cvtepi32_ps(c.c[1]);
                    f2 = _mm256_cvtepi32_ps(c.c[2]);
                }
                const __m256i r = Map255(f0, lo0, inv0, vZero, v255, vHalf);
                const __m256i g = Map255(f1, lo1, inv1, vZero, v255, vHalf);
                const __m256i b = Map255(f2, lo2, inv2, vZero, v255, vHalf);
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + x), _mm256_blendv_epi8(vBg, simd::Bgra(r, g, b), valid));
            }
        }
    }
    const T* src = reinterpret_cast<const T*>(row);
    for (; x < width; ++x) {
        const int32_t sx = xs[x];
        if (sx < 0) { dst[x] = background; continue; }
        const size_t i = size_t(sx) * Ch;
        if (gray) {
            const uint32_t g = Map255Scalar(float(src[i + grayCh]), lo[lutChannel], inv[lutChannel]);
            dst[x] = 0xFF000000u | (g << 16) | (g << 8) | g;
        } else if constexpr (Ch >= 3) {
            const uint32_t r = Map255Scalar(float(src[i]), lo[0], inv[0]);
            const uint32_t g = Map255Scalar(float(src[i + 1]), lo[1], inv[1]);
            const uint32_t b = Map255Scalar(float(src[i + 2]), lo[2], inv[2]);
            dst[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
}
#pragma float_control(pop)

// A row of a drawing (Image::alphaOnBackground, 8-bit RGBA): over the background colour, as the GPU draws it. One
// pixel at a time: only an SVG comes here.
void RenderRowOnBackground(const uint8_t* row, const int32_t* xs, int width, uint32_t* dst, uint32_t background, const float lo[4],
    const float inv[4])
{
    const uint32_t back[3] = {(background >> 16) & 0xFF, (background >> 8) & 0xFF, background & 0xFF};
    for (int x = 0; x < width; ++x) {
        const int32_t sx = xs[x];
        const uint8_t* p = sx < 0 ? nullptr : row + size_t(sx) * 4;
        const uint32_t a = p ? p[3] : 0;
        if (a == 0) { dst[x] = background; continue; }
        uint32_t c[3];
        for (int i = 0; i < 3; ++i) {
            c[i] = Map255Scalar(float(p[i]), lo[i], inv[i]);
            if (a != 255) c[i] = (c[i] * a + back[i] * (255 - a) + 127) / 255;
        }
        dst[x] = 0xFF000000u | (c[0] << 16) | (c[1] << 8) | c[2];
    }
}

// Auto stretch (ViewState::mid): the window to 65536 steps, then each channel's table (the midtones transfer
// function) to 8 bits. A pixel at a time: only the first frame of a stretched image comes here (the GPU draws the
// rest), and a table of 256 steps would band a dark sky that the stretch brings up steeply.
template <typename T, uint32_t Ch>
void RenderStretchedRow(const uint8_t* row, const int32_t* xs, int width, uint32_t* dst, uint32_t background,
    bool gray, uint32_t grayCh, int lutChannel, const float lo[4], const float inv[4], const uint8_t* lut)
{
    const T* src = reinterpret_cast<const T*>(row);
    const auto map = [&](float s, int c) -> uint32_t {
        const float f = (s - lo[c]) * inv[c];  // NaN fails both tests: black, as the shader draws it
        return lut[size_t(c) << 16 | (f > 0 ? (f < 65535.0f ? uint32_t(f + 0.5f) : 65535u) : 0u)];
    };
    for (int x = 0; x < width; ++x) {
        const int32_t sx = xs[x];
        if (sx < 0) { dst[x] = background; continue; }
        const T* p = src + size_t(sx) * Ch;
        if (gray) {
            const uint32_t g = map(float(p[grayCh]), lutChannel);
            dst[x] = 0xFF000000u | (g << 16) | (g << 8) | g;
        } else if constexpr (Ch >= 3) {
            dst[x] = 0xFF000000u | (map(float(p[0]), 0) << 16) | (map(float(p[1]), 1) << 8) | map(float(p[2]), 2);
        }
    }
}

template <typename T>
void DispatchStretchedRow(const Image& img, const uint8_t* row, const int32_t* xs, int width, uint32_t* dst,
    uint32_t background, bool gray, uint32_t grayCh, int lutChannel, const float lo[4], const float inv[4], const uint8_t* lut)
{
    switch (img.channels) {
    case 1: RenderStretchedRow<T, 1>(row, xs, width, dst, background, gray, grayCh, lutChannel, lo, inv, lut); break;
    case 2: RenderStretchedRow<T, 2>(row, xs, width, dst, background, gray, grayCh, lutChannel, lo, inv, lut); break;
    default: RenderStretchedRow<T, 4>(row, xs, width, dst, background, gray, grayCh, lutChannel, lo, inv, lut); break;
    }
}

template <typename T>
void DispatchRow(const Image& img, const uint8_t* row, const int32_t* xs, int width, uint32_t* dst,
    uint32_t background, bool gray, uint32_t grayCh, int lutChannel, const float lo[4], const float inv[4], bool safeGather)
{
    switch (img.channels) {
    case 1: RenderRow<T, 1>(row, xs, width, dst, background, gray, grayCh, lutChannel, lo, inv, safeGather); break;
    case 2: RenderRow<T, 2>(row, xs, width, dst, background, gray, grayCh, lutChannel, lo, inv, safeGather); break;
    default: RenderRow<T, 4>(row, xs, width, dst, background, gray, grayCh, lutChannel, lo, inv, safeGather); break;
    }
}

// A camera RAW's mosaic, demosaiced as it is drawn (image.hlsl's RawDevelop does this on the GPU, from the same
// raw_demosaic.inc): one site per screen pixel. Zoomed in, a screen row reads one image row: demosaiced once and
// gathered; zoomed out, every screen pixel its own (each is about a hundred nanoseconds).
void RenderRawBGRA(const Image& img, const ViewState& v, const std::vector<int32_t>& xs, const std::vector<int32_t>& ys, int width,
                   int height, uint32_t background, std::vector<uint32_t>& out)
{
    float inv[4];
    for (int c = 0; c < 4; ++c) {
        const float r = v.hi[c] - v.lo[c];
        inv[c] = std::fabs(r) > 1e-20f ? 255.0f / r : 1e20f;
    }
    const uint32_t channel = v.channelMode == 0 ? 4u : std::min<uint32_t>(v.channelMode - 1, 2u);  // 4: all three
    const int32_t* xsPtr = xs.data();
    const bool rowCache = v.zoom * img.scale >= 1.0;
    ParallelRange(size_t(height), 8, [&](size_t y0, size_t y1) {
        std::vector<uint16_t> line;
        int32_t cachedRow = -1;
        for (size_t y = y0; y < y1; ++y) {
            const int32_t sy = ys[y];
            uint32_t* dst = out.data() + y * size_t(width);
            if (sy < 0) { FillRow(dst, width, background); continue; }
            if (rowCache && sy != cachedRow) {
                line.resize(size_t(img.width) * 4);
                for (uint32_t x = 0; x < img.width; ++x) {
                    DemosaicRawPixel(img, x, uint32_t(sy), line.data() + size_t(x) * 4);
                    line[size_t(x) * 4 + 3] = 65535u;
                }
                cachedRow = sy;
            }
            for (int x = 0; x < width; ++x) {
                const int32_t sx = xsPtr[x];
                if (sx < 0) { dst[x] = background; continue; }
                uint16_t rgb[3];
                const uint16_t* p = rgb;
                if (rowCache) p = line.data() + size_t(sx) * 4;
                else DemosaicRawPixel(img, uint32_t(sx), uint32_t(sy), rgb);
                if (channel == 4) {
                    dst[x] = 0xFF000000u | (Map255Scalar(float(p[0]), v.lo[0], inv[0]) << 16) | (Map255Scalar(float(p[1]), v.lo[1], inv[1]) << 8) |
                            Map255Scalar(float(p[2]), v.lo[2], inv[2]);
                } else {
                    const uint32_t g = Map255Scalar(float(p[channel]), v.lo[channel], inv[channel]);
                    dst[x] = 0xFF000000u | (g << 16) | (g << 8) | g;
                }
            }
        }
    });
}

// CMYK inks (cmyk.h), as image.hlsl draws them: the window (and midtones balance) on the light each ink leaves of
// the paper, K's the three colours' mean, then the image's table; a channel alone as that light in gray. A pixel
// like the one before it (flat areas) is not looked up again.
void RenderCmykBGRA(const Image& img, const ViewState& v, const std::vector<int32_t>& xs, const std::vector<int32_t>& ys, int width,
                    int height, uint32_t background, std::vector<uint32_t>& out)
{
    const float top = float(img.NominalMax());
    float lo[4], inv[4];
    double mid[4];
    for (int c = 0; c < 4; ++c) {
        const float l = c < 3 ? v.lo[c] : (v.lo[0] + v.lo[1] + v.lo[2]) / 3, h = c < 3 ? v.hi[c] : (v.hi[0] + v.hi[1] + v.hi[2]) / 3;
        lo[c] = l;
        inv[c] = std::fabs(h - l) > 1e-20f ? 1.0f / (h - l) : 1e20f;
        mid[c] = c < 3 ? v.mid[c] : (v.mid[0] + v.mid[1] + v.mid[2]) / 3;
    }
    const bool stretched = mid[0] != 0.5 || mid[1] != 0.5 || mid[2] != 0.5;
    const uint32_t channel = v.channelMode == 0 ? 4u : std::min<uint32_t>(v.channelMode - 1, 3u);  // 4: the colour
    const CmykTable& table = *img.cmyk;
    const bool wide = img.type == PixelType::U16;
    const int32_t* xsPtr = xs.data();
    ParallelRange(size_t(height), 16, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const int32_t sy = ys[y];
            uint32_t* dst = out.data() + y * size_t(width);
            if (sy < 0) { FillRow(dst, width, background); continue; }
            const uint8_t* row = img.Row(uint32_t(sy));
            uint64_t last = ~uint64_t(0);
            uint32_t lastOut = background;
            for (int x = 0; x < width; ++x) {
                const int32_t sx = xsPtr[x];
                if (sx < 0) { dst[x] = background; continue; }
                uint64_t key = 0;
                float s[4];
                if (wide) {
                    const uint16_t* p = reinterpret_cast<const uint16_t*>(row) + size_t(sx) * 4;
                    std::memcpy(&key, p, 8);
                    for (int c = 0; c < 4; ++c) s[c] = p[c];
                } else {
                    const uint8_t* p = row + size_t(sx) * 4;
                    uint32_t k32;
                    std::memcpy(&k32, p, 4);
                    key = k32;
                    for (int c = 0; c < 4; ++c) s[c] = p[c];
                }
                if (key == last) { dst[x] = lastOut; continue; }
                float light[4];
                for (int c = 0; c < 4; ++c) {
                    light[c] = std::clamp(((top - s[c]) - lo[c]) * inv[c], 0.0f, 1.0f);
                    if (stretched) light[c] = float(Mtf(mid[c], light[c]));
                }
                uint32_t o;
                if (channel < 4) {
                    const uint32_t g = uint32_t(light[channel] * 255.0f + 0.5f);
                    o = 0xFF000000u | g << 16 | g << 8 | g;
                } else {
                    const float ink[4] = {1 - light[0], 1 - light[1], 1 - light[2], 1 - light[3]};
                    float rgb[3];
                    table.Apply(ink, rgb);
                    const auto to8 = [](float f) { return uint32_t(std::clamp(f, 0.0f, 1.0f) * 255.0f + 0.5f); };
                    o = 0xFF000000u | to8(rgb[0]) << 16 | to8(rgb[1]) << 8 | to8(rgb[2]);
                }
                dst[x] = lastOut = o;
                last = key;
            }
        }
    });
}

}  // namespace

namespace {
void RenderPicture(const Image& img, const ViewState& v, int width, int height, uint32_t background, std::vector<uint32_t>& out,
                   const std::vector<int32_t>& xs, const std::vector<int32_t>& ys, bool wide, bool hdrMonitor);
}

void RenderViewBGRA(const Image& img, const ViewState& v, int width, int height, uint32_t background, std::vector<uint32_t>& out,
                    const ColorConversion* conv, bool hdrMonitor)
{
    if (width <= 0 || height <= 0) { out.clear(); return; }
    const size_t total = size_t(width) * size_t(height);
    if (img.pixels.empty()) { out.assign(total, background); return; }
    out.resize(total);
    // Screen -> source pixel lookup (a preview has `scale` full-resolution pixels per sample).
    const double z = v.zoom * img.scale;
    std::vector<int32_t> xs(static_cast<size_t>(width)), ys(static_cast<size_t>(height));
    for (int x = 0; x < width; ++x) {
        const double ix = std::floor((x + 0.5 - v.originX) / z);
        xs[size_t(x)] = ix >= 0 && ix < img.width ? int32_t(ix) : -1;
    }
    for (int y = 0; y < height; ++y) {
        const double iy = std::floor((y + 0.5 - v.originY) / z);
        ys[size_t(y)] = iy >= 0 && iy < img.height ? int32_t(iy) : -1;
    }
    // Colour management: the pixels of the image (not the background around it), in place. An HDR / BT.2020 image's
    // table starts from BT.2020: its transform goes there (not the raw signal, L).
    const bool falseColor = v.colorMap != 0 && img.srcChannels <= 2;
    const bool convert = conv && v.channelMode == 0 && !falseColor && (v.colorManage || !img.color.Managed());
    RenderPicture(img, v, width, height, background, out, xs, ys, convert, hdrMonitor);
    if (!convert) return;
    int x0 = 0, x1 = width;
    while (x0 < width && xs[size_t(x0)] < 0) ++x0;
    while (x1 > x0 && xs[size_t(x1) - 1] < 0) --x1;
    if (x0 >= x1) return;
    const GamutFit fit = conv->FitOf(img);
    ParallelRange(size_t(height), 16, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y)
            if (ys[y] >= 0) conv->ApplyBGRA(out.data() + y * size_t(width) + size_t(x0), size_t(x1 - x0), fit);
    });
}

namespace {
void RenderPicture(const Image& img, const ViewState& v, int width, int height, uint32_t background, std::vector<uint32_t>& out,
                   const std::vector<int32_t>& xs, const std::vector<int32_t>& ys, bool wide, bool hdrMonitor)
{
    if (v.colorManage && v.channelMode == 0 && img.color.Managed()) {
        RenderManagedBGRA(img, v, xs, ys, width, background, out, wide, hdrMonitor);
        return;
    }
    if (img.IsRawBayer()) {  // one sample a pixel, three of colour: demosaiced as it is drawn
        RenderRawBGRA(img, v, xs, ys, width, height, background, out);
        return;
    }
    if (img.IsCmyk() && img.channels == 4 && img.type != PixelType::F32) {  // inks, through their table
        RenderCmykBGRA(img, v, xs, ys, width, height, background, out);
        return;
    }
    float inv[4];
    for (int c = 0; c < 4; ++c) {
        const float r = v.hi[c] - v.lo[c];
        inv[c] = std::fabs(r) > 1e-20f ? 255.0f / r : 1e20f;
    }
    const uint32_t ch = img.channels;
    const bool gray = img.srcChannels <= 2 || v.channelMode != 0;
    const uint32_t grayCh = v.channelMode == 0 ? 0 : std::min<uint32_t>(v.channelMode - 1, ch - 1);
    const int lutChannel = v.channelMode == 0 ? 0 : int(v.channelMode - 1);
    const int32_t* xsPtr = xs.data();
    const bool onBackground = img.alphaOnBackground && v.channelMode == 0 && img.type == PixelType::U8 && img.srcChannels == 4;

    if (v.Stretched()) {
        std::vector<uint8_t> lut(size_t(4) << 16);  // R, G, B and alpha (linear)
        float inv16[4];
        for (int c = 0; c < 4; ++c) {
            const double m = c < 3 ? v.mid[c] : 0.5;
            for (uint32_t i = 0; i < 65536; ++i) lut[size_t(c) << 16 | i] = uint8_t(Mtf(m, i / 65535.0) * 255.0 + 0.5);
            inv16[c] = inv[c] * (65535.0f / 255.0f);
        }
        ParallelRange(size_t(height), 16, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1; ++y) {
                const int32_t sy = ys[y];
                uint32_t* dst = out.data() + y * size_t(width);
                if (sy < 0) { FillRow(dst, width, background); continue; }
                const uint8_t* row = img.Row(uint32_t(sy));
                switch (img.type) {
                case PixelType::U8:  DispatchStretchedRow<uint8_t>(img, row, xsPtr, width, dst, background, gray, grayCh, lutChannel, v.lo, inv16, lut.data()); break;
                case PixelType::U16: DispatchStretchedRow<uint16_t>(img, row, xsPtr, width, dst, background, gray, grayCh, lutChannel, v.lo, inv16, lut.data()); break;
                case PixelType::F32: DispatchStretchedRow<float>(img, row, xsPtr, width, dst, background, gray, grayCh, lutChannel, v.lo, inv16, lut.data()); break;
                }
            }
        });
        return;
    }

    ParallelRange(size_t(height), 16, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const int32_t sy = ys[y];
            uint32_t* dst = out.data() + y * size_t(width);
            if (sy < 0) { FillRow(dst, width, background); continue; }
            const uint8_t* row = img.Row(uint32_t(sy));
            if (onBackground) { RenderRowOnBackground(row, xsPtr, width, dst, background, v.lo, inv); continue; }
            const bool safe = SafeWordGather(img, uint32_t(sy));
            switch (img.type) {
            case PixelType::U8:  DispatchRow<uint8_t>(img, row, xsPtr, width, dst, background, gray, grayCh, lutChannel, v.lo, inv, safe); break;
            case PixelType::U16: DispatchRow<uint16_t>(img, row, xsPtr, width, dst, background, gray, grayCh, lutChannel, v.lo, inv, safe); break;
            case PixelType::F32: DispatchRow<float>(img, row, xsPtr, width, dst, background, gray, grayCh, lutChannel, v.lo, inv, safe); break;
            }
        }
    });
}
} // namespace

} // namespace deneb
