# Deneb's libde265: the vcpkg port of 1.1.1 with one difference, on ARM64 alone.
#   arm64-neon.patch   its SSE4.1 kernels (transforms, motion, intra prediction, deblocking) compiled as NEON through
#                      sse2neon: its own NEON code is for 32-bit ARM.
set(DENEB_ARM64_PATCHES)
if(VCPKG_TARGET_ARCHITECTURE STREQUAL "arm64")
    list(APPEND DENEB_ARM64_PATCHES arm64-neon.patch)
endif()

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO strukturag/libde265
    REF "v${VERSION}"
    SHA512 fb2207f5a3ba901853f61f345c72130f000134918febbc4f3529c3d289fc79ee7457b3e61660110f698bb4ac15d62426e284034bf870bfbd1859ab3feaa52be8
    HEAD_REF master
    PATCHES
        fix-linkage.patch
        fix-api-visibility.patch
        ${DENEB_ARM64_PATCHES}
)

# (arm64-neon.patch: Intel's intrinsic headers found as ports/x86-on-neon has them)
if(VCPKG_TARGET_ARCHITECTURE STREQUAL "arm64")
    string(APPEND VCPKG_C_FLAGS " -I${CURRENT_INSTALLED_DIR}/include/x86-on-neon")
    string(APPEND VCPKG_CXX_FLAGS " -I${CURRENT_INSTALLED_DIR}/include/x86-on-neon")
endif()

# (its dec265 tool, which Deneb has no use for, does not compile with clang-cl: a getopt of 1987)
set(DENEB_DECODER_TOOL ON)
if(VCPKG_TARGET_ARCHITECTURE STREQUAL "arm64")
    set(DENEB_DECODER_TOOL OFF)
endif()

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DENABLE_SDL=OFF
        -DENABLE_DECODER=${DENEB_DECODER_TOOL}
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/libde265)
if(DENEB_DECODER_TOOL)
    vcpkg_copy_tools(TOOL_NAMES dec265 AUTO_CLEAN)
endif()
vcpkg_fixup_pkgconfig()

if(VCPKG_LIBRARY_LINKAGE STREQUAL "static")
    file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/bin" "${CURRENT_PACKAGES_DIR}/debug/bin")
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/include/libde265/de265.h" "defined(LIBDE265_STATIC_BUILD)" "1")
else()
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/include/libde265/de265.h" "defined(LIBDE265_STATIC_BUILD)" "0")
endif()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/COPYING")
