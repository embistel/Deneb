// AVIF via libavif + dav1d (8/10/12-bit, gray YUV400, irot/imir applied); image sequences (avis) play back
// through avifDecoderNextImage.
#include "codec/anim.h"
#include "codec/codec.h"

#include <avif/avif.h>

#include <algorithm>

namespace deneb {

namespace {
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
        avifRGBImage rgb;
        avifRGBImageSetDefaults(&rgb, img);
        rgb.format = AVIF_RGB_FORMAT_RGBA;
        rgb.depth = img->depth;
        rgb.maxThreads = dec_->maxThreads;
        rgb.pixels = out.pixels.data();
        rgb.rowBytes = uint32_t(out.RowBytes());
        r = avifImageYUVToRGB(img, &rgb);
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

bool DecodeAvif(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    avifDecoder* dec = avifDecoderCreate();
    if (!dec) { err = "AVIF: out of memory"; return false; }
    struct Guard { avifDecoder* d; ~Guard() { avifDecoderDestroy(d); } } guard{dec};
    dec->maxThreads = int(MaxThreads());
    dec->strictFlags = AVIF_STRICT_DISABLED;
    dec->ignoreExif = AVIF_TRUE;
    dec->ignoreXMP = AVIF_TRUE;
    avifResult r = avifDecoderSetIOMemory(dec, data, size);
    if (r == AVIF_RESULT_OK) r = avifDecoderParse(dec);
    if (r == AVIF_RESULT_OK) r = avifDecoderNextImage(dec);
    if (r != AVIF_RESULT_OK) { err = std::string("AVIF: ") + avifResultToString(r); return false; }
    avifImage* img = dec->image;
    const bool gray = img->yuvFormat == AVIF_PIXEL_FORMAT_YUV400;
    const bool alpha = img->alphaPlane != nullptr;
    avifRGBImage rgb;
    avifRGBImageSetDefaults(&rgb, img);
    rgb.format = AVIF_RGB_FORMAT_RGBA;
    rgb.depth = img->depth;  // keep 10/12-bit values as they are
    rgb.maxThreads = dec->maxThreads;
    r = avifRGBImageAllocatePixels(&rgb);
    if (r == AVIF_RESULT_OK) r = avifImageYUVToRGB(img, &rgb);
    if (r != AVIF_RESULT_OK) { avifRGBImageFreePixels(&rgb); err = std::string("AVIF: ") + avifResultToString(r); return false; }
    const PixelType type = img->depth > 8 ? PixelType::U16 : PixelType::U8;
    out.Allocate(img->width, img->height, alpha ? 4 : 3, type, img->depth);
    for (uint32_t y = 0; y < img->height; ++y) std::memcpy(out.Row(y), rgb.pixels + size_t(y) * rgb.rowBytes, out.RowBytes());
    avifRGBImageFreePixels(&rgb);
    if (gray) CollapseGrayRGB(out);
    ApplyAvifTransforms(img, out);
    // nclx colour (libavif already applied the matrix coefficients when converting to RGB).
    out.color.primaries = uint8_t(std::min<uint32_t>(img->colorPrimaries, 255));
    out.color.transfer = uint8_t(std::min<uint32_t>(img->transferCharacteristics, 255));
    out.color.matrix = uint8_t(std::min<uint32_t>(img->matrixCoefficients, 255));
    out.color.fullRange = img->yuvRange == AVIF_RANGE_FULL;
    if (img->clli.maxCLL) out.color.peakNits = float(img->clli.maxCLL);
    out.format = "AVIF";
    out.decoder = "libavif + dav1d";
    out.details = Format("%u-bit %s", img->depth, gray ? "YUV400" : img->yuvFormat == AVIF_PIXEL_FORMAT_YUV444 ? "YUV444"
                                                     : img->yuvFormat == AVIF_PIXEL_FORMAT_YUV422 ? "YUV422" : "YUV420");
    if (dec->imageCount > 1) {
        out.animated = true;
        out.frameCount = uint32_t(dec->imageCount);
        out.details += Format(", animated, %d frames", dec->imageCount);
    }
    return true;
}

} // namespace deneb
