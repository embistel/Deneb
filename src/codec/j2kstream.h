#pragma once
// The headers of a JPEG 2000 codestream and its tiles, for its decoders (codec/jpeg2000.cpp) and for the reader of its parts
// (codec/j2ktiles.cpp).
#include "codec/codec.h"

#include <cstdint>
#include <string>
#include <vector>

namespace deneb {

struct J2kInfo {
    const uint8_t* cs = nullptr;
    size_t csSize = 0;
    bool isBox = false;
    char brand[5] = {0};
    bool ht = false;
    uint32_t width = 0, height = 0, nc = 0;
    uint32_t xsiz = 0, ysiz = 0, xo = 0, yo = 0;  // reference grid (SIZ)
    uint32_t prec[16] = {}, dx[16] = {}, dy[16] = {};
    bool sgnd[16] = {};
    uint32_t tileW = 0, tileH = 0, tilesX = 1, tilesY = 1;
    int enumcs = 0;
    bool palette = false;
    bool reversible = false;
    int levels = 0;
};

// The boxes and the main header. sizOnly: true as soon as the codestream's SIZ has been read, whatever follows it (the first
// few KB of a file: its size and its components alone are known then).
bool ParseJ2k(const uint8_t* data, size_t size, J2kInfo& info, std::string& err, bool sizOnly = false);

// The samples an image of these components has.
PixelType J2kPixelType(uint32_t prec, bool sgnd);
// The format and the details the info panel shows.
std::string J2kFormatName(const J2kInfo& info);
std::string J2kDescribe(const J2kInfo& info);

// Splits a multi-tile codestream into one standalone codestream per tile so tiles decode in parallel.
// Each tile keeps its absolute reference-grid position (image offset = tile origin), so code-block and
// precinct partitions and the wavelet parity are unchanged: the result is bit-identical.
// Nothing is copied: a tile is a list of segments, small rewritten headers in `owned` and tile-part
// bodies referenced in place in the original codestream.
struct TileStream {
    struct Seg {
        bool owned;
        size_t off, n;
    };
    std::vector<uint8_t> owned;
    std::vector<Seg> segs;
    uint32_t x0 = 0, y0 = 0;    // tile origin relative to the image origin
    uint32_t ax0 = 0, ay0 = 0;  // tile origin in the reference grid
};
bool SplitTiles(const uint8_t* d, size_t n, std::vector<TileStream>& tiles);

} // namespace deneb
