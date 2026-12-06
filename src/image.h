#pragma once
// Decoded image in its native precision. Pixels are tightly packed, top-down rows.
#include "util.h"

#include <cstdint>
#include <memory>
#include <string>

namespace deneb {

enum class PixelType : uint8_t { U8, U16, F32 };

inline size_t BytesPerSample(PixelType t) { return t == PixelType::U8 ? 1 : t == PixelType::U16 ? 2 : 4; }

struct Image {
    uint32_t width = 0, height = 0;
    uint32_t channels = 0;      // stored channels per pixel: 1, 2 or 4 (RGB is stored as RGBA)
    uint32_t srcChannels = 0;   // meaningful channels: 1 gray, 2 gray+alpha, 3 RGB, 4 RGBA
    PixelType type = PixelType::U8;
    uint32_t bitDepth = 8;      // significant bits of integer samples (e.g. 12 in a U16 container)
    bool isGray = false;        // single luminance channel (possibly + alpha)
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
    double readMs = 0, inflateMs = 0, decodeMs = 0, uploadMs = 0;
    uint64_t fileBytes = 0;
    bool animated = false;      // more frames follow (only frame 1 is decoded here; see codec/anim.h)
    uint32_t frameCount = 0;    // frames in the animation, 0 when not known from the header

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
void RefineBitDepth(Image& img);
// Collapses an RGB(A) image whose color channels are identical into gray(+alpha).
bool CollapseGrayRGB(Image& img);
// Marks an all-opaque alpha channel as absent (RGBA -> RGB, gray+alpha -> gray).
bool DropOpaqueAlpha(Image& img);
// EXIF-style orientation (1..8) applied in place.
void ApplyOrientation(Image& img, int orientation);
// Copies a sub-rectangle into a new image (same type).
ImagePtr CropImage(const Image& src, uint32_t x, uint32_t y, uint32_t w, uint32_t h);

} // namespace deneb
