# Deneb's OpenJPH: the vcpkg port of 0.31.0 with two differences.
#   deneb-export.patch   openjph/ojph_deneb.h: a codestream read with create() laid out as plain data (tiles, components,
#                        resolutions, subbands, code blocks) and its code blocks decoded one at a time on the caller's
#                        threads (src/codec/j2kgpu.cpp: into buffers the integrated GPU reads in place, which then
#                        inverts the wavelet and colour transforms). And mem_infile hands a code block's bytes out in
#                        place instead of copying them (the block decoders only read them): parsing a file in memory
#                        copies nothing, for OpenJPH's own decode too.
#   deneb-out-of-memory.patch   the encoder's store for the coded blocks reports that there is no memory (as the rest of
#                        OpenJPH does) instead of writing to address 0.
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
)

vcpkg_check_features(
    OUT_FEATURE_OPTIONS FEATURE_OPTIONS
    FEATURES
        tools OJPH_BUILD_EXECUTABLES
)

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
