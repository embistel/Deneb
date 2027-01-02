#pragma once
// Viewer window: startup orchestration, input, view state, navigation, ROI tools.
#include "adjust.h"
#include "adjustgpu.h"
#include "hud.h"
#include "keymap.h"
#include "light.h"
#include "loader.h"
#include "measure.h"
#include "player.h"
#include "renderer.h"
#include "settings.h"
#include "controller.h"
#include "stretch.h"
#include "browsethumbs.h"
#include "upscaleimage.h"
#include "xmp.h"

#include <windows.h>

#include <atomic>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct ITaskbarList3;

namespace deneb {

// Automated visual test: render one view through the real GPU path and save it as PNG, then exit.
struct ShotOptions {
    std::wstring out;          // empty = normal interactive run
    int width = 1280, height = 800;
    double zoom = 0;           // 0 = fit
    double cx = -1, cy = -1;   // image point to centre (default: image centre)
    uint32_t channel = 0;
    bool info = false, copy = false;
    int help = 0;              // --help-overlay [1..3]: that page of the quick help (F1)
    int stretch = -1;          // --stretch full|minmax|stf: the stretch of every file (App::Stretching; -1: as they open)
    int bayer = -2;            // --bayer off|file|RGGB|GRBG|GBRG|BGGR: DecodeOptions::bayer (-2: not given)
    uint32_t bands = 0;        // --bands b | r,g,b | ndvi .. | "(b4-b1)/(b4+b1)" | db, phase, intensity (DecodeOptions::bands)
    bool debugInfo = false;    // --debug-info: the info panel with its debug section (Deneb.ini debug_info=1)
    bool view = false;         // what Copy view copies instead of the window
    bool gdi = false;          // capture the CPU (first-frame, GDI) rendering instead of the GPU frame
    std::wstring filter;       // --filter: zoom filter (shots never read or write Deneb.ini)
    std::wstring background;   // --background dark|black|gray|white
    std::wstring grid;         // --grid on|off: the pixel grid and values, or zooming in smooth (by --filter)
    std::wstring zoomIn;       // --zoom-in values|grid|nearest|linear|smooth|upscaled, as in Deneb.ini
    bool upscale = false;      // --upscale, and --zoom-in upscaled: the shot waits for the view upscaled
    std::wstring statusPanel;  // --status-panel on|off: the bottom status panel
    std::wstring statusStyle;  // --status-style bar|island: Settings > Status panel style for this run
    std::wstring adjustStyle;  // --adjust-style pads|classic: Settings > Adjust panel style for this run
    std::wstring navigator;    // --navigator on|off|top-left|top-right|bottom-left|bottom-right: View > Navigator, in that corner
    bool fitWidth = false;     // --fit-width: View > Fit to width
    std::wstring continuous;   // --continuous off|below|right|above|left: View > Continuous frames, the next one there
    std::wstring titleBar;     // --title-bar on|off: View > Title bar (off, with --mouse at the top: its strip)
    std::wstring fitUpscale;   // --fit-upscale on|off: Settings > Enlarge small images for this run
    std::wstring pointerValue; // --pointer-value on|off: the point and pixel value under the pointer in the status panel
    std::wstring gpuCodec;     // --gpu-codec on|off: the Config setting (JPEG 2000 on the GPU) for this run
    std::wstring igpu;         // --igpu on|off: Settings > Integrated GPU for this run; force: on, up before the first decode
    std::wstring rawDevelop;   // --raw-develop on|off: Settings > Develop RAW files for this run
    std::wstring lens;         // --lens on|off: View > Lens correction for this run
    std::wstring cameraColor;  // --camera-color on|off: Settings > Camera colour for this run
    std::wstring fitsAutoColor;  // --fits-auto-color on|off: Settings > Open with auto colour (colour FITS) for this run
    uint32_t vramBudgetMB = 0; // --vram-budget MB: Deneb.ini vram-budget for this run (0: the setting)
    // --hdr-display peak[,white]|acm: treat the monitor as an HDR one, or as an SDR one with Auto Colour Management (tests on
    // SDR monitors), whose colours --display-colors names.
    float hdrPeak = 0, hdrWhite = 203;
    bool managedDisplay = false;
    int roi[4] = {-1, -1, -1, -1};
    int crop[4] = {};        // --crop x,y,w,h: crop to this part of the file first (the other options speak of the crop)
    // The adjustment of the image, or of the --roi selection: --adjust B,C  --light H,S  --rgb R,G,B  --hue H,S
    bool hasAdjust = false;
    Adjust adjust;
    std::vector<std::wstring> roiAdjusts;  // --roi-adjust x0,y0,x1,y1:B,C[,HI,SH,R,G,B,HUE,SAT] (any number)
    std::vector<std::wstring> roiCurves;   // --roi-curve x0,y0,x1,y1:m|r|g|b:x,y;... (any number; the rectangle of an
                                           // earlier --roi-adjust / --roi-curve: of that region)
    std::wstring tool;                     // --tool b|h|j|u|c|l|k|n: that panel open (and the icon bar) in the shot
    std::wstring curveMask;                // --curve-mask r|g|b|rg|..: the channels the curve panel's R G B buttons pick
    std::wstring panelHover;               // --panel-hover r|g|b|reset: the cursor on that button of the panel's foot; hue|sat: on J's ring, its circle
    std::wstring toolHover;                // --tool-hover b|h|j|u|c|l|k|n: the cursor on that icon (its label shows)
    int profile[2] = {-1, 0};              // --profile C[,H]: with --tool l / k, the line through shown row (column) C, H either side
    int mouse[2] = {-1, -1};               // --mouse X,Y: the cursor there (client px): the readouts of L, K and N
    bool noToolBar = false;                // --tool-bar off: as with Settings > Adjust tool icons off (panels only)
    int edges[3] = {-1, -1, -1};           // --tool-bar-edge / --file-slider / --frame-slider left|right|top|bottom: Settings > Layout
    bool noTags = false;                   // --point-tags off: as with View > Show point tags and focus points off
    bool noActivate = false;               // --no-activate: never take the keyboard focus (checks that post window messages)
    // --save-as <path>: first write the view through Save's own code path (dialog aside); the shot then shows
    // what is on screen afterwards, also when the open file itself was overwritten and read again.
    std::wstring saveAs;
    // --save-shot-at F: with --save-as, the save in the background as Save makes it (its thread, its bar, Esc), the
    // shot taken once it is F (0..1) of the way; the program ends when the save does.
    double saveShotAt = -1;
    // --resize SIZE (as typed in Save to: 800,600  800  50% ...) and --resize-fit crop|stretch|inside: the
    // --save-as resized so; --resize-with filter|fast|detailed: what enlarges it from 150% up. --quality N: the JPEG / WebP quality for this run (1..100).
    std::wstring resize, resizeFit, resizeWith;
    uint32_t quality = 0;
    bool saveXmp = false;      // --save-xmp: the --save-as with the colour adjustment kept in its XMP, as Save as offers
    bool saveTag = false;      // --save-tag: ... and the turn (--orient) in its orientation tag
    uint32_t page = 0;         // --page N: page N (1-based) of a multi-page file
    bool pageRow = false;      // --page-row: the row of pages (or frames) up, its thumbnails made
    int orient = 0;            // --orient N: the view turned / flipped as EXIF orientation N (1..8; 6: R, a quarter clockwise)
    int colorMap = -1;         // --colormap gray|viridis|inferno|helix|terrain: View > Colour map
    float relief = -1;         // --relief auto|N: View > Colour map > Shaded relief, the heights N times higher (0: Auto)
    std::wstring preset;       // --preset file: that colour preset (Adjust > Colour presets) on the image
    float mapShape = 0;        // --colormap-shape S: that map varied, -1..1 (as the bar dragged with the right button)
    bool colorBar = false;     // --color-bar: View > Colour map > Display colour map
    bool clipHighOn = false, clipLowOn = false;  // --clip-high V / --clip-low V: the bar's clipping warning marks
    double clipHigh = 0, clipLow = 0;
    std::wstring curves[kCurveCount];  // --curve / --curve-r / --curve-g / --curve-b / --curve-k x,y;x,y;...: the file's curves
    bool autoColor = false;    // --auto-color: as T (with --roi: of that region)
    // Colour management in a shot: converted to sRGB (the file a shot is), or with --display-profile to that ICC
    // profile, as a monitor with it shows the image. --color-management on|off: Settings > Colour management.
    // --display-colors, --out-of-gamut: those keys of Deneb.ini.
    std::wstring displayProfile, colorManagement, displayColors, outOfGamut;
};

struct LevelsAxes;  // app.cpp: where the levels strip puts its values (App::LevelsGeometry)

class App {
public:
    int Run(const std::wstring& path, const ShotOptions& shot = {});
    // Deneb.exe --list-keys: every item of deneb_keys.ini with its default keys, a line each to standard output
    // (UTF-8: section, item, keys, tab between), in the menus' order, [Browse] last. deneb_config.exe reads it.
    static int ListKeys();

private:
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT Handle(UINT msg, WPARAM wp, LPARAM lp);

    void Render();
    void Paint();  // the frame WM_PAINT asked for: Render, at the size the window has by now
    void GdiPaint();
    void GdiMessage(HDC dc, const std::wstring& msg, bool error, int w, int h, uint32_t bg);
    void OnDeviceReady(bool ok);
    void OnDeviceLost();
    void PresizeClient(int w, int h);  // the client area is about to be w x h (WM_NCCALCSIZE)
    void ResizeClient(int w, int h);   // the view, the swap chain and a frame for a client area of w x h
    void SizeSurface(int w, int h);
    void WarmUpGpuDecode();
    void KeepFramesForIgpu();
    static bool IgpuStarting();
    // Deneb's start is over: the GPU draws, the folder's list is here, and no GPU decoder is being started any more (after 5 s
    // whatever they do). What has no part in showing the first image waits for it (upscaling).
    bool StartIsOver();
    // A frame for a change: of the image too (it is drawn again). InvalidateOverlay: for what Direct2D draws alone
    // (the browse list's motion), the image as the last frame drew it (Render keeps it aside while the list is up).
    void Invalidate()
    {
        ++sceneEpoch_;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void InvalidateOverlay() { InvalidateRect(hwnd_, nullptr, FALSE); }
    void PlaceInitialWindow(const Image* img);
    // The window rect whose client area is cw x ch (`least` at least, the work area wa at most), centred on c, or
    // with its top-left corner at c (corner), inside wa. client: the client area it has then.
    RECT WindowRectFor(int cw, int ch, const RECT& wa, POINT c, bool corner, SIZE* client = nullptr,
                       SIZE least = {520, 360}) const;
    void SizeWindowToImage(double zoom);  // the client area the image at zoom, the window's centre and the view's kept
    void FitWindowToImage();              // View > Fit window to image (Shift+F): at the zoom it is shown at
    void SizeWindowToNext();              // Settings > Fit the window on Next / Previous: as a file opens
    void SaveWindowPosition();            // Settings > Remember window position: as the window closes
    void OpenPath(const std::wstring& path);
    void StartDirScan(const std::wstring& path);
    // The EXIF of the file on screen, for the info panel: read on a thread the first time the panel shows the file.
    void RequestExif();
    // The light the camera balanced the picture on screen for (ReadAsShotLight), for the colours' panel: likewise.
    void RequestAsShot();
    // What the info panel says of the picture's colours and light (light.h): read on a thread too, and there with the
    // picture when that was read ahead.
    struct LightOf {
        std::wstring key;  // the file and page
        std::weak_ptr<const Image> of;
        LightInfo info;
        uint32_t gen = 0;  // lightGen_ when it was asked for
    };
    void RequestLight();
    void NextLight();
    void StartLight(std::shared_ptr<const Image> img, const std::wstring& file, uint32_t page, const std::wstring& key, bool ahead);
    void OnLight(std::unique_ptr<LightOf> r);
    void TakeLight(const LightInfo& info);
    void DropLight();
    const LightCurve* InfoGraph() const { return lightReady_ && lightGraph_ ? &lightCurve_ : nullptr; }
    KelvinScale Kelvins() const { return {asShotReady_ ? asShot_ : 0}; }  // what the panel's temperatures read as
    std::wstring AsShotText(int shown) const;  // beside a temperature shown: "As shot", or that and its number; empty: not known
    void OnLoaded();
    void ShowEntry(const EntryPtr& e, bool preview = false);
    bool ShownFailed(std::string& why) const;  // the image wanted could not be decoded
    bool Preview() const { return image_ && image_->IsPreview(); }
    // A preview shown while the image itself is decoded: nothing can be done with it yet. (A picture too large for the memory,
    // Image::tiles, stays a preview: its parts are read from the file, and what needs every pixel is not for it.)
    bool Decoding() const { return Preview() && !image_->tiles; }
    void Navigate(int target, bool request = true);  // request false: what is cached shows, nothing is decoded yet
    // Next (dir 1) or Previous (-1): the index, round the folder's end with Settings > Loop through the folder (a held
    // key's repeat too, which says nothing of it).
    int StepTarget(int dir, bool repeat);
    void RequestAround();
    void UpdateTitle();

    // animation playback (frame 1 is the cached still; the rest come from player_)
    void StartAnimation();
    void StopAnimation();
    void OnAnimTick(WPARAM token);
    void OnAnimNotify(WPARAM token);
    void AdvanceFrame();
    void ShowAnimFrame(AnimFrame& f);
    void ToggleAnimPause();
    void PlayAnimation();         // its clock on from the frame on screen
    void HoldFrames(bool over);   // the pointer over the row's thumbnails: a playing animation waits, to pick one from them
    bool OverFrames(int x, int y) const;
    void StepFrame(int dir);
    std::wstring AnimText() const;

    // Pages of a multi-page file (TIFF): each is a source of its own in the loader ("path|N"), decoded, prefetched and
    // cached like a file. They take the keys of animation frames (next / previous, first / last, P plays them).
    std::wstring CurrentSource() const { return PageSource(currentPath_, page_); }
    std::wstring ShownFile() const { return SourceFile(ShownPath()); }
    uint32_t ShownPage() const { uint32_t p = 0; SourceFile(ShownPath(), &p); return p; }
    bool MultiPage() const { return pageCount_ > 1; }
    void ShowPage(uint32_t page, int dir = 0);  // dir: the way the pages are going (0: from the page on screen)
    void ResetPages();                          // another file: its first page, count unknown, not playing
    void SetPagePlay(bool on);
    void OnPageTick();
    std::wstring PageText() const;
    // Frames of an animation and pages alike: next / previous, first / last, play / pause.
    void StepPageOrFrame(int dir);
    void GoToFirstOrLast(bool last);
    void TogglePlay();
    void SeekFrame(bool last);

    // view
    void AutoFit(bool allowUpscale);
    void Refit();                // a fitted view fitted again (the window's size, an animation's frame), enlarged as it was
    void FitWhole(bool allowUpscale);  // the whole image fitted, whatever the view was
    void FitToWidth();           // View > Fit to width (W); to the height, FitsHeight
    bool FitsHeight() const;     // W fits to the height: the frames are joined side by side, or not at all and the image is higher than the window's shape
    void SetFitUpscale(bool on);
    double FitZoom() const;
    double SideZoom() const;     // ... and at which it is as wide as the window, or as high (FitsHeight)
    double MinZoom() const;      // the furthest out of all
    double LowestLevel() const;  // ... and of the zoom levels
    void ClampView();
    void ZoomAt(double newZoom, double cx, double cy);
    void ZoomStep(int dir, double cx, double cy);
    // The display stretch: how the image's values meet the screen, gray or through a false colour (View > Colour map),
    // the window (view_.lo, hi) and midtones balance (view_.mid) the shader takes them through. It is never the
    // image's: nothing of it is saved with the file, as the adjustments are (the tone levels, H, are one of those).
    // Full: the full bit depth (a DICOM file: its own window); MinMax: the smallest to the largest value; Stf: the
    // screen transfer function of astronomy programs (stretch.h), the sky background dark and the faint detail lifted.
    enum class Stretching { Full, MinMax, Stf };
    // The window and midtones fitted to the image shown, as the stretch in effect has them (or the lock's).
    void FitStretch();
    // stretchStats_ of the image shown: measured ahead by the loader, or now (once for each image).
    void MeasureShownStretch();
    // The stretch in effect, as the A key's toast says it.
    std::wstring StretchText() const;
    // A, the auto stretch of the image shown, on or off: astronomy files have their own, on as they open, the rest
    // theirs, off (full bit depth). Which auto stretch, the STF or min..max, is View > Colour map (settings_.stretchStf).
    bool& StretchOn() { return image_ && AstroImage(*image_) ? astroStretchOn_ : stretchOn_; }
    void ToggleAutoStretch();  // A
    Stretching StretchMode() const
    {
        const bool on = image_ && AstroImage(*image_) ? astroStretchOn_ : stretchOn_;
        return !on ? Stretching::Full : settings_.stretchStf ? Stretching::Stf : Stretching::MinMax;
    }
    // The stretch in effect: a gray view's alone (a gray image, or one channel shown by itself), as the colour map is,
    // and a Bayer frame's sites (StretchView); a colour picture is shown at its full bit depth, its tone the tone
    // levels' (H) and the curves' (C), and A does nothing there. Under the log helix, which is a stretch of its own,
    // and of a camera RAW's mosaic, the STF gives way to full bit depth.
    Stretching ShownStretch() const;
    bool ScreenToImage(int sx, int sy, int& ix, int& iy) const;
    // The image as shown (view_.orientation applied): its size, and points of the window <-> points of the image
    // (continuous: (0, 0) is the corner of pixel (0, 0)). Image coordinates are the file's whatever the orientation.
    uint32_t DisplayWidth() const;
    uint32_t DisplayHeight() const;
    void WindowToImage(double sx, double sy, double& ix, double& iy) const;
    void ImageToWindow(double ix, double iy, double& sx, double& sy) const;
    void ImageRectToWindow(double x0, double y0, double x1, double y1, float r[4]) const;  // left, top, right, bottom
    // R / Shift+R / M / Shift+M: orientation `by` (6, 8, 2, 4) applied to the view, remembered for the file.
    void Orient(int by);
    void SetOrientation(int o);
    int OrientationOf(const std::wstring& source) const;  // as remembered for the file (any page of it): 1 if none
    POINT ZoomAnchor() const;
    // fineRate: x1.1 a notch (Fine zoom in / out) whatever the step; glide: whole notches glide there (GlideZoom).
    void WheelZoom(int delta, bool fineRate, POINT p, bool glide = false);
    double LadderZoom(double z, int dir) const;  // the zoom level next to z, in (dir > 0) or out; z at the levels' end
    // A wheel notch's zoom shown on its way: from the zoom as it is to z over kZoomGlideMs, the image's point at p kept
    // there, a step each frame (Render); another notch meanwhile goes on from where this one is headed.
    void GlideZoom(double z, POINT p);
    void ZoomGlideStep();
    void EndZoomGlide();  // at once where it was headed

    // tools
    // (Of a picture too large for the memory the selection is read from the file; the whole of it, or a selection too large
    // too, is null, and a toast says so.)
    ImagePtr SelectionImage();
    // For what works on every pixel: of a picture read in tiles that does fit in the memory, starts decoding it whole (a toast
    // says so) and is true; it takes this one's place, the view kept. False for any other.
    bool NeedWhole();
    bool WholeFits() const;
    // Pixels of image_ (of the picture in memory, Image::tiles) under a rectangle of the full image's.
    void RectInMemory(const int full[4], int out[4]) const;
    // Save / Copy output with brightness / contrast baked in (the selection or the image), on the GPU.
    bool HasAdjustment() const;
    bool BakeForOutput(const ImagePtr& raw, BakedImage& baked, std::string& err);
    ImagePtr AdjustedImage(const ImagePtr& raw, std::string& err);  // OutputImage, not turned
    ImagePtr OutputImage(const ImagePtr& raw, std::string& err);
    // Before pixels are written out (Save, Save as, Copy): a JPEG nvJPEG decoded is decoded again by libjpeg-turbo
    // and shown so from then on, so what is written does not hang on which decoder happened to show it. raw:
    // image_ or SelectionImage(); given back for the image now on screen.
    ImagePtr PixelsForOutput(const ImagePtr& raw);
    // Save and Save as write in the background. PrepareOutput does on this thread what needs the renderer (the
    // adjustments baked in and read back, a .jph encoded straight from the GPU's buffers) and leaves the rest
    // (turning, encoding, writing) to job.work, which StartSave runs on a thread of its own while the window shows
    // how far it is (ProgressNow). Until it is done (OnSaved) keys and buttons do nothing but Esc, which cancels it
    // (SaveBlocks). PNG, TIFF, JPH, JPEG or WebP (8-bit, at settings_.saveQuality), or the lossless crop of a JPEG
    // file (see PrepareOutput for which a .jpg is). Every file is written through a temporary one (WriteFileSafely):
    // a cancel or a failure leaves the file as it was.
    using SaveWork = std::function<bool(Progress& progress, std::string& err, std::wstring& note)>;
    // The size an output is resampled to (Save as's size); 0 x 0: as it is. Before that, the part of the image as
    // shown (turned) that is kept, when a size of another aspect ratio crops it (0 wide: all of it).
    struct OutputSize {
        uint32_t width = 0, height = 0;
        uint32_t cropX = 0, cropY = 0, cropW = 0, cropH = 0;
        EnlargeWith enlarge = EnlargeWith::Filter;
        bool Any() const { return width && height; }
    };
    // Save as's choices: a colour adjustment of the whole image kept in the XMP of the file written, its pixels as the
    // file has them (a copy of the file itself when nothing else changes them and the type is its own); WebP lossless.
    struct SaveOptions {
        bool adjustInXmp = false;
        bool lossless = false;
        bool turnInTag = false;  // a turn of the view in the file's orientation tag (a type with one), its pixels not turned
    };
    // A file moved to another drive or copied (F7, F8) is a job of the same kind: title says what it is, finish takes
    // OnSaved's part, and the bar waits showAfter ms (a photo is copied before it would be seen).
    struct SaveJob {
        std::wstring path, name;  // the file written
        std::wstring from;        // the file read (the one on screen, or the one moved or copied): its XMP is left alone
        std::wstring title;       // the bar's text before the stage: "Saving name" when empty
        std::function<void(SaveJob& job)> finish;
        double showAfter = 0;
        SaveWork work;            // note: what was applied, which encoder a .jph came from
        Progress progress;
        std::thread thread;
        bool ok = false;
        std::string err;
        std::wstring note;
        bool over = false;        // over the file on screen ...
        bool reload = false;      // ... which is read again: a crop, an adjustment, a turn is in it now
        bool dropAdjust = false;  // ... and its adjustment and turn stop being applied once it is back (savedOver_)
        AdjustSet own;            // savedOwn_
        double started = 0;
    };
    bool PrepareOutput(const std::wstring& path, UINT typeIndex, const ImagePtr& raw, SaveJob& job, std::string& err,
                       OutputSize size = {}, const SaveOptions& opt = {});
    void FinishOutput(const SaveJob& job);  // the file written: the image on screen read again, or ...
    void StartSave(const std::wstring& path, UINT typeIndex, const ImagePtr& raw, OutputSize size = {}, const SaveOptions& opt = {});
    void OnSaved();
    bool SaveBlocks(UINT msg, WPARAM wp, LPARAM lp);
    // The same, all of it on this thread (the shot's --save-as).
    bool WriteOutput(const std::wstring& path, UINT typeIndex, const ImagePtr& raw, std::string& err, std::wstring& note,
                     OutputSize size = {}, const SaveOptions& opt = {});
    // The bar at the bottom of the window (and on the taskbar button): a save, or the file on screen being read and
    // decoded, once that has taken 300 ms. 0: nothing under way; 1: something, nothing to show yet; 2: text and bar.
    int ProgressNow(std::wstring& text, double& at, double& upTo, bool& known);
    void DrawProgress();
    void DrawHelp();  // F1's page over the window, with the keys as deneb_keys.ini has them now
    Hud::HelpGroup BrowseHelp();                   // ... the browse list's rows (browse.cpp)
    std::vector<std::wstring> BrowseListKeys();    // ... the keys that bring the list up
    void TaskbarProgress(int state, double at);  // state: TBPF_*
    // The file on screen is a lossy JPEG decoded from its DCT blocks: a crop of it can be saved with no re-encoding.
    bool JpegCropPossible() const;
    void CopySelection();
    bool ViewPixels(std::vector<uint8_t>& rgb, uint32_t& cw, uint32_t& ch, bool& partial, const wchar_t*& why);  // what it copies
    void CopyView();  // Ctrl+Shift+C
    // The adjustments of the file on screen as the image shader takes them (null: none); curve: their curve table
    // when they need one. For Render and Copy view.
    const AdjustConstants* DrawAdjust(AdjustConstants& c, CurveTable*& curve);
    void CropToSelection();
    void UndoCrop();
    void SetColorMap(uint32_t m);
    void SetRelief(bool on, float factor);  // View > Colour map > Shaded relief, Relief height (0: Auto)
    std::wstring ReliefText() const;        // "Auto, x1.3"
    bool GrayView() const;     // a gray image, or one channel shown alone: what a colour map and the bar are for
    // What the stretch (A, Ctrl+Shift+A, the colour bar's ends) is for: a gray view, or a Bayer frame shown as its sites
    // (Ctrl+5, Ctrl+6: one value a site). Not a colour picture (ShownStretch).
    bool StretchView() const;
    bool ColorMapped() const;  // a colour map on, over what is on screen
    bool HelixShown() const;   // the log helix on, over what is on screen
    // View > Colour map > Display colour map: the bar, and its marks (the clipping warning; 0 low, 1 high).
    void SetColorBar(bool on);
    bool ColorBarRect(D2D1_RECT_F& bar) const;
    void ColorBarMarks(const D2D1_RECT_F& bar, float arrowY[2], float labelY[2]) const;
    // The tab of the bar's low (0) or high (1) end, where its value is written; dragged, it sets the window by hand.
    // False: the bar has none (no bar, or the alpha channel shown).
    bool ColorBarEnd(const D2D1_RECT_F& bar, int end, D2D1_RECT_F& tab) const;
    int ColorBarHit(int x, int y) const;
    bool ColorBarPress(int x, int y, bool right);
    void ColorBarDrag(int x, int y);
    void ColorBarRelease();
    // The colour map's variation (colormap.h MapShape), each map its own for the session: the bar dragged sideways
    // with the right button; two quick right clicks on it put it back.
    void SetMapShape(float shape, bool toast);
    void SetStretchKind(bool stf);  // View > Colour map > Auto: STF or min..max, which A turns on
    void DrawColorBar();
    void SetClipMark(int i, bool on, double value);
    double ClipMarkValue(double v) const;
    void Save();
    // Save as: the selection or the image, turned as shown, in the folder of the file on screen under a name asked as
    // Rename asks it, in its own size or another one (the list of [Resize] in Deneb.ini); then where a colour adjustment
    // goes (the pixels, or the XMP), the type and its quality. The image on screen stays as it is.
    void SaveAs();
    // The adjustment on screen can be kept in an XMP: there is one, of the whole image (no region).
    bool AdjustInXmpPossible() const;
    // Ctrl+E: the file on screen selected in an Explorer window of its folder.
    void ShowInExplorer();
    // Alt+C: the file itself onto the clipboard, as Explorer's Ctrl+C puts it (to paste into a folder, a mail, a chat).
    void CopyShownFile();
    void OpenDialog();
    void Reload();
    void DeleteCurrent();
    void RenameCurrent();
    // F7 / F8: the file on screen moved or copied to a folder, asked in a small dialog that lists the recent ones
    // ([Recent folders] in Deneb.ini) and, under the box, nine folder slots that keys 1 to 9 send it to ([Folder slots]);
    // Shift+F7 / Shift+F8 (ask false): to the last one, without asking. Another file of that name there is never
    // replaced: the new one is "name (2).ext". A move goes on to the next image.
    void SendCurrent(bool move, bool ask);
    // What follows a file leaving the folder (deleted, moved away): the next image comes up, toast says where it went.
    void DropCurrent(const std::wstring& path, const std::wstring& toast);
    // What Deneb keeps for a file under its path (its adjustments, its turn) goes on under another one.
    void CarryFileState(const std::wstring& from, const std::wstring& to);
    void ToggleFullscreen();
    void Toast(const std::wstring& text, double ms = 1800);
    static unsigned KeyMods();  // Ctrl/Shift/Alt held, as Keymap flags
    void OnKey(WPARAM vk);
    void PressKey(WPARAM vk, bool repeat);  // a key (or a controller's button as one) pressed or repeating: its command
    void ReleaseKey(WPARAM vk);             // ... let go: what it held ends
    void DoCommand(uint32_t id);  // a key that is not in a menu
    void RunCommand(uint32_t id);  // what a key or a wheel notch bound to it does (deneb_keys.ini)
    void OnWheel(int delta, WPARAM keys, POINT p);  // WheelUp / WheelDown with the modifiers held: their command

    // Adjustments: kept per file for this session, drawn by the image shader and baked in when the file is saved.
    // Each tool is a panel (the icon bar on the right, its key, or Alt+Space > Adjust opens and closes it; another
    // takes its place): Tone (B) brightness / contrast on a square, Levels (H, X) the tone levels on a strip (three
    // handles: black, mid, white), Color (J) the R G B balance, hue and saturation in one circle, Curve (C) the
    // curves. A press in the panel and its drag set the values where the cursor is (one undo step); elsewhere the mouse
    // does what it always does.
    // The measure tools share the bar (their section above the adjust tools); one of them is open at a time, beside the
    // adjust panel open (measure_, tool_: neither closes the other): ProfileH (L) and ProfileV (K) the profile along the
    // shown row (column) a press with Ctrl puts the line on, its band widened by dragging across; Stats (N) the
    // statistics and histogram of the selection, else of the image. The mouse without Ctrl does what it always does.
    // Tag (D), last in that section, the point tags of the file (XMP): a click on the image puts one there.
    enum class Tool { None, Tone, Levels, Color, Curve, ProfileH, ProfileV, Stats, Tag };
    static constexpr int kToolCount = 4;      // Tone .. Curve: the adjust tools (Adjust menu)
    static constexpr int kMeasureCount = 3;   // ProfileH .. Stats: the measure tools (Measure menu, its first items)
    static constexpr int kIconCount = kToolCount + kMeasureCount + 1;  // icon i is Tool(i + 1); the last Tag
    // Then the bar's buttons, which open no panel: rotate (a click clockwise, the right button counter-clockwise) and
    // flip (a click horizontally, the right button vertically). Their icons show how the image is turned (TurnLook).
    static constexpr int kButtonCount = 2;
    static constexpr int kBarCount = kIconCount + kButtonCount;
    void ToolButton(int b, bool right);
    // The image as shown (its file's tag, then the view's turn), as the turn buttons' icons draw it: turned by quarter
    // quarters clockwise, then flipped across one of the screen's axes. Each key or button changes its own: R / Shift+R
    // a quarter (a flip seen turned is the other one, so H and V change places), M H, Shift+M V (both flips are a half
    // turn: the quarters take it, so the one flip icon shows the flip there is). Kept while it is the file shown and the
    // orientation it makes; else (another file, another way there) the plainest: the fewest flips, then the fewest
    // quarters, H before V.
    struct TurnLook {
        int quarter = 0;
        bool h = false, v = false;
        std::wstring path;
    };
    mutable TurnLook turnLook_;
    const TurnLook& Look() const;
    int FileTurn() const;  // the orientation tag of the file shown (already in its pixels as decoded)
    static bool IsMeasure(Tool t) { return t >= Tool::ProfileH; }
    static bool IsProfile(Tool t) { return t == Tool::ProfileH || t == Tool::ProfileV; }
    struct FileAdjust {
        AdjustSet set;
        AdjustHistory history;
        AdjustSet own;                      // Current: the one on the image before none or the original (SwitchColour)
        std::optional<AdjustSet> switched;  // what the last switch put there: another one right after it is the same undo step
    };
    const FileAdjust* AdjustOf(const std::wstring& path) const;
    FileAdjust* AdjustOf(const std::wstring& path);
    std::wstring AdjustKey(const std::wstring& source) const;  // adjusts_'s key of a source (a DICOM file's frames: the file's)
    std::wstring ShownPath() const { return shown_ ? shown_->path : CurrentSource(); }  // the source on screen
    uint32_t SourceWidth() const { return original_ ? original_->FullWidth() : image_ ? image_->FullWidth() : 0; }  // uncropped file
    uint32_t SourceHeight() const { return original_ ? original_->FullHeight() : image_ ? image_->FullHeight() : 0; }
    bool ToolsShown() const;    // the panels and the regions' outlines can be drawn
    bool ToolBarShown() const;  // and the icons too (Settings > Adjust tool icons), the pointer's too
    bool ToolBarFixed() const;  // ... they are there for good, or as long as a tool is open: what is laid out beside them
    // The bar's sizes (client px): its icons 36 px at 100%, smaller (down to 24) when the window is too short for them.
    struct BarLayout {
        float icon, gap, pad, section, margin;
    };
    BarLayout ToolBarLayout() const;
    float BarStart() const;               // what is left free before it at the window's top (the title strip's room; 0: a title bar)
    D2D1_RECT_F ToolBarRect() const;      // the icon bar along its edge: its first part's start to its second part's end
    // r kept clear of the icon bar where they meet: a rectangle along the bar's edge moves in from it, one across it
    // is cut short of it (gap between).
    D2D1_RECT_F ClearOfBar(D2D1_RECT_F r, float gap) const;
    D2D1_RECT_F ClearOfPanel(D2D1_RECT_F r, float gap) const;  // a profile's graph cut short of the adjust panel open

    D2D1_RECT_F ToolIconRect(int i) const;
    int ToolIconAt(int x, int y) const;   // the icon under (x, y): 0..kBarCount-1 (kIconCount.. the buttons), -1 none
    D2D1_RECT_F PanelRect(bool measure) const;  // where the bar puts an adjust tool's panel, or a measure tool's, each alone
    D2D1_RECT_F ToolPanelRect() const { return PanelRect(false); }  // the open adjust tool's: its title, then the control
    D2D1_RECT_F MeasurePanelRect() const;  // the statistics' or the tags', clear of the adjust panel open with it
    RECT ToolControlRect() const;         // the adjust control's square (the colour circle fills it)
    RECT MeasureControlRect() const;      // the statistics', under their title
    bool AdjustOpen() const { return tool_ != Tool::None && ToolsShown(); }
    bool InAdjustPanel(int x, int y) const;
    bool InMeasurePanel(int x, int y) const;  // (a profile has no panel)
    bool InToolPanel(int x, int y) const { return InAdjustPanel(x, y) || InMeasurePanel(x, y); }
    void SetTool(Tool t);                 // an adjust tool: open, it closes; another: in its place (None: closed). A measure tool: SetMeasure
    void SetMeasure(Tool t);              // the same of the measure tools
    bool ToolUsable(Tool t, bool toast);  // J needs RGB, C a channel that is not alpha (toast: say why not)
    // A press in the panel (true: the panel took it). shift: held with it (the axis lock), as the mouse message says.
    bool ToolPress(int x, int y, bool right, bool shift);
    void ToolMove(int x, int y, bool shift);
    void ToolRelease(bool cancel);        // end of a drag: one undo step (cancel: Esc, as it was)
    bool BeginToolEdit();                 // the target of a press (TargetRegion) and its values before it
    // The open tool's values for the control point (px, py) (client px). lock (Shift held): only along the axis
    // nearest the way the point went from where the press found the handle (B, X, H: across or up; J's R G B point:
    // one of the three spokes). J: what the press took (colorPart_): the R G B point, the hue as the pointer goes
    // round the ring since the press, or the saturation as it goes in or out since the press.
    void SetToolValue(double px, double py, bool lock);
    // The colour circle (J): R G B are a point in it, as on a colour wheel (a channel +100 at its own colour on the
    // ring, -100 at the opposite one, the three adding up to 0), the hue the ring turned, the saturation the size of
    // the circle inside it (SaturationRadius). A press on the handle takes the point where it is; on the ring, the
    // hue; on the saturation circle, the saturation (the nearer of the two when both are in reach); anywhere else the
    // point comes to the cursor. A right-click puts back to 0 what a press there would take.
    enum class ColorPart { None, Rgb, Hue, Saturation };
    ColorPart ColorPartAt(int x, int y) const;
    static void ClearColorPart(ColorPart part, Adjust& a);
    bool ToolHandle(double& hx, double& hy) const;  // where the values shown put the handle (client px)
    bool HandlePoint(const Adjust& a, double& hx, double& hy) const;  // ... where values a put it
    // The region a press adjusts while there is a selection: the adjusted region under the selection's centre,
    // which now follows the selection, else a new one, a copy of the image's adjustment and curves (nothing jumps).
    // -1 without a selection, -2 refused (16 regions already; a toast says so).
    int TargetRegion(AdjustSet& set);
    int PeekRegion(const AdjustSet& set) const;  // what TargetRegion would take (-1: the image, or a new region)
    Adjust ShownAdjust() const;           // the values the panel shows: of the target, or of what it would be
    const Curve* ShownCurves() const;     // the same of the curves (kCurveCount)
    // Curves (C): the histogram under the curve; a left drag adds a point (or takes the one under the cursor) and
    // moves it, a right-click takes a point away (an end goes back to its corner). The master curve in the
    // composite view, a channel's own when that channel is shown alone.
    // The channels the curve panel edits (bit 0 R, 1 G, 2 B; a CMYK picture's C, M, Y and 3 K): all of them (the
    // master curve, CurveAll) unless the buttons under the square pick fewer, or one channel is shown alone (that
    // one). A gray image: all (its master).
    uint32_t CurveMask() const;
    uint32_t CurveAll() const;       // the mask of all the channels: 7, a CMYK picture's 15
    uint32_t CurveChannels() const;  // the buttons under the square: 3 (R G B), 4 (C M Y K), 0 (gray)
    // The curves of the target a mask edits (the master, or those of the picked channels); n of them.
    int CurvesOf(Curve* all, uint32_t mask, Curve* out[4]) const;
    void UpdateCurveHistogram();          // curveBins_ of what the curve panel adjusts, when that changed
    Curve* TargetCurves();                // the curves a drag edits (kCurveCount): the region's or the image's
    bool CurveAt(int x, int y, float& u, float& v) const;  // client px -> curve units (0..1 inside the square)
    int CurvePointAt(int x, int y) const;  // the point under (x, y), -1 none
    bool CurveHit(int x, int y, float& px, float& py) const;  // ... its place (curve units): of the nearest point of the edited curves
    void UpdateCurveHot(int x, int y);
    void CurvePress(int x, int y, bool right);
    void CurveMove(int x, int y);
    // The foot of an adjust tool's panel, just under its square: the reset icon at the left (every value of the tool
    // back to 0) and, for the curves, the R G B (C M Y K) buttons next to it, for the levels the Auto button.
    // PanelButtonAt: 0..2 a channel, 3 the reset, 4 Auto, 5 K, 6 the classic panel's original, 7 its presets, -1 none.
    D2D1_RECT_F PanelResetRect() const;
    D2D1_RECT_F PanelChannelRect(int c) const;
    D2D1_RECT_F PanelPresetsRect() const;     // the classic panels' Presets
    int PanelStateTabs() const;  // the tabs None, Original, Current (ColourState) at the right end: 3; 1, the one shown (a click: the next); 0
    D2D1_RECT_F PanelStateRect(int i) const;  // (one without a tab: empty)
    D2D1_RECT_F PanelFootEnd() const;         // the last tab before those
    bool PanelHasAuto() const;
    D2D1_RECT_F PanelAutoRect() const;
    int PanelButtonAt(int x, int y) const;
    bool PanelPress(int x, int y, bool right);  // true: it was on a button
    static void ClearToolValues(Tool t, Adjust& a);  // the tool's Adjust values back to 0
    void ResetTool();                     // the open tool's values back to 0, one undo step
    void DrawToolBar();
    void DrawToolPanel();
    void DrawCurveOverlay(const RECT& square, const Hud::PanelFootView& foot);  // foot: drawn with the square
    // Levels (H, X): the strip, B's square (ToolControlRect) edge to edge, the values across it from 0 to 1.0 at the
    // right (past it, when the image has values there, its headroom: a zone of its own, log2), the handles' heights up
    // it (-100..100, 0 in the middle). Three handles of two values each: black (black point, shadows), mid (its place from black to white,
    // the gamma; the midtone contrast), white (white point, the exposure; highlights). A drag of a handle sets its
    // two values (Shift: after a few px only along the way it went further); elsewhere in the strip a drag across is
    // the exposure (black and white scaled about 0, left brighter), the wheel over it too, in thirds of an EV. A double
    // click or a right-click on a handle puts its two values back, elsewhere all six; the middle button on a handle
    // asks for its two values. Auto (the foot) puts black and white at the darkest and lightest levelsAutoClip of the
    // samples (a right-click on it: 0.1, 0.2 or 0.5%).
    enum LevelsPart { kLvBlack, kLvMid, kLvWhite, kLvExposure };
    LevelsAxes LevelsGeometry() const;   // where the values are in the strip (client px)
    int LevelsHandleAt(int x, int y) const;  // the handle within reach of (x, y) or of its marker, -1 none
    bool LevelsHandlePoint(const Adjust& a, int part, double& hx, double& hy) const;
    int LevelsTop() const;                // the white point's furthest (kLevelsUnit units): 1.0, or the headroom's top
    bool LevelsPress(int x, int y, bool right);  // true: taken
    void LevelsMove(int x, int y, bool shift);
    void LevelsDrag(Adjust& a, int part, double dx, double dy) const;  // the press's values, the part moved by dx, dy
    void LevelsReset(int part);           // a handle's two values back (-1: all six), one undo step
    bool LevelsWheel(int delta, POINT p); // over the strip (true: taken): the exposure a third of an EV a notch
    bool LevelsDoubleClick(int x, int y);
    bool LevelsAsk(int x, int y);         // the middle button: a handle's values in a box (true: taken)
    void AutoLevelsTool();                // the Auto button
    void AutoBalanceTool();               // the colours' Auto WB button
    // The classic panels (classic.cpp; Settings > Adjust panel style): B's, H's and J's values, a slider a row, in the place
    // of the square, the strip and the circle, and as wide. A press on a knob takes it, on its line brings it there; Shift: fine; a right-click or a
    // double click: back to 0; the wheel a step; a click on its number asks for it. The foot has the other panels' tabs, and
    // two of its own, which the curves have then too: the colour presets' menu and, while it is held, the original.
    static constexpr int kClassicRows = 16;  // of the three
    struct ClassicLayout {
        D2D1_RECT_F panel{};
        int first = 0, last = 0;  // the open tool's rows: first .. last - 1
        float labelLeft = 0, trackLeft = 0, trackRight = 0, valueLeft = 0, valueRight = 0, rowH = 0, rowTop[kClassicRows]{};
    };
    enum class ClassicPart { Label, Track, Value };
    struct ClassicSpot { int row = -1; ClassicPart part = ClassicPart::Label; };
    bool ClassicStyle() const { return settings_.adjustStyle == AdjustStyle::Classic; }
    bool ClassicPanel() const { return ClassicStyle() && (tool_ == Tool::Tone || tool_ == Tool::Levels || tool_ == Tool::Color); }  // one is open
    bool LevelsStrip() const { return tool_ == Tool::Levels && !ClassicStyle(); }
    void ClassicRange(int& first, int& last) const;  // the open tool's rows
    float ClassicHeight() const;  // the sliders' with all the room they want (client px)
    ClassicLayout ClassicGeometry() const;
    ClassicSpot ClassicAt(int x, int y) const;        // row -1: none
    void ClassicSet(Adjust& a, int row, double place);
    void ClassicPut(int row, double place);
    bool ClassicPress(int x, int y, bool right);
    void ClassicApply(bool fine);
    void ClassicMove(int x, bool fine);
    bool ClassicDoubleClick(int x, int y);
    bool ClassicWheel(int delta, bool ctrl, POINT p);
    void ClassicAsk(int row);
    void DrawClassic(float titleEnd);
    bool AskText(POINT at, const std::wstring& caption, std::wstring& text);  // a small box by at (client px); false: cancelled
    void StoreTarget(const Adjust& a);    // a as the values of the press's target (the region or the image)
    void UpdateLevelsSamples();           // levelsSamples_ of what the panel adjusts, when that changed
    int ContrastPivot();                  // the median the B pad's contrast turns about (the levels done), 1/10000
    void DrawLevels(const RECT& strip, const Hud::PanelFootView& foot, float titleEnd);  // titleEnd: the panel title's right end
    bool LevelsEvShown() const;           // the exposure's readout is lit: set now, or a moment ago
    void StartLevelsTimer();
    void LevelsTick();                    // TIMER_LEVELS: the readout and the hint fade
    // Measure tools. What they read: the channel shown alone, else every colour channel (gray: the one).
    MeasureChannels MeasuredChannels() const;
    std::wstring StatsTable(const SampleStats* stats, const MeasureChannels& ch, size_t room = 0) const;
    // The profile's graph (client px): along the window's bottom or top (L), its right or left (K), on the side the
    // line is not; its length is the part of the line measured.
    D2D1_RECT_F ProfileBand(bool vertical) const;
    // The spectrum's box: beside the graph toward the window's middle, as thick as it, on the half of its length away
    // from the title and statistics (title: their size); L: the right half, K: the lower. Empty: no room for it.
    D2D1_RECT_F SpectrumRect(bool vertical, const D2D1_RECT_F& band, D2D1_SIZE_F title) const;
    bool DrawSpectrum(Hud::ProfileView& v);  // its part of the view; true: the pointer is in its box
    bool MeasurePress(int x, int y);      // a left press on the image while a measure tool is open (true: taken)
    void MeasureMove(int x, int y);
    void MeasureRelease();
    void UpdateMeasure();                 // profile_ / region_ of what is on screen now, when that changed
    void DrawProfile();
    void DrawRegionStats();
    bool RegionMeasured(int rect[4]) const;  // what N measures: the selection, else what the window shows of the image; true: all of it
    void CountRegion();                   // kTimerRegion: the view has come to rest: every pixel of it counted, in the background
    void OnRegionCounted();               // kMsgRegion: done
    void UpdateShownStats();              // regionShown_, when the adjustment or what it is of changed
    bool InRegionHistogram(int x, int y) const;
    void ToggleHistogramRange();          // from 0 to white, or from the smallest value to the largest
    void UndoAdjust();
    void RedoAdjust();
    void ClearAdjust();
    // The image's colour adjustments as a whole: none, the original (what its XMP had when Deneb first read the file, or
    // the first one saved there since: FileXmp::original), or one's own since. The switch in the adjust panels' foot
    // and its key go from one to another; the one left for none or the original comes back as Current.
    enum class ColourState { None, Original, Current };
    AdjustSet OriginalSet() const;  // of the image on screen; empty: none
    AdjustSet MarkedOriginal() const;  // the same for the panels' marks: none while a region's adjustment is in them
    ColourState ColourStateNow() const;
    void SwitchColour(ColourState to);
    void NextColourState();  // the key: the original, none, one's own, those there are
    std::wstring KeyOf(UINT id) const;  // a command's first key, as the menu shows it ("Shift+`"), or empty
    // Auto colour (T): AutoCurves() of the selection's region (TargetRegion) or of the image, from their own pixels,
    // in place of their curves; one undo step. Nothing to change: a toast says so and nothing is recorded. Linear
    // colour (a colour FITS picture: LinearColorImage), whose tone the stretch leaves: each colour's STF as its curve
    // (StfAutoCurves).
    void AutoColor();
    // T's curves of linear colour: StfCurves of the image shown (rect null) or of that rectangle of it, from its own
    // statistics; the master curve left as it is (empty). False: nothing to stretch.
    bool StfAutoCurves(const int* rect, Curve curves[kCurveCount]);
    // A colour FITS picture opens with T's curves (fits-auto-color), as a gray one opens in the STF: once a file in a
    // run, never over an adjustment it has (its XMP's, one of this run) or over what was just saved into it. One undo
    // step; not kept in its XMP, nor the quick colour (E), until it is edited.
    void AutoColorOnOpen(bool savedOver);
    void SetFitsAutoColor(bool on);  // Settings > Open with auto colour
    void OpenExternal();                 // Q: the file in the [External] editor of Deneb.ini (none: one is asked for)
    bool ChooseExternalEditor();         // the program Q opens files in, picked and kept in Deneb.ini
    const Image* GdiImage();  // image_ for the CPU (GDI) display, its adjustment baked in, turned as shown
    const Image* GdiAdjustedImage();
    std::wstring AdjustSummary() const;

    // preferences (Deneb.ini) and the window menu (Alt+Space): zoom, full screen, Config, help, About
    void SetFilter(ZoomFilter f);
    // How the image looks zoomed in (ZoomIn), Settings::zoomIn being it: ApplyZoomIn puts it into view_, TakeZoomIn makes it
    // another one, SetZoomIn does so for a key or the menu and keeps it, StepZoomIn (G, Shift+G) goes along them.
    // LastZoomIn: of the steps `of` (bits), the last used.
    void ApplyZoomIn();
    void TakeZoomIn(ZoomIn step);
    void SetZoomIn(ZoomIn step);
    void StepZoomIn(int by);
    void SetSmoothFilter(ZoomFilter f);
    ZoomIn LastZoomIn(uint32_t of) const;
    void SmoothOrPixels();  // S
    void SetInfo(bool on);
    void SetStatusPanel(bool on);
    void SetBackground(Background b);
    void SetGpuDecode(bool on);
    void SetRawDevelop(bool on);
    void SetCameraColor(bool on);  // Settings > Camera colour
    void SetConfirmDelete(bool on);
    void SetRememberPosition(bool on);  // Settings > Remember window position
    void SetResizeOnNext(bool on);      // Settings > Fit the window on Next / Previous
    void SetColorManagement(bool on);
    void SetToolBar(ToolBarMode mode);
    // Settings > Layout: which (0 the icon bar, 1 the file slider, 2 the frame slider) to edge e; the sliders at the pointer.
    void SetLayoutEdge(int which, Edge e);
    void SetSliderHover(bool on);
    void SetPointTags(bool on);  // View > Show point tags and focus points
    // View > Colour map > Lock stretch (Ctrl+Shift+A): on, the window and midtones on screen are kept for the images after
    // this one.
    void SetStretchLock(bool on);
    // View > Bayer pattern (Ctrl+Shift+B the next): for the session, every FITS frame (0: the file's BAYERPAT). A
    // grey frame given one is shown as its sites (Ctrl+5).
    void SetBayer(int pattern);
    // Ctrl+B: a multi-band TIFF's next band shown grey (the file's own way after the last), for every such file.
    void NextBand();
    // View > Bands: a band, an index, band maths, a complex picture's phase ... (codec/bandmath.h), for the session.
    void SetBands(uint32_t bands);
    void AskBandMaths();
    bool BandsLeftOut() const;  // the file on screen has more than what is shown of it: bands, complex samples
    void SayBands(const Image& img);  // what of what was asked for this picture shows, once it is here
    uint32_t bands_ = 0;  // DecodeOptions::bands asked for (Ctrl+B, --bands)
    bool bandsAsked_ = false;  // just asked for: SayBands for the picture that comes
    void SetLensCorrection(bool on);
    void RedevelopRaw();  // View > Redevelop RAW: the camera RAW on screen developed from the sensor's values
    bool ShowsEmbeddedRaw() const;  // a camera RAW on screen as its embedded picture (Develop RAW off): not developed
    int BayerOption() const { return bayerOn_ ? bayerPattern_ : -1; }
    void CaptureStretchLock();
    void Remember(const wchar_t* key);
    void BuildWindowMenu();
    static std::vector<KeyCommand> WindowKeyCommands();  // the window menu's items and [Instance]'s, default keys
    // deneb_keys.ini read (again): the window menu's keys, the browse list's and [Mouse] RButton.
    void LoadKeys();
    void RefreshMenuText();  // every menu item's text with the keys loaded now
    // Reload config (only null): Deneb.ini and deneb_keys.ini read again, as they are now (edited by hand,
    // or by another program). With only: the keys deneb_config.exe just wrote (kConfigChanged), taken from the file,
    // while the rest stays as this window has it (its info panel, S's filter, what another window wrote since).
    void ReloadConfig(const std::vector<std::wstring>* only = nullptr);
    // The keys deneb_config sent, taken now, or when the menu or the dialog open over this window closes.
    void TakeConfigChanges();
    void OpenSettings(const wchar_t* args = nullptr);  // Settings ...: deneb_config.exe, next to Deneb.exe
    void SyncWindowMenu();
    bool OnWindowMenu(UINT id);
    // The Menu key's menu (File .. Measure) at p, client coordinates; a right click's (RButton=Menu) is the same.
    void ShowPopupMenu(POINT p);
    void StartKeyPan();           // Panning (Space) pressed: the mouse pans until its key is let go
    void EndKeyPan();
    void StartNoAdjust();         // Without colour adjustments (`) pressed: the image is drawn so until its key is let go
    void EndNoAdjust();
    void LogPan();                // --log: the pan that ends (panLog_)
    void ShowAbout();

    // Game controllers (controller.h): a 3D mouse and joysticks or gamepads, each kind on or off with the axes of its
    // actions as Settings::input has them (Config, deneb_config's page). An axis is a rate control: how far it is
    // pushed is how fast things go, for as long as it is held. On the view, the pan actions pan (the way the axis goes
    // the view goes: Pan X positive, the image's right part comes in) and Zoom zooms at the window's centre. While a
    // panel with a handle is open (B, H, J) the controls are the panel's alone: the pan actions and the handle actions
    // (a 3D mouse's tilt) move its handle instead, added up, as a drag would; in J's colour circle Hue turns the ring
    // round and Saturation widens or narrows the circle in it; the view neither pans nor zooms, nothing steps. One undo
    // step from the controls leaving their rest to their return. Other panels, the curves and the measure tools leave
    // the view to them. Browse and Frames step as a key held down does (SpaceSteps), with no colour panel open.
    void RegisterControllers();               // Raw Input for the kinds turned on
    void OnControllerInput(const ControllerReport& r);  // a report: the device's axes now
    void UpdateControllerActions();           // spaceAction_ from every device's axes, through its kind's settings
    void SetControllerOn(InputKind k, bool on);  // Settings > 3D mouse, Settings > Joystick / gamepad
    void SpaceStep();                        // the motion since the last step, at the controls' state (reports and timer)
    void EndSpace();                         // the controls back at rest, or the window left: motion stops
    bool SpacePanel() const;                 // the pan actions go to the open panel's handle
    bool BeginSpaceEdit();
    void EndSpaceEdit();                     // the handle's move ends: one undo step
    // H: the cap moves the strip's handles as a hand would, all at once: pushed sideways the end opposite the push in
    // (pushed back, out again and then the other end in), pushed down both ends in about the mid handle, pushed away
    // the shadows and highlights up together, tilted the mid handle (right: the gamma darker, forward: more midtone
    // contrast), twisted clockwise the curve turned clockwise (shadows up, highlights down). Each holds at its default.
    void SpaceLevels(double dt);
    void SpaceColorMap(double dt);           // the colour map's variation, as the bar dragged with the right button
    void SpaceSteps(double dt);              // Browse and Frames: a step as the axis is pushed, then on at its rate
    void SpaceBrowse(int dir, bool first);   // the folder's list a file on, as Down / Up held
    bool SpaceFrame(int dir, bool first);    // a frame or a page on (false: the last one not shown yet, it waits)
    void EndSpaceSteps();                    // the stepping axes at rest: a browse run's image opened as a key let go
    // A continuous zoom from cur toward next (a controller, a zoom key held): passing 100% it stays there a moment.
    double ZoomDetent(double cur, double next);
    // A zoom key held: past its first step (the zoom levels') a smooth zoom at the anchor, faster the longer it is held.
    void KeyZoomHold(int dir, bool fine);
    void KeyZoomStep();
    void EndKeyZoom();
    // Shift+W A S D (Pan up / left / down / right) held: the view moves that way, the keys held at once together,
    // faster the longer, until they are let go.
    void KeyMoveHold(int dir);  // dir: 0 left, 1 right, 2 up, 3 down
    void KeyMoveStep();
    void KeyMoveUp(WPARAM vk);  // a key let go: its way stops
    void EndKeyMove();
    // A controller's button: a key (Keymap::Button3d .., ButtonPad ..), repeating while it is held.
    void ButtonDown(WPARAM vk);
    void ButtonUp(WPARAM vk);
    void ButtonRepeat();
    void EndButtonRepeat();

    void DrawStatus();             // the status panel, in the style set (StatusStyle)
    float StatusRoom() const;      // what it takes of the window's bottom, for what is laid out above it (0: not shown)
    bool MorePixelsComing() const;  // the file's image, or its full resolution, is still being decoded
    std::wstring StatusLeft() const;
    ShownChannel StatusChannel() const;  // the status bar's channel icon
    StatusStrip StatusPages() const;     // and its bar of pages or frames
    bool CfaShown() const;  // a Bayer mosaic's sites on screen (Ctrl+5 / 6, from 100% up: the renderer's own test)
    std::wstring StatusRight() const;
    std::vector<std::wstring> StatusTags() const;  // the badges at its right end: how the levels show the image
    std::wstring InfoText(std::vector<std::wstring>* links = nullptr, int columns = 0) const;
    float DpiScale() const;

    // ------------------------------------------------------------------------------------------ quick browsing (browse.cpp)
    // Up / Down (Browse: previous / next image) open the browse list at the window's left, a thumbnail a row, and
    // move its highlight: the highlighted image is the current one (shown at once when it is cached, else when it
    // is decoded). Enter opens it (the list closes), Esc goes back to the image the list opened on; Left / Right
    // sort the list (name, date, size). A key held moves faster and faster, nothing decoded on the way. Wherever
    // the highlight stops (the key let go, a wheel notch, a click), its image is opened as with Enter once it has
    // been on screen for 500 ms; any other key before that keeps the list up. While the list is up, the
    // keys of a file (rating, Delete, F7 / F8 and Shift+F7 / Shift+F8, the adjust tools, E) work on the highlighted
    // one, and a colour edit of it goes into its XMP when the highlight leaves it. R (Browse: clear colour edit)
    // takes Deneb's colour edit out of its XMP.
    static constexpr UINT kMsgThumbs = WM_APP + 9;   // ThumbCache: thumbnails or files' information ready
    static constexpr UINT kMsgBatch = WM_APP + 10;   // a batch job went on (or ended)
    static constexpr UINT_PTR kTimerBrowseLoad = 4;     // a held key paused: the image at the highlight decoded
    static constexpr UINT_PTR kTimerBrowseConfirm = 5;  // the highlight stopped, its image up 500 ms: opened
    struct Browse {
        bool on = false;
        std::wstring origin;        // the file on screen when the list opened (Esc goes back to it)
        int sort = 0;               // files_' order: 0 name, 1 date (oldest first), 2 size (largest first)
        bool held = false;          // the key repeats: moves go without decoding until it is let go
        WPARAM keyDown = 0;         // the key that moved the highlight or picked, not let go yet (no auto-open until it is)
        double pressedAt = 0;       // the key's first press (how fast a held key goes)
        bool autoConfirm = false;   // the highlight moved, or a key of the selection was pressed: its image, once up 500 ms
                                    // with the key let go, is opened and the list goes
        // The highlighted file's colour adjustment as it was when its image came up: a change of it is written to
        // its XMP when the highlight leaves it (snapXmp: the file can keep one: one page, still).
        std::wstring snapPath;
        AdjustSet snap;
        bool snapValid = false, snapXmp = false;
        int hotRow = -1;            // the file under the pointer in the list, -1 none
        // Its motion (StepBrowse, a frame at a time): where the list is, in files, and how fast it goes (files a ms:
        // a spring takes it to index_); where it is drawn (that, and a bump at an end); the last frame's time, the
        // time this one moves things on and the display's pace; how far it is up (0..1: it comes in and goes out);
        // when the order changed (the tag flashes, the files come in); the tag's height over the middle (it follows
        // the picture's).
        double pos = 0, vel = 0, view = 0, frameAt = 0, frameDt = 0, period = 1000.0 / 60, bumpAt = -1e9, sortAt = -1e9;
        int bumpDir = 0;
        bool moving = false;  // the last frame moved something: this one follows it at the display's pace
        int workers = THREAD_PRIORITY_ABOVE_NORMAL;  // the decoders' threads' priority set last (StepBrowse)
        float appear = 0, tagLift = 0;
        float tagAlong = 0;      // the tag's offset along the axis: on the current file while the mouse moves the strip
        bool fling = false;   // let go moving: the strip runs on (vel in files a ms), slowing down
    } browse_;
    // Files picked in the list (Space; Shift+Space all up to the highlighted one; Ctrl+A; Ctrl+click, Shift+click): F7 /
    // F8 and Shift+F7 / Shift+F8, Save to (F9), Delete, Copy file to the clipboard then work on them all, not on
    // the highlighted one or the folder. The list goes as it does without them: 500 ms after the highlighted image is
    // up, the selection's keys counting from their release. They are the folder's, as its list is: closing it (Enter,
    // Esc) keeps them, and it shows them again when it comes back; another folder opened lets go of them (OpenPath), as
    // does Ctrl+D (PickNone; with the list closed too, BrowseClosedKey). A key works on them only while the list is up
    // and they are seen to be picked (Picked), never on files not seen to be. Save to (F9) is the one that goes by them
    // with the list closed too: the list goes by itself, and it changes nothing of the originals.
    std::unordered_set<std::wstring> picked_;  // their paths, in lower case
    std::wstring pickFrom_;                    // the one last picked alone: where a range starts
    bool Picked() const { return browse_.on && !picked_.empty(); }
    std::vector<std::wstring> PickedFiles() const;  // in the list's order
    void PickToggle(int i);
    void PickUpTo(int i);
    void PickAll();                        // (all of them picked already: none)
    void PickAllListed();                  // ... those files_ has; the rest too when the folder is still being read (pickAll_)
    bool pickAll_ = false;                 // all picked while the folder was read: what its list brings is picked too
    void PickNone();
    void PrunePicked();                    // the folder's list changed: those no longer in it are let go of
    ThumbCache thumbs_;
    std::vector<std::wstring> thumbList_;  // files_ as thumbs_ was last given them
    uint64_t thumbGen_ = ~0ull;            // ... at filesGen_
    uint32_t thumbPx_ = 0;
    bool thumbsStarted_ = false;
    Keymap browseKeys_;                    // [Browse] of deneb_keys.ini: the list's own keys, before every other
    bool keyRepeat_ = false;               // the key being handled is an auto-repeat
    WPARAM keyNow_ = 0;                    // the key being handled (0: none, the mouse)
    bool sysKeyRan_ = false;               // the last Alt key ran a command: its WM_SYSCHAR is dropped (no beep)
    AdjustSet quickColor_;                 // Quick colour apply's adjustment ([Quick colour] in Deneb.ini)
    bool quickColorRead_ = false;
    void LoadBrowseKeys();
    static std::vector<KeyCommand> BrowseKeyCommands();  // the [Browse] items and their default keys
    bool BrowseKey(WPARAM vk);             // a key of [Browse] while the list is up (true: taken)
    bool BrowseClosedKey(WPARAM vk);        // ... with the list closed: its Clear the selection lets go of what is picked (true: taken)
    void BrowseOpen();
    void BrowseClose(bool open);           // open: Enter (the highlighted image stays); else Esc (back to the origin)
    // paced: the caller sets the pace (a controller's axis), no faster for being held long. File by file (not a page) it
    // goes round the folder's ends as Next does (StepTarget), held too: to the end first, then to the other one, the
    // strip running back there as the frames' does (StepPageRow).
    void BrowseStep(int dir, bool repeat, int rows = 1, bool paced = false);
    void BrowseGo(int target, bool held);  // the highlight to target (the file left: its colour edit kept first)
    void BrowseKeyUp(WPARAM vk);
    void OnBrowseTimer(UINT_PTR id);
    void BrowseShown(const EntryPtr& e);   // ShowEntry: the highlighted file's image is up (snapshot, auto-open)
    bool BrowseImageUp() const;            // the highlighted file's own image on screen (not a preview of it)
    void BrowseCommit();                   // the highlighted file's colour edit into its XMP, when it changed
    bool BrowseEditable();                 // an edit goes to the file on screen: not while another is highlighted
    void BrowseSort(int dir);
    void SortFiles(int mode);              // files_ in that order, the current file kept
    void SyncThumbs();                     // thumbs_ given files_ (when they changed), the list's rows and focus
    void OnThumbs();
    bool XmpWritable(const std::wstring& file);  // no save or batch job is writing it (false: a toast says so)
    const AdjustSet& QuickColor();
    void RememberQuickColor(const AdjustSet& set);  // a whole-image colour adjustment: E's from now on
    // A colour edit just made on the file on screen (a tool let go, auto colour, undo, redo): the whole image's
    // colour it leaves is E's from now on, when the edit changed it (a region's edit alone does not).
    void NoteColourEdit(const AdjustSet& before, const AdjustSet& after);
    void QuickColorApply();                // E: Quick colour apply's adjustment on the file on screen (one undo step)
    void ClearXmpColor();                  // the colour edit kept in the XMP of the file (and on screen) removed
    // View > Colour map > Lock stretch: the window and midtones of the image it was set on (native values), used for every image
    // after it of the same kind (pixel type and full scale) instead of fitting each. A series of frames is then seen
    // through one stretch: a frame with cloud, haze or a brighter sky shows as such (with F7, a culling tool).
    struct StretchLock {
        bool on = false;
        float lo[4] = {}, hi[4] = {}, mid[3] = {0.5f, 0.5f, 0.5f};
        bool colorManage = false;
        PixelType type = PixelType::U8;
        double nominal = 0;
        bool guessed = false;  // that depth, by the image's largest value: the lock is for another such guess as well
        bool gray = false;
        bool stf = false;      // set in the STF (for the status bar)
        bool byHand = false;   // the window set by dragging the colour bar's ends (Manual): A goes back to auto
        bool inverted = false; // of an inverted image (lo above hi): an image the other way has it turned round
    };
    // ------------------------------------------------------------------------------------------ colour presets (presets.cpp)
    // Adjust > Colour presets (Shift+E its menu): the colour edit of the whole image, and of a gray view the stretch, the
    // colour map and the relief, as a file of settings.h's (ColorPresetText) has them.
    struct ColorPreset {
        AdjustSet set;                     // no regions: they are one image's
        bool stretched = false;            // of a gray view, or a Bayer frame's sites: its stretch
        Stretching stretch = Stretching::Full;
        bool window = false;               // set by hand or locked: lock's values, for images of its kind alone
        StretchLock lock;
        bool mapped = false;               // of a gray view: its colour map
        uint32_t map = 0;
        float shape = 0;                   // the map's variation (ViewState::mapShape)
        bool relief = false;
        float reliefFactor = 0;
        // More than the colour edit: a stretch, a colour map or the relief, which only a gray image takes.
        bool HasLook() const { return window || (stretched && stretch != Stretching::Full) || (mapped && (map || shape != 0 || relief)); }
    };
    ColorPreset ColorPresetNow() const;    // of the image on screen
    static ColorPresetText ColorPresetToText(const ColorPreset& p);
    static ColorPreset ColorPresetOf(const ColorPresetText& t);
    static std::wstring ColorPresetSummary(const ColorPreset& p);
    bool ColorPresetOn(const ColorPreset& p, const ColorPreset& now) const;
    bool PutColorPreset(const ColorPreset& p, std::wstring& left);
    // The colour edit an image has with p on it: p's in place of own, whose regions stay. looks: p's stretch or colour map
    // goes on the image; where it does not, a preset with nothing else leaves own as it is.
    static AdjustSet PresetColour(const ColorPreset& p, const AdjustSet& own, bool cmyk, bool looks);
    // Save to puts a preset on files the window does not show: what its stretch, colour map and relief are on one of them.
    struct PresetLook {
        float lo = 0, hi = 1, mid = 0.5f;  // the window (native units; lo above hi: inverted) and the midtones balance
        uint32_t map = 0;
        float shape = 0;
        bool relief = false;
        float reliefFactor = 0;
        bool signal = true;                // the image's colour tag (PQ, say) still says what its values are
        bool Drawn() const { return map || shape != 0 || relief; }
    };
    // The look p has on img, fitted to its values as FitStretch fits the window's. False: none, its pixels are to stay as
    // they are. left: p has one that does not go on this image (a colour image, or a window of another kind of image).
    static bool PresetLookOn(const ColorPreset& p, Image& img, PresetLook& look, bool& left);
    // img (which is changed) with the colour edit set and the look in its pixels, as the window draws it at 100%: gray at
    // 8 bits for an 8-bit image, else at 16; of a colour map 8-bit RGB.
    static ImagePtr PutPresetLook(const ImagePtr& img, const PresetLook& look, const AdjustSet& set);
    void LoadPreset(const std::wstring& name);
    void SavePreset();                     // asks for its name
    void DeletePreset(const std::wstring& name);
    void OpenPresetFolder();
    static constexpr uint32_t kPresetItems = 128;  // of them in the menu
    struct PresetMenuIds { UINT load, del, save, folder; };  // load, del: + 16 * i
    void SyncPresetMenu(HMENU menu, const PresetMenuIds& ids);
    void ShowPresetMenu(POINT p, bool above = false);  // at p (client px), above: over it
    std::vector<std::wstring> presetNames_;  // the menu's
    std::wstring presetLast_;              // the one loaded or saved last: the name Save offers
    // ------------------------------------------------------------------------------------------ the sliders (slider.cpp)
    // The file slider (the browse list) and the frame slider (the row of pages or frames) each go along an edge of the
    // window (Settings > Layout): their thumbnails on an axis along it, the current one in the middle. With the pointer
    // rested at a slider's edge it comes up (Settings > Layout > Sliders at the pointer) and stays while the pointer is
    // over it. Its thumbnails are dragged as a strip of film (let go moving, they run on and slow down), and a round
    // scroll bar floats between them and the edge: its knob held, the whole folder (or animation) goes by under it.
    // A slider's axis: along its edge (client x for Top and Bottom, y for Left and Right) from lo to hi, the middle at
    // mid; the thumbnails' centres `cross` (the other coordinate), `in` the way into the window (+1 from the left or
    // top edge, -1 from the right or bottom one), edgeAt the edge's own coordinate (Bottom: the status bar's top).
    struct EdgeAxis {
        Edge edge = Edge::Left;
        float lo = 0, hi = 0, mid = 0, cross = 0, edgeAt = 0, in = 1;
        bool Across() const { return deneb::Across(edge); }
        float Along(float x, float y) const { return Across() ? x : y; }
        float Over(float x, float y) const { return Across() ? y : x; }  // the other coordinate
        D2D1_POINT_2F Point(float along, float over) const { return Across() ? D2D1::Point2F(along, over) : D2D1::Point2F(over, along); }
        // The rectangle [a0, a1] along by [o0, o1] over (either order).
        D2D1_RECT_F Rect(float a0, float a1, float o0, float o1) const;
    };
    static constexpr UINT_PTR kTimerEdgeHover = 41;  // the pointer rested at an edge: its slider comes up
    static constexpr UINT_PTR kTimerEdgeLeave = 42;  // the pointer away from a slider it holds: the slider goes
    static constexpr UINT_PTR kTimerPageThumbs = 43; // an animation's thumbnails missing: looked for again
    static constexpr UINT_PTR kTimerEdgeOutside = 47;  // the pointer has left the window: does it rest just past an edge?
    enum class SliderKind { None, Files, Frames, Tools, Info };  // (the pointer brings the icon bar and the info panel up too)
    enum class SliderDrag { None, Press, Strip, Bar };
    static constexpr SliderKind kParts[] = {SliderKind::Files, SliderKind::Frames, SliderKind::Tools, SliderKind::Info};
    struct SliderState {
        SliderKind waiting = SliderKind::None;  // the pointer rests at this one's edge (kTimerEdgeHover runs)
        SliderKind spent = SliderKind::None;    // a pan ended, or Esc was pressed, at its edge: not before the pointer has left that
        bool filesHeld = false, framesHeld = false, toolsHeld = false, infoHeld = false;  // up for the pointer: they stay while it is over them
        SliderKind kind = SliderKind::None;    // what the mouse holds (drag)
        SliderDrag drag = SliderDrag::None;
        float pressAlong = 0, grab = 0;        // where the press was along the axis; Bar: the knob's start to it
        double pressView = 0;                  // the strip's place (in items) at the press
        int pressItem = -1;                    // the item under the press (let go there unmoved: it is shown)
        double pressAt = 0;                    // when
        bool toggled = false;                  // ... and that click stopped the animation, or played it
        WPARAM pressKeys = 0;                  // MK_CONTROL, MK_SHIFT held at the press
        double moves[8][2]{};                  // (ms, place) of the last moves: how fast it was let go
        int nMoves = 0;
        int target = -1;                       // the item the strip (or the bar) last asked for
        double askedAt = 0;                    // ... when (a frame or page shows a moment later)
        SliderKind hotBar = SliderKind::None;  // the scroll bar under the pointer
        bool hotKnob = false;
        bool leaving = false;                  // kTimerEdgeLeave runs
        bool looking = false;                  // kTimerEdgeOutside runs
        SliderKind outside = SliderKind::None; // ... the part past whose edge the pointer is, and since when; when it left the window
        double outsideAt = 0, leftAt = 0;
    } slider_;
    EdgeAxis SliderAxis(Edge e, float inset) const;  // inset: the thumbnails' centres from the edge
    // Settings > Layout > Thumbnail spacing: a strip's gaps as Deneb comes with them, widened or narrowed by it. Returns
    // how long along the strip a thumbnail's square is: shorter than `cell` when they stand closer than the squares.
    float SpaceStrip(float cell, bool across, float& gap, float& gapMid) const;
    D2D1_RECT_F SliderClip(const EdgeAxis& a) const;  // the window between the axis' ends: the thumbnails are cut there
    float SliderBottom() const;                      // the sliders' bottom: the status bar's top
    // The round scroll bar along the edge, outside the thumbnails: its track, and the knob for count items with the
    // strip at view, the knob's length for `shown` of them.
    struct SliderBarRects { D2D1_RECT_F track{}, knob{}; float lo = 0, span = 0, knobLen = 0; bool on = false; };
    SliderBarRects SliderBar(const EdgeAxis& a, int count, double view, double shown) const;
    SliderKind SliderAtEdge(int x, int y) const;     // the part the pointer at (x, y) brings (None: not at an edge)
    Edge FreeEdge() const;                           // the edge the icon bar and the sliders leave: the info panel's
    Edge EdgeOf(SliderKind k) const;
    float EdgeZone() const;                          // how far from an edge the pointer is at it
    POINT NearEdge(POINT p, bool held) const;        // p outside the window but at its edge: the place on the edge; else {-1, -1}
    void BringUp(SliderKind k, POINT p);             // a part for the pointer at p
    bool& SliderHeld(SliderKind k);
    void LetGo(SliderKind k);                        // a part the pointer held goes
    void StepEdgeParts();                            // the icon bar and the info panel fading in and out, once a frame
    void DrawInfoAtPointer();
    bool InfoAtPointer(int x, int y) const;          // over that panel
    bool InfoPress(int x, int y);                    // a click on an info panel's star or link (true: taken)
    bool RowKnown() const;                           // how many frames or pages there are is known (RowCount)
    bool InSliderRoom(SliderKind k, int x, int y, float margin) const;  // over the slider (and its bar), margin round it
    void SliderHover(int x, int y);                  // WM_MOUSEMOVE: the edges, and the sliders the pointer holds
    void OnSliderTimer(UINT_PTR id);
    POINT PointerNow() const;                        // in client px (--no-activate: the last message's)
    bool OnCaptionEdge(POINT screen) const;          // maximized under its title bar: at the very top of the screen
    void SliderLeft();                               // the pointer left the window
    bool SliderPress(int x, int y, bool dbl, WPARAM keys);  // a left press on a slider (keys: MK_*): true when it took it
    void SliderMove(int x, int y);
    void SliderRelease(int x, int y);
    void EndSliderDrag();                            // a drag let go of with no move (capture lost, layout changed)
    void SliderGo(SliderKind k, int item, bool held);  // the strip (or bar) at item: shown (held: nothing decoded yet)
    bool SliderUp(SliderKind k) const;
    bool BarUnderSlider() const;
    int SliderCount(SliderKind k) const;
    double SliderView(SliderKind k) const;
    void DrawSliderBar(SliderKind k, const EdgeAxis& a, int count, double view, double shown, float alpha);
    // The browse list: the files' thumbnails along the file slider's edge, the current file's larger in the middle,
    // the others either side in the folder's order; at the left or right edge the text (name, marks) beside each,
    // at the top or bottom edge the current file's alone, past the tag.
    struct BrowseLayout {
        EdgeAxis axis;
        D2D1_RECT_F box{};                 // the room it takes (the info panel starts right of it at the left)
        float cx = 0, cy = 0, half = 0;    // the middle thumbnail's centre, half the axis' length
        float cell = 0, cellMid = 0;       // a thumbnail's square, and the current file's
        float cellAlong = 0;               // the square's length along the strip (SpaceStrip)
        float gap = 0, gapMid = 0;         // between two thumbnails, and round the middle one (the tag above it)
        float textLeft = 0, textRight = 0; // the text column (at the top or bottom: the current file's text block)
        float textAt = 0;                  // top or bottom: where the current file's text starts (or ends) across
        double pos = 0;                    // where it is drawn, in files (index_ in the middle when still)
        int first = 0, last = -1;          // the files shown
    };
    BrowseLayout LayOutBrowse() const;
    // File i's square (its thumbnail fitted in it), how near the middle it is (focus 1: there), and its row: the
    // square and its text, what a click takes.
    D2D1_RECT_F BrowseCell(const BrowseLayout& l, int i, float* focus = nullptr, D2D1_RECT_F* row = nullptr) const;
    int BrowseRowAt(int x, int y) const;   // the file whose row is under (x, y), -1 none
    bool InBrowseList(int x, int y) const;
    void StepBrowse();                     // the list's motion, once a frame (another frame while it moves)
    void DrawBrowse();

    // ------------------------------------------------------------------------------------------ the row of pages (pagerow.cpp)
    // A step through a multi-page file's pages or an animation's frames (. / , Ctrl+PageDown / PageUp, Ctrl+Home /
    // End) brings their thumbnails in along the bottom of the window: the one on screen in the middle, larger, the
    // others left and right of it in order, each step gliding the row on. It goes 1.5 s after the last step, or with
    // Esc; a click on one shows it. A page's thumbnail is made when it comes near (pageThumbs_: a dozen either side,
    // never the whole file); a frame's by the player as it decodes it (the file is not decoded again for them).
    static constexpr UINT kMsgPageThumbs = WM_APP + 11;  // pageThumbs_: thumbnails ready
    static constexpr UINT_PTR kTimerPageRow = 6;         // the last step 1.5 s ago: the row goes
    struct PageRow {
        bool on = false;
        float appear = 0;        // 0..1: it comes in and goes out
        double view = 0, vel = 0;  // where it is drawn, in pages (a spring takes it to the one on screen)
        double frameAt = 0, period = 1000.0 / 60;
        bool moving = false;
        uint32_t framePx = 0, frameFocus = 0;  // what the player was last asked for (WantThumbs)
        double thumbPoll = 0;    // an animation's thumbnails missing: looked for again at this time
        bool fling = false;      // let go moving: the strip runs on (vel in items a ms), slowing down
        int want = -1;           // the page or frame the slider asked for, until it is on screen (the strip waits there)
        double wantAt = 0, frameDt = 0;
        float tagAlong = 0;      // the tag's offset along the axis: on the current one while the mouse moves the strip
    } pageRow_;
    // A comic book riffled through (codec/comic.h): the key of its next or previous page held runs the strip on, faster and
    // faster, and every page it comes to is on screen in turn; one not decoded yet holds it up, none is skipped. Let go, it
    // slows down to a page at once.
    struct Riffle {
        int dir = 0;             // the way it goes; 0: it does not
        WPARAM vk = 0;           // the key that holds it
        double since = 0;        // NowMs() when it began
        bool ended = false;      // at the last page (the first): still until the key is let go
        bool coast = false;      // let go of: pageRow_.fling is its
        uint32_t from = 0;       // for the log: the page it began on, and how long it waited for pages
        double waited = 0;
    } riffle_;
    bool Comic() const;          // the file on screen is a comic book of several pages
    bool RiffleHold(int dir);    // the key repeats: false when there is nothing to riffle through (a step then)
    void RiffleEnd();            // the key let go
    bool RiffleTo(double& at);   // the page at that place shown, or the last one before it that is decoded: false then, and at is there
    ThumbCache pageThumbs_;
    std::vector<std::wstring> pageThumbList_;  // the pages as pageThumbs_ was last given them
    uint32_t pageThumbPx_ = 0;
    bool pageThumbsStarted_ = false;
    struct PageRowLayout {
        EdgeAxis axis;
        D2D1_RECT_F box{};                   // the room it takes
        float cx = 0, cy = 0;                // the middle one's centre
        float cell = 0, cellMid = 0;         // a thumbnail's square, and the middle one's
        float cellAlong = 0;                 // the square's length along the strip (SpaceStrip)
        float gap = 0, gapMid = 0;           // between two, and either side of the middle one
        double pos = 0;                      // where it is drawn (the one on screen in the middle when still)
        int count = 0, first = 0, last = -1; // the pages or frames, and those laid out
    };
    bool RowFrames() const;                // the row is an animation's frames (else a file's pages)
    uint32_t RowCount() const;             // its pages or frames (an animation's not counted yet: those so far)
    uint32_t RowCurrent() const;
    uint32_t RowThumbPx() const;
    void PageRowShow();                    // a step: the row comes (or stays), its time again
    void PageRowHide();
    void StartPageThumbs();
    void OnPageThumbs();
    PageRowLayout LayOutPageRow() const;
    D2D1_RECT_F PageRowCell(const PageRowLayout& l, int i, float* focus) const;
    int PageRowAt(int x, int y) const;     // the page or frame under (x, y), -1 none
    void PageRowGo(int i);
    void SyncPageThumbs();
    bool PageRowThumbsReady();             // those shown have their thumbnails (or none can be made)
    void StepPageRow();
    void DrawPageRow();
    // Jobs on many files at once (the images picked in the browse list, or the one on screen), on a thread of their own:
    // Copy to and Move to of the files as they are, Save to of new ones made from them, and deleting a selection
    // (browse.cpp). The list is up meanwhile and its highlight goes along with the job, as if a key moved it from
    // file to file (BatchFollow); what became of each file is marked on its thumbnail, a bar above the status bar
    // says how far the job is. Everything else is locked (BatchBlocks). Esc stops the job, at the file it is on, which
    // is then read and shown; those not done yet stay picked. files_ stays as it is until the job is over.
    enum class BatchKind { SaveTo, Move, Copy, Delete };
    enum class BatchMark : uint8_t { None, Done, Skipped, Failed };
    struct Batch {
        BatchKind kind = BatchKind::Copy;
        std::wstring title;                 // "Saving to …\out as JPEG"
        std::vector<std::wstring> files;
        std::vector<int> rows;              // ... and where each is in files_
        std::thread thread;
        std::atomic<bool> cancel{false}, finished{false};
        std::atomic<size_t> at{0}, done{0};  // the file it is on; how many it is done with
        std::atomic<double> part{0};        // how far a copy of that file is (0..1)
        std::mutex m;
        std::vector<std::pair<size_t, BatchMark>> results;    // what became of files (taken by OnBatch)
        std::unordered_map<std::wstring, BatchMark> marks;    // the same by path in lower case, the window's
        ImagePtr picture;                   // the file it is on as decoded, made small (taken by OnBatch)
        size_t pictureOf = 0;
        AdjustSet pictureSet;               // the colour edit kept in that file's XMP
        uint32_t pictureSide = 1600;
        std::vector<std::wstring> made;     // files written anew
        std::vector<std::pair<std::wstring, std::wstring>> gone;  // files no longer there, and what they became (empty: nothing)
        HWND notify = nullptr;
        std::atomic<bool> posted{false};    // a message is on its way to the window
        size_t ok = 0, skipped = 0, failed = 0;
        std::wstring firstError;
        std::vector<Progress*> encoding;    // SaveTo: the encoders at work, for a cancel to stop (under m)
        uint32_t atOnce = 1;                // SaveTo: how many files are on their way at once
        uint64_t memory = 0;                // SaveTo: what the files on their way at once may take, in bytes
        // the job's choices
        std::wstring folder;                // where to
        bool Leaves() const { return kind == BatchKind::Move || kind == BatchKind::Delete; }  // the files go from the list
        // SaveTo: each file saved to the folder as a new one, the original where it is: its colour edit kept in the XMP
        // put into the pixels (and out of the XMP), made size (as Save as takes it; empty: as it is), and of
        // type (kTypePng .., 0: its own, what Deneb cannot write as PNG).
        UINT type = 0;
        int quality = 90;
        bool lossless = false;              // WebP's and JPEG XL's
        bool bake = false;
        std::shared_ptr<const ColorPreset> preset;  // SaveTo: in place of each file's own colour edit; null: none
        size_t lookLeft = 0;                // files saved without its stretch, or without that and its colour map (PresetLookOn)
        std::unordered_map<std::wstring, AdjustSet> edits;  // SaveTo, the list closed: the window's colour edits (path in lower case), not in the XMP yet
        std::wstring size;
        ResizeFit fit = ResizeFit::Crop;
        std::unique_ptr<ImageUpscaler> upscaler;  // what makes them larger from 150% up; null: the filter
        size_t upscaleLeft = 0;             // files made that large with the filter all the same (not of a kind it takes)
        bool gpuRaw = true;                 // X-Trans RAW on the GPU (Settings > GPU codec)
        bool lens = true;                   // camera RAWs' lens distortion corrected (View > Lens correction)
        bool cameraColor = true;            // developed RAWs in the camera's colour (Settings > Camera colour)
    };
    std::unique_ptr<Batch> batch_;
    bool closeAfterBatch_ = false;
    bool batchRescan_ = false;              // the folder was read again during the job: once more when it is over
    // Copy to, Move to or Delete of the files: as they are, never over another file of that name there.
    void StartFileJob(BatchKind kind, const std::wstring& title, const std::wstring& folder, std::vector<std::wstring> files);
    // Save to (F9): the files, picked in the browse list or the one on screen, saved to folder as new ones with what
    // opt says done to them (title: what the bar says, "Saving to …\out as JPEG").
    struct SaveToOptions {
        UINT type = 0;          // kTypePng .., 0: as they are
        uint32_t quality = 90;
        bool lossless = false;
        bool bake = true;       // the colour edit kept in the XMP into the pixels
        std::shared_ptr<const ColorPreset> preset;  // in place of that edit (null: none)
        std::wstring size;      // empty: as it is
        ResizeFit fit = ResizeFit::Crop;
        EnlargeWith enlarge = EnlargeWith::Filter;
    };
    std::unique_ptr<ImageUpscaler> UpscalerFor(EnlargeWith enlarge);  // null for the filter
    void StartSaveTo(const std::wstring& title, const std::wstring& folder, std::vector<std::wstring> files, const SaveToOptions& opt);
    void SaveTo();
    void LaunchBatch(std::unique_ptr<Batch> b);
    void RunBatch(Batch& b);                // on the batch's thread
    void OnBatch();
    void BatchOver();
    void BatchFollow();                     // the highlight to the file the job is on
    void CancelBatch();
    bool BatchBlocks(UINT msg, WPARAM wp, LPARAM lp);  // a key or the mouse during a job (true: taken)
    void DropFiles(const std::vector<std::wstring>& gone, const std::wstring& toast);  // DropCurrent, for many
    void DeletePicked();

    HWND hwnd_ = nullptr;
    // The swap chain's window: a child that fills the client area, made with the swap chain (never for GDI frames).
    // Not the frame window itself: that one has a caption and borders and was painted with GDI (the first frame),
    // and on some systems Windows then showed the latest frame shifted by the size of those, over the one before.
    HWND surface_ = nullptr;
    int surfaceW_ = 0, surfaceH_ = 0;
    bool presized_ = false;  // the frame for clientW_ x clientH_ went out before the window took that size
    bool framePending_ = false;  // WM_PAINT asked for a frame that Run draws when the display takes it
    bool loopPaint_ = false;     // the message Run is dispatching is the window's WM_PAINT
    double frameAsked_ = 0;      // when that WM_PAINT came (0: no frame is held back)
    Renderer renderer_;
    Hud hud_;
    Loader loader_;

    std::vector<std::wstring> files_;
    uint64_t filesGen_ = 0;  // one more at each change to files_ (SyncThumbs)
    uint32_t scanSeq_ = 0;    // folder scans started
    uint32_t listSeq_ = 0;    // ... and the newest whose list is in (less than scanSeq_: one is still to come)
    std::wstring exifKey_;               // the file (and page) exifLines_ are of, or are being read for
    std::vector<ExifLine> exifLines_;
    bool exifFound_ = false, exifReady_ = false;  // the file has EXIF; exifLines_ have been read
    std::wstring asShotKey_;  // the file (and page) asShot_ is of, or is being read for
    int asShot_ = 0;          // K; 0: the file does not say
    bool asShotReady_ = false;
    std::wstring lightKey_;               // the file (and page) light_ is of, or is being read for
    std::weak_ptr<const Image> lightOf_;  // ... and its pixels
    LightInfo light_;
    LightCurve lightCurve_;
    bool lightReady_ = false, lightGraph_ = false;  // light_ is there; lightCurve_ has something to draw
    bool lightAsked_ = false;             // ... its thread has been started
    int lightJobs_ = 0;                   // threads reading one
    uint32_t lightGen_ = 0;               // one more each time what was read no longer counts (DropLight)
    std::vector<LightOf> lightKept_;      // those read for the pictures still in memory
    std::vector<std::wstring> lightAhead_;  // the sources whose light is read ahead: the nearest the loader reads
    // A map's lines (DescribeGeo of Image::geo), for the info panel: made once for the georeference they are of.
    mutable std::shared_ptr<const GeoRef> geoLinesOf_;
    mutable std::vector<ExifLine> geoLines_;
    // XMP (xmp.h) of the files shown, by the file's path in lower case: as the loader read it with the image, with
    // Deneb's changes since (written in the background, xmpWriter_).
    struct FileXmp {
        Xmp xmp;
        bool sidecar = false;        // read from (and written to) the sidecar
        std::wstring sidecarName;    // which (the newest there, or the one a write makes), found when read or written
        bool sidecarLater = false;   // its own packet: a sidecar written after the file not looked for yet (AfterFrame)
        int rating = 0;              // 1..5 stars, 0 none, -1 rejected
        std::wstring label;          // the colour label ("Red" ...), empty: none
        std::vector<XmpTag> tags;    // point tags, rectangles among them
        mutable std::optional<std::vector<XmpArea>> areas;  // other programs' (faces), found when they are first shown
        AdjustSet kept;              // the adjustment kept in it (applied when the file is shown)
        // The original, to go back to: the one kept beside that (Xmp::Original), else the one kept when the file was
        // read; where there was none, the first that Save kept since. Never one the browse list kept in this session.
        AdjustSet original;
        void Read();                 // what xmp has just been parsed from the file: Refresh, and the original
        void Keep(const AdjustSet& set, bool cameraRaw = true);  // set as the one kept, the original beside it when it is another
        std::vector<XmpLine> lines;  // the info panel's
        void Refresh();              // the fields above from xmp
    };
    std::map<std::wstring, FileXmp> xmps_;
    std::unique_ptr<XmpWriter> xmpWriter_;
    std::vector<D2D1_RECT_F> infoStars_;  // the rating's stars in the info panel as last drawn: a click sets it
    std::vector<std::pair<D2D1_RECT_F, std::wstring>> infoLinks_;  // its links (GPS) as last drawn, and where each goes
    const FileXmp* XmpOf(const std::wstring& file) const;  // null: not read yet
    FileXmp& XmpFor(const std::wstring& file);             // read from the file now when it has not been
    void TakeXmp(const std::wstring& source, const Image& img);  // the XMP that came with the image on screen
    // A sidecar written after a file that keeps its XMP inside (another program's: darktable, LightCraft keep a JPEG's
    // rating and label there) is looked for once the frame is up, not before (the first frame never waits for it),
    // off the window's thread; or at once, when the XMP is to change before that. Its rating and label are taken.
    std::vector<std::pair<std::wstring, std::string>> xmpLater_;  // file, its own packet: looked for after the frame
    void AfterFrame();
    void TakeSidecarNow(FileXmp& fx, const std::wstring& file);
    void TakeSidecarFields(FileXmp& fx, const std::string& merged, const std::wstring& from);
    void StoreXmp(const std::wstring& file);               // xmps_[file] written, in the background
    void WaitXmp(const std::wstring& file);                // until what is being written for file is
    void SetRating(int stars);                             // of the file on screen (0: none)
    void SetLabel(const std::wstring& label);              // of the file on screen (empty, or its own again: none)
    // Save (Ctrl+S) of an adjustment of the whole image, the file neither cropped nor turned: kept in the XMP
    // instead of the pixels (an empty one: removed from it). XmpCanHold: it can be (XmpKeepable: and it is another
    // than the one the XMP has); turnAside: a turn of the view is no hindrance (it goes into the file with it).
    bool XmpCanHold(bool turnAside = false) const;
    bool XmpKeepable() const;
    void KeepAdjustInXmp();
    int StarAt(int x, int y) const;                        // the info panel's star under (x, y): 1..5, 0 none
    int InfoLinkAt(int x, int y) const;                    // the info panel's link under (x, y): its index, -1 none
    // The file on screen's XMP may be changed: not while a save, move or copy of it is under way (false, a toast).
    bool XmpEditable();
    // The XMP a file written from the image on screen starts from: the file's, without the adjustment kept in it
    // (in the pixels written now, or undone) and what told of the pixels as they were. Null: none.
    std::shared_ptr<const Xmp> SourceXmp() const;
    uint32_t deleteSeq_ = 0;  // scans started before the last delete or rename: their lists may hold the old name
    int index_ = -1;
    int navDir_ = 1;
    std::wstring currentPath_;
    EntryPtr shown_;
    bool shownIsPreview_ = false;
    std::weak_ptr<Image> tilePart_, tilePartOf_;  // the selection read last from the file (SelectionImage), and of which image
    int tilePartRect_[4] = {};
    mutable bool valueAwaited_ = false;           // the value under the pointer is being read from the file (StatusRight)
    ImagePtr image_;          // displayed image (may be a crop)
    GpuImagePtr gpu_;
    ImagePtr original_;       // before crop
    GpuImagePtr originalGpu_;
    int cropX_ = 0, cropY_ = 0;           // where image_ starts in the uncropped file (0 unless cropped)

    ViewState view_;
    bool autoFit_ = true;
    bool fitWidth_ = false;  // with autoFit_: fitted to the window's width, not whole, and so the next images and pages are, from their tops
    bool fitHeight_ = false;  // with fitWidth_: that fit was to the height (FitsHeight), the next ones from their beginnings
    bool midFitWidth_ = false;  // a middle click went from that to 100%: the next goes back to it
    std::wstring reloaded_;  // the source F5 reads again: it keeps its place when it comes
    bool fitUpscale_ = false;  // the last fit was allowed to zoom past 100% (F): a turn of the view fits the same way
    // Next / Previous went to another image with Settings > Fit the window on Next / Previous on: the window is
    // sized to it as it is shown (its preview first), until its full image is up.
    bool sizeOnShow_ = false;
    std::map<std::wstring, int> orients_;  // files shown turned / flipped (lowercase path -> orientation), this session
    bool stretchOn_ = false;      // A: the auto stretch (the STF or min..max), else full bit depth
    bool astroStretchOn_ = true;  // the same, of astronomy files (FITS)
    // The auto stretch's statistics, of the image they were measured on (measured when it is first stretched).
    std::weak_ptr<Image> stretchOf_;
    StretchStats stretchStats_;
    bool stretchFlat_ = false;  // the image shown in auto stretch had no spread: shown min..max instead
    StretchLock lock_;
    bool bayerOn_ = true;  // Bayer frames debayered (else shown raw, one channel: only --bayer off, a shot's)
    int bayerPattern_ = 0;  // 0 the file's pattern, 1..4 that one (BayerName) in its place
    bool lockApplied_ = false;  // the image shown is drawn with the lock (on, and of its kind)
    bool sizing_ = false;  // live resize by dragging the frame: the status bar is not drawn (a stale copy would show)
    bool showStatus_ = true, showInfo_ = false;  // status panel (Tab), info panel (I)
    double islandSince_ = 0;  // when the status island came up (NowMs; 0: it is not): it fades in
    int helpPage_ = 0;  // the quick help (F1): 0 closed, 1 keyboard and mouse, 2 files, 3 brightness and colour
    std::vector<std::wstring> configChanged_;  // keys deneb_config wrote, not taken yet (TakeConfigChanges)
    bool menuLoop_ = false;                    // a menu of this window is open (WM_ENTERMENULOOP .. WM_EXITMENULOOP)
    Settings settings_;
    Keymap keymap_;           // shortcuts of the window menu items (deneb_keys.ini)
    Background background_ = Background::Dark;
    ZoomFilter lastSmooth_ = ZoomFilter::CatmullRom;  // what S switches back to from nearest
    // The steps of ZoomIn, the last used first: what S and U go back to.
    ZoomIn usedZoomIn_[kZoomInCount] = {ZoomIn::Smooth, ZoomIn::Values, ZoomIn::Grid, ZoomIn::Linear, ZoomIn::Nearest, ZoomIn::Upscaled};
    double wheelStep_ = 0;    // wheel zoom per notch: 0 = the zoom levels, else x factor (Ctrl+wheel: always x1.1)
    HMENU ratingMenu_ = nullptr, labelMenu_ = nullptr, bayerMenu_ = nullptr;
    uint64_t ramBudget_ = uint64_t(3) << 30;  // the memory budget in bytes (RamBudgetBytes), as the loader has it
    std::wstring readAheadFile_;              // RequestAround's log: the file whose pages it last read ahead, and how many
    size_t readAheadMost_ = 0;
    bool readAheadAll_ = false;               // RequestAround wants every page of the file on screen
    HMENU presetMenu_ = nullptr;  // Adjust > Colour presets
    HMENU fileMenu_ = nullptr, viewMenu_ = nullptr, zoomInMenu_ = nullptr, colorMapMenu_ = nullptr, reliefMenu_ = nullptr, bandsMenu_ = nullptr, nextFrameMenu_ = nullptr, adjustMenu_ = nullptr, measureMenu_ = nullptr;
    HMENU popupMenu_ = nullptr;  // the Menu key's menu, and a right click's (RButton=Menu): File .. Measure, the window menu's own submenus
    bool rButtonMenu_ = false;   // deneb_keys.ini [Mouse] RButton=Menu: a right click on the image opens it (ROI: selects)
    bool rMenuPress_ = false;    // the right button went down on the image for the menu: it opens as it is let go
    WPARAM keyPan_ = 0;          // the key of Panning held (0: none): the mouse pans while it is down
    WPARAM keyNoAdjust_ = 0;     // the key of Without colour adjustments held (0: none): DrawAdjust leaves them out
    // 3D mouse: the axes as they act (dead zone, the weaker axes dropped, the response curve; X right, Y down, Z in),
    // when they last came and when the motion was last applied (ms). spaceIx_ / spaceIy_ / spaceZoom_: the view's
    // exact place, the shown image's point at the window's centre and the zoom (ClampView rounds the origin from
    // 100% up, which would eat a slow pan), taken anew when anything else moved the view (spaceSet*_ differ).
    Controllers controllers_;
    struct ControllerAxes {
        InputKind kind = kInput3dMouse;
        float axis[kInputAxes] = {};  // as last reported (-1..1)
        uint32_t buttons = 0;         // its buttons held (bit i: button i + 1), as last reported
    };
    std::unordered_map<HANDLE, ControllerAxes> controllerAxes_;  // a device each
    float spaceAction_[kActCount] = {};  // what the actions do now (dead zone, response curve, speed): + right, down, in, ...
    bool spaceMoving_ = false;
    bool spaceRefused_ = false;     // a panel edit could not start: not tried again until the cap is at rest
    double spaceStepMs_ = 0;
    double spaceIx_ = 0, spaceIy_ = 0, spaceZoom_ = 0;
    double spaceSetX_ = -1e300, spaceSetY_ = 0, spaceSetZoom_ = 0;
    bool spaceEdit_ = false;        // the handle is being moved by the cap (adjustBefore_ .. as a drag has them)
    std::wstring spaceEditKey_;     // the file it is of
    double spaceHx_ = 0, spaceHy_ = 0;  // the handle's exact place (client px)
    double spaceHue_ = 0, spaceSat_ = 0;  // J: the exact hue and saturation
    // H: the exact levels (white and black in kLevelsUnit, the mid in thousandths, the heights -100..100) and, for each
    // of the five the cap moves, until when it holds at its default after going through it (the detent).
    double spaceLv_[6] = {};        // black, shadow, mid, midContrast, white, highlight (spaceLvHold_: the white's is the EV's)
    double spaceLvHold_[6] = {};
    bool spaceFine_ = false;        // Controllers: fine speed (a 3D mouse's right button): their rates at a quarter
    double spaceMapHold_ = 0;       // the colour map's variation held as it is until then (it went through 0)
    bool spaceMapMoved_ = false;    // ... moved since the cap was last at rest (logged then)
    WPARAM buttonHeld_ = 0;         // the controller's button last pressed, while it is held (its key repeats)
    double buttonDownMs_ = 0;
    // Browse [0] and Frames [1]: the way stepped (0: the axis at rest) and the steps owed (1: one is due).
    struct SpaceStepper {
        int dir = 0;
        double owed = 0;
        bool first = false;  // the step due is the push's first (the list's image decoded at once, an end toasted)
    } spaceStep_[2];
    bool spaceBrowsing_ = false;    // the list is moving under a controller: its run ends at rest (as a key let go)
    double zoomDetentMs_ = -1e9;    // a continuous zoom reached 100% then (ZoomDetent)
    struct KeyZoom {
        WPARAM vk = 0;              // the key held (0: none)
        int dir = 0;
        bool fine = false;          // Fine zoom in / out's: a quarter of the rate
        double startMs = 0, lastMs = 0;
        POINT at{};                 // the anchor (the pointer, or the window's centre)
        double ix = 0, iy = 0, zoom = 0;  // the image's point at the anchor and the exact zoom, as spaceIx_ ...
        double setX = -1e300, setY = 0, setZoom = 0;
    } keyZoom_;
    struct KeyMove {
        bool on = false;            // moving (its timer running)
        WPARAM vk[4] = {};          // the keys held for left, right, up, down (0: none)
        double startMs = 0, lastMs = 0;
        double ix = 0, iy = 0;      // the image's point at the window's centre, exact, as spaceIx_ ...
        double setX = -1e300, setY = 0, setZoom = 0;
    } keyMove_;

    bool colorBar_ = false;   // View > Colour map > Display colour map (for the session)
    D2D1_RECT_F infoRect_{};  // the info panel as last drawn (empty: none)
    D2D1_RECT_F infoPop_{};   // ... and the pointer's (SliderKind::Info)
    float infoAlong_ = 0;     // where along its edge the pointer brought it up
    float barAppear_ = 0, infoAppear_ = 0;  // 0..1: the icon bar and that panel coming in and going
    double edgePartsAt_ = 0;
    bool edgePartsMove_ = false;
    float infoBottom_ = 0;    // bottom of the info panel as last drawn (0: none): the bar starts below it
    int barDrag_ = -1;        // what the left button holds on the bar: 0 / 1 the low / high mark, 3 / 4 its low / high end; -1 none
    int barHot_ = -1;         // what the mouse is over there (ColorBarHit), for an end's tab to light up
    int barDragY_ = 0;        // where the press was, and the mark's value then: it moves one value a pixel from there
    // The right button on the bar (barDrag_ 5): sideways, the map's variation (view_.mapShape); let go where it was
    // pressed, a right-click (the marks cleared, as before). Where it was pressed (what of the bar), the x it was last
    // at, the variation then.
    int barShapeHit_ = -1, barShapeX_ = 0;
    float barShapeFrom_ = 0;
    bool barShapeMoved_ = false;
    double barDragValue_ = 0;
    // An end held: the window as it was pressed (R, G, B), its value a pixel then (signed: lo to hi, up the bar), and
    // how far the mouse has moved it (Shift: a tenth a pixel, as it moves).
    float barEndLo_[3] = {}, barEndHi_[3] = {};
    double barEndStep_ = 0, barEndMoved_ = 0;
    double clipScale_ = 0;    // NominalMax of the image the marks were put on: an image of another depth drops them

    // The image as drawn, kept aside while the browse list is up (Renderer::SaveLayer): put back in a frame that
    // nothing but InvalidateOverlay asked for (sceneEpoch_ the same: no Invalidate since) and whose image would be
    // drawn from all the same things (LayerKey, compared as bytes).
    struct LayerKey {
        const void* image;
        const void* gpu;
        const void* conv;
        ViewState view;
        AdjustConstants adjust;
        uint64_t curves;  // a hash of the curve table in use, 0 none
        const void* upscaled[kUpscaleModels];
        float white, peak;
        uint32_t bg;
        int w, h;
        bool hasAdjust, hdr, wide;
    };
    uint64_t sceneEpoch_ = 0, layerEpoch_ = 0;
    bool layerKept_ = false;
    LayerKey layerKey_{};

    // What is on screen upscaled (upscaleview.cpp): from 150% up, with ZoomIn::Upscaled, once the view rests or when asked (U).
    // No part of it runs before Deneb's start is over (StartIsOver), and DenebUpscale.dll is loaded with the first view of it.
    struct UpscaleJob;
    struct UpscaleViewKey {
        const void* image = nullptr;
        const void* gpu = nullptr;
        double zoom = 0, x = 0, y = 0;
        int w = 0, h = 0, orientation = 0;
        uint32_t channel = 0;
        bool operator==(const UpscaleViewKey&) const = default;
    };
    struct Upscaling {
        // The DLL's (upscale/api.h): from the first use on, until it is turned off or fails. The thread of a job, or of a
        // Trim, holds it too.
        std::shared_ptr<UpscaleEngine> engine;
        bool failed = false;                         // automatic: not again; asked for, all of it is tried anew
        bool timed = false;                          // automatic: how fast the GPU is, seen by this engine
        double savedSpeed = -1;                      // Deneb.ini's (-1: not read yet)
        std::weak_ptr<Image> wanted;                 // asked for while Deneb was still starting, or a run ending: this image, then
        // The job running: stop is null when none does.
        std::shared_ptr<std::atomic<bool>> stop;
        std::weak_ptr<Image> jobOf;
        UpscaleViewKey jobView;
        PixelRect jobRect;
        bool automatic = false;
        // While the view moves the job leaves the GPU to the frames: until then (NowMs), a little after each that moved it.
        std::atomic<double> holdUntil{0};
        UpscaleViewKey drawn;
        // The last results, one of each network: the pixels rect of the image `of`, 4 times larger. Kept while another step is
        // on, for the way back. Detailed's is drawn over Fast's: after a drag what it has of the new view stays.
        struct Part {
            GpuTile tile;
            PixelRect rect;
        } part[kUpscaleModels];
        std::weak_ptr<Image> of;
        bool noDetailed = false;                     // it failed (not enough video memory, say): Fast alone, in this run of Deneb
        UpscaleViewKey seen;                         // automatic: the view the timer runs for
        bool shotDone = false;
    } up_;
    static constexpr UINT kMsgUpscaled = WM_APP + 17;     // a job is over (lParam = UpscaleJob*); wParam 1: it takes lParam ms
    static constexpr UINT_PTR kTimerUpscale = 44, kTimerUpscaleTrim = 45;
    bool Upscaling() const { return settings_.upscale != UpscaleMode::Off && settings_.zoomIn == ZoomIn::Upscaled; }
    bool AutoUpscale() const { return Upscaling() && settings_.upscale == UpscaleMode::Auto; }
    const wchar_t* UpscaleNot(bool automatic) const;
    bool UpscaleRect(PixelRect& r) const;
    PixelRect UpscaleAround(const PixelRect& view) const;
    Renderer::UpscaledParts UpscaledNow();
    UpscaleViewKey UpscaleViewNow() const;
    bool UpscaledThere(const PixelRect& view, UpscaleModel model) const;  // all of it is in the last result of that network
    UpscaleModel UpscaleByItself() const;
    UpscaleModel UpscaleNext(const PixelRect& view, bool asked) const;
    void UpscaleKey();
    void AskUpscale();
    void UpscaleStep(bool asked);
    void StartUpscale(bool automatic, UpscaleModel model);
    void OnUpscaled(WPARAM wp, LPARAM lp);
    void UpscaleToast(double ms);
    void EndUpscaleToast();
    void DropUpscaler();
    void UpscaleAfterFrame();
    void OnUpscaleTimer(UINT_PTR id);
    bool UpscaleForShot();

    // The navigator (navigator.cpp): the whole image small in a corner while it is larger than the window.
    struct NavigatorLayout {
        bool on = false;
        D2D1_RECT_F map{}, seen{};  // the small image, and the part of it on screen (client px)
        double zoom = 0;            // px of it a pixel of the image
    };
    bool BeyondWindow() const;      // the image as zoomed is larger than the window: there is something to pan
    NavigatorLayout LayOutNavigator() const;
    bool NavigatorAt(int x, int y) const;
    bool NavigatorPress(int x, int y);  // true: taken
    void NavigatorMove(int x, int y);
    void NavigatorRelease();
    void SetNavigator(bool on);
    bool navDrag_ = false, navHot_ = false;

    // Continuous frames (strip.cpp): the frames before and after the one on screen joined to it. Files of the folder, pages of
    // the file, or frames of the paused animation, by what is on screen.
    enum class StripKind { None, Files, Pages, Frames };
    struct StripFrame {
        int index = 0;          // in files_, of the file's pages, of the animation's frames
        double x = 0, y = 0, w = 0, h = 0;  // where it is as shown (client px)
        double at = 0;          // its beginning along the strip, before it is put on whole pixels
        double zoom = 1;        // px of the window a pixel of its own
        int side = 0;           // 1 towards the window's right or bottom from the one on screen, -1 the other way, 0 that one
    };
    StripKind StripNow() const;  // None: off, or nothing to join
    bool StripAcross() const;    // from side to side
    int StripSign() const;       // 1: the next one to the right or below
    int StripPages() const;
    int StripCount(StripKind kind) const;
    int StripAt(StripKind kind) const;  // the one on screen
    std::wstring StripSource(StripKind kind, int i) const;
    const std::wstring& StripName(StripKind kind, int i);
    void StripSize(StripKind kind, int i, double& w, double& h, double& scale) const;
    void StripRemember(const std::wstring& source, const Image& img);
    std::vector<StripFrame> StripLayout(StripKind kind) const;
    int StripMiddle(StripKind kind, double& at, double& size) const;
    void ClampStrip(StripKind kind);
    bool StripPans() const;      // the view goes on past the image on screen
    void StripPanned();          // the view was moved by hand: no longer fitted
    int StripFrameAt(int x, int y) const;  // -1: none there
    bool StripGo(int i);
    void StripFollow();
    bool StripPlace(const std::wstring& source, const Image& img, StripFrame& place);
    bool StripPlaceOf(StripKind kind, int i, StripFrame& place) const;
    void StripRebase(const StripFrame& place, const Image* was);
    void StripStay();
    void StripParkRoi(const std::wstring& from);
    void StripTakeRoi(const std::wstring& source);
    bool StripSharesWindow(const Image& a, const Image& b) const;
    void StripWindow(Image& img, ViewState& v) const;
    std::shared_ptr<const ColorConversion> StripConversion(const ImagePtr& img);
    bool StripPixels(StripKind kind, int i, ImagePtr& img, GpuImagePtr& gpu, bool& coming);
    const AdjustConstants* StripAdjust(const std::wstring& source, const Image& img, AdjustConstants& c, CurveTable*& curve);
    void StripBegin();
    bool StripDrawn() const;     // others than the one on screen are in the window
    void StripDraw(const std::function<std::shared_ptr<const ColorConversion>(const ImagePtr&)>& conversion = {});
    std::shared_ptr<const Thumb> StripThumb(StripKind kind, int i);
    void SyncStripThumbs();
    void DrawStripOverlay();
    bool StripReady();
    void OnStripThumbs();
    void SetContinuous(bool on);
    void SetNextFrame(Edge next);
    void StripChanged();
    static constexpr UINT kMsgStripThumbs = WM_APP + 18;   // stripThumbs_: thumbnails ready
    static constexpr UINT_PTR kTimerStrip = 46;            // what comes without a message looked for again
    struct StripPicture {        // a frame in the window, as StripBegin found it
        StripFrame frame;
        ImagePtr image;          // its pixels and textures (none: drawn from a thumbnail, or the one on screen)
        GpuImagePtr gpu;
        bool current = false, coming = false;
    };
    std::vector<StripPicture> stripShown_;
    StripKind stripOf_ = StripKind::None;
    // The largest depth guessed for a frame of the strip (Image::depthGuessed, as its NominalMax): what the full depth of them
    // all is, so that a dark frame is not shown brighter than the one beside it. Of the folder or the file stripDepthOf_.
    double stripDepth_ = 0;
    std::wstring stripDepthOf_;
    double StripNominal(const Image& img) const;  // the full depth a frame is shown at: its own, or the strip's
    std::wstring StripOf(StripKind kind) const;
    void StripDepths(StripKind kind);
    int stripCount_ = 0;
    std::unordered_map<std::wstring, std::pair<uint32_t, uint32_t>> stripSizes_;  // of the images read so far, by source, as stored
    std::unordered_map<std::wstring, std::pair<float, float>> stripShapes_;       // ... and of the thumbnails, for those not read
    std::unordered_map<std::wstring, std::wstring> stripNames_;
    mutable int stripFile_ = -1;              // StripAt: where stripFileOf_ is in files_
    mutable std::wstring stripFileOf_;
    mutable uint64_t stripFileGen_ = 0;
    int stripMiddle_ = -1;                    // StripFollow: the frame under the window's middle (-1: looked for anew)
    uint64_t stripMiddleGen_ = 0;
    StripKind stripKind_ = StripKind::None;
    std::wstring stripTo_;                    // StripGo's: shown where it is in the strip when it comes (ShowEntry)
    int stripToFrame_ = -1;                   // ... and of an animation's frames
    bool stripGoing_ = false;                 // Navigate, ShowPage: from StripGo
    std::wstring stripRoiOf_;                 // the selection of a frame that is not the one on screen just now
    int stripRoi_[4] = {};
    struct StripProfile {
        std::weak_ptr<Image> of;
        std::string target;
        ColorProfile profile;
    };
    std::vector<StripProfile> stripProfiles_;
    struct StripTexture {
        ImagePtr image;
        GpuImagePtr gpu;
    };
    std::vector<StripTexture> stripTextures_;  // an animation's frames beside the one on screen
    std::weak_ptr<CacheEntry> stripNoGpu_;     // one whose upload failed: not tried each frame
    std::unique_ptr<CurveTable> stripCurve_;
    ThumbCache stripThumbs_;                   // larger than the lists' (kThumbPx)
    bool stripThumbsStarted_ = false;
    StripKind stripListOf_ = StripKind::None;  // what stripThumbs_ has as its list
    uint64_t stripListGen_ = 0;
    std::wstring stripListFile_;
    int stripListCount_ = 0;
    D2D1_RECT_F navMap_{};                  // where it was as it was taken
    double navGrabX_ = 0, navGrabY_ = 0;    // the pointer from the outlined part's middle then

    // The window without its title bar (titlebar.cpp).
    static constexpr UINT kTitleBarCommand = 0x1A90;  // View > Title bar (a window menu command, as app.cpp's IDM_ ones)
    struct TitleStripLayout {
        D2D1_RECT_F bar{}, buttons[3]{};  // minimize, maximize, close
    };
    bool BarHidden() const;               // an ordinary window whose title bar is hidden (not full screen)
    float TopRoom() const;                // the title strip's height at the picture's top then, else 0
    void AddFrame(RECT& r) const;         // a client area (screen px) made the window's rectangle
    void TakeTitleBarRoom(const RECT& window, RECT& client) const;  // WM_NCCALCSIZE
    void ApplyTitleBar();                 // the window as settings_.titleBar has it now
    void SetTitleBar(bool on);
    TitleStripLayout LayOutTitleStrip() const;
    bool TitleTaken(int x, int y) const;
    LRESULT TitleHit(int x, int y) const;  // WM_NCHITTEST in the client area
    bool OnTitleMouse(UINT msg, WPARAM hit, LPARAM lp);  // true: done with
    bool MoveWindowByPicture(int x, int y);  // a drag of the picture: true once Windows has moved the window
    void DrawTitleStrip();
    int captionHot_ = -1, captionDown_ = -1;  // the pointer on the title strip: a button 0..2, 3 the rest, -1 not; the button held
    bool windowDrag_ = false;              // the left button went down where a drag moves the window
    std::wstring title_;                   // the window's title (UpdateTitle)

    bool panning_ = false, selecting_ = false;
    double igpuSince_ = 0;                // the integrated GPU's engines seen starting (KeepFramesForIgpu)
    double gpuDisplayAt_ = 0;             // the GPU draws since then (NowMs)
    bool startOver_ = false;              // (StartIsOver)
    // --log: the frames of one drag of the view (how many, the longest time between two, the mouse moves behind them,
    // the longest time from a mouse move to the frame that shows it; moved: the oldest move no frame has shown yet)
    struct PanLog { double start = 0, last = 0, maxGap = 0, moved = 0, maxLag = 0; unsigned frames = 0, moves = 0; } panLog_;
    POINT dragStart_{};
    double dragOriginX_ = 0, dragOriginY_ = 0;
    bool hasRoi_ = false;
    int roiAx_ = 0, roiAy_ = 0;            // selection anchor (image px)
    int roiX0_ = 0, roiY0_ = 0, roiX1_ = 0, roiY1_ = 0;  // [x0, x1) x [y0, y1)
    POINT mouse_{-1, -1};
    int wheelAccum_ = 0;                  // a wheel command other than a zoom: once per 120
    uint32_t wheelChord_ = 0;             // the wheel key (and modifiers) wheelAccum_ counts for
    unsigned wheelMods_ = 0;              // the modifiers a touchpad gesture began with (they hold for all of it)
    double wheelFineMs_ = -1e9;           // last fine (touchpad / high-resolution) wheel delta
    double fineLastMs_ = -1e9;            // last fine (touchpad / high-resolution) wheel zoom
    POINT fineCursor_{-1, -1};
    double fineIx_ = 0, fineIy_ = 0;      // image point a fine zoom keeps under the cursor
    double fineDetent_ = 0;               // wheel units spent at 100%
    struct ZoomGlide {
        bool on = false;
        const Image* image = nullptr;     // the image it began on (another one ends it)
        double from = 1, to = 1, startMs = 0;
        int frames = 0;                   // steps drawn (--log)
        POINT at{};                       // the pointer: the image's point (ix, iy) stays under it
        double ix = 0, iy = 0;
        double setX = 0, setY = 0, setZoom = 0;  // the view as the last step left it (else something else moved it)
    } zoomGlide_;
    bool fineCtrl_ = false;               // the gesture zooms at the fine rate (x1.1 per 120)
    double navStartMs_ = 0;

    std::map<std::wstring, FileAdjust> adjusts_;  // files with an adjustment or a history of one
    std::map<std::wstring, bool> autoColored_;     // colour FITS given their auto colour as they opened (AdjustKey)
    Tool tool_ = Tool::None;        // the adjust panel open
    Tool measure_ = Tool::None;     // the measure tool open, beside it
    bool measureSaid_[2] = {};      // how its line (L, K) or its region (N) is drawn has been said (once a run)
    bool toolDrag_ = false;         // the left button holds the panel's control
    int toolHot_ = -1;              // the icon under the cursor, -1 none
    double grabX_ = 0, grabY_ = 0;  // the handle's offset from the cursor when the press took it (client px)
    ColorPart colorPart_ = ColorPart::None;  // J: what the press took
    ColorPart colorHot_ = ColorPart::None;   // ... and what one would take under the pointer
    double colorAngle_ = 0, colorTurn_ = 0;  // J's hue: the pointer's last angle round the centre, the turn since the press (deg)
    double colorRadius_ = 0;                 // J's saturation: the pointer's distance from the centre at the press (client px)
    int adjustIndex_ = -1;          // region entry a press adjusts; -1: the whole image
    int curveDrag_ = -1;            // point being dragged, -1 none
    // Point tags (Tool::Tag): of the file on screen (FileXmp::tags), numbered from 1 in the order they were made.
    int tagSel_ = -1, tagHot_ = -1;  // the tag selected (Delete removes it), the one under the pointer; -1 none, kFocusTag AF
    // AF: where the camera focused (Image::focus) as one more tag, the first of the list. The camera's record, so it neither
    // moves nor goes; a label makes a tag of it (the file's XMP), which has its place in the list from then on.
    static constexpr int kFocusTag = -2;
    // Other programs' areas (a face with its name) follow the tags in the list, while the tool is open: looked at, not
    // changed. The i-th of them is tag kAreaTags - i.
    static constexpr int kAreaTags = -10;
    const std::vector<XmpArea>& ShownAreas() const;
    int StoredTurn() const;                       // FileTurn, or how the decoder turned the image by other means
    std::wstring TagText(int tag) const;          // its name and label in a line
    size_t FocusCount() const;                    // how many points of it this image has to show
    bool FocusListed(XmpTag* at = nullptr) const;  // AF is in the list, and where it is
    int TagOnFocus() const;                       // the tag standing there instead, -1 none
    bool FocusSpot(XmpTag& at) const;
    void FocusRect(const FocusPoints::Point& p, float r[4]) const;  // a point's frame (client px)
    std::wstring FocusText() const;               // what it is: "focus point", "29 focus points", "not confirmed"
    void LabelFocus();                            // asks for the label that makes a tag of AF
    int TagRows() const;                          // the list: AF, the tags, other programs' areas
    int TagRow(int tag) const;                    // ... a tag's row in it, -1 none
    int TagOfRow(int row) const;
    bool TagSpot(int tag, XmpTag& at) const;      // a tag's or AF's place, false: there is none such
    D2D1_RECT_F focusBox_{};                      // AF's letters as last drawn
    std::vector<D2D1_RECT_F> areaBoxes_;          // ... and other programs' areas' names
    std::wstring SizeText(const XmpTag& t) const;  // a rectangle's, "120\u00D780" in pixels
    // A rectangle: its frame in the window, and the sides of it at (x, y): 1 left, 2 right, 4 top, 8 bottom (of a
    // small one 0, all of it); -1 none. ImageSides: the same sides in the image, which the view may show turned.
    bool TagRect(const XmpTag& t, float r[4]) const;
    int TagSidesAt(const XmpTag& t, int x, int y) const;
    int ImageSides(const XmpTag& t, int sides) const;
    LPCWSTR TagCursor(int x, int y) const;        // over the tags with the tool open; null: none there
    void AddTag(const XmpTag& t);                 // put in the file's XMP, its label asked for
    int tagSides_ = 0;               // what of a rectangle the left button holds (ImageSides), 0: all of it
    LPCWSTR tagCursor_ = nullptr;    // the drag's
    bool tagRect_ = false;           // the selection being drawn (selecting_) is a new tag's rectangle: tagNew_
    int tagNew_[4]{};                // ... in pixels of the image, x0 y0 x1 y1; x1 0: nothing yet
    int tagDrag_ = -1;               // the tag the left button holds (it follows the pointer); -1 none
    bool tagMoved_ = false;          // ... and it has moved
    XmpTag tagFrom_;                 // where it was (Esc puts it back)
    bool tagClick_ = false;          // a left press on the image that may be a click (a tag) or the start of a pan
    double tagClickX_ = 0, tagClickY_ = 0;  // ... where it was, normalised
    std::vector<XmpTag>* ShownTags();             // the tags of the file on screen (its first page), null none
    const std::vector<XmpTag>* ShownTags() const;
    bool TagToWindow(const XmpTag& t, double& x, double& y) const;    // where a tag is (client px)
    bool WindowToTag(double x, double y, double& nx, double& ny) const;  // a point of the image, normalised
    int TagAt(int x, int y) const;                // the marker under (x, y): its index, -1 none
    // The tags are drawn: View > Show point tags and focus points, or their tool open (it shows them whatever that says).
    bool TagsShown() const;
    std::vector<D2D1_RECT_F> tagBoxes_;           // each tag's label and triangle as last drawn (empty: not on screen)
    bool TagPress(int x, int y, bool right);      // on a marker (D open): held to move, right-click removes
    void TagMove(int x, int y);
    void TagRelease(bool cancel);
    void AddTag(double nx, double ny);            // a tag there, its label asked for
    void EditTagLabel(int i, bool fresh = false);  // fresh: just made (kept, labelled or not)
    void RemoveTag(int i);
    void JumpToTag(int i);                        // selected, centred, at 100% or more
    void StepTag(int dir);                        // F3 / Shift+F3: the next / previous one
    void StoreTags();                             // written to the file's XMP
    void DrawTags();
    void DrawFocusPoints();                       // AF's frames, under the tags
    void DrawTagPanel();
    D2D1_RECT_F TagRowRect(int row) const;        // a row of the panel's list (row 0: the first shown)
    int TagRowFirst() const;                      // the first row shown (the selected one stays in view)
    int TagRowAt(int x, int y) const;             // the row under (x, y), -1 none
    int levelsPart_ = -1;           // H: what the press took (LevelsPart), -1 none
    int levelsHot_ = -1;            // ... the handle under the pointer, -1 none
    int levelsLock_ = 0;            // ... Shift: 0 not decided yet, 1 across, 2 up
    double levelsPressX_ = 0, levelsPressY_ = 0;
    double levelsEvUntil_ = 0;      // the exposure's readout shows until then (NowMs)
    double levelsHintUntil_ = 0;    // the arrows round the handles (the first time the panel opens)
    bool levelsTimer_ = false;      // TIMER_LEVELS is on
    int levelsWheel_ = 0;           // ... wheel delta short of a notch (a touchpad's)
    ToneSamples levelsSamples_;     // the strip's samples: of the selection, else of the image
    std::vector<uint32_t> levelsBins_[3];  // ... counted plane by plane (LevelsBin), and the headroom they were of
    double levelsBinsHead_ = 1;
    std::weak_ptr<Image> levelsSamplesOf_;
    int levelsSamplesRect_[4] = {-1, -1, -1, -1};
    int curveHot_ = -1;             // a point is under the cursor (0), -1 none
    float curveHotX_ = -1, curveHotY_ = -1;  // ... where it is (curve units)
    int curveDragAt_[kCurveCount] = {-1, -1, -1, -1, -1};  // the point of each curve being dragged (the picked channels', or the master's)
    // The channels the R G B (C M Y K) buttons pick: bit 0 R / C, 1 G / M, 2 B / Y, 3 K (CMYK only); all by default.
    uint32_t curveMask_ = 15;
    ClassicSpot classicHot_;        // the classic panel: what is under the pointer
    int classicRow_ = -1;           // ... the slider held, the knob's place and the pointer's (client px)
    double classicX_ = 0;
    int classicLast_ = 0;
    int classicJump_ = -1;          // ... the slider a press brought to the pointer, and when (ClassicDoubleClick)
    double classicJumpMs_ = 0;
    int classicWheel_ = 0, classicWheelRow_ = -1;  // ... the wheel: short of a notch, on which slider of which file, when,
    double classicWheelMs_ = -1e9;                 // the values it began at and those it left
    std::wstring classicWheelKey_;
    Adjust classicWheelStart_;
    AdjustSet classicWheelSet_;
    int panelHot_ = -1;             // the button of the panel's foot under the cursor (PanelButtonAt)
    float curveGrabU_ = 0, curveGrabV_ = 0;  // the dragged point's offset from the cursor (curve units)
    Curve curveStart_[kCurveCount];  // the target's curves when the press began
    uint32_t curveBins_[kHistogramBins] = {};  // histogram under the curve: gray, R G B, or C M Y K
    std::weak_ptr<Image> curveBinsOf_;  // ... of this image
    int curveBinsRect_[4] = {-1, -1, -1, -1};  // ... and this part of it (-1: all)
    std::unique_ptr<CurveTable> curveTable_;  // the curves of the file on screen as the shaders take them
    // Measure tools: the line of each profile (0: L, a shown row; 1: K, a shown column), kept for other images too;
    // half: rows (columns) either side of it in the band.
    struct ProfileLine { bool set = false; int center = 0, half = 0; } lines_[2];
    bool measureDrag_ = false;      // the left button holds the line: across widens its band
    LineProfile profile_;           // the profile on screen (valid: profileOk_)
    bool profileOk_ = false;
    LineSpectrum spectrum_;         // its spectrum, measured with it (valid: spectrumOk_)
    bool spectrumOk_ = false;
    bool spectrumStale_ = false;    // kept through a band drag: measured again when it is let go
    RegionStats region_;            // the statistics on screen (valid: regionOk_), the file's own values
    bool regionOk_ = false;
    bool regionAll_ = false;        // of every pixel; else of sparse_, a few of them, until they are counted
    double regionAt_ = 0;           // when it was measured last (while the view moves: a few times a second)
    ImagePtr sparse_;               // every sparseStep_-th pixel of it both ways (a small region: all)
    uint32_t sparseStep_ = 1;
    // The histogram of the picture as adjusted. The pixels are counted once: an adjustment that takes each channel's value by
    // itself (curves, levels, tone, R G B) moves the counts (Moved). One that mixes the channels (hue, saturation), or of a
    // part of the picture alone, a float's and CMYK inks' are worked out on sparse_ (Sampled: shownStats_).
    enum class Shown { None, Moved, Sampled };
    Shown regionShown_ = Shown::None;
    RegionStats shownStats_;
    AdjustSet shownSet_;            // the adjustment in it
    struct RegionJob {
        ImagePtr image;
        int rect[4] = {};
        MeasureChannels ch;
        RegionStats stats;
        ImagePtr sparse;  // a mosaic's: more of its pixels than were taken on the move
        uint32_t step = 1;
        std::atomic<bool> stop{false}, done{false};
        double ms = 0;
    };
    std::shared_ptr<RegionJob> regionJob_;
    static constexpr UINT_PTR kTimerRegion = 48;
    static constexpr UINT kMsgRegion = WM_APP + 19;
    D2D1_RECT_F regionHist_{};      // the histogram's box as it was drawn
    // What profile_ and region_ were measured of: made again only when one of these changes.
    std::weak_ptr<Image> profileOf_, regionOf_;
    int profileKey_[12] = {}, regionKey_[9] = {};
    Adjust adjustStart_;            // the target's values when the press began
    AdjustSet adjustBefore_;        // the set when the press began (Esc puts it back)
    bool cropWasLast_ = false;      // the last thing Ctrl+Z would undo is a crop (else an adjustment)
    std::wstring savedOver_;        // file just saved over: its adjustment is in the pixels (or its XMP) once it is shown again
    AdjustSet savedOwn_;            // its adjustment to switch back to (FileAdjust::own), where the pixels have none in them
    ImagePtr gdiAdjusted_;          // GdiImage(): made again when the image or its adjustment changes
    std::weak_ptr<Image> gdiAdjustedFor_;
    AdjustSet gdiAdjustedSet_;
    ImagePtr gdiOriented_;          // GdiImage() of a view turned / flipped: the image (adjusted) in that orientation
    std::weak_ptr<Image> gdiOrientedFor_;
    const Image* gdiOrientedFrom_ = nullptr;
    int gdiOrientedAs_ = 1;
    BakedImage baked_;             // the last image baked in for Save / Copy (its GPU buffers are reused)
    std::unique_ptr<SaveJob> save_;  // the save being written (null: none)
    bool closeAfterSave_ = false;  // the window was closed while it was
    bool shotTaken_ = false;       // --save-shot-at: the shot is out, the save goes on
    bool progressTimer_ = false;   // TIMER_PROGRESS is on: something is under way (ProgressNow)
    ITaskbarList3* taskbar_ = nullptr;
    int taskbarState_ = 0;         // TBPF_* on the taskbar button
    double taskbarAt_ = -1;

    std::wstring toast_;
    double toastUntil_ = 0;
    double firstPaintMs_ = 0;
    bool fullscreen_ = false;
    WINDOWPLACEMENT placement_{sizeof(WINDOWPLACEMENT)};
    bool comInit_ = false;
    bool swapReady_ = false;
    bool deviceLostAsked_ = false;    // OnDeviceLost has asked (once a run)
    std::wstring restartOn_;          // OnDeviceLost: Deneb starts again once this run has ended, on this file
    bool restart_ = false;
    bool displayQueried_ = false;  // HDR state of the monitor read for the image on screen (HDR and wide ones only)
    // The headroom a gain map is applied for (codec/gainmap.h): the monitor's when it is HDR and colours are managed, else 0.
    float GainMapHeadroom() const { return view_.colorManage ? renderer_.DisplayHeadroom() : 0.0f; }
    std::wstring gainMapAsked_;  // the image decoded again for gainMapAskedFor_ (UpdateOutput)
    float gainMapAskedFor_ = -1;
    HMONITOR monitor_ = nullptr;
    // Colour management (colorprofile.h): the monitor as it is for it (read for the first frame, and again when the
    // window goes to another monitor, the displays change or Deneb comes back to the front), the profile of the
    // image on screen, and the conversion between them (null: drawn as stored). A few conversions are kept.
    DisplayColor displayColor_;
    bool displayColorRead_ = false;
    // Where Windows manages the monitor's colours: the same for a picture in colours sRGB does not have (WideDisplayColor),
    // made for the first one from what the monitor and Settings name.
    DisplayColor wideDisplay_;
    struct WideFrom {
        float primaries[4][2];
        MonitorColors colors;
    };
    std::optional<WideFrom> wideFrom_;
    bool WideImage();                 // the picture on screen has such colours
    const DisplayColor* WideTarget(); // wideDisplay_, null when the monitor has no more colours than sRGB
    void DisplayColorHere();          // displayColor_ read, if it was not
    void TakeForcedDisplay();         // --hdr-display
    ColorProfile imageProfile_;         // of the file shown (ShowEntry; an HDR / BT.2020 one: UpdateColorConversion)
    bool imageProfileWide_ = false;     // imageProfile_ of an HDR / BT.2020 image is the wide one (BT.2020)
    std::shared_ptr<const ColorConversion> colorConv_;
    std::string colorConvKey_, colorConvError_;
    struct ColorConversionMade {
        std::string key;
        std::shared_ptr<const ColorConversion> conv;  // null: the same profile, or none could be made (error)
        std::string error;
    };
    std::vector<ColorConversionMade> colorConvs_;
    void ReadDisplayColor();
    void LogDisplayColor(const char* how) const;
    // The monitor's colour and the first image's conversion, made on a thread of their own right after the first
    // frame (GDI, drawn as stored): the GPU frames take them without waiting (TakeColorPrep).
    struct ColorPrep {
        HMONITOR monitor = nullptr;
        DisplayColor display;
        std::string key, error;  // the first image's conversion: its cache key, and why none could be made
        std::shared_ptr<const ColorConversion> conv;
        double displayMs = 0, convMs = 0;
    };
    std::future<ColorPrep> colorPrep_;
    void StartColorPrep();
    void TakeColorPrep();
    bool ColorReady() const;  // the monitor's colour is known (or made): a GDI frame converts without waiting
    void UpdateColorConversion();
    // An HDR or BT.2020 image's colours to `target` by way of BT.2020, not sRGB.
    bool ManagedWide(const DisplayColor& target);
    std::shared_ptr<const ColorConversion> ConversionFor(const ColorProfile& src, const DisplayColor& dst, std::string& err);  // cached
    std::shared_ptr<const ColorConversion> SrgbConversion();  // of the first (GDI) frame: colorConv_, or to sRGB where that goes out in scRGB
    std::wstring ColorText() const;     // the info panel's Profile, Monitor, Display and Colour lines
    void UpdateOutput();
    ShotOptions shot_;
    bool TakeShot();          // GPU display active (until then: GDI frames)
    std::string deviceError_;
    int clientW_ = 0, clientH_ = 0;
    std::vector<uint32_t> gdiBuffer_;
    HFONT gdiFont_ = nullptr;  // GdiMessage's, made on first use
    float gdiFontScale_ = 0;

    Player player_;
    FrameClock clock_;
    GpuImagePtr animGpu_;         // texture every frame is uploaded into (the cached frame-1 texture stays as is)
    WPARAM animToken_ = 0;        // playback session: timer/player messages of an older one are ignored
    uint32_t animIndex_ = 0;      // frame on screen (0-based)
    double animShownMs_ = 0;      // when it went on screen
    double animDueMs_ = -1;       // when the next frame is due (-1: first frame's display time not known yet)
    double animDelay_ = 0;        // display time of the frame on screen
    bool animPaused_ = false;
    bool animHeld_ = false;       // standing still while the pointer is on the row of its frames (HoldFrames)
    bool animHoldOff_ = false;    // ... not any more, until the pointer leaves the row: it was told to play there
    bool animWaiting_ = false;    // due, but the decoder had no frame ready
    bool animStep_ = false;       // single step requested while paused
    bool displayReady_ = false;   // GPU display (or the software fallback) is up: playback may start

    uint32_t page_ = 0;           // page of currentPath_ on screen (0-based)
    uint32_t pageCount_ = 0;      // pages in currentPath_, once one of them is decoded (0 or 1: a single page)
    int pageDir_ = 1;             // the way the pages are going (prefetch)
    bool pagePlaying_ = false;    // P on a multi-page file: the pages follow one another
};

} // namespace deneb
