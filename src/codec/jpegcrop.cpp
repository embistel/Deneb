// Lossless JPEG crop: the DCT coefficients of the region are copied into a new JPEG by TurboJPEG's transform
// (tj3Transform, as jpegtran -crop), never decoded to pixels or quantised again. Every marker of the source
// (EXIF, ICC, XMP, comments) is kept but the Multi-Picture Format index (APP2 "MPF"), whose images after the JPEG
// the crop does not carry; in the EXIF block the thumbnail of the uncropped image is unlinked and the pixel
// dimensions are set to the crop's.
//
// Also here: the ICC profile and EXIF of a JPEG for Save as PNG / TIFF (JpegSourceMeta, PatchExifForSave).
//
// The rectangle is given in pixels of the image as Deneb shows it, EXIF orientation applied (as DecodeJpeg
// returns it). It is mapped to the stored (coded) image, whose left and top edges must fall on the iMCU grid
// (8 or 16 px, by chroma subsampling): they move out to it, so the crop holds at least the region asked for.
// The orientation tag is kept, so the crop shows the same way as the region did; a view turned or flipped on top of
// it is written into the tag (SetJpegOrientation), so the file shows that way and its blocks still are not touched.
#include "codec/codec.h"
#include "util.h"

#include <turbojpeg.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace deneb {

namespace {
// The TIFF structure in the first APP1 "Exif" segment: [start, start + size) of the file. The marker walk is the
// one ExifOrientation in jpeg.cpp does, so both agree on which segment (and so which orientation) counts.
bool FindExifTiff(const uint8_t* d, size_t n, size_t& start, size_t& size)
{
    size_t p = 2;
    while (p + 4 <= n && d[p] == 0xFF) {
        const uint8_t m = d[p + 1];
        if (m == 0xDA || m == 0xD9) break;
        const uint16_t len = ReadBE16(d + p + 2);
        if (m == 0xE1 && len >= 16 && p + 2 + len <= n && !std::memcmp(d + p + 4, "Exif\0\0", 6)) {
            start = p + 10;
            size = size_t(len) - 8;
            return true;
        }
        p += 2 + size_t(len);
    }
    return false;
}

// Reads and patches values of a TIFF structure in place (its byte order from the header).
struct TiffView {
    uint8_t* t;
    size_t n;
    bool le;
    uint16_t R16(size_t o) const { return le ? ReadLE16(t + o) : ReadBE16(t + o); }
    uint32_t R32(size_t o) const { return le ? ReadLE32(t + o) : ReadBE32(t + o); }
    void W16(size_t o, uint16_t v) const
    {
        t[o + (le ? 0 : 1)] = uint8_t(v);
        t[o + (le ? 1 : 0)] = uint8_t(v >> 8);
    }
    void W32(size_t o, uint32_t v) const
    {
        for (int i = 0; i < 4; ++i) t[o + (le ? i : 3 - i)] = uint8_t(v >> (8 * i));
    }
    // Offset of the 12-byte entry with this tag in the IFD at ifd; 0 when absent.
    size_t Find(size_t ifd, uint16_t tag) const
    {
        if (ifd + 2 > n) return 0;
        const uint16_t count = R16(ifd);
        for (uint16_t i = 0; i < count; ++i) {
            const size_t e = ifd + 2 + size_t(i) * 12;
            if (e + 12 > n) break;
            if (R16(e) == tag) return e;
        }
        return 0;
    }
};

// EXIF orientation (1..8, 1 when absent), as jpeg.cpp reads it.
int Orientation(const uint8_t* d, size_t n)
{
    size_t start = 0, size = 0;
    if (!FindExifTiff(d, n, start, size)) return 1;
    const TiffView tv{const_cast<uint8_t*>(d) + start, size, d[start] == 'I'};
    const uint32_t ifd = tv.R32(4);
    if (ifd + 2 > size) return 1;
    const size_t e = tv.Find(ifd, 0x0112);
    if (!e) return 1;
    const int o = tv.R16(e + 8);
    return o >= 1 && o <= 8 ? o : 1;
}

// An EXIF TIFF structure of t[0, n): IFD1 (the thumbnail of the whole image) unlinked from IFD0, PixelXDimension /
// PixelYDimension (which describe the stored image) set to w x h, and with resetOrientation the orientation set to
// 1. Everything else stays as it was. False when t is not a TIFF structure.
bool PatchExifTiff(uint8_t* t, size_t n, uint32_t w, uint32_t h, bool resetOrientation)
{
    if (n < 8 || !((t[0] == 'I' && t[1] == 'I') || (t[0] == 'M' && t[1] == 'M'))) return false;
    const TiffView tv{t, n, t[0] == 'I'};
    if (tv.R16(2) != 42) return false;
    const uint32_t ifd0 = tv.R32(4);
    if (ifd0 + 2 > n) return false;
    const size_t next = ifd0 + 2 + size_t(tv.R16(ifd0)) * 12;
    if (next + 4 <= n) tv.W32(next, 0);
    if (resetOrientation)
        if (const size_t e = tv.Find(ifd0, 0x0112); e && tv.R16(e + 2) == 3 && tv.R32(e + 4) == 1) tv.W16(e + 8, 1);
    const size_t exifPtr = tv.Find(ifd0, 0x8769);
    if (!exifPtr) return true;
    const uint32_t exif = tv.R32(exifPtr + 8);
    const struct { uint16_t tag; uint32_t v; } dims[] = {{0xA002, w}, {0xA003, h}};
    for (const auto& dim : dims) {
        const size_t e = tv.Find(exif, dim.tag);
        if (!e || tv.R32(e + 4) != 1) continue;
        const uint16_t type = tv.R16(e + 2);
        if (type == 4) tv.W32(e + 8, dim.v);                                  // LONG
        else if (type == 3 && dim.v <= 0xFFFF) tv.W16(e + 8, uint16_t(dim.v));  // SHORT: the field's first two bytes
    }
    return true;
}

// The crop's EXIF (in its APP1 segment): see PatchExifTiff; the orientation is kept.
void PatchExif(uint8_t* d, size_t n, uint32_t storedW, uint32_t storedH)
{
    size_t start = 0, size = 0;
    if (FindExifTiff(d, n, start, size)) PatchExifTiff(d + start, size, storedW, storedH, false);
}

// The EXIF orientation tag of a JPEG set to o. IFD0 with the tag: its value, in place. IFD0 without it: IFD0 written
// again at the end of the TIFF structure with the tag added in its place by number, and the header pointed at it
// (offsets in the structure count from its start, so nothing else moves; the old IFD0 stays there, unused). No
// EXIF: an APP1 "Exif" segment holding only the tag, after SOI (after the JFIF APP0, which comes first).
bool SetJpegOrientation(Buffer& jpeg, int o, std::string& err)
{
    const uint8_t* d = jpeg.data();
    const size_t n = jpeg.size();
    size_t start = 0, size = 0;
    if (FindExifTiff(d, n, start, size)) {
        uint8_t* t = jpeg.data() + start;
        if (size < 8 || !((t[0] == 'I' && t[1] == 'I') || (t[0] == 'M' && t[1] == 'M'))) {
            err = "the JPEG's EXIF is not readable: its orientation tag cannot be set";
            return false;
        }
        const TiffView tv{t, size, t[0] == 'I'};
        const uint32_t ifd0 = tv.R32(4);
        if (tv.R16(2) != 42 || ifd0 + 2 > size || ifd0 + 2 + size_t(tv.R16(ifd0)) * 12 + 4 > size) {
            err = "the JPEG's EXIF is not readable: its orientation tag cannot be set";
            return false;
        }
        const auto entry = [&](const TiffView& v, size_t e) {
            v.W16(e, 0x0112);
            v.W16(e + 2, 3);  // SHORT
            v.W32(e + 4, 1);
            v.W32(e + 8, 0);
            v.W16(e + 8, uint16_t(o));
        };
        if (const size_t e = tv.Find(ifd0, 0x0112)) {
            entry(tv, e);
            return true;
        }
        const uint16_t count = tv.R16(ifd0);
        const size_t pad = size & 1, at = size + pad;  // IFDs start on a word
        const size_t grown = pad + 2 + (size_t(count) + 1) * 12 + 4;
        const size_t lenAt = start - 8;  // the segment's length field: FF E1, length, "Exif\0\0", the TIFF structure
        const size_t len = size_t(ReadBE16(d + lenAt)) + grown;
        if (count == 0xFFFF || len > 0xFFFF) {
            err = "the JPEG's EXIF has no room left for an orientation tag";
            return false;
        }
        Buffer out(n + grown);
        uint8_t* q = out.data();
        std::memcpy(q, d, start + size);
        std::memcpy(q + start + size + grown, d + start + size, n - start - size);
        q[lenAt] = uint8_t(len >> 8);
        q[lenAt + 1] = uint8_t(len);
        uint8_t* nt = q + start;
        if (pad) nt[size] = 0;
        const TiffView nv{nt, size + grown, tv.le};
        nv.W16(at, uint16_t(count + 1));
        size_t w = at + 2;
        bool placed = false;
        for (uint16_t i = 0; i < count; ++i) {
            const size_t e = ifd0 + 2 + size_t(i) * 12;
            if (!placed && tv.R16(e) > 0x0112) {
                entry(nv, w);
                w += 12;
                placed = true;
            }
            std::memcpy(nt + w, t + e, 12);
            w += 12;
        }
        if (!placed) {
            entry(nv, w);
            w += 12;
        }
        std::memcpy(nt + w, t + ifd0 + 2 + size_t(count) * 12, 4);  // the next IFD (the thumbnail's), as it was
        nv.W32(4, uint32_t(at));
        jpeg = std::move(out);
        return true;
    }
    size_t at = 2;
    if (n >= 6 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF && d[3] == 0xE0 && 4 + size_t(ReadBE16(d + 4)) <= n)
        at = 4 + size_t(ReadBE16(d + 4));
    uint8_t seg[36] = {0xFF, 0xE1, 0x00, 0x22, 'E', 'x', 'i', 'f', 0, 0,  // length 34
                       'I', 'I', 0x2A, 0x00, 0x08, 0, 0, 0,               // TIFF header, IFD0 at 8
                       0x01, 0x00,                                         // one entry:
                       0x12, 0x01, 0x03, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0,  // orientation, SHORT, 1, the value
                       0, 0, 0, 0};                                        // no next IFD
    seg[28] = uint8_t(o);
    Buffer out(n + sizeof(seg));
    std::memcpy(out.data(), d, at);
    std::memcpy(out.data() + at, seg, sizeof(seg));
    std::memcpy(out.data() + at + sizeof(seg), d + at, n - at);
    jpeg = std::move(out);
    return true;
}

// The crop without its APP2 "MPF" segments. The Multi-Picture Format index points at the images a phone appends
// after the JPEG (an HDR gain map, a depth map, a second picture), which the crop does not carry: readers that
// follow it would look past the end of the file.
void DropMpf(Buffer& jpeg)
{
    const uint8_t* d = jpeg.data();
    const size_t n = jpeg.size();
    size_t p = 2, cut = 0;
    Buffer out(n);
    std::memcpy(out.data(), d, 2);
    size_t o = 2;
    while (p + 4 <= n && d[p] == 0xFF) {
        const uint8_t m = d[p + 1];
        if (m == 0xDA || m == 0xD9) break;
        const size_t seg = 2 + size_t(ReadBE16(d + p + 2));
        if (p + seg > n) break;
        if (m == 0xE2 && seg >= 8 && !std::memcmp(d + p + 4, "MPF\0", 4)) {
            cut += seg;
        } else {
            std::memcpy(out.data() + o, d + p, seg);
            o += seg;
        }
        p += seg;
    }
    if (!cut) return;
    std::memcpy(out.data() + o, d + p, n - p);
    out.Resize(n - cut);
    jpeg = std::move(out);
}

// The restart interval (DRI) of the first scan, in MCUs; 0 without restart markers.
uint32_t RestartInterval(const uint8_t* d, size_t n)
{
    size_t p = 2;
    while (p + 4 <= n && d[p] == 0xFF) {
        const uint8_t m = d[p + 1];
        if (m == 0xDA || m == 0xD9) break;
        const uint16_t len = ReadBE16(d + p + 2);
        if (m == 0xDD && len == 4 && p + 6 <= n) return ReadBE16(d + p + 4);
        p += 2 + size_t(len);
    }
    return 0;
}

// Displayed (x, y) -> stored, and back, for EXIF orientation o of a stored w x h image (as ApplyOrientation).
void ToStored(int o, uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint32_t& sx, uint32_t& sy)
{
    switch (o) {
    case 2: sx = w - 1 - x; sy = y; break;
    case 3: sx = w - 1 - x; sy = h - 1 - y; break;
    case 4: sx = x; sy = h - 1 - y; break;
    case 5: sx = y; sy = x; break;
    case 6: sx = y; sy = h - 1 - x; break;
    case 7: sx = w - 1 - y; sy = h - 1 - x; break;
    case 8: sx = w - 1 - y; sy = x; break;
    default: sx = x; sy = y; break;
    }
}

void ToDisplayed(int o, uint32_t w, uint32_t h, uint32_t sx, uint32_t sy, uint32_t& x, uint32_t& y)
{
    switch (o) {
    case 2: x = w - 1 - sx; y = sy; break;
    case 3: x = w - 1 - sx; y = h - 1 - sy; break;
    case 4: x = sx; y = h - 1 - sy; break;
    case 5: x = sy; y = sx; break;
    case 6: x = h - 1 - sy; y = sx; break;
    case 7: x = h - 1 - sy; y = w - 1 - sx; break;
    case 8: x = sy; y = w - 1 - sx; break;
    default: x = sx; y = sy; break;
    }
}

// A half-open rectangle mapped through a corner mapping.
template <class Map>
void MapRect(Map map, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t& ox0, uint32_t& oy0, uint32_t& ox1, uint32_t& oy1)
{
    uint32_t ax = 0, ay = 0, bx = 0, by = 0;
    map(x0, y0, ax, ay);
    map(x1 - 1, y1 - 1, bx, by);
    ox0 = std::min(ax, bx);
    oy0 = std::min(ay, by);
    ox1 = std::max(ax, bx) + 1;
    oy1 = std::max(ay, by) + 1;
}

// ---------------------------------------------------------------------------------------------- on many threads
// The crop of a baseline JPEG (a single scan of every component, 8-bit, Huffman coded) is made here rather than by
// TurboJPEG's transform, which decodes the coefficients of the whole image into memory on one thread and codes the
// crop again on one thread: half a minute and gigabytes for a gigapixel. Here the scan's data is decoded MCU row by
// MCU row on every thread, each stretch from a restart marker (any restart interval starts a stretch that decodes on
// its own) or, in a scan without them, from where one walk through the data found the stretch to start. The
// region's blocks are coded again in two passes: the symbols they need are counted, optimal Huffman tables made of
// the counts (as TurboJPEG does with optimize), and the blocks coded with those. The crop has restart markers by MCU
// rows (the source's interval when it was whole rows, else every row), so its stretches are coded on their own too,
// and decode on their own in Deneb. The coefficients are the source's: nothing is quantised again. Anything in the
// data that is not as it should be (a code no table has, a marker out of place, bytes left over before one) makes it
// give up, and TurboJPEG makes the crop as before (and says what it found).

constexpr int kFastBits = 9;

struct HuffSpec {        // a table as DHT gives it: how many codes of each length, the values in code order
    uint8_t counts[16] = {};
    uint8_t values[256] = {};
    int n = 0;
    bool defined = false;
};

struct HuffDecode {
    uint16_t fast[1 << kFastBits];  // (length << 8) | value of the code the next kFastBits bits start with; 0: longer
    int32_t maxcode[17];            // the largest code of each length (-1: none)
    int32_t offset[17];             // a code's value is values[code + offset[length]]
    uint8_t values[256];
};

struct HuffEncode {
    uint32_t code[256];
    uint8_t size[256];              // 0: the value has no code
};

bool MakeDecode(const HuffSpec& s, HuffDecode& t)
{
    std::memset(t.fast, 0, sizeof(t.fast));
    int code = 0, k = 0;
    for (int len = 1; len <= 16; ++len) {
        t.offset[len] = k - code;
        const int n = s.counts[len - 1];
        for (int i = 0; i < n; ++i, ++k, ++code)
            if (len <= kFastBits)
                for (int j = 0, shift = kFastBits - len; j < (1 << shift); ++j) t.fast[(code << shift) | j] = uint16_t((len << 8) | s.values[k]);
        t.maxcode[len] = n ? code - 1 : -1;
        if (code >= (1 << len)) return false;  // more codes than fit, or one of all ones (libjpeg refuses both)
        code <<= 1;
    }
    std::memcpy(t.values, s.values, sizeof(t.values));
    return true;
}

void MakeEncode(const HuffSpec& s, HuffEncode& e)
{
    std::memset(e.size, 0, sizeof(e.size));
    int code = 0, k = 0;
    for (int len = 1; len <= 16; ++len) {
        for (int i = 0; i < s.counts[len - 1]; ++i, ++k, ++code) {
            e.code[s.values[k]] = uint32_t(code);
            e.size[s.values[k]] = uint8_t(len);
        }
        code <<= 1;
    }
}

// Code lengths for the counts of each value, at most 16 bits (JPEG Annex K.2, as libjpeg's jpeg_gen_optimal_table):
// a value 256 that is never coded takes the all-ones code, which JPEG forbids.
bool OptimalTable(const uint64_t* counts, HuffSpec& s)
{
    uint64_t freq[257];
    std::memcpy(freq, counts, 256 * sizeof(uint64_t));
    freq[256] = 1;
    int codesize[257] = {}, others[257];
    std::fill(std::begin(others), std::end(others), -1);
    for (;;) {
        int c1 = -1, c2 = -1;
        uint64_t v = ~uint64_t(0);
        for (int i = 0; i <= 256; ++i)  // the least frequent (on a tie, the larger value) ...
            if (freq[i] && freq[i] <= v) { v = freq[i]; c1 = i; }
        v = ~uint64_t(0);
        for (int i = 0; i <= 256; ++i)  // ... and the next
            if (freq[i] && freq[i] <= v && i != c1) { v = freq[i]; c2 = i; }
        if (c2 < 0) break;
        freq[c1] += freq[c2];
        freq[c2] = 0;
        ++codesize[c1];
        while (others[c1] >= 0) { c1 = others[c1]; ++codesize[c1]; }
        others[c1] = c2;
        ++codesize[c2];
        while (others[c2] >= 0) { c2 = others[c2]; ++codesize[c2]; }
    }
    int bits[33] = {};
    for (int i = 0; i <= 256; ++i)
        if (codesize[i]) {
            if (codesize[i] > 32) return false;
            ++bits[codesize[i]];
        }
    for (int i = 32; i > 16; --i)  // longer than 16: a pair of them moves up, a shorter code makes room
        while (bits[i] > 0) {
            int j = i - 2;
            while (bits[j] == 0) --j;
            bits[i] -= 2;
            ++bits[i - 1];
            bits[j + 1] += 2;
            --bits[j];
        }
    int i = 16;
    while (bits[i] == 0) --i;
    --bits[i];  // value 256's code
    s.n = 0;
    for (int len = 1; len <= 16; ++len) s.counts[len - 1] = uint8_t(bits[len]);
    for (int len = 1; len <= 32; ++len)
        for (int j = 0; j < 256; ++j)
            if (codesize[j] == len) s.values[s.n++] = uint8_t(j);
    s.defined = true;
    return true;
}

// The scan's entropy-coded bits, markers left where they are: past one (or the end) the bits are zeros, counted.
struct BitReader {
    const uint8_t* d = nullptr;
    size_t pos = 0, end = 0;
    uint64_t acc = 0;  // the next bits, from the top
    int bits = 0;      // how many there are
    int zeros = 0;     // bytes of zeros put in past a marker or the end
    void Fill()
    {
        while (bits <= 56) {
            if (pos + 8 <= end) {  // eight bytes with no 0xFF: as many as fit, at once
                uint64_t w;
                std::memcpy(&w, d + pos, 8);
                w = _byteswap_uint64(w);
                if (!(((~w) - 0x0101010101010101ull) & w & 0x8080808080808080ull)) {
                    const int take = (64 - bits) >> 3;
                    const uint64_t add = take >= 8 ? w : (w >> (64 - 8 * take)) << (64 - 8 * take);
                    acc |= add >> bits;
                    bits += 8 * take;
                    pos += size_t(take);
                    return;
                }
            }
            uint64_t c = 0;
            if (pos < end) {
                c = d[pos];
                if (c == 0xFF) {
                    if (pos + 1 < end && d[pos + 1] == 0) pos += 2;  // a stuffed 0xFF
                    else { c = 0; ++zeros; }                         // a marker (or fill bytes before one): stays
                } else {
                    ++pos;
                }
            } else {
                ++zeros;
            }
            acc |= c << (56 - bits);
            bits += 8;
        }
    }
    int Take(int n)  // 1..16 bits
    {
        const int v = int(acc >> (64 - n));
        acc <<= n;
        bits -= n;
        return v;
    }
    bool Overrun() const { return bits < 8 * zeros; }  // bits past the data were taken as if they were data
    // The restart marker RSTn the interval just decoded must end at: no more than its padding (7 bits) left before it.
    bool Restart(int n)
    {
        const int left = bits - 8 * zeros;
        if (left < 0 || left > 7) return false;
        size_t p = pos;
        while (p + 1 < end && d[p] == 0xFF && d[p + 1] == 0xFF) ++p;
        if (p + 1 >= end || d[p] != 0xFF || d[p + 1] != 0xD0 + n) return false;
        pos = p + 2;
        acc = 0;
        bits = zeros = 0;
        return true;
    }
};

inline int DecodeSymbol(BitReader& br, const HuffDecode& t)  // br holds 16 bits or more
{
    const uint16_t f = t.fast[br.acc >> (64 - kFastBits)];
    if (f) {
        br.acc <<= f >> 8;
        br.bits -= f >> 8;
        return f & 0xFF;
    }
    for (int len = kFastBits + 1; len <= 16; ++len) {
        const int32_t code = int32_t(br.acc >> (64 - len));
        if (code <= t.maxcode[len]) {
            br.acc <<= len;
            br.bits -= len;
            return t.values[code + t.offset[len]];
        }
    }
    return -1;
}

inline int Extend(int v, int s) { return v < (1 << (s - 1)) ? v - (1 << s) + 1 : v; }

// The blocks of the region in one MCU row: absolute DC, and the nonzero AC coefficients as (zigzag index << 16) | value.
struct RowBlocks {
    std::vector<int32_t> dc;
    std::vector<uint32_t> first;  // a block's first entry in ac
    std::vector<uint32_t> ac;
    void Clear() { dc.clear(); first.clear(); ac.clear(); }
};

// One block: its DC difference added to pred, its AC coefficients; kept in keep when not null.
inline bool DecodeBlock(BitReader& br, const HuffDecode& dct, const HuffDecode& act, int& pred, RowBlocks* keep)
{
    if (br.bits < 32) br.Fill();
    const int s = DecodeSymbol(br, dct);
    if (s < 0 || s > 11) return false;
    if (s) pred += Extend(br.Take(s), s);
    if (keep) {
        keep->dc.push_back(pred);
        keep->first.push_back(uint32_t(keep->ac.size()));
    }
    for (int k = 1; k < 64;) {
        if (br.bits < 32) br.Fill();
        const int rs = DecodeSymbol(br, act);
        if (rs < 0) return false;
        const int r = rs >> 4, sz = rs & 15;
        if (sz) {
            k += r;
            if (k > 63) return false;
            const int v = Extend(br.Take(sz), sz);
            if (keep) keep->ac.push_back((uint32_t(k) << 16) | uint16_t(int16_t(v)));
            ++k;
        } else if (r == 15) {
            k += 16;  // sixteen zeros
        } else {
            break;    // end of block
        }
    }
    return true;
}

// The crop's entropy-coded data, stuffed, into memory that grows as needed.
struct BitWriter {
    std::unique_ptr<uint8_t[]> mem;
    size_t n = 0, cap = 0;
    uint64_t acc = 0;  // the bits not out yet: the low `bits` of acc
    int bits = 0;
    void Reserve(size_t more)
    {
        if (n + more <= cap) return;
        const size_t want = std::max(n + more, cap + cap / 2 + (size_t(1) << 16));
        std::unique_ptr<uint8_t[]> m(new uint8_t[want]);
        if (n) std::memcpy(m.get(), mem.get(), n);
        mem = std::move(m);
        cap = want;
    }
    void Drain()
    {
        while (bits >= 8) {
            const uint8_t b = uint8_t(acc >> (bits - 8));
            mem[n++] = b;
            if (b == 0xFF) mem[n++] = 0;
            bits -= 8;
        }
    }
    void Put(uint32_t code, int size)
    {
        acc = (acc << size) | code;
        bits += size;
        if (bits >= 32) Drain();
    }
    void Pad()  // to a whole byte, with ones
    {
        if (bits & 7) Put((1u << (8 - (bits & 7))) - 1, 8 - (bits & 7));
        Drain();
    }
    void Marker(uint8_t m)
    {
        Reserve(2);
        mem[n++] = 0xFF;
        mem[n++] = m;
    }
};

struct Counts {  // how often each value of each table is coded: [slot][value]
    uint64_t dc[4][256] = {};
    uint64_t ac[4][256] = {};
};

// One block coded (Code) or its symbols counted.
template <bool Code>
inline bool CodeBlock(const RowBlocks& rb, size_t i, int& last, int dcSlot, int acSlot, Counts* counts, const HuffEncode* dce,
                      const HuffEncode* ace, BitWriter* w)
{
    const int dcv = rb.dc[i], diff = dcv - last;
    last = dcv;
    const int dn = std::bit_width(unsigned(diff < 0 ? -diff : diff));
    if (dn > 11) return false;
    if constexpr (Code) {
        if (!dce->size[dn]) return false;
        w->Put(dce->code[dn], dce->size[dn]);
        if (dn) w->Put(uint32_t(diff < 0 ? diff - 1 : diff) & ((1u << dn) - 1), dn);
    } else {
        ++counts->dc[dcSlot][dn];
    }
    const uint32_t a0 = rb.first[i], a1 = i + 1 < rb.first.size() ? rb.first[i + 1] : uint32_t(rb.ac.size());
    int k = 0;  // the last coefficient coded
    for (uint32_t j = a0; j < a1; ++j) {
        const int z = int(rb.ac[j] >> 16), v = int16_t(rb.ac[j] & 0xFFFF);
        int r = z - k - 1;
        for (; r > 15; r -= 16) {
            if constexpr (Code) {
                if (!ace->size[0xF0]) return false;
                w->Put(ace->code[0xF0], ace->size[0xF0]);
            } else {
                ++counts->ac[acSlot][0xF0];
            }
        }
        const int s = std::bit_width(unsigned(v < 0 ? -v : v));
        if (s > 10) return false;
        const int sym = (r << 4) | s;
        if constexpr (Code) {
            if (!ace->size[sym]) return false;
            w->Put(ace->code[sym], ace->size[sym]);
            w->Put(uint32_t(v < 0 ? v - 1 : v) & ((1u << s) - 1), s);
        } else {
            ++counts->ac[acSlot][sym];
        }
        k = z;
    }
    if (k < 63) {  // end of block
        if constexpr (Code) {
            if (!ace->size[0]) return false;
            w->Put(ace->code[0], ace->size[0]);
        } else {
            ++counts->ac[acSlot][0];
        }
    }
    return true;
}

struct ScanLayout {
    int comps = 0;
    int blocks = 0;               // blocks in an MCU
    int blockComp[10] = {};       // the component (in scan order) of each of them
    int dcSlot[4] = {}, acSlot[4] = {};
    HuffDecode dec[2][4];         // [DC, AC][slot]
    uint32_t mcusPerRow = 0, mcuRows = 0;
    uint32_t ri = 0;              // the source's restart interval in MCUs (0: none)
    uint32_t cx0 = 0, cols = 0;   // the region's MCU columns, and rows
    uint32_t cy0 = 0, rows = 0;
    uint32_t rowsPerInterval = 1; // the crop's restart interval, in MCU rows
    const uint8_t* d = nullptr;
    size_t end = 0;               // of the file
};

struct DecodeState {              // where a stretch of the scan starts
    size_t pos = 0;
    uint64_t acc = 0;
    int bits = 0, zeros = 0;
    int pred[4] = {};
    uint64_t mcu = 0;             // the MCU it starts with (counted from the scan's first)
    uint32_t toGo = 0;            // MCUs left in its restart interval
    uint32_t nextRst = 0;         // the number of the restart marker after it
};

// Decodes the scan from st up to the end of crop row rEnd (0-based in the region; rEnd = 0: up to the region's first
// row), keeping the region's blocks of rows rBegin.. and counting their symbols (Code false) or coding them into w. The
// crop's DC prediction starts again at rBegin, which starts one of its restart intervals. needEnd: st is left where
// the next stretch starts (else the last row stops being decoded after the region's last column).
template <bool Code>
bool DecodeRows(const ScanLayout& L, DecodeState& st, uint32_t rBegin, uint32_t rEnd, bool needEnd, Counts* counts,
                const HuffEncode (*enc)[4], BitWriter* w, Progress* progress)
{
    BitReader br;
    br.d = L.d;
    br.pos = st.pos;
    br.end = L.end;
    br.acc = st.acc;
    br.bits = st.bits;
    br.zeros = st.zeros;
    int pred[4];
    std::memcpy(pred, st.pred, sizeof(pred));
    uint32_t toGo = st.toGo, nextRst = st.nextRst;
    const uint64_t perRow = L.mcusPerRow;
    const uint64_t keepFrom = uint64_t(L.cy0 + rBegin) * perRow, stopAt = uint64_t(L.cy0 + rEnd) * perRow;
    const uint64_t last = needEnd || rEnd <= rBegin ? stopAt : uint64_t(L.cy0 + rEnd - 1) * perRow + L.cx0 + L.cols;
    uint32_t x = uint32_t(st.mcu % perRow);
    uint32_t y = uint32_t(st.mcu / perRow);
    RowBlocks rb;
    rb.dc.reserve(size_t(L.cols) * L.blocks);
    rb.first.reserve(size_t(L.cols) * L.blocks);
    rb.ac.reserve(size_t(L.cols) * L.blocks * 8);
    int lastDc[4] = {};
    for (uint64_t g = st.mcu; g < last; ++g) {
        if (L.ri) {
            if (toGo == 0) {
                if (!br.Restart(int(nextRst))) return false;
                nextRst = (nextRst + 1) & 7;
                toGo = L.ri;
                std::memset(pred, 0, sizeof(pred));
            }
            --toGo;
        }
        const bool keep = g >= keepFrom && x >= L.cx0 && x < L.cx0 + L.cols;
        for (int b = 0; b < L.blocks; ++b) {
            const int c = L.blockComp[b];
            if (!DecodeBlock(br, L.dec[0][L.dcSlot[c]], L.dec[1][L.acSlot[c]], pred[c], keep ? &rb : nullptr)) return false;
        }
        if (keep && x == L.cx0 + L.cols - 1) {  // the region's part of this row: coded (or counted)
            const uint32_t r = y - L.cy0;
            if constexpr (Code) w->Reserve(size_t(L.cols) * L.blocks * 420 + 16);
            for (size_t i = 0, n = rb.dc.size(); i < n; ++i) {
                const int c = L.blockComp[i % size_t(L.blocks)];
                if (!CodeBlock<Code>(rb, i, lastDc[c], L.dcSlot[c], L.acSlot[c], counts, Code ? &enc[0][L.dcSlot[c]] : nullptr,
                                     Code ? &enc[1][L.acSlot[c]] : nullptr, w))
                    return false;
            }
            rb.Clear();
            if ((r + 1) % L.rowsPerInterval == 0 || r + 1 == L.rows) {  // the end of one of the crop's restart intervals
                std::memset(lastDc, 0, sizeof(lastDc));
                if constexpr (Code) {
                    w->Pad();
                    if (r + 1 < L.rows) w->Marker(uint8_t(0xD0 + (((r + 1) / L.rowsPerInterval - 1) & 7)));
                }
            }
            if (progress) {
                progress->Add(1);
                if (progress->Cancelled()) return false;
            }
        }
        if (++x == perRow) {
            x = 0;
            ++y;
        }
    }
    if (br.Overrun()) return false;
    if (needEnd) {
        st.pos = br.pos;
        st.acc = br.acc;
        st.bits = br.bits;
        st.zeros = br.zeros;
        std::memcpy(st.pred, pred, sizeof(pred));
        st.mcu = last;
        st.toGo = toGo;
        st.nextRst = nextRst;
    }
    return true;
}

// Where each restart interval of the scan [begin, end) starts, from its markers (found on every thread), up to the
// first other marker. False when the markers are not RST0, RST1 ... in turn or another marker than EOI ends the scan.
bool FindIntervals(const uint8_t* d, size_t begin, size_t end, std::vector<size_t>& starts)
{
    const size_t pieces = std::clamp<size_t>((end - begin) >> 22, 1, size_t(MaxThreads()) * 4);
    std::vector<std::vector<size_t>> found(pieces);
    std::vector<int> other(pieces, -1);  // the first other marker's code (256: a 0xFF that ends the file)
    ParallelFor(pieces, [&](size_t i) {
        const size_t a = begin + (end - begin) * i / pieces, b = begin + (end - begin) * (i + 1) / pieces;
        size_t at = a;
        while (at < b) {
            const void* f = std::memchr(d + at, 0xFF, b - at);
            if (!f) break;
            at = size_t(static_cast<const uint8_t*>(f) - d);
            if (at + 1 >= end) { other[i] = 256; break; }
            const uint8_t m = d[at + 1];
            if (m >= 0xD0 && m <= 0xD7) found[i].push_back(at);
            else if (m != 0x00 && m != 0xFF) { other[i] = m; break; }
            at += m == 0xFF ? 1 : 2;
        }
    });
    starts.assign(1, begin);
    for (size_t i = 0; i < pieces; ++i) {
        for (const size_t at : found[i]) {
            if (d[at + 1] != 0xD0 + ((starts.size() - 1) & 7)) return false;
            starts.push_back(at + 2);
        }
        if (other[i] >= 0) return other[i] == 0xD9;
    }
    return true;
}

// The crop [sx0, sx1) x [sy0, sy1) of the stored image (its left and top on the MCU grid of mcuW x mcuH) into out,
// with its EXIF (patched as PatchExif does) and orientation tag `tag` (the file's own is o). 1: done; 0: not this
// way (why says what), TurboJPEG must do it; -1: cancelled.
int CropJpegParallel(const uint8_t* d, size_t size, uint32_t sx0, uint32_t sy0, uint32_t sx1, uint32_t sy1, uint32_t mcuW,
                     uint32_t mcuH, int o, int tag, Buffer& out, std::string& why, Progress* progress)
{
    const double t0 = NowMs();
    ScanLayout L;
    L.d = d;
    L.end = size;
    HuffSpec spec[2][4];
    struct FrameComp { int id, h, v; } fc[4] = {};
    int nf = 0;
    uint32_t sw = 0, sh = 0;
    std::vector<uint8_t> head{0xFF, 0xD8};
    size_t sofAt = 0, sos = 0;
    size_t p = 2;
    for (;;) {
        if (p + 4 > size || d[p] != 0xFF) { why = "headers not as expected"; return 0; }
        const uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }
        const size_t len = ReadBE16(d + p + 2);
        if (len < 2 || p + 2 + len > size) { why = "a header segment runs past the file"; return 0; }
        const uint8_t* s = d + p + 4;
        const size_t n = len - 2;
        if (m == 0xC0 || m == 0xC1) {  // baseline / extended sequential, Huffman
            if (n < 6 || s[0] != 8) { why = "not 8-bit"; return 0; }
            sh = ReadBE16(s + 1);
            sw = ReadBE16(s + 3);
            nf = s[5];
            if (!sh || !sw || nf < 1 || nf > 4 || n < size_t(6 + 3 * nf)) { why = "frame header not as expected"; return 0; }
            for (int c = 0; c < nf; ++c) {
                fc[c] = {s[6 + 3 * c], s[7 + 3 * c] >> 4, s[7 + 3 * c] & 15};
                if (fc[c].h < 1 || fc[c].h > 4 || fc[c].v < 1 || fc[c].v > 4) { why = "sampling factors not as expected"; return 0; }
            }
            sofAt = head.size();
            head.insert(head.end(), d + p, d + p + 2 + len);
        } else if (m == 0xC4) {  // Huffman tables: kept here, written new
            for (size_t q = 0; q < n;) {
                if (q + 17 > n) { why = "Huffman table not as expected"; return 0; }
                const int cls = s[q] >> 4, id = s[q] & 15;
                if (cls > 1 || id > 3) { why = "Huffman table not as expected"; return 0; }
                HuffSpec& h = spec[cls][id];
                int total = 0;
                for (int i = 0; i < 16; ++i) total += h.counts[i] = s[q + 1 + i];
                if (total > 256 || q + 17 + size_t(total) > n) { why = "Huffman table not as expected"; return 0; }
                std::memcpy(h.values, s + q + 17, size_t(total));
                h.n = total;
                h.defined = true;
                q += 17 + size_t(total);
            }
        } else if (m == 0xDD) {  // restart interval: written new
            if (n < 2) { why = "restart interval not as expected"; return 0; }
            L.ri = ReadBE16(s);
        } else if (m == 0xDB || (m >= 0xE0 && m <= 0xEF) || m == 0xFE) {  // quantisation tables, APPn, comments
            head.insert(head.end(), d + p, d + p + 2 + len);
        } else if (m == 0xDA) {
            sos = p;
            break;
        } else {
            why = Format("marker %02X", m);
            return 0;
        }
        p += 2 + len;
    }
    if (!sofAt) { why = "no baseline frame header"; return 0; }
    const uint8_t* s = d + sos + 4;
    const size_t sosLen = ReadBE16(d + sos + 2);
    const int ns = s[0];
    if (ns != nf || sosLen != size_t(6 + 2 * ns) || sos + 2 + sosLen > size) { why = "not a single scan of every component"; return 0; }
    if (s[1 + 2 * ns] != 0 || s[2 + 2 * ns] != 63 || s[3 + 2 * ns] != 0) { why = "scan not as expected"; return 0; }
    int hmax = 1, vmax = 1;
    for (int c = 0; c < nf; ++c) {
        hmax = std::max(hmax, fc[c].h);
        vmax = std::max(vmax, fc[c].v);
    }
    L.comps = ns;
    for (int i = 0; i < ns; ++i) {
        const int id = s[1 + 2 * i], td = s[2 + 2 * i] >> 4, ta = s[2 + 2 * i] & 15;
        int c = 0;
        while (c < nf && fc[c].id != id) ++c;
        if (c == nf || td > 3 || ta > 3 || !spec[0][td].defined || !spec[1][ta].defined) { why = "scan refers to what is not there"; return 0; }
        L.dcSlot[i] = td;
        L.acSlot[i] = ta;
        const int h = ns == 1 ? 1 : fc[c].h, v = ns == 1 ? 1 : fc[c].v;
        for (int k = 0; k < h * v; ++k) {
            if (L.blocks >= 10) { why = "too many blocks in an MCU"; return 0; }
            L.blockComp[L.blocks++] = i;
        }
    }
    for (int cls = 0; cls < 2; ++cls)
        for (int id = 0; id < 4; ++id)
            if (spec[cls][id].defined && !MakeDecode(spec[cls][id], L.dec[cls][id])) { why = "Huffman table not valid"; return 0; }
    // The MCU: one block of the one component, or hmax x vmax blocks of 8 x 8 (of the image's pixels).
    const uint32_t mw = ns == 1 ? 8 : 8u * uint32_t(hmax), mh = ns == 1 ? 8 : 8u * uint32_t(vmax);
    if (mw != mcuW || mh != mcuH) { why = "MCU size not as TurboJPEG reads it"; return 0; }
    L.mcusPerRow = (sw + mw - 1) / mw;
    L.mcuRows = (sh + mh - 1) / mh;
    L.cx0 = sx0 / mw;
    L.cy0 = sy0 / mh;
    L.cols = (sx1 - sx0 + mw - 1) / mw;
    L.rows = (sy1 - sy0 + mh - 1) / mh;
    if (sx0 % mw || sy0 % mh || L.cx0 + L.cols > L.mcusPerRow || L.cy0 + L.rows > L.mcuRows) { why = "region off the MCU grid"; return 0; }
    L.rowsPerInterval = L.ri && L.ri % L.mcusPerRow == 0 ? L.ri / L.mcusPerRow : 1;
    L.rowsPerInterval = std::max(1u, std::min(L.rowsPerInterval, 65535u / L.cols));
    const size_t scanStart = sos + 2 + sosLen;

    // Stretches of the crop to decode and code on their own: whole restart intervals of it, a few for each thread.
    const uint32_t intervals = (L.rows + L.rowsPerInterval - 1) / L.rowsPerInterval;
    const uint32_t perChunk = std::max(1u, intervals / (std::max(1u, MaxThreads()) * 6));
    const uint32_t chunkRows = perChunk * L.rowsPerInterval;
    const uint32_t chunks = (L.rows + chunkRows - 1) / chunkRows;
    std::vector<DecodeState> starts(chunks);
    std::vector<size_t> intervalStart;
    const double from = progress ? progress->From() : 0, to = progress ? progress->To() : 1, mid = from + (to - from) * 0.45;
    const auto stateAt = [&](uint32_t r) {  // a stretch starting at crop row r: from the restart interval it is in
        DecodeState st;
        const uint64_t g = uint64_t(L.cy0 + r) * L.mcusPerRow, q = g / L.ri;
        st.pos = intervalStart[size_t(q)];
        st.mcu = q * L.ri;
        st.toGo = L.ri;
        st.nextRst = uint32_t(q & 7);
        return st;
    };
    std::vector<Counts> counts(L.ri ? chunks : 1);
    std::atomic<bool> failed{false};
    if (progress) progress->Stage(progress->Label(), from, mid, L.rows);
    if (L.ri) {
        if (!FindIntervals(d, scanStart, size, intervalStart)) { why = "restart markers not as expected"; return 0; }
        const uint64_t lastMcu = uint64_t(L.cy0 + L.rows) * L.mcusPerRow - 1;
        if (intervalStart.size() <= lastMcu / L.ri) { why = "fewer restart intervals than the region needs"; return 0; }
        for (uint32_t c = 0; c < chunks; ++c) starts[c] = stateAt(c * chunkRows);
        ParallelFor(chunks, [&](size_t c) {
            if (failed) return;
            DecodeState st = starts[c];
            const uint32_t r0 = uint32_t(c) * chunkRows, r1 = std::min(L.rows, r0 + chunkRows);
            if (!DecodeRows<false>(L, st, r0, r1, false, &counts[c], nullptr, nullptr, progress)) failed = true;
        });
    } else {
        // No restart markers: one walk through the data, counting, notes where each stretch starts.
        DecodeState st;
        st.pos = scanStart;
        if (!DecodeRows<false>(L, st, 0, 0, true, &counts[0], nullptr, nullptr, progress)) failed = true;
        for (uint32_t c = 0; c < chunks && !failed; ++c) {
            starts[c] = st;
            const uint32_t r0 = c * chunkRows, r1 = std::min(L.rows, r0 + chunkRows);
            if (!DecodeRows<false>(L, st, r0, r1, true, &counts[0], nullptr, nullptr, progress)) failed = true;
        }
    }
    if (progress && progress->Cancelled()) return -1;
    if (failed) { why = "the data does not decode as it should"; return 0; }
    const double tCount = NowMs();

    // Optimal tables of the counts, for the slots the scan uses.
    Counts all;
    for (const Counts& c : counts)
        for (int t = 0; t < 4; ++t)
            for (int v = 0; v < 256; ++v) {
                all.dc[t][v] += c.dc[t][v];
                all.ac[t][v] += c.ac[t][v];
            }
    HuffSpec opt[2][4];
    HuffEncode enc[2][4];
    for (int i = 0; i < ns; ++i)
        for (int cls = 0; cls < 2; ++cls) {
            const int slot = cls ? L.acSlot[i] : L.dcSlot[i];
            if (opt[cls][slot].defined) continue;
            if (!OptimalTable(cls ? all.ac[slot] : all.dc[slot], opt[cls][slot])) { why = "no optimal table"; return 0; }
            MakeEncode(opt[cls][slot], enc[cls][slot]);
        }

    // The blocks coded with them, each stretch into its own memory.
    if (progress) progress->Stage(progress->Label(), mid, to, L.rows);
    std::vector<BitWriter> parts(chunks);
    ParallelFor(chunks, [&](size_t c) {
        if (failed) return;
        DecodeState st = starts[c];
        const uint32_t r0 = uint32_t(c) * chunkRows, r1 = std::min(L.rows, r0 + chunkRows);
        // About the source's bytes for those rows, as many of them as the region takes.
        const size_t next = c + 1 < chunks ? starts[c + 1].pos : size;
        parts[c].Reserve(size_t(double(next > st.pos ? next - st.pos : 0) * L.cols / L.mcusPerRow * 1.05) + (size_t(1) << 16));
        if (!DecodeRows<true>(L, st, r0, r1, false, nullptr, enc, &parts[c], progress)) failed = true;
    });
    if (progress && progress->Cancelled()) return -1;
    if (failed) { why = "the data does not decode as it should"; return 0; }

    // The headers: the source's, its frame header with the crop's size, the new tables, the restart interval, the scan.
    head[sofAt + 5] = uint8_t((sy1 - sy0) >> 8);
    head[sofAt + 6] = uint8_t(sy1 - sy0);
    head[sofAt + 7] = uint8_t((sx1 - sx0) >> 8);
    head[sofAt + 8] = uint8_t(sx1 - sx0);
    std::vector<uint8_t> dht;
    for (int cls = 0; cls < 2; ++cls)
        for (int id = 0; id < 4; ++id) {
            const HuffSpec& h = opt[cls][id];
            if (!h.defined) continue;
            dht.push_back(uint8_t((cls << 4) | id));
            dht.insert(dht.end(), h.counts, h.counts + 16);
            dht.insert(dht.end(), h.values, h.values + h.n);
        }
    head.insert(head.end(), {0xFF, 0xC4, uint8_t((dht.size() + 2) >> 8), uint8_t(dht.size() + 2)});
    head.insert(head.end(), dht.begin(), dht.end());
    const uint32_t interval = L.rowsPerInterval * L.cols;
    head.insert(head.end(), {0xFF, 0xDD, 0x00, 0x04, uint8_t(interval >> 8), uint8_t(interval)});
    head.insert(head.end(), d + sos, d + sos + 2 + sosLen);
    Buffer h(head.size());
    std::memcpy(h.data(), head.data(), head.size());
    DropMpf(h);
    PatchExif(h.data(), h.size(), sx1 - sx0, sy1 - sy0);
    std::string terr;
    if (tag != o && !SetJpegOrientation(h, tag, terr)) { why = terr; return 0; }

    size_t total = h.size() + 2;
    std::vector<size_t> at(chunks);
    for (uint32_t c = 0; c < chunks; ++c) {
        at[c] = total - 2;
        total += parts[c].n;
    }
    out.Resize(total);
    std::memcpy(out.data(), h.data(), h.size());
    ParallelFor(chunks, [&](size_t c) {
        std::memcpy(out.data() + at[c], parts[c].mem.get(), parts[c].n);
        parts[c] = BitWriter();
    });
    out.data()[total - 2] = 0xFF;
    out.data()[total - 1] = 0xD9;
    Log("jpeg crop on %u threads: %u x %u MCUs of %u x %u in %u stretches (%s), counted %.0f ms, coded %.0f ms, %.1f MB",
        std::min<uint32_t>(MaxThreads(), chunks), L.cols, L.rows, L.mcusPerRow, L.mcuRows, chunks,
        L.ri ? "restart markers" : "one walk", tCount - t0, NowMs() - tCount, double(total) / (1 << 20));
    return 1;
}
}

bool ReadJpegFile(const std::wstring& path, Buffer& jpeg, std::string& err, Progress* progress)
{
    Buffer file;
    if (!ReadWholeFile(path, file, err, progress)) return false;
    const FileFormat f = DetectFormat(file.data(), file.size(), ExtensionOf(path));
    if (f == FileFormat::GZIP || f == FileFormat::ZSTD) {
        if (!(f == FileFormat::GZIP ? Gunzip(file.data(), file.size(), jpeg, err) : Unzstd(file.data(), file.size(), jpeg, err)))
            return false;
        std::wstring inner = path;
        if (const size_t ext = ExtensionOf(path).size()) inner.resize(inner.size() - ext - 1);
        if (DetectFormat(jpeg.data(), jpeg.size(), ExtensionOf(inner)) == FileFormat::JPEG) return true;
    } else if (f == FileFormat::JPEG) {
        jpeg = std::move(file);
        return true;
    }
    err = "not a JPEG file";
    return false;
}

bool CropJpegLossless(const uint8_t* data, size_t size, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Buffer& out,
                      JpegCropInfo& kept, std::string& err, int orient, Progress* progress)
{
    tjhandle tj = tj3Init(TJINIT_TRANSFORM);
    if (!tj) { err = "TurboJPEG init failed"; return false; }
    struct Guard { tjhandle tj; ~Guard() { tj3Destroy(tj); } } guard{tj};
    if (tj3DecompressHeader(tj, data, size) != 0) { err = std::string("JPEG: ") + tj3GetErrorStr(tj); return false; }
    if (tj3Get(tj, TJPARAM_LOSSLESS) == 1) { err = "a lossless (predictive) JPEG has no DCT blocks to crop"; return false; }
    const int subsamp = tj3Get(tj, TJPARAM_SUBSAMP);
    if (subsamp < 0 || subsamp >= TJ_NUMSAMP) { err = "JPEG with unusual chroma subsampling: no lossless crop"; return false; }
    const uint32_t sw = uint32_t(tj3Get(tj, TJPARAM_JPEGWIDTH)), sh = uint32_t(tj3Get(tj, TJPARAM_JPEGHEIGHT));
    const uint32_t mcuW = uint32_t(tjMCUWidth[subsamp]), mcuH = uint32_t(tjMCUHeight[subsamp]);
    const int o = Orientation(data, size);
    const uint32_t dw = o >= 5 ? sh : sw, dh = o >= 5 ? sw : sh;
    if (!w || !h || x >= dw || y >= dh) { err = "empty crop region"; return false; }
    w = std::min(w, dw - x);
    h = std::min(h, dh - y);

    uint32_t sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
    MapRect([&](uint32_t a, uint32_t b, uint32_t& c, uint32_t& d) { ToStored(o, sw, sh, a, b, c, d); }, x, y, x + w, y + h, sx0, sy0, sx1, sy1);
    sx0 = sx0 / mcuW * mcuW;  // out to the iMCU grid: the right and bottom edges may fall anywhere
    sy0 = sy0 / mcuH * mcuH;
    MapRect([&](uint32_t a, uint32_t b, uint32_t& c, uint32_t& d) { ToDisplayed(o, sw, sh, a, b, c, d); }, sx0, sy0, sx1, sy1,
            kept.x, kept.y, kept.w, kept.h);
    kept.w -= kept.x;
    kept.h -= kept.y;
    kept.mcuW = o >= 5 ? mcuH : mcuW;
    kept.mcuH = o >= 5 ? mcuW : mcuH;
    kept.grown = kept.x != x || kept.y != y || kept.w != w || kept.h != h;
    kept.whole = sx0 == 0 && sy0 == 0 && sx1 == sw && sy1 == sh;
    // The tag the crop is written with: the file's own orientation, then the one it is to be shown in on top.
    const int tag = ComposeOrientation(o, orient >= 1 && orient <= 8 ? orient : 1);
    if (kept.whole) {  // nothing to cut away: the file as it is (but for the tag)
        out.Resize(size);
        std::memcpy(out.data(), data, size);
        return tag == o || SetJpegOrientation(out, tag, err);
    }

    // The crop is written the way the source was: progressive or single-scan (then with optimal Huffman tables),
    // arithmetic coding, restart markers (by MCU rows when the source's interval is whole rows).
    const bool progressive = tj3Get(tj, TJPARAM_PROGRESSIVE) == 1;
    const bool arithmetic = tj3Get(tj, TJPARAM_ARITHMETIC) == 1;
    // DENEB_JPEGCROP=turbo: TurboJPEG always (the reference the threaded crop is checked against).
    static const bool turboOnly = [] { const char* e = std::getenv("DENEB_JPEGCROP"); return e && !std::strcmp(e, "turbo"); }();
    if (!progressive && !arithmetic && !turboOnly) {  // a single Huffman-coded scan: on every thread (else TurboJPEG, on one)
        std::string why;
        const int r = CropJpegParallel(data, size, sx0, sy0, sx1, sy1, mcuW, mcuH, o, tag, out, why, progress);
        if (r > 0) return true;
        if (r < 0) { err = "cancelled"; return false; }
        Log("jpeg crop by TurboJPEG on one thread: %s", why.c_str());
    }
    if (progress) progress->Stage(progress->Label(), progress->From(), progress->To());  // how far: not known
    tj3Set(tj, TJPARAM_SAVEMARKERS, 2);  // every marker
    if (const uint32_t ri = RestartInterval(data, size)) {
        const uint32_t mcusPerRow = (sw + mcuW - 1) / mcuW;
        if (ri % mcusPerRow == 0) tj3Set(tj, TJPARAM_RESTARTROWS, int(ri / mcusPerRow));
        else tj3Set(tj, TJPARAM_RESTARTBLOCKS, int(ri));
    }
    tjtransform t{};
    t.r = tjregion{int(sx0), int(sy0), int(sx1 - sx0), int(sy1 - sy0)};
    t.op = TJXOP_NONE;
    t.options = TJXOPT_CROP | (progressive ? TJXOPT_PROGRESSIVE : 0) | (arithmetic ? TJXOPT_ARITHMETIC : 0) |
                (!progressive && !arithmetic ? TJXOPT_OPTIMIZE : 0);
    unsigned char* dst = nullptr;
    size_t dstSize = 0;
    // A warning (extraneous bytes, a truncated last scan) leaves the crop as the decoder showed the source.
    const int r = tj3Transform(tj, data, size, 1, &dst, &dstSize, &t);
    if ((r != 0 && tj3GetErrorCode(tj) != TJERR_WARNING) || !dst || !dstSize) {
        err = std::string("JPEG crop: ") + tj3GetErrorStr(tj);
        tj3Free(dst);
        return false;
    }
    out.Resize(dstSize);
    std::memcpy(out.data(), dst, dstSize);
    tj3Free(dst);
    DropMpf(out);
    PatchExif(out.data(), out.size(), sx1 - sx0, sy1 - sy0);
    return tag == o || SetJpegOrientation(out, tag, err);
}

void JpegSourceMeta(const uint8_t* d, size_t n, SourceMeta& meta)
{
    // ICC: APP2 "ICC_PROFILE\0" segments, each with its sequence number (1-based) and the count, joined in order.
    struct Part { const uint8_t* p; size_t n; };
    Part parts[256] = {};
    int count = 0, found = 0;
    bool bad = false;
    size_t p = 2;
    while (p + 4 <= n && d[p] == 0xFF) {
        const uint8_t m = d[p + 1];
        if (m == 0xDA || m == 0xD9) break;
        const size_t seg = 2 + size_t(ReadBE16(d + p + 2));
        if (p + seg > n) break;
        if (m == 0xE2 && seg >= 18 && !std::memcmp(d + p + 4, "ICC_PROFILE\0", 12)) {
            const int seq = d[p + 16], cnt = d[p + 17];
            if (!seq || seq > cnt || (count && cnt != count) || parts[seq].p) bad = true;
            else { parts[seq] = {d + p + 18, seg - 18}; count = cnt; ++found; }
        }
        p += seg;
    }
    if (!bad && count && found == count) {
        size_t total = 0;
        for (int i = 1; i <= count; ++i) total += parts[i].n;
        meta.icc.Resize(total);
        size_t o = 0;
        for (int i = 1; i <= count; ++i) {
            std::memcpy(meta.icc.data() + o, parts[i].p, parts[i].n);
            o += parts[i].n;
        }
    }
    size_t start = 0, size = 0;
    if (FindExifTiff(d, n, start, size)) TakeExif(d + start, size, meta.exif);
}

void PatchExifForSave(Buffer& exif, uint32_t w, uint32_t h)
{
    if (!PatchExifTiff(exif.data(), exif.size(), w, h, true)) exif.Clear();
}

int ExifTiffOrientation(const uint8_t* t, size_t n)
{
    if (n < 8 || !((t[0] == 'I' && t[1] == 'I') || (t[0] == 'M' && t[1] == 'M'))) return 1;
    const TiffView tv{const_cast<uint8_t*>(t), n, t[0] == 'I'};
    if (tv.R16(2) != 42) return 1;
    const size_t e = tv.Find(tv.R32(4), 0x0112);
    if (!e || e + 12 > n) return 1;
    const int o = tv.R16(e + 8);
    return o >= 1 && o <= 8 ? o : 1;
}

// As SetJpegOrientation does inside its segment: the value in place, or IFD0 again at the end with the tag added.
bool SetExifTiffOrientation(Buffer& tiff, int o)
{
    if (tiff.empty()) {
        static const uint8_t kAlone[26] = {'I', 'I', 0x2A, 0, 8, 0, 0, 0,                 // TIFF header, IFD0 at 8
                                           1, 0,                                         // one entry:
                                           0x12, 0x01, 3, 0, 1, 0, 0, 0, 1, 0, 0, 0,     // orientation, SHORT, 1, the value
                                           0, 0, 0, 0};                                  // no next IFD
        tiff.Resize(sizeof(kAlone));
        std::memcpy(tiff.data(), kAlone, sizeof(kAlone));
        tiff.data()[18] = uint8_t(o);
        return true;
    }
    uint8_t* t = tiff.data();
    const size_t size = tiff.size();
    if (size < 8 || !((t[0] == 'I' && t[1] == 'I') || (t[0] == 'M' && t[1] == 'M'))) return false;
    const TiffView tv{t, size, t[0] == 'I'};
    const uint32_t ifd0 = tv.R32(4);
    if (tv.R16(2) != 42 || ifd0 + 2 > size || ifd0 + 2 + size_t(tv.R16(ifd0)) * 12 + 4 > size) return false;
    const auto entry = [&](const TiffView& v, size_t e) {
        v.W16(e, 0x0112);
        v.W16(e + 2, 3);  // SHORT
        v.W32(e + 4, 1);
        v.W32(e + 8, 0);
        v.W16(e + 8, uint16_t(o));
    };
    if (const size_t e = tv.Find(ifd0, 0x0112)) {
        entry(tv, e);
        return true;
    }
    const uint16_t count = tv.R16(ifd0);
    if (count == 0xFFFF) return false;
    const size_t pad = size & 1, at = size + pad;  // IFDs start on a word
    const size_t grown = pad + 2 + (size_t(count) + 1) * 12 + 4;
    Buffer out(size + grown);
    uint8_t* nt = out.data();
    std::memcpy(nt, t, size);
    if (pad) nt[size] = 0;
    const TiffView nv{nt, size + grown, tv.le};
    nv.W16(at, uint16_t(count + 1));
    size_t w = at + 2;
    bool placed = false;
    for (uint16_t i = 0; i < count; ++i) {
        const size_t e = ifd0 + 2 + size_t(i) * 12;
        if (!placed && tv.R16(e) > 0x0112) {
            entry(nv, w);
            w += 12;
            placed = true;
        }
        std::memcpy(nt + w, t + e, 12);
        w += 12;
    }
    if (!placed) {
        entry(nv, w);
        w += 12;
    }
    std::memcpy(nt + w, t + ifd0 + 2 + size_t(count) * 12, 4);  // the next IFD, as it was
    nv.W32(4, uint32_t(at));
    tiff = std::move(out);
    return true;
}

bool SetJpegOrientationTag(Buffer& jpeg, int o, std::string& err)
{
    return Orientation(jpeg.data(), jpeg.size()) == o || SetJpegOrientation(jpeg, o, err);
}

} // namespace deneb
