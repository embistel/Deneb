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
#include <cstring>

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
}

bool ReadJpegFile(const std::wstring& path, Buffer& jpeg, std::string& err)
{
    Buffer file;
    if (!ReadWholeFile(path, file, err)) return false;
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
                      JpegCropInfo& kept, std::string& err, int orient)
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

} // namespace deneb
