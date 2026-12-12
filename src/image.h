#pragma once
// Decoded image in its native precision. Pixels are tightly packed, top-down rows.
#include "util.h"

#include <cstdint>
#include <memory>
#include <string>

namespace deneb {

enum class PixelType : uint8_t { U8, U16, F32 };

inline size_t BytesPerSample(PixelType t) { return t == PixelType::U8 ? 1 : t == PixelType::U16 ? 2 : 4; }

// Colour encoding as CICP code points (ITU-T H.273), from nclx (AVIF/HEIF), cICP (PNG) or the JPEG XL colour
// encoding of the decoded pixels. Untagged images and sRGB/BT.709/Display P3 SDR images are drawn exactly as
// before (values go to the display unchanged); only PQ, HLG and BT.2020 images take the colour-managed path.
struct ColorInfo {
    enum : uint8_t {
        kBT709 = 1, kUnspecified = 2, kBT2020 = 9, kDciP3 = 11, kDisplayP3 = 12,  // primaries
        kLinear = 8, kSrgb = 13, kPQ = 16, kHLG = 18,                               // transfer
    };
    uint8_t primaries = kUnspecified;
    uint8_t transfer = kUnspecified;
    uint8_t matrix = kUnspecified;  // YCbCr matrix of the coded data (decoders already output RGB)
    bool fullRange = true;
    float peakNits = 0;             // signalled peak: MaxCLL, mastering display or JPEG XL intensity target (0 = none)

    bool IsHdr() const { return transfer == kPQ || transfer == kHLG; }
    // Primaries and transfer both given (CICP, as PNG cICP writes it): samples are fractions of the full range.
    bool Tagged() const { return primaries != 0 && primaries != kUnspecified && transfer != 0 && transfer != kUnspecified; }
    bool IsLinear() const { return transfer == kLinear; }
    // Drawn through the colour transform (tone mapping and/or gamut conversion) instead of as stored.
    bool Managed() const { return IsHdr() || primaries == kBT2020; }
};

struct Image {
    uint32_t width = 0, height = 0;
    uint32_t channels = 0;      // stored channels per pixel: 1, 2 or 4 (RGB is stored as RGBA)
    uint32_t srcChannels = 0;   // meaningful channels: 1 gray, 2 gray+alpha, 3 RGB, 4 RGBA
    PixelType type = PixelType::U8;
    uint32_t bitDepth = 8;      // significant bits of integer samples (e.g. 12 in a U16 container)
    bool isGray = false;        // single luminance channel (possibly + alpha)
    ColorInfo color;
    Buffer pixels;

    // Progressive preview: a reduced-resolution decode shown while the full image is decoding.
    uint32_t scale = 1;                 // 1 = full resolution, 2^k for a preview
    uint32_t fullWidth = 0, fullHeight = 0;
    bool IsPreview() const { return scale > 1; }
    uint32_t FullWidth() const { return scale > 1 ? fullWidth : width; }
    uint32_t FullHeight() const { return scale > 1 ? fullHeight : height; }

    // Descriptive metadata for the HUD.
    std::string format;         // "HTJ2K (JPH)", "PNG", ...
    std::string details;        // "lossless, 4 tiles", "palette (gray)", ...
    std::string decoder;        // "nvJPEG2000 (GPU)", "OpenJPH", ...
    std::string decoderWhy;     // why a JPEG 2000 the GPU could decode was decoded on the CPU (empty: it was not); debug info
    double readMs = 0, inflateMs = 0, decodeMs = 0, uploadMs = 0;
    uint64_t fileBytes = 0;
    bool animated = false;      // more frames follow (only frame 1 is decoded here; see codec/anim.h)
    uint32_t frameCount = 0;    // frames in the animation, 0 when not known from the header
    // The orientation tag of its file (EXIF-style 1..8: JPEG, PNG and WebP's EXIF, TIFF's own tag), already applied
    // to the pixels: 1 when it has none (or the decoder turns the pixels by other means, as HEIF does).
    int orientation = 1;
    uint32_t page = 0;          // multi-page file (TIFF): this page, 0-based
    uint32_t pageCount = 0;     // pages in the file (0 or 1: a single page)
    // A Bayer CFA frame: the pattern of its top left 2x2 cell as shown ("RGGB" ...; empty: none), and whether its
    // colours were made (debayered: RGB) or it is the raw frame (one channel, each sample of its site's colour).
    std::string cfa;
    bool debayered = false;
    // What the decoder made of it, for the info panel's Bayer line: "RGGB (BAYERPAT), debayered (bilinear)",
    // "no BAYERPAT, but looks like a Bayer frame ..." (empty: nothing to say).
    std::string bayerInfo;
    // The file's XMP packet as it was when it was read (xmp.h): in it, or in its sidecar (xmpSidecar); xmpRead
    // false when it was not looked for (an image not read from a file).
    std::string xmp;
    bool xmpRead = false, xmpSidecar = false;
    // A drawing with no pixels of its own (SVG): where it is transparent the window's background colour shows,
    // as a page would, not the checkerboard that stands for the transparency of a picture.
    bool alphaOnBackground = false;
    // The ICC profile of its file (empty: none), read with it: what its colours mean on screen (colorprofile.h).
    Buffer icc;

    // Per-channel statistics (native units), filled by ComputeStats.
    bool statsValid = false;
    float minV[4] = {0, 0, 0, 0}, maxV[4] = {0, 0, 0, 0};

    size_t PixelBytes() const { return size_t(channels) * BytesPerSample(type); }
    size_t RowBytes() const { return size_t(width) * PixelBytes(); }
    size_t TotalBytes() const { return RowBytes() * height; }
    uint8_t* Row(uint32_t y) { return pixels.data() + size_t(y) * RowBytes(); }
    const uint8_t* Row(uint32_t y) const { return pixels.data() + size_t(y) * RowBytes(); }

    // Allocates storage. srcCh in 1..4; RGB is padded to 4 channels.
    void Allocate(uint32_t w, uint32_t h, uint32_t srcCh, PixelType t, uint32_t bits);
    // Sample of channel c at (x, y) in native units (raw integer value or float).
    double Sample(uint32_t x, uint32_t y, uint32_t c) const;
    // Value that maps to full white when no window is applied.
    double NominalMax() const;
};

using ImagePtr = std::shared_ptr<Image>;

// Fills min/max per channel (multi-threaded).
void ComputeStats(Image& img);
// If a U16 image declares 16 bits but its data never exceed a smaller power of two (12-bit sensor
// data in a 16-bit container), narrows bitDepth so the default display is not nearly black.
// Images with a colour tag (CICP primaries and transfer, or PQ/HLG/linear/BT.2020) keep their bit depth (it defines
// the signal scale).
void RefineBitDepth(Image& img);
// The sample value the adjustments (curves, brightness / contrast, highlights / shadows) take as full white:
// NominalMax, but for float data that reaches 2 or more and no colour tag reads (raw sensor values, ADU, ...) the
// 2^n - 1 that holds its top, as an integer image of n bits would have it (1.0 there would leave every sample above
// it as it was). From the statistics, or from the pixels when there are none.
double AdjustMax(const Image& img);
// Collapses an RGB(A) image whose color channels are identical into gray(+alpha).
bool CollapseGrayRGB(Image& img);
// Marks an all-opaque alpha channel as absent (RGBA -> RGB, gray+alpha -> gray).
bool DropOpaqueAlpha(Image& img);
// EXIF-style orientation (1..8) applied in place.
void ApplyOrientation(Image& img, int orientation);
// A copy of src with the orientation applied (src is left as it is).
ImagePtr OrientedImage(const Image& src, int orientation);
// Orientation b applied to what orientation a shows, as one orientation:
// ApplyOrientation(img, ComposeOrientation(a, b)) is ApplyOrientation(ApplyOrientation(img, a), b).
int ComposeOrientation(int a, int b);
// The orientation that undoes o (ComposeOrientation(o, InverseOrientation(o)) is 1).
int InverseOrientation(int o);
// Orientations 5..8 turn the image a quarter: width and height trade places.
inline bool OrientationSwaps(int o) { return o >= 5 && o <= 8; }
// How orientation o maps the axes, as image.hlsl reads it: bit 0 the axes trade places, bit 1 the image's x runs
// the other way, bit 2 its y. Shown (dx, dy) -> image: swap first, then flip (see OrientedToImage).
uint32_t OrientationBits(int o);
// Points (continuous: (0, 0) the top-left corner of the top-left pixel) of a w x h image, and of that image shown
// with orientation o (h x w for 5..8). Each undoes the other.
void OrientedToImage(int o, double w, double h, double dx, double dy, double& x, double& y);
void ImageToOriented(int o, double w, double h, double x, double y, double& dx, double& dy);
// Copies a sub-rectangle into a new image (same type).
ImagePtr CropImage(const Image& src, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
// A copy of src resampled to w x h (same type and bit depth), Lanczos-3: sharp and without aliasing when it shrinks
// (every pixel under an output pixel counts). Colour is weighted by alpha, so what is transparent does not bleed.
// On every core; progress: the stage the caller started (bands of rows done); null when it was cancelled.
ImagePtr ResizeImage(const Image& src, uint32_t w, uint32_t h, Progress* progress = nullptr);

} // namespace deneb
