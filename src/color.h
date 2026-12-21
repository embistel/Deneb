#pragma once
// Display transform for HDR / BT.2020 images, shared by the pixel shader (as constants) and the CPU paths (first
// GDI frame). Signal -> linear light (cd/m²) -> BT.709 primaries -> BT.2390 EETF on maxRGB -> output, where the
// output is either sRGB-encoded SDR (white = kSdrReferenceWhite; clipped to BT.709) or linear scRGB for an HDR swap
// chain (colours outside BT.709 kept as negative values, as Windows shows them; clipped only outside BT.2020).
// Images whose ColorInfo is not Managed() never get here: they are drawn as stored, exactly as before.
#include "image.h"
#include "simd.h"

#include <string>
#include <vector>

namespace deneb {

constexpr float kSdrReferenceWhite = 203.0f;  // cd/m²: BT.2408 HDR reference white, shown as SDR white
constexpr float kHlgNominalPeak = 1000.0f;    // cd/m²: HLG rendered for a 1000 cd/m² display (system gamma 1.2)
constexpr float kScRgbUnit = ColorInfo::kScRgbNits;  // cd/m² of scRGB 1.0

// Where the frame goes: an SDR swap chain (default) or an FP16 scRGB one on an HDR display.
struct OutputInfo {
    bool hdr = false;
    float peakNits = kSdrReferenceWhite;  // display peak (IDXGIOutput6 MaxLuminance) when hdr
    float sdrWhiteNits = kScRgbUnit;      // Windows "SDR content brightness" when hdr
};

enum class SignalTransfer : uint32_t { Off = 0, Sdr = 1, Linear = 2, PQ = 3, HLG = 4 };  // matches gTransfer

struct ColorTransform {
    SignalTransfer transfer = SignalTransfer::Off;
    float csc[3][4] = {{1, 0, 0, 0.2126f}, {0, 1, 0, 0.7152f}, {0, 0, 1, 0.0722f}};  // rows to BT.709; [i][3]: luma weights
    float refWhite = kSdrReferenceWhite;  // cd/m² of signal 1.0 (SDR/linear), or the HLG nominal peak
    float hlgGamma = 1.2f;
    float srcPeak = kSdrReferenceWhite;   // cd/m², brightest pixel of the image (from its statistics)
    float dstPeak = kSdrReferenceWhite;   // cd/m², brightest the output can show
    float srcPeakPq = 0, dstPeakPq = 0;   // the same as ST 2084 codes (tone curve works in PQ space)
    bool toneMap = false;                 // srcPeak > dstPeak
    bool scRgb = false;                   // output linear scRGB instead of sRGB-encoded SDR
    float outScale = 1.0f / kSdrReferenceWhite;  // cd/m² -> output units
    float uiScale = 1.0f;                 // scRGB value of SDR white (HUD, grid and digits on an HDR swap chain)
    bool Active() const { return transfer != SignalTransfer::Off; }
};

// Transform for drawing img to out. Off when the image is not Managed(). wide (SDR output only): the output is in
// BT.2020 primaries, sRGB-encoded, for colour management to take to a wide-gamut monitor (colorprofile.h) rather
// than clipped to sRGB first.
ColorTransform MakeColorTransform(const Image& img, const OutputInfo& out, bool wide = false);
// CPU twin of the shader's ManagedColor(): windowed signal (0..1; linear may exceed 1) -> output colour
// (sRGB-encoded 0..1, or scRGB when t.scRgb).
void ApplyColorTransform(const ColorTransform& t, const float in[3], float out[3]);

// First, per-channel stage of the transform: signal -> cd/m² (SDR / linear / PQ), or scene-linear E for HLG
// (the HLG OOTF mixes channels and follows).
float DecodeSignal(const ColorTransform& t, float s);

// Table-driven ApplyColorTransform for integer images on the CPU (first GDI frame): transfer decode per code value,
// tone curve and sRGB encode tabulated. SDR output only; within ~1/255 of the exact path.
class ColorTables {
public:
    // lo/hi: display window per colour channel (native units); maxCode: largest code value that can occur.
    ColorTables(const ColorTransform& t, const float lo[3], const float hi[3], uint32_t maxCode);
    uint32_t MapBGRA(uint32_t r, uint32_t g, uint32_t b) const;  // code values -> 0xFFRRGGBB
    // Eight pixels at once (AVX2); available for everything except HLG, whose OOTF calls pow() per pixel.
    bool VectorMap() const { return t_.transfer != SignalTransfer::HLG; }
    __m256i MapBGRA8(__m256i r, __m256i g, __m256i b) const;
    // Float samples of a linear image (scRGB): the window's lo..hi to cd/m² as the transform scales them (no decode
    // table; maxCode may be 0), then the same tone curve and encode. NaN is black.
    bool LinearFloat() const { return t_.transfer == SignalTransfer::Linear; }
    uint32_t MapLinear(float r, float g, float b) const;
    __m256i MapLinear8(__m256 r, __m256 g, __m256 b) const;
private:
    // From cd/m² per channel (after the transfer decode, and HLG's OOTF): the matrix, tone curve and encode.
    uint32_t MapNits(const float nits[3]) const;
    __m256i MapNits8(__m256 n0, __m256 n1, __m256 n2) const;
    static constexpr int kTone = 2048, kEnc = 4096;
    ColorTransform t_;
    uint32_t maxCode_;
    float linLo_[3] = {}, linScale_[3] = {};  // MapLinear: cd/m² = (sample - lo) * scale
    std::vector<float> decode_[3];
    const float* dec_[3] = {};
    float knee_ = 0, toneInv_ = 0;
    std::vector<float> tone_;     // EETF ratio, index sqrt((m - knee) * toneInv)
    std::vector<uint8_t> enc_;    // sRGB 8-bit, index sqrt(linear)
    std::vector<uint32_t> enc32_; // 32-bit copy for AVX2 gathers
};

float PqToNits(float e);
float NitsToPq(float nits);
float SrgbToLinear(float v);
float LinearToSrgb(float v);

// The CICP code points of an ICC profile's cicp tag (ICC.1:2022, v4.4: a profile made for a CICP encoding, as libjxl
// writes for PQ and HLG) into c's primaries, transfer, matrix and range. icc may be the start of a profile only: when
// the tag (or the table saying where it is) lies past its end, false with *need the bytes that would hold it (else
// *need is left as it was).
bool IccCicpTag(const uint8_t* icc, size_t size, ColorInfo& c, size_t* need = nullptr);

// "BT.2020, PQ (ST 2084)" / "unspecified" for the info panel; "HDR PQ" style short name for the status bar.
std::string ColorDescription(const ColorInfo& c);
std::string ColorShortName(const ColorInfo& c);

} // namespace deneb
