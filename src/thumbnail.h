#pragma once
// Thumbnails for the Explorer thumbnail provider (DenebThumb.dll) and deneb-cli.
#include "image.h"

#include <cstdint>
#include <string>
#include <vector>

namespace deneb {

// Decodes just enough of a file for a thumbnail of `size` pixels: JPEG 2000 uses a reduced-resolution
// decode, .gz is sniffed before it is fully inflated (non-image archives fail fast), a FITS Bayer frame is binned
// 2x2 into colour instead of debayered. CPU only.
// nameHint (file name or path, may be empty) only matters for formats without a signature (TGA, raw J2K
// codestreams by extension); content detection always comes first. name.tga.gz hints .tga for the inside.
// page: one after the first of a multi-page file (a TIFF's, a camera RAW's picture), decoded whole and scaled.
ImagePtr DecodeForThumbnail(const uint8_t* data, size_t size, uint32_t thumbSize, std::string& err,
    const std::wstring& nameHint = {}, uint32_t page = 0);

// Area-averaged downscale to fit thumbSize, mapped to 8-bit (full bit depth; float min..max); astronomy data (FITS)
// in the auto stretch, as the viewer opens it (stretch.h: its statistics measured here, its min / max filled when
// they are not); an HDR or BT.2020 picture (PQ, HLG, scRGB) tone-mapped into sRGB, as the viewer draws it on an SDR
// monitor. An image whose min / max are known (statsValid) is only read: one shared with other threads (the
// loader's) must have them. Output: premultiplied BGRA, top-down.
void MakeThumbnailBGRA(Image& img, uint32_t thumbSize, std::vector<uint32_t>& bgra, uint32_t& w, uint32_t& h,
    bool& hasAlpha);

} // namespace deneb
