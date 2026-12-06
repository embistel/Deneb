#include "gdiview.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace deneb {

namespace {
// PQ / HLG / BT.2020 images: the shader's colour transform on the CPU (SDR output). Integer images go through
// ColorTables (tabulated transfer, tone curve and encode), float images through the exact per-pixel function.
void RenderManagedBGRA(const Image& img, const ViewState& v, const std::vector<int32_t>& xs, const std::vector<int32_t>& ys,
    int width, std::vector<uint32_t>& out)
{
    const ColorTransform ct = MakeColorTransform(img, OutputInfo{});
    const uint32_t ch = img.channels;
    const bool gray = img.srcChannels <= 2;
    std::unique_ptr<ColorTables> tables;
    if (img.type != PixelType::F32) {
        uint32_t maxCode = img.type == PixelType::U8 ? 255 : 65535;
        if (img.statsValid && img.type == PixelType::U16) {
            float m = 0;
            for (uint32_t c = 0; c < std::min(gray ? 1u : 3u, ch); ++c) m = std::max(m, img.maxV[c]);
            maxCode = uint32_t(m);
        }
        tables = std::make_unique<ColorTables>(ct, v.lo, v.hi, maxCode);
    }
    float inv[3];
    for (int c = 0; c < 3; ++c) {
        const float r = v.hi[c] - v.lo[c];
        inv[c] = std::fabs(r) > 1e-20f ? 1.0f / r : 1e20f;
    }
    const uint32_t c1 = gray ? 0 : 1, c2 = gray ? 0 : 2;
    ParallelRange(ys.size(), 16, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const int32_t sy = ys[y];
            if (sy < 0) continue;
            uint32_t* dst = out.data() + y * size_t(width);
            const uint8_t* row = img.Row(uint32_t(sy));
            for (int x = 0; x < width; ++x) {
                const int32_t sx = xs[size_t(x)];
                if (sx < 0) continue;
                const size_t i = size_t(sx) * ch;
                if (img.type == PixelType::U8) {
                    dst[x] = tables->MapBGRA(row[i], row[i + c1], row[i + c2]);
                } else if (img.type == PixelType::U16) {
                    const uint16_t* r16 = reinterpret_cast<const uint16_t*>(row);
                    dst[x] = tables->MapBGRA(r16[i], r16[i + c1], r16[i + c2]);
                } else {
                    const float* rf = reinterpret_cast<const float*>(row);
                    const float s[3] = {(rf[i] - v.lo[0]) * inv[0], (rf[i + c1] - v.lo[1]) * inv[1], (rf[i + c2] - v.lo[2]) * inv[2]};
                    float o[3];
                    ApplyColorTransform(ct, s, o);
                    auto q = [](float f) { return uint32_t(std::clamp(f, 0.0f, 1.0f) * 255.0f + 0.5f); };
                    dst[x] = 0xFF000000u | (q(o[0]) << 16) | (q(o[1]) << 8) | q(o[2]);
                }
            }
        }
    });
}
}

void RenderViewBGRA(const Image& img, const ViewState& v, int width, int height, uint32_t background, std::vector<uint32_t>& out)
{
    out.assign(size_t(std::max(0, width)) * std::max(0, height), background);
    if (width <= 0 || height <= 0 || img.pixels.empty()) return;
    // Screen -> source pixel lookup (a preview has `scale` full-resolution pixels per sample).
    const double z = v.zoom * img.scale;
    std::vector<int32_t> xs(static_cast<size_t>(width)), ys(static_cast<size_t>(height));
    for (int x = 0; x < width; ++x) {
        const double ix = std::floor((x + 0.5 - v.originX) / z);
        xs[size_t(x)] = ix >= 0 && ix < img.width ? int32_t(ix) : -1;
    }
    for (int y = 0; y < height; ++y) {
        const double iy = std::floor((y + 0.5 - v.originY) / z);
        ys[size_t(y)] = iy >= 0 && iy < img.height ? int32_t(iy) : -1;
    }
    if (v.colorManage && v.channelMode == 0 && img.color.Managed()) {
        RenderManagedBGRA(img, v, xs, ys, width, out);
        return;
    }
    float inv[4];
    for (int c = 0; c < 4; ++c) {
        const float r = v.hi[c] - v.lo[c];
        inv[c] = std::fabs(r) > 1e-20f ? 255.0f / r : 1e20f;
    }
    auto map = [&](float s, int c) { return uint32_t(std::clamp((s - v.lo[c]) * inv[c], 0.0f, 255.0f) + 0.5f); };
    const uint32_t ch = img.channels;
    const bool gray = img.srcChannels <= 2 || v.channelMode != 0;
    const uint32_t grayCh = v.channelMode == 0 ? 0 : std::min<uint32_t>(v.channelMode - 1, ch - 1);
    const int lutChannel = v.channelMode == 0 ? 0 : int(v.channelMode - 1);

    // Lookup tables for integer data.
    std::vector<uint32_t> lut;
    if (img.type != PixelType::F32) {
        const size_t n = img.type == PixelType::U8 ? 256 : 65536;
        lut.resize(n * (gray ? 1 : 3));
        for (size_t i = 0; i < n; ++i) {
            if (gray) {
                const uint32_t g = map(float(i), lutChannel);
                lut[i] = 0xFF000000u | (g << 16) | (g << 8) | g;
            } else {
                lut[i] = map(float(i), 0) << 16;
                lut[n + i] = map(float(i), 1) << 8;
                lut[2 * n + i] = map(float(i), 2);
            }
        }
    }
    const size_t n = img.type == PixelType::U8 ? 256 : 65536;
    ParallelRange(size_t(height), 16, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const int32_t sy = ys[y];
            if (sy < 0) continue;
            uint32_t* dst = out.data() + y * size_t(width);
            const uint8_t* row = img.Row(uint32_t(sy));
            for (int x = 0; x < width; ++x) {
                const int32_t sx = xs[size_t(x)];
                if (sx < 0) continue;
                const size_t i = size_t(sx) * ch;
                if (img.type == PixelType::U8) {
                    if (gray) dst[x] = lut[row[i + grayCh]];
                    else dst[x] = 0xFF000000u | lut[row[i]] | lut[n + row[i + 1]] | lut[2 * n + row[i + 2]];
                } else if (img.type == PixelType::U16) {
                    const uint16_t* r16 = reinterpret_cast<const uint16_t*>(row);
                    if (gray) dst[x] = lut[r16[i + grayCh]];
                    else dst[x] = 0xFF000000u | lut[r16[i]] | lut[n + r16[i + 1]] | lut[2 * n + r16[i + 2]];
                } else {
                    const float* rf = reinterpret_cast<const float*>(row);
                    if (gray) {
                        const uint32_t g = map(rf[i + grayCh], lutChannel);
                        dst[x] = 0xFF000000u | (g << 16) | (g << 8) | g;
                    } else {
                        dst[x] = 0xFF000000u | (map(rf[i], 0) << 16) | (map(rf[i + 1], 1) << 8) | map(rf[i + 2], 2);
                    }
                }
            }
        }
    });
}

} // namespace deneb
