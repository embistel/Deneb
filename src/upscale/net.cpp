#include "net.h"

#include <immintrin.h>

#include <algorithm>
#include <cstring>

namespace deneb {

bool ReadWeights(const uint8_t* file, size_t bytes, UpscaleWeights& w, std::string& err)
{
    constexpr uint32_t kBytes = 1u << 31;  // the flag of a block with a byte a weight
    w = {};
    uint32_t blocks = 0;
    if (bytes < 8 || std::memcmp(file, "DNUP", 4) != 0) { err = "not the weights"; return false; }
    std::memcpy(&blocks, file + 4, 4);
    if (blocks > 65536 || bytes < 8 + size_t(blocks) * 4) { err = "the weights are cut short"; return false; }
    w.sizes.resize(blocks);
    std::memcpy(w.sizes.data(), file + 8, size_t(blocks) * 4);
    size_t total = 0;
    for (const uint32_t n : w.sizes) total += size_t(n & ~kBytes) * 4;
    if (total > 256u << 20) { err = "other weights than expected"; return false; }
    w.half.resize(total);
    const uint8_t *at = file + 8 + size_t(blocks) * 4, *const end = file + bytes;
    uint16_t* to = w.half.data();
    const auto left = [&](size_t n) {
        if (size_t(end - at) >= n) return true;
        err = "the weights are cut short";
        return false;
    };
    for (uint32_t& size : w.sizes) {
        const bool inBytes = size & kBytes;
        size &= ~kBytes;
        if (!inBytes) {
            if (!left(size_t(size) * 8)) return false;
            std::memcpy(to, at, size_t(size) * 8);
            at += size_t(size) * 8;
            to += size_t(size) * 4;
            continue;
        }
        uint32_t each = 0;
        if (!left(4)) return false;
        std::memcpy(&each, at, 4);
        at += 4;
        if (each < 2 || size % each) { err = "other weights than expected"; return false; }
        for (uint32_t i = 0; i < size; i += each) {
            const size_t n = size_t(each - 1) * 4;
            if (!left(32 + n)) return false;
            const __m128 scale4 = _mm_loadu_ps(reinterpret_cast<const float*>(at)), bias = _mm_loadu_ps(reinterpret_cast<const float*>(at + 16));
            const __m256 scale = _mm256_set_m128(scale4, scale4);
            at += 32;
            size_t k = 0;
            for (; k + 8 <= n; k += 8) {
                const __m256 v = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(at + k))));
                _mm_storeu_si128(reinterpret_cast<__m128i*>(to + k), _mm256_cvtps_ph(_mm256_mul_ps(v, scale), _MM_FROUND_TO_NEAREST_INT));
            }
            for (; k < n; k += 4) {
                int32_t four;
                std::memcpy(&four, at + k, 4);
                const __m128 v = _mm_cvtepi32_ps(_mm_cvtepi8_epi32(_mm_cvtsi32_si128(four)));
                _mm_storel_epi64(reinterpret_cast<__m128i*>(to + k), _mm_cvtps_ph(_mm_mul_ps(v, scale4), _MM_FROUND_TO_NEAREST_INT));
            }
            _mm_storel_epi64(reinterpret_cast<__m128i*>(to + n), _mm_cvtps_ph(bias, _MM_FROUND_TO_NEAREST_INT));
            at += n;
            to += n + 4;
        }
    }
    if (at != end) { err = "other weights than expected"; return false; }
    return true;
}

}  // namespace deneb
