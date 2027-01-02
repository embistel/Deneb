#include "image.h"
#include "arch.h"
#include "geo.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <type_traits>
#include <vector>


namespace deneb {

namespace {
// The pixels' size, as std::bad_alloc when it does not fit a size_t (a header's sizes, before anything is written).
size_t CheckedBytes(uint32_t w, uint32_t h, size_t pixelBytes)
{
    const uint64_t row = uint64_t(w) * pixelBytes;  // at most 2^32 x 16
    if (h && row > std::numeric_limits<size_t>::max() / h) throw std::bad_alloc();
    return size_t(row) * h;
}
}

void Image::Allocate(uint32_t w, uint32_t h, uint32_t srcCh, PixelType t, uint32_t bits)
{
    Shape(w, h, srcCh, t, bits);
    pixels.Resize(CheckedBytes(w, h, PixelBytes()));
}

void Image::Shape(uint32_t w, uint32_t h, uint32_t srcCh, PixelType t, uint32_t bits)
{
    width = w;
    height = h;
    srcChannels = srcCh;
    channels = srcCh == 3 ? 4 : srcCh;
    type = t;
    bitDepth = bits;
    isGray = srcCh <= 2;
    raw.reset();
    cmyk.reset();
    statsValid = false;
}

void Image::AllocateRawBayer(uint32_t w, uint32_t h, std::shared_ptr<RawBayer> bayer)
{
    width = w;
    height = h;
    channels = 1;
    srcChannels = 3;
    type = PixelType::U16;
    bitDepth = 16;
    isGray = false;
    color = ColorInfo{};
    color.primaries = ColorInfo::kBT709;
    color.transfer = ColorInfo::kSrgb;
    color.fullRange = true;
    raw = std::move(bayer);
    cmyk.reset();
    pixels.Resize(CheckedBytes(w, h, PixelBytes()));
    statsValid = false;
}

int RawBayer::ColorOf(uint32_t phase) const
{
    const uint32_t px = uint32_t(pattern & 1u) ^ (phase & 1u), py = uint32_t(pattern >> 1) ^ (phase >> 1);
    return px == py ? (px == 0 ? 0 : 2) : 1;
}

const char* RawBayer::PatternName() const
{
    static const char* const kNames[4] = {"RGGB", "GRBG", "GBRG", "BGGR"};
    return kNames[pattern & 3u];
}

double Image::Sample(uint32_t x, uint32_t y, uint32_t c) const
{
    if (x >= width || y >= height) return 0;
    if (IsRawBayer()) {
        if (c >= 3) return c == 3 ? 65535.0 : 0.0;
        uint16_t rgb[3];
        DemosaicRawPixel(*this, x, y, rgb);
        return rgb[c];
    }
    if (c >= channels) return 0;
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

// The least and the largest of each channel among n samples of 8 or 16 bits, 2 or 4 channels interleaved, added to lmn
// and lmx. 16 bytes at a time, where a sample's place says its channel: sample by sample, a 400 MP picture took 0.4 s of
// six cores after its decode, and takes 0.06 this way (i5-10400; the rest is what its memory gives).
template <typename T>
static void RowMinMax(const T* row, size_t n, uint32_t ch, T lmn[4], T lmx[4])
{
    constexpr size_t kLanes = 16 / sizeof(T);
    size_t i = 0;
    if (n >= kLanes) {
        __m128i lo = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row)), hi = lo;
        for (; i + kLanes <= n; i += kLanes) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + i));
            if constexpr (sizeof(T) == 1) { lo = _mm_min_epu8(lo, v); hi = _mm_max_epu8(hi, v); }
            else { lo = _mm_min_epu16(lo, v); hi = _mm_max_epu16(hi, v); }
        }
        T a[kLanes], b[kLanes];
        _mm_storeu_si128(reinterpret_cast<__m128i*>(a), lo);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(b), hi);
        for (size_t k = 0; k < kLanes; ++k) {
            lmn[k % ch] = std::min(lmn[k % ch], a[k]);
            lmx[k % ch] = std::max(lmx[k % ch], b[k]);
        }
    }
    for (; i < n; ++i) {
        lmn[i % ch] = std::min(lmn[i % ch], row[i]);
        lmx[i % ch] = std::max(lmx[i % ch], row[i]);
    }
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
            // Floats: NaN (an undefined pixel, as FITS has them) and infinities are left out; a NaN fails every
            // comparison, an infinity the bounds.
            constexpr T kLo = std::numeric_limits<T>::lowest(), kHi = std::numeric_limits<T>::max();
            if (ch == 1) {
                T a = lmn[0], b = lmx[0];
                if constexpr (std::is_floating_point_v<T>)
                    for (size_t i = 0; i < n; ++i) { T v = row[i]; a = v < a && v >= kLo ? v : a; b = v > b && v <= kHi ? v : b; }
                else
                    for (size_t i = 0; i < n; ++i) { T v = row[i]; a = v < a ? v : a; b = v > b ? v : b; }
                lmn[0] = a; lmx[0] = b;
                continue;
            }
            if constexpr (std::is_integral_v<T>) {
                if (ch == 2 || ch == 4) {
                    RowMinMax(row, n, ch, lmn, lmx);
                    continue;
                }
            }
            {
                for (size_t i = 0; i < n; i += ch)
                    for (uint32_t c = 0; c < ch; ++c) {
                        T v = row[i + c];
                        if (v < lmn[c] && v >= kLo) lmn[c] = v;
                        if (v > lmx[c] && v <= kHi) lmx[c] = v;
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
    img.lightPeak = 0;  // (of pixels that are no longer these)
    img.reachKnown = false;
    img.reachLow = img.reachHigh = img.reachWide = 1;
    if (img.IsRawBayer()) {
        // Sparse RGB stats (~65K samples) from the demosaic so Auto levels works without CPU-developing the whole RAW.
        const uint64_t total = uint64_t(img.width) * img.height;
        const uint32_t step = std::max(1u, uint32_t(std::ceil(std::sqrt(double(total) / 65536.0))));
        uint16_t mn[3] = {65535, 65535, 65535}, mx[3] = {0, 0, 0};
        for (uint32_t y = 0; y < img.height; y += step) {
            for (uint32_t x = 0; x < img.width; x += step) {
                uint16_t rgb[3];
                DemosaicRawPixel(img, x, y, rgb);
                for (int c = 0; c < 3; ++c) {
                    if (rgb[c] < mn[c]) mn[c] = rgb[c];
                    if (rgb[c] > mx[c]) mx[c] = rgb[c];
                }
            }
        }
        for (int c = 0; c < 3; ++c) { img.minV[c] = float(mn[c]); img.maxV[c] = float(mx[c]); }
        img.minV[3] = img.maxV[3] = 65535.0f;
        img.statsValid = true;
        return;
    }
    switch (img.type) {
    case PixelType::U8: StatsT<uint8_t>(img); break;
    case PixelType::U16: StatsT<uint16_t>(img); break;
    case PixelType::F32: StatsT<float>(img); break;
    }
}

void RefineBitDepth(Image& img)
{
    // (CMYK: an ink's full range is full ink, whatever the picture uses of it)
    if (img.IsRawBayer() || img.IsCmyk() || img.type != PixelType::U16 || img.bitDepth < 16) return;
    // A colour tag (sRGB, Display P3, PQ, ...) reads samples on the full 16-bit scale.
    if (img.color.Tagged() || img.color.Managed() || img.color.IsLinear()) return;
    ComputeStats(img);
    float mx = 0;
    uint32_t colorCh = img.isGray ? 1 : 3;
    for (uint32_t c = 0; c < std::min(colorCh, img.channels); ++c) mx = std::max(mx, img.maxV[c]);
    uint32_t bits = 16;
    while (bits > 10 && mx < float(1u << (bits - 1))) --bits;
    img.bitDepth = bits;
    img.depthGuessed = true;
}

bool AnyColorAtLeast(Image& img, double v)
{
    if (img.pixels.empty() || img.type == PixelType::U8) return false;
    // The image's stats, which an open makes right after the decode anyway (DecodeFile then finds them made): the
    // question costs no pass of its own. (CollapseGrayRGB and DropOpaqueAlpha drop them when they change the layout.)
    ComputeStats(img);
    const uint32_t cc = std::min(img.srcChannels <= 2 ? 1u : 3u, img.channels);
    for (uint32_t c = 0; c < cc; ++c)
        if (double(img.maxV[c]) >= v) return true;
    return false;
}

double AdjustMax(const Image& img)
{
    if (img.type != PixelType::F32) return img.NominalMax();
    if (img.color.Tagged() || img.color.Managed() || img.color.IsLinear()) return 1.0;  // 1.0 is white there
    const uint32_t colorCh = std::min(img.isGray ? 1u : 3u, img.channels);
    float mx = 0;
    if (img.statsValid) {
        for (uint32_t c = 0; c < colorCh; ++c) mx = std::max(mx, img.maxV[c]);
    } else if (!img.pixels.empty()) {
        std::mutex m;
        ParallelRange(img.height, 64, [&](size_t y0, size_t y1) {
            float local = 0;
            for (size_t y = y0; y < y1; ++y) {
                const float* p = reinterpret_cast<const float*>(img.Row(uint32_t(y)));
                for (uint32_t x = 0; x < img.width; ++x)
                    for (uint32_t c = 0; c < colorCh; ++c)
                        if (std::isfinite(p[size_t(x) * img.channels + c])) local = std::max(local, p[size_t(x) * img.channels + c]);
            }
            std::lock_guard lock(m);
            mx = std::max(mx, local);
        });
    }
    // Below 2: data on the 0..1 scale, perhaps a little over it (its excess keeps its distance from white).
    if (!std::isfinite(mx) || mx < 2.0f) return 1.0;
    const int bits = std::min(126, int(std::ceil(std::log2(double(mx) + 1.0))));
    return std::ldexp(1.0, bits) - 1.0;
}

bool CollapseGrayRGB(Image& img)
{
    if (img.IsRawBayer() || img.IsCmyk() || img.channels != 4 || img.srcChannels < 3) return false;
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

RawBayer ShiftRawBayer(const RawBayer& src, uint32_t dx, uint32_t dy)
{
    RawBayer out = src;
    out.pattern = src.pattern ^ uint8_t(((dy & 1u) << 1) | (dx & 1u));
    for (uint32_t ny = 0; ny < 2; ++ny)
        for (uint32_t nx = 0; nx < 2; ++nx) {
            const uint32_t np = (ny << 1) | nx;
            const uint32_t op = (((ny + dy) & 1u) << 1) | ((nx + dx) & 1u);
            out.black[np] = src.black[op];
            out.scale[np] = src.scale[op];
        }
    return out;
}

RawBayer OrientRawBayer(const RawBayer& src, int o, uint32_t w, uint32_t h)
{
    // The new image's pixel (x, y) is the old one at (sx, sy), as OrientPixels moves it.
    auto old = [&](uint32_t x, uint32_t y, uint32_t& sx, uint32_t& sy) {
        switch (o) {
        case 2: sx = w - 1 - x; sy = y; break;
        case 3: sx = w - 1 - x; sy = h - 1 - y; break;
        case 4: sx = x; sy = h - 1 - y; break;
        case 5: sx = y; sy = x; break;
        case 6: sx = y; sy = h - 1 - x; break;
        case 7: sx = w - 1 - y; sy = h - 1 - x; break;
        case 8: sx = w - 1 - y; sy = x; break;
        default: sx = x; sy = y; break;
        }
    };
    RawBayer out = src;
    if (o < 1 || o > 8 || w < 2 || h < 2) return out;
    const uint32_t nw = o >= 5 ? h : w;
    uint32_t op[4];
    int color[4];
    for (uint32_t dy = 0; dy < 2; ++dy) {
        for (uint32_t dx = 0; dx < 2; ++dx) {
            uint32_t sx = 0, sy = 0;
            old(std::min(dx, nw - 1), std::min(dy, (o >= 5 ? w : h) - 1), sx, sy);
            op[dy * 2 + dx] = (sy & 1u) * 2 + (sx & 1u);
            color[dy * 2 + dx] = src.ColorOf(op[dy * 2 + dx]);
        }
    }
    for (int p = 0; p < 4; ++p) {
        out.black[p] = src.black[op[p]];
        out.scale[p] = src.scale[op[p]];
    }
    out.pattern = color[0] == 0 ? 0 : color[0] == 2 ? 3 : color[1] == 0 ? 1 : 2;
    return out;
}

void ApplyOrientation(Image& img, int o)
{
    if (o <= 1 || o > 8 || img.pixels.empty()) return;
    const uint32_t oldW = img.width, oldH = img.height;
    Buffer out(img.TotalBytes());
    OrientPixels(img, o, out.data());
    img.pixels = std::move(out);
    if (o >= 5) std::swap(img.width, img.height);
    if (img.IsRawBayer()) img.raw = std::make_shared<RawBayer>(OrientRawBayer(*img.raw, o, oldW, oldH));
    if (img.geo && !img.IsPreview()) img.geo = std::make_shared<const GeoRef>(img.geo->Turned(o, oldW, oldH, img.width, img.height));
}

ImagePtr OrientedImage(const Image& src, int o)
{
    if (o < 1 || o > 8) o = 1;
    const bool swap = o >= 5;
    auto out = std::make_shared<Image>();
    if (src.IsRawBayer()) {
        out->AllocateRawBayer(swap ? src.height : src.width, swap ? src.width : src.height,
                              std::make_shared<RawBayer>(OrientRawBayer(*src.raw, o, src.width, src.height)));
    } else {
        out->Allocate(swap ? src.height : src.width, swap ? src.width : src.height, src.srcChannels, src.type, src.bitDepth);
        out->channels = src.channels;
        out->isGray = src.isGray;
        out->pixels.Resize(out->TotalBytes());
    }
    out->cmyk = src.cmyk;
    out->color = src.color;
    out->format = src.format;
    out->details = src.details;
    out->bayerInfo = src.bayerInfo;
    out->decoder = src.decoder;
    out->isPreview = src.isPreview;
    out->scale = src.scale;
    out->fullWidth = swap ? src.fullHeight : src.fullWidth;
    out->fullHeight = swap ? src.fullWidth : src.fullHeight;
    out->statsValid = src.statsValid;
    std::memcpy(out->minV, src.minV, sizeof(src.minV));
    std::memcpy(out->maxV, src.maxV, sizeof(src.maxV));
    out->lightPeak = src.lightPeak;
    out->reachKnown = src.reachKnown;
    out->reachLow = src.reachLow;
    out->reachHigh = src.reachHigh;
    out->reachWide = src.reachWide;
    if (src.geo && !src.IsPreview()) out->geo = std::make_shared<const GeoRef>(src.geo->Turned(o, src.width, src.height, out->width, out->height));
    out->bandPick = src.bandPick;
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

ImagePtr CropForAdjust(const Image& src, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    ImagePtr out = CropImage(src, x, y, w, h);
    if (out && src.statsValid) {
        std::copy(std::begin(src.minV), std::end(src.minV), std::begin(out->minV));
        std::copy(std::begin(src.maxV), std::end(src.maxV), std::begin(out->maxV));
        out->lightPeak = src.lightPeak;
        out->reachKnown = src.reachKnown;
        out->reachLow = src.reachLow;
        out->reachHigh = src.reachHigh;
        out->reachWide = src.reachWide;
        out->statsValid = true;
    }
    return out;
}

ImagePtr CropImage(const Image& src, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    auto out = std::make_shared<Image>();
    x = std::min(x, src.width);
    y = std::min(y, src.height);
    w = std::min(w, src.width - x);
    h = std::min(h, src.height - y);
    if (src.IsRawBayer()) {
        out->AllocateRawBayer(w, h, std::make_shared<RawBayer>(ShiftRawBayer(*src.raw, x, y)));
    } else {
        out->Allocate(w, h, src.srcChannels, src.type, src.bitDepth);
        out->channels = src.channels;
        out->isGray = src.isGray;
        out->pixels.Resize(out->TotalBytes());
    }
    out->cmyk = src.cmyk;
    out->color = src.color;
    out->alphaOnBackground = src.alphaOnBackground;
    out->format = src.format;
    out->decoder = src.decoder;
    out->details = Format("crop %ux%u at (%u, %u)", w, h, x, y);
    if (src.geo && !src.IsPreview()) out->geo = std::make_shared<const GeoRef>(src.geo->Cropped(x, y, w, h));
    out->bandPick = src.bandPick;
    // A Bayer frame's pattern from the crop's top left: moved by an odd column or row.
    if (src.cfa.size() == 4)
        for (uint32_t i = 0; i < 4; ++i) out->cfa += src.cfa[(((i >> 1) + y) & 1) * 2 + (((i & 1) + x) & 1)];
    out->debayered = src.debayered;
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

namespace {

double Lanczos3(double x)
{
    x = std::abs(x);
    if (x < 1e-9) return 1;
    if (x >= 3) return 0;
    constexpr double kPi = 3.14159265358979323846;
    const double px = kPi * x;
    return 3 * std::sin(px) * std::sin(px / 3) / (px * px);
}

// The weights of resampling n samples to m along one axis: output i is the sum over k < count[i] of
// weights[offset[i] + k] times input first[i] + k. Lanczos-3, stretched over the inputs one output covers when it
// shrinks (so every input counts: no aliasing), centres aligned as pixel areas; a sample beyond the edge is the edge's.
struct Taps {
    std::vector<int32_t> first, count;
    std::vector<size_t> offset;
    std::vector<float> weights;
    void Make(uint32_t n, uint32_t m)
    {
        first.resize(m);
        count.resize(m);
        offset.resize(m);
        if (n == m) {  // this axis stays: each output is its own input
            weights.assign(m, 1.0f);
            for (uint32_t i = 0; i < m; ++i) { first[i] = int32_t(i); count[i] = 1; offset[i] = i; }
            return;
        }
        const double scale = double(n) / m, widen = std::max(1.0, scale), support = 3 * widen;
        std::vector<double> w;
        for (uint32_t i = 0; i < m; ++i) {
            const double centre = (i + 0.5) * scale - 0.5;
            const int lo = int(std::ceil(centre - support)), hi = int(std::floor(centre + support));
            const int a = std::clamp(lo, 0, int(n) - 1), b = std::clamp(hi, 0, int(n) - 1);
            w.assign(size_t(b - a + 1), 0.0);
            double sum = 0;
            for (int j = lo; j <= hi; ++j) {
                const double k = Lanczos3((j - centre) / widen);
                w[size_t(std::clamp(j, 0, int(n) - 1) - a)] += k;
                sum += k;
            }
            first[i] = a;
            count[i] = b - a + 1;
            offset[i] = weights.size();
            for (double v : w) weights.push_back(float(v / sum));
        }
    }
};

// Row y of src filtered across into dst (w x pc floats), colour premultiplied by alpha (its channel: ac, < 0 none).
template <typename T>
void ResizeAcross(const Image& src, uint32_t y, const Taps& tx, uint32_t pc, int ac, float alphaScale, float* dst)
{
    const T* s = reinterpret_cast<const T*>(src.Row(y));
    const uint32_t ic = src.channels, w = uint32_t(tx.first.size());
    for (uint32_t x = 0; x < w; ++x, dst += pc) {
        float acc[4] = {0, 0, 0, 0};
        const float* wt = tx.weights.data() + tx.offset[x];
        const T* p = s + size_t(tx.first[x]) * ic;
        const int32_t n = tx.count[x];
        if (ac < 0) {
            for (int32_t k = 0; k < n; ++k, p += ic)
                for (uint32_t c = 0; c < pc; ++c) acc[c] += wt[k] * float(p[c]);
        } else {
            for (int32_t k = 0; k < n; ++k, p += ic) {
                const float a = float(p[ac]), m = wt[k] * a * alphaScale;
                for (uint32_t c = 0; c < pc; ++c) acc[c] += (int(c) == ac ? wt[k] * a : m * float(p[c]));
            }
        }
        for (uint32_t c = 0; c < pc; ++c) dst[c] = acc[c];
    }
}

// One output row from its sums (w x pc floats, premultiplied as ResizeAcross left them): rounded and clamped to the
// type's range (integers: 0 .. the bit depth's maximum), the padding channel of RGB opaque.
template <typename T>
void ResizeStore(Image& out, uint32_t y, const float* acc, uint32_t pc, int ac, float alphaScale)
{
    T* d = reinterpret_cast<T*>(out.Row(y));
    const uint32_t oc = out.channels;
    const float top = std::is_floating_point_v<T> ? std::numeric_limits<float>::max() : float(out.NominalMax());
    const float bottom = std::is_floating_point_v<T> ? std::numeric_limits<float>::lowest() : 0.0f;
    for (uint32_t x = 0; x < out.width; ++x, d += oc, acc += pc) {
        const float a = ac >= 0 ? acc[ac] * alphaScale : 1.0f;
        for (uint32_t c = 0; c < pc; ++c) {
            float v = acc[c];
            if (ac >= 0 && int(c) != ac) v = a > 1e-6f ? v / a : 0.0f;
            v = std::clamp(v, bottom, top);
            if constexpr (std::is_floating_point_v<T>) d[c] = v;
            else d[c] = T(v + 0.5f);
        }
        if (oc > pc) d[pc] = T(std::is_floating_point_v<T> ? 1.0f : top);
    }
}

// Rows [from, to) of out, from the picture tx and ty are of: src has its rows from `top` on, all that those need.
template <typename T>
bool ResizeRows(const Image& src, uint32_t top, Image& out, uint32_t from, uint32_t to, const Taps& tx, const Taps& ty, Progress* progress)
{
    const uint32_t pc = src.srcChannels == 3 && !src.IsCmyk() ? 3 : src.channels;  // RGB: not its padding channel (CMYK: K)
    const int ac = src.srcChannels == 2 || src.srcChannels == 4 ? int(src.srcChannels) - 1 : -1;
    const float alphaScale = float(1.0 / src.NominalMax());
    const size_t rowFloats = size_t(out.width) * pc;
    // Bands of output rows, one a task: the input rows a band needs are filtered across (a few at its edges twice,
    // by the bands either side), then down into its rows. Memory: a band's rows, not a whole image of floats.
    constexpr uint32_t kBand = 16;
    const uint32_t bands = (to - from + kBand - 1) / kBand;
    std::atomic<bool> stop{false};
    if (progress) progress->SetTotal(bands);
    ParallelFor(bands, [&](size_t b) {
        if (stop.load(std::memory_order_relaxed)) return;
        if (progress && progress->Cancelled()) { stop = true; return; }
        const uint32_t y0 = from + uint32_t(b) * kBand, y1 = std::min(to, y0 + kBand);
        int32_t r0 = ty.first[y0], r1 = r0;
        for (uint32_t y = y0; y < y1; ++y) {
            r0 = std::min(r0, ty.first[y]);
            r1 = std::max(r1, ty.first[y] + ty.count[y]);
        }
        std::vector<float> across(size_t(r1 - r0) * rowFloats);
        for (int32_t r = r0; r < r1; ++r) ResizeAcross<T>(src, uint32_t(r) - top, tx, pc, ac, alphaScale, across.data() + size_t(r - r0) * rowFloats);
        std::vector<float> acc(rowFloats);
        for (uint32_t y = y0; y < y1; ++y) {
            std::fill(acc.begin(), acc.end(), 0.0f);
            const float* wt = ty.weights.data() + ty.offset[y];
            for (int32_t k = 0; k < ty.count[y]; ++k) {
                const float* row = across.data() + size_t(ty.first[y] + k - r0) * rowFloats;
                const float c = wt[k];
                for (size_t i = 0; i < rowFloats; ++i) acc[i] += c * row[i];
            }
            ResizeStore<T>(out, y, acc.data(), pc, ac, alphaScale);
        }
        if (progress) progress->Add(1);
    });
    return !stop.load();
}

bool ResizeRows(const Image& src, uint32_t top, Image& out, uint32_t from, uint32_t to, const Taps& tx, const Taps& ty, Progress* progress = nullptr)
{
    switch (src.type) {
    case PixelType::U8: return ResizeRows<uint8_t>(src, top, out, from, to, tx, ty, progress);
    case PixelType::U16: return ResizeRows<uint16_t>(src, top, out, from, to, tx, ty, progress);
    case PixelType::F32: return ResizeRows<float>(src, top, out, from, to, tx, ty, progress);
    }
    return false;
}

// An image for src's pixels at w x h.
std::shared_ptr<Image> ResizedOf(const Image& src, uint32_t w, uint32_t h)
{
    auto out = std::make_shared<Image>();
    out->Allocate(w, h, src.srcChannels, src.type, src.bitDepth);
    out->channels = src.channels;
    out->isGray = src.isGray;
    out->cmyk = src.cmyk;
    out->color = src.color;
    out->alphaOnBackground = src.alphaOnBackground;
    out->pixels.Resize(out->TotalBytes());
    out->format = src.format;
    out->details = Format("resized %ux%u to %ux%u", src.width, src.height, w, h);
    if (src.geo && !src.IsPreview()) out->geo = std::make_shared<const GeoRef>(src.geo->Turned(1, src.width, src.height, w, h));
    out->bandPick = src.bandPick;
    return out;
}

}  // namespace

namespace {
// ---- box reduction of a block of pixels on the CPU (parts of a very large TIFF read from the file)
// Output pixel (x, y) is the mean of the input pixels of the F x F block at (x F, y F); at the right and bottom
// edge the block holds fewer (sizes are rounded up), so every input pixel counts. Integers are rounded. Floats: NaN (an
// undefined pixel: nodata, a FITS BLANK) is left out, and only a block of nothing else is NaN.
inline float MeanOfDefined(const uint8_t* in0, size_t srcPitch, size_t first, uint32_t ch, uint32_t rows, uint32_t cols)
{
    float sum = 0;
    uint32_t n = 0;
    for (uint32_t r = 0; r < rows; ++r) {
        const float* in = reinterpret_cast<const float*>(in0 + size_t(r) * srcPitch) + first;
        for (uint32_t i = 0; i < cols; ++i)
            if (const float v = in[size_t(i) * ch]; !std::isnan(v)) sum += v, ++n;
    }
    return n ? sum / float(n) : std::numeric_limits<float>::quiet_NaN();
}
template <typename T, uint32_t CH, uint32_t F>
void ReduceRows(const uint8_t* src, size_t srcPitch, uint32_t sw, uint32_t sh, uint8_t* dst, size_t dstPitch, uint32_t dw,
                uint32_t y0, uint32_t y1)
{
    using Acc = std::conditional_t<std::is_same_v<T, float>, float, uint32_t>;
    const uint32_t fullCols = sw / F;  // output columns whose block is whole
    for (uint32_t y = y0; y < y1; ++y) {
        const uint32_t sy0 = y * F, rowsIn = std::min(sh - sy0, F);
        T* out = reinterpret_cast<T*>(dst + size_t(y) * dstPitch);
        const uint8_t* in0 = src + size_t(sy0) * srcPitch;
        uint32_t x = 0;
        if (rowsIn == F) {
            for (; x < fullCols; ++x) {
                Acc sum[CH] = {};
                for (uint32_t r = 0; r < F; ++r) {
                    const T* in = reinterpret_cast<const T*>(in0 + size_t(r) * srcPitch) + size_t(x) * F * CH;
                    for (uint32_t i = 0; i < F; ++i)
                        for (uint32_t c = 0; c < CH; ++c) sum[c] += in[i * CH + c];
                }
                for (uint32_t c = 0; c < CH; ++c) {
                    if constexpr (std::is_same_v<T, float>)
                        out[size_t(x) * CH + c] = std::isnan(sum[c]) ? MeanOfDefined(in0, srcPitch, size_t(x) * F * CH + c, CH, F, F)
                                                                     : sum[c] * (1.0f / float(F * F));
                    else out[size_t(x) * CH + c] = T((sum[c] + F * F / 2) / (F * F));
                }
            }
        }
        for (; x < dw; ++x) {  // edge blocks
            const uint32_t sx0 = x * F, colsIn = std::min(sw - sx0, F);
            Acc sum[CH] = {};
            for (uint32_t r = 0; r < rowsIn; ++r) {
                const T* in = reinterpret_cast<const T*>(in0 + size_t(r) * srcPitch) + size_t(sx0) * CH;
                for (uint32_t i = 0; i < colsIn; ++i)
                    for (uint32_t c = 0; c < CH; ++c) sum[c] += in[i * CH + c];
            }
            const uint32_t n = rowsIn * colsIn;
            for (uint32_t c = 0; c < CH; ++c) {
                if constexpr (std::is_same_v<T, float>)
                    out[size_t(x) * CH + c] = std::isnan(sum[c]) ? MeanOfDefined(in0, srcPitch, size_t(sx0) * CH + c, CH, rowsIn, colsIn)
                                                                 : sum[c] / float(n);
                else out[size_t(x) * CH + c] = T((sum[c] + n / 2) / n);
            }
        }
    }
}

template <typename T, uint32_t CH>
void ReduceRowsBy(uint32_t f, const uint8_t* src, size_t srcPitch, uint32_t sw, uint32_t sh, uint8_t* dst, size_t dstPitch,
                  uint32_t dw, uint32_t y0, uint32_t y1)
{
    if (f == 4) ReduceRows<T, CH, 4>(src, srcPitch, sw, sh, dst, dstPitch, dw, y0, y1);
    else ReduceRows<T, CH, 2>(src, srcPitch, sw, sh, dst, dstPitch, dw, y0, y1);
}
}

void ReduceBlock(PixelType type, uint32_t ch, uint32_t f, const uint8_t* src, size_t srcPitch, uint32_t sw, uint32_t sh,
                 uint8_t* dst, size_t dstPitch, bool parallel)
{
    const uint32_t dw = (sw + f - 1) / f, dh = (sh + f - 1) / f;
    const auto rows = [&](size_t a, size_t b) {
        const uint32_t y0 = uint32_t(a), y1 = uint32_t(b);
        const auto run = [&](auto tag, auto chTag) {
            using T = decltype(tag);
            constexpr uint32_t C = decltype(chTag)::value;
            ReduceRowsBy<T, C>(f, src, srcPitch, sw, sh, dst, dstPitch, dw, y0, y1);
        };
        const auto byChannels = [&](auto tag) {
            if (ch == 1) run(tag, std::integral_constant<uint32_t, 1>{});
            else if (ch == 2) run(tag, std::integral_constant<uint32_t, 2>{});
            else run(tag, std::integral_constant<uint32_t, 4>{});
        };
        if (type == PixelType::U8) byChannels(uint8_t{});
        else if (type == PixelType::U16) byChannels(uint16_t{});
        else byChannels(float{});
    };
    if (parallel) ParallelRange(dh, 16, rows);
    else rows(0, dh);
}

namespace {
// ---- streaming: an image reduced by F (2 or 4) for zooming out: the kernel of the default zoom filter, Catmull-Rom, widened F times
// (4 F taps an axis). A mean of F x F pixels alone lets fine regular detail through, a printed picture's dots above all,
// folded into a coarse pattern no zoom filter can take out again (moire). Rows first, then columns, in strips narrow
// enough for the rows under the kernel to stay in the L2 cache. 8-bit samples in 16-bit integers, the others in floats.
constexpr uint32_t kShrinkStrip = 256;  // output pixels

// One side of the symmetric kernel, nearest tap first: 2 F weights, both sides together 1.
template <uint32_t F>
struct ShrinkKernel {
    static constexpr uint32_t kSide = 2 * F;
    float weight[kSide];
    int16_t code[kSide];  // the same in 1/16384
    ShrinkKernel()
    {
        double sum = 0, w[kSide];
        for (uint32_t k = 0; k < kSide; ++k) {
            const double x = (k + 0.5) / F;
            w[k] = x < 1 ? (1.5 * x - 2.5) * x * x + 1 : ((-0.5 * x + 2.5) * x - 4) * x + 2;
            sum += w[k];
        }
        int left = 8192;
        for (uint32_t k = 0; k < kSide; ++k) {
            weight[k] = float(w[k] / (2 * sum));
            code[k] = int16_t(std::lround(w[k] / (2 * sum) * 16384));
            left -= code[k];
        }
        code[0] = int16_t(code[0] + left);  // exactly one half: a flat area keeps its value
    }
};

// out[i] = sum over k of w[k] (a[k][i] + b[k][i]), 8-bit pictures. Down the columns 8-bit samples make 16-bit ones in 1/32
// (within [-2048, 10240] whatever the overshoot, so two of them add up in 16 bits), along the rows those make 8-bit ones.
template <uint32_t SIDE, typename In, typename Out>
void ShrinkSum(const In* const* a, const In* const* b, const int16_t* w, size_t n, Out* out)
{
    constexpr bool down = std::is_same_v<In, uint8_t>;
    constexpr int kShift = down ? 9 : 19;
    size_t i = 0;
#if DENEB_NEON  // NEON multiplies and adds a tap at a time: no words interleaved for a pair of them
    const int32x4_t round = vdupq_n_s32(1 << (kShift - 1));
    for (; i + 8 <= n; i += 8) {
        int32x4_t lo = round, hi = round;
        for (uint32_t k = 0; k < SIDE; ++k) {
            int16x8_t p;
            if constexpr (down) p = vreinterpretq_s16_u16(vaddl_u8(vld1_u8(a[k] + i), vld1_u8(b[k] + i)));
            else p = vaddq_s16(vld1q_s16(a[k] + i), vld1q_s16(b[k] + i));
            lo = vmlal_n_s16(lo, vget_low_s16(p), w[k]);
            hi = vmlal_high_n_s16(hi, p, w[k]);
        }
        const int16x8_t v = vcombine_s16(vqmovn_s32(vshrq_n_s32(lo, kShift)), vqmovn_s32(vshrq_n_s32(hi, kShift)));
        if constexpr (down) vst1q_s16(out + i, v);
        else vst1_u8(out + i, vqmovun_s16(v));
    }
#else
    const __m256i round = _mm256_set1_epi32(1 << (kShift - 1));
    const auto load = [](const In* p) {
        if constexpr (down) return _mm256_cvtepu8_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)));
        else return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    };
    for (; i + 16 <= n; i += 16) {
        __m256i lo = round, hi = round;
        for (uint32_t k = 0; k < SIDE; k += 2) {
            const __m256i p = _mm256_add_epi16(load(a[k] + i), load(b[k] + i));
            const __m256i q = _mm256_add_epi16(load(a[k + 1] + i), load(b[k + 1] + i));
            const __m256i c = _mm256_set1_epi32(int(uint32_t(uint16_t(w[k])) | uint32_t(uint16_t(w[k + 1])) << 16));
            lo = _mm256_add_epi32(lo, _mm256_madd_epi16(_mm256_unpacklo_epi16(p, q), c));
            hi = _mm256_add_epi32(hi, _mm256_madd_epi16(_mm256_unpackhi_epi16(p, q), c));
        }
        const __m256i v = _mm256_packs_epi32(_mm256_srai_epi32(lo, kShift), _mm256_srai_epi32(hi, kShift));
        if constexpr (down) _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i), v);
        else _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), _mm_packus_epi16(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1)));
    }
#endif
    for (; i < n; ++i) {
        int s = 1 << (kShift - 1);
        for (uint32_t k = 0; k < SIDE; ++k) s += w[k] * (int(a[k][i]) + int(b[k][i]));
        s >>= kShift;
        out[i] = Out(down ? s : std::clamp(s, 0, 255));
    }
}
// The same of 16-bit and float samples, floats between the two passes.
template <uint32_t SIDE, typename In, typename Out>
void ShrinkSum(const In* const* a, const In* const* b, const float* w, size_t n, Out* out)
{
    const auto load = [](const In* p) {
        if constexpr (std::is_same_v<In, uint16_t>) return _mm256_cvtepi32_ps(_mm256_cvtepu16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p))));
        else return _mm256_loadu_ps(p);
    };
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        __m256 s = _mm256_mul_ps(_mm256_set1_ps(w[0]), _mm256_add_ps(load(a[0] + i), load(b[0] + i)));
        for (uint32_t k = 1; k < SIDE; ++k) s = _mm256_add_ps(s, _mm256_mul_ps(_mm256_set1_ps(w[k]), _mm256_add_ps(load(a[k] + i), load(b[k] + i))));
        if constexpr (std::is_same_v<Out, uint16_t>) {
            const __m256i v = _mm256_cvtps_epi32(s);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), _mm_packus_epi32(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1)));
        } else {
            _mm256_storeu_ps(out + i, s);
        }
    }
    for (; i < n; ++i) {
        float s = w[0] * (float(a[0][i]) + float(b[0][i]));
        for (uint32_t k = 1; k < SIDE; ++k) s = s + w[k] * (float(a[k][i]) + float(b[k][i]));
        if constexpr (std::is_same_v<Out, uint16_t>) out[i] = uint16_t(std::clamp(int(std::lrint(s)), 0, 65535));
        else out[i] = s;
    }
}

template <typename T, uint32_t CH, uint32_t F>
void ShrinkRows(const uint8_t* src, size_t srcPitch, uint32_t sw, uint32_t sh, uint32_t x0, uint32_t dw, uint8_t* dst, size_t dstPitch, uint32_t y0,
                uint32_t rowFrom, uint32_t rowTo)
{
    static const ShrinkKernel<F> kernel;
    constexpr uint32_t kSide = ShrinkKernel<F>::kSide, kReach = kSide / F;  // kReach: the kernel's reach in output pixels
    constexpr bool codes = std::is_same_v<T, uint8_t>;
    using Mid = std::conditional_t<codes, int16_t, float>;
    struct Px { Mid c[CH]; };
    const auto weights = [&] { if constexpr (codes) return kernel.code; else return kernel.weight; }();
    // One row of the strip, reduced down the columns, with kReach F source pixels on either side; and its pixels dealt
    // out to F rows by their place in the block, so the kernel's taps along the row are rows as well.
    std::vector<Px> across(size_t(kShrinkStrip + 2 * kReach) * F), dealt(across.size());
    const T* up[kSide];
    const T* down[kSide];
    const Mid* left[kSide];
    const Mid* right[kSide];
    for (uint32_t sx = 0; sx < dw; sx += kShrinkStrip) {
        const uint32_t n = std::min(kShrinkStrip, dw - sx), per = n + 2 * kReach;
        const int64_t first = (int64_t(x0) + sx - kReach) * F;  // the source column of across[0]
        const int64_t c0 = std::clamp<int64_t>(first, 0, sw - 1), c1 = std::clamp<int64_t>(first + int64_t(per) * F, c0 + 1, sw);
        for (uint32_t k = 0; k < kSide; ++k) {
            const auto at = [&](int o) {  // tap o pixels from the first of the block: which of the F rows, and where in it
                const int block = o >= 0 ? o / int(F) : -((int(F) - 1 - o) / int(F));
                return dealt[size_t(o - block * int(F)) * per + size_t(int(kReach) + block)].c;
            };
            left[k] = at(int(F / 2) - 1 - int(k));
            right[k] = at(int(F / 2) + int(k));
        }
        for (uint32_t y = rowFrom; y < rowTo; ++y) {
            const int64_t mid = (int64_t(y0) + y) * F + F / 2;  // the first row under the kernel's middle
            for (uint32_t k = 0; k < kSide; ++k) {
                const auto row = [&](int64_t r) { return reinterpret_cast<const T*>(src + size_t(std::clamp<int64_t>(r, 0, int64_t(sh) - 1)) * srcPitch) + size_t(c0) * CH; };
                up[k] = row(mid - 1 - k);
                down[k] = row(mid + k);
            }
            ShrinkSum<kSide>(up, down, weights, size_t(c1 - c0) * CH, across[size_t(c0 - first)].c);
            std::fill(across.begin(), across.begin() + (c0 - first), across[size_t(c0 - first)]);  // beyond the image: its edge
            std::fill(across.begin() + (c1 - first), across.begin() + size_t(per) * F, across[size_t(c1 - first) - 1]);
            for (uint32_t x = 0; x < per; ++x)
                for (uint32_t f = 0; f < F; ++f) dealt[size_t(f) * per + x] = across[size_t(x) * F + f];
            T* out = reinterpret_cast<T*>(dst + size_t(y) * dstPitch) + size_t(sx) * CH;
            ShrinkSum<kSide>(left, right, weights, size_t(n) * CH, out);
            if constexpr (std::is_same_v<T, float>) {
                // An undefined pixel (NaN) under the kernel: the mean of the block's defined ones, so it does not spread.
                for (size_t i = 0; i < size_t(n) * CH; ++i) {
                    if (!std::isnan(out[i])) continue;
                    const uint32_t bx = std::min((x0 + sx + uint32_t(i / CH)) * F, sw - 1), by = std::min((y0 + y) * F, sh - 1);
                    out[i] = MeanOfDefined(src + size_t(by) * srcPitch, srcPitch, size_t(bx) * CH + i % CH, CH, std::min(F, sh - by), std::min(F, sw - bx));
                }
            }
        }
    }
}
}

void ShrinkBlock(PixelType type, uint32_t ch, uint32_t f, const uint8_t* src, size_t srcPitch, uint32_t sw, uint32_t sh, uint32_t x0,
                 uint32_t y0, uint32_t dw, uint32_t dh, uint8_t* dst, size_t dstPitch, bool parallel)
{
    if (!sw || !sh || !dw || !dh) return;
    const auto rows = [&](size_t a, size_t b) {
        const auto run = [&](auto tag, auto chTag) {
            using T = decltype(tag);
            constexpr uint32_t C = decltype(chTag)::value;
            if (f == 4) ShrinkRows<T, C, 4>(src, srcPitch, sw, sh, x0, dw, dst, dstPitch, y0, uint32_t(a), uint32_t(b));
            else ShrinkRows<T, C, 2>(src, srcPitch, sw, sh, x0, dw, dst, dstPitch, y0, uint32_t(a), uint32_t(b));
        };
        const auto byChannels = [&](auto tag) {
            if (ch == 1) run(tag, std::integral_constant<uint32_t, 1>{});
            else if (ch == 2) run(tag, std::integral_constant<uint32_t, 2>{});
            else run(tag, std::integral_constant<uint32_t, 4>{});
        };
        if (type == PixelType::U8) byChannels(uint8_t{});
        else if (type == PixelType::U16) byChannels(uint16_t{});
        else byChannels(float{});
    };
    if (parallel) ParallelRange(dh, 16, rows);
    else rows(0, dh);
}

ImagePtr ResizeImage(const Image& src, uint32_t w, uint32_t h, Progress* progress)
{
    if (!w || !h || !src.width || !src.height) return nullptr;
    if (src.IsRawBayer()) {  // a camera RAW's mosaic: its developed pixels are resized
        const ImagePtr developed = DevelopRawImage(src);
        return developed ? ResizeImage(*developed, w, h, progress) : nullptr;
    }
    const std::shared_ptr<Image> out = ResizedOf(src, w, h);
    Taps tx, ty;
    tx.Make(src.width, w);
    ty.Make(src.height, h);
    return ResizeRows(src, 0, *out, 0, h, tx, ty, progress) ? out : nullptr;
}

ImagePtr ResizeMade(const Image& src, uint32_t times, uint32_t most, uint32_t w, uint32_t h, const RowMaker& make)
{
    if (!w || !h || !src.width || !src.height || !times || !most || src.IsRawBayer()) return nullptr;
    const std::shared_ptr<Image> out = ResizedOf(src, w, h);
    const uint32_t high = src.height * times;
    Taps tx, ty;
    tx.Make(src.width * times, w);
    ty.Make(high, h);
    // The rows [top, end) of the picture: those just made, under the few before them that the next ones of out still need.
    Image held;
    held.Allocate(src.width * times, std::min(high, most + uint32_t(*std::max_element(ty.count.begin(), ty.count.end()))), src.srcChannels, src.type, src.bitDepth);
    held.channels = src.channels;
    held.cmyk = src.cmyk;
    held.pixels.Resize(held.TotalBytes());
    uint32_t top = 0, end = 0;
    for (uint32_t y = 0; y < h;) {
        uint32_t to = y;
        while (to < h && uint32_t(ty.first[to] + ty.count[to]) <= end) ++to;
        if (to > y) {
            if (!ResizeRows(held, top, *out, y, to, tx, ty)) return nullptr;
            y = to;
            continue;
        }
        const uint32_t from = std::min(uint32_t(ty.first[y]), end), n = std::min(most, high - end);
        std::memmove(held.pixels.data(), held.Row(from - top), size_t(end - from) * held.RowBytes());
        top = from;
        if (!make(end, n, held.Row(end - top), held.RowBytes())) return nullptr;
        end += n;
    }
    return out;
}

} // namespace deneb
