#include "thumbnail.h"

#include "cmyk.h"
#include "color.h"
#include "codec/bayer.h"
#include "codec/codec.h"
#include "codec/comic.h"
#include "codec/tiffdir.h"
#include "stretch.h"
#include "util.h"

#include <zlib.h>
#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace deneb {

namespace {
// Inflates the first bytes of a gzip stream so the inner format can be checked before a full inflate.
// The gzip header is skipped here and the body inflated as raw deflate (no zlib gzip wrapper needed).
bool SniffGzip(const uint8_t* d, size_t n, std::vector<uint8_t>& head, std::string& err)
{
    if (n < 18 || d[0] != 0x1F || d[1] != 0x8B || d[2] != 8) { err = "not a gzip stream"; return false; }
    const uint8_t flags = d[3];
    size_t p = 10;
    if (flags & 4) { if (p + 2 > n) return false; p += 2 + ReadLE16(d + p); }        // FEXTRA
    if (flags & 8) { while (p < n && d[p]) ++p; ++p; }                                // FNAME
    if (flags & 16) { while (p < n && d[p]) ++p; ++p; }                               // FCOMMENT
    if (flags & 2) p += 2;                                                            // FHCRC
    if (p >= n) { err = "truncated gzip header"; return false; }
    head.assign(4096, 0);
    z_stream zs{};
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) { err = "inflate init failed"; return false; }
    zs.next_in = const_cast<Bytef*>(d + p);
    zs.avail_in = uInt(std::min<size_t>(n - p, 1u << 20));
    zs.next_out = head.data();
    zs.avail_out = uInt(head.size());
    const int r = inflate(&zs, Z_SYNC_FLUSH);
    head.resize(head.size() - zs.avail_out);
    inflateEnd(&zs);
    if (!((r == Z_OK || r == Z_STREAM_END || r == Z_BUF_ERROR) && head.size() >= 16)) { err = "corrupt gzip data"; return false; }
    return true;
}
}

ImagePtr DecodeForThumbnail(const uint8_t* data, size_t size, uint32_t thumbSize, std::string& err,
    const std::wstring& nameHint, uint32_t page)
{
    if (DetectFormat(data, size, ExtensionOf(nameHint)) == FileFormat::COMIC) {  // a page: a picture of its own, made small as one
        ComicPage p;
        if (!ReadComicPage(data, size, DirectoryOf(nameHint).empty() ? std::wstring() : nameHint, page, p, err)) return nullptr;
        return DecodeForThumbnail(p.data, p.size, thumbSize, err, FileNameOf(p.name));
    }
    DecodeOptions opt;
    opt.j2kPath = opt.jpegPath = opt.rawPath = CpuGpu::ForceCpu;  // the GPU is the viewer's
    if (page > 0) {  // a later page (the page row): decoded whole, so not one of gigapixels (up to 24 are asked at once)
        opt.page = page;
        opt.maxPixels = 100'000'000;
        opt.fitSide = TiffThumbSide(thumbSize);  // (an overview of it, when it has one)
        return DecodeMemory(data, size, nameHint, err, opt);
    }
    const FileFormat f = DetectFormat(data, size, ExtensionOf(nameHint));
    if (f == FileFormat::GZIP) {
        // name.tga.gz -> name.tga: the inner name for formats recognised by extension only.
        std::wstring innerName = FileNameOf(nameHint);
        if (ExtensionOf(innerName) == L"gz") innerName.resize(innerName.size() - 3);
        else innerName.clear();
        std::vector<uint8_t> head;
        if (!SniffGzip(data, size, head, err)) return nullptr;
        const FileFormat inner = DetectFormat(head.data(), head.size(), ExtensionOf(innerName));
        if (inner == FileFormat::Unknown || inner == FileFormat::GZIP || inner == FileFormat::ZSTD) {
            err = "gzip does not contain an image";
            return nullptr;
        }
        Buffer raw;
        if (!Gunzip(data, size, raw, err)) return nullptr;
        return DecodeForThumbnail(raw.data(), raw.size(), thumbSize, err, innerName);
    }
    if (f == FileFormat::J2KBox || f == FileFormat::J2KStream) {
        // Two resolution levels above the thumbnail keep it sharp after the area downscale.
        if (ImagePtr pv = DecodePreview(data, size, nameHint, std::max(thumbSize * 2, 256u), err)) return pv;
    }
    if (f == FileFormat::JPEG) {
        // Reduced in the decoder (by 8 for a camera's JPEG at 256 px): no full-size decode.
        auto img = std::make_shared<Image>();
        std::string jerr;
        if (DecodeJpegThumbnail(data, size, thumbSize, *img, jerr)) return img;
    }
    if (f == FileFormat::JXL) {
        // Thumbnail-sized straight from the decoder (no full-size buffer); float images take the full path.
        auto img = std::make_shared<Image>();
        std::string jerr;
        if (DecodeJxlThumbnail(data, size, thumbSize, *img, jerr)) return img;
    }
    if (f == FileFormat::FITS) {
        // A Bayer frame binned 2x2 into colour (BayerBin), not debayered at full size: a quarter of the pixels.
        opt.bayer = -1;
        ImagePtr img = DecodeMemory(data, size, nameHint, err, opt);
        if (img && !img->cfa.empty() && BayerBin(*img, img->cfa)) {
            img->debayered = true;  // its colours made: each fitted by its own statistics (as the viewer opens it)
            img->details += ", binned 2x2 for the thumbnail";
        }
        return img;
    }
    if (f == FileFormat::SVG) {
        // Drawn at the thumbnail's size, not at the viewer's and scaled down. What a drawing costs goes with the
        // number of its elements, not with its pixels (0.1 to 0.3 s per MB of plot or map), and it cannot be
        // stopped: a file that would hold Explorer's thumbnail host for seconds gets no thumbnail.
        if (size > (size_t(8) << 20)) { err = "SVG: too large for a thumbnail"; return nullptr; }
        auto img = std::make_shared<Image>();
        if (!DecodeSvg(data, size, thumbSize, *img, err)) return nullptr;
        img->format = FormatName(f);
        return img;
    }
    if (f == FileFormat::RAW) {
        // Embedded thumbnail first (a few ms), else half-size 8-bit LibRaw develop, else WIC fallback.
        auto img = std::make_shared<Image>();
        if (DecodeRawThumbnail(data, size, ExtensionOf(nameHint), *img, err) || DecodeWic(data, size, *img, err)) {
            DropOpaqueAlpha(*img);
            ComputeStats(*img);
            return img;
        }
        return nullptr;
    }
    if (f == FileFormat::TIFF) {
        // An overview (TiffThumbSide), when it has one: a map of gigapixels in a few ms. Without one the
        // page whole, up to a gigapixel.
        opt.fitSide = TiffThumbSide(thumbSize);
        opt.maxPixels = 1'000'000'000;
    }
    return DecodeMemory(data, size, nameHint, err, opt);
}

ImagePtr DecodeTiffForThumbnail(const std::function<bool(uint64_t at, void* dst, size_t n)>& read, uint64_t size, uint32_t thumbSize,
                                std::string& err, const std::wstring& name)
{
    TiffParts parts;
    if (!parts.Open(read, size, err, true)) return nullptr;
    const TiffPage& page = parts.Pages()[0];
    const TiffLevel* l = TiffLevelFor(page, TiffThumbSide(thumbSize));
    if (!l) { err = "TIFF: no overview"; return nullptr; }
    if (!parts.CanCut(*l, err)) return nullptr;
    uint32_t x = 0, y = 0, w = l->w, h = l->h;
    Buffer tiff;
    if (uint64_t(w) * h > 100'000'000) { err = "TIFF: no small overview"; return nullptr; }
    if (!parts.Cut(page, *l, x, y, w, h, tiff, err, true)) return nullptr;
    return DecodeForThumbnail(tiff.data(), tiff.size(), thumbSize, err, name);
}

namespace {
// Adds up the samples of an integer image's pixels at every stepX, stepY of a part of it, each channel's in sum; how many
// pixels. (A few thousand million at the most: 16 x 16 to 32 x 32 of 16 bits.)
template <typename T>
uint32_t SumSamples(const Image& img, uint32_t x0, uint32_t x1, uint32_t stepX, uint32_t y0, uint32_t y1, uint32_t stepY, double (&sum)[4])
{
    const uint32_t ch = img.channels;
    x1 = std::min(x1, img.width);
    y1 = std::min(y1, img.height);
    uint32_t n = 0;
    __m128i all = _mm_setzero_si128();
    for (uint32_t y = y0; y < y1; y += stepY) {
        const T* s = reinterpret_cast<const T*>(img.Row(y)) + size_t(x0) * ch;
        const size_t step = size_t(stepX) * ch;
        for (uint32_t x = x0; x < x1; x += stepX, ++n, s += step) {
            uint64_t px = 0;
            std::memcpy(&px, s, ch * sizeof(T));
            const __m128i v = _mm_cvtsi64_si128(int64_t(px));
            all = _mm_add_epi32(all, sizeof(T) == 1 ? _mm_cvtepu8_epi32(v) : _mm_cvtepu16_epi32(v));
        }
    }
    alignas(16) uint32_t c[4];
    _mm_store_si128(reinterpret_cast<__m128i*>(c), all);
    for (uint32_t i = 0; i < ch; ++i) sum[i] = c[i];
    return n;
}
}

void MakeThumbnailBGRA(Image& img, uint32_t thumbSize, std::vector<uint32_t>& bgra, uint32_t& w, uint32_t& h,
    bool& hasAlpha)
{
    const double scale = std::min(1.0, std::min(double(thumbSize) / img.width, double(thumbSize) / img.height));
    w = std::max(1u, uint32_t(std::lround(img.width * scale)));
    h = std::max(1u, uint32_t(std::lround(img.height * scale)));
    if (img.IsCmyk()) {  // CMYK inks (cmyk.h): reduced as inks, then the sRGB they are shown as
        const ImagePtr small = scale < 1.0 ? ResizeImage(img, w, h) : nullptr;
        if (const ImagePtr rgb = CmykToRgbImage(small ? *small : img)) {
            MakeThumbnailBGRA(*rgb, thumbSize, bgra, w, h, hasAlpha);
            return;
        }
    }
    hasAlpha = img.srcChannels == 2 || img.srcChannels == 4;
    bgra.assign(size_t(w) * h, 0);

    // Display window, as the viewer opens it: a DICOM file's own window (one among its values), else the image's bit
    // depth for integers and min..max for float data outside [0, 1]. Inverted (MONOCHROME1): turned round, lo above hi.
    float lo = 0, hi = float(img.NominalMax());
    if (img.HasFileWindow() && !img.statsValid) ComputeStats(img);  // (whether its window lies among its values)
    if (img.UsesFileWindow()) {
        lo = img.windowLo;
        hi = img.windowHi;
    } else if (img.type == PixelType::F32 && img.statsValid) {
        float mn = img.minV[0], mx = img.maxV[0];
        for (uint32_t c = 1; c < std::min<uint32_t>(img.channels, 3); ++c) { mn = std::min(mn, img.minV[c]); mx = std::max(mx, img.maxV[c]); }
        if (mn < 0 || mx > 1) { lo = mn; hi = mx > mn ? mx : mn + 1; }
    }
    if (img.inverted) std::swap(lo, hi);
    const float range = hi - lo;
    const float inv = 255.0f / (std::fabs(range) > 1e-20f ? range : 1e-20f);
    // Astronomy data as the viewer opens it: a gray frame in the auto stretch, a colour picture (three planes, a Bayer
    // frame binned into colour) with its auto colour (App::AutoColorOnOpen: each colour's STF as its curve, the same
    // window and midtones balance). The pixels are averaged first, then stretched (the mean of the light, as the
    // viewer's reduced levels show it).
    const bool astro = AstroImage(img);
    Stretch st;
    float stInv[3] = {0, 0, 0};
    if (astro) {
        st = AutoStretch(img, MeasureStretch(img), false);
        for (int c = 0; c < 3; ++c) stInv[c] = 1.0f / std::max(1e-20f, st.hi[c] - st.lo[c]);
    }
    // An HDR or BT.2020 picture (PQ, HLG, scRGB) as the viewer draws it on an SDR monitor: tone-mapped (color.h) into
    // sRGB from its signal, 0..NominalMax (float: 0..1), the averaged pixel's.
    const bool managed = !astro && !img.UsesFileWindow() && img.color.Managed();
    ColorTransform ct;
    float sigInv = 1.0f;
    if (managed) {
        if (!img.statsValid) ComputeStats(img);
        ComputeLightPeak(img);  // (the tone curve's source peak; an image that has it is only read)
        ct = MakeColorTransform(img, OutputInfo{});
        sigInv = img.type == PixelType::F32 ? 1.0f : 1.0f / float(img.NominalMax());
    }
    const float alphaInv = 255.0f / float(img.NominalMax());
    const RawBayer* raw = img.raw.get();
    const uint32_t ch = raw ? 3u : img.channels;  // a mosaic: the demosaiced pixel's channels
    ParallelRange(h, 4, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const uint32_t sy0 = uint32_t(uint64_t(y) * img.height / h), sy1 = std::max(sy0 + 1, uint32_t(uint64_t(y + 1) * img.height / h));
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t sx0 = uint32_t(uint64_t(x) * img.width / w), sx1 = std::max(sx0 + 1, uint32_t(uint64_t(x + 1) * img.width / w));
                double sum[4] = {0, 0, 0, 0};
                // Sample at most ~16x16 source pixels per output pixel (fast and smooth enough).
                const uint32_t stepY = std::max(1u, (sy1 - sy0) / 16), stepX = std::max(1u, (sx1 - sx0) / 16);
                uint32_t n = 0;
                if (!raw && img.type != PixelType::F32) {
                    n = img.type == PixelType::U8 ? SumSamples<uint8_t>(img, sx0, sx1, stepX, sy0, sy1, stepY, sum)
                                                  : SumSamples<uint16_t>(img, sx0, sx1, stepX, sy0, sy1, stepY, sum);
                } else for (uint32_t sy = sy0; sy < sy1; sy += stepY)
                    for (uint32_t sx = sx0; sx < sx1; sx += stepX, ++n) {
                        if (raw) {  // one demosaic of the sample, its three channels
                            uint16_t rgb[3];
                            DemosaicRawPixel(img, sx, sy, rgb);
                            for (uint32_t c = 0; c < 3; ++c) sum[c] += rgb[c];
                        } else {
                            for (uint32_t c = 0; c < ch; ++c) sum[c] += img.Sample(sx, sy, c);
                        }
                    }
                float v[4];
                for (uint32_t c = 0; c < 4; ++c) v[c] = c < ch ? float(sum[c] / n) : 0.0f;
                float r, g, b, a = 255;
                auto map = [&](float s, int c) {
                    if (astro) return float(255.0 * Mtf(st.mid[c], std::clamp((s - st.lo[c]) * stInv[c], 0.0f, 1.0f)));
                    return std::clamp((s - lo) * inv, 0.0f, 255.0f);
                };
                if (managed) {
                    const float s[3] = {v[0] * sigInv, (ch <= 2 ? v[0] : v[1]) * sigInv, (ch <= 2 ? v[0] : v[2]) * sigInv};
                    float o[3];
                    ApplyColorTransform(ct, s, o);
                    auto q = [](float f) { return f == f ? std::clamp(f * 255.0f, 0.0f, 255.0f) : 0.0f; };  // (NaN: black)
                    r = q(o[0]);
                    g = q(o[1]);
                    b = q(o[2]);
                    if (ch == 2) a = std::clamp(v[1] * alphaInv, 0.0f, 255.0f);
                    else if (ch >= 4 && img.srcChannels == 4) a = std::clamp(v[3] * alphaInv, 0.0f, 255.0f);
                } else if (ch <= 2) { r = g = b = map(v[0], 0); if (ch == 2) a = std::clamp(v[1] * alphaInv, 0.0f, 255.0f); }
                else { r = map(v[0], 0); g = map(v[1], 1); b = map(v[2], 2); if (img.srcChannels == 4) a = std::clamp(v[3] * alphaInv, 0.0f, 255.0f); }
                const float pa = a / 255.0f;  // premultiply
                bgra[y * w + x] = (uint32_t(a + 0.5f) << 24) | (uint32_t(r * pa + 0.5f) << 16) | (uint32_t(g * pa + 0.5f) << 8) | uint32_t(b * pa + 0.5f);
            }
        }
    });
}

} // namespace deneb
