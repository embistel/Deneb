#include "image.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <mutex>
#include <vector>

namespace deneb {

void Image::Allocate(uint32_t w, uint32_t h, uint32_t srcCh, PixelType t, uint32_t bits)
{
    width = w;
    height = h;
    srcChannels = srcCh;
    channels = srcCh == 3 ? 4 : srcCh;
    type = t;
    bitDepth = bits;
    isGray = srcCh <= 2;
    pixels.Resize(TotalBytes());
    statsValid = false;
}

double Image::Sample(uint32_t x, uint32_t y, uint32_t c) const
{
    if (x >= width || y >= height || c >= channels) return 0;
    const uint8_t* p = Row(y) + size_t(x) * PixelBytes();
    switch (type) {
    case PixelType::U8: return p[c];
    case PixelType::U16: return reinterpret_cast<const uint16_t*>(p)[c];
    case PixelType::F32: return reinterpret_cast<const float*>(p)[c];
    }
    return 0;
}

double Image::NominalMax() const
{
    if (type == PixelType::F32) return 1.0;
    return double((uint64_t(1) << std::clamp<uint32_t>(bitDepth, 1, 16)) - 1);
}

template <typename T>
static void StatsT(Image& img)
{
    const uint32_t ch = img.channels;
    std::mutex m;
    float mn[4], mx[4];
    for (int c = 0; c < 4; ++c) { mn[c] = std::numeric_limits<float>::max(); mx[c] = std::numeric_limits<float>::lowest(); }
    ParallelRange(img.height, 64, [&](size_t y0, size_t y1) {
        T lmn[4], lmx[4];
        for (uint32_t c = 0; c < 4; ++c) { lmn[c] = std::numeric_limits<T>::max(); lmx[c] = std::numeric_limits<T>::lowest(); }
        for (size_t y = y0; y < y1; ++y) {
            const T* row = reinterpret_cast<const T*>(img.Row(uint32_t(y)));
            const size_t n = size_t(img.width) * ch;
            if (ch == 1) {
                T a = lmn[0], b = lmx[0];
                for (size_t i = 0; i < n; ++i) { T v = row[i]; a = v < a ? v : a; b = v > b ? v : b; }
                lmn[0] = a; lmx[0] = b;
            } else {
                for (size_t i = 0; i < n; i += ch)
                    for (uint32_t c = 0; c < ch; ++c) {
                        T v = row[i + c];
                        if (v < lmn[c]) lmn[c] = v;
                        if (v > lmx[c]) lmx[c] = v;
                    }
            }
        }
        std::lock_guard lk(m);
        for (uint32_t c = 0; c < ch; ++c) {
            if constexpr (std::is_floating_point_v<T>) {
                if (std::isfinite(lmn[c])) mn[c] = std::min(mn[c], float(lmn[c]));
                if (std::isfinite(lmx[c])) mx[c] = std::max(mx[c], float(lmx[c]));
            } else {
                mn[c] = std::min(mn[c], float(lmn[c]));
                mx[c] = std::max(mx[c], float(lmx[c]));
            }
        }
    });
    for (uint32_t c = 0; c < 4; ++c) {
        img.minV[c] = c < ch ? mn[c] : 0;
        img.maxV[c] = c < ch ? mx[c] : 0;
        if (img.minV[c] > img.maxV[c]) img.minV[c] = img.maxV[c] = 0;
    }
    img.statsValid = true;
}

void ComputeStats(Image& img)
{
    if (img.statsValid || img.pixels.empty()) return;
    switch (img.type) {
    case PixelType::U8: StatsT<uint8_t>(img); break;
    case PixelType::U16: StatsT<uint16_t>(img); break;
    case PixelType::F32: StatsT<float>(img); break;
    }
}

void RefineBitDepth(Image& img)
{
    if (img.type != PixelType::U16 || img.bitDepth < 16) return;
    // A colour tag (sRGB, Display P3, PQ, ...) reads samples on the full 16-bit scale.
    if (img.color.Tagged() || img.color.Managed() || img.color.IsLinear()) return;
    ComputeStats(img);
    float mx = 0;
    uint32_t colorCh = img.isGray ? 1 : 3;
    for (uint32_t c = 0; c < std::min(colorCh, img.channels); ++c) mx = std::max(mx, img.maxV[c]);
    uint32_t bits = 16;
    while (bits > 10 && mx < float(1u << (bits - 1))) --bits;
    img.bitDepth = bits;
}

bool CollapseGrayRGB(Image& img)
{
    if (img.channels != 4 || img.srcChannels < 3) return false;
    const size_t bps = BytesPerSample(img.type);
    const size_t n = size_t(img.width) * img.height;
    const uint8_t* p = img.pixels.data();
    // Cheap rejection on a sparse sample first, then a full check.
    auto isGrayAt = [&](size_t i) {
        const uint8_t* q = p + i * 4 * bps;
        return std::memcmp(q, q + bps, bps) == 0 && std::memcmp(q, q + 2 * bps, bps) == 0;
    };
    for (size_t i = 0; i < n; i += std::max<size_t>(1, n / 4096))
        if (!isGrayAt(i)) return false;
    std::atomic<bool> gray{true};
    ParallelRange(n, 1 << 16, [&](size_t b, size_t e) {
        for (size_t i = b; i < e && gray.load(std::memory_order_relaxed); ++i)
            if (!isGrayAt(i)) { gray = false; return; }
    });
    if (!gray) return false;
    const bool alpha = img.srcChannels == 4;
    Image out;
    out.Allocate(img.width, img.height, alpha ? 2 : 1, img.type, img.bitDepth);
    const size_t oc = out.channels;
    uint8_t* d = out.pixels.data();
    ParallelRange(n, 1 << 16, [&](size_t b, size_t e) {
        for (size_t i = b; i < e; ++i) {
            std::memcpy(d + i * oc * bps, p + i * 4 * bps, bps);
            if (alpha) std::memcpy(d + (i * oc + 1) * bps, p + (i * 4 + 3) * bps, bps);
        }
    });
    img.pixels = std::move(out.pixels);
    img.channels = out.channels;
    img.srcChannels = out.srcChannels;
    img.isGray = true;
    img.statsValid = false;
    return true;
}

bool DropOpaqueAlpha(Image& img)
{
    if (img.srcChannels != 4 && img.srcChannels != 2) return false;
    const uint32_t ch = img.channels, ac = ch - 1;
    const size_t n = size_t(img.width) * img.height;
    std::atomic<bool> opaque{true};
    ParallelRange(n, 1 << 16, [&](size_t b, size_t e) {
        for (size_t i = b; i < e && opaque.load(std::memory_order_relaxed); ++i) {
            bool o;
            if (img.type == PixelType::U8) o = img.pixels.data()[i * ch + ac] == 255;
            else if (img.type == PixelType::U16) {
                uint16_t v = reinterpret_cast<const uint16_t*>(img.pixels.data())[i * ch + ac];
                o = v == 65535 || v == uint16_t((1u << std::min(img.bitDepth, 16u)) - 1);
            } else o = reinterpret_cast<const float*>(img.pixels.data())[i * ch + ac] == 1.0f;
            if (!o) { opaque = false; return; }
        }
    });
    if (!opaque) return false;
    if (img.srcChannels == 4) {
        img.srcChannels = 3;  // storage stays RGBA; the shader ignores the padding channel
        return true;
    }
    // Gray + opaque alpha -> gray.
    const size_t bps = BytesPerSample(img.type);
    Buffer out(n * bps);
    const uint8_t* s = img.pixels.data();
    ParallelRange(n, 1 << 16, [&](size_t b, size_t e) {
        for (size_t i = b; i < e; ++i) std::memcpy(out.data() + i * bps, s + i * 2 * bps, bps);
    });
    img.pixels = std::move(out);
    img.channels = img.srcChannels = 1;
    img.statsValid = false;
    return true;
}

void ApplyOrientation(Image& img, int o)
{
    if (o <= 1 || o > 8 || img.pixels.empty()) return;
    const uint32_t w = img.width, h = img.height;
    const size_t pb = img.PixelBytes();
    const bool swap = o >= 5;
    const uint32_t nw = swap ? h : w, nh = swap ? w : h;
    Buffer out(img.TotalBytes());
    const uint8_t* s = img.pixels.data();
    uint8_t* d = out.data();
    // Destination (x, y) -> source (sx, sy) for each EXIF orientation.
    ParallelRange(nh, 32, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y)
            for (uint32_t x = 0; x < nw; ++x) {
                uint32_t sx = 0, sy = 0;
                switch (o) {
                case 2: sx = w - 1 - x; sy = uint32_t(y); break;
                case 3: sx = w - 1 - x; sy = h - 1 - uint32_t(y); break;
                case 4: sx = x; sy = h - 1 - uint32_t(y); break;
                case 5: sx = uint32_t(y); sy = x; break;
                case 6: sx = uint32_t(y); sy = h - 1 - x; break;
                case 7: sx = w - 1 - uint32_t(y); sy = h - 1 - x; break;
                case 8: sx = w - 1 - uint32_t(y); sy = x; break;
                }
                std::memcpy(d + (y * nw + x) * pb, s + (size_t(sy) * w + sx) * pb, pb);
            }
    });
    img.pixels = std::move(out);
    img.width = nw;
    img.height = nh;
}

ImagePtr CropImage(const Image& src, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    auto out = std::make_shared<Image>();
    x = std::min(x, src.width);
    y = std::min(y, src.height);
    w = std::min(w, src.width - x);
    h = std::min(h, src.height - y);
    out->Allocate(w, h, src.srcChannels, src.type, src.bitDepth);
    out->channels = src.channels;
    out->isGray = src.isGray;
    out->color = src.color;
    out->pixels.Resize(out->TotalBytes());
    out->format = src.format;
    out->details = Format("crop %ux%u at (%u, %u)", w, h, x, y);
    const size_t pb = src.PixelBytes();
    const size_t rowBytes = size_t(w) * pb;
    if (rowBytes > 0) {
        ParallelRange(h, 16, [&](size_t y0, size_t y1) {
            for (size_t r = y0; r < y1; ++r)
                std::memcpy(out->Row(uint32_t(r)), src.Row(y + uint32_t(r)) + size_t(x) * pb, rowBytes);
        });
    }
    return out;
}

} // namespace deneb
