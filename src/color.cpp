#include "color.h"

#include "util.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <functional>

namespace deneb {

namespace {
// ST 2084 (PQ) constants.
constexpr float kM1 = 2610.0f / 16384.0f, kM2 = 2523.0f / 4096.0f * 128.0f;
constexpr float kC1 = 3424.0f / 4096.0f, kC2 = 2413.0f / 4096.0f * 32.0f, kC3 = 2392.0f / 4096.0f * 32.0f;

// Linear RGB -> linear BT.709 RGB (D65), from the CICP primaries; the 4th column holds the source's luminance
// weights (used by the HLG OOTF).
const float kFrom2020[3][4] = {
    {1.6604910f, -0.5876411f, -0.0728499f, 0.2627f},
    {-0.1245505f, 1.1328999f, -0.0083494f, 0.6780f},
    {-0.0181508f, -0.1005789f, 1.1187297f, 0.0593f},
};
const float kFromP3[3][4] = {
    {1.2249401f, -0.2249404f, 0.0f, 0.2290f},
    {-0.0420569f, 1.0420571f, 0.0f, 0.6917f},
    {-0.0196376f, -0.0786361f, 1.0982735f, 0.0793f},
};

// The same to linear BT.2020 RGB (the wide output, for colour management).
const float k2020To2020[3][4] = {
    {1.0f, 0.0f, 0.0f, 0.2627f},
    {0.0f, 1.0f, 0.0f, 0.6780f},
    {0.0f, 0.0f, 1.0f, 0.0593f},
};
const float kP3To2020[3][4] = {
    {0.7538330f, 0.1985974f, 0.0475696f, 0.2290f},
    {0.0457438f, 0.9417772f, 0.0124789f, 0.6917f},
    {-0.0012103f, 0.0176017f, 0.9836086f, 0.0793f},
};
const float k709To2020[3][4] = {
    {0.6274039f, 0.3292830f, 0.0433131f, 0.2126f},
    {0.0690973f, 0.9195404f, 0.0113623f, 0.7152f},
    {0.0163914f, 0.0880133f, 0.8955953f, 0.0722f},
};

float HlgInverseOetf(float e)
{
    constexpr float a = 0.17883277f, b = 0.28466892f, c = 0.55991073f;
    e = std::clamp(e, 0.0f, 1.0f);
    return e <= 0.5f ? e * e / 3.0f : (std::exp((e - c) / a) + b) / 12.0f;
}

// BT.2390 EETF (no black lift) applied to one luminance-like value in cd/m².
float Eetf(const ColorTransform& t, float nits)
{
    const float e = NitsToPq(nits) / t.srcPeakPq;
    const float maxLum = t.dstPeakPq / t.srcPeakPq;
    const float ks = std::max(1.5f * maxLum - 0.5f, 0.0f);
    float e2 = e;
    if (e > ks) {
        const float x = std::min((e - ks) / (1.0f - ks), 1.0f), x2 = x * x, x3 = x2 * x;
        e2 = (2 * x3 - 3 * x2 + 1) * ks + (x3 - 2 * x2 + x) * (1 - ks) + (-2 * x3 + 3 * x2) * maxLum;
    }
    return PqToNits(e2 * t.srcPeakPq);
}

// The SDR curve (color.h) on a luminance in cd/m²: what to multiply the colour by, for an output of 1 = kScRgbUnit.
float SdrToneRatio(const ColorTransform& t, float lum)
{
    lum = std::max(lum, 1e-4f);
    const float i = NitsToPq(lum), c = t.srcPeakPq, d = t.dstPeakPq;
    return PqToNits(std::pow(i, 1.18f) * (1 + d / (c * c) * i) / (1 + i / d)) / lum;
}

// Luminance (cd/m²) of light in the source's primaries.
float Luminance(const ColorTransform& t, const float nits[3])
{
    return t.csc[0][3] * nits[0] + t.csc[1][3] * nits[1] + t.csc[2][3] * nits[2];
}

const char* PrimariesName(uint8_t p)
{
    switch (p) {
    case 1: return "BT.709/sRGB";
    case 4: return "BT.470M";
    case 5: return "BT.601 (625)";
    case 6: case 7: return "BT.601 (525)";
    case 8: return "generic film";
    case 9: return "BT.2020";
    case 10: return "CIE XYZ";
    case 11: return "DCI-P3";
    case 12: return "Display P3";
    case 22: return "EBU 3213";
    default: return nullptr;
    }
}

const char* TransferName(uint8_t t)
{
    switch (t) {
    case 1: case 6: return "BT.709";
    case 4: return "gamma 2.2";
    case 5: return "gamma 2.8";
    case 7: return "SMPTE 240M";
    case 8: return "linear";
    case 13: return "sRGB";
    case 14: case 15: return "BT.2020";
    case 16: return "PQ (ST 2084)";
    case 17: return "SMPTE 428";
    case 18: return "HLG";
    default: return nullptr;
    }
}
}

namespace {
std::atomic<bool> g_fit{true};

constexpr float kAnchor = 0.5f;                 // low: the gray it goes toward, from the luminance (0) to the largest channel (1)
constexpr float kKneeLow = 0.5f, kKneeHigh = 0.35f;  // how far below the edge the curves begin, when what is to fit is far outside
constexpr float kEachLow = 0.25f, kEachHigh = 0.15f;  // the share of each channel's own curve in it (color.h)
}

void SetGamutFit(bool on) { g_fit = on; }
bool GamutFitOn() { return g_fit; }

// The curve of both: x from the knee on so that reach (> 1) lands on 1, with the slope 1 at the knee (Reinhard's curve, moved
// and scaled). The knee lies the closer to the edge the less there is to fit.
void FitGamut(float c[3], float light, float lo, float ref, const GamutFit& fit)
{
    const auto curve = [](float x, float reach, float most) {
        const float knee = 1 - most + most / reach;
        const float u = x - knee;
        return u > 0 ? knee + u / (1 + u * (reach - 1) / ((reach - knee) * (1 - knee))) : x;
    };
    if (fit.low > 1) {
        const float m = std::max({c[0], c[1], c[2]}), mn = std::min({c[0], c[1], c[2]});
        const float a = light + (m - light) * kAnchor;
        // The outermost colour of this hue in the source's gamut: where its smallest channel there is 0.
        const float reach = std::min(fit.low, (a - mn) / std::max(a - lo, 1e-6f));
        if (reach > 1.0001f && a > 1e-6f) {
            const float d = (a - mn) / a, k = curve(d, reach, kKneeLow) / d;
            if (k < 1)
                for (int i = 0; i < 3; ++i) {
                    const float line = a + (c[i] - a) * k, each = a - a * curve((a - c[i]) / a, reach, kKneeLow);
                    c[i] = line + (each - line) * kEachLow;
                }
        }
    }
    if (fit.high > 1) {
        const float m = std::max({c[0], c[1], c[2]});
        const float reach = std::min(fit.high, m / std::max(ref, 1e-6f));
        if (reach > 1.0001f) {
            const float k = curve(m, reach, kKneeHigh) / m;
            if (k < 1)
                for (int i = 0; i < 3; ++i) c[i] = c[i] * k + (curve(c[i], reach, kKneeHigh) - c[i] * k) * kEachHigh;
        }
    }
}

void GamutReach::Merge(const GamutReach& o)
{
    low_.insert(low_.end(), o.low_.begin(), o.low_.end());
    high_.insert(high_.end(), o.high_.begin(), o.high_.end());
}

GamutFit GamutReach::Fit(size_t samples)
{
    const size_t top = samples * 6 / 10000;
    const auto reach = [&](std::vector<float>& v) {
        if (v.size() <= top) return 1.0f;
        std::nth_element(v.begin(), v.begin() + top, v.end(), std::greater<float>());
        return v[top] > kLeast ? v[top] : 1.0f;
    };
    GamutFit f;
    f.low = reach(low_);
    f.high = reach(high_);
    return f;
}

float PqToNits(float e)
{
    const float p = std::pow(std::clamp(e, 0.0f, 1.0f), 1.0f / kM2);
    return 10000.0f * std::pow(std::max(p - kC1, 0.0f) / (kC2 - kC3 * p), 1.0f / kM1);
}

float NitsToPq(float nits)
{
    const float p = std::pow(std::clamp(nits / 10000.0f, 0.0f, 1.0f), kM1);
    return std::pow((kC1 + kC2 * p) / (1.0f + kC3 * p), kM2);
}

float SrgbToLinear(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }
float LinearToSrgb(float v) { return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f; }

ColorTransform MakeColorTransform(const Image& img, const OutputInfo& out, bool wide)
{
    ColorTransform t;
    const ColorInfo& c = img.color;
    if (!c.Managed()) return t;
    t.transfer = c.transfer == ColorInfo::kPQ ? SignalTransfer::PQ
               : c.transfer == ColorInfo::kHLG ? SignalTransfer::HLG
               : c.transfer == ColorInfo::kLinear ? SignalTransfer::Linear : SignalTransfer::Sdr;
    if (c.primaries == ColorInfo::kBT2020) std::memcpy(t.csc, kFrom2020, sizeof(t.csc));
    else if (c.primaries == ColorInfo::kDisplayP3 || c.primaries == ColorInfo::kDciP3) std::memcpy(t.csc, kFromP3, sizeof(t.csc));
    if (wide && !out.hdr) {
        if (c.primaries == ColorInfo::kBT2020) std::memcpy(t.csc, k2020To2020, sizeof(t.csc));
        else if (c.primaries == ColorInfo::kDisplayP3 || c.primaries == ColorInfo::kDciP3) std::memcpy(t.csc, kP3To2020, sizeof(t.csc));
        else std::memcpy(t.csc, k709To2020, sizeof(t.csc));
    }

    const float sdrWhite = out.hdr ? std::max(out.sdrWhiteNits, 1.0f) : kSdrReferenceWhite;
    const bool sdrCurve = !out.hdr && !out.hdrMonitor;
    t.scRgb = out.hdr;
    // Linear light with a scale of its own (scRGB: 1.0 = 80 cd/m²) is absolute, as PQ is: the same on SDR and HDR
    // output, and the same picture as the scene's PQ capture.
    t.refWhite = t.transfer == SignalTransfer::HLG ? kHlgNominalPeak : c.IsLinearLight() ? c.linearNits : sdrWhite;
    t.dstPeak = out.hdr ? std::max(out.peakNits, sdrWhite) : kSdrReferenceWhite;
    t.outScale = out.hdr ? 1.0f / kScRgbUnit : 1.0f / t.dstPeak;
    t.uiScale = out.hdr ? sdrWhite / kScRgbUnit : 1.0f;

    // Source peak: the brightest sample of the image (statistics are computed after decoding), which suits the
    // tone curve better than signalled metadata (often the 10000 cd/m² container maximum). Animations use the
    // signalled peak for every frame, frame 1 included: a per-frame peak would change the brightness from frame
    // to frame (and later frames have no statistics).
    float maxSignal = 1.0f;
    bool haveStats = img.statsValid && !img.animated;
    if (haveStats) {
        const uint32_t cc = img.IsRawBayer() ? 3u : std::min(img.isGray ? 1u : 3u, img.channels);
        float m = 0;
        for (uint32_t i = 0; i < cc; ++i) m = std::max(m, img.maxV[i]);
        maxSignal = img.type == PixelType::F32 ? m : m / float(img.NominalMax());
    }
    switch (t.transfer) {
    case SignalTransfer::PQ:
        t.srcPeak = haveStats ? PqToNits(maxSignal) : (c.peakNits > 0 ? c.peakNits : 1000.0f);
        break;
    case SignalTransfer::HLG:
        t.srcPeak = t.refWhite * std::pow(HlgInverseOetf(std::min(maxSignal, 1.0f)), t.hlgGamma);
        break;
    case SignalTransfer::Linear:
        t.srcPeak = haveStats || c.peakNits <= 0 ? std::max(maxSignal, 0.0f) * t.refWhite : c.peakNits;
        break;
    default: t.srcPeak = t.refWhite; break;
    }
    if (sdrCurve && c.IsHdr()) {
        // The SDR curve's midtones follow the peak, so not a signalled one of the container's 10000 cd/m².
        if (!haveStats) t.srcPeak = std::min(t.srcPeak, 1000.0f);
        else if (img.lightPeak > 0) t.srcPeak = img.lightPeak;
    }
    t.srcPeak = std::max(t.srcPeak, 1.0f);
    if (t.srcPeak > t.dstPeak * 1.001f) t.toneMap = sdrCurve ? ToneCurve::Sdr : ToneCurve::Eetf;
    t.srcPeakPq = NitsToPq(t.srcPeak);
    t.dstPeakPq = NitsToPq(t.dstPeak);
    if (t.toneMap == ToneCurve::Sdr) {
        t.dstPeakPq = NitsToPq(1.5f * kScRgbUnit);
        t.outScale = 1.0f / kScRgbUnit;
    }
    // (Not the first frame on an HDR monitor: the HDR one that follows shows those colours.)
    if (!out.hdr && !out.hdrMonitor && GamutFitOn()) {
        if (wide) t.fit.high = img.reachWide;
        else t.fit = {img.reachLow, img.reachHigh};
    }
    return t;
}

namespace {
// How far the light of the samples (cd/m² in the source's primaries, 3 each) lies outside what t puts out.
GamutFit MeasureReach(const ColorTransform& t, const std::vector<float>& nits)
{
    // The SDR curve by a table: one of pow() for 65,000 samples would cost more than all the rest.
    constexpr int kSteps = 512;
    std::vector<float> tone;
    float most = 0;
    if (t.toneMap == ToneCurve::Sdr) {
        most = t.srcPeak * 2;
        tone.resize(kSteps + 1);
        for (int i = 0; i <= kSteps; ++i) tone[i] = SdrToneRatio(t, most * float(i) * float(i) / float(kSteps * kSteps));
    }
    const size_t count = nits.size() / 3, piece = 4096;
    std::vector<GamutReach> part((count + piece - 1) / piece);
    ParallelRange(part.size(), 1, [&](size_t p0, size_t p1) {
        for (size_t p = p0; p < p1; ++p)
            for (size_t i = p * piece; i < std::min(count, (p + 1) * piece); ++i) {
                const float* n = &nits[i * 3];
                const float l = std::max(Luminance(t, n), 0.0f);
                float k = t.outScale;
                if (!tone.empty()) k *= tone[int(std::sqrt(std::min(l / most, 1.0f)) * float(kSteps) + 0.5f)];
                float c[3];
                for (int j = 0; j < 3; ++j) c[j] = (t.csc[j][0] * n[0] + t.csc[j][1] * n[1] + t.csc[j][2] * n[2]) * k;
                part[p].Add(c, l * k, t.transfer == SignalTransfer::Sdr ? std::max({n[0], n[1], n[2]}) * k : l * k);
            }
    });
    for (size_t p = 1; p < part.size(); ++p) part[0].Merge(part[p]);
    return part.empty() ? GamutFit{} : part[0].Fit(count);
}
}

void ComputeLightPeak(Image& img)
{
    const ColorInfo& c = img.color;
    if (img.reachKnown || !img.statsValid || !c.Managed() || img.animated || img.pixels.empty() || img.IsRawBayer()) return;
    img.reachKnown = true;
    const bool gray = img.srcChannels <= 2;
    if (gray && !c.IsHdr()) return;  // (neutral, and no peak to look for)
    const ColorTransform t = MakeColorTransform(img, OutputInfo{});
    // PQ and HLG by a table: a code of 4096 is within 0.3 % of the light.
    std::vector<float> decode;
    if (t.transfer != SignalTransfer::Linear) {
        decode.resize(4096);
        for (int i = 0; i < 4096; ++i) decode[i] = DecodeSignal(t, float(i) / 4095.0f);
    }
    const uint32_t step = std::max(1u, uint32_t(std::ceil(std::sqrt(double(img.width) * img.height / 65536.0))));
    const uint32_t rows = (img.height + step - 1) / step, cols = (img.width + step - 1) / step;
    const uint32_t c1 = gray ? 0 : 1, c2 = gray ? 0 : 2;
    const float inv = 1.0f / float(img.NominalMax());
    std::vector<float> light(size_t(rows) * cols, 0.0f), nits(gray ? 0 : size_t(rows) * cols * 3, 0.0f);
    ParallelRange(rows, 16, [&](size_t r0, size_t r1) {
        for (size_t r = r0; r < r1; ++r) {
            const uint32_t y = uint32_t(r) * step;
            uint32_t x = uint32_t(r * 3 % step);  // (each row from another column: no pattern of the picture's is followed)
            for (uint32_t i = 0; x < img.width; x += step, ++i) {
                float n[3] = {float(img.Sample(x, y, 0)) * inv, float(img.Sample(x, y, c1)) * inv, float(img.Sample(x, y, c2)) * inv};
                for (float& v : n)
                    v = !std::isfinite(v) ? 0.0f : decode.empty() ? v * t.refWhite : decode[int(std::clamp(v, 0.0f, 1.0f) * 4095.0f + 0.5f)];
                float l = std::max(Luminance(t, n), 0.0f);
                if (t.transfer == SignalTransfer::HLG) {
                    const float k = t.refWhite * std::pow(std::max(l, 1e-6f), t.hlgGamma - 1.0f);
                    l = t.refWhite * std::pow(l, t.hlgGamma);
                    for (float& v : n) v *= k;
                }
                light[r * cols + i] = l;
                if (!gray) std::copy(n, n + 3, &nits[(r * cols + i) * 3]);
            }
        }
    });
    if (c.IsHdr() && img.lightPeak <= 0) {
        const size_t top = light.size() * 6 / 10000;  // how many lie above it
        std::nth_element(light.begin(), light.begin() + top, light.end(), std::greater<float>());
        img.lightPeak = std::max(light[top], 1.0f);
    }
    if (gray) return;
    // How far the colours lie outside, as drawn with that peak.
    const GamutFit fit = MeasureReach(MakeColorTransform(img, OutputInfo{}), nits);
    img.reachLow = fit.low;
    img.reachHigh = fit.high;
    img.reachWide = MeasureReach(MakeColorTransform(img, OutputInfo{}, true), nits).high;
}

void ApplyColorTransform(const ColorTransform& t, const float in[3], float out[3])
{
    float nits[3];
    switch (t.transfer) {
    case SignalTransfer::PQ:
        for (int i = 0; i < 3; ++i) nits[i] = PqToNits(in[i]);
        break;
    case SignalTransfer::HLG: {
        float e[3];
        for (int i = 0; i < 3; ++i) e[i] = HlgInverseOetf(in[i]);
        const float ys = t.csc[0][3] * e[0] + t.csc[1][3] * e[1] + t.csc[2][3] * e[2];
        const float s = t.refWhite * std::pow(std::max(ys, 1e-6f), t.hlgGamma - 1.0f);
        for (int i = 0; i < 3; ++i) nits[i] = e[i] * s;
        break;
    }
    case SignalTransfer::Linear:  // (negative samples are colours outside the primaries: clipped after the matrix)
        for (int i = 0; i < 3; ++i) nits[i] = in[i] * t.refWhite;
        break;
    default:
        for (int i = 0; i < 3; ++i) nits[i] = SrgbToLinear(std::clamp(in[i], 0.0f, 1.0f)) * t.refWhite;
        break;
    }
    float rgb[3];
    for (int i = 0; i < 3; ++i) rgb[i] = t.csc[i][0] * nits[0] + t.csc[i][1] * nits[1] + t.csc[i][2] * nits[2];
    float tone = 1;
    if (t.toneMap == ToneCurve::Sdr) {
        tone = SdrToneRatio(t, Luminance(t, nits));
        for (float& v : rgb) v *= tone;
    }
    if (t.fit.On()) {
        for (float& v : rgb) v *= t.outScale;
        tone *= t.outScale;
        const float l = std::max(Luminance(t, nits), 0.0f) * tone;
        FitGamut(rgb, l, t.transfer == SignalTransfer::Linear ? FLT_MAX : std::min({nits[0], nits[1], nits[2]}) * tone,
                 t.transfer == SignalTransfer::Sdr ? std::max({nits[0], nits[1], nits[2]}) * tone : l, t.fit);
        for (int i = 0; i < 3; ++i) out[i] = LinearToSrgb(std::clamp(rgb[i], 0.0f, 1.0f));
        return;
    }
    if (t.scRgb) {
        // scRGB: negative BT.709 values are colours an HDR display shows; clipped to BT.2020 only (as the shader)
        float w[3];
        for (int i = 0; i < 3; ++i)
            w[i] = std::max(k709To2020[i][0] * rgb[0] + k709To2020[i][1] * rgb[1] + k709To2020[i][2] * rgb[2], 0.0f);
        for (int i = 0; i < 3; ++i) rgb[i] = kFrom2020[i][0] * w[0] + kFrom2020[i][1] * w[1] + kFrom2020[i][2] * w[2];
    } else {
        for (float& v : rgb) v = std::max(v, 0.0f);
    }
    if (t.toneMap == ToneCurve::Eetf) {
        const float m = std::max({rgb[0], rgb[1], rgb[2]});
        if (m > 0) {
            const float k = Eetf(t, m) / m;
            for (float& v : rgb) v *= k;
        }
    }
    for (int i = 0; i < 3; ++i) {
        const float v = rgb[i] * t.outScale;
        out[i] = t.scRgb ? v : LinearToSrgb(std::clamp(v, 0.0f, 1.0f));
    }
}

float DecodeSignal(const ColorTransform& t, float s)
{
    switch (t.transfer) {
    case SignalTransfer::PQ: return PqToNits(s);
    case SignalTransfer::HLG: return HlgInverseOetf(s);
    case SignalTransfer::Linear: return s * t.refWhite;
    default: return SrgbToLinear(std::clamp(s, 0.0f, 1.0f)) * t.refWhite;
    }
}

ColorTables::ColorTables(const ColorTransform& t, const float lo[3], const float hi[3], uint32_t maxCode) : t_(t), maxCode_(maxCode)
{
    // Transfer decode per code value; channels with the same window share one table.
    for (int c = 0; c < 3; ++c) {
        int same = -1;
        for (int k = 0; k < c; ++k)
            if (lo[k] == lo[c] && hi[k] == hi[c]) same = k;
        if (same >= 0) {
            dec_[c] = dec_[same];
            linLo_[c] = linLo_[same];
            linScale_[c] = linScale_[same];
            continue;
        }
        decode_[c].resize(size_t(maxCode) + 1);
        const float range = hi[c] - lo[c], inv = std::fabs(range) > 1e-20f ? 1.0f / range : 1e20f, l = lo[c];
        linLo_[c] = l;
        linScale_[c] = inv * t_.refWhite;
        float* d = decode_[c].data();
        ParallelRange(decode_[c].size(), 4096, [&](size_t b, size_t e) {
            for (size_t i = b; i < e; ++i) d[i] = DecodeSignal(t_, (float(i) - l) * inv);
        });
        dec_[c] = d;
    }
    // Tone curve ratio above the knee (below it the EETF is the identity), sampled in a square-root domain. The SDR curve,
    // of the luminance, has none: it starts at black.
    if (t_.toneMap == ToneCurve::Sdr) {
        toneInv_ = 1.0f / (t_.srcPeak * 2.0f);
        tone_.resize(kTone);
        for (int i = 0; i < kTone; ++i) {
            const float u = float(i) / (kTone - 1);
            tone_[i] = SdrToneRatio(t_, u * u / toneInv_);
        }
    } else if (t_.toneMap == ToneCurve::Eetf) {
        const float maxLum = t_.dstPeakPq / t_.srcPeakPq;
        knee_ = PqToNits(std::max(1.5f * maxLum - 0.5f, 0.0f) * t_.srcPeakPq);
        const float top = t_.srcPeak * 2.0f;  // BT.2020 -> BT.709 can push a channel past the source peak
        toneInv_ = 1.0f / std::max(top - knee_, 1.0f);
        tone_.resize(kTone);
        for (int i = 0; i < kTone; ++i) {
            const float u = float(i) / (kTone - 1), m = knee_ + u * u / toneInv_;
            tone_[i] = Eetf(t_, m) / m;
        }
    }
    enc_.resize(kEnc);
    enc32_.resize(kEnc);
    for (int i = 0; i < kEnc; ++i) {
        const float u = float(i) / (kEnc - 1);
        const uint8_t v = uint8_t(std::clamp(LinearToSrgb(u * u), 0.0f, 1.0f) * 255.0f + 0.5f);
        enc_[i] = v;
        enc32_[i] = v;
    }
}

uint32_t ColorTables::MapBGRA(uint32_t r, uint32_t g, uint32_t b) const
{
    float nits[3] = {dec_[0][std::min(r, maxCode_)], dec_[1][std::min(g, maxCode_)], dec_[2][std::min(b, maxCode_)]};
    if (t_.transfer == SignalTransfer::HLG) {
        const float ys = t_.csc[0][3] * nits[0] + t_.csc[1][3] * nits[1] + t_.csc[2][3] * nits[2];
        const float s = t_.refWhite * std::pow(std::max(ys, 1e-6f), t_.hlgGamma - 1.0f);
        for (float& v : nits) v *= s;
    }
    return MapNits(nits);
}

uint32_t ColorTables::MapLinear(float r, float g, float b) const
{
    const float in[3] = {r, g, b};
    float nits[3];
    // NaN black, infinities held to a finite level (the matrix must not make NaN of them, the encode's index stay in range)
    for (int i = 0; i < 3; ++i) nits[i] = in[i] == in[i] ? std::clamp((in[i] - linLo_[i]) * linScale_[i], -1e9f, 1e9f) : 0.0f;
    return MapNits(nits);
}

float ColorTables::ToneScale(float m) const
{
    const float x = std::min(std::sqrt((m - knee_) * toneInv_), 1.0f) * (kTone - 1);
    const int i = std::min(int(x), kTone - 2);
    return t_.outScale * (tone_[i] + (tone_[i + 1] - tone_[i]) * (x - float(i)));
}

uint32_t ColorTables::MapNits(const float nits[3]) const
{
    if (t_.fit.On()) {  // (an SDR output's: no curve, or the SDR one)
        const float lum = std::max(Luminance(t_, nits), 0.0f);
        const float k = t_.toneMap == ToneCurve::Sdr ? ToneScale(lum) : t_.outScale;
        float c[3];
        for (int i = 0; i < 3; ++i) c[i] = (t_.csc[i][0] * nits[0] + t_.csc[i][1] * nits[1] + t_.csc[i][2] * nits[2]) * k;
        FitGamut(c, lum * k, t_.transfer == SignalTransfer::Linear ? FLT_MAX : std::min({nits[0], nits[1], nits[2]}) * k,
                 t_.transfer == SignalTransfer::Sdr ? std::max({nits[0], nits[1], nits[2]}) * k : lum * k, t_.fit);
        const auto enc = [&](float v) { return uint32_t(enc_[int(std::sqrt(std::clamp(v, 0.0f, 1.0f)) * (kEnc - 1) + 0.5f)]); };
        return 0xFF000000u | (enc(c[0]) << 16) | (enc(c[1]) << 8) | enc(c[2]);
    }
    float rgb[3];
    for (int i = 0; i < 3; ++i) rgb[i] = std::max(t_.csc[i][0] * nits[0] + t_.csc[i][1] * nits[1] + t_.csc[i][2] * nits[2], 0.0f);
    float scale = t_.outScale;
    if (t_.toneMap != ToneCurve::None) {
        const bool sdr = t_.toneMap == ToneCurve::Sdr;
        const float m = sdr ? std::max(Luminance(t_, nits), 0.0f) : std::max({rgb[0], rgb[1], rgb[2]});
        if (sdr || m > knee_) {
            const float x = std::min(std::sqrt((m - knee_) * toneInv_), 1.0f) * (kTone - 1);
            const int i = std::min(int(x), kTone - 2);
            const float f = x - float(i);
            scale *= tone_[i] + (tone_[i + 1] - tone_[i]) * f;
        }
    }
    auto enc = [&](float v) { return uint32_t(enc_[int(std::sqrt(std::clamp(v * scale, 0.0f, 1.0f)) * (kEnc - 1) + 0.5f)]); };
    return 0xFF000000u | (enc(rgb[0]) << 16) | (enc(rgb[1]) << 8) | enc(rgb[2]);
}

#pragma float_control(precise, on, push)
#pragma fp_contract(off)
__m256i ColorTables::MapBGRA8(__m256i r, __m256i g, __m256i b) const
{
    const __m256i vMax = _mm256_set1_epi32(int(maxCode_));
    const __m256 n0 = _mm256_i32gather_ps(dec_[0], _mm256_min_epu32(r, vMax), 4);
    const __m256 n1 = _mm256_i32gather_ps(dec_[1], _mm256_min_epu32(g, vMax), 4);
    const __m256 n2 = _mm256_i32gather_ps(dec_[2], _mm256_min_epu32(b, vMax), 4);
    return MapNits8(n0, n1, n2);
}

__m256i ColorTables::MapLinear8(__m256 r, __m256 g, __m256 b) const
{
    // (sample - lo) * scale, as MapLinear: NaN made 0, infinities held to +-1e9 cd/m²
    const __m256 vLo = _mm256_set1_ps(-1e9f), vHi = _mm256_set1_ps(1e9f);
    auto nits = [&](__m256 v, float lo, float scale) {
        __m256 n = _mm256_mul_ps(_mm256_sub_ps(v, _mm256_set1_ps(lo)), _mm256_set1_ps(scale));
        n = _mm256_and_ps(n, _mm256_cmp_ps(n, n, _CMP_ORD_Q));
        return _mm256_min_ps(_mm256_max_ps(n, vLo), vHi);
    };
    return MapNits8(nits(r, linLo_[0], linScale_[0]), nits(g, linLo_[1], linScale_[1]), nits(b, linLo_[2], linScale_[2]));
}

namespace {
// FitGamut on eight colours.
void FitGamut8(__m256 c[3], __m256 light, __m256 lo, __m256 ref, const GamutFit& fit)
{
    const __m256 vZero = _mm256_setzero_ps(), vOne = _mm256_set1_ps(1.0f), vLeast = _mm256_set1_ps(1.0001f), vTiny = _mm256_set1_ps(1e-6f);
    const auto curve = [&](__m256 x, __m256 reach, float most) {
        const __m256 knee = _mm256_add_ps(_mm256_set1_ps(1 - most), _mm256_div_ps(_mm256_set1_ps(most), reach));
        const __m256 u = _mm256_sub_ps(x, knee);
        const __m256 room = _mm256_mul_ps(_mm256_sub_ps(reach, knee), _mm256_sub_ps(vOne, knee));
        const __m256 bend = _mm256_add_ps(vOne, _mm256_div_ps(_mm256_mul_ps(u, _mm256_sub_ps(reach, vOne)), room));
        return _mm256_blendv_ps(x, _mm256_add_ps(knee, _mm256_div_ps(u, bend)), _mm256_cmp_ps(u, vZero, _CMP_GT_OQ));
    };
    if (fit.low > 1) {
        const __m256 m = _mm256_max_ps(_mm256_max_ps(c[0], c[1]), c[2]), mn = _mm256_min_ps(_mm256_min_ps(c[0], c[1]), c[2]);
        const __m256 a = _mm256_add_ps(light, _mm256_mul_ps(_mm256_sub_ps(m, light), _mm256_set1_ps(kAnchor)));
        const __m256 far = _mm256_sub_ps(a, mn);
        const __m256 reach = _mm256_min_ps(_mm256_set1_ps(fit.low), _mm256_div_ps(far, _mm256_max_ps(_mm256_sub_ps(a, lo), vTiny)));
        __m256 on = _mm256_and_ps(_mm256_cmp_ps(reach, vLeast, _CMP_GT_OQ), _mm256_cmp_ps(a, vTiny, _CMP_GT_OQ));
        if (!_mm256_testz_ps(on, on)) {
            const __m256 d = _mm256_div_ps(far, a), k = _mm256_div_ps(curve(d, reach, kKneeLow), d);
            on = _mm256_and_ps(on, _mm256_cmp_ps(k, vOne, _CMP_LT_OQ));
            for (int i = 0; i < 3; ++i) {
                const __m256 line = _mm256_add_ps(a, _mm256_mul_ps(_mm256_sub_ps(c[i], a), k));
                const __m256 each = _mm256_sub_ps(a, _mm256_mul_ps(a, curve(_mm256_div_ps(_mm256_sub_ps(a, c[i]), a), reach, kKneeLow)));
                c[i] = _mm256_blendv_ps(c[i], _mm256_add_ps(line, _mm256_mul_ps(_mm256_sub_ps(each, line), _mm256_set1_ps(kEachLow))), on);
            }
        }
    }
    if (fit.high > 1) {
        const __m256 m = _mm256_max_ps(_mm256_max_ps(c[0], c[1]), c[2]);
        const __m256 reach = _mm256_min_ps(_mm256_set1_ps(fit.high), _mm256_div_ps(m, _mm256_max_ps(ref, vTiny)));
        __m256 on = _mm256_cmp_ps(reach, vLeast, _CMP_GT_OQ);
        if (!_mm256_testz_ps(on, on)) {
            const __m256 k = _mm256_div_ps(curve(m, reach, kKneeHigh), m);
            on = _mm256_and_ps(on, _mm256_cmp_ps(k, vOne, _CMP_LT_OQ));
            for (int i = 0; i < 3; ++i) {
                const __m256 line = _mm256_mul_ps(c[i], k);
                const __m256 each = curve(c[i], reach, kKneeHigh);
                c[i] = _mm256_blendv_ps(c[i], _mm256_add_ps(line, _mm256_mul_ps(_mm256_sub_ps(each, line), _mm256_set1_ps(kEachHigh))), on);
            }
        }
    }
}
}

__m256i ColorTables::MapNits8(__m256 n0, __m256 n1, __m256 n2) const
{
    const __m256 vZero = _mm256_setzero_ps(), vOne = _mm256_set1_ps(1.0f);
    if (t_.fit.On()) {
        const auto row = [&](float a, float b, float c) {
            return _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(_mm256_set1_ps(a), n0), _mm256_mul_ps(_mm256_set1_ps(b), n1)),
                                 _mm256_mul_ps(_mm256_set1_ps(c), n2));
        };
        const __m256 lum = _mm256_max_ps(vZero, row(t_.csc[0][3], t_.csc[1][3], t_.csc[2][3]));
        __m256 k = _mm256_set1_ps(t_.outScale);
        if (t_.toneMap == ToneCurve::Sdr) {  // (its table begins at 0)
            const __m256 x = _mm256_mul_ps(_mm256_min_ps(vOne, _mm256_sqrt_ps(_mm256_mul_ps(lum, _mm256_set1_ps(toneInv_)))),
                                           _mm256_set1_ps(float(kTone - 1)));
            const __m256i idx = _mm256_min_epi32(_mm256_cvttps_epi32(x), _mm256_set1_epi32(kTone - 2));
            const __m256 t0 = _mm256_i32gather_ps(tone_.data(), idx, 4), t1 = _mm256_i32gather_ps(tone_.data() + 1, idx, 4);
            k = _mm256_mul_ps(k, _mm256_add_ps(t0, _mm256_mul_ps(_mm256_sub_ps(t1, t0), _mm256_sub_ps(x, _mm256_cvtepi32_ps(idx)))));
        }
        __m256 c[3];
        for (int i = 0; i < 3; ++i) c[i] = _mm256_mul_ps(row(t_.csc[i][0], t_.csc[i][1], t_.csc[i][2]), k);
        const __m256 light = _mm256_mul_ps(lum, k);
        FitGamut8(c, light,
                  t_.transfer == SignalTransfer::Linear ? _mm256_set1_ps(FLT_MAX) : _mm256_mul_ps(_mm256_min_ps(_mm256_min_ps(n0, n1), n2), k),
                  t_.transfer == SignalTransfer::Sdr ? _mm256_mul_ps(_mm256_max_ps(_mm256_max_ps(n0, n1), n2), k) : light, t_.fit);
        const auto enc8 = [&](__m256 v) {
            const __m256 s = _mm256_mul_ps(_mm256_sqrt_ps(simd::Clamp(v, vZero, vOne)), _mm256_set1_ps(float(kEnc - 1)));
            return _mm256_i32gather_epi32(reinterpret_cast<const int*>(enc32_.data()), _mm256_cvttps_epi32(_mm256_add_ps(s, _mm256_set1_ps(0.5f))), 4);
        };
        return simd::Bgra(enc8(c[0]), enc8(c[1]), enc8(c[2]));
    }
    // std::max(x, 0.0f) = (x < 0) ? 0 : x -> max_ps(0, x) keeps x when x is NaN, matching the scalar code.
    auto mat = [&](int row) {
        const __m256 p0 = _mm256_mul_ps(_mm256_set1_ps(t_.csc[row][0]), n0);
        const __m256 p1 = _mm256_mul_ps(_mm256_set1_ps(t_.csc[row][1]), n1);
        const __m256 p2 = _mm256_mul_ps(_mm256_set1_ps(t_.csc[row][2]), n2);
        return _mm256_max_ps(vZero, _mm256_add_ps(_mm256_add_ps(p0, p1), p2));
    };
    const __m256 rgb0 = mat(0), rgb1 = mat(1), rgb2 = mat(2);

    __m256 scale = _mm256_set1_ps(t_.outScale);
    if (t_.toneMap != ToneCurve::None) {
        const bool sdr = t_.toneMap == ToneCurve::Sdr;
        __m256 m;
        if (sdr) {
            const __m256 l0 = _mm256_mul_ps(_mm256_set1_ps(t_.csc[0][3]), n0), l1 = _mm256_mul_ps(_mm256_set1_ps(t_.csc[1][3]), n1);
            m = _mm256_max_ps(vZero, _mm256_add_ps(_mm256_add_ps(l0, l1), _mm256_mul_ps(_mm256_set1_ps(t_.csc[2][3]), n2)));
        } else {
            m = _mm256_max_ps(rgb2, _mm256_max_ps(rgb1, rgb0));
        }
        const __m256 vKnee = _mm256_set1_ps(knee_);
        const __m256 above = _mm256_cmp_ps(m, sdr ? _mm256_set1_ps(-1.0f) : vKnee, _CMP_GT_OQ);  // (SDR: every pixel)
        if (!_mm256_testz_ps(above, above)) {
            const __m256 dm = _mm256_blendv_ps(vZero, _mm256_sub_ps(m, vKnee), above);
            const __m256 x = _mm256_mul_ps(_mm256_min_ps(vOne, _mm256_sqrt_ps(_mm256_mul_ps(dm, _mm256_set1_ps(toneInv_)))),
                                           _mm256_set1_ps(float(kTone - 1)));
            const __m256i idx = _mm256_min_epi32(_mm256_cvttps_epi32(x), _mm256_set1_epi32(kTone - 2));
            const __m256 f = _mm256_sub_ps(x, _mm256_cvtepi32_ps(idx));
#if DENEB_NEON
            const simd::Pixels8 at(idx);
            __m256 t0, t1;
            const auto four = [&](int k, float32x4_t& a, float32x4_t& b) {  // tone[i] and tone[i + 1] in one load
                const float32x4_t p = vcombine_f32(vld1_f32(tone_.data() + at.Low(k)), vld1_f32(tone_.data() + at.High(k)));
                const float32x4_t q = vcombine_f32(vld1_f32(tone_.data() + at.Low(k + 1)), vld1_f32(tone_.data() + at.High(k + 1)));
                a = vuzp1q_f32(p, q);
                b = vuzp2q_f32(p, q);
            };
            four(0, t0.lo, t1.lo);
            four(2, t0.hi, t1.hi);
#else
            const __m256 t0 = _mm256_i32gather_ps(tone_.data(), idx, 4);
            const __m256 t1 = _mm256_i32gather_ps(tone_.data() + 1, idx, 4);
#endif
            const __m256 ratio = _mm256_add_ps(t0, _mm256_mul_ps(_mm256_sub_ps(t1, t0), f));
            scale = _mm256_blendv_ps(scale, _mm256_mul_ps(scale, ratio), above);
        }
    }

    const __m256 vEncMax = _mm256_set1_ps(float(kEnc - 1)), vHalf = _mm256_set1_ps(0.5f);
    const int* enc = reinterpret_cast<const int*>(enc32_.data());
    auto encode = [&](__m256 v) {
        const __m256 c = simd::Clamp(_mm256_mul_ps(v, scale), vZero, vOne);
        const __m256i idx = _mm256_cvttps_epi32(_mm256_add_ps(_mm256_mul_ps(_mm256_sqrt_ps(c), vEncMax), vHalf));
        return _mm256_i32gather_epi32(enc, idx, 4);
    };
    return simd::Bgra(encode(rgb0), encode(rgb1), encode(rgb2));
}
#pragma float_control(pop)

bool IccCicpTag(const uint8_t* icc, size_t size, ColorInfo& c, size_t* need)
{
    auto be32 = [&](size_t at) { return uint32_t(icc[at]) << 24 | uint32_t(icc[at + 1]) << 16 | uint32_t(icc[at + 2]) << 8 | icc[at + 3]; };
    size_t want = 132;  // the header and the tag count
    if (size >= want) {
        if (std::memcmp(icc + 36, "acsp", 4) != 0) return false;
        const uint32_t count = be32(128);
        if (count > 1024) return false;
        want = 132 + size_t(count) * 12;
        if (size >= want) {
            for (uint32_t i = 0; i < count; ++i) {
                const size_t e = 132 + size_t(i) * 12;
                if (std::memcmp(icc + e, "cicp", 4) != 0) continue;
                const size_t off = be32(e + 4);
                if (be32(e + 8) < 12 || off > (size_t(1) << 26)) return false;
                want = off + 12;
                if (size < want) break;
                if (std::memcmp(icc + off, "cicp", 4) != 0) return false;  // the tag's type
                c.primaries = icc[off + 8];
                c.transfer = icc[off + 9];
                c.matrix = icc[off + 10];
                c.fullRange = icc[off + 11] != 0;
                return true;
            }
            if (size >= want) return false;  // no cicp tag
        }
    }
    if (need) *need = want;
    return false;
}

std::string ColorDescription(const ColorInfo& c)
{
    if (c.primaries == ColorInfo::kUnspecified && c.transfer == ColorInfo::kUnspecified) return "unspecified (shown as stored)";
    const char* p = PrimariesName(c.primaries);
    const char* t = TransferName(c.transfer);
    std::string s = p ? p : c.primaries == ColorInfo::kUnspecified ? "primaries unspecified" : Format("primaries %u", c.primaries);
    s += ", ";
    s += t ? t : c.transfer == ColorInfo::kUnspecified ? "transfer unspecified" : Format("transfer %u", c.transfer);
    if (c.IsLinearLight()) s += Format(" (%s1.0 = %.0f cd/m\xC2\xB2)", c.linearNits == ColorInfo::kScRgbNits ? "scRGB, " : "", c.linearNits);
    if (c.peakNits > 0) s += Format(", signalled peak %.0f cd/m\xC2\xB2", c.peakNits);
    return s;
}

std::string ColorShortName(const ColorInfo& c)
{
    if (c.transfer == ColorInfo::kPQ) return "HDR PQ";
    if (c.transfer == ColorInfo::kHLG) return "HDR HLG";
    if (c.IsLinearLight()) return c.linearNits == ColorInfo::kScRgbNits ? "HDR scRGB" : "HDR linear";
    if (c.primaries == ColorInfo::kBT2020) return "BT.2020";
    return {};
}

} // namespace deneb
