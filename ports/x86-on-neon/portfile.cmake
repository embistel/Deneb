# Deneb: for the libraries that have SSE code and none for 64-bit NEON (OpenJPH, OpenJPEG, libde265). Their sources
# include Intel's headers by name; on ARM64 the compiler finds these instead (<installed>/include/x86-on-neon before its
# own), each of them sse2neon.h: SSE up to 4.2 as NEON intrinsics, with SSE's results.
foreach(header xmmintrin emmintrin pmmintrin tmmintrin smmintrin nmmintrin immintrin)
    file(WRITE "${CURRENT_PACKAGES_DIR}/include/x86-on-neon/${header}.h"
        "// Deneb (ports/x86-on-neon): ${header}.h on ARM64.\n#pragma once\n#include \"sse2neon.h\"\n")
endforeach()
# sse2neon turns C sources away on Windows, for Visual C++'s sake; clang-cl has the extensions it needs in C.
file(READ "${CURRENT_INSTALLED_DIR}/include/sse2neon/sse2neon.h" text)
string(REPLACE "#if !defined(__cplusplus)\n#error" "#if !defined(__cplusplus) && !SSE2NEON_COMPILER_CLANG\n#error" changed "${text}")
if(changed STREQUAL text)
    message(FATAL_ERROR "sse2neon.h has changed: see its check for C++")
endif()
file(WRITE "${CURRENT_PACKAGES_DIR}/include/x86-on-neon/sse2neon.h" "${changed}")
file(INSTALL "${CURRENT_INSTALLED_DIR}/share/sse2neon/copyright" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
