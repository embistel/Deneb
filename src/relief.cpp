#include "relief.h"

#include "geo.h"
#include "renderer.h"

#include <algorithm>
#include <cmath>
#include <cwctype>

namespace deneb {

namespace {
constexpr double kPi = 3.14159265358979323846;

// Metres in a unit as GDAL's metadata names it; 0: not one of length.
double UnitMetres(std::wstring u)
{
    for (wchar_t& c : u) c = wchar_t(std::towlower(c));
    static const struct { const wchar_t* name; double m; } kUnits[] = {
        {L"m", 1}, {L"metre", 1}, {L"metres", 1}, {L"meter", 1}, {L"meters", 1}, {L"ft", 0.3048}, {L"foot", 0.3048}, {L"feet", 0.3048},
        {L"us survey foot", 1200.0 / 3937}, {L"us survey feet", 1200.0 / 3937}, {L"ftus", 1200.0 / 3937}, {L"us-ft", 1200.0 / 3937},
        {L"cm", 0.01}, {L"dm", 0.1}, {L"mm", 0.001}, {L"km", 1000}};
    for (const auto& k : kUnits)
        if (u == k.name) return k.m;
    return 0;
}
}  // namespace

ReliefGround ReliefGroundOf(const Image& img, const ViewState& v)
{
    ReliefGround r;
    const GeoRef* g = img.geo.get();
    const uint32_t ch = v.channelMode ? std::min(v.channelMode - 1, 3u) : 0;
    if (g && g->hasTransform) {
        const uint32_t band = img.BandOf(ch);
        if (band < g->bands.size()) {
            const GeoRef::Band& b = g->bands[band];
            const double unit = UnitMetres(b.unit);
            r.height = (unit > 0 ? unit : g->crs.vertUnit > 0 ? g->crs.vertUnit : 1) * (b.scaled && b.scale != 0 ? b.scale : 1);
        } else if (g->crs.vertUnit > 0) r.height = g->crs.vertUnit;
        const double cx = img.FullWidth() * 0.5, cy = img.FullHeight() * 0.5;
        const bool degrees = g->crs.kind == Crs::Kind::Geographic ||
                             (g->crs.kind == Crs::Kind::None && std::fabs(g->gt[0]) <= 360 && std::fabs(g->gt[3]) <= 90 && std::fabs(g->gt[1]) < 1);
        if (degrees) {  // (a world file without a .prj: degrees when they look it)
            const double a = g->crs.a > 0 ? g->crs.a : 6378137.0;
            r.metresX = g->PixelSizeX() * kPi / 180 * a;
            r.metresY = g->PixelSizeY() * kPi / 180 * a;
            r.lat0 = (g->gt[3] + cx * g->gt[4]) * kPi / 180;
            r.dlat = g->gt[5] * kPi / 180;
        } else {
            // on the ground at the picture's centre (Web Mercator's pixels are smaller there than its metres say)
            const double x = g->Located() ? g->GroundLength(cx - 5, cy, cx + 5, cy) / 10 : NAN;
            const double y = g->Located() ? g->GroundLength(cx, cy - 5, cx, cy + 5) / 10 : NAN;
            r.metresX = std::isfinite(x) && x > 0 ? x : g->PixelSizeX() * g->crs.linearUnit;
            r.metresY = std::isfinite(y) && y > 0 ? y : g->PixelSizeY() * g->crs.linearUnit;
        }
        r.located = r.metresX > 0 && r.metresY > 0;
    }
    if (!r.located) {
        r = {};
        const double range = std::fabs(double(v.hi[ch]) - v.lo[ch]);
        r.height = 0.1 * std::max(img.FullWidth(), img.FullHeight()) / (range > 0 ? range : 1);
    }
    return r;
}

double ReliefExaggeration(const ReliefGround& g, float factor, double zoom)
{
    if (factor > 0) return factor;
    if (!g.located) return 1;
    return 1 + 0.024 * std::pow(g.metresY * std::max(1.0, 1 / std::max(zoom, 1e-9)), 0.664);
}

ReliefConstants MakeReliefConstants(const Image& img, const ViewState& v, double step)
{
    ReliefConstants r{};
    r.on = v.relief ? 1 : 0;
    r.channel = v.channelMode ? std::min(v.channelMode - 1, 3u) : 0;
    // From the upper left of the screen, whatever way the view is turned: that direction in the image.
    double ox, oy, lx, ly;
    OrientedToImage(v.orientation, 0, 0, 0, 0, ox, oy);
    OrientedToImage(v.orientation, 0, 0, -0.5, -0.5, lx, ly);
    r.light[0] = float(lx - ox);
    r.light[1] = float(ly - oy);
    r.light[2] = float(std::sqrt(0.5));
    r.light[3] = float(std::sqrt(2.0));
    const ReliefGround g = ReliefGroundOf(img, v);
    const double z = g.height * ReliefExaggeration(g, v.reliefFactor, v.zoom);
    r.slope[0] = float(z / (g.metresX * step));
    r.slope[1] = float(z / (g.metresY * step));
    r.slope[2] = float(g.lat0);
    r.slope[3] = float(g.dlat * step);
    return r;
}

namespace {
// Half the difference across a pixel, from the neighbours there are (the shader's Difference): weight 0 when none is.
void Difference(float a, float c, float b, float w, float& sum, float& weight)
{
    const bool ha = std::isfinite(a), hc = std::isfinite(c), hb = std::isfinite(b);
    if (ha && hb) sum += w * 0.5f * (b - a), weight += w;
    else if (hc && hb) sum += w * (b - c), weight += w;
    else if (hc && ha) sum += w * (c - a), weight += w;
}

template <typename T>
void LightRow(const Image& img, const ReliefConstants& r, uint32_t y, float* light)
{
    const uint32_t ch = img.channels, c = std::min(r.channel, ch - 1), w = img.width;
    const T* rows[3];
    for (int k = 0; k < 3; ++k) {
        const int64_t yy = int64_t(y) + k - 1;
        rows[k] = yy >= 0 && yy < int64_t(img.height) ? reinterpret_cast<const T*>(img.Row(uint32_t(yy))) + c : nullptr;
    }
    const float across = r.slope[3] != 0 ? r.slope[0] / std::max(std::cos(r.slope[2] + r.slope[3] * (float(y) + 0.5f)), 0.01f) : r.slope[0];
    const float none = std::numeric_limits<float>::quiet_NaN();
    const auto at = [&](int k, int64_t x) { return rows[k] && x >= 0 && x < w ? float(rows[k][size_t(x) * ch]) : none; };
    for (uint32_t x = 0; x < w; ++x) {
        float h[3][3];
        for (int k = 0; k < 3; ++k)
            for (int i = 0; i < 3; ++i) h[k][i] = at(k, int64_t(x) + i - 1);
        if (!std::isfinite(h[1][1])) { light[x] = -1; continue; }
        float gx = 0, gy = 0, wx = 0, wy = 0;
        for (int k = 0; k < 3; ++k) {
            const float q = k == 1 ? 2.0f : 1.0f;
            Difference(h[k][0], h[k][1], h[k][2], q, gx, wx);
            Difference(h[0][k], h[1][k], h[2][k], q, gy, wy);
        }
        gx = wx > 0 ? gx / wx * across : 0;
        gy = wy > 0 ? gy / wy * r.slope[1] : 0;
        light[x] = std::max((r.light[2] - gx * r.light[0] - gy * r.light[1]) / std::sqrt(1 + gx * gx + gy * gy), 0.0f);
    }
}
}  // namespace

void ReliefRow(const Image& img, const ReliefConstants& r, uint32_t y, float* light)
{
    switch (img.type) {
    case PixelType::U8: LightRow<uint8_t>(img, r, y, light); break;
    case PixelType::U16: LightRow<uint16_t>(img, r, y, light); break;
    case PixelType::F32: LightRow<float>(img, r, y, light); break;
    }
}

void ReliefColor(const ReliefConstants& r, float light, float rgb[3])
{
    const float k = light * r.light[3];  // 1: a flat pixel
    for (int c = 0; c < 3; ++c) rgb[c] = k < 1 ? rgb[c] * (0.2f + 0.8f * k) : rgb[c] + (1 - rgb[c]) * (k - 1) * 0.75f;
}

} // namespace deneb
