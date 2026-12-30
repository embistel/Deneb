# Deneb's libjxl: the vcpkg port of 0.11.2 with these differences.
#   deneb-igpu-hooks.patch   lib/jxl/deneb_hooks.h: a decode can take a JPEG-recompressed frame out as its JPEG
#                            coefficients, or a lossy frame as its X, Y, B planes, into memory the caller gives
#                            (src/codec/jxlgpu.cpp: buffers the integrated GPU reads in place), band by band. Without
#                            hooks set on the calling thread nothing changes.
#   deneb-fast-modular.patch lib/jxl/modular/encoding/dec_ma_fast.cc: the pixels of a lossless image at the default
#                            effort (a tree with the weighted predictor) without unpredictable branches: the tree looked
#                            up with bit masks, the four sub-predictors at once. The same pixels in about half the time;
#                            what it does not take goes through libjxl's own loops. Also base/bits.h: the 64-bit bit scans
#                            on Windows (the macro they are chosen by was not defined there).
#   deneb-dc-preview.patch   (on top of deneb-igpu-hooks.patch) DenebDcHooks: a decode shows its caller the DC of a lossy or
#                            JPEG-recompressed frame, the picture at 1/8, as soon as that is there
#                            (src/codec/jxl.cpp: a large image on screen before the rest of it is decoded). Without a
#                            hook set on the calling thread nothing changes.
#   deneb-fast-encode.patch  the encoder: 8 and 16-bit RGB to float with SIMD, a copy of the picture not made where it is
#                            not looked at, and steps of a lossy encode that do not need each other side by side
#                            (the entropy codes, the DC's channels): the same files. An RGB image taken from RGBA memory.
#   deneb-encode-hooks.patch (on top of deneb-igpu-hooks.patch) DenebAcsHooks: a lossy encode at effort 5 asks its caller
#                            what each block transform costs at each place (src/codec/jxlencgpu.cpp: the graphics card
#                            works it out). Without a hook set on the calling thread nothing changes.
#   clang-cl.toolchain.cmake (x64) compiled by Visual Studio's clang-cl where it is installed: the same pixels as of
#                            Visual C++, a lossy image in about 0.6 of the time. Without AVX-512, as with Visual C++.
#   arm64-neon.patch         (ARM64 alone) the hooks' half floats with NEON, not F16C.
set(DENEB_ARM64_PATCHES)
if(VCPKG_TARGET_ARCHITECTURE STREQUAL "arm64")
    list(APPEND DENEB_ARM64_PATCHES arm64-neon.patch)
elseif(VCPKG_TARGET_ARCHITECTURE STREQUAL "x64" AND NOT VCPKG_CHAINLOAD_TOOLCHAIN_FILE)
    # (Here and not in the triplet, whose every change builds all the libraries again.)
    file(TO_CMAKE_PATH "$ENV{VCINSTALLDIR}" DENEB_VC)
    if(EXISTS "${DENEB_VC}/Tools/Llvm/x64/bin/clang-cl.exe")
        set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/clang-cl.toolchain.cmake")
    else()
        message(WARNING "Visual Studio's \"C++ Clang Compiler for Windows\" is not installed: Visual C++ builds libjxl, and lossy images take about 1.7 times the time to decode")
    endif()
endif()

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO libjxl/libjxl
    REF "v${VERSION}"
    SHA512 a7e1f7d060b358f4382e84367d66aa2850aef3b4524a0fdfe3f22dd258fb9e35dda7540f859d8bf4c32f31c61a7a03db677f4490a9f472cd25869a9d00797336
    HEAD_REF main
    PATCHES
        fix-dependencies.patch
        avoid-exe-linker-flags.patch # https://github.com/libjxl/libjxl/pull/4229
        msvc-remove-libm.patch
        disambiguate-pow-calls.patch
        deneb-igpu-hooks.patch
        deneb-fast-modular.patch
        deneb-dc-preview.patch
        deneb-fast-encode.patch
        deneb-encode-hooks.patch
        ${DENEB_ARM64_PATCHES}
)

vcpkg_check_features(OUT_FEATURE_OPTIONS FEATURE_OPTIONS
    FEATURES
        tools JPEGXL_ENABLE_TOOLS
    INVERTED_FEATURES
        tools CMAKE_DISABLE_FIND_PACKAGE_GIF
        tools CMAKE_DISABLE_FIND_PACKAGE_JPEG
        tools CMAKE_DISABLE_FIND_PACKAGE_PNG
        tools CMAKE_DISABLE_FIND_PACKAGE_ZLIB
)

if(VCPKG_TARGET_IS_UWP)
    string(APPEND VCPKG_C_FLAGS " /wd4146")
    string(APPEND VCPKG_CXX_FLAGS " /wd4146")
endif()

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        "-DJPEGXL_VERSION=${JPEGXL_VERSION}"
        -DJPEGXL_FORCE_SYSTEM_HWY=ON
        -DJPEGXL_FORCE_SYSTEM_BROTLI=ON
        -DJPEGXL_FORCE_SYSTEM_HWY=ON
        -DJPEGXL_FORCE_SYSTEM_LCMS2=ON
        ${FEATURE_OPTIONS}
        -DJPEGXL_ENABLE_BENCHMARK=OFF
        -DJPEGXL_ENABLE_DOXYGEN=OFF
        -DJPEGXL_ENABLE_EXAMPLES=OFF
        -DJPEGXL_ENABLE_FUZZERS=OFF
        -DJPEGXL_ENABLE_JNI=OFF
        -DJPEGXL_ENABLE_MANPAGES=OFF
        -DJPEGXL_ENABLE_OPENEXR=OFF
        -DJPEGXL_ENABLE_PLUGINS=OFF
        -DJPEGXL_ENABLE_SJPEG=OFF
        -DJPEGXL_ENABLE_SKCMS=OFF
        -DJPEGXL_ENABLE_TCMALLOC=OFF
        -DBUILD_TESTING=OFF
        -DCMAKE_FIND_PACKAGE_TARGETS_GLOBAL=ON
        -DJPEGXL_BUNDLE_LIBPNG=OFF
    MAYBE_UNUSED_VARIABLES
        CMAKE_DISABLE_FIND_PACKAGE_GIF
        CMAKE_DISABLE_FIND_PACKAGE_JPEG
        CMAKE_DISABLE_FIND_PACKAGE_PNG
        CMAKE_DISABLE_FIND_PACKAGE_ZLIB
)

vcpkg_cmake_install()
vcpkg_copy_pdbs()
vcpkg_fixup_pkgconfig()

if(JPEGXL_ENABLE_TOOLS)
    vcpkg_copy_tools(TOOL_NAMES cjxl djxl jxlinfo AUTO_CLEAN)
endif()

if(VCPKG_LIBRARY_LINKAGE STREQUAL "static")
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/include/jxl/jxl_export.h" "ifdef JXL_STATIC_DEFINE" "if 1")
endif()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
# Deneb: the hooks' header with the public ones (it needs no other libjxl header).
file(INSTALL "${SOURCE_PATH}/lib/jxl/deneb_hooks.h" DESTINATION "${CURRENT_PACKAGES_DIR}/include/jxl")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
