// Camera RAW via LibRaw (LGPL-2.1 / CDDL-1.0, shipped as a delay-loaded DLL raw_r.dll next to Deneb.exe).
//
// Standard 2x2 Bayer RAWs take a fast unpack-only path: libraw_open_buffer + libraw_unpack extracts the 1-channel
// U16 Bayer mosaic (2 B/px) plus LibRaw's black level, white balance, colour matrix and auto-brightness sRGB tone
// curve, skipping single-threaded CPU demosaicing completely. The Direct3D 11 pixel shader (shaders/raw.hlsl)
// demosaics in real time on the GPU with a quality-first edge-directed filter (shaders/raw_demosaic.inc).
// Non-Bayer RAWs (Fuji X-Trans, Foveon, 4-colour CFA, Fuji SuperCCD, monochrome / LinearRaw DNG, Phase One
// compressed) fall back seamlessly to LibRaw's full 16-bit sRGB dcraw_process().
//
// Image::Sample, GDI first-frame rendering, and export / measurement / CLI paths share the exact same demosaic
// core (DemosaicRawPixel, DevelopRawImage, DevelopRawQuads) so CPU and GPU pixels match.
//
// Every LibRaw call goes through its C API so /DELAYLOAD:raw_r.dll and the /MT static CRT boundary stay clean.
#include "codec/codec.h"
#include "codec/lens.h"
#include "codec/rawcolor.h"
#include "codec/xtrans_gpu.h"
#include "adjust.h"
#include "color.h"
#include "util.h"

#include <windows.h>
#include <immintrin.h>
#include <libraw/libraw.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstring>
#include <future>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace deneb {

namespace {

bool RawDllPresent()
{
    static const bool s_ok = [] {
        // Look next to our own binary first (Deneb.exe, deneb-cli.exe, or DenebThumb.dll inside dllhost.exe).
        HMODULE self = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&RawDllPresent), &self) && self) {
            wchar_t path[MAX_PATH * 4];
            const DWORD n = GetModuleFileNameW(self, path, DWORD(std::size(path)));
            if (n > 0 && n < std::size(path)) {
                std::wstring dir(path, n);
                const size_t sep = dir.find_last_of(L"\\/");
                if (sep != std::wstring::npos) {
                    dir.resize(sep + 1);
                    dir += L"raw_r.dll";
                    if (LoadLibraryExW(dir.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS))
                        return true;
                }
            }
        }
        return LoadLibraryExW(L"raw_r.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS) != nullptr;
    }();
    return s_ok;
}

// LibRaw's OpenMP loops (vcpkg's libraw[openmp]: the X-Trans and AHD demosaics, unpacking Fuji's, Canon's CR3 and
// Panasonic's compressed files) share the max-threads setting among the LibRaw handles open at once (read-ahead
// decodes the neighbours beside the file on screen, a decode left behind runs to its next stage before it stops):
// each takes its part when it opens and again at each of its stages (ProgressCb). Each thread of a demosaic has a
// buffer of its own (12.5 MB for X-Trans): stepping quickly through ten 40 MP X-Trans files, Deneb took 4.5 GB at
// most unshared, 3.6 GB shared (2.0 GB with LibRaw on one thread). OpenMP keeps the number per thread: it is set
// on the thread that calls LibRaw. Nothing when raw_r.dll is built without OpenMP.
std::atomic<int> g_rawHandles{0};  // RawGuard

void CapRawThreads()
{
    using SetThreads = void(__cdecl*)(int);
    static std::atomic<SetThreads> s_set{nullptr};
    SetThreads set = s_set.load(std::memory_order_relaxed);
    if (!set) {
        if (const HMODULE m = GetModuleHandleW(L"vcomp140.dll"))
            set = reinterpret_cast<SetThreads>(GetProcAddress(m, "omp_set_num_threads"));
        if (!set) return;
        s_set.store(set, std::memory_order_relaxed);
    }
    set(std::max(1, int(MaxThreads()) / std::max(1, g_rawHandles.load(std::memory_order_relaxed))));
}

struct RawGuard {
    libraw_data_t* r = nullptr;
    explicit RawGuard(libraw_data_t* raw) : r(raw)
    {
        g_rawHandles.fetch_add(1, std::memory_order_relaxed);
        CapRawThreads();
    }
    ~RawGuard()
    {
        if (r) libraw_close(r);
        g_rawHandles.fetch_sub(1, std::memory_order_relaxed);
    }
    RawGuard(const RawGuard&) = delete;
    RawGuard& operator=(const RawGuard&) = delete;
};

struct MemGuard {
    libraw_processed_image_t* p = nullptr;
    ~MemGuard() { if (p) libraw_dcraw_clear_mem(p); }
};

int ProgressCb(void* ctx, enum LibRaw_progress, int, int)
{
    CapRawThreads();  // the next stage's share
    const auto* cancel = static_cast<const std::atomic<bool>*>(ctx);
    return cancel && cancel->load(std::memory_order_relaxed) ? 1 : 0;
}

// LibRaw's raw2image_start() degree-to-flip normalization.
int NormalizeFlip(int flip)
{
    switch ((flip + 3600) % 360) {
    case 270: return 5;
    case 180: return 3;
    case 90: return 6;
    default: return flip;
    }
}

// LibRaw sizes.flip -> EXIF orientation (1..8).
int FlipToExif(int flip)
{
    switch (NormalizeFlip(flip)) {
    case 1: return 2;
    case 2: return 4;
    case 3: return 3;
    case 4: return 5;
    case 5: return 8;
    case 6: return 6;
    case 7: return 7;
    default: return 1;
    }
}

std::string TrimAscii(const char* s)
{
    if (!s) return {};
    const char* b = s;
    while (*b && std::isspace(static_cast<unsigned char>(*b))) ++b;
    const char* e = b + std::strlen(b);
    while (e > b && std::isspace(static_cast<unsigned char>(e[-1]))) --e;
    return std::string(b, size_t(e - b));
}

bool StartsWithNoCase(const std::string& s, const std::string& prefix)
{
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(prefix[i]))) return false;
    return true;
}

std::string RawFormatLabel(const std::wstring& ext, const libraw_data_t* raw)
{
    if (!ext.empty()) {
        std::string u;
        u.reserve(ext.size());
        for (wchar_t c : ext) {
            if (c >= L'a' && c <= L'z') u.push_back(char(c - L'a' + L'A'));
            else if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')) u.push_back(char(c));
        }
        if (!u.empty()) return "RAW (" + u + ")";
    }
    if (raw && raw->idata.dng_version) return "RAW (DNG)";
    return "Camera RAW";
}

std::string RawDetails(const libraw_data_t* raw, uint32_t colors)
{
    if (!raw) return {};
    std::string d;
    auto add = [&](const std::string& part) {
        if (part.empty()) return;
        if (!d.empty()) d += ", ";
        d += part;
    };
    const std::string make = TrimAscii(raw->idata.make);
    const std::string model = TrimAscii(raw->idata.model);
    if (!model.empty()) {
        if (!make.empty() && !StartsWithNoCase(model, make)) add(make + " " + model);
        else add(model);
    } else if (!make.empty()) {
        add(make);
    }
    if (raw->other.iso_speed > 0.5f && raw->other.iso_speed < 1e7f)
        add(Format("ISO %.0f", raw->other.iso_speed));
    if (raw->other.aperture > 0.1f && raw->other.aperture < 512.0f) {
        const float ap = raw->other.aperture;
        const float rounded = std::round(ap);
        add(std::fabs(ap - rounded) < 0.05f ? Format("f/%.0f", rounded) : Format("f/%.1f", ap));
    }
    if (raw->other.shutter > 1e-6f && raw->other.shutter < 1e5f) {
        const float sh = raw->other.shutter;
        if (sh < 0.5f) add(Format("1/%.0f s", std::round(1.0f / sh)));
        else add(sh >= 10.0f ? Format("%.0f s", sh) : Format("%.1f s", sh));
    }
    if (raw->other.focal_len > 0.5f && raw->other.focal_len < 1e5f)
        add(Format("%.0f mm", raw->other.focal_len));
    if (colors == 1) add("monochrome");
    return d;
}

bool CopyBitmap(const uint8_t* src, size_t srcBytes, uint32_t w, uint32_t h, uint32_t colors, uint32_t bits,
                Image& out, std::string& err)
{
    if (!src || !w || !h || (bits != 8 && bits != 16) || (colors != 1 && colors != 3 && colors != 4)) {
        err = "RAW: unsupported bitmap layout";
        return false;
    }
    const size_t bps = bits == 16 ? 2 : 1;
    const size_t srcRowBytes = size_t(w) * colors * bps;
    if (srcRowBytes > srcBytes / h) {
        err = "RAW: truncated bitmap";
        return false;
    }
    const PixelType type = bits == 16 ? PixelType::U16 : PixelType::U8;
    out.Allocate(w, h, colors, type, bits);
    ParallelRange(h, 32, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const uint8_t* s = src + y * srcRowBytes;
            uint8_t* d = out.Row(uint32_t(y));
            if (colors == 1 || colors == 4) {
                std::memcpy(d, s, srcRowBytes);
            } else if (bits == 16) {
                const auto* s16 = reinterpret_cast<const uint16_t*>(s);
                auto* d16 = reinterpret_cast<uint16_t*>(d);
                for (uint32_t x = 0; x < w; ++x) {
                    d16[size_t(x) * 4 + 0] = s16[size_t(x) * 3 + 0];
                    d16[size_t(x) * 4 + 1] = s16[size_t(x) * 3 + 1];
                    d16[size_t(x) * 4 + 2] = s16[size_t(x) * 3 + 2];
                    d16[size_t(x) * 4 + 3] = 65535u;
                }
            } else {
                for (uint32_t x = 0; x < w; ++x) {
                    d[size_t(x) * 4 + 0] = s[size_t(x) * 3 + 0];
                    d[size_t(x) * 4 + 1] = s[size_t(x) * 3 + 1];
                    d[size_t(x) * 4 + 2] = s[size_t(x) * 3 + 2];
                    d[size_t(x) * 4 + 3] = 255u;
                }
            }
        }
    });
    return true;
}

// ---- CPU twin of shaders/raw.hlsl & shaders/raw_demosaic.inc ----------------------------------------------------
// No contraction of a product and a sum into one fused instruction (the default with /arch:AVX2): the shader is
// `precise`, and the two must round alike to give the same pixel.
#if defined(_MSC_VER)
#pragma fp_contract(off)
#endif

struct RawRgbF {
    float r, g, b;
};

inline float RawAbs(float x) { return std::fabs(x); }

struct CpuRawTaps {
    const uint16_t* base;
    size_t stride;
    int w, h;
    int x, y;
    const RawBayer* b;
};

inline float CpuRawTapMirror(const CpuRawTaps& t, int dx, int dy)
{
    const int sx = MirrorBayerIndex(t.x + dx, t.w);
    const int sy = MirrorBayerIndex(t.y + dy, t.h);
    const uint32_t phase = ((uint32_t(sy) & 1u) << 1) | (uint32_t(sx) & 1u);
    return RawNormalize(t.base[size_t(sy) * t.stride + size_t(sx)], t.b->black[phase], t.b->scale[phase]);
}

struct CpuRawInnerTaps {
    const uint16_t* center;
    ptrdiff_t stride;
    float black[4];
    float scale[4];
};

inline float CpuRawTapInner(const CpuRawInnerTaps& t, int dx, int dy)
{
    const uint32_t sel = ((uint32_t(dy) & 1u) << 1) | (uint32_t(dx) & 1u);
    return RawNormalize(t.center[ptrdiff_t(dy) * t.stride + ptrdiff_t(dx)], t.black[sel], t.scale[sel]);
}

#define RAW_FUNC static inline
#define RAW_OUT RawRgbF&
#define RAW_REF(name) float& name
#define RAW_TAPS const CpuRawTaps& taps,
#define RAW_NAME RawDemosaicMirror
#define TAP(dx, dy) CpuRawTapMirror(taps, dx, dy)
#include "shaders/raw_demosaic.inc"
#undef RAW_NAME
#undef TAP
#undef RAW_TAPS

#define RAW_TAPS const CpuRawInnerTaps& taps,
#define RAW_NAME RawDemosaicInner
#define TAP(dx, dy) CpuRawTapInner(taps, dx, dy)
#include "shaders/raw_demosaic.inc"
#undef RAW_NAME
#undef TAP
#undef RAW_TAPS
#undef RAW_REF
#undef RAW_OUT
#undef RAW_FUNC
// A site this far in from the image's edge reads only pixels inside it (the site, the 3x3 block around it, the
// demosaic's window around each): the twin above needs no bounds then.
constexpr uint32_t kRawInner = RAW_REACH + 1;
static_assert(kRawHalo == RAW_REACH + 1, "a Bayer tile's border is the demosaic's window and one more pixel (raw.hlsl)");
#undef RAW_REACH

inline void RawToneCpu(const RawBayer& b, const RawRgbF& lin, uint16_t rgb[3])
{
    const float r = b.camToSrgb[0][0] * lin.r + b.camToSrgb[0][1] * lin.g + b.camToSrgb[0][2] * lin.b;
    const float g = b.camToSrgb[1][0] * lin.r + b.camToSrgb[1][1] * lin.g + b.camToSrgb[1][2] * lin.b;
    const float bl = b.camToSrgb[2][0] * lin.r + b.camToSrgb[2][1] * lin.g + b.camToSrgb[2][2] * lin.b;
    const int kr = std::clamp(int(r), 0, 65535);
    const int kg = std::clamp(int(g), 0, 65535);
    const int kb = std::clamp(int(bl), 0, 65535);
    const uint16_t* lut = RawToneTable(b);
    rgb[0] = lut[kr];
    rgb[1] = lut[kg];
    rgb[2] = lut[kb];
}

// Exact LibRaw gamma_curve(pwr = 1/2.4, ts = 12.92, mode = 2, imax) for 16-bit sRGB output.
std::shared_ptr<const std::vector<uint16_t>> BuildLibRawSrgbCurve(int imax)
{
    double g[6] = {1.0 / 2.4, 12.92, 0.0, 0.0, 0.0, 0.0};
    double bnd[2] = {0.0, 1.0};
    for (int i = 0; i < 48; ++i) {
        g[2] = (bnd[0] + bnd[1]) * 0.5;
        bnd[(std::pow(g[2] / g[1], -g[0]) - 1.0) / g[0] - 1.0 / g[2] > -1.0 ? 1 : 0] = g[2];
    }
    g[3] = g[2] / g[1];
    g[4] = g[2] * (1.0 / g[0] - 1.0);
    auto lut = std::make_shared<std::vector<uint16_t>>(65536, uint16_t(65535));
    const int limit = std::clamp(imax, 1, 65536);
    const double invMax = 1.0 / double(limit);
    const double onePlusG4 = 1.0 + g[4];
    for (int i = 0; i < limit; ++i) {
        const double r = double(i) * invMax;
        const double y = r < g[3] ? r * g[1] : std::pow(r, g[0]) * onePlusG4 - g[4];
        (*lut)[size_t(i)] = uint16_t(std::clamp(int(65536.0 * y), 0, 65535));
    }
    return lut;
}

inline int LibRawFc(uint32_t filters, int r, int c)
{
    return int((filters >> ((((r) << 1 & 14) + ((c) & 1)) << 1)) & 3u);
}

// LibRaw::remove_zeroes on the copied mosaic (active area, raw values, black not yet subtracted), for files whose
// zero sites are defects (zero_is_bad: Panasonic and the cameras it makes for others). A site reading 0 becomes the
// mean of the non-zero sites of its own CFA colour in the 5x5 around it, in raster order as LibRaw goes, so a zero
// filled first counts for the next. zeroRows: 1 where the row holds a zero (the others are left as they are).
void RemoveZeroSites(Image& img, uint32_t filters, const std::vector<uint8_t>& zeroRows)
{
    const int w = int(img.width), h = int(img.height);
    auto* px = reinterpret_cast<uint16_t*>(img.pixels.data());
    for (int row = 0; row < h; ++row) {
        if (!zeroRows[size_t(row)]) continue;
        uint16_t* line = px + size_t(row) * size_t(w);
        for (int col = 0; col < w; ++col) {
            if (line[col] != 0) continue;
            const int fc = LibRawFc(filters, row, col);
            unsigned tot = 0, n = 0;
            for (int r = std::max(row - 2, 0); r <= std::min(row + 2, h - 1); ++r)
                for (int c = std::max(col - 2, 0); c <= std::min(col + 2, w - 1); ++c) {
                    const uint16_t v = px[size_t(r) * size_t(w) + size_t(c)];
                    if (v && LibRawFc(filters, r, c) == fc) {
                        tot += v;
                        ++n;
                    }
                }
            if (n) line[col] = uint16_t(tot / n);
        }
    }
}

// The CPU twin of lens_gpu.cpp's mosaic (shaders/lens_cs.hlsl CSDemosaic, CSRemosaic), for a file decoded without the
// GPU: a band of output rows at a time, the source rows it reads demosaiced (as the screen demosaics them), each site
// then its own colour Catmull-Rom at the position the warp gives, made a sensor value again. false: cancelled.
bool RemosaicLensCpu(const LensWarp& warp, Image& img, const std::atomic<bool>* cancel)
{
    if (!img.IsRawBayer() || warp.Empty() || img.pixels.size() < img.TotalBytes()) return false;
    const double t0 = NowMs();
    const RawBayer& b = *img.raw;
    const uint32_t w = img.width, h = img.height;
    const auto* base = reinterpret_cast<const uint16_t*>(img.pixels.data());
    Buffer dst(img.TotalBytes());
    auto* out = reinterpret_cast<uint16_t*>(dst.data());
    int col0[4], colX[4];
    float pBlack[4][4], pScale[4][4];
    for (uint32_t p = 0; p < 4; ++p) {
        col0[p] = b.ColorOf(p);
        colX[p] = b.ColorOf(p ^ 1u);
        for (uint32_t k = 0; k < 4; ++k) {
            pBlack[p][k] = b.black[p ^ k];
            pScale[p][k] = b.scale[p ^ k];
        }
    }
    constexpr uint32_t kBand = 512;
    std::vector<uint16_t> scratch;  // the band's source rows, demosaiced: R, G, B
    for (uint32_t y0 = 0; y0 < h; y0 += kBand) {
        if (cancel && cancel->load(std::memory_order_relaxed)) return false;
        const uint32_t y1 = std::min(h, y0 + kBand);
        uint32_t top = 0, bottom = 0;
        warp.SourceRows(w, h, y0, y1, top, bottom);
        scratch.resize(size_t(bottom - top) * w * 3);
        ParallelRange(bottom - top, 8, [&](size_t r0, size_t r1) {
            for (size_t r = r0; r < r1; ++r) {
                const uint32_t sy = top + uint32_t(r);
                const bool innerY = sy >= kRawInner && sy + kRawInner < h;
                uint16_t* row = scratch.data() + r * w * 3;
                for (uint32_t sx = 0; sx < w; ++sx) {
                    const uint32_t phase = ((sy & 1u) << 1) | (sx & 1u);
                    RawRgbF lin{};
                    if (innerY && sx >= kRawInner && sx + kRawInner < w) {
                        CpuRawInnerTaps taps;
                        taps.center = base + size_t(sy) * w + sx;
                        taps.stride = ptrdiff_t(w);
                        std::memcpy(taps.black, pBlack[phase], sizeof(taps.black));
                        std::memcpy(taps.scale, pScale[phase], sizeof(taps.scale));
                        RawDemosaicInner(taps, col0[phase], colX[phase], lin);
                    } else {
                        CpuRawTaps taps{base, w, int(w), int(h), int(sx), int(sy), &b};
                        RawDemosaicMirror(taps, col0[phase], colX[phase], lin);
                    }
                    row[size_t(sx) * 3 + 0] = uint16_t(std::clamp(std::nearbyint(lin.r), 0.0f, 65535.0f));
                    row[size_t(sx) * 3 + 1] = uint16_t(std::clamp(std::nearbyint(lin.g), 0.0f, 65535.0f));
                    row[size_t(sx) * 3 + 2] = uint16_t(std::clamp(std::nearbyint(lin.b), 0.0f, 65535.0f));
                }
            }
        });
        ParallelRange(y1 - y0, 8, [&](size_t r0, size_t r1) {
            for (size_t r = r0; r < r1; ++r) {
                const uint32_t y = y0 + uint32_t(r);
                uint16_t* line = out + size_t(y) * w;
                for (uint32_t x = 0; x < w; ++x) {
                    const uint32_t phase = ((y & 1u) << 1) | (x & 1u);
                    const int c = col0[phase];
                    float sx, sy;
                    warp.Map(float(x) + 0.5f, float(y) + 0.5f, sx, sy);
                    sx -= 0.5f;
                    sy -= 0.5f;
                    const float fx = std::floor(sx), fy = std::floor(sy);
                    float wx[4], wy[4];
                    CatmullRom(sx - fx, wx);
                    CatmullRom(sy - fy, wy);
                    const int ix = int(fx) - 1, iy = int(fy) - 1;
                    float sum = 0.0f;
                    for (int j = 0; j < 4; ++j) {
                        const int ry = std::clamp(iy + j, int(top), int(bottom) - 1) - int(top);
                        const uint16_t* srow = scratch.data() + size_t(ry) * w * 3 + c;
                        float across = 0.0f;
                        for (int i = 0; i < 4; ++i) across += wx[i] * float(srow[size_t(std::clamp(ix + i, 0, int(w) - 1)) * 3]);
                        sum += wy[j] * across;
                    }
                    const float lin = std::clamp(sum, 0.0f, 65535.0f);
                    const float v = lin / b.scale[phase] + b.black[phase];
                    line[x] = uint16_t(std::clamp(lin >= 65535.0f ? std::ceil(v) : std::nearbyint(v), 0.0f, 65535.0f));
                }
            }
        });
    }
    img.pixels = std::move(dst);
    Log("raw: lens corrected on the CPU in %.0f ms (%s, mosaic)", NowMs() - t0, warp.source);
    return true;
}

// A RAW's lens correction (lens.h): what was read from the file, and where it may be worked out.
struct LensStep {
    LensWarp warp;
    uint32_t width = 0, height = 0;  // the picture it was read for (the visible area, the sensor's way up)
    bool gpu = false;                // the decode may use the GPU
    const std::atomic<bool>* cancel = nullptr;
    bool done = false;
};

void ReadLens(const libraw_data_t* r, const uint8_t* data, size_t size, LensStep& lens)
{
    LensInput in;
    in.file = data;
    in.size = size;
    in.make = r->idata.make;
    in.width = r->sizes.width;
    in.height = r->sizes.height;
    const libraw_raw_inset_crop_t& c = r->sizes.raw_inset_crops[0];
    if (c.cwidth && c.cheight && c.cleft != 0xffff && c.ctop != 0xffff) {
        in.cropLeft = int(c.cleft) - int(r->sizes.left_margin);
        in.cropTop = int(c.ctop) - int(r->sizes.top_margin);
        in.cropWidth = c.cwidth;
        in.cropHeight = c.cheight;
    }
    if (r->idata.dng_version) {
        const libraw_dng_rawopcode_t& op = r->color.dng_levels.rawopcodes[2];
        in.dngOpcodes3 = static_cast<const uint8_t*>(op.data);
        in.dngOpcodes3Size = op.data ? op.len : 0;
    }
    const double t0 = NowMs();
    std::string why;
    const bool ok = ReadLensWarp(in, lens.warp, why);
    lens.width = in.width;
    lens.height = in.height;
    if (LogEnabled())
        Log("raw: lens: %s%s (%.2f ms; crop %d,%d %dx%d of %ux%u)", ok ? "" : "none: ", why.c_str(), NowMs() - t0,
            in.cropLeft, in.cropTop, in.cropWidth, in.cropHeight, in.width, in.height);
}

// Corrects img (the sensor's way up, before the picture is turned): on the GPU when the decode may use it, on the CPU
// when not (or when that fails).
void ApplyLens(LensStep& lens, Image& img)
{
    if (lens.warp.Empty() || lens.done) return;
    if (img.width != lens.width || img.height != lens.height) {
        Log("raw: lens correction skipped: the picture is %ux%u, not %ux%u", img.width, img.height, lens.width, lens.height);
        return;
    }
    std::string err;
    if (lens.gpu) {
        lens.done = img.IsRawBayer() ? RemosaicLensGpu(lens.warp, img, lens.cancel, err)
                                     : WarpRgbLensGpu(lens.warp, img, lens.cancel, err);
        if (!lens.done && err == "cancelled") return;
        if (!lens.done) Log("raw: lens correction not done on the GPU (%s): on the CPU", err.c_str());
    }
    if (!lens.done)
        lens.done = img.IsRawBayer() ? RemosaicLensCpu(lens.warp, img, lens.cancel) : WarpRgbLensCpu(lens.warp, img, lens.cancel);
}

// The details line's note of it.
void NoteLens(const LensStep& lens, Image& out)
{
    out.lensCorrected = lens.done ? 1 : 0;
    if (!lens.done) return;
    if (!out.details.empty()) out.details += ", ";
    out.details += std::string("lens corrected (") + lens.warp.source + ")";
}

// DecodeOptions::cameraColor: the camera's own picture (an embedded JPEG; StartCameraPicture), reduced in the decoder
// beside the unpack, and the lens correction read for it alone when the lens option is off (the picture is corrected;
// the develop then is not).
struct ColorStep {
    Image blocks;                     // each pixel a block x block square of the camera's picture, RGB, as stored
    uint32_t width = 0, height = 0;   // the picture's full size
    uint32_t block = 8;               // the reduction it was decoded at
    std::string err;
    LensWarp warp;
    bool wanted = false;              // DecodeOptions::cameraColor
    std::future<bool> picture;        // DecodeJpegScaled (last: waited for before the rest goes)
};

// A matrix and a curve (rawcolor.h) fitted between a develop of w x h (the sensor's way up) and the camera's picture:
// the flatter half of the picture's blocks, none near white or black, against the same areas of the develop, mapped
// through the lens correction when the develop was not corrected. area(x0, x1, y0, y1, rgb) gives the linear sRGB of
// those pixels on the scale of the tone table, whose white is limit (LibRaw's curve reaches 1 there); false: a
// clipped site among them. Logs what it found.
template <class Area>
bool FitToCameraPicture(ColorStep& color, const libraw_data_t* r, const LensStep& lens, uint32_t w, uint32_t h, int limit,
                        const Area& area, CameraColor& fit)
{
    const double t0 = NowMs();
    if (!color.picture.valid()) {
        if (color.wanted) Log("raw: camera colour: none (no JPEG picture in the file)");
        return false;
    }
    if (!color.picture.get()) {
        Log("raw: camera colour: none (%s)", color.err.c_str());
        return false;
    }
    const double tPicture = NowMs();
    double cl = 0, ct = 0, cw = w, ch = h;  // the camera's crop of the visible area: what its picture shows
    const libraw_raw_inset_crop_t& c = r->sizes.raw_inset_crops[0];
    if (c.cwidth && c.cheight && c.cleft != 0xffff && c.ctop != 0xffff) {
        const double l = double(int(c.cleft) - int(r->sizes.left_margin)), t = double(int(c.ctop) - int(r->sizes.top_margin));
        if (l >= 0 && t >= 0 && l + c.cwidth <= w + 2 && t + c.cheight <= h + 2) {
            cl = l;
            ct = t;
            cw = c.cwidth;
            ch = c.cheight;
        }
    }
    const double aspect = (double(color.width) / color.height) / (cw / ch);
    if (aspect < 0.98 || aspect > 1.02) {
        Log("raw: camera colour: none (the picture is %ux%u, the RAW's %.0fx%.0f)", color.width, color.height, cw, ch);
        return false;
    }
    const double sx = cw / color.width, sy = ch / color.height;  // the RAW's pixels to the picture's
    const uint32_t k = color.block;
    const uint32_t bw = std::min(color.width / k, color.blocks.width), bh = std::min(color.height / k, color.blocks.height);
    if (bw < 32 || bh < 32) return false;
    const LensWarp* warp = lens.done ? nullptr : !lens.warp.Empty() ? &lens.warp : !color.warp.Empty() ? &color.warp : nullptr;

    // The blocks: unclipped in the picture, and how much they differ from their neighbours (255: not one to compare).
    std::vector<uint8_t> tex(size_t(bw) * bh, 255);
    const uint8_t* const base = color.blocks.Row(0);
    const size_t stride = color.blocks.RowBytes();
    const size_t step = size_t(bw) * bh > 160000 ? 2 : 1;  // a large picture: every other block each way
    ParallelRange(bh - 2, 32, [&](size_t r0, size_t r1) {
        for (size_t y = r0 + 1; y < r1 + 1; ++y) {
            if (y % step) continue;
            const uint8_t* up = base + (y - 1) * stride;
            const uint8_t* row = base + y * stride;
            const uint8_t* down = base + (y + 1) * stride;
            for (size_t x = step; x + 1 < bw; x += step) {
                const size_t o = x * 3;
                const int c0 = row[o], c1 = row[o + 1], c2 = row[o + 2];
                if (std::max(c0, std::max(c1, c2)) > 244 || std::min(c0, std::min(c1, c2)) < 4) continue;
                int t = 0;
                for (size_t k = 0; k < 3; ++k) {
                    const int v = row[o + k];
                    t = std::max({t, std::abs(v - row[o + k - 3]), std::abs(v - row[o + k + 3]), std::abs(v - up[o + k]),
                                  std::abs(v - down[o + k])});
                }
                tex[y * bw + x] = uint8_t(std::min(t, 254));
            }
        }
    });
    size_t hist[256] = {}, count = 0;
    for (const uint8_t t : tex) ++hist[t];
    count = tex.size() - hist[255];
    if (count < 4000) {
        Log("raw: camera colour: none (%zu blocks to compare)", count);
        return false;
    }
    int flat = 0;  // the median difference: the flatter half is compared
    for (size_t below = 0; flat < 255 && (below += hist[flat]) < count / 2; ++flat) {}
    std::vector<uint32_t> fitBlocks, scoreBlocks;
    fitBlocks.reserve(count / 2);
    scoreBlocks.reserve(count / 2);
    for (uint32_t i = 0; i < uint32_t(tex.size()); ++i) {
        if (tex[i] > flat) continue;
        ((i % bw / step + i / bw / step) & 1 ? scoreBlocks : fitBlocks).push_back(i);
    }
    auto thin = [](std::vector<uint32_t>& v, size_t most) {  // evenly over the picture
        if (v.size() <= most) return;
        std::vector<uint32_t> t;
        t.reserve(most);
        for (size_t i = 0; i < most; ++i) t.push_back(v[i * v.size() / most]);
        v.swap(t);
    };
    thin(fitBlocks, 4000);
    thin(scoreBlocks, 3000);
    size_t tinted = 0;  // a picture in black and white (a monochrome picture style): LibRaw's colour stays
    for (const uint32_t b : fitBlocks) {
        const uint8_t* p = base + size_t(b / bw) * stride + size_t(b % bw) * 3;
        tinted += std::max({p[0], p[1], p[2]}) - std::min({p[0], p[1], p[2]}) > 3;
    }
    if (tinted * 50 < fitBlocks.size()) {
        Log("raw: camera colour: none (the camera's picture is black and white)");
        return false;
    }
    std::vector<ColorSample> samples(fitBlocks.size() + scoreBlocks.size());
    std::vector<uint8_t> ok(samples.size(), 0);
    ParallelRange(samples.size(), 256, [&](size_t i0, size_t i1) {
        for (size_t i = i0; i < i1; ++i) {
            const bool fit = i < fitBlocks.size();
            const uint32_t b = fit ? fitBlocks[i] : scoreBlocks[i - fitBlocks.size()];
            const uint32_t bx = b % bw, by = b / bw;
            double mx = cl + (bx * double(k) + k / 2.0) * sx, my = ct + (by * double(k) + k / 2.0) * sy;
            if (warp) {
                float fx, fy;
                warp->Map(float(mx), float(my), fx, fy);
                mx = fx;
                my = fy;
            }
            const double hx = k / 2.0 * sx, hy = k / 2.0 * sy;
            const int x0 = std::max(0, int(std::floor(mx - hx))), x1 = std::min(int(w), int(std::ceil(mx + hx)));
            const int y0 = std::max(0, int(std::floor(my - hy))), y1 = std::min(int(h), int(std::ceil(my + hy)));
            if (x1 - x0 < 2 || y1 - y0 < 2) continue;
            double rgb[3];
            if (!area(x0, x1, y0, y1, rgb)) continue;
            ColorSample& s = samples[i];
            for (int k = 0; k < 3; ++k) s.x[k] = float(std::max(0.0, rgb[k] / limit));
            const uint8_t* p = base + size_t(by) * stride + size_t(bx) * 3;
            for (int k = 0; k < 3; ++k) s.y[k] = p[k] / 255.0f;
            s.fit = fit;
            ok[i] = 1;
        }
    });
    size_t kept = 0;
    for (size_t i = 0; i < samples.size(); ++i)
        if (ok[i]) samples[kept++] = samples[i];
    samples.resize(kept);
    const double tSample = NowMs();
    std::string why;
    if (!FitCameraColor(samples, limit, fit, why)) {
        Log("raw: camera colour: LibRaw's kept (%s; %zu areas fitted, %zu scored, dE %.2f -> %.2f; %.1f ms)", why.c_str(),
            fit.fitted, fit.scored, fit.before, fit.after, NowMs() - t0);
        return false;
    }
    Log("raw: camera colour: %zu areas fitted, %zu scored: dE76 median %.2f -> %.2f, 90th %.2f -> %.2f (waited %.1f ms for the "
        "picture, %ux%u at 1/%u; sampled in %.1f ms, fitted in %.1f ms)", fit.fitted, fit.scored, fit.before, fit.after,
        fit.before90, fit.after90, tPicture - t0, color.width, color.height, k, tSample - tPicture, NowMs() - tSample);
    return true;
}

// The Bayer develop's colour: the mosaic's areas (each colour's sites, as the shader scales them) against the camera's
// picture; the fit folded into bayer's matrix, its curve in place of the tone table.
bool MatchCameraColor(ColorStep& color, const libraw_data_t* r, const LensStep& lens, int maximum, int limit,
                      RawBayer& bayer, const Image& out)
{
    const float clipAt = 0.97f * float(maximum);
    auto area = [&](int x0, int x1, int y0, int y1, double rgb[3]) {
        double sum[3] = {};
        int n[3] = {};
        for (int y = y0; y < y1; ++y) {
            const auto* row = reinterpret_cast<const uint16_t*>(out.Row(uint32_t(y)));
            for (int x = x0; x < x1; ++x) {
                const uint32_t phase = (uint32_t(y & 1) << 1) | uint32_t(x & 1);
                if (float(row[x]) - bayer.black[phase] >= clipAt) return false;
                const int col = bayer.ColorOf(phase);
                sum[col] += RawNormalize(row[x], bayer.black[phase], bayer.scale[phase]);
                ++n[col];
            }
        }
        if (!n[0] || !n[1] || !n[2]) return false;
        const double cam[3] = {sum[0] / n[0], sum[1] / n[1], sum[2] / n[2]};
        for (int k = 0; k < 3; ++k) rgb[k] = bayer.camToSrgb[k][0] * cam[0] + bayer.camToSrgb[k][1] * cam[1] + bayer.camToSrgb[k][2] * cam[2];
        return true;
    };
    CameraColor fit;
    if (!FitToCameraPicture(color, r, lens, out.width, out.height, limit, area, fit)) return false;
    float m[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            m[i][j] = fit.m[i][0] * bayer.camToSrgb[0][j] + fit.m[i][1] * bayer.camToSrgb[1][j] + fit.m[i][2] * bayer.camToSrgb[2][j];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) bayer.camToSrgb[i][j] = m[i][j];
    bayer.tone = fit.tone;
    return true;
}

// Fast unpack-only Bayer path: skips CPU demosaicing completely (GPU shades directly from 1-ch U16 mosaic).
// Returns false when the file needs LibRaw's full CPU pipeline (X-Trans, Foveon, 4-colour, monochrome,
// SuperCCD, non-square pixels, Phase One compressed, etc.) — caller then invokes DevelopRaw().
bool TryUnpackFastBayer(libraw_data_t* raw, const std::wstring& ext, Image& out, LensStep& lens, ColorStep* color)
{
    const libraw_rawdata_t& rd = raw->rawdata;
    if (!rd.raw_image || rd.color3_image || rd.color4_image || rd.float_image || rd.float3_image || rd.float4_image)
        return false;
    if (rd.ph1_cblack || rd.ph1_rblack) return false;

    libraw_decoder_info_t di{};
    libraw_get_decoder_info(raw, &di);
    if (di.decoder_name &&
        (StartsWithNoCase(di.decoder_name, "phase_one") || StartsWithNoCase(di.decoder_name, "canon_600")))
        return false;

    const uint32_t filters = rd.iparams.filters;
    if (filters <= 1000u || rd.iparams.colors != 3 || rd.iparams.is_foveon) return false;
    if (rd.ioparams.fuji_width != 0) return false;
    const bool zeroIsBad = rd.ioparams.zero_is_bad != 0;
    if (rd.sizes.pixel_aspect < 0.995 || rd.sizes.pixel_aspect > 1.005) return false;

    const uint32_t w = rd.sizes.width, h = rd.sizes.height;
    const uint32_t top = rd.sizes.top_margin, left = rd.sizes.left_margin;
    const uint32_t pitchU16 = rd.sizes.raw_pitch / 2u;
    if (w < 4 || h < 4 || rd.sizes.raw_pitch == 0 || (rd.sizes.raw_pitch & 1u) != 0) return false;
    if (top + h > rd.sizes.raw_height || left + w > rd.sizes.raw_width || left + w > pitchU16) return false;

    // Verify clean 2x2 Bayer periodicity (one R, one B diagonally opposite, two Gs) across 4x4.
    int fc4[4] = {};
    int rgb4[4] = {};
    int rCount = 0, gCount = 0, bCount = 0;
    int lastG = -1;
    for (int p = 0; p < 4; ++p) {
        const int r = p >> 1, c = p & 1;
        fc4[p] = LibRawFc(filters, r, c);
        rgb4[p] = fc4[p] == 3 ? 1 : fc4[p];
        if (rgb4[p] == 0) ++rCount;
        else if (rgb4[p] == 1) { ++gCount; lastG = p; }
        else if (rgb4[p] == 2) ++bCount;
    }
    if (rCount != 1 || gCount != 2 || bCount != 1) return false;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            const int f = LibRawFc(filters, r, c);
            const int rgb = f == 3 ? 1 : f;
            if (rgb != rgb4[((r & 1) << 1) | (c & 1)]) return false;
        }
    if (rgb4[0] == rgb4[1] || rgb4[0] == rgb4[2]) return false;

    // Map second green to channel 3 (matching LibRaw's adjust_bl / scale_colors cblack/pre_mul indexing).
    int chan4[4] = {fc4[0], fc4[1], fc4[2], fc4[3]};
    int g1Count = 0;
    for (int p = 0; p < 4; ++p) if (chan4[p] == 1) ++g1Count;
    if (g1Count > 1 && lastG >= 0) chan4[lastG] = 3;

    // Per-phase black level (matching LibRaw::adjust_bl).
    const unsigned cbRows = rd.color.cblack[4], cbCols = rd.color.cblack[5];
    unsigned repeatBase = 0;
    bool has2x2Repeat = false;
    if (cbRows && cbCols) {
        if (cbRows <= 2 && cbCols <= 2) {
            has2x2Repeat = true;
        } else {
            // Only accept larger repeat grids when every entry is identical (constant black).
            const size_t n = size_t(cbRows) * cbCols;
            if (n > LIBRAW_CBLACK_SIZE - 6) return false;
            repeatBase = rd.color.cblack[6];
            for (size_t i = 1; i < n; ++i)
                if (rd.color.cblack[6 + i] != repeatBase) return false;
        }
    }

    uint32_t phaseBlack[4] = {};
    for (int p = 0; p < 4; ++p) {
        const unsigned r = unsigned(p >> 1), c = unsigned(p & 1);
        uint32_t bl = rd.color.black + rd.color.cblack[chan4[p]];
        if (has2x2Repeat) bl += rd.color.cblack[6 + (r % cbRows) * cbCols + (c % cbCols)];
        else bl += repeatBase;
        phaseBlack[p] = bl;
    }
    const uint32_t minBlack = std::min({phaseBlack[0], phaseBlack[1], phaseBlack[2], phaseBlack[3]});

    auto bayer = std::make_shared<RawBayer>();
    bayer->pattern = rgb4[0] == 0 ? 0 : rgb4[1] == 0 ? 1 : rgb4[2] == 0 ? 2 : 3;
    for (int p = 0; p < 4; ++p) bayer->black[p] = float(phaseBlack[p]);

    // Copy active 1-channel U16 Bayer mosaic in parallel while tracking data_maximum (matches copy_bayer).
    out.AllocateRawBayer(w, h, bayer);
    const uint16_t* srcBase = rd.raw_image + size_t(top) * pitchU16 + left;
    std::atomic<uint32_t> dataMax{0};
    std::vector<uint8_t> zeroRows(zeroIsBad ? h : 0u);  // rows holding a zero site, filled below
    ParallelRange(h, 64, [&](size_t y0, size_t y1) {
        uint32_t lmax = 0;
        for (size_t y = y0; y < y1; ++y) {
            const uint16_t* s = srcBase + y * pitchU16;
            auto* d = reinterpret_cast<uint16_t*>(out.Row(uint32_t(y)));
            std::memcpy(d, s, size_t(w) * sizeof(uint16_t));
            if (zeroIsBad && std::find(s, s + w, uint16_t(0)) != s + w) zeroRows[y] = 1;
            const uint32_t b0 = phaseBlack[(y & 1u) << 1];
            const uint32_t b1 = phaseBlack[((y & 1u) << 1) | 1u];
            uint32_t x = 0;
            for (; x + 1 < w; x += 2) {
                const uint32_t v0 = s[x], v1 = s[x + 1];
                if (v0 > b0 && v0 - b0 > lmax) lmax = v0 - b0;
                if (v1 > b1 && v1 - b1 > lmax) lmax = v1 - b1;
            }
            if (x < w) {
                const uint32_t v0 = s[x];
                if (v0 > b0 && v0 - b0 > lmax) lmax = v0 - b0;
            }
        }
        uint32_t cur = dataMax.load(std::memory_order_relaxed);
        while (lmax > cur && !dataMax.compare_exchange_weak(cur, lmax, std::memory_order_relaxed)) {}
    });
    // LibRaw fills zero sites right after the copy, before white balance looks at the pixels. A filled site is the
    // mean of sites already counted in data_maximum, so it cannot raise it.
    if (zeroIsBad) RemoveZeroSites(out, filters, zeroRows);

    // Maximum saturation adjustment (matching LibRaw::adjust_maximum).
    int maximum = int(rd.color.maximum) - int(minBlack);
    if (maximum <= 0) maximum = int(dataMax.load(std::memory_order_relaxed));
    if (!(di.decoder_flags & LIBRAW_DECODER_FIXEDMAXC)) {
        const uint32_t dm = dataMax.load(std::memory_order_relaxed);
        if (dm > 0 && int(dm) < maximum && float(dm) > float(maximum) * LIBRAW_DEFAULT_ADJUST_MAXIMUM_THRESHOLD)
            maximum = int(dm);
    }
    if (maximum <= 0) maximum = 65535;

    // White balance multipliers (matching LibRaw::scale_colors with use_camera_wb = 1, highlight = 0).
    float preMul[4] = {rd.color.pre_mul[0], rd.color.pre_mul[1], rd.color.pre_mul[2], rd.color.pre_mul[3]};
    if (rd.color.as_shot_wb_applied) {
        preMul[0] = preMul[1] = preMul[2] = preMul[3] = 1.0f;
    } else if (rd.color.cam_mul[0] > 0.00001f) {
        uint64_t sum[8] = {};
        for (int r = 0; r < 8; ++r)
            for (int c = 0; c < 8; ++c) {
                const int p = ((r & 1) << 1) | (c & 1);
                const int fc = chan4[p];
                const int v = int(rd.color.white[r][c]) - int(phaseBlack[p]);
                if (v > 0) sum[fc] += uint64_t(v);
                ++sum[fc + 4];
            }
        if (sum[0] && sum[1] && sum[2] && sum[3]) {
            for (int c = 0; c < 4; ++c) preMul[c] = float(double(sum[c + 4]) / double(sum[c]));
        } else if (rd.color.cam_mul[0] > 0.00001f && rd.color.cam_mul[2] > 0.00001f) {
            for (int c = 0; c < 4; ++c) preMul[c] = rd.color.cam_mul[c];
        }
    } else {
        // Auto-WB fallback on sparse 8x8 blocks when the file carries no camera WB.
        double dsum[8] = {};
        const uint32_t step = std::max(8u, ((std::max(w, h) / 64u) + 7u) & ~7u);
        const int satLim = int(rd.color.maximum) - 25;
        for (uint32_t row = 0; row < h; row += step) {
            for (uint32_t col = 0; col < w; col += step) {
                uint64_t sum[8] = {};
                bool skip = false;
                for (uint32_t y = row; y < row + 8 && y < h && !skip; ++y) {
                    const auto* s = reinterpret_cast<const uint16_t*>(out.Row(y));
                    for (uint32_t x = col; x < col + 8 && x < w; ++x) {
                        const int v = int(s[x]);
                        if (v > satLim) { skip = true; break; }
                        const int p = int(((y & 1u) << 1) | (x & 1u));
                        const int fc = chan4[p];
                        const int sub = v - int(phaseBlack[p]);
                        if (sub > 0) sum[fc] += uint64_t(sub);
                        ++sum[fc + 4];
                    }
                }
                if (!skip) for (int c = 0; c < 8; ++c) dsum[c] += double(sum[c]);
            }
        }
        for (int c = 0; c < 4; ++c)
            if (dsum[c] > 0.0) preMul[c] = float(dsum[c + 4] / dsum[c]);
    }
    if (preMul[1] <= 0.0f) preMul[1] = 1.0f;
    if (preMul[3] <= 0.0f) preMul[3] = preMul[1];

    double dmin = std::numeric_limits<double>::max();
    for (int c = 0; c < 4; ++c)
        if (preMul[c] < dmin) dmin = preMul[c];
    float scaleMul[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    if (dmin > 0.00001 && maximum > 0)
        for (int c = 0; c < 4; ++c) scaleMul[c] = float((double(preMul[c]) / dmin) * 65535.0 / double(maximum));
    for (int p = 0; p < 4; ++p) bayer->scale[p] = scaleMul[chan4[p]];

    // Linear camera RGB -> linear sRGB matrix (matching LibRaw::convert_to_rgb with output_color = 1).
    const float diagSum = std::fabs(rd.color.rgb_cam[0][0]) + std::fabs(rd.color.rgb_cam[1][1]) + std::fabs(rd.color.rgb_cam[2][2]);
    if (rd.ioparams.raw_color || diagSum < 1e-4f) {
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 4; ++j) bayer->camToSrgb[i][j] = i == j ? 1.0f : 0.0f;
    } else {
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) bayer->camToSrgb[i][j] = rd.color.rgb_cam[i][j];
            bayer->camToSrgb[i][3] = 0.0f;
        }
    }

    // The lens correction, the mosaic resampled (as the sensor has it: before the histogram counts it, and before it
    // is turned upright).
    ApplyLens(lens, out);

    // Histogram of every 2x2 quad, for LibRaw's 99th-percentile auto-brightness curve. LibRaw counts every pixel of
    // the developed image; a sparse grid of quads put the white point up to a third higher on some files (Leica D-LUX
    // Typ 109) and so the picture darker. Eight quads at a time in AVX2, the same operations in the same order as
    // RawNormalize and the scalar quad below (which takes the end of each row), so the counts match it exactly. Each
    // task counts into its own slot of one block, zeroed by the thread that fills it (a vector per task took longer to
    // allocate than to fill), taking eight quad rows at a time while any are left (a slower core takes fewer); the
    // slots are then added up in parallel, bin range by bin range.
    const auto histStart = std::chrono::steady_clock::now();
    constexpr size_t kHistBins = 3u * 8192u;
    const uint32_t quadRows = h / 2u, quadCols = w / 2u;
    const size_t bands = std::clamp<size_t>(quadRows / 32u, 1u, MaxThreads());
    ChunkQueue rows(quadRows, 8);
    std::unique_ptr<uint32_t[]> bandHist(new uint32_t[bands * kHistBins]);
    const uint64_t sampled = uint64_t(quadRows) * quadCols;
    const auto* rawPtr = reinterpret_cast<const uint16_t*>(out.pixels.data());
    int iR = 0, iB = 0, iG[2] = {0, 0}, gSeen = 0;  // phases of R, B and the two Gs (in phase order)
    for (int p = 0; p < 4; ++p) {
        if (rgb4[p] == 0) iR = p;
        else if (rgb4[p] == 2) iB = p;
        else iG[gSeen++] = p;
    }
    ParallelFor(bands, [&](size_t band) {
        uint32_t* local = bandHist.get() + band * kHistBins;
        std::memset(local, 0, kHistBins * sizeof(uint32_t));
        __m256 vBlack[4], vScale[4], vM[3][3];
        for (int p = 0; p < 4; ++p) {
            vBlack[p] = _mm256_set1_ps(bayer->black[p]);
            vScale[p] = _mm256_set1_ps(bayer->scale[p]);
        }
        for (int c = 0; c < 3; ++c)
            for (int j = 0; j < 3; ++j) vM[c][j] = _mm256_set1_ps(bayer->camToSrgb[c][j]);
        const __m256 zero = _mm256_setzero_ps(), top = _mm256_set1_ps(65535.0f), half = _mm256_set1_ps(0.5f);
        const __m256i low16 = _mm256_set1_epi32(0xFFFF), iZero = _mm256_setzero_si256(), iTop = _mm256_set1_epi32(65535);
        auto normalize8 = [&](__m256i v, int p) {  // RawNormalize on eight sites of phase p
            const __m256 d = _mm256_sub_ps(_mm256_cvtepi32_ps(v), vBlack[p]);
            const __m256 f = _mm256_round_ps(_mm256_mul_ps(d, vScale[p]), _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC);
            return _mm256_min_ps(_mm256_and_ps(_mm256_cmp_ps(d, zero, _CMP_GT_OQ), f), top);
        };
        alignas(32) int32_t bins[3][8];
        size_t q0, q1;
        while (rows.Take(q0, q1)) {
            for (size_t qy = q0; qy < q1; ++qy) {
                const uint16_t* r0 = rawPtr + qy * 2u * w;
                const uint16_t* r1 = r0 + w;
                uint32_t x = 0;
                for (; x + 16 <= w; x += 16) {
                    const __m256i a = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(r0 + x));
                    const __m256i b = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(r1 + x));
                    const __m256 n[4] = {normalize8(_mm256_and_si256(a, low16), 0), normalize8(_mm256_srli_epi32(a, 16), 1),
                                         normalize8(_mm256_and_si256(b, low16), 2), normalize8(_mm256_srli_epi32(b, 16), 3)};
                    const __m256 linR = n[iR], linG = _mm256_mul_ps(_mm256_add_ps(n[iG[0]], n[iG[1]]), half), linB = n[iB];
                    for (int c = 0; c < 3; ++c) {
                        const __m256 v = _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(vM[c][0], linR), _mm256_mul_ps(vM[c][1], linG)),
                                                       _mm256_mul_ps(vM[c][2], linB));
                        const __m256i k = _mm256_min_epi32(_mm256_max_epi32(_mm256_cvttps_epi32(v), iZero), iTop);
                        _mm256_store_si256(reinterpret_cast<__m256i*>(bins[c]), _mm256_srli_epi32(k, 3));
                    }
                    for (int i = 0; i < 8; ++i) {
                        ++local[size_t(bins[0][i])];
                        ++local[8192u + size_t(bins[1][i])];
                        ++local[16384u + size_t(bins[2][i])];
                    }
                }
                for (; x + 1 < w; x += 2) {
                    float chSum[3] = {0.0f, 0.0f, 0.0f};
                    chSum[rgb4[0]] += RawNormalize(r0[x], bayer->black[0], bayer->scale[0]);
                    chSum[rgb4[1]] += RawNormalize(r0[x + 1], bayer->black[1], bayer->scale[1]);
                    chSum[rgb4[2]] += RawNormalize(r1[x], bayer->black[2], bayer->scale[2]);
                    chSum[rgb4[3]] += RawNormalize(r1[x + 1], bayer->black[3], bayer->scale[3]);
                    const float linR = chSum[0], linG = chSum[1] * 0.5f, linB = chSum[2];
                    for (int c = 0; c < 3; ++c) {
                        const float v = bayer->camToSrgb[c][0] * linR + bayer->camToSrgb[c][1] * linG + bayer->camToSrgb[c][2] * linB;
                        const int k = std::clamp(int(v), 0, 65535);
                        ++local[size_t(c) * 8192u + size_t(k >> 3)];
                    }
                }
            }
        }
    });
    std::vector<uint32_t> hist(kHistBins);
    ParallelRange(kHistBins, 2048, [&](size_t b0, size_t b1) {
        for (size_t band = 0; band < bands; ++band) {
            const uint32_t* part = bandHist.get() + band * kHistBins;
            for (size_t b = b0; b < b1; ++b) hist[b] += part[b];
        }
    });
    const uint64_t perc = uint64_t(double(sampled) * LIBRAW_DEFAULT_AUTO_BRIGHTNESS_THRESHOLD);
    int tWhite = 0;
    for (int c = 0; c < 3; ++c) {
        uint64_t total = 0;
        int val = 0x2000;
        while (--val > 32) {
            if ((total += hist[size_t(c) * 8192u + size_t(val)]) > perc) break;
        }
        if (tWhite < val) tWhite = val;
    }
    if (LogEnabled())
        Log("raw: brightness histogram of %llu quads in %.1f ms, white point %d", static_cast<unsigned long long>(sampled),
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - histStart).count(), tWhite);
    if (tWhite <= 32) tWhite = 0x2000;
    bayer->tone = BuildLibRawSrgbCurve(tWhite << 3);
    // The camera's own colour and tone in place of LibRaw's (DecodeOptions::cameraColor).
    const bool matched = color && MatchCameraColor(*color, raw, lens, maximum, tWhite << 3, *bayer, out);

    // Apply camera orientation to the 1-channel mosaic and rotate RawBayer's pattern/black/scale with it.
    const int exifOrient = FlipToExif(rd.sizes.flip);
    out.storedTurn = exifOrient;
    if (exifOrient != 1) ApplyOrientation(out, exifOrient);

    out.format = RawFormatLabel(ext, raw);
    out.decoder = "LibRaw (GPU Bayer)";
    out.details = RawDetails(raw, 3);
    NoteLens(lens, out);
    if (matched) out.details += std::string(out.details.empty() ? "" : ", ") + "colour matched to the camera's picture";
    return true;
}

// The base X-Trans layout. Every X-Trans sensor so far has it at some phase (or transposed), and the steps on the GPU
// rely on where its colours lie (which sites around a red or blue one are green, which of its own colour).
bool IsXTransLayout(const char (&xt)[6][6])
{
    static const uint8_t base[6][6] = {{1, 1, 0, 1, 1, 2}, {1, 1, 2, 1, 1, 0}, {2, 0, 1, 0, 2, 1},
                                       {1, 1, 2, 1, 1, 0}, {1, 1, 0, 1, 1, 2}, {0, 2, 1, 2, 0, 1}};
    for (int t = 0; t < 2; ++t)
        for (int dy = 0; dy < 6; ++dy)
            for (int dx = 0; dx < 6; ++dx) {
                bool same = true;
                for (int r = 0; r < 6 && same; ++r)
                    for (int c = 0; c < 6 && same; ++c)
                        same = xt[r][c] == (t ? base[(c + dx) % 6][(r + dy) % 6] : base[(r + dy) % 6][(c + dx) % 6]);
                if (same) return true;
            }
    return false;
}

// A Fujifilm X-Trans file developed on the GPU (codec/xtrans_gpu.cpp) as LibRaw develops it with Deneb's settings:
// what dcraw_process works out first (adjust_bl, copy_bayer, adjust_maximum, scale_colors) and the colour
// (convert_to_rgb) here, the demosaic (one pass of Markesteijn's) on the GPU, then LibRaw's tone curve (its
// auto-brightness from every pixel) and the camera's orientation here; with color, the colour and tone fitted to the
// camera's picture in place of LibRaw's (DecodeOptions::cameraColor). 1: done; 0: not for this path (LibRaw develops
// the file); -1: cancelled.
int TryDevelopXTrans(libraw_data_t* raw, const std::wstring& ext, const std::atomic<bool>* cancel, Image& out,
                     std::string& err, LensStep& lens, ColorStep* color)
{
    const libraw_rawdata_t& rd = raw->rawdata;
    const libraw_output_params_t& o = raw->params;
    if (rd.iparams.filters != 9 || rd.iparams.colors != 3 || rd.iparams.is_foveon) return 0;
    if (!rd.raw_image || rd.color3_image || rd.color4_image || rd.float_image || rd.float3_image || rd.float4_image)
        return 0;
    if (rd.ioparams.fuji_width || rd.ioparams.zero_is_bad || rd.ph1_cblack || rd.ph1_rblack) return 0;
    if (rd.sizes.pixel_aspect < 0.995 || rd.sizes.pixel_aspect > 1.005) return 0;
    // Deneb's settings (DecodeRaw); with any other, LibRaw.
    if (o.user_black >= 0 || o.user_sat > 0 || o.user_mul[0] != 0.0f || o.use_auto_wb || !o.use_camera_wb ||
        o.highlight || o.half_size || o.four_color_rgb || o.threshold > 0.0f || o.med_passes > 0 || o.green_matching ||
        o.exp_correc > 0 || o.bad_pixels || o.dark_frame || o.camera_profile || o.output_color != 1 ||
        o.no_interpolation || o.no_auto_scale || o.aber[0] != 1.0 || o.aber[2] != 1.0 || o.bright <= 0.0f ||
        o.gamm[0] != 1.0 / 2.4 || o.gamm[1] != 12.92 || (~o.cropbox[2] && ~o.cropbox[3]))
        return 0;
    for (int i = 0; i < 4; ++i)
        if (o.user_cblack[i] > -1000000) return 0;
    const uint32_t w = rd.sizes.width, h = rd.sizes.height;
    const uint32_t top = rd.sizes.top_margin, left = rd.sizes.left_margin;
    const uint32_t pitchU16 = rd.sizes.raw_pitch / 2u;
    if (w < 64 || h < 64 || w > 16384 || h > 16384 || rd.sizes.raw_pitch == 0 || (rd.sizes.raw_pitch & 1u) != 0)
        return 0;
    if (top + h > rd.sizes.raw_height || left + w > rd.sizes.raw_width || left + w > pitchU16) return 0;
    if (!IsXTransLayout(rd.iparams.xtrans)) return 0;

    const double t0 = NowMs();
    XTransJob job;
    job.width = w;
    job.height = h;
    job.rawRows = rd.raw_image + size_t(top) * pitchU16;
    job.rawPitch = rd.sizes.raw_pitch;
    job.rawLeft = left;
    job.cancel = cancel;
    for (int r = 0; r < 6; ++r)
        for (int c = 0; c < 6; ++c) job.cfa[r][c] = uint8_t(rd.iparams.xtrans[r][c]);
    auto fcol = [&](int row, int col) { return int(rd.iparams.xtrans[(row + 6) % 6][(col + 6) % 6]); };

    // The hexagon of greens around each site (LibRaw's allhex) and the solitary green, as xtrans_interpolate maps them.
    static const short orth[12] = {1, 0, 0, 1, -1, 0, 0, -1, 1, 0, 0, 1};
    static const short patt[2][16] = {{0, 1, 0, -1, 2, 0, -1, 0, 1, 1, 1, -1, 0, 0, 0, 0},
                                      {0, 1, 0, -2, 1, 0, -2, 0, 1, 1, -2, -2, 1, -1, -1, 1}};
    bool hexSet[3][3][8] = {};
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
            for (int ng = 0, d = 0; d < 10; d += 2) {
                const int g = fcol(row, col) == 1 ? 1 : 0;
                if (fcol(row + orth[d], col + orth[d + 2]) == 1) ng = 0;
                else ++ng;
                if (ng == 4) {
                    job.sgRow = row;
                    job.sgCol = col;
                }
                if (ng == g + 1)
                    for (int c = 0; c < 8; ++c) {
                        const int v = orth[d] * patt[g][c * 2] + orth[d + 1] * patt[g][c * 2 + 1];
                        const int hh = orth[d + 2] * patt[g][c * 2] + orth[d + 3] * patt[g][c * 2 + 1];
                        const int k = c ^ (g * 2 & d);
                        job.hex[row][col][k][0] = int8_t(hh);
                        job.hex[row][col][k][1] = int8_t(v);
                        hexSet[row][col][k] = true;
                    }
            }
    for (const auto& a : hexSet)
        for (const auto& b : a)
            for (bool set : b)
                if (!set) return 0;

    // Black: LibRaw's adjust_bl; copy_bayer then takes off each colour's, scale_colors the pattern's that is left.
    unsigned cblack[LIBRAW_CBLACK_SIZE];
    std::memcpy(cblack, rd.color.cblack, sizeof cblack);
    unsigned black = rd.color.black;
    if (cblack[4] == 1 && cblack[5] == 1) {  // ("Fuji RAF dng")
        for (int c = 0; c < 4; ++c) cblack[c] += cblack[6];
        cblack[4] = cblack[5] = 0;
    }
    int least = int(cblack[3]);
    for (int c = 0; c < 3; ++c)
        if (least > int(cblack[c])) least = int(cblack[c]);
    for (int c = 0; c < 4; ++c) cblack[c] -= unsigned(least);
    black += unsigned(least);
    if (cblack[4] && cblack[5]) {
        const unsigned n = cblack[4] * cblack[5];
        if (n > LIBRAW_CBLACK_SIZE - 6) return 0;
        least = int(cblack[6]);
        for (unsigned i = 1; i < n; ++i)
            if (least > int(cblack[6 + i])) least = int(cblack[6 + i]);
        int nonzero = 0;
        for (unsigned i = 0; i < n; ++i)
            if ((cblack[6 + i] -= unsigned(least)) != 0) ++nonzero;
        black += unsigned(least);
        if (!nonzero) cblack[4] = cblack[5] = 0;
    }
    for (int c = 0; c < 4; ++c) cblack[c] += black;
    job.hasPattern = cblack[4] && cblack[5];
    if (job.hasPattern && (6 % cblack[4] || 6 % cblack[5])) return 0;  // a pattern that does not repeat every 6 sites
    for (int r = 0; r < 6; ++r)
        for (int c = 0; c < 6; ++c) {
            job.black[r][c] = uint16_t(cblack[job.cfa[r][c]]);
            if (job.hasPattern) job.pattern[r][c] = int32_t(cblack[6 + (r % cblack[4]) * cblack[5] + c % cblack[5]]);
        }

    // The white level less the black (raw2image_ex), or the brightest value when it is a little below (adjust_maximum).
    if (rd.color.maximum <= black) return 0;
    unsigned maximum = rd.color.maximum - black;
    std::atomic<uint32_t> dataMax{0};
    ParallelRange(h, 64, [&](size_t y0, size_t y1) {
        uint32_t m = 0;
        for (size_t y = y0; y < y1; ++y) {
            const uint16_t* s = job.rawRows + y * pitchU16 + left;
            const uint16_t* b = job.black[y % 6];
            uint32_t x = 0;
            for (; x + 6 <= w; x += 6)
                for (uint32_t k = 0; k < 6; ++k)
                    if (s[x + k] > b[k] && uint32_t(s[x + k] - b[k]) > m) m = s[x + k] - b[k];
            for (; x < w; ++x)
                if (s[x] > b[x % 6] && uint32_t(s[x] - b[x % 6]) > m) m = s[x] - b[x % 6];
        }
        uint32_t cur = dataMax.load(std::memory_order_relaxed);
        while (m > cur && !dataMax.compare_exchange_weak(cur, m, std::memory_order_relaxed)) {}
    });
    const uint16_t dmax = uint16_t(dataMax.load());
    if (!dmax) return 0;  // (LibRaw takes the black off again)
    const unsigned whiteLevel = maximum;
    libraw_decoder_info_t di{};
    libraw_get_decoder_info(raw, &di);
    if (!(di.decoder_flags & LIBRAW_DECODER_FIXEDMAXC) && o.adjust_maximum_thr >= 0.00001f) {
        const float thr = o.adjust_maximum_thr > 0.99999f ? LIBRAW_DEFAULT_ADJUST_MAXIMUM_THRESHOLD : o.adjust_maximum_thr;
        if (dmax < maximum && float(dmax) > float(maximum) * thr) maximum = dmax;
    }

    // White balance (scale_colors with the camera's): the 8x8 white table read with Bayer colours as LibRaw does
    // (filters 9 has no fourth), so in practice the camera's multipliers.
    if (!(rd.color.cam_mul[0] > 0.00001f)) return 0;  // none in the file: LibRaw's grey-box average
    float preMul[4] = {rd.color.pre_mul[0], rd.color.pre_mul[1], rd.color.pre_mul[2], rd.color.pre_mul[3]};
    {
        unsigned sum[8] = {};
        for (int row = 0; row < 8; ++row)
            for (int col = 0; col < 8; ++col) {
                const int c = LibRawFc(rd.iparams.filters, row, col);
                const int val = int(rd.color.white[row][col]);  // (cblack is 0 by then)
                if (val > 0) sum[c] += unsigned(val);
                ++sum[c + 4];
            }
        if (rd.color.as_shot_wb_applied) {
            preMul[0] = preMul[1] = preMul[2] = preMul[3] = 1.0f;
        } else if (sum[0] && sum[1] && sum[2] && sum[3]) {
            for (int c = 0; c < 4; ++c) preMul[c] = float(sum[c + 4]) / float(sum[c]);
        } else if (rd.color.cam_mul[0] > 0.00001f && rd.color.cam_mul[2] > 0.00001f) {
            for (int c = 0; c < 4; ++c) preMul[c] = rd.color.cam_mul[c];
        }
    }
    if (preMul[1] == 0.0f) preMul[1] = 1.0f;
    if (preMul[3] == 0.0f) preMul[3] = preMul[1];
    double dmin = std::numeric_limits<double>::max();
    for (int c = 0; c < 4; ++c)
        if (dmin > preMul[c]) dmin = preMul[c];
    for (int c = 0; c < 4; ++c)
        job.scale[c] = dmin > 0.00001 && maximum > 0 ? preMul[c] / float(dmin) * 65535.f / float(maximum) : 1.0f;

    // Colour: camera RGB -> linear sRGB (convert_to_rgb's out_cam), and -> XYZ for the demosaic's CIELab (cielab).
    static const double xyzRgb[3][3] = {{0.4124564, 0.3575761, 0.1804375},
                                        {0.2126729, 0.7151522, 0.0721750},
                                        {0.0193339, 0.1191920, 0.9503041}};
    static const float d65[3] = {0.95047f, 1.0f, 1.08883f};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            job.rgbCam[i][j] = rd.ioparams.raw_color ? (i == j ? 1.0f : 0.0f) : rd.color.rgb_cam[i][j];
            float acc = 0.0f;
            for (int k = 0; k < 3; ++k) acc += float(xyzRgb[i][k] * rd.color.rgb_cam[k][j] / d65[i]);
            job.xyzCam[i][j] = acc;
        }

    // The lens correction in the develop, on the GPU: the developed picture then never comes back to be uploaded again.
    if (lens.gpu && !lens.done && !lens.warp.Empty() && job.width == lens.width && job.height == lens.height)
        job.lens = &lens.warp;

    const double t1 = NowMs();
    bool lensDone = false;
    if (!DevelopXTransGpu(job, out, err, &lensDone)) {
        if (err == "cancelled") return -1;
        Log("raw: X-Trans not developed on the GPU: %s", err.c_str());
        err.clear();
        out = Image();
        return 0;
    }
    lens.done = lens.done || lensDone;
    ApplyLens(lens, out);  // linear, the sensor's way up (when the develop did not)
    const double t2 = NowMs();

    // LibRaw's auto-brightness: the white point below which 99% of every pixel's values of each colour lie. Each task
    // counts into a histogram of its own, 16 rows at a time while any are left (ChunkQueue: a slower core takes fewer).
    constexpr size_t kBins = 3u * 8192u;
    const size_t bands = std::clamp<size_t>(h / 32u, 1u, MaxThreads());
    ChunkQueue rows(h, 16);
    std::unique_ptr<uint32_t[]> bandHist(new uint32_t[bands * kBins]);
    ParallelFor(bands, [&](size_t band) {
        uint32_t* local = bandHist.get() + band * kBins;
        std::memset(local, 0, kBins * sizeof(uint32_t));
        size_t y0, y1;
        while (rows.Take(y0, y1)) {
            for (size_t y = y0; y < y1; ++y) {
                const auto* px = reinterpret_cast<const uint16_t*>(out.Row(uint32_t(y)));
                for (uint32_t x = 0; x < w; ++x, px += 4) {
                    ++local[px[0] >> 3];
                    ++local[8192u + (px[1] >> 3)];
                    ++local[16384u + (px[2] >> 3)];
                }
            }
        }
    });
    std::vector<uint32_t> hist(kBins);
    ParallelRange(kBins, 2048, [&](size_t b0, size_t b1) {
        for (size_t band = 0; band < bands; ++band) {
            const uint32_t* part = bandHist.get() + band * kBins;
            for (size_t b = b0; b < b1; ++b) hist[b] += part[b];
        }
    });
    const int perc = int(float(int(w) * int(h)) * o.auto_bright_thr);
    int tWhite = 0x2000;
    if (!((o.highlight & ~2) || o.no_auto_bright)) {
        tWhite = 0;
        for (int c = 0; c < 3; ++c) {
            int total = 0, val = 0x2000;
            while (--val > 32)
                if ((total += int(hist[size_t(c) * 8192u + size_t(val)])) > perc) break;
            if (tWhite < val) tWhite = val;
        }
    }
    const int limit = int(float(tWhite << 3) / o.bright);

    // The camera's colour: the developed pixels (linear sRGB) against its picture; a pixel whose camera RGB reached the
    // white that scale_colors clips at is not compared.
    CameraColor fit;
    bool matched = false;
    if (color) {
        float camOf[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};  // linear sRGB -> camera RGB (job.rgbCam inverted)
        const float(&m)[3][3] = job.rgbCam;
        const float det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                          m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
        if (std::fabs(det) > 1e-6f)
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) {
                    const int a0 = (j + 1) % 3, a1 = (j + 2) % 3, b0 = (i + 1) % 3, b1 = (i + 2) % 3;
                    camOf[i][j] = (m[a0][b0] * m[a1][b1] - m[a0][b1] * m[a1][b0]) / det;
                }
        constexpr float kClip = 0.97f * 65535.0f;
        auto area = [&](int x0, int x1, int y0, int y1, double rgb[3]) {
            double sum[3] = {};
            for (int y = y0; y < y1; ++y) {
                const auto* px = reinterpret_cast<const uint16_t*>(out.Row(uint32_t(y))) + size_t(x0) * 4;
                for (int x = x0; x < x1; ++x, px += 4) {
                    const float r = px[0], g = px[1], b = px[2];
                    if (std::max({r, g, b}) >= kClip) return false;
                    for (int c = 0; c < 3; ++c)
                        if (camOf[c][0] * r + camOf[c][1] * g + camOf[c][2] * b >= kClip) return false;
                    sum[0] += r;
                    sum[1] += g;
                    sum[2] += b;
                }
            }
            const double n = double(x1 - x0) * double(y1 - y0);
            for (int c = 0; c < 3; ++c) rgb[c] = sum[c] / n;
            return true;
        };
        matched = FitToCameraPicture(*color, raw, lens, w, h, limit, area, fit);
    }
    const auto tone = matched ? fit.tone : BuildLibRawSrgbCurve(limit);
    const uint16_t* lut = tone->data();
    ParallelRange(h, 32, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            auto* px = reinterpret_cast<uint16_t*>(out.Row(uint32_t(y)));
            if (!matched) {
                for (uint32_t x = 0; x < w; ++x, px += 4) {
                    px[0] = lut[px[0]];
                    px[1] = lut[px[1]];
                    px[2] = lut[px[2]];
                }
                continue;
            }
            const float(&m)[3][3] = fit.m;
            for (uint32_t x = 0; x < w; ++x, px += 4) {
                const float r = px[0], g = px[1], b = px[2];
                for (int c = 0; c < 3; ++c)
                    px[c] = lut[size_t(std::clamp(m[c][0] * r + m[c][1] * g + m[c][2] * b + 0.5f, 0.0f, 65535.0f))];
            }
        }
    });
    const int exifOrient = FlipToExif(rd.sizes.flip);
    out.storedTurn = exifOrient;
    if (exifOrient != 1) ApplyOrientation(out, exifOrient);
    if (LogEnabled())
        Log("raw: X-Trans: %.0f ms to the GPU, %.0f ms there, %.0f ms tone and orientation (white point %d; black %u%s, "
            "maximum %u%s)", t1 - t0, t2 - t1, NowMs() - t2, tWhite, black, job.hasPattern ? " and a 6x6 pattern" : "",
            maximum, maximum != whiteLevel ? " (the brightest value)" : "");

    out.color.primaries = ColorInfo::kBT709;  // (as DevelopRaw)
    out.color.transfer = ColorInfo::kSrgb;
    out.color.fullRange = true;
    out.format = RawFormatLabel(ext, raw);
    out.decoder = "LibRaw (GPU X-Trans)";
    out.details = RawDetails(raw, 3);
    NoteLens(lens, out);
    if (matched) out.details += std::string(out.details.empty() ? "" : ", ") + "colour matched to the camera's picture";
    return 1;
}

bool SupportedThumbFormat(enum LibRaw_internal_thumbnail_formats f)
{
    switch (f) {
    case LIBRAW_INTERNAL_THUMBNAIL_JPEG:
    case LIBRAW_INTERNAL_THUMBNAIL_JPEGXL:
    case LIBRAW_INTERNAL_THUMBNAIL_PPM:
    case LIBRAW_INTERNAL_THUMBNAIL_PPM16:
    case LIBRAW_INTERNAL_THUMBNAIL_KODAK_RGB:
    case LIBRAW_INTERNAL_THUMBNAIL_KODAK_YCBCR:
    case LIBRAW_INTERNAL_THUMBNAIL_DNG_YCBCR:
        return true;
    default:
        return false;
    }
}

// Newer Panasonic cameras (S5 II, G9 II, S9, GH7) keep their full-size JPEG in IFD0 tag 0x0127 (JpgFromRaw2), beside
// the 1920-wide one of tag 0x002e; LibRaw 0.22 lists only the second. Adds the first to raw's list, as LibRaw lists
// an image it finds, so that CameraPictureIndex makes it the RAW's second page as it does Sony's or Canon's. For
// DecodeRaw only: the preview and the thumbnails keep the small one, which decodes in a fraction of the time.
void ListPanasonicPicture(libraw_data_t* raw, const uint8_t* data, size_t size)
{
    if (size < 8 || std::memcmp(data, "IIU\0", 4)) return;  // a Panasonic RW2 / RWL: TIFF, little-endian, magic 0x55
    const auto le16 = [data](size_t p) { return uint32_t(data[p]) | uint32_t(data[p + 1]) << 8; };
    const auto le32 = [&](size_t p) { return le16(p) | le16(p + 2) << 16; };
    const auto be16 = [data](size_t p) { return uint32_t(data[p]) << 8 | data[p + 1]; };
    const size_t ifd = le32(4);
    if (ifd > size - 2) return;
    const size_t entries = le16(ifd);
    for (size_t e = ifd + 2; e + 12 <= size && e < ifd + 2 + 12 * entries; e += 12) {
        if (le16(e) != 0x0127 || le16(e + 2) != 7) continue;  // UNDEFINED bytes
        const size_t len = le32(e + 4), off = le32(e + 8);
        if (len < 64 || off >= size || len > size - off || data[off] != 0xFF || data[off + 1] != 0xD8) return;
        uint32_t w = 0, h = 0;
        for (size_t p = off + 2; p + 9 < off + len && data[p] == 0xFF;) {
            const uint8_t m = data[p + 1];
            if (m == 0xFF) { ++p; continue; }  // fill byte
            if (m == 0x01 || (m >= 0xD0 && m <= 0xD8)) { p += 2; continue; }
            if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {  // SOFn: P, Y, X
                h = be16(p + 5);
                w = be16(p + 7);
                break;
            }
            if (m == 0xDA || m == 0xD9) break;
            p += 2 + be16(p + 2);
        }
        libraw_thumbnail_list_t& list = raw->thumbs_list;
        if (!w || !h || list.thumbcount < 0 || list.thumbcount >= LIBRAW_THUMBNAIL_MAXCOUNT) return;
        for (int i = 0; i < list.thumbcount; ++i)
            if (list.thumblist[i].toffset == INT64(off)) return;  // listed already
        libraw_thumbnail_item_t& t = list.thumblist[list.thumbcount++];
        t = {};
        t.tformat = LIBRAW_INTERNAL_THUMBNAIL_JPEG;
        t.twidth = uint16_t(w);
        t.theight = uint16_t(h);
        t.tflip = 0xFFFF;  // (none of its own: the JPEG's EXIF, or the RAW's, as for the others)
        t.tlength = unsigned(len);
        t.tmisc = 8 | (3 << 5);  // 8 bits, 3 samples
        t.toffset = INT64(off);
        return;
    }
}

int PickBestThumbIndex(const libraw_data_t* raw)
{
    const int n = std::min<int>(raw->thumbs_list.thumbcount, LIBRAW_THUMBNAIL_MAXCOUNT);
    int best = -1;
    uint64_t bestScore = 0;
    for (int i = 0; i < n; ++i) {
        const libraw_thumbnail_item_t& item = raw->thumbs_list.thumblist[i];
        if (!SupportedThumbFormat(item.tformat) || item.tlength < 64) continue;
        const uint64_t area = uint64_t(item.twidth) * item.theight;
        const uint64_t score = area ? (area << 20) + item.tlength : item.tlength;
        if (best < 0 || score > bestScore) {
            best = i;
            bestScore = score;
        }
    }
    return best;
}

// The camera's own picture in the file, the RAW's second page: the largest embedded image when it is at least half
// the RAW's size each way (a full-size JPEG in Sony's ARW, Canon's CR2, Nikon's NEF, a newer Panasonic's RW2; a
// smaller one in Fujifilm's RAF), whose picture style, lens corrections and crop the camera made (or a converter: a
// DNG's). A smaller one (a 1616 x 1080 preview) is no page: it stands in while the RAW develops (DecodeRawPreview)
// and makes the thumbnails. Its thumbs_list index, or -1.
int CameraPictureIndex(const libraw_data_t* raw)
{
    const int best = PickBestThumbIndex(raw);
    if (best < 0) return -1;
    const libraw_thumbnail_item_t& t = raw->thumbs_list.thumblist[best];
    const uint64_t rawArea = uint64_t(raw->sizes.width) * raw->sizes.height;
    return rawArea && uint64_t(t.twidth) * t.theight * 4 >= rawArea ? best : -1;
}

// Extracts and decodes the largest embedded thumbnail from an already-opened LibRaw handle.
bool UnpackAndDecodeThumb(libraw_data_t* raw, Image& out, bool& needsFlipCheck, std::string& err)
{
    needsFlipCheck = false;
    const int best = PickBestThumbIndex(raw);
    int rc = best >= 0 ? libraw_unpack_thumb_ex(raw, best) : libraw_unpack_thumb(raw);
    if (rc != LIBRAW_SUCCESS && best >= 0) rc = libraw_unpack_thumb(raw);
    if (rc != LIBRAW_SUCCESS) {
        err = std::string("RAW thumbnail: ") + libraw_strerror(rc);
        return false;
    }
    const int thumbFlip = (best >= 0 && best < LIBRAW_THUMBNAIL_MAXCOUNT && raw->thumbs_list.thumblist[best].tflip != 0xFFFF)
                              ? int(raw->thumbs_list.thumblist[best].tflip)
                              : raw->sizes.flip;

    if (raw->thumbnail.tformat == LIBRAW_THUMBNAIL_BITMAP16) {
        const uint32_t colors = raw->thumbnail.tcolors > 0 && raw->thumbnail.tcolors <= 4 ? uint32_t(raw->thumbnail.tcolors) : 3u;
        if (!CopyBitmap(reinterpret_cast<const uint8_t*>(raw->thumbnail.thumb), raw->thumbnail.tlength,
                        raw->thumbnail.twidth, raw->thumbnail.theight, colors, 16, out, err))
            return false;
        if (thumbFlip) ApplyOrientation(out, FlipToExif(thumbFlip));
        return true;
    }

    int ec = 0;
    MemGuard mem{libraw_dcraw_make_mem_thumb(raw, &ec)};
    if (!mem.p) {
        err = std::string("RAW thumbnail: ") + libraw_strerror(ec);
        return false;
    }
    bool ok = false;
    switch (mem.p->type) {
    case LIBRAW_IMAGE_JPEG:
        // dcraw_make_mem_thumb adds an EXIF header with sizes.flip if the JPEG lacked one; DecodeJpeg applies it.
        ok = DecodeJpeg(mem.p->data, mem.p->data_size, out, err);
        needsFlipCheck = true;
        break;
    case LIBRAW_IMAGE_JPEGXL:
        ok = DecodeJxl(mem.p->data, mem.p->data_size, out, err);
        needsFlipCheck = true;
        break;
    case LIBRAW_IMAGE_H265:
        ok = DecodeHeif(mem.p->data, mem.p->data_size, out, err);
        needsFlipCheck = true;
        break;
    case LIBRAW_IMAGE_BITMAP:
        ok = CopyBitmap(mem.p->data, mem.p->data_size, mem.p->width, mem.p->height,
                        mem.p->colors ? mem.p->colors : 3u, mem.p->bits ? mem.p->bits : 8u, out, err);
        if (ok && thumbFlip) ApplyOrientation(out, FlipToExif(thumbFlip));
        break;
    default:
        err = "RAW thumbnail: unsupported format";
        return false;
    }
    return ok;
}

bool DevelopRaw(libraw_data_t* raw, bool fastThumb, bool alreadyUnpacked, const std::wstring& ext, Image& out, std::string& err,
                LensStep* lens = nullptr)
{
    raw->params.output_bps = fastThumb ? 8 : 16;
    raw->params.output_color = 1;           // sRGB
    raw->params.gamm[0] = 1.0 / 2.4;        // exact sRGB transfer curve
    raw->params.gamm[1] = 12.92;
    raw->params.use_camera_wb = 1;
    raw->params.use_camera_matrix = 1;
    // Fast linear for fallback thumbs, AHD for a non-Bayer full view; X-Trans one pass of Markesteijn's demosaic
    // (darktable's default), not three: on one thread a 40 MP X-T5 file opened in 41.5 s with three, 19.8 s with
    // one, and the picture differs little (a mean of 0.16 in 8 bits at 200%).
    raw->params.user_qual = fastThumb ? 0 : raw->idata.filters == 9 ? 2 : 3;  // 2: LibRaw's X-Trans 1 pass (1 is VNG)
    raw->params.half_size = fastThumb ? 1 : 0;
    raw->params.user_flip = -1;             // apply camera orientation automatically
    // With a lens correction to make, the picture the sensor's way up: corrected, then turned as LibRaw would.
    const bool lensFirst = lens && !lens->warp.Empty() && !fastThumb;
    const int flip = raw->sizes.flip;
    if (lensFirst) raw->params.user_flip = 0;

    int rc = alreadyUnpacked ? LIBRAW_SUCCESS : libraw_unpack(raw);
    if (rc == LIBRAW_SUCCESS) rc = libraw_dcraw_process(raw);
    if (rc != LIBRAW_SUCCESS) {
        err = rc == LIBRAW_CANCELLED_BY_CALLBACK ? "cancelled" : std::string("LibRaw: ") + libraw_strerror(rc);
        return false;
    }
    int ec = 0;
    MemGuard mem{libraw_dcraw_make_mem_image(raw, &ec)};
    if (!mem.p) {
        err = std::string("LibRaw: ") + libraw_strerror(ec);
        return false;
    }
    if (mem.p->type != LIBRAW_IMAGE_BITMAP) {
        err = "LibRaw: unexpected output image type";
        return false;
    }
    if (!CopyBitmap(mem.p->data, mem.p->data_size, mem.p->width, mem.p->height, mem.p->colors, mem.p->bits, out, err))
        return false;
    if (lensFirst) {
        if (out.type == PixelType::U16 && out.channels == 4) ApplyLens(*lens, out);
        const int exifOrient = FlipToExif(flip);
        if (exifOrient != 1) ApplyOrientation(out, exifOrient);
    }

    // Tag as sRGB so RefineBitDepth keeps 16-bit precision even on dark/low-key RAW shots,
    // while keeping ColorInfo::Managed() == false (direct display with zero shader overhead).
    out.storedTurn = FlipToExif(flip);
    out.color.primaries = ColorInfo::kBT709;
    out.color.transfer = ColorInfo::kSrgb;
    out.color.fullRange = true;
    out.format = RawFormatLabel(ext, raw);
    out.decoder = fastThumb ? "LibRaw (half-size)" : "LibRaw";
    out.details = RawDetails(raw, out.srcChannels);
    if (lens) NoteLens(*lens, out);
    return true;
}

} // namespace

const uint16_t* RawToneTable(const RawBayer& b)
{
    if (b.tone && b.tone->size() >= 65536) return b.tone->data();
    // The file gave no curve: plain sRGB gamma (linear 16-bit -> sRGB 16-bit), built once.
    static const std::vector<uint16_t> srgb = [] {
        std::vector<uint16_t> lut(65536);
        for (uint32_t i = 0; i < 65536; ++i) {
            const float v = LinearToSrgb(float(i) * (1.0f / 65535.0f));
            lut[i] = uint16_t(std::clamp(int(v * 65535.0f + 0.5f), 0, 65535));
        }
        return lut;
    }();
    return srgb.data();
}

void DemosaicRawPixel(const Image& img, uint32_t x, uint32_t y, uint16_t rgb[3])
{
    rgb[0] = rgb[1] = rgb[2] = 0;
    if (!img.IsRawBayer() || img.pixels.empty() || x >= img.width || y >= img.height) return;
    const RawBayer& b = *img.raw;
    const uint32_t phase = ((y & 1u) << 1) | (x & 1u);
    const int c0 = b.ColorOf(phase);
    const int cx = b.ColorOf(phase ^ 1u);
    RawRgbF lin{};
    const auto* base = reinterpret_cast<const uint16_t*>(img.pixels.data());
    if (x >= kRawInner && y >= kRawInner && x + kRawInner < img.width && y + kRawInner < img.height) {
        CpuRawInnerTaps taps;
        taps.center = base + size_t(y) * img.width + x;
        taps.stride = ptrdiff_t(img.width);
        for (uint32_t k = 0; k < 4; ++k) {
            taps.black[k] = b.black[phase ^ k];
            taps.scale[k] = b.scale[phase ^ k];
        }
        RawDemosaicInner(taps, c0, cx, lin);
    } else {
        CpuRawTaps taps{base, img.width, int(img.width), int(img.height), int(x), int(y), &b};
        RawDemosaicMirror(taps, c0, cx, lin);
    }
    RawToneCpu(b, lin, rgb);
}

ImagePtr DevelopRawImage(const Image& src, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (!src.IsRawBayer() || src.pixels.empty()) return nullptr;
    x = std::min(x, src.width);
    y = std::min(y, src.height);
    if (!w) w = src.width - x;
    if (!h) h = src.height - y;
    w = std::min(w, src.width - x);
    h = std::min(h, src.height - y);

    auto out = std::make_shared<Image>();
    out->Allocate(w, h, 3, PixelType::U16, 16);
    out->color = src.color;
    out->format = src.format;
    out->details = src.details;
    out->decoder = src.decoder;
    out->fileBytes = src.fileBytes;
    out->readMs = src.readMs;
    out->inflateMs = src.inflateMs;
    out->decodeMs = src.decodeMs;
    out->isPreview = src.isPreview;
    out->scale = src.scale;
    out->fullWidth = src.fullWidth;
    out->fullHeight = src.fullHeight;
    out->page = src.page;
    out->pageCount = src.pageCount;
    out->alphaOnBackground = src.alphaOnBackground;
    if (!w || !h) return out;

    const RawBayer& b = *src.raw;
    const auto* base = reinterpret_cast<const uint16_t*>(src.pixels.data());
    const uint32_t sw = src.width, sh = src.height;
    int col0[4], colX[4];
    float pBlack[4][4], pScale[4][4];
    for (uint32_t p = 0; p < 4; ++p) {
        col0[p] = b.ColorOf(p);
        colX[p] = b.ColorOf(p ^ 1u);
        for (uint32_t k = 0; k < 4; ++k) {
            pBlack[p][k] = b.black[p ^ k];
            pScale[p][k] = b.scale[p ^ k];
        }
    }

    ParallelRange(h, 16, [&](size_t r0, size_t r1) {
        for (size_t r = r0; r < r1; ++r) {
            const uint32_t sy = y + uint32_t(r);
            auto* dst = reinterpret_cast<uint16_t*>(out->Row(uint32_t(r)));
            const bool innerY = sy >= kRawInner && sy + kRawInner < sh;
            for (uint32_t c = 0; c < w; ++c) {
                const uint32_t sx = x + c;
                const uint32_t phase = ((sy & 1u) << 1) | (sx & 1u);
                RawRgbF lin{};
                if (innerY && sx >= kRawInner && sx + kRawInner < sw) {
                    CpuRawInnerTaps taps;
                    taps.center = base + size_t(sy) * sw + sx;
                    taps.stride = ptrdiff_t(sw);
                    std::memcpy(taps.black, pBlack[phase], sizeof(taps.black));
                    std::memcpy(taps.scale, pScale[phase], sizeof(taps.scale));
                    RawDemosaicInner(taps, col0[phase], colX[phase], lin);
                } else {
                    CpuRawTaps taps{base, sw, int(sw), int(sh), int(sx), int(sy), &b};
                    RawDemosaicMirror(taps, col0[phase], colX[phase], lin);
                }
                uint16_t* px = dst + size_t(c) * 4;
                RawToneCpu(b, lin, px);
                px[3] = 65535u;
            }
        }
    });
    return out;
}

void DevelopRawQuads(const Image& src, uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh, uint16_t* dst, size_t dstRowU16s)
{
    if (!src.IsRawBayer() || src.pixels.empty() || !sw || !sh || !dst) return;
    const RawBayer& b = *src.raw;
    const auto* base = reinterpret_cast<const uint16_t*>(src.pixels.data());
    const int W = int(src.width), H = int(src.height);
    const uint32_t dw = (sw + 1) / 2, dh = (sh + 1) / 2;
    const int col[4] = {b.ColorOf(0), b.ColorOf(1), b.ColorOf(2), b.ColorOf(3)};
    const auto runRows = [&](size_t oy0, size_t oy1) {
        for (size_t oy = oy0; oy < oy1; ++oy) {
            const int py = int(sy + uint32_t(oy) * 2u);
            const int y0 = MirrorBayerIndex(py, H), y1 = MirrorBayerIndex(py + 1, H);
            const uint16_t* row0 = base + size_t(y0) * src.width;
            const uint16_t* row1 = base + size_t(y1) * src.width;
            uint16_t* out = dst + oy * dstRowU16s;
            for (uint32_t ox = 0; ox < dw; ++ox) {
                const int px = int(sx + ox * 2u);
                const int x0 = MirrorBayerIndex(px, W), x1 = MirrorBayerIndex(px + 1, W);
                float sum[3] = {0.0f, 0.0f, 0.0f};
                sum[col[0]] += RawNormalize(row0[x0], b.black[0], b.scale[0]);
                sum[col[1]] += RawNormalize(row0[x1], b.black[1], b.scale[1]);
                sum[col[2]] += RawNormalize(row1[x0], b.black[2], b.scale[2]);
                sum[col[3]] += RawNormalize(row1[x1], b.black[3], b.scale[3]);
                const RawRgbF lin{sum[0], sum[1] * 0.5f, sum[2]};
                uint16_t* p = out + size_t(ox) * 4;
                RawToneCpu(b, lin, p);
                p[3] = 65535u;
            }
        }
    };
    if (dh >= 32) ParallelRange(dh, 16, runRows);
    else runRows(0, dh);
}

// The camera's own picture for DecodeOptions::cameraColor: its largest embedded JPEG, decoded at 1/8 on another thread
// while the sensor data is unpacked; and when the lens option is off, the lens correction its picture went through.
void StartCameraPicture(const libraw_data_t* r, const uint8_t* data, size_t size, bool readLens, ColorStep& color)
{
    color.wanted = true;
    const int best = PickBestThumbIndex(r);
    if (best < 0) return;
    const libraw_thumbnail_item_t& t = r->thumbs_list.thumblist[best];
    if (t.tformat != LIBRAW_INTERNAL_THUMBNAIL_JPEG || t.toffset < 0 || uint64_t(t.toffset) + t.tlength > size || t.tlength < 1024)
        return;
    const uint8_t* jpeg = data + t.toffset;
    if (jpeg[0] != 0xFF || jpeg[1] != 0xD8) return;
    if (readLens) {
        LensStep lens;
        ReadLens(r, data, size, lens);
        color.warp = std::move(lens.warp);
    }
    // A smaller picture of the same shape beside it, at least kBlocks across, is read instead (Sony's 1616 x 1080
    // preview): it is the same picture scaled, and a full-size one without restart markers is read one code after
    // another, 1/8 or not (about 90 ms for a 50 MP Sony picture, longer than the rest of the develop). It is reduced
    // as far as it keeps kBlocks across; the largest picture, when there is no smaller one, to 1/8 as before.
    constexpr uint32_t kBlocks = 640;
    const uint8_t* const whole = jpeg;
    const size_t wholeLength = t.tlength;
    size_t length = wholeLength;
    int scale = 8;
    uint32_t mw = 0, mh = 0;
    if (JpegColorSize(jpeg, length, mw, mh) && mw && mh) {
        const int n = std::min<int>(r->thumbs_list.thumbcount, LIBRAW_THUMBNAIL_MAXCOUNT);
        uint32_t pw = 0;
        for (int i = 0; i < n; ++i) {
            const libraw_thumbnail_item_t& s = r->thumbs_list.thumblist[i];
            if (i == best || s.tformat != LIBRAW_INTERNAL_THUMBNAIL_JPEG || s.toffset < 0 ||
                uint64_t(s.toffset) + s.tlength > size || s.tlength < 1024)
                continue;
            const uint8_t* j = data + s.toffset;
            uint32_t w = 0, h = 0;
            if (j[0] != 0xFF || j[1] != 0xD8 || !JpegColorSize(j, s.tlength, w, h)) continue;
            const double aspect = (double(w) / h) / (double(mw) / mh);
            if (w < kBlocks || w >= mw || h >= mh || w <= pw || aspect < 0.995 || aspect > 1.005) continue;
            jpeg = j;
            length = s.tlength;
            pw = w;
        }
        if (pw)
            for (scale = 1; scale < 8 && pw / uint32_t(scale * 2) >= kBlocks;) scale *= 2;
    }
    color.block = uint32_t(scale);
    color.picture = std::async(std::launch::async, [&color, jpeg, length, scale, whole, wholeLength] {
        if (DecodeJpegScaled(jpeg, length, scale, color.blocks, color.width, color.height, color.err)) return true;
        if (jpeg == whole) return false;
        color.block = 8;  // the smaller one would not decode: the full-size one
        return DecodeJpegScaled(whole, wholeLength, 8, color.blocks, color.width, color.height, color.err);
    });
}

bool DecodeRaw(const uint8_t* data, size_t size, const std::wstring& ext, Image& out, std::string& err,
               const DecodeOptions& opt)
{
    if (!RawDllPresent()) {
        err = "RAW: raw_r.dll not found next to Deneb.exe";
        return false;
    }
    RawGuard g{libraw_init(0)};
    if (!g.r) { err = "LibRaw: init failed"; return false; }
    // Set camera WB / colour matrix flags before open_buffer so identify() populates rgb_cam from cmatrix.
    g.r->params.use_camera_wb = 1;
    g.r->params.use_camera_matrix = 1;
    g.r->params.output_color = 1;
    g.r->params.output_bps = 16;
    g.r->params.gamm[0] = 1.0 / 2.4;
    g.r->params.gamm[1] = 12.92;
    g.r->params.user_flip = -1;
    if (opt.cancel) libraw_set_progress_handler(g.r, ProgressCb, const_cast<std::atomic<bool>*>(opt.cancel));
    int rc = libraw_open_buffer(g.r, data, size);
    if (rc != LIBRAW_SUCCESS) {
        err = std::string("LibRaw: ") + libraw_strerror(rc);
        return false;
    }
    ListPanasonicPicture(g.r, data, size);
    const uint32_t pages = CameraPictureIndex(g.r) >= 0 ? 2 : 0;  // (0: one page, as Image::pageCount has it)
    if (opt.page > 0) {
        if (opt.page >= pages) { err = "RAW: no such page"; return false; }
        bool needsFlipCheck = false;
        if (!UnpackAndDecodeThumb(g.r, out, needsFlipCheck, err)) return false;
        libraw_adjust_sizes_info_only(g.r);
        const uint32_t fullW = g.r->sizes.iwidth, fullH = g.r->sizes.iheight;
        // (as DecodeRawPreview: a camera that keeps the rotation only in its own tags)
        if (needsFlipCheck && (g.r->sizes.flip & 4) && fullW && fullH && ((fullW > fullH) != (out.width > out.height)))
            ApplyOrientation(out, FlipToExif(g.r->sizes.flip));
        out.format = RawFormatLabel(ext, g.r) + ", embedded " + (out.format.empty() ? std::string("picture") : out.format);
        out.details = RawDetails(g.r, out.srcChannels);
        out.page = opt.page;
        out.pageCount = pages;
        return true;
    }
    LensStep lens;
    lens.gpu = opt.rawPath != CpuGpu::ForceCpu;
    lens.cancel = opt.cancel;
    if (opt.lensCorrection) ReadLens(g.r, data, size, lens);
    const bool xtransGpu = g.r->idata.filters == 9 && opt.rawPath != CpuGpu::ForceCpu;
    ColorStep color;  // (the develops that take it: Bayer's and X-Trans's on the GPU)
    if (opt.cameraColor && (g.r->idata.filters > 1000u || xtransGpu)) StartCameraPicture(g.r, data, size, !opt.lensCorrection, color);
    if (xtransGpu || (lens.gpu && !lens.warp.Empty())) PrepareXTransGpu();
    rc = libraw_unpack(g.r);
    if (rc != LIBRAW_SUCCESS) {
        err = rc == LIBRAW_CANCELLED_BY_CALLBACK ? "cancelled" : std::string("LibRaw: ") + libraw_strerror(rc);
        return false;
    }
    if (!TryUnpackFastBayer(g.r, ext, out, lens, &color)) {
        const int xtrans = xtransGpu ? TryDevelopXTrans(g.r, ext, opt.cancel, out, err, lens, &color) : 0;
        if (xtrans < 0) return false;
        if (xtrans == 0 && !DevelopRaw(g.r, false, true, ext, out, err, &lens)) return false;
    }
    out.page = 0;
    out.pageCount = pages;
    return true;
}

bool DecodeRawPreview(const uint8_t* data, size_t size, const std::wstring& ext, Image& out, std::string& err)
{
    if (!RawDllPresent()) return false;
    RawGuard g{libraw_init(0)};
    if (!g.r) return false;
    if (libraw_open_buffer(g.r, data, size) != LIBRAW_SUCCESS) return false;
    bool needsFlipCheck = false;
    if (!UnpackAndDecodeThumb(g.r, out, needsFlipCheck, err)) return false;
    // Reject tiny EXIF icons (e.g. 160x120): wait for the real RAW develop instead.
    if (std::max(out.width, out.height) < 320) return false;

    libraw_adjust_sizes_info_only(g.r);
    const uint32_t fullW = g.r->sizes.iwidth;
    const uint32_t fullH = g.r->sizes.iheight;
    if (!fullW || !fullH) return false;

    // Some cameras store rotation only in Makernotes/IFD0 while leaving the embedded JPEG's EXIF at 1.
    if (needsFlipCheck && (g.r->sizes.flip & 4) && ((fullW > fullH) != (out.width > out.height)))
        ApplyOrientation(out, FlipToExif(g.r->sizes.flip));

    // Only show an embedded preview when its aspect ratio matches the developed RAW (avoids jumps/letterboxing).
    const double rawAspect = double(fullW) / fullH;
    const double thumbAspect = double(out.width) / out.height;
    if (std::fabs(thumbAspect / rawAspect - 1.0) > 0.04) return false;

    out.isPreview = true;
    out.fullWidth = fullW;
    out.fullHeight = fullH;
    out.scale = double(fullW) / out.width;
    out.format = RawFormatLabel(ext, g.r);
    out.decoder = "LibRaw (embedded preview)";
    out.details = RawDetails(g.r, out.srcChannels);
    return true;
}

bool DecodeRawThumbnail(const uint8_t* data, size_t size, const std::wstring& ext, Image& out, std::string& err)
{
    if (!RawDllPresent()) {
        err = "RAW: raw_r.dll not found";
        return false;
    }
    RawGuard g{libraw_init(0)};
    if (!g.r) { err = "LibRaw: init failed"; return false; }
    g.r->params.use_camera_wb = 1;
    g.r->params.use_camera_matrix = 1;
    const int rc = libraw_open_buffer(g.r, data, size);
    if (rc != LIBRAW_SUCCESS) {
        err = std::string("LibRaw: ") + libraw_strerror(rc);
        return false;
    }
    std::string terr;
    bool needsFlipCheck = false;
    if (UnpackAndDecodeThumb(g.r, out, needsFlipCheck, terr) && std::max(out.width, out.height) >= 64) {
        libraw_adjust_sizes_info_only(g.r);
        const uint32_t fullW = g.r->sizes.iwidth, fullH = g.r->sizes.iheight;
        if (needsFlipCheck && fullW && fullH && (g.r->sizes.flip & 4) && ((fullW > fullH) != (out.width > out.height)))
            ApplyOrientation(out, FlipToExif(g.r->sizes.flip));
        out.format = RawFormatLabel(ext, g.r);
        out.decoder = "LibRaw (thumbnail)";
        return true;
    }
    // No usable embedded thumbnail: fall back to a fast half-size 8-bit develop (note: adjust_sizes_info_only was NOT called).
    return DevelopRaw(g.r, true, false, ext, out, err);
}

namespace {
// The EXIF of a RAW's embedded JPEG preview.
void RawPreviewMeta(const uint8_t* data, size_t size, SourceMeta& meta)
{
    if (!RawDllPresent()) return;
    RawGuard g{libraw_init(0)};
    if (!g.r || libraw_open_buffer(g.r, data, size) != LIBRAW_SUCCESS) return;
    const int best = PickBestThumbIndex(g.r);
    int rc = best >= 0 ? libraw_unpack_thumb_ex(g.r, best) : libraw_unpack_thumb(g.r);
    if (rc != LIBRAW_SUCCESS && best >= 0) rc = libraw_unpack_thumb(g.r);
    if (rc != LIBRAW_SUCCESS) return;
    int ec = 0;
    MemGuard mem{libraw_dcraw_make_mem_thumb(g.r, &ec)};
    if (mem.p && mem.p->type == LIBRAW_IMAGE_JPEG) {
        JpegSourceMeta(mem.p->data, mem.p->data_size, meta);
        meta.icc.Clear();
    }
}
}  // namespace

void RawSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta)
{
    // The RAW's own EXIF; where it has none in a TIFF structure (RAF, RW2, CRW, ...) that of the embedded JPEG preview
    // (LibRaw makes a short one from the RAW's tags when the preview lacks it); failing both, what a TIFF structure
    // without an Exif directory says (a cinema camera's DNG: its name). No ICC: the pixels are developed in sRGB.
    if (!meta.wantExif || RawOwnExif(data, size, meta.exif)) return;
    RawPreviewMeta(data, size, meta);
    if (meta.exif.empty()) TiffOwnExif(data, size, 0, meta.exif);
    RawDevelopedExif(meta.exif);
}

namespace {
// The temperature of an EXIF light source (a DNG's calibration illuminant); 0: none that has one.
double IlluminantKelvin(int source)
{
    switch (source) {
    case 3: case 17: return 2850;
    case 2: case 14: return 4150;
    case 1: case 4: case 9: case 18: case 20: return source == 18 ? 4874 : 5500;
    case 10: case 19: case 21: return source == 19 ? 6774 : 6500;
    case 11: case 22: return 7500;
    case 12: return 6400;
    case 13: case 23: return 5000;
    case 15: return 3450;
    case 24: return 3200;
    default: return 0;
    }
}

// The light whose white a camera's matrix (XYZ to its R G B) makes the neutral colour n.
bool LightOfNeutral(const double m[3][3], const double n[3], WhiteBalance& wb)
{
    double adj[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            const int a = (j + 1) % 3, b = (j + 2) % 3, c = (i + 1) % 3, d = (i + 2) % 3;
            adj[i][j] = m[a][c] * m[b][d] - m[a][d] * m[b][c];
        }
    const double det = m[0][0] * adj[0][0] + m[0][1] * adj[1][0] + m[0][2] * adj[2][0];
    if (!(std::fabs(det) > 1e-9)) return false;
    double xyz[3];
    for (int i = 0; i < 3; ++i) xyz[i] = (adj[i][0] * n[0] + adj[i][1] * n[1] + adj[i][2] * n[2]) / det;
    if (!(xyz[1] > 0)) return false;
    wb = LightOfXyz(xyz);
    return true;
}
}  // namespace

// Of the camera's multipliers: the light a DNG's matrices make them, as the format's specification has it; else the
// temperature they have in the camera's own table of them (Canon, Fujifilm, Pentax, Sony, OM); else LibRaw's matrix for
// daylight. Against the numbers the cameras write themselves: the table within 0.3% (seven Canons), a DNG's matrices 3%
// (an iPhone), the daylight matrix 3% in the middle of 22 files (Canon, Nikon, Panasonic) and 15% at most. Nothing from
// matrices that put it far from every light (a tint past 50: the multipliers say something else), nor where the balance
// is already in the values.
AsShotLight RawAsShotLight(const uint8_t* data, size_t size)
{
    if (!RawDllPresent()) return {};
    RawGuard g{libraw_init(0)};
    if (!g.r || libraw_open_buffer(g.r, data, size) != LIBRAW_SUCCESS) return {};
    const libraw_colordata_t& c = g.r->color;
    if (c.as_shot_wb_applied || !(c.cam_mul[0] > 1e-5f && c.cam_mul[1] > 1e-5f && c.cam_mul[2] > 1e-5f)) return {};
    const auto light = [](double kelvin, const char* from) {
        const int k = int(std::lround(kelvin / 50.0)) * 50;
        return k >= kAsShotMin && k <= kAsShotMax ? AsShotLight{k, from} : AsShotLight{};
    };
    const double n[3] = {1.0 / c.cam_mul[0], 1.0 / c.cam_mul[1], 1.0 / c.cam_mul[2]};
    double m[3][3];
    WhiteBalance wb;
    const auto &one = c.dng_color[0], &two = c.dng_color[1];
    const double k1 = IlluminantKelvin(one.illuminant), k2 = two.colormatrix[0][0] != 0 ? IlluminantKelvin(two.illuminant) : 0;
    const char* from = "the DNG's matrices";
    bool found = false;
    if (g.r->idata.dng_version && k1 > 0 && one.colormatrix[0][0] != 0) {
        double k = 5000;
        for (int turn = 0; turn < 30; ++turn) {  // between the two by the light it is, which that says
            const double f = k2 > 0 && k2 != k1 ? std::clamp((1 / k - 1 / k2) / (1 / k1 - 1 / k2), 0.0, 1.0) : 1.0;
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    m[i][j] = (f * one.colormatrix[i][j] + (1 - f) * two.colormatrix[i][j]) * (c.dng_levels.analogbalance[i] > 0 ? c.dng_levels.analogbalance[i] : 1.0f);
            found = LightOfNeutral(m, n, wb) && wb.mired > 1;
            if (!found) break;
            k = 0.5 * (k + 1e6 / wb.mired);
        }
    }
    if (!found) {
        std::vector<std::pair<double, double>> table;  // the temperature and the red multiplier over the blue
        for (const auto& w : c.WBCT_Coeffs)
            if (w[0] > 0 && w[1] > 0 && w[3] > 0) table.emplace_back(w[0], std::log(w[1] / w[3]));
        std::sort(table.begin(), table.end());
        const double at = std::log(double(c.cam_mul[0]) / c.cam_mul[2]);
        for (size_t i = 1; i < table.size(); ++i) {
            const auto &a = table[i - 1], &b = table[i];
            if (!(at >= a.second && at <= b.second) || !(b.second > a.second)) continue;  // (red's grows with the temperature)
            const double f = (at - a.second) / (b.second - a.second);
            return light(1e6 / (1e6 / a.first * (1 - f) + 1e6 / b.first * f), "the camera's table");
        }
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) m[i][j] = c.cam_xyz[i][j];
        from = "the daylight matrix";
        found = LightOfNeutral(m, n, wb) && wb.mired > 1;
    }
    return found && std::fabs(wb.tint) <= 50 ? light(1e6 / wb.mired, from) : AsShotLight{};
}

} // namespace deneb
