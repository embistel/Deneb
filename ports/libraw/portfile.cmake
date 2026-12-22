# Deneb, on ARM64 alone: a wait for another thread that spins pauses there too; the cube roots the demosaics compare
# colours by as on x64 (src/codec/xtrans_gpu.cpp's table is made the same way).
set(DENEB_ARM64_PATCHES)
if(VCPKG_TARGET_ARCHITECTURE STREQUAL "arm64")
    list(APPEND DENEB_ARM64_PATCHES arm64-pause.patch arm64-cbrt.patch)
endif()

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO LibRaw/LibRaw
    REF "${VERSION}"
    SHA512 123050ea30366ada37b40e0aee84453f71f10a5e5e39261a1d16b96dc395f85a9ecdfd043d51b4c347a67546affdfa7ca84c10fa84d73b9b4070c074f1d301e8
    HEAD_REF master
    PATCHES
        # Deneb: the X-Trans demosaic's tiles read a copy of the mosaic, so its OpenMP result does not depend on
        # the order the threads finish in (and every tile is worked on at once).
        xtrans-tiles-independent.patch
        # Deneb: the tiles of a lossless DNG, or the restart intervals of one that is a single JPEG, are decoded on
        # all threads at once (the same pixels as one by one).
        dng-tiles-parallel.patch
        # Deneb: a compressed NEF's codes read from the file's buffer 64 bits at a time, not a byte at a time through
        # the stream (the same pixels and data errors; needs the buffer access dng-tiles-parallel.patch adds).
        nikon-bits-from-buffer.patch
        # Deneb: the tiles of Sony's lossless ARW (separate JPEG streams, read by dng-tiles-parallel.patch's code), the
        # rows of Sony's lossy ARW and the 16-row steps of Panasonic's C6 RW2 decoded on all threads at once (the same
        # pixels and data errors as one by one).
        sony-panasonic-parallel.patch
        # Deneb: a PEF's codes read from the file's buffer 64 bits at a time, as nikon-bits-from-buffer.patch does
        # for a NEF (the same pixels and data errors).
        pentax-bits-from-buffer.patch
        # Deneb: the formats whose codes follow on one from the last (Canon's CR2 lossless JPEG, sRAW / mRAW and CRW,
        # Pentax's PEF, Nikon's NEF, Sony's first ARW, Phase One's IIQ, Olympus's ORF, Samsung's SRW, Hasselblad's
        # compressed 3FR, Kodak's DCR, a lossless DNG of one JPEG without restart markers) decoded on all threads at
        # once: pieces of the codes read from guessed starts and joined where they meet the true decode
        # (internal/deneb_codes.h), then the rows worked out on all threads (a lossy NEF's codes past its split, all
        # one length but the longest, placed from where those start); Panasonic's C8 RW2 each strip so, its older RW2
        # by its 14-pixel blocks; Fujifilm's compressed RAF and Canon's CR3 read straight from the buffer, a thread to
        # each strip or plane; the tiles of floating point (deflate) and lossy DNGs and of Sony's YCbCr ARW (M / S
        # size) on all threads (the same pixels and data errors as one by one: where the loop would report one, it
        # does it all again).
        compressed-raw-parallel.patch
        # Deneb: the development of a picture LibRaw makes itself (the 3-colour ones: Canon's sRAW / mRAW, Sony's
        # YCbCr ARW, lossy and linear DNGs; the rest Deneb develops on the GPU) on all threads: the copy into the
        # image, the black level, the white balance (and its automatic sums), the colour conversion with its
        # histogram, and the 16- or 8-bit picture through the gamma curve. The same values: every step works on each
        # value alone, and the sums are of whole numbers.
        develop-parallel.patch
        ${DENEB_ARM64_PATCHES}
)

vcpkg_from_github(
    OUT_SOURCE_PATH LIBRAW_CMAKE_SOURCE_PATH
    REPO LibRaw/LibRaw-cmake
    REF eb98e4325aef2ce85d2eb031c2ff18640ca616d3
    SHA512 63e68a4d30286ec3aa97168d46b7a1199268099ae27b61abcc92e93ec30e48d364086227983a1d724415e5f4da44d905422f30192453b95f31040e5f8469c3f9
    HEAD_REF master
    PATCHES
        dependencies.patch
        # Move the non-thread-safe library to manual-link. This is unfortunately needed
        # because otherwise libraries that build on top of libraw have to choose.
        fix-install.patch
)

file(COPY "${LIBRAW_CMAKE_SOURCE_PATH}/CMakeLists.txt" DESTINATION "${SOURCE_PATH}")
file(COPY "${LIBRAW_CMAKE_SOURCE_PATH}/cmake" DESTINATION "${SOURCE_PATH}")


vcpkg_check_features(OUT_FEATURE_OPTIONS FEATURE_OPTIONS
    FEATURES
        openmp      ENABLE_OPENMP
        openmp      CMAKE_REQUIRE_FIND_PACKAGE_OpenMP
        dng-lossy   CMAKE_REQUIRE_FIND_PACKAGE_JPEG
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        ${FEATURE_OPTIONS}
        -DENABLE_EXAMPLES=OFF
        -DCMAKE_REQUIRE_FIND_PACKAGE_Jasper=1
        -DCMAKE_REQUIRE_FIND_PACKAGE_ZLIB=1
    MAYBE_UNUSED_VARIABLES
        CMAKE_REQUIRE_FIND_PACKAGE_OpenMP
)

vcpkg_cmake_install()
vcpkg_copy_pdbs()
vcpkg_cmake_config_fixup(CONFIG_PATH "lib/cmake")
vcpkg_fixup_pkgconfig()

if(VCPKG_LIBRARY_LINKAGE STREQUAL "static")
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/include/libraw/libraw_types.h"
        "#ifdef LIBRAW_NODLL" "#if 1"
    )
else()
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/include/libraw/libraw_types.h"
        "#ifdef LIBRAW_NODLL" "#if 0"
    )
endif()

file(COPY "${CURRENT_PACKAGES_DIR}/share/cmake/libraw/FindLibRaw.cmake" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
file(REMOVE_RECURSE
    "${CURRENT_PACKAGES_DIR}/debug/include"
    "${CURRENT_PACKAGES_DIR}/debug/share"
    "${CURRENT_PACKAGES_DIR}/share/cmake"
    "${CURRENT_PACKAGES_DIR}/share/doc"
)

configure_file("${CMAKE_CURRENT_LIST_DIR}/vcpkg-cmake-wrapper.cmake" "${CURRENT_PACKAGES_DIR}/share/${PORT}/vcpkg-cmake-wrapper.cmake" @ONLY)
file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
vcpkg_install_copyright(FILE_LIST
    "${SOURCE_PATH}/COPYRIGHT"
    "${SOURCE_PATH}/LICENSE.LGPL"
    "${SOURCE_PATH}/LICENSE.CDDL"
)
