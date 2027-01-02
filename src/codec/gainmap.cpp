// Gain maps: see gainmap.h. The JPEG containers are read here (the primary's MPF index or Google's GContainer for the
// second image, its hdrgm XMP or ISO 21496-1 segment for the metadata); AVIF's tmap item through libavif (avif.cpp).
#include "codec/gainmap.h"

#include "light.h"
#include "util.h"

#include <lcms2.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace deneb {

float GainMapWeight(const GainMapMeta& m, float headroom)
{
    // As ISO 21496-1 (and libavif's avifGetGainMapWeight): 0 at or below the base's headroom, 1 at or above the
    // alternate's. A base that is the HDR picture (alternate headroom below the base's) is never brightened here.
    if (!(m.altHeadroom > m.baseHeadroom)) return 0;
    return std::clamp((headroom - m.baseHeadroom) / (m.altHeadroom - m.baseHeadroom), 0.0f, 1.0f);
}

namespace {

constexpr uint64_t kMaxPixels = 64ull << 20;  // the rendition is 16 bytes a pixel: 1 GB at most

// --- JPEG -----------------------------------------------------------------------------------------------------

// fn(marker, payload, length) for each marker segment of the JPEG at d before its scan.
template <class F>
void ForEachSegment(const uint8_t* d, size_t n, F&& fn)
{
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return;
    size_t p = 2;
    while (p + 4 <= n) {
        if (d[p] != 0xFF) return;
        const uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }  // fill bytes
        if (m == 0xDA || m == 0xD9) return;
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD8)) { p += 2; continue; }
        const size_t len = ReadBE16(d + p + 2);
        if (len < 2 || len > n - p - 2) return;
        fn(m, d + p + 4, len - 2);
        p += 2 + len;
    }
}

constexpr char kXmpNs[] = "http://ns.adobe.com/xap/1.0/";
constexpr char kIsoNs[] = "urn:iso:std:iso:ts:21496:-1";

bool StartsWithZ(const uint8_t* p, size_t n, const char* s, size_t withNul)
{
    return n >= withNul && !std::memcmp(p, s, withNul);
}

struct JpegHeaders {
    std::string xmp;                                  // APP1: the XMP packet
    const uint8_t* iso = nullptr; size_t isoSize = 0;  // APP2: ISO 21496-1, after its URN
    const uint8_t* mpf = nullptr; size_t mpfSize = 0;  // APP2: the MP index (a TIFF structure, after "MPF\0")
};

JpegHeaders ReadHeaders(const uint8_t* d, size_t n)
{
    JpegHeaders h;
    ForEachSegment(d, n, [&](uint8_t m, const uint8_t* p, size_t len) {
        if (m == 0xE1 && h.xmp.empty() && StartsWithZ(p, len, kXmpNs, sizeof kXmpNs))
            h.xmp.assign(reinterpret_cast<const char*>(p) + sizeof kXmpNs, len - sizeof kXmpNs);
        else if (m == 0xE2 && !h.iso && StartsWithZ(p, len, kIsoNs, sizeof kIsoNs)) {
            h.iso = p + sizeof kIsoNs;
            h.isoSize = len - sizeof kIsoNs;
        } else if (m == 0xE2 && !h.mpf && len >= 12 && !std::memcmp(p, "MPF", 4)) {
            h.mpf = p + 4;
            h.mpfSize = len - 4;
        }
    });
    return h;
}

// The second image of an MP index (CIPA DC-007: offsets counted from the MP header, the "II*\0" / "MM\0*" after
// "MPF\0").
bool MpfSecondImage(const uint8_t* file, size_t n, const uint8_t* mpf, size_t mpfSize, const uint8_t*& out, size_t& outSize)
{
    const bool le = mpf[0] == 'I' && mpf[1] == 'I';
    if (!le && !(mpf[0] == 'M' && mpf[1] == 'M')) return false;
    auto u16 = [&](size_t o) -> uint32_t { return le ? ReadLE16(mpf + o) : ReadBE16(mpf + o); };
    auto u32 = [&](size_t o) -> uint32_t { return le ? ReadLE32(mpf + o) : ReadBE32(mpf + o); };
    const size_t ifd = u32(4);
    if (ifd > mpfSize - 2) return false;
    const uint32_t entries = u16(ifd);
    for (uint32_t i = 0; i < entries; ++i) {
        const size_t e = ifd + 2 + size_t(12) * i;
        if (e + 12 > mpfSize) return false;
        if (u16(e) != 0xB002) continue;  // MPEntry: 16 bytes an image
        const size_t bytes = u32(e + 4), at = u32(e + 8);
        if (bytes < 32 || at > mpfSize || bytes > mpfSize - at) return false;
        const size_t size = u32(at + 16 + 4), offset = u32(at + 16 + 8);
        const size_t header = size_t(mpf - file);
        if (!offset || offset >= n - header || size < 4 || size > n - header - offset) return false;
        out = file + header + offset;
        outSize = size;
        return out[0] == 0xFF && out[1] == 0xD8;
    }
    return false;
}

// The text of attribute name="..." (or '...') in xmp; npos: none.
size_t AttrValue(const std::string& xmp, const std::string& name)
{
    for (size_t p = xmp.find(name); p != std::string::npos; p = xmp.find(name, p + 1)) {
        size_t q = p + name.size();
        while (q < xmp.size() && (xmp[q] == ' ' || xmp[q] == '\t' || xmp[q] == '\r' || xmp[q] == '\n')) ++q;
        if (q + 1 < xmp.size() && xmp[q] == '=' && (xmp[q + 1] == '"' || xmp[q + 1] == '\'')) return q + 2;
    }
    return std::string::npos;
}

// Google's GContainer: the item whose semantic is GainMap, appended to the primary, its Length bytes at the end.
bool ContainerGainMap(const uint8_t* file, size_t n, const std::string& xmp, const uint8_t*& out, size_t& outSize)
{
    for (size_t p = xmp.find("GainMap"); p != std::string::npos; p = xmp.find("GainMap", p + 1)) {
        if (p < 2 || (xmp[p - 1] != '"' && xmp[p - 1] != '\'')) continue;  // Item:Semantic="GainMap"
        const size_t li = xmp.rfind('<', p);
        const size_t end = xmp.find('>', p);
        if (li == std::string::npos || end == std::string::npos) continue;
        const std::string item = xmp.substr(li, end - li);
        const size_t v = AttrValue(item, "Item:Length");
        if (v == std::string::npos) continue;
        const size_t len = std::strtoull(item.c_str() + v, nullptr, 10);
        if (len < 4 || len >= n) return false;
        out = file + n - len;
        outSize = len;
        return out[0] == 0xFF && out[1] == 0xD8;
    }
    return false;
}

// Up to three numbers of an hdrgm property: an attribute, or an element holding one value or an rdf:Seq of them.
int XmpNumbers(const std::string& xmp, const char* name, float out[3])
{
    const size_t v = AttrValue(xmp, name);
    if (v != std::string::npos) {
        out[0] = std::strtof(xmp.c_str() + v, nullptr);
        return 1;
    }
    const std::string open = std::string("<") + name + ">", close = std::string("</") + name + ">";
    const size_t p = xmp.find(open);
    const size_t end = p == std::string::npos ? p : xmp.find(close, p);
    if (end == std::string::npos) return 0;
    int k = 0;
    for (size_t q = xmp.find("<rdf:li", p); k < 3 && q != std::string::npos && q < end; q = xmp.find("<rdf:li", q + 1)) {
        const size_t gt = xmp.find('>', q);
        if (gt == std::string::npos || gt > end) break;
        out[k++] = std::strtof(xmp.c_str() + gt + 1, nullptr);
    }
    if (!k) {
        out[0] = std::strtof(xmp.c_str() + p + open.size(), nullptr);
        k = 1;
    }
    return k;
}

void Spread(float v[3], int n)
{
    for (int c = n; c < 3; ++c) v[c] = v[0];
}

// Adobe's gain map XMP (hdrgm:, as UltraHDR writes it too).
bool ParseHdrgm(const std::string& xmp, GainMapMeta& m)
{
    if (xmp.find("hdrgm:") == std::string::npos) return false;
    float v[3];
    int n;
    if (!(n = XmpNumbers(xmp, "hdrgm:GainMapMax", v))) return false;  // the one value it must give
    std::copy(v, v + 3, m.gainMax), Spread(m.gainMax, n);
    if ((n = XmpNumbers(xmp, "hdrgm:GainMapMin", v))) std::copy(v, v + 3, m.gainMin), Spread(m.gainMin, n);
    if ((n = XmpNumbers(xmp, "hdrgm:Gamma", v))) std::copy(v, v + 3, m.gamma), Spread(m.gamma, n);
    if ((n = XmpNumbers(xmp, "hdrgm:OffsetSDR", v))) std::copy(v, v + 3, m.baseOffset), Spread(m.baseOffset, n);
    if ((n = XmpNumbers(xmp, "hdrgm:OffsetHDR", v))) std::copy(v, v + 3, m.altOffset), Spread(m.altOffset, n);
    m.baseHeadroom = XmpNumbers(xmp, "hdrgm:HDRCapacityMin", v) ? v[0] : 0;
    m.altHeadroom = XmpNumbers(xmp, "hdrgm:HDRCapacityMax", v) ? v[0] : *std::max_element(m.gainMax, m.gainMax + 3);
    const size_t hdr = AttrValue(xmp, "hdrgm:BaseRenditionIsHDR");
    if (hdr != std::string::npos && (xmp[hdr] == 'T' || xmp[hdr] == 't')) std::swap(m.baseHeadroom, m.altHeadroom);
    m.from = "hdrgm XMP";
    return true;
}

// ISO 21496-1's binary metadata (JPEG APP2 after the URN; AVIF's tmap item holds the same after a version byte):
// minimum and writer version, flags, then fractions, each with a denominator of its own or one common to all.
bool ParseIso(const uint8_t* p, size_t n, GainMapMeta& m)
{
    if (n < 5 || ReadBE16(p) != 0) return false;  // minimum_version 0: the one there is
    size_t q = 4;
    const uint8_t flags = p[q++];
    const int channels = (flags & 0x80) ? 3 : 1;
    const bool common = (flags & 0x08) != 0;
    const bool backward = (flags & 0x04) != 0;
    auto u32 = [&](uint32_t& v) {
        if (q + 4 > n) return false;
        v = ReadBE32(p + q);
        q += 4;
        return true;
    };
    uint32_t den = 0, num = 0, d = 0;
    if (common && !u32(den)) return false;
    // A numerator (signed or not) and its denominator: a value.
    auto value = [&](float& out, bool isSigned) {
        if (!u32(num)) return false;
        if (common) d = den;
        else if (!u32(d)) return false;
        if (!d) return false;
        out = float(isSigned ? double(int32_t(num)) / d : double(num) / d);
        return true;
    };
    if (!value(m.baseHeadroom, false) || !value(m.altHeadroom, false)) return false;
    for (int c = 0; c < channels; ++c)
        if (!value(m.gainMin[c], true) || !value(m.gainMax[c], true) || !value(m.gamma[c], false) || !value(m.baseOffset[c], true) ||
            !value(m.altOffset[c], true))
            return false;
    Spread(m.gainMin, channels), Spread(m.gainMax, channels), Spread(m.gamma, channels);
    Spread(m.baseOffset, channels), Spread(m.altOffset, channels);
    m.useBaseColorSpace = (flags & 0x40) != 0;
    if (backward) std::swap(m.baseHeadroom, m.altHeadroom);
    m.from = "ISO 21496-1";
    return true;
}

struct JpegGainMap {
    const uint8_t* data = nullptr;  // the second JPEG: the map
    size_t size = 0;
};

// The map of a JPEG whose primary says it has one (hdrgm:Version in its XMP, or an ISO 21496-1 segment), found by
// its MP index or GContainer directory.
bool FindJpegGainMap(const uint8_t* d, size_t n, JpegGainMap& gm)
{
    const JpegHeaders h = ReadHeaders(d, n);
    const bool says = h.iso || (h.xmp.find("hdrgm:Version") != std::string::npos);
    if (!says) return false;
    return (h.mpf && MpfSecondImage(d, n, h.mpf, h.mpfSize, gm.data, gm.size)) || ContainerGainMap(d, n, h.xmp, gm.data, gm.size);
}

bool JpegGainMapMeta(const uint8_t* file, size_t n, const JpegGainMap& gm, GainMapMeta& m)
{
    const JpegHeaders g = ReadHeaders(gm.data, gm.size);
    if (ParseHdrgm(g.xmp, m)) return true;
    if (g.iso && ParseIso(g.iso, g.isoSize, m)) return true;
    return ParseHdrgm(ReadHeaders(file, n).xmp, m);  // (a writer that put it on the primary)
}

// --- the rendition ------------------------------------------------------------------------------------------------

// RGB -> XYZ of CICP primaries (1 BT.709, 9 BT.2020, 11 DCI-P3, 12 Display P3), from their chromaticities.
bool PrimariesToXyz(uint8_t code, double m[3][3])
{
    double xy[8];
    switch (code) {
    case 1: { const double v[8] = {0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.3127, 0.3290}; std::copy(v, v + 8, xy); break; }
    case 9: { const double v[8] = {0.708, 0.292, 0.170, 0.797, 0.131, 0.046, 0.3127, 0.3290}; std::copy(v, v + 8, xy); break; }
    case 11: { const double v[8] = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.314, 0.351}; std::copy(v, v + 8, xy); break; }
    case 12: { const double v[8] = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290}; std::copy(v, v + 8, xy); break; }
    default: return false;
    }
    double p[3][3];  // columns: the primaries' XYZ at Y = 1
    for (int i = 0; i < 3; ++i) {
        const double x = xy[2 * i], y = xy[2 * i + 1];
        p[0][i] = x / y, p[1][i] = 1, p[2][i] = (1 - x - y) / y;
    }
    const double W[3] = {xy[6] / xy[7], 1, (1 - xy[6] - xy[7]) / xy[7]};
    // Scales s with p * s = W (Cramer's rule).
    const double det = p[0][0] * (p[1][1] * p[2][2] - p[1][2] * p[2][1]) - p[0][1] * (p[1][0] * p[2][2] - p[1][2] * p[2][0]) +
                       p[0][2] * (p[1][0] * p[2][1] - p[1][1] * p[2][0]);
    double s[3];
    for (int i = 0; i < 3; ++i) {
        double a[3][3];
        std::memcpy(a, p, sizeof a);
        for (int r = 0; r < 3; ++r) a[r][i] = W[r];
        s[i] = (a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0])) / det;
    }
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) m[r][c] = p[r][c] * s[c];
    return true;
}

void Invert3(const double a[3][3], double o[3][3])
{
    const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                       a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    o[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) / det;
    o[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det;
    o[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det;
    o[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) / det;
    o[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det;
    o[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det;
    o[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) / det;
    o[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det;
    o[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det;
}

// Linear light of a CICP transfer's signal (as libavif makes it of an SDR base): sRGB, BT.709's, linear, gamma 2.2 / 2.8.
float SignalToLinear(uint8_t transfer, float v)
{
    switch (transfer) {
    case 8: return v;
    case 1: case 6: case 14: case 15: return v < 0.08145f ? v / 4.5f : std::pow((v + 0.099f) / 1.099f, 1.0f / 0.45f);
    case 4: return std::pow(v, 2.2f);
    case 5: return std::pow(v, 2.8f);
    default: return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    }
}

const Buffer& Linear2020Icc()
{
    static const Buffer icc = [] {
        const double white[2] = {0.3127, 0.3290}, prim[6] = {0.708, 0.292, 0.170, 0.797, 0.131, 0.046};
        return MakeGammaIcc(white, prim, 1.0, "Linear BT.2020");
    }();
    return icc;
}

// The base's pixels as linear light into out (RGBA float; alpha left): through its ICC profile to linear BT.2020, or
// by its CICP transfer in its own primaries. false: the profile could not be read.
bool LinearizeBase(const Image& base, const Buffer& icc, Image& out)
{
    const uint32_t w = base.width, h = base.height;
    if (!icc.empty()) {
        cmsHPROFILE in = cmsOpenProfileFromMem(icc.data(), cmsUInt32Number(icc.size()));
        const Buffer& lin = Linear2020Icc();
        cmsHPROFILE to = lin.empty() ? nullptr : cmsOpenProfileFromMem(lin.data(), cmsUInt32Number(lin.size()));
        cmsHTRANSFORM t = nullptr;
        if (in && to && cmsGetColorSpace(in) == cmsSigRgbData)
            t = cmsCreateTransform(in, base.type == PixelType::U16 ? TYPE_RGBA_16 : TYPE_RGBA_8, to, TYPE_RGBA_FLT,
                                   INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOCACHE);
        if (in) cmsCloseProfile(in);
        if (to) cmsCloseProfile(to);
        if (!t) return false;
        const bool widen = base.type == PixelType::U16 && base.bitDepth < 16;
        const uint32_t top = (1u << std::max(base.bitDepth, 1u)) - 1;
        ParallelRange(h, 16, [&](size_t y0, size_t y1) {
            std::vector<uint16_t> wide(widen ? size_t(w) * 4 : 0);
            for (size_t y = y0; y < y1; ++y) {
                const void* src = base.Row(uint32_t(y));
                if (widen) {  // (10 / 12-bit samples to the 16 bits lcms reads)
                    const uint16_t* s = static_cast<const uint16_t*>(src);
                    for (size_t i = 0; i < wide.size(); ++i) wide[i] = uint16_t((std::min<uint32_t>(s[i], top) * 65535u + top / 2) / top);
                    src = wide.data();
                }
                cmsDoTransform(t, src, out.Row(uint32_t(y)), w);
            }
        });
        cmsDeleteTransform(t);
        return true;
    }
    const uint32_t codes = base.type == PixelType::U16 ? 1u << std::min(base.bitDepth, 16u) : 256u;
    const float maxV = float(codes - 1);
    std::vector<float> lut(base.type == PixelType::U16 ? 65536 : 256);
    for (size_t i = 0; i < lut.size(); ++i) lut[i] = SignalToLinear(base.color.transfer, std::min(float(i), maxV) / maxV);
    ParallelRange(h, 16, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            float* o = reinterpret_cast<float*>(out.Row(uint32_t(y)));
            if (base.type == PixelType::U16) {
                const uint16_t* s = reinterpret_cast<const uint16_t*>(base.Row(uint32_t(y)));
                for (uint32_t x = 0; x < w; ++x)
                    for (int c = 0; c < 3; ++c) o[4 * x + c] = lut[s[4 * x + c]];
            } else {
                const uint8_t* s = base.Row(uint32_t(y));
                for (uint32_t x = 0; x < w; ++x)
                    for (int c = 0; c < 3; ++c) o[4 * x + c] = lut[s[4 * x + c]];
            }
        }
    });
    return true;
}

struct Rendition {
    uint8_t primaries = 1;  // of the result (CICP)
    bool viaIcc = false;
};

// img (the base) becomes the HDR rendition: false and img untouched when it cannot (err says why).
bool MakeRendition(Image& img, const Buffer& icc, const Image& map, const GainMapMeta& m, float weight, float whiteNits,
                   int mapChannels, std::string& err)
{
    if (img.channels != 4 || (img.type != PixelType::U8 && img.type != PixelType::U16)) {
        err = "not an RGB picture of 8 or 16 bits";
        return false;
    }
    if (uint64_t(img.width) * img.height > kMaxPixels) {
        err = "over 64 MP";
        return false;
    }
    auto out = std::make_shared<Image>();
    out->Allocate(img.width, img.height, img.srcChannels == 4 ? 4 : 3, PixelType::F32, 32);
    Rendition r;
    r.viaIcc = !icc.empty();
    if (!LinearizeBase(img, icc, *out)) {
        if (!r.viaIcc) { err = "its colours cannot be made linear"; return false; }
        r.viaIcc = false;  // a profile lcms does not take: the CICP (or sRGB) then
        if (!LinearizeBase(img, Buffer(), *out)) { err = "its colours cannot be made linear"; return false; }
    }
    // The primaries the map applies in, and the matrix there from the base's (none when they are the same).
    uint8_t basePrim = r.viaIcc ? 9 : img.color.primaries;
    double toXyz[3][3];
    if (!PrimariesToXyz(basePrim, toXyz)) basePrim = 1;
    uint8_t mathPrim = basePrim;
    if (!r.viaIcc && !m.useBaseColorSpace && m.altPrimaries != basePrim && PrimariesToXyz(m.altPrimaries, toXyz)) mathPrim = m.altPrimaries;
    float toMath[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    const bool convert = mathPrim != basePrim;
    if (convert) {
        double a[3][3], b[3][3], bi[3][3];
        PrimariesToXyz(basePrim, a);
        PrimariesToXyz(mathPrim, b);
        Invert3(b, bi);
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) toMath[i][j] = float(bi[i][0] * a[0][j] + bi[i][1] * a[1][j] + bi[i][2] * a[2][j]);
    }
    r.primaries = mathPrim;

    // The gain of each channel against the map's value (its encoding: 0..1), in a table read between its entries.
    constexpr int kSteps = 4096;
    std::vector<float> gain(size_t(3) * (kSteps + 2));
    for (int c = 0; c < 3; ++c)
        for (int i = 0; i <= kSteps + 1; ++i) {
            const float e = std::min(float(i) / kSteps, 1.0f);
            const float g = m.gamma[c] > 0 ? std::pow(e, 1.0f / m.gamma[c]) : e;
            const float log2Gain = m.gainMin[c] + (m.gainMax[c] - m.gainMin[c]) * g;
            gain[size_t(c) * (kSteps + 2) + i] = std::exp2(log2Gain * weight);
        }
    // The map scaled to the picture (bilinear, at pixel centres, as libavif scales it), its value as 0..1.
    const uint32_t W = img.width, H = img.height, mw = map.width, mh = map.height;
    std::vector<uint32_t> x0(W), x1(W);
    std::vector<float> fx(W);
    for (uint32_t x = 0; x < W; ++x) {
        const float g = std::clamp((x + 0.5f) * mw / W - 0.5f, 0.0f, float(mw - 1));
        x0[x] = uint32_t(g), x1[x] = std::min(x0[x] + 1, mw - 1), fx[x] = g - float(x0[x]);
    }
    const float mapScale = map.type == PixelType::U16 ? 1.0f / float((1u << std::min(map.bitDepth, 16u)) - 1) : 1.0f / 255;
    const uint32_t mc = map.channels;
    auto mapAt = [&](uint32_t x, uint32_t y, uint32_t c) -> float {
        return map.type == PixelType::U16 ? float(reinterpret_cast<const uint16_t*>(map.Row(y))[size_t(x) * mc + c])
                                          : float(map.Row(y)[size_t(x) * mc + c]);
    };
    const bool alpha = img.srcChannels == 4;
    const float alphaScale = img.type == PixelType::U16 ? 1.0f / float((1u << std::min(img.bitDepth, 16u)) - 1) : 1.0f / 255;
    ParallelRange(H, 8, [&](size_t ya, size_t yb) {
        for (size_t y = ya; y < yb; ++y) {
            const float gy = std::clamp((y + 0.5f) * mh / H - 0.5f, 0.0f, float(mh - 1));
            const uint32_t y0 = uint32_t(gy), y1 = std::min(y0 + 1, mh - 1);
            const float fy = gy - float(y0);
            float* o = reinterpret_cast<float*>(out->Row(uint32_t(y)));
            for (uint32_t x = 0; x < W; ++x) {
                float v[3] = {o[4 * x], o[4 * x + 1], o[4 * x + 2]};
                if (convert) {
                    const float t[3] = {v[0], v[1], v[2]};
                    for (int i = 0; i < 3; ++i) v[i] = toMath[i][0] * t[0] + toMath[i][1] * t[1] + toMath[i][2] * t[2];
                }
                for (int c = 0; c < 3; ++c) {
                    const uint32_t mcI = mapChannels == 3 ? uint32_t(c) : 0;
                    const float top = mapAt(x0[x], y0, mcI) + (mapAt(x1[x], y0, mcI) - mapAt(x0[x], y0, mcI)) * fx[x];
                    const float bottom = mapAt(x0[x], y1, mcI) + (mapAt(x1[x], y1, mcI) - mapAt(x0[x], y1, mcI)) * fx[x];
                    const float e = std::clamp((top + (bottom - top) * fy) * mapScale, 0.0f, 1.0f) * kSteps;
                    const int i = int(e);
                    const float* tab = gain.data() + size_t(c) * (kSteps + 2);
                    const float g = tab[i] + (tab[i + 1] - tab[i]) * (e - float(i));
                    v[c] = (v[c] + m.baseOffset[c]) * g - m.altOffset[c];
                }
                o[4 * x] = v[0], o[4 * x + 1] = v[1], o[4 * x + 2] = v[2];
                if (alpha) {
                    o[4 * x + 3] = img.type == PixelType::U16 ? reinterpret_cast<const uint16_t*>(img.Row(uint32_t(y)))[4 * x + 3] * alphaScale
                                                              : img.Row(uint32_t(y))[4 * x + 3] * alphaScale;
                } else {
                    o[4 * x + 3] = 1.0f;
                }
            }
        }
    });

    // The base goes aside (Save and Copy write it), the rendition takes its place.
    auto base = std::make_shared<Image>();
    base->Shape(img.width, img.height, img.srcChannels, img.type, img.bitDepth);
    base->pixels = std::move(img.pixels);
    base->color = img.color;
    base->format = img.format;
    base->details = img.details;
    base->decoder = img.decoder;
    base->orientation = img.orientation;
    base->gainMap = 1;
    img.Shape(img.width, img.height, alpha ? 4 : 3, PixelType::F32, 32);
    img.pixels = std::move(out->pixels);
    img.color = ColorInfo{};
    img.color.primaries = r.primaries;
    img.color.transfer = ColorInfo::kLinear;
    img.color.linearNits = whiteNits > 0 ? whiteNits : 203.0f;
    img.sdrBase = std::move(base);
    return true;
}

void AddDetail(Image& img, const std::string& s)
{
    img.details += (img.details.empty() ? "" : ", ") + s;
}

}  // namespace

void JpegLightTags(const uint8_t* data, size_t size, LightTags& tags)
{
    JpegGainMap map;
    GainMapMeta m;
    if (!FindJpegGainMap(data, size, map) || !JpegGainMapMeta(data, size, map, m)) return;
    tags.gainMap = true;
    tags.gainBase = m.baseHeadroom;
    tags.gainAlt = m.altHeadroom;
    tags.gainFrom = m.from;
}

void ApplyGainMap(const uint8_t* data, size_t size, FileFormat f, Image& img, const DecodeOptions& opt)
{
    JpegGainMap jpeg;
    if (f == FileFormat::JPEG) {
        if (!FindJpegGainMap(data, size, jpeg)) return;
        img.gainMap = 1;
    } else if (f != FileFormat::AVIF || !img.gainMap) {
        return;
    }
    img.gainMapHeadroom = opt.hdrHeadroom;
    if (opt.hdrHeadroom <= 0 || img.IsPreview() || img.animated || img.IsRawBayer() || img.IsCmyk() || img.isGray) {
        AddDetail(img, "gain map (the SDR picture shown)");
        return;
    }
    const double t0 = NowMs();
    GainMapMeta meta;
    Image map;
    std::string err;
    bool ok = false;
    if (f == FileFormat::JPEG) {
        if (!JpegGainMapMeta(data, size, jpeg, meta)) {
            err = "its metadata not read";
        } else if (GainMapWeight(meta, opt.hdrHeadroom) > 0) {
            ok = DecodeJpeg(jpeg.data, jpeg.size, map, err);
            if (ok) ApplyOrientation(map, img.orientation);  // (the base's EXIF turn, which its decode applied)
        }
    } else {
        ok = AvifGainMap(data, size, map, meta, err);
    }
    const float weight = GainMapWeight(meta, opt.hdrHeadroom);
    if (err.empty() && weight <= 0) {
        AddDetail(img, Format("gain map (none of it below %.1f stops of headroom)", meta.baseHeadroom));
        return;
    }
    // The map's channels: one for a gray map (its value for all three), else its own for each.
    const int mapChannels = map.srcChannels >= 3 && !map.isGray ? 3 : 1;
    Buffer icc;
    if (ok) {
        SourceMeta sm;
        if (f == FileFormat::JPEG) JpegSourceMeta(data, size, sm);
        else AvifSourceMeta(data, size, sm);
        icc = std::move(sm.icc);
        ok = MakeRendition(img, icc, map, meta, weight, opt.hdrWhiteNits, mapChannels, err);
    }
    if (!ok) {
        Log("gain map not applied: %s", err.c_str());
        AddDetail(img, "gain map not applied (" + err + ")");
        return;
    }
    img.gainMap = 2;
    AddDetail(img, Format("HDR from its gain map (%s, %.1f of %.1f stops)", meta.from, weight * (meta.altHeadroom - meta.baseHeadroom) + meta.baseHeadroom,
                          meta.altHeadroom));
    Log("gain map applied (%s, weight %.2f for %.2f stops, map %ux%u) in %.1f ms", meta.from, weight, opt.hdrHeadroom, map.width, map.height,
        NowMs() - t0);
}

}  // namespace deneb
