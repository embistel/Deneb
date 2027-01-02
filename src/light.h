#pragma once
// What the info panel says of a picture's range and colours: SDR or HDR and by which curve, its primaries and white, how
// bright it is, and for an HDR one how its light is spread. Two kinds of values, always kept apart:
//  - declared: what the file says of itself (LightTags: MaxCLL, the mastering display, JPEG XL's intensity target, a gain
//    map's headroom, OpenEXR's chromaticities). Read from its headers; the decoders do not hand them on.
//  - measured: from the pixels (LightStats). A pixel's light is that of its brightest channel, in the picture's own
//    primaries (a gain map's picture: in those its codec made it in), in nits (cd/m²), as MaxCLL has it (CTA-861.3).
//    Counted from SDR white, 203 nits (BT.2408).
// Nothing here is on the way to the first frame: the viewer asks for it on a thread of its own, for the panel alone: once
// the picture is there, and for the neighbours read ahead (App::NextLight).
#include "colorprofile.h"
#include "image.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace deneb {

struct LightTags {
    float maxCll = 0, maxFall = 0;            // nits (0: not given)
    bool mastering = false;                   // a mastering display (ST 2086): its light and its colours
    float masteringPeak = 0, masteringBlack = 0;
    std::array<float, 8> masteringXy{};       // red, green, blue and white, CIE xy
    float intensityTarget = 0;                // JPEG XL: nits of its brightest code (255, the encoder's default, for SDR)
    bool gainMap = false;                     // a gain map's metadata (codec/gainmap.h), in stops over SDR white
    float gainBase = 0, gainAlt = 0;
    std::string gainFrom;                     // "ISO 21496-1", "hdrgm XMP", "tmap item"
    bool ownXy = false;                       // primaries and white given as numbers (OpenEXR, JPEG XL)
    std::array<float, 8> xy{};
    float whiteNits = 0;                      // OpenEXR's whiteLuminance: nits of 1.0
};

struct LightStats {
    bool valid = false;
    float white = 0;        // SDR white in the units below: 203 nits, or 1.0 for linear light with no scale
    float peak = 0;         // all but the brightest 0.01 % of the pixels stay under it
    float brightest = 0;    // the brightest pixel there is (0: not known, where not every pixel was looked at)
    float average = 0;      // of all pixels
    double over = 0;        // the share of the pixels over SDR white, 0..1
    bool reduced = false;   // measured on a picture made smaller (Image::tiles)
    // How many pixels lie where, kPerStop bins a stop from kLowest stops under SDR white up (black is in none).
    static constexpr int kPerStop = 8, kLowest = -10, kHighest = 16;
    std::vector<uint32_t> bins;
};

struct LightInfo {
    LightTags tags;
    LightStats stats;
    // Of an ICC profile or a CICP tag: "BT.709 primaries, D65 white" and "sRGB curve" (empty: it does not say).
    std::wstring colours, curve;
    std::wstring profile;  // LightKind::GainMap: its SDR picture's ICC profile by name (empty: none)
};

// What kind of light the samples are.
enum class LightKind {
    None,       // measured data with no colours of its own (FITS, DICOM, a depth channel): nothing is said
    Sdr,
    Pq, Hlg,
    ScRgb,      // linear light, 1.0 = 80 nits
    GainMap,    // the HDR picture made with the file's gain map (an HDR display)
    Linear,     // linear light with no scale in nits (OpenEXR, Radiance, PFM)
};
LightKind LightKindOf(const Image& img);
inline bool IsHdrKind(LightKind k) { return k != LightKind::None && k != LightKind::Sdr; }

// The headers of the file at path (a comic's page; nothing for formats without any of it). Any thread.
void ReadLightTags(const std::wstring& path, uint32_t page, LightTags& tags);
// The pixels of an HDR picture (IsHdrKind), at most some 2 million of them, spread evenly, counted on the shared pool.
void MeasureLight(const Image& img, LightStats& out);
// Both, and what its colour profile means.
LightInfo ReadLight(const Image& img, const std::wstring& path, uint32_t page);

// The panel's lines: a label (empty: more of the line before) and its text. info null: not read yet, its values an
// ellipsis, in as many lines as there will be.
struct LightRow {
    std::wstring label, value;
};
std::vector<LightRow> LightRows(const Image& img, const ColorProfile& profile, const LightInfo* info);

// The light's spread as a curve to draw: a height (0..1, the square root of the count) for each bin from first stops to
// last, and where the measured peak and the declared one lie. False: nothing to draw.
struct LightCurve {
    std::vector<float> heights;
    float first = 0, last = 0;              // stops from SDR white
    float peak = 0;                         // the measured peak, in stops
    bool hasDeclared = false;
    float declared = 0;                     // the file's, in stops
    std::wstring declaredName;              // "MaxCLL", "target", "mastering", "gain map"
    std::wstring white;                     // what 0 stops is: "SDR", "1.0"
};
bool MakeLightCurve(const Image& img, const LightInfo& info, LightCurve& out);

// codec/*.cpp: the format's part of ReadLightTags.
void PngLightTags(const uint8_t* data, size_t size, LightTags& tags);
void AvifLightTags(const uint8_t* data, size_t size, LightTags& tags);
void HeifLightTags(const uint8_t* data, size_t size, LightTags& tags);
void JxlLightTags(const uint8_t* data, size_t size, LightTags& tags);
void JpegLightTags(const uint8_t* data, size_t size, LightTags& tags);  // (gainmap.cpp)
void ExrLightTags(const uint8_t* data, size_t size, LightTags& tags);
// ST 2086's numbers as PNG (mDCV), HEVC and AV1 files hold them: three primaries in any order and the white in steps of
// 0.00002, the peak and the black in steps of 0.0001 nits.
void SetMastering(LightTags& tags, const uint16_t primaries[6], const uint16_t white[2], uint32_t peak, uint32_t black);

}  // namespace deneb
