#pragma once
// Non-destructive tone (brightness / contrast) and colour balance (saturation / temperature). The pixels are never
// touched while adjusting: each file keeps an AdjustSet (a base adjustment plus ordered region adjustments) and the
// image shader applies it while drawing. Saving bakes it in once, with the compute shader (GPU) or, without one,
// the CPU reference in adjust.cpp.
#include "image.h"

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace deneb {

struct Adjust {
    int brightness = 0;   // -100..100 (B key, Y axis)
    int contrast = 0;     // -100..100 (B key, X axis)
    int saturation = 0;   // -100..100 (N key, X axis)
    int temperature = 0;  // -100..100 (N key, Y axis)
    bool IsIdentity() const { return brightness == 0 && contrast == 0 && saturation == 0 && temperature == 0; }
    bool HasColor() const { return saturation != 0 || temperature != 0; }
    bool operator==(const Adjust&) const = default;
};

// One adjusted region, normalised to the uncropped image (0..1, half-open): it stays right through a crop, an
// undo crop and the preview -> full resolution switch.
struct RoiAdjust {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    Adjust adj;
    bool operator==(const RoiAdjust&) const = default;
};

constexpr uint32_t kMaxRoiAdjust = 16;

struct AdjustSet {
    Adjust base;                  // the whole image
    std::vector<RoiAdjust> rois;  // later entries win where they overlap; an identity entry clears its region
    bool Empty() const { return base.IsIdentity() && rois.empty(); }
    bool operator==(const AdjustSet&) const = default;
};

// ---- the adjustment itself:
//   1. tone:  v = sample / nominal;  c = (v - 0.5) * gain + 0.5 + b    (gain = 1 + contrast / 100, b = brightness / 200)
//   2. colour (when hasColor, RGB only):
//        temperature:  (r, g, b) *= (tempR, tempG, tempB)               (Rec.709 luma-normalised warm/cool gains)
//        saturation:   luma = (0.2126 * r + 0.7152 * g) + 0.0722 * b;   c = luma + (c - luma) * sat   (sat = 1 + S / 100)
//   3. integer quantise:  floor(clamp(c, 0, 1) * nominal + 0.5)
// Every step is rounded float32 with no fused multiply-add, so the CPU reference, the image shader and the compute
// shader (all fed from AdjustConstants) give the same bits.
struct AdjustParams {
    float gain = 1.0f, b = 0.0f;
    float sat = 1.0f;
    float tempR = 1.0f, tempG = 1.0f, tempB = 1.0f;
    bool hasColor = false;
    AdjustParams() = default;
    AdjustParams(float gain_, float b_, float sat_ = 1.0f, float tempR_ = 1.0f, float tempG_ = 1.0f, float tempB_ = 1.0f,
                 bool hasColor_ = false)
        : gain(gain_), b(b_), sat(sat_), tempR(tempR_), tempG(tempG_), tempB(tempB_), hasColor(hasColor_) {}
    explicit AdjustParams(const Adjust& a);
};

// Constant buffer b1 of image.hlsl and adjust_cs.hlsl (same layout). Rectangles are displayed-image pixels.
struct alignas(16) AdjustConstants {
    float nominal = 1.0f;         // Image::NominalMax(): the sample value that maps to full white
    float invNominal = 1.0f;      // 1 / nominal
    uint32_t roiCount = 0;        // entries of rect / bc / temp in use
    uint32_t integer = 1;         // 1: integer samples, rounded back to codes and clamped to 0..nominal
    float baseGain = 1.0f;        // base: gain, b, sat, hasColor
    float baseB = 0.0f;
    float baseSat = 1.0f;
    float baseHasColor = 0.0f;
    float baseTempR = 1.0f;       // base temperature RGB gains + active flag
    float baseTempG = 1.0f;
    float baseTempB = 1.0f;
    float active = 0.0f;          // nonzero: there is something to adjust (the shader skips the math otherwise)
    float rect[kMaxRoiAdjust][4];  // x0, y0, x1, y1, half-open
    float bc[kMaxRoiAdjust][4];    // gain, b, sat, hasColor
    float temp[kMaxRoiAdjust][4];  // tempR, tempG, tempB, -
};
static_assert(sizeof(AdjustConstants) == 48 + 48 * kMaxRoiAdjust, "constant buffer layout must match adjust.hlsl");

// One sample (native units) through tone only; the CPU twin of AdjustValue() in adjust.hlsl.
float AdjustValue(float sample, const AdjustParams& p, float invNominal, float nominal, bool integer);
// One RGB pixel (native units) through tone + colour balance; the CPU twin of AdjustColor() in adjust.hlsl.
void AdjustRgb(float& r, float& g, float& b, const AdjustParams& p, float invNominal, float nominal, bool integer);

// Fills c for the image img as it is shown: a rectangle of the uncropped file that the regions are normalised
// to, starting at (cropX, cropY): 0 0 when it is not a crop. A reduced preview shows the same part, smaller.
// Returns 0 when there is nothing to adjust, else the bytes to upload.
size_t FillAdjustConstants(AdjustConstants& c, const AdjustSet& set, const Image& img, uint32_t uncroppedWidth,
                           uint32_t uncroppedHeight, int cropX = 0, int cropY = 0);

// The region as pixels of img as it is shown (x0, y0, x1, y1: half-open, clipped to what is visible). False
// when nothing of it is visible. Same arithmetic as FillAdjustConstants, so the outlines match the shader.
bool RoiPixelRect(const RoiAdjust& r, const Image& img, uint32_t uncroppedWidth, uint32_t uncroppedHeight, int cropX, int cropY,
                  int out[4]);

// The region adjustments as displayed-image pixel rectangles (those with a visible part, in order).
struct AdjustPixelRect {
    int x0, y0, x1, y1;  // half-open
    Adjust adj;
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
std::wstring AdjustText(const Adjust& a);      // "B+12 C-5", "S+20 T-10", "B+12 C-5 S+20 T-10"
// "x0,y0,x1,y1:B,C" or "x0,y0,x1,y1:B,C,S,T": a pixel rectangle of a w x h image. False when malformed.
bool ParseRoiAdjust(const std::wstring& text, uint32_t w, uint32_t h, RoiAdjust& out);

} // namespace deneb
