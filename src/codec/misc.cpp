// Hand-written decoders: BMP (gray palettes stay gray; Luciora frames are 8-bit gray BMP), QOI, PNM/PAM/PFM.
#include "codec/codec.h"

#include <algorithm>
#include <cmath>

namespace deneb {

// ---------------------------------------------------------------- BMP
bool DecodeBmp(const uint8_t* d, size_t n, Image& out, std::string& err)
{
    if (n < 26 || d[0] != 'B' || d[1] != 'M') { err = "BMP: bad header"; return false; }
    const uint32_t offBits = ReadLE32(d + 10);
    const uint32_t hdr = ReadLE32(d + 14);
    int32_t w = 0, h = 0;
    uint16_t bpp = 0;
    uint32_t compression = 0, clrUsed = 0;
    uint32_t masks[4] = {0, 0, 0, 0};
    if (hdr == 12) {
        w = ReadLE16(d + 18);
        h = int16_t(ReadLE16(d + 20));
        bpp = ReadLE16(d + 24);
    } else if (hdr >= 40 && n >= 14 + hdr) {
        w = int32_t(ReadLE32(d + 18));
        h = int32_t(ReadLE32(d + 22));
        bpp = ReadLE16(d + 28);
        compression = ReadLE32(d + 30);
        clrUsed = ReadLE32(d + 46);
        if (compression == 3 || compression == 6) {  // BI_BITFIELDS / BI_ALPHABITFIELDS
            const uint8_t* mp = hdr >= 52 ? d + 54 : d + 14 + hdr;
            if (mp + 12 <= d + n) { masks[0] = ReadLE32(mp); masks[1] = ReadLE32(mp + 4); masks[2] = ReadLE32(mp + 8); }
            if ((hdr >= 56 || compression == 6) && mp + 16 <= d + n) masks[3] = ReadLE32(mp + 12);
        }
    } else {
        err = "BMP: unsupported header";
        return false;
    }
    if (compression == 1 || compression == 2 || compression == 4 || compression == 5) { err = "BMP: RLE/embedded (fallback)"; return false; }
    if (bpp != 1 && bpp != 2 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) {
        err = Format("BMP: %u bits per pixel", unsigned(bpp));
        return false;
    }
    const bool topDown = h < 0;
    const uint32_t W = uint32_t(w), H = topDown ? 0u - uint32_t(h) : uint32_t(h);
    if (w <= 0 || H == 0 || offBits >= n) { err = "BMP: bad dimensions"; return false; }
    const size_t pitch = ((size_t(W) * bpp + 31) / 32) * 4;
    if (offBits + pitch * (H - 1) + (size_t(W) * bpp + 7) / 8 > n) { err = "BMP: truncated"; return false; }
    const uint8_t* bits = d + offBits;
    auto srcRow = [&](uint32_t y) { return bits + size_t(topDown ? y : H - 1 - y) * pitch; };

    if (bpp <= 8) {
        // Palette: BGRX entries (BGR for the old 12-byte header).
        const uint32_t entries = clrUsed ? std::min<uint32_t>(clrUsed, 256) : (1u << bpp);
        const size_t entSize = hdr == 12 ? 3 : 4;
        const uint8_t* pal = d + 14 + hdr + ((compression == 3 && hdr == 40) ? 12 : 0);
        uint8_t lut[256][3] = {};
        bool gray = true, identity = true;
        for (uint32_t i = 0; i < 256; ++i) {
            if (i < entries && pal + (i + 1) * entSize <= d + n) {
                lut[i][0] = pal[i * entSize + 2];
                lut[i][1] = pal[i * entSize + 1];
                lut[i][2] = pal[i * entSize + 0];
            }
            if (i < entries) {
                gray &= lut[i][0] == lut[i][1] && lut[i][0] == lut[i][2];
                identity &= lut[i][0] == (bpp == 8 ? i : i * 255 / ((1u << bpp) - 1));
            }
        }
        if (gray) {
            out.Allocate(W, H, 1, PixelType::U8, 8);
            ParallelRange(H, 64, [&](size_t y0, size_t y1) {
                for (size_t y = y0; y < y1; ++y) {
                    const uint8_t* s = srcRow(uint32_t(y));
                    uint8_t* o = out.Row(uint32_t(y));
                    if (bpp == 8 && identity) { std::memcpy(o, s, W); continue; }
                    for (uint32_t x = 0; x < W; ++x) {
                        uint32_t idx = bpp == 8 ? s[x] : bpp == 4 ? (s[x >> 1] >> ((x & 1) ? 0 : 4)) & 15
                                                : bpp == 2 ? (s[x >> 2] >> (6 - 2 * (x & 3))) & 3 : (s[x >> 3] >> (7 - (x & 7))) & 1;
                        o[x] = lut[idx][0];
                    }
                }
            });
            out.details = identity && bpp == 8 ? "8-bit gray" : Format("%u-bit gray palette", bpp);
        } else {
            out.Allocate(W, H, 3, PixelType::U8, 8);
            ParallelRange(H, 64, [&](size_t y0, size_t y1) {
                for (size_t y = y0; y < y1; ++y) {
                    const uint8_t* s = srcRow(uint32_t(y));
                    uint8_t* o = out.Row(uint32_t(y));
                    for (uint32_t x = 0; x < W; ++x) {
                        uint32_t idx = bpp == 8 ? s[x] : bpp == 4 ? (s[x >> 1] >> ((x & 1) ? 0 : 4)) & 15
                                                : bpp == 2 ? (s[x >> 2] >> (6 - 2 * (x & 3))) & 3 : (s[x >> 3] >> (7 - (x & 7))) & 1;
                        o[x * 4] = lut[idx][0]; o[x * 4 + 1] = lut[idx][1]; o[x * 4 + 2] = lut[idx][2]; o[x * 4 + 3] = 255;
                    }
                }
            });
            out.details = Format("%u-bit palette", bpp);
        }
    } else if (bpp == 24) {
        out.Allocate(W, H, 3, PixelType::U8, 8);
        ParallelRange(H, 64, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1; ++y) {
                const uint8_t* s = srcRow(uint32_t(y));
                uint8_t* o = out.Row(uint32_t(y));
                for (uint32_t x = 0; x < W; ++x) { o[x * 4] = s[x * 3 + 2]; o[x * 4 + 1] = s[x * 3 + 1]; o[x * 4 + 2] = s[x * 3]; o[x * 4 + 3] = 255; }
            }
        });
        CollapseGrayRGB(out);
    } else if (bpp == 16 || bpp == 32) {
        if (compression == 0) {
            if (bpp == 16) { masks[0] = 0x7C00; masks[1] = 0x03E0; masks[2] = 0x001F; masks[3] = 0; }
            else { masks[0] = 0xFF0000; masks[1] = 0xFF00; masks[2] = 0xFF; masks[3] = 0; }
        }
        // Alpha only when a mask says so and the data actually uses it.
        bool alpha = masks[3] != 0;
        out.Allocate(W, H, alpha ? 4 : 3, PixelType::U8, 8);
        int shift[4], width[4];
        uint64_t maxf[4];  // a mask may be 32 bits wide
        for (int c = 0; c < 4; ++c) {
            uint32_t m = masks[c];
            shift[c] = 0; width[c] = 0;
            maxf[c] = 1;
            if (!m) continue;
            while (!(m & 1)) { m >>= 1; ++shift[c]; }
            while (m & 1) { m >>= 1; ++width[c]; }
            maxf[c] = (uint64_t(1) << width[c]) - 1;
        }
        ParallelRange(H, 64, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1; ++y) {
                const uint8_t* s = srcRow(uint32_t(y));
                uint8_t* o = out.Row(uint32_t(y));
                for (uint32_t x = 0; x < W; ++x) {
                    const uint32_t v = bpp == 16 ? ReadLE16(s + x * 2) : ReadLE32(s + x * 4);
                    for (int c = 0; c < 4; ++c) {
                        if (!width[c]) { o[x * 4 + c] = 255; continue; }
                        const uint64_t f = std::min<uint64_t>((v & masks[c]) >> shift[c], maxf[c]);  // (a mask with a gap)
                        o[x * 4 + c] = uint8_t((f * 255 + maxf[c] / 2) / maxf[c]);
                    }
                }
            }
        });
        if (alpha) {  // all-zero alpha means "unused"
            bool any = false;
            for (size_t i = 3; i < out.TotalBytes() && !any; i += 4) any = out.pixels.data()[i] != 0;
            if (!any) {
                for (size_t i = 3; i < out.TotalBytes(); i += 4) out.pixels.data()[i] = 255;
                out.srcChannels = 3;
            }
        }
        CollapseGrayRGB(out);
    } else {
        err = "BMP: unsupported bit depth";
        return false;
    }
    out.format = "BMP";
    out.decoder = "Deneb";
    return true;
}

// ---------------------------------------------------------------- QOI
bool DecodeQoi(const uint8_t* d, size_t n, Image& out, std::string& err)
{
    if (n < 22 || std::memcmp(d, "qoif", 4) != 0) { err = "QOI: bad header"; return false; }
    const uint32_t w = ReadBE32(d + 4), h = ReadBE32(d + 8);
    const uint8_t ch = d[12];
    if (!w || !h || (ch != 3 && ch != 4) || uint64_t(w) * h > (uint64_t(1) << 32)) { err = "QOI: bad header"; return false; }
    out.Allocate(w, h, ch, PixelType::U8, 8);
    uint8_t idx[64][4] = {};
    uint8_t px[4] = {0, 0, 0, 255};
    size_t p = 14;
    const size_t total = size_t(w) * h, end = n - 8;
    uint8_t* o = out.pixels.data();
    int run = 0;
    for (size_t i = 0; i < total; ++i) {
        if (run > 0) {
            --run;
        } else if (p < end) {
            const uint8_t b = d[p++];
            if (b == 0xFE) { px[0] = d[p]; px[1] = d[p + 1]; px[2] = d[p + 2]; p += 3; }
            else if (b == 0xFF) { px[0] = d[p]; px[1] = d[p + 1]; px[2] = d[p + 2]; px[3] = d[p + 3]; p += 4; }
            else if ((b & 0xC0) == 0x00) { std::memcpy(px, idx[b], 4); }
            else if ((b & 0xC0) == 0x40) {
                px[0] = uint8_t(px[0] + ((b >> 4) & 3) - 2);
                px[1] = uint8_t(px[1] + ((b >> 2) & 3) - 2);
                px[2] = uint8_t(px[2] + (b & 3) - 2);
            } else if ((b & 0xC0) == 0x80) {
                const uint8_t b2 = d[p++];
                const int vg = (b & 0x3F) - 32;
                px[0] = uint8_t(px[0] + vg - 8 + ((b2 >> 4) & 0x0F));
                px[1] = uint8_t(px[1] + vg);
                px[2] = uint8_t(px[2] + vg - 8 + (b2 & 0x0F));
            } else {
                run = b & 0x3F;
            }
            std::memcpy(idx[(px[0] * 3 + px[1] * 5 + px[2] * 7 + px[3] * 11) % 64], px, 4);
        }
        std::memcpy(o + i * 4, px, 4);
        if (ch == 3) o[i * 4 + 3] = 255;
    }
    CollapseGrayRGB(out);
    out.format = "QOI";
    out.decoder = "Deneb";
    return true;
}

// ---------------------------------------------------------------- PNM / PAM / PFM
namespace {
struct PnmReader {
    const uint8_t* d;
    size_t n, p = 0;
    void SkipSpace()
    {
        for (;;) {
            while (p < n && (d[p] == ' ' || d[p] == '\t' || d[p] == '\r' || d[p] == '\n')) ++p;
            if (p < n && d[p] == '#') { while (p < n && d[p] != '\n') ++p; continue; }
            break;
        }
    }
    bool Uint(uint32_t& v)
    {
        SkipSpace();
        if (p >= n || d[p] < '0' || d[p] > '9') return false;
        uint64_t x = 0;
        while (p < n && d[p] >= '0' && d[p] <= '9') { x = x * 10 + (d[p++] - '0'); if (x > 0xFFFFFFFFu) return false; }
        v = uint32_t(x);
        return true;
    }
    std::string Token()
    {
        SkipSpace();
        size_t b = p;
        while (p < n && d[p] > ' ') ++p;
        return std::string(reinterpret_cast<const char*>(d + b), p - b);
    }
};
}

bool DecodePnm(const uint8_t* d, size_t n, Image& out, std::string& err)
{
    if (n < 3 || d[0] != 'P') { err = "PNM: bad header"; return false; }
    const char kind = char(d[1]);
    PnmReader r{d, n, 2};
    uint32_t w = 0, h = 0, maxv = 1, depth = 0;
    if (kind == '7') {  // PAM
        std::string tupl;
        for (;;) {
            std::string t = r.Token();
            if (t.empty()) { err = "PAM: truncated header"; return false; }
            if (t == "ENDHDR") break;
            if (t == "WIDTH") r.Uint(w);
            else if (t == "HEIGHT") r.Uint(h);
            else if (t == "DEPTH") r.Uint(depth);
            else if (t == "MAXVAL") r.Uint(maxv);
            else if (t == "TUPLTYPE") tupl = r.Token();
        }
        if (r.p < n && (d[r.p] == '\n' || d[r.p] == '\r')) ++r.p;
    } else if (kind == 'f' || kind == 'F') {
        float scale = 0;
        if (!r.Uint(w) || !r.Uint(h)) { err = "PFM: bad header"; return false; }
        std::string s = r.Token();
        scale = float(atof(s.c_str()));
        ++r.p;
        const uint32_t ch = kind == 'F' ? 3 : 1;
        if (r.p + size_t(w) * h * ch * 4 > n) { err = "PFM: truncated"; return false; }
        out.Allocate(w, h, ch, PixelType::F32, 32);
        const bool bigEndian = scale > 0;
        for (uint32_t y = 0; y < h; ++y) {  // PFM rows are bottom-up
            const uint8_t* s = d + r.p + size_t(h - 1 - y) * w * ch * 4;
            float* o = reinterpret_cast<float*>(out.Row(y));
            for (uint32_t x = 0; x < w; ++x)
                for (uint32_t c = 0; c < out.channels; ++c) {
                    if (c >= ch) { o[x * out.channels + c] = 1.0f; continue; }
                    uint32_t u = bigEndian ? ReadBE32(s + (size_t(x) * ch + c) * 4) : ReadLE32(s + (size_t(x) * ch + c) * 4);
                    std::memcpy(&o[x * out.channels + c], &u, 4);
                }
        }
        out.format = "PFM";
        out.decoder = "Deneb";
        return true;
    } else {
        if (!r.Uint(w) || !r.Uint(h)) { err = "PNM: bad header"; return false; }
        if (kind != '1' && kind != '4' && !r.Uint(maxv)) { err = "PNM: bad maxval"; return false; }
        depth = (kind == '3' || kind == '6') ? 3 : 1;
        ++r.p;  // single whitespace before raster
    }
    if (!w || !h || !maxv || maxv > 65535 || !depth || depth > 4) { err = "PNM: unsupported header"; return false; }
    const bool wide = maxv > 255;
    uint32_t bits = 1;
    while ((1u << bits) - 1 < maxv) ++bits;
    out.Allocate(w, h, depth, wide ? PixelType::U16 : PixelType::U8, bits);
    const uint32_t oc = out.channels;
    const bool ascii = kind == '1' || kind == '2' || kind == '3';
    if (kind == '1' || kind == '4') {  // bitmap: 1 = black
        out.bitDepth = 8;
        const size_t rowBytes = (w + 7) / 8;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t bit;
                if (kind == '4') {
                    size_t pos = r.p + y * rowBytes + x / 8;
                    if (pos >= n) { err = "PBM: truncated"; return false; }
                    bit = (d[pos] >> (7 - (x & 7))) & 1;
                } else if (!r.Uint(bit)) { err = "PBM: truncated"; return false; }
                out.Row(y)[x] = bit ? 0 : 255;
            }
    } else {
        const size_t bps = wide ? 2 : 1;
        if (!ascii && r.p + size_t(w) * h * depth * bps > n) { err = "PNM: truncated"; return false; }
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t* o = out.Row(y);
            for (uint32_t x = 0; x < w; ++x)
                for (uint32_t c = 0; c < oc; ++c) {
                    uint32_t v = maxv;
                    if (c < depth) {
                        if (ascii) { if (!r.Uint(v)) { err = "PNM: truncated"; return false; } }
                        else {
                            const uint8_t* s = d + r.p + ((size_t(y) * w + x) * depth + c) * bps;
                            v = wide ? ReadBE16(s) : *s;
                        }
                    }
                    if (wide) reinterpret_cast<uint16_t*>(o)[size_t(x) * oc + c] = uint16_t(v);
                    else o[size_t(x) * oc + c] = uint8_t(v);
                }
        }
    }
    out.format = kind == '7' ? "PAM" : (kind == '1' || kind == '4') ? "PBM" : (kind == '2' || kind == '5') ? "PGM" : "PPM";
    out.decoder = "Deneb";
    if (depth >= 3) CollapseGrayRGB(out);
    return true;
}

} // namespace deneb
