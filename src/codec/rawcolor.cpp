#include "codec/rawcolor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numeric>

namespace deneb {
namespace {

// LibRaw's gamma_curve(1/2.4, 12.92, mode 2) on [0, 1] (raw.cpp's BuildLibRawSrgbCurve, as a function).
struct LibRawCurve {
    double g0 = 1.0 / 2.4, g1 = 12.92, g2 = 0, g3 = 0, g4 = 0;
    LibRawCurve()
    {
        double bnd[2] = {0.0, 1.0};
        for (int i = 0; i < 48; ++i) {
            g2 = (bnd[0] + bnd[1]) * 0.5;
            bnd[(std::pow(g2 / g1, -g0) - 1.0) / g0 - 1.0 / g2 > -1.0 ? 1 : 0] = g2;
        }
        g3 = g2 / g1;
        g4 = g2 * (1.0 / g0 - 1.0);
    }
    double operator()(double r) const
    {
        r = std::clamp(r, 0.0, 1.0);
        return r < g3 ? r * g1 : std::pow(r, g0) * (1.0 + g4) - g4;
    }
};

// A monotone curve through knots (u, y), (0, 0) first; above the last knot it goes on with the slope of the last
// ones (log-log), and reaches 1 by uWhite at the latest (the sensor's white: a clipped highlight is white).
struct Curve {
    std::vector<double> u, y;
    double uWhite = 1.0, slope = 1.0;

    double operator()(double v) const
    {
        if (v <= 0.0) return 0.0;
        if (v < u.back()) {
            const size_t i = size_t(std::upper_bound(u.begin(), u.end(), v) - u.begin());
            const double u0 = u[i - 1], u1 = u[i], y0 = y[i - 1], y1 = y[i];
            return u1 > u0 ? y0 + (y1 - y0) * (v - u0) / (u1 - u0) : y1;
        }
        const double top = u.back(), yt = y.back();
        const double ext = yt * std::pow(v / top, slope);
        const double ramp = uWhite > top ? yt + (1.0 - yt) * (v - top) / (uWhite - top) : 1.0;
        return std::min(1.0, std::max(ext, ramp));
    }
    // The u at which the curve reaches y (on the knots; y is non-decreasing along them).
    double Inverse(double v) const
    {
        if (v <= 0.0) return 0.0;
        if (v >= y.back()) return u.back() * std::pow(v / y.back(), slope > 0.05 ? 1.0 / slope : 20.0);
        const size_t i = size_t(std::lower_bound(y.begin(), y.end(), v) - y.begin());
        if (i == 0) return 0.0;
        const double u0 = u[i - 1], u1 = u[i], y0 = y[i - 1], y1 = y[i];
        return y1 > y0 ? u0 + (u1 - u0) * (v - y0) / (y1 - y0) : u0;
    }
};

double Median(std::vector<double>& v, double q = 0.5)
{
    if (v.empty()) return 0.0;
    const size_t k = std::min(v.size() - 1, size_t(q * double(v.size() - 1) + 0.5));
    std::nth_element(v.begin(), v.begin() + ptrdiff_t(k), v.end());
    return v[k];
}

// A pair (u, y) of positive floats as one key that sorts by u (the bits of a positive float sort as its value).
uint64_t PairKey(float u, float y)
{
    uint32_t a, b;
    std::memcpy(&a, &u, 4);
    std::memcpy(&b, &y, 4);
    return (uint64_t(a) << 32) | b;
}
float KeyU(uint64_t k) { const uint32_t a = uint32_t(k >> 32); float f; std::memcpy(&f, &a, 4); return f; }
float KeyY(uint64_t k) { const uint32_t b = uint32_t(k); float f; std::memcpy(&f, &b, 4); return f; }

// The curve through pairs (u, y): equal-count groups along u, their medians, made monotone (pool adjacent violators).
bool FitCurve(std::vector<uint64_t>& pairs, double uWhite, Curve& c)
{
    constexpr int kGroups = 48;
    if (pairs.size() < size_t(kGroups) * 8) return false;
    std::sort(pairs.begin(), pairs.end());
    std::vector<double> gu, gy, gw, ys;
    const size_t n = pairs.size();
    for (int g = 0; g < kGroups; ++g) {
        const size_t a = n * size_t(g) / kGroups, b = n * size_t(g + 1) / kGroups;
        ys.clear();
        for (size_t i = a; i < b; ++i) ys.push_back(KeyY(pairs[i]));
        gu.push_back(KeyU(pairs[(a + b) / 2]));
        gy.push_back(Median(ys));
        gw.push_back(double(b - a));
    }
    for (size_t i = 0; i + 1 < gy.size();) {
        if (gy[i] > gy[i + 1]) {
            const double w = gw[i] + gw[i + 1];
            gy[i] = (gy[i] * gw[i] + gy[i + 1] * gw[i + 1]) / w;
            gu[i] = (gu[i] * gw[i] + gu[i + 1] * gw[i + 1]) / w;
            gw[i] = w;
            gu.erase(gu.begin() + ptrdiff_t(i) + 1);
            gy.erase(gy.begin() + ptrdiff_t(i) + 1);
            gw.erase(gw.begin() + ptrdiff_t(i) + 1);
            if (i) --i;
        } else {
            ++i;
        }
    }
    c.u.assign(1, 0.0);
    c.y.assign(1, 0.0);
    for (size_t i = 0; i < gu.size(); ++i)
        if (gu[i] > c.u.back() && gy[i] > 0.0) {
            c.u.push_back(gu[i]);
            c.y.push_back(gy[i]);
        }
    if (c.u.size() < 8) return false;
    const size_t k = c.u.size();
    c.slope = std::clamp(std::log(c.y[k - 1] / c.y[k - 3]) / std::log(c.u[k - 1] / c.u[k - 3]), 0.05, 3.0);
    if (!std::isfinite(c.slope)) c.slope = 1.0;
    c.uWhite = uWhite;
    return true;
}

std::array<double, 3> Lab(const double rgb[3])
{
    auto lin = [](double v) {
        v = std::clamp(v, 0.0, 1.0);
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    const double r = lin(rgb[0]), g = lin(rgb[1]), b = lin(rgb[2]);
    const double xyz[3] = {(0.4124564 * r + 0.3575761 * g + 0.1804375 * b) / 0.95047,
                           0.2126729 * r + 0.7151522 * g + 0.0721750 * b,
                           (0.0193339 * r + 0.1191920 * g + 0.9503041 * b) / 1.08883};
    double f[3];
    for (int i = 0; i < 3; ++i)
        f[i] = xyz[i] > 0.008856451679 ? std::cbrt(xyz[i]) : xyz[i] / 0.1284185493 + 4.0 / 29.0;
    return {116.0 * f[1] - 16.0, 500.0 * (f[0] - f[1]), 200.0 * (f[1] - f[2])};
}

double DeltaE(const double a[3], const double b[3])
{
    const auto la = Lab(a), lb = Lab(b);
    return std::sqrt((la[0] - lb[0]) * (la[0] - lb[0]) + (la[1] - lb[1]) * (la[1] - lb[1]) + (la[2] - lb[2]) * (la[2] - lb[2]));
}

// Solves the 3x3 system a x = b (Cramer); false when it is singular.
bool Solve3(const double a[3][3], const double b[3], double x[3])
{
    const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                       a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    if (!(std::fabs(det) > 1e-30)) return false;
    for (int c = 0; c < 3; ++c) {
        double m[3][3];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) m[i][j] = j == c ? b[i] : a[i][j];
        x[c] = (m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0])) / det;
    }
    return true;
}

} // namespace

bool FitCameraColor(const std::vector<ColorSample>& samples, int limit, CameraColor& out, std::string& why)
{
    std::vector<const ColorSample*> fit, score;
    for (const ColorSample& s : samples) (s.fit ? fit : score).push_back(&s);
    out.fitted = fit.size();
    out.scored = score.size();
    if (fit.size() < 1000 || score.size() < 500) { why = "too few areas to compare"; return false; }
    const double uWhite = 65535.0 / std::max(limit, 1);

    // Alternately: the curve for this matrix (the three channels' pairs pooled), then the matrix for this curve (each
    // row a weighted least squares on the linear values the curve gives back, drawn towards the identity a little so
    // that a picture of mostly one colour leaves the others as they were).
    double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    Curve curve;
    std::vector<uint64_t> pairs;
    pairs.reserve(fit.size() * 3);
    auto fitCurve = [&] {
        pairs.clear();
        for (const ColorSample* s : fit)
            for (int c = 0; c < 3; ++c) {
                const double u = m[c][0] * s->x[0] + m[c][1] * s->x[1] + m[c][2] * s->x[2];
                if (u > 0.0) pairs.push_back(PairKey(float(u), std::max(s->y[c], 0.0f)));
            }
        return FitCurve(pairs, uWhite, curve);
    };
    for (int it = 0; it < 4; ++it) {
        if (!fitCurve()) { why = "no tone curve"; return false; }
        double next[3][3];
        for (int c = 0; c < 3; ++c) {
            double a[3][3] = {}, b[3] = {};
            for (const ColorSample* s : fit) {
                const double v = curve.Inverse(double(s->y[c]));
                const double w = 1.0 / ((v + 0.01) * (v + 0.01));  // relative errors
                for (int i = 0; i < 3; ++i) {
                    b[i] += w * s->x[i] * v;
                    for (int j = 0; j < 3; ++j) a[i][j] += w * s->x[i] * s->x[j];
                }
            }
            const double ridge = 0.02 * (a[0][0] + a[1][1] + a[2][2]) / 3.0;
            for (int i = 0; i < 3; ++i) {
                a[i][i] += ridge;
                b[i] += ridge * (i == c ? 1.0 : 0.0);
            }
            if (!Solve3(a, b, next[c])) { why = "singular"; return false; }
        }
        const double g = next[1][0] + next[1][1] + next[1][2];  // the scale between matrix and curve: green's row sums to 1
        if (!(g > 0.2 && g < 5.0)) { why = "degenerate matrix"; return false; }
        for (int c = 0; c < 3; ++c)
            for (int i = 0; i < 3; ++i) m[c][i] = next[c][i] / g;
    }
    if (!fitCurve()) { why = "no tone curve"; return false; }
    const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                       m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    bool sane = det > 0.1;
    for (int c = 0; c < 3; ++c)
        for (int i = 0; i < 3; ++i) sane = sane && std::isfinite(m[c][i]) && std::fabs(m[c][i]) < 4.0;
    if (!sane) { why = "degenerate matrix"; return false; }

    // Scored on the other half: LibRaw's curve on x against the fit.
    const LibRawCurve libraw;
    std::vector<double> d0, d1;
    d0.reserve(score.size());
    d1.reserve(score.size());
    for (const ColorSample* s : score) {
        const double y[3] = {s->y[0], s->y[1], s->y[2]};
        double p0[3], p1[3];
        for (int c = 0; c < 3; ++c) {
            p0[c] = libraw(s->x[c]);
            p1[c] = curve(m[c][0] * s->x[0] + m[c][1] * s->x[1] + m[c][2] * s->x[2]);
        }
        d0.push_back(DeltaE(y, p0));
        d1.push_back(DeltaE(y, p1));
    }
    out.before90 = Median(d0, 0.9);
    out.before = Median(d0);
    out.after90 = Median(d1, 0.9);
    out.after = Median(d1);
    if (!(out.after < out.before * 0.8 && out.after < out.before - 0.5)) { why = "not closer than LibRaw's"; return false; }

    for (int c = 0; c < 3; ++c)
        for (int i = 0; i < 3; ++i) out.m[c][i] = float(m[c][i]);
    // The table: the curve at every 16th entry, straight lines between.
    std::array<double, 4097> at;
    for (int i = 0; i <= 4096; ++i) at[size_t(i)] = curve(double(std::min(i * 16, 65535)) / double(std::max(limit, 1)));
    auto lut = std::make_shared<std::vector<uint16_t>>(65536);
    int prev = 0;
    for (int i = 0; i < 65536; ++i) {
        const double f = double(i & 15) / 16.0, v = at[size_t(i >> 4)] * (1.0 - f) + at[size_t(i >> 4) + 1] * f;
        const int q = std::clamp(int(std::lround(65535.0 * v)), prev, 65535);
        (*lut)[size_t(i)] = uint16_t(q);
        prev = q;
    }
    out.tone = std::move(lut);
    return true;
}

} // namespace deneb
