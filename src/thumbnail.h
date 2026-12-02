#pragma once
// Thumbnails for the Explorer thumbnail provider (DenebThumb.dll) and deneb-cli.
#include "image.h"

#include <cstdint>
#include <string>
#include <vector>

namespace deneb {

// Decodes just enough of a file for a thumbnail of `size` pixels: JPEG 2000 uses a reduced-resolution
// decode, .gz is sniffed before it is fully inflated (non-image archives fail fast). CPU only.
ImagePtr DecodeForThumbnail(const uint8_t* data, size_t size, uint32_t thumbSize, std::string& err);

// Area-averaged downscale to fit thumbSize, mapped to 8-bit (full bit depth; float min..max).
// Output: premultiplied BGRA, top-down.
void MakeThumbnailBGRA(const Image& img, uint32_t thumbSize, std::vector<uint32_t>& bgra, uint32_t& w, uint32_t& h,
    bool& hasAlpha);

} // namespace deneb
