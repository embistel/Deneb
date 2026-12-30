#include "clipboard.h"

#include "cmyk.h"
#include "codec/codec.h"
#include "colormap.h"
#include "relief.h"
#include "simd.h"
#include "stretch.h"

#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <type_traits>
#include <vector>

namespace deneb {

namespace {

// Loads eight contiguous pixels as channel-planar floats (f[0..Ch-1]); reads strictly within [px, px + 8*Ch).
template <typename T, uint32_t Ch>
inline void LoadFloats8(const T* px, __m256 (&f)[4])
{
#if DENEB_NEON  // (NEON's own loads take the channels apart; the forms below give the same)
    if constexpr (std::is_same_v<T, uint8_t> && Ch == 2) {
        const uint8x8x2_t s = vld2_u8(px);
        for (int c = 0; c < 2; ++c) f[c] = _mm256_cvtepi32_ps(simd::Widen(vmovl_u8(s.val[c])));
        return;
    } else if constexpr (std::is_same_v<T, uint16_t> && Ch == 4) {
        const uint16x8x4_t s = vld4q_u16(px);
        for (int c = 0; c < 4; ++c) f[c] = _mm256_cvtepi32_ps(simd::Widen(s.val[c]));
        return;
    } else if constexpr (std::is_same_v<T, float> && Ch == 2) {
        const float32x4x2_t lo = vld2q_f32(px), hi = vld2q_f32(px + 8);
        for (int c = 0; c < 2; ++c) f[c] = {lo.val[c], hi.val[c]};
        return;
    } else if constexpr (std::is_same_v<T, float> && Ch == 4) {
        const float32x4x4_t lo = vld4q_f32(px), hi = vld4q_f32(px + 16);
        for (int c = 0; c < 4; ++c) f[c] = {lo.val[c], hi.val[c]};
        return;
    } else
#endif
    if constexpr (std::is_same_v<T, uint8_t> && Ch == 1) {
        f[0] = _mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(px))));
    } else if constexpr (std::is_same_v<T, uint8_t> && Ch == 2) {
        const __m128i s = _mm_loadu_si128(reinterpret_cast<const __m128i*>(px));
        const __m128i kEven = _mm_setr_epi8(0, 2, 4, 6, 8, 10, 12, 14, -1, -1, -1, -1, -1, -1, -1, -1);
        const __m128i kOdd = _mm_setr_epi8(1, 3, 5, 7, 9, 11, 13, 15, -1, -1, -1, -1, -1, -1, -1, -1);
        f[0] = _mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_shuffle_epi8(s, kEven)));
        f[1] = _mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_shuffle_epi8(s, kOdd)));
    } else if constexpr (std::is_same_v<T, uint8_t> && Ch == 4) {
        const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(px));
        const __m256i kFF = _mm256_set1_epi32(0xFF);
        f[0] = _mm256_cvtepi32_ps(_mm256_and_si256(v, kFF));
        f[1] = _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(v, 8), kFF));
        f[2] = _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(v, 16), kFF));
        f[3] = _mm256_cvtepi32_ps(_mm256_srli_epi32(v, 24));
    } else if constexpr (std::is_same_v<T, uint16_t> && Ch == 1) {
        f[0] = _mm256_cvtepi32_ps(_mm256_cvtepu16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(px))));
    } else if constexpr (std::is_same_v<T, uint16_t> && Ch == 2) {
        const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(px));
        f[0] = _mm256_cvtepi32_ps(_mm256_and_si256(v, _mm256_set1_epi32(0xFFFF)));
        f[1] = _mm256_cvtepi32_ps(_mm256_srli_epi32(v, 16));
    } else if constexpr (std::is_same_v<T, uint16_t> && Ch == 4) {
        const __m256i kLow = _mm256_set1_epi32(0xFFFF);
        auto even = [](__m256i x) { return _mm256_permute4x64_epi64(_mm256_shuffle_epi32(x, 0x88), 0x08); };
        auto odd = [](__m256i x) { return _mm256_permute4x64_epi64(_mm256_shuffle_epi32(x, 0xDD), 0x08); };
        auto eight = [](__m256i lo, __m256i hi) {
            return _mm256_inserti128_si256(_mm256_castsi128_si256(_mm256_castsi256_si128(lo)), _mm256_castsi256_si128(hi), 1);
        };
        const __m256i s0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(px));
        const __m256i s1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(px + 16));
        const __m256i x0 = _mm256_and_si256(s0, kLow), x1 = _mm256_and_si256(s1, kLow);
        const __m256i y0 = _mm256_srli_epi32(s0, 16), y1 = _mm256_srli_epi32(s1, 16);
        f[0] = _mm256_cvtepi32_ps(eight(even(x0), even(x1)));
        f[1] = _mm256_cvtepi32_ps(eight(even(y0), even(y1)));
        f[2] = _mm256_cvtepi32_ps(eight(odd(x0), odd(x1)));
        f[3] = _mm256_cvtepi32_ps(eight(odd(y0), odd(y1)));
    } else if constexpr (std::is_same_v<T, float> && Ch == 1) {
        f[0] = _mm256_loadu_ps(px);
    } else if constexpr (std::is_same_v<T, float> && Ch == 2) {
        const __m256 a = _mm256_loadu_ps(px), b = _mm256_loadu_ps(px + 8);
        f[0] = _mm256_castsi256_ps(_mm256_permute4x64_epi64(_mm256_castps_si256(_mm256_shuffle_ps(a, b, 0x88)), 0xD8));
        f[1] = _mm256_castsi256_ps(_mm256_permute4x64_epi64(_mm256_castps_si256(_mm256_shuffle_ps(a, b, 0xDD)), 0xD8));
    } else if constexpr (std::is_same_v<T, float> && Ch == 4) {
        const __m256 v0 = _mm256_loadu_ps(px), v1 = _mm256_loadu_ps(px + 8);
        const __m256 v2 = _mm256_loadu_ps(px + 16), v3 = _mm256_loadu_ps(px + 24);
        const __m256 r0 = _mm256_permute2f128_ps(v0, v2, 0x20), r1 = _mm256_permute2f128_ps(v0, v2, 0x31);
        const __m256 r2 = _mm256_permute2f128_ps(v1, v3, 0x20), r3 = _mm256_permute2f128_ps(v1, v3, 0x31);
        const __m256 t0 = _mm256_unpacklo_ps(r0, r1), t1 = _mm256_unpackhi_ps(r0, r1);
        const __m256 t2 = _mm256_unpacklo_ps(r2, r3), t3 = _mm256_unpackhi_ps(r2, r3);
        f[0] = _mm256_shuffle_ps(t0, t2, 0x44);
        f[1] = _mm256_shuffle_ps(t0, t2, 0xEE);
        f[2] = _mm256_shuffle_ps(t1, t3, 0x44);
        f[3] = _mm256_shuffle_ps(t1, t3, 0xEE);
    }
}

// Packs eight RGB pixels from 32-bit lanes (low bytes) into strictly 24 output bytes.
inline void StoreRgb24x8(uint8_t* dst, __m256i r, __m256i g, __m256i b)
{
#if DENEB_NEON
    const auto low = [](__m256i v) { return vmovn_u16(vcombine_u16(vmovn_u32(v.lo), vmovn_u32(v.hi))); };
    uint8x8x3_t rgb;
    rgb.val[0] = low(r), rgb.val[1] = low(g), rgb.val[2] = low(b);
    vst3_u8(dst, rgb);
#else
    const __m256i kFF = _mm256_set1_epi32(0xFF);
    const __m256i kPack24 = _mm256_setr_epi8(
        0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -1, -1, -1, -1,
        0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -1, -1, -1, -1);
    const __m256i rgb32 = _mm256_or_si256(_mm256_and_si256(r, kFF),
        _mm256_or_si256(_mm256_slli_epi32(_mm256_and_si256(g, kFF), 8),
                        _mm256_slli_epi32(_mm256_and_si256(b, kFF), 16)));
    const __m256i packed = _mm256_shuffle_epi8(rgb32, kPack24);
    const __m128i lo = _mm256_castsi256_si128(packed);
    const __m128i hi = _mm256_extracti128_si256(packed, 1);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_or_si128(lo, _mm_slli_si128(hi, 12)));
    _mm_storel_epi64(reinterpret_cast<__m128i*>(dst + 16), _mm_srli_si128(hi, 4));
#endif
}

#pragma float_control(precise, on, push)
#pragma fp_contract(off)
template <typename T, uint32_t Ch>
void RenderDisplayRow(const T* src, uint32_t width, uint8_t* dst, const float lo[4], const float inv[4],
    float alphaMax, int channelMode, bool alpha)
{
    const __m256 vZero = _mm256_setzero_ps(), vOne = _mm256_set1_ps(1.0f);
    const __m256 v255 = _mm256_set1_ps(255.0f), vHalf = _mm256_set1_ps(0.5f);
    const __m256 vLo[4] = {_mm256_set1_ps(lo[0]), _mm256_set1_ps(lo[1]), _mm256_set1_ps(lo[2]), _mm256_set1_ps(lo[3])};
    const __m256 vInv[4] = {_mm256_set1_ps(inv[0]), _mm256_set1_ps(inv[1]), _mm256_set1_ps(inv[2]), _mm256_set1_ps(inv[3])};
    const __m256 vAlphaFixed = _mm256_set1_ps(std::clamp((alphaMax - lo[3]) * inv[3], 0.0f, 1.0f));
    const bool sameRgbWin = lo[0] == lo[1] && lo[0] == lo[2] && inv[0] == inv[1] && inv[0] == inv[2];

    auto norm = [&](__m256 s, int c) { return simd::Clamp(_mm256_mul_ps(_mm256_sub_ps(s, vLo[c]), vInv[c]), vZero, vOne); };
    auto quant = [&](__m256 o) { return _mm256_cvttps_epi32(_mm256_add_ps(_mm256_mul_ps(o, v255), vHalf)); };

    uint32_t x = 0;
    for (; x + 8 <= width; x += 8) {
        __m256 f[4];
        LoadFloats8<T, Ch>(src + size_t(x) * Ch, f);
        __m256 n[4];
        if constexpr (Ch == 1) {
            n[0] = norm(f[0], 0);
            if (sameRgbWin) { n[1] = n[2] = n[0]; }
            else { n[1] = norm(f[0], 1); n[2] = norm(f[0], 2); }
            n[3] = vAlphaFixed;
        } else if constexpr (Ch == 2) {
            n[0] = norm(f[0], 0);
            if (sameRgbWin) { n[1] = n[2] = n[0]; }
            else { n[1] = norm(f[0], 1); n[2] = norm(f[0], 2); }
            n[3] = norm(f[1], 3);
        } else {
            n[0] = norm(f[0], 0);
            n[1] = norm(f[1], 1);
            n[2] = norm(f[2], 2);
            n[3] = norm(f[3], 3);
        }
        if (channelMode == 0) {
            __m256 o0 = n[0], o1 = n[1], o2 = n[2];
            if (alpha) {
                const __m256 invA = _mm256_sub_ps(vOne, n[3]);
                o0 = _mm256_add_ps(_mm256_mul_ps(o0, n[3]), invA);
                o1 = _mm256_add_ps(_mm256_mul_ps(o1, n[3]), invA);
                o2 = _mm256_add_ps(_mm256_mul_ps(o2, n[3]), invA);
            }
            StoreRgb24x8(dst + size_t(x) * 3, quant(o0), quant(o1), quant(o2));
        } else {
            const __m256i q = quant(n[channelMode - 1]);
            StoreRgb24x8(dst + size_t(x) * 3, q, q, q);
        }
    }
    for (; x < width; ++x) {
        const T* p = src + size_t(x) * Ch;
        float n[4];
        if constexpr (Ch == 1) { n[0] = n[1] = n[2] = float(p[0]); n[3] = alphaMax; }
        else if constexpr (Ch == 2) { n[0] = n[1] = n[2] = float(p[0]); n[3] = float(p[1]); }
        else { n[0] = float(p[0]); n[1] = float(p[1]); n[2] = float(p[2]); n[3] = float(p[3]); }
        for (int c = 0; c < 4; ++c) n[c] = std::clamp((n[c] - lo[c]) * inv[c], 0.0f, 1.0f);
        float out[3];
        if (channelMode == 0) {
            for (int c = 0; c < 3; ++c) out[c] = alpha ? n[c] * n[3] + (1.0f - n[3]) : n[c];
        } else {
            out[0] = out[1] = out[2] = n[channelMode - 1];
        }
        uint8_t* d = dst + size_t(x) * 3;
        for (int c = 0; c < 3; ++c) d[c] = uint8_t(out[c] * 255.0f + 0.5f);
    }
}
#pragma float_control(pop)

// The clipping warning of a gray view (ViewState::clipHi / clipLo): on or off, the value, the colour.
struct ClipMarks {
    bool hiOn = false, loOn = false;
    float hi = 0, lo = 0;
    float hiColor[3] = {}, loColor[3] = {};
};

// False colour (View > Colour map) of a gray image or of one channel: the gray value after the window through the
// map, as the shader does it, then over white where it is transparent; a pixel past a clipping mark is its colour
// instead. light: the row's shaded relief (relief.h), null: none. An auto stretch (mid: the midtones balance of R, G, B) after the window, of gray and RGB alike. A pixel at
// a time: only with a map, a mark or a stretch on.
template <typename T, uint32_t Ch>
void RenderMappedRow(const T* src, uint32_t width, uint8_t* dst, const float lo[4], const float inv[4],
    float alphaMax, int channelMode, bool alpha, ColorMap map, float shape, const ClipMarks& clip, const float mid[3],
    const ReliefConstants* relief, const float* light)
{
    for (uint32_t x = 0; x < width; ++x) {
        const T* p = src + size_t(x) * Ch;
        float n[4];
        if constexpr (Ch == 1) { n[0] = n[1] = n[2] = float(p[0]); n[3] = alphaMax; }
        else if constexpr (Ch == 2) { n[0] = n[1] = n[2] = float(p[0]); n[3] = float(p[1]); }
        else { n[0] = float(p[0]); n[1] = float(p[1]); n[2] = float(p[2]); n[3] = float(p[3]); }
        const float own = channelMode == 0 ? n[0] : n[channelMode - 1];  // native, what the marks are
        for (int c = 0; c < 4; ++c) {
            const float f = (n[c] - lo[c]) * inv[c];
            n[c] = f > 0 ? (f < 1 ? f : 1.0f) : 0.0f;  // NaN fails both tests: 0, as the shader draws it
        }
        for (int c = 0; c < 3; ++c)
            if (mid[c] != 0.5f) n[c] = float(Mtf(mid[c], n[c]));
        float out[3];
        if (light && light[x] < 0) out[0] = out[1] = out[2] = 0;  // no value there
        else if (light && relief->on && map == ColorMap::Gray) ColorMapRgb(map, light[x], out, shape);  // the relief alone
        else if (channelMode == 0 && map == ColorMap::Gray && shape == 0) std::copy(n, n + 3, out);  // RGB keeps its colours
        else ColorMapRgb(map, channelMode == 0 ? n[0] : n[channelMode - 1], out, shape);
        if (light && light[x] >= 0 && relief->on && map != ColorMap::Gray) ReliefColor(*relief, light[x], out);
        if (channelMode == 0 && alpha)
            for (int c = 0; c < 3; ++c) out[c] = out[c] * n[3] + (1.0f - n[3]);
        if (clip.hiOn && own >= clip.hi) std::copy(clip.hiColor, clip.hiColor + 3, out);
        else if (clip.loOn && own <= clip.lo) std::copy(clip.loColor, clip.loColor + 3, out);
        uint8_t* d = dst + size_t(x) * 3;
        for (int c = 0; c < 3; ++c) d[c] = uint8_t(out[c] * 255.0f + 0.5f);
    }
}

template <typename T>
void DispatchDisplayRow(const Image& img, const uint8_t* row, uint8_t* dst, const float lo[4], const float inv[4],
    float alphaMax, int channelMode, bool alpha, ColorMap map, float shape, const ClipMarks& clip, const float mid[3],
    const ReliefConstants* relief, const float* light)
{
    const T* src = reinterpret_cast<const T*>(row);
    if (light || map != ColorMap::Gray || shape != 0 || clip.hiOn || clip.loOn || mid[0] != 0.5f || mid[1] != 0.5f || mid[2] != 0.5f) {
        switch (img.channels) {
        case 1: RenderMappedRow<T, 1>(src, img.width, dst, lo, inv, alphaMax, channelMode, alpha, map, shape, clip, mid, relief, light); break;
        case 2: RenderMappedRow<T, 2>(src, img.width, dst, lo, inv, alphaMax, channelMode, alpha, map, shape, clip, mid, relief, light); break;
        default: RenderMappedRow<T, 4>(src, img.width, dst, lo, inv, alphaMax, channelMode, alpha, map, shape, clip, mid, relief, light); break;
        }
        return;
    }
    switch (img.channels) {
    case 1: RenderDisplayRow<T, 1>(src, img.width, dst, lo, inv, alphaMax, channelMode, alpha); break;
    case 2: RenderDisplayRow<T, 2>(src, img.width, dst, lo, inv, alphaMax, channelMode, alpha); break;
    default: RenderDisplayRow<T, 4>(src, img.width, dst, lo, inv, alphaMax, channelMode, alpha); break;
    }
}

}  // namespace

void RenderDisplay8(const Image& img, const ViewState& v, std::vector<uint8_t>& rgb)
{
    rgb.resize(size_t(img.width) * img.height * 3);
    if (img.width == 0 || img.height == 0 || img.pixels.empty()) return;
    float inv[4];
    for (int c = 0; c < 4; ++c) {
        const float r = v.hi[c] - v.lo[c];
        inv[c] = std::fabs(r) > 1e-20f ? 1.0f / r : 1e20f;
    }
    const float alphaMax = float(img.NominalMax());
    const bool alpha = img.srcChannels == 2 || img.srcChannels == 4;
    // As the shader: a gray image, or one channel shown alone; RGB keeps its colours (and has no clipping warning).
    const bool gray = img.srcChannels <= 2 || v.channelMode != 0;
    const ColorMap shown = v.colorMap < kColorMapCount ? ColorMap(v.colorMap) : ColorMap::Gray;
    const ColorMap map = gray ? shown : ColorMap::Gray;
    const float shape = gray ? v.MapShapeNow() : 0.0f;  // its variation (Gray's gamma too), of a gray view alone
    ClipMarks clip;
    if (gray) {
        clip.hiOn = v.clipHiOn;
        clip.loOn = v.clipLoOn;
        clip.hi = float(v.clipHi);
        clip.lo = float(v.clipLo);
        ClipColor(shown, true, clip.hiColor);
        ClipColor(shown, false, clip.loColor);
    }
    const size_t dstRowBytes = size_t(img.width) * 3;
    const bool heights = (v.relief || shown == ColorMap::Terrain) && (img.srcChannels <= 2 ? v.channelMode <= 1 : v.channelMode != 0);
    ReliefConstants relief{};
    if (heights) {  // (as at 100%, whatever the zoom is: these are the image's own pixels)
        ViewState own = v;
        own.zoom = std::max(1.0, v.zoom);
        relief = MakeReliefConstants(img, own, 1);
    }
    ParallelRange(img.height, 16, [&](size_t y0, size_t y1) {
        std::vector<float> lit(heights ? img.width : 0);
        const float* light = heights ? lit.data() : nullptr;
        for (size_t y = y0; y < y1; ++y) {
            if (heights) ReliefRow(img, relief, uint32_t(y), lit.data());
            const uint8_t* row = img.Row(uint32_t(y));
            uint8_t* dst = rgb.data() + y * dstRowBytes;
            switch (img.type) {
            case PixelType::U8:  DispatchDisplayRow<uint8_t>(img, row, dst, v.lo, inv, alphaMax, v.channelMode, alpha, map, shape, clip, v.mid, &relief, light); break;
            case PixelType::U16: DispatchDisplayRow<uint16_t>(img, row, dst, v.lo, inv, alphaMax, v.channelMode, alpha, map, shape, clip, v.mid, &relief, light); break;
            case PixelType::F32: DispatchDisplayRow<float>(img, row, dst, v.lo, inv, alphaMax, v.channelMode, alpha, map, shape, clip, v.mid, &relief, light); break;
            }
        }
    });
}

void FillDib24(const uint8_t* rgb, uint32_t width, uint32_t height, uint8_t* bits)
{
    if (width == 0 || height == 0) return;
    const size_t srcPitch = size_t(width) * 3;
    const size_t dstPitch = (srcPitch + 3) & ~size_t(3);
    const size_t pad = dstPitch - srcPitch;
    // 16 RGB pixels = 48 bytes -> three 16-byte chunks with R and B swapped in place.
#if !DENEB_NEON
    const __m128i mA0 = _mm_setr_epi8(2, 1, 0, 5, 4, 3, 8, 7, 6, 11, 10, 9, 14, 13, 12, -1);
    const __m128i mB0 = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 1);
    const __m128i mA1 = _mm_setr_epi8(-1, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m128i mB1 = _mm_setr_epi8(0, -1, 4, 3, 2, 7, 6, 5, 10, 9, 8, 13, 12, 11, -1, 15);
    const __m128i mC1 = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, -1);
    const __m128i mB2 = _mm_setr_epi8(14, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m128i mC2 = _mm_setr_epi8(-1, 3, 2, 1, 6, 5, 4, 9, 8, 7, 12, 11, 10, 15, 14, 13);
#endif

    ParallelRange(height, 16, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const uint8_t* s = rgb + size_t(height - 1 - y) * srcPitch;
            uint8_t* d = bits + y * dstPitch;
            uint32_t x = 0;
            for (; x + 16 <= width; x += 16) {
                const uint8_t* sp = s + size_t(x) * 3;
                uint8_t* dp = d + size_t(x) * 3;
#if DENEB_NEON
                uint8x16x3_t p = vld3q_u8(sp);
                const uint8x16_t red = p.val[0];
                p.val[0] = p.val[2];
                p.val[2] = red;
                vst3q_u8(dp, p);
#else
                const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(sp));
                const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(sp + 16));
                const __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i*>(sp + 32));
                const __m128i o0 = _mm_or_si128(_mm_shuffle_epi8(a, mA0), _mm_shuffle_epi8(b, mB0));
                const __m128i o1 = _mm_or_si128(_mm_or_si128(_mm_shuffle_epi8(a, mA1), _mm_shuffle_epi8(b, mB1)),
                                                _mm_shuffle_epi8(c, mC1));
                const __m128i o2 = _mm_or_si128(_mm_shuffle_epi8(b, mB2), _mm_shuffle_epi8(c, mC2));
                _mm_storeu_si128(reinterpret_cast<__m128i*>(dp), o0);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(dp + 16), o1);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(dp + 32), o2);
#endif
            }
            for (; x < width; ++x) {
                d[size_t(x) * 3] = s[size_t(x) * 3 + 2];
                d[size_t(x) * 3 + 1] = s[size_t(x) * 3 + 1];
                d[size_t(x) * 3 + 2] = s[size_t(x) * 3];
            }
            if (pad) std::memset(d + srcPitch, 0, pad);
        }
    });
}

namespace {
// The bitmap (rgb: 8-bit RGB rows, top-down) and the PNG, when there is one, onto the clipboard in place of what it held.
bool PutOnClipboard(HWND hwnd, const uint8_t* rgb, uint32_t width, uint32_t height, const Buffer* png, std::string& err);
} // namespace

bool CopyToClipboard(HWND hwnd, const Image& img, const ViewState& v, std::string& err, const SourceMeta* meta)
{
    // A camera RAW's mosaic is developed first: its window / levels then apply to RGB pixels.
    ImagePtr developed;
    const Image* shown = &img;
    if (img.IsRawBayer()) {
        developed = DevelopRawImage(img);
        if (!developed) { err = "the RAW could not be developed"; return false; }
        shown = developed.get();
    } else if (img.IsCmyk()) {  // CMYK inks: the sRGB they are shown as (cmyk.h)
        developed = CmykToRgbImage(img);
        if (!developed) { err = "the CMYK colours could not be converted"; return false; }
        shown = developed.get();
    }
    std::vector<uint8_t> rgb;
    RenderDisplay8(*shown, v, rgb);
    Buffer png;
    std::string perr;
    const bool hasPng = shown->type != PixelType::F32 && EncodePng(*shown, png, perr, meta);
    return PutOnClipboard(hwnd, rgb.data(), img.width, img.height, hasPng ? &png : nullptr, err);
}

bool CopyRgbToClipboard(HWND hwnd, const uint8_t* rgb, uint32_t width, uint32_t height, std::string& err)
{
    return PutOnClipboard(hwnd, rgb, width, height, nullptr, err);
}

namespace {
bool PutOnClipboard(HWND hwnd, const uint8_t* rgb, uint32_t width, uint32_t height, const Buffer* png, std::string& err)
{
    const size_t pitch = (size_t(width) * 3 + 3) & ~size_t(3);
    const size_t dibBytes = sizeof(BITMAPINFOHEADER) + pitch * height;
    HGLOBAL hDib = GlobalAlloc(GMEM_MOVEABLE, dibBytes);
    if (!hDib) { err = "out of memory"; return false; }
    {
        auto* p = static_cast<uint8_t*>(GlobalLock(hDib));
        BITMAPINFOHEADER bih{};
        bih.biSize = sizeof(bih);
        bih.biWidth = LONG(width);
        bih.biHeight = LONG(height);  // bottom-up
        bih.biPlanes = 1;
        bih.biBitCount = 24;
        bih.biCompression = BI_RGB;
        bih.biSizeImage = DWORD(pitch * height);
        std::memcpy(p, &bih, sizeof(bih));
        FillDib24(rgb, width, height, p + sizeof(bih));
        GlobalUnlock(hDib);
    }
    HGLOBAL hPng = nullptr;
    if (png && png->size()) {
        hPng = GlobalAlloc(GMEM_MOVEABLE, png->size());
        if (hPng) {
            std::memcpy(GlobalLock(hPng), png->data(), png->size());
            GlobalUnlock(hPng);
        }
    }
    if (!OpenClipboard(hwnd)) {
        GlobalFree(hDib);
        if (hPng) GlobalFree(hPng);
        err = "clipboard is busy";
        return false;
    }
    EmptyClipboard();
    SetClipboardData(CF_DIB, hDib);
    if (hPng) SetClipboardData(RegisterClipboardFormatW(L"PNG"), hPng);
    CloseClipboard();
    return true;
}

HGLOBAL GlobalCopy(const void* data, size_t bytes)
{
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (h) { std::memcpy(GlobalLock(h), data, bytes); GlobalUnlock(h); }
    return h;
}

// Shell IDList Array (CIDA) of one file: the count, the offsets of its folder's item list and of its own (relative to
// the folder), then the two lists. Explorer's paste takes this before CF_HDROP. nullptr when the shell cannot name it.
HGLOBAL ShellIdList(const std::vector<std::wstring>& paths)
{
    HGLOBAL h = nullptr;
    const ShellFiles files(paths);
    std::vector<UINT> cida{0, 0};  // how many files, then where the folder's list is, and each file's own
    std::vector<uint8_t> own;      // the files' own lists, one after the other
    for (const PITEMID_CHILD item : files.items) {
        const auto* from = reinterpret_cast<const uint8_t*>(item);
        cida.push_back(UINT(own.size()));
        own.insert(own.end(), from, from + ILGetSize(item));
    }
    if (files.folder && cida.size() > 2) {
        const UINT folderBytes = ILGetSize(files.folder), head = UINT(cida.size() * sizeof(UINT));
        cida[0] = UINT(cida.size() - 2);
        cida[1] = head;
        for (size_t i = 2; i < cida.size(); ++i) cida[i] += head + folderBytes;
        if ((h = GlobalAlloc(GMEM_MOVEABLE, head + folderBytes + own.size()))) {
            auto* p = static_cast<uint8_t*>(GlobalLock(h));
            std::memcpy(p, cida.data(), head);
            std::memcpy(p + head, files.folder, folderBytes);
            std::memcpy(p + head + folderBytes, own.data(), own.size());
            GlobalUnlock(h);
        }
    }
    return h;
}
} // namespace

// The first by its whole path, which gives the folder; the others by their names in it: a whole path takes the shell
// some 3 ms, a name a tenth of that (a selection may be the thousands of a folder).
ShellFiles::ShellFiles(const std::vector<std::wstring>& paths)
{
    IShellFolder* in = nullptr;
    for (const std::wstring& path : paths) {
        PITEMID_CHILD item = nullptr;
        if (in) {
            std::wstring name = path.substr(path.find_last_of(L"\\/") + 1);
            in->ParseDisplayName(nullptr, nullptr, name.data(), nullptr, reinterpret_cast<PIDLIST_RELATIVE*>(&item), nullptr);
        } else if (const PIDLIST_ABSOLUTE whole = ILCreateFromPathW(path.c_str())) {
            item = ILCloneChild(ILFindLastID(whole));
            if (!folder && (folder = ILClone(whole))) {
                ILRemoveLastID(folder);
                SHBindToObject(nullptr, folder, nullptr, IID_PPV_ARGS(&in));
            }
            ILFree(whole);
        }
        if (item) items.push_back(item);
    }
    if (in) in->Release();
}

ShellFiles::~ShellFiles()
{
    for (PITEMID_CHILD item : items) ILFree(item);
    ILFree(folder);
}

bool CopyFilesToClipboard(HWND hwnd, const std::vector<std::wstring>& paths, std::string& err)
{
    if (paths.empty()) { err = "no file"; return false; }
    // CF_HDROP: DROPFILES, then the names, each ending in a 0, and a 0 after the last.
    std::wstring names;
    for (const std::wstring& p : paths) names.append(p).push_back(L'\0');
    names.push_back(L'\0');
    std::vector<uint8_t> drop(sizeof(DROPFILES) + names.size() * sizeof(wchar_t), 0);
    DROPFILES df{};
    df.pFiles = sizeof(DROPFILES);
    df.fWide = TRUE;
    std::memcpy(drop.data(), &df, sizeof(df));
    std::memcpy(drop.data() + sizeof(df), names.data(), names.size() * sizeof(wchar_t));
    const DWORD effect = DROPEFFECT_COPY;  // Explorer's Ctrl+X says DROPEFFECT_MOVE here
    const struct { UINT format; HGLOBAL h; } items[] = {
        {RegisterClipboardFormatW(CFSTR_SHELLIDLIST), ShellIdList(paths)},
        {CF_HDROP, GlobalCopy(drop.data(), drop.size())},
        {RegisterClipboardFormatW(CFSTR_FILENAMEW), GlobalCopy(paths[0].c_str(), (paths[0].size() + 1) * sizeof(wchar_t))},
        {RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), GlobalCopy(&effect, sizeof(effect))},
    };
    const auto freeAll = [&] { for (const auto& it : items) if (it.h) GlobalFree(it.h); };
    if (!items[1].h || !items[2].h || !items[3].h) { freeAll(); err = "out of memory"; return false; }
    if (!OpenClipboard(hwnd)) { freeAll(); err = "clipboard is busy"; return false; }
    EmptyClipboard();
    bool ok = true;
    for (const auto& it : items)
        if (it.h && !SetClipboardData(it.format, it.h)) { GlobalFree(it.h); ok = ok && it.format != CF_HDROP; }
    CloseClipboard();
    if (!ok) err = "the clipboard did not take the file";
    return ok;
}

} // namespace deneb
