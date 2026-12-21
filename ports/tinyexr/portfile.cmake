vcpkg_check_linkage(ONLY_STATIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO syoyo/tinyexr
    REF "v${VERSION}"
    SHA512 01b666903719db3ade3363dc477abbecb9d8a3b4bcb6b6a4496c76b79e67efe21cbf9cffce939cc4dda3d9656809e2365d04e17d2b70053614ae4da426ce35f0
    HEAD_REF master
    PATCHES
        fixtargets.patch
        # Deneb: tinyexr's threads on (an image's scanline blocks or tiles decoded, and encoded, side by side), its
        # workers run through a hook (tinyexr_run_workers) that Deneb points at its own thread pool, so they keep to
        # the max-threads setting and a background decode's limit.
        parallel-through-hook.patch
        # Deneb: a ZIP block inflated with libdeflate, and into buffers a worker keeps while it decodes an image (not
        # new ones for each block); the same pixels and errors.
        zip-libdeflate.patch
        # Deneb: a scanline image's rows handed to the caller block by block as they are decoded
        # (tinyexr_set_scanline_sink), in place of whole channel planes it would then copy and free; a PIZ block's
        # big buffers kept by the worker too (zeroed for each block, as new ones were).
        scanline-sink.patch
        # Deneb: an uncompressed block's halves read as halves (as Deneb reads them for the integrated GPU) are checked
        # against the block's data as they are when read as floats: a short block was read past its end.
        uncompressed-half-check.patch
        # Deneb: pixelAspectRatio, screenWindowCenter and screenWindowWidth take OpenEXR's defaults (1, (0, 0), 1)
        # when a file leaves them out, as OpenEXR reads it: ffmpeg's EXR encoder writes none of the first.
        default-header-attributes.patch
)

vcpkg_cmake_configure(
    SOURCE_PATH ${SOURCE_PATH}
    OPTIONS
        -DTINYEXR_BUILD_SAMPLE=OFF
)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup()
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

file(INSTALL ${SOURCE_PATH}/README.md DESTINATION ${CURRENT_PACKAGES_DIR}/share/${PORT} RENAME copyright)
