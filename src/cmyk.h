#pragma once
// CMYK pictures kept as their file has them. A CMYK JPEG or TIFF opens with its four inks: C, M, Y and K in the four
// samples of a pixel (Image::channels 4), each 0 for no ink up to the nominal maximum (255, 65535) for full ink, an
// Adobe JPEG's inverted samples turned round as it is read. Image::cmyk holds what they look like: a table from the
// file's CMYK profile into sRGB, made by lcms2 (relative colorimetric with black point compensation, as the image's
// colours are drawn otherwise); a file with no CMYK profile is taken as Windows' RSWOP.icm (Recommended SWOP, beside
// every Windows), and without that by the plain formula (1 - C)(1 - K).
// The image looks like RGB to the rest of Deneb (srcChannels 3, isGray false), as a camera RAW's mosaic does: it is
// turned into RGB where it is drawn (image.hlsl through the table on the GPU, gdiview.cpp's first frame) and where
// RGB is needed (saving to an RGB format, copying, thumbnails): consumers that read Image::pixels as RGB check
// IsCmyk() and call CmykToRgbImage(). Saving to TIFF keeps the inks and the profile.
#include "util.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace deneb {

struct Image;

class CmykTable {
public:
    static constexpr uint32_t kNodes = 17;  // per ink: node i stands for i / 16 (lcms2's own grid for four inputs)
    // The table of a CMYK profile (icc: the file's; empty, or not a CMYK device profile lcms2 takes: Windows'
    // RSWOP.icm, else the formula). Made once a profile (kept for later files of it); never null.
    static std::shared_ptr<const CmykTable> For(const uint8_t* icc, size_t size);
    // Inks 0..1 (C, M, Y, K) -> sRGB-encoded 0..1: tetrahedral in C, M, Y between two K slices, then linear in K (as
    // lcms2 interpolates a table of four inputs). Thread-safe.
    void Apply(const float ink[4], float rgb[3]) const;
    // For the GPU: kNodes^4 RGBA 32-bit floats (alpha 1), C fastest, then M, Y, K: a Texture3D of kNodes x kNodes x
    // kNodes^2 texels (z = K * kNodes + Y). image.hlsl interpolates it as Apply does.
    const std::vector<float>& Texels() const { return tex_; }
    std::wstring name;  // the profile's description ("U.S. Web Coated (SWOP) v2"), "(1 - C)(1 - K)" for the formula
    std::wstring from;  // "ICC profile", "assumed" (RSWOP.icm, the file has none it could use), "formula"
    std::string key;    // its identity: "icc <hash>", "formula"
    double buildMs = 0; // time lcms2 took to make it
private:
    std::vector<float> tex_;
};

// Samples stored inverted (an Adobe CMYK JPEG's: 0 full ink) turned to ink, in place: each of the four of an 8- or
// 16-bit image becomes max - v (max: NominalMax).
void InvertCmykSamples(Image& img);
// The colour of one pixel of a CMYK image, sRGB-encoded 0..1.
void CmykPixelRgb(const Image& img, uint32_t x, uint32_t y, float rgb[3]);
// The ink of one sample in percent (0..100) of the image's nominal maximum.
double CmykPercent(const Image& img, double sample);
// A CMYK image as it looks: RGB of the same size, 8-bit (16-bit from 16-bit inks), sRGB, no profile; its other fields
// (format, orientation, statistics aside) copied. The rows over the worker threads. Null when img is not CMYK.
std::shared_ptr<Image> CmykToRgbImage(const Image& img);
// What the info panel says of it: "U.S. Web Coated (SWOP) v2 (ICC profile)", "RSWOP (assumed)".
std::wstring CmykDescription(const Image& img);

} // namespace deneb
