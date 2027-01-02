#include "light.h"

#include "codec/codec.h"
#include "codec/comic.h"
#include "codec/gainmap.h"
#include "cmyk.h"
#include "color.h"
#include "util.h"

#include <lcms2.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <functional>
#include <type_traits>

namespace deneb {

namespace {

// --- primaries, white points and curves by name --------------------------------------------------------------------

struct KnownPrimaries {
    const wchar_t* name;
    float xy[6];
};
constexpr KnownPrimaries kPrimaries[] = {
    {L"BT.709", {0.640f, 0.330f, 0.300f, 0.600f, 0.150f, 0.060f}},
    {L"P3", {0.680f, 0.320f, 0.265f, 0.690f, 0.150f, 0.060f}},
    {L"BT.2020", {0.708f, 0.292f, 0.170f, 0.797f, 0.131f, 0.046f}},
    {L"Adobe RGB", {0.640f, 0.330f, 0.210f, 0.710f, 0.150f, 0.060f}},
    {L"ProPhoto RGB", {0.7347f, 0.2653f, 0.1596f, 0.8404f, 0.0366f, 0.0001f}},
    {L"ACES AP0", {0.7347f, 0.2653f, 0.0f, 1.0f, 0.0001f, -0.0770f}},
    {L"ACES AP1", {0.713f, 0.293f, 0.165f, 0.830f, 0.128f, 0.044f}},
    {L"BT.601 (525)", {0.630f, 0.340f, 0.310f, 0.595f, 0.155f, 0.070f}},
    {L"BT.601 (625)", {0.640f, 0.330f, 0.290f, 0.600f, 0.150f, 0.060f}},
};
struct KnownWhite {
    const wchar_t* name;
    float x, y;
};
constexpr KnownWhite kWhites[] = {
    {L"D65 white", 0.3127f, 0.3290f}, {L"D50 white", 0.3457f, 0.3585f}, {L"DCI white", 0.314f, 0.351f},
    {L"D60 white", 0.32168f, 0.33767f}, {L"D55 white", 0.3324f, 0.3474f}, {L"white E", 0.3333f, 0.3333f},
};
constexpr float kD65[2] = {0.3127f, 0.3290f};

// The name of known primaries no number of which is further off than that (null: none). A profile's come back from its
// numbers, adapted to D50 and rounded, within some 0.002 of what they were.
const wchar_t* NameOfPrimaries(const float* xy, float within = 0.004f)
{
    const KnownPrimaries* best = nullptr;
    for (const KnownPrimaries& k : kPrimaries) {
        float off = 0;
        for (int i = 0; i < 6; ++i) off = std::max(off, std::fabs(xy[i] - k.xy[i]));
        if (off <= within) best = &k, within = off;
    }
    return best ? best->name : nullptr;
}

std::wstring NameOfWhite(float x, float y)
{
    for (const KnownWhite& k : kWhites)
        if (std::fabs(x - k.x) < 0.0015f && std::fabs(y - k.y) < 0.0015f) return k.name;
    wchar_t buf[48];
    swprintf(buf, 48, L"white at %.4f, %.4f", x, y);
    return buf;
}

double Area(const float* p)
{
    return std::fabs(0.5 * ((double(p[2]) - p[0]) * (double(p[5]) - p[1]) - (double(p[4]) - p[0]) * (double(p[3]) - p[1])));
}

// "P3 primaries, D65 white"; primaries with no name by the size of their triangle against sRGB's.
std::wstring NameColours(const float* xy8)
{
    std::wstring s;
    if (const wchar_t* name = NameOfPrimaries(xy8)) {
        s = std::wstring(name) + L" primaries";
    } else {
        wchar_t buf[64];
        swprintf(buf, 64, L"primaries of its own (%.0f %% of sRGB's area)", 100 * Area(xy8) / Area(kPrimaries[0].xy));
        s = buf;
    }
    return s + L", " + NameOfWhite(xy8[6], xy8[7]);
}

// The same of a CICP code (empty: not known, or not given).
std::wstring CicpColours(uint8_t code)
{
    switch (code) {
    case 1: return L"BT.709 primaries, D65 white";
    case 4: return L"BT.470M primaries, white C";
    case 5: return L"BT.601 (625) primaries, D65 white";
    case 6: case 7: return L"BT.601 (525) primaries, D65 white";
    case 8: return L"generic film primaries, white C";
    case 9: return L"BT.2020 primaries, D65 white";
    case 10: return L"CIE XYZ, white E";
    case 11: return L"P3 primaries, DCI white";
    case 12: return L"P3 primaries, D65 white";
    case 22: return L"EBU 3213 primaries, D65 white";
    default: return {};
    }
}

std::wstring CicpCurve(uint8_t code)
{
    switch (code) {
    case 1: case 6: case 14: case 15: return L"BT.709 curve";
    case 4: return L"gamma 2.2";
    case 5: return L"gamma 2.8";
    case 7: return L"SMPTE 240M curve";
    case 8: return L"linear light";
    case 13: return L"sRGB curve";
    case 16: return L"PQ";
    case 17: return L"gamma 2.6";
    case 18: return L"HLG";
    default: return {};
    }
}

// --- an ICC profile's --------------------------------------------------------------------------------------------

cmsCIEXYZ Times(const double m[9], const cmsCIEXYZ& v)
{
    return {m[0] * v.X + m[1] * v.Y + m[2] * v.Z, m[3] * v.X + m[4] * v.Y + m[5] * v.Z, m[6] * v.X + m[7] * v.Y + m[8] * v.Z};
}

bool Inverse(const double m[9], double o[9])
{
    const double c0 = m[4] * m[8] - m[5] * m[7], c1 = m[5] * m[6] - m[3] * m[8], c2 = m[3] * m[7] - m[4] * m[6];
    const double det = m[0] * c0 + m[1] * c1 + m[2] * c2;
    if (std::fabs(det) < 1e-9) return false;
    o[0] = c0 / det, o[1] = (m[2] * m[7] - m[1] * m[8]) / det, o[2] = (m[1] * m[5] - m[2] * m[4]) / det;
    o[3] = c1 / det, o[4] = (m[0] * m[8] - m[2] * m[6]) / det, o[5] = (m[2] * m[3] - m[0] * m[5]) / det;
    o[6] = c2 / det, o[7] = (m[1] * m[6] - m[0] * m[7]) / det, o[8] = (m[0] * m[4] - m[1] * m[3]) / det;
    return true;
}

bool ToXy(const cmsCIEXYZ& v, float* xy)
{
    const double sum = v.X + v.Y + v.Z;
    if (!(sum > 1e-9)) return false;
    xy[0] = float(v.X / sum), xy[1] = float(v.Y / sum);
    return true;
}

// The primaries and white a matrix profile was made of. It holds them adapted to D50: taken back by the matrix it says
// that with (chad), or, in a version 2 profile without one, from D50 to its media white.
bool IccXy(cmsHPROFILE h, float xy[8])
{
    const cmsCIEXYZ* col[3];
    const cmsTagSignature sig[3] = {cmsSigRedColorantTag, cmsSigGreenColorantTag, cmsSigBlueColorantTag};
    for (int i = 0; i < 3; ++i)
        if (!(col[i] = static_cast<const cmsCIEXYZ*>(cmsReadTag(h, sig[i])))) return false;
    const cmsCIEXYZ d50 = *cmsD50_XYZ();
    if (const auto* chad = static_cast<const cmsFloat64Number*>(cmsReadTag(h, cmsSigChromaticAdaptationTag))) {
        double back[9];
        if (!Inverse(chad, back)) return false;
        for (int i = 0; i < 3; ++i)
            if (!ToXy(Times(back, *col[i]), xy + 2 * i)) return false;
        return ToXy(Times(back, d50), xy + 6);
    }
    const auto* media = static_cast<const cmsCIEXYZ*>(cmsReadTag(h, cmsSigMediaWhitePointTag));
    const auto from = [&](const cmsCIEXYZ& white) {
        for (int i = 0; i < 3; ++i) {
            cmsCIEXYZ v;
            if (!cmsAdaptToIlluminant(&v, &d50, &white, col[i]) || !ToXy(v, xy + 2 * i)) return false;
        }
        return ToXy(white, xy + 6);
    };
    const cmsCIEXYZ white = media && media->Y > 0 ? *media : d50;
    float w[2];
    if (!ToXy(white, w) || !from(white)) return false;
    // A white of D50 may be all a profile says of its adaptation: known primaries under D65 mean that one.
    if (std::fabs(w[0] - 0.3457f) < 0.002f && std::fabs(w[1] - 0.3585f) < 0.002f && !NameOfPrimaries(xy)) {
        float keep[8];
        std::copy(xy, xy + 8, keep);
        const cmsCIExyY d65xy = {kD65[0], kD65[1], 1.0};
        cmsCIEXYZ d65;
        cmsxyY2XYZ(&d65, &d65xy);
        if (!from(d65) || !NameOfPrimaries(xy)) std::copy(keep, keep + 8, xy);
    }
    return true;
}

// A tone curve by name: one of the standard ones it follows within 0.2 %, else its gamma when it is one.
std::wstring NameOfCurve(const cmsToneCurve* c)
{
    const auto follows = [&](double (*f)(double)) {
        for (int i = 0; i <= 64; ++i) {
            const double x = i / 64.0;
            if (std::fabs(cmsEvalToneCurveFloat(c, float(x)) - f(x)) > 0.002) return false;
        }
        return true;
    };
    if (follows([](double x) { return x; })) return L"linear light";
    if (follows([](double x) { return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4); })) return L"sRGB curve";
    if (follows([](double x) { return x < 0.081 ? x / 4.5 : std::pow((x + 0.099) / 1.099, 1 / 0.45); })) return L"BT.709 curve";
    if (follows([](double x) { return x <= 0.08 ? x / 9.033 : std::pow((x + 0.16) / 1.16, 3.0); })) return L"L* curve";
    const double gamma = cmsEstimateGamma(c, 0.01);
    if (gamma <= 0) return L"a curve of its own";
    wchar_t buf[32];
    swprintf(buf, 32, L"gamma %.2f", gamma);
    std::wstring s = buf;
    if (s.back() == L'0') s.pop_back();
    return s;
}

void DescribeIcc(const Buffer& icc, LightInfo& out)
{
    ColorInfo tag;
    if (IccCicpTag(icc.data(), icc.size(), tag)) {  // (it says which encoding it was made for)
        out.colours = CicpColours(tag.primaries);
        out.curve = CicpCurve(tag.transfer);
    }
    if (!out.colours.empty() && !out.curve.empty()) return;
    cmsHPROFILE h = cmsOpenProfileFromMem(icc.data(), cmsUInt32Number(icc.size()));
    if (!h) return;
    const bool gray = cmsGetColorSpace(h) == cmsSigGrayData;
    float xy[8];
    if (out.colours.empty() && !gray && IccXy(h, xy)) out.colours = NameColours(xy);
    if (out.curve.empty())
        if (const auto* c = static_cast<const cmsToneCurve*>(cmsReadTag(h, gray ? cmsSigGrayTRCTag : cmsSigGreenTRCTag)))
            out.curve = NameOfCurve(c);
    cmsCloseProfile(h);
}

// --- the encoding of the pixels ------------------------------------------------------------------------------------

// The image's colour signal; of a picture whose ICC profile alone says PQ or HLG (a cicp tag) where Deneb draws it through
// that profile as any other, what the profile says.
ColorInfo SignalOf(const Image& img, bool* byProfile = nullptr)
{
    if (byProfile) *byProfile = false;
    if (img.color.IsHdr() || img.icc.empty() || img.color.Tagged()) return img.color;
    ColorInfo tag;
    if (!IccCicpTag(img.icc.data(), img.icc.size(), tag) || (tag.transfer != ColorInfo::kPQ && tag.transfer != ColorInfo::kHLG))
        return img.color;
    if (byProfile) *byProfile = true;
    return tag;
}

bool StartsWith(const std::string& s, const char* with) { return s.rfind(with, 0) == 0; }

// Light in nits of SDR white, 1.0 and up; the numbers on the panel.
std::wstring Number(double v)
{
    wchar_t buf[32];
    swprintf(buf, 32, v >= 99.5 ? L"%.0f" : v >= 0.01 ? L"%.3g" : v > 0 ? L"%.2g" : L"0", v);
    return buf;
}

std::wstring Nits(double v) { return Number(v) + L" nits"; }

std::wstring Stops(double stops)
{
    wchar_t buf[32];
    swprintf(buf, 32, L"%+.1f stops", stops);
    return buf;
}

std::wstring Percent(double share)
{
    wchar_t buf[32];
    const double p = share * 100;
    if (p <= 0) return L"0 %";
    if (p < 0.01) return L"less than 0.01 %";
    if (p > 99.95 && p < 100) return L"99.9 %";
    swprintf(buf, 32, p >= 9.95 ? L"%.0f %%" : p >= 0.095 ? L"%.1f %%" : L"%.2f %%", p);
    return buf;
}

const wchar_t* const kLater = L"\u2026";

}  // namespace

LightKind LightKindOf(const Image& img)
{
    if (StartsWith(img.format, "FITS") || StartsWith(img.format, "DICOM") || img.complexSamples) return LightKind::None;
    if (img.IsCmyk() || img.IsRawBayer()) return LightKind::Sdr;
    if (img.gainMap == 2) return LightKind::GainMap;
    const ColorInfo c = SignalOf(img);
    if (c.transfer == ColorInfo::kPQ) return LightKind::Pq;
    if (c.transfer == ColorInfo::kHLG) return LightKind::Hlg;
    if (c.IsLinearLight()) return LightKind::ScRgb;
    if (img.type != PixelType::F32) return LightKind::Sdr;
    if (img.srcChannels < 3) return LightKind::None;  // (a depth channel, a mask, a measurement)
    if (StartsWith(img.format, "JPEG XL")) return c.IsLinear() ? LightKind::Linear : LightKind::Sdr;
    for (const char* f : {"OpenEXR", "Radiance", "PFM"})
        if (StartsWith(img.format, f)) return LightKind::Linear;
    return LightKind::None;
}

// --- what the file says --------------------------------------------------------------------------------------------

void SetMastering(LightTags& tags, const uint16_t primaries[6], const uint16_t white[2], uint32_t peak, uint32_t black)
{
    tags.mastering = true;
    tags.masteringPeak = float(peak / 10000.0);
    tags.masteringBlack = float(black / 10000.0);
    // PNG has them red, green, blue, HEVC and AV1 files usually green, blue, red: green is the one with the largest y, red
    // of the others the one with the larger x.
    int g = 0;
    for (int i = 1; i < 3; ++i)
        if (primaries[2 * i + 1] > primaries[2 * g + 1]) g = i;
    int r = (g + 1) % 3, b = (g + 2) % 3;
    if (primaries[2 * b] > primaries[2 * r]) std::swap(r, b);
    const int order[3] = {r, g, b};
    for (int i = 0; i < 3; ++i) {
        tags.masteringXy[2 * i] = primaries[2 * order[i]] * 0.00002f;
        tags.masteringXy[2 * i + 1] = primaries[2 * order[i] + 1] * 0.00002f;
    }
    tags.masteringXy[6] = white[0] * 0.00002f;
    tags.masteringXy[7] = white[1] * 0.00002f;
}

// OpenEXR's header: attributes of a name, a type, a size and that many bytes, up to an empty name (of several parts, the
// first's: its colours are to be the same in all of them).
void ExrLightTags(const uint8_t* d, size_t n, LightTags& tags)
{
    if (n < 9 || ReadLE32(d) != 20000630) return;
    const auto text = [&](size_t& p) -> const char* {
        const size_t at = p;
        while (p < n && d[p]) ++p;
        return p++ < n ? reinterpret_cast<const char*>(d + at) : nullptr;
    };
    const auto number = [&](size_t at) {
        float v;
        std::memcpy(&v, d + at, 4);
        return v;
    };
    for (size_t p = 8; p < n;) {
        const char* name = text(p);
        if (!name || !*name) return;
        const char* type = text(p);
        if (!type || p + 4 > n) return;
        const size_t size = ReadLE32(d + p);
        p += 4;
        if (size > n - p) return;
        if (!std::strcmp(name, "chromaticities") && size == 32) {
            tags.ownXy = true;
            for (int i = 0; i < 8; ++i) tags.xy[i] = number(p + 4 * i), tags.ownXy = tags.ownXy && std::isfinite(tags.xy[i]);
        } else if (!std::strcmp(name, "whiteLuminance") && size == 4) {
            const float v = number(p);
            if (std::isfinite(v) && v > 0) tags.whiteNits = v;
        }
        p += size;
    }
}

namespace {
void ReadTagsOf(const uint8_t* data, size_t size, const std::wstring& name, LightTags& tags)
{
    switch (DetectFormat(data, size, ExtensionOf(name))) {
    case FileFormat::JPEG: JpegLightTags(data, size, tags); break;
    case FileFormat::PNG: PngLightTags(data, size, tags); break;
    case FileFormat::AVIF: AvifLightTags(data, size, tags); break;
    case FileFormat::HEIF: HeifLightTags(data, size, tags); break;
    case FileFormat::JXL: JxlLightTags(data, size, tags); break;
    case FileFormat::EXR: ExrLightTags(data, size, tags); break;
    default: break;
    }
}
}  // namespace

void ReadLightTags(const std::wstring& path, uint32_t page, LightTags& tags)
{
    tags = LightTags();
    MappedFile f(path);
    if (!f.data) return;
    if (DetectFormat(f.data, f.size, ExtensionOf(path)) == FileFormat::COMIC) {  // the page's own
        ComicPage p;
        std::string err;
        if (ReadComicPage(f.data, f.size, path, page, p, err)) ReadTagsOf(p.data, p.size, p.name, tags);
        return;
    }
    ReadTagsOf(f.data, f.size, path, tags);
}

// --- what the pixels are -------------------------------------------------------------------------------------------

void MeasureLight(const Image& img, LightStats& out)
{
    out = LightStats();
    const LightKind kind = LightKindOf(img);
    if (!IsHdrKind(kind) || !img.width || !img.height || img.pixels.empty() || img.channels == 0) return;
    const ColorInfo signal = SignalOf(img);
    // The gain map's picture is in units of the display's SDR white, which stands for 203 nits here as in the other kinds.
    const double unit = kind == LightKind::ScRgb ? signal.linearNits : kind == LightKind::GainMap ? kSdrReferenceWhite : 1.0;
    out.white = kind == LightKind::Linear ? 1.0f : kSdrReferenceWhite;
    out.reduced = img.IsPreview();

    // PQ codes by a table. HLG: scene light by a table, then the display's light, which mixes the channels (BT.2100's OOTF
    // for a display of 1000 nits).
    const bool pq = kind == LightKind::Pq, hlg = kind == LightKind::Hlg;
    const double top = img.NominalMax();
    std::vector<float> table;
    if (pq || hlg) {
        ColorTransform t;
        t.transfer = pq ? SignalTransfer::PQ : SignalTransfer::HLG;
        table.resize(img.type == PixelType::F32 ? 65536 : size_t(top) + 1);
        ParallelRange(table.size(), 4096, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) table[i] = DecodeSignal(t, float(double(i) / double(table.size() - 1)));
        });
    }
    const bool p3 = signal.primaries == ColorInfo::kDisplayP3 || signal.primaries == ColorInfo::kDciP3;
    const float luma[3] = {signal.primaries == ColorInfo::kBT2020 ? 0.2627f : p3 ? 0.2290f : 0.2126f,
                           signal.primaries == ColorInfo::kBT2020 ? 0.6780f : p3 ? 0.6917f : 0.7152f,
                           signal.primaries == ColorInfo::kBT2020 ? 0.0593f : p3 ? 0.0793f : 0.0722f};

    const bool gray = img.srcChannels <= 2;
    const bool alpha = img.srcChannels == 2 || img.srcChannels == 4;
    const uint32_t ch = img.channels, ca = ch - 1;
    const float* const decode = table.empty() ? nullptr : table.data();
    const size_t lastCode = table.empty() ? 0 : table.size() - 1;
    const float scale = float(unit);
    const auto number = [](auto s) {
        if constexpr (std::is_same_v<decltype(s), float>) return std::isfinite(s) ? s : 0.0f;
        else return s;
    };
    const auto decoded = [&](auto s) -> float {
        if constexpr (std::is_same_v<decltype(s), float>) return decode[size_t(std::clamp(s, 0.0f, 1.0f) * 65535.0f + 0.5f)];
        else return decode[std::min(size_t(s), lastCode)];
    };
    const auto lightOf = [&](const auto* p) -> float {  // < 0: a pixel not to be seen
        if (alpha && !(p[ca] > 0)) return -1.0f;
        const auto a = number(p[0]), b = gray ? a : number(p[1]), c = gray ? a : number(p[2]);
        if (!hlg) {  // (the curve rises: the largest code is the brightest channel)
            const auto m = std::max(std::max(a, b), c);
            return decode ? decoded(m) : std::max(float(m) * scale, 0.0f);
        }
        const float r = decoded(a), g = gray ? r : decoded(b), bl = gray ? r : decoded(c);
        const float y = luma[0] * r + luma[1] * g + luma[2] * bl;
        return y > 0 ? kHlgNominalPeak * std::pow(y, 0.2f) * std::max(std::max(r, g), bl) : 0.0f;
    };

    // Every step'th pixel of every step'th row, each row from another column (no pattern of the picture's is followed).
    constexpr double kMost = 2097152;
    const uint32_t step = std::max(1u, uint32_t(std::ceil(std::sqrt(double(img.width) * img.height / kMost))));
    const size_t rowCount = (size_t(img.height) + step - 1) / step;
    // No more than these of a part's brightest can be among the 0.01 % over the peak.
    const size_t keep = rowCount * (size_t(img.width) / step + 1) / 10000 + 1;

    // The bin of a light without its logarithm: by the upper bits of its float (256 to a stop), then whether it is over
    // the one bin's end that may lie among those that share them.
    constexpr int kBins = (LightStats::kHighest - LightStats::kLowest) * LightStats::kPerStop, kShift = 15;
    std::array<float, size_t(kBins) + 1> ends;
    for (int i = 0; i <= kBins; ++i) ends[size_t(i)] = std::exp2(float(LightStats::kLowest) + float(i) / LightStats::kPerStop);
    const uint32_t firstKey = std::bit_cast<uint32_t>(ends[0]) >> kShift;
    std::vector<uint8_t> binOf((std::bit_cast<uint32_t>(ends[kBins]) >> kShift) - firstKey);
    static_assert(kBins <= 255);
    for (size_t i = 0; i < binOf.size(); ++i) {
        const float from = std::bit_cast<float>((uint32_t(i) + firstKey) << kShift);
        binOf[i] = uint8_t(std::upper_bound(ends.begin(), ends.end(), from) - ends.begin() - 1);
    }

    const float perWhite = 1.0f / out.white, overWhite = out.white * 1.001f;  // (not a white that is 203 but for its rounding)
    struct Part {
        uint64_t n = 0, over = 0;
        double sum = 0;
        std::array<uint32_t, size_t(kBins)> bins{};
        std::vector<float> brightest;  // its keep brightest pixels, and some that are not
        float from = -1;               // ... which are over this
    };
    const auto trim = [&](std::vector<float>& v) {
        if (v.size() <= keep) return;
        std::nth_element(v.begin(), v.begin() + ptrdiff_t(keep - 1), v.end(), std::greater<float>());
        v.resize(keep);
    };
    std::vector<Part> parts(std::clamp<size_t>(rowCount / 64, 1, std::min(MaxThreads(), 16u)));
    ChunkQueue queue(rowCount, std::max<size_t>(1, rowCount / (parts.size() * 4)));
    const auto rows = [&](const auto* first, Part& part) {
        using T = std::remove_const_t<std::remove_pointer_t<decltype(first)>>;
        for (size_t begin, end; queue.Take(begin, end);)
            for (size_t r = begin; r < end; ++r) {
                const T* const row = reinterpret_cast<const T*>(img.Row(uint32_t(r * step)));
                double sum = 0;
                for (uint32_t x = step > 1 ? uint32_t(uint64_t(r) * 7 % step) : 0; x < img.width; x += step) {
                    const float v = lightOf(row + size_t(x) * ch);
                    if (v < 0) continue;
                    ++part.n;
                    sum += v;
                    part.over += v > overWhite;
                    if (const float w = v * perWhite; w >= ends[0]) {
                        int bin = kBins - 1;
                        if (w < ends[kBins]) {
                            bin = binOf[(std::bit_cast<uint32_t>(w) >> kShift) - firstKey];
                            bin += w >= ends[size_t(bin) + 1];
                        }
                        ++part.bins[size_t(bin)];
                    }
                    if (v > part.from) {
                        part.brightest.push_back(v);
                        if (part.brightest.size() >= keep * 4 + 1024) {
                            trim(part.brightest);
                            part.from = part.brightest[keep - 1];
                        }
                    }
                }
                part.sum += sum;
            }
    };
    ParallelFor(parts.size(), [&](size_t i) {
        if (img.type == PixelType::U8) rows(static_cast<const uint8_t*>(nullptr), parts[i]);
        else if (img.type == PixelType::U16) rows(static_cast<const uint16_t*>(nullptr), parts[i]);
        else rows(static_cast<const float*>(nullptr), parts[i]);
        trim(parts[i].brightest);
    });
    Part all;
    out.bins.assign(size_t(kBins), 0);
    for (const Part& p : parts) {
        all.n += p.n;
        all.over += p.over;
        all.sum += p.sum;
        for (size_t i = 0; i < p.bins.size(); ++i) out.bins[i] += p.bins[i];
        all.brightest.insert(all.brightest.end(), p.brightest.begin(), p.brightest.end());
    }
    if (!all.n) return;
    out.average = float(all.sum / double(all.n));
    out.over = double(all.over) / double(all.n);
    std::vector<float>& light = all.brightest;
    const size_t skip = size_t(all.n / 10000);
    std::nth_element(light.begin(), light.begin() + ptrdiff_t(skip), light.end(), std::greater<float>());
    out.peak = light[skip];
    // The brightest pixel, where it is known: every pixel was looked at, or its brightest channel is the picture's largest
    // sample (not with HLG, whose light mixes the channels; not where pixels that are not seen count in the statistics).
    if (step == 1) {
        out.brightest = *std::max_element(light.begin(), light.begin() + ptrdiff_t(skip) + 1);
    } else if (img.statsValid && !hlg && !alpha) {
        float m = img.maxV[0];
        if (!gray) m = std::max({m, img.maxV[1], img.maxV[2]});
        if (std::isfinite(m)) out.brightest = std::max(pq ? table[size_t(std::clamp(m / top, 0.0, 1.0) * double(table.size() - 1) + 0.5)] : float(m * unit), out.peak);
    }
    out.valid = true;
}

LightInfo ReadLight(const Image& img, const std::wstring& path, uint32_t page)
{
    LightInfo info;
    const LightKind kind = LightKindOf(img);
    if (kind == LightKind::None) return info;
    const ColorProfile profile = ImageProfile(img);
    if (!path.empty()) ReadLightTags(path, page, info.tags);
    if (IsHdrKind(kind)) MeasureLight(img, info.stats);
    if (kind == LightKind::GainMap) {  // the file's own colours: its SDR picture's
        if (!img.icc.empty()) {
            Image base;  // (as ImageProfile names it where the SDR picture itself is shown)
            base.icc.Resize(img.icc.size());
            std::memcpy(base.icc.data(), img.icc.data(), img.icc.size());
            info.profile = ImageProfile(base).name;
            DescribeIcc(img.icc, info);
        } else {
            info.colours = CicpColours(img.color.primaries);
        }
    } else if (img.IsCmyk()) {
    } else if (!profile.icc.empty()) {
        DescribeIcc(profile.icc, info);
    } else if (!IsHdrKind(kind) && !img.color.Managed()) {  // sRGB taken for a picture that says nothing, or what it says
        const bool adobe = profile.key == "exif adobe rgb";
        info.colours = adobe ? std::wstring(L"Adobe RGB primaries, D65 white") : CicpColours(profile.primaries);
        info.curve = adobe ? std::wstring(L"gamma 2.2") : CicpCurve(img.color.IsLinear() ? uint8_t(ColorInfo::kLinear) : profile.transfer);
    }
    return info;
}

// --- the panel -----------------------------------------------------------------------------------------------------

std::vector<LightRow> LightRows(const Image& img, const ColorProfile& profile, const LightInfo* info)
{
    std::vector<LightRow> rows;
    const LightKind kind = LightKindOf(img);
    if (kind == LightKind::None) return rows;
    const auto add = [&](const wchar_t* label, std::wstring value) { rows.push_back({label, std::move(value)}); };
    if (img.IsCmyk()) {
        const std::wstring inks = CmykDescription(img);
        add(L"Colour", inks.rfind(L"CMYK", 0) == 0 ? inks : L"CMYK, " + inks);
        return rows;
    }
    const LightTags none;
    const LightTags& tags = info ? info->tags : none;
    bool byProfile = false;
    const ColorInfo signal = SignalOf(img, &byProfile);
    const bool gray = img.srcChannels <= 2, raw = StartsWith(img.format, "RAW");
    const bool jxl = StartsWith(img.format, "JPEG XL");

    // Range
    std::wstring curve = signal.Managed() && !img.icc.empty() && signal.transfer == ColorInfo::kUnspecified ? std::wstring() : CicpCurve(signal.transfer);
    switch (kind) {
    case LightKind::Pq: add(L"Range", std::wstring(L"HDR, PQ (ST 2084)") + (byProfile ? L" by its ICC profile, drawn as SDR" : L"")); break;
    case LightKind::Hlg:
        add(L"Range", std::wstring(L"HDR, HLG, counted for a 1000-nit display") + (byProfile ? L"; drawn as SDR, by its ICC profile" : L""));
        break;
    case LightKind::ScRgb: add(L"Range", jxl ? L"HDR, linear light taken as scRGB (1.0 = 80 nits)" : L"HDR, scRGB (linear light, 1.0 = 80 nits)"); break;
    case LightKind::GainMap: add(L"Range", L"HDR, the file's SDR picture brightened by its gain map"); break;
    case LightKind::Linear: {
        const bool over = img.statsValid && std::max({img.maxV[0], img.maxV[1], img.maxV[2]}) > 1.001f;
        add(L"Range", over ? L"HDR, linear light (1.0 taken as white, no scale in nits)" : L"linear light (1.0 taken as white, no scale in nits)");
        break;
    }
    default:
        if (gray && profile.icc.empty() && !signal.Tagged()) break;  // (a gray picture that says nothing may be anything)
        if (!signal.Managed()) curve = info ? info->curve : std::wstring();
        add(L"Range", L"SDR" + (curve.empty() ? std::wstring() : L", " + curve));
        break;
    }

    // Colour
    std::wstring colour = gray ? L"gray" : L"RGB";
    const auto more = [&](const std::wstring& s) { if (!s.empty()) colour += L", " + s; };
    if (kind == LightKind::Linear) {
        if (gray) {
        } else if (tags.ownXy) {
            const std::wstring own = NameColours(tags.xy.data());
            more(own);
            if (own != CicpColours(1)) colour += L" (drawn as if BT.709)";
        } else if (StartsWith(img.format, "OpenEXR") || img.color.primaries != ColorInfo::kUnspecified) {  // (OpenEXR's default)
            more(CicpColours(img.color.primaries == ColorInfo::kUnspecified ? uint8_t(1) : img.color.primaries));
        } else {
            more(L"primaries not given");
        }
    } else if (kind == LightKind::GainMap) {
        if (info && !info->profile.empty()) colour = info->profile + L" (ICC profile)";
        more(info ? info->colours : std::wstring());
    } else if (signal.Managed()) {
        const std::wstring named = CicpColours(signal.primaries);
        if (gray) {
        } else if (!named.empty()) {
            more(named);
        } else if (tags.ownXy) {
            more(NameColours(tags.xy.data()) + L" (drawn as if BT.709)");
        } else {
            more(L"primaries not given (drawn as if BT.709)");
        }
    } else {
        const bool taken = StartsWith(WideToUtf8(profile.from), "assumed");
        // (a RAW shown as the JPEG its camera put into it, or as that while it is developed)
        const bool camera = raw && (img.decoder.find("embedded picture") != std::string::npos || img.decoder.find("preview") != std::string::npos);
        const std::wstring from = raw && !camera ? L" (developed by Deneb)" : camera && taken ? L" (the camera's picture in the file)" : taken ? L" (no profile)" : profile.from == L"ICC profile" ? L" (ICC profile)"
                                : profile.from == L"CICP tag" ? L" (CICP tag)" : L" (named in its EXIF)";
        if (!gray) {
            colour = profile.name + from;
            more(info ? info->colours : std::wstring());
        } else if (taken) {
            colour = L"gray, drawn as sRGB (no profile)";
        } else if (profile.from == L"CICP tag") {
            colour += from;
        } else {  // (libjxl's gray profiles are called "Gray, sRGB curve")
            colour = (ToLower(profile.name).rfind(L"gray", 0) == 0 ? L"" : L"gray, ") + profile.name + from;
        }
    }
    add(L"Colour", colour);

    // The gain map, where the SDR picture is shown or made brighter with it.
    if (img.gainMap) {
        std::wstring s = kLater;
        if (info && !tags.gainMap) {
            s = L"its values cannot be read";
        } else if (info && !(tags.gainAlt > tags.gainBase)) {
            s = L"to an SDR picture: the one shown is the HDR one";
        } else if (info) {
            GainMapMeta m;
            m.baseHeadroom = tags.gainBase;
            m.altHeadroom = tags.gainAlt;
            const double shown = tags.gainBase + double(GainMapWeight(m, img.gainMapHeadroom)) * (tags.gainAlt - tags.gainBase);
            s = Stops(tags.gainAlt) + L" over SDR white (" + Nits(kSdrReferenceWhite * std::exp2(double(tags.gainAlt))) + L"), " + Utf8ToWide(tags.gainFrom);
            if (img.gainMap == 1) s += L"; shown on HDR displays";
            else if (shown < tags.gainAlt - 0.05) s += L"; " + Stops(shown) + L" on this display";
        }
        add(L"Gain map", s);
    }
    if (!IsHdrKind(kind)) return rows;

    // Measured
    if (!info || !info->stats.valid) {
        add(L"Measured", info ? L"nothing to measure" : kLater);
        if (!info) add(L"", kLater);
    } else {
        const LightStats& s = info->stats;
        const bool linear = kind == LightKind::Linear;
        const auto light = [&](double v) { return linear ? Number(v) : Nits(v); };
        const std::wstring white = linear ? L"1.0" : L"SDR white";
        const double stops = s.peak > 0 ? std::log2(double(s.peak) / s.white) : -99;
        std::wstring peak = L"peak " + light(s.peak);
        if (stops >= 0.05) peak += L", " + Stops(stops) + L" over " + white + (linear ? L"" : L" (203)");
        else if (stops > -0.05) peak += L", at " + white + (linear ? L"" : L" (203)");
        else if (stops > -98) peak += L", " + Stops(-stops).substr(1) + L" under " + white + (linear ? L"" : L" (203)");
        if (s.reduced) peak += L"; of the picture made smaller";
        add(L"Measured", peak);
        std::wstring rest = L"average " + light(s.average) + L", " + Percent(s.over) + L" of the picture over " + white;
        if (s.brightest > s.peak * 1.1f) rest += L", brightest pixel " + light(s.brightest);
        add(L"", rest);
    }

    // Declared
    const bool coded = kind == LightKind::Pq || kind == LightKind::Hlg;
    std::vector<std::wstring> said;
    if (tags.maxCll > 0 || tags.maxFall > 0) {
        std::wstring s = tags.maxCll > 0 ? L"MaxCLL " + Nits(tags.maxCll) : std::wstring();
        if (tags.maxFall > 0) s += (s.empty() ? L"" : L", ") + (L"MaxFALL " + Nits(tags.maxFall));
        said.push_back(s);
    }
    if (tags.intensityTarget > 0 && (coded || tags.intensityTarget != 255))
        said.push_back(L"intensity target " + Nits(tags.intensityTarget) + (coded ? L"" : L" for 1.0"));
    if (tags.mastering) {
        std::wstring s = L"mastering display";
        if (tags.masteringPeak > 0) s += L" " + (tags.masteringBlack > 0 ? Number(tags.masteringBlack) + L" to " : std::wstring()) + Nits(tags.masteringPeak);
        if (tags.masteringXy[1] > 0 && tags.masteringXy[7] > 0) s += L", " + NameColours(tags.masteringXy.data());
        said.push_back(s);
    }
    if (tags.whiteNits > 0) said.push_back(L"1.0 is " + Nits(tags.whiteNits) + L" (whiteLuminance)");
    if (said.empty() && coded) said.push_back(info ? L"no light levels in the file" : kLater);
    for (size_t i = 0; i < said.size(); ++i) add(i ? L"" : L"Declared", said[i]);
    return rows;
}

bool MakeLightCurve(const Image& img, const LightInfo& info, LightCurve& out)
{
    const LightKind kind = LightKindOf(img);
    const LightStats& s = info.stats;
    if (!IsHdrKind(kind) || !s.valid || !(s.peak > 0) || s.bins.empty()) return false;
    out = LightCurve();
    out.white = kind == LightKind::Linear ? L"1.0" : L"SDR";
    out.peak = float(std::log2(double(s.peak) / s.white));
    const LightTags& t = info.tags;
    const auto declared = [&](double nits, const wchar_t* name) {
        if (out.hasDeclared || !(nits > 0) || kind == LightKind::Linear) return;
        out.hasDeclared = true;
        out.declared = float(std::log2(nits / kSdrReferenceWhite));
        out.declaredName = name;
    };
    if (kind == LightKind::GainMap && t.gainMap) declared(kSdrReferenceWhite * std::exp2(double(t.gainAlt)), L"gain map");
    declared(t.maxCll, L"MaxCLL");
    if (kind == LightKind::Pq || kind == LightKind::Hlg) declared(t.intensityTarget, L"target");
    declared(t.masteringPeak, L"mastering");
    // From 10 stops under SDR white to PQ's 10,000 nits (linear light: 5 stops over, in whole stops), and as far as the light goes.
    out.first = float(LightStats::kLowest);
    out.last = kind == LightKind::Linear ? 5.0f : 5.625f;
    size_t used = s.bins.size();
    while (used && !s.bins[used - 1]) --used;
    const float end = out.first + float(used) / LightStats::kPerStop;
    if (end > out.last + 0.01f) out.last = std::ceil(end);
    const size_t count = std::min(s.bins.size(), size_t((out.last - out.first) * LightStats::kPerStop + 0.5f));
    // Each bin with half of its neighbours: an 8-bit or 10-bit curve's dark codes are wider than a bin.
    std::vector<float> h(count);
    float most = 0;
    for (size_t i = 0; i < count; ++i) {
        const float a = i ? float(s.bins[i - 1]) : 0.0f, b = float(s.bins[i]), c = i + 1 < s.bins.size() ? float(s.bins[i + 1]) : 0.0f;
        h[i] = std::sqrt(0.25f * a + 0.5f * b + 0.25f * c);
        most = std::max(most, h[i]);
    }
    if (most <= 0) return false;
    for (float& v : h) v /= most;
    out.heights = std::move(h);
    return true;
}

}  // namespace deneb
