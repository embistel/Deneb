#pragma once
// Colour management of the picture on screen: the image's colour profile converted to the monitor's (lcms2).
//  - The image's profile: its ICC profile (Image::icc, from the file), else its CICP tag (primaries and transfer, as
//    PNG cICP, AVIF / HEIF nclx and JPEG XL give it), else, for a camera JPEG, the Adobe RGB its EXIF names (made by
//    lcms with the conversion, beside the first frame), else sRGB, which an untagged image is taken to be. A PNG's cICP
//    goes before its ICC profile (as the PNG specification has it). Linear data (EXR, float files) stays sRGB: it
//    is shown through its display window as before. PQ / HLG / BT.2020 images come out of their own transform
//    (color.h) as sRGB: they are converted from sRGB.
//  - The monitor's: the ICC profile Windows colour management gives it, unless Windows converts the frame itself
//    (HDR, or Auto Colour Management on an SDR monitor): sRGB then, as for a monitor without a profile. A picture in colours
//    sRGB does not have goes there in the monitor's own, handed to Windows in scRGB (WideDisplayColor).
// The conversion is a table of 65 x 65 x 65 RGB nodes, made once per pair of profiles: the image shader looks it up
// after the display window, the CPU first frame (gdiview.cpp) too. Two profiles that are the same (sRGB on an sRGB
// monitor) need none: the image is drawn as stored, bit for bit.
#include "color.h"
#include "image.h"
#include "util.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace deneb {

struct ColorProfile {
    Buffer icc;            // the ICC profile (empty: none, CICP or sRGB)
    uint8_t primaries = 1, transfer = 13;  // CICP when icc is empty (1, 13: sRGB)
    std::wstring name;     // what the info panel calls it: the profile's description, "Display P3", "sRGB"
    std::wstring from;     // where it came from: "ICC profile", "CICP tag", "assumed", "after tone mapping"
    std::string key;       // its identity (cache key): "srgb", "cicp 12 13", "icc <hash>", "exif adobe rgb"
    bool IsSrgb() const { return key == "srgb"; }
};

// The profile of img's colours, as above. The ICC profile is taken when its colour space is the image's (RGB for a
// colour image or a gray one, gray for a gray one), else the image is sRGB. An HDR / BT.2020 image (Managed()) is
// what the shader's transform makes of it: sRGB, or BT.2020 with the sRGB curve when wideManaged (color.h).
ColorProfile ImageProfile(const Image& img, bool wideManaged = false);
struct SourceMeta;  // codec.h
// What Save, Copy and Batch write from a camera JPEG that names Adobe RGB in its EXIF only (Image::exifSpace): an
// Adobe RGB ICC profile in meta, so a PNG, WebP or TIFF made from it keeps what its colours mean. Nothing for one
// that carries a profile, names sRGB or is not a JPEG.
void AddExifSpaceIcc(SourceMeta& meta, const std::wstring& file);
// An ICC profile's description (its 'desc' tag), empty when it has none or is not a profile.
std::wstring IccDescription(const uint8_t* icc, size_t size);

// The monitor under the window, as colour management sees it.
struct DisplayColor {
    std::wstring device;          // \\.\DISPLAY1
    std::wstring monitor;         // the monitor's own name (from its EDID), empty when Windows gives none
    std::wstring path;            // the ICC file Windows gives the monitor, or the one set (empty: none, or a MonitorColors)
    std::wstring name;            // its description
    double gamut = 0;             // the area of its primaries in CIE xy against sRGB's (1: as sRGB), 0 when it has none
    Buffer icc;                   // the profile converted to (empty: sRGB)
    std::wstring mode;            // "SDR", "HDR", "Auto colour management"
    std::wstring support;         // the info panel: "8-bit   ACM off   HDR not supported" (empty: Windows gives none)
    bool windowsManages = false;  // HDR or Auto Colour Management: the frame goes out as sRGB, Windows converts it
    std::wstring note;            // why a profile set is not used ("not an RGB display profile"), empty when it is
    std::string key;              // identity of the target: "srgb" or "icc <hash>"
    bool scRgb = false;           // WideDisplayColor's: converted to even from the same colours, as the frame goes out in scRGB
    float toScRgb[3][3] = {};     // with scRgb: the monitor's linear light -> scRGB's (white to white)
};
enum class MonitorColors : uint32_t;  // settings.h
// monitor: an HMONITOR. override (Deneb.ini display-profile, --display-profile): an ICC file used instead of the
// one Windows gives (empty: none). colors (Deneb.ini display-colors): without such a file, what the monitor is taken to show.
DisplayColor QueryDisplayColor(void* monitor, const std::wstring& overridePath = {}, MonitorColors colors = MonitorColors(0));
// The target from a profile file alone, or from colors (shots, the CLI): sRGB when path is empty or cannot be used.
DisplayColor DisplayColorFromFile(const std::wstring& path, MonitorColors colors = MonitorColors(0));

// A monitor whose colours Windows manages (HDR, Auto Colour Management), for a picture in colours sRGB does not have: the
// picture is converted to the monitor's primaries, its colours beyond them fitted in, and handed over in scRGB, whose values
// below 0 are the colours outside sRGB. xy: red, green, blue and white as DXGI names them (Renderer::DisplayPrimaries); not
// to be believed: BT.2020, whatever is in it goes to Windows. colors (display-colors): those instead, when it names some.
// key is empty where the monitor has hardly more than sRGB, or sRGB is set: the picture goes out in sRGB as any other.
DisplayColor WideDisplayColor(const float xy[4][2], MonitorColors colors);

struct ToneCurves;  // colorprofile.cpp

// One profile converted to another, in three steps, each channel by a curve, then a 3D table, then each channel by
// a curve again (of the square root of the table's value, clamped to 0..1):
//  - two matrix / TRC profiles (sRGB, Display P3, Adobe RGB, most monitor profiles): the image's tone curves to
//    linear light, the matrix between the two in the table (which holds it exactly: an affine function is
//    interpolated without error), the monitor's tone curves back. As exact as lcms2 itself, dark tones and colours
//    outside the monitor's gamut (clipped after the table) included.
//  - any other pair (a profile of tables): no curve in, lcms2's conversion of the values in the table, as lcms2
//    interpolates its own tables.
// A picture's colours outside the monitor's gamut are brought in between the table and the curve out (GamutFit, color.h), or
// clipped there with out-of-gamut = clip.
class ColorConversion {
public:
    static constexpr uint32_t kNodes = 65;    // per axis of the table; node i stands for i / 64
    static constexpr uint32_t kCurve = 4096;  // entries of each curve; entry i stands for i / 4095
    // Null when the two are the same (identity: drawn as stored) or the conversion cannot be made (err set).
    static std::shared_ptr<const ColorConversion> Make(const ColorProfile& src, const DisplayColor& dst, std::string& err);
    // For the GPU, RGBA 32-bit floats: the curve in and the curve out (kCurve texels, R, G and B each its channel's;
    // the curve out looked up by the square root of the table's value), and the table (kNodes^3 texels, red fastest,
    // then green, then blue; outside 0..1 too). The shader interpolates them itself, in floats, as ApplyBGRA does.
    const std::vector<float>& Shape() const { return shapeTex_; }
    const std::vector<float>& Table() const { return tableTex_; }
    const std::vector<float>& Unshape() const { return unshapeTex_; }
    // In place, 8-bit BGRA pixels (alpha kept), as the shader does it (tetrahedral in the table). Thread-safe.
    void ApplyBGRA(uint32_t* px, size_t n, const GamutFit& fit = {}) const;
    // How the colours of img that the monitor cannot show are brought in (color.h): how far they lie outside, from some 65,000
    // of its pixels. Off where no colour of the image's profile can, for a table made by lcms2 (which has clipped them), and for
    // a picture whose pixels are not here as they are drawn (one read from its file in parts, a mosaic, CMYK).
    GamutFit FitOf(const Image& img) const;
    // One colour, 0..1 in and out (the CLI, tests).
    void Apply(const float in[3], float out[3]) const;
    // Apply against lcms2 itself on `samples` random 8-bit colours: the largest and the mean difference, in 8-bit
    // steps (deneb-cli color).
    static void Check(const ColorProfile& src, const DisplayColor& dst, const ColorConversion& conv, int samples, double& worst,
                      double& mean);
    std::string key;     // source key + "|" + target key
    double buildMs = 0;  // time lcms2 took to make the table
    bool matrix = false; // made as two matrix / TRC profiles (else lcms2's table)
    float luma[3] = {0.2126f, 0.7152f, 0.0722f};  // of the monitor's red, green and blue (matrix)
    GamutFit most;       // as far as a colour of the image's profile can lie outside (matrix; else off)
    uint64_t id = 0;     // this one's own, never given again
    // The info panel: what red, green and blue (a gray image: grays 64, 128, 192) are sent to the monitor as, by
    // lcms2, 0..1; clipped when one of the primaries lies beyond the monitor's colours.
    float sample[3][3] = {};
    bool clipped = false;
    static inline bool forceTable = false;  // tests (deneb-cli color --table): the table for every pair
private:
    void FillMatrix(const ToneCurves& in, const ToneCurves& out, const double m[3][3]);
    void FillTable(void* transform, bool gray);  // an lcms2 transform (cmsHTRANSFORM)
    void Run(const float shaped[3], float out[3], const GamutFit& fit = {}) const;
    std::vector<float> shape_[3], unshape_[3], shape8_[3];  // kCurve, kCurve, 256 (an 8-bit value's exactly)
    std::vector<float> table_;                              // kNodes^3 x RGB
    std::vector<float> shapeTex_, tableTex_, unshapeTex_;
};

} // namespace deneb
