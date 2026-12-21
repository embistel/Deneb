#include "cmyk.h"

#include "colorprofile.h"
#include "image.h"

#include <windows.h>
#include <lcms2.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>

namespace deneb {

namespace {

constexpr uint32_t kN = CmykTable::kNodes;

uint64_t Fnv64(const uint8_t* p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

// The header says an ICC profile of a device whose colours are CMYK.
bool IsCmykProfile(const uint8_t* p, size_t n)
{
    if (!p || n < 132 || std::memcmp(p + 36, "acsp", 4) != 0 || Be32(p) > n + 4096) return false;
    const uint32_t cls = Be32(p + 12), space = Be32(p + 16);
    const bool device = cls == cmsSigOutputClass || cls == cmsSigInputClass || cls == cmsSigDisplayClass || cls == cmsSigColorSpaceClass;
    return device && space == cmsSigCmykData;
}

// Windows' RSWOP.icm (Recommended SWOP), read once: empty when it is not there.
const Buffer& RswopProfile()
{
    static const Buffer bytes = [] {
        Buffer b;
        wchar_t dir[MAX_PATH];
        const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
        std::string err;
        if (n && n < MAX_PATH && !ReadWholeFile(std::wstring(dir, n) + L"\\spool\\drivers\\color\\RSWOP.icm", b, err)) b.Clear();
        return b;
    }();
    return bytes;
}

// lcms2's conversion of the nodes, from the profile into sRGB (relative colorimetric, black point compensation):
// false when lcms2 does not take it.
bool FillFromProfile(const uint8_t* icc, size_t size, std::vector<float>& tex)
{
    static const bool quiet = [] {
        cmsSetLogErrorHandler([](cmsContext, cmsUInt32Number, const char*) {});
        return true;
    }();
    (void)quiet;
    cmsHPROFILE in = cmsOpenProfileFromMem(icc, cmsUInt32Number(size));
    if (!in) return false;
    if (cmsGetColorSpace(in) != cmsSigCmykData) {
        cmsCloseProfile(in);
        return false;
    }
    cmsHPROFILE out = cmsCreate_sRGBProfile();
    cmsHTRANSFORM xf = out ? cmsCreateTransform(in, TYPE_CMYK_16, out, TYPE_RGB_FLT, INTENT_RELATIVE_COLORIMETRIC,
                                                cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_NOCACHE)
                           : nullptr;
    cmsCloseProfile(in);
    if (out) cmsCloseProfile(out);
    if (!xf) return false;
    const size_t count = size_t(kN) * kN * kN * kN;
    std::vector<uint16_t> inks(count * 4);
    std::vector<float> rgb(count * 3);
    size_t i = 0;
    for (uint32_t k = 0; k < kN; ++k)
        for (uint32_t y = 0; y < kN; ++y)
            for (uint32_t m = 0; m < kN; ++m)
                for (uint32_t c = 0; c < kN; ++c, ++i) {
                    const auto node = [](uint32_t v) { return uint16_t((v * 65535u + (kN - 1) / 2) / (kN - 1)); };
                    inks[i * 4 + 0] = node(c);
                    inks[i * 4 + 1] = node(m);
                    inks[i * 4 + 2] = node(y);
                    inks[i * 4 + 3] = node(k);
                }
    // (a transform made with cmsFLAGS_NOCACHE may be run on several threads at once)
    ParallelRange(count, 4096, [&](size_t b, size_t e) {
        cmsDoTransform(xf, inks.data() + b * 4, rgb.data() + b * 3, cmsUInt32Number(e - b));
    });
    cmsDeleteTransform(xf);
    tex.resize(count * 4);
    for (size_t j = 0; j < count; ++j) {
        for (int c = 0; c < 3; ++c) {
            const float v = rgb[j * 3 + c];
            tex[j * 4 + c] = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
        }
        tex[j * 4 + 3] = 1.0f;
    }
    return true;
}

// (1 - C)(1 - K) and so on: what Deneb showed before, the picture without a profile to read it by.
void FillFormula(std::vector<float>& tex)
{
    const size_t count = size_t(kN) * kN * kN * kN;
    tex.resize(count * 4);
    size_t i = 0;
    for (uint32_t k = 0; k < kN; ++k)
        for (uint32_t y = 0; y < kN; ++y)
            for (uint32_t m = 0; m < kN; ++m)
                for (uint32_t c = 0; c < kN; ++c, ++i) {
                    const float w = 1.0f - float(k) / (kN - 1);
                    tex[i * 4 + 0] = (1.0f - float(c) / (kN - 1)) * w;
                    tex[i * 4 + 1] = (1.0f - float(m) / (kN - 1)) * w;
                    tex[i * 4 + 2] = (1.0f - float(y) / (kN - 1)) * w;
                    tex[i * 4 + 3] = 1.0f;
                }
}

template <typename T>
inline float InkOf(const T* p, uint32_t c, float inv)
{
    return float(p[c]) * inv;
}

} // namespace

std::shared_ptr<const CmykTable> CmykTable::For(const uint8_t* icc, size_t size)
{
    static std::mutex m;
    static std::vector<std::shared_ptr<const CmykTable>> made;  // the latest last
    const auto keyOf = [](const uint8_t* p, size_t n) {
        return Format("icc %016llx %zu", static_cast<unsigned long long>(Fnv64(p, n)), n);
    };
    const bool own = IsCmykProfile(icc, size);
    const Buffer& rswop = RswopProfile();
    const bool haveRswop = IsCmykProfile(rswop.data(), rswop.size());
    // What is asked for: the file's profile, else the assumed one, else the formula (a key each, "assumed" apart from
    // a file that carries the same profile as its own).
    const std::string want = own ? keyOf(icc, size) : haveRswop ? keyOf(rswop.data(), rswop.size()) + " assumed" : std::string("formula");
    std::lock_guard lock(m);
    for (const auto& t : made)
        if (t->key == want) return t;
    auto t = std::make_shared<CmykTable>();
    const auto t0 = std::chrono::steady_clock::now();
    bool ok = false;
    if (own && FillFromProfile(icc, size, t->tex_)) {
        ok = true;
        t->name = IccDescription(icc, size);
        t->from = L"ICC profile";
    } else if (haveRswop && FillFromProfile(rswop.data(), rswop.size(), t->tex_)) {  // none, or one lcms2 cannot use
        ok = true;
        t->name = IccDescription(rswop.data(), rswop.size());
        t->from = L"assumed";
    }
    if (!ok) {
        FillFormula(t->tex_);
        t->name = L"(1 - C)(1 - K)";
        t->from = L"formula";
    }
    t->key = want;
    if (t->name.empty()) t->name = L"CMYK profile";
    t->buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    made.push_back(t);
    if (made.size() > 8) made.erase(made.begin());
    return t;
}

void CmykTable::Apply(const float ink[4], float rgb[3]) const
{
    constexpr float top = float(kN - 1);
    float f[4];
    int i[4];
    for (int c = 0; c < 4; ++c) {
        const float v = (ink[c] > 0.0f ? (ink[c] < 1.0f ? ink[c] : 1.0f) : 0.0f) * top;  // (NaN: 0)
        i[c] = std::min(int(v), int(kN) - 2);
        f[c] = v - float(i[c]);
    }
    // Tetrahedral in C, M, Y (as ColorConversion's table): the corners stepped to along the fractions, largest first.
    constexpr int dc = 4, dm = 4 * kN, dy = 4 * kN * kN, dk = 4 * kN * kN * kN;
    int da, db;
    float w0, w1, w2;
    const float fc = f[0], fm = f[1], fy = f[2];
    if (fc >= fm) {
        if (fm >= fy)      { da = dc; db = dc + dm; w0 = fc; w1 = fm; w2 = fy; }
        else if (fc >= fy) { da = dc; db = dc + dy; w0 = fc; w1 = fy; w2 = fm; }
        else               { da = dy; db = dc + dy; w0 = fy; w1 = fc; w2 = fm; }
    } else {
        if (fc >= fy)      { da = dm; db = dc + dm; w0 = fm; w1 = fc; w2 = fy; }
        else if (fm >= fy) { da = dm; db = dm + dy; w0 = fm; w1 = fy; w2 = fc; }
        else               { da = dy; db = dm + dy; w0 = fy; w1 = fm; w2 = fc; }
    }
    const float* base = tex_.data() + size_t(i[0]) * dc + size_t(i[1]) * dm + size_t(i[2]) * dy + size_t(i[3]) * dk;
    const int d1 = dc + dm + dy;
    for (int c = 0; c < 3; ++c) {
        float s[2];
        for (int k = 0; k < 2; ++k) {
            const float* q = base + k * dk + c;
            const float c0 = q[0], a = q[da], b = q[db], c1 = q[d1];
            s[k] = c0 + w0 * (a - c0) + w1 * (b - a) + w2 * (c1 - b);
        }
        rgb[c] = s[0] + f[3] * (s[1] - s[0]);
    }
}

void InvertCmykSamples(Image& img)
{
    if (img.channels != 4 || img.type == PixelType::F32) return;
    const size_t n = size_t(img.width) * img.height * 4;
    if (img.type == PixelType::U8) {
        uint8_t* p = img.pixels.data();
        ParallelRange(n, 1 << 18, [&](size_t b, size_t e) {
            for (size_t i = b; i < e; ++i) p[i] = uint8_t(255 - p[i]);
        });
    } else {
        uint16_t* p = reinterpret_cast<uint16_t*>(img.pixels.data());
        const uint32_t top = uint32_t(img.NominalMax());
        ParallelRange(n, 1 << 17, [&](size_t b, size_t e) {
            for (size_t i = b; i < e; ++i) p[i] = uint16_t(p[i] <= top ? top - p[i] : 0);
        });
    }
    img.statsValid = false;
}

void CmykPixelRgb(const Image& img, uint32_t x, uint32_t y, float rgb[3])
{
    rgb[0] = rgb[1] = rgb[2] = 0;
    if (!img.cmyk || x >= img.width || y >= img.height || img.channels != 4) return;
    const float inv = float(1.0 / img.NominalMax());
    float ink[4];
    const uint8_t* p = img.Row(y) + size_t(x) * img.PixelBytes();
    for (uint32_t c = 0; c < 4; ++c)
        ink[c] = img.type == PixelType::U8 ? InkOf(p, c, inv)
               : img.type == PixelType::U16 ? InkOf(reinterpret_cast<const uint16_t*>(p), c, inv)
                                            : reinterpret_cast<const float*>(p)[c];
    img.cmyk->Apply(ink, rgb);
}

double CmykPercent(const Image& img, double sample) { return sample * 100.0 / img.NominalMax(); }

std::shared_ptr<Image> CmykToRgbImage(const Image& img)
{
    if (!img.cmyk || img.channels != 4 || img.pixels.empty() || img.type == PixelType::F32) return nullptr;
    const bool wide = img.type == PixelType::U16;
    auto out = std::make_shared<Image>();
    out->Allocate(img.width, img.height, 3, wide ? PixelType::U16 : PixelType::U8, wide ? 16 : 8);
    out->format = img.format;
    out->details = img.details;
    out->decoder = img.decoder;
    out->orientation = img.orientation;
    out->page = img.page;
    out->pageCount = img.pageCount;
    out->isPreview = img.isPreview;
    out->scale = img.scale;
    out->fullWidth = img.fullWidth;
    out->fullHeight = img.fullHeight;
    out->fileBytes = img.fileBytes;
    const CmykTable& table = *img.cmyk;
    const float inv = float(1.0 / img.NominalMax());
    ParallelRange(img.height, 16, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const uint8_t* s = img.Row(uint32_t(y));
            uint8_t* d = out->Row(uint32_t(y));
            float ink[4], rgb[3];
            if (!wide) {
                uint32_t last = 0;  // no ink
                uint8_t lastRgb[3];
                const float none[4] = {0, 0, 0, 0};
                table.Apply(none, rgb);
                for (int c = 0; c < 3; ++c) lastRgb[c] = uint8_t(rgb[c] * 255.0f + 0.5f);
                for (uint32_t x = 0; x < img.width; ++x, s += 4, d += 4) {
                    uint32_t v;
                    std::memcpy(&v, s, 4);
                    if (v != last) {  // flat areas (a page's colours) repeat: once a run
                        for (int c = 0; c < 4; ++c) ink[c] = float(s[c]) * inv;
                        table.Apply(ink, rgb);
                        for (int c = 0; c < 3; ++c) lastRgb[c] = uint8_t(rgb[c] * 255.0f + 0.5f);
                        last = v;
                    }
                    d[0] = lastRgb[0];
                    d[1] = lastRgb[1];
                    d[2] = lastRgb[2];
                    d[3] = 255;
                }
            } else {
                const uint16_t* s16 = reinterpret_cast<const uint16_t*>(s);
                uint16_t* d16 = reinterpret_cast<uint16_t*>(d);
                for (uint32_t x = 0; x < img.width; ++x, s16 += 4, d16 += 4) {
                    for (int c = 0; c < 4; ++c) ink[c] = float(s16[c]) * inv;
                    table.Apply(ink, rgb);
                    for (int c = 0; c < 3; ++c) d16[c] = uint16_t(rgb[c] * 65535.0f + 0.5f);
                    d16[3] = 65535;
                }
            }
        }
    });
    return out;
}

std::wstring CmykDescription(const Image& img)
{
    if (!img.cmyk) return {};
    const CmykTable& t = *img.cmyk;
    if (t.from == L"formula") return L"CMYK, no profile: " + t.name;
    return t.name + (t.from == L"assumed" ? L" (assumed)" : L"");
}

} // namespace deneb
