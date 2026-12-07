#pragma once
// Viewer window: startup orchestration, input, view state, navigation, ROI tools.
#include "hud.h"
#include "loader.h"
#include "player.h"
#include "renderer.h"
#include "settings.h"

#include <windows.h>

#include <string>
#include <vector>

namespace deneb {

// Automated visual test: render one view through the real GPU path and save it as PNG, then exit.
struct ShotOptions {
    std::wstring out;          // empty = normal interactive run
    int width = 1280, height = 800;
    double zoom = 0;           // 0 = fit
    double cx = -1, cy = -1;   // image point to centre (default: image centre)
    uint32_t channel = 0;
    bool autoLevels = false, info = false, help = false, copy = false;
    bool gdi = false;          // capture the CPU (first-frame, GDI) rendering instead of the GPU frame
    std::wstring filter;       // --filter: zoom filter (shots never read or write Deneb.ini)
    std::wstring grid;         // --grid on|off: pixel grid (also decides whether zooming in is smooth)
    std::wstring statusPanel;  // --status-panel on|off: the bottom status panel
    float hdrPeak = 0, hdrWhite = 203;  // --hdr-display peak[,white]: treat the monitor as HDR (tests on SDR monitors)
    int roi[4] = {-1, -1, -1, -1};
};

class App {
public:
    int Run(const std::wstring& path, const ShotOptions& shot = {});

private:
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT Handle(UINT msg, WPARAM wp, LPARAM lp);

    void Render();
    void GdiPaint();
    void OnDeviceReady(bool ok);
    void WarmUpJpeg2000();
    void Invalidate() { InvalidateRect(hwnd_, nullptr, FALSE); }
    void PlaceInitialWindow(const Image* img);
    void OpenPath(const std::wstring& path);
    void StartDirScan(const std::wstring& path);
    void OnLoaded();
    void ShowEntry(const EntryPtr& e, bool preview = false);
    bool Preview() const { return image_ && image_->IsPreview(); }
    void Navigate(int target);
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
    void StepFrame(int dir);
    std::wstring AnimText() const;

    // view
    void AutoFit(bool allowUpscale);
    void ClampView();
    void ZoomAt(double newZoom, double cx, double cy);
    void ZoomStep(int dir, double cx, double cy);
    void ResetLevels();
    bool ScreenToImage(int sx, int sy, int& ix, int& iy) const;
    POINT ZoomAnchor() const;
    void WheelZoom(int delta, bool ctrl, POINT p);

    // tools
    ImagePtr SelectionImage() const;
    void CopySelection();
    void CropToSelection();
    void UndoCrop();
    void SaveAs();
    void OpenDialog();
    void DeleteCurrent();
    void ToggleFullscreen();
    void Toast(const std::wstring& text, double ms = 1800);
    void OnKey(WPARAM vk);

    // preferences (Deneb.ini) and the window menu (Alt+Space): zoom, full screen, Config, help, About
    void SetFilter(ZoomFilter f);
    void SetGrid(bool on);
    void SetValues(bool on);
    void SetInfo(bool on);
    void SetStatusPanel(bool on);
    void SetBackground(Background b);
    void SetWheelStep(double step);
    void SetGpuDecode(bool on);
    void SetConfirmDelete(bool on);
    void Remember(const wchar_t* key);
    void BuildWindowMenu();
    void SyncWindowMenu();
    bool OnWindowMenu(UINT id);
    void ShowAbout();

    std::wstring StatusLeft() const;
    std::wstring StatusRight() const;
    std::wstring InfoText() const;
    float DpiScale() const;

    HWND hwnd_ = nullptr;
    Renderer renderer_;
    Hud hud_;
    Loader loader_;

    std::vector<std::wstring> files_;
    uint32_t scanSeq_ = 0;    // folder scans started
    uint32_t deleteSeq_ = 0;  // scans started before the last delete: their lists may still hold the deleted file
    int index_ = -1;
    int navDir_ = 1;
    std::wstring currentPath_;
    EntryPtr shown_;
    bool shownIsPreview_ = false;
    ImagePtr image_;          // displayed image (may be a crop)
    GpuImagePtr gpu_;
    ImagePtr original_;       // before crop
    GpuImagePtr originalGpu_;

    ViewState view_;
    bool autoFit_ = true;
    int levelsMode_ = 0;      // 0 = full bit depth, 1 = auto (min..max)
    bool showStatus_ = true, showInfo_ = false, showHelp_ = false;  // status panel (Tab), info panel (I), help (F1)
    Settings settings_;
    Background background_ = Background::Dark;
    ZoomFilter lastSmooth_ = ZoomFilter::CatmullRom;  // what S switches back to from nearest
    double wheelStep_ = 0;    // wheel zoom per notch: 0 = the zoom levels, else x factor (Ctrl+wheel: always x1.1)
    HMENU configMenu_ = nullptr, filterMenu_ = nullptr, backgroundMenu_ = nullptr, wheelMenu_ = nullptr;

    bool panning_ = false, selecting_ = false;
    POINT dragStart_{};
    double dragOriginX_ = 0, dragOriginY_ = 0;
    bool hasRoi_ = false;
    int roiAx_ = 0, roiAy_ = 0;            // selection anchor (image px)
    int roiX0_ = 0, roiY0_ = 0, roiX1_ = 0, roiY1_ = 0;  // [x0, x1) x [y0, y1)
    POINT mouse_{-1, -1};
    int wheelAccum_ = 0;                  // Shift+wheel navigation: one image per 120
    double fineLastMs_ = -1e9;            // last fine (touchpad / high-resolution) wheel zoom
    POINT fineCursor_{-1, -1};
    double fineIx_ = 0, fineIy_ = 0;      // image point a fine zoom keeps under the cursor
    double fineDetent_ = 0;               // wheel units spent at 100%
    bool fineCtrl_ = false;               // the gesture zooms at the Ctrl rate
    double navStartMs_ = 0;

    std::wstring toast_;
    double toastUntil_ = 0;
    double firstPaintMs_ = 0;
    bool fullscreen_ = false;
    WINDOWPLACEMENT placement_{sizeof(WINDOWPLACEMENT)};
    bool comInit_ = false;
    bool swapReady_ = false;
    bool displayQueried_ = false;  // HDR state of the monitor read for the image on screen (HDR images only)
    HMONITOR monitor_ = nullptr;
    void UpdateOutput();
    ShotOptions shot_;
    bool TakeShot();          // GPU display active (until then: GDI frames)
    std::string deviceError_;
    int clientW_ = 0, clientH_ = 0;
    std::vector<uint32_t> gdiBuffer_;

    Player player_;
    FrameClock clock_;
    GpuImagePtr animGpu_;         // texture every frame is uploaded into (the cached frame-1 texture stays as is)
    WPARAM animToken_ = 0;        // playback session: timer/player messages of an older one are ignored
    uint32_t animIndex_ = 0;      // frame on screen (0-based)
    double animShownMs_ = 0;      // when it went on screen
    double animDueMs_ = -1;       // when the next frame is due (-1: first frame's display time not known yet)
    double animDelay_ = 0;        // display time of the frame on screen
    bool animPaused_ = false;
    bool animWaiting_ = false;    // due, but the decoder had no frame ready
    bool animStep_ = false;       // single step requested while paused
    bool displayReady_ = false;   // GPU display (or the software fallback) is up: playback may start
};

} // namespace deneb
