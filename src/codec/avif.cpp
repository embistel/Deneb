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
#include "codec/gainmap.h"
#include "codec/yuv420.h"
#include "light.h"
#include "util.h"

#include <avif/avif.h>

#include <algorithm>
#include <cstring>

namespace deneb {

namespace {

// libyuv's constants libavif makes an 8-bit picture of img's matrix and range into RGBA with (codec/yuv420.h); null
// for the matrices it makes RGB of on its own path (chroma-derived ones among them, which come to the same constants
// there). k: those constants as numbers, for the GPU's pass.
const libyuv::YuvConstants* LibyuvConstants(const avifImage* img, avifgpu::Yuv* k = nullptr)
{
    return deneb::LibyuvConstants(uint32_t(img->matrixCoefficients), img->yuvRange == AVIF_RANGE_FULL, k);
}

// img's pixels into out (allocated for them: RGBA, of img's depth), as libavif makes them.
avifResult ToRgba(const avifImage* img, int threads, Image& out)
{
    if (img->depth == 8 && img->yuvFormat == AVIF_PIXEL_FORMAT_YUV420 && !img->alphaPlane) {
        if (const libyuv::YuvConstants* k = LibyuvConstants(img))
            return I420ToRgbaBands(img->yuvPlanes[AVIF_CHAN_Y], int(img->yuvRowBytes[AVIF_CHAN_Y]), img->yuvPlanes[AVIF_CHAN_U],
                                   int(img->yuvRowBytes[AVIF_CHAN_U]), img->yuvPlanes[AVIF_CHAN_V], int(img->yuvRowBytes[AVIF_CHAN_V]),
                                   img->width, img->height, k, out)
                       ? AVIF_RESULT_OK
                       : AVIF_RESULT_REFORMAT_FAILED;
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
    out.storedTurn = orient;
    if (img->transformFlags & AVIF_TRANSFORM_IMIR) {
        const int mirror = img->imir.axis == 0 ? 4 : 2;
        ApplyOrientation(out, mirror);
        out.storedTurn = ComposeOrientation(orient, mirror);
    }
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

void AvifLightTags(const uint8_t* data, size_t size, LightTags& tags)
{
    avifDecoder* dec = avifDecoderCreate();
    if (!dec) return;
    struct Guard { avifDecoder* d; ~Guard() { avifDecoderDestroy(d); } } guard{dec};
    dec->strictFlags = AVIF_STRICT_DISABLED;
    dec->ignoreExif = AVIF_TRUE;
    dec->ignoreXMP = AVIF_TRUE;
    dec->imageContentToDecode = AVIF_IMAGE_CONTENT_ALL;  // the gain map's metadata too (the parse decodes nothing)
    if (avifDecoderSetIOMemory(dec, data, size) != AVIF_RESULT_OK || avifDecoderParse(dec) != AVIF_RESULT_OK) return;
    const avifImage* img = dec->image;
    tags.maxCll = float(img->clli.maxCLL);
    tags.maxFall = float(img->clli.maxPALL);
    // The mastering display's box, which libavif hands on as it is (ISO/IEC 14496-12: as HEVC's SEI message).
    for (size_t i = 0; i < img->numProperties; ++i) {
        const avifImageItemProperty& p = img->properties[i];
        if (std::memcmp(p.boxtype, "mdcv", 4) || p.boxPayload.size < 24) continue;
        uint16_t v[8];
        for (int k = 0; k < 8; ++k) v[k] = ReadBE16(p.boxPayload.data + 2 * k);
        SetMastering(tags, v, v + 6, ReadBE32(p.boxPayload.data + 16), ReadBE32(p.boxPayload.data + 20));
    }
    if (const avifGainMap* g = img->gainMap) {
        const auto value = [](avifUnsignedFraction f) { return f.d ? float(double(f.n) / f.d) : 0.0f; };
        tags.gainMap = true;
        tags.gainBase = value(g->baseHdrHeadroom);
        tags.gainAlt = value(g->alternateHdrHeadroom);
        tags.gainFrom = "tmap item";
    }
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
    if (img->gainMap && dec->imageCount == 1) out.gainMap = 1;  // (a tmap item: applied after, codec/gainmap.h)
    if (dec->imageCount > 1) {
        out.animated = true;
        out.frameCount = uint32_t(dec->imageCount);
        out.details += Format(", animated, %d frames", dec->imageCount);
    }
}
} // namespace

bool AvifGainMap(const uint8_t* data, size_t size, Image& map, GainMapMeta& meta, std::string& err)
{
    avifDecoder* dec = avifDecoderCreate();
    if (!dec) { err = "out of memory"; return false; }
    struct Guard { avifDecoder* d; ~Guard() { avifDecoderDestroy(d); } } guard{dec};
    dec->maxThreads = int(MaxThreads());
    dec->strictFlags = AVIF_STRICT_DISABLED;
    dec->ignoreExif = AVIF_TRUE;
    dec->ignoreXMP = AVIF_TRUE;
    dec->imageContentToDecode = AVIF_IMAGE_CONTENT_GAIN_MAP;  // the map alone: the base is decoded already
    avifResult r = avifDecoderSetIOMemory(dec, data, size);
    if (r == AVIF_RESULT_OK) r = avifDecoderParse(dec);
    if (r == AVIF_RESULT_OK && !dec->image->gainMap) r = AVIF_RESULT_NO_CONTENT;
    if (r == AVIF_RESULT_OK) r = avifDecoderNextImage(dec);
    if (r != AVIF_RESULT_OK) { err = avifResultToString(r); return false; }
    const avifGainMap* gm = dec->image->gainMap;
    const avifImage* g = gm->image;
    if (!g || !g->yuvPlanes[AVIF_CHAN_Y]) { err = "no gain map pixels"; return false; }
    // RGB of its YUV as libavif's avifImageApplyGainMap makes it (a gray map: the same value in all three).
    avifRGBImage rgb;
    avifRGBImageSetDefaults(&rgb, g);
    rgb.format = AVIF_RGB_FORMAT_RGBA;
    rgb.depth = g->depth;
    rgb.maxThreads = dec->maxThreads;
    map.Allocate(g->width, g->height, 3, g->depth > 8 ? PixelType::U16 : PixelType::U8, g->depth);
    rgb.pixels = map.pixels.data();
    rgb.rowBytes = uint32_t(map.RowBytes());
    r = avifImageYUVToRGB(g, &rgb);
    if (r != AVIF_RESULT_OK) { err = avifResultToString(r); return false; }
    map.isGray = g->yuvFormat == AVIF_PIXEL_FORMAT_YUV400;
    ApplyAvifTransforms(dec->image, map);  // turned and mirrored as the base is
    auto frac = [](avifSignedFraction f) { return f.d ? float(double(f.n) / f.d) : 0.0f; };
    auto ufrac = [](avifUnsignedFraction f) { return f.d ? float(double(f.n) / f.d) : 0.0f; };
    for (int c = 0; c < 3; ++c) {
        meta.gainMin[c] = frac(gm->gainMapMin[c]);
        meta.gainMax[c] = frac(gm->gainMapMax[c]);
        meta.gamma[c] = ufrac(gm->gainMapGamma[c]);
        meta.baseOffset[c] = frac(gm->baseOffset[c]);
        meta.altOffset[c] = frac(gm->alternateOffset[c]);
    }
    meta.baseHeadroom = ufrac(gm->baseHdrHeadroom);
    meta.altHeadroom = ufrac(gm->alternateHdrHeadroom);
    meta.useBaseColorSpace = gm->useBaseColorSpace != 0;
    meta.altPrimaries = uint8_t(std::min<uint32_t>(gm->altColorPrimaries, 255));
    meta.from = "tmap item";
    return true;
}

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
