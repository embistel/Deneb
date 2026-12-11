// PNG via libspng (8/16-bit, sBIT significant bits, palette -> gray when the palette is gray).
#include "codec/codec.h"

#include <spng.h>

namespace deneb {

bool DecodePng(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    spng_ctx* ctx = spng_ctx_new(0);
    if (!ctx) { err = "PNG: out of memory"; return false; }
    struct Guard { spng_ctx* c; ~Guard() { spng_ctx_free(c); } } guard{ctx};
    spng_set_crc_action(ctx, SPNG_CRC_USE, SPNG_CRC_USE);
    spng_set_image_limits(ctx, 1u << 30, 1u << 30);
    spng_set_chunk_limits(ctx, 1u << 30, 1u << 30);
    spng_set_png_buffer(ctx, data, size);
    spng_ihdr ihdr{};
    int r = spng_get_ihdr(ctx, &ihdr);
    if (r) { err = std::string("PNG: ") + spng_strerror(r); return false; }

    spng_trns trns{};
    const bool hasTrns = spng_get_trns(ctx, &trns) == 0;
    uint32_t bits = ihdr.bit_depth;
    spng_sbit sbit{};
    const bool hasSbit = spng_get_sbit(ctx, &sbit) == 0;

    const bool grayType = ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE || ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE_ALPHA;
    bool grayPalette = false;
    spng_plte plte{};
    if (ihdr.color_type == SPNG_COLOR_TYPE_INDEXED && spng_get_plte(ctx, &plte) == 0 && !hasTrns) {
        grayPalette = plte.n_entries > 0;
        for (uint32_t i = 0; i < plte.n_entries && grayPalette; ++i)
            grayPalette = plte.entries[i].red == plte.entries[i].green && plte.entries[i].red == plte.entries[i].blue;
    }

    if (grayType && ihdr.bit_depth == 16) {
        // Native 16-bit gray(+alpha); SPNG_FMT_PNG is host-endian (SPNG_FMT_RAW would be big-endian).
        const bool alpha = ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE_ALPHA;
        out.Allocate(ihdr.width, ihdr.height, alpha ? 2 : 1, PixelType::U16, 16);
        r = spng_decode_image(ctx, out.pixels.data(), out.TotalBytes(), SPNG_FMT_PNG, 0);
        if (r) { err = std::string("PNG: ") + spng_strerror(r); return false; }
        if (hasSbit && sbit.grayscale_bits >= 1 && sbit.grayscale_bits <= 16) bits = sbit.grayscale_bits;
        out.bitDepth = bits;
    } else if ((grayType && !hasTrns) || grayPalette) {
        const bool alpha = ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE_ALPHA;
        if (alpha) {
            out.Allocate(ihdr.width, ihdr.height, 2, PixelType::U8, 8);
            r = spng_decode_image(ctx, out.pixels.data(), out.TotalBytes(), SPNG_FMT_GA8, 0);
        } else if (grayPalette) {
            // Decode RGB8, keep the red channel.
            Buffer tmp(size_t(ihdr.width) * ihdr.height * 3);
            r = spng_decode_image(ctx, tmp.data(), tmp.size(), SPNG_FMT_RGB8, 0);
            if (!r) {
                out.Allocate(ihdr.width, ihdr.height, 1, PixelType::U8, 8);
                const size_t n = size_t(ihdr.width) * ihdr.height;
                for (size_t i = 0; i < n; ++i) out.pixels.data()[i] = tmp.data()[i * 3];
                out.details = "palette (gray)";
            }
        } else {
            out.Allocate(ihdr.width, ihdr.height, 1, PixelType::U8, 8);
            r = spng_decode_image(ctx, out.pixels.data(), out.TotalBytes(), SPNG_FMT_G8, 0);
            if (hasSbit && sbit.grayscale_bits >= 1 && sbit.grayscale_bits < 8 && ihdr.bit_depth == 8) out.bitDepth = 8;
        }
        if (r) { err = std::string("PNG: ") + spng_strerror(r); return false; }
        if (ihdr.bit_depth < 8 && !grayPalette) out.details = Format("%u-bit gray", ihdr.bit_depth);
    } else {
        const bool wide = ihdr.bit_depth == 16;
        out.Allocate(ihdr.width, ihdr.height, 4, wide ? PixelType::U16 : PixelType::U8, wide ? 16 : 8);
        const bool alpha = ihdr.color_type == SPNG_COLOR_TYPE_TRUECOLOR_ALPHA || ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE_ALPHA || hasTrns;
        out.srcChannels = alpha ? 4 : 3;
        r = spng_decode_image(ctx, out.pixels.data(), out.TotalBytes(), wide ? SPNG_FMT_RGBA16 : SPNG_FMT_RGBA8, SPNG_DECODE_TRNS);
        if (r) { err = std::string("PNG: ") + spng_strerror(r); return false; }
        if (wide && hasSbit && sbit.red_bits >= 1 && sbit.red_bits <= 16) out.bitDepth = std::max({sbit.red_bits, sbit.green_bits, sbit.blue_bits}) ;
        if (ihdr.color_type == SPNG_COLOR_TYPE_INDEXED) out.details = "palette";
        if (grayType) CollapseGrayRGB(out);
    }
    // Chunks before the image data (libspng 0.7 does not expose these):
    //  acTL  animated PNG: only the default image was decoded; say so (callers that must not lose data check it)
    //  cICP  CICP colour (PQ/HLG/BT.2020), cLLi / mDCv  content light level / mastering display peak
    //  eXIf  its orientation tag, followed as a JPEG's is (a still image: an animation's frames are not turned)
    float masteringPeak = 0;
    int orientation = 1;
    for (size_t p = 8; p + 8 <= size;) {
        const uint32_t len = ReadBE32(data + p);
        const uint8_t* type = data + p + 4;
        if (!std::memcmp(type, "IDAT", 4) || len > size - p - 8) break;
        const uint8_t* body = data + p + 8;
        if (!std::memcmp(type, "acTL", 4)) {
            out.animated = true;
            out.frameCount = len >= 8 ? ReadBE32(body) : 0;
            out.details += out.details.empty() ? "animated" : ", animated";
            if (out.frameCount) out.details += Format(", %u frames", out.frameCount);
        } else if (!std::memcmp(type, "cICP", 4) && len == 4) {
            out.color.primaries = body[0];
            out.color.transfer = body[1];
            out.color.matrix = body[2];
            out.color.fullRange = body[3] != 0;
        } else if (!std::memcmp(type, "cLLi", 4) && len == 8 && ReadBE32(body)) {
            out.color.peakNits = ReadBE32(body) / 10000.0f;
        } else if (!std::memcmp(type, "mDCv", 4) && len == 24) {
            masteringPeak = ReadBE32(body + 16) / 10000.0f;
        } else if (!std::memcmp(type, "eXIf", 4)) {
            Buffer exif;
            if (TakeExif(body, len, exif)) orientation = ExifTiffOrientation(exif.data(), exif.size());
        }
        p += size_t(len) + 12;
    }
    if (out.color.peakNits <= 0 && masteringPeak > 0) out.color.peakNits = masteringPeak;
    if (orientation != 1 && !out.animated) {
        ApplyOrientation(out, orientation);
        out.orientation = orientation;
    }
    out.format = "PNG";
    out.decoder = "libspng";
    return true;
}

void PngSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta)
{
    spng_ctx* ctx = spng_ctx_new(0);
    if (!ctx) return;
    struct Guard { spng_ctx* c; ~Guard() { spng_ctx_free(c); } } guard{ctx};
    spng_set_crc_action(ctx, SPNG_CRC_USE, SPNG_CRC_USE);
    spng_set_chunk_limits(ctx, 1u << 30, 1u << 30);
    spng_set_png_buffer(ctx, data, size);
    spng_ihdr ihdr{};
    if (spng_get_ihdr(ctx, &ihdr)) return;  // reads the chunks before the image data, and no further
    spng_iccp iccp{};
    if (!spng_get_iccp(ctx, &iccp) && iccp.profile && iccp.profile_len) {
        meta.icc.Resize(iccp.profile_len);
        std::memcpy(meta.icc.data(), iccp.profile, iccp.profile_len);
    }
    spng_exif exif{};
    if (!spng_get_exif(ctx, &exif) && exif.data && exif.length)
        TakeExif(reinterpret_cast<const uint8_t*>(exif.data), exif.length, meta.exif);
}

} // namespace deneb
