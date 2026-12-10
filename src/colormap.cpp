#include "colormap.h"

#include <algorithm>

namespace deneb {

namespace {

const float kColorMaps[512][3] = {
#include "shaders/colormap_table.inc"
};

} // namespace

const wchar_t* ColorMapLabel(ColorMap m)
{
    switch (m) {
    case ColorMap::Viridis: return L"Viridis";
    case ColorMap::Inferno: return L"Inferno";
    default: return L"Gray";
    }
}

void ColorMapRgb(ColorMap m, float v, float rgb[3])
{
    if (m == ColorMap::Gray || uint32_t(m) >= kColorMapCount) {
        rgb[0] = rgb[1] = rgb[2] = std::clamp(v, 0.0f, 1.0f);
        return;
    }
    const float x = std::clamp(v, 0.0f, 1.0f) * 255.0f;
    const uint32_t i = std::min(uint32_t(x), 254u), base = (uint32_t(m) - 1) * 256;
    const float f = x - float(i);
    for (int c = 0; c < 3; ++c) rgb[c] = kColorMaps[base + i][c] + (kColorMaps[base + i + 1][c] - kColorMaps[base + i][c]) * f;
}

void ClipColor(ColorMap m, bool high, float rgb[3])
{
    static const float kHigh[kColorMapCount][3] = {{1, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    static const float kLow[kColorMapCount][3] = {{0, 0.35f, 1}, {1, 1, 1}, {0, 0.35f, 1}};
    const uint32_t i = uint32_t(m) < kColorMapCount ? uint32_t(m) : 0;
    for (int c = 0; c < 3; ++c) rgb[c] = high ? kHigh[i][c] : kLow[i][c];
}

} // namespace deneb
