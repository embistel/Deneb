// JPEG (libjpeg-turbo: 8/12-bit and lossless up to 16-bit, EXIF orientation) and JPEG-LS (CharLS).
#include "codec/codec.h"

#include <turbojpeg.h>
#include <charls/charls.h>

#include <algorithm>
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
        const int pf = gray ? TJPF_GRAY : cmyk ? TJPF_CMYK : TJPF_RGBX;
        const PixelType type = prec <= 8 ? PixelType::U8 : PixelType::U16;
        out.Allocate(uint32_t(w), uint32_t(h), gray ? 1 : 3, type, uint32_t(prec));
        const int pitch = int(out.RowBytes() / BytesPerSample(type));
        int r = -1;
        if (prec <= 8) r = tj3Decompress8(tj, data, size, out.pixels.data(), pitch, pf);
        else if (prec <= 12 && !lossless) r = tj3Decompress12(tj, data, size, reinterpret_cast<short*>(out.pixels.data()), pitch, pf);
        else r = tj3Decompress16(tj, data, size, reinterpret_cast<unsigned short*>(out.pixels.data()), pitch, pf);
        if (r == 0 || tj3GetErrorCode(tj) == TJERR_WARNING) {
            ok = true;
            if (!gray) {
                const size_t n = size_t(w) * h;
                if (type == PixelType::U8) {
                    uint8_t* p = out.pixels.data();
                    if (cmyk) {  // Adobe CMYK JPEGs are stored inverted
                        ParallelRange(n, 1 << 16, [&](size_t b, size_t e) {
                            for (size_t i = b; i < e; ++i) {
                                uint8_t* q = p + i * 4;
                                const unsigned k = q[3];
                                q[0] = uint8_t(q[0] * k / 255); q[1] = uint8_t(q[1] * k / 255); q[2] = uint8_t(q[2] * k / 255); q[3] = 255;
                            }
                        });
                    } else {
                        ParallelRange(n, 1 << 16, [&](size_t b, size_t e) { for (size_t i = b; i < e; ++i) p[i * 4 + 3] = 255; });
                    }
                } else {
                    uint16_t* p = reinterpret_cast<uint16_t*>(out.pixels.data());
                    const uint16_t a = uint16_t((1u << prec) - 1);
                    for (size_t i = 0; i < n; ++i) p[i * 4 + 3] = a;
                }
            }
            out.format = lossless ? "JPEG (lossless)" : prec > 8 ? "JPEG (12-bit)" : "JPEG";
            out.decoder = "libjpeg-turbo";
            if (cmyk) out.details = "CMYK";
            ApplyOrientation(out, ExifOrientation(data, size));
        } else {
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
