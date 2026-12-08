#pragma once
// AVX2 building blocks shared by the CPU paths (adjust.cpp, gdiview.cpp, clipboard.cpp, color.cpp). The project is
// compiled with /arch:AVX2, so nothing here is chosen at run time.
// Floats are handled the way the scalar code handles them, so that eight lanes and a loop give the same bits:
// every step rounded to single precision, no fused multiply-add, and comparisons that let NaN through.
#include <immintrin.h>

#include <cstdint>
#include <type_traits>

namespace deneb {
namespace simd {

inline const __m256i kRamp = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);  // pixel 0 .. 7 of a group

// Integer sample codes of eight pixels (px: a 32-bit pixel index each), channel by channel; a channel the pixel
// does not have reads 0. Nothing is read outside the row: 8- and 16-bit samples are taken from the 32-bit word
// that holds them and picked out afterwards.
template <typename T, uint32_t Ch>
struct Codes8 {
    __m256i c[4];
};

template <typename T, uint32_t Ch>
inline Codes8<T, Ch> GatherCodes(const uint8_t* row, __m256i px);

template <>
inline Codes8<uint8_t, 1> GatherCodes<uint8_t, 1>(const uint8_t* row, __m256i px)
{
    const __m256i word = _mm256_i32gather_epi32((const int*)row, _mm256_srli_epi32(px, 2), 4);  // four samples per word
    const __m256i pick = _mm256_slli_epi32(_mm256_and_si256(px, _mm256_set1_epi32(3)), 3);
    Codes8<uint8_t, 1> r;
    r.c[0] = _mm256_and_si256(_mm256_srlv_epi32(word, pick), _mm256_set1_epi32(0xFF));
    r.c[1] = r.c[2] = r.c[3] = _mm256_setzero_si256();
    return r;
}

template <>
inline Codes8<uint8_t, 2> GatherCodes<uint8_t, 2>(const uint8_t* row, __m256i px)
{
    const __m256i word = _mm256_i32gather_epi32((const int*)row, _mm256_srli_epi32(px, 1), 4);  // two pixels per word
    const __m256i pick = _mm256_slli_epi32(_mm256_and_si256(px, _mm256_set1_epi32(1)), 4);
    const __m256i w = _mm256_srlv_epi32(word, pick);
    Codes8<uint8_t, 2> r;
    r.c[0] = _mm256_and_si256(w, _mm256_set1_epi32(0xFF));
    r.c[1] = _mm256_and_si256(_mm256_srli_epi32(w, 8), _mm256_set1_epi32(0xFF));
    r.c[2] = r.c[3] = _mm256_setzero_si256();
    return r;
}

template <>
inline Codes8<uint8_t, 4> GatherCodes<uint8_t, 4>(const uint8_t* row, __m256i px)
{
    const __m256i v = _mm256_i32gather_epi32((const int*)row, px, 4);  // one pixel per word
    const __m256i kFF = _mm256_set1_epi32(0xFF);
    Codes8<uint8_t, 4> r;
    r.c[0] = _mm256_and_si256(v, kFF);
    r.c[1] = _mm256_and_si256(_mm256_srli_epi32(v, 8), kFF);
    r.c[2] = _mm256_and_si256(_mm256_srli_epi32(v, 16), kFF);
    r.c[3] = _mm256_srli_epi32(v, 24);
    return r;
}

template <>
inline Codes8<uint16_t, 1> GatherCodes<uint16_t, 1>(const uint8_t* row, __m256i px)
{
    const __m256i word = _mm256_i32gather_epi32((const int*)row, _mm256_srli_epi32(px, 1), 4);  // two samples per word
    const __m256i pick = _mm256_slli_epi32(_mm256_and_si256(px, _mm256_set1_epi32(1)), 4);
    Codes8<uint16_t, 1> r;
    r.c[0] = _mm256_and_si256(_mm256_srlv_epi32(word, pick), _mm256_set1_epi32(0xFFFF));
    r.c[1] = r.c[2] = r.c[3] = _mm256_setzero_si256();
    return r;
}

template <>
inline Codes8<uint16_t, 2> GatherCodes<uint16_t, 2>(const uint8_t* row, __m256i px)
{
    const __m256i v = _mm256_i32gather_epi32((const int*)row, px, 4);  // one pixel per word
    Codes8<uint16_t, 2> r;
    r.c[0] = _mm256_and_si256(v, _mm256_set1_epi32(0xFFFF));
    r.c[1] = _mm256_srli_epi32(v, 16);
    r.c[2] = r.c[3] = _mm256_setzero_si256();
    return r;
}

template <>
inline Codes8<uint16_t, 4> GatherCodes<uint16_t, 4>(const uint8_t* row, __m256i px)
{
    const __m256i i = _mm256_slli_epi32(px, 1);  // 8 bytes per pixel = two 32-bit words
    const __m256i rg = _mm256_i32gather_epi32((const int*)row, i, 4);
    const __m256i ba = _mm256_i32gather_epi32((const int*)(row + 4), i, 4);
    Codes8<uint16_t, 4> r;
    r.c[0] = _mm256_and_si256(rg, _mm256_set1_epi32(0xFFFF));
    r.c[1] = _mm256_srli_epi32(rg, 16);
    r.c[2] = _mm256_and_si256(ba, _mm256_set1_epi32(0xFFFF));
    r.c[3] = _mm256_srli_epi32(ba, 16);
    return r;
}

// The same eight pixels as floats in native units: the codes of an integer image converted, a float image read.
template <typename T, uint32_t Ch>
inline void GatherFloats(const uint8_t* row, __m256i px, __m256 (&f)[4])
{
    if constexpr (std::is_same_v<T, float>) {
        const float* p = (const float*)row;
        if constexpr (Ch == 1) {
            f[0] = _mm256_i32gather_ps(p, px, 4);
        } else {
            const __m256i i = _mm256_slli_epi32(px, Ch == 2 ? 1 : 2);
            f[0] = _mm256_i32gather_ps(p, i, 4);
            f[1] = _mm256_i32gather_ps(p + 1, i, 4);
            if constexpr (Ch == 4) {
                f[2] = _mm256_i32gather_ps(p + 2, i, 4);
                f[3] = _mm256_i32gather_ps(p + 3, i, 4);
            }
        }
    } else {
        const Codes8<T, Ch> codes = GatherCodes<T, Ch>(row, px);
        for (int c = 0; c < 4; ++c) f[c] = _mm256_cvtepi32_ps(codes.c[c]);
    }
    for (uint32_t c = Ch; c < 4; ++c) f[c] = _mm256_setzero_ps();
}

// One channel of eight pixels as floats, avoiding gathers for the unused channels (grayscale / single-channel view).
template <typename T, uint32_t Ch>
inline __m256 GatherChannel(const uint8_t* row, __m256i px, uint32_t c)
{
    if constexpr (std::is_same_v<T, float>) {
        const float* p = (const float*)row;
        if constexpr (Ch == 1) return _mm256_i32gather_ps(p, px, 4);
        const __m256i i = _mm256_slli_epi32(px, Ch == 2 ? 1 : 2);
        return _mm256_i32gather_ps(p + c, i, 4);
    } else if constexpr (std::is_same_v<T, uint8_t> && Ch == 4) {
        const __m256i v = _mm256_i32gather_epi32((const int*)row, px, 4);
        const __m256i shifted = c == 0 ? v : _mm256_srli_epi32(v, int(c * 8));
        return _mm256_cvtepi32_ps(c == 3 ? shifted : _mm256_and_si256(shifted, _mm256_set1_epi32(0xFF)));
    } else if constexpr (std::is_same_v<T, uint16_t> && Ch == 4) {
        const __m256i i = _mm256_slli_epi32(px, 1);
        const __m256i w = _mm256_i32gather_epi32((const int*)(row + (c >= 2 ? 4 : 0)), i, 4);
        const __m256i lane = (c & 1) ? _mm256_srli_epi32(w, 16) : _mm256_and_si256(w, _mm256_set1_epi32(0xFFFF));
        return _mm256_cvtepi32_ps(lane);
    } else {
        const Codes8<T, Ch> codes = GatherCodes<T, Ch>(row, px);
        return _mm256_cvtepi32_ps(codes.c[c]);
    }
}

// std::clamp(x, lo, hi) for eight lanes, with its comparisons: a NaN passes through unchanged.
inline __m256 Clamp(__m256 x, __m256 lo, __m256 hi)
{
    x = _mm256_blendv_ps(x, lo, _mm256_cmp_ps(x, lo, _CMP_LT_OQ));
    return _mm256_blendv_ps(x, hi, _mm256_cmp_ps(hi, x, _CMP_LT_OQ));
}

// 0xFFBBGGRR out of three 0..255 results in the low 32-bit lanes (a NaN sample has become 0x80000000 here, which
// shifts and ORs into nothing but the alpha byte, as in the scalar code).
inline __m256i Bgra(__m256i r, __m256i g, __m256i b)
{
    return _mm256_or_si256(_mm256_or_si256(_mm256_slli_epi32(r, 16), _mm256_slli_epi32(g, 8)),
                           _mm256_or_si256(b, _mm256_set1_epi32(int(0xFF000000u))));
}

}  // namespace simd
}  // namespace deneb
