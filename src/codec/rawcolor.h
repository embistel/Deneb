// A developed camera RAW's colour made to match the camera's own picture (its embedded JPEG): a 3x3 matrix on the
// linear values and one tone curve, fitted per picture on small areas of the two (raw.cpp samples them). What the
// camera's picture style, white balance and tone did is taken from that picture. The Bayer develop applies the matrix
// (RawBayer::camToSrgb) and the curve (RawBayer::tone) as it applies LibRaw's; the X-Trans develop where it puts
// LibRaw's curve on the developed picture.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace deneb {

// One small area of the picture in both.
struct ColorSample {
    float x[3];        // the RAW: linear, sRGB primaries (LibRaw's matrix), 1 = the white of LibRaw's tone curve
    float y[3];        // the camera's picture: its encoded values, 0..1
    bool fit = false;  // fitted on (true) or scored on (false)
};

struct CameraColor {
    float m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};  // linear -> linear, after LibRaw's matrix
    std::shared_ptr<const std::vector<uint16_t>> tone;  // 65536 entries, as RawBayer::tone
    // The scored samples' colour difference (CIE76) from the camera's picture, median and 90th percentile: with
    // LibRaw's curve, with the fit.
    double before = 0, before90 = 0, after = 0, after90 = 0;
    size_t fitted = 0, scored = 0;
};

// Fits on the samples marked fit and scores on the others. false (why says so) when there are too few, when the fit
// is degenerate, or when on the scored samples it is not clearly closer to the camera's picture than LibRaw's curve.
// limit: the linear 16-bit value that is x = 1 (the tone table's index for it).
bool FitCameraColor(const std::vector<ColorSample>& samples, int limit, CameraColor& out, std::string& why);

} // namespace deneb
