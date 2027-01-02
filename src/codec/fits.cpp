// FITS (Flexible Image Transport System), the astronomers' format. A file is a chain of HDUs: each an ASCII header
// of 80-character cards in blocks of 2880 bytes, ended by END, then its data (big-endian, padded to 2880 bytes).
//
// Deneb shows the image HDUs (the primary one, unless it holds random groups, and IMAGE extensions) with two axes
// or more. Every 2-D plane of them is a page, in the order of the file, except three planes in a row (NAXIS3 = 3),
// which are R, G and B. A tile-compressed image (fpack, .fz: a binary table with ZIMAGE = T) is an image HDU as well,
// its tiles unpacked into the layout an uncompressed one has (see "Tile-compressed images" below). Tables and random
// groups are passed over.
//
// Samples are physical values, BZERO + BSCALE * stored. Integers that stay integers between 0 and 65535 are kept as
// 8- or 16-bit samples (BITPIX 16 with BZERO 32768, the usual camera file, is a byte swap and a flipped top bit);
// any other kind, and every pixel set to BLANK (shown as undefined: NaN), makes float samples.
//
// Rows: the FITS convention draws the first row at the bottom (DS9, fv, Siril). Capture programs mostly write the
// top row first and say so in ROWORDER = 'TOP-DOWN', which is followed; with no ROWORDER, or BOTTOM-UP, the rows are
// turned over.
//
// Bayer frames (BAYERPAT, one-shot-colour cameras) are debayered. The pattern sits at the top left of the image in
// top-down order (the rows as stored, turned over only for ROWORDER = 'BOTTOM-UP'), moved by XBAYROFF / YBAYROFF:
// the one rule under which every image of Han Kleijn's reference set comes out right. A file that keeps the rows
// bottom-up without saying so has its greens on the other diagonal than BAYERPAT puts them; that is seen in the data
// and the pattern moved a row (the details say so).
//
// Point tags (Measure > Point tags, D) are kept in the file as a FITS REGION binary table (the ASC convention,
// ASC-FITS-REGION-1.2, which DS9, CIAO and astropy's regions read): an extension EXTNAME = 'REGION' after the HDUs,
// a row for each tag at its pixel coordinates in the FITS convention (X to the right, Y up the rows as stored,
// 1-based, the centre of the first pixel at 1, 1): a POINT, or a BOX of its centre and R, its full width and height
// (the column is there when there is a box); and each row's label in the extension's header as TEXTn (outside
// ASCII: \uXXXX). Deneb takes a REGION table as its tags only when it is the file's last HDU and holds nothing but
// points and boxes not turned (one it can write again in place); else, and for a .fits.gz, the tags are in the XMP
// sidecar.
#include "codec/bayer.h"
#include "codec/codec.h"
#include "util.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <limits>
#include <map>
#include <memory>
#include <mutex>

namespace deneb {

namespace {
constexpr size_t kBlock = 2880, kCard = 80;

struct Hdu {
    size_t header = 0;          // offset of the header
    size_t data = 0;            // offset of the data
    uint64_t dataBytes = 0;     // as the header says (the file may stop short of it)
    int bitpix = 0;
    std::vector<uint64_t> axes; // NAXIS1, NAXIS2, ...
    bool image = false;         // the primary HDU (not random groups) or an IMAGE extension
    bool groups = false;        // random groups (radio interferometry)
    bool tiled = false;         // ZIMAGE = T: a tile-compressed image in a binary table. bitpix and axes are then the
                                // image's (ZBITPIX, ZNAXISn), and image is true, when its header gives them
    uint64_t rowBytes = 0, rows = 0, heap = 0;  // a tiled image's table: bytes in a row, rows (a tile each), where its
                                                // heap starts in the data
    std::string xtension, extname, rowOrder, bayer;
    double bzero = 0, bscale = 1;
    int64_t xBayOff = 0, yBayOff = 0;
    bool hasBlank = false;
    int64_t blank = 0;
    std::vector<std::pair<std::string, std::string>> cards;  // every KEY = value card, value as CardValue gives it
};

std::string Trim(std::string s)
{
    const size_t b = s.find_first_not_of(' ');
    if (b == std::string::npos) return {};
    return s.substr(b, s.find_last_not_of(' ') - b + 1);
}

// The value field of a card (columns 11-80) as text: a string without its quotes ('' read as '), anything else up to
// the comment's slash, trimmed.
std::string CardValue(const char* c)
{
    std::string v(c + 10, kCard - 10);
    const size_t q = v.find_first_not_of(' ');
    if (q != std::string::npos && v[q] == '\'') {
        std::string s;
        for (size_t i = q + 1; i < v.size(); ++i) {
            if (v[i] == '\'') {
                if (i + 1 < v.size() && v[i + 1] == '\'') { s += '\''; ++i; continue; }
                break;
            }
            s += v[i];
        }
        while (!s.empty() && s.back() == ' ') s.pop_back();  // trailing spaces of a string are not significant
        return s;
    }
    const size_t slash = v.find('/');
    return Trim(slash == std::string::npos ? v : v.substr(0, slash));
}

bool ParseInt(const std::string& s, int64_t& out)
{
    if (s.empty()) return false;
    char* end = nullptr;
    const long long v = strtoll(s.c_str(), &end, 10);
    if (end == s.c_str()) return false;
    out = v;
    return true;
}

bool ParseReal(std::string s, double& out)
{
    if (s.empty()) return false;
    for (char& ch : s)
        if (ch == 'D' || ch == 'd') ch = 'E';  // Fortran's double-precision exponent
    char* end = nullptr;
    const double v = strtod(s.c_str(), &end);
    if (end == s.c_str() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

// Reads the header at off into h and moves off past it (to its data). False when the file ends before END.
bool ReadHeader(const uint8_t* d, size_t n, size_t& off, bool primary, Hdu& h, std::string& err)
{
    int64_t naxis = 0, pcount = 0, gcount = 1;
    int64_t zbitpix = 0, znaxis = -1, theap = -1;  // a tile-compressed image's
    std::vector<uint64_t> zaxes;
    bool ended = false;
    h.header = off;
    for (size_t p = off; !ended; p += kBlock) {
        if (p + kBlock > n) {
            err = "FITS: the file ends inside a header (truncated)";
            return false;
        }
        for (size_t i = 0; i < kBlock && !ended; i += kCard) {
            const char* c = reinterpret_cast<const char*>(d + p + i);
            const std::string key = Trim(std::string(c, 8));
            if (key == "END") { ended = true; off = p + kBlock; break; }
            if (c[8] != '=' || c[9] != ' ') continue;  // COMMENT, HISTORY, CONTINUE, HIERARCH, ...
            const std::string v = CardValue(c);
            h.cards.emplace_back(key, v);
            int64_t iv = 0;
            double rv = 0;
            if (key == "BITPIX" && ParseInt(v, iv)) h.bitpix = int(iv);
            else if (key == "NAXIS" && ParseInt(v, iv)) naxis = iv;
            else if (key.rfind("NAXIS", 0) == 0 && key.size() > 5 && ParseInt(v, iv)) {
                const long k = strtol(key.c_str() + 5, nullptr, 10);
                if (k >= 1 && k <= 999 && iv >= 0) {
                    if (h.axes.size() < size_t(k)) h.axes.resize(size_t(k), 0);
                    h.axes[size_t(k - 1)] = uint64_t(iv);
                }
            }
            else if (key == "PCOUNT" && ParseInt(v, iv)) pcount = iv;
            else if (key == "GCOUNT" && ParseInt(v, iv)) gcount = iv;
            else if (key == "GROUPS") h.groups = v == "T";
            else if (key == "XTENSION") h.xtension = v;
            else if (key == "EXTNAME") h.extname = v;
            else if (key == "ZIMAGE") h.tiled = v == "T";
            else if (key == "ZBITPIX" && ParseInt(v, iv)) zbitpix = iv;
            else if (key == "ZNAXIS" && ParseInt(v, iv)) znaxis = iv;
            else if (key.rfind("ZNAXIS", 0) == 0 && key.size() > 6 && ParseInt(v, iv)) {
                const long k = strtol(key.c_str() + 6, nullptr, 10);
                if (k >= 1 && k <= 999 && iv >= 0) {
                    if (zaxes.size() < size_t(k)) zaxes.resize(size_t(k), 0);
                    zaxes[size_t(k - 1)] = uint64_t(iv);
                }
            }
            else if (key == "THEAP" && ParseInt(v, iv)) theap = iv;
            else if (key == "BZERO" && ParseReal(v, rv)) h.bzero = rv;
            else if (key == "BSCALE" && ParseReal(v, rv)) h.bscale = rv;
            else if (key == "BLANK" && ParseInt(v, iv)) { h.hasBlank = true; h.blank = iv; }
            else if (key == "ROWORDER") h.rowOrder = v;
            else if (key == "BAYERPAT") h.bayer = v;
            else if (key == "XBAYROFF" && ParseInt(v, iv)) h.xBayOff = iv;
            else if (key == "YBAYROFF" && ParseInt(v, iv)) h.yBayOff = iv;
        }
    }
    if (naxis < 0 || naxis > 999) naxis = 0;
    h.axes.resize(size_t(naxis), 0);
    const int bytes = std::abs(h.bitpix) / 8;
    if (h.bitpix != 8 && h.bitpix != 16 && h.bitpix != 32 && h.bitpix != 64 && h.bitpix != -32 && h.bitpix != -64) {
        err = Format("FITS: BITPIX %d is not one the standard allows", h.bitpix);
        return false;
    }
    // Data: |BITPIX|/8 x GCOUNT x (PCOUNT + the product of the axes); random groups leave out NAXIS1 (0).
    uint64_t count = naxis ? 1 : 0;
    for (size_t k = (h.groups && naxis && h.axes[0] == 0) ? 1 : 0; k < h.axes.size(); ++k) {
        if (h.axes[k] && count > (uint64_t(1) << 50) / h.axes[k]) { err = "FITS: axes too large"; return false; }
        count *= h.axes[k];
    }
    if (naxis && !h.groups && h.axes[0] == 0) count = 0;
    if (pcount < 0 || gcount < 0) pcount = gcount = 0;
    h.dataBytes = uint64_t(bytes) * uint64_t(gcount) * (uint64_t(pcount) + count);
    h.data = off;
    h.image = primary ? !h.groups : h.xtension == "IMAGE";
    // A tile-compressed image: the walk past it goes by the table (dataBytes above), the rest of the reader by its image.
    const bool zbits = zbitpix == 8 || zbitpix == 16 || zbitpix == 32 || zbitpix == 64 || zbitpix == -32 || zbitpix == -64;
    if (h.tiled && h.xtension == "BINTABLE" && naxis == 2 && zbits && znaxis >= 1 && znaxis <= 999) {
        zaxes.resize(size_t(znaxis), 0);
        h.rowBytes = h.axes[0];
        h.rows = h.axes[1];
        h.heap = theap >= 0 ? uint64_t(theap) : h.rowBytes * h.rows;
        h.axes = std::move(zaxes);
        h.bitpix = int(zbitpix);
        h.image = true;
    }
    return true;
}

// Every HDU whose header can be read. err: why the walk stopped early (empty when the file ended cleanly).
std::vector<Hdu> ScanHdus(const uint8_t* d, size_t n, std::string& err)
{
    std::vector<Hdu> hdus;
    size_t off = 0;
    while (off + kBlock <= n) {
        const bool primary = hdus.empty();
        if (!primary && std::memcmp(d + off, "XTENSION", 8) != 0) break;  // special records or padding after the HDUs
        Hdu h;
        std::string e;
        if (!ReadHeader(d, n, off, primary, h, e)) {
            if (primary || err.empty()) err = e;
            break;
        }
        const uint64_t padded = (h.dataBytes + kBlock - 1) / kBlock * kBlock;
        hdus.push_back(std::move(h));
        if (padded > n - off) break;  // the last HDU's data runs to (or past) the end of the file
        off += size_t(padded);
    }
    return hdus;
}

struct Page {
    size_t hdu = 0;
    uint64_t plane = 0, planes = 1;  // the plane of a cube, and how many it has
    bool rgb = false;                // three planes: R, G, B
};

std::vector<Page> ListPages(const std::vector<Hdu>& hdus)
{
    std::vector<Page> pages;
    for (size_t i = 0; i < hdus.size(); ++i) {
        const Hdu& h = hdus[i];
        if (!h.image || h.axes.size() < 2 || !h.axes[0] || !h.axes[1]) continue;
        uint64_t planes = 1;
        for (size_t k = 2; k < h.axes.size(); ++k) planes *= h.axes[k];
        if (!planes) continue;
        if (planes == 3 && h.axes[2] == 3) { pages.push_back({i, 0, 1, true}); continue; }
        for (uint64_t p = 0; p < planes; ++p) pages.push_back({i, p, planes, false});
    }
    return pages;
}

// Stored sample k of a plane as a raw value (integers exact, floats as double).
template <int Bitpix> inline double Raw(const uint8_t* p, size_t k)
{
    if constexpr (Bitpix == 8) return p[k];
    else if constexpr (Bitpix == 16) return double(int16_t(ReadBE16(p + k * 2)));
    else if constexpr (Bitpix == 32) return double(int32_t(ReadBE32(p + k * 4)));
    else if constexpr (Bitpix == 64) return double(int64_t((uint64_t(ReadBE32(p + k * 8)) << 32) | ReadBE32(p + k * 8 + 4)));
    else if constexpr (Bitpix == -32) { uint32_t u = ReadBE32(p + k * 4); float f; std::memcpy(&f, &u, 4); return f; }
    else { uint64_t u = (uint64_t(ReadBE32(p + k * 8)) << 32) | ReadBE32(p + k * 8 + 4); double f; std::memcpy(&f, &u, 8); return f; }
}

template <int Bitpix> inline int64_t RawInt(const uint8_t* p, size_t k)
{
    if constexpr (Bitpix == 8) return p[k];
    else if constexpr (Bitpix == 16) return int16_t(ReadBE16(p + k * 2));
    else if constexpr (Bitpix == 32) return int32_t(ReadBE32(p + k * 4));
    else return int64_t((uint64_t(ReadBE32(p + k * 8)) << 32) | ReadBE32(p + k * 8 + 4));
}

struct Plan {
    const uint8_t* planes[3] = {};  // the plane of each colour channel (one for gray)
    uint32_t w = 0, h = 0, ch = 1;
    bool flip = true;               // output row y is stored row h - 1 - y
    double bzero = 0, bscale = 1;
    bool blank = false;             // integer pixels equal to `blankValue` are undefined
    int64_t blankValue = 0;
};

// The smallest and largest stored integer (BLANK left out), and whether BLANK is there at all.
template <int Bitpix> void IntRange(const Plan& pl, int64_t& lo, int64_t& hi, bool& blankSeen)
{
    std::mutex m;
    lo = std::numeric_limits<int64_t>::max();
    hi = std::numeric_limits<int64_t>::min();
    blankSeen = false;
    for (uint32_t c = 0; c < pl.ch; ++c)
        ParallelRange(pl.h, 64, [&](size_t y0, size_t y1) {
            int64_t a = std::numeric_limits<int64_t>::max(), b = std::numeric_limits<int64_t>::min();
            bool seen = false;
            for (size_t k = y0 * pl.w; k < y1 * pl.w; ++k) {
                const int64_t v = RawInt<Bitpix>(pl.planes[c], k);
                if (pl.blank && v == pl.blankValue) { seen = true; continue; }
                a = v < a ? v : a;
                b = v > b ? v : b;
            }
            std::lock_guard lk(m);
            lo = std::min(lo, a);
            hi = std::max(hi, b);
            blankSeen = blankSeen || seen;
        });
}

// Integer samples whose physical values (stored + offset) are all within the output type.
template <int Bitpix, typename T> void ToInt(const Plan& pl, int64_t offset, Image& out)
{
    const uint32_t oc = out.channels;
    const T full = std::numeric_limits<T>::max();
    ParallelRange(pl.h, 32, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const size_t src = (pl.flip ? pl.h - 1 - y : y) * size_t(pl.w);
            T* o = reinterpret_cast<T*>(out.Row(uint32_t(y)));
            if (oc == 1) {
                if constexpr (Bitpix == 16) {
                    if (offset == 32768) {  // the usual unsigned 16-bit file: swap the bytes, flip the top bit
                        const uint8_t* s = pl.planes[0] + src * 2;
                        for (uint32_t x = 0; x < pl.w; ++x) o[x] = T(((s[x * 2] << 8) | s[x * 2 + 1]) ^ 0x8000);
                        continue;
                    }
                }
                for (uint32_t x = 0; x < pl.w; ++x) o[x] = T(RawInt<Bitpix>(pl.planes[0], src + x) + offset);
                continue;
            }
            for (uint32_t x = 0; x < pl.w; ++x) {
                for (uint32_t c = 0; c < pl.ch; ++c) o[x * oc + c] = T(RawInt<Bitpix>(pl.planes[c], src + x) + offset);
                for (uint32_t c = pl.ch; c < oc; ++c) o[x * oc + c] = full;
            }
        }
    });
}

// Float samples: BZERO + BSCALE * stored, BLANK as NaN.
template <int Bitpix> void ToFloat(const Plan& pl, Image& out)
{
    const uint32_t oc = out.channels;
    const bool identity = pl.bzero == 0 && pl.bscale == 1;
    ParallelRange(pl.h, 32, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const size_t src = (pl.flip ? pl.h - 1 - y : y) * size_t(pl.w);
            float* o = reinterpret_cast<float*>(out.Row(uint32_t(y)));
            for (uint32_t x = 0; x < pl.w; ++x) {
                for (uint32_t c = 0; c < pl.ch; ++c) {
                    float v;
                    if constexpr (Bitpix > 0) {
                        const int64_t r = RawInt<Bitpix>(pl.planes[c], src + x);
                        v = pl.blank && r == pl.blankValue ? std::numeric_limits<float>::quiet_NaN()
                                                           : float(pl.bzero + pl.bscale * double(r));
                    } else {
                        const double r = Raw<Bitpix>(pl.planes[c], src + x);
                        v = float(identity ? r : pl.bzero + pl.bscale * r);
                    }
                    o[x * oc + c] = v;
                }
                for (uint32_t c = pl.ch; c < oc; ++c) o[x * oc + c] = 1.0f;
            }
        }
    });
}

// Decodes the plan's pixels into out; type: what kind of samples it got (for the details).
template <int Bitpix> void Convert(const Plan& pl, Image& out, std::string& type)
{
    const uint32_t srcCh = pl.ch == 3 ? 3 : 1;
    if constexpr (Bitpix > 0) {
        // Integers stay integers when BSCALE is 1, BZERO a whole number and no pixel is BLANK.
        const bool wholeOffset = pl.bscale == 1 && pl.bzero == std::floor(pl.bzero) && std::abs(pl.bzero) < 9.0e15;
        const int64_t offset = wholeOffset ? int64_t(pl.bzero) : 0;
        if (wholeOffset && !pl.blank && ((Bitpix == 8 && offset == 0) || (Bitpix == 16 && offset == 32768))) {
            const bool u8 = Bitpix == 8;
            out.Allocate(pl.w, pl.h, srcCh, u8 ? PixelType::U8 : PixelType::U16, u8 ? 8 : 16);
            if (u8) ToInt<Bitpix, uint8_t>(pl, offset, out);
            else ToInt<Bitpix, uint16_t>(pl, offset, out);
            type = u8 ? "8-bit" : "16-bit unsigned";
            return;
        }
        if (wholeOffset) {
            int64_t lo, hi;
            bool blankSeen;
            IntRange<Bitpix>(pl, lo, hi, blankSeen);
            if (!blankSeen && lo <= hi && lo + offset >= 0 && hi + offset <= 65535) {
                const bool u8 = Bitpix == 8 && hi + offset <= 255;
                out.Allocate(pl.w, pl.h, srcCh, u8 ? PixelType::U8 : PixelType::U16, u8 ? 8 : 16);
                if (u8) ToInt<Bitpix, uint8_t>(pl, offset, out);
                else ToInt<Bitpix, uint16_t>(pl, offset, out);
                type = u8 ? "8-bit" : "16-bit";
                return;
            }
        }
    }
    out.Allocate(pl.w, pl.h, srcCh, PixelType::F32, 32);
    ToFloat<Bitpix>(pl, out);
    type = "float";
}

std::string Number(double v)
{
    std::string s = Format("%.10g", v);
    return s;
}

// A one-channel plane of a Bayer frame: its pattern as shown, debayered unless bayer < 0 (img: the plane as shown,
// rows already turned over). Returns what the info panel's Bayer line says of it (empty: nothing).
std::string BayerFrame(const Hdu& h, const std::string& rows, int bayer, Image& img)
{
    const std::string filePat = BayerParse(h.bayer), picked = BayerName(bayer);
    const std::string pat = !picked.empty() ? picked : filePat;
    if (pat.empty()) {
        if (!h.bayer.empty()) return "BAYERPAT '" + h.bayer + "' (not a pattern Deneb knows)";
        // No BAYERPAT: a frame whose greens show (one diagonal alike, the other not) is said to look like one.
        return BayerGreens(img) ? "no BAYERPAT, but looks like a Bayer frame (View > Bayer pattern, Ctrl+Shift+B)" : "";
    }
    std::string why = !picked.empty() ? (filePat.empty() ? " (picked; no BAYERPAT)" : " (picked; BAYERPAT " + filePat + ")")
                                      : " (BAYERPAT)";
    if (h.xBayOff & 1) why += ", XBAYROFF " + std::to_string(h.xBayOff);
    if (h.yBayOff & 1) why += ", YBAYROFF " + std::to_string(h.yBayOff);
    // Shown: the rows as stored are turned over unless ROWORDER is TOP-DOWN; the pattern's rows are counted from the
    // first stored row then (no ROWORDER), from the last for BOTTOM-UP.
    const int dx = int(h.xBayOff & 1);
    const int dy = rows == "BOTTOM-UP" || rows == "TOP-DOWN" ? int(h.yBayOff & 1) : int((int64_t(img.height) - 1 + h.yBayOff) & 1);
    std::string shown = BayerShift(pat, dx, dy), filed = pat;
    const int greens = BayerGreens(img);
    const int expect = shown[0] == 'G' ? +1 : -1;
    if (greens == -expect) {
        if (picked.empty()) {
            shown = BayerShift(shown, 0, 1);
            filed = BayerShift(pat, 0, 1);
            why = ": BAYERPAT says " + pat + ", but its greens are on the other diagonal (rows bottom-up, not said?)";
        } else {
            why += ", though its greens look to be on the other diagonal";
        }
    }
    img.cfa = shown;
    std::string det = filed + why;
    if (bayer < 0) return det + ", not debayered";
    if (!Debayer(img, shown)) return det + ", too small to debayer";
    img.debayered = true;
    return det + ", debayered (bilinear)";
}

std::string Upper(std::string s)
{
    for (char& c : s) c = char(toupper(static_cast<unsigned char>(c)));
    return s;
}

// The value of a card of h (nullptr: none).
const std::string* Card(const Hdu& h, const std::string& key)
{
    for (const auto& [k, v] : h.cards)
        if (k == key) return &v;
    return nullptr;
}

inline uint64_t ReadBE64(const uint8_t* p) { return uint64_t(ReadBE32(p)) << 32 | ReadBE32(p + 4); }

// ---- Binary tables: their columns
// A column of a binary table: where it is in a row and what it holds (TFORMn: repeat count and type letter; P and Q,
// an array in the heap, have the type of its elements after them).
struct Column {
    size_t at = 0;
    uint64_t repeat = 1;
    char type = 0;
    char heap = 0;  // P / Q: the type of the array's elements
    double scale = 1, zero = 0;
    bool found = false;
};

// The bytes of TFORM's type letter, per element (X: bits, rounded up by the caller).
size_t ElementBytes(char t)
{
    switch (t) {
    case 'L': case 'B': case 'A': case 'X': return 1;
    case 'I': return 2;
    case 'J': case 'E': return 4;
    case 'K': case 'D': case 'C': case 'P': return 8;
    case 'M': case 'Q': return 16;
    default: return 0;
    }
}

double Element(const uint8_t* p, const Column& c, uint64_t i)
{
    uint64_t raw = 0;
    const size_t n = ElementBytes(c.type);
    p += c.at + n * i;
    for (size_t k = 0; k < n && k < 8; ++k) raw = raw << 8 | p[k];
    double v = 0;
    switch (c.type) {
    case 'B': v = double(uint8_t(raw)); break;
    case 'I': v = double(int16_t(uint16_t(raw))); break;
    case 'J': v = double(int32_t(uint32_t(raw))); break;
    case 'K': v = double(int64_t(raw)); break;
    case 'E': { const uint32_t u = uint32_t(raw); float f; std::memcpy(&f, &u, 4); v = f; break; }
    case 'D': std::memcpy(&v, &raw, 8); break;
    default: return std::nan("");
    }
    return c.zero + c.scale * v;
}

// The columns of table t by name (TTYPEn, upper case), and the bytes they make up in a row (UINT64_MAX: too many).
uint64_t ParseColumns(const Hdu& t, std::map<std::string, Column>& cols)
{
    std::map<int, std::string> names, forms;
    std::map<int, double> scales, zeros;
    for (const auto& [k, v] : t.cards) {
        const auto index = [&](const char* prefix) {
            const size_t len = strlen(prefix);
            return k.size() > len && k.compare(0, len, prefix) == 0 ? atoi(k.c_str() + len) : 0;
        };
        double rv = 0;
        if (int i = index("TTYPE")) names[i] = Upper(Trim(v));
        else if (int i2 = index("TFORM")) forms[i2] = Upper(Trim(v));
        else if (int i3 = index("TSCAL"); i3 && ParseReal(v, rv)) scales[i3] = rv;
        else if (int i4 = index("TZERO"); i4 && ParseReal(v, rv)) zeros[i4] = rv;
    }
    uint64_t at = 0;
    for (const auto& [i, form] : forms) {
        Column c;
        c.at = size_t(at);
        size_t k = 0;
        while (k < form.size() && isdigit(static_cast<unsigned char>(form[k]))) ++k;
        c.repeat = k ? strtoull(form.c_str(), nullptr, 10) : 1;
        c.type = k < form.size() ? form[k] : 0;
        if ((c.type == 'P' || c.type == 'Q') && k + 1 < form.size()) c.heap = form[k + 1];
        if (const auto s = scales.find(i); s != scales.end()) c.scale = s->second;
        if (const auto z = zeros.find(i); z != zeros.end()) c.zero = z->second;
        c.found = true;
        if (c.repeat > (uint64_t(1) << 40)) return UINT64_MAX;
        at += c.type == 'X' ? (c.repeat + 7) / 8 : c.repeat * ElementBytes(c.type);
        if (const auto nm = names.find(i); nm != names.end()) cols[nm->second] = c;
    }
    return at;
}

// ---- Tile-compressed images (the tiled image convention: FITS 4.0, section 10; fpack and astropy write them)
//
// The image is cut into tiles of ZTILEn pixels along axis n (by default a row each), the first axis fastest, and each
// tile is a row of the table. Its COMPRESSED_DATA holds the tile: RICE_1 (Rice codes of the differences between
// neighbouring pixels, in blocks), GZIP_1 (the big-endian pixels gzipped), GZIP_2 (the same with their bytes
// shuffled: every first byte, then every second, ...) or NOCOMPRESS. Floats are mostly quantized: stored as integers
// with a scale and a zero per tile (ZSCALE, ZZERO), less a dither taken from a fixed table of random numbers
// (SUBTRACTIVE_DITHER_1 and _2; ZDITHER0 says where in the table the first tile starts), ZBLANK marking undefined
// pixels (NaN). A tile that does not quantize is kept as it is, gzipped in GZIP_COMPRESSED_DATA or plain in
// UNCOMPRESSED_DATA, its COMPRESSED_DATA empty. The tiles of the planes asked for are unpacked into big-endian
// samples laid out as an uncompressed image's data is, and the rest of the reader takes those as it takes that.
constexpr int kRandoms = 10000;

// The dither's random numbers (FITS 4.0, 10.2.2): Park and Miller's generator from seed 1 (the 10000th seed is
// 1043618065).
const float* DitherRandoms()
{
    static const std::vector<float> r = [] {
        std::vector<float> v(kRandoms);
        double seed = 1;
        for (float& x : v) {
            const double t = 16807.0 * seed;
            seed = t - 2147483647.0 * double(int(t / 2147483647.0));
            x = float(seed / 2147483647.0);
        }
        return v;
    }();
    return r.data();
}

// The bits of a RICE_1 tile, first bit the top one of the first byte.
struct Bits {
    const uint8_t* p;
    const uint8_t* end;
    uint64_t buf = 0;  // the next bits, from the top; those below the n that are the stream's are 0
    int n = 0;
    void Fill()
    {
        while (n <= 56 && p < end) {
            buf |= uint64_t(*p++) << (56 - n);
            n += 8;
        }
    }
    bool Get(int k, uint32_t& v)  // k: 0 to 32
    {
        if (n < k) {
            Fill();
            if (n < k) return false;
        }
        if (k == 0) { v = 0; return true; }
        v = uint32_t(buf >> (64 - k));
        buf <<= k;
        n -= k;
        return true;
    }
    bool Zeros(uint32_t& z)  // the 0 bits before the next 1 (the 1 taken too)
    {
        z = 0;
        for (;;) {
            Fill();
            if (buf) {
                const int c = std::countl_zero(buf);
                z += uint32_t(c);
                buf = (buf << c) << 1;
                n -= c + 1;
                return true;
            }
            z += uint32_t(n);
            n = 0;
            if (p >= end || z > (1u << 26)) return false;
        }
    }
};

// RICE_1 (cfitsio's fits_rdecomp): n values of `bytes` bytes (1: unsigned; 2, 4: signed), in blocks of `block`.
// The first value is stored as it is; then each block has its code length, fs, in a few bits: below 0, every
// difference is 0; the largest, each difference is stored as it is; else each is a run of 0 bits (its top bits) and
// fs bits. A difference d is folded to keep small ones short: even d is d / 2, odd d is ~(d / 2).
bool RiceDecode(const uint8_t* c, size_t size, int bytes, uint64_t block, size_t n, int64_t* out)
{
    const int fsbits = bytes == 1 ? 3 : bytes == 2 ? 4 : 5, fsmax = bytes == 1 ? 6 : bytes == 2 ? 14 : 25;
    const int bbits = bytes * 8;
    if (size < size_t(bytes) || block == 0) return false;
    uint32_t last = 0;
    for (int k = 0; k < bytes; ++k) last = last << 8 | c[k];
    Bits b{c + bytes, c + size};
    const auto put = [&](size_t i) {
        out[i] = bytes == 1 ? int64_t(uint8_t(last)) : bytes == 2 ? int64_t(int16_t(uint16_t(last))) : int64_t(int32_t(last));
    };
    for (size_t i = 0; i < n;) {
        const size_t stop = size_t(std::min<uint64_t>(n, i + block));
        uint32_t f = 0;
        if (!b.Get(fsbits, f)) return false;
        const int fs = int(f) - 1;
        if (fs > fsmax) return false;
        if (fs < 0) {
            for (; i < stop; ++i) put(i);
        } else if (fs == fsmax) {
            for (; i < stop; ++i) {
                uint32_t d = 0;
                if (!b.Get(bbits, d)) return false;
                last += (d & 1) ? ~(d >> 1) : (d >> 1);
                put(i);
            }
        } else {
            for (; i < stop; ++i) {
                uint32_t z = 0, low = 0;
                if (!b.Zeros(z) || !b.Get(fs, low)) return false;
                const uint32_t d = z << fs | low;
                last += (d & 1) ? ~(d >> 1) : (d >> 1);
                put(i);
            }
        }
    }
    return true;
}

// n big-endian samples of `width` bytes (1: unsigned) into ints, or into reals when real and width is 4 or 8 (IEEE
// floats). Returns whether reals got them.
bool ReadSamples(const uint8_t* p, size_t n, size_t width, bool real, int64_t* ints, double* reals)
{
    switch (width) {
    case 1: for (size_t i = 0; i < n; ++i) ints[i] = p[i]; return false;
    case 2: for (size_t i = 0; i < n; ++i) ints[i] = int16_t(ReadBE16(p + i * 2)); return false;
    case 4:
        for (size_t i = 0; i < n; ++i) {
            const uint32_t u = ReadBE32(p + i * 4);
            if (real) { float f; std::memcpy(&f, &u, 4); reals[i] = f; }
            else ints[i] = int32_t(u);
        }
        return real;
    default:
        for (size_t i = 0; i < n; ++i) {
            const uint64_t u = ReadBE64(p + i * 8);
            if (real) { double f; std::memcpy(&f, &u, 8); reals[i] = f; }
            else ints[i] = int64_t(u);
        }
        return real;
    }
}

// A big-endian sample of BITPIX bitpix at o.
inline void PutSample(uint8_t* o, int bitpix, int64_t v)
{
    switch (bitpix) {
    case 8: o[0] = uint8_t(v); break;
    case 16: o[0] = uint8_t(v >> 8); o[1] = uint8_t(v); break;
    case 32: for (int k = 0; k < 4; ++k) o[k] = uint8_t(v >> (24 - 8 * k)); break;
    case 64: for (int k = 0; k < 8; ++k) o[k] = uint8_t(v >> (56 - 8 * k)); break;
    case -32: { const float f = float(v); uint32_t u; std::memcpy(&u, &f, 4); PutSample(o, 32, int64_t(u)); break; }
    default: { const double f = double(v); uint64_t u; std::memcpy(&u, &f, 8); PutSample(o, 64, int64_t(u)); break; }
    }
}

inline void PutSample(uint8_t* o, int bitpix, double v)
{
    if (bitpix == -32) { const float f = float(v); uint32_t u; std::memcpy(&u, &f, 4); PutSample(o, 32, int64_t(u)); }
    else if (bitpix == -64) { uint64_t u; std::memcpy(&u, &v, 8); PutSample(o, 64, int64_t(u)); }
    else PutSample(o, bitpix, std::isfinite(v) ? int64_t(std::llround(v)) : int64_t(0));
}

// Planes [plane0, plane0 + planes) of tiled image h, unpacked into out as the uncompressed data would hold them.
// how: the compression, for the details.
bool Untile(const uint8_t* d, size_t size, const Hdu& h, uint64_t plane0, uint32_t planes, std::unique_ptr<uint8_t[]>& out,
            std::string& how, std::string& err)
{
    std::string algo = Card(h, "ZCMPTYPE") ? Upper(Trim(*Card(h, "ZCMPTYPE"))) : "";
    if (algo == "RICE_ONE") algo = "RICE_1";
    if (algo != "RICE_1" && algo != "GZIP_1" && algo != "GZIP_2" && algo != "NOCOMPRESS") {
        err = algo.empty() ? "FITS: a tile-compressed image with no ZCMPTYPE"
                           : "FITS: " + algo + " tile compression; Deneb reads RICE_1, GZIP_1, GZIP_2 and NOCOMPRESS";
        return false;
    }
    int64_t block = 32, bytepix = 0;  // RICE_1's
    for (int i = 1; i < 1000; ++i) {
        const std::string* name = Card(h, "ZNAME" + std::to_string(i));
        if (!name) break;
        const std::string* value = Card(h, "ZVAL" + std::to_string(i));
        int64_t iv = 0;
        if (!value || !ParseInt(*value, iv)) continue;
        if (Upper(Trim(*name)) == "BLOCKSIZE") block = iv;
        else if (Upper(Trim(*name)) == "BYTEPIX") bytepix = iv;
    }

    // The table: its columns, rows and heap, all in the file.
    std::map<std::string, Column> cols;
    if (ParseColumns(h, cols) != h.rowBytes) {
        err = "FITS: the columns of the tile table do not make up its rows";
        return false;
    }
    const Column data = cols["COMPRESSED_DATA"], gzipped = cols["GZIP_COMPRESSED_DATA"], plain = cols["UNCOMPRESSED_DATA"];
    const Column zscaleCol = cols["ZSCALE"], zzeroCol = cols["ZZERO"], zblankCol = cols["ZBLANK"];
    if (!data.found || (data.type != 'P' && data.type != 'Q')) {
        err = "FITS: a tile-compressed image with no COMPRESSED_DATA column";
        return false;
    }
    if (h.data > size || h.rowBytes * h.rows > size - h.data || h.heap > h.dataBytes) {
        err = "FITS: the file stops before the tile table ends (truncated)";
        return false;
    }
    const uint8_t* table = d + h.data;
    const uint8_t* heap = d + h.data + std::min<uint64_t>(h.heap, size - h.data);
    const uint64_t heapBytes = std::min<uint64_t>(h.dataBytes, size - h.data) - std::min<uint64_t>(h.heap, size - h.data);

    // Floats: quantized when there is a scale (a column, or a keyword for every tile), with the dither ZQUANTIZ names.
    const bool real = h.bitpix < 0;
    double zscaleKey = 1, zzeroKey = 0;
    const bool zscaleKw = Card(h, "ZSCALE") && ParseReal(*Card(h, "ZSCALE"), zscaleKey);
    if (Card(h, "ZZERO")) ParseReal(*Card(h, "ZZERO"), zzeroKey);
    int dither = 0;  // NO_DITHER; SUBTRACTIVE_DITHER_1, _2
    std::string method = "NO_DITHER";
    if (const std::string* q = Card(h, "ZQUANTIZ")) {
        method = Upper(Trim(*q));
        dither = method == "SUBTRACTIVE_DITHER_1" ? 1 : method == "SUBTRACTIVE_DITHER_2" ? 2 : 0;
    }
    const bool quantized = real && (zscaleCol.found || zscaleKw) && method != "NONE";
    int64_t seed0 = 1;
    if (const std::string* s = Card(h, "ZDITHER0")) ParseInt(*s, seed0);
    // The quantized value of an undefined pixel: ZBLANK, a column or a keyword (else BLANK).
    int64_t blankKey = h.blank;
    const bool hasBlankKey = (Card(h, "ZBLANK") && ParseInt(*Card(h, "ZBLANK"), blankKey)) || h.hasBlank;

    // The tiles: their size along each axis, how many there are along it.
    const size_t nd = h.axes.size();
    std::vector<uint64_t> tile(nd), count(nd), stride(nd, 0);  // stride: of a plane index, along the axes past the second
    uint64_t tiles = 1;
    for (size_t k = 0; k < nd; ++k) {
        int64_t t = k == 0 ? int64_t(h.axes[0]) : 1;
        if (const std::string* s = Card(h, "ZTILE" + std::to_string(k + 1))) ParseInt(*s, t);
        if (t < 1 || h.axes[k] == 0) {
            err = Format("FITS: ZTILE%zu %lld is not a tile size", k + 1, (long long)t);
            return false;
        }
        tile[k] = std::min<uint64_t>(uint64_t(t), h.axes[k]);
        count[k] = (h.axes[k] + tile[k] - 1) / tile[k];
        if (count[k] > (uint64_t(1) << 40) / tiles) { err = "FITS: too many tiles"; return false; }
        tiles *= count[k];
        stride[k] = k < 2 ? 0 : k == 2 ? 1 : stride[k - 1] * h.axes[k - 1];
    }
    if (tiles != h.rows) {
        err = Format("FITS: %llu tiles, but the tile table has %llu rows", (unsigned long long)tiles, (unsigned long long)h.rows);
        return false;
    }
    const uint64_t W = h.axes[0], H = h.axes[1], B = uint64_t(std::abs(h.bitpix) / 8);
    out = std::make_unique_for_overwrite<uint8_t[]>(size_t(W * H * planes * B));
    uint8_t* const o = out.get();

    std::atomic<bool> failed{false};
    std::mutex m;
    const bool truncated = h.data + h.dataBytes > size;
    const auto fail = [&](uint64_t t, const char* what) {  // what: nullptr, the tile's data is not in the file
        std::lock_guard lk(m);
        if (failed.exchange(true)) return;
        err = what ? Format("FITS: tile %llu of %llu is damaged (%s)", (unsigned long long)t + 1, (unsigned long long)tiles, what)
            : truncated ? "FITS: the file stops before the image data ends (truncated)"
            : Format("FITS: tile %llu of %llu is damaged (its data is not in the heap)", (unsigned long long)t + 1, (unsigned long long)tiles);
    };
    // Row r's array in column c (P: 32-bit count and offset, Q: 64-bit), when it is in the heap.
    const auto arrayOf = [&](const Column& c, uint64_t r, const uint8_t*& p, uint64_t& bytes) {
        const uint8_t* at = table + r * h.rowBytes + c.at;
        const uint64_t n = c.type == 'P' ? ReadBE32(at) : ReadBE64(at);
        const uint64_t off = c.type == 'P' ? ReadBE32(at + 4) : ReadBE64(at + 8);
        const uint64_t eb = ElementBytes(c.heap);
        if (!eb || n > heapBytes / eb || off > heapBytes - n * eb) return false;
        p = heap + off;
        bytes = n * eb;
        return true;
    };
    const float* rnd = DitherRandoms();
    ParallelRange(size_t(tiles), 8, [&](size_t t0, size_t t1) {
        std::vector<uint64_t> s(nd), e(nd);
        std::vector<int64_t> ints;
        std::vector<double> reals;
        std::vector<uint8_t> raw, shuffled;
        for (uint64_t t = t0; t < t1 && !failed; ++t) {
            // Where the tile is; passed over when it has none of the planes asked for.
            uint64_t rest = t, n = 1, lo = 0, hi = 0;
            for (size_t k = 0; k < nd; ++k) {
                s[k] = rest % count[k] * tile[k];
                rest /= count[k];
                e[k] = std::min(tile[k], h.axes[k] - s[k]);
                n *= e[k];
                lo += s[k] * stride[k];
                hi += (s[k] + e[k] - 1) * stride[k];
            }
            if (hi < plane0 || lo >= plane0 + planes) continue;
            ints.resize(size_t(n));
            reals.resize(size_t(n));
            bool isReal = false;
            const uint8_t* p = nullptr;
            uint64_t bytes = 0;
            if (!arrayOf(data, t, p, bytes)) { fail(t, nullptr); return; }
            // Bytes that are the tile's samples, once unwrapped: their width is what they hold over n. shuffle: GZIP_2's
            // order (every sample's first byte, then every second byte, ...).
            const auto samples = [&](const uint8_t* q, uint64_t len, bool wantReal, bool shuffle) {
                const uint64_t width = len / n;
                if (width * n != len || (width != 1 && width != 2 && width != 4 && width != 8)) return false;
                if (shuffle && width > 1) {
                    shuffled.resize(size_t(len));
                    for (uint64_t i = 0; i < n; ++i)
                        for (uint64_t k = 0; k < width; ++k) shuffled[size_t(i * width + k)] = q[k * n + i];
                    q = shuffled.data();
                }
                isReal = ReadSamples(q, size_t(n), size_t(width), wantReal, ints.data(), reals.data());
                return true;
            };
            const auto inflate = [&](const uint8_t* q, uint64_t len, uint64_t& got) {
                raw.resize(size_t(n * 8));
                size_t g = 0;
                const bool ok = InflateInto(q, size_t(len), raw.data(), raw.size(), g);
                got = g;
                return ok;
            };
            if (bytes > 0) {
                if (algo == "RICE_1") {
                    const int64_t bp = bytepix ? bytepix : real ? 4 : int64_t(B);
                    if ((bp != 1 && bp != 2 && bp != 4) || !RiceDecode(p, size_t(bytes), int(bp), uint64_t(block), size_t(n), ints.data())) {
                        fail(t, "RICE_1");
                        return;
                    }
                } else if (algo == "NOCOMPRESS") {
                    if (!samples(p, bytes, real && !quantized, false)) { fail(t, "NOCOMPRESS"); return; }
                } else {
                    uint64_t got = 0;
                    if (!inflate(p, bytes, got) || !samples(raw.data(), got, real && !quantized, algo == "GZIP_2")) {
                        fail(t, algo.c_str());
                        return;
                    }
                }
                if (quantized && !isReal) {
                    // value = (q - random + 0.5) x scale + zero (dithered), q x scale + zero (not); ZBLANK: undefined.
                    const uint8_t* row = table + t * h.rowBytes;
                    const double scale = zscaleCol.found ? Element(row, zscaleCol, 0) : zscaleKey;
                    const double zero = zzeroCol.found ? Element(row, zzeroCol, 0) : zzeroKey;
                    const bool hasBlank = zblankCol.found || hasBlankKey;
                    const int64_t blank = zblankCol.found ? int64_t(Element(row, zblankCol, 0)) : blankKey;
                    int64_t seed = ((int64_t(t) + seed0 - 1) % kRandoms + kRandoms) % kRandoms;
                    int next = int(rnd[seed] * 500);
                    for (uint64_t i = 0; i < n; ++i) {
                        const int64_t q = ints[i];
                        double v;
                        if (hasBlank && q == blank) v = std::numeric_limits<double>::quiet_NaN();
                        else if (dither == 2 && q == -2147483646) v = 0.0;
                        else if (dither) v = (double(q) - rnd[next] + 0.5) * scale + zero;
                        else v = double(q) * scale + zero;
                        reals[i] = v;
                        if (dither && ++next == kRandoms) {
                            if (++seed == kRandoms) seed = 0;
                            next = int(rnd[seed] * 500);
                        }
                    }
                    isReal = true;
                }
            } else if (real && gzipped.found && arrayOf(gzipped, t, p, bytes) && bytes > 0) {
                uint64_t got = 0;  // a float tile that did not quantize, gzipped as it is
                if (!inflate(p, bytes, got) || !samples(raw.data(), got, true, false) || !isReal) {
                    fail(t, "GZIP_COMPRESSED_DATA");
                    return;
                }
            } else if (real && plain.found && arrayOf(plain, t, p, bytes) && bytes > 0) {
                const uint64_t eb = ElementBytes(plain.heap);  // stored as it is
                if (bytes != n * eb) { fail(t, "UNCOMPRESSED_DATA"); return; }
                isReal = ReadSamples(p, size_t(n), size_t(eb), plain.heap == 'E' || plain.heap == 'D', ints.data(), reals.data());
            } else {
                fail(t, "no data");
                return;
            }
            // Into place: runs of e[0] samples, one for each row of the tile.
            for (uint64_t j = 0; j < n / e[0]; ++j) {
                uint64_t r = j;
                const uint64_t y = s[1] + r % e[1];
                r /= e[1];
                uint64_t plane = 0;
                for (size_t k = 2; k < nd; ++k) {
                    plane += (s[k] + r % e[k]) * stride[k];
                    r /= e[k];
                }
                if (plane < plane0 || plane >= plane0 + planes) continue;
                uint8_t* at = o + (((plane - plane0) * H + y) * W + s[0]) * B;
                const uint64_t base = j * e[0];
                if (isReal)
                    for (uint64_t x = 0; x < e[0]; ++x) PutSample(at + x * B, h.bitpix, reals[base + x]);
                else
                    for (uint64_t x = 0; x < e[0]; ++x) PutSample(at + x * B, h.bitpix, ints[base + x]);
            }
        }
    });
    if (failed) return false;
    std::string dims = std::to_string(tile[0]);
    for (size_t k = 1; k < nd; ++k) dims += " x " + std::to_string(tile[k]);
    how = algo + " tiles of " + dims + (quantized ? ", quantized (" + method + ")" : real ? ", lossless" : "");
    return true;
}
} // namespace

bool DecodeFits(const uint8_t* data, size_t size, uint32_t page, int bayer, Image& out, std::string& err)
{
    std::string scanErr;
    const std::vector<Hdu> hdus = ScanHdus(data, size, scanErr);
    if (hdus.empty()) {
        err = !scanErr.empty() ? scanErr : size < kBlock ? "FITS: the file ends inside a header (truncated)" : "FITS: no header";
        return false;
    }
    const std::vector<Page> pages = ListPages(hdus);
    if (pages.empty()) {
        bool tiledBad = false, groups = false, tables = false;
        uint64_t line = 0;  // the values of a 1-D image
        for (const Hdu& h : hdus) {
            tiledBad = tiledBad || (h.tiled && !h.image);
            groups = groups || h.groups;
            tables = tables || (!h.tiled && (h.xtension == "TABLE" || h.xtension == "BINTABLE"));
            if (h.image && h.axes.size() == 1 && h.axes[0]) line = h.axes[0];
        }
        err = tiledBad ? "FITS: a tile-compressed image (fpack) whose ZBITPIX / ZNAXIS Deneb cannot follow"
            : groups ? "FITS: random groups (radio interferometry data), no image"
            : !scanErr.empty() ? scanErr
            : line ? Format("FITS: a 1-D image (%llu values), no 2-D one to show", (unsigned long long)line)
            : Format("FITS: no 2-D image in its %zu HDU%s%s", hdus.size(), hdus.size() == 1 ? "" : "s",
                tables ? " (tables)" : "");
        return false;
    }
    if (page >= pages.size()) {
        err = Format("FITS: no page %u (the file has %zu)", page + 1, pages.size());
        return false;
    }
    const Page& pg = pages[page];
    const Hdu& h = hdus[pg.hdu];
    const uint64_t w = h.axes[0], hgt = h.axes[1];
    if (w > 1u << 20 || hgt > 1u << 20 || w * hgt > (uint64_t(1) << 31)) {
        err = Format("FITS: %llu x %llu is too large", (unsigned long long)w, (unsigned long long)hgt);
        return false;
    }
    const uint32_t ch = pg.rgb ? 3 : 1;
    const uint64_t planeBytes = w * hgt * uint64_t(std::abs(h.bitpix) / 8);
    const uint8_t* first = nullptr;
    std::unique_ptr<uint8_t[]> unpacked;  // a tiled image's planes
    std::string tiles;
    if (h.tiled) {
        if (!Untile(data, size, h, pg.plane, ch, unpacked, tiles, err)) return false;
        first = unpacked.get();
    } else {
        if (h.data + planeBytes * pg.plane + planeBytes * ch > size) {
            err = "FITS: the file stops before the image data ends (truncated)";
            return false;
        }
        first = data + h.data + planeBytes * pg.plane;
    }
    Plan pl;
    pl.w = uint32_t(w);
    pl.h = uint32_t(hgt);
    pl.ch = ch;
    for (uint32_t c = 0; c < ch; ++c) pl.planes[c] = first + planeBytes * c;
    std::string rows = h.rowOrder;
    for (char& c : rows) c = char(toupper(static_cast<unsigned char>(c)));
    pl.flip = rows != "TOP-DOWN";
    pl.bzero = h.bzero;
    pl.bscale = h.bscale;
    pl.blank = h.hasBlank && h.bitpix > 0;
    pl.blankValue = h.blank;
    if (h.tiled && h.bitpix > 0 && !pl.blank)  // an integer image's undefined value may be given as ZBLANK instead
        if (const std::string* z = Card(h, "ZBLANK")) pl.blank = ParseInt(*z, pl.blankValue);
    std::string type;
    switch (h.bitpix) {
    case 8: Convert<8>(pl, out, type); break;
    case 16: Convert<16>(pl, out, type); break;
    case 32: Convert<32>(pl, out, type); break;
    case 64: Convert<64>(pl, out, type); break;
    case -32: Convert<-32>(pl, out, type); break;
    default: Convert<-64>(pl, out, type); break;
    }
    unpacked.reset();  // let go before the debayer below

    out.format = "FITS";
    out.decoder = "Deneb";
    std::string det = Format("BITPIX %d", h.bitpix);
    if (h.tiled) det += ", tile-compressed: " + tiles;
    if (h.bscale != 1) det += ", BSCALE " + Number(h.bscale);
    if (h.bzero != 0) det += ", BZERO " + Number(h.bzero);
    if (pl.blank) det += ", BLANK " + std::to_string(pl.blankValue);
    det += " -> " + type;
    if (pg.rgb) det += ", RGB planes";
    if (pages.size() > 1) det += Format(", page %u/%zu", page + 1, pages.size());
    if (pg.hdu > 0 || !h.extname.empty())
        det += Format(", HDU %zu", pg.hdu) + (h.extname.empty() ? "" : " " + h.extname);
    if (pg.planes > 1) det += Format(", plane %llu/%llu", (unsigned long long)pg.plane + 1, (unsigned long long)pg.planes);
    det += pl.flip ? (rows.empty() ? ", rows bottom-up" : ", rows bottom-up (ROWORDER)") : ", rows top-down (ROWORDER)";
    if (!pg.rgb) out.bayerInfo = BayerFrame(h, rows, bayer, out);
    out.details = det;
    out.page = page;
    out.pageCount = pages.size() > 1 ? uint32_t(std::min<size_t>(pages.size(), 0xFFFFFFFFu)) : 0;
    return true;
}

uint64_t FitsDecodedBytes(const uint8_t* data, size_t size)
{
    if (size < kBlock || std::memcmp(data, "SIMPLE  =", 9) != 0) return 0;
    std::string err;
    const std::vector<Hdu> hdus = ScanHdus(data, size, err);
    const std::vector<Page> pages = ListPages(hdus);
    if (pages.empty()) return 0;
    const Hdu& h = hdus[pages[0].hdu];
    const uint64_t bytes = h.bitpix == 8 ? 1 : h.bitpix == 16 ? 2 : 4;
    // A Bayer frame is debayered (unless the raw one is asked for: the larger is assumed).
    return h.axes[0] * h.axes[1] * (pages[0].rgb || !h.bayer.empty() ? 4 : 1) * bytes;
}

// ---- The header for the info panel
namespace {

std::wstring Widen(const std::string& s)
{
    std::wstring w;
    w.reserve(s.size());
    for (unsigned char c : s) w += c < 0x80 ? wchar_t(c) : L'?';  // header text is ASCII
    return w;
}

std::wstring Fmt(const wchar_t* f, double v)
{
    wchar_t buf[64];
    swprintf(buf, 64, f, v);
    return buf;
}

// The cards of the page's HDU, then those of the primary header (an extension's image keeps its observation there).
struct Cards {
    const Hdu* own = nullptr;
    const Hdu* primary = nullptr;
    const std::string* Find(const char* key) const
    {
        for (const Hdu* h : {own, primary})
            if (h)
                for (const auto& [k, v] : h->cards)
                    if (k == key && !v.empty()) return &v;
        return nullptr;
    }
    std::string Text(std::initializer_list<const char*> keys) const
    {
        for (const char* k : keys)
            if (const std::string* v = Find(k)) return *v;
        return {};
    }
    bool Real(std::initializer_list<const char*> keys, double& out) const
    {
        for (const char* k : keys)
            if (const std::string* v = Find(k); v && ParseReal(*v, out)) return true;
        return false;
    }
};

// "05 41 06.000", "05:41:06", "-02 27 30.0" or a plain number: the value in units of its first field (hours or
// degrees). False for anything else.
bool Sexagesimal(const std::string& text, double& out)
{
    std::string s = Trim(text);
    if (s.empty()) return false;
    const bool negative = s[0] == '-';
    if (s[0] == '-' || s[0] == '+') s.erase(0, 1);
    for (char& c : s)
        if (c == ':' || c == 'h' || c == 'm' || c == 'd' || c == '\'' || c == '"') c = ' ';
    double part[3] = {0, 0, 0};
    int n = 0;
    const char* p = s.c_str();
    while (n < 3) {
        char* end = nullptr;
        const double v = strtod(p, &end);
        if (end == p) break;
        part[n++] = v;
        p = end;
    }
    if (n == 0 || !std::isfinite(part[0])) return false;
    out = part[0] + part[1] / 60 + part[2] / 3600;
    if (negative) out = -out;
    return true;
}

std::wstring Hms(double hours)
{
    hours = std::fmod(std::fmod(hours, 24.0) + 24.0, 24.0);
    const double secs = std::round(hours * 36000) / 10;  // to 0.1 s
    const int h = int(secs / 3600) % 24, m = int(std::fmod(secs, 3600) / 60);
    wchar_t buf[48];
    swprintf(buf, 48, L"%dh %02dm %04.1fs", h, m, std::fmod(secs, 60.0));
    return buf;
}

std::wstring Dms(double deg)
{
    const bool negative = deg < 0;
    const double secs = std::round(std::fabs(deg) * 3600);
    wchar_t buf[48];
    swprintf(buf, 48, L"%lc%d\u00B0 %02d\u2032 %02d\u2033", negative ? L'\u2212' : L'+', int(secs / 3600), int(std::fmod(secs, 3600) / 60),
             int(std::fmod(secs, 60.0)));
    return buf;
}

// "2020-04-13T11:30:54.123" -> "2020-04-13 11:30:54"; the old form "13/04/97" (DD/MM/YY, 19YY) -> "1997-04-13". time:
// TIME-OBS or the like, taken when the date has none and it reads as hh:mm[:ss].
std::string NoZone(std::string s)  // "30/04/97 GMT" -> "30/04/97": the dates are UTC
{
    s = Trim(s);
    for (const char* z : {" GMT", " UTC", " UT"}) {
        const size_t n = strlen(z);
        if (s.size() > n && s.compare(s.size() - n, n, z) == 0) return Trim(s.substr(0, s.size() - n));
    }
    return s;
}

std::wstring DateTime(std::string d, const std::string& time)
{
    d = NoZone(d);
    int dd = 0, mm = 0, yy = 0;
    char tail = 0;
    if (sscanf_s(d.c_str(), "%d/%d/%d%c", &dd, &mm, &yy, &tail, 1) == 3 && yy >= 0 && yy < 100 && mm >= 1 && mm <= 12 && dd >= 1 &&
        dd <= 31) {
        char buf[16];
        snprintf(buf, sizeof buf, "%04d-%02d-%02d", 1900 + yy, mm, dd);
        d = buf;
    }
    const std::string t = NoZone(time);
    if (d.find('T') == std::string::npos && t.size() >= 5 && t[2] == ':') d += "T" + t;
    const size_t dot = d.find('.');
    if (dot != std::string::npos && dot > d.find('T')) d.erase(dot);
    for (char& c : d)
        if (c == 'T') c = ' ';
    return Widen(d);
}

std::wstring Join(std::initializer_list<std::wstring> parts)
{
    std::wstring out;
    for (const std::wstring& p : parts)
        if (!p.empty()) out += (out.empty() ? L"" : L", ") + p;
    return out;
}

} // namespace

std::vector<ExifLine> DescribeFits(const uint8_t* data, size_t size, uint32_t page)
{
    std::vector<ExifLine> out;
    std::string err;
    const std::vector<Hdu> hdus = ScanHdus(data, size, err);
    if (hdus.empty()) return out;
    const std::vector<Page> pages = ListPages(hdus);
    Cards c;
    c.primary = &hdus[0];
    c.own = page < pages.size() ? &hdus[pages[page].hdu] : &hdus[0];
    const auto add = [&](const wchar_t* label, const std::wstring& value) {
        if (!value.empty()) out.push_back({label, value});
    };
    double v = 0, w = 0;

    add(L"Object", Widen(c.Text({"OBJECT"})));
    add(L"Frame", Widen(c.Text({"IMAGETYP", "FRAMETYP"})));
    {
        std::wstring exposure;
        if (c.Real({"EXPTIME", "EXPOSURE"}, v)) exposure = Fmt(L"%g s", v);
        std::wstring gain;
        if (c.Real({"ISOSPEED", "ISO"}, v)) gain = Fmt(L"ISO %g", v);
        else if (c.Real({"GAIN"}, v)) gain = Fmt(L"gain %g", v);
        std::wstring offset;
        if (c.Real({"OFFSET", "BLKLEVEL"}, v)) offset = Fmt(L"offset %g", v);
        add(L"Exposure", Join({exposure, gain, offset}));
    }
    add(L"Filter", Widen(c.Text({"FILTER", "FILTER1"})));
    add(L"Camera", Widen(c.Text({"INSTRUME", "CAMERA"})));
    {
        std::wstring temp;
        if (c.Real({"CCD-TEMP", "CCD_TEMP", "SENSTEMP"}, v)) {
            temp = Fmt(L"%.1f \u00B0C", v);
            if (c.Real({"SET-TEMP", "SET_TEMP"}, w)) temp += Fmt(L" (set %.1f)", w);
        }
        std::wstring pixel;
        if (c.Real({"XPIXSZ", "PIXSIZE1", "PIXSIZE"}, v)) {
            pixel = Fmt(L"%g", v);
            if (c.Real({"YPIXSZ", "PIXSIZE2"}, w) && w != v) pixel += Fmt(L" \u00D7 %g", w);
            pixel += L" \u00B5m pixels";
        }
        std::wstring bin;
        if (c.Real({"XBINNING", "BINNING"}, v)) {
            if (!c.Real({"YBINNING"}, w)) w = v;
            if (v != 1 || w != 1) bin = Fmt(L"bin %g", v) + Fmt(L"\u00D7%g", w);
        }
        add(L"Sensor", Join({temp, pixel, bin}));
    }
    {
        std::wstring optics;
        double focal = 0, aperture = 0, ratio = 0;
        if (c.Real({"FOCALLEN", "FOCAL"}, focal) && focal > 0) optics = Fmt(L"%g mm", focal);
        if (c.Real({"FOCRATIO"}, ratio) && ratio > 0) optics += Fmt(L" f/%.3g", ratio);
        else if (focal > 0 && c.Real({"APTDIA", "APERTURE"}, aperture) && aperture > 0) optics += Fmt(L" f/%.3g", focal / aperture);
        add(L"Telescope", Join({Widen(c.Text({"TELESCOP", "TELESCOPE"})), optics}));
    }
    {
        // Where the telescope pointed: the object's coordinates as text, else RA / DEC in degrees (N.I.N.A., SGP).
        double ra = 0, dec = 0;
        bool have = false;
        const std::string ras = c.Text({"OBJCTRA"}), decs = c.Text({"OBJCTDEC"});
        if (!ras.empty() && !decs.empty() && Sexagesimal(ras, ra) && Sexagesimal(decs, dec)) have = true;
        else if (c.Real({"RA"}, ra) && c.Real({"DEC"}, dec)) { ra /= 15; have = true; }
        if (have) add(L"Pointing", L"RA " + Hms(ra) + L"  Dec " + Dms(dec));
    }
    {
        // A plate solution (WCS): its projection and the sky per pixel, from CD, or CDELT (with PC).
        const std::string ctype = c.Text({"CTYPE1"});
        if (ctype.rfind("RA--", 0) == 0 || ctype.rfind("GLON", 0) == 0 || ctype.rfind("ELON", 0) == 0) {
            double a = 0, b = 0, cc = 0, d = 0, scale = 0;
            if (c.Real({"CD1_1"}, a) && c.Real({"CD2_2"}, d)) {
                c.Real({"CD1_2"}, b);
                c.Real({"CD2_1"}, cc);
                scale = std::sqrt(std::fabs(a * d - b * cc));
            } else if (c.Real({"CDELT1"}, a) && c.Real({"CDELT2"}, d)) {
                double p11 = 1, p12 = 0, p21 = 0, p22 = 1;
                c.Real({"PC1_1"}, p11);
                c.Real({"PC1_2"}, p12);
                c.Real({"PC2_1"}, p21);
                c.Real({"PC2_2"}, p22);
                scale = std::sqrt(std::fabs(a * d * (p11 * p22 - p12 * p21)));
            }
            std::wstring proj = Widen(ctype.size() > 5 ? Trim(ctype.substr(5)) : ctype);
            std::wstring solved = proj.empty() ? L"WCS" : proj + L" projection";
            if (scale > 0) solved += scale * 3600 >= 1000 ? Fmt(L", %.3g\u00B0/px", scale) : Fmt(L", %.4g\u2033/px", scale * 3600);
            double ra = 0, dec = 0;
            if (ctype.rfind("RA--", 0) == 0 && c.Real({"CRVAL1"}, ra) && c.Real({"CRVAL2"}, dec))
                solved += L", reference RA " + Hms(ra / 15) + L"  Dec " + Dms(dec);
            add(L"WCS", solved);
        }
    }
    {
        const std::string date = c.Text({"DATE-OBS", "DATE_OBS"});
        if (!date.empty()) {
            std::wstring taken = DateTime(date, c.Text({"TIME-OBS", "UTSTART", "UT"})) + L" UTC";
            const std::string local = c.Text({"DATE-LOC"});
            if (!local.empty()) taken += L"  (local " + DateTime(local, {}) + L")";
            add(L"Taken", taken);
        }
    }
    {
        double lat = 0, lon = 0, elev = 0;
        const std::string la = c.Text({"SITELAT", "OBSLAT", "LAT-OBS"}), lo = c.Text({"SITELONG", "OBSLONG", "LONG-OBS"});
        if (!la.empty() && !lo.empty() && Sexagesimal(la, lat) && Sexagesimal(lo, lon)) {
            std::wstring site = Fmt(L"%.4f\u00B0", lat) + Fmt(L", %.4f\u00B0", lon);
            if (c.Real({"SITEELEV", "OBSELEV", "ALT-OBS"}, elev)) site += Fmt(L", %g m", elev);
            add(L"Site", site);
        }
    }
    {
        std::wstring stack;
        if (c.Real({"NCOMBINE", "STACKCNT", "NSUBS"}, v) && v > 1) stack = Fmt(L"%g frames", v);
        if (!stack.empty() && c.Real({"LIVETIME", "TOTALEXP"}, w) && w > 0)
            stack += w >= 3600 ? Fmt(L", %.2g h", w / 3600) : w >= 60 ? Fmt(L", %.3g min", w / 60) : Fmt(L", %g s", w);
        add(L"Stack", stack);
    }
    {
        std::wstring focus;
        if (c.Real({"FOCPOS", "FOCUSPOS"}, v)) {
            focus = Fmt(L"%g", v);
            if (c.Real({"FOCTEMP", "FOCUSTEM"}, w)) focus += Fmt(L" at %.1f \u00B0C", w);
        }
        add(L"Focus", focus);
    }
    add(L"Observer", Widen(c.Text({"OBSERVER", "AUTHOR"})));
    {
        const std::string made = c.Text({"SWCREATE", "PROGRAM", "CREATOR", "SOFTWARE"}), changed = c.Text({"SWMODIFY"});
        std::wstring sw = Widen(made);
        if (!changed.empty() && changed != made) sw += (sw.empty() ? L"" : L", ") + std::wstring(L"modified by ") + Widen(changed);
        add(L"Software", sw);
    }
    return out;
}

// ---- Point tags: a REGION binary table (the file's comment at the top says what it holds)
namespace {

// A label as a FITS string (ASCII only): \uXXXX for each UTF-16 unit outside printable ASCII, \\ for a backslash.
std::string EncodeLabel(const std::wstring& label)
{
    std::string s;
    for (const wchar_t c : label) {
        if (c == L'\\') s += "\\\\";
        else if (c >= 32 && c <= 126) s += char(c);
        else s += Format("\\u%04X", unsigned(c));
    }
    return s;
}

std::wstring DecodeLabel(const std::string& s)
{
    std::wstring w;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == '\\') { w += L'\\'; ++i; continue; }
        if (s[i] == '\\' && i + 5 < s.size() + 0 && s[i + 1] == 'u') {
            char* end = nullptr;
            const std::string hex = s.substr(i + 2, 4);
            const unsigned long u = strtoul(hex.c_str(), &end, 16);
            if (end == hex.c_str() + 4) { w += wchar_t(u); i += 5; continue; }
        }
        w += wchar_t(static_cast<unsigned char>(s[i]) < 0x80 ? s[i] : '?');
    }
    return w;
}

// The REGION table Deneb takes as its tags (see the top of the file), and the page they are of.
struct Region {
    size_t hdu = SIZE_MAX;      // the REGION extension (SIZE_MAX: none)
    bool usable = false;        // the last HDU, points and upright boxes only: Deneb's to read and write
    std::vector<FitsTag> tags;  // normalised to the first page as shown
};

// The first page's size and whether its rows are shown turned over (FITS's bottom-up convention).
bool FirstPage(const std::vector<Hdu>& hdus, uint32_t& w, uint32_t& h, bool& flip)
{
    const std::vector<Page> pages = ListPages(hdus);
    if (pages.empty()) return false;
    const Hdu& p = hdus[pages[0].hdu];
    if (p.axes[0] > 0xFFFFFFFFu || p.axes[1] > 0xFFFFFFFFu) return false;
    w = uint32_t(p.axes[0]);
    h = uint32_t(p.axes[1]);
    flip = Upper(p.rowOrder) != "TOP-DOWN";
    return true;
}

Region FindRegion(const uint8_t* d, size_t n, const std::vector<Hdu>& hdus, uint32_t w, uint32_t h, bool flip)
{
    Region r;
    for (size_t i = 1; i < hdus.size() && r.hdu == SIZE_MAX; ++i)
        if (hdus[i].xtension == "BINTABLE" && Upper(hdus[i].extname) == "REGION") r.hdu = i;
    if (r.hdu == SIZE_MAX || r.hdu + 1 != hdus.size()) return r;
    const Hdu& t = hdus[r.hdu];
    if (t.axes.size() != 2 || t.data + t.dataBytes > n) return r;
    const uint64_t rowBytes = t.axes[0], rows = t.axes[1];
    // The columns: SHAPE, and X and Y (or POS, a pair), by name in any case.
    std::map<std::string, Column> cols;
    if (ParseColumns(t, cols) != rowBytes) return r;  // the columns do not make up a row: not a table Deneb understands
    const Column shape = cols["SHAPE"];
    Column x = cols["X"], y = cols["Y"];
    uint64_t yIndex = 0;
    if (!x.found || !y.found) {
        x = y = cols["POS"];
        yIndex = 1;
        if (!x.found || x.repeat < 2) return r;
    }
    for (const Column* c : {&x, &y})
        if (c->type != 'B' && c->type != 'I' && c->type != 'J' && c->type != 'K' && c->type != 'E' && c->type != 'D') return r;
    if (shape.found && shape.type != 'A') return r;
    const auto number = [](const Column& c) { return c.type == 'B' || c.type == 'I' || c.type == 'J' || c.type == 'K' || c.type == 'E' || c.type == 'D'; };
    const Column size = cols["R"], turn = cols["ROTANG"];
    // The labels: TEXTn, continued over CONTINUE cards (a string ending in '&'), from the header's own cards.
    std::map<uint64_t, std::string> texts;
    for (size_t p = t.header; p + kCard <= t.data; p += kCard) {
        const char* c = reinterpret_cast<const char*>(d + p);
        const std::string key = Trim(std::string(c, 8));
        if (key == "END") break;
        if (key.size() <= 4 || key.compare(0, 4, "TEXT") || c[8] != '=' || !isdigit(static_cast<unsigned char>(key[4]))) continue;
        std::string v = CardValue(c);
        for (size_t q = p + kCard; !v.empty() && v.back() == '&' && q + kCard <= t.data; q += kCard) {
            const char* cc = reinterpret_cast<const char*>(d + q);
            if (std::memcmp(cc, "CONTINUE", 8) != 0) break;
            v.pop_back();
            v += CardValue(cc);
        }
        texts[strtoull(key.c_str() + 4, nullptr, 10)] = v;
    }
    const uint8_t* rowsAt = d + t.data;
    for (uint64_t i = 0; i < rows; ++i) {
        const uint8_t* row = rowsAt + i * rowBytes;
        std::string s = shape.found ? Upper(Trim(std::string(reinterpret_cast<const char*>(row + shape.at), size_t(shape.repeat)).c_str())) : "POINT";
        const bool box = s == "BOX" && size.found && number(size) && size.repeat >= 2 &&
                         (!turn.found || (number(turn) && turn.repeat >= 1 && !(std::abs(Element(row, turn, 0)) > 1e-9)));
        if (s != "POINT" && !box) return {r.hdu, false, {}};  // other shapes, or an excluded point (!POINT): not Deneb's to rewrite
        const double fx = Element(row, x, 0), fy = Element(row, y, yIndex);
        if (!std::isfinite(fx) || !std::isfinite(fy)) continue;
        FitsTag tag;
        tag.x = std::clamp((fx - 0.5) / w, 0.0, 1.0);
        const double down = (fy - 0.5) / h;  // up the rows as stored
        tag.y = std::clamp(flip ? 1 - down : down, 0.0, 1.0);
        if (box) {
            tag.w = Element(row, size, 0) / w;
            tag.h = Element(row, size, 1) / h;
            if (!(tag.w > 0) || !(tag.h > 0) || !std::isfinite(tag.w) || !std::isfinite(tag.h)) return {r.hdu, false, {}};
        }
        if (const auto it = texts.find(i + 1); it != texts.end()) tag.label = DecodeLabel(it->second);
        r.tags.push_back(std::move(tag));
    }
    r.usable = true;
    return r;
}

// ---- writing it
std::string CardOf(const std::string& key, const std::string& value, const std::string& comment = {})
{
    std::string c = key;
    c.resize(8, ' ');
    c += "= " + value;
    if (!comment.empty() && c.size() + 3 < kCard) c += " / " + comment;
    c.resize(kCard, ' ');
    return c;
}

std::string Fixed(const std::string& v) { return std::string(v.size() < 20 ? 20 - v.size() : 0, ' ') + v; }  // to column 30
std::string Quoted(const std::string& s)
{
    std::string q = "'";
    for (const char c : s) q += c == '\'' ? "''" : std::string(1, c);
    while (q.size() < 9) q += ' ';  // at least 8 characters
    return q + "'";
}

// key = 'text' (a comment when it fits), continued over CONTINUE cards when it is longer than a card holds (FITS
// 4.0, 4.2.1.2: each part but the last ends in '&').
void StringCards(std::string& hdr, const std::string& key, const std::string& text, const std::string& comment)
{
    if (Quoted(text).size() <= 70) {
        hdr += CardOf(key, Quoted(text), comment);
        return;
    }
    std::vector<std::string> parts(1);
    size_t doubled = 0;
    for (const char c : text) {
        const size_t add = c == '\'' ? 2 : 1;
        if (doubled + add > 67) {
            parts.emplace_back();
            doubled = 0;
        }
        parts.back() += c;
        doubled += add;
    }
    for (size_t i = 0; i < parts.size(); ++i) {
        const std::string v = Quoted(parts[i] + (i + 1 < parts.size() ? "&" : ""));
        if (i == 0) hdr += CardOf(key, v);
        else {
            std::string c = "CONTINUE  " + v;
            c.resize(kCard, ' ');
            hdr += c;
        }
    }
}

void CommentCards(std::string& hdr, const std::string& text)
{
    size_t p = 0;
    while (p < text.size()) {
        size_t n = std::min<size_t>(72, text.size() - p);
        if (p + n < text.size()) {
            const size_t space = text.rfind(' ', p + n);
            if (space != std::string::npos && space > p) n = space - p;
        }
        std::string c = "COMMENT " + text.substr(p, n);
        c.resize(kCard, ' ');
        hdr += c;
        p += n;
        while (p < text.size() && text[p] == ' ') ++p;
    }
}

void PutBE64(std::string& s, double v)
{
    uint64_t u;
    std::memcpy(&u, &v, 8);
    for (int k = 7; k >= 0; --k) s += char(uint8_t(u >> (8 * k)));
}

// The REGION extension holding tags (as the top of the file says), padded to whole blocks.
std::string RegionHdu(const std::vector<FitsTag>& tags, uint32_t w, uint32_t h, bool flip, size_t imageHdu)
{
    const bool boxes = std::any_of(tags.begin(), tags.end(), [](const FitsTag& t) { return t.w > 0; });
    std::string hdr;
    hdr += CardOf("XTENSION", Quoted("BINTABLE"), "binary table extension");
    hdr += CardOf("BITPIX", Fixed("8"), "8-bit bytes");
    hdr += CardOf("NAXIS", Fixed("2"), "a table");
    hdr += CardOf("NAXIS1", Fixed(boxes ? "40" : "24"), "bytes in a row");
    hdr += CardOf("NAXIS2", Fixed(std::to_string(tags.size())), "rows: tags");
    hdr += CardOf("PCOUNT", Fixed("0"), "no heap");
    hdr += CardOf("GCOUNT", Fixed("1"), "one group");
    hdr += CardOf("TFIELDS", Fixed(boxes ? "4" : "3"), "columns in a row");
    hdr += CardOf("TTYPE1", Quoted("SHAPE"), "region shape");
    hdr += CardOf("TFORM1", Quoted("8A"));
    hdr += CardOf("TTYPE2", Quoted("X"), "pixel coordinate: 1 is the first column's centre");
    hdr += CardOf("TFORM2", Quoted("1D"));
    hdr += CardOf("TUNIT2", Quoted("pix"));
    hdr += CardOf("TTYPE3", Quoted("Y"), "pixel coordinate: 1 is the first row's centre");
    hdr += CardOf("TFORM3", Quoted("1D"));
    hdr += CardOf("TUNIT3", Quoted("pix"));
    if (boxes) {
        hdr += CardOf("TTYPE4", Quoted("R"), "a BOX's full width and height (0: a POINT)");
        hdr += CardOf("TFORM4", Quoted("2D"));
        hdr += CardOf("TUNIT4", Quoted("pix"));
    }
    hdr += CardOf("EXTNAME", Quoted("REGION"), "name of this HDU");
    hdr += CardOf("HDUNAME", Quoted("REGION"));
    hdr += CardOf("HDUCLASS", Quoted("ASC"));
    hdr += CardOf("HDUCLAS1", Quoted("REGION"));
    hdr += CardOf("HDUCLAS2", Quoted("STANDARD"));
    hdr += CardOf("HDUVERS", Quoted("1.2.0"));
    hdr += CardOf("HDUDOC", Quoted("ASC-FITS-REGION-1.2: Rots, McDowell: FITS REGION Binary Table Design"));
    hdr += CardOf("CONTENT", Quoted("REGION"));
    hdr += CardOf("CREATOR", Quoted("Deneb " DENEB_VERSION), "the program that wrote this HDU");
    CommentCards(hdr, Format("Point tags of the image in HDU %zu (%u x %u), one row each, put by Deneb (Measure > Point "
                             "tags). X, Y: FITS pixel coordinates%s. TEXTn: the label of row n (\\uXXXX: a UTF-16 code unit "
                             "outside ASCII, \\\\: a backslash).",
                             imageHdu + 1, w, h, boxes ? " (a BOX's centre)" : ""));
    for (size_t i = 0; i < tags.size(); ++i)
        if (!tags[i].label.empty()) StringCards(hdr, Format("TEXT%zu", i + 1), EncodeLabel(tags[i].label), Format("label of row %zu", i + 1));
    std::string end = "END";
    end.resize(kCard, ' ');
    hdr += end;
    hdr.resize((hdr.size() + kBlock - 1) / kBlock * kBlock, ' ');
    std::string data;
    for (const FitsTag& t : tags) {
        data += t.w > 0 ? "BOX     " : "POINT   ";
        PutBE64(data, std::clamp(t.x, 0.0, 1.0) * w + 0.5);
        const double down = flip ? 1 - std::clamp(t.y, 0.0, 1.0) : std::clamp(t.y, 0.0, 1.0);
        PutBE64(data, down * h + 0.5);
        if (boxes) {
            PutBE64(data, t.w * w);
            PutBE64(data, t.h * h);
        }
    }
    data.resize((data.size() + kBlock - 1) / kBlock * kBlock, '\0');
    return hdr + data;
}

// Cuts the file at `cut` and appends tail; patch: bytes to write at patchAt as well (empty: none).
bool CutAndAppend(const std::wstring& path, uint64_t cut, const std::string& tail, uint64_t patchAt, const std::string& patch,
                  std::string& err)
{
    const HANDLE f = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        err = GetLastError() == ERROR_ACCESS_DENIED ? "the file is read-only" : "the file is in use";
        return false;
    }
    LARGE_INTEGER pos;
    pos.QuadPart = LONGLONG(cut);
    // Shortened first (refused while the file is mapped somewhere): nothing has changed when that fails.
    bool ok = SetFilePointerEx(f, pos, nullptr, FILE_BEGIN) && SetEndOfFile(f);
    if (!ok) err = "the file is in use";
    DWORD wrote = 0;
    if (ok && !tail.empty()) {
        ok = WriteFile(f, tail.data(), DWORD(tail.size()), &wrote, nullptr) && wrote == tail.size();
        if (!ok) err = "cannot write the file";
    }
    if (ok && !patch.empty()) {
        pos.QuadPart = LONGLONG(patchAt);
        ok = SetFilePointerEx(f, pos, nullptr, FILE_BEGIN) && WriteFile(f, patch.data(), DWORD(patch.size()), &wrote, nullptr) &&
             wrote == patch.size();
        if (!ok) err = "cannot write the file";
    }
    CloseHandle(f);
    return ok;
}

} // namespace

bool ReadFitsTags(const uint8_t* data, size_t size, std::vector<FitsTag>& tags, uint32_t& w, uint32_t& h)
{
    tags.clear();
    w = h = 0;
    if (size < kBlock || std::memcmp(data, "SIMPLE  =", 9) != 0) return false;
    std::string err;
    const std::vector<Hdu> hdus = ScanHdus(data, size, err);
    bool flip = true;
    if (!FirstPage(hdus, w, h, flip)) return false;
    Region r = FindRegion(data, size, hdus, w, h, flip);
    if (!r.usable) return false;
    tags = std::move(r.tags);
    return true;
}

FitsTagsWrite WriteFitsTags(const std::wstring& path, const std::vector<FitsTag>& tags, uint32_t& w, uint32_t& h, std::string& err)
{
    w = h = 0;
    uint64_t cut = 0, patchAt = 0;
    std::string tail, patch;
    bool hadRegion = false;
    {
        MappedFile f(path);
        if (!f.data) {
            err = "cannot open the file";
            return FitsTagsWrite::Failed;
        }
        if (f.size < kBlock || std::memcmp(f.data, "SIMPLE  =", 9) != 0) return FitsTagsWrite::Sidecar;  // a .fits.gz, ...
        std::string scanErr;
        const std::vector<Hdu> hdus = ScanHdus(f.data, f.size, scanErr);
        bool flip = true;
        if (!scanErr.empty() || !FirstPage(hdus, w, h, flip)) return FitsTagsWrite::Sidecar;
        // The HDUs must be the whole file (no special records after them), the last one's data all there.
        const Hdu& last = hdus.back();
        const uint64_t end = last.data + (last.dataBytes + kBlock - 1) / kBlock * kBlock;
        if (last.data + last.dataBytes > f.size || f.size > end) return FitsTagsWrite::Sidecar;
        const Region r = FindRegion(f.data, f.size, hdus, w, h, flip);
        if (r.hdu != SIZE_MAX && !r.usable) return FitsTagsWrite::Sidecar;  // someone else's regions: left as they are
        hadRegion = r.hdu != SIZE_MAX;
        if (hadRegion && r.tags == tags) return FitsTagsWrite::Written;    // nothing to change
        if (!hadRegion && tags.empty()) return FitsTagsWrite::Written;
        const size_t image = ListPages(hdus)[0].hdu;
        if (hadRegion) cut = hdus[r.hdu].header;
        else {
            cut = f.size;
            tail.assign(size_t(end - f.size), '\0');  // the last data's padding, when the file stops without it
        }
        if (!tags.empty()) tail += RegionHdu(tags, w, h, flip, image);
        // EXTEND = F says there are no extensions: T now (the keyword is optional, so one that is missing stays so).
        for (size_t p = 0; p + kCard <= hdus[0].data; p += kCard) {
            const char* c = reinterpret_cast<const char*>(f.data + p);
            if (std::memcmp(c, "END     ", 8) == 0) break;
            if (std::memcmp(c, "EXTEND  =", 9) == 0) {
                if (!tags.empty() && CardValue(c) == "F") {
                    patch = CardOf("EXTEND", Fixed("T"), "the file may have extensions");
                    patchAt = p;
                }
                break;
            }
        }
    }
    if (CutAndAppend(path, cut, tail, patchAt, patch, err)) return FitsTagsWrite::Written;
    if (err == "the file is read-only") return hadRegion ? FitsTagsWrite::Failed : FitsTagsWrite::Sidecar;
    // In use (mapped by a reader): written again whole, through a copy put in its place.
    std::string e2;
    const bool ok = WriteFileSafely(path, e2, [&](const std::wstring& tmp) {
        return CopyFileW(path.c_str(), tmp.c_str(), FALSE) && CutAndAppend(tmp, cut, tail, patchAt, patch, e2);
    });
    if (!ok) err += e2.empty() ? "" : " (" + e2 + ")";
    return ok ? FitsTagsWrite::Written : FitsTagsWrite::Failed;
}

} // namespace deneb
