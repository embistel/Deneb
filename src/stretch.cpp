#include "stretch.h"

#include "util.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <vector>

namespace deneb {

namespace {
constexpr double kMadToSigma = 1.4826;      // MAD of normal noise x this = its sd
constexpr double kShadowsClip = -2.8;       // the window starts this many MADN from the median (PixInsight's default)
constexpr double kTargetBackground = 0.25;  // where the median lands
constexpr size_t kFloatSamples = size_t(1) << 20;

// The point below which half of a histogram's count lies, bin b covering [b - 0.5, b + 0.5) and the count spread
// evenly over it (from0: bin 0 covers [0, 0.5), as a histogram of distances has it); the bins from first on.
template <typename C> double HalfPoint(const C* h, size_t bins, uint64_t n, bool from0, size_t first = 0)
{
    const double half = double(n) * 0.5;
    double acc = 0;
    for (size_t b = first; b < bins; ++b) {
        if (!h[b]) continue;
        const double start = from0 && b == 0 ? 0.0 : double(b) - 0.5, width = from0 && b == 0 ? 0.5 : 1.0;
        if (acc + double(h[b]) >= half) return start + width * (half - acc) / double(h[b]);
        acc += double(h[b]);
    }
    return double(bins - 1);
}

// The median and the MADN of n samples from their histogram h (bin b: code b), exactly. The samples of 0, pure black,
// are left out: no data (a mammogram's air, a mosaic's border, the frame around a scan), which would otherwise be the
// "background" the stretch lifts, whatever the picture; unless every sample is 0.
template <typename C> void MedianMadn(const C* h, size_t bins, uint64_t n, double& median, double& madn)
{
    const uint64_t black = h[0];
    const size_t first = black && n > black ? 1 : 0;
    if (first) n -= black;
    median = HalfPoint(h, bins, n, false, first);
    // Distances from the median's code (whole codes: a bin each).
    const size_t mc = size_t(std::clamp(std::lround(median), 0L, long(bins - 1)));
    std::vector<uint64_t> dev(bins, 0);
    for (size_t b = first; b < bins; ++b)
        if (h[b]) dev[b > mc ? b - mc : mc - b] += h[b];
    madn = kMadToSigma * HalfPoint(dev.data(), bins, n, true);
}

// Integer samples: a histogram of every pixel of each channel, then the median and the MADN from it. Each task counts
// rows into bins of its own, 16 rows at a time while any are left (ChunkQueue: a slower core takes fewer); the tasks'
// bins are then summed a range of bins per thread (no lock, no thread waiting for another's bins).
template <typename T> void IntegerStats(const Image& img, uint32_t nch, double median[3], double madn[3])
{
    const size_t bins = size_t(std::numeric_limits<T>::max()) + 1, width = bins * nch;
    const size_t bands = std::clamp<size_t>(img.height / 64, 1, MaxThreads());
    // The rows of an image of at most 2^31 pixels: no overflow. Each task clears its own bins (in parallel).
    std::unique_ptr<uint32_t[]> local(new uint32_t[bands * width]);
    const uint32_t stride = img.channels;
    ChunkQueue rows(img.height, 16);
    ParallelFor(bands, [&](size_t k) {
        uint32_t* h = local.get() + k * width;
        std::fill(h, h + width, 0u);
        size_t y0, y1;
        while (rows.Take(y0, y1)) {
            for (uint32_t y = uint32_t(y0); y < uint32_t(y1); ++y) {
                const T* row = reinterpret_cast<const T*>(img.Row(y));
                if (nch == 1)
                    for (uint32_t x = 0; x < img.width; ++x) ++h[row[size_t(x) * stride]];
                else
                    for (uint32_t x = 0; x < img.width; ++x) {
                        const T* p = row + size_t(x) * stride;
                        ++h[p[0]];
                        ++h[bins + p[1]];
                        ++h[2 * bins + p[2]];
                    }
            }
        }
    });
    std::vector<uint64_t> h(width, 0);
    ParallelRange(width, 4096, [&](size_t b0, size_t b1) {
        for (size_t k = 0; k < bands; ++k) {
            const uint32_t* src = local.get() + k * width;
            for (size_t b = b0; b < b1; ++b) h[b] += src[b];
        }
    });
    const uint64_t n = uint64_t(img.width) * img.height;
    ParallelFor(nch, [&](size_t c) { MedianMadn(h.data() + c * bins, bins, n, median[c], madn[c]); });
}

// Float samples: about a million pixels spread over the image (an odd step through them), NaN and infinities
// left out, and pure black too (0, and the channel's smallest value: a CT's padding outside the scan) unless that is
// all there is; the median and the MADN of those, exactly. The samples are gathered in parallel (most of the time:
// they lie far apart in memory), then each channel is ranked on a thread of its own.
void FloatStats(const Image& img, uint32_t nch, double median[3], double madn[3])
{
    const size_t total = size_t(img.width) * img.height;
    const size_t step = std::max<size_t>(1, total / kFloatSamples) | 1;
    const size_t count = (total + step - 1) / step;
    std::vector<float> all(count * nch);  // channel by channel
    ParallelRange(count, 1 << 14, [&](size_t k0, size_t k1) {
        for (size_t k = k0; k < k1; ++k) {
            const size_t i = k * step;
            const float* p = reinterpret_cast<const float*>(img.Row(uint32_t(i / img.width))) + (i % img.width) * img.channels;
            for (uint32_t c = 0; c < nch; ++c) all[c * count + k] = p[c];
        }
    });
    ParallelFor(nch, [&](size_t c) {
        float* const b = all.data() + c * count;
        float* e = std::remove_if(b, b + count, [](float s) { return !std::isfinite(s); });
        if (e == b) {
            median[c] = madn[c] = std::numeric_limits<double>::quiet_NaN();
            return;
        }
        const float least = img.minV[c];
        float* const data = std::partition(b, e, [least](float s) { return s != 0 && s != least; });
        if (data != b) e = data;
        float* const mid = b + (e - b) / 2;
        std::nth_element(b, mid, e);
        const float med = *mid;
        for (float* s = b; s != e; ++s) *s = std::fabs(*s - med);
        std::nth_element(b, mid, e);
        median[c] = med;
        madn[c] = kMadToSigma * double(*mid);
    });
}

void SetChannelsAndBase(const Image& img, StretchStats& s)
{
    s.channels = StretchChannels(img);
    if (img.type == PixelType::F32) {
        double lo = img.minV[0], hi = img.maxV[0];
        for (uint32_t c = 1; c < s.channels; ++c) {
            lo = std::min(lo, double(img.minV[c]));
            hi = std::max(hi, double(img.maxV[c]));
        }
        if (lo >= 0 && hi <= 1) {
            s.base0 = 0;
            s.base1 = 1;
        } else {
            s.base0 = lo;
            s.base1 = hi > lo ? hi : lo + 1;
        }
    } else {
        s.base0 = 0;
        s.base1 = img.NominalMax();
    }
}

void SetValid(StretchStats& s)
{
    s.valid = true;
    for (uint32_t c = 0; c < s.channels; ++c) s.valid = s.valid && std::isfinite(s.median[c]) && std::isfinite(s.madn[c]);
}
} // namespace

StretchStats MeasureStretch(Image& img)
{
    StretchStats s;
    if (img.pixels.empty() || !img.width || !img.height) return s;
    const double t0 = NowMs();
    ComputeStats(img);
    SetChannelsAndBase(img, s);
    if (img.type == PixelType::F32) FloatStats(img, s.channels, s.median, s.madn);
    else if (img.type == PixelType::U8) IntegerStats<uint8_t>(img, s.channels, s.median, s.madn);
    else IntegerStats<uint16_t>(img, s.channels, s.median, s.madn);
    SetValid(s);
    s.ms = NowMs() - t0;
    return s;
}

StretchStats StretchFromCounts(const Image& img, const uint32_t* counts)
{
    StretchStats s;
    if (img.type == PixelType::F32 || !img.width || !img.height) return s;
    SetChannelsAndBase(img, s);
    const size_t bins = img.type == PixelType::U8 ? 256 : 65536;
    const uint64_t n = uint64_t(img.width) * img.height;
    for (uint32_t c = 0; c < s.channels; ++c) MedianMadn(counts + c * bins, bins, n, s.median[c], s.madn[c]);
    SetValid(s);
    s.gpu = true;
    return s;
}

bool SameStretch(const StretchStats& a, const StretchStats& b)
{
    if (a.valid != b.valid || a.channels != b.channels || a.base0 != b.base0 || a.base1 != b.base1) return false;
    for (uint32_t c = 0; c < a.channels; ++c)
        if (a.median[c] != b.median[c] || a.madn[c] != b.madn[c]) return false;
    return true;
}

Stretch AutoStretch(const Image& img, const StretchStats& s, bool linked)
{
    Stretch out;
    const uint32_t nch = std::max(1u, s.channels);
    // No spread to stretch from: smallest..largest, linearly (as min..max).
    const auto linear = [&]() {
        float lo = img.minV[0], hi = img.maxV[0];
        for (uint32_t c = 1; c < nch; ++c) {
            lo = std::min(lo, img.minV[c]);
            hi = std::max(hi, img.maxV[c]);
        }
        if (hi <= lo) hi = lo + (img.type == PixelType::F32 ? 1e-6f : 1.0f);
        for (int c = 0; c < 3; ++c) {
            out.lo[c] = lo;
            out.hi[c] = hi;
            out.mid[c] = 0.5f;
        }
        out.stretched = false;
        return out;
    };
    const double range = s.base1 - s.base0;
    if (!s.valid || !(range > 0)) return linear();
    double med[3], c0[3];
    for (uint32_t c = 0; c < nch; ++c) {
        if (!(s.madn[c] > 0)) return linear();
        med[c] = (s.median[c] - s.base0) / range;
        c0[c] = std::clamp(med[c] + kShadowsClip * s.madn[c] / range, 0.0, 1.0);
    }
    if (linked && nch > 1) {
        double m = 0, c = 0;
        for (uint32_t k = 0; k < nch; ++k) { m += med[k]; c += c0[k]; }
        for (uint32_t k = 0; k < nch; ++k) { med[k] = m / nch; c0[k] = c / nch; }
    }
    for (uint32_t c = 0; c < nch; ++c) {
        // The balance that takes the median, in the window c0..1, to the target: MTF(target, x).
        const double x = (med[c] - c0[c]) / (1 - c0[c]);
        if (!(x > 0 && x < 1)) return linear();
        // Never darker than linear: an image whose median is already bright (a daylight photograph) stays so.
        const double m = std::clamp(Mtf(kTargetBackground, x), 1e-7, 0.5);
        out.lo[c] = float(s.base0 + c0[c] * range);
        out.hi[c] = float(s.base1);
        out.mid[c] = float(m);
    }
    for (uint32_t c = nch; c < 3; ++c) {
        out.lo[c] = out.lo[0];
        out.hi[c] = out.hi[0];
        out.mid[c] = out.mid[0];
    }
    out.stretched = true;
    return out;
}

bool LinearColorImage(const Image& img)
{
    return AstroImage(img) && !img.IsRawBayer() && StretchChannels(img) == 3;
}

bool StfCurves(const Image& img, const StretchStats& s, double white, Curve out[3])
{
    for (int c = 0; c < 3; ++c) out[c].points.clear();
    if (!s.valid || s.channels != 3) return false;
    const Stretch st = AutoStretch(img, s, false);
    if (!st.stretched || !(white > 0)) return false;
    constexpr double kGap = 0.0002;
    for (int c = 0; c < 3; ++c) {
        const double lo = st.lo[c] / white, hi = st.hi[c] / white, m = st.mid[c];
        const double at[] = {0, m / 8, m / 4, m / 2, m, 2 * m, 4 * m, 8 * m, 16 * m, 32 * m, 64 * m, 1};
        std::vector<CurvePoint>& pts = out[c].points;
        for (double x : at) {
            x = std::min(x, 1.0);
            const double u = lo + (hi - lo) * x;
            if (u < 0 || u > 1) continue;  // (float data below 0: left of the first point, its height)
            const CurvePoint p{float(u), float(Mtf(m, x))};
            if (pts.empty() || u >= double(pts.back().x) + kGap) pts.push_back(p);
            else if (x >= 1) pts.back() = p;  // the window's top, in place of a point just below it
        }
        if (pts.size() < 2) {
            for (int k = 0; k < 3; ++k) out[k].points.clear();
            return false;
        }
    }
    return true;
}

} // namespace deneb
