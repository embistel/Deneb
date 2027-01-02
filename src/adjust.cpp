// Curves, levels (black, mid and white with shadows, midtone contrast and highlights), tone (brightness / contrast)
// and colour (R G B balance, hue / saturation):
// the adjustment itself, its GPU constants and the CPU AVX2 version of the baked result (pixel by pixel when there
// are curves or levels).
#include "adjust.h"
#include "simd.h"
#include "util.h"

#include <algorithm>
#include <array>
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
      hasColor(a.HasColor())
{
    // The contrast turns about its pivot p: (v - p) gain + p = (v - 0.5) gain + 0.5 + (p - 0.5)(1 - gain), the last
    // term in b (none without a pivot: the bits of earlier versions).
    if (a.pivot > 0) {
        const float p = float(std::clamp(a.pivot, 1, kLevelsUnit - 1)) / float(kLevelsUnit);
        b = b + (p - 0.5f) * (1.0f - gain);
    }
    MakeColorMatrix(a, m);
}

void MakeColorMatrix(const Adjust& a, float m[9])
{
    // R G B gains: +100 is x1.3 against -100's x0.7, all three divided by their luma, so gray keeps its level. (Further out
    // than that is where a low colour temperature takes them: SetWhiteBalance.)
    const auto gain = [](int v) { return 1.0 + 0.003 * std::clamp(v, kBalanceMin, kBalanceMax); };
    double g[3] = {gain(a.red), gain(a.green), gain(a.blue)};
    const double norm = 0.2126 * g[0] + 0.7152 * g[1] + 0.0722 * g[2];
    for (double& v : g) v /= norm;
    // Hue: the rotation of SVG / CSS hue-rotate (it keeps luma; +120 degrees takes red to green).
    const double t = std::clamp(a.hue, -180, 180) * 3.14159265358979323846 / 180.0, c = std::cos(t), s = std::sin(t);
    const double h[9] = {0.213 + c * 0.787 - s * 0.213, 0.715 - c * 0.715 - s * 0.715, 0.072 - c * 0.072 + s * 0.928,
                         0.213 - c * 0.213 + s * 0.143, 0.715 + c * 0.285 + s * 0.140, 0.072 - c * 0.072 - s * 0.283,
                         0.213 - c * 0.213 - s * 0.787, 0.715 - c * 0.715 + s * 0.715, 0.072 + c * 0.928 + s * 0.072};
    // Saturation: luma + (c - luma) * k.
    const double k = 1.0 + std::clamp(a.saturation, -100, 100) / 100.0, luma[3] = {0.2126, 0.7152, 0.0722};
    double sat[9];
    for (int r = 0; r < 3; ++r)
        for (int col = 0; col < 3; ++col) sat[r * 3 + col] = (r == col ? k : 0.0) + (1.0 - k) * luma[col];
    for (int r = 0; r < 3; ++r)
        for (int col = 0; col < 3; ++col) {
            double v = 0;
            for (int j = 0; j < 3; ++j) v += sat[r * 3 + j] * h[j * 3 + col];
            m[r * 3 + col] = a.HasColor() ? float(v * g[col]) : (r == col ? 1.0f : 0.0f);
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

bool AdjustSet::NeedsCurveTable() const
{
    if (HasCurve() || base.HasLevels()) return true;
    for (const RoiAdjust& r : rois)
        if (HasCurves(r.curves) || r.adj.HasLevels()) return true;
    return false;
}

double LevelsValue(double x, const Adjust& a)
{
    const int black = std::clamp(a.black, 0, kLevelsMaxWhite - kLevelsGap);
    const int white = std::clamp(a.white, black + kLevelsGap / 4, kLevelsMaxWhite);
    const double bp = black / double(kLevelsUnit), wp = white / double(kLevelsUnit);
    double v = std::clamp((x - bp) / (wp - bp), 0.0, 1.0);  // 1. black and white (and with them the exposure)
    if (a.mid != 500) {                                       // 2. the gamma: the mid handle's place comes out at 0.5
        const double r = std::clamp(a.mid, kMidMin, kMidMax) / 1000.0;
        v = std::pow(v, std::log(0.5) / std::log(r));
    }
    if (a.midContrast != 0) {  // 3. an S curve about the middle, black and white where they are
        const double k = std::exp2(std::clamp(a.midContrast, -100, 100) / 100.0 * 1.5);
        v = v < 0.5 ? 0.5 * std::pow(2.0 * v, k) : 1.0 - 0.5 * std::pow(2.0 * (1.0 - v), k);
    }
    if (a.shadow != 0 || a.highlight != 0) {  // 4. a bump at a quarter (shadows) and at three quarters (highlights)
        const double sh = std::clamp(a.shadow, -100, 100) / 100.0, hl = std::clamp(a.highlight, -100, 100) / 100.0;
        const double w = 1.0 - v, top = 0.10546875;  // x (1 - x)^3 at x = 1/4
        const double ws = v * w * w * w / top, wh = v * v * v * w / top;
        v = std::clamp(v + 0.3 * sh * ws + 0.3 * hl * wh, 0.0, 1.0);
    }
    return v;
}

double LevelsGamma(int mid) { return std::log(std::clamp(mid, kMidMin, kMidMax) / 1000.0) / std::log(0.5); }

int MidOfGamma(double gamma)
{
    return std::clamp(int(std::lround(1000.0 * std::pow(0.5, std::clamp(gamma, 0.05, 20.0)))), kMidMin, kMidMax);
}

double LevelsEv(int white, bool linear)
{
    return (linear ? 1.0 : 2.2) * std::log2(double(kLevelsUnit) / std::max(white, 1));
}

int WhiteOfEv(double ev, bool linear)
{
    return std::clamp(int(std::lround(kLevelsUnit * std::exp2(-ev / (linear ? 1.0 : 2.2)))), kLevelsGap, kLevelsMaxWhite);
}

void Expose(Adjust& a, const Adjust& a0, double wp, int top)
{
    const double w0 = std::max(a0.white, 1), b0 = a0.black;
    const double lo = std::max(double(kLevelsGap), w0 > b0 ? w0 * kLevelsGap / (w0 - b0) : double(kLevelsGap));
    const double hi = std::max(double(top), w0);
    const double w = std::clamp(wp * kLevelsUnit, lo, std::max(lo, hi));
    a.white = int(std::lround(w));
    a.black = std::clamp(int(std::lround(b0 * w / w0)), 0, std::max(0, a.white - kLevelsGap));
}

// ---- the white balance
namespace {
// The black body's colours in CIE 1960 uv by mired, and the slope of the line across it there (the isotherm): Robertson,
// "Computation of Correlated Color Temperature and Distribution Temperature", 1968.
struct Isotherm {
    double mired, u, v, slope;
};
constexpr Isotherm kIsotherms[] = {
    {0, 0.18006, 0.26352, -0.24341},   {10, 0.18066, 0.26589, -0.25479},  {20, 0.18133, 0.26846, -0.26876},
    {30, 0.18208, 0.27119, -0.28539},  {40, 0.18293, 0.27407, -0.30470},  {50, 0.18388, 0.27709, -0.32675},
    {60, 0.18494, 0.28021, -0.35156},  {70, 0.18611, 0.28342, -0.37915},  {80, 0.18740, 0.28668, -0.40955},
    {90, 0.18880, 0.28997, -0.44278},  {100, 0.19032, 0.29326, -0.47888}, {125, 0.19462, 0.30141, -0.58204},
    {150, 0.19962, 0.30921, -0.70471}, {175, 0.20525, 0.31647, -0.84901}, {200, 0.21142, 0.32312, -1.0182},
    {225, 0.21807, 0.32909, -1.2168},  {250, 0.22511, 0.33439, -1.4512},  {275, 0.23247, 0.33904, -1.7298},
    {300, 0.24010, 0.34308, -2.0637},  {325, 0.24792, 0.34655, -2.4681},  {350, 0.25591, 0.34951, -2.9641},
    {375, 0.26400, 0.35200, -3.5814},  {400, 0.27218, 0.35407, -4.3633},  {425, 0.28039, 0.35577, -5.3762},
    {450, 0.28863, 0.35714, -6.7262}};
constexpr double kMiredMax = 450, kTintScale = 3000;
constexpr double kNearMired = 0.58;  // whole R G B are within this of any temperature they reach (half of 50 K at 6500 K)

struct Uv {
    double u = 0, v = 0;
};

// The black body at a mired, and the way to green across it (a unit vector).
void Blackbody(double mired, Uv& at, Uv& green)
{
    const double m = std::clamp(mired, 0.0, kMiredMax);
    size_t i = 1;
    while (i + 1 < std::size(kIsotherms) && kIsotherms[i].mired < m) ++i;
    const Isotherm &a = kIsotherms[i - 1], &b = kIsotherms[i];
    const double f = (m - a.mired) / (b.mired - a.mired);
    const double na = std::hypot(1.0, a.slope), nb = std::hypot(1.0, b.slope);
    at = {a.u + (b.u - a.u) * f, a.v + (b.v - a.v) * f};
    green = {-1.0 / na + (1.0 / na - 1.0 / nb) * f, -a.slope / na + (a.slope / na - b.slope / nb) * f};
    const double n = std::hypot(green.u, green.v);
    green.u /= n;
    green.v /= n;
}

Uv UvOfRgb(const double c[3])  // of a linear sRGB colour
{
    const double x = 0.4124564 * c[0] + 0.3575761 * c[1] + 0.1804375 * c[2], y = 0.2126729 * c[0] + 0.7151522 * c[1] + 0.0721750 * c[2];
    const double z = 0.0193339 * c[0] + 0.1191920 * c[1] + 0.9503041 * c[2], s = x + 15.0 * y + 3.0 * z;
    return {4.0 * x / s, 6.0 * y / s};
}

void RgbOfUv(const Uv& p, double c[3])  // at Y 1
{
    const double x = 1.5 * p.u / p.v, z = (4.0 - p.u - 10.0 * p.v) / (2.0 * p.v);
    c[0] = 3.2404542 * x - 1.5371385 - 0.4985314 * z;
    c[1] = -0.9692660 * x + 1.8760108 + 0.0415560 * z;
    c[2] = 0.0556434 * x - 0.2040259 + 1.0572252 * z;
}

// The mired whose isotherm a colour lies on, and how far across (D65's own distance from the black body not taken off).
// A colour bluer than the hottest black body: that one's isotherm, 0 (and the last one's past the warm end).
WhiteBalance OnBlackbody(const Uv& p)
{
    const auto side = [&](double m) {
        Uv at, green;
        Blackbody(m, at, green);
        return (p.u - at.u) * green.v - (p.v - at.v) * green.u;
    };
    double lo = 0, hi = kMiredMax;
    for (int i = 0; i < 40; ++i) {
        const double m = 0.5 * (lo + hi);
        if (side(m) > 0) lo = m;  // it is warmer than that
        else hi = m;
    }
    Uv at, green;
    Blackbody(0.5 * (lo + hi), at, green);
    return {0.5 * (lo + hi), -((p.u - at.u) * green.u + (p.v - at.v) * green.v) * kTintScale};
}

const WhiteBalance& Daylight()  // D65, sRGB's white: where the balance is 0
{
    static const WhiteBalance wb = [] {
        const double white[3] = {1, 1, 1};
        return OnBlackbody(UvOfRgb(white));
    }();
    return wb;
}

Uv UvOfLight(const WhiteBalance& wb)
{
    Uv at, green;
    Blackbody(wb.mired, at, green);
    const double off = -(wb.tint + Daylight().tint) / kTintScale;
    return {at.u + green.u * off, at.v + green.v * off};
}

// The gains that make that light white, on the values as stored (any common factor); false: not with R G B's range.
bool GainsOf(const WhiteBalance& wb, double power, double gain[3])
{
    double light[3];
    RgbOfUv(UvOfLight(wb), light);
    for (int c = 0; c < 3; ++c) {
        if (!(light[c] > 0)) return false;
        gain[c] = std::pow(light[c], -1.0 / power);
    }
    const double most = std::max({gain[0], gain[1], gain[2]}), least = std::min({gain[0], gain[1], gain[2]});
    return most * (1.0 + 0.003 * kBalanceMin) < least * (1.0 + 0.003 * kBalanceMax);
}

double GridOf(int kelvin) { return kelvin < 7000 ? 50 : kelvin < 10000 ? 100 : kelvin < 16000 ? 250 : kelvin < 25000 ? 500 : kelvin < 36000 ? 1000 : 2000; }
}  // namespace

double MiredOf(int kelvin) { return kelvin == kNeutralKelvin ? Daylight().mired : 1e6 / std::max(kelvin, 1); }

bool BalanceOf(WhiteBalance wb, bool linear, double rgb[3])
{
    double gain[3];
    if (!GainsOf(wb, linear ? 1.0 : 2.2, gain)) return false;
    const double k = 3.0 / (gain[0] + gain[1] + gain[2]);
    for (int c = 0; c < 3; ++c) rgb[c] = (k * gain[c] - 1.0) / 0.003;
    return true;
}

WhiteBalance WhiteBalanceOf(const Adjust& a, bool linear)
{
    const int v[3] = {a.red, a.green, a.blue};
    double light[3];
    for (int c = 0; c < 3; ++c) light[c] = std::pow(1.0 + 0.003 * std::clamp(v[c], kBalanceMin, kBalanceMax), linear ? -1.0 : -2.2);
    WhiteBalance wb = OnBlackbody(UvOfRgb(light));
    wb.tint -= Daylight().tint;
    return wb;
}

void SetWhiteBalance(Adjust& a, WhiteBalance wb, bool linear)
{
    const double power = linear ? 1.0 : 2.2, neutral = Daylight().mired;
    wb.mired = std::clamp(wb.mired, 0.0, kMiredMax);
    if (std::fabs(wb.mired - neutral) < 0.1 && std::fabs(wb.tint) < 0.5) {
        a.red = a.green = a.blue = 0;
        return;
    }
    double gain[3];
    if (!GainsOf(wb, power, gain)) {  // out of reach: as far that way as they go
        double in = neutral, out = wb.mired;
        for (int i = 0; i < 30; ++i) {
            wb.mired = 0.5 * (in + out);
            (GainsOf(wb, power, gain) ? in : out) = wb.mired;
        }
        wb.mired = in;
        if (!GainsOf(wb, power, gain)) return;  // (a tint beyond all use)
    }
    // The whole numbers nearest to it, as it is shown: in the temperature's tolerance (kNearMired) and half a tint. A
    // common factor of the gains changes nothing, so their sum is free: it is tried a little about where it stands (to a
    // multiple of 30, so that many steps do not make it wander), which puts them several times closer than rounding alone.
    const Uv want = UvOfLight(wb);
    Uv before, after, green, skip;
    Blackbody(wb.mired - 0.5, before, skip);
    Blackbody(wb.mired + 0.5, after, skip);
    Blackbody(wb.mired, skip, green);
    const double across = std::max(std::fabs((after.u - before.u) * green.v - (after.v - before.v) * green.u), 1e-7);  // uv a mired, along
    const double total = gain[0] + gain[1] + gain[2];
    const double most = std::max({gain[0], gain[1], gain[2]}), least = std::min({gain[0], gain[1], gain[2]});
    const double lo = (1.0 + 0.003 * kBalanceMin) / least, hi = (1.0 + 0.003 * kBalanceMax) / most;
    const double sum = 30.0 * std::round((a.red + a.green + a.blue) / 30.0);
    double best = 1e9;
    int found[3] = {};
    for (int o = -8; o <= 8; ++o) {
        const double k = std::clamp((3.0 + 0.003 * (sum + o)) / total, lo, hi);
        for (int corner = 0; corner < 8; ++corner) {
            int v[3];
            double light[3];
            for (int c = 0; c < 3; ++c) {
                v[c] = std::clamp(int(std::floor((k * gain[c] - 1.0) / 0.003)) + (corner >> c & 1), kBalanceMin, kBalanceMax);
                light[c] = std::pow(1.0 + 0.003 * v[c], -power);
            }
            const Uv p = UvOfRgb(light);
            const double du = p.u - want.u, dv = p.v - want.v;
            const double off = std::max(std::fabs(du * green.v - dv * green.u) / across / kNearMired, std::fabs(du * green.u + dv * green.v) * kTintScale / 0.5) +
                               0.005 * std::abs(o);
            if (off < best) {
                best = off;
                std::copy(v, v + 3, found);
            }
        }
    }
    a.red = found[0];
    a.green = found[1];
    a.blue = found[2];
}

double KelvinScale::Mired(int kelvin) const
{
    if (!asShot) return MiredOf(kelvin);
    return Daylight().mired + 1e6 / std::max(kelvin, 1) - 1e6 / asShot;
}

int KelvinScale::Min() const
{
    return asShot ? int(std::lround(1e5 / (MiredOf(kKelvinMin) - Mired(asShot) + 1e6 / asShot))) * 10 : kKelvinMin;
}

int KelvinScale::Max() const
{
    if (!asShot) return kKelvinMax;
    const double m = MiredOf(kKelvinMax) - Mired(asShot) + 1e6 / asShot;
    return m > 1e6 / kKelvinMax ? std::min(int(std::lround(1e5 / m)) * 10, kKelvinMax) : kKelvinMax;
}

int KelvinScale::Shown(double mired) const
{
    if (std::fabs(mired - Daylight().mired) < kNearMired) return Neutral();
    if (asShot) mired += 1e6 / asShot - Daylight().mired;
    const double k = std::clamp(1e6 / std::max(mired, 1.0), double(Min()), double(Max()));
    const double grid = GridOf(int(k)), on = std::round(k / grid) * grid;
    if (std::fabs(1e6 / on - 1e6 / k) < kNearMired) return int(on);
    const double fine = k < 10000 ? 10 : 100;
    return int(std::lround(k / fine) * fine);
}

int KelvinScale::Step(int kelvin, int n) const
{
    const int lo = Min(), hi = Max();
    int k = std::clamp(kelvin, lo, hi);
    for (; n > 0 && k < hi; --n) {
        const int grid = int(GridOf(k));
        k = (k / grid + 1) * grid;
    }
    for (; n < 0 && k > lo; ++n) {
        const int grid = int(GridOf(k - 1));
        k = (k - 1) / grid * grid;
    }
    return std::clamp(k, lo, hi);
}

WhiteBalance LightOfXyz(const double xyz[3])
{
    const double s = xyz[0] + 15.0 * xyz[1] + 3.0 * xyz[2];
    if (!(s > 0)) return {};
    WhiteBalance wb = OnBlackbody({4.0 * xyz[0] / s, 6.0 * xyz[1] / s});
    wb.tint -= Daylight().tint;
    return wb;
}

// The X square's exposure (EV a 20th of the value, through linear light) as the white point; its gamma (2 to the 50th
// of the value, v^(1/gamma)) as the mid handle's place: r = 0.5^gamma comes out at 0.5.
void LevelsFromExposure(Adjust& a, int exposure, int gamma)
{
    if (exposure) a.white = WhiteOfEv(std::clamp(exposure, -100, 100) / 20.0, false);
    if (gamma) a.mid = MidOfGamma(std::exp2(std::clamp(gamma, -100, 100) / 50.0));
}

// The H square's light at its strongest: (2 S / 100) u w^2 for shadows up (S / 100 down), its top at a third, 4/27 of
// it; (H / 100) u^2 w for highlights up (2 H / 100 down). The levels' bumps top at 0.3 of their value: the same tops.
void LevelsFromLight(Adjust& a, int highlights, int shadows)
{
    const double k = 100.0 * (4.0 / 27.0) / 0.3;
    const int s = std::clamp(shadows, -100, 100), h = std::clamp(highlights, -100, 100);
    if (s) a.shadow = std::clamp(int(std::lround(k * (s > 0 ? 2.0 * s : double(s)) / 100.0)), -100, 100);
    if (h) a.highlight = std::clamp(int(std::lround(k * (h < 0 ? 2.0 * h : double(h)) / 100.0)), -100, 100);
}

double AdjustHeadroom(const Image& img)
{
    if (img.type != PixelType::F32 || !img.statsValid || img.IsRawBayer()) return 1.0;
    const uint32_t colorCh = std::min(img.isGray ? 1u : 3u, img.channels);
    float mx = 0;
    for (uint32_t c = 0; c < colorCh; ++c) mx = std::max(mx, img.maxV[c]);
    const double h = double(mx) / AdjustMax(img);
    if (!std::isfinite(h) || h <= 1.001) return 1.0;  // (a float file's white rounded a hair over 1 is none)
    return std::min(h, kLevelsMaxWhite / double(kLevelsUnit));
}

double CurveDomain(const AdjustSet& set, const Image& img)
{
    bool levels = set.base.HasLevels();
    for (const RoiAdjust& r : set.rois) levels = levels || r.adj.HasLevels();
    return levels ? AdjustHeadroom(img) : 1.0;
}

namespace {
// A curve past 1 (a float image's headroom): its end's height and the excess, as CurveAt carries a value past the
// table's domain.
inline double Past(const Pchip& p, double x) { return x <= 1.0 ? p.At(x) : p.At(1.0) + (x - 1.0); }
}  // namespace

void FillCurveBlock(CurveBlock& block, const Curve curves[kCurveCount], const Adjust& levels, bool rgb, double domain, bool cmyk)
{
    const Pchip master(curves[kCurveMaster]), red(curves[kCurveRed]), green(curves[kCurveGreen]), blue(curves[kCurveBlue]);
    const Pchip k(cmyk ? curves[kCurveK] : Curve{});
    const Pchip* channel[3] = {&red, &green, &blue};
    const bool lv = levels.HasLevels(), hasK = cmyk && !curves[kCurveK].Empty();
    const auto out = [&](double v) { return float(lv ? LevelsValue(v, levels) : v); };
    for (uint32_t i = 0; i <= kCurveSteps; ++i) {
        const double x = domain == 1.0 ? double(i) / kCurveSteps : double(i) * domain / kCurveSteps;
        const double m = Past(master, x);
        block[i][0] = hasK ? out(Past(master, Past(k, x))) : out(m);
        for (uint32_t c = 1; c < 4; ++c) block[i][c] = rgb ? out(Past(master, Past(*channel[c - 1], x))) : out(m);
    }
}

struct ToneMap::Impl {
    Adjust levels, tone;
    bool rgb = false;
    std::unique_ptr<Pchip> master, channel[3];
    std::vector<double> table[3];  // master over channel at x = i / kTable, 0..1
    static constexpr uint32_t kTable = 4096;
    AdjustParams p;
};

ToneMap::ToneMap(const Adjust& a, const Curve* curves, bool rgb) : impl_(std::make_unique<Impl>())
{
    Impl& m = *impl_;
    m.levels = a;
    m.tone = a;
    m.tone.hue = m.tone.saturation = m.tone.red = m.tone.green = m.tone.blue = 0;
    m.p = AdjustParams(m.tone);
    m.rgb = rgb;
    static const Curve kNone[kCurveCount];
    if (!curves) curves = kNone;
    m.master = std::make_unique<Pchip>(curves[kCurveMaster]);
    for (uint32_t c = 0; c < 3; ++c) m.channel[c] = std::make_unique<Pchip>(rgb ? curves[kCurveRed + c] : Curve{});
    for (uint32_t c = 0; c < 3; ++c) {
        m.table[c].resize(Impl::kTable + 1);
        for (uint32_t i = 0; i <= Impl::kTable; ++i) m.table[c][i] = m.master->At(m.channel[c]->At(double(i) / Impl::kTable));
    }
}

ToneMap::~ToneMap() = default;

double ToneMap::Curved(uint32_t c, double x) const
{
    const Impl& m = *impl_;
    c = std::min(c, 2u);
    if (!(x >= 0.0)) return 0.0;
    if (x > 1.0) return Past(*m.master, Past(*m.channel[c], x));
    const double f = x * Impl::kTable;
    const uint32_t i = std::min(uint32_t(f), Impl::kTable - 1);
    const double t = f - i;
    return m.table[c][i] + (m.table[c][i + 1] - m.table[c][i]) * t;
}

double ToneMap::Leveled(uint32_t c, double x) const
{
    const double v = Curved(c, x);
    return impl_->levels.HasLevels() ? LevelsValue(v, impl_->levels) : v;
}

double ToneMap::Out(uint32_t c, double x) const
{
    const AdjustParams& p = impl_->p;
    return (Leveled(c, x) - 0.5) * p.gain + 0.5 + p.b;
}

void ChannelTones(const AdjustSet& set, uint32_t steps, std::vector<double> out[3])
{
    Adjust gains;
    gains.red = set.base.red;
    gains.green = set.base.green;
    gains.blue = set.base.blue;
    float m[9];
    MakeColorMatrix(gains, m);  // with no hue or saturation: the gains alone, on its diagonal
    const ToneMap tone(set.base, set.curves, true);
    for (uint32_t c = 0; c < 3; ++c) {
        out[c].resize(size_t(steps) + 1);
        for (uint32_t i = 0; i <= steps; ++i) out[c][i] = tone.Out(c, double(i) / steps) * m[c * 4];
    }
}

float CurveAt(float v, const CurveBlock& block, uint32_t c, float domain, float invDomain)
{
    const float s = v * invDomain;
    const float u = s > 0.0f ? (s < 1.0f ? s : 1.0f) : 0.0f;  // NaN -> 0, as clamp() in the shader
    const float f = u * float(kCurveSteps);
    const uint32_t i = std::min(uint32_t(f), kCurveSteps - 1);
    const float fr = f - float(i);
    const float a = block[i][c], b = block[i + 1][c];
    const float y = a + (b - a) * fr;
    const float o = v - u * domain;
    return y + o;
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
    const wchar_t* const names = L"mrgbk";  // k: a CMYK picture's K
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

void SampleHistogram(const Image& img, const int* rect, uint32_t bins[kHistogramBins])
{
    std::fill(bins, bins + kHistogramBins, 0u);
    const uint32_t x0 = rect ? uint32_t(std::clamp(rect[0], 0, int(img.width))) : 0, y0 = rect ? uint32_t(std::clamp(rect[1], 0, int(img.height))) : 0;
    const uint32_t x1 = rect ? uint32_t(std::clamp(rect[2], 0, int(img.width))) : img.width, y1 = rect ? uint32_t(std::clamp(rect[3], 0, int(img.height))) : img.height;
    if (x1 <= x0 || y1 <= y0) return;
    const uint32_t step = std::max(1u, uint32_t(std::ceil(std::sqrt(double(x1 - x0) * (y1 - y0) / 262144.0))));
    // CMYK: the light each of C, M, Y, K leaves (top - ink), what its curve takes (ApplyAdjust), K's the fourth plane.
    const bool cmyk = img.IsCmyk() && img.channels == 4;
    const uint32_t planes = cmyk ? 4u : img.srcChannels >= 3 ? 3u : 1u, ch = img.channels;
    const double top = AdjustMax(img);
    const float inv = float(1.0 / top);
    // A camera RAW's mosaic has one sample a pixel: its samples are those of the demosaiced pixel, as drawn.
    const bool raw = img.IsRawBayer();
    for (uint32_t y = y0; y < y1; y += step) {
        const uint8_t* row = img.Row(y);
        for (uint32_t x = x0; x < x1; x += step) {
            uint16_t rgb[3];
            if (raw) DemosaicRawPixel(img, x, y, rgb);
            for (uint32_t c = 0; c < planes; ++c) {
                float s;
                if (raw) s = float(rgb[c]);
                else {
                    const size_t i = size_t(x) * ch + c;
                    s = img.type == PixelType::U8    ? float(row[i])
                        : img.type == PixelType::U16 ? float(reinterpret_cast<const uint16_t*>(row)[i])
                                                    : reinterpret_cast<const float*>(row)[i];
                    if (cmyk) s = float(top) - s;
                }
                const float v = s * inv * 256.0f;
                ++bins[c * 256 + (v > 0.0f ? std::min(uint32_t(v), 255u) : 0u)];
            }
        }
    }
}

void SampleTones(const Image& img, const int* rect, ToneSamples& out)
{
    out = ToneSamples{};
    const uint32_t x0 = rect ? uint32_t(std::clamp(rect[0], 0, int(img.width))) : 0, y0 = rect ? uint32_t(std::clamp(rect[1], 0, int(img.height))) : 0;
    const uint32_t x1 = rect ? uint32_t(std::clamp(rect[2], 0, int(img.width))) : img.width, y1 = rect ? uint32_t(std::clamp(rect[3], 0, int(img.height))) : img.height;
    if (x1 <= x0 || y1 <= y0 || img.pixels.empty()) return;
    const uint32_t step = std::max(1u, uint32_t(std::ceil(std::sqrt(double(x1 - x0) * (y1 - y0) / 262144.0))));
    const uint32_t planes = img.srcChannels >= 3 ? 3u : 1u, ch = img.channels;
    const double top = AdjustMax(img);
    const float inv = float(1.0 / top);
    const bool raw = img.IsRawBayer();  // one sample a pixel: the demosaiced pixel's channels
    // CMYK: the light each of C, M, Y leaves with K's over it ((top - ink) (top - K) / top): the levels act on all four
    // inks, and a page of K alone has its tones there.
    const bool cmyk = img.IsCmyk() && ch == 4;
    const size_t count = size_t((x1 - x0 + step - 1) / step) * ((y1 - y0 + step - 1) / step);
    out.planes = planes;
    for (uint32_t c = 0; c < planes; ++c) out.v[c].reserve(count);
    float most = 0;
    for (uint32_t y = y0; y < y1; y += step) {
        const uint8_t* row = img.Row(y);
        for (uint32_t x = x0; x < x1; x += step) {
            uint16_t rgb[3];
            if (raw) DemosaicRawPixel(img, x, y, rgb);
            const auto at = [&](size_t i) {
                return img.type == PixelType::U8    ? float(row[i])
                       : img.type == PixelType::U16 ? float(reinterpret_cast<const uint16_t*>(row)[i])
                                                   : reinterpret_cast<const float*>(row)[i];
            };
            const float kLight = cmyk ? float(top) - at(size_t(x) * ch + 3) : 0.0f;
            for (uint32_t c = 0; c < planes; ++c) {
                float s;
                if (raw) s = float(rgb[c]);
                else {
                    s = at(size_t(x) * ch + c);
                    if (cmyk) s = (float(top) - s) * kLight * inv;
                }
                const float v = std::isfinite(s) ? s * inv : 0.0f;
                most = std::max(most, v);
                out.v[c].push_back(v);
            }
        }
    }
    out.most = most;
}

bool AutoLevels(const ToneSamples& s, double clip, int& black, int& white)
{
    if (s.Empty()) return false;
    std::vector<float> all;
    for (uint32_t c = 0; c < s.planes; ++c) all.insert(all.end(), s.v[c].begin(), s.v[c].end());
    const size_t n = all.size();
    if (n < 16) return false;
    const size_t k0 = std::min(n - 1, size_t(double(n) * std::clamp(clip, 0.0, 0.2))), k1 = n - 1 - k0;
    std::nth_element(all.begin(), all.begin() + ptrdiff_t(k0), all.end());
    const double lo = std::max(0.0f, all[k0]);
    std::nth_element(all.begin(), all.begin() + ptrdiff_t(k1), all.end());
    const double hi = all[k1];
    if (!(hi - lo >= 1.0 / 4096)) return false;  // all but flat: nothing to stretch
    white = std::clamp(int(std::lround(hi * kLevelsUnit)), kLevelsGap, kLevelsMaxWhite);
    black = std::clamp(int(std::lround(lo * kLevelsUnit)), 0, white - kLevelsGap);
    return true;
}

bool AutoWhiteBalance(const ToneSamples& s, const ToneMap& tones, bool linear, WhiteBalance& wb, double& share)
{
    wb = {Daylight().mired, 0.0};
    share = 0;
    if (s.planes != 3 || s.Empty()) return false;
    // In linear light. Out of it: what is clipped (its colour is not the light's) and what is next to black (noise).
    constexpr double kTop = 0.98, kDark = 0.04, kLeast = 0.004;  // of white, as stored with a gamma of 2.2
    const double power = linear ? 1.0 : 2.2, top = std::pow(kTop, 2.2), dark = std::pow(kDark, 2.2), least = std::pow(kLeast, 2.2);
    const size_t n = s.v[0].size(), step = std::max<size_t>(1, n / 65536);
    std::vector<std::array<double, 3>> q;
    q.reserve(n / step + 1);
    const double clipped = (linear ? top : kTop) * std::max(1.0, double(s.most));  // (past 1 in an HDR image's headroom)
    for (size_t i = 0; i < n; i += step) {
        if (std::max({s.v[0][i], s.v[1][i], s.v[2][i]}) >= clipped) continue;
        std::array<double, 3> p;
        for (uint32_t c = 0; c < 3; ++c) p[c] = std::pow(std::max(tones.Out(c, s.v[c][i]), 0.0), power);
        if (std::max({p[0], p[1], p[2]}) > dark && std::min({p[0], p[1], p[2]}) > least) q.push_back(p);
    }
    if (q.size() < 50) return false;
    // Each sample: its colour (ln r/g and ln b/g), and what it counts: its light squared, all alike in the brightest 1%.
    struct Sample {
        double rg, bg, weight;
        double part[3];  // r g b over their mean
    };
    std::vector<double> light(q.size());
    for (size_t i = 0; i < q.size(); ++i) light[i] = (q[i][0] + q[i][1] + q[i][2]) / 3.0;
    std::vector<double> order = light;
    const size_t bright = size_t(0.99 * double(order.size() - 1));
    std::nth_element(order.begin(), order.begin() + ptrdiff_t(bright), order.end());
    const double full = order[bright];
    std::vector<Sample> samples(q.size());
    double all = 0, shades[3] = {};
    for (size_t i = 0; i < q.size(); ++i) {
        const std::array<double, 3>& p = q[i];
        const double w = std::min(light[i] / full, 1.0);
        samples[i] = {std::log(p[0] / p[1]), std::log(p[2] / p[1]), w * w, {p[0] / light[i], p[1] / light[i], p[2] / light[i]}};
        all += w * w;
        for (int c = 0; c < 3; ++c) shades[c] += std::pow(p[size_t(c)] / full, 6.0);
    }
    // The light of the samples that are near to gray under a light of colour e, `reach` wide, by its colour (sum), and
    // what they count together.
    const auto gather = [&](const double e[3], double reach, double sum[3]) {
        const double rg = std::log(e[0] / e[1]), bg = std::log(e[2] / e[1]), k = -0.5 / (reach * reach);
        double count = 0;
        for (const Sample& p : samples) {
            const double a = p.rg - rg, b = p.bg - bg, far = k * (a * a + b * b - a * b);
            if (far < -16.0) continue;
            const double w = p.weight * std::exp(far);
            count += w;
            for (int c = 0; c < 3; ++c) sum[c] += w * p.part[c];
        }
        return count;
    };
    constexpr double kFrom = 0.3, kTo = 0.1;
    constexpr int kSteps = 10;
    double best = -1;
    WhiteBalance found;
    for (int start = 0; start < 2; ++start) {
        double e[3] = {1, 1, 1};
        if (start == 1)
            for (int c = 0; c < 3; ++c) e[c] = std::pow(shades[c], 1.0 / 6.0);
        for (int i = 0; i < kSteps; ++i) {
            const double reach = kFrom * std::pow(kTo / kFrom, double(i) / (kSteps - 1));
            double sum[3] = {};
            gather(e, reach, sum);
            if (!(std::min({sum[0], sum[1], sum[2]}) > 1e-9 * all)) break;  // (none near it)
            std::copy(sum, sum + 3, e);
        }
        double skip[3] = {};
        const double gray = gather(e, kTo, skip);
        WhiteBalance at = OnBlackbody(UvOfRgb(e));
        at.tint -= Daylight().tint;
        // Of the two, the one with more gray in it, and nearer to the lights there are.
        const double across = at.tint / 25.0, along = (at.mired - Daylight().mired) / 70.0;
        if (const double score = gray * std::exp(-0.5 * (across * across + along * along)); score > best) {
            best = score;
            found = at;
            share = gray / all;
        }
    }
    const double way = std::min(1.0, share / kGrayShare);
    wb.mired = std::clamp(Daylight().mired + (found.mired - Daylight().mired) * way, MiredOf(kKelvinMax), MiredOf(kKelvinMin));
    wb.tint = found.tint * way * way;
    return true;
}

bool AutoCurves(const Image& img, const int* rect, Curve out[kCurveCount])
{
    for (uint32_t c = 0; c < kCurveCount; ++c) out[c].points.clear();
    if (img.IsCmyk()) return false;  // inks, not R G B light
    const uint32_t x0 = rect ? uint32_t(std::clamp(rect[0], 0, int(img.width))) : 0, y0 = rect ? uint32_t(std::clamp(rect[1], 0, int(img.height))) : 0;
    const uint32_t x1 = rect ? uint32_t(std::clamp(rect[2], 0, int(img.width))) : img.width, y1 = rect ? uint32_t(std::clamp(rect[3], 0, int(img.height))) : img.height;
    if (x1 <= x0 || y1 <= y0) return false;
    const uint32_t step = std::max(1u, uint32_t(std::ceil(std::sqrt(double(x1 - x0) * (y1 - y0) / 262144.0))));
    const uint32_t planes = img.srcChannels >= 3 ? 3u : 1u, ch = img.channels;
    const double nominal = AdjustMax(img);
    const float inv = float(1.0 / nominal);
    const bool raw = img.IsRawBayer();  // one sample a pixel: the demosaiced pixel's channels
    // The samples (0..1 of the nominal range), pixel by pixel.
    std::vector<float> px;
    px.reserve(size_t((x1 - x0 + step - 1) / step) * ((y1 - y0 + step - 1) / step) * planes);
    for (uint32_t y = y0; y < y1; y += step) {
        const uint8_t* row = img.Row(y);
        for (uint32_t x = x0; x < x1; x += step) {
            uint16_t rgb[3];
            if (raw) DemosaicRawPixel(img, x, y, rgb);
            for (uint32_t c = 0; c < planes; ++c) {
                float s;
                if (raw) s = float(rgb[c]);
                else {
                    const size_t i = size_t(x) * ch + c;
                    s = img.type == PixelType::U8    ? float(row[i])
                        : img.type == PixelType::U16 ? float(reinterpret_cast<const uint16_t*>(row)[i])
                                                    : reinterpret_cast<const float*>(row)[i];
                }
                px.push_back(std::isfinite(s) ? s * inv : 0.0f);
            }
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
                  uint32_t column, float domain, float invDomain)
{
    float v = sample * invNominal;
    if (curve) v = CurveAt(v, *curve, column, domain, invDomain);
    float out = (v - 0.5f) * p.gain + 0.5f + p.b;
    if (integer) out = std::floor(std::clamp(out, 0.0f, 1.0f) * nominal + 0.5f);
    else out = out * nominal;  // a float image's own scale (AdjustMax); 1 for most
    return out;
}

void AdjustRgb(float& r, float& g, float& b, const AdjustParams& p, float invNominal, float nominal, bool integer,
               const CurveBlock* curve, float domain, float invDomain)
{
    r = r * invNominal;
    g = g * invNominal;
    b = b * invNominal;
    if (curve) {
        r = CurveAt(r, *curve, 1, domain, invDomain);
        g = CurveAt(g, *curve, 2, domain, invDomain);
        b = CurveAt(b, *curve, 3, domain, invDomain);
    }
    r = (r - 0.5f) * p.gain + 0.5f + p.b;
    g = (g - 0.5f) * p.gain + 0.5f + p.b;
    b = (b - 0.5f) * p.gain + 0.5f + p.b;
    if (p.hasColor) {
        const float* m = p.m;
        const float r2 = (m[0] * r + m[1] * g) + m[2] * b;
        const float g2 = (m[3] * r + m[4] * g) + m[5] * b;
        const float b2 = (m[6] * r + m[7] * g) + m[8] * b;
        r = r2;
        g = g2;
        b = b2;
    }
    if (integer) {
        r = std::floor(std::clamp(r, 0.0f, 1.0f) * nominal + 0.5f);
        g = std::floor(std::clamp(g, 0.0f, 1.0f) * nominal + 0.5f);
        b = std::floor(std::clamp(b, 0.0f, 1.0f) * nominal + 0.5f);
    } else {
        r = r * nominal;
        g = g * nominal;
        b = b * nominal;
    }
}

bool RoiPixelRect(const RoiAdjust& r, const Image& img, uint32_t uncroppedWidth, uint32_t uncroppedHeight, int cropX, int cropY,
                  int out[4])
{
    if (!img.width || !img.height || !uncroppedWidth || !uncroppedHeight) return false;
    // Normalised (of the uncropped file) -> pixels of img, where the pixel centres lie, rounded half up. A crop
    // is at the file's own scale; a reduced preview shows the same part of it, smaller.
    // (One whose full picture is read in tiles, Image::tiles: pixels of that, as the renderer draws it.)
    const bool tiled = img.tiles != nullptr;
    const double s = img.scale > 1.0 && !tiled ? 1.0 / img.scale : 1.0;
    const double w = tiled ? img.FullWidth() : img.width, h = tiled ? img.FullHeight() : img.height;
    const double cx = cropX * s, cy = cropY * s;
    out[0] = int(std::clamp(std::floor(r.x0 * uncroppedWidth * s + 0.5) - cx, 0.0, w));
    out[1] = int(std::clamp(std::floor(r.y0 * uncroppedHeight * s + 0.5) - cy, 0.0, h));
    out[2] = int(std::clamp(std::floor(r.x1 * uncroppedWidth * s + 0.5) - cx, 0.0, w));
    out[3] = int(std::clamp(std::floor(r.y1 * uncroppedHeight * s + 0.5) - cy, 0.0, h));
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
    const bool rgb = img.srcChannels >= 3;  // colour applies to RGB images only (keeps screen = saved 1-ch file)
    const bool cmyk = img.IsCmyk();         // K's own curve is of CMYK only
    c.nominal = float(AdjustMax(img));
    c.invNominal = 1.0f / c.nominal;
    c.integer = img.type == PixelType::F32 ? 0u : 1u;
    // One adjustment's tone and colour rows (the colour of a gray image: none).
    const auto put = [rgb](const Adjust& a, float tone[4], float color[3][4]) {
        const AdjustParams p(a);
        tone[0] = p.gain;
        tone[1] = p.b;
        tone[2] = tone[3] = 0.0f;
        const bool hc = rgb && p.hasColor;
        for (int r = 0; r < 3; ++r)
            for (int k = 0; k < 3; ++k) color[r][k] = hc ? p.m[r * 3 + k] : (r == k ? 1.0f : 0.0f);
        color[0][3] = 0.0f;
        color[1][3] = hc ? 1.0f : 0.0f;
    };
    put(set.base, c.baseTone, c.baseColor);
    // Curve blocks: the image's first, then each visible region's with curves or levels of its own; the same curves
    // and levels as an earlier block share it (a region starts as a copy of the image's).
    struct Block {
        const Curve* curves;
        Adjust levels;  // its levels (the rest unused)
    };
    Block blocks[kCurveBlocks];
    uint32_t used = 0;
    bool levels = false;
    const auto block = [&](const Curve* curves, const Adjust& a) -> float {
        if (!HasCurves(curves, cmyk) && !a.HasLevels()) return 0.0f;
        levels = levels || a.HasLevels();
        for (uint32_t b = 0; b < used; ++b)
            if (std::equal(curves, curves + kCurveCount, blocks[b].curves) && blocks[b].levels.SameLevels(a)) return float(b + 1);
        Block& n = blocks[used++];
        n.curves = curves;
        n.levels = a;
        return float(used);
    };
    c.curve = block(set.curves, set.base);
    for (const AdjustPixelRect& r : AdjustPixelRects(set, img, uncroppedWidth, uncroppedHeight, cropX, cropY)) {
        if (c.roiCount == kMaxRoiAdjust) break;
        const size_t i = c.roiCount++;
        c.rect[i][0] = float(r.x0);
        c.rect[i][1] = float(r.y0);
        c.rect[i][2] = float(r.x1);
        c.rect[i][3] = float(r.y1);
        put(r.adj, c.tone[i], c.color[i]);
        c.color[i][2][3] = block(r.curves, r.adj);
    }
    c.curveBlocks = float(used);
    // Levels on an image with values past 1 (headroom): the blocks reach that far, so its white point can be there.
    const double domain = levels ? AdjustHeadroom(img) : 1.0;
    c.curveDomain = float(domain);
    c.invCurveDomain = float(1.0 / domain);
    if (table) {
        table->blocks = used;
        for (uint32_t b = 0; b < used; ++b)
            FillCurveBlock(table->v[b], blocks[b].curves, blocks[b].levels, rgb, double(c.curveDomain), cmyk);
    }
    c.Active() = 1.0f;
    return sizeof(AdjustConstants);
}

void AdjustHistory::Record(const AdjustSet& before, const AdjustSet& after)
{
    if (before == after) return;
    undo_.push_back(before);
    if (undo_.size() > 64) undo_.pop_front();
    redo_.clear();
}

bool AdjustHistory::TakeBack(AdjustSet& set)
{
    if (undo_.empty()) return false;
    set = std::move(undo_.back());
    undo_.pop_back();
    return true;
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
    __m256 invNominal, gain, b, nominal;
    __m256 m[9];
    bool hasColor;
    bool integer;
};

// The tone of eight samples: AdjustValue() step for step (before quantising), so a vector and a loop give the same
// bits.
inline __m256 ToneLight8(__m256 v, const VecParams& p)
{
    const __m256 vHalf = _mm256_set1_ps(0.5f);
    v = _mm256_mul_ps(v, p.invNominal);
    v = _mm256_mul_ps(_mm256_sub_ps(v, vHalf), p.gain);
    v = _mm256_add_ps(_mm256_add_ps(v, vHalf), p.b);
    return v;
}

inline __m256 Adjust8(__m256 v, const VecParams& p)
{
    const __m256 vHalf = _mm256_set1_ps(0.5f);
    v = ToneLight8(v, p);
    if (p.integer)
        v = _mm256_floor_ps(_mm256_add_ps(_mm256_mul_ps(simd::Clamp(v, _mm256_setzero_ps(), _mm256_set1_ps(1.0f)), p.nominal), vHalf));
    else
        v = _mm256_mul_ps(v, p.nominal);
    return v;
}

// Eight RGB pixels through tone and colour: AdjustRgb() step for step.
inline void AdjustRgb8(__m256& r, __m256& g, __m256& b, const VecParams& p)
{
    const __m256 vHalf = _mm256_set1_ps(0.5f);
    r = ToneLight8(r, p);
    g = ToneLight8(g, p);
    b = ToneLight8(b, p);
    if (p.hasColor) {
        const __m256* m = p.m;
        const auto row = [&](int k) {
            return _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(m[k], r), _mm256_mul_ps(m[k + 1], g)), _mm256_mul_ps(m[k + 2], b));
        };
        const __m256 r2 = row(0), g2 = row(3), b2 = row(6);
        r = r2;
        g = g2;
        b = b2;
    }
    if (p.integer) {
        const __m256 vZero = _mm256_setzero_ps(), vOne = _mm256_set1_ps(1.0f);
        auto quant = [&](__m256 v) {
            return _mm256_floor_ps(_mm256_add_ps(_mm256_mul_ps(simd::Clamp(v, vZero, vOne), p.nominal), vHalf));
        };
        r = quant(r);
        g = quant(g);
        b = quant(b);
    } else {
        r = _mm256_mul_ps(r, p.nominal);
        g = _mm256_mul_ps(g, p.nominal);
        b = _mm256_mul_ps(b, p.nominal);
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
#if DENEB_NEON
    const __m256i x = _mm256_cvttps_epi32(v);  // (0..255, or 0x80000000 of a NaN: 0 either way)
    return {vcombine_u8(vmovn_u16(vcombine_u16(vmovn_u32(x.lo), vmovn_u32(x.hi))), vdup_n_u8(0))};
#else
    const __m256i i = _mm256_cvttps_epi32(v);
    __m256i x = _mm256_packs_epi32(i, i);
    x = _mm256_packus_epi16(x, x);  // per 128-bit half: its four samples' bytes, four times over
    return _mm_unpacklo_epi32(_mm256_castsi256_si128(x), _mm256_extracti128_si256(x, 1));  // samples 0..3 and 4..7
#endif
}
template <>
inline __m128i Narrow8<uint16_t>(__m256 v)
{
#if DENEB_NEON
    const __m256i x = _mm256_cvttps_epi32(v);
    return {vreinterpretq_u8_u16(vcombine_u16(vmovn_u32(x.lo), vmovn_u32(x.hi)))};
#else
    const __m256i x = _mm256_packus_epi32(_mm256_cvttps_epi32(v), _mm256_cvttps_epi32(v));  // per half: its four samples, twice
    return _mm_unpacklo_epi64(_mm256_castsi256_si128(x), _mm256_extracti128_si256(x, 1));
#endif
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
        // RGBA float: without colour (the tone goes a sample at a time), two pixels per vector directly; with
        // colour, transpose eight pixels into R/G/B/A planes so the colour matrix runs 8-wide and alpha stays untouched.
        if (!v.hasColor) {
            for (; x + 2 <= count; x += 2) {
                const __m256 src = _mm256_loadu_ps(d + size_t(x) * 4);
                _mm256_storeu_ps(d + size_t(x) * 4, _mm256_blend_ps(Adjust8(src, v), src, 0b10001000));
            }
        } else {
            for (; x + 8 <= count; x += 8) {
                float* px = d + size_t(x) * 4;
#if DENEB_NEON
                float32x4x4_t lo = vld4q_f32(px), hi = vld4q_f32(px + 16);
                __m256 r{lo.val[0], hi.val[0]}, g{lo.val[1], hi.val[1]}, b{lo.val[2], hi.val[2]};
                AdjustRgb8(r, g, b, v);
                lo.val[0] = r.lo, lo.val[1] = g.lo, lo.val[2] = b.lo;
                hi.val[0] = r.hi, hi.val[1] = g.hi, hi.val[2] = b.hi;
                vst4q_f32(px, lo);
                vst4q_f32(px + 16, hi);
#else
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
#endif
            }
        }
    } else if constexpr (std::is_same_v<T, uint8_t> && Ch == 2) {
#if !DENEB_NEON
        const __m128i kEven = _mm_setr_epi8(0, 2, 4, 6, 8, 10, 12, 14, -1, -1, -1, -1, -1, -1, -1, -1);
        const __m128i kGrayAtEven = _mm_setr_epi8(0, -1, 1, -1, 2, -1, 3, -1, 4, -1, 5, -1, 6, -1, 7, -1);
        const __m128i kAlphaAtOdd = _mm_setr_epi8(-1, 1, -1, 3, -1, 5, -1, 7, -1, 9, -1, 11, -1, 13, -1, 15);
#endif
        for (; x + 8 <= count; x += 8) {
            uint8_t* px = d + size_t(x) * 2;
#if DENEB_NEON
            uint8x8x2_t two = vld2_u8(px);
            two.val[0] = vget_low_u8(Narrow8<uint8_t>(Adjust8(_mm256_cvtepi32_ps(simd::Widen(vmovl_u8(two.val[0]))), v)).v);
            vst2_u8(px, two);
#else
            const __m128i src = _mm_loadu_si128((const __m128i*)px);
            const __m128i gray = Narrow8<uint8_t>(Adjust8(_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_shuffle_epi8(src, kEven))), v));
            _mm_storeu_si128((__m128i*)px, _mm_or_si128(_mm_shuffle_epi8(gray, kGrayAtEven), _mm_shuffle_epi8(src, kAlphaAtOdd)));
#endif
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
        (void)kAlpha;
        for (; x + 8 <= count; x += 8) {
            uint8_t* px = d + size_t(x) * 4;
            const __m256i src = _mm256_loadu_si256((const __m256i*)px);
            __m256 fr = _mm256_cvtepi32_ps(_mm256_and_si256(src, kFF));
            __m256 fg = _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(src, 8), kFF));
            __m256 fb = _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(src, 16), kFF));
            AdjustRgb8(fr, fg, fb, v);
            const __m256i r = _mm256_cvttps_epi32(fr), g = _mm256_cvttps_epi32(fg), b = _mm256_cvttps_epi32(fb);
#if DENEB_NEON
            const auto four = [](uint32x4_t r4, uint32x4_t g4, uint32x4_t b4, uint32x4_t was) {  // each over the bits above the last
                return vbslq_u32(vdupq_n_u32(0xFF000000u), was, vsliq_n_u32(vsliq_n_u32(r4, g4, 8), b4, 16));
            };
            _mm256_storeu_si256((__m256i*)px, {four(r.lo, g.lo, b.lo, src.lo), four(r.hi, g.hi, b.hi, src.hi)});
#else
            _mm256_storeu_si256((__m256i*)px,
                _mm256_or_si256(_mm256_and_si256(src, kAlpha),
                                _mm256_or_si256(_mm256_slli_epi32(_mm256_and_si256(g, kFF), 8),
                                                _mm256_or_si256(_mm256_and_si256(r, kFF), _mm256_slli_epi32(_mm256_and_si256(b, kFF), 16)))));
#endif
        }
    } else {
        // RGBA, 16-bit: two words per 32-bit lane and two lanes per pixel. R, G, B and A of eight pixels are
        // brought together, adjusted, and laid back out.
#if DENEB_NEON
        for (; x + 8 <= count; x += 8) {
            uint16_t* px = d + size_t(x) * 4;
            uint16x8x4_t s = vld4q_u16(px);
            __m256 fr = _mm256_cvtepi32_ps(simd::Widen(s.val[0])), fg = _mm256_cvtepi32_ps(simd::Widen(s.val[1]));
            __m256 fb = _mm256_cvtepi32_ps(simd::Widen(s.val[2]));
            AdjustRgb8(fr, fg, fb, v);
            const auto low = [](__m256 f) {  // each result's low 16 bits
                const __m256i i = _mm256_cvttps_epi32(f);
                return vcombine_u16(vmovn_u32(i.lo), vmovn_u32(i.hi));
            };
            s.val[0] = low(fr), s.val[1] = low(fg), s.val[2] = low(fb);
            vst4q_u16(px, s);
        }
#else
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
#endif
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

// count pixels from d with curves or levels: pixel by pixel through the scalar functions (a table lookup per sample
// does not vectorise without gathers; this is the reference, the GPU bakes it when there is one).
template <typename T, uint32_t Ch>
void CurveSpan(T* d, uint32_t count, const AdjustParams& p, const CurveBlock& curve, float invNominal, float nominal, bool integer,
               float domain, float invDomain)
{
    for (uint32_t x = 0; x < count; ++x) {
        T* px = d + size_t(x) * Ch;
        if constexpr (Ch >= 3) {
            float r = float(px[0]), g = float(px[1]), b = float(px[2]);
            AdjustRgb(r, g, b, p, invNominal, nominal, integer, &curve, domain, invDomain);
            px[0] = T(r);
            px[1] = T(g);
            px[2] = T(b);
        } else {
            px[0] = T(AdjustValue(float(px[0]), p, invNominal, nominal, integer, &curve, 0, domain, invDomain));
        }
    }
}

struct Span {
    uint32_t x0, x1;  // pixels, half-open
    AdjustParams p;
    uint32_t block;  // curve block + 1, 0: none
};

// The stretches of one row that lie under one adjustment each (the last region containing a pixel wins).
// The parameters as the constants hold them (what the shaders take).
AdjustParams ParamsOf(const float tone[4], const float color[3][4])
{
    AdjustParams p;
    p.gain = tone[0];
    p.b = tone[1];
    for (int r = 0; r < 3; ++r)
        for (int k = 0; k < 3; ++k) p.m[r * 3 + k] = color[r][k];
    p.hasColor = color[1][3] != 0.0f;
    return p;
}

uint32_t SpansOfRow(const AdjustConstants& c, uint32_t y, uint32_t width, Span* spans)
{
    const AdjustParams base = ParamsOf(c.baseTone, c.baseColor);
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
                p = ParamsOf(c.tone[i], c.color[i]);
                block = uint32_t(c.color[i][2][3]);
            }
        spans[count++] = Span{x, edges[j + 1], p, block};
    }
    return count;
}

template <typename T>
void AdjustSpans(uint8_t* row, const Span* spans, uint32_t n, uint32_t ch, float invNominal, float nominal, bool integer,
                 const CurveTable& table, float domain, float invDomain)
{
    for (uint32_t s = 0; s < n; ++s) {
        const AdjustParams& p = spans[s].p;
        if (spans[s].block) {  // curves: the scalar path; spans without stay on AVX2
            const CurveBlock& curve = table.v[spans[s].block - 1];
            T* d = reinterpret_cast<T*>(row) + size_t(spans[s].x0) * ch;
            const uint32_t count = spans[s].x1 - spans[s].x0;
            switch (ch) {
            case 1: CurveSpan<T, 1>(d, count, p, curve, invNominal, nominal, integer, domain, invDomain); break;
            case 2: CurveSpan<T, 2>(d, count, p, curve, invNominal, nominal, integer, domain, invDomain); break;
            default: CurveSpan<T, 4>(d, count, p, curve, invNominal, nominal, integer, domain, invDomain); break;
            }
            continue;
        }
        VecParams v{_mm256_set1_ps(invNominal), _mm256_set1_ps(p.gain), _mm256_set1_ps(p.b), _mm256_set1_ps(nominal), {},
                    p.hasColor, integer};
        for (int k = 0; k < 9; ++k) v.m[k] = _mm256_set1_ps(p.m[k]);
        T* d = reinterpret_cast<T*>(row) + size_t(spans[s].x0) * ch;
        const uint32_t count = spans[s].x1 - spans[s].x0;
        switch (ch) {
        case 1: AdjustSpan<T, 1>(d, count, v, p, invNominal, nominal, integer); break;
        case 2: AdjustSpan<T, 2>(d, count, v, p, invNominal, nominal, integer); break;
        default: AdjustSpan<T, 4>(d, count, v, p, invNominal, nominal, integer); break;
        }
    }
}

// CMYK (cmyk.h): a row's inks as the light they leave of the paper, top - ink, and back (exact in integers). Between
// the two, C M Y go through the spans as R G B and K (where RGBA has its alpha) through AdjustKSpans: adjust.hlsl
// AdjustInks, sample for sample.
template <typename T>
void FlipInks(uint8_t* row, uint32_t width, uint32_t top)
{
    T* p = reinterpret_cast<T*>(row);
    for (size_t i = 0, n = size_t(width) * 4; i < n; ++i) p[i] = T(top - std::min<uint32_t>(p[i], top));
}

// K's light: a gray value through the master curve and levels (column 0 of the block), the tone, no colour.
template <typename T>
void AdjustKSpans(uint8_t* row, const Span* spans, uint32_t n, float invNominal, float nominal, const CurveTable& table, float domain,
                  float invDomain)
{
    for (uint32_t s = 0; s < n; ++s) {
        const CurveBlock* curve = spans[s].block ? &table.v[spans[s].block - 1] : nullptr;
        T* d = reinterpret_cast<T*>(row) + size_t(spans[s].x0) * 4 + 3;
        for (uint32_t x = spans[s].x0; x < spans[s].x1; ++x, d += 4)
            *d = T(AdjustValue(float(*d), spans[s].p, invNominal, nominal, true, curve, 0, domain, invDomain));
    }
}

}  // namespace

void ApplyAdjust(Image& img, const AdjustSet& set, int cropX, int cropY, uint32_t uncroppedWidth, uint32_t uncroppedHeight)
{
    // A camera RAW's mosaic is developed in place first: the adjustment works on RGB pixels (what is saved is
    // what the screen shows).
    if (img.IsRawBayer()) {
        ImagePtr developed = DevelopRawImage(img);
        if (!developed) return;
        img = std::move(*developed);
    }
    AdjustConstants c;
    const auto table = std::make_unique<CurveTable>();
    if (!FillAdjustConstants(c, set, img, uncroppedWidth ? uncroppedWidth : img.FullWidth(),
                             uncroppedHeight ? uncroppedHeight : img.FullHeight(), cropX, cropY, table.get()))
        return;
    const CurveTable& curve = *table;
    const uint32_t w = img.width, h = img.height, ch = img.channels;
    const bool integer = img.type != PixelType::F32;
    const bool cmyk = img.IsCmyk() && ch == 4 && integer;  // inks: adjusted as their light (FlipInks)
    const uint32_t top = uint32_t(c.nominal);
    // Rows in parallel; in each, the samples under one adjustment are handled in one go, eight pixels at a time.
    ParallelRange(h, 32, [&](size_t begin, size_t end) {
        Span spans[2 * kMaxRoiAdjust + 1];
        for (size_t y = begin; y < end; ++y) {
            const uint32_t n = SpansOfRow(c, uint32_t(y), w, spans);
            uint8_t* row = img.Row(uint32_t(y));
            if (cmyk) {
                if (img.type == PixelType::U8) FlipInks<uint8_t>(row, w, top);
                else FlipInks<uint16_t>(row, w, top);
            }
            switch (img.type) {
            case PixelType::U8: AdjustSpans<uint8_t>(row, spans, n, ch, c.invNominal, c.nominal, integer, curve, c.curveDomain, c.invCurveDomain); break;
            case PixelType::U16: AdjustSpans<uint16_t>(row, spans, n, ch, c.invNominal, c.nominal, integer, curve, c.curveDomain, c.invCurveDomain); break;
            case PixelType::F32: AdjustSpans<float>(row, spans, n, ch, c.invNominal, c.nominal, integer, curve, c.curveDomain, c.invCurveDomain); break;
            }
            if (cmyk) {
                if (img.type == PixelType::U8) {
                    AdjustKSpans<uint8_t>(row, spans, n, c.invNominal, c.nominal, curve, c.curveDomain, c.invCurveDomain);
                    FlipInks<uint8_t>(row, w, top);
                } else {
                    AdjustKSpans<uint16_t>(row, spans, n, c.invNominal, c.nominal, curve, c.curveDomain, c.invCurveDomain);
                    FlipInks<uint16_t>(row, w, top);
                }
            }
        }
    });
    img.statsValid = false;
}

std::wstring SignedText(int v)
{
    return (v > 0 ? L"+" : v < 0 ? L"-" : L"") + std::to_wstring(std::abs(v));
}

namespace {
// v with two decimals, its trailing zeros (and point) dropped: "1.25", "0.5", "4", "0"; with sign, "+1.25", "-0.5".
std::wstring Decimal(double v, bool sign, int places = 2)
{
    wchar_t buf[32];
    swprintf(buf, std::size(buf), sign ? L"%+.*f" : L"%.*f", places, v);
    std::wstring s = buf;
    while (!s.empty() && s.back() == L'0') s.pop_back();
    if (!s.empty() && s.back() == L'.') s.pop_back();
    if (s == L"+0" || s == L"-0") s = L"0";
    return s;
}
}  // namespace

std::wstring PointText(int v) { return Decimal(v / double(kLevelsUnit), false, 4); }

std::wstring LevelsText(const Adjust& a)
{
    std::wstring s;  // the black and white points when they are moved, then what else is
    const auto add = [&](const std::wstring& part) { s += (s.empty() ? L"" : L" ") + part; };
    if (a.black != 0 || a.white != kLevelsUnit) add(L"Lv " + PointText(a.black) + L"-" + PointText(a.white));
    if (a.mid != 500) add(L"\u03B3" + Decimal(LevelsGamma(a.mid), false));
    if (a.shadow) add(L"Sh" + SignedText(a.shadow));
    if (a.midContrast) add(L"Mc" + SignedText(a.midContrast));
    if (a.highlight) add(L"Hi" + SignedText(a.highlight));
    return s;
}

std::wstring AdjustText(const Adjust& a, bool cmyk)
{
    std::wstring s;
    const auto add = [&](const std::wstring& part) { s += (s.empty() ? L"" : L" ") + part; };
    if (a.HasTone() || a.IsIdentity()) add(L"B" + SignedText(a.brightness) + L" C" + SignedText(a.contrast));
    if (a.HasLevels()) add(LevelsText(a));
    if ((a.red || a.green || a.blue) && cmyk) add(L"CMY " + SignedText(-a.red) + L" " + SignedText(-a.green) + L" " + SignedText(-a.blue));
    else if (a.red || a.green || a.blue) add(L"RGB " + SignedText(a.red) + L" " + SignedText(a.green) + L" " + SignedText(a.blue));
    if (a.hue || a.saturation) add(L"Hue" + SignedText(a.hue) + L" Sat" + SignedText(a.saturation));
    return s;
}

std::wstring AdjustCsv(const Adjust& a)
{
    std::wstring s = std::to_wstring(a.brightness) + L"," + std::to_wstring(a.contrast);
    for (const int v : {a.red, a.green, a.blue, a.hue, a.saturation}) s += L"," + std::to_wstring(v);
    if (a.HasLevels() || a.pivot)
        for (const int v : {a.pivot, a.black, a.shadow, a.mid, a.midContrast, a.white, a.highlight}) s += L"," + std::to_wstring(v);
    return s;
}

bool ParseAdjust(const std::wstring& text, Adjust& out)
{
    // Integers apart by commas (spaces round them allowed), nothing else.
    std::vector<int> v;
    const wchar_t* p = text.c_str();
    for (;;) {
        while (*p == L' ') ++p;
        wchar_t* end = nullptr;
        const long x = wcstol(p, &end, 10);
        if (end == p) return false;
        v.push_back(int(std::clamp(x, -1000000L, 1000000L)));
        p = end;
        while (*p == L' ') ++p;
        if (!*p) break;
        if (*p++ != L',') return false;
    }
    const size_t n = v.size();
    if (n != 2 && n != 4 && n != 7 && n != 9 && n != 11 && n != 14) return false;
    const auto c = [](int x, int lim = 100) { return std::clamp(x, -lim, lim); };
    const auto gain = [](int x) { return std::clamp(x, kBalanceMin, kBalanceMax); };
    out = Adjust{};
    out.brightness = c(v[0]);
    out.contrast = c(v[1]);
    if (n == 2) return true;
    if (n == 4) {  // B,C,S,T as earlier versions wrote them: saturation, colour temperature
        out.saturation = c(v[2]);
        SetTemperature(out, c(v[3]));
        return true;
    }
    if (n == 9 || n == 11) {  // B,C,HI,SH,R,G,B,HUE,SAT[,EX,GA]: 1.7 and earlier, their light and exposure as levels
        out.red = c(v[4]);
        out.green = c(v[5]);
        out.blue = c(v[6]);
        out.hue = c(v[7], 180);
        out.saturation = c(v[8]);
        LevelsFromLight(out, v[2], v[3]);
        if (n == 11) LevelsFromExposure(out, v[9], v[10]);
        return true;
    }
    out.red = gain(v[2]);
    out.green = gain(v[3]);
    out.blue = gain(v[4]);
    out.hue = c(v[5], 180);
    out.saturation = c(v[6]);
    if (n == 14) {
        out.pivot = std::clamp(v[7], 0, kLevelsUnit - 1);
        out.white = std::clamp(v[12], kLevelsGap, kLevelsMaxWhite);
        out.black = std::clamp(v[8], 0, out.white - kLevelsGap);
        out.shadow = c(v[9]);
        out.mid = std::clamp(v[10], kMidMin, kMidMax);
        out.midContrast = c(v[11]);
        out.highlight = c(v[13]);
    }
    return true;
}

std::wstring CurveText(const Curve curves[kCurveCount], bool cmyk)
{
    if (!HasCurves(curves)) return {};
    static const wchar_t* const names[2][kCurveCount] = {{L"", L"R", L"G", L"B", L"K"}, {L"", L"C", L"M", L"Y", L"K"}};
    std::wstring channels;
    for (uint32_t c = kCurveRed; c < kCurveCount; ++c)
        if (!curves[c].Empty()) channels += (channels.empty() ? L"" : L" ") + std::wstring(names[cmyk][c]);
    return channels.empty() ? std::wstring(L"Curve") : L"Curve (" + channels + L")";
}

std::wstring RoiAdjustText(const RoiAdjust& r, bool cmyk)
{
    const std::wstring curve = CurveText(r.curves, cmyk);
    if (r.adj.IsIdentity() && !curve.empty()) return curve;
    return curve.empty() ? AdjustText(r.adj, cmyk) : AdjustText(r.adj, cmyk) + L" " + curve;
}

bool ParseRoiAdjust(const std::wstring& text, uint32_t w, uint32_t h, RoiAdjust& out)
{
    int x0, y0, x1, y1, used = 0;
    if (swscanf(text.c_str(), L"%d,%d,%d,%d:%n", &x0, &y0, &x1, &y1, &used) != 4 || !used) return false;
    if (!w || !h || x0 < 0 || y0 < 0 || x1 <= x0 || y1 <= y0 || uint32_t(x1) > w || uint32_t(y1) > h) return false;
    if (!ParseAdjust(text.substr(size_t(used)), out.adj)) return false;
    out.x0 = float(double(x0) / w);
    out.y0 = float(double(y0) / h);
    out.x1 = float(double(x1) / w);
    out.y1 = float(double(y1) / h);
    return true;
}

} // namespace deneb

#if defined(_MSC_VER)
#pragma float_control(pop)
#endif
