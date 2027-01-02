#pragma once

// A camera RAW's lens distortion, corrected as the camera corrects its own JPEG: from the correction the camera wrote
// into the file. Sony (ARW 0x7037), Fujifilm (RAF 0xF00B), Nikon Z (makernote 0x0053), Panasonic and Leica (RW2 and RWL
// 0x0119), Canon (CR3: 0x4015 in the CTMD track) and DNG (OpcodeList3 WarpRectilinear). Each was checked against the camera's JPEG of the same shot (to about a pixel; see raw.cpp).
//
// LensWarp says where each pixel of the corrected picture comes from in the sensor's picture. codec/raw.cpp applies it
// when a file is decoded: the Bayer mosaic is demosaiced, resampled and made a mosaic again (lens_gpu.cpp on the GPU,
// RemosaicLensCpu on the CPU), so everything downstream (the screen's demosaic, tiles, saving) sees a corrected mosaic.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace deneb {

struct Image;

// Entries of LensWarp::ratio.
constexpr int kLensTable = 512;

// Output position p (pixel centres at i + 0.5, in the sensor's visible area before the picture is turned upright) ->
// source position
//     src = c + d * s * Ratio(|d| * s / radius) + radius * T(d * s / radius),     d = p - c
// with Ratio sampled on [0, tableMax] (linear between entries, the last entry beyond) and T DNG's tangential terms.
struct LensWarp {
    float cx = 0.0f, cy = 0.0f;  // optical centre
    float radius = 1.0f;         // the model's unit of radius, pixels
    float scale = 1.0f;          // s: the magnification that makes the corrected picture fill the camera's frame
    float kt0 = 0.0f, kt1 = 0.0f;  // DNG WarpRectilinear tangential terms
    float tableMax = 1.0f;
    std::vector<float> ratio;    // kLensTable entries; empty: no correction
    const char* source = "";     // "Sony", "Fujifilm", "Nikon", "Panasonic", "Canon", "DNG"

    bool Empty() const { return ratio.empty(); }
    void Map(float px, float py, float& sx, float& sy) const;
    // The source rows [top, bottom) the Catmull-Rom taps of output rows [y0, y1) read, within the image.
    void SourceRows(uint32_t width, uint32_t height, uint32_t y0, uint32_t y1, uint32_t& top, uint32_t& bottom) const;
};

struct LensInput {
    const uint8_t* file = nullptr;  // the whole file
    size_t size = 0;
    const char* make = "";          // LibRaw's make
    uint32_t width = 0, height = 0;  // the sensor's visible area (what raw.cpp keeps)
    // The camera's own crop in that area (LibRaw's raw_inset_crops[0], less the margins); 0 x 0: none.
    int cropLeft = 0, cropTop = 0, cropWidth = 0, cropHeight = 0;
    const uint8_t* dngOpcodes3 = nullptr;  // DNG OpcodeList3 as stored (big-endian)
    uint32_t dngOpcodes3Size = 0;
};

// The correction the camera wrote into the file, if any (and not the identity). why: what was found, for the log.
bool ReadLensWarp(const LensInput& in, LensWarp& warp, std::string& why);

// A makernote in a CR3's timed metadata (the CTMD track's first sample; what a CR2's has beside its EXIF is in records 7
// to 9 there): the record's TIFF structure, to the file's end. False: none.
bool Cr3TimedMakernote(const uint8_t* file, size_t size, uint16_t record, const uint8_t*& tiff, size_t& bytes);

// Catmull-Rom weights of the four taps around a position f (0..1) past the second.
inline void CatmullRom(float f, float w[4])
{
    const float f2 = f * f, f3 = f2 * f;
    w[0] = 0.5f * (-f3 + 2.0f * f2 - f);
    w[1] = 0.5f * (3.0f * f3 - 5.0f * f2 + 2.0f);
    w[2] = 0.5f * (-3.0f * f3 + 4.0f * f2 + f);
    w[3] = 0.5f * (f3 - f2);
}

// An RGBA16 picture (X-Trans, or LibRaw's develop) warped on the CPU, in place: Catmull-Rom per pixel, the rows
// beyond the picture its edge's. false: cancelled.
bool WarpRgbLensCpu(const LensWarp& warp, Image& img, const std::atomic<bool>* cancel);

// The GPU side (lens_gpu.cpp), on the device X-Trans files are developed on. false: no GPU, too large, cancelled or
// failed (err says which): the caller then does it on the CPU.
// A RAW Bayer mosaic (Image::raw), in place.
bool RemosaicLensGpu(const LensWarp& warp, Image& img, const std::atomic<bool>* cancel, std::string& err);
// An RGBA16 picture (X-Trans, developed), in place.
bool WarpRgbLensGpu(const LensWarp& warp, Image& img, const std::atomic<bool>* cancel, std::string& err);

}  // namespace deneb
