// Tone (brightness / contrast) and colour balance (saturation / temperature): the adjustment itself, its GPU
// constants and the CPU AVX2 version of the baked result.
#include "adjust.h"
#include "simd.h"
#include "util.h"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <type_traits>

// The result of a saved integer sample is floor(x + 0.5) of a float32 value: a fused multiply-add or a
// reassociation elsewhere would move the odd sample across a rounding boundary and make the CPU reference
// disagree with the shaders (adjust.hlsl works with `precise` for the same reason).
#if defined(_MSC_VER)
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
#endif

namespace deneb {

AdjustParams::AdjustParams(const Adjust& a)
    : gain(1.0f + float(std::clamp(a.contrast, -100, 100)) / 100.0f),
      b(float(std::clamp(a.brightness, -100, 100)) / 200.0f),
      sat(1.0f + float(std::clamp(a.saturation, -100, 100)) / 100.0f),
      hasColor(a.saturation != 0 || a.temperature != 0)
{
    const int temp = std::clamp(a.temperature, -100, 100);
    if (temp != 0) {
        // Warm (+t): boost R, gently warm G, reduce B; cool (-t): the reverse. Normalised by Rec.709 luma so
        // neutral grey keeps its brightness while pure black stays black.
        const float t = float(temp) / 100.0f;
        const float rawR = 1.0f + 0.30f * t;
        const float rawG = 1.0f + 0.04f * t;
        const float rawB = 1.0f - 0.30f * t;
        const float norm = (0.2126f * rawR + 0.7152f * rawG) + 0.0722f * rawB;
        tempR = rawR / norm;
        tempG = rawG / norm;
        tempB = rawB / norm;
    }
}

float AdjustValue(float sample, const AdjustParams& p, float invNominal, float nominal, bool integer)
{
    const float v = sample * invNominal;
    float out = (v - 0.5f) * p.gain + 0.5f + p.b;
    if (integer) out = std::floor(std::clamp(out, 0.0f, 1.0f) * nominal + 0.5f);
    return out;
}

void AdjustRgb(float& r, float& g, float& b, const AdjustParams& p, float invNominal, float nominal, bool integer)
{
    r = ((r * invNominal) - 0.5f) * p.gain + 0.5f + p.b;
    g = ((g * invNominal) - 0.5f) * p.gain + 0.5f + p.b;
    b = ((b * invNominal) - 0.5f) * p.gain + 0.5f + p.b;
    if (p.hasColor) {
        r = r * p.tempR;
        g = g * p.tempG;
        b = b * p.tempB;
        const float luma = (0.2126f * r + 0.7152f * g) + 0.0722f * b;
        r = luma + (r - luma) * p.sat;
        g = luma + (g - luma) * p.sat;
        b = luma + (b - luma) * p.sat;
    }
    if (integer) {
        r = std::floor(std::clamp(r, 0.0f, 1.0f) * nominal + 0.5f);
        g = std::floor(std::clamp(g, 0.0f, 1.0f) * nominal + 0.5f);
        b = std::floor(std::clamp(b, 0.0f, 1.0f) * nominal + 0.5f);
    }
}

bool RoiPixelRect(const RoiAdjust& r, const Image& img, uint32_t uncroppedWidth, uint32_t uncroppedHeight, int cropX, int cropY,
                  int out[4])
{
    if (!img.width || !img.height || !uncroppedWidth || !uncroppedHeight) return false;
    // Normalised (of the uncropped file) -> pixels of img, where the pixel centres lie, rounded half up. A crop
    // is at the file's own scale; a reduced preview shows the same part of it, smaller.
    const double s = img.scale > 1 ? 1.0 / img.scale : 1.0;
    const double cx = cropX * s, cy = cropY * s;
    out[0] = int(std::clamp(std::floor(r.x0 * uncroppedWidth * s + 0.5) - cx, 0.0, double(img.width)));
    out[1] = int(std::clamp(std::floor(r.y0 * uncroppedHeight * s + 0.5) - cy, 0.0, double(img.height)));
    out[2] = int(std::clamp(std::floor(r.x1 * uncroppedWidth * s + 0.5) - cx, 0.0, double(img.width)));
    out[3] = int(std::clamp(std::floor(r.y1 * uncroppedHeight * s + 0.5) - cy, 0.0, double(img.height)));
    return out[2] > out[0] && out[3] > out[1];
}

std::vector<AdjustPixelRect> AdjustPixelRects(const AdjustSet& set, const Image& img, uint32_t uncroppedWidth,
                                              uint32_t uncroppedHeight, int cropX, int cropY)
{
    std::vector<AdjustPixelRect> out;
    for (const RoiAdjust& r : set.rois) {
        int p[4];
        if (!RoiPixelRect(r, img, uncroppedWidth, uncroppedHeight, cropX, cropY, p)) continue;
        out.push_back(AdjustPixelRect{p[0], p[1], p[2], p[3], r.adj});
    }
    return out;
}

size_t FillAdjustConstants(AdjustConstants& c, const AdjustSet& set, const Image& img, uint32_t uncroppedWidth,
                           uint32_t uncroppedHeight, int cropX, int cropY)
{
    c = AdjustConstants{};
    if (set.Empty() || !img.width || !img.height || !uncroppedWidth || !uncroppedHeight) return 0;
    const bool rgb = img.srcChannels >= 3;  // colour balance applies to RGB images only (keeps screen = saved 1-ch file)
    c.nominal = float(img.NominalMax());
    c.invNominal = 1.0f / c.nominal;
    c.integer = img.type == PixelType::F32 ? 0u : 1u;
    const AdjustParams base(set.base);
    c.baseGain = base.gain;
    c.baseB = base.b;
    c.baseSat = rgb && base.hasColor ? base.sat : 1.0f;
    c.baseHasColor = rgb && base.hasColor ? 1.0f : 0.0f;
    c.baseTempR = rgb && base.hasColor ? base.tempR : 1.0f;
    c.baseTempG = rgb && base.hasColor ? base.tempG : 1.0f;
    c.baseTempB = rgb && base.hasColor ? base.tempB : 1.0f;
    for (const AdjustPixelRect& r : AdjustPixelRects(set, img, uncroppedWidth, uncroppedHeight, cropX, cropY)) {
        if (c.roiCount == kMaxRoiAdjust) break;
        const size_t i = c.roiCount++;
        const AdjustParams p(r.adj);
        const bool hc = rgb && p.hasColor;
        c.rect[i][0] = float(r.x0);
        c.rect[i][1] = float(r.y0);
        c.rect[i][2] = float(r.x1);
        c.rect[i][3] = float(r.y1);
        c.bc[i][0] = p.gain;
        c.bc[i][1] = p.b;
        c.bc[i][2] = hc ? p.sat : 1.0f;
        c.bc[i][3] = hc ? 1.0f : 0.0f;
        c.temp[i][0] = hc ? p.tempR : 1.0f;
        c.temp[i][1] = hc ? p.tempG : 1.0f;
        c.temp[i][2] = hc ? p.tempB : 1.0f;
        c.temp[i][3] = 0.0f;
    }
    c.active = 1.0f;
    return sizeof(AdjustConstants);
}

void AdjustHistory::Record(const AdjustSet& before, const AdjustSet& after)
{
    if (before == after) return;
    undo_.push_back(before);
    if (undo_.size() > 64) undo_.pop_front();
    redo_.clear();
}

bool AdjustHistory::Undo(AdjustSet& set)
{
    if (undo_.empty()) return false;
    redo_.push_back(set);
    set = undo_.back();
    undo_.pop_back();
    return true;
}

bool AdjustHistory::Redo(AdjustSet& set)
{
    if (redo_.empty()) return false;
    undo_.push_back(set);
    set = redo_.back();
    redo_.pop_back();
    return true;
}

namespace {

struct VecParams {
    __m256 invNominal, gain, b, sat, tempR, tempG, tempB, nominal;
    bool hasColor;
    bool integer;
};

// Eight samples through tone only: AdjustValue() step for step, so a vector and a loop give the same bits.
inline __m256 Adjust8(__m256 v, const VecParams& p)
{
    const __m256 vHalf = _mm256_set1_ps(0.5f);
    v = _mm256_mul_ps(v, p.invNominal);
    v = _mm256_mul_ps(_mm256_sub_ps(v, vHalf), p.gain);
    v = _mm256_add_ps(_mm256_add_ps(v, vHalf), p.b);
    if (p.integer)
        v = _mm256_floor_ps(_mm256_add_ps(_mm256_mul_ps(simd::Clamp(v, _mm256_setzero_ps(), _mm256_set1_ps(1.0f)), p.nominal), vHalf));
    return v;
}

// Eight RGB pixels through tone + colour balance: AdjustRgb() step for step.
inline void AdjustRgb8(__m256& r, __m256& g, __m256& b, const VecParams& p)
{
    const __m256 vHalf = _mm256_set1_ps(0.5f);
    auto tone = [&](__m256 v) {
        v = _mm256_mul_ps(v, p.invNominal);
        v = _mm256_mul_ps(_mm256_sub_ps(v, vHalf), p.gain);
        return _mm256_add_ps(_mm256_add_ps(v, vHalf), p.b);
    };
    r = tone(r);
    g = tone(g);
    b = tone(b);
    if (p.hasColor) {
        r = _mm256_mul_ps(r, p.tempR);
        g = _mm256_mul_ps(g, p.tempG);
        b = _mm256_mul_ps(b, p.tempB);
        const __m256 lr = _mm256_mul_ps(_mm256_set1_ps(0.2126f), r);
        const __m256 lg = _mm256_mul_ps(_mm256_set1_ps(0.7152f), g);
        const __m256 lb = _mm256_mul_ps(_mm256_set1_ps(0.0722f), b);
        const __m256 luma = _mm256_add_ps(_mm256_add_ps(lr, lg), lb);
        r = _mm256_add_ps(luma, _mm256_mul_ps(_mm256_sub_ps(r, luma), p.sat));
        g = _mm256_add_ps(luma, _mm256_mul_ps(_mm256_sub_ps(g, luma), p.sat));
        b = _mm256_add_ps(luma, _mm256_mul_ps(_mm256_sub_ps(b, luma), p.sat));
    }
    if (p.integer) {
        const __m256 vZero = _mm256_setzero_ps(), vOne = _mm256_set1_ps(1.0f);
        auto quant = [&](__m256 v) {
            return _mm256_floor_ps(_mm256_add_ps(_mm256_mul_ps(simd::Clamp(v, vZero, vOne), p.nominal), vHalf));
        };
        r = quant(r);
        g = quant(g);
        b = quant(b);
    }
}

// Eight stored samples of one channel as floats, and eight back again (an integer result was clamped to its range
// before it was rounded).
template <typename T>
inline __m256 Load8(const T* d);
template <>
inline __m256 Load8<uint8_t>(const uint8_t* d) { return _mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)d))); }
template <>
inline __m256 Load8<uint16_t>(const uint16_t* d) { return _mm256_cvtepi32_ps(_mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i*)d))); }
template <>
inline __m256 Load8<float>(const float* d) { return _mm256_loadu_ps(d); }

template <typename T>
inline __m128i Narrow8(__m256 v);
template <>
inline __m128i Narrow8<uint8_t>(__m256 v)
{
    const __m256i i = _mm256_cvttps_epi32(v);
    __m256i x = _mm256_packs_epi32(i, i);
    x = _mm256_packus_epi16(x, x);  // per 128-bit half: its four samples' bytes, four times over
    return _mm_unpacklo_epi32(_mm256_castsi256_si128(x), _mm256_extracti128_si256(x, 1));  // samples 0..3 and 4..7
}
template <>
inline __m128i Narrow8<uint16_t>(__m256 v)
{
    const __m256i x = _mm256_packus_epi32(_mm256_cvttps_epi32(v), _mm256_cvttps_epi32(v));  // per half: its four samples, twice
    return _mm_unpacklo_epi64(_mm256_castsi256_si128(x), _mm256_extracti128_si256(x, 1));
}

template <typename T>
inline void Store8(T* d, __m256 v);
template <>
inline void Store8<uint8_t>(uint8_t* d, __m256 v) { _mm_storel_epi64((__m128i*)d, Narrow8<uint8_t>(v)); }
template <>
inline void Store8<uint16_t>(uint16_t* d, __m256 v) { _mm_storeu_si128((__m128i*)d, Narrow8<uint16_t>(v)); }
template <>
inline void Store8<float>(float* d, __m256 v) { _mm256_storeu_ps(d, v); }

// count pixels from d, all under one adjustment, in place: whole pixels with AVX2, the rest pixel by pixel.
// T: the sample type, Ch: stored channels per pixel (RGB is stored as RGBA).
template <typename T, uint32_t Ch>
void AdjustSpan(T* d, uint32_t count, const VecParams& v, const AdjustParams& p, float invNominal, float nominal, bool integer)
{
    uint32_t x = 0;
    if constexpr (Ch == 1) {
        for (; x + 8 <= count; x += 8) Store8(d + x, Adjust8(Load8(d + x), v));
    } else if constexpr (std::is_same_v<T, float> && Ch == 2) {
        for (; x + 4 <= count; x += 4) {
            const __m256 src = _mm256_loadu_ps(d + size_t(x) * 2);
            _mm256_storeu_ps(d + size_t(x) * 2, _mm256_blend_ps(Adjust8(src, v), src, 0b10101010));
        }
    } else if constexpr (std::is_same_v<T, float>) {
        // RGBA float: without colour balance, two pixels per vector directly; with colour balance, transpose
        // eight pixels into R/G/B/A planes so saturation/temperature run 8-wide and alpha stays untouched.
        if (!v.hasColor) {
            for (; x + 2 <= count; x += 2) {
                const __m256 src = _mm256_loadu_ps(d + size_t(x) * 4);
                _mm256_storeu_ps(d + size_t(x) * 4, _mm256_blend_ps(Adjust8(src, v), src, 0b10001000));
            }
        } else {
            for (; x + 8 <= count; x += 8) {
                float* px = d + size_t(x) * 4;
                const __m256 v0 = _mm256_loadu_ps(px), v1 = _mm256_loadu_ps(px + 8);
                const __m256 v2 = _mm256_loadu_ps(px + 16), v3 = _mm256_loadu_ps(px + 24);
                const __m256 p0 = _mm256_permute2f128_ps(v0, v2, 0x20), p1 = _mm256_permute2f128_ps(v0, v2, 0x31);
                const __m256 p2 = _mm256_permute2f128_ps(v1, v3, 0x20), p3 = _mm256_permute2f128_ps(v1, v3, 0x31);
                const __m256 t0 = _mm256_unpacklo_ps(p0, p1), t1 = _mm256_unpackhi_ps(p0, p1);
                const __m256 t2 = _mm256_unpacklo_ps(p2, p3), t3 = _mm256_unpackhi_ps(p2, p3);
                __m256 r = _mm256_shuffle_ps(t0, t2, 0x44), g = _mm256_shuffle_ps(t0, t2, 0xEE);
                __m256 b = _mm256_shuffle_ps(t1, t3, 0x44);
                const __m256 a = _mm256_shuffle_ps(t1, t3, 0xEE);
                AdjustRgb8(r, g, b, v);
                const __m256 s0 = _mm256_unpacklo_ps(r, g), s1 = _mm256_unpackhi_ps(r, g);
                const __m256 s2 = _mm256_unpacklo_ps(b, a), s3 = _mm256_unpackhi_ps(b, a);
                const __m256 u0 = _mm256_shuffle_ps(s0, s2, 0x44), u1 = _mm256_shuffle_ps(s0, s2, 0xEE);
                const __m256 u2 = _mm256_shuffle_ps(s1, s3, 0x44), u3 = _mm256_shuffle_ps(s1, s3, 0xEE);
                _mm256_storeu_ps(px, _mm256_permute2f128_ps(u0, u1, 0x20));
                _mm256_storeu_ps(px + 8, _mm256_permute2f128_ps(u2, u3, 0x20));
                _mm256_storeu_ps(px + 16, _mm256_permute2f128_ps(u0, u1, 0x31));
                _mm256_storeu_ps(px + 24, _mm256_permute2f128_ps(u2, u3, 0x31));
            }
        }
    } else if constexpr (std::is_same_v<T, uint8_t> && Ch == 2) {
        const __m128i kEven = _mm_setr_epi8(0, 2, 4, 6, 8, 10, 12, 14, -1, -1, -1, -1, -1, -1, -1, -1);
        const __m128i kGrayAtEven = _mm_setr_epi8(0, -1, 1, -1, 2, -1, 3, -1, 4, -1, 5, -1, 6, -1, 7, -1);
        const __m128i kAlphaAtOdd = _mm_setr_epi8(-1, 1, -1, 3, -1, 5, -1, 7, -1, 9, -1, 11, -1, 13, -1, 15);
        for (; x + 8 <= count; x += 8) {
            uint8_t* px = d + size_t(x) * 2;
            const __m128i src = _mm_loadu_si128((const __m128i*)px);
            const __m128i gray = Narrow8<uint8_t>(Adjust8(_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_shuffle_epi8(src, kEven))), v));
            _mm_storeu_si128((__m128i*)px, _mm_or_si128(_mm_shuffle_epi8(gray, kGrayAtEven), _mm_shuffle_epi8(src, kAlphaAtOdd)));
        }
    } else if constexpr (std::is_same_v<T, uint16_t> && Ch == 2) {
        const __m256i kLow = _mm256_set1_epi32(0xFFFF), kHigh = _mm256_set1_epi32(int(0xFFFF0000u));
        for (; x + 8 <= count; x += 8) {
            uint16_t* px = d + size_t(x) * 2;
            const __m256i src = _mm256_loadu_si256((const __m256i*)px);
            // One pixel per 32-bit lane, its gray sample in the low word: the same layout as the adjusted integers.
            const __m256i gray = _mm256_and_si256(_mm256_cvttps_epi32(Adjust8(_mm256_cvtepi32_ps(_mm256_and_si256(src, kLow)), v)), kLow);
            _mm256_storeu_si256((__m256i*)px, _mm256_or_si256(gray, _mm256_and_si256(src, kHigh)));
        }
    } else if constexpr (std::is_same_v<T, uint8_t>) {
        // RGBA: one pixel per 32-bit lane, R in the low byte.
        const __m256i kFF = _mm256_set1_epi32(0xFF), kAlpha = _mm256_set1_epi32(int(0xFF000000u));
        for (; x + 8 <= count; x += 8) {
            uint8_t* px = d + size_t(x) * 4;
            const __m256i src = _mm256_loadu_si256((const __m256i*)px);
            __m256 fr = _mm256_cvtepi32_ps(_mm256_and_si256(src, kFF));
            __m256 fg = _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(src, 8), kFF));
            __m256 fb = _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(src, 16), kFF));
            AdjustRgb8(fr, fg, fb, v);
            const __m256i r = _mm256_cvttps_epi32(fr), g = _mm256_cvttps_epi32(fg), b = _mm256_cvttps_epi32(fb);
            _mm256_storeu_si256((__m256i*)px,
                _mm256_or_si256(_mm256_and_si256(src, kAlpha),
                                _mm256_or_si256(_mm256_slli_epi32(_mm256_and_si256(g, kFF), 8),
                                                _mm256_or_si256(_mm256_and_si256(r, kFF), _mm256_slli_epi32(_mm256_and_si256(b, kFF), 16)))));
        }
    } else {
        // RGBA, 16-bit: two words per 32-bit lane and two lanes per pixel. R, G, B and A of eight pixels are
        // brought together, adjusted, and laid back out.
        const __m256i kLow = _mm256_set1_epi32(0xFFFF);
        auto even = [](__m256i x) { return _mm256_permute4x64_epi64(_mm256_shuffle_epi32(x, 0x88), 0x08); };
        auto odd = [](__m256i x) { return _mm256_permute4x64_epi64(_mm256_shuffle_epi32(x, 0xDD), 0x08); };
        auto eight = [](const __m256i& lo, const __m256i& hi) {
            return _mm256_inserti128_si256(_mm256_castsi128_si256(_mm256_castsi256_si128(lo)), _mm256_castsi256_si128(hi), 1);
        };
        for (; x + 8 <= count; x += 8) {
            uint16_t* px = d + size_t(x) * 4;
            const __m256i s0 = _mm256_loadu_si256((const __m256i*)px), s1 = _mm256_loadu_si256((const __m256i*)(px + 16));
            const __m256i x0 = _mm256_and_si256(s0, kLow), x1 = _mm256_and_si256(s1, kLow);  // R | B of each pixel
            const __m256i y0 = _mm256_srli_epi32(s0, 16), y1 = _mm256_srli_epi32(s1, 16);    // G | A
            __m256 fr = _mm256_cvtepi32_ps(eight(even(x0), even(x1)));
            __m256 fg = _mm256_cvtepi32_ps(eight(even(y0), even(y1)));
            __m256 fb = _mm256_cvtepi32_ps(eight(odd(x0), odd(x1)));
            AdjustRgb8(fr, fg, fb, v);
            const __m256i r = _mm256_cvttps_epi32(fr), g = _mm256_cvttps_epi32(fg), b = _mm256_cvttps_epi32(fb);
            const __m256i rg = _mm256_or_si256(_mm256_and_si256(r, kLow), _mm256_slli_epi32(_mm256_and_si256(g, kLow), 16));
            const __m256i ba = _mm256_or_si256(_mm256_and_si256(b, kLow), _mm256_slli_epi32(eight(odd(y0), odd(y1)), 16));
            const __m256i lo = _mm256_unpacklo_epi32(rg, ba), hi = _mm256_unpackhi_epi32(rg, ba);
            _mm256_storeu_si256((__m256i*)px, _mm256_permute2x128_si256(lo, hi, 0x20));
            _mm256_storeu_si256((__m256i*)(px + 16), _mm256_permute2x128_si256(lo, hi, 0x31));
        }
    }
    for (; x < count; ++x) {
        T* px = d + size_t(x) * Ch;
        if constexpr (Ch >= 3) {
            float r = float(px[0]), g = float(px[1]), b = float(px[2]);
            AdjustRgb(r, g, b, p, invNominal, nominal, integer);
            px[0] = T(r);
            px[1] = T(g);
            px[2] = T(b);
        } else {
            px[0] = T(AdjustValue(float(px[0]), p, invNominal, nominal, integer));
        }
    }
}

struct Span {
    uint32_t x0, x1;  // pixels, half-open
    AdjustParams p;
};

// The stretches of one row that lie under one adjustment each (the last region containing a pixel wins).
uint32_t SpansOfRow(const AdjustConstants& c, uint32_t y, uint32_t width, Span* spans)
{
    const AdjustParams base(c.baseGain, c.baseB, c.baseSat, c.baseTempR, c.baseTempG, c.baseTempB, c.baseHasColor != 0.0f);
    uint32_t edges[2 * kMaxRoiAdjust + 2];
    uint32_t e = 0, regions = 0;
    edges[e++] = 0;
    for (uint32_t i = 0; i < c.roiCount; ++i) {
        if (y < uint32_t(c.rect[i][1]) || y >= uint32_t(c.rect[i][3])) continue;
        edges[e++] = uint32_t(c.rect[i][0]);
        edges[e++] = uint32_t(c.rect[i][2]);
        ++regions;
    }
    if (!regions) {
        spans[0] = Span{0, width, base};
        return 1;
    }
    edges[e++] = width;
    std::sort(edges, edges + e);
    e = uint32_t(std::unique(edges, edges + e) - edges);
    uint32_t count = 0;
    for (uint32_t j = 0; j + 1 < e; ++j) {
        const uint32_t x = edges[j];
        AdjustParams p = base;
        for (uint32_t i = 0; i < c.roiCount; ++i)
            if (x >= uint32_t(c.rect[i][0]) && x < uint32_t(c.rect[i][2]) && y >= uint32_t(c.rect[i][1]) && y < uint32_t(c.rect[i][3]))
                p = AdjustParams(c.bc[i][0], c.bc[i][1], c.bc[i][2], c.temp[i][0], c.temp[i][1], c.temp[i][2], c.bc[i][3] != 0.0f);
        spans[count++] = Span{x, edges[j + 1], p};
    }
    return count;
}

template <typename T>
void AdjustSpans(uint8_t* row, const Span* spans, uint32_t n, uint32_t ch, float invNominal, float nominal, bool integer)
{
    for (uint32_t s = 0; s < n; ++s) {
        const AdjustParams& p = spans[s].p;
        const VecParams v{_mm256_set1_ps(invNominal), _mm256_set1_ps(p.gain),  _mm256_set1_ps(p.b),
                          _mm256_set1_ps(p.sat),      _mm256_set1_ps(p.tempR), _mm256_set1_ps(p.tempG),
                          _mm256_set1_ps(p.tempB),    _mm256_set1_ps(nominal), p.hasColor,
                          integer};
        T* d = reinterpret_cast<T*>(row) + size_t(spans[s].x0) * ch;
        const uint32_t count = spans[s].x1 - spans[s].x0;
        switch (ch) {
        case 1: AdjustSpan<T, 1>(d, count, v, p, invNominal, nominal, integer); break;
        case 2: AdjustSpan<T, 2>(d, count, v, p, invNominal, nominal, integer); break;
        default: AdjustSpan<T, 4>(d, count, v, p, invNominal, nominal, integer); break;
        }
    }
}

}  // namespace

void ApplyAdjust(Image& img, const AdjustSet& set, int cropX, int cropY, uint32_t uncroppedWidth, uint32_t uncroppedHeight)
{
    AdjustConstants c;
    if (!FillAdjustConstants(c, set, img, uncroppedWidth ? uncroppedWidth : img.FullWidth(),
                             uncroppedHeight ? uncroppedHeight : img.FullHeight(), cropX, cropY))
        return;
    const uint32_t w = img.width, h = img.height, ch = img.channels;
    const bool integer = img.type != PixelType::F32;
    // Rows in parallel; in each, the samples under one adjustment are handled in one go, eight pixels at a time.
    ParallelRange(h, 32, [&](size_t begin, size_t end) {
        Span spans[2 * kMaxRoiAdjust + 1];
        for (size_t y = begin; y < end; ++y) {
            const uint32_t n = SpansOfRow(c, uint32_t(y), w, spans);
            uint8_t* row = img.Row(uint32_t(y));
            switch (img.type) {
            case PixelType::U8: AdjustSpans<uint8_t>(row, spans, n, ch, c.invNominal, c.nominal, integer); break;
            case PixelType::U16: AdjustSpans<uint16_t>(row, spans, n, ch, c.invNominal, c.nominal, integer); break;
            case PixelType::F32: AdjustSpans<float>(row, spans, n, ch, c.invNominal, c.nominal, integer); break;
            }
        }
    });
    img.statsValid = false;
}

std::wstring SignedText(int v)
{
    return (v > 0 ? L"+" : v < 0 ? L"-" : L"") + std::to_wstring(std::abs(v));
}

std::wstring AdjustText(const Adjust& a)
{
    const bool tone = a.brightness != 0 || a.contrast != 0;
    const bool color = a.saturation != 0 || a.temperature != 0;
    std::wstring s;
    if (tone || !color) s = L"B" + SignedText(a.brightness) + L" C" + SignedText(a.contrast);
    if (color) {
        if (!s.empty()) s += L" ";
        s += L"S" + SignedText(a.saturation) + L" T" + SignedText(a.temperature);
    }
    return s;
}

bool ParseRoiAdjust(const std::wstring& text, uint32_t w, uint32_t h, RoiAdjust& out)
{
    int x0, y0, x1, y1, b, c, s = 0, t = 0;
    const int n = swscanf(text.c_str(), L"%d,%d,%d,%d:%d,%d,%d,%d", &x0, &y0, &x1, &y1, &b, &c, &s, &t);
    if (!w || !h || (n != 6 && n != 8)) return false;
    if (x0 < 0 || y0 < 0 || x1 <= x0 || y1 <= y0 || uint32_t(x1) > w || uint32_t(y1) > h) return false;
    out.x0 = float(double(x0) / w);
    out.y0 = float(double(y0) / h);
    out.x1 = float(double(x1) / w);
    out.y1 = float(double(y1) / h);
    out.adj = Adjust{std::clamp(b, -100, 100), std::clamp(c, -100, 100), std::clamp(s, -100, 100), std::clamp(t, -100, 100)};
    return true;
}

} // namespace deneb

#if defined(_MSC_VER)
#pragma float_control(pop)
#endif
