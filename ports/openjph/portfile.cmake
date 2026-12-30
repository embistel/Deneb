# Deneb's OpenJPH: the vcpkg port of 0.31.0 with these differences.
#   deneb-export.patch   openjph/ojph_deneb.h: a codestream read with create() laid out as plain data (tiles, components,
#                        resolutions, subbands, code blocks) and its code blocks decoded one at a time on the caller's
#                        threads (src/codec/j2kgpu.cpp: into buffers the integrated GPU reads in place, which then
#                        inverts the wavelet and colour transforms). And mem_infile hands a code block's bytes out in
#                        place instead of copying them (the block decoders only read them): parsing a file in memory
#                        copies nothing, for OpenJPH's own decode too.
#   deneb-out-of-memory.patch   the encoder's store for the coded blocks reports that there is no memory (as the rest of
#                        OpenJPH does) instead of writing to address 0.
#   arm64-neon.patch     (ARM64 alone) OpenJPH has no NEON code: its SSE, SSE2 and SSSE3 kernels (block decoder, wavelet
#                        and colour transforms) are compiled as NEON through sse2neon and used; and its AVX2 block
#                        encoder with a header of its own (ojph_block_encoder_neon.h): the same codestream.
set(DENEB_ARM64_PATCHES)
if(VCPKG_TARGET_ARCHITECTURE STREQUAL "arm64")
    list(APPEND DENEB_ARM64_PATCHES arm64-neon.patch)
endif()

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO aous72/OpenJPH
    REF "${VERSION}"
    SHA512 2dfafe3db360ac177014c4b65ea0b62ea14ccf61714d80dbaa0c01ab2dbc2153f6d26df3d7af5e6b74e298eb72670a7670fca626a37d2fe7e4c224a3256af35a
    HEAD_REF master
    PATCHES
        xsi-strerror_r.patch
        fix-pkgconfig-library-name.patch
        deneb-export.patch
        deneb-out-of-memory.patch
        ${DENEB_ARM64_PATCHES}
)

vcpkg_check_features(
    OUT_FEATURE_OPTIONS FEATURE_OPTIONS
    FEATURES
        tools OJPH_BUILD_EXECUTABLES
)

# (arm64-neon.patch: Intel's intrinsic headers found as ports/x86-on-neon has them)
if(VCPKG_TARGET_ARCHITECTURE STREQUAL "arm64")
    string(APPEND VCPKG_C_FLAGS " -I${CURRENT_INSTALLED_DIR}/include/x86-on-neon")
    string(APPEND VCPKG_CXX_FLAGS " -I${CURRENT_INSTALLED_DIR}/include/x86-on-neon")
endif()

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DOJPH_ENABLE_TIFF_SUPPORT=ON
        -DOJPH_BUILD_TESTS=OFF
        -DOJPH_BUILD_STREAM_EXPAND=ON
        ${FEATURE_OPTIONS}
    OPTIONS_DEBUG
        -DOJPH_BUILD_EXECUTABLES=OFF
)

vcpkg_cmake_install()

vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/openjph)

vcpkg_fixup_pkgconfig()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

if("tools" IN_LIST FEATURES)
    vcpkg_copy_tools(TOOL_NAMES ojph_expand ojph_compress ojph_stream_expand AUTO_CLEAN)
endif()

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
