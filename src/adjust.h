#pragma once
// Non-destructive curves, exposure / gamma, tone (brightness / contrast), light (highlights / shadows) and colour
// (R G B balance, hue / saturation). The pixels are never touched while adjusting: each file keeps an AdjustSet (curves, a base
// adjustment plus ordered region adjustments) and the image shader applies it while drawing. Saving bakes it in
// once, with the compute shader (GPU) or, without one, the CPU reference in adjust.cpp.
#include "image.h"

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace deneb {

struct Adjust {
    int brightness = 0;   // -100..100 (B: the square's Y axis)
    int contrast = 0;     // -100..100 (B: X axis)
    int highlights = 0;   // -100..100 (H: X axis)
    int shadows = 0;      // -100..100 (H: Y axis)
    int red = 0, green = 0, blue = 0;  // -100..100 (J: a point in the colour circle gives three that add up to 0)
    int hue = 0;          // -180..180 degrees (J: the ring turned, clockwise from the top; +120: red -> green)
    int saturation = 0;   // -100..100 (J: the size of the circle in the ring, half its radius at 0)
    int exposure = 0;     // -100..100: ExposureEv, +-5 EV (X: the square's X axis)
    int gamma = 0;        // -100..100: GammaOf, 0.25..4, up brighter (X: Y axis)
    bool HasTone() const { return brightness != 0 || contrast != 0; }
    bool HasExposure() const { return exposure != 0 || gamma != 0; }
    bool HasLight() const { return highlights != 0 || shadows != 0; }
    bool HasColor() const { return red != 0 || green != 0 || blue != 0 || hue != 0 || saturation != 0; }
    bool IsIdentity() const { return !HasTone() && !HasExposure() && !HasLight() && !HasColor(); }
    bool operator==(const Adjust&) const = default;
};
// Exposure (X) in EV: a 20th of the value. Gamma (X): 2 to the 50th of the value; the shown value v becomes
// v^(1 / gamma), so above 1 is brighter.
inline double ExposureEv(int v) { return v / 20.0; }
double GammaOf(int v);
// One value as shown (0..1, the curves' output) through exposure and gamma: to linear light (sRGB), times 2^EV,
// back to sRGB (above 1 when it goes past white: clipped where the result is quantised), then the gamma. In
// double; the curve table holds it (FillCurveBlock), so the shaders and the CPU reference give the same bits.
double ExposeValue(double v, const Adjust& a);
// The two as numbers, no trailing zeros: exposure in EV ("+1.25", "-0.5", "0"), the gamma ("1.41", "0.5", "1").
std::wstring ExposureText(int v);
std::wstring GammaText(int v);
// The colour temperature of earlier versions (and of --temperature): as the R G B balance, warm up.
inline void SetTemperature(Adjust& a, int t)
{
    a.red = t;
    a.green = int(t >= 0 ? (2 * t + 7) / 15 : -((-2 * t + 7) / 15));  // 2/15 of it: the old warm gains
    a.blue = -t;
}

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
// blue (RGB images; a channel's own curve comes first, the master after it).
enum : uint32_t { kCurveMaster = 0, kCurveRed, kCurveGreen, kCurveBlue, kCurveCount };
inline bool HasCurves(const Curve c[kCurveCount]) { return !c[0].Empty() || !c[1].Empty() || !c[2].Empty() || !c[3].Empty(); }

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
    Curve curves[kCurveCount];    // of the whole image, before tone and colour
    bool HasCurve() const { return HasCurves(curves); }  // the whole image's
    // The image or a region has curves, or exposure / gamma (both are in the curve table).
    bool NeedsCurveTable() const;
    bool Empty() const { return base.IsIdentity() && rois.empty() && !HasCurve(); }
    bool operator==(const AdjustSet&) const = default;
};

// The curves as tables for the shaders and the CPU reference, one block for the image's curves and one for each
// region that has its own (AdjustConstants says which block where). In a block, entry i is input i / kCurveSteps
// (exact in float32): x the gray image's (master) curve, y z w those of R G B (each channel's curve, then the
// master; a gray image has the master in all four), each then through the exposure and gamma (ExposeValue) of
// the adjustment the block is of. Between entries the output is interpolated linearly, as CurveAt() does it.
constexpr uint32_t kCurveSteps = 1024;
constexpr uint32_t kCurveBlocks = 1 + kMaxRoiAdjust;
using CurveBlock = float[kCurveSteps + 1][4];
struct CurveTable {
    uint32_t blocks = 0;  // in use, from the first
    CurveBlock v[kCurveBlocks];
};
void FillCurveBlock(CurveBlock& block, const Curve curves[kCurveCount], const Adjust& exposure, bool rgb);
// v (sample / nominal) through column c of a block: t = v clamped to 0..1, f = t * kCurveSteps, i = min(int(f),
// kCurveSteps - 1), y = a + (b - a) * (f - i) with a, b entries i and i + 1; a float sample beyond 0..1 keeps its
// distance from the end (y + (v - t)). float32, no fused multiply-add, the same in adjust.hlsl.
float CurveAt(float v, const CurveBlock& block, uint32_t c);

// The whole image's adjustment as one tone curve per channel: what a value x of R, G or B (0..1) becomes through
// every step that acts on that channel alone (its curve and the master curve, the gamma, tone, light, the R G B
// balance), the exposure, hue and saturation left out (the Camera Raw settings in the XMP give those their own).
// out[c]: steps + 1 values at x = i / steps, not clamped.
void ChannelTones(const AdjustSet& set, uint32_t steps, std::vector<double> out[3]);

// "x,y;x,y;...": a curve's points, 0..1, in any order (ends included). False when malformed.
bool ParseCurve(const std::wstring& text, Curve& out);
// "x0,y0,x1,y1:m|r|g|b:x,y;x,y;...": a curve of a pixel rectangle of a w x h image (m: the master curve). The
// region (rectangle and identity adjustment) in out, the curve in out.curves[channel]. False when malformed.
bool ParseRoiCurve(const std::wstring& text, uint32_t w, uint32_t h, RoiAdjust& out, uint32_t& channel);

// The histogram under the curve on the CPU (no GPU): what Renderer::Histogram gives, from the same sparse grid.
// rect: x0, y0, x1, y1 (pixels of img, half-open) to count only those, null for all of img.
void SampleHistogram(const Image& img, const int* rect, uint32_t bins[768]);

// Auto colour (T), as the usual "find dark & light colours, snap neutral midtones": per RGB channel a curve from the
// mean colour of the darkest 0.1% of the samples (black) to that of the lightest 0.1% (white), through the near-neutral
// midtones brought together on gray, so a colour cast goes; of a gray image the master curve alone (auto contrast).
// RGB: the tone part (the luma of those two colours to black and white) is the master curve, the colour part the
// channel curves under it, so C in the composite view shows and edits the auto curve. From img's own samples on the grid SampleHistogram takes (rect: x0, y0, x1,
// y1, pixels of img, half-open; null: all of it). out: all four curves, empty where nothing would change (within
// a code). False when nothing would change at all.
bool AutoCurves(const Image& img, const int* rect, Curve out[kCurveCount]);

// ---- the adjustment itself:
//   0. curves, then exposure / gamma (when there are any): v = sample / nominal;  v = CurveAt(v)   (each RGB
//      channel through its column of the table, which holds both)
//   1. tone:  c = (v - 0.5) * gain + 0.5 + b    (gain = 1 + contrast / 100, b = brightness / 200)
//   2. light (when hasLight), each channel:  u = clamp(c, 0, 1);  w = 1 - u;
//        c = c + (((sk * u) * w) * w + ((hk * u) * u) * w)
//      shadows lift (sk > 0) or sink the dark part, highlights the light part; black and white stay where they
//      are and the curve never turns back (sk = 2 S / 100 up, S / 100 down; hk = H / 100 up, 2 H / 100 down).
//   3. colour (when hasColor, RGB only):  (r, g, b) = M (r, g, b), row by row:  r' = (m00 * r + m01 * g) + m02 * b
//      M = saturation * hue * R G B gains, made in double (MakeColorMatrix):
//        gains (J):       1 + 0.30 * value / 100 a channel, divided by their Rec.709 luma (gray keeps its level)
//        hue (J):         the luma-keeping hue rotation of SVG / CSS (feColorMatrix hueRotate) by the hue in degrees
//        saturation (J):  luma + (c - luma) * (1 + S / 100)
//   4. integer quantise:  floor(clamp(c, 0, 1) * nominal + 0.5);  float:  c * nominal (AdjustMax, image.h)
// Every step is rounded float32 with no fused multiply-add, so the CPU reference, the image shader and the compute
// shader (all fed from AdjustConstants) give the same bits.
struct AdjustParams {
    float gain = 1.0f, b = 0.0f;
    float sk = 0.0f, hk = 0.0f;  // light: shadows, highlights
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // colour matrix, by rows
    bool hasLight = false, hasColor = false;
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
    float baseTone[4] = {1.0f, 0.0f, 0.0f, 0.0f};  // the image's: gain, b, sk, hk
    // The image's colour matrix by rows; in the fourth column hasLight, hasColor, and active (nonzero: there is
    // something to adjust; the shader skips the math otherwise).
    float baseColor[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    float curve = 0.0f;           // the image's curve block + 1 (0: none); the blocks are in their own buffer, t10
    float curveBlocks = 0.0f;     // blocks in use: nonzero, the curve table must be bound
    float pad[2] = {};
    float rect[kMaxRoiAdjust][4];      // x0, y0, x1, y1, half-open
    float tone[kMaxRoiAdjust][4];      // gain, b, sk, hk
    float color[kMaxRoiAdjust][3][4];  // the colour matrix by rows; hasLight, hasColor, the curve block + 1 (0: none)
    float& Active() { return baseColor[2][3]; }
};
static_assert(sizeof(AdjustConstants) == 96 + 80 * kMaxRoiAdjust, "constant buffer layout must match adjust.hlsl");

// One sample (native units) through tone and light; the CPU twin of AdjustValue() in adjust.hlsl. With curve,
// through that column of the curve block first.
float AdjustValue(float sample, const AdjustParams& p, float invNominal, float nominal, bool integer,
                  const CurveBlock* curve = nullptr, uint32_t column = 0);
// One RGB pixel (native units) through tone, light and colour; the CPU twin of AdjustColor() in adjust.hlsl. With
// curve, through its R G B columns first.
void AdjustRgb(float& r, float& g, float& b, const AdjustParams& p, float invNominal, float nominal, bool integer,
               const CurveBlock* curve = nullptr);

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
    void Clear() { undo_.clear(); redo_.clear(); }
    bool CanUndo() const { return !undo_.empty(); }
    bool CanRedo() const { return !redo_.empty(); }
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
// What is set, by tool: "B+12 C-5", "EV+1.25 γ1.41", "Hi-20 Sh+30", "RGB +10 -5 -5", "Hue+30 Sat-10" (one space
// apart; none: "B0 C0").
std::wstring AdjustText(const Adjust& a);
std::wstring CurveText(const Curve curves[kCurveCount]);  // "Curve", "Curve (R B)": the curves there are (channels in brackets), "" none
std::wstring RoiAdjustText(const RoiAdjust& r);           // "B+12 C-5", "Curve", "B+12 C-5 Curve (R)"
// Values of the tools in order, comma separated: "B,C", "B,C,HI,SH,R,G,B,HUE,SAT" or "B,C,HI,SH,R,G,B,HUE,SAT,EX,GA"
// (EX, GA: exposure and gamma as the X square has them), the rest 0; four ("B,C,S,T") are saturation and colour
// temperature as earlier versions had them. False when malformed.
bool ParseAdjust(const std::wstring& text, Adjust& out);
// "x0,y0,x1,y1:" and the values as ParseAdjust takes them: a pixel rectangle of a w x h image. False when malformed.
bool ParseRoiAdjust(const std::wstring& text, uint32_t w, uint32_t h, RoiAdjust& out);

} // namespace deneb
