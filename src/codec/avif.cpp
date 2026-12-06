// AVIF via libavif + dav1d (8/10/12-bit, gray YUV400, irot/imir applied).
#include "codec/codec.h"

#include <avif/avif.h>

#include <algorithm>

namespace deneb {

bool DecodeAvif(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    avifDecoder* dec = avifDecoderCreate();
    if (!dec) { err = "AVIF: out of memory"; return false; }
    struct Guard { avifDecoder* d; ~Guard() { avifDecoderDestroy(d); } } guard{dec};
    dec->maxThreads = int(HardwareThreads());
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
    // irot (counter-clockwise quarter turns) then imir.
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
    if (dec->imageCount > 1) out.details += Format(", %d frames (frame 1)", dec->imageCount);
    return true;
}

} // namespace deneb
