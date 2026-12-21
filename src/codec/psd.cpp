// PSD in gray (a duotone read as its gray, as Adobe's specification allows) or CMYK, 8 or 16 bits a sample: the merged
// image at the end of the file, raw or PackBits (RLE), its rows decoded on every thread. RGB stays with stb_image
// (codec/stb.cpp). CMYK is kept as its four inks (cmyk.h), drawn through the CMYK profile among the image resources
// (ID 1039, read by ReadSourceMeta); a gray picture's gray profile is used as any file's is (the loader's TakeIcc).
#include "codec/codec.h"
#include "cmyk.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

namespace deneb {

namespace {
// One row of PackBits: a signed count c, then c + 1 bytes as they are (0..127) or the next byte 1 - c times (-1..-127);
// -128 is nothing. False when the row's bytes end first, or a run would go past the row.
bool UnpackBits(const uint8_t* s, size_t n, uint8_t* out, size_t want)
{
    size_t i = 0, o = 0;
    while (o < want) {
        if (i >= n) return false;
        const int c = int8_t(s[i++]);
        if (c >= 0) {
            const size_t run = size_t(c) + 1;
            if (run > n - i || run > want - o) return false;
            std::memcpy(out + o, s + i, run);
            i += run;
            o += run;
        } else if (c != -128) {
            const size_t run = size_t(1 - c);
            if (i >= n || run > want - o) return false;
            std::memset(out + o, s[i++], run);
            o += run;
        }
    }
    return true;
}
}  // namespace

bool DecodePsd(const uint8_t* d, size_t n, Image& out, std::string& err)
{
    enum : uint32_t { kGray = 1, kRgb = 3, kCmyk = 4, kDuotone = 8 };
    if (n < 26 || std::memcmp(d, "8BPS", 4)) { err = "PSD: bad header"; return false; }
    const uint32_t version = ReadBE16(d + 4), chans = ReadBE16(d + 12);
    const uint32_t h = ReadBE32(d + 14), w = ReadBE32(d + 18), depth = ReadBE16(d + 22), mode = ReadBE16(d + 24);
    if (mode == kRgb) return false;  // stb_image's (its error, when it cannot)
    static const char* kModes[] = {"bitmap", "gray", "indexed", "RGB", "CMYK", "?", "?", "multichannel", "duotone", "Lab"};
    const char* modeName = mode < 10 ? kModes[mode] : "?";
    if (version != 1) { err = "PSD: large document format (PSB)"; return false; }
    if (mode != kGray && mode != kDuotone && mode != kCmyk) { err = Format("PSD: %s colour mode", modeName); return false; }
    if (depth != 8 && depth != 16) { err = Format("PSD: %u-bit %s", depth, modeName); return false; }
    const bool cmyk = mode == kCmyk;
    if (!w || !h || w > 300000 || h > 300000 || chans < (cmyk ? 4u : 1u)) { err = "PSD: bad dimensions"; return false; }

    // Colour mode data (a duotone's specification), image resources, layer and mask information: each a 4-byte length.
    size_t p = 26;
    int layers = 0;
    for (int section = 0; section < 3; ++section) {
        if (n - p < 4) { err = "PSD: truncated"; return false; }
        const size_t len = ReadBE32(d + p);
        if (len > n - p - 4) { err = "PSD: truncated"; return false; }
        // A negative layer count: the merged image's first extra channel is its transparency.
        if (section == 2 && len >= 6 && ReadBE32(d + p + 4) >= 2) layers = int16_t(ReadBE16(d + p + 8));
        p += 4 + len;
    }
    if (n - p < 2) { err = "PSD: no merged image"; return false; }
    const uint32_t compression = ReadBE16(d + p);
    p += 2;
    if (compression > 1) { err = Format("PSD: merged image compression %u", compression); return false; }

    // The planes shown: CMYK's four inks; gray and its transparency. Other extra channels (masks, spot colours) are
    // left out.
    const bool alpha = !cmyk && layers < 0 && chans >= 2;
    const uint32_t planes = cmyk ? 4 : alpha ? 2 : 1;
    const size_t bps = depth / 8, rowBytes = size_t(w) * bps;
    // Where each shown plane's rows start, and how long they are (raw: all rowBytes, one after the other).
    std::vector<size_t> at(size_t(planes) * h), len(size_t(planes) * h, rowBytes);
    if (compression == 0) {
        if (rowBytes * h * planes > n - p) { err = "PSD: truncated"; return false; }
        for (size_t i = 0; i < at.size(); ++i) at[i] = p + i * rowBytes;
    } else {
        // A byte count for every row of every channel (2 bytes each), then the rows, plane after plane.
        const size_t counts = size_t(chans) * h * 2;
        if (counts > n - p) { err = "PSD: truncated"; return false; }
        size_t q = p + counts;
        for (size_t i = 0; i < at.size(); ++i) {
            len[i] = ReadBE16(d + p + i * 2);
            at[i] = q;
            q += len[i];
        }
        if (q > n) { err = "PSD: truncated"; return false; }
    }

    const PixelType type = depth == 16 ? PixelType::U16 : PixelType::U8;
    out.Allocate(w, h, cmyk ? 3 : planes, type, depth);  // (CMYK: its four samples, looking like RGB)
    const uint32_t outCh = out.channels;
    std::atomic<bool> bad{false};
    ParallelRange(h, 16, [&](size_t y0, size_t y1) {
        std::vector<uint8_t> tmp(compression ? rowBytes * planes : 0);
        const uint8_t* row[4] = {};
        for (size_t y = y0; y < y1 && !bad.load(std::memory_order_relaxed); ++y) {
            for (uint32_t c = 0; c < planes; ++c) {
                const size_t i = size_t(c) * h + y;
                if (!compression) {
                    row[c] = d + at[i];
                } else if (UnpackBits(d + at[i], len[i], tmp.data() + c * rowBytes, rowBytes)) {
                    row[c] = tmp.data() + c * rowBytes;
                } else {
                    bad = true;
                    return;
                }
            }
            uint8_t* o = out.Row(uint32_t(y));
            // Ink stored as Photoshop keeps it, inverted (the most a sample holds: no ink).
            if (type == PixelType::U8) {
                if (planes == 1) { std::memcpy(o, row[0], w); continue; }
                for (uint32_t x = 0; x < w; ++x)
                    for (uint32_t c = 0; c < planes; ++c) o[size_t(x) * outCh + c] = cmyk ? uint8_t(255 - row[c][x]) : row[c][x];
            } else {
                uint16_t* o16 = reinterpret_cast<uint16_t*>(o);
                for (uint32_t x = 0; x < w; ++x)
                    for (uint32_t c = 0; c < planes; ++c) {
                        const uint16_t v = ReadBE16(row[c] + size_t(x) * 2);
                        o16[size_t(x) * outCh + c] = cmyk ? uint16_t(65535 - v) : v;
                    }
            }
        }
    });
    if (bad) { err = "PSD: corrupt RLE data"; return false; }
    if (cmyk) {
        SourceMeta meta;
        ReadSourceMeta(d, n, L"image.psd", meta);
        out.cmyk = CmykTable::For(meta.icc.data(), meta.icc.size());
    }
    out.format = "PSD";
    out.decoder = "Deneb";
    out.details = std::string(mode == kDuotone ? "duotone (its gray)" : modeName) + (compression ? ", RLE" : ", raw") +
                  (chans > planes ? Format(", %u extra channel%s not shown", chans - planes, chans - planes > 1 ? "s" : "") : "");
    return true;
}

} // namespace deneb
