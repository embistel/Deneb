#pragma once
// Non-destructive curves, levels (the black, mid and white handles of L, with shadows, midtone contrast and
// highlights), tone (brightness / contrast) and colour (R G B balance, hue / saturation). The pixels are never touched
// while adjusting: each file keeps an AdjustSet (curves, a base adjustment plus ordered region adjustments) and the
// image shader applies it while drawing. Saving bakes it in once, with the compute shader (GPU) or, without one, the
// CPU reference in adjust.cpp.
#include "image.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace deneb {

// The levels' places are kept in these units of the image's white (AdjustMax): 10000 is 1.0.
constexpr int kLevelsUnit = 10000;
constexpr int kLevelsGap = 200;        // black and white keep at least 0.02 apart
constexpr int kLevelsMaxWhite = 40000; // the white point's furthest, past 1.0 when the image has values there (headroom)
constexpr int kMidMin = 80, kMidMax = 920;  // the mid handle's place between black and white, in thousandths
constexpr int kBalanceMin = -200, kBalanceMax = 300;  // R G B as far as a colour temperature takes them (by hand: -100..100)

struct Adjust {
    int brightness = 0;   // -100..100 (B: the pad's Y axis)
    int contrast = 0;     // -100..100 (B: X axis), a straight line turned about the pivot
    int pivot = 0;        // the contrast's pivot, 1/10000 of white (1..9999: the median when it was set); 0: 0.5
    // L, the levels strip: three handles, two values each (across, up).
    int black = 0;        // black point bp, 1/10000 of white: 0 .. white - kLevelsGap
    int shadow = 0;       // -100..100: the black handle's height, the shadows lifted or sunk
    int mid = 500;        // the mid handle's place from black to white r, thousandths (kMidMin..kMidMax): the gamma
    int midContrast = 0;  // -100..100: the mid handle's height, an S curve of the midtones (black and white stay)
    int white = kLevelsUnit;  // white point wp, 1/10000 of white: black + kLevelsGap .. kLevelsMaxWhite; the exposure too
    int highlight = 0;    // -100..100: the white handle's height, the highlights lifted or sunk
    int red = 0, green = 0, blue = 0;  // -100..100 (J: a point in the colour circle gives three that add up to 0),
                                       // further for a low colour temperature (SetWhiteBalance)
    int hue = 0;          // -180..180 degrees (J: the ring turned, clockwise from the top; +120: red -> green)
    int saturation = 0;   // -100..100 (J: the size of the circle in the ring, half its radius at 0)
    bool HasTone() const { return brightness != 0 || contrast != 0; }
    bool HasLevels() const
    {
        return black != 0 || white != kLevelsUnit || mid != 500 || midContrast != 0 || shadow != 0 || highlight != 0;
    }
    bool HasColor() const { return red != 0 || green != 0 || blue != 0 || hue != 0 || saturation != 0; }
    bool IsIdentity() const { return !HasTone() && !HasLevels() && !HasColor(); }
    bool SameLevels(const Adjust& o) const
    {
        return black == o.black && white == o.white && mid == o.mid && midContrast == o.midContrast && shadow == o.shadow &&
               highlight == o.highlight;
    }
    void ClearLevels()
    {
        black = shadow = midContrast = highlight = 0;
        mid = 500;
        white = kLevelsUnit;
    }
    bool operator==(const Adjust&) const = default;
};

// The levels of one value x (the image's units: 0..1 black to white, beyond 1 in its headroom), in double:
//   1. black / white:  x1 = clamp((x - bp) / (wp - bp), 0, 1)       (wp is the exposure: 1 / wp times every value)
//   2. gamma:          x2 = x1 ^ e,  e = ln 0.5 / ln r               (the mid handle's place r comes out at 0.5)
//   3. midtone S:      k = 2 ^ (1.5 mc);  x3 = x2 < 0.5 ? 0.5 (2 x2)^k : 1 - 0.5 (2 (1 - x2))^k
//   4. shadows / highlights: x4 = clamp(x3 + 0.3 sh ws + 0.3 hl wh, 0, 1),  ws = x3 (1 - x3)^3 / 0.1055 (top at 0.25),
//      wh = x3^3 (1 - x3) / 0.1055 (top at 0.75)
// It rises everywhere (the clamps take the dips a strong negative shadow or positive highlight make at the ends).
double LevelsValue(double x, const Adjust& a);
// The gamma the mid handle makes (as Photoshop's levels show it: 2 brightens, ln r / ln 0.5) and back.
double LevelsGamma(int mid);
int MidOfGamma(double gamma);
// The white point as an exposure in EV: k log2(1 / wp), k 2.2 for an image stored with a gamma (sRGB and most), 1 for
// one in linear light. And the white point of an exposure.
double LevelsEv(int white, bool linear);
int WhiteOfEv(double ev, bool linear);
// The exposure: a's black and white are a0's scaled about 0 so that the white point is wp (1.0 its white), kept in reach
// (white up to top, or where a0 has it already; black and white kLevelsGap apart). The mid, a place between them, follows.
void Expose(Adjust& a, const Adjust& a0, double wp, int top);
// The adjustments of earlier versions as levels: the exposure (EV, through linear light) and gamma of the X square, and
// the highlights / shadows of the H square (applied after the tone then, -100..100 each).
void LevelsFromExposure(Adjust& a, int exposure, int gamma);
void LevelsFromLight(Adjust& a, int highlights, int shadows);
// The values above 1.0 an image has (float data: an HDR file, linear light): its brightest colour sample over its white
// (AdjustMax), at least 1, at most kLevelsMaxWhite (1: none, every integer image). From its statistics (1 without them).
double AdjustHeadroom(const Image& img);
// The colour temperature of earlier versions (and of --temperature): as the R G B balance, warm up.
inline void SetTemperature(Adjust& a, int t)
{
    a.red = t;
    a.green = int(t >= 0 ? (2 * t + 7) / 15 : -((-2 * t + 7) / 15));  // 2/15 of it: the old warm gains
    a.blue = -t;
}

// The white balance. It is no value of its own: it is the R G B balance, read as the light the picture was taken in, the
// gains being those that make that light the white the picture has now (D65, about 6500 K: no gains). So a temperature sets
// R, G and B together, and R G B moved by hand have a temperature. mired: 1e6 / K, the steps the eye sees as even; a higher
// temperature makes the picture warmer. tint: across it, 1/3000 of the CIE 1960 uv plane as raw converters count it,
// magenta up. The gains act on the values as they are stored: their 2.2th power in linear light, or the gains themselves
// for an image in linear light.
struct WhiteBalance {
    double mired = 0, tint = 0;
};
constexpr int kNeutralKelvin = 6500, kKelvinMin = 2500, kKelvinMax = 50000;
WhiteBalance WhiteBalanceOf(const Adjust& a, bool linear);
double MiredOf(int kelvin);  // 1e6 / K, at 6500 that of no gains
// How the temperatures read in K. R G B say how the light is changed from the one the camera balanced its picture for, and
// where the file records that one (asShot), no change reads as it and the others as as many mireds from it: as a raw
// converter's slider starts at the camera's number. Without it no change is 6500 K. The gains are the same either way.
struct KelvinScale {
    int asShot = 0;  // K; 0: not known
    int Neutral() const { return asShot ? asShot : kNeutralKelvin; }
    int Min() const;  // what 2500 K and 50000 K come to from there (never past 50000)
    int Max() const;
    double Mired(int kelvin) const;  // the WhiteBalance's for a number
    // The number for it: on the grid its steps go by (50 K, above 7000 K 100 and so on) when it is as near to it as whole
    // R G B come, else to 10 K. And the grid's value n steps on.
    int Shown(double mired) const;
    int Step(int kelvin, int n) const;
};
constexpr int kAsShotMin = 1500, kAsShotMax = 25000;  // (what is taken for a light a camera balances for)
// The temperature of a light's CIE XYZ and its distance from daylight's line, as WhiteBalance counts them.
WhiteBalance LightOfXyz(const double xyz[3]);
// The R G B that make it, adding up to 0, not rounded (the line of the temperatures in the colour circle); false: out of
// reach.
bool BalanceOf(WhiteBalance wb, bool linear, double rgb[3]);
// The nearest whole R G B for it (their common factor, which changes nothing, stays about where it is); a temperature out
// of their reach stops at the last they can make. 6500 K without tint: R G B 0.
void SetWhiteBalance(Adjust& a, WhiteBalance wb, bool linear);

// A curve (C key): input 0..1 -> output 0..1 through its points, sorted by x (strictly increasing), joined by a
// monotone cubic (no overshoot between points). Left of the first point the output is the first point's y, right
// of the last the last's. No points: the identity. Otherwise there are at least two: the ends, which move but
// never go.
struct CurvePoint {
    float x = 0, y = 0;
    bool operator==(const CurvePoint&) const = default;
};
constexpr size_t kMaxCurvePoints = 16;
struct Curve {
    std::vector<CurvePoint> points;
    bool Empty() const { return points.empty(); }
    bool IsIdentity() const;     // empty, or the ends at (0,0) and (1,1) and every point on the diagonal
    double At(double x) const;   // the output for input x (0..1)
    bool operator==(const Curve&) const = default;
};
// The curves of the image or of a region: [0] the master curve (all of RGB, or the gray image), [1..3] red, green,
// blue (RGB images; a channel's own curve comes first, the master after it). A CMYK picture's are of the light its
// inks leave (cmyk.h): [1..3] C, M, Y, and [4] K's own (CMYK only: other pictures leave it out, even when the quick
// colour or an XMP brings one).
enum : uint32_t { kCurveMaster = 0, kCurveRed, kCurveGreen, kCurveBlue, kCurveK, kCurveCount };
// withK false: K's curve does not count (a picture that is not CMYK).
inline bool HasCurves(const Curve c[kCurveCount], bool withK = true)
{
    return !c[0].Empty() || !c[1].Empty() || !c[2].Empty() || !c[3].Empty() || (withK && !c[kCurveK].Empty());
}

// One adjusted region, normalised to the uncropped image (0..1, half-open): it stays right through a crop, an
// undo crop and the preview -> full resolution switch. Inside it, its own adjustment and curves stand instead of
// the image's (a region starts as a copy of them, so nothing jumps when it is made).
struct RoiAdjust {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    Adjust adj;
    Curve curves[kCurveCount];
    bool IsIdentity() const { return adj.IsIdentity() && !HasCurves(curves); }
    bool operator==(const RoiAdjust&) const = default;
};

constexpr uint32_t kMaxRoiAdjust = 16;

struct AdjustSet {
    Adjust base;                  // the whole image
    std::vector<RoiAdjust> rois;  // later entries win where they overlap; an identity entry clears its region
    Curve curves[kCurveCount];    // of the whole image, before levels, tone and colour
    bool HasCurve() const { return HasCurves(curves); }  // the whole image's
    // The image or a region has curves, or levels (both are in the curve table).
    bool NeedsCurveTable() const;
    bool Empty() const { return base.IsIdentity() && rois.empty() && !HasCurve(); }
    bool operator==(const AdjustSet&) const = default;
};

// The curves as tables for the shaders and the CPU reference, one block for the image's curves and one for each
// region that has its own (AdjustConstants says which block where). In a block, entry i is input i / kCurveSteps
// times the domain (exact in float32 when the domain is 1, as it is but for an image with headroom under levels):
// x the gray image's (master) curve, y z w those of R G B (each channel's curve, then the master; a gray image has
// the master in all four; a CMYK picture's x is K's: K's own curve, then the master), each then through the levels
// (LevelsValue) of the adjustment the block is of. Past 1 a
// curve goes on at its end's height plus the excess. Between entries the output is interpolated linearly, as
// CurveAt() does it.
constexpr uint32_t kCurveSteps = 1024;
constexpr uint32_t kCurveBlocks = 1 + kMaxRoiAdjust;
using CurveBlock = float[kCurveSteps + 1][4];
struct CurveTable {
    uint32_t blocks = 0;  // in use, from the first
    CurveBlock v[kCurveBlocks];
};
void FillCurveBlock(CurveBlock& block, const Curve curves[kCurveCount], const Adjust& levels, bool rgb, double domain = 1.0,
                    bool cmyk = false);
// The domain of the blocks of set on img: AdjustHeadroom when the image or a region has levels, else 1.
double CurveDomain(const AdjustSet& set, const Image& img);
// v (sample / nominal) through column c of a block of that domain: t = clamp(v * invDomain, 0, 1), f = t *
// kCurveSteps, i = min(int(f), kCurveSteps - 1), y = a + (b - a) * (f - i) with a, b entries i and i + 1; a float
// sample beyond the domain keeps its distance from the end (y + (v - t * domain)). float32, no fused multiply-add,
// the same in adjust.hlsl.
float CurveAt(float v, const CurveBlock& block, uint32_t c, float domain = 1.0f, float invDomain = 1.0f);

// The whole image's adjustment as one tone curve per channel: what a value x of R, G or B (0..1) becomes through
// every step that acts on that channel alone (its curve and the master curve, the levels, tone, the R G B balance),
// hue and saturation left out (the Camera Raw settings in the XMP give the saturation its own).
// out[c]: steps + 1 values at x = i / steps, not clamped.
void ChannelTones(const AdjustSet& set, uint32_t steps, std::vector<double> out[3]);
// One value x of channel c (0 R, 1 G, 2 B; a gray image (rgb false): its master curve in all three) through the curves
// (kCurveCount of them, null: none), the levels and the tone of a, in double: what the shaders give, before the colour
// matrix and the clamp. x past 1 goes through a curve's end as the table takes it. Made once for many values (the
// levels strip's histograms, the contrast's median).
class ToneMap {
public:
    ToneMap(const Adjust& a, const Curve* curves, bool rgb);
    ~ToneMap();
    double Curved(uint32_t c, double x) const;   // through the curves
    double Leveled(uint32_t c, double x) const;  // and the levels
    double Out(uint32_t c, double x) const;      // and the tone (brightness / contrast)
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// "x,y;x,y;...": a curve's points, 0..1, in any order (ends included). False when malformed.
bool ParseCurve(const std::wstring& text, Curve& out);
// "x0,y0,x1,y1:m|r|g|b|k:x,y;x,y;...": a curve of a pixel rectangle of a w x h image (m: the master curve; k: K's). The
// region (rectangle and identity adjustment) in out, the curve in out.curves[channel]. False when malformed.
bool ParseRoiCurve(const std::wstring& text, uint32_t w, uint32_t h, RoiAdjust& out, uint32_t& channel);

// The histogram under the curve on the CPU (no GPU): what Renderer::Histogram gives, from the same sparse grid.
// rect: x0, y0, x1, y1 (pixels of img, half-open) to count only those, null for all of img. 256 bins a plane: gray
// one, RGB three, CMYK four (the light C, M, Y and K leave; the GPU does not count those).
constexpr uint32_t kHistogramBins = 1024;
void SampleHistogram(const Image& img, const int* rect, uint32_t bins[kHistogramBins]);
// The samples of the levels strip, from the same sparse grid: each colour sample's value over the image's white
// (0..1, past 1 in its headroom; not finite: 0), plane by plane (planes 3 for RGB, 1 gray). For its histograms, its
// percentiles (the Auto button) and the median the contrast turns about.
struct ToneSamples {
    std::vector<float> v[3];
    uint32_t planes = 0;
    float most = 0;  // the largest
    bool Empty() const { return planes == 0 || v[0].empty(); }
};
void SampleTones(const Image& img, const int* rect, ToneSamples& out);
// The black and white points that leave the darkest and lightest `clip` part of the samples (0.001: 0.1%) beyond
// them, all planes together, in kLevelsUnit units; false when the samples are all but flat.
bool AutoLevels(const ToneSamples& s, double clip, int& black, int& white);
// The Auto WB button of the colours (J): the light the picture looks to have been taken in, for SetWhiteBalance, from its
// samples as `tones` (the curves, the levels and the tone, which come before the colours) leaves them. The bright samples
// that are all but gray under some light say which light it was: looked for from no change and from the light of the
// "shades of gray" (the 6-norm mean of the samples; Finlayson and Trezzi, 2004), each time among samples nearer to gray
// under the light found so far. share: the part of the picture's light that is gray under it, 0..1. Below kGrayShare the
// picture has little to go by (leaves, a painted wall), and only that part of the way is gone, less still across to green
// or magenta, where few lights are. False: nothing to go by (all but black, clipped, or a gray image).
constexpr double kGrayShare = 0.4;
bool AutoWhiteBalance(const ToneSamples& s, const ToneMap& tones, bool linear, WhiteBalance& wb, double& share);

// Auto colour (T), as the usual "find dark & light colours, snap neutral midtones": per RGB channel a curve from the
// mean colour of the darkest 0.1% of the samples (black) to that of the lightest 0.1% (white), through the near-neutral
// midtones brought together on gray, so a colour cast goes; of a gray image the master curve alone (auto contrast).
// RGB: the tone part (the luma of those two colours to black and white) is the master curve, the colour part the
// channel curves under it, so C in the composite view shows and edits the auto curve. From img's own samples on the grid SampleHistogram takes (rect: x0, y0, x1,
// y1, pixels of img, half-open; null: all of it). out: all four curves, empty where nothing would change (within
// a code). False when nothing would change at all.
bool AutoCurves(const Image& img, const int* rect, Curve out[kCurveCount]);

// ---- the adjustment itself:
//   0. curves, then levels (when there are any): v = sample / nominal;  v = CurveAt(v)   (each RGB channel through
//      its column of the table, which holds both)
//   1. tone:  c = (v - 0.5) * gain + 0.5 + b    (gain = 1 + contrast / 100, b = brightness / 200 + (p - 0.5)(1 - gain):
//      the contrast turns about its pivot p, the image's median as the levels left it when it was set)
//   2. (shadows and highlights were applied here, after the tone, until 1.8: the levels have them now)
//   3. colour (when hasColor, RGB only):  (r, g, b) = M (r, g, b), row by row:  r' = (m00 * r + m01 * g) + m02 * b
//      M = saturation * hue * R G B gains, made in double (MakeColorMatrix):
//        gains (J):       1 + 0.30 * value / 100 a channel (kBalanceMin..kBalanceMax), divided by their Rec.709 luma (gray keeps its level)
//        hue (J):         the luma-keeping hue rotation of SVG / CSS (feColorMatrix hueRotate) by the hue in degrees
//        saturation (J):  luma + (c - luma) * (1 + S / 100)
//   4. integer quantise:  floor(clamp(c, 0, 1) * nominal + 0.5);  float:  c * nominal (AdjustMax, image.h)
// Every step is rounded float32 with no fused multiply-add, so the CPU reference, the image shader and the compute
// shader (all fed from AdjustConstants) give the same bits.
struct AdjustParams {
    float gain = 1.0f, b = 0.0f;
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // colour matrix, by rows
    bool hasColor = false;
    AdjustParams() = default;
    explicit AdjustParams(const Adjust& a);
};
void MakeColorMatrix(const Adjust& a, float m[9]);  // identity when a has no colour

// Constant buffer b1 of image.hlsl and adjust_cs.hlsl (same layout). Rectangles are displayed-image pixels.
struct alignas(16) AdjustConstants {
    float nominal = 1.0f;         // AdjustMax (image.h): the sample value that maps to full white
    float invNominal = 1.0f;      // 1 / nominal
    uint32_t roiCount = 0;        // entries of rect / tone / color in use
    uint32_t integer = 1;         // 1: integer samples, rounded back to codes and clamped to 0..nominal
    float baseTone[4] = {1.0f, 0.0f, 0.0f, 0.0f};  // the image's: gain, b (z, w unused)
    // The image's colour matrix by rows; in the fourth column 0 (unused), hasColor, and active (nonzero: there is
    // something to adjust; the shader skips the math otherwise).
    float baseColor[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    float curve = 0.0f;           // the image's curve block + 1 (0: none); the blocks are in their own buffer, t10
    float curveBlocks = 0.0f;     // blocks in use: nonzero, the curve table must be bound
    float curveDomain = 1.0f;     // the blocks' input from 0 to this (CurveDomain), and 1 / it
    float invCurveDomain = 1.0f;
    float rect[kMaxRoiAdjust][4];      // x0, y0, x1, y1, half-open
    float tone[kMaxRoiAdjust][4];      // gain, b (z, w unused)
    float color[kMaxRoiAdjust][3][4];  // the colour matrix by rows; 0 (unused), hasColor, the curve block + 1 (0: none)
    float& Active() { return baseColor[2][3]; }
};
static_assert(sizeof(AdjustConstants) == 96 + 80 * kMaxRoiAdjust, "constant buffer layout must match adjust.hlsl");

// One sample (native units) through the tone; the CPU twin of AdjustValue() in adjust.hlsl. With curve, through that
// column of the curve block (of that domain) first.
float AdjustValue(float sample, const AdjustParams& p, float invNominal, float nominal, bool integer,
                  const CurveBlock* curve = nullptr, uint32_t column = 0, float domain = 1.0f, float invDomain = 1.0f);
// One RGB pixel (native units) through tone and colour; the CPU twin of AdjustColor() in adjust.hlsl. With curve,
// through its R G B columns first.
void AdjustRgb(float& r, float& g, float& b, const AdjustParams& p, float invNominal, float nominal, bool integer,
               const CurveBlock* curve = nullptr, float domain = 1.0f, float invDomain = 1.0f);

// Fills c for the image img as it is shown: a rectangle of the uncropped file that the regions are normalised
// to, starting at (cropX, cropY): 0 0 when it is not a crop. A reduced preview shows the same part, smaller.
// Returns 0 when there is nothing to adjust, else the bytes to upload. When the image or a visible region has
// curves, they get a block each (c.curve, c.color[i][2][3], c.curveBlocks) and, with table, the blocks are filled (the
// shaders read them from their own buffer). The blocks follow from set, img and the crop alone: a table filled
// for the same three still holds.
size_t FillAdjustConstants(AdjustConstants& c, const AdjustSet& set, const Image& img, uint32_t uncroppedWidth,
                           uint32_t uncroppedHeight, int cropX = 0, int cropY = 0, CurveTable* table = nullptr);

// The region as pixels of img as it is shown (x0, y0, x1, y1: half-open, clipped to what is visible). False
// when nothing of it is visible. Same arithmetic as FillAdjustConstants, so the outlines match the shader.
bool RoiPixelRect(const RoiAdjust& r, const Image& img, uint32_t uncroppedWidth, uint32_t uncroppedHeight, int cropX, int cropY,
                  int out[4]);

// The region adjustments as displayed-image pixel rectangles (those with a visible part, in order).
struct AdjustPixelRect {
    int x0, y0, x1, y1;  // half-open
    Adjust adj;
    const Curve* curves;  // the region's (kCurveCount), in the set
};
std::vector<AdjustPixelRect> AdjustPixelRects(const AdjustSet& set, const Image& img, uint32_t uncroppedWidth,
                                              uint32_t uncroppedHeight, int cropX, int cropY);

// Undo / redo of whole AdjustSets: one step per gesture or command.
class AdjustHistory {
public:
    void Record(const AdjustSet& before, const AdjustSet& after);
    bool Undo(AdjustSet& set);
    bool Redo(AdjustSet& set);
    bool TakeBack(AdjustSet& set);  // the last step undone and forgotten: no redo of it
    void Clear() { undo_.clear(); redo_.clear(); }
    bool CanUndo() const { return !undo_.empty(); }
    bool CanRedo() const { return !redo_.empty(); }
    const AdjustSet* Last() const { return undo_.empty() ? nullptr : &undo_.back(); }  // what Undo goes back to
private:
    std::deque<AdjustSet> undo_, redo_;
};

// Applies set to img in place on the CPU (AVX2, the rows split over the worker threads): bit for bit what the
// compute shader gives, which `deneb-cli adjust --cpu` and the NumPy check of verify.py rely on. (cropX, cropY)
// is where img starts in the uncropped image the regions are normalised to (0 0, and img's own size, when it is
// not a crop).
void ApplyAdjust(Image& img, const AdjustSet& set, int cropX = 0, int cropY = 0, uint32_t uncroppedWidth = 0,
                 uint32_t uncroppedHeight = 0);

std::wstring SignedText(int v);                // "+12", "-5", "0"
// What is set, by tool: "B+12 C-5", "Lv 0.02-0.85 γ1.32 Sh+15 Mc+20 Hi-10", "RGB +10 -5 -5", "Hue+30 Sat-10" (one
// space apart; none: "B0 C0"). cmyk: the balance as the inks it gives, "CMY -10 +5 +5" (red up is cyan down).
std::wstring AdjustText(const Adjust& a, bool cmyk = false);
std::wstring LevelsText(const Adjust& a);  // the levels' part: "Lv 0.02-0.85 γ1.32 Sh+15 Mc+20 Hi-10"
std::wstring PointText(int v);             // a black or white point: "0.02", "1", "1.375" (at most 4 places)
// "Curve", "Curve (R B)": the curves there are (channels in brackets; cmyk: C M Y), "" none
std::wstring CurveText(const Curve curves[kCurveCount], bool cmyk = false);
std::wstring RoiAdjustText(const RoiAdjust& r, bool cmyk = false);  // "B+12 C-5", "Curve", "B+12 C-5 Curve (R)"
// Values of the tools in order, comma separated: "B,C,R,G,B,HUE,SAT" or, with levels or a contrast pivot,
// "B,C,R,G,B,HUE,SAT,PIVOT,BLACK,SHADOW,MID,MC,WHITE,HL" (AdjustIni writes them so). Earlier versions' forms are taken
// and their light, exposure and gamma made levels: "B,C", "B,C,HI,SH,R,G,B,HUE,SAT", "B,C,HI,SH,R,G,B,HUE,SAT,EX,GA"
// (EX, GA as the X square had them), "B,C,S,T" (saturation and colour temperature). False when malformed.
bool ParseAdjust(const std::wstring& text, Adjust& out);
std::wstring AdjustCsv(const Adjust& a);  // as ParseAdjust takes it, the short form when it will do
// "x0,y0,x1,y1:" and the values as ParseAdjust takes them: a pixel rectangle of a w x h image. False when malformed.
bool ParseRoiAdjust(const std::wstring& text, uint32_t w, uint32_t h, RoiAdjust& out);

} // namespace deneb
