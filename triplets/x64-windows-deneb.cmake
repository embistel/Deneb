# Deneb triplet: static libraries + static CRT, release only (one self-contained exe).
# libheif/libde265 are LGPL: they are built as DLLs (delay-loaded, only touched for HEIC/HEIF).
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_BUILD_TYPE release)

if(PORT MATCHES "^(libheif|libde265)$")
    set(VCPKG_LIBRARY_LINKAGE dynamic)
endif()
