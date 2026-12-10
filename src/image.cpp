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

namespace {
// The pixels of img with orientation o applied, into d (img.TotalBytes(), rows of the new width).
void OrientPixels(const Image& img, int o, uint8_t* d)
{
    const uint32_t w = img.width, h = img.height;
    const size_t pb = img.PixelBytes();
    const bool swap = o >= 5;
    const uint32_t nw = swap ? h : w, nh = swap ? w : h;
    const uint8_t* s = img.pixels.data();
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
}

// Orientation o as a matrix m (row by row) taking a shown offset to an image offset: swap the axes, then flip.
struct OrientBits { bool swap, flipX, flipY; };
constexpr OrientBits kOrientBits[9] = {{false, false, false}, {false, false, false}, {false, true, false}, {false, true, true},
                                       {false, false, true},  {true, false, false},  {true, false, true},  {true, true, true},
                                       {true, true, false}};
OrientBits BitsOf(int o) { return kOrientBits[o >= 1 && o <= 8 ? o : 1]; }
void OrientMatrix(int o, int m[4])
{
    const OrientBits b = BitsOf(o);
    const int sx = b.flipX ? -1 : 1, sy = b.flipY ? -1 : 1;
    m[0] = b.swap ? 0 : sx;
    m[1] = b.swap ? sx : 0;
    m[2] = b.swap ? sy : 0;
    m[3] = b.swap ? 0 : sy;
}
}

void ApplyOrientation(Image& img, int o)
{
    if (o <= 1 || o > 8 || img.pixels.empty()) return;
    Buffer out(img.TotalBytes());
    OrientPixels(img, o, out.data());
    img.pixels = std::move(out);
    if (o >= 5) std::swap(img.width, img.height);
}

ImagePtr OrientedImage(const Image& src, int o)
{
    if (o < 1 || o > 8) o = 1;
    const bool swap = o >= 5;
    auto out = std::make_shared<Image>();
    out->Allocate(swap ? src.height : src.width, swap ? src.width : src.height, src.srcChannels, src.type, src.bitDepth);
    out->channels = src.channels;
    out->isGray = src.isGray;
    out->color = src.color;
    out->alphaOnBackground = src.alphaOnBackground;
    out->pixels.Resize(out->TotalBytes());
    out->format = src.format;
    out->details = src.details;
    out->decoder = src.decoder;
    out->scale = src.scale;
    out->fullWidth = swap ? src.fullHeight : src.fullWidth;
    out->fullHeight = swap ? src.fullWidth : src.fullHeight;
    out->statsValid = src.statsValid;
    std::memcpy(out->minV, src.minV, sizeof(src.minV));
    std::memcpy(out->maxV, src.maxV, sizeof(src.maxV));
    if (src.pixels.empty()) return out;
    if (o == 1) std::memcpy(out->pixels.data(), src.pixels.data(), src.TotalBytes());
    else OrientPixels(src, o, out->pixels.data());
    return out;
}

int ComposeOrientation(int a, int b)
{
    // The image offset of a shown one: through b's matrix, then a's.
    int ma[4], mb[4], m[4];
    OrientMatrix(a, ma);
    OrientMatrix(b, mb);
    m[0] = ma[0] * mb[0] + ma[1] * mb[2];
    m[1] = ma[0] * mb[1] + ma[1] * mb[3];
    m[2] = ma[2] * mb[0] + ma[3] * mb[2];
    m[3] = ma[2] * mb[1] + ma[3] * mb[3];
    for (int o = 1; o <= 8; ++o) {
        int t[4];
        OrientMatrix(o, t);
        if (t[0] == m[0] && t[1] == m[1] && t[2] == m[2] && t[3] == m[3]) return o;
    }
    return 1;
}

int InverseOrientation(int o)
{
    for (int i = 1; i <= 8; ++i)
        if (ComposeOrientation(o, i) == 1) return i;
    return 1;
}

uint32_t OrientationBits(int o)
{
    const OrientBits b = BitsOf(o);
    return (b.swap ? 1u : 0u) | (b.flipX ? 2u : 0u) | (b.flipY ? 4u : 0u);
}

void OrientedToImage(int o, double w, double h, double dx, double dy, double& x, double& y)
{
    const OrientBits b = BitsOf(o);
    const double ux = b.swap ? dy : dx, uy = b.swap ? dx : dy;
    x = b.flipX ? w - ux : ux;
    y = b.flipY ? h - uy : uy;
}

void ImageToOriented(int o, double w, double h, double x, double y, double& dx, double& dy)
{
    const OrientBits b = BitsOf(o);
    const double ux = b.flipX ? w - x : x, uy = b.flipY ? h - y : y;
    dx = b.swap ? uy : ux;
    dy = b.swap ? ux : uy;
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
    out->alphaOnBackground = src.alphaOnBackground;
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
