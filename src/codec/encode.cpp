// Encoders used by Save / Copy: PNG (libspng), TIFF (libtiff), lossless HTJ2K .jph (OpenJPH), and the lossy ones,
// JPEG (libjpeg-turbo) and WebP (libwebp); JPEG XL (libjxl), lossless or at a quality, and BMP.
// PNG, TIFF and JPH keep the native precision (8/16-bit; float is saved as TIFF float); JPEG, WebP and BMP are 8-bit,
// JPEG XL 8/16-bit. PNG carries the image's CICP colour (cICP) and the source file's ICC profile and EXIF; TIFF, JPEG,
// WebP and JPEG XL its ICC profile and EXIF (see SourceMeta in codec.h); BMP none of them. CMYK (cmyk.h) stays CMYK in
// TIFF and JPEG; PNG, WebP, JPEG XL, BMP and JPH get the sRGB it is shown as.
#include "codec/codec.h"
#include "cmyk.h"
#include "geo.h"
#include "util.h"

#include <cstdio>  // jpeglib.h needs FILE
#include <jpeglib.h>
#include <jxl/codestream_header.h>
#include <jxl/color_encoding.h>
#include <jxl/encode.h>
#include <jxl/thread_parallel_runner.h>
#include <openjph/ojph_codestream.h>
#include <openjph/ojph_file.h>
#include <openjph/ojph_mem.h>
#include <openjph/ojph_params.h>
#include <spng.h>
#include <tiffio.h>
#include <webp/encode.h>
#include <webp/mux.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <csetjmp>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace deneb {

// A camera RAW's mosaic (one sample a pixel) is developed before it is written: the developed image carries the
// colour tag, format and source times of the mosaic. CMYK inks (cmyk.h) go to a format that has no CMYK (PNG, WebP,
// JPH) as the sRGB they are shown as (their profile is not written with them: they are sRGB now).
static bool DevelopIfRaw(const Image& img, ImagePtr& developed)
{
    if (img.IsCmyk()) {
        developed = CmykToRgbImage(img);
        return developed != nullptr;
    }
    if (!img.IsRawBayer()) return true;
    developed = DevelopRawImage(img);
    return developed != nullptr;
}

namespace {
// Interleaved copy without the RGB padding channel: returns channels written (CMYK: its four inks).
uint32_t PackedChannels(const Image& img) { return img.srcChannels == 3 && !img.IsCmyk() ? 3 : img.channels; }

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

// The EXIF of meta for a re-encoded image of img's size (PatchExifForSave), into exif, with meta's orientation (an
// EXIF of that tag alone when there is none); empty when there is nothing to write.
static void SavedExif(const SourceMeta* meta, const Image& img, Buffer& exif)
{
    exif.Clear();
    if (!meta) return;
    if (!meta->exif.empty()) {
        exif.Resize(meta->exif.size());
        std::memcpy(exif.data(), meta->exif.data(), exif.size());
        PatchExifForSave(exif, img.width, img.height);
    }
    if (meta->orientation > 1 && meta->orientation <= 8 && !SetExifTiffOrientation(exif, meta->orientation)) {
        exif.Clear();
        SetExifTiffOrientation(exif, meta->orientation);
    }
}

namespace {
// Row y of img as 8-bit samples into dst: gray (outCh 1), RGB (3) or RGBA (4). 9..16-bit samples are scaled to 8
// bits (rounded); where the image has alpha and outCh has none (1, 3), it is laid over white. outCh 1 only for a
// gray image.
template <typename T>
void Row8T(const Image& img, uint32_t y, uint32_t outCh, uint8_t* dst)
{
    const T* s = reinterpret_cast<const T*>(img.Row(y));
    const uint32_t ic = img.channels, sc = img.srcChannels;
    const bool alpha = sc == 2 || sc == 4, gray = sc <= 2;
    const uint32_t vmax = sizeof(T) == 1 ? 255u : (1u << std::clamp<uint32_t>(img.bitDepth, 1, 16)) - 1;
    const auto to8 = [vmax](uint32_t v) -> uint32_t {
        if constexpr (sizeof(T) == 1) return v;
        else return (std::min(v, vmax) * 255u + vmax / 2) / vmax;
    };
    for (uint32_t x = 0; x < img.width; ++x, s += ic) {
        uint32_t r, g, b;
        if (gray) r = g = b = to8(s[0]);
        else { r = to8(s[0]); g = to8(s[1]); b = to8(s[2]); }
        const uint32_t a = alpha ? to8(s[sc - 1]) : 255u;
        if (outCh == 4) {
            dst[0] = uint8_t(r); dst[1] = uint8_t(g); dst[2] = uint8_t(b); dst[3] = uint8_t(a);
            dst += 4;
            continue;
        }
        if (a < 255) {
            const uint32_t white = 255u * (255u - a);
            r = (r * a + white + 127) / 255; g = (g * a + white + 127) / 255; b = (b * a + white + 127) / 255;
        }
        if (outCh == 1) {
            *dst++ = uint8_t(r);
        } else {
            dst[0] = uint8_t(r); dst[1] = uint8_t(g); dst[2] = uint8_t(b);
            dst += 3;
        }
    }
}

void Row8(const Image& img, uint32_t y, uint32_t outCh, uint8_t* dst)
{
    if (img.type == PixelType::U8) Row8T<uint8_t>(img, y, outCh, dst);
    else Row8T<uint16_t>(img, y, outCh, dst);
}

// What 8-bit JPEG and WebP cannot hold (empty: img can go).
std::string Lossy8Refusal(const Image& img, const char* format)
{
    if (img.type == PixelType::F32) return Format("%s cannot store float samples (save as TIFF)", format);
    if (img.color.IsHdr()) return Format("8-bit %s cannot hold an HDR image (save as PNG, which keeps it)", format);
    return {};
}
}  // namespace

bool EncodePng(const Image& img, Buffer& out, std::string& err, const SourceMeta* meta, Progress* progress)
{
    if (img.IsRawBayer() || img.IsCmyk()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "PNG encode: the RAW could not be developed"; return false; }
        return EncodePng(*developed, out, err, meta, progress);
    }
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
    SavedExif(meta, img, exifData);
    if (!exifData.empty()) {
        exif.length = exifData.size();
        exif.data = reinterpret_cast<char*>(exifData.data());
        spng_set_exif(ctx, &exif);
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

namespace {
// GeoTIFF's tags and GDAL's, which libtiff does not know.
void AddGeoFields(TIFF* tif)
{
    static const TIFFFieldInfo kFields[] = {
        {33550, -1, -1, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1, const_cast<char*>("ModelPixelScale")},
        {33922, -1, -1, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1, const_cast<char*>("ModelTiepoint")},
        {34264, -1, -1, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1, const_cast<char*>("ModelTransformation")},
        {34735, -1, -1, TIFF_SHORT, FIELD_CUSTOM, 1, 1, const_cast<char*>("GeoKeyDirectory")},
        {34736, -1, -1, TIFF_DOUBLE, FIELD_CUSTOM, 1, 1, const_cast<char*>("GeoDoubleParams")},
        {34737, -1, -1, TIFF_ASCII, FIELD_CUSTOM, 1, 1, const_cast<char*>("GeoAsciiParams")},
        {42112, -1, -1, TIFF_ASCII, FIELD_CUSTOM, 1, 0, const_cast<char*>("GDALMetadata")},
        {42113, -1, -1, TIFF_ASCII, FIELD_CUSTOM, 1, 0, const_cast<char*>("GDALNoData")},
    };
    TIFFMergeFieldInfo(tif, kFields, uint32_t(std::size(kFields)));
}

// A map's place on the earth, of the pixels written (Image::geo follows them through a crop, a turn and a resize).
void SetGeoTags(TIFF* tif, const Image& img)
{
    std::vector<uint32_t> bands;
    for (uint32_t c = 0; c < (img.srcChannels >= 3 ? 3u : 1u); ++c) bands.push_back(img.BandOf(c));
    const GeoTiffTags t = MakeGeoTiffTags(*img.geo, bands);
    const auto numbers = [&](uint32_t tag, const auto& v) {
        if (!v.empty() && v.size() <= 65535) TIFFSetField(tif, tag, uint16_t(v.size()), v.data());
    };
    numbers(33550, t.scale);
    numbers(33922, t.tie);
    numbers(34264, t.matrix);
    numbers(34735, t.keys.directory);
    numbers(34736, t.keys.doubles);
    if (!t.keys.ascii.empty() && t.keys.ascii.size() < 65535)  // (with its count: some files have NULs in it)
        TIFFSetField(tif, 34737, uint16_t(t.keys.ascii.size() + 1), t.keys.ascii.c_str());
    if (!t.metadata.empty()) TIFFSetField(tif, 42112, t.metadata.c_str());
    if (img.type == PixelType::F32) {  // undefined samples (a gray map's nodata is NaN here) said to be that
        std::atomic<bool> any{false};
        const size_t n = size_t(img.width) * img.channels;
        ParallelRange(img.height, 16, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1 && !any; ++y) {
                const float* p = reinterpret_cast<const float*>(img.Row(uint32_t(y)));
                for (size_t i = 0; i < n; ++i)
                    if (std::isnan(p[i])) { any = true; break; }
            }
        });
        if (any) TIFFSetField(tif, 42113, "nan");
    }
}
}  // namespace

bool EncodeTiff(const Image& img, const std::wstring& path, std::string& err, const SourceMeta* meta, Progress* progress)
{
    if (img.IsRawBayer()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "TIFF: the RAW could not be developed"; return false; }
        return EncodeTiff(*developed, path, err, meta, progress);
    }
    // (a BigTIFF where the offsets of a classic one, 4 GB, might not do)
    const bool big = uint64_t(img.width) * img.height * PackedChannels(img) * BytesPerSample(img.type) > uint64_t(3900) << 20;
    TIFF* tif = TIFFOpenW(path.c_str(), big ? "w8" : "w");
    if (!tif) { err = "TIFF: cannot create file"; return false; }
    if (img.geo) AddGeoFields(tif);
    const uint32_t oc = PackedChannels(img);
    const uint16_t bps = uint16_t(BytesPerSample(img.type) * 8);
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, img.width);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, img.height);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t(oc));
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, bps);
    TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, uint16_t(img.type == PixelType::F32 ? SAMPLEFORMAT_IEEEFP : SAMPLEFORMAT_UINT));
    // CMYK: its four inks as they are (cmyk.h; 0 no ink), with their profile
    const bool cmyk = img.IsCmyk();
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, uint16_t(cmyk ? PHOTOMETRIC_SEPARATED : oc >= 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK));
    if (cmyk) TIFFSetField(tif, TIFFTAG_INKSET, uint16_t(INKSET_CMYK));
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
    TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t(COMPRESSION_ADOBE_DEFLATE));
    TIFFSetField(tif, TIFFTAG_PREDICTOR, uint16_t(img.type == PixelType::F32 ? 3 : 2));
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(tif, 0));
    if (!cmyk && (oc == 2 || oc == 4)) {
        uint16_t extra = EXTRASAMPLE_UNASSALPHA;
        TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, uint16_t(1), &extra);
    }
    if (const size_t n = FittingIcc(meta, img)) TIFFSetField(tif, TIFFTAG_ICCPROFILE, uint32_t(n), meta->icc.data());
    if (meta && !meta->xmp.empty()) TIFFSetField(tif, TIFFTAG_XMLPACKET, uint32_t(meta->xmp.size()), meta->xmp.data());
    if (meta && meta->orientation > 1 && meta->orientation <= 8) TIFFSetField(tif, TIFFTAG_ORIENTATION, uint16_t(meta->orientation));
    if (img.geo) SetGeoTags(tif, img);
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
    if (!ok || !meta || meta->exif.empty()) return ok;
    Buffer exif;
    SavedExif(meta, img, exif);
    return exif.empty() || AddTiffExif(path, exif, err);
}

bool EncodeJpeg(const Image& img, int quality, Buffer& out, std::string& err, const SourceMeta* meta, Progress* progress)
{
    if (img.IsRawBayer()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "JPEG: the RAW could not be developed"; return false; }
        return EncodeJpeg(*developed, quality, out, err, meta, progress);
    }
    if (err = Lossy8Refusal(img, "JPEG"); !err.empty()) return false;
    if (img.width > 65535 || img.height > 65535) {  // the SOF fields; ports/libjpeg-turbo lifts libjpeg's 65500
        err = Format("JPEG is at most 65535 px a side, and this is %u x %u (save as PNG, TIFF or JPH)", img.width, img.height);
        return false;
    }
    // CMYK stays CMYK (cmyk.h): its inks at 8 bits, stored inverted as Adobe writes them (the Adobe marker says so),
    // with their profile.
    const bool cmyk = img.IsCmyk();
    const bool gray = img.srcChannels <= 2;
    const uint32_t oc = cmyk ? 4 : gray ? 1 : 3;
    Buffer exif;
    SavedExif(meta, img, exif);
    const size_t iccBytes = FittingIcc(meta, img);
    std::vector<uint8_t> marker;  // APP1: "Exif\0\0" and the TIFF structure, when it fits a segment
    if (!exif.empty() && FitExif(exif, 65533 - 6)) {
        marker.assign({'E', 'x', 'i', 'f', 0, 0});
        marker.insert(marker.end(), exif.data(), exif.data() + exif.size());
    }
    std::vector<uint8_t> row(size_t(img.width) * oc);

    struct Err {
        jpeg_error_mgr pub;
        jmp_buf jb;
        char msg[JMSG_LENGTH_MAX];
    } jerr{};
    jpeg_compress_struct ci{};
    unsigned char* mem = nullptr;  // jpeg_mem_dest's buffer (malloc), its address taken: it survives the longjmp
    unsigned long memBytes = 0;
    bool cancelled = false;
    ci.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = [](j_common_ptr c) {
        Err* e = reinterpret_cast<Err*>(c->err);
        (*c->err->format_message)(c, e->msg);
        longjmp(e->jb, 1);
    };
    if (setjmp(jerr.jb)) {
        jpeg_destroy_compress(&ci);
        free(mem);
        err = std::string("JPEG encode: ") + jerr.msg;
        return false;
    }
    jpeg_create_compress(&ci);
    jpeg_mem_dest(&ci, &mem, &memBytes);
    ci.image_width = img.width;
    ci.image_height = img.height;
    ci.input_components = int(oc);
    ci.in_color_space = cmyk ? JCS_CMYK : gray ? JCS_GRAYSCALE : JCS_RGB;
    jpeg_set_defaults(&ci);  // (CMYK: kept as CMYK, every ink at full resolution, the Adobe marker on)
    jpeg_set_quality(&ci, std::clamp(quality, 1, 100), TRUE);
    if (!gray && !cmyk && quality >= 90) ci.comp_info[0].h_samp_factor = ci.comp_info[0].v_samp_factor = 1;  // 4:4:4
    // Optimised Huffman tables take a second pass over the whole image's coefficients, kept in memory: only up to
    // 64 MP (some 5 % smaller). Restart markers on every row of blocks, so Deneb decodes the file on every core.
    ci.optimize_coding = uint64_t(img.width) * img.height <= (uint64_t(64) << 20) ? TRUE : FALSE;
    ci.restart_in_rows = 1;
    // An Exif file starts with its APP1; a CMYK one has no JFIF (it is not YCbCr or gray), only Adobe's marker
    ci.write_JFIF_header = !cmyk && marker.empty() ? TRUE : FALSE;
    jpeg_start_compress(&ci, TRUE);
    if (!marker.empty()) jpeg_write_marker(&ci, JPEG_APP0 + 1, marker.data(), unsigned(marker.size()));
    if (iccBytes) jpeg_write_icc_profile(&ci, meta->icc.data(), unsigned(iccBytes));
    if (progress) progress->SetTotal(img.height);
    for (uint32_t y = 0; y < img.height; ++y) {
        if (cmyk) {
            const size_t n = size_t(img.width) * 4;
            if (img.type == PixelType::U8) {
                const uint8_t* s = img.Row(y);
                for (size_t i = 0; i < n; ++i) row[i] = uint8_t(255 - s[i]);
            } else {
                const uint16_t* s = reinterpret_cast<const uint16_t*>(img.Row(y));
                const uint32_t top = uint32_t(img.NominalMax());
                for (size_t i = 0; i < n; ++i) row[i] = uint8_t(255 - (std::min<uint32_t>(s[i], top) * 255u + top / 2) / top);
            }
        } else {
            Row8(img, y, oc, row.data());
        }
        JSAMPROW rows[1] = {row.data()};
        jpeg_write_scanlines(&ci, rows, 1);
        if (progress) {
            progress->Add(1);
            if (progress->Cancelled()) { cancelled = true; break; }
        }
    }
    if (!cancelled) jpeg_finish_compress(&ci);
    jpeg_destroy_compress(&ci);
    if (cancelled) {
        free(mem);
        err = "cancelled";
        return false;
    }
    out.Resize(memBytes);
    std::memcpy(out.data(), mem, memBytes);
    free(mem);
    return true;
}

bool EncodeWebp(const Image& img, int quality, bool lossless, Buffer& out, std::string& err, const SourceMeta* meta, Progress* progress)
{
    if (img.IsRawBayer() || img.IsCmyk()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "WebP: the RAW could not be developed"; return false; }
        return EncodeWebp(*developed, quality, lossless, out, err, meta, progress);
    }
    if (err = Lossy8Refusal(img, "WebP"); !err.empty()) return false;
    if (img.width > WEBP_MAX_DIMENSION || img.height > WEBP_MAX_DIMENSION) {
        err = Format("WebP is at most %d px a side, and this is %u x %u (save as PNG, TIFF, JPH or JPEG)", WEBP_MAX_DIMENSION,
                     img.width, img.height);
        return false;
    }
    const bool alpha = img.srcChannels == 2 || img.srcChannels == 4;
    const uint32_t oc = alpha ? 4 : 3;
    WebPConfig config;
    if (!WebPConfigInit(&config)) { err = "WebP: library version mismatch"; return false; }
    config.lossless = lossless ? 1 : 0;
    config.quality = lossless ? 75.0f : float(std::clamp(quality, 1, 100));  // lossless: how hard it tries
    config.method = 4;
    config.thread_level = 1;
    WebPPicture pic;
    if (!WebPPictureInit(&pic)) { err = "WebP: library version mismatch"; return false; }
    pic.width = int(img.width);
    pic.height = int(img.height);
    pic.use_argb = lossless ? 1 : 0;
    bool imported = false;
    {
        // The 8-bit pixels, on every core, then taken in by libwebp (and freed: it keeps its own copy).
        const size_t stride = size_t(img.width) * oc;
        std::vector<uint8_t> px(stride * img.height);
        ParallelRange(img.height, 64, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1; ++y) Row8(img, uint32_t(y), oc, px.data() + y * stride);
        });
        imported = alpha ? WebPPictureImportRGBA(&pic, px.data(), int(stride)) : WebPPictureImportRGB(&pic, px.data(), int(stride));
    }
    if (!imported) {
        WebPPictureFree(&pic);
        err = "WebP: out of memory";
        return false;
    }
    WebPMemoryWriter writer;
    WebPMemoryWriterInit(&writer);
    pic.writer = WebPMemoryWrite;
    pic.custom_ptr = &writer;
    struct Hook {
        Progress* progress;
        int at = 0;
    } hook{progress};
    pic.user_data = &hook;
    pic.progress_hook = [](int percent, const WebPPicture* p) -> int {
        Hook& h = *static_cast<Hook*>(p->user_data);
        if (!h.progress) return 1;
        if (percent > h.at) {
            h.progress->Add(uint64_t(percent - h.at));
            h.at = percent;
        }
        return h.progress->Cancelled() ? 0 : 1;
    };
    if (progress) progress->SetTotal(100);
    const bool encoded = WebPEncode(&config, &pic) != 0;
    const WebPEncodingError code = pic.error_code;
    WebPPictureFree(&pic);
    if (!encoded) {
        WebPMemoryWriterClear(&writer);
        err = code == VP8_ENC_ERROR_USER_ABORT ? "cancelled" : Format("WebP encode: error %d", int(code));
        return false;
    }
    // The ICC profile and EXIF as chunks of the extended format (WebPMux writes VP8X and its flags).
    Buffer exif;
    SavedExif(meta, img, exif);
    const size_t iccBytes = FittingIcc(meta, img);
    if (exif.empty() && !iccBytes) {
        out.Resize(writer.size);
        std::memcpy(out.data(), writer.mem, writer.size);
        WebPMemoryWriterClear(&writer);
        return true;
    }
    WebPMux* mux = WebPMuxNew();
    const WebPData image{writer.mem, writer.size};
    WebPMuxError e = mux ? WebPMuxSetImage(mux, &image, 0) : WEBP_MUX_MEMORY_ERROR;
    if (e == WEBP_MUX_OK && iccBytes) {
        const WebPData icc{meta->icc.data(), iccBytes};
        e = WebPMuxSetChunk(mux, "ICCP", &icc, 0);
    }
    if (e == WEBP_MUX_OK && !exif.empty()) {
        const WebPData tiff{exif.data(), exif.size()};
        e = WebPMuxSetChunk(mux, "EXIF", &tiff, 0);
    }
    WebPData assembled;
    WebPDataInit(&assembled);
    if (e == WEBP_MUX_OK) e = WebPMuxAssemble(mux, &assembled);
    if (mux) WebPMuxDelete(mux);
    WebPMemoryWriterClear(&writer);
    if (e != WEBP_MUX_OK) {
        WebPDataClear(&assembled);
        err = Format("WebP: metadata not written (mux error %d)", int(e));
        return false;
    }
    out.Resize(assembled.size);
    std::memcpy(out.data(), assembled.bytes, assembled.size);
    WebPDataClear(&assembled);
    return true;
}

bool EncodeJph(const Image& img, Buffer& out, std::string& err, Progress* progress)
{
    if (img.IsRawBayer() || img.IsCmyk()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "JPH export: the RAW could not be developed"; return false; }
        return EncodeJph(*developed, out, err, progress);
    }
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

namespace {
// libjxl's threads behind a parallel runner of Deneb's: a cancel stops the encoding at the next step libjxl spreads
// over them (that step's init fails, which ends the encode with an error).
struct JxlPool {
    void* pool = nullptr;  // JxlThreadParallelRunnerCreate
    Progress* progress = nullptr;
};
struct JxlRun {
    JxlPool* pool = nullptr;
    void* opaque = nullptr;  // libjxl's own
    JxlParallelRunInit init = nullptr;
    JxlParallelRunFunction func = nullptr;
};
JxlParallelRetCode PoolInit(void* opaque, size_t num_threads)
{
    const JxlRun& r = *static_cast<JxlRun*>(opaque);
    if (r.pool->progress && r.pool->progress->Cancelled()) return JXL_PARALLEL_RET_RUNNER_ERROR;
    return r.init(r.opaque, num_threads);
}
void PoolFunc(void* opaque, uint32_t value, size_t thread_id)
{
    const JxlRun& r = *static_cast<JxlRun*>(opaque);
    r.func(r.opaque, value, thread_id);
}
JxlParallelRetCode RunOnPool(void* runner_opaque, void* jpegxl_opaque, JxlParallelRunInit init, JxlParallelRunFunction func,
                             uint32_t start_range, uint32_t end_range)
{
    JxlRun run{static_cast<JxlPool*>(runner_opaque), jpegxl_opaque, init, func};
    return JxlThreadParallelRunner(run.pool->pool, &run, PoolInit, PoolFunc, start_range, end_range);
}

// Row y of img as libjxl takes a frame: the colours (1 or 3), then the alpha when it has one. The row's largest
// sample is returned (it says whether the image's bit depth is one its samples keep to).
template <typename T>
uint32_t PackJxlRow(const Image& img, uint32_t y, uint32_t colors, uint32_t oc, T* dst)
{
    const T* s = reinterpret_cast<const T*>(img.Row(y));
    const uint32_t ic = img.channels, last = img.srcChannels - 1;
    T peak = 0;
    for (uint32_t x = 0; x < img.width; ++x, s += ic, dst += oc) {
        for (uint32_t c = 0; c < colors; ++c) {
            dst[c] = s[c];
            peak = std::max(peak, s[c]);
        }
        if (oc > colors) {
            dst[colors] = s[last];
            peak = std::max(peak, s[last]);
        }
    }
    return uint32_t(peak);
}
}  // namespace

bool EncodeJxl(const Image& img, int quality, bool lossless, Buffer& out, std::string& err, const SourceMeta* meta, Progress* progress)
{
    if (img.IsRawBayer() || img.IsCmyk()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "JPEG XL: the RAW could not be developed"; return false; }
        return EncodeJxl(*developed, quality, lossless, out, err, meta, progress);
    }
    if (img.type == PixelType::F32) { err = "JPEG XL cannot store float samples (save as TIFF)"; return false; }
    const bool alpha = img.srcChannels == 2 || img.srcChannels == 4, gray = img.srcChannels <= 2;
    const uint32_t colors = gray ? 1 : 3, oc = colors + (alpha ? 1 : 0);
    // At the precision of their type, as JPH declares them: 10..16-bit samples in their 16-bit container make a JXL
    // of that many bits, written as they are (libjxl's FROM_CODESTREAM: 4095 is white in a 12-bit file), on every core.
    // (A PNG's sBIT can say 12 of samples already scaled to 16 bits: the largest sample tells, and they are 16.)
    const uint32_t bits = img.type == PixelType::U8 ? 8 : std::clamp<uint32_t>(img.bitDepth, 9, 16);
    const size_t bps = BytesPerSample(img.type), rowBytes = size_t(img.width) * oc * bps;
    std::vector<uint8_t> px(rowBytes * img.height);
    std::atomic<uint32_t> peak{0};  // the largest sample of the image
    const auto raise = [&peak](uint32_t m) {
        uint32_t p = peak.load(std::memory_order_relaxed);
        while (m > p && !peak.compare_exchange_weak(p, m, std::memory_order_relaxed)) {}
    };
    ParallelRange(img.height, 64, [&](size_t y0, size_t y1) {
        uint32_t m = 0;
        for (size_t y = y0; y < y1; ++y) {
            uint8_t* row = px.data() + y * rowBytes;
            if (img.type == PixelType::U8) m = std::max(m, PackJxlRow(img, uint32_t(y), colors, oc, row));
            else m = std::max(m, PackJxlRow(img, uint32_t(y), colors, oc, reinterpret_cast<uint16_t*>(row)));
        }
        raise(m);
    });
    const uint32_t depth = bits < 16 && peak.load(std::memory_order_relaxed) > (1u << bits) - 1 ? 16 : bits;
    JxlEncoder* enc = JxlEncoderCreate(nullptr);
    if (!enc) { err = "JPEG XL encode: out of memory"; return false; }
    JxlPool pool;
    pool.progress = progress;
    pool.pool = JxlThreadParallelRunnerCreate(nullptr, MaxThreads());
    struct Guard {
        JxlEncoder* enc;
        void* pool;
        ~Guard() {
            JxlEncoderDestroy(enc);
            if (pool) JxlThreadParallelRunnerDestroy(pool);
        }
    } guard{enc, pool.pool};
    const auto fail = [&](const char* what) {
        err = Format("JPEG XL encode: %s (libjxl error %d)", what, int(JxlEncoderGetError(enc)));
        return false;
    };
    if (!pool.pool) { err = "JPEG XL encode: no thread pool"; return false; }
    if (JxlEncoderSetParallelRunner(enc, RunOnPool, &pool) != JXL_ENC_SUCCESS) return fail("the thread pool");
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = img.width;
    info.ysize = img.height;
    info.bits_per_sample = depth;
    info.exponent_bits_per_sample = 0;
    info.num_color_channels = colors;
    info.num_extra_channels = alpha ? 1 : 0;
    info.uses_original_profile = lossless ? JXL_TRUE : JXL_FALSE;  // lossy: libjxl's XYB
    // The turn kept in the orientation tag (the pixels not turned), as a TIFF's or a PNG's tag keeps it.
    info.orientation = meta && meta->orientation >= 1 && meta->orientation <= 8 ? JxlOrientation(meta->orientation) : JXL_ORIENT_IDENTITY;
    if (alpha) {
        info.alpha_bits = depth;
        info.alpha_exponent_bits = 0;
        info.alpha_premultiplied = JXL_FALSE;
    }
    if (img.color.peakNits > 0 && img.color.IsHdr()) info.intensity_target = img.color.peakNits;
    if (JxlEncoderSetBasicInfo(enc, &info) != JXL_ENC_SUCCESS) return fail("the image's header");
    const int level = JxlEncoderGetRequiredCodestreamLevel(enc);  // (a huge image needs level 10)
    if (level < 0) { err = Format("JPEG XL cannot hold an image this large (%u x %u): save as TIFF", img.width, img.height); return false; }
    if (level > 5 && JxlEncoderSetCodestreamLevel(enc, level) != JXL_ENC_SUCCESS) return fail("the codestream level");
    if (alpha) {
        JxlExtraChannelInfo ci;
        JxlEncoderInitExtraChannelInfo(JXL_CHANNEL_ALPHA, &ci);
        ci.bits_per_sample = depth;
        ci.exponent_bits_per_sample = 0;
        if (JxlEncoderSetExtraChannelInfo(enc, 0, &ci) != JXL_ENC_SUCCESS) return fail("the alpha channel");
    }
    // The source's ICC profile, EXIF and XMP (libspng, libwebp's mux and libtiff have the same of SourceMeta). The
    // ICC profile and the boxes need the container format around the codestream.
    Buffer exif;
    SavedExif(meta, img, exif);
    const size_t iccBytes = FittingIcc(meta, img);
    const char* const xmp = meta && !meta->xmp.empty() ? meta->xmp.c_str() : nullptr;
    const bool boxes = !exif.empty() || xmp;
    if ((iccBytes || boxes) && JxlEncoderUseContainer(enc, JXL_TRUE) != JXL_ENC_SUCCESS) return fail("the container");
    if (iccBytes) {
        if (JxlEncoderSetICCProfile(enc, meta->icc.data(), iccBytes) != JXL_ENC_SUCCESS) return fail("the ICC profile");
    } else {
        // No profile: the image's CICP colour where it has one (BT.2020, Display P3, PQ, HLG, linear ...), else sRGB.
        JxlColorEncoding ce;
        JxlColorEncodingSetToSRGB(&ce, gray ? JXL_TRUE : JXL_FALSE);
        const ColorInfo& c = img.color;
        if (c.Tagged()) {
            switch (c.primaries) {
            case ColorInfo::kBT709: ce.primaries = JXL_PRIMARIES_SRGB; break;
            case ColorInfo::kBT2020: ce.primaries = JXL_PRIMARIES_2100; break;
            case ColorInfo::kDciP3: ce.primaries = JXL_PRIMARIES_P3, ce.white_point = JXL_WHITE_POINT_DCI; break;
            case ColorInfo::kDisplayP3: ce.primaries = JXL_PRIMARIES_P3; break;
            default: break;
            }
            switch (c.transfer) {
            case 1: ce.transfer_function = JXL_TRANSFER_FUNCTION_709; break;
            case ColorInfo::kLinear: ce.transfer_function = JXL_TRANSFER_FUNCTION_LINEAR; break;
            case ColorInfo::kSrgb: ce.transfer_function = JXL_TRANSFER_FUNCTION_SRGB; break;
            case ColorInfo::kPQ: ce.transfer_function = JXL_TRANSFER_FUNCTION_PQ; break;
            case ColorInfo::kHLG: ce.transfer_function = JXL_TRANSFER_FUNCTION_HLG; break;
            case 4:
            case 5: ce.transfer_function = JXL_TRANSFER_FUNCTION_GAMMA, ce.gamma = 1.0f / c.transfer; break;
            default: break;
            }
        }
        if (JxlEncoderSetColorEncoding(enc, &ce) != JXL_ENC_SUCCESS) return fail("the colour");
    }
    if (boxes && JxlEncoderUseBoxes(enc) != JXL_ENC_SUCCESS) return fail("the metadata");
    if (!exif.empty()) {  // the Exif box: 4 bytes, the offset to the TIFF structure (0), then the structure
        std::vector<uint8_t> box(exif.size() + 4, 0);
        std::memcpy(box.data() + 4, exif.data(), exif.size());
        if (JxlEncoderAddBox(enc, "Exif", box.data(), box.size(), JXL_TRUE) != JXL_ENC_SUCCESS) return fail("the EXIF");
    }
    if (xmp && JxlEncoderAddBox(enc, "xml ", reinterpret_cast<const uint8_t*>(xmp), std::strlen(xmp), JXL_TRUE) != JXL_ENC_SUCCESS)
        return fail("the XMP");
    JxlEncoderFrameSettings* fs = JxlEncoderFrameSettingsCreate(enc, nullptr);
    if (!fs) return fail("the frame");
    if (lossless) {
        if (JxlEncoderSetFrameLossless(fs, JXL_TRUE) != JXL_ENC_SUCCESS) return fail("lossless");
        // At effort 3 (libjxl's scale, 1 quickest .. 9 slowest): a photo within a few per cent of the file its default
        // 7 makes, in a fortieth of the time (1 MP: 46 ms against 1.8 s, 2 % larger), as quick as PNG. Lossy keeps the
        // default, quick enough (95 ms a MP).
        if (JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_EFFORT, 3) != JXL_ENC_SUCCESS) return fail("the effort");
    } else if (JxlEncoderSetFrameDistance(fs, JxlEncoderDistanceFromQuality(float(std::clamp(quality, 1, 100)))) != JXL_ENC_SUCCESS) {
        return fail("the quality");
    }
    const JxlBitDepth bd{JXL_BIT_DEPTH_FROM_CODESTREAM, 0, 0};  // the samples as they are
    JxlEncoderSetFrameBitDepth(fs, &bd);
    const JxlPixelFormat pf{oc, img.type == PixelType::U8 ? JXL_TYPE_UINT8 : JXL_TYPE_UINT16, JXL_NATIVE_ENDIAN, 0};
    if (JxlEncoderAddImageFrame(fs, &pf, px.data(), px.size()) != JXL_ENC_SUCCESS) return fail("the pixels");
    JxlEncoderCloseInput(enc);
    // As much output as there is so far each time (how much there will be is not known).
    std::vector<uint8_t> buf(1 << 20);
    size_t used = 0;
    JxlEncoderStatus st = JXL_ENC_NEED_MORE_OUTPUT;
    while (st == JXL_ENC_NEED_MORE_OUTPUT) {
        uint8_t* next = buf.data() + used;
        size_t avail = buf.size() - used;
        st = JxlEncoderProcessOutput(enc, &next, &avail);
        used = size_t(next - buf.data());
        if (st == JXL_ENC_NEED_MORE_OUTPUT) buf.resize(buf.size() * 2);
    }
    if (progress && progress->Cancelled()) { err = "cancelled"; return false; }
    if (st != JXL_ENC_SUCCESS) return fail("encoding");
    out.Resize(used);
    if (used) std::memcpy(out.data(), buf.data(), used);
    return true;
}

bool EncodeBmp(const Image& img, Buffer& out, std::string& err, Progress* /*progress*/)
{
    if (img.IsRawBayer() || img.IsCmyk()) {
        ImagePtr developed;
        if (!DevelopIfRaw(img, developed)) { err = "BMP: the RAW could not be developed"; return false; }
        return EncodeBmp(*developed, out, err);
    }
    if (err = Lossy8Refusal(img, "BMP"); !err.empty()) return false;
    // Gray alone: 8 bits and a palette of 256 greys. Else 24 bits (BGR), 32 with an alpha (BGRA: a V5 header, whose
    // masks say where the alpha is).
    const uint32_t outCh = img.srcChannels == 1 ? 1 : img.srcChannels == 3 ? 3 : 4;
    const uint32_t bpp = outCh * 8, dib = bpp == 32 ? 124 : 40;  // BITMAPV5HEADER, BITMAPINFOHEADER
    const size_t offset = 14 + dib + (bpp == 8 ? 256 * 4 : 0);
    const size_t rowBytes = (size_t(img.width) * bpp + 31) / 32 * 4, imageBytes = rowBytes * img.height;
    if (offset + imageBytes > 0xFFFFFFFFull) {
        err = Format("BMP is at most 4 GB, and this is %u x %u at %u bits (save as PNG, TIFF, JPH or JPEG XL)", img.width, img.height, bpp);
        return false;
    }
    out.Resize(offset + imageBytes);
    uint8_t* p = out.data();
    const auto put16 = [&](uint32_t v) { *p++ = uint8_t(v); *p++ = uint8_t(v >> 8); };
    const auto put32 = [&](uint32_t v) { put16(v & 0xFFFF); put16(v >> 16); };
    // BITMAPFILEHEADER.
    *p++ = 'B';
    *p++ = 'M';
    put32(uint32_t(out.size()));
    put32(0);
    put32(uint32_t(offset));
    // The DIB header: the image its bottom row first (a positive height), uncompressed, no resolution given.
    put32(dib);
    put32(img.width);
    put32(img.height);
    put16(1);
    put16(bpp);
    put32(bpp == 32 ? 3 : 0);  // BI_BITFIELDS (the masks are this header's own), BI_RGB
    put32(uint32_t(imageBytes));
    put32(0);
    put32(0);
    put32(bpp == 8 ? 256 : 0);
    put32(0);
    if (bpp == 32) {
        put32(0x00FF0000);
        put32(0x0000FF00);
        put32(0x000000FF);
        put32(0xFF000000);     // B, G, R, A: where each is in a pixel's DWORD
        put32(0x57696E20);     // LCS_WINDOWS_COLOR_SPACE: sRGB, whose primaries follow
        const uint32_t xyz[9] = {20972, 10813, 983, 9830, 19661, 3277, 4915, 1966, 25887};
        for (uint32_t v : xyz) put32(v);
        put32(0);
        put32(0);
        put32(0);              // the gammas: that colour space has none of its own here
        put32(4);              // LCS_GM_IMAGES
        put32(0);
        put32(0);              // no profile: none embedded
        put32(0);
    }
    if (bpp == 8)
        for (uint32_t i = 0; i < 256; ++i) {  // an RGBQUAD: blue, green, red, reserved: the grey i
            *p++ = uint8_t(i);
            *p++ = uint8_t(i);
            *p++ = uint8_t(i);
            *p++ = 0;
        }
    // The rows bottom-up, each padded to 4 bytes (the padding zero), as BGR(A): the RGB(A) rows Row8 makes turned.
    uint8_t* const bits = out.data() + offset;
    const size_t used = size_t(img.width) * outCh;
    ParallelRange(img.height, 64, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            uint8_t* row = bits + size_t(img.height - 1 - y) * rowBytes;
            Row8(img, uint32_t(y), outCh, row);
            if (outCh >= 3)
                for (size_t x = 0; x < used; x += outCh) std::swap(row[x], row[x + 2]);
            std::memset(row + used, 0, rowBytes - used);
        }
    });
    return true;
}

} // namespace deneb
