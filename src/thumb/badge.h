#pragma once
// The badge on a thumbnail (DenebThumb.dll, deneb-cli thumb): what a file carries besides its pixels.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace deneb {

struct ThumbMarks {
    bool exif = false;  // EXIF with something to show (what the info panel lists: camera, exposure, date taken, ...)
    size_t tags = 0;    // point tags in its XMP
};

// What a file in memory carries (data: the whole file; name: its name, for the formats told by their extension).
// Its headers only: EXIF and XMP come before the pixels.
ThumbMarks ReadThumbMarks(const uint8_t* data, size_t size, const std::wstring& name);

// The badge in the lower left corner of a thumbnail (premultiplied BGRA, top-down, w x h): the info sign, a black
// "i" on a white disc, for EXIF; a white "+" beside it when its XMP has point tags (with EXIF or without). Its size
// goes with the thumbnail's (its long side / 12). Nothing when the file carries neither, or the thumbnail is too
// small for it.
void DrawThumbBadge(std::vector<uint32_t>& bgra, uint32_t w, uint32_t h, const ThumbMarks& marks);

} // namespace deneb
