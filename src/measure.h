#pragma once
// Measurements of an image's own samples (never the adjusted ones): the profile along a row or a column of the image
// as shown (L, K) and the statistics and histogram of a rectangle (N).
#include "image.h"

#include <cstdint>
#include <vector>

namespace deneb {

// Of the samples measured (a float that is not finite is left out): their count, smallest, largest, mean and
// standard deviation (of the samples themselves, divided by n).
struct SampleStats {
    uint64_t n = 0;
    double min = 0, max = 0, mean = 0, sd = 0;
};

// The stored channels a measurement reads (at most four).
struct MeasureChannels {
    uint32_t count = 0;
    uint32_t index[4] = {};
};

// The image's own pixel (x, y) that pixel (dx, dy) of the image as shown with orientation o is.
void ShownToPixel(const Image& img, int orientation, int dx, int dy, int& x, int& y);

// A row of the image as shown with orientation o (vertical: a column), from shown position `from` to `to`
// ([from, to), kept inside the image), averaged across the rows center - half .. center + half that the image has
// (vertical: those columns). The band is at most 1024 rows wide: the line and kMaxProfileHalf each side, 1023 in all,
// so a pass stays a few hundred megabytes even across a gigapixel image.
constexpr int kMaxProfileHalf = 511;
struct LineProfile {
    int from = 0, to = 0;                        // the positions measured
    int bandFrom = 0, bandTo = 0;                // the rows (columns) measured, [bandFrom, bandTo)
    std::vector<double> mean[4], lo[4], hi[4];   // a position each: the band's mean, smallest and largest sample
    SampleStats stats[4];                        // of every sample of the band
};
bool MeasureProfile(const Image& img, int orientation, bool vertical, int center, int half, int from, int to,
                    const MeasureChannels& ch, LineProfile& out);

// The spectrum of a profile: the discrete Fourier transform of each plane's mean along it, its n positions exactly
// (bin k: k cycles over the n positions, k / n a pixel), bins 0 .. n / 2. A position whose mean is not finite counts
// as the mean of the others. Amplitude in the image's units: a sinusoid of amplitude A reads A at its bin, bin 0 the
// mean; phase in radians, of the first position measured (from).
struct LineSpectrum {
    int n = 0;
    std::vector<double> amp[4], phase[4];
};
bool MeasureSpectrum(const LineProfile& p, uint32_t planes, LineSpectrum& out);

// A rectangle of the image (x0, y0, x1, y1 in its pixels): statistics and histogram. U8 and U16 have a bin a code
// value (256 or 65536 bins: bin v counts the samples that are v); F32 has kFloatBins bins from the smallest finite
// sample of the channels measured to the largest.
constexpr uint32_t kFloatBins = 4096;
struct RegionStats {
    SampleStats stats[4];
    std::vector<uint64_t> bins[4];
    double lo = 0, width = 1;  // bin k: samples from lo + k * width (the last bin takes the largest too)
};
bool MeasureRegion(const Image& img, const int rect[4], const MeasureChannels& ch, RegionStats& out);

} // namespace deneb
