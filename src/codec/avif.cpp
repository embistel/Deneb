// AVIF via libavif + dav1d (8/10/12-bit, gray YUV400, irot/imir applied); image sequences (avis) play back
// through avifDecoderNextImage. A still the integrated GPU takes may be decoded there instead (codec/avifgpu.h): the
// same pixels.
//
// libavif makes RGB of an 8-bit picture through libyuv on one thread (100 MP: about 120 ms, a third of the decode):
// 4:2:0 without alpha is made here with the same libyuv call in bands side by side, the rows at the bands' edges made
// again as libavif makes them, so the pixels are libavif's to the bit.
#include "codec/anim.h"
#include "codec/avifgpu.h"
#include "codec/codec.h"
#include "util.h"

#include <avif/avif.h>
#include <libyuv/convert_argb.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

namespace deneb {

namespace {

// libyuv's constants libavif makes an 8-bit picture of this matrix and range into RGBA with (reformat_libyuv.c,
// getLibYUVConstants: for RGBA, libyuv's ABGR with U and V swapped, so the Yvu set); null for the matrices it makes
// RGB of on its own path (chroma-derived ones among them, which come to the same constants there). k: those
// constants as numbers (libyuv's row_common.cc, YUVCONSTANTSBODY), for the GPU's pass.
const libyuv::YuvConstants* LibyuvConstants(const avifImage* img, avifgpu::Yuv* k = nullptr)
{
    const bool full = img->yuvRange == AVIF_RANGE_FULL;
    switch (img->matrixCoefficients) {
    case AVIF_MATRIX_COEFFICIENTS_BT709:
        if (k) *k = full ? avifgpu::Yuv{16320, 32, 119, 12, 30, 101} : avifgpu::Yuv{18997, -1160, 128, 14, 34, 115};
        return full ? &libyuv::kYvuF709Constants : &libyuv::kYvuH709Constants;
    case AVIF_MATRIX_COEFFICIENTS_BT470BG:
    case AVIF_MATRIX_COEFFICIENTS_BT601:
    case AVIF_MATRIX_COEFFICIENTS_UNSPECIFIED:
        if (k) *k = full ? avifgpu::Yuv{16320, 32, 113, 22, 46, 90} : avifgpu::Yuv{18997, -1160, 128, 25, 52, 102};
        return full ? &libyuv::kYvuJPEGConstants : &libyuv::kYvuI601Constants;
    case AVIF_MATRIX_COEFFICIENTS_BT2020_NCL:
        if (k) *k = full ? avifgpu::Yuv{16320, 32, 120, 11, 37, 94} : avifgpu::Yuv{19003, -1160, 128, 12, 42, 107};
        return full ? &libyuv::kYvuV2020Constants : &libyuv::kYvu2020Constants;
    default:
        return nullptr;
    }
}

// An 8-bit 4:2:0 picture without alpha into out's RGBA rows (out allocated for it) as libavif makes it: libyuv's
// I420ToARGBMatrixFilter with bilinear chroma, here in bands side by side. False when libyuv failed.
bool ConvertBands(const avifImage* img, const libyuv::YuvConstants* k, Image& out)
{
    const uint32_t w = img->width, h = img->height;
    const size_t stride = out.RowBytes(), rowBytes = size_t(w) * 4;
    auto convert = [&](uint32_t y0, uint32_t rows, uint8_t* dst, size_t dstStride) {
        return libyuv::I420ToARGBMatrixFilter(
                   img->yuvPlanes[AVIF_CHAN_Y] + size_t(y0) * img->yuvRowBytes[AVIF_CHAN_Y], int(img->yuvRowBytes[AVIF_CHAN_Y]),
                   img->yuvPlanes[AVIF_CHAN_V] + size_t(y0 / 2) * img->yuvRowBytes[AVIF_CHAN_V], int(img->yuvRowBytes[AVIF_CHAN_V]),
                   img->yuvPlanes[AVIF_CHAN_U] + size_t(y0 / 2) * img->yuvRowBytes[AVIF_CHAN_U], int(img->yuvRowBytes[AVIF_CHAN_U]),
                   dst, int(dstStride), k, int(w), int(rows), libyuv::kFilterBilinear) == 0;
    };
    // Bands of an even number of rows (a band starts on a chroma row), two a thread so that a slower core takes fewer,
    // of 32 rows at least.
    const uint32_t bands = std::clamp<uint32_t>(2 * MaxThreads(), 1, std::max<uint32_t>(1, h / 32));
    const uint32_t step = ((h + bands - 1) / bands + 1) & ~1u;
    const uint32_t n = (h + step - 1) / step;
    if (n <= 1) return convert(0, h, out.Row(0), stride);
    std::atomic<bool> ok{true};
    ParallelFor(n, [&](size_t i) {
        const uint32_t y0 = uint32_t(i) * step;
        if (!convert(y0, std::min(step, h - y0), out.Row(y0), stride)) ok = false;
    });
    // libyuv takes a band's first and last rows for the picture's edge rows, their chroma from the nearer chroma row
    // alone: at each edge b between bands, rows b - 1 and b made again as the whole picture has them. Three rows from
    // b - 2 (libyuv's first one an edge row again), the second and third kept.
    ParallelFor(n - 1, [&](size_t i) {
        const uint32_t b = uint32_t(i + 1) * step;  // (< h: even, at least 2)
        try {
            std::vector<uint8_t> rows(rowBytes * 3);
            if (!convert(b - 2, 3, rows.data(), rowBytes)) { ok = false; return; }
            std::memcpy(out.Row(b - 1), rows.data() + rowBytes, rowBytes);
            std::memcpy(out.Row(b), rows.data() + 2 * rowBytes, rowBytes);
        } catch (const std::bad_alloc&) {
            ok = false;
        }
    });
    return ok;
}

// img's pixels into out (allocated for them: RGBA, of img's depth), as libavif makes them.
avifResult ToRgba(const avifImage* img, int threads, Image& out)
{
    if (img->depth == 8 && img->yuvFormat == AVIF_PIXEL_FORMAT_YUV420 && !img->alphaPlane) {
        if (const libyuv::YuvConstants* k = LibyuvConstants(img)) return ConvertBands(img, k, out) ? AVIF_RESULT_OK : AVIF_RESULT_REFORMAT_FAILED;
    }
    avifRGBImage rgb;
    avifRGBImageSetDefaults(&rgb, img);
    rgb.format = AVIF_RGB_FORMAT_RGBA;
    rgb.depth = img->depth;  // keep 10/12-bit values as they are
    rgb.maxThreads = threads;
    rgb.pixels = out.pixels.data();
    rgb.rowBytes = uint32_t(out.RowBytes());
    return avifImageYUVToRGB(img, &rgb);
}

// Why the integrated GPU does not decode this AVIF that libavif parsed ("": it does), with k its pixels' constants:
// one 8-bit 4:2:0 AV1 picture without alpha, crop or layers, of a matrix libavif makes RGB of through libyuv.
std::string GpuWhyNot(const avifDecoder* dec, avifgpu::Yuv& k)
{
    const avifImage* img = dec->image;
    if (dec->imageCount != 1 || dec->imageSequenceTrackPresent) return "an image sequence";
    if (img->depth != 8 || img->yuvFormat != AVIF_PIXEL_FORMAT_YUV420) return "not 8-bit 4:2:0";
    if (dec->alphaPresent) return "an alpha plane";
    if (img->transformFlags & AVIF_TRANSFORM_CLAP) return "a crop (clap)";
    if (dec->progressiveState != AVIF_PROGRESSIVE_STATE_UNAVAILABLE) return "layered (progressive)";
    if (!LibyuvConstants(img, &k)) return "a matrix libavif makes RGB of on its own path";
    if (img->width > avifgpu::kMaxSide || img->height > avifgpu::kMaxSide) return "over 16384 pixels across or high";
    if (uint64_t(img->width) * img->height < avifgpu::kMinPixels) return "under 2 MP, as fast on the CPU";
    return {};
}
// irot (counter-clockwise quarter turns) then imir, as EXIF orientations for ApplyOrientation.
void ApplyAvifTransforms(const avifImage* img, Image& out)
{
    int orient = 1;
    if (img->transformFlags & AVIF_TRANSFORM_IROT) {
        switch (img->irot.angle & 3) {
        case 1: orient = 8; break;  // 90 CCW
        case 2: orient = 3; break;
        case 3: orient = 6; break;  // 270 CCW = 90 CW
        }
    }
    ApplyOrientation(out, orient);
    if (img->transformFlags & AVIF_TRANSFORM_IMIR) ApplyOrientation(out, img->imir.axis == 0 ? 4 : 2);
}

bool Transposed(const avifImage* img)
{
    return (img->transformFlags & AVIF_TRANSFORM_IROT) && (img->irot.angle & 1);
}

class AvifAnimation final : public AnimDecoder {
public:
    ~AvifAnimation() override
    {
        if (dec_) avifDecoderDestroy(dec_);
    }

    bool Open(const uint8_t* data, size_t size, unsigned threads, std::string& err)
    {
        dec_ = avifDecoderCreate();
        if (!dec_) { err = "AVIF: out of memory"; return false; }
        dec_->maxThreads = int(threads);
        dec_->strictFlags = AVIF_STRICT_DISABLED;
        dec_->ignoreExif = AVIF_TRUE;
        dec_->ignoreXMP = AVIF_TRUE;
        avifResult r = avifDecoderSetIOMemory(dec_, data, size);
        if (r == AVIF_RESULT_OK) r = avifDecoderParse(dec_);
        if (r != AVIF_RESULT_OK) { err = std::string("AVIF: ") + avifResultToString(r); return false; }
        if (dec_->imageCount < 2) { err = "AVIF: not an image sequence"; return false; }
        const avifImage* img = dec_->image;  // header fields are valid after parsing
        width = Transposed(img) ? img->height : img->width;
        height = Transposed(img) ? img->width : img->height;
        srcChannels = dec_->alphaPresent ? 4 : 3;
        type = img->depth > 8 ? PixelType::U16 : PixelType::U8;
        bitDepth = img->depth;
        frameCount = uint32_t(dec_->imageCount);
        loops = dec_->repetitionCount >= 0 ? uint32_t(dec_->repetitionCount) + 1 : 0;
        return true;
    }

    bool Next(Image& out, double& delayMs, std::string& err) override
    {
        avifResult r = avifDecoderNextImage(dec_);
        if (r == AVIF_RESULT_NO_IMAGES_REMAINING) return false;
        if (r != AVIF_RESULT_OK) { err = std::string("AVIF: ") + avifResultToString(r); return false; }
        const avifImage* img = dec_->image;
        // Decoded straight into the frame (rows of the untransformed image; rotation, rare, is applied after).
        out.Allocate(img->width, img->height, srcChannels, type, bitDepth);
        r = ToRgba(img, dec_->maxThreads, out);
        if (r != AVIF_RESULT_OK) { err = std::string("AVIF: ") + avifResultToString(r); return false; }
        ApplyAvifTransforms(img, out);
        if (out.width != width || out.height != height) { err = "AVIF: frame size changes"; return false; }
        const double ms = dec_->imageTiming.duration * 1000.0;
        delayMs = ms > 0 ? ms : 100.0;
        return true;
    }

    bool Rewind(std::string& err) override
    {
        const avifResult r = avifDecoderReset(dec_);
        if (r != AVIF_RESULT_OK) { err = std::string("AVIF: ") + avifResultToString(r); return false; }
        return true;
    }

private:
    avifDecoder* dec_ = nullptr;
};
}

std::unique_ptr<AnimDecoder> OpenAvifAnimation(const uint8_t* data, size_t size, unsigned threads, std::string& err)
{
    auto dec = std::make_unique<AvifAnimation>();
    if (!dec->Open(data, size, threads, err)) return nullptr;
    return dec;
}

void AvifSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta)
{
    // avifDecoderParse reads the boxes (ICC from colr, the Exif item) and decodes nothing.
    avifDecoder* dec = avifDecoderCreate();
    if (!dec) return;
    struct Guard { avifDecoder* d; ~Guard() { avifDecoderDestroy(d); } } guard{dec};
    dec->strictFlags = AVIF_STRICT_DISABLED;
    dec->ignoreXMP = AVIF_TRUE;
    if (avifDecoderSetIOMemory(dec, data, size) != AVIF_RESULT_OK || avifDecoderParse(dec) != AVIF_RESULT_OK) return;
    const avifImage* img = dec->image;
    if (img->icc.size) {
        meta.icc.Resize(img->icc.size);
        std::memcpy(meta.icc.data(), img->icc.data, img->icc.size);
    }
    if (img->exif.size) TakeExif(img->exif.data, img->exif.size, meta.exif);
}

bool AvifXmp(const uint8_t* data, size_t size, std::string& xmp)
{
    avifDecoder* dec = avifDecoderCreate();
    if (!dec) return false;
    struct Guard { avifDecoder* d; ~Guard() { avifDecoderDestroy(d); } } guard{dec};
    dec->strictFlags = AVIF_STRICT_DISABLED;
    dec->ignoreExif = AVIF_TRUE;
    if (avifDecoderSetIOMemory(dec, data, size) != AVIF_RESULT_OK || avifDecoderParse(dec) != AVIF_RESULT_OK) return false;
    const avifImage* img = dec->image;
    if (!img->xmp.size) return false;
    xmp.assign(reinterpret_cast<const char*>(img->xmp.data), img->xmp.size);
    return true;
}

namespace {
// What the decode of img (the GPU's or libavif's) says of the image, its pixels in out: orientation, colour, details.
void Describe(const avifDecoder* dec, const avifImage* img, Image& out)
{
    const bool gray = img->yuvFormat == AVIF_PIXEL_FORMAT_YUV400;
    if (gray) CollapseGrayRGB(out);
    ApplyAvifTransforms(img, out);
    // nclx colour (libavif already applied the matrix coefficients when converting to RGB).
    out.color.primaries = uint8_t(std::min<uint32_t>(img->colorPrimaries, 255));
    out.color.transfer = uint8_t(std::min<uint32_t>(img->transferCharacteristics, 255));
    out.color.matrix = uint8_t(std::min<uint32_t>(img->matrixCoefficients, 255));
    out.color.fullRange = img->yuvRange == AVIF_RANGE_FULL;
    if (img->clli.maxCLL) out.color.peakNits = float(img->clli.maxCLL);
    out.format = "AVIF";
    out.details = Format("%u-bit %s", img->depth, gray ? "YUV400" : img->yuvFormat == AVIF_PIXEL_FORMAT_YUV444 ? "YUV444"
                                                     : img->yuvFormat == AVIF_PIXEL_FORMAT_YUV422 ? "YUV422" : "YUV420");
    if (dec->imageCount > 1) {
        out.animated = true;
        out.frameCount = uint32_t(dec->imageCount);
        out.details += Format(", animated, %d frames", dec->imageCount);
    }
}
} // namespace

bool DecodeAvif(const uint8_t* data, size_t size, Image& out, std::string& err, const DecodeOptions& opt)
{
    avifDecoder* dec = avifDecoderCreate();
    if (!dec) { err = "AVIF: out of memory"; return false; }
    struct Guard { avifDecoder* d; ~Guard() { avifDecoderDestroy(d); } } guard{dec};
    dec->maxThreads = int(MaxThreads());
    dec->strictFlags = AVIF_STRICT_DISABLED;
    dec->ignoreExif = AVIF_TRUE;
    dec->ignoreXMP = AVIF_TRUE;
    avifResult r = avifDecoderSetIOMemory(dec, data, size);
    if (r == AVIF_RESULT_OK) r = avifDecoderParse(dec);  // (the image's fields, colour included, without decoding)
    if (r != AVIF_RESULT_OK) { err = std::string("AVIF: ") + avifResultToString(r); return false; }
    const double mpix = double(dec->image->width) * dec->image->height / 1e6;

    // The integrated GPU. The image on screen to the faster of it and the CPU (avifgpu::ForScreen, its time noted for
    // that); a neighbour read ahead to the GPU whenever it is free, the CPU then the image on screen's alone.
    std::string why;      // why the GPU did not decode it (the info panel)
    bool screen = false;  // the image on screen, one the GPU takes: its time noted
    const bool forced = opt.avifPath == CpuGpu::ForceIgpu;
    if (opt.igpu && opt.avifPath != CpuGpu::ForceCpu) {
        if (forced && avifgpu::GetState() != avifgpu::State::Ready) {
            avifgpu::StartInit();
            avifgpu::WaitReady(30000);
        }
        if (avifgpu::GetState() == avifgpu::State::Ready) {
            avifgpu::Yuv k{};
            why = GpuWhyNot(dec, k);
            if (why.empty() && opt.avifPath == CpuGpu::Auto && opt.gpuWait) {
                screen = true;
                std::string reason;
                if (avifgpu::ForScreen(&reason) == avifgpu::Decoder::Cpu) why = "the image on screen to the CPU, " + reason;
            }
            if (!why.empty()) avifgpu::Unclaim();  // (not one for the GPU: neighbours may have it)
            const double t0 = NowMs();
            if (why.empty() &&
                avifgpu::Decode(data, size, dec->image->width, dec->image->height, k, out, why, forced ? -1 : opt.gpuWait ? 40 : 0)) {
                if (screen) avifgpu::ScreenDecodeDone(avifgpu::Decoder::Gpu, NowMs() - t0, mpix);
                Describe(dec, dec->image, out);
                return true;
            }
            avifgpu::Unclaim();
        } else if (forced) {
            why = "the integrated GPU's AV1 decoder is unavailable (" + avifgpu::StatusText() + ")";
        }
        if (forced) {
            err = "AVIF: " + why;
            return false;
        }
    }

    const double tCpu = NowMs();
    r = avifDecoderNextImage(dec);
    if (r != AVIF_RESULT_OK) { err = std::string("AVIF: ") + avifResultToString(r); return false; }
    avifImage* img = dec->image;
    const PixelType type = img->depth > 8 ? PixelType::U16 : PixelType::U8;
    out.Allocate(img->width, img->height, img->alphaPlane ? 4 : 3, type, img->depth);
    r = ToRgba(img, dec->maxThreads, out);
    if (r != AVIF_RESULT_OK) { err = std::string("AVIF: ") + avifResultToString(r); return false; }
    if (screen) avifgpu::ScreenDecodeDone(avifgpu::Decoder::Cpu, NowMs() - tCpu, mpix);
    Describe(dec, img, out);
    out.decoder = "libavif + dav1d";
    out.decoderWhy = why;
    return true;
}

} // namespace deneb
