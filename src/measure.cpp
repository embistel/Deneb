#include "measure.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <type_traits>

namespace deneb {

namespace {

// A pixel of the image as shown (dx, dy) -> the image's own pixel: swap first, then flip (as OrientedToImage).
struct Shown {
    bool swap = false, flipX = false, flipY = false;
    int w = 0, h = 0;
    Shown(const Image& img, int orientation)
    {
        const uint32_t b = OrientationBits(orientation);
        swap = (b & 1) != 0;
        flipX = (b & 2) != 0;
        flipY = (b & 4) != 0;
        w = int(img.width);
        h = int(img.height);
    }
    int Width() const { return swap ? h : w; }
    int Height() const { return swap ? w : h; }
    void ToImage(int dx, int dy, int& x, int& y) const
    {
        const int ux = swap ? dy : dx, uy = swap ? dx : dy;
        x = flipX ? w - 1 - ux : ux;
        y = flipY ? h - 1 - uy : uy;
    }
};

struct Sums {
    double sum[4] = {}, mn[4], mx[4];
    uint64_t n[4] = {};
    Sums()
    {
        std::fill(mn, mn + 4, std::numeric_limits<double>::infinity());
        std::fill(mx, mx + 4, -std::numeric_limits<double>::infinity());
    }
    void Add(const Sums& o, uint32_t count)
    {
        for (uint32_t c = 0; c < count; ++c) {
            sum[c] += o.sum[c];
            n[c] += o.n[c];
            mn[c] = std::min(mn[c], o.mn[c]);
            mx[c] = std::max(mx[c], o.mx[c]);
        }
    }
};

template <typename T>
bool Usable(T v)
{
    if constexpr (std::is_floating_point_v<T>) return std::isfinite(v);
    else return true;
}

template <typename T>
void ProfileT(const Image& img, const Shown& map, bool vertical, const MeasureChannels& ch, LineProfile& out)
{
    const int count = out.to - out.from;
    const size_t pixel = img.channels;
    const uint32_t k = ch.count;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (uint32_t c = 0; c < k; ++c) {
        out.mean[c].assign(size_t(count), nan);
        out.lo[c].assign(size_t(count), nan);
        out.hi[c].assign(size_t(count), nan);
    }
    const auto at = [&](int along, int across) {
        int x, y;
        if (vertical) map.ToImage(across, along, x, y);
        else map.ToImage(along, across, x, y);
        return reinterpret_cast<const T*>(img.Row(uint32_t(y))) + size_t(x) * pixel;
    };
    std::mutex m;
    Sums total;
    const size_t perPosition = size_t(std::max(1, out.bandTo - out.bandFrom));
    ParallelRange(size_t(count), std::max<size_t>(1, 16384 / perPosition), [&](size_t b, size_t e) {
        Sums part;
        for (size_t i = b; i < e; ++i) {
            Sums here;
            for (int a = out.bandFrom; a < out.bandTo; ++a) {
                const T* p = at(out.from + int(i), a);
                for (uint32_t c = 0; c < k; ++c) {
                    const T v = p[ch.index[c]];
                    if (!Usable(v)) continue;
                    here.sum[c] += double(v);
                    here.mn[c] = std::min(here.mn[c], double(v));
                    here.mx[c] = std::max(here.mx[c], double(v));
                    ++here.n[c];
                }
            }
            for (uint32_t c = 0; c < k; ++c) {
                if (!here.n[c]) continue;
                out.mean[c][i] = here.sum[c] / double(here.n[c]);
                out.lo[c][i] = here.mn[c];
                out.hi[c][i] = here.mx[c];
            }
            part.Add(here, k);
        }
        std::lock_guard lock(m);
        total.Add(part, k);
    });
    double mean[4] = {};
    for (uint32_t c = 0; c < k; ++c) mean[c] = total.n[c] ? total.sum[c] / double(total.n[c]) : 0.0;
    // The spread round the mean, in a second pass (sums of squares would lose it on large values).
    double spread[4] = {};
    ParallelRange(size_t(count), std::max<size_t>(1, 16384 / perPosition), [&](size_t b, size_t e) {
        double part[4] = {};
        for (size_t i = b; i < e; ++i)
            for (int a = out.bandFrom; a < out.bandTo; ++a) {
                const T* p = at(out.from + int(i), a);
                for (uint32_t c = 0; c < k; ++c) {
                    const T v = p[ch.index[c]];
                    if (!Usable(v)) continue;
                    const double d = double(v) - mean[c];
                    part[c] += d * d;
                }
            }
        std::lock_guard lock(m);
        for (uint32_t c = 0; c < k; ++c) spread[c] += part[c];
    });
    for (uint32_t c = 0; c < k; ++c) {
        SampleStats& s = out.stats[c];
        s = SampleStats{};
        s.n = total.n[c];
        if (!s.n) continue;
        s.min = total.mn[c];
        s.max = total.mx[c];
        s.mean = mean[c];
        s.sd = std::sqrt(spread[c] / double(s.n));
    }
}

// U8 / U16: a bin a code value, counted on every thread into bins of its own (merged over the codes it met).
template <typename T>
void RegionInt(const Image& img, int x0, int y0, int x1, int y1, const MeasureChannels& ch, RegionStats& out)
{
    constexpr size_t kBins = sizeof(T) == 1 ? 256 : 65536;
    const uint32_t k = ch.count;
    const size_t pixel = img.channels;
    for (uint32_t c = 0; c < k; ++c) out.bins[c].assign(kBins, 0);
    out.lo = 0;
    out.width = 1;
    std::mutex m;
    ParallelRange(size_t(y1 - y0), 8, [&](size_t b, size_t e) {
        std::vector<uint32_t> local(kBins * k, 0);
        size_t lo = kBins, hi = 0;
        for (size_t y = size_t(y0) + b; y < size_t(y0) + e; ++y) {
            const T* row = reinterpret_cast<const T*>(img.Row(uint32_t(y))) + size_t(x0) * pixel;
            for (int x = x0; x < x1; ++x, row += pixel)
                for (uint32_t c = 0; c < k; ++c) {
                    const size_t v = row[ch.index[c]];
                    ++local[c * kBins + v];
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
        }
        if (lo > hi) return;
        std::lock_guard lock(m);
        for (uint32_t c = 0; c < k; ++c)
            for (size_t v = lo; v <= hi; ++v) out.bins[c][v] += local[c * kBins + v];
    });
    for (uint32_t c = 0; c < k; ++c) {
        const std::vector<uint64_t>& bins = out.bins[c];
        SampleStats& s = out.stats[c];
        s = SampleStats{};
        double sum = 0;
        size_t first = kBins, last = 0;
        for (size_t v = 0; v < kBins; ++v) {
            if (!bins[v]) continue;
            s.n += bins[v];
            sum += double(v) * double(bins[v]);
            first = std::min(first, v);
            last = v;
        }
        if (!s.n) continue;
        s.min = double(first);
        s.max = double(last);
        s.mean = sum / double(s.n);
        double spread = 0;
        for (size_t v = first; v <= last; ++v)
            if (bins[v]) spread += double(bins[v]) * (double(v) - s.mean) * (double(v) - s.mean);
        s.sd = std::sqrt(spread / double(s.n));
    }
}

// F32: the range first (with the mean), then the spread round the mean and the bins over the range.
void RegionFloat(const Image& img, int x0, int y0, int x1, int y1, const MeasureChannels& ch, RegionStats& out)
{
    const uint32_t k = ch.count;
    const size_t pixel = img.channels;
    std::mutex m;
    Sums total;
    ParallelRange(size_t(y1 - y0), 8, [&](size_t b, size_t e) {
        Sums part;
        for (size_t y = size_t(y0) + b; y < size_t(y0) + e; ++y) {
            const float* row = reinterpret_cast<const float*>(img.Row(uint32_t(y))) + size_t(x0) * pixel;
            for (int x = x0; x < x1; ++x, row += pixel)
                for (uint32_t c = 0; c < k; ++c) {
                    const float v = row[ch.index[c]];
                    if (!std::isfinite(v)) continue;
                    part.sum[c] += v;
                    part.mn[c] = std::min(part.mn[c], double(v));
                    part.mx[c] = std::max(part.mx[c], double(v));
                    ++part.n[c];
                }
        }
        std::lock_guard lock(m);
        total.Add(part, k);
    });
    double lo = std::numeric_limits<double>::infinity(), hi = -lo, mean[4] = {};
    for (uint32_t c = 0; c < k; ++c) {
        if (!total.n[c]) continue;
        mean[c] = total.sum[c] / double(total.n[c]);
        lo = std::min(lo, total.mn[c]);
        hi = std::max(hi, total.mx[c]);
    }
    if (!(lo <= hi)) lo = hi = 0;
    out.lo = lo;
    out.width = hi > lo ? (hi - lo) / kFloatBins : 1.0;
    for (uint32_t c = 0; c < k; ++c) out.bins[c].assign(kFloatBins, 0);
    double spread[4] = {};
    const double scale = 1.0 / out.width;
    ParallelRange(size_t(y1 - y0), 8, [&](size_t b, size_t e) {
        std::vector<uint32_t> local(size_t(kFloatBins) * k, 0);
        double part[4] = {};
        for (size_t y = size_t(y0) + b; y < size_t(y0) + e; ++y) {
            const float* row = reinterpret_cast<const float*>(img.Row(uint32_t(y))) + size_t(x0) * pixel;
            for (int x = x0; x < x1; ++x, row += pixel)
                for (uint32_t c = 0; c < k; ++c) {
                    const float v = row[ch.index[c]];
                    if (!std::isfinite(v)) continue;
                    const double d = double(v) - mean[c];
                    part[c] += d * d;
                    const double at = (double(v) - lo) * scale;
                    ++local[c * kFloatBins + std::min<size_t>(kFloatBins - 1, at > 0 ? size_t(at) : 0)];
                }
        }
        std::lock_guard lock(m);
        for (uint32_t c = 0; c < k; ++c) {
            spread[c] += part[c];
            for (size_t i = 0; i < kFloatBins; ++i) out.bins[c][i] += local[c * kFloatBins + i];
        }
    });
    for (uint32_t c = 0; c < k; ++c) {
        SampleStats& s = out.stats[c];
        s = SampleStats{};
        s.n = total.n[c];
        if (!s.n) continue;
        s.min = total.mn[c];
        s.max = total.mx[c];
        s.mean = mean[c];
        s.sd = std::sqrt(spread[c] / double(s.n));
    }
}

}  // namespace

void ShownToPixel(const Image& img, int orientation, int dx, int dy, int& x, int& y)
{
    Shown(img, orientation).ToImage(dx, dy, x, y);
}

bool MeasureProfile(const Image& img, int orientation, bool vertical, int center, int half, int from, int to,
                    const MeasureChannels& ch, LineProfile& out)
{
    out = LineProfile{};
    if (img.pixels.empty() || ch.count == 0 || ch.count > 4) return false;
    for (uint32_t c = 0; c < ch.count; ++c)
        if (ch.index[c] >= img.channels) return false;
    const Shown map(img, orientation);
    const int along = vertical ? map.Height() : map.Width(), across = vertical ? map.Width() : map.Height();
    out.from = std::clamp(from, 0, along);
    out.to = std::clamp(to, out.from, along);
    half = std::max(half, 0);
    out.bandFrom = std::clamp(center - half, 0, across);
    out.bandTo = std::clamp(center + half + 1, out.bandFrom, across);
    if (out.from >= out.to || out.bandFrom >= out.bandTo) return false;
    switch (img.type) {
    case PixelType::U8: ProfileT<uint8_t>(img, map, vertical, ch, out); break;
    case PixelType::U16: ProfileT<uint16_t>(img, map, vertical, ch, out); break;
    case PixelType::F32: ProfileT<float>(img, map, vertical, ch, out); break;
    }
    return true;
}

bool MeasureRegion(const Image& img, const int rect[4], const MeasureChannels& ch, RegionStats& out)
{
    out = RegionStats{};
    if (img.pixels.empty() || ch.count == 0 || ch.count > 4) return false;
    for (uint32_t c = 0; c < ch.count; ++c)
        if (ch.index[c] >= img.channels) return false;
    const int x0 = std::clamp(rect[0], 0, int(img.width)), y0 = std::clamp(rect[1], 0, int(img.height));
    const int x1 = std::clamp(rect[2], x0, int(img.width)), y1 = std::clamp(rect[3], y0, int(img.height));
    if (x0 >= x1 || y0 >= y1) return false;
    switch (img.type) {
    case PixelType::U8: RegionInt<uint8_t>(img, x0, y0, x1, y1, ch, out); break;
    case PixelType::U16: RegionInt<uint16_t>(img, x0, y0, x1, y1, ch, out); break;
    case PixelType::F32: RegionFloat(img, x0, y0, x1, y1, ch, out); break;
    }
    return true;
}

} // namespace deneb
