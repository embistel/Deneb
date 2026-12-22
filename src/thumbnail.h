#pragma once
// Thumbnails for the Explorer thumbnail provider (DenebThumb.dll) and deneb-cli.
#include "image.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace deneb {

// Decodes just enough of a file for a thumbnail of `size` pixels: JPEG 2000 uses a reduced-resolution
// decode, .gz is sniffed before it is fully inflated (non-image archives fail fast), a FITS Bayer frame is binned
// 2x2 into colour instead of debayered. CPU only.
// nameHint (file name or path, may be empty) only matters for formats without a signature (TGA, raw J2K
// codestreams by extension); content detection always comes first. name.tga.gz hints .tga for the inside.
// A TIFF's smallest overview large enough stands for it (Cloud Optimized GeoTIFF).
// page: one after the first of a multi-page file (a TIFF's, a camera RAW's picture), decoded whole and scaled.
ImagePtr DecodeForThumbnail(const uint8_t* data, size_t size, uint32_t thumbSize, std::string& err,
    const std::wstring& nameHint = {}, uint32_t page = 0);

// The long side a TIFF's overview must have to stand for it in a thumbnail: each pixel is then the mean of 16 or more, which
// overviews of single pixels picked out (land cover classes) need to look smooth.
inline uint32_t TiffThumbSide(uint32_t thumbSize) { return thumbSize * 4 > 512 ? thumbSize * 4 : 512; }

// The same for a TIFF of any size read a piece at a time (Explorer's stream): its smallest overview large enough, only that
// part of the file read. Null (err): none, or one that cannot be cut out of the file.
ImagePtr DecodeTiffForThumbnail(const std::function<bool(uint64_t at, void* dst, size_t n)>& read, uint64_t size, uint32_t thumbSize,
                                std::string& err, const std::wstring& name);

// Area-averaged downscale to fit thumbSize, mapped to 8-bit (full bit depth; float min..max); astronomy data (FITS)
// in the auto stretch, as the viewer opens it (stretch.h: its statistics measured here, its min / max filled when
// they are not); an HDR or BT.2020 picture (PQ, HLG, scRGB) tone-mapped into sRGB, as the viewer draws it on an SDR
// monitor. An image whose min / max are known (statsValid) is only read: one shared with other threads (the
// loader's) must have them. Output: premultiplied BGRA, top-down.
void MakeThumbnailBGRA(Image& img, uint32_t thumbSize, std::vector<uint32_t>& bgra, uint32_t& w, uint32_t& h,
    bool& hasAlpha);

} // namespace deneb
