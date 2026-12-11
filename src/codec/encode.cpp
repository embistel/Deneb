// Encoders used by Save / Copy: PNG (libspng), TIFF (libtiff), lossless HTJ2K .jph (OpenJPH).
// All keep the native precision (8/16-bit; float is saved as TIFF float). PNG carries the image's CICP colour
// (cICP) and the source file's ICC profile and EXIF; TIFF its ICC profile (see SourceMeta in codec.h).
#include "codec/codec.h"
#include "util.h"

#include <openjph/ojph_codestream.h>
#include <openjph/ojph_file.h>
#include <openjph/ojph_mem.h>
#include <openjph/ojph_params.h>
#include <spng.h>
#include <tiffio.h>
#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace deneb {

namespace {
// Interleaved copy without the RGB padding channel: returns channels written.
uint32_t PackedChannels(const Image& img) { return img.srcChannels == 3 ? 3 : img.channels; }

template <typename T>
void PackRow(const Image& img, uint32_t y, T* dst)
{
    const T* s = reinterpret_cast<const T*>(img.Row(y));
    const uint32_t oc = PackedChannels(img), ic = img.channels;
    for (uint32_t x = 0; x < img.width; ++x)
        for (uint32_t c = 0; c < oc; ++c) dst[size_t(x) * oc + c] = s[size_t(x) * ic + c];
}
}

// The ICC profile of meta that img can carry, trimmed to the size its header gives (JPEG segments may pad it).
static size_t FittingIcc(const SourceMeta* meta, const Image& img)
{
    return meta && IccFits(meta->icc, img) ? ReadBE32(meta->icc.data()) : 0;
}

bool EncodePng(const Image& img, Buffer& out, std::string& err, const SourceMeta* meta, Progress* progress)
{
    if (img.type == PixelType::F32) { err = "PNG cannot store float samples (save as TIFF)"; return false; }
    const uint32_t oc = PackedChannels(img);
    const bool wide = img.type == PixelType::U16;
    const size_t bps = wide ? 2 : 1;
    const size_t rowBytes = size_t(img.width) * oc * bps;
    // CICP colour (an HDR, BT.2020, Display P3 or sRGB tag of the source) goes into cICP. Its transfer function
    // reads samples as fractions of the full range, so 10/12-bit samples (Deneb keeps them as they are, 0..1023)
    // are scaled to 16 bits; without a tag they stay as they are, with sBIT, as before. Samples above the
    // significant bits (a PNG whose sBIT describes samples already scaled) are written as they are, with sBIT.
    const ColorInfo& c = img.color;
    const bool cicp = c.Tagged();
    const uint32_t bits = std::clamp<uint32_t>(img.bitDepth, 1, 16);
    const uint32_t vmax = (1u << bits) - 1;
    bool stretch = false;
    if (cicp && wide && bits < 16) {  // the largest sample (on every thread, in bands of rows) says which it is
        const uint32_t bands = (img.height + 63) / 64;
        std::vector<uint16_t> peaks(bands, 0);
        ParallelFor(bands, [&](size_t b) {
            uint16_t m = 0;
            for (uint32_t y = uint32_t(b) * 64, y1 = std::min(img.height, y + 64); y < y1; ++y) {
                const uint16_t* r = reinterpret_cast<const uint16_t*>(img.Row(y));
                for (uint32_t x = 0; x < img.width; ++x)
                    for (uint32_t c = 0; c < oc; ++c) m = std::max(m, r[size_t(x) * img.channels + c]);
            }
            peaks[b] = m;
        });
        stretch = *std::max_element(peaks.begin(), peaks.end()) <= vmax;
    }
    spng_ctx* ctx = spng_ctx_new(SPNG_CTX_ENCODER);
    struct Guard { spng_ctx* c; ~Guard() { spng_ctx_free(c); } } g{ctx};
    spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1);
    spng_set_option(ctx, SPNG_IMG_COMPRESSION_LEVEL, 6);
    spng_ihdr ihdr{};
    ihdr.width = img.width;
    ihdr.height = img.height;
    ihdr.bit_depth = uint8_t(wide ? 16 : 8);
    ihdr.color_type = uint8_t(oc == 1 ? SPNG_COLOR_TYPE_GRAYSCALE : oc == 2 ? SPNG_COLOR_TYPE_GRAYSCALE_ALPHA
                              : oc == 3 ? SPNG_COLOR_TYPE_TRUECOLOR : SPNG_COLOR_TYPE_TRUECOLOR_ALPHA);
    spng_set_ihdr(ctx, &ihdr);
    // The source's ICC profile (when it is one these pixels can carry) and EXIF (orientation 1: the pixels are
    // written as shown). libspng keeps pointers to both until the image is encoded below.
    spng_iccp iccp{};
    if (const size_t n = FittingIcc(meta, img)) {
        std::strcpy(iccp.profile_name, "ICC profile");
        iccp.profile_len = n;
        iccp.profile = reinterpret_cast<char*>(const_cast<uint8_t*>(meta->icc.data()));
        spng_set_iccp(ctx, &iccp);
    }
    Buffer exifData;
    spng_exif exif{};
    if (meta && !meta->exif.empty()) {
        exifData.Resize(meta->exif.size());
        std::memcpy(exifData.data(), meta->exif.data(), exifData.size());
        PatchExifForSave(exifData, img.width, img.height);
        if (!exifData.empty()) {
            exif.length = exifData.size();
            exif.data = reinterpret_cast<char*>(exifData.data());
            spng_set_exif(ctx, &exif);
        }
    }
    if (wide && bits < 16 && !stretch) {
        spng_sbit sb{};
        sb.grayscale_bits = sb.red_bits = sb.green_bits = sb.blue_bits = uint8_t(img.bitDepth);
        sb.alpha_bits = (oc == 2 || oc == 4) ? uint8_t(img.bitDepth) : 0;
        if (oc <= 2) sb.red_bits = sb.green_bits = sb.blue_bits = 0;
        else sb.grayscale_bits = 0;
        spng_set_sbit(ctx, &sb);
    }
    // Row by row (each packed as it goes in: no copy of the whole image), so that progress moves and a cancel stops it.
    int r = spng_encode_image(ctx, nullptr, 0, SPNG_FMT_PNG, SPNG_ENCODE_PROGRESSIVE | SPNG_ENCODE_FINALIZE);
    if (r) { err = std::string("PNG encode: ") + spng_strerror(r); return false; }
    if (progress) progress->SetTotal(img.height);
    std::vector<uint8_t> row(rowBytes);
    for (uint32_t y = 0; y < img.height; ++y) {
        if (wide) {
            uint16_t* s = reinterpret_cast<uint16_t*>(row.data());
            PackRow<uint16_t>(img, y, s);  // SPNG_FMT_PNG takes host-endian samples
            if (stretch)
                for (size_t i = 0, n = size_t(img.width) * oc; i < n; ++i) s[i] = uint16_t((uint32_t(s[i]) * 65535u + vmax / 2) / vmax);
        } else {
            PackRow<uint8_t>(img, y, row.data());
        }
        r = spng_encode_row(ctx, row.data(), rowBytes);
        if (r == SPNG_EOI ? y + 1 < img.height : r != 0) { err = std::string("PNG encode: ") + spng_strerror(r); return false; }
        if (progress) {
            progress->Add(1);
            if (progress->Cancelled()) { err = "cancelled"; return false; }
        }
    }
    size_t len = 0;
    int e = 0;
    void* buf = spng_get_png_buffer(ctx, &len, &e);
    if (!buf) { err = std::string("PNG encode: ") + spng_strerror(e); return false; }
    // cICP (libspng 0.7 has no writer for it) right after IHDR: before PLTE and IDAT, as the chunk must be.
    // Matrix 0 and full range: the samples are RGB (or gray), decoded to the full range.
    const auto* png = static_cast<const uint8_t*>(buf);
    const bool insert = cicp && len >= 33 && !std::memcmp(png + 12, "IHDR", 4);
    out.Resize(len + (insert ? 16 : 0));
    if (insert) {
        uint8_t chunk[16] = {0, 0, 0, 4, 'c', 'I', 'C', 'P', c.primaries, c.transfer, 0, 1};
        const uint32_t crc = uint32_t(crc32(0, chunk + 4, 8));
        for (int i = 0; i < 4; ++i) chunk[12 + i] = uint8_t(crc >> (24 - 8 * i));
        std::memcpy(out.data(), png, 33);
        std::memcpy(out.data() + 33, chunk, 16);
        std::memcpy(out.data() + 49, png + 33, len - 33);
    } else {
        std::memcpy(out.data(), png, len);
    }
    free(buf);
    return true;
}

bool EncodeTiff(const Image& img, const std::wstring& path, std::string& err, const SourceMeta* meta, Progress* progress)
{
    TIFF* tif = TIFFOpenW(path.c_str(), "w");
    if (!tif) { err = "TIFF: cannot create file"; return false; }
    const uint32_t oc = PackedChannels(img);
    const uint16_t bps = uint16_t(BytesPerSample(img.type) * 8);
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, img.width);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, img.height);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(oc));
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps);
    TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, uint16_t(img.type == PixelType::F32 ? SAMPLEFORMAT_IEEEFP : SAMPLEFORMAT_UINT));
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, uint16_t(oc >= 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK));
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
    TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t(COMPRESSION_ADOBE_DEFLATE));
    TIFFSetField(tif, TIFFTAG_PREDICTOR, uint16_t(img.type == PixelType::F32 ? 3 : 2));
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(tif, 0));
    if (oc == 2 || oc == 4) {
        uint16_t extra = EXTRASAMPLE_UNASSALPHA;
        TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, uint16_t(1), &extra);
    }
    if (const size_t n = FittingIcc(meta, img)) TIFFSetField(tif, TIFFTAG_ICCPROFILE, uint32_t(n), meta->icc.data());
    std::vector<uint8_t> row(size_t(img.width) * oc * (bps / 8));
    bool ok = true, cancelled = false;
    if (progress) progress->SetTotal(img.height);
    for (uint32_t y = 0; y < img.height && ok; ++y) {
        if (img.type == PixelType::U8) PackRow<uint8_t>(img, y, row.data());
        else if (img.type == PixelType::U16) PackRow<uint16_t>(img, y, reinterpret_cast<uint16_t*>(row.data()));
        else PackRow<float>(img, y, reinterpret_cast<float*>(row.data()));
        ok = TIFFWriteScanline(tif, row.data(), y, 0) >= 0;
        if (progress) {
            progress->Add(1);
            if (progress->Cancelled()) ok = !(cancelled = true);
        }
    }
    TIFFClose(tif);
    if (!ok) err = cancelled ? "cancelled" : "TIFF: write failed";
    return ok;
}

bool EncodeJph(const Image& img, Buffer& out, std::string& err, Progress* progress)
{
    if (img.type == PixelType::F32) { err = "JPH export supports 8/16-bit integer images"; return false; }
    const uint32_t nc = PackedChannels(img);
    const uint32_t bits = img.type == PixelType::U8 ? 8 : std::clamp<uint32_t>(img.bitDepth, 9, 16);
    try {
        ojph::codestream cs;
        ojph::param_siz siz = cs.access_siz();
        siz.set_image_extent(ojph::point(img.width, img.height));
        siz.set_num_components(nc);
        for (uint32_t c = 0; c < nc; ++c) siz.set_component(c, ojph::point(1, 1), bits, false);
        siz.set_image_offset(ojph::point(0, 0));
        siz.set_tile_size(ojph::size(std::min(img.width, 4096u), std::min(img.height, 4096u)));
        siz.set_tile_offset(ojph::point(0, 0));
        ojph::param_cod cod = cs.access_cod();
        cod.set_reversible(true);
        cod.set_color_transform(nc >= 3);
        cod.set_num_decomposition(5);
        cod.set_block_dims(64, 64);
        cod.set_progression_order("RPCL");
        cs.set_planar(false);
        ojph::mem_outfile mf;
        mf.open();
        cs.write_headers(&mf);
        ojph::ui32 next = 0;
        ojph::line_buf* line = cs.exchange(nullptr, next);
        if (progress) progress->SetTotal(img.height);
        for (uint32_t y = 0; y < img.height; ++y) {
            for (uint32_t c = 0; c < nc; ++c) {
                const uint8_t* row = img.Row(y);
                for (uint32_t x = 0; x < img.width; ++x) {
                    const size_t i = size_t(x) * img.channels + next;
                    line->i32[x] = img.type == PixelType::U8 ? row[i] : reinterpret_cast<const uint16_t*>(row)[i];
                }
                line = cs.exchange(line, next);
            }
            if (progress) {
                progress->Add(1);
                if (progress->Cancelled()) { err = "cancelled"; return false; }
            }
        }
        cs.flush();
        WrapJphBoxes(out, img.width, img.height, nc, bits, mf.get_data(), size_t(mf.tell()));
        cs.close();
        return true;
    } catch (const std::exception& e) {
        err = std::string("JPH encode: ") + e.what();
        return false;
    }
}

void WrapJphBoxes(Buffer& out, uint32_t width, uint32_t height, uint32_t components, uint32_t precision,
                  const uint8_t* codestream, size_t bytes)
{
    out.Resize(85 + bytes);  // 12 (signature) + 20 (ftyp) + 8 + 22 + 15 (jp2h) + 8 (jp2c)
    uint8_t* p = out.data();
    auto put32 = [&](uint32_t v) { p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v); p += 4; };
    auto type = [&](const char* t) { std::memcpy(p, t, 4); p += 4; };
    put32(12); type("jP  "); put32(0x0D0A870A);
    put32(20); type("ftyp"); type("jph "); put32(0); type("jph ");
    put32(8 + 22 + 15); type("jp2h");
    put32(22); type("ihdr"); put32(height); put32(width);
    *p++ = uint8_t(components >> 8); *p++ = uint8_t(components); *p++ = uint8_t(precision - 1); *p++ = 7; *p++ = 0; *p++ = 0;
    put32(15); type("colr"); *p++ = 1; *p++ = 0; *p++ = 0; put32(components >= 3 ? 16 : 17);
    put32(uint32_t(bytes + 8)); type("jp2c");
    std::memcpy(p, codestream, bytes);
}

} // namespace deneb
