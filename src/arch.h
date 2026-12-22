#pragma once
// The processor a build is for, in one place: x64 with AVX2 (/arch:AVX2 on deneb_core), or ARM64 with NEON, which every
// such CPU has. The kernels are written with AVX2's intrinsics; on ARM64 avx2neon.h gives those the same names.
// DENEB_NEON is 1 there, for the few places where NEON has its own better way.
#include <cstdint>

#if defined(_M_ARM64) || defined(__aarch64__)
#define DENEB_NEON 1
#include "avx2neon.h"
#else
#define DENEB_NEON 0
#include <immintrin.h>
#endif

#if defined(_MSC_VER)
#include <intrin.h>

namespace deneb {

// a * b in 128 bits: the low half, *high the upper.
inline uint64_t Multiply128(uint64_t a, uint64_t b, uint64_t* high)
{
#if DENEB_NEON
    *high = __umulh(a, b);
    return a * b;
#else
    return _umul128(a, b, high);
#endif
}

} // namespace deneb
#endif
