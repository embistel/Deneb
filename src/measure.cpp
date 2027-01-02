#include "measure.h"

#include "arch.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstring>
#include <limits>
#include <mutex>
#include <memory>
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

// The same mapping into a rectangle of the image developed from a camera RAW's mosaic (its pixels start at ox, oy).
struct OffsetMap {
    Shown map;
    int ox, oy;
    void ToImage(int dx, int dy, int& x, int& y) const
    {
        map.ToImage(dx, dy, x, y);
        x -= ox;
        y -= oy;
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

// n * s2 - s1 * s1 exactly (in 128 bits; never below 0 for sums of the same samples), as a double.
double ExactSpread(uint64_t n, uint64_t s2, uint64_t s1)
{
    uint64_t ah = 0, bh = 0;
    const uint64_t al = Multiply128(n, s2, &ah), bl = Multiply128(s1, s1, &bh);
    const uint64_t lo = al - bl, hi = ah - bh - (al < bl ? 1 : 0);
    return std::ldexp(double(hi), 64) + double(lo);
}

// One pass over the band. The view's turn and flip make the step from one position to the next and from one band row
// to the next each a whole pixel or a whole image row (forward or back), so a sample is origin + i * stepPos +
// a * stepBand; the inner loop takes whichever runs along memory. Integer samples are summed exactly (sum and sum of
// squares in 64 bits), so the spread needs no second pass; float samples are summed round the first value a part of
// the work meets, and the parts merged by their means and spreads.
template <typename T, class Map>
void ProfileT(const Image& img, const Map& map, bool vertical, const MeasureChannels& ch, LineProfile& out)
{
    constexpr bool kFloat = std::is_floating_point_v<T>;
    using Sum = std::conditional_t<kFloat, double, uint64_t>;
    const int count = out.to - out.from, rows = out.bandTo - out.bandFrom;
    const uint32_t k = ch.count;
    const auto image = [&](int along, int across, int& x, int& y) {
        if (vertical) map.ToImage(across, along, x, y);
        else map.ToImage(along, across, x, y);
    };
    int x0, y0, xp, yp, xb, yb;
    image(out.from, out.bandFrom, x0, y0);
    image(out.from + 1, out.bandFrom, xp, yp);  // only the step is taken from these two: never read
    image(out.from, out.bandFrom + 1, xb, yb);
    const ptrdiff_t pixel = ptrdiff_t(img.channels), pitch = ptrdiff_t(img.RowBytes() / sizeof(T));
    const ptrdiff_t stepPos = (xp - x0) * pixel + (yp - y0) * pitch, stepBand = (xb - x0) * pixel + (yb - y0) * pitch;
    const T* origin = reinterpret_cast<const T*>(img.Row(uint32_t(y0))) + x0 * pixel;
    const bool rowsOuter = std::abs(stepPos) < std::abs(stepBand);  // the positions lie side by side in a row

    // Where the positions lie side by side in a row, a piece of the work is a strip of them over a group of the band's
    // rows, a row after another: long runs along memory however wide the image. Elsewhere it is a run of positions,
    // each down its band (a run along a row too).
    const size_t n = size_t(count);
    size_t strip = n, strips = 1, groups = 1;
    if (rowsOuter) {
        strip = std::min<size_t>(n, 512);
        strips = (n + strip - 1) / strip;
        groups = std::clamp<size_t>((2 * size_t(HardwareThreads()) + strips - 1) / strips, 1, size_t(rows));
    }
    T highest = std::numeric_limits<T>::max(), lowest = std::numeric_limits<T>::lowest();
    if constexpr (kFloat) {
        highest = std::numeric_limits<T>::infinity();
        lowest = -highest;
    }
    // A group's own numbers for each position, a channel after another: the sum, smallest and largest (floats: how
    // many were finite).
    const size_t block = n * k;
    std::vector<Sum> sum(block * groups, Sum(0));
    std::vector<T> mn(block * groups, highest), mx(block * groups, lowest);
    std::vector<uint32_t> used(kFloat ? block * groups : 0, 0);
    struct Part {
        Sum s2[4] = {};                    // integers: the sum of squares
        double shift[4] = {}, s1[4] = {};  // floats: sums round shift
        uint64_t n[4] = {};
    };
    std::mutex m;
    uint64_t intS2[4] = {};
    double fN[4] = {}, fMean[4] = {}, fM2[4] = {};
    // One sample into a part's sums and a position's (floats: the count of finite ones, `u`).
    const auto take = [&](Part& part, uint32_t c, T v, Sum& s, T& lo, T& hi, uint32_t& u) {
        if constexpr (kFloat) {
            if (!std::isfinite(v)) return;
            ++u;
            if (!part.n[c]++) part.shift[c] = v;
            const double d = double(v) - part.shift[c];
            part.s1[c] += d;
            part.s2[c] += d * d;
        } else {
            part.s2[c] += uint64_t(v) * uint64_t(v);
        }
        s += Sum(v);
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    };
    const auto keep = [&](const Part& part) {
        std::lock_guard lock(m);
        for (uint32_t c = 0; c < k; ++c) {
            if constexpr (kFloat) {
                if (!part.n[c]) continue;
                const double pn = double(part.n[c]), pMean = part.shift[c] + part.s1[c] / pn;
                const double pM2 = std::max(0.0, part.s2[c] - part.s1[c] * part.s1[c] / pn);
                const double both = fN[c] + pn, d = pMean - fMean[c];
                fM2[c] += pM2 + d * d * fN[c] * pn / both;
                fMean[c] += d * pn / both;
                fN[c] = both;
            } else {
                intS2[c] += part.s2[c];
            }
        }
    };
    if (rowsOuter) {
        ParallelFor(strips * groups, [&](size_t piece) {
            const size_t g = piece / strips, i0 = (piece % strips) * strip, i1 = std::min(n, i0 + strip);
            const int a0 = int(size_t(rows) * g / groups), a1 = int(size_t(rows) * (g + 1) / groups);
            Part part;
            uint32_t none = 0;
            for (int a = a0; a < a1; ++a) {
                const T* row = origin + a * stepBand;
                for (size_t i = i0; i < i1; ++i) {
                    const T* p = row + ptrdiff_t(i) * stepPos;
                    for (uint32_t c = 0; c < k; ++c) {
                        const size_t at = g * block + c * n + i;
                        if constexpr (kFloat) take(part, c, p[ch.index[c]], sum[at], mn[at], mx[at], used[at]);
                        else take(part, c, p[ch.index[c]], sum[at], mn[at], mx[at], none);
                    }
                }
            }
            keep(part);
        });
    } else {
        // A position's sums stay local while its band is read, and are stored once.
        ParallelRange(n, std::max<size_t>(1, 16384 / size_t(rows)), [&](size_t b, size_t e) {
            Part part;
            for (size_t i = b; i < e; ++i) {
                const T* first = origin + ptrdiff_t(i) * stepPos;
                Sum s[4] = {};
                T lo[4] = {highest, highest, highest, highest}, hi[4] = {lowest, lowest, lowest, lowest};
                uint32_t u[4] = {};
                for (int a = 0; a < rows; ++a) {
                    const T* p = first + a * stepBand;
                    for (uint32_t c = 0; c < k; ++c) take(part, c, p[ch.index[c]], s[c], lo[c], hi[c], u[c]);
                }
                for (uint32_t c = 0; c < k; ++c) {
                    const size_t at = c * n + i;
                    sum[at] = s[c];
                    mn[at] = lo[c];
                    mx[at] = hi[c];
                    if constexpr (kFloat) used[at] = u[c];
                }
            }
            keep(part);
        });
    }
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (uint32_t c = 0; c < k; ++c) {
        out.mean[c].assign(n, nan);
        out.lo[c].assign(n, nan);
        out.hi[c].assign(n, nan);
        double lo = std::numeric_limits<double>::infinity(), hi = -lo;
        uint64_t s1 = 0;
        for (size_t i = 0; i < n; ++i) {
            Sum total = 0;
            T small = highest, large = lowest;
            uint64_t here = kFloat ? 0 : uint64_t(rows);
            for (size_t g = 0; g < groups; ++g) {
                const size_t at = g * block + c * n + i;
                total += sum[at];
                small = std::min(small, mn[at]);
                large = std::max(large, mx[at]);
                if constexpr (kFloat) here += used[at];
            }
            if (!here) continue;
            out.mean[c][i] = double(total) / double(here);
            out.lo[c][i] = double(small);
            out.hi[c][i] = double(large);
            lo = std::min(lo, out.lo[c][i]);
            hi = std::max(hi, out.hi[c][i]);
            if constexpr (!kFloat) s1 += total;
        }
        SampleStats& s = out.stats[c];
        s = SampleStats{};
        if constexpr (kFloat) {
            s.n = uint64_t(fN[c]);
            if (!s.n) continue;
            s.mean = fMean[c];
            s.sd = std::sqrt(fM2[c] / fN[c]);
        } else {
            s.n = uint64_t(rows) * n;
            s.mean = double(s1) / double(s.n);
            s.sd = std::sqrt(ExactSpread(s.n, intS2[c], s1) / (double(s.n) * double(s.n)));
        }
        s.min = lo;
        s.max = hi;
    }
}

bool Stopped(const std::atomic<bool>* stop) { return stop && stop->load(std::memory_order_relaxed); }

// U8 / U16: a bin a code value, counted on every thread into bins of its own (merged over the codes it met), added to
// what out.bins hold (RegionInt makes the statistics of them).
template <typename T>
void CountInt(const Image& img, int x0, int y0, int x1, int y1, const MeasureChannels& ch, RegionStats& out, const std::atomic<bool>* stop)
{
    constexpr size_t kBins = sizeof(T) == 1 ? 256 : 65536;
    const uint32_t k = ch.count;
    const size_t pixel = img.channels;
    for (uint32_t c = 0; c < k; ++c) out.bins[c].resize(kBins, 0);
    std::mutex m;
    ParallelRange(size_t(y1 - y0), 8, [&](size_t b, size_t e) {
        std::vector<uint32_t> local(kBins * k, 0);
        size_t lo = kBins, hi = 0;
        for (size_t y = size_t(y0) + b; y < size_t(y0) + e && !Stopped(stop); ++y) {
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
}

void RegionInt(const MeasureChannels& ch, RegionStats& out)
{
    for (uint32_t c = 0; c < ch.count; ++c) {
        const std::vector<uint64_t>& bins = out.bins[c];
        const size_t kBins = bins.size();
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
void RegionFloat(const Image& img, int x0, int y0, int x1, int y1, const MeasureChannels& ch, RegionStats& out, const std::atomic<bool>* stop)
{
    const uint32_t k = ch.count;
    const size_t pixel = img.channels;
    std::mutex m;
    Sums total;
    ParallelRange(size_t(y1 - y0), 8, [&](size_t b, size_t e) {
        Sums part;
        for (size_t y = size_t(y0) + b; y < size_t(y0) + e && !Stopped(stop); ++y) {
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
    for (uint32_t c = 0; c < k; ++c) {
        out.bins[c].assign(kFloatBins, 0);
        out.full[c].assign(kFloatBins, 0);
    }
    double spread[4] = {};
    const double scale = 1.0 / out.width, white = kFloatBins / AdjustMax(img);
    ParallelRange(size_t(y1 - y0), 8, [&](size_t b, size_t e) {
        std::vector<uint32_t> local(size_t(kFloatBins) * k, 0), full(local.size(), 0);
        double part[4] = {};
        for (size_t y = size_t(y0) + b; y < size_t(y0) + e && !Stopped(stop); ++y) {
            const float* row = reinterpret_cast<const float*>(img.Row(uint32_t(y))) + size_t(x0) * pixel;
            for (int x = x0; x < x1; ++x, row += pixel)
                for (uint32_t c = 0; c < k; ++c) {
                    const float v = row[ch.index[c]];
                    if (!std::isfinite(v)) continue;
                    const double d = double(v) - mean[c];
                    part[c] += d * d;
                    const double at = (double(v) - lo) * scale;
                    ++local[c * kFloatBins + std::min<size_t>(kFloatBins - 1, at > 0 ? size_t(at) : 0)];
                    const double of = std::clamp(double(v) * white, 0.0, double(kFloatBins - 1));
                    ++full[c * kFloatBins + size_t(of)];
                }
        }
        std::lock_guard lock(m);
        for (uint32_t c = 0; c < k; ++c) {
            spread[c] += part[c];
            for (size_t i = 0; i < kFloatBins; ++i) {
                out.bins[c][i] += local[c * kFloatBins + i];
                out.full[c][i] += full[c * kFloatBins + i];
            }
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

// ---------------------------------------------------------------------------------------------- spectrum
using Cplx = std::complex<double>;
constexpr double kPi = 3.14159265358979323846;

// a * b written out (std::complex's operator* may check for infinities on the way).
inline Cplx Mul(const Cplx& a, const Cplx& b)
{
    return Cplx(a.real() * b.real() - a.imag() * b.imag(), a.real() * b.imag() + a.imag() * b.real());
}

// Radix-2 passes in place, m a power of two. The forward transform by decimation in frequency takes natural order
// and leaves the bins in bit-reversed order; the inverse (unscaled) by decimation in time takes them so and gives
// natural order: a convolution between the two needs no reordering. The stages of spans up to kFftBlock points run
// block by block, each block whole in cache; the wider ones over the whole array. Both on the worker pool.
constexpr size_t kFftBlock = 4096;

// A butterfly of the forward transform (u + v, (u - v) w) or of the inverse (u + v w*, u - v w*).
template <bool Forward>
inline void Butterfly(Cplx& u, Cplx& v, const Cplx& w)
{
    const double ur = u.real(), ui = u.imag(), wr = w.real();
    if constexpr (Forward) {
        const double wi = w.imag(), vr = v.real(), vi = v.imag(), dr = ur - vr, di = ui - vi;
        u = Cplx(ur + vr, ui + vi);
        v = Cplx(dr * wr - di * wi, dr * wi + di * wr);
    } else {
        const double wi = -w.imag(), vr = v.real() * wr - v.imag() * wi, vi = v.real() * wi + v.imag() * wr;
        u = Cplx(ur + vr, ui + vi);
        v = Cplx(ur - vr, ui - vi);
    }
}

// One stage over count points (blocks of 2 half), twiddle k: tw[k * step]. Span 1 has the twiddle 1 alone.
template <bool Forward>
void Stage(Cplx* a, size_t count, size_t half, const Cplx* tw, size_t step)
{
    if (half == 1) {
        for (size_t i = 0; i < count; i += 2) {
            const Cplx u = a[i], v = a[i + 1];
            a[i] = Cplx(u.real() + v.real(), u.imag() + v.imag());
            a[i + 1] = Cplx(u.real() - v.real(), u.imag() - v.imag());
        }
        return;
    }
    for (size_t i = 0; i < count; i += 2 * half)
        for (size_t k = 0; k < half; ++k) Butterfly<Forward>(a[i + k], a[i + k + half], tw[k * step]);
}

// A wide stage (span half >= kFftBlock / 2) shared out: its butterflies numbered [b, e), half of them a block.
template <bool Forward>
void WideStage(Cplx* a, size_t half, const Cplx* tw, size_t step, size_t b, size_t e)
{
    for (size_t j = b; j < e;) {
        const size_t blk = j / half, k0 = j - blk * half, k1 = std::min(half, k0 + (e - j));
        Cplx* u = a + blk * 2 * half;
        for (size_t k = k0; k < k1; ++k) Butterfly<Forward>(u[k], u[k + half], tw[k * step]);
        j += k1 - k0;
    }
}

// tw: e^(-2 pi i k / m), k < m / 2; twBlock: the same of length min(m, kFftBlock).
void ForwardDif(Cplx* a, size_t m, const Cplx* tw, const Cplx* twBlock)
{
    const size_t block = std::min(m, kFftBlock);
    for (size_t len = m; len > block; len >>= 1)
        ParallelRange(m / 2, 8192, [&](size_t b, size_t e) { WideStage<true>(a, len / 2, tw, m / len, b, e); });
    ParallelRange(m / block, 1, [&](size_t b, size_t e) {
        for (size_t blk = b; blk < e; ++blk)
            for (size_t len = block; len >= 2; len >>= 1) Stage<true>(a + blk * block, block, len / 2, twBlock, block / len);
    });
}

void InverseDit(Cplx* a, size_t m, const Cplx* tw, const Cplx* twBlock)
{
    const size_t block = std::min(m, kFftBlock);
    ParallelRange(m / block, 1, [&](size_t b, size_t e) {
        for (size_t blk = b; blk < e; ++blk)
            for (size_t len = 2; len <= block; len <<= 1) Stage<false>(a + blk * block, block, len / 2, twBlock, block / len);
    });
    for (size_t len = block * 2; len <= m; len <<= 1)
        ParallelRange(m / 2, 8192, [&](size_t b, size_t e) { WideStage<false>(a, len / 2, tw, m / len, b, e); });
}

void BitReverse(Cplx* a, size_t m)
{
    for (size_t i = 1, j = 0; i < m; ++i) {
        size_t bit = m >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
}

// What a transform of n points needs, kept for the next of that length (the line moved, the band widened). A power
// of two goes straight through; any other length through Bluestein's chirp, the DFT of n points as a convolution of
// length m >= 2n - 1 (a power of two), so the bins stay k / n: its chirp and the transform of its filter.
struct SpectrumPlan {
    size_t n = 0, m = 0;
    bool pow2 = false;
    std::vector<Cplx> tw, twBlock, chirp, filter;
};

const SpectrumPlan& PlanFor(size_t n)
{
    // The thread's own (a lambda names a thread_local as the thread it runs on has it: the pool's work goes through
    // this reference).
    thread_local SpectrumPlan cache;
    SpectrumPlan& plan = cache;
    if (plan.n == n) return plan;
    plan = SpectrumPlan{};
    plan.pow2 = (n & (n - 1)) == 0;
    size_t m = 2;
    while (m < (plan.pow2 ? n : 2 * n - 1)) m <<= 1;
    plan.m = m;
    plan.tw.resize(m / 2);
    ParallelRange(m / 2, 16384, [&](size_t b, size_t e) {
        for (size_t k = b; k < e; ++k) {
            const double a = -2.0 * kPi * double(k) / double(m);
            plan.tw[k] = Cplx(std::cos(a), std::sin(a));
        }
    });
    const size_t block = std::min(m, kFftBlock);
    plan.twBlock.resize(block / 2);
    for (size_t k = 0; k < block / 2; ++k) plan.twBlock[k] = plan.tw[k * (m / block)];
    if (!plan.pow2) {
        plan.chirp.resize(n);
        ParallelRange(n, 16384, [&](size_t b, size_t e) {
            for (size_t k = b; k < e; ++k) {  // e^(-pi i k^2 / n), k^2 taken mod 2n so the angle stays exact
                const double a = kPi * double((uint64_t(k) * k) % (2 * uint64_t(n))) / double(n);
                plan.chirp[k] = Cplx(std::cos(a), -std::sin(a));
            }
        });
        plan.filter.assign(m, Cplx());
        plan.filter[0] = std::conj(plan.chirp[0]);
        for (size_t k = 1; k < n; ++k) plan.filter[k] = plan.filter[m - k] = std::conj(plan.chirp[k]);
        ForwardDif(plan.filter.data(), m, plan.tw.data(), plan.twBlock.data());
    }
    plan.n = n;
    return plan;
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
    const uint32_t channels = img.IsRawBayer() ? 3u : img.channels;  // a mosaic: the demosaiced pixel's channels
    for (uint32_t c = 0; c < ch.count; ++c)
        if (ch.index[c] >= channels) return false;
    const Shown map(img, orientation);
    const int along = vertical ? map.Height() : map.Width(), across = vertical ? map.Width() : map.Height();
    out.from = std::clamp(from, 0, along);
    out.to = std::clamp(to, out.from, along);
    half = std::max(half, 0);
    out.bandFrom = std::clamp(center - half, 0, across);
    out.bandTo = std::clamp(center + half + 1, out.bandFrom, across);
    if (out.from >= out.to || out.bandFrom >= out.bandTo) return false;
    if (img.IsRawBayer()) {
        // A camera RAW's mosaic has one sample a pixel: the band's rectangle of it is developed (codec/raw.cpp), and read.
        const int kIntMax = std::numeric_limits<int>::max();
        int bx0 = kIntMax, by0 = kIntMax, bx1 = -kIntMax, by1 = -kIntMax;
        for (int i = 0; i < 4; ++i) {
            int x, y;
            if (vertical) map.ToImage(i & 1 ? out.bandTo - 1 : out.bandFrom, i & 2 ? out.to - 1 : out.from, x, y);
            else map.ToImage(i & 2 ? out.to - 1 : out.from, i & 1 ? out.bandTo - 1 : out.bandFrom, x, y);
            bx0 = std::min(bx0, x);
            by0 = std::min(by0, y);
            bx1 = std::max(bx1, x + 1);
            by1 = std::max(by1, y + 1);
        }
        const ImagePtr developed = DevelopRawImage(img, uint32_t(std::max(bx0, 0)), uint32_t(std::max(by0, 0)),
                                                   uint32_t(std::max(bx1 - std::max(bx0, 0), 0)), uint32_t(std::max(by1 - std::max(by0, 0), 0)));
        if (!developed) return false;
        ProfileT<uint16_t>(*developed, OffsetMap{map, std::max(bx0, 0), std::max(by0, 0)}, vertical, ch, out);
        return true;
    }
    switch (img.type) {
    case PixelType::U8: ProfileT<uint8_t>(img, map, vertical, ch, out); break;
    case PixelType::U16: ProfileT<uint16_t>(img, map, vertical, ch, out); break;
    case PixelType::F32: ProfileT<float>(img, map, vertical, ch, out); break;
    }
    return true;
}

bool MeasureSpectrum(const LineProfile& p, uint32_t planes, LineSpectrum& out)
{
    out = LineSpectrum{};
    const int n = p.to - p.from;
    if (n < 2 || planes == 0 || planes > 4) return false;
    const size_t N = size_t(n);
    for (uint32_t c = 0; c < planes; ++c)
        if (p.mean[c].size() < N) return false;
    const SpectrumPlan& plan = PlanFor(N);
    const size_t m = plan.m;
    std::vector<Cplx> z(N), work(plan.pow2 ? 0 : m);
    const auto dft = [&] {
        if (plan.pow2) {
            ForwardDif(z.data(), N, plan.tw.data(), plan.twBlock.data());
            BitReverse(z.data(), N);
            return;
        }
        for (size_t k = 0; k < N; ++k) work[k] = Mul(z[k], plan.chirp[k]);
        std::fill(work.begin() + ptrdiff_t(N), work.end(), Cplx());
        ForwardDif(work.data(), m, plan.tw.data(), plan.twBlock.data());
        for (size_t i = 0; i < m; ++i) work[i] = Mul(work[i], plan.filter[i]);
        InverseDit(work.data(), m, plan.tw.data(), plan.twBlock.data());
        const double scale = 1.0 / double(m);
        for (size_t k = 0; k < N; ++k) z[k] = Mul(work[k], plan.chirp[k]) * scale;
    };
    // Two planes a transform: one the real part, the other the imaginary, parted again from the bins k and n - k.
    const size_t bins = N / 2 + 1;
    for (uint32_t c = 0; c < planes; c += 2) {
        const uint32_t pair = std::min(2u, planes - c);
        double fill[2] = {};
        for (uint32_t q = 0; q < pair; ++q) {  // a position whose mean is not finite: the mean of the others
            const std::vector<double>& mean = p.mean[c + q];
            double sum = 0;
            size_t finite = 0;
            for (size_t i = 0; i < N; ++i)
                if (std::isfinite(mean[i])) {
                    sum += mean[i];
                    ++finite;
                }
            fill[q] = finite ? sum / double(finite) : 0.0;
        }
        const auto at = [&](uint32_t q, size_t i) {
            const double v = p.mean[c + q][i];
            return std::isfinite(v) ? v : fill[q];
        };
        for (size_t i = 0; i < N; ++i) z[i] = Cplx(at(0, i), pair > 1 ? at(1, i) : 0.0);
        dft();
        for (uint32_t q = 0; q < pair; ++q) {
            out.amp[c + q].resize(bins);
            out.phase[c + q].resize(bins);
        }
        for (size_t k = 0; k < bins; ++k) {
            const Cplx a = z[k], b = std::conj(z[(N - k) % N]);
            const double weight = (k == 0 || 2 * k == N ? 1.0 : 2.0) / double(N);
            for (uint32_t q = 0; q < pair; ++q) {
                const Cplx X = q == 0 ? (a + b) * 0.5 : Mul(a - b, Cplx(0, -0.5));
                out.amp[c + q][k] = std::sqrt(X.real() * X.real() + X.imag() * X.imag()) * weight;
                out.phase[c + q][k] = std::atan2(X.imag(), X.real());
            }
        }
    }
    out.n = n;
    return true;
}

bool MeasureRegion(const Image& img, const int rect[4], const MeasureChannels& ch, RegionStats& out, const std::atomic<bool>* stop)
{
    out = RegionStats{};
    if (img.pixels.empty() || ch.count == 0 || ch.count > 4) return false;
    const uint32_t channels = img.IsRawBayer() ? 3u : img.channels;  // a mosaic: the demosaiced pixel's channels
    for (uint32_t c = 0; c < ch.count; ++c)
        if (ch.index[c] >= channels) return false;
    const int x0 = std::clamp(rect[0], 0, int(img.width)), y0 = std::clamp(rect[1], 0, int(img.height));
    const int x1 = std::clamp(rect[2], x0, int(img.width)), y1 = std::clamp(rect[3], y0, int(img.height));
    if (x0 >= x1 || y0 >= y1) return false;
    if (img.IsRawBayer()) {  // the rectangle of a camera RAW's mosaic, developed (codec/raw.cpp) and counted, a band at a time
        constexpr int kBand = 256;
        for (int y = y0; y < y1; y += kBand) {
            const int rows = std::min(kBand, y1 - y);
            const ImagePtr developed = Stopped(stop) ? nullptr : DevelopRawImage(img, uint32_t(x0), uint32_t(y), uint32_t(x1 - x0), uint32_t(rows));
            if (!developed) return false;
            CountInt<uint16_t>(*developed, 0, 0, x1 - x0, rows, ch, out, stop);
        }
        RegionInt(ch, out);
        return !Stopped(stop);
    }
    switch (img.type) {
    case PixelType::U8: CountInt<uint8_t>(img, x0, y0, x1, y1, ch, out, stop); break;
    case PixelType::U16: CountInt<uint16_t>(img, x0, y0, x1, y1, ch, out, stop); break;
    case PixelType::F32: RegionFloat(img, x0, y0, x1, y1, ch, out, stop); break;
    }
    if (img.type != PixelType::F32) RegionInt(ch, out);
    return !Stopped(stop);
}

ImagePtr SparseImage(const Image& img, const int rect[4], uint32_t& step, uint32_t most)
{
    step = 1;
    if (img.pixels.empty()) return nullptr;
    const uint32_t x0 = uint32_t(std::clamp(rect[0], 0, int(img.width))), y0 = uint32_t(std::clamp(rect[1], 0, int(img.height)));
    const uint32_t x1 = uint32_t(std::clamp(rect[2], int(x0), int(img.width))), y1 = uint32_t(std::clamp(rect[3], int(y0), int(img.height)));
    if (x0 >= x1 || y0 >= y1) return nullptr;
    step = std::max(1u, uint32_t(std::ceil(std::sqrt(double(x1 - x0) * (y1 - y0) / most))));
    const uint32_t w = (x1 - x0 + step - 1) / step, h = (y1 - y0 + step - 1) / step;
    const bool raw = img.IsRawBayer();
    auto out = std::make_shared<Image>();
    if (raw) {
        out->Allocate(w, h, 3, PixelType::U16, 16);
    } else {
        out->Allocate(w, h, img.srcChannels, img.type, img.bitDepth);
        out->channels = img.channels;
        out->isGray = img.isGray;
        out->pixels.Resize(out->TotalBytes());
    }
    out->cmyk = img.cmyk;
    out->color = img.color;
    out->alphaOnBackground = img.alphaOnBackground;
    if (img.statsValid) {
        std::copy(std::begin(img.minV), std::end(img.minV), std::begin(out->minV));
        std::copy(std::begin(img.maxV), std::end(img.maxV), std::begin(out->maxV));
        out->lightPeak = img.lightPeak;
        out->reachKnown = img.reachKnown;
        out->reachLow = img.reachLow;
        out->reachHigh = img.reachHigh;
        out->reachWide = img.reachWide;
        out->statsValid = true;
    }
    const size_t pixel = img.PixelBytes();
    ParallelRange(h, 8, [&](size_t b, size_t e) {
        for (size_t r = b; r < e; ++r) {
            const uint32_t y = y0 + uint32_t(r) * step;
            uint8_t* to = out->Row(uint32_t(r));
            if (raw) {
                auto* px = reinterpret_cast<uint16_t*>(to);
                for (uint32_t i = 0; i < w; ++i, px += 4) {
                    DemosaicRawPixel(img, x0 + i * step, y, px);
                    px[3] = 65535u;
                }
                continue;
            }
            const uint8_t* from = img.Row(y) + size_t(x0) * pixel;
            for (uint32_t i = 0; i < w; ++i, to += pixel, from += pixel * step) std::memcpy(to, from, pixel);
        }
    });
    return out;
}

ImagePtr WidenedForAdjust(const Image& sparse)
{
    if (sparse.type == PixelType::F32 || sparse.bitDepth >= 16) return CropForAdjust(sparse, 0, 0, sparse.width, sparse.height);
    auto out = std::make_shared<Image>();
    out->Allocate(sparse.width, sparse.height, sparse.srcChannels, PixelType::U16, 16);
    out->channels = sparse.channels;
    out->isGray = sparse.isGray;
    out->pixels.Resize(out->TotalBytes());
    out->cmyk = sparse.cmyk;
    out->color = sparse.color;
    out->alphaOnBackground = sparse.alphaOnBackground;
    const uint32_t top = uint32_t(sparse.NominalMax());
    const double wide = 65535.0 / top;
    const size_t n = size_t(sparse.width) * sparse.channels;
    ParallelRange(sparse.height, 32, [&](size_t b, size_t e) {
        for (size_t y = b; y < e; ++y) {
            const uint8_t* from = sparse.Row(uint32_t(y));
            auto* to = reinterpret_cast<uint16_t*>(out->Row(uint32_t(y)));
            uint32_t seed = uint32_t(y) * 2654435761u + 1u;
            for (size_t i = 0; i < n; ++i) {
                const uint32_t v = sparse.type == PixelType::U8 ? from[i] : reinterpret_cast<const uint16_t*>(from)[i];
                seed = seed * 1664525u + 1013904223u;
                // (black and white themselves stay where they are: what is clipped is counted as that)
                const double at = v == 0 || v >= top ? double(v) : double(v) + double(seed >> 8) / 16777216.0 - 0.5;
                to[i] = uint16_t(std::clamp(at * wide + 0.5, 0.0, 65535.0));
            }
        }
    });
    return out;
}

double HistogramScale(const std::vector<double>& in, bool firstEnd, bool lastEnd, std::vector<double>& out)
{
    static const double kW[5] = {1, 2, 3, 2, 1};
    out = in;
    const ptrdiff_t n = ptrdiff_t(in.size()), b = firstEnd ? 1 : 0, e = n - (lastEnd ? 1 : 0);
    double most = 0;
    for (ptrdiff_t i = b; i < e; ++i) {
        double sum = 0, weight = 0;
        for (ptrdiff_t k = -2; k <= 2; ++k)
            if (i + k >= b && i + k < e) {
                sum += kW[k + 2] * in[size_t(i + k)];
                weight += kW[k + 2];
            }
        out[size_t(i)] = sum / weight;
        most = std::max(most, sum / weight);
    }
    if (most <= 0)
        for (const double v : in) most = std::max(most, v);  // (nothing but black and white)
    return most;
}

} // namespace deneb
