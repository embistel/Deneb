#pragma once
// The directories (IFDs) of a TIFF file, classic or BigTIFF, read a piece at a time through a callback (from memory, a
// file handle, Explorer's stream), and a part of one of them made a small TIFF of its own: the strips / tiles under a
// rectangle, as they are in the file, behind a directory with the image's own tags. Every decoder of codec/tiff.cpp then
// reads that part as it reads any file.
#include "util.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace deneb {

// n bytes of the file at `at` into dst; false when they are not all there. Called from several threads at once.
using TiffReadAt = std::function<bool(uint64_t at, void* dst, size_t n)>;

struct TiffIfd {
    uint32_t dir = 0;      // libtiff's directory number
    uint64_t at = 0;       // where it is in the file
    uint32_t nst = 0;      // NewSubfileType
    uint32_t oldType = 0;  // SubfileType (the old tag): 2 = reduced resolution
    uint32_t w = 0, h = 0;
    uint32_t tw = 0, th = 0;  // its tiles' size (0: strips)
    std::string nodata;    // GDAL_NODATA (tag 42113), as written
    bool Reduced() const { return (nst & 1u) || oldType == 2; }
    bool Mask() const { return (nst & 4u) != 0; }
};

// A page and what belongs to it: its overviews (largest first, as written) and the masks of each.
struct TiffLevel {
    uint32_t dir = 0, w = 0, h = 0;
    int32_t mask = -1;  // the IFD of its transparency mask
    // An overview made larger with nothing in it, up to whole tiles (slide scanners write them so): its directory's size,
    // of which w x h is the page's picture. 0: as large as that.
    uint32_t padW = 0, padH = 0;
    uint32_t DirW() const { return padW ? padW : w; }
    uint32_t DirH() const { return padH ? padH : h; }
};
struct TiffPage {
    TiffLevel full;
    std::vector<TiffLevel> overviews;
    std::string nodata;
};

// The IFD chain (empty: not a TIFF, or a chain that cannot be walked).
std::vector<TiffIfd> ScanTiffIfds(const TiffReadAt& read, uint64_t size);
std::vector<TiffPage> TiffPagesOf(const std::vector<TiffIfd>& ifds);
// Whether overview l is page p made smaller (the same shape to a pixel or two), not a picture of something else.
bool TiffLevelFits(const TiffPage& p, const TiffLevel& l);
// The smallest overview of p whose long side is at least side; null: none (the page itself is then the one to read).
const TiffLevel* TiffLevelFor(const TiffPage& p, uint32_t side);

// Parts of a TIFF file. Any thread, once opened.
class TiffParts {
public:
    // serial: read is not for several threads (a COM stream).
    bool Open(TiffReadAt read, uint64_t size, std::string& err, bool serial = false);
    const std::vector<TiffPage>& Pages() const { return pages_; }
    // The first directory's size and samples, the others not looked for (in place of Open).
    struct Shape { uint32_t w = 0, h = 0, spp = 1, bps = 1, sf = 1, photo = 1; };
    bool FirstShape(TiffReadAt read, uint64_t size, Shape& s);
    // Whether parts of level l can be cut out: false (why) for old-style JPEG, a directory without its sizes or offsets, a
    // compressed strip / tile of more than kMostChunk pixels (each part would decode all of it).
    static constexpr uint64_t kMostChunk = uint64_t(64) << 20;
    bool CanCut(const TiffLevel& l, std::string& why);
    // How level l is cut: a part starts at a multiple of alignX, alignY (0: its rows whole, x 0 and the full width) and
    // ends anywhere (tiles) or at the end of a strip.
    struct Grid {
        uint32_t alignX = 1, alignY = 1;
        bool rowsWhole = false;   // compressed strips: every part is as wide as the level
        bool stripEnds = false;   // ... and ends with a strip
    };
    bool GridOf(const TiffLevel& l, Grid& g);
    // The TIFF holding the part of l (of page p) under x, y, w, h, widened to its grid: x .. h are then the rectangle it
    // holds, turned no way (the orientation tag is left out). The level's mask comes with it.
    // asPage: for the level whole, as if it were the page: its orientation, its GeoTIFF keys and GDAL's metadata too.
    bool Cut(const TiffPage& p, const TiffLevel& l, uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h, Buffer& tiff, std::string& err,
             bool asPage = false);
    // The orientation tag of an IFD (1: none).
    int Orientation(uint32_t dir);
    // Its PhotometricInterpretation (0, 1: gray, 2: RGB, 3: palette, 5: inks, 6: YCbCr).
    uint32_t Photometric(uint32_t dir);
    // Whether two IFDs' samples become the same kind of pixels (depth, format, their number).
    bool SamplesAlike(uint32_t a, uint32_t b);

private:
    struct Entry {
        uint16_t tag = 0, type = 0;
        uint64_t count = 0;
        uint64_t at = 0;  // where its values are
    };
    struct Dir {
        std::vector<Entry> entries;
        uint32_t w = 0, h = 0, tw = 0, th = 0;  // strips: tw = w, th = rows a strip
        uint32_t spp = 1, bps = 1, sf = 1, photo = 1, comp = 1, fill = 1, planar = 1, orientation = 1;
        bool tiled = false;
        const Entry* offsets = nullptr;
        const Entry* counts = nullptr;
        // Uncompressed strips: rows (and parts of rows) taken straight, not strip by strip (YCbCr's hold two rows in one).
        bool Window() const { return !tiled && comp == 1 && fill == 1 && photo != 6; }
    };
    struct Piece;  // one directory of the small TIFF
    const Dir* Load(uint32_t dir, std::string& err);
    bool Numbers(const Entry& e, uint64_t first, size_t n, std::vector<uint64_t>& out) const;
    bool Plan(const Dir& d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Piece& out, std::string& err) const;

    TiffReadAt read_;
    uint64_t size_ = 0;
    bool le_ = true, big_ = false, serial_ = false;
    std::vector<TiffIfd> ifds_;
    std::vector<TiffPage> pages_;
    std::mutex m_;
    std::map<uint32_t, std::unique_ptr<Dir>> dirs_;  // under m_ (a Dir itself is not changed once there)
};

} // namespace deneb
