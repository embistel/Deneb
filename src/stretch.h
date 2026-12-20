#pragma once
// Auto stretch: the screen transfer function (STF) astronomy viewers show linear data with. The window starts a
// little below the sky background (median - 2.8 x MADN, a robust noise measure) and ends at the top of the range,
// and a midtones balance brings the background up to a quarter of full brightness. The data are not changed: the
// window and the midtones balance are display settings (ViewState::lo, hi, mid).
#include "adjust.h"
#include "image.h"

#include <cmath>

namespace deneb {

// The midtones transfer function: x (0..1) through the midtones balance m (0 < m < 1). MTF(0.5, x) = x; the inverse
// of MTF(m, .) is MTF(1 - m, .); and the balance that takes x to y is MTF(y, x).
inline double Mtf(double m, double x)
{
    if (!(x > 0)) return 0;  // and NaN
    if (x >= 1) return 1;
    return (m - 1) * x / ((2 * m - 1) * x - m);
}

// Robust statistics of the colour channels of an image (gray: one), NaN left out, in native units.
struct StretchStats {
    bool valid = false;
    uint32_t channels = 0;               // 1 or 3
    double median[3] = {}, madn[3] = {}; // MADN: 1.4826 x the median absolute deviation (the sd of normal noise)
    double base0 = 0, base1 = 1;         // the native range taken as 0..1: 0..full scale of an integer image, 0..1
                                         // of a float one, or its smallest..largest value when it goes outside 0..1
    double ms = 0;                       // how long it took
    bool gpu = false;                    // counted on the GPU (StretchFromCounts), not on the CPU
};

// Astronomy data (FITS): linear, usually dark, best looked at stretched; such files open in the auto stretch.
inline bool AstroImage(const Image& img) { return img.format.rfind("FITS", 0) == 0; }

// The channels the statistics are of: 1 (gray, gray + alpha) or 3 (R, G, B).
inline uint32_t StretchChannels(const Image& img) { return img.isGray || img.srcChannels <= 2 ? 1 : 3; }

// On the CPU, on all its threads. Integer images: every pixel, through a histogram (exact). Float: about a million
// pixels spread over the image. Pure black is left out as no data: 0, and a float channel's smallest value (unless
// that is all there is). Fills the image's min / max (ComputeStats) when they are not.
StretchStats MeasureStretch(Image& img);
// The same for an 8- or 16-bit image from the counts of its values (Renderer::CountValues: StretchChannels(img) x
// 256 or 65536 bins), which every pixel was counted in: the same numbers MeasureStretch gives. Not valid for a
// float image.
StretchStats StretchFromCounts(const Image& img, const uint32_t* counts);
// The same statistics (ms and gpu aside).
bool SameStretch(const StretchStats& a, const StretchStats& b);

// The display window (native units) and midtones balance of each colour channel. linked: one stretch for R, G and B
// (from the means of their statistics), keeping the colour balance of the data; unlinked: each its own, which
// neutralises a colour cast of the sky. stretched false: the image has no spread to stretch from (a flat image, a
// mask): its smallest..largest value, linearly.
struct Stretch {
    bool stretched = false;
    float lo[3] = {}, hi[3] = {}, mid[3] = {0.5f, 0.5f, 0.5f};
};
Stretch AutoStretch(const Image& img, const StretchStats& s, bool linked);

// Linear colour data (a FITS file's RGB, a debayered frame): a colour picture is not stretched (the stretch is a gray
// view's), so its auto colour (T), and how it opens, is the STF of each colour (unlinked) as its R, G and B curves
// (adjust.h: input and output 0..1 of the image's white, AdjustMax). Each starts at its colour's window's low end (the
// sky background, each colour's own, comes out grey) and follows the midtones transfer function through points
// spaced by doubling from an eighth of its balance, which the steep start needs; at most 12, at least 0.0002 apart (as
// the XMP keeps them, four places). The tone levels (H), after the curves, then work on values spread out.
bool LinearColorImage(const Image& img);
// img: what s was measured from (the whole picture, or a region cut from it); white: the whole picture's AdjustMax,
// the curves' 1. False when there is nothing to stretch (not three colours, no spread): out is left empty.
bool StfCurves(const Image& img, const StretchStats& s, double white, Curve out[3]);

} // namespace deneb
