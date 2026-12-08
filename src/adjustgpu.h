#pragma once
// Brightness / contrast baked in for Save / Copy (adjust.h): on the GPU, from the image's own textures, and
// the .jph encoder that takes that result without a copy.
#include "adjust.h"
#include "renderer.h"

#include <string>

namespace deneb {

// A rectangle of an image with the adjustment baked in: on the GPU (planes), on the host (image), or both.
struct BakedImage {
    GpuPlanes planes;
    ImagePtr image;         // host pixels, read back on demand
    bool onGpu = false;
    double ms = 0;          // applying it
};

// Rectangle (x, y, w, h) of src with set baked in. src is a crop of the uncropped file at (cropX, cropY): 0 0
// and src's own size when it is not a crop. With renderer and gpu (src's textures) the compute shader does it,
// otherwise the CPU reference. False when there is nothing to adjust.
bool BakeAdjust(Renderer* renderer, GpuImage* gpu, const Image& src, const AdjustSet& set, int cropX, int cropY,
                uint32_t uncroppedWidth, uint32_t uncroppedHeight, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                BakedImage& out, std::string& err);

// The host pixels of a baked image (read back from the GPU the first time), carrying the metadata of `like`,
// the image it was baked from.
ImagePtr BakedHostImage(Renderer* renderer, BakedImage& baked, const Image& like, std::string& err);

// Lossless .jph of a baked image, taking the first of these that works: nvJPEG2000 straight from the GPU
// buffers (no pixel leaves the GPU), nvJPEG2000 from host pixels, OpenJPH on the host (no CUDA needed).
// via gets the path that was taken.
bool EncodeBakedJph(Renderer* renderer, BakedImage& baked, const Image& like, Buffer& out, std::string& err, std::string& via);

} // namespace deneb
