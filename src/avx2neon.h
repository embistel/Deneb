#pragma once
// The AVX2 intrinsics Deneb's kernels use, as NEON (Windows on ARM64). The kernels are written once, for eight lanes
// (simd.h, adjust.cpp, clipboard.cpp, gdiview.cpp, color.cpp, image.cpp, codec/raw.cpp ...): here eight lanes are two
// NEON registers, and every function gives the bits its x86 original gives, so that the same picture comes out of
// both builds (tools/simdtest/ops.cpp runs both and compares them). Where NEON has something better than a translation
// (vld4 for a transpose, a table of bytes), the kernel has its own few lines under DENEB_NEON.
//
// What is not x86's to the letter, and why it does not show:
//  - blendv takes a mask of whole lanes (a comparison's result), not the sign bit of any value.
//  - shuffle_epi8 takes indices 0..15 or negative ones.
//  - srlv takes counts of 0..127.
//  - NaNs keep another payload and sign (they are only ever compared or converted).
// A shift, shuffle or permute by a constant is a template: a count known only at run time does not compile (srlv takes
// one). A constant no kernel uses fails its static_assert: add it there, and to the test.
#include <arm_neon.h>

#include <cstddef>
#include <cstdint>

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define DENEB_NEON_FN __forceinline
#else
#define DENEB_NEON_FN inline __attribute__((always_inline))
#endif

struct __m128i { uint8x16_t v; };
struct __m128 { float32x4_t v; };
struct __m256i { uint32x4_t lo, hi; };
struct __m256 { float32x4_t lo, hi; };

#define _CMP_LT_OQ 17
#define _CMP_GT_OQ 30
#define _CMP_ORD_Q 7
#define _MM_FROUND_TO_NEAREST_INT 0
#define _MM_FROUND_TO_NEG_INF 1
#define _MM_FROUND_NO_EXC 8

// A spinning thread's pause: ISB stalls about as long as x86's PAUSE; YIELD is a no-op on the CPUs Windows runs on.
DENEB_NEON_FN void _mm_pause()
{
#if defined(_MSC_VER)
    __isb(_ARM64_BARRIER_SY);
#else
    __asm__ __volatile__("isb");
#endif
}

namespace deneb {
namespace neon {

// x86 converts NaN and what does not fit to 0x80000000; NEON gives 0 and the nearest end of the range.
DENEB_NEON_FN uint32x4_t Indefinite(float32x4_t x, int32x4_t i)
{
    return vbslq_u32(vcltq_f32(x, vdupq_n_f32(2147483648.0f)), vreinterpretq_u32_s32(i), vdupq_n_u32(0x80000000u));
}
DENEB_NEON_FN uint32x4_t Truncate(float32x4_t x) { return Indefinite(x, vcvtq_s32_f32(x)); }
DENEB_NEON_FN uint32x4_t Round(float32x4_t x) { return Indefinite(x, vcvtnq_s32_f32(x)); }

// minps / maxps: the second operand when the two are equal or one is a NaN.
DENEB_NEON_FN float32x4_t Min(float32x4_t a, float32x4_t b) { return vbslq_f32(vcltq_f32(a, b), a, b); }
DENEB_NEON_FN float32x4_t Max(float32x4_t a, float32x4_t b) { return vbslq_f32(vcgtq_f32(a, b), a, b); }

template <int Op>
DENEB_NEON_FN uint32x4_t Compare(float32x4_t a, float32x4_t b)
{
    static_assert(Op == _CMP_LT_OQ || Op == _CMP_GT_OQ || Op == _CMP_ORD_Q);
    if constexpr (Op == _CMP_LT_OQ) return vcltq_f32(a, b);
    else if constexpr (Op == _CMP_GT_OQ) return vcgtq_f32(a, b);
    else return vandq_u32(vceqq_f32(a, a), vceqq_f32(b, b));
}

template <int N>
DENEB_NEON_FN uint32x4_t ShiftRight(uint32x4_t a)
{
    static_assert(N >= 0 && N < 32);
    if constexpr (N == 0) return a;
    else return vshrq_n_u32(a, N);
}
template <int N>
DENEB_NEON_FN uint32x4_t ShiftRightSigned(uint32x4_t a)
{
    static_assert(N >= 0 && N < 32);
    if constexpr (N == 0) return a;
    else return vreinterpretq_u32_s32(vshrq_n_s32(vreinterpretq_s32_u32(a), N));
}
template <int N>
DENEB_NEON_FN uint32x4_t ShiftLeft(uint32x4_t a)
{
    static_assert(N >= 0 && N < 32);
    return vshlq_n_u32(a, N);
}

// shufps within a half: the pairs and the evens / odds of a and b.
template <int Imm>
DENEB_NEON_FN float32x4_t ShufflePs(float32x4_t a, float32x4_t b)
{
    static_assert(Imm == 0x44 || Imm == 0xEE || Imm == 0x88 || Imm == 0xDD);
    if constexpr (Imm == 0x44) return vcombine_f32(vget_low_f32(a), vget_low_f32(b));
    else if constexpr (Imm == 0xEE) return vcombine_f32(vget_high_f32(a), vget_high_f32(b));
    else if constexpr (Imm == 0x88) return vuzp1q_f32(a, b);
    else return vuzp2q_f32(a, b);
}
template <int Imm>
DENEB_NEON_FN uint32x4_t ShuffleEpi32(uint32x4_t a)
{
    static_assert(Imm == 0x88 || Imm == 0xDD);
    if constexpr (Imm == 0x88) return vuzp1q_u32(a, a);
    else return vuzp2q_u32(a, a);
}

// One of the four 64-bit pieces of a, one of the four halves of a and b.
template <int I>
DENEB_NEON_FN uint32x2_t Piece(__m256i a)
{
    if constexpr (I == 0) return vget_low_u32(a.lo);
    else if constexpr (I == 1) return vget_high_u32(a.lo);
    else if constexpr (I == 2) return vget_low_u32(a.hi);
    else return vget_high_u32(a.hi);
}
template <int Imm>
DENEB_NEON_FN __m256i Permute4x64(__m256i a)
{
    return {vcombine_u32(Piece<Imm & 3>(a), Piece<(Imm >> 2) & 3>(a)), vcombine_u32(Piece<(Imm >> 4) & 3>(a), Piece<(Imm >> 6) & 3>(a))};
}
template <int I, typename V, typename Q>
DENEB_NEON_FN Q Half(V a, V b)
{
    static_assert(I >= 0 && I < 4);
    if constexpr (I == 0) return a.lo;
    else if constexpr (I == 1) return a.hi;
    else if constexpr (I == 2) return b.lo;
    else return b.hi;
}
template <int Imm>
DENEB_NEON_FN __m256 Permute2x128(__m256 a, __m256 b)
{
    return {Half<Imm & 15, __m256, float32x4_t>(a, b), Half<(Imm >> 4) & 15, __m256, float32x4_t>(a, b)};
}
template <int Imm>
DENEB_NEON_FN __m256i Permute2x128(__m256i a, __m256i b)
{
    return {Half<Imm & 15, __m256i, uint32x4_t>(a, b), Half<(Imm >> 4) & 15, __m256i, uint32x4_t>(a, b)};
}

constexpr uint64_t Pair(uint32_t lo, uint32_t hi) { return uint64_t(hi) << 32 | lo; }
constexpr uint64_t Eight(int a, int b, int c, int d, int e, int f, int g, int h)
{
    return uint64_t(uint8_t(a)) | uint64_t(uint8_t(b)) << 8 | uint64_t(uint8_t(c)) << 16 | uint64_t(uint8_t(d)) << 24 |
           uint64_t(uint8_t(e)) << 32 | uint64_t(uint8_t(f)) << 40 | uint64_t(uint8_t(g)) << 48 | uint64_t(uint8_t(h)) << 56;
}

template <int Imm>
DENEB_NEON_FN float32x4_t Blend(float32x4_t a, float32x4_t b)
{
    constexpr uint32_t kAll = 0xFFFFFFFFu;
    const uint32x4_t m = vcombine_u32(vcreate_u32(Pair(Imm & 1 ? kAll : 0, Imm & 2 ? kAll : 0)),
                                      vcreate_u32(Pair(Imm & 4 ? kAll : 0, Imm & 8 ? kAll : 0)));
    return vbslq_f32(m, b, a);
}

// Four words at base + index: the indices leave the vector two at a time.
DENEB_NEON_FN uint32x4_t Gather(const void* base, uint32x4_t index)
{
    const uint32_t* p = static_cast<const uint32_t*>(base);
    const int64_t a = int64_t(vgetq_lane_u64(vreinterpretq_u64_u32(index), 0)), b = int64_t(vgetq_lane_u64(vreinterpretq_u64_u32(index), 1));
    uint32x4_t r = vld1q_dup_u32(p + int32_t(a));
    r = vld1q_lane_u32(p + (a >> 32), r, 1);
    r = vld1q_lane_u32(p + int32_t(b), r, 2);
    return vld1q_lane_u32(p + (b >> 32), r, 3);
}
template <int Scale>
DENEB_NEON_FN __m256i Gather8(const void* base, __m256i index)
{
    static_assert(Scale == 4);
    return {Gather(base, index.lo), Gather(base, index.hi)};
}

}  // namespace neon
}  // namespace deneb

// ---- constants, loads and stores
DENEB_NEON_FN __m256 _mm256_setzero_ps() { const float32x4_t z = vdupq_n_f32(0.0f); return {z, z}; }
DENEB_NEON_FN __m256i _mm256_setzero_si256() { const uint32x4_t z = vdupq_n_u32(0); return {z, z}; }
DENEB_NEON_FN __m256 _mm256_set1_ps(float x) { const float32x4_t v = vdupq_n_f32(x); return {v, v}; }
DENEB_NEON_FN __m256i _mm256_set1_epi32(int x) { const uint32x4_t v = vdupq_n_u32(uint32_t(x)); return {v, v}; }
DENEB_NEON_FN __m256i _mm256_setr_epi32(int a, int b, int c, int d, int e, int f, int g, int h)
{
    using deneb::neon::Pair;
    return {vcombine_u32(vcreate_u32(Pair(uint32_t(a), uint32_t(b))), vcreate_u32(Pair(uint32_t(c), uint32_t(d)))),
            vcombine_u32(vcreate_u32(Pair(uint32_t(e), uint32_t(f))), vcreate_u32(Pair(uint32_t(g), uint32_t(h))))};
}
DENEB_NEON_FN __m256 _mm256_loadu_ps(const float* p) { return {vld1q_f32(p), vld1q_f32(p + 4)}; }
DENEB_NEON_FN void _mm256_storeu_ps(float* p, __m256 a) { vst1q_f32(p, a.lo); vst1q_f32(p + 4, a.hi); }
DENEB_NEON_FN __m256i _mm256_loadu_si256(const __m256i* p)
{
    const uint8_t* b = reinterpret_cast<const uint8_t*>(p);
    return {vreinterpretq_u32_u8(vld1q_u8(b)), vreinterpretq_u32_u8(vld1q_u8(b + 16))};
}
DENEB_NEON_FN void _mm256_storeu_si256(__m256i* p, __m256i a)
{
    uint8_t* b = reinterpret_cast<uint8_t*>(p);
    vst1q_u8(b, vreinterpretq_u8_u32(a.lo));
    vst1q_u8(b + 16, vreinterpretq_u8_u32(a.hi));
}
DENEB_NEON_FN void _mm256_store_si256(__m256i* p, __m256i a) { _mm256_storeu_si256(p, a); }

DENEB_NEON_FN __m128i _mm_setzero_si128() { return {vdupq_n_u8(0)}; }
DENEB_NEON_FN __m128i _mm_set1_epi16(short x) { return {vreinterpretq_u8_s16(vdupq_n_s16(x))}; }
DENEB_NEON_FN __m128i _mm_set1_epi32(int x) { return {vreinterpretq_u8_s32(vdupq_n_s32(x))}; }
DENEB_NEON_FN __m128i _mm_set1_epi64x(int64_t x) { return {vreinterpretq_u8_s64(vdupq_n_s64(x))}; }
DENEB_NEON_FN __m128i _mm_setr_epi8(int a, int b, int c, int d, int e, int f, int g, int h, int i, int j, int k, int l, int m, int n, int o, int p)
{
    return {vcombine_u8(vcreate_u8(deneb::neon::Eight(a, b, c, d, e, f, g, h)), vcreate_u8(deneb::neon::Eight(i, j, k, l, m, n, o, p)))};
}
DENEB_NEON_FN __m128i _mm_loadu_si128(const __m128i* p) { return {vld1q_u8(reinterpret_cast<const uint8_t*>(p))}; }
DENEB_NEON_FN void _mm_storeu_si128(__m128i* p, __m128i a) { vst1q_u8(reinterpret_cast<uint8_t*>(p), a.v); }
DENEB_NEON_FN __m128i _mm_loadl_epi64(const __m128i* p) { return {vcombine_u8(vld1_u8(reinterpret_cast<const uint8_t*>(p)), vdup_n_u8(0))}; }
DENEB_NEON_FN void _mm_storel_epi64(__m128i* p, __m128i a) { vst1_u8(reinterpret_cast<uint8_t*>(p), vget_low_u8(a.v)); }
DENEB_NEON_FN __m128i _mm_cvtsi32_si128(int x) { return {vreinterpretq_u8_u32(vsetq_lane_u32(uint32_t(x), vdupq_n_u32(0), 0))}; }
DENEB_NEON_FN __m128i _mm_cvtsi64_si128(int64_t x) { return {vcombine_u8(vcreate_u8(uint64_t(x)), vdup_n_u8(0))}; }
DENEB_NEON_FN int64_t _mm_cvtsi128_si64(__m128i a) { return int64_t(vgetq_lane_u64(vreinterpretq_u64_u8(a.v), 0)); }
DENEB_NEON_FN float _mm_cvtss_f32(__m128 a) { return vgetq_lane_f32(a.v, 0); }

// ---- halves and reinterpretations
DENEB_NEON_FN __m256 _mm256_castsi256_ps(__m256i a) { return {vreinterpretq_f32_u32(a.lo), vreinterpretq_f32_u32(a.hi)}; }
DENEB_NEON_FN __m256i _mm256_castps_si256(__m256 a) { return {vreinterpretq_u32_f32(a.lo), vreinterpretq_u32_f32(a.hi)}; }
DENEB_NEON_FN __m128i _mm256_castsi256_si128(__m256i a) { return {vreinterpretq_u8_u32(a.lo)}; }
DENEB_NEON_FN __m256i _mm256_castsi128_si256(__m128i a) { const uint32x4_t v = vreinterpretq_u32_u8(a.v); return {v, v}; }  // (upper half: anything)
#define _mm256_extracti128_si256(a, i) deneb_extract128<(i)>(a)
template <int I>
DENEB_NEON_FN __m128i deneb_extract128(__m256i a) { return {vreinterpretq_u8_u32(I & 1 ? a.hi : a.lo)}; }
#define _mm256_inserti128_si256(a, b, i) deneb_insert128<(i)>(a, b)
template <int I>
DENEB_NEON_FN __m256i deneb_insert128(__m256i a, __m128i b)
{
    if constexpr (I & 1) return {a.lo, vreinterpretq_u32_u8(b.v)};
    else return {vreinterpretq_u32_u8(b.v), a.hi};
}

// ---- floats
DENEB_NEON_FN __m256 _mm256_add_ps(__m256 a, __m256 b) { return {vaddq_f32(a.lo, b.lo), vaddq_f32(a.hi, b.hi)}; }
DENEB_NEON_FN __m256 _mm256_sub_ps(__m256 a, __m256 b) { return {vsubq_f32(a.lo, b.lo), vsubq_f32(a.hi, b.hi)}; }
DENEB_NEON_FN __m256 _mm256_mul_ps(__m256 a, __m256 b) { return {vmulq_f32(a.lo, b.lo), vmulq_f32(a.hi, b.hi)}; }
DENEB_NEON_FN __m256 _mm256_div_ps(__m256 a, __m256 b) { return {vdivq_f32(a.lo, b.lo), vdivq_f32(a.hi, b.hi)}; }
DENEB_NEON_FN __m256 _mm256_sqrt_ps(__m256 a) { return {vsqrtq_f32(a.lo), vsqrtq_f32(a.hi)}; }
DENEB_NEON_FN __m256 _mm256_floor_ps(__m256 a) { return {vrndmq_f32(a.lo), vrndmq_f32(a.hi)}; }
DENEB_NEON_FN __m256 _mm256_min_ps(__m256 a, __m256 b) { return {deneb::neon::Min(a.lo, b.lo), deneb::neon::Min(a.hi, b.hi)}; }
DENEB_NEON_FN __m256 _mm256_max_ps(__m256 a, __m256 b) { return {deneb::neon::Max(a.lo, b.lo), deneb::neon::Max(a.hi, b.hi)}; }
#define _mm256_round_ps(a, mode) deneb_round256<(mode)>(a)
template <int Mode>
DENEB_NEON_FN __m256 deneb_round256(__m256 a)
{
    static_assert((Mode & 7) == _MM_FROUND_TO_NEG_INF);
    return _mm256_floor_ps(a);
}
DENEB_NEON_FN __m256 _mm256_and_ps(__m256 a, __m256 b)
{
    return {vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(a.lo), vreinterpretq_u32_f32(b.lo))),
            vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(a.hi), vreinterpretq_u32_f32(b.hi)))};
}
#define _mm256_cmp_ps(a, b, op) deneb_cmp256<(op)>(a, b)
template <int Op>
DENEB_NEON_FN __m256 deneb_cmp256(__m256 a, __m256 b)
{
    return {vreinterpretq_f32_u32(deneb::neon::Compare<Op>(a.lo, b.lo)), vreinterpretq_f32_u32(deneb::neon::Compare<Op>(a.hi, b.hi))};
}
DENEB_NEON_FN __m256 _mm256_blendv_ps(__m256 a, __m256 b, __m256 m)
{
    return {vbslq_f32(vreinterpretq_u32_f32(m.lo), b.lo, a.lo), vbslq_f32(vreinterpretq_u32_f32(m.hi), b.hi, a.hi)};
}
#define _mm256_blend_ps(a, b, imm) deneb_blend256<(imm)>(a, b)
template <int Imm>
DENEB_NEON_FN __m256 deneb_blend256(__m256 a, __m256 b)
{
    return {deneb::neon::Blend<(Imm & 15)>(a.lo, b.lo), deneb::neon::Blend<((Imm >> 4) & 15)>(a.hi, b.hi)};
}
DENEB_NEON_FN int _mm256_testz_ps(__m256 a, __m256 b)
{
    const uint32x4_t lo = vandq_u32(vreinterpretq_u32_f32(a.lo), vreinterpretq_u32_f32(b.lo));
    const uint32x4_t hi = vandq_u32(vreinterpretq_u32_f32(a.hi), vreinterpretq_u32_f32(b.hi));
    return vmaxvq_u32(vorrq_u32(lo, hi)) < 0x80000000u;  // no sign bit set in any lane
}
DENEB_NEON_FN __m256 _mm256_unpacklo_ps(__m256 a, __m256 b) { return {vzip1q_f32(a.lo, b.lo), vzip1q_f32(a.hi, b.hi)}; }
DENEB_NEON_FN __m256 _mm256_unpackhi_ps(__m256 a, __m256 b) { return {vzip2q_f32(a.lo, b.lo), vzip2q_f32(a.hi, b.hi)}; }
#define _mm256_shuffle_ps(a, b, imm) deneb_shuffle256ps<(imm)>(a, b)
template <int Imm>
DENEB_NEON_FN __m256 deneb_shuffle256ps(__m256 a, __m256 b)
{
    return {deneb::neon::ShufflePs<Imm>(a.lo, b.lo), deneb::neon::ShufflePs<Imm>(a.hi, b.hi)};
}
#define _mm256_permute2f128_ps(a, b, imm) deneb::neon::Permute2x128<(imm)>(a, b)
#define _mm256_i32gather_ps(p, i, scale) deneb_gather256ps<(scale)>(p, i)
template <int Scale>
DENEB_NEON_FN __m256 deneb_gather256ps(const float* p, __m256i i) { return _mm256_castsi256_ps(deneb::neon::Gather8<Scale>(p, i)); }

// ---- conversions
DENEB_NEON_FN __m256 _mm256_cvtepi32_ps(__m256i a) { return {vcvtq_f32_s32(vreinterpretq_s32_u32(a.lo)), vcvtq_f32_s32(vreinterpretq_s32_u32(a.hi))}; }
DENEB_NEON_FN __m256i _mm256_cvttps_epi32(__m256 a) { return {deneb::neon::Truncate(a.lo), deneb::neon::Truncate(a.hi)}; }
DENEB_NEON_FN __m256i _mm256_cvtps_epi32(__m256 a) { return {deneb::neon::Round(a.lo), deneb::neon::Round(a.hi)}; }  // (to the nearest, a tie to even)
DENEB_NEON_FN __m256i _mm256_cvtepu8_epi32(__m128i a)
{
    const uint16x8_t w = vmovl_u8(vget_low_u8(a.v));
    return {vmovl_u16(vget_low_u16(w)), vmovl_u16(vget_high_u16(w))};
}
DENEB_NEON_FN __m256i _mm256_cvtepu16_epi32(__m128i a)
{
    const uint16x8_t w = vreinterpretq_u16_u8(a.v);
    return {vmovl_u16(vget_low_u16(w)), vmovl_u16(vget_high_u16(w))};
}
DENEB_NEON_FN __m256i _mm256_cvtepu8_epi16(__m128i a)
{
    return {vreinterpretq_u32_u16(vmovl_u8(vget_low_u8(a.v))), vreinterpretq_u32_u16(vmovl_u8(vget_high_u8(a.v)))};
}
DENEB_NEON_FN __m128i _mm_cvtepu8_epi16(__m128i a) { return {vreinterpretq_u8_u16(vmovl_u8(vget_low_u8(a.v)))}; }
DENEB_NEON_FN __m256 _mm256_cvtph_ps(__m128i a)
{
    const float16x8_t h = vreinterpretq_f16_u8(a.v);
    return {vcvt_f32_f16(vget_low_f16(h)), vcvt_f32_f16(vget_high_f16(h))};
}
DENEB_NEON_FN __m128 _mm_cvtph_ps(__m128i a) { return {vcvt_f32_f16(vget_low_f16(vreinterpretq_f16_u8(a.v)))}; }
// (to halves: to the nearest, a tie to even, the one way the kernels ask for and the one the processor is set to)
#define _mm256_cvtps_ph(a, mode) deneb_cvtps_ph256<(mode)>(a)
template <int Mode>
DENEB_NEON_FN __m128i deneb_cvtps_ph256(__m256 a)
{
    static_assert(Mode == _MM_FROUND_TO_NEAREST_INT);
    return {vreinterpretq_u8_f16(vcombine_f16(vcvt_f16_f32(a.lo), vcvt_f16_f32(a.hi)))};
}
#define _mm_cvtps_ph(a, mode) deneb_cvtps_ph128<(mode)>(a)
template <int Mode>
DENEB_NEON_FN __m128i deneb_cvtps_ph128(__m128 a)
{
    static_assert(Mode == _MM_FROUND_TO_NEAREST_INT);
    return {vcombine_u8(vreinterpret_u8_f16(vcvt_f16_f32(a.v)), vdup_n_u8(0))};
}
DENEB_NEON_FN __m256i _mm256_cvtepi8_epi32(__m128i a)
{
    const int16x8_t w = vmovl_s8(vget_low_s8(vreinterpretq_s8_u8(a.v)));
    return {vreinterpretq_u32_s32(vmovl_s16(vget_low_s16(w))), vreinterpretq_u32_s32(vmovl_s16(vget_high_s16(w)))};
}
DENEB_NEON_FN __m128i _mm_cvtepi8_epi32(__m128i a)
{
    return {vreinterpretq_u8_s32(vmovl_s16(vget_low_s16(vmovl_s8(vget_low_s8(vreinterpretq_s8_u8(a.v))))))};
}
DENEB_NEON_FN __m128 _mm_cvtepi32_ps(__m128i a) { return {vcvtq_f32_s32(vreinterpretq_s32_u8(a.v))}; }

// ---- floats, four lanes
DENEB_NEON_FN __m128 _mm_loadu_ps(const float* p) { return {vld1q_f32(p)}; }
DENEB_NEON_FN void _mm_storeu_ps(float* p, __m128 a) { vst1q_f32(p, a.v); }
DENEB_NEON_FN __m128 _mm_mul_ps(__m128 a, __m128 b) { return {vmulq_f32(a.v, b.v)}; }
DENEB_NEON_FN __m256 _mm256_set_m128(__m128 hi, __m128 lo) { return {lo.v, hi.v}; }

// ---- integers, eight lanes
DENEB_NEON_FN __m256i _mm256_and_si256(__m256i a, __m256i b) { return {vandq_u32(a.lo, b.lo), vandq_u32(a.hi, b.hi)}; }
DENEB_NEON_FN __m256i _mm256_or_si256(__m256i a, __m256i b) { return {vorrq_u32(a.lo, b.lo), vorrq_u32(a.hi, b.hi)}; }
DENEB_NEON_FN int _mm256_testz_si256(__m256i a, __m256i b)
{
    return vmaxvq_u32(vorrq_u32(vandq_u32(a.lo, b.lo), vandq_u32(a.hi, b.hi))) == 0;
}
DENEB_NEON_FN __m256i _mm256_add_epi32(__m256i a, __m256i b) { return {vaddq_u32(a.lo, b.lo), vaddq_u32(a.hi, b.hi)}; }
DENEB_NEON_FN __m256i _mm256_mullo_epi32(__m256i a, __m256i b) { return {vmulq_u32(a.lo, b.lo), vmulq_u32(a.hi, b.hi)}; }
DENEB_NEON_FN __m256i _mm256_min_epu32(__m256i a, __m256i b) { return {vminq_u32(a.lo, b.lo), vminq_u32(a.hi, b.hi)}; }
DENEB_NEON_FN __m256i _mm256_min_epi32(__m256i a, __m256i b)
{
    return {vreinterpretq_u32_s32(vminq_s32(vreinterpretq_s32_u32(a.lo), vreinterpretq_s32_u32(b.lo))),
            vreinterpretq_u32_s32(vminq_s32(vreinterpretq_s32_u32(a.hi), vreinterpretq_s32_u32(b.hi)))};
}
DENEB_NEON_FN __m256i _mm256_max_epi32(__m256i a, __m256i b)
{
    return {vreinterpretq_u32_s32(vmaxq_s32(vreinterpretq_s32_u32(a.lo), vreinterpretq_s32_u32(b.lo))),
            vreinterpretq_u32_s32(vmaxq_s32(vreinterpretq_s32_u32(a.hi), vreinterpretq_s32_u32(b.hi)))};
}
DENEB_NEON_FN __m256i _mm256_cmpgt_epi32(__m256i a, __m256i b)
{
    return {vcgtq_s32(vreinterpretq_s32_u32(a.lo), vreinterpretq_s32_u32(b.lo)), vcgtq_s32(vreinterpretq_s32_u32(a.hi), vreinterpretq_s32_u32(b.hi))};
}
DENEB_NEON_FN __m256i _mm256_blendv_epi8(__m256i a, __m256i b, __m256i m) { return {vbslq_u32(m.lo, b.lo, a.lo), vbslq_u32(m.hi, b.hi, a.hi)}; }
#define _mm256_srli_epi32(a, n) deneb_srli256<(n)>(a)
template <int N>
DENEB_NEON_FN __m256i deneb_srli256(__m256i a) { return {deneb::neon::ShiftRight<N>(a.lo), deneb::neon::ShiftRight<N>(a.hi)}; }
#define _mm256_srai_epi32(a, n) deneb_srai256<(n)>(a)
template <int N>
DENEB_NEON_FN __m256i deneb_srai256(__m256i a) { return {deneb::neon::ShiftRightSigned<N>(a.lo), deneb::neon::ShiftRightSigned<N>(a.hi)}; }
#define _mm256_slli_epi32(a, n) deneb_slli256<(n)>(a)
template <int N>
DENEB_NEON_FN __m256i deneb_slli256(__m256i a) { return {deneb::neon::ShiftLeft<N>(a.lo), deneb::neon::ShiftLeft<N>(a.hi)}; }
DENEB_NEON_FN __m256i _mm256_srlv_epi32(__m256i a, __m256i n)
{
    return {vshlq_u32(a.lo, vnegq_s32(vreinterpretq_s32_u32(n.lo))), vshlq_u32(a.hi, vnegq_s32(vreinterpretq_s32_u32(n.hi)))};
}
#define _mm256_shuffle_epi32(a, imm) deneb_shuffle256epi32<(imm)>(a)
template <int Imm>
DENEB_NEON_FN __m256i deneb_shuffle256epi32(__m256i a) { return {deneb::neon::ShuffleEpi32<Imm>(a.lo), deneb::neon::ShuffleEpi32<Imm>(a.hi)}; }
#define _mm256_permute4x64_epi64(a, imm) deneb::neon::Permute4x64<(imm)>(a)
#define _mm256_permute2x128_si256(a, b, imm) deneb::neon::Permute2x128<(imm)>(a, b)
DENEB_NEON_FN __m256i _mm256_unpacklo_epi32(__m256i a, __m256i b) { return {vzip1q_u32(a.lo, b.lo), vzip1q_u32(a.hi, b.hi)}; }
DENEB_NEON_FN __m256i _mm256_unpackhi_epi32(__m256i a, __m256i b) { return {vzip2q_u32(a.lo, b.lo), vzip2q_u32(a.hi, b.hi)}; }
#define _mm256_i32gather_epi32(p, i, scale) deneb::neon::Gather8<(scale)>(p, i)

// ---- integers, sixteen lanes (packs and unpacks: within each half, as on x86)
DENEB_NEON_FN __m256i _mm256_add_epi16(__m256i a, __m256i b)
{
    return {vreinterpretq_u32_u16(vaddq_u16(vreinterpretq_u16_u32(a.lo), vreinterpretq_u16_u32(b.lo))),
            vreinterpretq_u32_u16(vaddq_u16(vreinterpretq_u16_u32(a.hi), vreinterpretq_u16_u32(b.hi)))};
}
namespace deneb {
namespace neon {
DENEB_NEON_FN uint32x4_t Madd(uint32x4_t a, uint32x4_t b)
{
    const int16x8_t x = vreinterpretq_s16_u32(a), y = vreinterpretq_s16_u32(b);
    return vreinterpretq_u32_s32(vpaddq_s32(vmull_s16(vget_low_s16(x), vget_low_s16(y)), vmull_high_s16(x, y)));
}
DENEB_NEON_FN uint32x4_t PackS32(uint32x4_t a, uint32x4_t b)
{
    return vreinterpretq_u32_s16(vcombine_s16(vqmovn_s32(vreinterpretq_s32_u32(a)), vqmovn_s32(vreinterpretq_s32_u32(b))));
}
DENEB_NEON_FN uint32x4_t PackU32(uint32x4_t a, uint32x4_t b)
{
    return vreinterpretq_u32_u16(vcombine_u16(vqmovun_s32(vreinterpretq_s32_u32(a)), vqmovun_s32(vreinterpretq_s32_u32(b))));
}
DENEB_NEON_FN uint32x4_t PackU16(uint32x4_t a, uint32x4_t b)
{
    return vreinterpretq_u32_u8(vcombine_u8(vqmovun_s16(vreinterpretq_s16_u32(a)), vqmovun_s16(vreinterpretq_s16_u32(b))));
}
}  // namespace neon
}  // namespace deneb
DENEB_NEON_FN __m256i _mm256_madd_epi16(__m256i a, __m256i b) { return {deneb::neon::Madd(a.lo, b.lo), deneb::neon::Madd(a.hi, b.hi)}; }
DENEB_NEON_FN __m256i _mm256_packs_epi32(__m256i a, __m256i b) { return {deneb::neon::PackS32(a.lo, b.lo), deneb::neon::PackS32(a.hi, b.hi)}; }
DENEB_NEON_FN __m256i _mm256_packus_epi32(__m256i a, __m256i b) { return {deneb::neon::PackU32(a.lo, b.lo), deneb::neon::PackU32(a.hi, b.hi)}; }
DENEB_NEON_FN __m256i _mm256_packus_epi16(__m256i a, __m256i b) { return {deneb::neon::PackU16(a.lo, b.lo), deneb::neon::PackU16(a.hi, b.hi)}; }
DENEB_NEON_FN __m256i _mm256_unpacklo_epi16(__m256i a, __m256i b)
{
    return {vreinterpretq_u32_u16(vzip1q_u16(vreinterpretq_u16_u32(a.lo), vreinterpretq_u16_u32(b.lo))),
            vreinterpretq_u32_u16(vzip1q_u16(vreinterpretq_u16_u32(a.hi), vreinterpretq_u16_u32(b.hi)))};
}
DENEB_NEON_FN __m256i _mm256_unpackhi_epi16(__m256i a, __m256i b)
{
    return {vreinterpretq_u32_u16(vzip2q_u16(vreinterpretq_u16_u32(a.lo), vreinterpretq_u16_u32(b.lo))),
            vreinterpretq_u32_u16(vzip2q_u16(vreinterpretq_u16_u32(a.hi), vreinterpretq_u16_u32(b.hi)))};
}

// ---- 128 bits
DENEB_NEON_FN __m128i _mm_and_si128(__m128i a, __m128i b) { return {vandq_u8(a.v, b.v)}; }
DENEB_NEON_FN __m128i _mm_or_si128(__m128i a, __m128i b) { return {vorrq_u8(a.v, b.v)}; }
DENEB_NEON_FN __m128i _mm_shuffle_epi8(__m128i a, __m128i i) { return {vqtbl1q_u8(a.v, i.v)}; }
DENEB_NEON_FN __m128i _mm_blendv_epi8(__m128i a, __m128i b, __m128i m) { return {vbslq_u8(m.v, b.v, a.v)}; }
#define _mm_alignr_epi8(a, b, n) deneb_alignr<(n)>(a, b)
template <int N>
DENEB_NEON_FN __m128i deneb_alignr(__m128i a, __m128i b)
{
    static_assert(N >= 0 && N < 16);
    return {vextq_u8(b.v, a.v, N)};
}
#define _mm_srli_si128(a, n) deneb_srli128<(n)>(a)
template <int N>
DENEB_NEON_FN __m128i deneb_srli128(__m128i a)
{
    static_assert(N >= 0 && N < 16);
    return {vextq_u8(a.v, vdupq_n_u8(0), N)};
}
#define _mm_slli_si128(a, n) deneb_slli128<(n)>(a)
template <int N>
DENEB_NEON_FN __m128i deneb_slli128(__m128i a)
{
    static_assert(N > 0 && N < 16);
    return {vextq_u8(vdupq_n_u8(0), a.v, 16 - N)};
}
DENEB_NEON_FN __m128i _mm_add_epi16(__m128i a, __m128i b) { return {vreinterpretq_u8_u16(vaddq_u16(vreinterpretq_u16_u8(a.v), vreinterpretq_u16_u8(b.v)))}; }
DENEB_NEON_FN __m128i _mm_sub_epi16(__m128i a, __m128i b) { return {vreinterpretq_u8_u16(vsubq_u16(vreinterpretq_u16_u8(a.v), vreinterpretq_u16_u8(b.v)))}; }
DENEB_NEON_FN __m128i _mm_add_epi32(__m128i a, __m128i b) { return {vreinterpretq_u8_u32(vaddq_u32(vreinterpretq_u32_u8(a.v), vreinterpretq_u32_u8(b.v)))}; }
DENEB_NEON_FN __m128i _mm_cvtepu8_epi32(__m128i a) { return {vreinterpretq_u8_u32(vmovl_u16(vget_low_u16(vmovl_u8(vget_low_u8(a.v)))))}; }
DENEB_NEON_FN __m128i _mm_cvtepu16_epi32(__m128i a) { return {vreinterpretq_u8_u32(vmovl_u16(vget_low_u16(vreinterpretq_u16_u8(a.v))))}; }
DENEB_NEON_FN __m128i _mm_min_epu8(__m128i a, __m128i b) { return {vminq_u8(a.v, b.v)}; }
DENEB_NEON_FN __m128i _mm_max_epu8(__m128i a, __m128i b) { return {vmaxq_u8(a.v, b.v)}; }
DENEB_NEON_FN __m128i _mm_min_epu16(__m128i a, __m128i b) { return {vreinterpretq_u8_u16(vminq_u16(vreinterpretq_u16_u8(a.v), vreinterpretq_u16_u8(b.v)))}; }
DENEB_NEON_FN __m128i _mm_max_epu16(__m128i a, __m128i b) { return {vreinterpretq_u8_u16(vmaxq_u16(vreinterpretq_u16_u8(a.v), vreinterpretq_u16_u8(b.v)))}; }
DENEB_NEON_FN void _mm_store_si128(__m128i* p, __m128i a) { vst1q_u8(reinterpret_cast<uint8_t*>(p), a.v); }
DENEB_NEON_FN __m128i _mm_abs_epi16(__m128i a) { return {vreinterpretq_u8_s16(vabsq_s16(vreinterpretq_s16_u8(a.v)))}; }
DENEB_NEON_FN __m128i _mm_min_epi16(__m128i a, __m128i b) { return {vreinterpretq_u8_s16(vminq_s16(vreinterpretq_s16_u8(a.v), vreinterpretq_s16_u8(b.v)))}; }
DENEB_NEON_FN __m128i _mm_cmpeq_epi16(__m128i a, __m128i b) { return {vreinterpretq_u8_u16(vceqq_u16(vreinterpretq_u16_u8(a.v), vreinterpretq_u16_u8(b.v)))}; }
#define _mm_srli_epi16(a, n) deneb_srli128epi16<(n)>(a)
template <int N>
DENEB_NEON_FN __m128i deneb_srli128epi16(__m128i a)
{
    static_assert(N > 0 && N < 16);
    return {vreinterpretq_u8_u16(vshrq_n_u16(vreinterpretq_u16_u8(a.v), N))};
}
DENEB_NEON_FN __m128i _mm_packus_epi16(__m128i a, __m128i b)
{
    return {vcombine_u8(vqmovun_s16(vreinterpretq_s16_u8(a.v)), vqmovun_s16(vreinterpretq_s16_u8(b.v)))};
}
DENEB_NEON_FN __m128i _mm_packus_epi32(__m128i a, __m128i b)
{
    return {vreinterpretq_u8_u16(vcombine_u16(vqmovun_s32(vreinterpretq_s32_u8(a.v)), vqmovun_s32(vreinterpretq_s32_u8(b.v))))};
}
DENEB_NEON_FN __m128i _mm_unpacklo_epi32(__m128i a, __m128i b) { return {vreinterpretq_u8_u32(vzip1q_u32(vreinterpretq_u32_u8(a.v), vreinterpretq_u32_u8(b.v)))}; }
DENEB_NEON_FN __m128i _mm_unpacklo_epi64(__m128i a, __m128i b) { return {vcombine_u8(vget_low_u8(a.v), vget_low_u8(b.v))}; }

#undef DENEB_NEON_FN
