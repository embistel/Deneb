// deneb-cli: headless decoder front-end for testing and benchmarking.
//   deneb-cli info <file>...                 format, size, type, decoder, timings
//   deneb-cli hash <file>...                 SHA-256 of the packed native pixels (compare with reference decoders)
//                                            (info / hash --pages: every page of a multi-page TIFF, FITS or
//                                            DICOM file, "name#N")
//   deneb-cli bench <file> [n] [--cpu|--gpu|--igpu] [--gap ms]   decode n times, print min/avg (--igpu: a JPEG on
//                                            the integrated GPU's JPEG engine, a JPEG XL with its last steps on the
//                                            integrated GPU, an AVIF on its AV1 decoder, a HEIC on its HEVC decoder,
//                                            an HTJ2K with its wavelet there, an OpenEXR's halves made floats there;
//                                            --gap: idle that long before each; --preview: when a large JPEG XL gives
//                                            its 1/8 picture)
//   (every decode: --threads N: on N threads at most, as a smaller CPU would; --no-igpu: the integrated GPU not used,
//   as with Settings > Integrated GPU off; --igpu-auto: its decoders up, each file given to it or not as the viewer
//   would after its first frame; --gpu-auto: CUDA up too; DENEB_IGPU_TEST=none
//   in the environment: as on a PC without one, =fail: its decodes fail once set up, the CPU decodes again)
//   deneb-cli pages <file> [--workers N] [--limit N] [--with-igpu] [--with-gpu] [--no-gates] [--free-gpu] [--first K] [--rounds R]
//                                            every page of a multi-page file (a DICOM file's frames) decoded once, by
//                                            decoders side by side, each taking the next page when free: N threads on
//                                            the CPU (default 3, the viewer's loader; --limit: each decode on N threads
//                                            at most, as a background page has half), a thread feeding the iGPU's JPEG
//                                            engine, one feeding nvJPEG / nvJPEG2000 (--no-gates: JPEGs of any size, for
//                                            measuring; --free-gpu: the CPU threads take a GPU decoder when it is free,
//                                            as the viewer's background pages do); wall time and pages/s for each round,
//                                            each decoder's share
//   deneb-cli tune <file.jpg>... [--runs N] [--stored TEXT]  the JPEG strip count learned for this power state as the
//                                            viewer learns it: the files decoded in turn N times (default 10), each
//                                            decode's count and time, then what the viewer would keep in Deneb.ini
//   deneb-cli gpucaps                        the CPU, the GPUs with what the GPU paths ask of them, the hardware decoders
//   deneb-cli selftest <dir>                 decode every supported file in a folder (and check the orientation
//                                            arithmetic the rotated / flipped view and Save rely on)
//   deneb-cli dump <file> <out.raw> [--page N]  write packed native pixels (N: a page of a multi-page TIFF or
//                                            FITS, a frame of a DICOM file, 1-based; --preview: the 1/8 picture a
//                                            large JPEG XL gives while it is decoded, in place of the whole)
//   (info / hash / dump: --bayer off|RGGB|GRBG|GBRG|BGGR: a Bayer FITS frame raw, or debayered in that pattern)
//   (every decode: --lens off: a camera RAW without its lens distortion corrected)
//   deneb-cli encode <file> <out.png|.tif|.jph|.jpg|.jxl|.bmp>  re-encode (round-trip tests; PNG / TIFF / JPEG / JPEG XL
//                                            carry the input's ICC profile, EXIF and XMP as Save writes them, a .bmp its
//                                            XMP beside it; JPEG at quality 90, a .jxl lossless or, with --lossy, at
//                                            quality 90, a .bmp 8-bit)
//                                            [--crop x,y,w,h] [--turn N] [--size W,H]  that part, turned as EXIF orientation
//                                            N, resized: a map's TIFF keeps its place
//   (every decode: --bands B | R,G,B | ndvi, ndwi, ndmi, mndwi, nbr | "(b4-b1)/(b4+b1)" | db, phase, intensity: what of a
//   multi-band or complex TIFF is read)
//   deneb-cli tiles <file>...                parts of each TIFF page (and of its reduced levels) read as the viewer reads
//                                            one too large for the memory, against the whole page decoded; JPEGs too
//   (info: --budget MB: a page of more bytes than that opened as one too large; --fit N: from the smallest overview of N
//   pixels or more; bench --cold: the file out of Windows' cache each time, --read: read whole, not mapped)
//   deneb-cli meta <file>...                 the ICC profile and EXIF Save / Copy would carry from each file
//   deneb-cli light <file>... [--bins] [--headroom STOPS]  range, colours and light as the info panel says them: declared
//                                            by the file, and measured from its pixels (--bins: with more digits, and the
//                                            histogram; --headroom: a gain map applied, as on such an HDR display)
//   deneb-cli geo [--json] [--decode] [--page n] <file>...  where each map's pixels are on the earth (the info
//                                                panel's lines; --decode: as the viewer decodes it, Image::geo)
//   deneb-cli jpegcrop <file.jpg> <out.jpg> x,y,w,h [--orient N]  lossless JPEG crop as Save writes it (region
//                                            as shown, EXIF orientation applied; --orient: the view turned as N on top,
//                                            written into the orientation tag); prints the region kept
//   deneb-cli adjust <file> <out> [--brightness B] [--contrast C] [--pivot P] [--red R]
//                                            [--green G] [--blue B] [--hue DEG] [--saturation S] [--temperature T]
//                                            [--black BP] [--shadow SH] [--mid R] [--mid-contrast MC] [--white WP]
//                                            [--highlight HL] (the levels: BP, WP, P in 1/10000, R in 1/1000)
//                                            [--highlights H] [--shadows S] [--exposure EX] [--gamma GA] (1.7's H and X)
//                                            [--curve x,y;...] [--curve-r|-g|-b|-k x,y;...] [--roi x0,y0,x1,y1:B,C[,...]]...
//                                            [--roi-curve x0,y0,x1,y1:m|r|g|b|k:x,y;...]... [--auto] [--roi-auto x0,y0,x1,y1]...
//                                            [--crop x,y,w,h]
//                                            [--cpu|--gpu]  adjustments baked in (CPU reference vs compute shader)
//   deneb-cli thumb <file> <out.png> [size] [--runs N]  thumbnail via Deneb's code path (N runs: timings)
//   deneb-cli shellthumb <file> <out.png> [size] thumbnail via Explorer (tests the registered DenebThumb.dll)
//   deneb-cli dllthumb <file> <out.png> [size] [--dll <DenebThumb.dll>]  thumbnail of the DenebThumb.dll beside
//                                            deneb-cli (or --dll) as Explorer's thumbnail host runs it, unregistered
//   deneb-cli marks <file>...                Explorer badge: EXIF, point tags, the overlay (i, i+), timings
//   deneb-cli shelloverlay <file>...         the registered overlay handlers' answers (tests DenebThumb.dll)
//   deneb-cli frames <file> [outdir] [--loops N]  animation: every composited frame (PNG into outdir), delays,
//                                                 decode times, memory; checks frame 1 = the still and loop 2 = loop 1
#include "adjustgpu.h"
#include "arch.h"
#include "codec/anim.h"
#include "codec/bayer.h"
#include "codec/bandmath.h"
#include "codec/codec.h"
#include "cmyk.h"
#include "color.h"
#include "colorprofile.h"
#include "settings.h"
#include "codec/igpu.h"
#include "codec/exrgpu.h"
#include "codec/j2kgpu.h"
#include "codec/jxlgpu.h"
#include "codec/avifgpu.h"
#include "codec/heifgpu.h"
#include "codec/nvj2k.h"
#include "dirlist.h"
#include "gdiview.h"
#include "geo.h"
#include "gpucaps.h"
#include "thumbnail.h"
#include "thumb/badge.h"
#include "thumb/thumbreg.h"
#include "xmp.h"
#include "light.h"

#include <windows.h>
#include <bcrypt.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <thumbcache.h>
#include <charls/charls.h>
#include <jxl/encode.h>
#include <jxl/thread_parallel_runner.h>
#include <tinyexr.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace deneb;

namespace {
// The pixels interleaved without the RGB padding channel. A camera RAW's mosaic (one sample a pixel, three of
// colour) is developed first: what the viewer's GPU draws for it.
std::vector<uint8_t> Packed(const Image& img)
{
    if (img.IsRawBayer()) {
        const ImagePtr developed = DevelopRawImage(img);
        return developed ? Packed(*developed) : std::vector<uint8_t>();
    }
    const uint32_t oc = img.srcChannels == 3 && !img.IsCmyk() ? 3 : img.channels;  // (CMYK: the four inks)
    const size_t bps = BytesPerSample(img.type);
    std::vector<uint8_t> out(size_t(img.width) * img.height * oc * bps);
    for (uint32_t y = 0; y < img.height; ++y) {
        const uint8_t* s = img.Row(y);
        uint8_t* d = out.data() + size_t(y) * img.width * oc * bps;
        if (oc == img.channels) { std::memcpy(d, s, img.RowBytes()); continue; }
        for (uint32_t x = 0; x < img.width; ++x) std::memcpy(d + size_t(x) * oc * bps, s + size_t(x) * img.channels * bps, oc * bps);
    }
    return out;
}

std::string Sha256(const std::vector<uint8_t>& data)
{
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    uint8_t digest[32] = {};
    BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0);
    BCryptHashData(h, const_cast<PUCHAR>(data.data()), ULONG(data.size()), 0);
    BCryptFinishHash(h, digest, 32, 0);
    BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    std::string s;
    for (uint8_t b : digest) s += Format("%02x", b);
    return s;
}

const char* TypeName(PixelType t) { return t == PixelType::U8 ? "u8" : t == PixelType::U16 ? "u16" : "f32"; }

// ---- test encoders (round-trip corpus for formats Pillow/OpenCV cannot write here)
// effort: 1-10, 0 = libjxl default (7). decodingSpeed: cjxl --faster_decoding, 0-4.
bool TestEncodeJxl(const Image& img, Buffer& out, bool lossy, int effort, int decodingSpeed, std::string& err)
{
    if (img.type == PixelType::F32) { err = "float not supported"; return false; }
    const std::vector<uint8_t> px = Packed(img);
    const uint32_t oc = img.srcChannels == 3 ? 3 : img.channels;
    JxlEncoder* enc = JxlEncoderCreate(nullptr);
    void* runner = JxlThreadParallelRunnerCreate(nullptr, JxlThreadParallelRunnerDefaultNumWorkerThreads());
    JxlEncoderSetParallelRunner(enc, JxlThreadParallelRunner, runner);
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = img.width;
    info.ysize = img.height;
    info.bits_per_sample = img.type == PixelType::U8 ? 8 : img.bitDepth;
    info.num_color_channels = img.isGray ? 1 : 3;
    const bool alpha = img.srcChannels == 2 || img.srcChannels == 4;
    info.num_extra_channels = alpha ? 1 : 0;
    info.alpha_bits = alpha ? info.bits_per_sample : 0;
    info.uses_original_profile = lossy ? JXL_FALSE : JXL_TRUE;
    bool ok = JxlEncoderSetBasicInfo(enc, &info) == JXL_ENC_SUCCESS;
    JxlColorEncoding ce;
    JxlColorEncodingSetToSRGB(&ce, img.isGray ? JXL_TRUE : JXL_FALSE);
    ok = ok && JxlEncoderSetColorEncoding(enc, &ce) == JXL_ENC_SUCCESS;
    JxlEncoderFrameSettings* fs = JxlEncoderFrameSettingsCreate(enc, nullptr);
    if (lossy) JxlEncoderSetFrameDistance(fs, 1.0f);
    else JxlEncoderSetFrameLossless(fs, JXL_TRUE);
    if (effort > 0) ok = ok && JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_EFFORT, effort) == JXL_ENC_SUCCESS;
    if (decodingSpeed > 0)
        ok = ok && JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_DECODING_SPEED, decodingSpeed) == JXL_ENC_SUCCESS;
    JxlBitDepth bd{JXL_BIT_DEPTH_FROM_CODESTREAM, 0, 0};
    JxlEncoderSetFrameBitDepth(fs, &bd);
    JxlPixelFormat pf{oc, img.type == PixelType::U8 ? JXL_TYPE_UINT8 : JXL_TYPE_UINT16, JXL_NATIVE_ENDIAN, 0};
    ok = ok && JxlEncoderAddImageFrame(fs, &pf, px.data(), px.size()) == JXL_ENC_SUCCESS;
    JxlEncoderCloseInput(enc);
    std::vector<uint8_t> buf(1 << 20);
    size_t used = 0;
    JxlEncoderStatus st = JXL_ENC_NEED_MORE_OUTPUT;
    while (ok && st == JXL_ENC_NEED_MORE_OUTPUT) {
        uint8_t* next = buf.data() + used;
        size_t avail = buf.size() - used;
        st = JxlEncoderProcessOutput(enc, &next, &avail);
        used = size_t(next - buf.data());
        if (st == JXL_ENC_NEED_MORE_OUTPUT) buf.resize(buf.size() * 2);
    }
    ok = ok && st == JXL_ENC_SUCCESS;
    JxlEncoderDestroy(enc);
    JxlThreadParallelRunnerDestroy(runner);
    if (!ok) { err = "libjxl encode failed"; return false; }
    out.Resize(used);
    std::memcpy(out.data(), buf.data(), used);
    return true;
}

bool TestEncodeJls(const Image& img, Buffer& out, std::string& err)
{
    if (img.type == PixelType::F32) { err = "float not supported"; return false; }
    try {
        const std::vector<uint8_t> px = Packed(img);
        const uint32_t oc = img.srcChannels == 3 ? 3 : img.channels;
        charls::jpegls_encoder enc;
        enc.frame_info({img.width, img.height, int32_t(img.type == PixelType::U8 ? 8 : img.bitDepth), int32_t(oc)});
        if (oc > 1) enc.interleave_mode(charls::interleave_mode::sample);
        std::vector<uint8_t> dst(enc.estimated_destination_size());
        enc.destination(dst);
        const size_t n = enc.encode(px);
        out.Resize(n);
        std::memcpy(out.data(), dst.data(), n);
        return true;
    } catch (const std::exception& e) {
        err = e.what();
        return false;
    }
}

bool TestEncodeExr(const Image& img, Buffer& out, std::string& err)
{
    if (img.IsRawBayer()) {  // Sample would demosaic every pixel four times
        const ImagePtr developed = DevelopRawImage(img);
        return developed ? TestEncodeExr(*developed, out, err) : (err = "RAW develop failed", false);
    }
    std::vector<float> rgba(size_t(img.width) * img.height * 4);
    for (uint32_t y = 0; y < img.height; ++y)
        for (uint32_t x = 0; x < img.width; ++x)
            for (uint32_t c = 0; c < 4; ++c) {
                const uint32_t sc = img.channels == 1 ? 0 : img.channels == 2 ? (c == 3 ? 1 : 0) : c;
                const double v = c == 3 && (img.channels == 1) ? img.NominalMax() : img.Sample(x, y, sc);
                rgba[(size_t(y) * img.width + x) * 4 + c] = float(v / (img.type == PixelType::F32 ? 1.0 : img.NominalMax()));
            }
    unsigned char* mem = nullptr;
    const char* e = nullptr;
    size_t n = SaveEXRToMemory(rgba.data(), int(img.width), int(img.height), 4, 0, &mem, &e);
    if (!n) { err = e ? e : "EXR encode failed"; return false; }
    out.Resize(n);
    std::memcpy(out.data(), mem, n);
    free(mem);
    return true;
}

// Largest per-sample difference between two images of the same size, compared as RGBA in native units
// (gray expanded, missing alpha = opaque); -1 when the sizes differ.
double MaxDiffRGBA(const Image& a, const Image& b)
{
    if (a.width != b.width || a.height != b.height) return -1;
    auto rgba = [](const Image& img, uint32_t x, uint32_t y, uint32_t c) {
        const bool alpha = img.srcChannels == 2 || img.srcChannels == 4;
        if (c == 3) return alpha ? img.Sample(x, y, img.srcChannels == 2 ? 1 : 3) : img.NominalMax();
        return img.Sample(x, y, img.srcChannels <= 2 ? 0 : c);
    };
    double worst = 0;
    for (uint32_t y = 0; y < a.height; ++y)
        for (uint32_t x = 0; x < a.width; ++x) {
            // Fully transparent pixels: the colour does not matter.
            if (rgba(a, x, y, 3) == 0 && rgba(b, x, y, 3) == 0) continue;
            for (uint32_t c = 0; c < 4; ++c) worst = std::max(worst, std::fabs(rgba(a, x, y, c) - rgba(b, x, y, c)));
        }
    return worst;
}

void PrintInfo(const std::wstring& path, const Image& img)
{
    printf("%s\t%ux%u\tch=%u\t%s\tbits=%u\t%s\t%s\t[%s]\tread=%.1f inflate=%.1f decode=%.1f ms\trange=%g..%g",
        WideToUtf8(FileNameOf(path)).c_str(), img.width, img.height, img.srcChannels, TypeName(img.type), img.bitDepth,
        img.format.c_str(), img.decoder.c_str(), img.details.c_str(), img.readMs, img.inflateMs, img.decodeMs, img.minV[0], img.maxV[0]);
    const ColorInfo& c = img.color;
    printf("\tcicp=%u/%u/%u%s\t%s", c.primaries, c.transfer, c.matrix, c.fullRange ? "" : " limited", ColorDescription(c).c_str());
    if (c.Managed()) {
        const ColorTransform t = MakeColorTransform(img, OutputInfo{});
        printf("\t%s: content peak %.0f cd/m2%s", ColorShortName(c).c_str(), t.srcPeak, t.toneMap != ToneCurve::None ? ", tone-mapped" : "");
    }
    if (img.IsCmyk())
        printf("\tCMYK %s (%s, table %.0f ms)", WideToUtf8(img.cmyk->name).c_str(), WideToUtf8(img.cmyk->from).c_str(), img.cmyk->buildMs);
    if (img.HasFileWindow()) printf("\twindow=%g..%g (%s)", img.windowLo, img.windowHi, img.windowText.c_str());
    if (img.inverted) printf("\tinverted");
    if (img.pageCount > 1) printf("\tpage %u of %u", img.page + 1, img.pageCount);
    printf("\n");
}

// The CPU's tabulated colour transform (ColorTables, one pixel and eight at once) against the exact one on up to 200,000 pixels of
// an HDR / BT.2020 image, in 8-bit steps.
void CheckColorTables(const Image& img, bool wide)
{
    const ColorTransform t = MakeColorTransform(img, OutputInfo{}, wide);
    printf("  transform: reach %.3f below, %.3f above", t.fit.low, t.fit.high);
    if (img.type == PixelType::F32 || img.srcChannels <= 2) { printf("\n"); return; }
    const float top = float(img.NominalMax()), lo[3] = {0, 0, 0}, hi[3] = {top, top, top};
    const ColorTables tables(t, lo, hi, uint32_t(top));
    int one = 0, eight = 0;
    const size_t step = std::max<size_t>(1, size_t(img.width) * img.height / 200000);
    uint32_t c[3][8];
    for (size_t i = 0, k = 0; i < size_t(img.width) * img.height; i += step) {
        const uint32_t x = uint32_t(i % img.width), y = uint32_t(i / img.width);
        for (uint32_t j = 0; j < 3; ++j) c[j][k] = uint32_t(img.Sample(x, y, j));
        if (++k < 8) continue;
        k = 0;
        alignas(32) uint32_t v[8] = {};
        if (tables.VectorMap()) {
            const auto load = [&](int j) { return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(c[j])); };
            _mm256_store_si256(reinterpret_cast<__m256i*>(v), tables.MapBGRA8(load(0), load(1), load(2)));
        }
        for (int n = 0; n < 8; ++n) {
            const float in[3] = {float(c[0][n]) / top, float(c[1][n]) / top, float(c[2][n]) / top};
            float out[3];
            ApplyColorTransform(t, in, out);
            const uint32_t s = tables.MapBGRA(c[0][n], c[1][n], c[2][n]);
            for (int j = 0; j < 3; ++j) {
                const int a = int(std::clamp(out[j], 0.0f, 1.0f) * 255 + 0.5f), b = int(s >> (16 - 8 * j) & 255), w = int(v[n] >> (16 - 8 * j) & 255);
                one = std::max(one, std::abs(a - b));
                if (tables.VectorMap()) eight = std::max(eight, std::abs(w - b));
            }
        }
    }
    printf("; tables against exact: worst %d, eight at once against one: worst %d (8-bit steps)\n", one, eight);
}

// The orientation arithmetic the turned / flipped view and Save rely on, on a small image no turn or flip leaves as it
// is: each composition against one orientation applied after the other, the inverses, and the point mappings
// (OrientedToImage / ImageToOriented) against the pixels ApplyOrientation moves. Returns the failures.
int CheckOrientations()
{
    Image img;
    img.Allocate(5, 3, 1, PixelType::U8, 8);
    img.pixels.Resize(img.TotalBytes());
    for (size_t i = 0; i < img.TotalBytes(); ++i) img.pixels.data()[i] = uint8_t(i + 1);
    const auto same = [](const Image& a, const Image& b) {
        return a.width == b.width && a.height == b.height && !std::memcmp(a.pixels.data(), b.pixels.data(), a.TotalBytes());
    };
    int bad = 0;
    for (int a = 1; a <= 8; ++a) {
        for (int b = 1; b <= 8; ++b) {
            ImagePtr twice = OrientedImage(img, a);
            ApplyOrientation(*twice, b);
            if (!same(*twice, *OrientedImage(img, ComposeOrientation(a, b)))) {
                printf("FAIL\torientation %d then %d is not %d\n", a, b, ComposeOrientation(a, b));
                ++bad;
            }
        }
        if (ComposeOrientation(a, InverseOrientation(a)) != 1 || ComposeOrientation(InverseOrientation(a), a) != 1) {
            printf("FAIL\torientation %d: inverse %d\n", a, InverseOrientation(a));
            ++bad;
        }
        const ImagePtr shown = OrientedImage(img, a);
        for (uint32_t dy = 0; dy < shown->height; ++dy)
            for (uint32_t dx = 0; dx < shown->width; ++dx) {
                double x, y, bx, by;
                OrientedToImage(a, img.width, img.height, dx + 0.5, dy + 0.5, x, y);
                ImageToOriented(a, img.width, img.height, x, y, bx, by);
                const uint32_t sx = uint32_t(std::floor(x)), sy = uint32_t(std::floor(y));
                if (sx >= img.width || sy >= img.height || img.Row(sy)[sx] != shown->Row(dy)[dx] || bx != dx + 0.5 || by != dy + 0.5) {
                    printf("FAIL\torientation %d: shown pixel (%u, %u) maps to (%.1f, %.1f)\n", a, dx, dy, x, y);
                    ++bad;
                    dy = shown->height;
                    break;
                }
            }
    }
    printf("%s\torientations: 64 compositions, inverses, point mappings\n", bad ? "FAIL" : "OK");
    return bad;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc == 2 && !wcscmp(argv[1], L"gpucaps")) return PrintGpuCaps();
    if (argc < 3) {
        fprintf(stderr, "usage: deneb-cli info|hash|bench|selftest|gpucaps|dump|encode ...\n");
        return 2;
    }
    const std::wstring cmd = argv[1];
    DecodeOptions opt;
    bool allPages = false;
    bool igpuAuto = false, cudaAuto = false;
    // The options below that take a value: files() skips the value with the option (a new one goes in both places).
    static const wchar_t* const kValued[] = {L"--page", L"--bayer", L"--lens", L"--camera-color", L"--runs", L"--stored", L"--gap", L"--threads", L"--workers", L"--limit", L"--rounds", L"--first", L"--budget", L"--fit", L"--bands", L"--headroom"};
    auto valued = [](const wchar_t* a) { return std::any_of(std::begin(kValued), std::end(kValued), [a](const wchar_t* v) { return !wcscmp(a, v); }); };
    for (int i = 2; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--pages")) allPages = true;
        if (!wcscmp(argv[i], L"--budget") && i + 1 < argc) opt.memoryBudget = uint64_t(std::max(1, _wtoi(argv[i + 1]))) << 20;  // MB of a TIFF page
        if (!wcscmp(argv[i], L"--bands") && i + 1 < argc) {  // 4, 5,3,2, ndvi, phase, "(b4-b1)/(b4+b1)" ...
            std::string e;
            if (!ParseBandPick(WideToUtf8(argv[i + 1]), opt.bands, e)) { fprintf(stderr, "--bands: %s\n", e.c_str()); return 1; }
        }
        if (!wcscmp(argv[i], L"--fit") && i + 1 < argc) opt.fitSide = uint32_t(std::max(1, _wtoi(argv[i + 1])));  // a TIFF's overview will do
        if (!wcscmp(argv[i], L"--page") && i + 1 < argc) opt.page = uint32_t(std::max(1, _wtoi(argv[i + 1])) - 1);
        if (!wcscmp(argv[i], L"--bayer") && i + 1 < argc) {
            const std::string b = BayerParse(WideToUtf8(argv[i + 1]));
            opt.bayer = !_wcsicmp(argv[i + 1], L"off") ? -1 : 0;
            for (int k = 1; k <= 4; ++k)
                if (b == BayerName(k)) opt.bayer = k;
        }
        if (!wcscmp(argv[i], L"--lens") && i + 1 < argc) opt.lensCorrection = _wcsicmp(argv[i + 1], L"off") != 0;
        if (!wcscmp(argv[i], L"--camera-color") && i + 1 < argc) opt.cameraColor = _wcsicmp(argv[i + 1], L"off") != 0;
        if (!wcscmp(argv[i], L"--cpu")) opt.j2kPath = opt.jpegPath = opt.rawPath = opt.jxlPath = opt.avifPath = opt.heifPath = CpuGpu::ForceCpu;
        if (!wcscmp(argv[i], L"--gpu")) opt.j2kPath = opt.jpegPath = CpuGpu::ForceGpu;
        if (!wcscmp(argv[i], L"--igpu"))
            opt.j2kPath = opt.jpegPath = opt.jxlPath = opt.avifPath = opt.heifPath = opt.exrPath = CpuGpu::ForceIgpu;
        if (!wcscmp(argv[i], L"--no-igpu")) opt.igpu = false;  // as Settings > Integrated GPU off
        if (!wcscmp(argv[i], L"--igpu-auto")) igpuAuto = true;
        if (!wcscmp(argv[i], L"--gpu-auto")) igpuAuto = cudaAuto = true;  // (CUDA too)
        if (!wcscmp(argv[i], L"--threads") && i + 1 < argc) SetMaxThreads(std::max(1, _wtoi(argv[i + 1])));  // a smaller CPU's
        if (!wcscmp(argv[i], L"--log")) EnableLog(true);
    }
    // --gpu: CUDA up before the first decode (the viewer starts it after its first frame), for every command.
    if (cudaAuto || (opt.j2kPath == CpuGpu::ForceGpu && cmd != L"bench")) {
        nvj2k::StartInit();
        nvj2k::WaitReady(30000);
    }
    if (opt.jpegPath == CpuGpu::ForceIgpu || igpuAuto) {  // (as the viewer has it after its first frame)
        igpu::StartInit();
        jxlgpu::StartInit();
        avifgpu::StartInit();
        heifgpu::StartInit();
        j2kgpu::StartInit();
        exrgpu::StartInit();
        igpu::WaitReady(30000);
        jxlgpu::WaitReady(30000);
        avifgpu::WaitReady(30000);
        heifgpu::WaitReady(30000);
        j2kgpu::WaitReady(30000);
        exrgpu::WaitReady(30000);
        printf("iGPU: %s\n", igpu::StatusText().c_str());
        printf("iGPU JPEG XL: %s\n", jxlgpu::StatusText().c_str());
        printf("iGPU AVIF: %s\n", avifgpu::StatusText().c_str());
        printf("iGPU HEIC: %s\n", heifgpu::StatusText().c_str());
        printf("iGPU HTJ2K: %s\n", j2kgpu::StatusText().c_str());
        printf("iGPU OpenEXR: %s\n", exrgpu::StatusText().c_str());
    }
    auto files = [&](int from) {
        std::vector<std::wstring> v;
        for (int i = from; i < argc; ++i) {
            if (valued(argv[i])) { ++i; continue; }  // and its value
            if (argv[i][0] != L'-') v.push_back(argv[i]);
        }
        return v;
    };
    int failures = 0;
    if (cmd == L"info" || cmd == L"hash") {
        for (const auto& f : files(2)) {
            uint32_t pages = 1;
            for (uint32_t page = 0; page < pages; ++page) {
                std::string err;
                DecodeOptions po = opt;
                po.page = opt.page + page;  // (from the page --page names)
                ImagePtr img = DecodeFile(f, err, po);
                const std::wstring name = page ? f + L"#" + std::to_wstring(page + 1) : f;
                if (!img) { printf("FAIL\t%s\t%s\n", WideToUtf8(FileNameOf(name)).c_str(), err.c_str()); ++failures; break; }
                if (allPages && page == 0) pages = std::max(img->pageCount, 1u);
                if (cmd == L"hash") printf("%s\t%s\t%ux%ux%u\t%s\n", Sha256(Packed(*img)).c_str(), WideToUtf8(FileNameOf(name)).c_str(), img->width, img->height, img->srcChannels == 3 && !img->IsCmyk() ? 3 : img->channels, TypeName(img->type));
                else PrintInfo(name, *img);
            }
        }
    } else if (cmd == L"light") {
        // The info panel's colour and light of each file: what it declares, and what its pixels measure. --bins: how many
        // pixels lie where, in eighths of a stop from SDR white. --headroom STOPS: a gain map applied for such a display.
        bool bins = false;
        for (int i = 2; i < argc; ++i) {
            if (!wcscmp(argv[i], L"--bins")) bins = true;
            if (!wcscmp(argv[i], L"--headroom") && i + 1 < argc) opt.hdrHeadroom = float(_wtof(argv[i + 1]));
        }
        for (const auto& f : files(2)) {
            std::string err;
            ImagePtr img = DecodeFile(f, err, opt);
            if (!img) { printf("FAIL\t%s\t%s\n", WideToUtf8(FileNameOf(f)).c_str(), err.c_str()); ++failures; continue; }
            SourceMeta m;
            ReadSourceMeta(f, m, opt.page);
            img->icc = std::move(m.icc);
            if (img->format == "JPEG" && img->icc.empty() && !m.exif.empty()) img->exifSpace = ExifColorSpace(m.exif.data(), m.exif.size());
            const double t0 = NowMs();
            const LightInfo info = ReadLight(*img, f, opt.page);
            printf("%s\t%ux%u\t%s\t%.1f ms\n", WideToUtf8(FileNameOf(f)).c_str(), img->width, img->height, img->format.c_str(), NowMs() - t0);
            for (const LightRow& r : LightRows(*img, ImageProfile(*img), &info))
                printf("  %-9s %s\n", WideToUtf8(r.label).c_str(), WideToUtf8(r.value).c_str());
            if (!bins || !info.stats.valid) continue;
            printf("  exact     peak %.9g, brightest %.9g, average %.9g, over %.9g\n", info.stats.peak, info.stats.brightest, info.stats.average, info.stats.over);
            for (size_t i = 0; i < info.stats.bins.size(); ++i)
                if (info.stats.bins[i]) printf("  bin\t%.3f\t%u\n", LightStats::kLowest + double(i) / LightStats::kPerStop, info.stats.bins[i]);
        }
    } else if (cmd == L"tiles") {
        // A TIFF page read in parts (Image::tiles) against the whole of it, pixel for pixel: a grid of parts and some
        // anywhere, at full size and at each reduced level.
        for (const auto& f : files(2)) {
            uint32_t pages = 1;
            for (uint32_t page = 0; page < pages; ++page) {
                const std::string name = WideToUtf8(FileNameOf(f)) + (page ? "#" + std::to_string(page + 1) : "");
                std::string err;
                Buffer data;
                if (!ReadWholeFile(f, data, err)) { printf("FAIL\t%s\t%s\n", name.c_str(), err.c_str()); ++failures; break; }
                DecodeOptions po = opt;
                po.page = page;
                po.jpegPath = po.j2kPath = CpuGpu::ForceCpu;
                po.igpu = false;
                po.memoryBudget = ~uint64_t(0);
                ImagePtr img = DecodeMemory(data.data(), data.size(), FileNameOf(f), err, po);
                const bool jpeg = img && img->format == "JPEG", j2k = img && IsJpeg2000Data(data.data(), data.size());
                if (!img || (img->format != "TIFF" && !jpeg && !j2k)) { printf("NONE\t%s\t%s\n", name.c_str(), img ? img->format.c_str() : err.c_str()); break; }
                pages = std::max(img->pageCount, 1u);
                const uint32_t bands = jpeg || j2k ? 0 : TiffBandsFor(data.data(), data.size(), page, L"", po.bands);
                std::string why;
                std::shared_ptr<TileReader> t = jpeg ? OpenJpegTiles(f, data.data(), data.size(), why)
                                              : j2k ? OpenJpeg2000Tiles(f, data.data(), data.size(), why)
                                                    : OpenTiffTiles(f, data.data(), data.size(), page, bands, why);
                if (!t) { printf("SKIP\t%s\t%s\n", name.c_str(), why.c_str()); continue; }
                if (img->geo && img->geo->turned) t->Turn(img->geo->turned == 1 ? 4 : img->geo->turned == 2 ? 2 : 3);
                t->SetFormat(*img);
                if (t->Width() != img->width || t->Height() != img->height) { printf("DIFF\t%s\tsize %ux%u, %ux%u in parts\n", name.c_str(), img->width, img->height, t->Width(), t->Height()); ++failures; continue; }
                const auto differs = [&](const Image& whole, const Image& part, uint32_t x, uint32_t y) {
                    if (part.channels != whole.channels || part.type != whole.type || part.srcChannels != whole.srcChannels) return true;
                    for (uint32_t r = 0; r < part.height; ++r) {
                        const uint8_t *a = whole.Row(y + r) + size_t(x) * whole.PixelBytes(), *b = part.Row(r);
                        if (!std::memcmp(a, b, part.RowBytes())) continue;
                        if (part.type != PixelType::F32) return true;
                        const float *fa = reinterpret_cast<const float*>(a), *fb = reinterpret_cast<const float*>(b);
                        for (size_t i = 0; i < size_t(part.width) * part.channels; ++i)
                            if (fa[i] != fb[i] && !(std::isnan(fa[i]) && std::isnan(fb[i]))) return true;
                    }
                    return false;
                };
                uint32_t parts = 0, wrong = 0, levels = 0;
                std::string first;
                uint32_t seed = 12345;
                const auto random = [&](uint32_t below) { seed = seed * 1664525u + 1013904223u; return below ? (seed >> 8) % below : 0u; };
                double ms = 0;
                for (uint32_t s = 0; s < 6 && (s == 0 || (std::max(t->Width(), t->Height()) >> s) >= 64); ++s, ++levels) {
                    const uint32_t lw = uint32_t((uint64_t(t->Width()) + (uint64_t(1) << s) - 1) >> s), lh = uint32_t((uint64_t(t->Height()) + (uint64_t(1) << s) - 1) >> s);
                    ImagePtr whole = s ? t->Read(s, 0, 0, lw, lh, err) : img;
                    // (a JPEG 2000's resolution against the same of the library's own reduced decode)
                    if (auto half = std::make_shared<Image>(); s && j2k && whole && DecodeJpeg2000Preview(data.data(), data.size(), std::max(lw, lh), *half, err) &&
                                                                half->scale == double(1u << s)) {
                        ++parts;
                        DropOpaqueAlpha(*half);
                        if (half->width == lw && half->height == lh && half->channels == whole->channels) half->srcChannels = whole->srcChannels;
                        if (half->width != lw || half->height != lh || differs(*half, *whole, 0, 0)) {
                            ++wrong;
                            if (first.empty()) first = Format("level %u: other pixels than the library's", s);
                        }
                    }
                    if (!whole) { ++wrong; if (first.empty()) first = Format("level %u: %s", s, err.c_str()); continue; }
                    const auto check = [&](uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
                        ++parts;
                        const double t0 = NowMs();
                        ImagePtr p = t->Read(s, x, y, w, h, err);
                        ms += NowMs() - t0;
                        if (p && p->width == w && p->height == h && !differs(*whole, *p, x, y)) return;
                        ++wrong;
                        if (first.empty()) first = Format("level %u at %u,%u %ux%u: %s", s, x, y, w, h, p ? Format("other pixels (%uch %uch)", whole->channels, p->channels).c_str() : err.c_str());
                    };
                    const uint32_t step = std::max(1024u, std::max(lw, lh) / 6);
                    for (uint32_t y = 0; y < lh; y += step)
                        for (uint32_t x = 0; x < lw; x += step) check(x, y, std::min(step, lw - x), std::min(step, lh - y));
                    for (int i = 0; i < 6; ++i) {
                        const uint32_t x = random(lw), y = random(lh);
                        check(x, y, 1 + random(std::min(lw - x, 700u)), 1 + random(std::min(lh - y, 700u)));
                    }
                }
                printf("%s\t%s\t%ux%u, %u levels, %u parts, %.1f ms a part%s%s\n", wrong ? "DIFF" : "OK", name.c_str(), img->width, img->height, levels, parts, ms / std::max(parts, 1u), first.empty() ? "" : "\t", first.c_str());
                if (wrong) ++failures;
            }
        }
    } else if (cmd == L"bench") {
        auto fl = files(2);
        if (fl.empty()) return 2;
        int n = fl.size() > 1 ? _wtoi(fl[1].c_str()) : 10;
        n = std::max(1, n);
        int gap = 0;
        for (int i = 2; i + 1 < argc; ++i)
            if (!wcscmp(argv[i], L"--gap")) gap = std::max(0, _wtoi(argv[i + 1]));
        bool cold = false;  // each run from the drive: the file dropped from Windows' cache first
        for (int i = 2; i < argc; ++i) {
            if (!wcscmp(argv[i], L"--cold")) cold = true;
            if (!wcscmp(argv[i], L"--read")) SetMapToDecode(false);  // a TIFF read whole, not mapped
        }
        if (opt.j2kPath == CpuGpu::ForceGpu) {
            nvj2k::StartInit();
            nvj2k::WaitReady(30000);
            printf("GPU: %s\n", nvj2k::StatusText().c_str());
        }
        double best = 1e30, sum = 0, bestDecode = 1e30, bestInflate = 1e30;
        ImagePtr last;
        double tRun = 0;
        const std::function<void(const ImagePtr&)> onPreview = [&](const ImagePtr& pv) {
            printf("  1/%.0f picture %ux%u after %.1f ms (%.1f of them making it)\n", pv->scale, pv->width, pv->height, NowMs() - tRun, pv->decodeMs);
        };
        for (int i = 2; i < argc; ++i)
            if (!wcscmp(argv[i], L"--preview")) opt.preview = &onPreview;
        for (int i = 0; i < n; ++i) {
            std::string err;
            if (gap) Sleep(DWORD(gap));
            if (cold) {  // (opened without buffering, with no other handle on it: its cached pages go)
                HANDLE h = CreateFileW(fl[0].c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, nullptr);
                if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            }
            const double t0 = tRun = NowMs();
            ImagePtr img = DecodeFile(fl[0], err, opt);
            const double t = NowMs() - t0;
            if (!img) { printf("FAIL %s\n", err.c_str()); return 1; }
            best = std::min(best, t);
            bestDecode = std::min(bestDecode, img->decodeMs);
            bestInflate = std::min(bestInflate, img->inflateMs);
            sum += t;
            last = img;
            printf("  run %d: %.1f ms (read %.1f, inflate %.1f, decode %.1f) %s\n", i + 1, t, img->readMs, img->inflateMs, img->decodeMs, img->decoder.c_str());
        }
        PrintInfo(fl[0], *last);
        printf("best %.1f ms (decode %.1f, inflate %.1f), avg %.1f ms, %.0f MPix/s\n", best, bestDecode, bestInflate, sum / n,
            double(last->width) * last->height / 1e6 / (best / 1000));
    } else if (cmd == L"pages") {
        // Every page of a multi-page file (a DICOM file's frames) decoded once by decoders working side by side, as
        // the viewer reads a file's pages ahead: each takes the next page as soon as it is free.
        const auto fl = files(2);
        if (fl.empty()) return 2;
        int workers = 3, rounds = 3;
        unsigned limit = 0;
        uint32_t first = 0;
        bool withIgpu = false, withGpu = false, freeGpu = false;
        for (int i = 2; i < argc; ++i) {
            const bool more = i + 1 < argc;
            if (!wcscmp(argv[i], L"--free-gpu")) freeGpu = true;
            if (!wcscmp(argv[i], L"--workers") && more) workers = std::max(0, _wtoi(argv[i + 1]));
            if (!wcscmp(argv[i], L"--limit") && more) limit = unsigned(std::max(0, _wtoi(argv[i + 1])));
            if (!wcscmp(argv[i], L"--rounds") && more) rounds = std::max(1, _wtoi(argv[i + 1]));
            if (!wcscmp(argv[i], L"--first") && more) first = uint32_t(std::max(0, _wtoi(argv[i + 1])));
            if (!wcscmp(argv[i], L"--with-igpu")) withIgpu = true;
            if (!wcscmp(argv[i], L"--with-gpu")) withGpu = true;
            if (!wcscmp(argv[i], L"--no-gates")) SetJpegGpuGates(false);
        }
        Buffer data;
        std::string err;
        if (!ReadWholeFile(fl[0], data, err)) { printf("FAIL %s\n", err.c_str()); return 1; }
        const std::wstring name = FileNameOf(fl[0]);
        DecodeOptions base = opt;
        base.computeStats = false;  // the decode alone
        base.sourcePath = fl[0];  // (a comic book's directory read once, a solid one's pages unpacked once: as in the viewer)
        ImagePtr p0 = DecodeMemory(data.data(), data.size(), name, err, base);
        if (!p0) { printf("FAIL %s\n", err.c_str()); return 1; }
        uint32_t pages = std::max(p0->pageCount, 1u);
        if (first) pages = std::min(pages, first);
        if (withIgpu || freeGpu) {
            igpu::StartInit();
            igpu::WaitReady(30000);
            printf("iGPU: %s\n", igpu::StatusText().c_str());
        }
        if (withGpu || freeGpu) {
            nvj2k::StartInit();
            nvj2k::WaitReady(30000);
            printf("GPU: %s\n", nvj2k::StatusText().c_str());
        }
        struct Feed {
            std::string name;
            DecodeOptions opt;
            unsigned limit;
        };
        std::vector<Feed> feeds;
        DecodeOptions cpu = base;
        if (freeGpu) {  // as the viewer's background pages: a free GPU decoder first, else the CPU
            cpu.gpuWait = false;
            cpu.gpuIfFree = true;
        } else {
            cpu.j2kPath = cpu.jpegPath = cpu.jxlPath = cpu.avifPath = CpuGpu::ForceCpu;
        }
        for (int w = 0; w < workers; ++w) feeds.push_back({freeGpu ? "Auto" : "CPU", cpu, limit});
        if (withIgpu) {
            DecodeOptions o = base;
            o.jpegPath = CpuGpu::ForceIgpu;
            o.j2kPath = CpuGpu::ForceCpu;
            feeds.push_back({"iGPU", o, 0});
        }
        if (withGpu) {
            DecodeOptions o = base;
            o.jpegPath = o.j2kPath = CpuGpu::ForceGpu;
            feeds.push_back({"GPU", o, 0});
        }
        if (feeds.empty()) return 2;
        for (const Feed& f : feeds) {  // each decoder's first decode before the clock (a GPU's first is slow)
            std::string e;
            DecodeMemory(data.data(), data.size(), name, e, f.opt);
        }
        printf("%s: %u pages of %ux%u, %s, decoded %s\n", WideToUtf8(name).c_str(), pages, p0->width, p0->height,
               p0->format.c_str(), p0->decoder.c_str());
        struct Tally {
            int pages = 0;
            double ms = 0;
            std::vector<std::pair<std::string, int>> by;  // decoder, pages
        };
        for (int r = 0; r < rounds; ++r) {
            std::atomic<uint32_t> next{0};
            std::vector<Tally> tally(feeds.size());
            std::vector<std::thread> threads;
            const double t0 = NowMs();
            for (size_t k = 0; k < feeds.size(); ++k)
                threads.emplace_back([&, k] {
                    if (feeds[k].limit) SetThreadLimit(feeds[k].limit);
                    Tally& t = tally[k];  // (this thread's alone)
                    for (uint32_t p; (p = next.fetch_add(1)) < pages;) {
                        DecodeOptions o = feeds[k].opt;
                        o.page = p;
                        std::string e;
                        const double s = NowMs();
                        ImagePtr img = DecodeMemory(data.data(), data.size(), name, e, o);
                        t.ms += NowMs() - s;
                        ++t.pages;
                        const std::string d = img ? img->decoder : "FAIL " + e;
                        auto it = std::find_if(t.by.begin(), t.by.end(), [&](const auto& b) { return b.first == d; });
                        if (it == t.by.end()) t.by.emplace_back(d, 1);
                        else ++it->second;
                    }
                });
            for (auto& t : threads) t.join();
            const double wall = NowMs() - t0;
            printf("round %d: %.0f ms, %.1f pages/s, %.0f MPix/s\n", r + 1, wall, pages / (wall / 1000),
                   double(p0->width) * p0->height * pages / 1e6 / (wall / 1000));
            std::vector<std::string> names;
            for (const Feed& f : feeds)
                if (std::find(names.begin(), names.end(), f.name) == names.end()) names.push_back(f.name);
            for (const std::string& n : names) {
                Tally sum;
                int count = 0;
                for (size_t k = 0; k < feeds.size(); ++k) {
                    if (feeds[k].name != n) continue;
                    ++count;
                    sum.pages += tally[k].pages;
                    sum.ms += tally[k].ms;
                    for (const auto& b : tally[k].by) {
                        auto it = std::find_if(sum.by.begin(), sum.by.end(), [&](const auto& x) { return x.first == b.first; });
                        if (it == sum.by.end()) sum.by.push_back(b);
                        else it->second += b.second;
                    }
                }
                printf("  %-4s x%d: %5d pages, %.2f ms each", n.c_str(), count, sum.pages, sum.pages ? sum.ms / sum.pages : 0.0);
                for (const auto& b : sum.by) printf("  [%s %d]", b.first.c_str(), b.second);
                printf("\n");
            }
        }
    } else if (cmd == L"tune") {
        // The JPEG strip count learned as the viewer learns it, over the files decoded in turn, --runs N rounds
        // (default 10), from --stored TEXT (what the viewer keeps in Deneb.ini) or from nothing.
        int runs = 10;
        std::string stored;
        for (int i = 2; i + 1 < argc; ++i) {
            if (!wcscmp(argv[i], L"--runs")) runs = std::max(1, _wtoi(argv[i + 1]));
            if (!wcscmp(argv[i], L"--stored")) stored = WideToUtf8(argv[i + 1]);
        }
        const auto fl = files(2);
        if (fl.empty()) return 2;
        std::vector<Buffer> data(fl.size());
        for (size_t f = 0; f < fl.size(); ++f) {
            std::string err;
            if (!ReadWholeFile(fl[f], data[f], err)) { printf("FAIL %s\n", err.c_str()); return 1; }
        }
        EnableJpegStripTuning(stored);
        for (int run = 0; run < runs; ++run)
            for (size_t f = 0; f < fl.size(); ++f) {
                Image img;
                std::string err;
                const double t0 = NowMs();
                if (!DecodeJpeg(data[f].data(), data[f].size(), img, err)) { printf("FAIL %s\n", err.c_str()); return 1; }
                const double ms = NowMs() - t0;
                const JpegStripDecode d = LastJpegStripDecode();
                printf("%3d %-28s %2d strips%-7s %7.1f ms  %s best %d%s\n", run + 1, WideToUtf8(FileNameOf(fl[f])).c_str(),
                       d.strips, d.trial ? " (try)" : "", ms, d.state.c_str(), d.best, d.counted ? "" : "  (not counted)");
            }
        printf("learned: %s\n", JpegStripTuning(stored).c_str());
    } else if (cmd == L"selftest") {
        const int orientFailures = CheckOrientations();
        failures += orientFailures;
        auto list = ListImages(argv[2]);
        for (const auto& f : list) {
            std::string err;
            ImagePtr img = DecodeFile(f, err, opt);
            if (!img) { printf("FAIL\t%s\t%s\n", WideToUtf8(FileNameOf(f)).c_str(), err.c_str()); ++failures; continue; }
            printf("OK\t%s\t", Sha256(Packed(*img)).substr(0, 16).c_str());
            PrintInfo(f, *img);
        }
        printf("%zu files, %d failures%s\n", list.size(), failures - orientFailures, orientFailures ? " (and the orientation check failed)" : "");
    } else if ((cmd == L"marks" || cmd == L"shelloverlay") && argc >= 3) {
        // marks: the Explorer badge a file gets (Deneb's code, twice: the second answer is the remembered one).
        // shelloverlay: the answers of the registered overlay handlers, made through COM as Explorer makes them.
        if (cmd == L"marks") {
            for (int i = 2; i < argc; ++i) {
                const double t0 = NowMs();
                const ThumbMarks m = ReadFileMarks(argv[i]);
                const double t1 = NowMs();
                const OverlayMark o = FileOverlay(argv[i]);
                const double t2 = NowMs();
                const OverlayMark again = FileOverlay(argv[i]);
                const double t3 = NowMs();
                printf("%-8s EXIF %-3s tags %-3zu  read %.2f ms, overlay %.2f ms, again %.3f ms  %s\n",
                    o == OverlayMark::InfoPlus ? "i+" : o == OverlayMark::Info ? "i" : "-", m.exif ? "yes" : "no", m.tags, t1 - t0,
                    t2 - t1, t3 - t2, WideToUtf8(FileNameOf(argv[i])).c_str());
                if (again != o) { printf("FAIL the remembered answer differs\n"); return 1; }
            }
        } else {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            printf("Explorer badge %s (HKLM)\n", ExplorerBadgeOn() ? "on" : "off: Deneb.exe --explorer-badge on");
            // The two handlers made as Explorer makes them (their registered classes), asked directly.
            IShellIconOverlayIdentifier* ids[2] = {};
            const CLSID clsids[2] = {kOverlayInfoClsid, kOverlayInfoPlusClsid};
            for (int k = 0; k < 2; ++k) {
                const HRESULT hr = CoCreateInstance(clsids[k], nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&ids[k]));
                wchar_t file[MAX_PATH] = {};
                int index = -1, priority = -1;
                DWORD flags = 0;
                if (ids[k]) ids[k]->GetOverlayInfo(file, MAX_PATH, &index, &flags), ids[k]->GetPriority(&priority);
                printf("  %s handler: 0x%08lx, icon %d of %ls, priority %d\n", k ? "i+" : "i ", hr, index, file, priority);
            }
            for (int i = 2; i < argc; ++i) {
                const DWORD attrib = GetFileAttributesW(argv[i]);
                const bool a = ids[0] && ids[0]->IsMemberOf(argv[i], attrib) == S_OK;
                const bool b = ids[1] && ids[1]->IsMemberOf(argv[i], attrib) == S_OK;
                printf("%-4s %s\n", b ? "i+" : a ? "i" : "-", WideToUtf8(FileNameOf(argv[i])).c_str());
            }
            for (IShellIconOverlayIdentifier* id : ids)
                if (id) id->Release();
        }
    } else if ((cmd == L"thumb" || cmd == L"shellthumb" || cmd == L"dllthumb") && argc >= 4) {
        // thumb: Deneb's thumbnail code path; shellthumb: Explorer's thumbnail machinery (registered handler);
        // dllthumb: DenebThumb.dll's provider made from the DLL and fed the file as a stream, as the thumbnail host does.
        const uint32_t size = argc >= 5 ? uint32_t(_wtoi(argv[4])) : 256;
        Image out;
        const double t0 = NowMs();
        if (cmd == L"thumb") {
            int runs = 1;
            for (int i = 5; i + 1 < argc; ++i)
                if (!wcscmp(argv[i], L"--runs")) runs = std::max(1, _wtoi(argv[i + 1]));
            std::vector<uint32_t> px;
            uint32_t w = 0, h = 0;
            bool alpha = false;
            // --runs N: N thumbnails in one process, like the thumbnail host making a folder's thumbnails.
            for (int run = 0; run < runs; ++run) {
                const double r0 = NowMs();
                FileBytes file;
                std::string err;
                if (!file.Open(argv[2], err)) { printf("FAIL %s\n", err.c_str()); return 1; }
                const double r1 = NowMs();
                ImagePtr img = DecodeForThumbnail(file.data(), file.size(), size, err, argv[2]);
                if (!img) { printf("FAIL %s\n", err.c_str()); return 1; }
                const double r2 = NowMs();
                MakeThumbnailBGRA(*img, size, px, w, h, alpha);
                const double r3 = NowMs();
                if (runs > 1)
                    printf("  run %d: %.1f ms (read %.1f, decode %.1f, scale %.1f) %ux%u %s\n", run + 1, r3 - r0, r1 - r0,
                        r2 - r1, r3 - r2, img->width, img->height, img->details.c_str());
            }
            out.Allocate(w, h, 4, PixelType::U8, 8);
            for (size_t i = 0; i < px.size(); ++i) {
                uint8_t* d = out.pixels.data() + i * 4;
                d[0] = uint8_t(px[i] >> 16); d[1] = uint8_t(px[i] >> 8); d[2] = uint8_t(px[i]); d[3] = uint8_t(px[i] >> 24);
            }
        } else {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            HBITMAP bmp = nullptr;
            HRESULT hr = E_FAIL;
            if (cmd == L"shellthumb") {
                IShellItemImageFactory* factory = nullptr;
                if (FAILED(SHCreateItemFromParsingName(argv[2], nullptr, IID_PPV_ARGS(&factory)))) { printf("FAIL shell item\n"); return 1; }
                hr = factory->GetImage(SIZE{LONG(size), LONG(size)}, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &bmp);
                factory->Release();
            } else {
                std::wstring dllPath;
                for (int i = 4; i + 1 < argc; ++i)
                    if (!wcscmp(argv[i], L"--dll")) dllPath = argv[i + 1];
                if (dllPath.empty()) {
                    wchar_t buf[MAX_PATH * 4];
                    dllPath = DirectoryOf(std::wstring(buf, GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf))))) + L"\\DenebThumb.dll";
                }
                using GetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
                HMODULE dll = LoadLibraryW(dllPath.c_str());
                auto get = dll ? reinterpret_cast<GetClassObject>(GetProcAddress(dll, "DllGetClassObject")) : nullptr;
                if (!get) { printf("FAIL cannot load %s\n", WideToUtf8(dllPath).c_str()); return 1; }
                IClassFactory* factory = nullptr;
                IInitializeWithStream* init = nullptr;
                IThumbnailProvider* provider = nullptr;
                IStream* stream = nullptr;
                WTS_ALPHATYPE alpha{};
                hr = get(kThumbnailClsid, IID_PPV_ARGS(&factory));
                if (SUCCEEDED(hr)) hr = factory->CreateInstance(nullptr, IID_PPV_ARGS(&init));
                if (SUCCEEDED(hr)) hr = SHCreateStreamOnFileEx(argv[2], STGM_READ | STGM_SHARE_DENY_WRITE, 0, FALSE, nullptr, &stream);
                if (SUCCEEDED(hr)) hr = init->Initialize(stream, STGM_READ);
                if (SUCCEEDED(hr)) hr = init->QueryInterface(IID_PPV_ARGS(&provider));
                if (SUCCEEDED(hr)) hr = provider->GetThumbnail(size, &bmp, &alpha);
                for (IUnknown* p : {static_cast<IUnknown*>(provider), static_cast<IUnknown*>(stream), static_cast<IUnknown*>(init),
                                    static_cast<IUnknown*>(factory)})
                    if (p) p->Release();
            }
            if (FAILED(hr) || !bmp) { printf("FAIL no thumbnail (0x%08lX)\n", hr); return 1; }
            BITMAP bm{};
            GetObjectW(bmp, sizeof(bm), &bm);
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = bm.bmWidth;
            bi.bmiHeader.biHeight = -bm.bmHeight;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            std::vector<uint32_t> px(size_t(bm.bmWidth) * bm.bmHeight);
            HDC dc = GetDC(nullptr);
            GetDIBits(dc, bmp, 0, UINT(bm.bmHeight), px.data(), &bi, DIB_RGB_COLORS);
            ReleaseDC(nullptr, dc);
            DeleteObject(bmp);
            out.Allocate(uint32_t(bm.bmWidth), uint32_t(bm.bmHeight), 3, PixelType::U8, 8);
            for (size_t i = 0; i < px.size(); ++i) {
                uint8_t* d = out.pixels.data() + i * 4;
                d[0] = uint8_t(px[i] >> 16); d[1] = uint8_t(px[i] >> 8); d[2] = uint8_t(px[i]); d[3] = 255;
            }
        }
        Buffer png;
        std::string err;
        if (!EncodePng(out, png, err) || !WriteWholeFile(argv[3], png.data(), png.size(), err)) { printf("FAIL %s\n", err.c_str()); return 1; }
        printf("OK %ux%u in %.1f ms\n", out.width, out.height, NowMs() - t0);
    } else if (cmd == L"frames") {
        auto fl = files(2);
        int loops = 1;
        for (int i = 2; i + 1 < argc; ++i)
            if (!wcscmp(argv[i], L"--loops")) loops = std::max(1, _wtoi(argv[i + 1]));
        if (loops > 1 && fl.size() > 1 && fl.back() == std::to_wstring(loops)) fl.pop_back();
        if (fl.empty()) return 2;
        const std::wstring outDir = fl.size() > 1 ? fl[1] : L"";
        std::string err;
        ImagePtr still = DecodeFile(fl[0], err, opt);
        if (!still) { printf("FAIL still: %s\n", err.c_str()); return 1; }
        PrintInfo(fl[0], *still);
        printf("still: animated=%d frameCount=%u\n", still->animated ? 1 : 0, still->frameCount);
        Buffer file;
        if (!ReadWholeFile(fl[0], file, err)) { printf("FAIL %s\n", err.c_str()); return 1; }
        double t0 = NowMs();
        auto dec = OpenAnimation(std::move(file), FileNameOf(fl[0]), std::max(2u, HardwareThreads() / 2), err);
        if (!dec) { printf("FAIL open: %s\n", err.c_str()); return 1; }
        printf("animation: %ux%u ch=%u %s bits=%u frames=%u loops=%u firstIsStill=%d (open %.1f ms)\n", dec->width, dec->height,
            dec->srcChannels, TypeName(dec->type), dec->bitDepth, dec->frameCount, dec->loops, dec->firstIsStill ? 1 : 0, NowMs() - t0);
        std::vector<std::string> hashes;
        Image frame;
        double total = 0, worst = 0, duration = 0;
        uint32_t n = 0, mismatches = 0;
        for (int loop = 0; loop < loops; ++loop) {
            if (loop && !dec->Rewind(err)) { printf("FAIL rewind: %s\n", err.c_str()); return 1; }
            for (uint32_t i = 0;; ++i) {
                double delay = 0;
                t0 = NowMs();
                if (!dec->Next(frame, delay, err)) {
                    if (!err.empty()) { printf("ERROR at frame %u: %s\n", i + 1, err.c_str()); ++failures; }
                    break;
                }
                const double ms = NowMs() - t0;
                const std::string h = Sha256(Packed(frame));
                if (loop == 0) {
                    total += ms;
                    worst = std::max(worst, ms);
                    duration += delay;
                    ++n;
                    hashes.push_back(h);
                    std::string note;
                    if (i == 0 && dec->firstIsStill) {
                        const double d = MaxDiffRGBA(*still, frame);
                        note = Format("  vs still: max diff %g", d);
                        if (d != 0) ++mismatches;
                    }
                    printf("frame %3u  delay %7.1f ms  decode %6.2f ms  %s%s\n", i + 1, delay, ms, h.substr(0, 16).c_str(), note.c_str());
                    if (!outDir.empty()) {
                        Buffer png;
                        const std::wstring out = outDir + L"\\" + Utf8ToWide(Format("frame_%03u.png", i + 1));
                        if (!EncodePng(frame, png, err) || !WriteWholeFile(out, png.data(), png.size(), err)) { printf("FAIL %s\n", err.c_str()); return 1; }
                    }
                } else if (i >= hashes.size() || hashes[i] != h) {
                    printf("loop %d frame %u differs from loop 1\n", loop + 1, i + 1);
                    ++mismatches;
                }
            }
        }
        PROCESS_MEMORY_COUNTERS_EX pmc{sizeof(pmc)};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
        printf("%u frames, %.0f ms per loop, decode avg %.2f ms max %.2f ms, peak working set %.1f MB, %u mismatches\n", n, duration,
            n ? total / n : 0.0, worst, pmc.PeakWorkingSetSize / 1048576.0, mismatches);
        failures += int(mismatches);
    } else if (cmd == L"dump" && files(2).size() >= 2) {
        const auto fl = files(2);
        std::string err;
        ImagePtr eighth;
        const std::function<void(const ImagePtr&)> onPreview = [&](const ImagePtr& pv) { eighth = pv; };
        for (int i = 2; i < argc; ++i)
            if (!wcscmp(argv[i], L"--preview")) opt.preview = &onPreview;
        ImagePtr img = DecodeFile(fl[0], err, opt);
        if (!img) { printf("FAIL %s\n", err.c_str()); return 1; }
        if (opt.preview) {
            if (!eighth) { printf("no 1/8 picture\n"); return 1; }
            img = eighth;
        }
        // --rgb: a CMYK image's colours (through its profile, as the viewer draws them) instead of its inks
        bool rgb = false;
        for (int i = 2; i < argc; ++i) rgb = rgb || !wcscmp(argv[i], L"--rgb");
        const ImagePtr shown = rgb && img->IsCmyk() ? CmykToRgbImage(*img) : img;
        auto p = Packed(*shown);
        if (!WriteWholeFile(fl[1], p.data(), p.size(), err)) { printf("FAIL %s\n", err.c_str()); return 1; }
        PrintInfo(fl[0], *img);
    } else if (cmd == L"adjust" && argc >= 4) {
        // deneb-cli adjust <in> <out> [--brightness B] [--contrast C] [--pivot P (1/10000)] [--red R]
        //   [--green G] [--blue B] [--hue DEG] [--saturation S] [--temperature T (as --red T --green 2T/15 --blue -T)]
        //   [--kelvin K[,TINT]] (R G B of a colour temperature, 2500..50000, and its tint; printed)
        //   [--auto-wb] (R G B of the temperature the Auto WB button finds; printed)
        //   [--black BP] [--white WP] (1/10000 of white) [--mid R] (1/1000, 80..920) [--shadow SH] [--mid-contrast MC]
        //   [--highlight HL] (-100..100): the levels; [--highlights H] [--shadows S] [--exposure EX] [--gamma GA]: the
        //   H and X squares of 1.7 (-100..100 each, EX / 20 EV, gamma 2^(GA / 50)), made levels
        //   [--curve x,y;x,y;...] [--curve-r|-g|-b x,y;...] [--curve-k x,y;...] (a CMYK picture's K)
        //   [--roi x0,y0,x1,y1:B,C[,HI,SH,R,G,B,HUE,SAT]]... (B,C,S,T: saturation, temperature as before)
        //   [--roi-curve x0,y0,x1,y1:m|r|g|b|k:x,y;...]... (a region's curve; with the
        //   rectangle of an earlier --roi or --roi-curve, of that region) [--auto] [--roi-auto x0,y0,x1,y1]... (auto colour,
        //   as T: of the image or that region, printed) [--crop x,y,w,h] [--cpu | --gpu]: curves / tone / colour balance baked in,
        //   written as PNG, TIFF or JPH. --cpu is the reference; --gpu (the default) is the compute shader working
        //   on the image's own GPU textures, and a .jph then comes straight from those buffers.
        std::string err;
        ImagePtr img = DecodeFile(argv[2], err, opt);
        if (!img) { printf("FAIL decode: %s\n", err.c_str()); return 1; }
        if (img->IsRawBayer()) {  // a camera RAW: developed on the CPU first (the viewer demosaics on the GPU as it draws)
            const ImagePtr developed = DevelopRawImage(*img);
            if (!developed) { printf("FAIL decode: the RAW could not be developed\n"); return 1; }
            img = developed;
        }
        AdjustSet set;
        int crop[4] = {0, 0, -1, -1};
        bool forceCpu = false;
        int oldLight[2] = {}, oldExposure[2] = {};  // 1.7's highlights, shadows; exposure, gamma
        for (int i = 4; i < argc; ++i) {
            if (!wcscmp(argv[i], L"--brightness") && i + 1 < argc) set.base.brightness = _wtoi(argv[++i]);
            else if (!wcscmp(argv[i], L"--contrast") && i + 1 < argc) set.base.contrast = _wtoi(argv[++i]);
            else if (!wcscmp(argv[i], L"--pivot") && i + 1 < argc) set.base.pivot = std::clamp(_wtoi(argv[++i]), 0, kLevelsUnit - 1);
            else if (!wcscmp(argv[i], L"--black") && i + 1 < argc) set.base.black = std::clamp(_wtoi(argv[++i]), 0, kLevelsMaxWhite);
            else if (!wcscmp(argv[i], L"--white") && i + 1 < argc) set.base.white = std::clamp(_wtoi(argv[++i]), kLevelsGap, kLevelsMaxWhite);
            else if (!wcscmp(argv[i], L"--mid") && i + 1 < argc) set.base.mid = std::clamp(_wtoi(argv[++i]), kMidMin, kMidMax);
            else if (!wcscmp(argv[i], L"--shadow") && i + 1 < argc) set.base.shadow = std::clamp(_wtoi(argv[++i]), -100, 100);
            else if (!wcscmp(argv[i], L"--mid-contrast") && i + 1 < argc) set.base.midContrast = std::clamp(_wtoi(argv[++i]), -100, 100);
            else if (!wcscmp(argv[i], L"--highlight") && i + 1 < argc) set.base.highlight = std::clamp(_wtoi(argv[++i]), -100, 100);
            else if (!wcscmp(argv[i], L"--highlights") && i + 1 < argc) oldLight[0] = _wtoi(argv[++i]);
            else if (!wcscmp(argv[i], L"--shadows") && i + 1 < argc) oldLight[1] = _wtoi(argv[++i]);
            else if (!wcscmp(argv[i], L"--red") && i + 1 < argc) set.base.red = _wtoi(argv[++i]);
            else if (!wcscmp(argv[i], L"--green") && i + 1 < argc) set.base.green = _wtoi(argv[++i]);
            else if (!wcscmp(argv[i], L"--blue") && i + 1 < argc) set.base.blue = _wtoi(argv[++i]);
            else if (!wcscmp(argv[i], L"--hue") && i + 1 < argc) set.base.hue = _wtoi(argv[++i]);
            else if (!wcscmp(argv[i], L"--saturation") && i + 1 < argc) set.base.saturation = _wtoi(argv[++i]);
            else if (!wcscmp(argv[i], L"--exposure") && i + 1 < argc) oldExposure[0] = std::clamp(_wtoi(argv[++i]), -100, 100);
            else if (!wcscmp(argv[i], L"--gamma") && i + 1 < argc) oldExposure[1] = std::clamp(_wtoi(argv[++i]), -100, 100);
            else if (!wcscmp(argv[i], L"--temperature") && i + 1 < argc) SetTemperature(set.base, _wtoi(argv[++i]));
            else if (!wcscmp(argv[i], L"--kelvin") && i + 1 < argc) {
                int kelvin = kNeutralKelvin, tint = 0;
                if (swscanf(argv[++i], L"%d,%d", &kelvin, &tint) < 1 || kelvin <= 0) { printf("FAIL --kelvin K[,TINT]\n"); return 2; }
                const bool linear = img->color.IsLinear();
                SetWhiteBalance(set.base, {MiredOf(kelvin), double(tint)}, linear);
                const WhiteBalance wb = WhiteBalanceOf(set.base, linear);
                printf("kelvin %d,%d: R%+d G%+d B%+d = %dK (%.2f mired) tint %+.2f\n", kelvin, tint, set.base.red, set.base.green, set.base.blue,
                       KelvinScale{}.Shown(wb.mired), wb.mired, wb.tint);
            }
            else if (!wcscmp(argv[i], L"--auto-wb")) {
                // The colour temperature as the Auto WB button finds it, after what is given before it on the line.
                ToneSamples samples;
                SampleTones(*img, nullptr, samples);
                WhiteBalance wb;
                double share = 0;
                const bool linear = img->color.IsLinear();
                const auto t0 = std::chrono::steady_clock::now();
                const bool ok = !img->IsCmyk() && AutoWhiteBalance(samples, ToneMap(set.base, set.curves, true), linear, wb, share);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                if (ok) {
                    set.base.red = set.base.green = set.base.blue = 0;
                    SetWhiteBalance(set.base, wb, linear);
                }
                if (ok)
                    printf("auto wb: %dK tint %+.1f, gray share %.3f: R%+d G%+d B%+d, %.1f ms\n", KelvinScale{}.Shown(wb.mired), wb.tint, share,
                           set.base.red, set.base.green, set.base.blue, ms);
                else
                    printf("auto wb: nothing to go by\n");
            }
            else if ((!wcscmp(argv[i], L"--curve") || !wcscmp(argv[i], L"--curve-r") || !wcscmp(argv[i], L"--curve-g") ||
                      !wcscmp(argv[i], L"--curve-b") || !wcscmp(argv[i], L"--curve-k")) && i + 1 < argc) {
                const uint32_t c = !wcscmp(argv[i], L"--curve") ? kCurveMaster : !wcscmp(argv[i], L"--curve-r") ? kCurveRed
                                   : !wcscmp(argv[i], L"--curve-g") ? kCurveGreen : !wcscmp(argv[i], L"--curve-b") ? kCurveBlue : kCurveK;
                if (!ParseCurve(argv[++i], set.curves[c])) { printf("FAIL --curve x,y;x,y;... (0..1, 2 to 16 points)\n"); return 2; }
            }
            else if (!wcscmp(argv[i], L"--roi") && i + 1 < argc) {
                RoiAdjust r;
                if (!ParseRoiAdjust(argv[++i], img->width, img->height, r)) { printf("FAIL --roi x0,y0,x1,y1:B,C[,R,G,B,HUE,SAT[,PIVOT,BLACK,SHADOW,MID,MC,WHITE,HL]]\n"); return 2; }
                set.rois.push_back(r);
            } else if (!wcscmp(argv[i], L"--roi-curve") && i + 1 < argc) {
                RoiAdjust r;
                uint32_t c = 0;
                if (!ParseRoiCurve(argv[++i], img->width, img->height, r, c)) { printf("FAIL --roi-curve x0,y0,x1,y1:m|r|g|b|k:x,y;...\n"); return 2; }
                auto same = std::find_if(set.rois.rbegin(), set.rois.rend(), [&](const RoiAdjust& o) {
                    return o.x0 == r.x0 && o.y0 == r.y0 && o.x1 == r.x1 && o.y1 == r.y1;
                });
                if (same != set.rois.rend()) same->curves[c] = r.curves[c];
                else set.rois.push_back(r);
            } else if (!wcscmp(argv[i], L"--auto") || (!wcscmp(argv[i], L"--roi-auto") && i + 1 < argc)) {
                // Auto colour of the image or of a rectangle of it, from the decoded pixels (as T): in place of its curves.
                int r[4] = {0, 0, int(img->width), int(img->height)};
                const bool roi = !wcscmp(argv[i], L"--roi-auto");
                if (roi && (swscanf(argv[++i], L"%d,%d,%d,%d", &r[0], &r[1], &r[2], &r[3]) != 4 || r[0] < 0 || r[1] < 0 || r[2] <= r[0] ||
                            r[3] <= r[1] || uint32_t(r[2]) > img->width || uint32_t(r[3]) > img->height)) {
                    printf("FAIL --roi-auto x0,y0,x1,y1\n");
                    return 2;
                }
                Curve curves[kCurveCount];
                const bool changed = AutoCurves(*img, roi ? r : nullptr, curves);
                printf("auto %s:", roi ? "region" : "image");
                for (const Curve& c : curves) {
                    printf(" [");
                    for (const CurvePoint& p : c.points) printf("%s%.4f,%.4f", &p == c.points.data() ? "" : " ", p.x, p.y);
                    printf("]");
                }
                printf("%s\n", changed ? "" : " (no change)");
                if (!roi) {
                    std::copy(curves, curves + kCurveCount, set.curves);
                } else {
                    RoiAdjust g;
                    g.x0 = float(double(r[0]) / img->width);
                    g.y0 = float(double(r[1]) / img->height);
                    g.x1 = float(double(r[2]) / img->width);
                    g.y1 = float(double(r[3]) / img->height);
                    auto same = std::find_if(set.rois.rbegin(), set.rois.rend(), [&](const RoiAdjust& o) {
                        return o.x0 == g.x0 && o.y0 == g.y0 && o.x1 == g.x1 && o.y1 == g.y1;
                    });
                    if (same != set.rois.rend()) std::copy(curves, curves + kCurveCount, same->curves);
                    else {
                        std::copy(curves, curves + kCurveCount, g.curves);
                        set.rois.push_back(g);
                    }
                }
            } else if (!wcscmp(argv[i], L"--crop") && i + 1 < argc) {
                if (swscanf(argv[++i], L"%d,%d,%d,%d", &crop[0], &crop[1], &crop[2], &crop[3]) != 4 || crop[0] < 0 || crop[1] < 0 ||
                    crop[2] <= 0 || crop[3] <= 0 || uint64_t(crop[0]) + crop[2] > img->width || uint64_t(crop[1]) + crop[3] > img->height) {
                    printf("FAIL --crop x,y,w,h\n");
                    return 2;
                }
            } else if (!wcscmp(argv[i], L"--cpu")) {
                forceCpu = true;
            }
        }
        LevelsFromLight(set.base, oldLight[0], oldLight[1]);
        LevelsFromExposure(set.base, oldExposure[0], oldExposure[1]);
        set.base.black = std::min(set.base.black, set.base.white - kLevelsGap);
        if (set.Empty()) { printf("FAIL nothing to adjust\n"); return 2; }
        const std::wstring out = argv[3], ext = ExtensionOf(out);
        const uint32_t x = crop[2] > 0 ? uint32_t(crop[0]) : 0, y = crop[2] > 0 ? uint32_t(crop[1]) : 0;
        const uint32_t w = crop[2] > 0 ? uint32_t(crop[2]) : img->width, h = crop[2] > 0 ? uint32_t(crop[3]) : img->height;
        Renderer renderer;
        BakedImage baked;
        std::string via, derr;
        bool ok = false;
        if (!forceCpu) {
            nvj2k::StartInit();  // the viewer starts it after its first frame; here a .jph may be encoded from GPU memory
            nvj2k::WaitReady(15000);
            if (renderer.CreateDevice(derr)) {
                GpuImagePtr gpu = renderer.Upload(*img, derr);
                ok = gpu && BakeAdjust(&renderer, gpu.get(), *img, set, 0, 0, img->width, img->height, x, y, w, h, baked, err);
            }
        }
        if (!ok) {  // --cpu, or no Direct3D 11 device
            if (!forceCpu) printf("(no GPU path: %s) ", derr.empty() ? err.c_str() : derr.c_str());
            baked.image = CropForAdjust(*img, x, y, w, h);
            ApplyAdjust(*baked.image, set, int(x), int(y), img->width, img->height);
            ok = true;
        }
        const double applyMs = baked.ms;
        const double t1 = NowMs();
        Buffer data;
        if (ext == L"jph") {
            ok = EncodeBakedJph(&renderer, baked, *img, data, err, via) && WriteWholeFile(out, data.data(), data.size(), err);
        } else {
            ImagePtr result = baked.onGpu ? BakedHostImage(&renderer, baked, *img, err) : baked.image;
            SourceMeta meta;  // as Save: the input's ICC profile and EXIF
            ReadSourceMeta(argv[2], meta);
            if (!result) ok = false;
            else if (ext == L"tif" || ext == L"tiff") ok = EncodeTiff(*result, out, err, &meta);
            else if (ext == L"jxl") ok = EncodeJxl(*result, 90, true, data, err, &meta) && WriteWholeFile(out, data.data(), data.size(), err);
            else if (ext == L"bmp") ok = EncodeBmp(*result, data, err) && WriteWholeFile(out, data.data(), data.size(), err);
            else ok = EncodePng(*result, data, err, &meta) && WriteWholeFile(out, data.data(), data.size(), err);
        }
        if (ok) printf("OK adjust on the %s %.1f ms, write %.1f ms%s%s\n", baked.onGpu ? "GPU" : "CPU", applyMs, NowMs() - t1,
                       via.empty() ? "" : ", ", via.c_str());
        else printf("FAIL %s\n", err.c_str());
        fflush(stdout);
        // CUDA has been used (nvJPEG2000): its exit teardown is not waited for, as everywhere in this tool.
        TerminateProcess(GetCurrentProcess(), ok ? 0 : 1);
        return ok ? 0 : 1;
    } else if (cmd == L"jpegcrop" && argc >= 5) {
        std::string err;
        Buffer src, out;
        uint32_t x = 0, y = 0, w = 0, h = 0;
        JpegCropInfo kept;
        bool ok = swscanf(argv[4], L"%u,%u,%u,%u", &x, &y, &w, &h) == 4;
        if (!ok) err = "region: x,y,w,h";
        const int orient = argc >= 7 && !wcscmp(argv[5], L"--orient") ? _wtoi(argv[6]) : 1;
        if (ok) ok = ReadJpegFile(argv[2], src, err);
        const double t0 = NowMs();
        if (ok) ok = CropJpegLossless(src.data(), src.size(), x, y, w, h, out, kept, err, orient);
        const double ms = NowMs() - t0;
        if (ok) ok = WriteWholeFile(argv[3], out.data(), out.size(), err);
        if (ok) printf("OK %u %u %u %u grid %ux%u%s%s %.1f ms\n", kept.x, kept.y, kept.w, kept.h, kept.mcuW, kept.mcuH,
                       kept.grown ? " grown" : "", kept.whole ? " whole" : "", ms);
        else printf("FAIL %s\n", err.c_str());
        return ok ? 0 : 1;
    } else if (cmd == L"color" && argc >= 3) {
        // Colour management as Deneb has it on screen: each image's profile, the target (the ICC file given with
        // --display, else the monitor's as Windows sets it), the conversion (matrix or table), its error against
        // lcms2, and some colours
        // of the image (--at x,y, any number; default its centre) and fixed ones, 8-bit, before and after.
        std::wstring displayFile;
        std::vector<std::pair<uint32_t, uint32_t>> at;
        // --cpu out.png: the picture as the viewer's first frame, drawn before the GPU is there, has it (gdiview.cpp).
        // --out-of-gamut clip: that setting.
        std::wstring cpuOut;
        for (int i = 2; i + 1 < argc; ++i) {
            if (!wcscmp(argv[i], L"--cpu")) cpuOut = argv[i + 1];
            if (!wcscmp(argv[i], L"--out-of-gamut")) SetGamutFit(wcscmp(argv[i + 1], L"clip") != 0);
        }
        // --table: lcms2's table for every pair, as for a profile of tables (its error against lcms2 itself).
        for (int i = 2; i < argc; ++i)
            if (!wcscmp(argv[i], L"--table")) ColorConversion::forceTable = true;
        for (int i = 2; i + 1 < argc; ++i) {
            if (!wcscmp(argv[i], L"--display")) displayFile = argv[i + 1];
            if (!wcscmp(argv[i], L"--at")) {
                unsigned x = 0, y = 0;
                if (swscanf(argv[i + 1], L"%u,%u", &x, &y) == 2) at.emplace_back(x, y);
            }
        }
        // --display-colors windows|edid|srgb|display-p3|adobe-rgb: that setting.
        MonitorColors colors = MonitorColors::Windows;
        for (int i = 2; i + 1 < argc; ++i)
            if (!wcscmp(argv[i], L"--display-colors")) colors = ParseMonitorColors(argv[i + 1]);
        const DisplayColor d = !displayFile.empty() ? DisplayColorFromFile(displayFile)
                                                    : QueryDisplayColor(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), {}, colors);
        printf("display\t%ls %ls\t%ls (%ls)%s%ls -> %s\n", d.device.c_str(), d.mode.c_str(), d.path.empty() ? L"no profile" : d.path.c_str(),
               d.name.c_str(), d.note.empty() ? "" : ", ", d.note.c_str(), d.icc.empty() ? "sRGB" : d.key.c_str());
        for (int i = 2; i < argc; ++i) {
            if (!wcscmp(argv[i], L"--display") || !wcscmp(argv[i], L"--display-colors") || !wcscmp(argv[i], L"--at") || !wcscmp(argv[i], L"--cpu") ||
                !wcscmp(argv[i], L"--out-of-gamut")) { ++i; continue; }
            if (argv[i][0] == L'-') continue;
            std::string err;
            ImagePtr img = DecodeFile(argv[i], err, opt);
            if (!img) { printf("FAIL\t%ls\t%s\n", FileNameOf(argv[i]).c_str(), err.c_str()); ++failures; continue; }
            SourceMeta m;
            ReadSourceMeta(argv[i], m, opt.page);
            img->icc = std::move(m.icc);
            if (img->format == "JPEG" && img->icc.empty() && !m.exif.empty()) img->exifSpace = ExifColorSpace(m.exif.data(), m.exif.size());
            // (HDR / BT.2020: in BT.2020 for a monitor whose colours are not sRGB's, as App::UpdateColorConversion)
            ColorProfile srgb;
            srgb.key = "srgb";
            const bool wide = img->color.Managed() && ColorConversion::Make(srgb, d, err) != nullptr;
            const ColorProfile p = ImageProfile(*img, wide);
            const double t0 = NowMs();
            const std::shared_ptr<const ColorConversion> conv = ColorConversion::Make(p, d, err);
            printf("%ls\t%ls (%ls)\t%s\t%s %.1f ms\n", FileNameOf(argv[i]).c_str(), p.name.c_str(), p.from.c_str(), p.key.c_str(),
                   conv ? (conv->matrix ? "matrix" : "table") : err.empty() ? "same: as stored" : err.c_str(), NowMs() - t0);
            if (conv) {
                double worst = 0, mean = 0;
                ColorConversion::Check(p, d, *conv, 20000, worst, mean);
                printf("  table vs lcms2: worst %.3f, mean %.4f (8-bit steps)\n", worst, mean);
            }
            if (img->color.Managed()) CheckColorTables(*img, wide);
            if (conv) {
                const GamutFit fit = conv->FitOf(*img);
                printf("  outside the monitor's colours: %.3f below, %.3f above (at most %.3f, %.3f)\n", fit.low, fit.high, conv->most.low, conv->most.high);
            }
            if (!cpuOut.empty()) {
                ViewState v;
                for (int c = 0; c < 4; ++c) v.hi[c] = img->type == PixelType::F32 ? 1.0f : float(img->NominalMax());
                std::vector<uint32_t> bgra;
                RenderViewBGRA(*img, v, int(img->width), int(img->height), 0xFF000000u, bgra, conv.get());
                Image frame;
                frame.Allocate(img->width, img->height, 4, PixelType::U8, 8);
                frame.srcChannels = 3;
                frame.pixels.Resize(frame.TotalBytes());
                for (size_t k = 0; k < bgra.size(); ++k) {
                    uint8_t* const o = frame.pixels.data() + k * 4;
                    o[0] = uint8_t(bgra[k] >> 16);
                    o[1] = uint8_t(bgra[k] >> 8);
                    o[2] = uint8_t(bgra[k]);
                    o[3] = 255;
                }
                Buffer png;
                if (!EncodePng(frame, png, err) || !WriteWholeFile(cpuOut, png.data(), png.size(), err)) { printf("FAIL %s\n", err.c_str()); ++failures; }
            }
            const auto show = [&](const char* what, const float v[3]) {
                float o[3] = {v[0], v[1], v[2]};
                if (conv) conv->Apply(v, o);
                printf("  %-12s %3.0f %3.0f %3.0f  ->  %3.0f %3.0f %3.0f\n", what, v[0] * 255, v[1] * 255, v[2] * 255, o[0] * 255, o[1] * 255, o[2] * 255);
            };
            if (at.empty()) at.emplace_back(img->width / 2, img->height / 2);
            const double nominal = img->NominalMax();
            for (const auto& [x, y] : at) {
                if (x >= img->width || y >= img->height) continue;
                float v[3];
                for (uint32_t c = 0; c < 3; ++c)
                    v[c] = float(std::clamp(img->Sample(x, y, img->isGray ? 0 : c) / nominal, 0.0, 1.0));
                char label[32];
                snprintf(label, sizeof(label), "(%u,%u)", x, y);
                show(label, v);
            }
            static const float kFixed[][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 1}, {0.5f, 0.5f, 0.5f}, {0, 0, 0}};
            static const char* const kNames[] = {"red", "green", "blue", "white", "gray 50%", "black"};
            for (size_t k = 0; k < std::size(kFixed); ++k) show(kNames[k], kFixed[k]);
        }
        return failures ? 1 : 0;
    } else if (cmd == L"meta" && argc >= 3) {
        // The metadata Save / Copy carry from each file into PNG / TIFF: ICC profile (size, colour space) and EXIF.
        for (int i = 2; i < argc; ++i) {
            SourceMeta m;
            const double t0 = NowMs();
            ReadSourceMeta(argv[i], m);
            const double ms = NowMs() - t0;
            const bool icc = m.icc.size() >= 20;
            printf("%ls\ticc=%zu%s%.4s\texif=%zu\t%.2f ms\n", FileNameOf(argv[i]).c_str(), m.icc.size(), icc ? " " : "",
                   icc ? reinterpret_cast<const char*>(m.icc.data() + 16) : "", m.exif.size(), ms);
        }
        return 0;
    } else if (cmd == L"geo" && argc >= 3) {
        // Where each file's pixels are on the earth (geo.h, codec/georef.cpp): the info panel's lines; --json: what
        // tools/georef_check.py compares with GDAL and PROJ (the CRS, the transform, and for a grid of pixel corners
        // their map coordinates, longitude and latitude on the CRS's datum, the projection back, WGS 84's).
        // --page n: a TIFF's page. Sidecars are read as the viewer reads them. --decode: the file decoded as the viewer
        // decodes it, and its Image::geo described (on the picture shown: a south-up map turned, an overview's scale).
        bool json = false, decode = false;
        uint32_t page = 0;
        for (int i = 2; i < argc; ++i) {
            const std::wstring a = argv[i];
            if (a == L"--json") { json = true; continue; }
            if (a == L"--decode") { decode = true; continue; }
            if (a == L"--page" && i + 1 < argc) { page = uint32_t(_wtoi(argv[++i])); continue; }
            MappedFile f(a);
            if (!f.data) {
                printf(json ? "{\"file\": \"%s\", \"error\": \"cannot open\"}\n" : "%s\tcannot open\n", WideToUtf8(FileNameOf(a)).c_str());
                continue;
            }
            const FileFormat fmt = DetectFormat(f.data, f.size, ExtensionOf(a));
            if (decode) {
                std::string err;
                DecodeOptions opt;
                opt.page = page;
                opt.sourcePath = a;
                const double t0 = NowMs();
                ImagePtr img = DecodeMemory(f.data, f.size, FileNameOf(a), err, opt);
                const double ms = NowMs() - t0;
                if (!img) {
                    printf("%s\t%s\n", WideToUtf8(FileNameOf(a)).c_str(), err.c_str());
                    continue;
                }
                printf("%s\t%ux%u%s\t%.1f ms\n", WideToUtf8(FileNameOf(a)).c_str(), img->width, img->height,
                       img->geo ? (img->geo->Located() ? "\tlocated" : "\tgeo") : "\tnone", ms);
                if (img->geo) {
                    const GeoRef& g = *img->geo;
                    for (const ExifLine& l : DescribeGeo(g)) printf("  %-12s%s\n", WideToUtf8(l.label).c_str(), WideToUtf8(l.value).c_str());
                    printf("  gt          %.10g %.10g %.10g %.10g %.10g %.10g on %ux%u, turned %d\n", g.gt[0], g.gt[1], g.gt[2],
                           g.gt[3], g.gt[4], g.gt[5], g.width, g.height, g.turned);
                }
                continue;
            }
            uint32_t w = 0, h = 0;
            if (fmt != FileFormat::TIFF) {  // the stored size, for a world file's transform
                std::string err;
                DecodeOptions opt;
                opt.computeStats = false;
                if (ImagePtr img = DecodeMemory(f.data, f.size, FileNameOf(a), err, opt)) {
                    const bool swaps = OrientationSwaps(img->orientation);
                    w = swaps ? img->height : img->width;
                    h = swaps ? img->width : img->height;
                }
            }
            const double t0 = NowMs();
            GeoRef g;
            const bool found = ReadGeoRef(f.data, f.size, fmt == FileFormat::TIFF, page, a, w, h, g);
            if (found) g.Prepare();
            const double ms = NowMs() - t0;
            if (!json) {
                printf("%s\t%s\t%.2f ms\n", WideToUtf8(FileNameOf(a)).c_str(), found ? (g.Located() ? "located" : "geo") : "none", ms);
                if (found)
                    for (const ExifLine& l : DescribeGeo(g)) printf("  %-12s%s\n", WideToUtf8(l.label).c_str(), WideToUtf8(l.value).c_str());
                continue;
            }
            const auto str = [](const std::wstring& ws) {
                std::string o = "\"";
                for (const char c : WideToUtf8(ws)) {
                    if (c == '"' || c == '\\') o += '\\', o += c;
                    else if (uint8_t(c) < 0x20) o += Format("\\u%04x", c);
                    else o += c;
                }
                return o + "\"";
            };
            const Crs& c = g.crs;
            static const char* kKinds[] = {"none", "geographic", "projected", "geocentric", "other"};
            std::string o = "{\"file\": " + str(FileNameOf(a)) + Format(", \"found\": %s", found ? "true" : "false");
            if (found) {
                o += Format(", \"located\": %s, \"kind\": \"%s\", \"epsg\": %u, \"name\": ", g.Located() ? "true" : "false",
                            kKinds[int(c.kind)], c.epsg) + str(c.name);
                o += Format(", \"geog\": %u, \"datum\": %u, \"a\": %.17g, \"invf\": %.17g, \"pm\": %.17g, \"angular\": %.17g",
                            c.geogEpsg, c.datumEpsg, c.a, c.invf, c.pm, c.angularUnit);
                o += Format(", \"method\": %u, \"methodName\": ", c.method) + str(c.methodName) + Format(", \"unit\": %.17g, \"params\": {", c.linearUnit);
                for (size_t k = 0; k < c.params.size(); ++k) o += Format("%s\"%u\": %.17g", k ? ", " : "", c.params[k].first, c.params[k].second);
                o += Format("}, \"towgs84\": %s, \"wgs84\": %s, \"helmert\": [", c.toWgs84 ? "true" : "false", c.wgs84 ? "true" : "false");
                for (int k = 0; k < 7; ++k) o += Format("%s%.17g", k ? ", " : "", c.helmert[k]);
                o += Format("], \"vert\": %u, \"transform\": %s, \"gt\": [", c.vertEpsg, g.hasTransform ? "true" : "false");
                for (int k = 0; k < 6; ++k) o += Format("%s%.17g", k ? ", " : "", g.gt[k]);
                o += Format("], \"pixelIsPoint\": %s, \"gcps\": %zu, \"rpc\": %s, \"width\": %u, \"height\": %u, \"source\": ",
                            g.pixelIsPoint ? "true" : "false", g.gcps.size(), g.rpc ? "true" : "false", g.width, g.height) + str(g.source);
                o += ", \"gcpList\": [";
                for (size_t k = 0; k < g.gcps.size(); ++k)
                    o += Format("%s[%.17g, %.17g, %.17g, %.17g, %.17g]", k ? ", " : "", g.gcps[k].px, g.gcps[k].py, g.gcps[k].x,
                                g.gcps[k].y, g.gcps[k].z);
                o += "]";
                o += ", \"warning\": " + str(Utf8ToWide(g.warning)) + ", \"bands\": [";
                for (size_t k = 0; k < g.bands.size(); ++k)
                    o += (k ? ", " : "") + str(g.bands[k].name) + "";
                o += "], \"points\": [";
                if (g.hasTransform) {
                    bool firstPoint = true;
                    for (int j = 0; j <= 4; ++j)
                        for (int k = 0; k <= 4; ++k) {
                            const double px = g.width * k / 4.0, py = g.height * j / 4.0;
                            double x, y, lon = NAN, lat = NAN, x2 = NAN, y2 = NAN, wlon = NAN, wlat = NAN;
                            g.PixelToMap(px, py, x, y);
                            if (g.Located() && g.proj->Inverse(x, y, lon, lat)) {
                                if (!g.proj->Forward(lon, lat, x2, y2)) x2 = y2 = NAN;
                                if (!g.proj->ToWgs84(lon, lat, wlon, wlat)) wlon = wlat = NAN;
                            }
                            const auto num = [](double v) { return std::isfinite(v) ? Format("%.17g", v) : std::string("null"); };
                            o += std::string(firstPoint ? "" : ", ") + "[" + num(px) + ", " + num(py) + ", " + num(x) + ", " + num(y) + ", " + num(lon) +
                                 ", " + num(lat) + ", " + num(x2) + ", " + num(y2) + ", " + num(wlon) + ", " + num(wlat) + "]";
                            firstPoint = false;
                        }
                }
                o += "]";
                if (g.Located()) {  // the geodesic across the picture's diagonal and the area it covers
                    double x0, y0, x1, y1, lon0, lat0, lon1, lat1;
                    g.PixelToMap(0, 0, x0, y0);
                    g.PixelToMap(g.width, g.height, x1, y1);
                    if (g.proj->Inverse(x0, y0, lon0, lat0) && g.proj->Inverse(x1, y1, lon1, lat1))
                        o += Format(", \"diagonal\": %.17g", g.proj->Distance(lon0, lat0, lon1, lat1));
                }
            }
            o += Format(", \"ms\": %.3f}", ms);
            printf("%s\n", o.c_str());
        }
        return 0;
    } else if (cmd == L"exif" && argc >= 3) {
        // The EXIF lines of the info panel (I), for each file.
        for (int i = 2; i < argc; ++i) {
            bool found = false;
            const double t0 = NowMs();
            const std::vector<ExifLine> lines = ReadExifLines(argv[i], 0, found);
            printf("%s\t%s\t%.2f ms\n", WideToUtf8(FileNameOf(argv[i])).c_str(), found ? "exif" : "none", NowMs() - t0);
            for (const ExifLine& l : lines) {
                printf("  %-10s%s\n", WideToUtf8(l.label).c_str(), WideToUtf8(l.value).c_str());
                if (!l.link.empty()) printf("  %-10s%s\n", "", WideToUtf8(l.link).c_str());  // where a click on it goes
            }
            const MappedFile f(argv[i]);
            if (!f.data) continue;
            const double t2 = NowMs();
            const AsShotLight light = ReadAsShotLight(f.data, f.size, argv[i], 0);
            printf("  %-10s%d K%s%s, %.3f ms\n", "As shot", light.kelvin, light.from ? " from " : "", light.from ? light.from : "", NowMs() - t2);
            // Where the camera focused: centre and size, 0..1 of the image as shown.
            SourceMeta meta;
            ReadSourceMeta(f.data, f.size, argv[i], meta);
            const double t1 = NowMs();
            const auto focus = ReadFocusPoints(f.data, f.size, argv[i], 0, meta.exif);
            const double ms = NowMs() - t1;
            if (focus) printf("  %-10s%zu, aspect %.3f, %.3f ms\n", "Focus", focus->points.size(), focus->aspect, ms);
            else printf("  %-10s-, %.3f ms\n", "Focus", ms);
            if (focus)
                for (const FocusPoints::Point& p : focus->points)
                    printf("  %-10s%.4f %.4f  %.4f x %.4f%s\n", "", p.x, p.y, p.w, p.h, p.sharp ? "" : "  (not said to be sharp)");
        }
        return 0;
    } else if (cmd == L"xmp" && argc >= 3) {
        // The XMP of each file (in it or its sidecar): rating, the info panel's lines, the point tags and Deneb's
        // adjustment; --packet prints it all. Options that change it write it back: --rating=N (0 none, -1
        // rejected), --label=NAME (Red, Yellow, Green, Blue, Purple; empty: none), --tag=x,y[,label] and
        // --rect=x,y,w,h[,label] (normalised, x, y a rectangle's centre; repeated), --clear-tags, --brightness=N ... --saturation=N, --curve=x,y;x,y (also --curve-red / -green /
        // -blue / -black, a CMYK picture's K), --clear-adjust, --clear-original (the one kept beside it). The sidecars there are listed, the newest (the one read) first.
        // --areas: other programs' areas (faces) too, on the image as shown.
        bool write = false, packet = false, areas = false, clearTags = false, clearAdjust = false, clearOriginal = false, setLabel = false;
        int rating = INT32_MIN;
        std::wstring label;
        std::vector<XmpTag> addTags;
        AdjustSet adjust;
        bool setAdjust = false;
        struct { const wchar_t* name; int Adjust::*m; } fields[] = {
            {L"brightness", &Adjust::brightness}, {L"contrast", &Adjust::contrast}, {L"pivot", &Adjust::pivot},
            {L"black", &Adjust::black}, {L"shadow", &Adjust::shadow}, {L"mid", &Adjust::mid},
            {L"mid-contrast", &Adjust::midContrast}, {L"white", &Adjust::white}, {L"highlight", &Adjust::highlight},
            {L"red", &Adjust::red}, {L"green", &Adjust::green}, {L"blue", &Adjust::blue},
            {L"hue", &Adjust::hue}, {L"saturation", &Adjust::saturation}};
        const wchar_t* curves[kCurveCount] = {L"curve", L"curve-red", L"curve-green", L"curve-blue", L"curve-black"};
        for (int i = 2; i < argc; ++i) {
            std::wstring a = argv[i];
            if (a.rfind(L"--", 0) != 0) continue;
            const size_t eq = a.find(L'=');
            const std::wstring key = a.substr(2, eq == std::wstring::npos ? std::wstring::npos : eq - 2);
            const std::wstring val = eq == std::wstring::npos ? L"" : a.substr(eq + 1);
            if (key == L"packet") packet = true;
            else if (key == L"areas") areas = true;
            else if (key == L"rating") { rating = _wtoi(val.c_str()); write = true; }
            else if (key == L"label") { label = val; setLabel = write = true; }
            else if (key == L"clear-tags") { clearTags = write = true; }
            else if (key == L"clear-adjust") { clearAdjust = write = true; }
            else if (key == L"clear-original") { clearOriginal = write = true; }
            else if (key == L"tag" || key == L"rect") {
                XmpTag t;
                size_t at = 0;
                for (double* v : {&t.x, &t.y, &t.w, &t.h}) {
                    if (at == std::wstring::npos || (key == L"tag" && v == &t.w)) break;
                    *v = _wtof(val.c_str() + at);
                    at = val.find(L',', at);
                    if (at != std::wstring::npos) ++at;
                }
                if (at != std::wstring::npos) t.label = val.substr(at);
                addTags.push_back(t);
                write = true;
            } else {
                for (const auto& f : fields)
                    if (key == f.name) { adjust.base.*f.m = _wtoi(val.c_str()); setAdjust = write = true; }
                for (uint32_t c = 0; c < kCurveCount; ++c)
                    if (key == curves[c] && ParseCurve(val, adjust.curves[c])) setAdjust = write = true;
            }
        }
        for (const std::wstring& path : files(2)) {
            bool sidecar = false;
            const double t0 = NowMs();
            const std::string raw = ReadXmpPacket(path, &sidecar);
            const double ms = NowMs() - t0;
            Xmp x;
            const bool parsed = x.Parse(raw);
            printf("%s\t%s\t%zu bytes\t%.2f ms\n", WideToUtf8(FileNameOf(path)).c_str(),
                   raw.empty() ? "none" : !parsed ? "unreadable" : sidecar ? "sidecar" : "in file", raw.size(), ms);
            if (write) {
                if (rating != INT32_MIN) x.SetRating(rating);
                if (setLabel) x.SetLabel(label);
                std::vector<XmpTag> tags = clearTags ? std::vector<XmpTag>{} : x.Tags();
                tags.insert(tags.end(), addTags.begin(), addTags.end());
                if (clearTags || !addTags.empty()) {
                    uint32_t w = 0, h = 0;
                    std::string err;
                    if (const ImagePtr img = DecodeFile(path, err)) { w = img->width; h = img->height; }
                    x.SetTags(tags, w, h);
                }
                if (clearOriginal) x.SetOriginal({});
                if (clearAdjust) x.SetAdjustment({});
                else if (setAdjust) x.SetAdjustment(adjust);
                std::string err;
                const double w0 = NowMs();
                if (!WriteXmp(path, x, err)) { printf("  write FAILED: %s\n", err.c_str()); ++failures; continue; }
                const std::wstring ext = ExtensionOf(path);
                const bool fits = ext == L"fit" || ext == L"fits" || ext == L"fts" || ext == L"fz";
                printf("  written in %.2f ms (%s)\n", NowMs() - w0,
                       XmpInsideFile(path) ? (HasXmpSidecar(path) ? "in the file and its sidecar" : "in the file")
                       : fits ? "tags: the file's REGION table if it can hold them; the rest: sidecar" : "sidecar");
                Xmp again;
                again.Parse(ReadXmpPacket(path, &sidecar));
                x = again;
            }
            printf("  Rating    %d\n", x.Rating());
            for (const std::wstring& side : XmpSidecarsOf(path)) printf("  Sidecar   %s\n", WideToUtf8(FileNameOf(side)).c_str());
            if (x.DenebCameraRaw()) printf("  CameraRaw Deneb's (crs:)\n");
            for (const XmpLine& l : x.Describe()) printf("  %-10s%s\n", WideToUtf8(l.label).c_str(), WideToUtf8(l.value).c_str());
            for (const XmpTag& t : x.Tags()) {
                if (t.IsArea()) printf("  Rect      %.6f, %.6f  %.6f x %.6f  %s\n", t.x, t.y, t.w, t.h, WideToUtf8(t.label).c_str());
                else printf("  Tag       %.6f, %.6f  %s\n", t.x, t.y, WideToUtf8(t.label).c_str());
            }
            if (areas) {
                std::string err;
                if (const ImagePtr img = DecodeFile(path, err))
                    for (const XmpArea& a : x.Areas(img->orientation != 1 ? img->orientation : img->storedTurn, img->width, img->height))
                        printf("  %-10s%.6f, %.6f  %.6f x %.6f  %s\n", WideToUtf8(a.type).c_str(), a.x, a.y, a.w, a.h, WideToUtf8(a.name).c_str());
            }
            for (const bool original : {false, true}) {
                AdjustSet set;
                if (!(original ? x.Original(set) : x.Adjustment(set))) continue;
                printf(original ? "  Original " : "  Adjust   ");
                const Adjust none;
                for (const auto& f : fields)
                    if (set.base.*f.m != none.*f.m) printf(" %ls=%d", f.name, set.base.*f.m);
                for (uint32_t c = 0; c < kCurveCount; ++c)
                    if (!set.curves[c].Empty()) {
                        printf(" %ls=", curves[c]);
                        for (const CurvePoint& p : set.curves[c].points) printf("%g,%g;", p.x, p.y);
                    }
                printf("\n");
            }
            if (packet) printf("%s\n", x.Serialize(0).c_str());
        }
        return failures ? 1 : 0;
    } else if (cmd == L"encode" && argc >= 4) {
        std::string err;
        opt.sourcePath = argv[2];  // (a map's sidecars)
        ImagePtr img = DecodeFile(argv[2], err, opt);
        if (!img) { printf("FAIL %s\n", err.c_str()); return 1; }
        std::wstring out = argv[3], ext = ExtensionOf(out);
        // --lossy (JXL), --effort=N and --faster_decoding=N (JXL lossless/lossy, the test encoder's), --repeat=N (best of N encodes).
        bool lossy = false;
        int effort = 0, decodingSpeed = 0, repeat = 1;
        for (int i = 4; i < argc; ++i) {
            lossy |= !wcscmp(argv[i], L"--lossy");
            if (!wcsncmp(argv[i], L"--effort=", 9)) effort = _wtoi(argv[i] + 9);
            if (!wcsncmp(argv[i], L"--faster_decoding=", 18)) decodingSpeed = _wtoi(argv[i] + 18);
            if (!wcsncmp(argv[i], L"--repeat=", 9)) repeat = std::max(1, _wtoi(argv[i] + 9));
        }
        // --crop x,y,w,h, --turn o (an EXIF orientation), --size w,h: the pixels cut, turned and resized first, as Save does
        bool reframed = false;
        for (int i = 4; i + 1 < argc; ++i) {
            uint32_t v[4] = {};
            if (!wcscmp(argv[i], L"--crop") && swscanf(argv[i + 1], L"%u,%u,%u,%u", &v[0], &v[1], &v[2], &v[3]) == 4) img = CropImage(*img, v[0], v[1], v[2], v[3]);
            if (!wcscmp(argv[i], L"--turn")) img = OrientedImage(*img, _wtoi(argv[i + 1]));
            reframed |= !wcscmp(argv[i], L"--crop") || !wcscmp(argv[i], L"--turn");
            if (!wcscmp(argv[i], L"--size") && swscanf(argv[i + 1], L"%u,%u", &v[0], &v[1]) == 2) img = ResizeImage(*img, v[0], v[1]);
            if (!img || !img->width || !img->height) { printf("FAIL nothing left of the image\n"); return 2; }
        }
        bool ok = true;
        double best = 1e30;
        SourceMeta meta;  // PNG / TIFF / JPEG as Save writes them: the input's ICC profile and EXIF
        ReadSourceMeta(argv[2], meta);
        meta.reframed = reframed;
        AddExifSpaceIcc(meta, argv[2]);
        // (and its XMP, as Save writes it: a TIFF's and a JPEG XL's from meta, a PNG's and a JPEG's put in after the
        // encoding, a BMP's beside the file)
        Xmp xmpIn;
        const bool hasXmp = xmpIn.Parse(ReadXmpPacket(argv[2]));
        if (hasXmp) meta.xmp = xmpIn.Serialize(kXmpPadding);
        if (ext == L"tif" || ext == L"tiff") {
            const double t0 = NowMs();
            ok = EncodeTiff(*img, out, err, &meta);
            best = NowMs() - t0;
        } else {
            Buffer b;
            for (int r = 0; r < repeat && ok; ++r) {
                const double t0 = NowMs();  // the encoder call only: not the input decode or the file write
                // (a .jxl as Save writes it: lossless, or lossy at quality 90 with --lossy; an effort or a decoding speed asked for: the test encoder's)
                ok = ext == L"jxl" ? (effort || decodingSpeed ? TestEncodeJxl(*img, b, lossy, effort, decodingSpeed, err)
                                                             : EncodeJxl(*img, 90, !lossy, b, err, &meta))
                   : ext == L"bmp" ? EncodeBmp(*img, b, err)
                   : ext == L"webp" ? EncodeWebp(*img, 90, !lossy, b, err, &meta)
                   : ext == L"jls" ? TestEncodeJls(*img, b, err)
                   : ext == L"exr" ? TestEncodeExr(*img, b, err)
                   : ext == L"jph" ? EncodeJph(*img, b, err)
                   : ext == L"jpg" || ext == L"jpeg" ? EncodeJpeg(*img, 90, b, err, &meta)
                   : EncodePng(*img, b, err, &meta);
                best = std::min(best, NowMs() - t0);
            }
            if (ok && ext == L"jph") AddJphExif(b, meta, img->width, img->height);
            if (ok && hasXmp && (ext == L"png" || ext == L"jpg" || ext == L"jpeg") && !EmbedXmp(b, &xmpIn, err)) ok = false;
            if (ok) ok = WriteWholeFile(out, b.data(), b.size(), err);
            if (ok && hasXmp && ext == L"bmp") {  // beside it (name.bmp.xmp), as Save writes a BMP's
                std::string e;
                if (!WriteXmp(out, xmpIn, e, XmpWrite::Replace)) ok = false, err = e;
            }
        }
        if (ok) printf("OK encode %.1f ms\n", best);
        else printf("FAIL %s\n", err.c_str());
        return ok ? 0 : 1;
    } else {
        fprintf(stderr, "unknown command\n");
        return 2;
    }
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), failures ? 1 : 0);
    return failures ? 1 : 0;
}
