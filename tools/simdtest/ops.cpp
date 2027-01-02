// Every intrinsic src/avx2neon.h stands in for, over random and awkward values: one line per intrinsic with a hash of
// its results. Built and run once for x64 (the real AVX2) and once for ARM64 (the NEON), the two outputs must be
// the same (README.md). NaNs are hashed as one value: their payload and sign are not kept (see avx2neon.h).
#include "../../src/arch.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

constexpr int kRounds = 100000;

uint64_t g_state = 0x9E3779B97F4A7C15ull;
uint64_t Next()
{
    uint64_t z = (g_state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

uint32_t Bits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
float Float(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }

float RandomFloat()
{
    static const float awkward[] = {0.0f, -0.0f, 1.0f, -1.0f, 0.5f, -0.5f, 1.5f, 2.5f, -2.5f, 255.0f, 65535.0f, 2147483648.0f, 2147483520.0f,
                                    -2147483648.0f, -2147483904.0f, 4294967296.0f, 1e30f, -1e30f, Float(0x7F800000u), Float(0xFF800000u),
                                    Float(0x7FC00000u), Float(0xFFC00001u), Float(1u), Float(0x80000001u), Float(0x007FFFFFu), 3.4028235e38f, 0.49999997f, 8388609.0f};
    const uint64_t r = Next();
    switch (r & 7) {
    case 0: return awkward[(r >> 8) % (sizeof(awkward) / 4)];
    case 1: return Float(uint32_t(r >> 32));                                // any bits at all
    case 2: return float(int32_t(r >> 32)) * (1.0f / 65536.0f);             // -32768 .. 32768
    case 3: return float((r >> 32) & 0xFFFF) * 0.5f;                        // ties
    default: return float(uint32_t(r >> 40)) * (1.0f / 16777216.0f) * 1.25f - 0.125f;  // around 0 .. 1
    }
}

uint32_t RandomInt()
{
    const uint64_t r = Next();
    switch (r & 7) {
    case 0: return uint32_t(r >> 32) & 0xFF;
    case 1: return uint32_t(r >> 32) & 0xFFFF;
    case 2: return uint32_t(int32_t(int16_t(r >> 32)));
    case 3: { static const uint32_t a[] = {0, 1, 0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 0x80008000u, 0x7FFF7FFFu, 0xFFFF0000u}; return a[(r >> 32) & 7]; }
    default: return uint32_t(r >> 32);
    }
}

__m256 F() { float v[8]; for (float& x : v) x = RandomFloat(); return _mm256_loadu_ps(v); }
__m256i I() { uint32_t v[8]; for (uint32_t& x : v) x = RandomInt(); return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v)); }
__m128i H() { uint32_t v[4]; for (uint32_t& x : v) x = RandomInt(); return _mm_loadu_si128(reinterpret_cast<const __m128i*>(v)); }
// No NaN (what one becomes as a half is not kept): for what is made halves. Half of them about a half's own range and its ends.
__m256 Ordered()
{
    float v[8];
    for (float& x : v) {
        do x = RandomFloat(); while (x != x);
        const uint64_t r = Next();
        if (r & 1) x = Float((uint32_t(r >> 32) & 0x807FFFFFu) | uint32_t(100 + (r >> 8) % 46) << 23);
    }
    return _mm256_loadu_ps(v);
}
__m128 Four() { float v[8]; _mm256_storeu_ps(v, Ordered()); return _mm_loadu_ps(v); }
__m256 Wide(__m128 a) { return _mm256_set_m128(a, a); }
__m256i Mask() { uint32_t v[8]; const uint64_t r = Next(); for (int i = 0; i < 8; ++i) v[i] = (r >> i) & 1 ? 0xFFFFFFFFu : 0; return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v)); }
__m256i Index(uint32_t n) { uint32_t v[8]; for (uint32_t& x : v) x = uint32_t(Next() % n); return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v)); }
__m128i Pick() { uint8_t v[16]; for (uint8_t& x : v) { const uint64_t r = Next(); x = r & 0x100 ? uint8_t(r | 0x80) : uint8_t(r & 15); } return _mm_loadu_si128(reinterpret_cast<const __m128i*>(v)); }

struct Hash {
    uint64_t h = 1469598103934665603ull;
    void Word(uint32_t w) { h = (h ^ w) * 1099511628211ull; h ^= h >> 29; }
    void operator()(__m256i a) { uint32_t v[8]; _mm256_storeu_si256(reinterpret_cast<__m256i*>(v), a); for (uint32_t w : v) Word(w); }
    void operator()(__m128i a) { uint32_t v[4]; _mm_storeu_si128(reinterpret_cast<__m128i*>(v), a); for (uint32_t w : v) Word(w); }
    void operator()(__m256 a) { float v[8]; _mm256_storeu_ps(v, a); for (float f : v) (*this)(f); }
    void operator()(float f) { Word(f == f ? Bits(f) : 0x7FC00000u); }
    void operator()(int i) { Word(uint32_t(i)); }
};

template <class Fn>
void Run(const char* name, Fn fn)
{
    uint64_t seed = 5381;
    for (const char* p = name; *p; ++p) seed = seed * 33 + uint8_t(*p);
    g_state = seed;
    Hash h;
    for (int i = 0; i < kRounds; ++i) h(fn());
    std::printf("%-28s %016llx\n", name, static_cast<unsigned long long>(h.h));
}

int Any(int r) { return r != 0; }

}  // namespace

#define OP(name, ...) Run(name, [&] { __VA_ARGS__; })

int main()
{
    static float table[4096];
    static uint32_t words[4096];
    g_state = 1;
    for (float& f : table) f = RandomFloat();
    for (uint32_t& w : words) w = RandomInt();
    const __m256 zero = _mm256_setzero_ps();

    // floats
    OP("add_ps", const __m256 a = F(), b = F(); return _mm256_add_ps(a, b));
    OP("sub_ps", const __m256 a = F(), b = F(); return _mm256_sub_ps(a, b));
    OP("mul_ps", const __m256 a = F(), b = F(); return _mm256_mul_ps(a, b));
    OP("div_ps", const __m256 a = F(), b = F(); return _mm256_div_ps(a, b));
    OP("mul_add_unfused", const __m256 a = F(), b = F(), c = F(); return _mm256_add_ps(_mm256_mul_ps(a, b), c));
    OP("sqrt_ps", return _mm256_sqrt_ps(F()));
    OP("floor_ps", return _mm256_floor_ps(F()));
    OP("round_down_ps", return _mm256_round_ps(F(), _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC));
    OP("min_ps", const __m256 a = F(), b = F(); return _mm256_min_ps(a, b));
    OP("max_ps", const __m256 a = F(), b = F(); return _mm256_max_ps(a, b));
    OP("max_ps_zero_first", return _mm256_max_ps(zero, F()));
    OP("max_ps_zero_last", return _mm256_max_ps(F(), zero));
    OP("and_ps", const __m256 a = F(); return _mm256_and_ps(a, _mm256_castsi256_ps(Mask())));
    OP("cmp_lt", const __m256 a = F(), b = F(); return _mm256_castps_si256(_mm256_cmp_ps(a, b, _CMP_LT_OQ)));
    OP("cmp_gt", const __m256 a = F(), b = F(); return _mm256_castps_si256(_mm256_cmp_ps(a, b, _CMP_GT_OQ)));
    OP("cmp_ord", const __m256 a = F(), b = F(); return _mm256_castps_si256(_mm256_cmp_ps(a, b, _CMP_ORD_Q)));
    OP("blendv_ps", const __m256 a = F(), b = F(); return _mm256_blendv_ps(a, b, _mm256_castsi256_ps(Mask())));
    OP("blend_ps_aa", const __m256 a = F(), b = F(); return _mm256_blend_ps(a, b, 0b10101010));
    OP("blend_ps_88", const __m256 a = F(), b = F(); return _mm256_blend_ps(a, b, 0b10001000));
    OP("blend_ps_35", const __m256 a = F(), b = F(); return _mm256_blend_ps(a, b, 0x35));
    OP("testz_ps", const __m256i m = _mm256_and_si256(_mm256_and_si256(Mask(), Mask()), _mm256_and_si256(Mask(), Mask())); const __m256 f = _mm256_castsi256_ps(m); return Any(_mm256_testz_ps(f, f)));
    OP("testz_ps_signs", const __m256 a = _mm256_castsi256_ps(_mm256_and_si256(I(), I())), b = _mm256_castsi256_ps(_mm256_and_si256(I(), I())); return Any(_mm256_testz_ps(a, b)));
    OP("unpacklo_ps", const __m256 a = F(), b = F(); return _mm256_unpacklo_ps(a, b));
    OP("unpackhi_ps", const __m256 a = F(), b = F(); return _mm256_unpackhi_ps(a, b));
    OP("shuffle_ps_44", const __m256 a = F(), b = F(); return _mm256_shuffle_ps(a, b, 0x44));
    OP("shuffle_ps_ee", const __m256 a = F(), b = F(); return _mm256_shuffle_ps(a, b, 0xEE));
    OP("shuffle_ps_88", const __m256 a = F(), b = F(); return _mm256_shuffle_ps(a, b, 0x88));
    OP("shuffle_ps_dd", const __m256 a = F(), b = F(); return _mm256_shuffle_ps(a, b, 0xDD));
    OP("permute2f128_20", const __m256 a = F(), b = F(); return _mm256_permute2f128_ps(a, b, 0x20));
    OP("permute2f128_31", const __m256 a = F(), b = F(); return _mm256_permute2f128_ps(a, b, 0x31));
    OP("gather_ps", return _mm256_i32gather_ps(table, Index(4096), 4));
    OP("gather_ps_negative", return _mm256_i32gather_ps(table + 2048, _mm256_add_epi32(Index(4096), _mm256_set1_epi32(-2048)), 4));

    // conversions
    OP("cvtepi32_ps", return _mm256_cvtepi32_ps(I()));
    OP("cvttps_epi32", return _mm256_cvttps_epi32(F()));
    OP("cvtps_epi32", return _mm256_cvtps_epi32(F()));
    OP("cvtepu8_epi32", return _mm256_cvtepu8_epi32(H()));
    OP("cvtepu16_epi32", return _mm256_cvtepu16_epi32(H()));
    OP("cvtepu8_epi16", return _mm256_cvtepu8_epi16(H()));
    OP("cvtepu8_epi16_128", return _mm_cvtepu8_epi16(H()));
    OP("cvtph_ps", return _mm256_cvtph_ps(H()));
    OP("cvtph_ps_128", return _mm_cvtss_f32(_mm_cvtph_ps(H())));
    OP("cvtps_ph", return _mm256_cvtps_ph(Ordered(), _MM_FROUND_TO_NEAREST_INT));
    OP("cvtps_ph_128", return _mm_cvtps_ph(Four(), _MM_FROUND_TO_NEAREST_INT));
    OP("cvtepi8_epi32", return _mm256_cvtepi8_epi32(H()));
    OP("cvtepi8_epi32_128", return _mm_cvtepi8_epi32(H()));
    OP("cvtepi32_ps_128", return Wide(_mm_cvtepi32_ps(H())));
    OP("mul_ps_128", const __m128 a = Four(), b = Four(); return Wide(_mm_mul_ps(a, b)));
    OP("set_m128", const __m128 a = Four(), b = Four(); return _mm256_set_m128(a, b));

    // integers, 256 bits
    OP("and_si256", const __m256i a = I(), b = I(); return _mm256_and_si256(a, b));
    OP("or_si256", const __m256i a = I(), b = I(); return _mm256_or_si256(a, b));
    OP("testz_si256", const __m256i a = _mm256_and_si256(_mm256_and_si256(Mask(), Mask()), _mm256_and_si256(Mask(), Mask())); return Any(_mm256_testz_si256(a, a)));
    OP("add_epi32", const __m256i a = I(), b = I(); return _mm256_add_epi32(a, b));
    OP("add_epi16", const __m256i a = I(), b = I(); return _mm256_add_epi16(a, b));
    OP("mullo_epi32", const __m256i a = I(), b = I(); return _mm256_mullo_epi32(a, b));
    OP("min_epu32", const __m256i a = I(), b = I(); return _mm256_min_epu32(a, b));
    OP("min_epi32", const __m256i a = I(), b = I(); return _mm256_min_epi32(a, b));
    OP("max_epi32", const __m256i a = I(), b = I(); return _mm256_max_epi32(a, b));
    OP("cmpgt_epi32", const __m256i a = I(), b = I(); return _mm256_cmpgt_epi32(a, b));
    OP("blendv_epi8", const __m256i a = I(), b = I(); return _mm256_blendv_epi8(a, b, Mask()));
    OP("srli_epi32_0", return _mm256_srli_epi32(I(), 0));
    OP("srli_epi32_3", return _mm256_srli_epi32(I(), 3));
    OP("srli_epi32_24", return _mm256_srli_epi32(I(), 24));
    OP("srai_epi32_14", return _mm256_srai_epi32(I(), 14));
    OP("slli_epi32_0", return _mm256_slli_epi32(I(), 0));
    OP("slli_epi32_16", return _mm256_slli_epi32(I(), 16));
    OP("srlv_epi32", const __m256i a = I(); return _mm256_srlv_epi32(a, Index(128)));
    OP("shuffle_epi32_88", return _mm256_shuffle_epi32(I(), 0x88));
    OP("shuffle_epi32_dd", return _mm256_shuffle_epi32(I(), 0xDD));
    OP("permute4x64_08", return _mm256_permute4x64_epi64(I(), 0x08));
    OP("permute4x64_d8", return _mm256_permute4x64_epi64(I(), 0xD8));
    OP("permute4x64_1b", return _mm256_permute4x64_epi64(I(), 0x1B));
    OP("permute2x128_20", const __m256i a = I(), b = I(); return _mm256_permute2x128_si256(a, b, 0x20));
    OP("permute2x128_31", const __m256i a = I(), b = I(); return _mm256_permute2x128_si256(a, b, 0x31));
    OP("unpacklo_epi32", const __m256i a = I(), b = I(); return _mm256_unpacklo_epi32(a, b));
    OP("unpackhi_epi32", const __m256i a = I(), b = I(); return _mm256_unpackhi_epi32(a, b));
    OP("unpacklo_epi16", const __m256i a = I(), b = I(); return _mm256_unpacklo_epi16(a, b));
    OP("unpackhi_epi16", const __m256i a = I(), b = I(); return _mm256_unpackhi_epi16(a, b));
    OP("packs_epi32", const __m256i a = I(), b = I(); return _mm256_packs_epi32(a, b));
    OP("packus_epi32", const __m256i a = I(), b = I(); return _mm256_packus_epi32(a, b));
    OP("packus_epi16", const __m256i a = I(), b = I(); return _mm256_packus_epi16(a, b));
    OP("madd_epi16", const __m256i a = I(), b = I(); return _mm256_madd_epi16(a, b));
    OP("gather_epi32", return _mm256_i32gather_epi32(reinterpret_cast<const int*>(words), Index(4096), 4));
    OP("extracti128_1", return _mm256_extracti128_si256(I(), 1));
    OP("extracti128_0", return _mm256_extracti128_si256(I(), 0));
    OP("inserti128_1", const __m256i a = I(); return _mm256_inserti128_si256(a, H(), 1));
    OP("casts", const __m128i a = H(), b = H(); return _mm256_inserti128_si256(_mm256_castsi128_si256(a), b, 1));
    OP("setr_epi32", return _mm256_setr_epi32(1, -2, 3, int(0x80000000u), 5, 6, -7, 8));
    OP("store_si256", alignas(32) uint32_t v[8]; _mm256_store_si256(reinterpret_cast<__m256i*>(v), I()); return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(v)));

    // integers, 128 bits
    OP("and_or_si128", const __m128i a = H(), b = H(), c = H(); return _mm_or_si128(_mm_and_si128(a, b), c));
    OP("shuffle_epi8", const __m128i a = H(); return _mm_shuffle_epi8(a, Pick()));
    OP("setr_epi8", const __m128i a = H(); return _mm_shuffle_epi8(a, _mm_setr_epi8(2, 1, 0, 5, 4, 3, 8, 7, 6, 11, 10, 9, 14, 13, 12, -1)));
    OP("blendv_epi8_128", const __m128i a = H(), b = H(); return _mm_blendv_epi8(a, b, _mm_cmpeq_epi16(_mm_and_si128(a, _mm_set1_epi16(1)), _mm_setzero_si128())));
    OP("alignr_12", const __m128i a = H(), b = H(); return _mm_alignr_epi8(a, b, 12));
    OP("alignr_8", const __m128i a = H(), b = H(); return _mm_alignr_epi8(a, b, 8));
    OP("srli_si128_4", return _mm_srli_si128(H(), 4));
    OP("slli_si128_12", return _mm_slli_si128(H(), 12));
    OP("add_epi16_128", const __m128i a = H(), b = H(); return _mm_add_epi16(a, b));
    OP("sub_epi16_128", const __m128i a = H(), b = H(); return _mm_sub_epi16(a, b));
    OP("add_epi32_128", const __m128i a = H(), b = H(); return _mm_add_epi32(a, b));
    OP("cvtepu8_epi32_128", return _mm_cvtepu8_epi32(H()));
    OP("cvtepu16_epi32_128", return _mm_cvtepu16_epi32(H()));
    OP("min_epu8", const __m128i a = H(), b = H(); return _mm_min_epu8(a, b));
    OP("max_epu8", const __m128i a = H(), b = H(); return _mm_max_epu8(a, b));
    OP("min_epu16", const __m128i a = H(), b = H(); return _mm_min_epu16(a, b));
    OP("max_epu16", const __m128i a = H(), b = H(); return _mm_max_epu16(a, b));
    OP("store_si128", alignas(16) uint32_t v[4]; _mm_store_si128(reinterpret_cast<__m128i*>(v), H()); return _mm_loadu_si128(reinterpret_cast<const __m128i*>(v)));
    OP("abs_epi16", return _mm_abs_epi16(H()));
    OP("min_epi16", const __m128i a = H(), b = H(); return _mm_min_epi16(a, b));
    OP("cmpeq_epi16", const __m128i a = H(); return _mm_cmpeq_epi16(a, _mm_set1_epi16(-1)));
    OP("srli_epi16_1", return _mm_srli_epi16(H(), 1));
    OP("packus_epi16_128", const __m128i a = H(), b = H(); return _mm_packus_epi16(a, b));
    OP("packus_epi32_128", const __m128i a = H(), b = H(); return _mm_packus_epi32(a, b));
    OP("unpacklo_epi32_128", const __m128i a = H(), b = H(); return _mm_unpacklo_epi32(a, b));
    OP("unpacklo_epi64_128", const __m128i a = H(), b = H(); return _mm_unpacklo_epi64(a, b));
    OP("set1_128", const int a = int(RandomInt()); return _mm_add_epi16(_mm_set1_epi32(a), _mm_set1_epi64x(int64_t(0xFFFF000000000000ull))));
    OP("cvtsi32_si128", return _mm_cvtsi32_si128(int(RandomInt())));
    OP("cvtsi64_si128", return _mm_cvtsi64_si128(int64_t(Next())));
    OP("cvtsi128_si64", return int(uint64_t(_mm_cvtsi128_si64(H())) >> 32));
    OP("loadl_epi64", uint8_t v[16] = {}; _mm_storel_epi64(reinterpret_cast<__m128i*>(v + 3), H()); return _mm_loadl_epi64(reinterpret_cast<const __m128i*>(v + 1)));
    _mm_pause();
    return 0;
}
