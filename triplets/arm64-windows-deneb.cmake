# Deneb triplet for Windows on ARM64: as x64-windows-deneb.cmake (static libraries + static CRT, release only;
# libheif/libde265 and libraw as DLLs), with the codecs whose NEON code Visual C++ cannot build compiled by clang-cl.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_BUILD_TYPE release)

if(PORT MATCHES "^(libheif|libde265|libraw)$")
    set(VCPKG_LIBRARY_LINKAGE dynamic)
endif()

# libyuv's and dav1d's NEON code is GNU assembly and Highway's (libjxl) needs GNU vector types: built by cl they fall
# back to plain C, several times slower. The rest of the list has NEON intrinsics, SSE code translated by sse2neon
# (ports/x86-on-neon) or loops Clang vectorises better. LibRaw stays with cl: its OpenMP is Visual C++'s (vcomp140.dll).
if(PORT MATCHES "^(libyuv|highway|libjxl|dav1d|libwebp|libjpeg-turbo|openjph|openjpeg|libde265|libdeflate|zlib|zstd|charls|libspng|brotli)$")
    set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/arm64-clang-cl.toolchain.cmake")
    set(VCPKG_LOAD_VCVARS_ENV ON)
endif()
