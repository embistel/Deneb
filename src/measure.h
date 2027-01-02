#pragma once
// Measurements of an image's own samples (never the adjusted ones): the profile along a row or a column of the image
// as shown (L, K) and the statistics and histogram of a rectangle (N). And what the histograms share: the grid of pixels
// a large picture is counted on, and the scale they are drawn to.
#include "image.h"

#include <atomic>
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
    std::vector<uint64_t> full[4];  // F32: as many bins from 0 to the image's white (AdjustMax), what is past them in the end ones
};
// stop (null: none), set by another thread: given up soon after, false.
bool MeasureRegion(const Image& img, const int rect[4], const MeasureChannels& ch, RegionStats& out, const std::atomic<bool>* stop = nullptr);

// Every step-th pixel both ways of a rectangle of img, as an image of its own (a camera RAW's mosaic: its pixels as they are
// drawn): all of them (step 1) up to most, else as many as come to about that (kSparseRaw: a mosaic's while the view moves,
// each of its pixels is to be developed). Pixels as they are, not the means a thumbnail has (those draw the values
// together): their spread is the picture's. It keeps img's statistics, so that it is adjusted as img is (as
// CropForAdjust's). Null: an empty rectangle, or no pixels.
constexpr uint32_t kSparsePixels = 1u << 18, kSparseRaw = 1u << 16;
ImagePtr SparseImage(const Image& img, const int rect[4], uint32_t& step, uint32_t most = kSparsePixels);
// A copy of it to be adjusted, for the histogram of what comes out: integers in 16 bits, each code spread over its width, so
// that a stretch leaves no comb.
ImagePtr WidenedForAdjust(const Image& sparse);

// A histogram's columns as both panels scale them (N's, and the curves'): out, the columns smoothed a little (1 2 3 2 1),
// the comb of a stretched 8-bit image says nothing about where the values lie; returned, the tallest of them. ends: the
// first and the last column are black's and white's, where values are often piled up: left as they are, and out of the
// tallest (drawn, they are cut off at the top).
double HistogramScale(const std::vector<double>& in, bool firstEnd, bool lastEnd, std::vector<double>& out);

} // namespace deneb
