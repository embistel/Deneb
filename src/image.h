#pragma once
// Decoded image in its native precision. Pixels are tightly packed, top-down rows.
#include "util.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace deneb {

enum class PixelType : uint8_t { U8, U16, F32 };

inline size_t BytesPerSample(PixelType t) { return t == PixelType::U8 ? 1 : t == PixelType::U16 ? 2 : 4; }

// Colour encoding as CICP code points (ITU-T H.273), from nclx (AVIF/HEIF), cICP (PNG) or the JPEG XL colour
// encoding of the decoded pixels. Untagged images and sRGB/BT.709/Display P3 SDR images are drawn exactly as
// before (values go to the display unchanged); only PQ, HLG and BT.2020 images take the colour-managed path.
struct ColorInfo {
    enum : uint8_t {
        kBT709 = 1, kUnspecified = 2, kBT2020 = 9, kDciP3 = 11, kDisplayP3 = 12,  // primaries
        kLinear = 8, kSrgb = 13, kPQ = 16, kHLG = 18,                               // transfer
    };
    uint8_t primaries = kUnspecified;
    uint8_t transfer = kUnspecified;
    uint8_t matrix = kUnspecified;  // YCbCr matrix of the coded data (decoders already output RGB)
    bool fullRange = true;
    float peakNits = 0;             // signalled peak: MaxCLL, mastering display or JPEG XL intensity target (0 = none)
    // Linear transfer only: cd/m² of sample 1.0 when the samples are light to be shown (scRGB: kScRgbNits, as JPEG XR
    // float and Special K's linear JPEG XL captures store it). 0: linear data, shown through its window (EXR).
    float linearNits = 0;
    static constexpr float kScRgbNits = 80.0f;

    // Linear light with a known scale (scRGB): drawn as HDR, as PQ / HLG are.
    bool IsLinearLight() const { return transfer == kLinear && linearNits > 0; }
    bool IsHdr() const { return transfer == kPQ || transfer == kHLG || IsLinearLight(); }
    // Primaries and transfer both given (CICP, as PNG cICP writes it): samples are fractions of the full range.
    bool Tagged() const { return primaries != 0 && primaries != kUnspecified && transfer != 0 && transfer != kUnspecified; }
    bool IsLinear() const { return transfer == kLinear; }
    // Drawn through the colour transform (tone mapping and/or gamut conversion) instead of as stored.
    bool Managed() const { return IsHdr() || primaries == kBT2020; }
};

// LibRaw's scale_colors on one sensor value: black subtracted, scaled, truncated, at most 65535. The demosaic
// (shaders/raw_demosaic.inc) works on these; the GPU's tiles hold them, as R16_UNORM of value / 65535.
inline float RawNormalize(uint16_t v, float black, float scale)
{
    const float d = float(v) - black;
    return std::min(d > 0.0f ? std::floor(d * scale) : 0.0f, 65535.0f);
}

// Camera RAW as the sensor's Bayer mosaic, demosaiced where it is drawn (the image shader on the GPU, raw.cpp's
// CPU twin for the GDI display, Image::Sample and DevelopRawImage). Physically stored as one U16 channel of
// sensor values (channels == 1, 2 bytes/px), while its logical appearance is 16-bit sRGB (srcChannels == 3,
// isGray == false) so RGB UI features (channel isolation, colour adjustments, RGB curves/histogram, pixel
// readout) work uniformly. Consumers that read Image::pixels as RGB must check IsRawBayer() and call
// DevelopRawImage().
struct RawBayer {
    uint8_t pattern = 0;        // colour at (0, 0) of the image: 0 = RGGB, 1 = GRBG, 2 = GBRG, 3 = BGGR
    float black[4] = {};        // black level per 2x2 phase ((y & 1) << 1) | (x & 1), in raw values
    float scale[4] = {1, 1, 1, 1};  // per phase: RawNormalize's scale, the white balance (of the linear 16-bit value)
    float camToSrgb[3][4] = {}; // LibRaw's rgb_cam: linear camera RGB (16-bit) -> linear sRGB (16-bit); column 3 unused
    std::shared_ptr<const std::vector<uint16_t>> tone;  // 65536 entries: linear 16-bit -> sRGB 16-bit, LibRaw's curve
    // Colour of the phase (0 R, 1 G, 2 B).
    int ColorOf(uint32_t phase) const;
    // "RGGB", "GRBG", "GBRG" or "BGGR": the colours of the top-left 2x2 quad.
    const char* PatternName() const;
    // A site's RawNormalize value times this: the same before the white balance (black subtracted, on the scale of
    // the least-gained colour), what Ctrl+6 shows. scale's gains over the smallest; 1 for that colour.
    float Unbalance(uint32_t phase) const
    {
        const float least = std::min(std::min(scale[0], scale[1]), std::min(scale[2], scale[3]));
        return scale[phase & 3] > 0.0f ? least / scale[phase & 3] : 1.0f;
    }
};

// The pixels of an image too large for the memory, read from its file a part at a time (codec/tifftiles.cpp). The Image it
// belongs to holds the picture made smaller (Image::scale, a power of two); parts are of the picture at full size, or
// reduced 2^shift times (sizes rounded up), turned as the Image is and with samples as its own. Any thread.
struct Image;
class TileReader {
public:
    virtual ~TileReader() = default;
    // At full size, as shown.
    virtual uint32_t Width() const = 0;
    virtual uint32_t Height() const = 0;
    // Pixels (x, y, w, h) of the picture reduced 2^shift times; null: err (a cancel too).
    virtual std::shared_ptr<Image> Read(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err,
                                        const std::atomic<bool>* cancel = nullptr, Progress* progress = nullptr) = 0;
    // Whether a part of it costs as much as its rows whole (compressed strips): parts side by side are best read as one.
    virtual bool RowsWhole(uint32_t shift) const = 0;
    // The whole picture, reduced as little as mostBytes of memory allows (2^shift times): from one of the file's own reduced
    // copies, or made from all of its pixels where it has none that will do (fromCopy: null then).
    virtual std::shared_ptr<Image> Base(uint64_t mostBytes, bool fromCopy, uint32_t& shift, std::string& err, const std::atomic<bool>* cancel,
                                        Progress* progress) = 0;
    // The Image's own pixels turned (EXIF-style 1..8) after they were read, and what its samples are in the end (its
    // channels, its type). Before other threads have it.
    virtual void Turn(int orientation) = 0;
    virtual void SetFormat(const Image& of) = 0;
    // The memory a decode of all of it takes, where that is more than its pixels (0: no more).
    virtual uint64_t WholeBytes() const { return 0; }
};

struct GeoRef;  // geo.h

// Where the camera focused (ReadFocusPoints): each spot's centre and size, normalised (0..1) to the whole image as Deneb
// shows it unturned (as a point tag, XmpTag); a size of 0: the file gives the spot alone.
struct FocusPoints {
    struct Point {
        float x = 0, y = 0, w = 0, h = 0;
        bool sharp = true;  // in focus there; false: where the camera was told to, not said to have got it
    };
    std::vector<Point> points;
    float aspect = 0;  // width over height of the picture they were recorded in, turned as they are: another shape is a crop of it
};
class CmykTable;  // cmyk.h

struct Image {
    uint32_t width = 0, height = 0;
    uint32_t channels = 0;      // stored channels per pixel: 1, 2 or 4 (RGB is stored as RGBA; raw Bayer is 1)
    uint32_t srcChannels = 0;   // meaningful channels: 1 gray, 2 gray+alpha, 3 RGB, 4 RGBA
    PixelType type = PixelType::U8;
    uint32_t bitDepth = 8;      // significant bits of integer samples (e.g. 12 in a U16 container)
    bool depthGuessed = false;  // ... by the largest sample (RefineBitDepth): frames of one camera may come out different
    bool isGray = false;        // single luminance channel (possibly + alpha)
    ColorInfo color;
    std::shared_ptr<RawBayer> raw;  // set: pixels are the U16 Bayer mosaic, developed where they are drawn
    // Set: the pixels are CMYK inks (cmyk.h), C, M, Y, K in the four samples (0 no ink), drawn through this table;
    // channels 4 and srcChannels 3 (it looks like RGB, opaque). Consumers that read pixels as RGB check IsCmyk() and
    // call CmykToRgbImage().
    std::shared_ptr<const CmykTable> cmyk;
    Buffer pixels;

    bool IsRawBayer() const { return raw != nullptr; }
    bool IsCmyk() const { return cmyk != nullptr; }

    // Progressive preview: a reduced-resolution or embedded preview shown while the full image is decoding.
    bool isPreview = false;             // true for a preview (even at 1:1, e.g. embedded JPEG in a RAW)
    double scale = 1.0;                 // 1 = full resolution, fullWidth / width for a reduced preview
    uint32_t fullWidth = 0, fullHeight = 0;
    bool IsPreview() const { return isPreview || scale > 1.0; }
    // Set: these pixels are all there will be in memory of a picture too large for it, and tiles has the rest (IsPreview
    // too, so whatever needs every pixel at hand leaves it alone; what works on a part asks tiles for it).
    std::shared_ptr<TileReader> tiles;
    uint32_t FullWidth() const { return IsPreview() && fullWidth ? fullWidth : width; }
    uint32_t FullHeight() const { return IsPreview() && fullHeight ? fullHeight : height; }

    // Descriptive metadata for the HUD.
    std::string format;         // "HTJ2K (JPH)", "PNG", ...
    std::string details;        // "lossless, 4 tiles", "palette (gray)", ...
    std::string decoder;        // "nvJPEG2000 (GPU)", "OpenJPH", ...
    std::string decoderWhy;     // why a JPEG 2000 the GPU could decode was decoded on the CPU (empty: it was not); debug info
    // A camera RAW developed here: 1 its lens's distortion corrected (View > Lens correction), 0 not (the option off, or
    // no correction in the file); -1 not one (another format, or a RAW's embedded picture). The status bar's lens icon.
    int8_t lensCorrected = -1;
    double readMs = 0, inflateMs = 0, decodeMs = 0, uploadMs = 0;
    uint64_t fileBytes = 0;
    bool animated = false;      // more frames follow (only frame 1 is decoded here; see codec/anim.h)
    uint32_t frameCount = 0;    // frames in the animation, 0 when not known from the header
    // A gain map in its file (codec/gainmap.h: UltraHDR / Adobe JPEG, AVIF): 0 none; 1 there, and these are the file's
    // own SDR picture (the base); 2 these are the HDR rendition made with it for an HDR display, linear light, and
    // sdrBase is the base, which Save and Copy write. gainMapHeadroom: DecodeOptions::hdrHeadroom it was decoded for.
    uint8_t gainMap = 0;
    float gainMapHeadroom = 0;
    std::shared_ptr<Image> sdrBase;
    // The orientation tag of its file (EXIF-style 1..8: JPEG, PNG and WebP's EXIF, TIFF's own tag), already applied
    // to the pixels: 1 when it has none (or the decoder turns the pixels by other means, as HEIF does).
    int orientation = 1;
    int storedTurn = 1;         // ... by those other means (HEIF's irot and imir, a developed RAW), 1 none
    uint32_t page = 0;          // multi-page file (TIFF): this page, 0-based
    uint32_t pageCount = 0;     // pages in the file (0 or 1: a single page)
    // A Bayer CFA frame: the pattern of its top left 2x2 cell as shown ("RGGB" ...; empty: none), and whether its
    // colours were made (debayered: RGB) or it is the raw frame (one channel, each sample of its site's colour).
    std::string cfa;
    bool debayered = false;
    // A Bayer mosaic whose sites can be shown (Ctrl+5 in their filters' colours, Ctrl+6 in grey): a camera RAW the
    // shader demosaics, or a frame debayered here (FITS BAYERPAT; bayer.cpp's debayer keeps each site's own value
    // in its colour's channel, so the shader reads the mosaic back from the RGB).
    bool BayerSites() const { return IsRawBayer() || (debayered && cfa.size() == 4); }
    // What the decoder made of it, for the info panel's Bayer line: "RGGB (BAYERPAT), debayered (bilinear)",
    // "no BAYERPAT, but looks like a Bayer frame ..." (empty: nothing to say).
    std::string bayerInfo;
    // The file's XMP packet as it was when it was read (xmp.h): in it, or in its sidecar (xmpSidecar); xmpRead
    // false when it was not looked for (an image not read from a file).
    std::string xmp;
    bool xmpRead = false;
    std::wstring xmpSidecar;  // the sidecar it came from; empty: none
    bool xmpSidecarLater = false;  // the file's own packet: a sidecar written after it is looked for later (App)
    // A drawing with no pixels of its own (SVG): where it is transparent the window's background colour shows,
    // as a page would, not the checkerboard that stands for the transparency of a picture.
    bool alphaOnBackground = false;
    // Where the camera focused, from its file; null: not recorded (or not read from a file).
    std::shared_ptr<const FocusPoints> focus;
    // The ICC profile of its file (empty: none), read with it: what its colours mean on screen (colorprofile.h).
    Buffer icc;
    // A JPEG with no ICC profile: the colour space its EXIF names (a camera's: ColorSpace sRGB, or Adobe RGB as DCF
    // marks it), what its colours mean then. None: it names none.
    enum class ExifSpace : uint8_t { None, Srgb, AdobeRgb };
    ExifSpace exifSpace = ExifSpace::None;
    // The window its file asks it to be shown through (DICOM Window Center / Width), in the units of its samples:
    // windowLo..windowHi black to white. It opens through it (A off), and it is marked on the colour bar while the
    // levels are another. windowText: as the file gives it.
    float windowLo = 0, windowHi = 0;
    std::string windowText;
    bool HasFileWindow() const { return windowHi > windowLo; }
    // The file's window as it opens: only one whose centre lies among its values (with its min / max known). A For
    // Processing projection's can lie below all of them, which would show it black: that one opens at full bit depth.
    bool UsesFileWindow() const
    {
        if (!HasFileWindow()) return false;
        if (!statsValid) return true;
        const float c = 0.5f * (windowLo + windowHi);
        return c >= minV[0] && c <= maxV[0];
    }
    // A map's place on the earth (geo.h): its CRS and the transform of these pixels (as decoded, at full resolution:
    // a TIFF page's orientation, a south-up map turned north up, an overview's scale all counted in); null: none.
    std::shared_ptr<const GeoRef> geo;
    // A multi-band TIFF page (GeoTIFF's NIR, a Sentinel-2 stack ...): its bands, and those shown (DecodeOptions::bands
    // as applied; 0: the file's own way). bandCount 0: not one whose bands can be picked.
    uint32_t bandCount = 0, bandPick = 0;
    uint32_t mathBands = 0;       // the bands band maths can use (a TIFF page's, one of one band too); 0: not for it
    bool complexSamples = false;  // a TIFF page of complex samples (shown: bandPick's BandOp, else their amplitude)
    // The file's band (0-based) whose values channel c holds; UINT32_MAX: no band's (band maths, a phase).
    uint32_t BandOf(uint32_t c) const
    {
        if (bandPick >> 24) return UINT32_MAX;
        const uint32_t b = bandPick >> 8 * c & 0xFF;
        return b ? b - 1 : c;
    }
    // Shown inverted, its smallest value white (DICOM MONOCHROME1, or a Presentation LUT Shape of INVERSE): the
    // levels' window is turned round (lo above hi), in every levels mode.
    bool inverted = false;

    // Per-channel statistics (native units), filled by ComputeStats.
    bool statsValid = false;
    float minV[4] = {0, 0, 0, 0}, maxV[4] = {0, 0, 0, 0};
    float lightPeak = 0;  // cd/m² of an HDR image's highlights, for SDR monitors (ComputeLightPeak in color.h; 0: not known)
    // How far the colours of an HDR / BT.2020 image lie outside sRGB's on an SDR monitor (GamutFit in color.h; 1: no farther
    // than to be clipped), and how far beyond white in BT.2020 for a wide-gamut one. ComputeLightPeak, with the above.
    bool reachKnown = false;
    float reachLow = 1, reachHigh = 1, reachWide = 1;

    size_t PixelBytes() const { return size_t(channels) * BytesPerSample(type); }
    size_t RowBytes() const { return size_t(width) * PixelBytes(); }
    size_t TotalBytes() const { return RowBytes() * height; }
    uint8_t* Row(uint32_t y) { return pixels.data() + size_t(y) * RowBytes(); }
    const uint8_t* Row(uint32_t y) const { return pixels.data() + size_t(y) * RowBytes(); }

    // Allocates storage. srcCh in 1..4; RGB is padded to 4 channels.
    void Allocate(uint32_t w, uint32_t h, uint32_t srcCh, PixelType t, uint32_t bits);
    // Allocate's fields without the storage: pixels are then given (Buffer::Adopt), RowBytes() * height of them.
    void Shape(uint32_t w, uint32_t h, uint32_t srcCh, PixelType t, uint32_t bits);
    // Allocates 1-channel U16 Bayer CFA storage for real-time GPU demosaicing (logical 16-bit RGB).
    void AllocateRawBayer(uint32_t w, uint32_t h, std::shared_ptr<RawBayer> bayer);
    // Sample of channel c at (x, y) in native units (raw integer value or float).
    double Sample(uint32_t x, uint32_t y, uint32_t c) const;
    // Value that maps to full white when no window is applied.
    double NominalMax() const;
};

using ImagePtr = std::shared_ptr<Image>;

// Mirror an integer index into [0, n) while preserving parity (i & 1) for Bayer CFA reflection.
inline int MirrorBayerIndex(int i, int n)
{
    if (n <= 1) return 0;
    while (i < 0 || i >= n) {
        if (i < 0) i = -i;
        if (i >= n) i = 2 * (n - 1) - i;
    }
    return i;
}
// Pixels of border around an uploaded Bayer tile (its neighbours' pixels, at the image's edge the image
// reflected): a site's demosaic reads 3 around it (shaders/raw_demosaic.inc), and a smooth magnification
// demosaics one pixel outside the tile.
constexpr uint32_t kRawHalo = 4;

// A Bayer image's 65536-entry tone curve (linear 16-bit -> sRGB 16-bit): LibRaw's curve, or sRGB gamma when the
// file gave none. The same table is read by the GPU (raw.hlsl's gRawTone) and the CPU twin.
const uint16_t* RawToneTable(const RawBayer& b);
// Bayer phase transforms for CropImage / ApplyOrientation / OrientedImage.
RawBayer ShiftRawBayer(const RawBayer& src, uint32_t dx, uint32_t dy);
RawBayer OrientRawBayer(const RawBayer& src, int orientation, uint32_t w, uint32_t h);
// Single-pixel and full/ROI multi-threaded CPU twin of the GPU Bayer demosaic (codec/raw.cpp).
void DemosaicRawPixel(const Image& img, uint32_t x, uint32_t y, uint16_t rgb[3]);
ImagePtr DevelopRawImage(const Image& src, uint32_t x = 0, uint32_t y = 0, uint32_t w = 0, uint32_t h = 0);
// Half-size 2x2-quad demosaic of a rectangle of a Bayer image (codec/raw.cpp): the CPU twin of PSDownRaw, for a
// streamed RAW's reduced levels (renderer.cpp). Each output pixel covers one 2x2 quad starting at (sx + 2*x, sy + 2*y);
// sx and sy must be even.
void DevelopRawQuads(const Image& src, uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh, uint16_t* dst, size_t dstRowU16s);

// Fills min/max per channel (multi-threaded).
void ComputeStats(Image& img);
// If a U16 image declares 16 bits but its data never exceed a smaller power of two (12-bit sensor
// data in a 16-bit container), narrows bitDepth so the default display is not nearly black.
// Images with a colour tag (CICP primaries and transfer, or PQ/HLG/linear/BT.2020) keep their bit depth (it defines
// the signal scale).
void RefineBitDepth(Image& img);
// Whether a colour sample (alpha left out) of a U16 or F32 image is v or more (false for U8), from the image's
// stats (ComputeStats, made here when not yet made: the same pass an open makes after the decode).
bool AnyColorAtLeast(Image& img, double v);
// The sample value the adjustments (curves, brightness / contrast, highlights / shadows) take as full white:
// NominalMax, but for float data that reaches 2 or more and no colour tag reads (raw sensor values, ADU, ...) the
// 2^n - 1 that holds its top, as an integer image of n bits would have it (1.0 there would leave every sample above
// it as it was). From the statistics, or from the pixels when there are none.
double AdjustMax(const Image& img);
// Collapses an RGB(A) image whose color channels are identical into gray(+alpha).
bool CollapseGrayRGB(Image& img);
// Marks an all-opaque alpha channel as absent (RGBA -> RGB, gray+alpha -> gray).
bool DropOpaqueAlpha(Image& img);
// EXIF-style orientation (1..8) applied in place.
void ApplyOrientation(Image& img, int orientation);
// A copy of src with the orientation applied (src is left as it is).
ImagePtr OrientedImage(const Image& src, int orientation);
// Orientation b applied to what orientation a shows, as one orientation:
// ApplyOrientation(img, ComposeOrientation(a, b)) is ApplyOrientation(ApplyOrientation(img, a), b).
int ComposeOrientation(int a, int b);
// The orientation that undoes o (ComposeOrientation(o, InverseOrientation(o)) is 1).
int InverseOrientation(int o);
// Orientations 5..8 turn the image a quarter: width and height trade places.
inline bool OrientationSwaps(int o) { return o >= 5 && o <= 8; }
// How orientation o maps the axes, as image.hlsl reads it: bit 0 the axes trade places, bit 1 the image's x runs
// the other way, bit 2 its y. Shown (dx, dy) -> image: swap first, then flip (see OrientedToImage).
uint32_t OrientationBits(int o);
// Points (continuous: (0, 0) the top-left corner of the top-left pixel) of a w x h image, and of that image shown
// with orientation o (h x w for 5..8). Each undoes the other.
void OrientedToImage(int o, double w, double h, double dx, double dy, double& x, double& y);
void ImageToOriented(int o, double w, double h, double x, double y, double& dx, double& dy);
// Copies a sub-rectangle into a new image (same type).
ImagePtr CropImage(const Image& src, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
// The same, to be adjusted as src is (ApplyAdjust): it keeps src's statistics, so a float image's scale and headroom
// (AdjustMax, AdjustHeadroom) are those of the whole image on screen, not of the part (ApplyAdjust drops them).
ImagePtr CropForAdjust(const Image& src, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
// A copy of src resampled to w x h (same type and bit depth), Lanczos-3: sharp and without aliasing when it shrinks
// (every pixel under an output pixel counts). Colour is weighted by alpha, so what is transparent does not bleed.
// On every core; progress: the stage the caller started (bands of rows done); null when it was cancelled.
ImagePtr ResizeImage(const Image& src, uint32_t w, uint32_t h, Progress* progress = nullptr);
// ResizeImage, but from src made `times` as large by make: its rows [y, y + n) into rows, from the top to the bottom, n at most
// `most`, so that no more of that picture is in memory at once. Null: make returned false.
using RowMaker = std::function<bool(uint32_t y, uint32_t n, uint8_t* rows, size_t pitch)>;
ImagePtr ResizeMade(const Image& src, uint32_t times, uint32_t most, uint32_t w, uint32_t h, const RowMaker& make);
// Reduces the sw x sh block at src (ch channels of type) by f (2 or 4) into dst (ceil(sw / f) x ceil(sh / f)): the mean of
// each f x f block, fewer pixels at the right and bottom edges, undefined ones (NaN) left out; rows split across threads
// (parallel).
void ReduceBlock(PixelType type, uint32_t ch, uint32_t f, const uint8_t* src, size_t srcPitch, uint32_t sw, uint32_t sh,
                 uint8_t* dst, size_t dstPitch, bool parallel = true);
// Part of the sw x sh image at src reduced by f (2 or 4) for zooming out: dw x dh pixels from (x0, y0) of the reduced
// image, each filtered (Catmull-Rom widened f times) from the pixels around its f x f block, beyond the part too, so
// parts made one by one meet without a seam. Unlike ReduceBlock's mean it leaves no moire of fine regular detail (a
// scanned print's dots). An undefined pixel (NaN) does not spread. Rows split across threads (parallel).
void ShrinkBlock(PixelType type, uint32_t ch, uint32_t f, const uint8_t* src, size_t srcPitch, uint32_t sw, uint32_t sh, uint32_t x0,
                 uint32_t y0, uint32_t dw, uint32_t dh, uint8_t* dst, size_t dstPitch, bool parallel = true);

} // namespace deneb
