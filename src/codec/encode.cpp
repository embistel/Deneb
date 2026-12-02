// Encoders used by Save / Copy: PNG (libspng), TIFF (libtiff), lossless HTJ2K .jph (OpenJPH).
// All keep the native precision (8/16-bit; float is saved as TIFF float).
#include "codec/codec.h"

#include <openjph/ojph_codestream.h>
#include <openjph/ojph_file.h>
#include <openjph/ojph_mem.h>
#include <openjph/ojph_params.h>
#include <spng.h>
#include <tiffio.h>

#include <algorithm>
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

bool EncodePng(const Image& img, Buffer& out, std::string& err)
{
    if (img.type == PixelType::F32) { err = "PNG cannot store float samples (save as TIFF)"; return false; }
    const uint32_t oc = PackedChannels(img);
    const bool wide = img.type == PixelType::U16;
    const size_t bps = wide ? 2 : 1;
    const size_t rowBytes = size_t(img.width) * oc * bps;
    std::vector<uint8_t> raw(rowBytes * img.height);
    for (uint32_t y = 0; y < img.height; ++y) {
        uint8_t* d = raw.data() + rowBytes * y;
        if (wide) {
            PackRow<uint16_t>(img, y, reinterpret_cast<uint16_t*>(d));  // SPNG_FMT_PNG takes host-endian samples
        } else {
            PackRow<uint8_t>(img, y, d);
        }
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
    if (wide && img.bitDepth < 16) {
        spng_sbit sb{};
        sb.grayscale_bits = sb.red_bits = sb.green_bits = sb.blue_bits = uint8_t(img.bitDepth);
        sb.alpha_bits = (oc == 2 || oc == 4) ? uint8_t(img.bitDepth) : 0;
        if (oc <= 2) sb.red_bits = sb.green_bits = sb.blue_bits = 0;
        else sb.grayscale_bits = 0;
        spng_set_sbit(ctx, &sb);
    }
    int r = spng_encode_image(ctx, raw.data(), raw.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    if (r) { err = std::string("PNG encode: ") + spng_strerror(r); return false; }
    size_t len = 0;
    int e = 0;
    void* buf = spng_get_png_buffer(ctx, &len, &e);
    if (!buf) { err = std::string("PNG encode: ") + spng_strerror(e); return false; }
    out.Resize(len);
    std::memcpy(out.data(), buf, len);
    free(buf);
    return true;
}

bool EncodeTiff(const Image& img, const std::wstring& path, std::string& err)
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
    std::vector<uint8_t> row(size_t(img.width) * oc * (bps / 8));
    bool ok = true;
    for (uint32_t y = 0; y < img.height && ok; ++y) {
        if (img.type == PixelType::U8) PackRow<uint8_t>(img, y, row.data());
        else if (img.type == PixelType::U16) PackRow<uint16_t>(img, y, reinterpret_cast<uint16_t*>(row.data()));
        else PackRow<float>(img, y, reinterpret_cast<float*>(row.data()));
        ok = TIFFWriteScanline(tif, row.data(), y, 0) >= 0;
    }
    TIFFClose(tif);
    if (!ok) err = "TIFF: write failed";
    return ok;
}

bool EncodeJph(const Image& img, Buffer& out, std::string& err)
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
        for (uint32_t y = 0; y < img.height; ++y) {
            for (uint32_t c = 0; c < nc; ++c) {
                const uint8_t* row = img.Row(y);
                for (uint32_t x = 0; x < img.width; ++x) {
                    const size_t i = size_t(x) * img.channels + next;
                    line->i32[x] = img.type == PixelType::U8 ? row[i] : reinterpret_cast<const uint16_t*>(row)[i];
                }
                line = cs.exchange(line, next);
            }
        }
        cs.flush();
        const size_t csBytes = size_t(mf.tell());
        // JPH boxes: signature, ftyp 'jph ', jp2h (ihdr + colr), jp2c.
        std::vector<uint8_t> hdr;
        auto put32 = [&](uint32_t v) { hdr.push_back(uint8_t(v >> 24)); hdr.push_back(uint8_t(v >> 16)); hdr.push_back(uint8_t(v >> 8)); hdr.push_back(uint8_t(v)); };
        auto type = [&](const char* t) { hdr.insert(hdr.end(), t, t + 4); };
        put32(12); type("jP  "); put32(0x0D0A870A);
        put32(20); type("ftyp"); type("jph "); put32(0); type("jph ");
        put32(8 + 22 + 15); type("jp2h");
        put32(22); type("ihdr"); put32(img.height); put32(img.width);
        hdr.push_back(uint8_t(nc >> 8)); hdr.push_back(uint8_t(nc)); hdr.push_back(uint8_t(bits - 1)); hdr.push_back(7); hdr.push_back(0); hdr.push_back(0);
        put32(15); type("colr"); hdr.push_back(1); hdr.push_back(0); hdr.push_back(0); put32(nc >= 3 ? 16 : 17);
        put32(uint32_t(csBytes + 8)); type("jp2c");
        out.Resize(hdr.size() + csBytes);
        std::memcpy(out.data(), hdr.data(), hdr.size());
        std::memcpy(out.data() + hdr.size(), mf.get_data(), csBytes);
        cs.close();
        return true;
    } catch (const std::exception& e) {
        err = std::string("JPH encode: ") + e.what();
        return false;
    }
}

} // namespace deneb
