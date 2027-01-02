#pragma once
// Direct3D 11 renderer: flip-model swap chain, tiled textures in native precision, one shader pass per tile.
#include "adjust.h"
#include "color.h"
#include "colorprofile.h"
#include "codec/nvj2k.h"
#include "image.h"
#include "tilefetch.h"
#include "upscale/api.h"

#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace deneb {

using Microsoft::WRL::ComPtr;

struct GpuTile {
    uint32_t x = 0, y = 0, w = 0, h = 0;
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    // Reduced levels for zooming out below 50%, built lazily: level 0 of mipTex is half the tile's size.
    ComPtr<ID3D11Texture2D> mipTex;
    ComPtr<ID3D11ShaderResourceView> mipSrv;
    struct MipView {  // one level alone: drawn from the one before it, then read for the next
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<ID3D11RenderTargetView> rtv;
    };
    std::vector<MipView> mipViews;
    uint32_t mipLevels = 0;
    uint64_t lastUse = 0;    // streamed images: the frame that last needed it (least recently used goes first)
};

// One level of a streamed image's pyramid: the image reduced 2^shift times (ShrinkBlock, sizes rounded up),
// cut into tiles of GpuImage::tileSize. A tile is on the GPU only while its srv is set.
struct StreamLevel {
    uint32_t shift = 0;
    uint32_t width = 0, height = 0;      // pixels of this level
    uint32_t cols = 0, rows = 0;
    std::shared_ptr<Image> pixels;       // CPU copy of the level (levels 2+); 0 and 1 are read from the image itself
    std::vector<GpuTile> tiles;          // row-major
    bool pinned = false;                 // uploaded with the image and always kept: the coarse view
};

// Streamed images (too large to keep whole in video memory, see Renderer::SetStreamBudget) keep only the coarse
// levels of their pyramid on the GPU; tiles of the finer ones are uploaded while they are on screen and dropped,
// least recently used first, beyond the budget.
constexpr uint64_t kMaxStreamedPlaneBytes = uint64_t(1) << 30;

struct GpuImage : std::enable_shared_from_this<GpuImage> {
    uint32_t width = 0, height = 0, channels = 0;
    PixelType type = PixelType::U8;
    uint32_t tileSize = 0;         // tile stride: every tile but the last of a row / column is this wide / tall
    std::vector<GpuTile> tiles;    // row-major (not streamed)
    bool mipsBuilt = false;
    bool dynamic = false;    // DEFAULT usage: UpdateImage can overwrite it (animation frames)
    uint64_t bytes = 0;      // streamed: the pinned levels plus the CPU copies of the reduced levels
    std::atomic<uint64_t> mipBytes{0};  // reduced levels, added on the UI thread once built (the loader counts them)
    bool rawBayer = false;   // level 0 textures are 1-ch R16_UNORM Bayer mosaics with kRawHalo border; mips / level 1+ are RGBA16
    ComPtr<ID3D11Buffer> rawToneBuf;        // 65536-entry R16_UINT tone curve (t11 in raw.hlsl)
    ComPtr<ID3D11ShaderResourceView> rawToneSrv;
    bool streamed = false;
    std::vector<StreamLevel> levels;    // streamed: level 0 (full resolution) first
    uint64_t pinnedBytes = 0;           // streamed: video memory of the pinned levels
    std::atomic<uint64_t> residentBytes{0};  // streamed: video memory of the tiles uploaded on demand (UI thread)
    uint64_t fitMost = 0;               // streamed: the level fit-to-window needs is uploaded ahead and kept up to this
    uint64_t lastDrawn = 0;             // streamed: the frame that last drew it (UI thread)
    uint64_t fitConv = 0;               // the ColorConversion (its id) reach was measured for, when it was first drawn with it
    GamutFit reach;                     // how far its colours lie outside the monitor's (ColorConversion::FitOf)
    // A picture too large for the memory (Image::tiles): its Image is level baseShift of the pyramid, the finer ones are read
    // from its file as they are drawn. 0 and null: the Image is level 0.
    uint32_t baseShift = 0;
    std::shared_ptr<TileFetcher> fetch;
};
using GpuImagePtr = std::shared_ptr<GpuImage>;

// An upload of an image that is not on screen yet (Renderer::Upload).
struct UploadAhead {
    uint64_t most = 0;            // bytes the tiles of one image may take beyond the stream budget (0: none)
    std::function<bool()> still;  // false once it is on screen: what is there is shown, the rest comes while it is drawn (null: it is)
};

// Samples of a rectangle of an image on the GPU, planar (one buffer per channel: gray, gray + alpha, RGB,
// RGBA), rows padded to 4 bytes: the layout nvJPEG2000 encodes straight from device memory. Written by
// Renderer::ApplyAdjust; the buffers are reused and grown.
struct GpuPlanes {
    ComPtr<ID3D11Buffer> plane[4];
    uint32_t count = 0;               // planes in use
    uint32_t width = 0, height = 0;   // of the rectangle
    uint32_t pitch = 0;               // bytes per row of every plane
    uint32_t planeBytes = 0;          // pitch * height
    uint32_t capacity[4] = {};        // bytes allocated per buffer
    PixelType type = PixelType::U8;
    uint32_t bitDepth = 8, srcChannels = 0;
    void* cudaRegistration[4] = {};   // nvJPEG2000's registration of each buffer (codec/nvj2k.cpp): once per buffer
    ~GpuPlanes() { Release(); }
    void Release()
    {
        for (int p = 0; p < 4; ++p) {
            if (plane[p]) nvj2k::UnregisterGpu(cudaRegistration[p]);
            plane[p].Reset();
            capacity[p] = 0;
        }
        count = 0;
    }
};

// How the image's pixels are put together: ViewState::filter below 100%, ViewState::inFilter above it.
enum class ZoomFilter : uint32_t { Nearest, Linear, CatmullRom, Mitchell, Lanczos, Bicubic };
constexpr uint32_t kZoomFilterCount = 6;
// The finer ones, softest first: what ZoomIn::Smooth can be made with.
constexpr ZoomFilter kSmoothFilters[] = {ZoomFilter::Mitchell, ZoomFilter::CatmullRom, ZoomFilter::Bicubic, ZoomFilter::Lanczos};

// How the image looks zoomed in (Deneb.ini zoom-in), from its bare pixels to the finest picture of them, one at a time:
// the pixels with the grid and their values, with the grid, alone; blended linearly, or with a finer kernel;
// what is on screen drawn finer by the network from 150% up (upscaleview.cpp), and Smooth where it is not.
enum class ZoomIn : uint32_t { Values, Grid, Nearest, Linear, Smooth, Upscaled };
constexpr uint32_t kZoomInCount = 6;

struct ViewState {
    // The image as shown: rotated / flipped by orientation (EXIF-style 1..8, see ApplyOrientation). originX / originY
    // and zoom place the image as shown; the image itself, and every coordinate of it, stays as the file has it.
    // (The CPU renderer, RenderViewBGRA, draws the image it is given as it is: App::GdiImage orients a copy.)
    double originX = 0, originY = 0;  // screen position of the shown image's top-left corner
    double zoom = 1;                  // screen px per image px
    int orientation = 1;
    uint32_t channelMode = 0;         // 0 composite, 1..4 = R, G, B, A isolated
    // With channelMode 0, a Bayer mosaic (Image::BayerSites: a camera RAW, a FITS frame with BAYERPAT) from 100% up
    // as its sites, not demosaiced: 1 (Ctrl+5) each in its filter's colour (raw.hlsl RawSite, image.hlsl
    // FrameSite), 2 (Ctrl+6) each in grey, its own value (a RAW's before the white balance), all through one
    // window. Below 100% the colour image (sites sampled there alias). Of any other image: nothing.
    uint32_t cfa = 0;
    uint32_t colorMap = 0;            // false colour of a gray image or one channel: ColorMap (colormap.h), 0 none
    // Each map's variation (colormap.h MapShape), -1..1, 0 as it is: the colour bar dragged with the right button.
    float mapShape[5] = {0, 0, 0, 0, 0};
    float MapShapeNow() const { return colorMap < 5 ? mapShape[colorMap] : 0.0f; }
    // Shaded relief of a gray view (relief.h), and how many times higher than they are the heights are drawn (0: Auto).
    bool relief = false;
    float reliefFactor = 0;
    // A gray view drawn through the colour map's code: false colour, or Gray with its gamma varied; or the relief.
    bool MapDrawn() const { return colorMap != 0 || MapShapeNow() != 0 || relief; }
    // Clipping warning (the marks on View > Colour map > Display colour map's bar), of what the colour map applies to:
    // a pixel at or above clipHi / at or below clipLo (native units) is painted ClipColor (colormap.h).
    bool clipHiOn = false, clipLoOn = false;
    double clipHi = 0, clipLo = 0;
    // Zoomed in: as ZoomIn has it (App::ApplyZoomIn). The grid and the values are drawn from 800% up.
    bool grid = true;
    bool values = true;
    ZoomFilter inFilter = ZoomFilter::Nearest;
    ZoomFilter filter = ZoomFilter::CatmullRom;  // zoomed out
    float lo[4] = {0, 0, 0, 0};       // window per display channel (native units)
    float hi[4] = {255, 255, 255, 255};
    // Midtones balance per colour channel after the window (auto stretch, stretch.h): 0.5 linear, below it brighter.
    float mid[3] = {0.5f, 0.5f, 0.5f};
    bool Stretched() const { return mid[0] != 0.5f || mid[1] != 0.5f || mid[2] != 0.5f; }
    bool colorManage = true;          // PQ/HLG/BT.2020 images tone-mapped (false: raw signal through the window)
};

// How per-pixel values are drawn at the current zoom (computed by the renderer, also used by the HUD).
struct TextLayout {
    bool visible = false;
    uint32_t mode = 0;     // matches gTextMode in image.hlsl
    float height = 0;      // glyph height in px
};

class Renderer {
public:
    Renderer() = default;
    ~Renderer() = default;
    bool CreateDevice(std::string& err);              // any thread; before AttachWindow
    bool AttachWindow(HWND hwnd, std::string& err);   // creates the swap chain
    void Resize(UINT w, UINT h);
    UINT Width() const { return width_; }
    UINT Height() const { return height_; }
    ID3D11Device* Device() const { return device_.Get(); }
    ID3D11DeviceContext* Context() const { return context_.Get(); }  // immediate context (main thread)
    IDXGISwapChain1* SwapChain() const { return swapChain_.Get(); }
    std::string AdapterName() const { return adapterName_; }
    bool Discrete() const { return discrete_; }  // memory of its own: not the GPU in the processor
    const OutputInfo& Output() const { return output_; }

    // HDR output. QueryDisplay reads the monitor under the window (Windows HDR on, peak luminance from
    // IDXGIOutput6::GetDesc1, SDR white level from DisplayConfig); it is only called while an HDR image is shown, or a picture
    // in wide colours on a monitor Windows manages, so SDR sessions never pay for it. SetOutput switches the swap chain
    // between BGRA8 (SDR) and FP16 scRGB (DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709).
    void QueryDisplay();
    // Whether the outputs are still as QueryDisplay read them (IDXGIFactory1::IsCurrent; a laptop's peak follows its
    // brightness). True before the first.
    bool DisplayCurrent() const { return displayForced_ || !displayFactory_ || displayFactory_->IsCurrent(); }
    // Testing on SDR monitors (--hdr-display): an HDR display; peakNits 0: an SDR one with Auto Colour Management.
    void ForceHdrDisplay(float peakNits, float sdrWhiteNits);
    bool DisplayIsHdr() const { return display_.hdr; }
    // The same before the display was read, for the first frame of an HDR image: asked of Windows' display
    // configuration for the monitor under window, without DXGI (0.2 ms).
    bool MonitorIsHdr(HWND window) const;
    // The display's headroom for a gain map (codec/gainmap.h): log2 of its peak over its SDR white; 0 for an SDR one.
    float DisplayHeadroom() const { return display_.hdr && display_.peakNits > display_.sdrWhiteNits ? std::log2(display_.peakNits / display_.sdrWhiteNits) : 0.0f; }
    float DisplaySdrWhiteNits() const { return display_.sdrWhiteNits; }
    // Its red, green, blue and white (CIE xy) as DXGI names them, zeros when it was not read.
    const float (&DisplayPrimaries() const)[4][2] { return display_.primaries; }
    // hdrImage: an HDR image is shown. wide: a picture goes out in the monitor's own colours, by this matrix from its linear
    // light to scRGB's (DisplayColor::toScRgb); null: none does. Which of the two it is now: Output().
    void SetOutput(bool hdrImage, const float (*wide)[3]);
    // Colour management (colorprofile.h): the table the image shader converts the image's colours to the monitor's
    // with, after the display window, on the SDR swap chain (null: drawn as stored). Main thread only.
    void SetColorConversion(const std::shared_ptr<const ColorConversion>& conv);

    // Thread-safe (uses only the free-threaded device). dynamic: textures UpdateImage can overwrite later.
    // An image whose textures (with their reduced levels) would take more than the stream budget is streamed: only
    // the coarse levels of a pyramid are uploaded here, the rest while it is drawn (see GpuImage).
    // The level fit-to-window needs is uploaded too while the budget has room for it, and for a neighbour of the image on
    // screen (ahead) also where it is more: all of it is on screen once that one is shown, so it takes no more then, and
    // stepping to it shows no tiles coming in. Up to ahead->most and a sixteenth of the video memory.
    GpuImagePtr Upload(const Image& img, std::string& err, bool dynamic = false, const UploadAhead* ahead = nullptr) const;

    // Video memory one image may keep (Deneb.ini vram-budget, MB): larger images are streamed in tiles. The tiles
    // on screen are always kept, so an image drawn at full resolution on a large monitor can use a little more.
    void SetStreamBudget(uint64_t bytes) { streamBudget_ = std::max<uint64_t>(bytes, uint64_t(16) << 20); }
    uint64_t StreamBudget() const { return streamBudget_; }
    // True after DrawImage when tiles the view needs were still missing (drawn from a coarser level): draw again.
    bool StreamPending() const { return streamPending_; }
    // True after DrawImage when some of them are being read from the image's file (Image::tiles): draw again when
    // OnTilesRead's function is called (any thread; set before the first upload).
    bool StreamAwaited() const { return streamAwaited_; }
    void OnTilesRead(std::function<void()> f) { tilesRead_ = std::move(f); }
    // This process's use of the adapter's local (dedicated) video memory, in bytes (0 when unknown); what Windows lets it use.
    uint64_t VideoMemoryUsage() const { return VideoMemory().CurrentUsage; }
    uint64_t VideoMemoryBudget() const { return VideoMemory().Budget; }
    // Main thread only: streamed images kept beside the one on screen and its neighbours. Their tiles are let go, those
    // drawn longest ago first, where they take more than a quarter of the video memory together.
    void TrimStreamed(std::vector<GpuImagePtr> images);
    // Main thread only: replaces the pixels of a dynamic GpuImage with an image of the same size and format.
    bool UpdateImage(GpuImage& gpu, const Image& img);

    // cfa: a camera RAW's sites (Ctrl+5), one value each: one row of five digits in the site's colour.
    TextLayout ComputeTextLayout(const Image& img, uint32_t channelMode, double zoom, bool cfa = false) const;

    // The display takes one frame a refresh, and a frame is drawn only once it can take another: FrameWaitHandle is
    // signalled then (the swap chain's frame latency waitable object). Drawn earlier, a frame would only wait in a
    // queue behind the one before, showing a view that is older by then, and Present would hold the thread until the
    // queue has room (#9: after a pause in a drag, two or three frames of nearly the same view went out at once and
    // the next Present waited three or more refreshes for them). A caller that waited on the handle itself, taking
    // messages meanwhile (App::Run), says so with FrameWaited; WaitForFrame waits here unless that came. The handle
    // is null when there is none, or after a wait ran out (a window that is not composed: covered, display asleep)
    // until the handle is signalled again: frames are then drawn at once, and Present waits as it used to.
    static constexpr DWORD kFrameWaitMs = 500;
    HANDLE FrameWaitHandle() const { return frameLate_ ? nullptr : frameWait_; }
    void FrameWaited(bool signalled) { frameWaited_ = true; frameLate_ = !signalled; }
    void WaitForFrame();

    void BeginFrame(float r, float g, float b);
    // adjust: curves, brightness / contrast drawn on top of the pixels (null: none), see adjust.h; curve: its curve
    // table when adjust->curve is set.
    // upscaled: parts of the image 4 times larger (upscaleview.cpp), null where there is none, drawn over it one after the
    // other: their places in pixels of the image times 4.
    using UpscaledParts = std::array<GpuTile*, kUpscaleModels>;
    // How the last picture drawn had its colours brought into the monitor's by the conversion (off: all inside, or clipped).
    const GamutFit& DrawnFit() const { return fit_; }
    void DrawImage(GpuImage& gpu, const Image& img, const ViewState& v, const AdjustConstants* adjust = nullptr,
                   const CurveTable* curve = nullptr, const UpscaledParts& upscaled = {});
    // Images beside the one on screen in the same frame (the frames before and after it: strip.cpp). KeepBeside first, with
    // the image DrawImage is about to draw: the streamed ones among them keep their tiles, those of the last frame that are
    // in neither let theirs go. Then each with DrawBeside, after DrawImage: what it asks for is added to StreamPending and
    // StreamAwaited, and DrawnFit stays the image's. In the colours SetColorConversion has by then.
    void KeepBeside(const GpuImage* shown, const std::vector<GpuImagePtr>& images);
    void DrawBeside(GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust, const CurveTable* curve);
    // The whole of the image just drawn once more, small, over it: at its own zoom, its top left corner at (left, top)
    // (the navigator). With the view's colours and turn, never its grid, values, sites or upscaled parts. A streamed image from
    // the levels that always stay on the GPU: no tile is asked for or let go for it.
    void DrawOverview(GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust, const CurveTable* curve,
                      float left, float top, double zoom);
    // For upscaling: the full-resolution pixels `part` of an image (8-bit, no mosaic) as one texture for another device
    // (OpenSharedResource; its keyed mutex is at key 1). All of `need`, in it,
    // must be on the GPU (as it is once drawn); what is around it is cut where a streamed image's tiles are not. Main
    // thread only.
    bool CopyPart(const GpuImage& gpu, const PixelRect& need, PixelRect& part, ComPtr<ID3D11Texture2D>& tex, std::string& err);
    // A texture of another device on this adapter (UpscaleAnswer::result), to draw: its keyed mutex is taken, with key 1, and kept.
    bool OpenShared(ID3D11Texture2D* theirs, GpuTile& tile, std::string& err);
    void Present();
    // Present found the device lost (removed, or reset by its driver: an update, a recovery from a hang): nothing
    // drawn reaches the screen any more, and Present does nothing from then on. Direct3D is not made anew within
    // a run (App::OnDeviceLost offers to start Deneb again).
    bool DeviceLost() const { return deviceLost_; }
    // The frame as drawn so far (BeginFrame, DrawImage) kept aside, and put back in a later frame in place of drawing
    // it again: for frames where only what Direct2D draws over it moves (the browse list), which a gigapixel image's
    // resampling would otherwise slow to half the display's pace on a GPU idling at its lowest clock. RestoreLayer:
    // false when there is none of the back buffer's size and format.
    bool SaveLayer();
    bool RestoreLayer();
    void DropLayer() { layer_.Reset(); }
    // Reads the current back buffer (call after drawing, before Present). RGB, top-down. An FP16 (HDR) back buffer
    // is converted to sRGB with SDR white = 255; scRgb (optional) receives its raw linear RGB values.
    bool CaptureBackBuffer(std::vector<uint8_t>& rgb, UINT& w, UINT& h, std::vector<float>* scRgb = nullptr);
    // The image as DrawImage draws it in the window (view: zoom, origin, rotation, filter ...), drawn again into a
    // texture of the window's size of its own, as on an SDR display with conv's colours (the image's into sRGB; null:
    // as stored), and its rectangle (x, y, w, h) read back: 8-bit RGB, top-down. The window's frame, swap chain and
    // colour table are left as they were. Main thread only. partial: a streamed image's tiles for the view were not
    // all on the GPU yet (drawn from a coarser level, as the window would be). more: draws the images beside it there too.
    bool RenderView(GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust, const CurveTable* curve,
                    const std::shared_ptr<const ColorConversion>& conv, UINT x, UINT y, UINT w, UINT h, std::vector<uint8_t>& rgb,
                    bool& partial, const std::function<void()>& more = {});

    // Brightness / contrast baked in on the GPU (compute shader, feature level 11+): reads the tiles of gpu (the
    // image img) and writes the rectangle (x, y, w, h) of it into planes. Main thread only. False, with err, when
    // there is no compute shader or the buffers do not fit: the CPU reference (adjust.h) can do it instead. A streamed
    // image's full-resolution tiles that are not on the GPU are uploaded one at a time for it; its planes may take
    // at most kMaxStreamedPlaneBytes (a gigapixel image is baked on the CPU, as its planes would take gigabytes).
    bool ApplyAdjust(GpuImage& gpu, const Image& img, const AdjustConstants& adjust, const CurveTable* curve, uint32_t x, uint32_t y,
                     uint32_t w, uint32_t h, GpuPlanes& planes, std::string& err);
    // The histogram under the curve (C key): 256 bins of gray (bins[0..255]), or of R, G and B (bins[0..767]), of
    // the values as 0..1 of the nominal range, from about a quarter of a million samples on a sparse grid of the
    // full-resolution tiles (a streamed image: of its finest pinned level). rect (x0, y0, x1, y1, pixels of img,
    // half-open): only those, null for all. Compute shader (hist_cs.hlsl) and its buffers made the first time; main
    // thread only. False, with err, without compute shaders.
    bool Histogram(GpuImage& gpu, const Image& img, const int* rect, uint32_t bins[768], std::string& err);
    // The values of an 8- or 16-bit image on the GPU, every pixel counted: channels (1: the first, 3: R, G, B) x 256 or
    // 65536 bins into counts, for the auto stretch (StretchFromCounts). Compute shaders (stats_cs.hlsl). Any thread:
    // one count at a time, the immediate context taken only while the commands are given and the result read (the
    // UI thread never waits for the GPU's work). False, with err, without compute shaders, for a float or a streamed
    // image, or when it did not work.
    bool CountValues(const GpuImage& gpu, uint32_t channels, std::vector<uint32_t>& counts, std::string& err);
    // Reads the planes back into img, interleaved again (allocated here).
    bool ReadPlanes(const GpuPlanes& planes, Image& img, std::string& err);

    // Called around ResizeBuffers so the D2D overlay can drop/recreate its target bitmap.
    std::function<void()> onBeforeResize, onAfterResize;

private:
    // Tiles of one image (or of one level of a streamed one) in a row-major grid of tileSize.
    struct TileGrid {
        GpuTile* tiles = nullptr;
        size_t cols = 0, rows = 0;
        uint32_t tileSize = 0, width = 0, height = 0;
        // The image's size in pixels of this grid, which a flipped view turns about: width x height, but for a
        // reduced level (a preview, a level of a streamed image) the full size over its scale, as the levels finer
        // than it see the image.
        double extentW = 0, extentH = 0;
        float leastScale = 0.5f;  // gLeastScale (image.hlsl)
    };
    bool EnsurePipeline();
    bool EnsureCompute();
    // The view of the curve table (t10 of the image and adjust shaders): made the first time, its contents written
    // again only when they changed. Null when it could not be made.
    ID3D11ShaderResourceView* CurveSrv(const CurveTable& t);
    std::string D3dMessages() const;  // last Direct3D debug-layer messages (DENEB_D3D_DEBUG=1), else empty
    void EnsureGlyphAtlas();
    void EnsureMips(GpuImage& gpu, const RawBayer* raw = nullptr);
    bool BindRawState(const RawBayer& bayer, ID3D11ShaderResourceView* toneSrv);
    void CreateRenderTarget();
    // Draws the tiles of grid that are on the GPU. mips: the image whose reduced levels may be built and read
    // (null: grid is a level of a streamed image, drawn as it is). rawLevel: tiles of this grid hold 1-ch Bayer mosaics
    // (t.srv) rather than RGBA16.
    void DrawTiles(const TileGrid& grid, GpuImage* mips, const Image& img, const ViewState& v, const AdjustConstants* adjust,
                   bool rawLevel, ID3D11ShaderResourceView* rawToneSrv, bool gpuIsRaw);
    // An image that is on the GPU whole.
    void DrawWhole(GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust);
    void DrawStreamed(GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust);
    // Level l of a streamed image, as an image of its own: 2^shift pixels of the image per pixel, no grid or values on a
    // reduced one. haveSource: img is the image it was made from.
    void DrawLevel(GpuImage& gpu, StreamLevel& l, const Image& img, const ViewState& view, const AdjustConstants* adjust, bool haveSource);
    // An adjustment's curve blocks in t10, beside the tiles (t0..t9). Without them (the buffer could not be made) the image is
    // drawn without curves rather than through an empty table: the adjustment to draw with, `without` filled for that.
    const AdjustConstants* BindCurves(const AdjustConstants* adjust, const CurveTable* curve, AdjustConstants& without);
    void DrawUpscaled(GpuTile& part, const GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust);
    // The pyramid of a streamed image and its pinned levels; null with err empty when img is not worth streaming.
    GpuImagePtr UploadStreamed(const Image& img, std::string& err, const UploadAhead* ahead) const;
    // Makes the texture of tile t of level l of a streamed image (any thread); src: the image the GpuImage was made
    // from (its own level and the next are read from it), scratch: room for a tile of that one. False when it failed (logged).
    bool MakeStreamTile(const GpuImage& gpu, const StreamLevel& l, GpuTile& t, const Image* src, Buffer& scratch) const;
    // The same on the UI thread, counted in the image's resident bytes.
    bool UploadStreamTile(GpuImage& gpu, StreamLevel& l, size_t index, const Image* src);
    void ReleaseStreamTiles(GpuImage& gpu, int keep = -1);  // every tile uploaded on demand but level keep's (pinned levels stay)
    // The level fit-to-window needs in the window as it is now: -1 when it is a pinned one, is not in memory or takes more than most.
    int FitLevel(const GpuImage& gpu, uint64_t most) const;
    DXGI_QUERY_VIDEO_MEMORY_INFO VideoMemory() const;

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGISwapChain1> swapChain_;
    UINT swapFlags_ = 0;            // the swap chain's flags: every ResizeBuffers gives them again
    HANDLE frameWait_ = nullptr;    // its frame latency waitable object (null: none, Present waits)
    bool frameWaited_ = false;      // the caller waited on it for the frame about to be drawn (FrameWaited)
    bool frameLate_ = false;        // the last wait ran out: no waiting until the handle is signalled again
    bool deviceLost_ = false;       // DeviceLost
    ComPtr<ID3D11RenderTargetView> rtv_;
    ID3D11RenderTargetView* drawRtv_ = nullptr;  // RenderView's target while it draws (EnsureMips binds it back)
    ComPtr<ID3D11Texture2D> layer_;  // SaveLayer's copy
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    // The image shader for files with a brightness / contrast adjustment: image_adjfree_ps.h while the pixels are
    // filtered, image_adjexact_ps.h while they are not (image.hlsl, PSMain). Made when first needed.
    ComPtr<ID3D11PixelShader> psAdjustFree_, psAdjustExact_;
    // Real-time GPU Bayer demosaic variants (raw.hlsl, made lazily when a Bayer RAW is first drawn).
    ComPtr<ID3D11PixelShader> psRaw_, psRawAdjustFree_, psRawAdjustExact_, downRawPs_;
    // Shaded relief and the terrain map (relief.hlsl): without an adjustment, with one while filtered, while not. Made
    // when either is first switched on, as their constants (b3).
    ComPtr<ID3D11PixelShader> psRelief_[3];
    ComPtr<ID3D11Buffer> reliefCb_;
    ComPtr<ID3D11VertexShader> downVs_;  // draws a tile's reduced levels (EnsureMips)
    ComPtr<ID3D11PixelShader> downPs_;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11Buffer> adjustCb_;  // b1: brightness / contrast (image.hlsl, adjust_cs.hlsl); written whenever used
    ComPtr<ID3D11Buffer> rawCb_;     // b2: Bayer pattern and camToSrgb (raw.hlsl); created lazily
    ComPtr<ID3D11ComputeShader> adjustCs_;  // brightness / contrast baked in (adjust_cs.hlsl)
    ComPtr<ID3D11Buffer> adjustCsCb_;       // its b0
    ComPtr<ID3D11Buffer> curveBuf_;         // the curve blocks (CurveSrv), made when a curve is first drawn
    ComPtr<ID3D11ShaderResourceView> curveSrv_;
    std::unique_ptr<CurveTable> curveLast_; // what curveBuf_ holds
    ComPtr<ID3D11ComputeShader> histCs_;    // the histogram under the curve (Histogram), made when first needed
    ComPtr<ID3D11Buffer> histCb_, histBins_, histStaging_;
    ComPtr<ID3D11UnorderedAccessView> histUav_;
    // The compute stage of the immediate context is set up by more than one thread (CountValues runs on the loader's):
    // whoever sets a compute shader holds this until it has dispatched and unbound it. (Each call into the context is
    // itself safe: the device is multithread protected, see CreateDevice.)
    std::mutex computeMutex_;
    bool multithread_ = false;              // the context is multithread protected (CreateDevice)
    std::mutex countMutex_;                 // one CountValues at a time: its buffers are reused
    ComPtr<ID3D11ComputeShader> countCs_, countSumCs_;  // CountValues, made when first needed
    ComPtr<ID3D11Buffer> countCb_, countCopies_, countSum_, countStaging_;
    ComPtr<ID3D11UnorderedAccessView> countCopiesUav_, countSumUav_;
    ComPtr<ID3D11DeviceContext4> countContext4_;  // its fence: signalled once the counts are copied back
    ComPtr<ID3D11Fence> countFence_;
    uint64_t countFenceValue_ = 0;
    std::unique_ptr<void, decltype(&CloseHandle)> countEvent_{nullptr, &CloseHandle};
    ComPtr<ID3D11Buffer> staging_;          // read-back buffer (ReadPlanes), reused
    UINT stagingCapacity_ = 0;
    D3D_FEATURE_LEVEL featureLevel_ = D3D_FEATURE_LEVEL_11_0;
    ComPtr<ID3D11SamplerState> pointSampler_, linearSampler_;
    ComPtr<ID3D11RasterizerState> raster_;
    ComPtr<ID3D11ShaderResourceView> glyphSrv_;
    std::shared_ptr<const ColorConversion> colorConv_;  // SetColorConversion
    struct ConversionSrv {  // the tables last used on the GPU: pictures of two profiles in one frame change them several times in it
        std::shared_ptr<const ColorConversion> conv;
        ComPtr<ID3D11ShaderResourceView> srv[3];
    };
    std::vector<ConversionSrv> convSrvs_;
    GamutFit fit_;                                      // of the picture being drawn, through it
    ComPtr<ID3D11ShaderResourceView> colorSrv_[3];      // its table (t11, 3D), curves in (t12) and out (t13)
    // A CMYK image's inks -> sRGB (t15, image.hlsl CmykColor): the table last drawn with, made when it changes.
    ID3D11ShaderResourceView* CmykSrv(const std::shared_ptr<const CmykTable>& table);
    std::shared_ptr<const CmykTable> cmykTable_;
    ComPtr<ID3D11ShaderResourceView> cmykSrv_;
    float glyphBox_[4] = {0, 0, 1, 1};
    float glyphAspect_ = 0.6f;
    float glyphBoxPx_ = 64.0f;
    HWND hwnd_ = nullptr;
    float backColor_[4] = {-1, -1, -1, -1};  // the swap chain's background colour (BeginFrame), none set yet
    float backSrgb_[3] = {0, 0, 0};          // the same as it was given: sRGB, for a drawing's transparent parts
    UINT width_ = 0, height_ = 0;
    std::atomic<UINT> viewW_{0}, viewH_{0};  // width_, height_ for other threads (the fit-to-window level of a streamed image)
    UINT maxTexture_ = 16384;
    std::string adapterName_;
    bool discrete_ = false;
    OutputInfo output_;   // SDR unless an HDR image is shown on an HDR display, or a wide one where Windows manages colour
    float wide_[3][3] = {};  // with output_.wide: SetOutput's matrix
    struct DisplayInfo {
        bool hdr = false;
        float peakNits = 1000;
        float sdrWhiteNits = 80;
        float primaries[4][2] = {};
        HMONITOR monitor = nullptr;
    } display_;
    bool displayForced_ = false;
    ComPtr<IDXGIFactory1> displayFactory_;  // the one display_ was read with
    DXGI_FORMAT backFormat_ = DXGI_FORMAT_B8G8R8A8_UNORM;
    // Streaming.
    std::atomic<uint64_t> streamBudget_{uint64_t(128) << 20};
    uint64_t frame_ = 0;
    bool streamPending_ = false, streamAwaited_ = false;
    std::atomic<bool> streamSettled_{false};  // the image on screen is drawn with all its tiles: the uploads ahead wait for it
    double awaitedSince_ = 0;  // when a frame first lacked tiles still in the image's file (0: none lacks any); for the log
    std::function<void()> tilesRead_;
    std::weak_ptr<GpuImage> lastStreamed_;  // the streamed image last drawn: the others keep no tiles but those of FitLevel
    std::vector<std::weak_ptr<GpuImage>> beside_;  // ... and those KeepBeside has
    bool drawingBeside_ = false;            // DrawBeside: a smaller share of the budget than the image on screen's
    double streamSpentMs_ = 0;              // this frame's uploads so far: one time for all of its images
    bool Beside(const GpuImage* gpu) const;
    GamutFit FitOf(GpuImage& gpu, const Image& img) const;
    Buffer streamScratch_;                  // a level-1 tile, reduced from the image on the CPU
};

} // namespace deneb
