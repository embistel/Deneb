#include "codec/bayer.h"

#include "util.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <type_traits>
#include <vector>

namespace deneb {

namespace {
constexpr const char* kNames[5] = {"", "RGGB", "GRBG", "GBRG", "BGGR"};

// The colour of each site (0 R, 1 G, 2 B), top left first.
void Sites(const std::string& p, int col[4])
{
    for (int i = 0; i < 4; ++i) col[i] = p[size_t(i)] == 'R' ? 0 : p[size_t(i)] == 'G' ? 1 : 2;
}

template <typename T> inline T Mean2(T a, T b)
{
    if constexpr (std::is_floating_point_v<T>) return (a + b) * T(0.5);
    else return T((uint32_t(a) + b + 1) >> 1);
}
template <typename T> inline T Mean4(T a, T b, T c, T d)
{
    if constexpr (std::is_floating_point_v<T>) return (a + b + c + d) * T(0.25);
    else return T((uint32_t(a) + b + c + d + 2) >> 2);
}

template <typename T> void DebayerT(const Image& in, Image& out, const int col[4])
{
    const uint32_t w = in.width, h = in.height;
    const T full = std::is_floating_point_v<T> ? T(1) : std::numeric_limits<T>::max();
    ParallelRange(h, 16, [&](size_t y0, size_t y1) {
        for (size_t yy = y0; yy < y1; ++yy) {
            const uint32_t y = uint32_t(yy);
            // Mirrored at the borders (-1 is 1, h is h - 2): the same filter colour as the missing row or column.
            const T* a = reinterpret_cast<const T*>(in.Row(y > 0 ? y - 1 : 1));
            const T* b = reinterpret_cast<const T*>(in.Row(y));
            const T* c = reinterpret_cast<const T*>(in.Row(y + 1 < h ? y + 1 : h - 2));
            T* o = reinterpret_cast<T*>(out.Row(y));
            const int* row = col + (y & 1) * 2;
            for (uint32_t x = 0; x < w; ++x, o += 4) {
                const uint32_t xl = x > 0 ? x - 1 : 1, xr = x + 1 < w ? x + 1 : w - 2;
                const int k = row[x & 1];
                o[k] = b[x];
                if (k != 1) {
                    o[1] = Mean4(a[x], c[x], b[xl], b[xr]);
                    o[2 - k] = Mean4(a[xl], a[xr], c[xl], c[xr]);
                } else {
                    const int hk = row[(x + 1) & 1];  // the colour left and right of it
                    o[hk] = Mean2(b[xl], b[xr]);
                    o[2 - hk] = Mean2(a[x], c[x]);
                }
                o[3] = full;
            }
        }
    });
}
template <typename T> void BinT(const Image& in, Image& out, const int col[4])
{
    const T full = std::is_floating_point_v<T> ? T(1) : std::numeric_limits<T>::max();
    // The cell's sites by colour: red, the two greens, blue (top left 0, top right 1, bottom left 2, bottom right 3).
    int r = 0, b = 0, g[2] = {0, 0}, ng = 0;
    for (int i = 0; i < 4; ++i) {
        if (col[i] == 0) r = i;
        else if (col[i] == 2) b = i;
        else if (ng < 2) g[ng++] = i;
    }
    ParallelRange(out.height, 16, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const T* rows[2] = {reinterpret_cast<const T*>(in.Row(uint32_t(2 * y))), reinterpret_cast<const T*>(in.Row(uint32_t(2 * y + 1)))};
            T* o = reinterpret_cast<T*>(out.Row(uint32_t(y)));
            for (uint32_t x = 0; x < out.width; ++x, o += 4) {
                const auto site = [&](int i) { return rows[i >> 1][2 * x + (i & 1)]; };
                o[0] = site(r);
                o[1] = Mean2(site(g[0]), site(g[1]));
                o[2] = site(b);
                o[3] = full;
            }
        }
    });
}
} // namespace

bool BayerBin(Image& img, const std::string& pattern)
{
    if (img.channels != 1 || img.width < 2 || img.height < 2 || BayerParse(pattern).empty()) return false;
    int col[4];
    Sites(pattern, col);
    Image rgb;
    rgb.Allocate(img.width / 2, img.height / 2, 3, img.type, img.bitDepth);
    switch (img.type) {
    case PixelType::U8: BinT<uint8_t>(img, rgb, col); break;
    case PixelType::U16: BinT<uint16_t>(img, rgb, col); break;
    case PixelType::F32: BinT<float>(img, rgb, col); break;
    }
    img.pixels = std::move(rgb.pixels);
    img.width = rgb.width;
    img.height = rgb.height;
    img.channels = rgb.channels;
    img.srcChannels = rgb.srcChannels;
    img.isGray = false;
    img.statsValid = false;
    return true;
}

const char* BayerName(int i) { return i >= 1 && i <= 4 ? kNames[i] : ""; }

std::string BayerParse(const std::string& s)
{
    std::string t;
    for (char ch : s)
        if (!isspace(static_cast<unsigned char>(ch))) t += char(toupper(static_cast<unsigned char>(ch)));
    for (int i = 1; i <= 4; ++i)
        if (t == kNames[i]) return t;
    return {};
}

std::string BayerShift(const std::string& p, int dx, int dy)
{
    std::string r(4, ' ');
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x) r[size_t(y * 2 + x)] = p[size_t(((y + dy) & 1) * 2 + ((x + dx) & 1))];
    return r;
}

int BayerGreens(const Image& mono, double* medians)
{
    if (mono.channels != 1 || mono.width < 2 || mono.height < 2) return 0;
    // Pairs of rows spread over the image, about half a million samples of each site.
    const uint64_t pixels = uint64_t(mono.width) * mono.height;
    const uint32_t pairs = mono.height / 2;
    const uint32_t step = uint32_t(std::max<uint64_t>(1, pixels / 2000000));
    std::vector<float> site[4];
    for (auto& v : site) v.reserve(size_t(std::min<uint64_t>(pixels / 4 / step + mono.width, 600000)));
    for (uint32_t p = 0; p < pairs; p += step)
        for (uint32_t dy = 0; dy < 2; ++dy) {
            const uint32_t y = p * 2 + dy;
            for (uint32_t x = 0; x < mono.width; ++x) {
                double v;
                switch (mono.type) {
                case PixelType::U8: v = mono.Row(y)[x]; break;
                case PixelType::U16: v = reinterpret_cast<const uint16_t*>(mono.Row(y))[x]; break;
                default: v = reinterpret_cast<const float*>(mono.Row(y))[x]; break;
                }
                if (std::isfinite(v)) site[dy * 2 + (x & 1)].push_back(float(v));
            }
        }
    double m[4];
    for (int i = 0; i < 4; ++i) {
        if (site[i].empty()) return 0;
        auto mid = site[i].begin() + site[i].size() / 2;
        std::nth_element(site[i].begin(), mid, site[i].end());
        m[i] = *mid;
        if (medians) medians[i] = m[i];
    }
    // The greens alike (within 2% of the level, and four times closer than the other two): the diagonal they are on.
    const double level = std::abs(m[0] + m[1] + m[2] + m[3]) / 4;
    const double tol = std::max(0.02 * level, mono.type == PixelType::F32 ? 1e-9 : 1.0);
    const double main = std::abs(m[0] - m[3]), other = std::abs(m[1] - m[2]);
    if (other > 4 * main + tol) return +1;
    if (main > 4 * other + tol) return -1;
    return 0;
}

bool Debayer(Image& img, const std::string& pattern)
{
    if (img.channels != 1 || img.width < 2 || img.height < 2 || BayerParse(pattern).empty()) return false;
    int col[4];
    Sites(pattern, col);
    Image rgb;
    rgb.Allocate(img.width, img.height, 3, img.type, img.bitDepth);
    switch (img.type) {
    case PixelType::U8: DebayerT<uint8_t>(img, rgb, col); break;
    case PixelType::U16: DebayerT<uint16_t>(img, rgb, col); break;
    case PixelType::F32: DebayerT<float>(img, rgb, col); break;
    }
    img.pixels = std::move(rgb.pixels);
    img.channels = rgb.channels;
    img.srcChannels = rgb.srcChannels;
    img.isGray = false;
    img.statsValid = false;
    return true;
}

} // namespace deneb
