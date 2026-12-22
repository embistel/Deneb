#pragma once
// Whether this CPU runs what /arch:AVX2 compiles (deneb_core and everything linked with it): AVX2 with FMA3, BMI1,
// BMI2 and LZCNT, which every CPU with AVX2 has, and AVX switched on by Windows (XGETBV: the YMM registers are saved
// on a thread switch). For sources compiled WITHOUT AVX2 only (src/cpucheck.cpp, the installer): static, so that no
// copy of it compiled for AVX2 is ever merged with theirs.
// On ARM64 there is nothing to look for (NEON is part of it): the installer's question is answered yes.
#include <intrin.h>

namespace deneb {

#if defined(_M_ARM64)
static bool CpuHasAvx2() { return true; }
#else

static bool CpuHasAvx2()
{
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    const bool fma = (r[2] >> 12) & 1, osxsave = (r[2] >> 27) & 1, avx = (r[2] >> 28) & 1;
    if (!fma || !osxsave || !avx || (_xgetbv(0) & 6) != 6) return false;  // XGETBV only where OSXSAVE says it is there
    __cpuidex(r, 7, 0);
    const bool bmi1 = (r[1] >> 3) & 1, avx2 = (r[1] >> 5) & 1, bmi2 = (r[1] >> 8) & 1;
    __cpuid(r, int(0x80000000u));
    if (unsigned(r[0]) < 0x80000001u) return false;
    __cpuid(r, int(0x80000001u));
    const bool lzcnt = (r[2] >> 5) & 1;
    return avx2 && bmi1 && bmi2 && lzcnt;
}
#endif

static const wchar_t kNeedsAvx2[] =
    L"Deneb needs a processor with AVX2, and this PC's processor does not have it.\n\n"
    L"AVX2 came with Intel's 4th-generation Core (Haswell, 2013) and AMD's Excavator (2015) and Ryzen; some Pentium, "
    L"Celeron and Atom processors made since then do not have it either.";

} // namespace deneb
