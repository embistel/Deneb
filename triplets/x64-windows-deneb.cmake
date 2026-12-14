# Deneb triplet: static libraries + static CRT, release only (one self-contained exe).
# libheif/libde265 (LGPL-3.0) and libraw (LGPL-2.1/CDDL-1.0) are built as DLLs (delay-loaded).
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_BUILD_TYPE release)

if(PORT MATCHES "^(libheif|libde265|libraw)$")
    set(VCPKG_LIBRARY_LINKAGE dynamic)
endif()
