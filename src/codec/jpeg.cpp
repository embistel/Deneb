// JPEG (libjpeg-turbo: 8/12-bit and lossless up to 16-bit, EXIF orientation) and JPEG-LS (CharLS).
//
// Large baseline JPEGs are decoded in horizontal strips on several threads. Without restart markers the
// entropy-coded data can only be walked from the start, so each strip uses TurboJPEG's partial
// decompression: rows above it are Huffman-decoded but get no IDCT, upsampling or colour conversion.
// The strips are front-loaded to balance that skipped work. Output is identical to a one-pass decode.
// Progressive JPEGs get a quick preview from their first (DC) scans while the full decode runs.
#include "codec/codec.h"

#include <cstdio>  // jpeglib.h needs FILE
#include <jpeglib.h>
#include <turbojpeg.h>
#include <charls/charls.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <csetjmp>
#include <cstdlib>
#include <vector>

namespace deneb {

namespace {
// EXIF orientation from APP1 (1 when absent).
int ExifOrientation(const uint8_t* d, size_t n)
{
    size_t p = 2;
    while (p + 4 <= n && d[p] == 0xFF) {
        const uint8_t m = d[p + 1];
        if (m == 0xDA || m == 0xD9) break;
        const uint16_t len = ReadBE16(d + p + 2);
        if (m == 0xE1 && len >= 16 && p + 2 + len <= n && !std::memcmp(d + p + 4, "Exif\0\0", 6)) {
            const uint8_t* t = d + p + 10;
            const size_t tn = len - 8;
            const bool le = t[0] == 'I';
            auto r16 = [&](size_t o) { return le ? ReadLE16(t + o) : ReadBE16(t + o); };
            auto r32 = [&](size_t o) { return le ? ReadLE32(t + o) : ReadBE32(t + o); };
            uint32_t ifd = r32(4);
            if (ifd + 2 > tn) return 1;
            uint16_t count = r16(ifd);
            for (uint16_t i = 0; i < count; ++i) {
                size_t e = ifd + 2 + size_t(i) * 12;
                if (e + 12 > tn) break;
                if (r16(e) == 0x0112) {
                    int o = r16(e + 8);
                    return o >= 1 && o <= 8 ? o : 1;
                }
            }
            return 1;
        }
        p += 2 + len;
    }
    return 1;
}

// Strip start rows for parallel decoding, aligned to iMCU rows. A strip starting at fraction s of the
// image first pays h*s for entropy-decoding the rows above it (h = entropy share of the decode time),
// so strip k gets T - h*s_k of the remaining rows, T = h / (1 - (1 - h)^n), and all strips finish
// together. The last bound is the image height.
std::vector<int> StripBounds(int height, int align, int n, double h)
{
    std::vector<int> b{0};
    const double t = h / (1.0 - std::pow(1.0 - h, n));
    double s = 0;
    for (int k = 1; k < n; ++k) {
        s += t - h * s;
        const int y = int(std::lround(s * height / align)) * align;
        if (y <= b.back()) continue;
        if (y >= height) break;
        b.push_back(y);
    }
    b.push_back(height);
    return b;
}

// Share of a libjpeg-turbo decode spent in Huffman decoding, which grows with the bit rate.
double EntropyShare(double bitsPerPixel) { return std::clamp(0.12 + 0.09 * bitsPerPixel, 0.15, 0.6); }

int JpegThreads()
{
    static const int n = [] {
        const char* e = std::getenv("DENEB_JPEG_THREADS");  // 1 = one-pass decode (for testing)
        const int v = e ? std::atoi(e) : 0;
        return v > 0 ? v : int(std::min(12u, std::max(1u, HardwareThreads())));  // 12: measured best on 32 cores
    }();
    return n;
}

// Decodes an 8-bit lossy JPEG into dst in strips; false (with err) if any strip failed.
bool DecodeStrips8(const uint8_t* data, size_t size, int w, int h, int mcuH, uint8_t* dst, int pitch, int pf, std::string& err)
{
    const double bpp = double(size) * 8.0 / (double(w) * h);
    const std::vector<int> b = StripBounds(h, mcuH, JpegThreads(), EntropyShare(bpp));
    const size_t strips = b.size() - 1;
    std::vector<std::string> errs(strips);
    std::atomic<bool> ok{true};
    ParallelFor(strips, [&](size_t k) {
        tjhandle tj = tj3Init(TJINIT_DECOMPRESS);
        if (!tj) { ok = false; errs[k] = "TurboJPEG init failed"; return; }
        bool good = tj3DecompressHeader(tj, data, size) == 0;
        if (good) good = tj3SetCroppingRegion(tj, tjregion{0, b[k], w, b[k + 1] - b[k]}) == 0;
        if (good) good = tj3Decompress8(tj, data, size, dst + size_t(b[k]) * size_t(pitch), pitch, pf) == 0 ||
                         tj3GetErrorCode(tj) == TJERR_WARNING;
        if (!good) { ok = false; errs[k] = tj3GetErrorStr(tj); }
        tj3Destroy(tj);
    });
    if (!ok) for (const auto& e : errs) if (!e.empty()) { err = "JPEG: " + e; break; }
    return ok;
}
}

bool WantsJpegPreview(const uint8_t* d, size_t n)
{
    // Progressive (SOF2) and at least 4 MP: the one-pass decode takes long enough to be worth a preview.
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
    size_t p = 2;
    while (p + 9 < n && d[p] == 0xFF) {
        const uint8_t m = d[p + 1];
        if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7) || m == 0x01) { p += 2; continue; }
        const uint16_t len = ReadBE16(d + p + 2);
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC)
            return m == 0xC2 && d[p + 4] == 8 && uint64_t(ReadBE16(d + p + 5)) * ReadBE16(d + p + 7) >= 4000000;
        if (m == 0xDA || m == 0xD9) return false;
        p += 2 + size_t(len);
    }
    return false;
}

bool DecodeJpegPreview(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    struct ErrMgr { jpeg_error_mgr pub; jmp_buf jb; };
    ErrMgr jerr{};
    jpeg_decompress_struct ci{};
    ci.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = [](j_common_ptr c) { longjmp(reinterpret_cast<ErrMgr*>(c->err)->jb, 1); };
    jerr.pub.output_message = [](j_common_ptr) {};
    std::vector<JSAMPROW> rows;
    if (setjmp(jerr.jb)) {
        jpeg_destroy_decompress(&ci);
        err = "JPEG preview failed";
        return false;
    }
    jpeg_create_decompress(&ci);
    jpeg_mem_src(&ci, data, static_cast<unsigned long>(size));
    jpeg_read_header(&ci, TRUE);
    const bool gray = ci.jpeg_color_space == JCS_GRAYSCALE;
    if (!ci.progressive_mode || ci.data_precision != 8 || (!gray && ci.jpeg_color_space != JCS_YCbCr)) {
        jpeg_destroy_decompress(&ci);
        return false;
    }
    ci.buffered_image = TRUE;
    ci.scale_num = 1;
    ci.scale_denom = 8;  // DC only: each 8x8 block becomes one pixel
    ci.out_color_space = gray ? JCS_GRAYSCALE : JCS_EXT_RGBA;
    ci.do_fancy_upsampling = FALSE;
    jpeg_start_decompress(&ci);
    // Read scans until every component has its DC coefficients (often one interleaved scan).
    auto haveDc = [&] {
        for (int c = 0; c < ci.num_components; ++c)
            if (ci.coef_bits[c][0] < 0) return false;
        return true;
    };
    while (!haveDc()) {
        const int r = jpeg_consume_input(&ci);
        if (r == JPEG_SUSPENDED || r == JPEG_REACHED_EOI) break;
    }
    if (!haveDc()) { jpeg_destroy_decompress(&ci); err = "JPEG preview: no DC scan"; return false; }
    jpeg_start_output(&ci, ci.input_scan_number);
    out.Allocate(ci.output_width, ci.output_height, gray ? 1 : 3, PixelType::U8, 8);
    rows.resize(ci.output_height);
    for (uint32_t y = 0; y < ci.output_height; ++y) rows[y] = out.Row(y);
    while (ci.output_scanline < ci.output_height)
        jpeg_read_scanlines(&ci, rows.data() + ci.output_scanline, ci.output_height - ci.output_scanline);
    out.scale = 8;
    out.fullWidth = ci.image_width;
    out.fullHeight = ci.image_height;
    jpeg_destroy_decompress(&ci);  // the rest of the file is the full decode's business
    const int o = ExifOrientation(data, size);
    ApplyOrientation(out, o);
    if (o >= 5) std::swap(out.fullWidth, out.fullHeight);
    out.format = "JPEG";
    out.decoder = "libjpeg-turbo (DC preview)";
    return true;
}

bool DecodeJpeg(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    tjhandle tj = tj3Init(TJINIT_DECOMPRESS);
    if (!tj) { err = "TurboJPEG init failed"; return false; }
    bool ok = false;
    if (tj3DecompressHeader(tj, data, size) == 0) {
        const int w = tj3Get(tj, TJPARAM_JPEGWIDTH), h = tj3Get(tj, TJPARAM_JPEGHEIGHT);
        const int prec = tj3Get(tj, TJPARAM_PRECISION);
        const int cs = tj3Get(tj, TJPARAM_COLORSPACE);
        const bool lossless = tj3Get(tj, TJPARAM_LOSSLESS) == 1;
        const bool gray = cs == TJCS_GRAY;
        const bool cmyk = cs == TJCS_CMYK || cs == TJCS_YCCK;
        // TJPF_RGBA (unlike RGBX) guarantees the 4th sample is the maximum value: no alpha fill pass.
        const int pf = gray ? TJPF_GRAY : cmyk ? TJPF_CMYK : TJPF_RGBA;
        const PixelType type = prec <= 8 ? PixelType::U8 : PixelType::U16;
        out.Allocate(uint32_t(w), uint32_t(h), gray ? 1 : 3, type, uint32_t(prec));
        const int pitch = int(out.RowBytes() / BytesPerSample(type));
        const int subsamp = tj3Get(tj, TJPARAM_SUBSAMP);
        const bool strips = prec <= 8 && !lossless && tj3Get(tj, TJPARAM_PROGRESSIVE) != 1 && subsamp >= 0 &&
                            uint64_t(w) * uint64_t(h) >= 2000000 && JpegThreads() > 1;
        int r = -1;
        if (strips) {
            ok = DecodeStrips8(data, size, w, h, tjMCUHeight[subsamp], out.pixels.data(), pitch, pf, err);
            r = ok ? 0 : -1;
        } else if (prec <= 8) r = tj3Decompress8(tj, data, size, out.pixels.data(), pitch, pf);
        else if (prec <= 12 && !lossless) r = tj3Decompress12(tj, data, size, reinterpret_cast<short*>(out.pixels.data()), pitch, pf);
        else r = tj3Decompress16(tj, data, size, reinterpret_cast<unsigned short*>(out.pixels.data()), pitch, pf);
        if (r == 0 || (!strips && tj3GetErrorCode(tj) == TJERR_WARNING)) {
            ok = true;
            if (cmyk && type == PixelType::U8) {  // Adobe CMYK JPEGs are stored inverted
                uint8_t* p = out.pixels.data();
                ParallelRange(size_t(w) * h, 1 << 16, [&](size_t b, size_t e) {
                    for (size_t i = b; i < e; ++i) {
                        uint8_t* q = p + i * 4;
                        const unsigned k = q[3];
                        q[0] = uint8_t(q[0] * k / 255); q[1] = uint8_t(q[1] * k / 255); q[2] = uint8_t(q[2] * k / 255); q[3] = 255;
                    }
                });
            }
            out.format = lossless ? "JPEG (lossless)" : prec > 8 ? "JPEG (12-bit)" : "JPEG";
            out.decoder = "libjpeg-turbo";
            if (cmyk) out.details = "CMYK";
            ApplyOrientation(out, ExifOrientation(data, size));
        } else if (!strips) {
            err = std::string("JPEG: ") + tj3GetErrorStr(tj);
        }
    } else {
        err = std::string("JPEG: ") + tj3GetErrorStr(tj);
    }
    tj3Destroy(tj);
    return ok;
}

bool DecodeJpegLS(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    try {
        charls::jpegls_decoder dec(data, size, true);
        const charls::frame_info fi = dec.frame_info();
        const uint32_t nc = uint32_t(fi.component_count);
        if (nc < 1 || nc > 4) { err = "JPEG-LS: unsupported component count"; return false; }
        const PixelType type = fi.bits_per_sample <= 8 ? PixelType::U8 : PixelType::U16;
        const size_t bps = BytesPerSample(type);
        std::vector<uint8_t> tmp(dec.destination_size());
        dec.decode(tmp);
        out.Allocate(fi.width, fi.height, nc, type, uint32_t(fi.bits_per_sample));
        const bool planar = dec.interleave_mode() == charls::interleave_mode::none && nc > 1;
        const size_t plane = size_t(fi.width) * fi.height * bps;
        const uint32_t ch = out.channels;
        ParallelRange(fi.height, 32, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1; ++y) {
                uint8_t* row = out.Row(uint32_t(y));
                for (uint32_t x = 0; x < fi.width; ++x)
                    for (uint32_t c = 0; c < ch; ++c) {
                        uint8_t* dp = row + (size_t(x) * ch + c) * bps;
                        if (c >= nc) {  // alpha pad
                            if (bps == 1) *dp = 255;
                            else *reinterpret_cast<uint16_t*>(dp) = uint16_t((1u << fi.bits_per_sample) - 1);
                            continue;
                        }
                        const uint8_t* sp = planar ? tmp.data() + c * plane + (y * fi.width + x) * bps
                                                   : tmp.data() + ((y * fi.width + x) * nc + c) * bps;
                        std::memcpy(dp, sp, bps);
                    }
            }
        });
        out.format = "JPEG-LS";
        out.decoder = "CharLS";
        out.details = dec.near_lossless() == 0 ? "lossless" : Format("near-lossless %d", dec.near_lossless());
        return true;
    } catch (const std::exception& e) {
        err = std::string("JPEG-LS: ") + e.what();
        return false;
    }
}

} // namespace deneb
