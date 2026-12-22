#include "colormap.h"

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace deneb {

namespace {

const float kColorMaps[512][3] = {
#include "shaders/colormap_table.inc"
};

const float kTerrain[9][3] = {
#include "shaders/terrain_table.inc"
};

float LinearToSrgb(float v)
{
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

float SrgbToLinear(float v)
{
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

// sRGB-encoded -> OKLab (L, a, b), as image.hlsl's SrgbToOklab.
void SrgbToOklab(const float rgb[3], float lab[3])
{
    const float r = SrgbToLinear(rgb[0]), g = SrgbToLinear(rgb[1]), b = SrgbToLinear(rgb[2]);
    const float l = std::cbrt(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
    const float m = std::cbrt(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
    const float s = std::cbrt(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);
    lab[0] = 0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s;
    lab[1] = 1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s;
    lab[2] = 0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s;
}

// OKLab -> sRGB-encoded, toward the gray of the same lightness (L cubed) until sRGB has it: as image.hlsl's OklabToSrgb.
void OklabToSrgb(float L, float a, float b, float rgb[3])
{
    float l = L + 0.3963377774f * a + 0.2158037573f * b, m = L - 0.1055613458f * a - 0.0638541728f * b,
          s = L - 0.0894841775f * a - 1.2914855480f * b;
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    const float lin[3] = {4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s,
                          -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s,
                          -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s};
    // Outside sRGB: toward the gray of the same lightness (L cubed) until inside.
    const float g = L * L * L;
    float k = 1.0f;
    for (int c = 0; c < 3; ++c) {
        const float d = lin[c] - g;
        if (d > 0) k = std::min(k, (1.0f - g) / std::max(d, 1e-6f));
        else k = std::min(k, g / std::max(-d, 1e-6f));
    }
    for (int c = 0; c < 3; ++c) rgb[c] = LinearToSrgb(std::clamp(g + k * (lin[c] - g), 0.0f, 1.0f));
}

// As image.hlsl's LogHelix: turns of the hue a doubling (1 as the map is).
void LogHelixRgb(float v, float turns, float rgb[3])
{
    const float oct = std::log2(1.0f + std::clamp(v, 0.0f, 1.0f) * 65535.0f);  // doublings, 0 .. 16
    const float L = 0.44f + 0.30f * oct / 16.0f, h = 6.2831853f * oct * turns;
    OklabToSrgb(L, 0.14f * std::cos(h), 0.14f * std::sin(h), rgb);
}

void TableRgb(ColorMap m, float v, float rgb[3])
{
    const float x = std::clamp(v, 0.0f, 1.0f) * 255.0f;
    const uint32_t i = std::min(uint32_t(x), 254u), base = (uint32_t(m) - 1) * 256;
    const float f = x - float(i);
    for (int c = 0; c < 3; ++c) rgb[c] = kColorMaps[base + i][c] + (kColorMaps[base + i + 1][c] - kColorMaps[base + i][c]) * f;
}

// The hue of an sRGB colour, OKLCH radians 0..2pi (viridis's run from 318 down to 102 degrees, never through 0).
float Hue(const float rgb[3], float lab[3])
{
    SrgbToOklab(rgb, lab);
    const float h = std::atan2(lab[2], lab[1]);
    return h < 0 ? h + 6.2831853f : h;
}

float ViridisMiddleHue()
{
    static const float hue = [] {
        float rgb[3], lab[3];
        TableRgb(ColorMap::Viridis, 0.5f, rgb);
        return Hue(rgb, lab);
    }();
    return hue;
}

// Viridis's whole run of hues, degrees (from its first entry's to its last's): 216.
float ViridisHueSpan()
{
    static const float span = [] {
        float rgb[3], lab[3];
        TableRgb(ColorMap::Viridis, 0.0f, rgb);
        const float first = Hue(rgb, lab);
        TableRgb(ColorMap::Viridis, 1.0f, rgb);
        return (first - Hue(rgb, lab)) * 57.29578f;
    }();
    return span;
}

} // namespace

const wchar_t* ColorMapLabel(ColorMap m)
{
    switch (m) {
    case ColorMap::Viridis: return L"Viridis";
    case ColorMap::Inferno: return L"Inferno";
    case ColorMap::LogHelix: return L"Log helix";
    case ColorMap::Terrain: return L"Terrain";
    default: return L"Gray";
    }
}

MapShape MapShapeOf(ColorMap m, float shape)
{
    MapShape p;
    shape = std::clamp(shape, -1.0f, 1.0f);
    if (shape == 0) return p;
    switch (m) {
    case ColorMap::Gray:
    case ColorMap::Terrain:
    case ColorMap::Inferno: p.exponent = std::exp2(-2.0f * shape); break;  // the gamma, 4^shape: v^(1/gamma)
    case ColorMap::Viridis:
        p.spread = 1.0f + shape * (shape > 0 ? 0.6f : 1.0f);
        p.hueMiddle = ViridisMiddleHue();
        break;
    case ColorMap::LogHelix: p.turns = std::exp2(2.0f * shape); break;
    default: break;
    }
    return p;
}

std::wstring MapShapeText(ColorMap m, float shape)
{
    const MapShape p = MapShapeOf(m, shape);
    wchar_t t[64];
    switch (m) {
    case ColorMap::Viridis: swprintf(t, 64, L"hue span %.0f\u00B0", ViridisHueSpan() * p.spread); break;
    case ColorMap::LogHelix: swprintf(t, 64, L"%.2f turns a doubling", p.turns); break;
    default: swprintf(t, 64, L"gamma %.2f", 1.0f / p.exponent); break;
    }
    return shape == 0 ? std::wstring(t) + L" (as it is)" : std::wstring(t);
}

void ColorMapRgb(ColorMap m, float v, float rgb[3], float shape)
{
    const MapShape p = MapShapeOf(m, shape);
    v = std::clamp(v, 0.0f, 1.0f);
    if (m == ColorMap::Gray || uint32_t(m) >= kColorMapCount) {
        rgb[0] = rgb[1] = rgb[2] = p.exponent != 1 ? std::pow(v, p.exponent) : v;
        return;
    }
    if (m == ColorMap::LogHelix) {
        LogHelixRgb(v, p.turns, rgb);
        return;
    }
    if (p.exponent != 1) v = std::pow(v, p.exponent);  // Inferno, Terrain: their colours moved along
    if (m == ColorMap::Terrain) {
        const float x = v * 8.0f;
        const uint32_t i = std::min(uint32_t(x), 7u);
        for (int c = 0; c < 3; ++c) rgb[c] = kTerrain[i][c] + (kTerrain[i + 1][c] - kTerrain[i][c]) * (x - float(i));
        return;
    }
    TableRgb(m, v, rgb);
    if (p.spread != 1) {  // Viridis: each colour's hue spread from the middle one, its lightness and chroma kept
        float lab[3];
        const float h = Hue(rgb, lab), c = std::sqrt(lab[1] * lab[1] + lab[2] * lab[2]);
        const float to = p.hueMiddle + (h - p.hueMiddle) * p.spread;
        OklabToSrgb(lab[0], c * std::cos(to), c * std::sin(to), rgb);
    }
}

void ClipColor(ColorMap m, bool high, float rgb[3])
{
    static const float kHigh[kColorMapCount][3] = {{1, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 1}, {1, 0, 0}};
    static const float kLow[kColorMapCount][3] = {{0, 0.35f, 1}, {1, 1, 1}, {0, 0.35f, 1}, {0, 0, 0}, {0, 0.35f, 1}};
    const uint32_t i = uint32_t(m) < kColorMapCount ? uint32_t(m) : 0;
    for (int c = 0; c < 3; ++c) rgb[c] = high ? kHigh[i][c] : kLow[i][c];
}

} // namespace deneb
