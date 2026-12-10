// Curves, tone (brightness / contrast) and colour balance (saturation / temperature): the adjustment itself, its
// GPU constants and the CPU AVX2 version of the baked result (pixel by pixel when there are curves).
#include "adjust.h"
#include "simd.h"
#include "util.h"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <memory>
#include <type_traits>

// The result of a saved integer sample is floor(x + 0.5) of a float32 value: a fused multiply-add or a
// reassociation elsewhere would move the odd sample across a rounding boundary and make the CPU reference
// disagree with the shaders (adjust.hlsl works with `precise` for the same reason).
#if defined(_MSC_VER)
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
#endif

namespace deneb {

AdjustParams::AdjustParams(const Adjust& a)
    : gain(1.0f + float(std::clamp(a.contrast, -100, 100)) / 100.0f),
      b(float(std::clamp(a.brightness, -100, 100)) / 200.0f),
      sat(1.0f + float(std::clamp(a.saturation, -100, 100)) / 100.0f),
      hasColor(a.saturation != 0 || a.temperature != 0)
{
    const int temp = std::clamp(a.temperature, -100, 100);
    if (temp != 0) {
        // Warm (+t): boost R, gently warm G, reduce B; cool (-t): the reverse. Normalised by Rec.709 luma so
        // neutral grey keeps its brightness while pure black stays black.
        const float t = float(temp) / 100.0f;
        const float rawR = 1.0f + 0.30f * t;
        const float rawG = 1.0f + 0.04f * t;
        const float rawB = 1.0f - 0.30f * t;
        const float norm = (0.2126f * rawR + 0.7152f * rawG) + 0.0722f * rawB;
        tempR = rawR / norm;
        tempG = rawG / norm;
        tempB = rawB / norm;
    }
}

bool Curve::IsIdentity() const
{
    if (points.empty()) return true;
    if (points.front().x != 0.0f || points.front().y != 0.0f || points.back().x != 1.0f || points.back().y != 1.0f) return false;
    for (const CurvePoint& p : points)
        if (std::fabs(p.y - p.x) > 1e-6f) return false;
    return true;
}

namespace {
// A curve ready to evaluate: the monotone cubic's slopes at its points, worked out once (Fritsch-Carlson, as
// SciPy's PchipInterpolator takes them). It never overshoots between two points, so a curve that rises everywhere
// stays rising. In double precision; the table it fills is what the shaders and the CPU reference share.
struct Pchip {
    std::vector<double> x, y, m;
    explicit Pchip(const Curve& c)
    {
        const size_t n = c.points.size();
        for (const CurvePoint& p : c.points) {
            x.push_back(p.x);
            y.push_back(p.y);
        }
        m.assign(n, 0.0);
        if (n < 2) return;
        const auto h = [&](size_t i) { return x[i + 1] - x[i]; };
        const auto d = [&](size_t i) { return (y[i + 1] - y[i]) / h(i); };
        if (n == 2) {
            m[0] = m[1] = d(0);
            return;
        }
        for (size_t i = 1; i + 1 < n; ++i) {
            const double d0 = d(i - 1), d1 = d(i);
            if (d0 * d1 <= 0.0) continue;  // a peak or a flat: level there
            const double w1 = 2.0 * h(i) + h(i - 1), w2 = h(i) + 2.0 * h(i - 1);
            m[i] = (w1 + w2) / (w1 / d0 + w2 / d1);
        }
        for (const size_t i : {size_t(0), n - 1}) {  // three-point estimate at an end, kept monotone
            const size_t a = i == 0 ? 0 : n - 2, b = i == 0 ? 1 : n - 3;
            const double h0 = h(a), h1 = h(b), d0 = d(a), d1 = d(b);
            double s = ((2.0 * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
            if (s * d0 <= 0.0) s = 0.0;
            else if (d0 * d1 < 0.0 && std::fabs(s) > 3.0 * std::fabs(d0)) s = 3.0 * d0;
            m[i] = s;
        }
    }
    double At(double v) const
    {
        const size_t n = x.size();
        if (n == 0) return v;
        if (n == 1 || v <= x[0]) return y[0];
        if (v >= x[n - 1]) return y[n - 1];
        size_t k = 0;
        while (k + 2 < n && v >= x[k + 1]) ++k;
        const double hk = x[k + 1] - x[k], t = (v - x[k]) / hk, t2 = t * t, t3 = t2 * t;
        const double r = (2.0 * t3 - 3.0 * t2 + 1.0) * y[k] + (t3 - 2.0 * t2 + t) * hk * m[k] + (3.0 * t2 - 2.0 * t3) * y[k + 1] +
                         (t3 - t2) * hk * m[k + 1];
        return std::clamp(r, 0.0, 1.0);
    }
};
}  // namespace

double Curve::At(double x) const { return Pchip(*this).At(x); }

bool AdjustSet::AnyCurve() const
{
    if (HasCurve()) return true;
    for (const RoiAdjust& r : rois)
        if (HasCurves(r.curves)) return true;
    return false;
}

void FillCurveBlock(CurveBlock& block, const Curve curves[kCurveCount], bool rgb)
{
    const Pchip master(curves[kCurveMaster]), red(curves[kCurveRed]), green(curves[kCurveGreen]), blue(curves[kCurveBlue]);
    const Pchip* channel[3] = {&red, &green, &blue};
    for (uint32_t i = 0; i <= kCurveSteps; ++i) {
        const double x = double(i) / kCurveSteps;
        const double m = master.At(x);
        block[i][0] = float(m);
        for (uint32_t c = 1; c < kCurveCount; ++c) block[i][c] = rgb ? float(master.At(channel[c - 1]->At(x))) : float(m);
    }
}

float CurveAt(float v, const CurveBlock& block, uint32_t c)
{
    const float u = v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f;  // NaN -> 0, as clamp() in the shader
    const float f = u * float(kCurveSteps);
    const uint32_t i = std::min(uint32_t(f), kCurveSteps - 1);
    const float fr = f - float(i);
    const float a = block[i][c], b = block[i + 1][c];
    const float y = a + (b - a) * fr;
    return y + (v - u);
}

bool ParseCurve(const std::wstring& text, Curve& out)
{
    out.points.clear();
    std::wstring s = text;
    for (wchar_t& ch : s)
        if (ch == L';') ch = L' ';
    const wchar_t* p = s.c_str();
    float x, y;
    int used = 0;
    while (swscanf(p, L" %f , %f%n", &x, &y, &used) == 2) {
        if (!(x >= 0.0f && x <= 1.0f && y >= 0.0f && y <= 1.0f)) return false;
        out.points.push_back(CurvePoint{x, y});
        p += used;
    }
    while (*p == L' ') ++p;
    if (*p || out.points.size() < 2 || out.points.size() > kMaxCurvePoints) return false;
    std::sort(out.points.begin(), out.points.end(), [](const CurvePoint& a, const CurvePoint& b) { return a.x < b.x; });
    for (size_t i = 1; i < out.points.size(); ++i)
        if (!(out.points[i].x > out.points[i - 1].x)) return false;
    return true;
}

bool ParseRoiCurve(const std::wstring& text, uint32_t w, uint32_t h, RoiAdjust& out, uint32_t& channel)
{
    int x0, y0, x1, y1, used = 0;
    wchar_t ch = 0;
    if (swscanf(text.c_str(), L"%d,%d,%d,%d:%lc:%n", &x0, &y0, &x1, &y1, &ch, &used) != 5 || !used) return false;
    if (!w || !h || x0 < 0 || y0 < 0 || x1 <= x0 || y1 <= y0 || uint32_t(x1) > w || uint32_t(y1) > h) return false;
    const wchar_t* const names = L"mrgb";
    const wchar_t* at = wcschr(names, towlower(ch));
    if (!ch || !at) return false;
    channel = uint32_t(at - names);
    out = RoiAdjust{};
    out.x0 = float(double(x0) / w);
    out.y0 = float(double(y0) / h);
    out.x1 = float(double(x1) / w);
    out.y1 = float(double(y1) / h);
    return ParseCurve(text.substr(size_t(used)), out.curves[channel]);
}

void SampleHistogram(const Image& img, const int* rect, uint32_t bins[768])
{
    std::fill(bins, bins + 768, 0u);
    const uint32_t x0 = rect ? uint32_t(std::clamp(rect[0], 0, int(img.width))) : 0, y0 = rect ? uint32_t(std::clamp(rect[1], 0, int(img.height))) : 0;
    const uint32_t x1 = rect ? uint32_t(std::clamp(rect[2], 0, int(img.width))) : img.width, y1 = rect ? uint32_t(std::clamp(rect[3], 0, int(img.height))) : img.height;
    if (x1 <= x0 || y1 <= y0) return;
    const uint32_t step = std::max(1u, uint32_t(std::ceil(std::sqrt(double(x1 - x0) * (y1 - y0) / 262144.0))));
    const uint32_t planes = img.srcChannels >= 3 ? 3u : 1u, ch = img.channels;
    const float inv = float(1.0 / img.NominalMax());
    for (uint32_t y = y0; y < y1; y += step) {
        const uint8_t* row = img.Row(y);
        for (uint32_t x = x0; x < x1; x += step)
            for (uint32_t c = 0; c < planes; ++c) {
                const size_t i = size_t(x) * ch + c;
                const float s = img.type == PixelType::U8    ? float(row[i])
                                : img.type == PixelType::U16 ? float(reinterpret_cast<const uint16_t*>(row)[i])
                                                             : reinterpret_cast<const float*>(row)[i];
                const float v = s * inv * 256.0f;
                ++bins[c * 256 + (v > 0.0f ? std::min(uint32_t(v), 255u) : 0u)];
            }
    }
}

bool AutoCurves(const Image& img, const int* rect, Curve out[kCurveCount])
{
    for (uint32_t c = 0; c < kCurveCount; ++c) out[c].points.clear();
    const uint32_t x0 = rect ? uint32_t(std::clamp(rect[0], 0, int(img.width))) : 0, y0 = rect ? uint32_t(std::clamp(rect[1], 0, int(img.height))) : 0;
    const uint32_t x1 = rect ? uint32_t(std::clamp(rect[2], 0, int(img.width))) : img.width, y1 = rect ? uint32_t(std::clamp(rect[3], 0, int(img.height))) : img.height;
    if (x1 <= x0 || y1 <= y0) return false;
    const uint32_t step = std::max(1u, uint32_t(std::ceil(std::sqrt(double(x1 - x0) * (y1 - y0) / 262144.0))));
    const uint32_t planes = img.srcChannels >= 3 ? 3u : 1u, ch = img.channels;
    const double nominal = img.NominalMax();
    const float inv = float(1.0 / nominal);
    // The samples (0..1 of the nominal range), pixel by pixel.
    std::vector<float> px;
    px.reserve(size_t((x1 - x0 + step - 1) / step) * ((y1 - y0 + step - 1) / step) * planes);
    for (uint32_t y = y0; y < y1; y += step) {
        const uint8_t* row = img.Row(y);
        for (uint32_t x = x0; x < x1; x += step)
            for (uint32_t c = 0; c < planes; ++c) {
                const size_t i = size_t(x) * ch + c;
                const float s = img.type == PixelType::U8    ? float(row[i])
                                : img.type == PixelType::U16 ? float(reinterpret_cast<const uint16_t*>(row)[i])
                                                             : reinterpret_cast<const float*>(row)[i];
                px.push_back(std::isfinite(s) ? s * inv : 0.0f);
            }
    }
    const size_t n = px.size() / planes;
    if (n < 16) return false;
    // Within this of the diagonal (a code, at least 1/1024) a curve changes nothing.
    const double tol = std::max(1.0 / nominal, 1.0 / 1024);
    // The dark and light colours: the mean colour of the darkest and of the lightest 0.1% of the samples (by luma),
    // which become black and white, so a cast in the shadows and highlights goes while a strongly coloured scene
    // keeps its colours (each channel stretched on its own would turn them).
    const auto luma = [&](size_t i) {
        return planes == 3 ? 0.2126f * px[i * 3] + 0.7152f * px[i * 3 + 1] + 0.0722f * px[i * 3 + 2] : px[i];
    };
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = luma(i);
    const size_t k0 = size_t(double(n) * 0.001), k1 = n - 1 - k0;
    std::nth_element(v.begin(), v.begin() + ptrdiff_t(k0), v.end());
    const float darkL = v[k0];
    std::nth_element(v.begin(), v.begin() + ptrdiff_t(k1), v.end());
    const float lightL = v[k1];
    double dark[3] = {0, 0, 0}, light[3] = {0, 0, 0};
    size_t nd = 0, nl = 0;
    for (size_t i = 0; i < n; ++i) {
        const float l = luma(i);
        if (l <= darkL) {
            for (uint32_t c = 0; c < planes; ++c) dark[c] += px[i * planes + c];
            ++nd;
        }
        if (l >= lightL) {
            for (uint32_t c = 0; c < planes; ++c) light[c] += px[i * planes + c];
            ++nl;
        }
    }
    double lo[3] = {0, 0, 0}, hi[3] = {1, 1, 1};
    bool stretch[3] = {false, false, false};
    for (uint32_t c = 0; c < planes; ++c) {
        dark[c] = std::clamp(dark[c] / double(std::max<size_t>(nd, 1)), 0.0, 1.0);
        light[c] = std::clamp(light[c] / double(std::max<size_t>(nl, 1)), 0.0, 1.0);
        double a = dark[c];
        double b = light[c];
        if (a < tol) a = 0;
        if (b > 1.0 - tol) b = 1;
        if (b - a < std::max(8.0 / nominal, 1.0 / 256)) continue;  // all but flat (or the ends the wrong way round): left alone
        lo[c] = a;
        hi[c] = b;
        stretch[c] = true;
    }
    // Midtones (RGB): the near-neutral ones after the stretch (channels within a quarter of their mean of each other,
    // at most 0.1), their mean per channel brought to their common mean (by at most 0.1). Fewer than 1% of the
    // samples (a strongly coloured scene, a dark green forest): left as they are.
    double mid[3] = {-1, -1, -1}, target = 0;
    if (planes == 3) {
        double sum[3] = {0, 0, 0};
        size_t count = 0;
        for (size_t i = 0; i < n; ++i) {
            double s[3];
            for (uint32_t c = 0; c < 3; ++c) s[c] = (double(px[i * 3 + c]) - lo[c]) / (hi[c] - lo[c]);
            const double m = (s[0] + s[1] + s[2]) / 3.0, chroma = std::max({s[0], s[1], s[2]}) - std::min({s[0], s[1], s[2]});
            if (m < 0.2 || m > 0.8 || chroma > std::min(0.25 * m, 0.1)) continue;
            for (uint32_t c = 0; c < 3; ++c) sum[c] += s[c];
            ++count;
        }
        if (count >= std::max<size_t>(64, n / 100)) {
            for (uint32_t c = 0; c < 3; ++c) mid[c] = sum[c] / double(count);
            target = (mid[0] + mid[1] + mid[2]) / 3.0;
        }
    }
    // Each channel's whole curve: its dark end to black, its midtones (when snapped), its light end to white.
    Curve whole[3];
    bool has[3] = {false, false, false};
    for (uint32_t c = 0; c < planes; ++c) {
        Curve k;
        k.points.push_back(CurvePoint{float(lo[c]), 0.0f});
        if (mid[c] > 0.05 && mid[c] < 0.95) {
            const double y = std::clamp(mid[c] + std::clamp(target - mid[c], -0.1, 0.1), 0.02, 0.98), x = lo[c] + mid[c] * (hi[c] - lo[c]);
            // (a shift under 1/128, two 8-bit codes, is no cast: left out, so T on its own result changes nothing)
            if (std::fabs(y - mid[c]) >= std::max(tol, 1.0 / 128) && x > lo[c] + 0.02 * (hi[c] - lo[c]) && x < hi[c] - 0.02 * (hi[c] - lo[c]))
                k.points.push_back(CurvePoint{float(x), float(y)});
        }
        k.points.push_back(CurvePoint{float(hi[c]), 1.0f});
        if (!stretch[c] && k.points.size() == 2) continue;
        double worst = 0;
        const Pchip f(k);
        for (int i = 0; i <= 256; ++i) worst = std::max(worst, std::fabs(f.At(i / 256.0) - i / 256.0));
        if (worst < tol) continue;  // as good as the diagonal
        whole[c] = k;
        has[c] = true;
    }
    if (planes == 1) {
        out[kCurveMaster] = whole[0];
        return has[0];
    }
    if (!has[0] && !has[1] && !has[2]) return false;
    // RGB: the tone part goes into the master curve, so C shows it (and edits it) in the composite view: from the
    // luma of the dark colour (black) to that of the light colour (white), a straight line. Each channel keeps the
    // rest, its whole curve with the outputs taken back through the master (y -> dark + y * (light - dark)): the
    // master over it gives the whole curve again. A channel whose whole curve is the master's (within a code) has
    // none of its own.
    double lk = 0.2126 * dark[0] + 0.7152 * dark[1] + 0.0722 * dark[2], lw = 0.2126 * light[0] + 0.7152 * light[1] + 0.0722 * light[2];
    if (lk < tol) lk = 0;
    if (lw > 1.0 - tol) lw = 1;
    if (lw - lk < std::max(8.0 / nominal, 1.0 / 256) || (lk == 0 && lw == 1)) {  // no tone to speak of: the channels alone
        for (uint32_t c = 0; c < 3; ++c)
            if (has[c]) out[kCurveRed + c] = whole[c];
        return true;
    }
    Curve master;
    master.points = {CurvePoint{float(lk), 0.0f}, CurvePoint{float(lw), 1.0f}};
    const Pchip m(master);
    for (uint32_t c = 0; c < 3; ++c) {
        Curve rest;
        if (has[c]) {
            rest = whole[c];
            for (CurvePoint& p : rest.points) p.y = float(lk + double(p.y) * (lw - lk));
        } else {  // the channel as it is: the master's inverse
            rest.points = {CurvePoint{0.0f, float(lk)}, CurvePoint{1.0f, float(lw)}};
        }
        const Pchip r(rest);
        double worst = 0;
        for (int i = 0; i <= 256; ++i) worst = std::max(worst, std::fabs(m.At(r.At(i / 256.0)) - m.At(i / 256.0)));
        if (worst >= tol) out[kCurveRed + c] = rest;
    }
    out[kCurveMaster] = master;
    return true;
}

float AdjustValue(float sample, const AdjustParams& p, float invNominal, float nominal, bool integer, const CurveBlock* curve,
                  uint32_t column)
{
    float v = sample * invNominal;
    if (curve) v = CurveAt(v, *curve, column);
    float out = (v - 0.5f) * p.gain + 0.5f + p.b;
    if (integer) out = std::floor(std::clamp(out, 0.0f, 1.0f) * nominal + 0.5f);
    return out;
}

void AdjustRgb(float& r, float& g, float& b, const AdjustParams& p, float invNominal, float nominal, bool integer,
               const CurveBlock* curve)
{
    r = r * invNominal;
    g = g * invNominal;
    b = b * invNominal;
    if (curve) {
        r = CurveAt(r, *curve, 1);
        g = CurveAt(g, *curve, 2);
        b = CurveAt(b, *curve, 3);
    }
    r = (r - 0.5f) * p.gain + 0.5f + p.b;
    g = (g - 0.5f) * p.gain + 0.5f + p.b;
    b = (b - 0.5f) * p.gain + 0.5f + p.b;
    if (p.hasColor) {
        r = r * p.tempR;
        g = g * p.tempG;
        b = b * p.tempB;
        const float luma = (0.2126f * r + 0.7152f * g) + 0.0722f * b;
        r = luma + (r - luma) * p.sat;
        g = luma + (g - luma) * p.sat;
        b = luma + (b - luma) * p.sat;
    }
    if (integer) {
        r = std::floor(std::clamp(r, 0.0f, 1.0f) * nominal + 0.5f);
        g = std::floor(std::clamp(g, 0.0f, 1.0f) * nominal + 0.5f);
        b = std::floor(std::clamp(b, 0.0f, 1.0f) * nominal + 0.5f);
    }
}

bool RoiPixelRect(const RoiAdjust& r, const Image& img, uint32_t uncroppedWidth, uint32_t uncroppedHeight, int cropX, int cropY,
                  int out[4])
{
    if (!img.width || !img.height || !uncroppedWidth || !uncroppedHeight) return false;
    // Normalised (of the uncropped file) -> pixels of img, where the pixel centres lie, rounded half up. A crop
    // is at the file's own scale; a reduced preview shows the same part of it, smaller.
    const double s = img.scale > 1 ? 1.0 / img.scale : 1.0;
    const double cx = cropX * s, cy = cropY * s;
    out[0] = int(std::clamp(std::floor(r.x0 * uncroppedWidth * s + 0.5) - cx, 0.0, double(img.width)));
    out[1] = int(std::clamp(std::floor(r.y0 * uncroppedHeight * s + 0.5) - cy, 0.0, double(img.height)));
    out[2] = int(std::clamp(std::floor(r.x1 * uncroppedWidth * s + 0.5) - cx, 0.0, double(img.width)));
    out[3] = int(std::clamp(std::floor(r.y1 * uncroppedHeight * s + 0.5) - cy, 0.0, double(img.height)));
    return out[2] > out[0] && out[3] > out[1];
}

std::vector<AdjustPixelRect> AdjustPixelRects(const AdjustSet& set, const Image& img, uint32_t uncroppedWidth,
                                              uint32_t uncroppedHeight, int cropX, int cropY)
{
    std::vector<AdjustPixelRect> out;
    for (const RoiAdjust& r : set.rois) {
        int p[4];
        if (!RoiPixelRect(r, img, uncroppedWidth, uncroppedHeight, cropX, cropY, p)) continue;
        out.push_back(AdjustPixelRect{p[0], p[1], p[2], p[3], r.adj, r.curves});
    }
    return out;
}

size_t FillAdjustConstants(AdjustConstants& c, const AdjustSet& set, const Image& img, uint32_t uncroppedWidth,
                           uint32_t uncroppedHeight, int cropX, int cropY, CurveTable* table)
{
    c = AdjustConstants{};
    if (set.Empty() || !img.width || !img.height || !uncroppedWidth || !uncroppedHeight) return 0;
    const bool rgb = img.srcChannels >= 3;  // colour balance applies to RGB images only (keeps screen = saved 1-ch file)
    c.nominal = float(img.NominalMax());
    c.invNominal = 1.0f / c.nominal;
    c.integer = img.type == PixelType::F32 ? 0u : 1u;
    const AdjustParams base(set.base);
    c.baseGain = base.gain;
    c.baseB = base.b;
    c.baseSat = rgb && base.hasColor ? base.sat : 1.0f;
    c.baseHasColor = rgb && base.hasColor ? 1.0f : 0.0f;
    c.baseTempR = rgb && base.hasColor ? base.tempR : 1.0f;
    c.baseTempG = rgb && base.hasColor ? base.tempG : 1.0f;
    c.baseTempB = rgb && base.hasColor ? base.tempB : 1.0f;
    // Curve blocks: the image's first, then each visible region's with curves of its own; curves equal to those of
    // an earlier block share it (a region starts as a copy of the image's).
    const Curve* blocks[kCurveBlocks];
    uint32_t used = 0;
    const auto block = [&](const Curve* curves) -> float {
        if (!HasCurves(curves)) return 0.0f;
        for (uint32_t b = 0; b < used; ++b)
            if (std::equal(curves, curves + kCurveCount, blocks[b])) return float(b + 1);
        blocks[used++] = curves;
        return float(used);
    };
    c.curve = block(set.curves);
    for (const AdjustPixelRect& r : AdjustPixelRects(set, img, uncroppedWidth, uncroppedHeight, cropX, cropY)) {
        if (c.roiCount == kMaxRoiAdjust) break;
        const size_t i = c.roiCount++;
        const AdjustParams p(r.adj);
        const bool hc = rgb && p.hasColor;
        c.rect[i][0] = float(r.x0);
        c.rect[i][1] = float(r.y0);
        c.rect[i][2] = float(r.x1);
        c.rect[i][3] = float(r.y1);
        c.bc[i][0] = p.gain;
        c.bc[i][1] = p.b;
        c.bc[i][2] = hc ? p.sat : 1.0f;
        c.bc[i][3] = hc ? 1.0f : 0.0f;
        c.temp[i][0] = hc ? p.tempR : 1.0f;
        c.temp[i][1] = hc ? p.tempG : 1.0f;
        c.temp[i][2] = hc ? p.tempB : 1.0f;
        c.temp[i][3] = block(r.curves);
    }
    c.curveBlocks = float(used);
    if (table) {
        table->blocks = used;
        for (uint32_t b = 0; b < used; ++b) FillCurveBlock(table->v[b], blocks[b], rgb);
    }
    c.active = 1.0f;
    return sizeof(AdjustConstants);
}

void AdjustHistory::Record(const AdjustSet& before, const AdjustSet& after)
{
    if (before == after) return;
    undo_.push_back(before);
    if (undo_.size() > 64) undo_.pop_front();
    redo_.clear();
}

bool AdjustHistory::Undo(AdjustSet& set)
{
    if (undo_.empty()) return false;
    redo_.push_back(set);
    set = undo_.back();
    undo_.pop_back();
    return true;
}

bool AdjustHistory::Redo(AdjustSet& set)
{
    if (redo_.empty()) return false;
    undo_.push_back(set);
    set = redo_.back();
    redo_.pop_back();
    return true;
}

namespace {

struct VecParams {
    __m256 invNominal, gain, b, sat, tempR, tempG, tempB, nominal;
    bool hasColor;
    bool integer;
};

// Eight samples through tone only: AdjustValue() step for step, so a vector and a loop give the same bits.
inline __m256 Adjust8(__m256 v, const VecParams& p)
{
    const __m256 vHalf = _mm256_set1_ps(0.5f);
    v = _mm256_mul_ps(v, p.invNominal);
    v = _mm256_mul_ps(_mm256_sub_ps(v, vHalf), p.gain);
    v = _mm256_add_ps(_mm256_add_ps(v, vHalf), p.b);
    if (p.integer)
        v = _mm256_floor_ps(_mm256_add_ps(_mm256_mul_ps(simd::Clamp(v, _mm256_setzero_ps(), _mm256_set1_ps(1.0f)), p.nominal), vHalf));
    return v;
}

// Eight RGB pixels through tone + colour balance: AdjustRgb() step for step.
inline void AdjustRgb8(__m256& r, __m256& g, __m256& b, const VecParams& p)
{
    const __m256 vHalf = _mm256_set1_ps(0.5f);
    auto tone = [&](__m256 v) {
        v = _mm256_mul_ps(v, p.invNominal);
        v = _mm256_mul_ps(_mm256_sub_ps(v, vHalf), p.gain);
        return _mm256_add_ps(_mm256_add_ps(v, vHalf), p.b);
    };
    r = tone(r);
    g = tone(g);
    b = tone(b);
    if (p.hasColor) {
        r = _mm256_mul_ps(r, p.tempR);
        g = _mm256_mul_ps(g, p.tempG);
        b = _mm256_mul_ps(b, p.tempB);
        const __m256 lr = _mm256_mul_ps(_mm256_set1_ps(0.2126f), r);
        const __m256 lg = _mm256_mul_ps(_mm256_set1_ps(0.7152f), g);
        const __m256 lb = _mm256_mul_ps(_mm256_set1_ps(0.0722f), b);
        const __m256 luma = _mm256_add_ps(_mm256_add_ps(lr, lg), lb);
        r = _mm256_add_ps(luma, _mm256_mul_ps(_mm256_sub_ps(r, luma), p.sat));
        g = _mm256_add_ps(luma, _mm256_mul_ps(_mm256_sub_ps(g, luma), p.sat));
        b = _mm256_add_ps(luma, _mm256_mul_ps(_mm256_sub_ps(b, luma), p.sat));
    }
    if (p.integer) {
        const __m256 vZero = _mm256_setzero_ps(), vOne = _mm256_set1_ps(1.0f);
        auto quant = [&](__m256 v) {
            return _mm256_floor_ps(_mm256_add_ps(_mm256_mul_ps(simd::Clamp(v, vZero, vOne), p.nominal), vHalf));
        };
        r = quant(r);
        g = quant(g);
        b = quant(b);
    }
}

// Eight stored samples of one channel as floats, and eight back again (an integer result was clamped to its range
// before it was rounded).
template <typename T>
inline __m256 Load8(const T* d);
template <>
inline __m256 Load8<uint8_t>(const uint8_t* d) { return _mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)d))); }
template <>
inline __m256 Load8<uint16_t>(const uint16_t* d) { return _mm256_cvtepi32_ps(_mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i*)d))); }
template <>
inline __m256 Load8<float>(const float* d) { return _mm256_loadu_ps(d); }

template <typename T>
inline __m128i Narrow8(__m256 v);
template <>
inline __m128i Narrow8<uint8_t>(__m256 v)
{
    const __m256i i = _mm256_cvttps_epi32(v);
    __m256i x = _mm256_packs_epi32(i, i);
    x = _mm256_packus_epi16(x, x);  // per 128-bit half: its four samples' bytes, four times over
    return _mm_unpacklo_epi32(_mm256_castsi256_si128(x), _mm256_extracti128_si256(x, 1));  // samples 0..3 and 4..7
}
template <>
inline __m128i Narrow8<uint16_t>(__m256 v)
{
    const __m256i x = _mm256_packus_epi32(_mm256_cvttps_epi32(v), _mm256_cvttps_epi32(v));  // per half: its four samples, twice
    return _mm_unpacklo_epi64(_mm256_castsi256_si128(x), _mm256_extracti128_si256(x, 1));
}

template <typename T>
inline void Store8(T* d, __m256 v);
template <>
inline void Store8<uint8_t>(uint8_t* d, __m256 v) { _mm_storel_epi64((__m128i*)d, Narrow8<uint8_t>(v)); }
template <>
inline void Store8<uint16_t>(uint16_t* d, __m256 v) { _mm_storeu_si128((__m128i*)d, Narrow8<uint16_t>(v)); }
template <>
inline void Store8<float>(float* d, __m256 v) { _mm256_storeu_ps(d, v); }

// count pixels from d, all under one adjustment, in place: whole pixels with AVX2, the rest pixel by pixel.
// T: the sample type, Ch: stored channels per pixel (RGB is stored as RGBA).
template <typename T, uint32_t Ch>
void AdjustSpan(T* d, uint32_t count, const VecParams& v, const AdjustParams& p, float invNominal, float nominal, bool integer)
{
    uint32_t x = 0;
    if constexpr (Ch == 1) {
        for (; x + 8 <= count; x += 8) Store8(d + x, Adjust8(Load8(d + x), v));
    } else if constexpr (std::is_same_v<T, float> && Ch == 2) {
        for (; x + 4 <= count; x += 4) {
            const __m256 src = _mm256_loadu_ps(d + size_t(x) * 2);
            _mm256_storeu_ps(d + size_t(x) * 2, _mm256_blend_ps(Adjust8(src, v), src, 0b10101010));
        }
    } else if constexpr (std::is_same_v<T, float>) {
        // RGBA float: without colour balance, two pixels per vector directly; with colour balance, transpose
        // eight pixels into R/G/B/A planes so saturation/temperature run 8-wide and alpha stays untouched.
        if (!v.hasColor) {
            for (; x + 2 <= count; x += 2) {
                const __m256 src = _mm256_loadu_ps(d + size_t(x) * 4);
                _mm256_storeu_ps(d + size_t(x) * 4, _mm256_blend_ps(Adjust8(src, v), src, 0b10001000));
            }
        } else {
            for (; x + 8 <= count; x += 8) {
                float* px = d + size_t(x) * 4;
                const __m256 v0 = _mm256_loadu_ps(px), v1 = _mm256_loadu_ps(px + 8);
                const __m256 v2 = _mm256_loadu_ps(px + 16), v3 = _mm256_loadu_ps(px + 24);
                const __m256 p0 = _mm256_permute2f128_ps(v0, v2, 0x20), p1 = _mm256_permute2f128_ps(v0, v2, 0x31);
                const __m256 p2 = _mm256_permute2f128_ps(v1, v3, 0x20), p3 = _mm256_permute2f128_ps(v1, v3, 0x31);
                const __m256 t0 = _mm256_unpacklo_ps(p0, p1), t1 = _mm256_unpackhi_ps(p0, p1);
                const __m256 t2 = _mm256_unpacklo_ps(p2, p3), t3 = _mm256_unpackhi_ps(p2, p3);
                __m256 r = _mm256_shuffle_ps(t0, t2, 0x44), g = _mm256_shuffle_ps(t0, t2, 0xEE);
                __m256 b = _mm256_shuffle_ps(t1, t3, 0x44);
                const __m256 a = _mm256_shuffle_ps(t1, t3, 0xEE);
                AdjustRgb8(r, g, b, v);
                const __m256 s0 = _mm256_unpacklo_ps(r, g), s1 = _mm256_unpackhi_ps(r, g);
                const __m256 s2 = _mm256_unpacklo_ps(b, a), s3 = _mm256_unpackhi_ps(b, a);
                const __m256 u0 = _mm256_shuffle_ps(s0, s2, 0x44), u1 = _mm256_shuffle_ps(s0, s2, 0xEE);
                const __m256 u2 = _mm256_shuffle_ps(s1, s3, 0x44), u3 = _mm256_shuffle_ps(s1, s3, 0xEE);
                _mm256_storeu_ps(px, _mm256_permute2f128_ps(u0, u1, 0x20));
                _mm256_storeu_ps(px + 8, _mm256_permute2f128_ps(u2, u3, 0x20));
                _mm256_storeu_ps(px + 16, _mm256_permute2f128_ps(u0, u1, 0x31));
                _mm256_storeu_ps(px + 24, _mm256_permute2f128_ps(u2, u3, 0x31));
            }
        }
    } else if constexpr (std::is_same_v<T, uint8_t> && Ch == 2) {
        const __m128i kEven = _mm_setr_epi8(0, 2, 4, 6, 8, 10, 12, 14, -1, -1, -1, -1, -1, -1, -1, -1);
        const __m128i kGrayAtEven = _mm_setr_epi8(0, -1, 1, -1, 2, -1, 3, -1, 4, -1, 5, -1, 6, -1, 7, -1);
        const __m128i kAlphaAtOdd = _mm_setr_epi8(-1, 1, -1, 3, -1, 5, -1, 7, -1, 9, -1, 11, -1, 13, -1, 15);
        for (; x + 8 <= count; x += 8) {
            uint8_t* px = d + size_t(x) * 2;
            const __m128i src = _mm_loadu_si128((const __m128i*)px);
            const __m128i gray = Narrow8<uint8_t>(Adjust8(_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_shuffle_epi8(src, kEven))), v));
            _mm_storeu_si128((__m128i*)px, _mm_or_si128(_mm_shuffle_epi8(gray, kGrayAtEven), _mm_shuffle_epi8(src, kAlphaAtOdd)));
        }
    } else if constexpr (std::is_same_v<T, uint16_t> && Ch == 2) {
        const __m256i kLow = _mm256_set1_epi32(0xFFFF), kHigh = _mm256_set1_epi32(int(0xFFFF0000u));
        for (; x + 8 <= count; x += 8) {
            uint16_t* px = d + size_t(x) * 2;
            const __m256i src = _mm256_loadu_si256((const __m256i*)px);
            // One pixel per 32-bit lane, its gray sample in the low word: the same layout as the adjusted integers.
            const __m256i gray = _mm256_and_si256(_mm256_cvttps_epi32(Adjust8(_mm256_cvtepi32_ps(_mm256_and_si256(src, kLow)), v)), kLow);
            _mm256_storeu_si256((__m256i*)px, _mm256_or_si256(gray, _mm256_and_si256(src, kHigh)));
        }
    } else if constexpr (std::is_same_v<T, uint8_t>) {
        // RGBA: one pixel per 32-bit lane, R in the low byte.
        const __m256i kFF = _mm256_set1_epi32(0xFF), kAlpha = _mm256_set1_epi32(int(0xFF000000u));
        for (; x + 8 <= count; x += 8) {
            uint8_t* px = d + size_t(x) * 4;
            const __m256i src = _mm256_loadu_si256((const __m256i*)px);
            __m256 fr = _mm256_cvtepi32_ps(_mm256_and_si256(src, kFF));
            __m256 fg = _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(src, 8), kFF));
            __m256 fb = _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(src, 16), kFF));
            AdjustRgb8(fr, fg, fb, v);
            const __m256i r = _mm256_cvttps_epi32(fr), g = _mm256_cvttps_epi32(fg), b = _mm256_cvttps_epi32(fb);
            _mm256_storeu_si256((__m256i*)px,
                _mm256_or_si256(_mm256_and_si256(src, kAlpha),
                                _mm256_or_si256(_mm256_slli_epi32(_mm256_and_si256(g, kFF), 8),
                                                _mm256_or_si256(_mm256_and_si256(r, kFF), _mm256_slli_epi32(_mm256_and_si256(b, kFF), 16)))));
        }
    } else {
        // RGBA, 16-bit: two words per 32-bit lane and two lanes per pixel. R, G, B and A of eight pixels are
        // brought together, adjusted, and laid back out.
        const __m256i kLow = _mm256_set1_epi32(0xFFFF);
        auto even = [](__m256i x) { return _mm256_permute4x64_epi64(_mm256_shuffle_epi32(x, 0x88), 0x08); };
        auto odd = [](__m256i x) { return _mm256_permute4x64_epi64(_mm256_shuffle_epi32(x, 0xDD), 0x08); };
        auto eight = [](const __m256i& lo, const __m256i& hi) {
            return _mm256_inserti128_si256(_mm256_castsi128_si256(_mm256_castsi256_si128(lo)), _mm256_castsi256_si128(hi), 1);
        };
        for (; x + 8 <= count; x += 8) {
            uint16_t* px = d + size_t(x) * 4;
            const __m256i s0 = _mm256_loadu_si256((const __m256i*)px), s1 = _mm256_loadu_si256((const __m256i*)(px + 16));
            const __m256i x0 = _mm256_and_si256(s0, kLow), x1 = _mm256_and_si256(s1, kLow);  // R | B of each pixel
            const __m256i y0 = _mm256_srli_epi32(s0, 16), y1 = _mm256_srli_epi32(s1, 16);    // G | A
            __m256 fr = _mm256_cvtepi32_ps(eight(even(x0), even(x1)));
            __m256 fg = _mm256_cvtepi32_ps(eight(even(y0), even(y1)));
            __m256 fb = _mm256_cvtepi32_ps(eight(odd(x0), odd(x1)));
            AdjustRgb8(fr, fg, fb, v);
            const __m256i r = _mm256_cvttps_epi32(fr), g = _mm256_cvttps_epi32(fg), b = _mm256_cvttps_epi32(fb);
            const __m256i rg = _mm256_or_si256(_mm256_and_si256(r, kLow), _mm256_slli_epi32(_mm256_and_si256(g, kLow), 16));
            const __m256i ba = _mm256_or_si256(_mm256_and_si256(b, kLow), _mm256_slli_epi32(eight(odd(y0), odd(y1)), 16));
            const __m256i lo = _mm256_unpacklo_epi32(rg, ba), hi = _mm256_unpackhi_epi32(rg, ba);
            _mm256_storeu_si256((__m256i*)px, _mm256_permute2x128_si256(lo, hi, 0x20));
            _mm256_storeu_si256((__m256i*)(px + 16), _mm256_permute2x128_si256(lo, hi, 0x31));
        }
    }
    for (; x < count; ++x) {
        T* px = d + size_t(x) * Ch;
        if constexpr (Ch >= 3) {
            float r = float(px[0]), g = float(px[1]), b = float(px[2]);
            AdjustRgb(r, g, b, p, invNominal, nominal, integer);
            px[0] = T(r);
            px[1] = T(g);
            px[2] = T(b);
        } else {
            px[0] = T(AdjustValue(float(px[0]), p, invNominal, nominal, integer));
        }
    }
}

// count pixels from d with curves: pixel by pixel through the scalar functions (a table lookup per sample does not
// vectorise without gathers; this is the reference, the GPU bakes it when there is one).
template <typename T, uint32_t Ch>
void CurveSpan(T* d, uint32_t count, const AdjustParams& p, const CurveBlock& curve, float invNominal, float nominal, bool integer)
{
    for (uint32_t x = 0; x < count; ++x) {
        T* px = d + size_t(x) * Ch;
        if constexpr (Ch >= 3) {
            float r = float(px[0]), g = float(px[1]), b = float(px[2]);
            AdjustRgb(r, g, b, p, invNominal, nominal, integer, &curve);
            px[0] = T(r);
            px[1] = T(g);
            px[2] = T(b);
        } else {
            px[0] = T(AdjustValue(float(px[0]), p, invNominal, nominal, integer, &curve, 0));
        }
    }
}

struct Span {
    uint32_t x0, x1;  // pixels, half-open
    AdjustParams p;
    uint32_t block;  // curve block + 1, 0: none
};

// The stretches of one row that lie under one adjustment each (the last region containing a pixel wins).
uint32_t SpansOfRow(const AdjustConstants& c, uint32_t y, uint32_t width, Span* spans)
{
    const AdjustParams base(c.baseGain, c.baseB, c.baseSat, c.baseTempR, c.baseTempG, c.baseTempB, c.baseHasColor != 0.0f);
    const uint32_t baseBlock = uint32_t(c.curve);
    uint32_t edges[2 * kMaxRoiAdjust + 2];
    uint32_t e = 0, regions = 0;
    edges[e++] = 0;
    for (uint32_t i = 0; i < c.roiCount; ++i) {
        if (y < uint32_t(c.rect[i][1]) || y >= uint32_t(c.rect[i][3])) continue;
        edges[e++] = uint32_t(c.rect[i][0]);
        edges[e++] = uint32_t(c.rect[i][2]);
        ++regions;
    }
    if (!regions) {
        spans[0] = Span{0, width, base, baseBlock};
        return 1;
    }
    edges[e++] = width;
    std::sort(edges, edges + e);
    e = uint32_t(std::unique(edges, edges + e) - edges);
    uint32_t count = 0;
    for (uint32_t j = 0; j + 1 < e; ++j) {
        const uint32_t x = edges[j];
        AdjustParams p = base;
        uint32_t block = baseBlock;
        for (uint32_t i = 0; i < c.roiCount; ++i)
            if (x >= uint32_t(c.rect[i][0]) && x < uint32_t(c.rect[i][2]) && y >= uint32_t(c.rect[i][1]) && y < uint32_t(c.rect[i][3])) {
                p = AdjustParams(c.bc[i][0], c.bc[i][1], c.bc[i][2], c.temp[i][0], c.temp[i][1], c.temp[i][2], c.bc[i][3] != 0.0f);
                block = uint32_t(c.temp[i][3]);
            }
        spans[count++] = Span{x, edges[j + 1], p, block};
    }
    return count;
}

template <typename T>
void AdjustSpans(uint8_t* row, const Span* spans, uint32_t n, uint32_t ch, float invNominal, float nominal, bool integer,
                 const CurveTable& table)
{
    for (uint32_t s = 0; s < n; ++s) {
        const AdjustParams& p = spans[s].p;
        if (spans[s].block) {  // curves: the scalar path; spans without stay on AVX2
            const CurveBlock& curve = table.v[spans[s].block - 1];
            T* d = reinterpret_cast<T*>(row) + size_t(spans[s].x0) * ch;
            const uint32_t count = spans[s].x1 - spans[s].x0;
            switch (ch) {
            case 1: CurveSpan<T, 1>(d, count, p, curve, invNominal, nominal, integer); break;
            case 2: CurveSpan<T, 2>(d, count, p, curve, invNominal, nominal, integer); break;
            default: CurveSpan<T, 4>(d, count, p, curve, invNominal, nominal, integer); break;
            }
            continue;
        }
        const VecParams v{_mm256_set1_ps(invNominal), _mm256_set1_ps(p.gain),  _mm256_set1_ps(p.b),
                          _mm256_set1_ps(p.sat),      _mm256_set1_ps(p.tempR), _mm256_set1_ps(p.tempG),
                          _mm256_set1_ps(p.tempB),    _mm256_set1_ps(nominal), p.hasColor,
                          integer};
        T* d = reinterpret_cast<T*>(row) + size_t(spans[s].x0) * ch;
        const uint32_t count = spans[s].x1 - spans[s].x0;
        switch (ch) {
        case 1: AdjustSpan<T, 1>(d, count, v, p, invNominal, nominal, integer); break;
        case 2: AdjustSpan<T, 2>(d, count, v, p, invNominal, nominal, integer); break;
        default: AdjustSpan<T, 4>(d, count, v, p, invNominal, nominal, integer); break;
        }
    }
}

}  // namespace

void ApplyAdjust(Image& img, const AdjustSet& set, int cropX, int cropY, uint32_t uncroppedWidth, uint32_t uncroppedHeight)
{
    AdjustConstants c;
    const auto table = std::make_unique<CurveTable>();
    if (!FillAdjustConstants(c, set, img, uncroppedWidth ? uncroppedWidth : img.FullWidth(),
                             uncroppedHeight ? uncroppedHeight : img.FullHeight(), cropX, cropY, table.get()))
        return;
    const CurveTable& curve = *table;
    const uint32_t w = img.width, h = img.height, ch = img.channels;
    const bool integer = img.type != PixelType::F32;
    // Rows in parallel; in each, the samples under one adjustment are handled in one go, eight pixels at a time.
    ParallelRange(h, 32, [&](size_t begin, size_t end) {
        Span spans[2 * kMaxRoiAdjust + 1];
        for (size_t y = begin; y < end; ++y) {
            const uint32_t n = SpansOfRow(c, uint32_t(y), w, spans);
            uint8_t* row = img.Row(uint32_t(y));
            switch (img.type) {
            case PixelType::U8: AdjustSpans<uint8_t>(row, spans, n, ch, c.invNominal, c.nominal, integer, curve); break;
            case PixelType::U16: AdjustSpans<uint16_t>(row, spans, n, ch, c.invNominal, c.nominal, integer, curve); break;
            case PixelType::F32: AdjustSpans<float>(row, spans, n, ch, c.invNominal, c.nominal, integer, curve); break;
            }
        }
    });
    img.statsValid = false;
}

std::wstring SignedText(int v)
{
    return (v > 0 ? L"+" : v < 0 ? L"-" : L"") + std::to_wstring(std::abs(v));
}

std::wstring AdjustText(const Adjust& a)
{
    const bool tone = a.brightness != 0 || a.contrast != 0;
    const bool color = a.saturation != 0 || a.temperature != 0;
    std::wstring s;
    if (tone || !color) s = L"B" + SignedText(a.brightness) + L" C" + SignedText(a.contrast);
    if (color) {
        if (!s.empty()) s += L" ";
        s += L"S" + SignedText(a.saturation) + L" T" + SignedText(a.temperature);
    }
    return s;
}

std::wstring CurveText(const Curve curves[kCurveCount])
{
    if (!HasCurves(curves)) return {};
    static const wchar_t* const names[kCurveCount] = {L"", L"R", L"G", L"B"};
    std::wstring channels;
    for (uint32_t c = kCurveRed; c < kCurveCount; ++c)
        if (!curves[c].Empty()) channels += (channels.empty() ? L"" : L" ") + std::wstring(names[c]);
    return channels.empty() ? std::wstring(L"Curve") : L"Curve (" + channels + L")";
}

std::wstring RoiAdjustText(const RoiAdjust& r)
{
    const std::wstring curve = CurveText(r.curves);
    if (r.adj.IsIdentity() && !curve.empty()) return curve;
    return curve.empty() ? AdjustText(r.adj) : AdjustText(r.adj) + L" " + curve;
}

bool ParseRoiAdjust(const std::wstring& text, uint32_t w, uint32_t h, RoiAdjust& out)
{
    int x0, y0, x1, y1, b, c, s = 0, t = 0;
    const int n = swscanf(text.c_str(), L"%d,%d,%d,%d:%d,%d,%d,%d", &x0, &y0, &x1, &y1, &b, &c, &s, &t);
    if (!w || !h || (n != 6 && n != 8)) return false;
    if (x0 < 0 || y0 < 0 || x1 <= x0 || y1 <= y0 || uint32_t(x1) > w || uint32_t(y1) > h) return false;
    out.x0 = float(double(x0) / w);
    out.y0 = float(double(y0) / h);
    out.x1 = float(double(x1) / w);
    out.y1 = float(double(y1) / h);
    out.adj = Adjust{std::clamp(b, -100, 100), std::clamp(c, -100, 100), std::clamp(s, -100, 100), std::clamp(t, -100, 100)};
    return true;
}

} // namespace deneb

#if defined(_MSC_VER)
#pragma float_control(pop)
#endif
