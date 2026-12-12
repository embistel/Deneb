#include "colormap.h"

#include <algorithm>
#include <cmath>

namespace deneb {

namespace {

const float kColorMaps[512][3] = {
#include "shaders/colormap_table.inc"
};

float LinearToSrgb(float v)
{
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

// As image.hlsl's LogHelix.
void LogHelixRgb(float v, float rgb[3])
{
    const float oct = std::log2(1.0f + std::clamp(v, 0.0f, 1.0f) * 65535.0f);  // doublings, 0 .. 16
    const float L = 0.44f + 0.30f * oct / 16.0f, h = 6.2831853f * oct;
    const float a = 0.14f * std::cos(h), b = 0.14f * std::sin(h);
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

} // namespace

const wchar_t* ColorMapLabel(ColorMap m)
{
    switch (m) {
    case ColorMap::Viridis: return L"Viridis";
    case ColorMap::Inferno: return L"Inferno";
    case ColorMap::LogHelix: return L"Log helix";
    default: return L"Gray";
    }
}

void ColorMapRgb(ColorMap m, float v, float rgb[3])
{
    if (m == ColorMap::Gray || uint32_t(m) >= kColorMapCount) {
        rgb[0] = rgb[1] = rgb[2] = std::clamp(v, 0.0f, 1.0f);
        return;
    }
    if (m == ColorMap::LogHelix) {
        LogHelixRgb(v, rgb);
        return;
    }
    const float x = std::clamp(v, 0.0f, 1.0f) * 255.0f;
    const uint32_t i = std::min(uint32_t(x), 254u), base = (uint32_t(m) - 1) * 256;
    const float f = x - float(i);
    for (int c = 0; c < 3; ++c) rgb[c] = kColorMaps[base + i][c] + (kColorMaps[base + i + 1][c] - kColorMaps[base + i][c]) * f;
}

void ClipColor(ColorMap m, bool high, float rgb[3])
{
    static const float kHigh[kColorMapCount][3] = {{1, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 1}};
    static const float kLow[kColorMapCount][3] = {{0, 0.35f, 1}, {1, 1, 1}, {0, 0.35f, 1}, {0, 0, 0}};
    const uint32_t i = uint32_t(m) < kColorMapCount ? uint32_t(m) : 0;
    for (int c = 0; c < 3; ++c) rgb[c] = high ? kHigh[i][c] : kLow[i][c];
}

} // namespace deneb
