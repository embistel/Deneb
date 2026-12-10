#include "app.h"

#include "clipboard.h"
#include "codec/codec.h"
#include "codec/gpuload.h"
#include "codec/nvj2k.h"
#include "colormap.h"
#include "dirlist.h"
#include "gdiview.h"
#include "keymap.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <thread>

namespace deneb {

namespace {
constexpr UINT WM_APP_LOADED = WM_APP + 1;
constexpr UINT WM_APP_DIRLIST = WM_APP + 2;
constexpr UINT WM_APP_DEVICE = WM_APP + 3;
constexpr UINT WM_APP_ANIM_TICK = WM_APP + 4;   // FrameClock: next frame due (wParam = playback token)
constexpr UINT WM_APP_ANIM_FRAME = WM_APP + 5;  // Player: frame ready / first delay known (wParam = token)
bool g_traceMessages = false;  // --log: time each message during the first ShowWindow
constexpr UINT_PTR TIMER_TOAST = 1;
constexpr UINT_PTR TIMER_PAGE = 2;   // the pages of a multi-page file playing (P)
constexpr UINT kPageMs = 100;        // each page is shown at least this long while they play
const wchar_t* kClassName = L"DenebViewer";
const wchar_t* kSurfaceClassName = L"DenebSurface";

// The swap chain's window (App::surface_): it draws nothing itself and takes no input. Disabled, so the mouse, touch
// and dropped files go to the frame window as if it were not there.
LRESULT CALLBACK SurfaceProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        ValidateRect(hwnd, nullptr);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Window menu (Alt+Space, title-bar icon) commands. WM_SYSCOMMAND keeps the low 4 bits for itself: steps of 16.
constexpr UINT IDM_FILTER = 0x1000;      // + 16 * ZoomFilter
constexpr UINT IDM_GRID = 0x1100;
constexpr UINT IDM_VALUES = 0x1110;
constexpr UINT IDM_INFO = 0x1120;
constexpr UINT IDM_GPU_DECODE = 0x1130;
constexpr UINT IDM_STATUS = 0x1140;
constexpr UINT IDM_CONFIRM_DELETE = 0x1150;
constexpr UINT IDM_BACKGROUND = 0x1200;  // + 16 * Background
constexpr UINT IDM_ABOUT = 0x1300;
constexpr UINT IDM_WHEEL = 0x1400;       // + 16 * kWheelSteps index
constexpr UINT IDM_FIT = 0x1500, IDM_RESET_ZOOM = 0x1510, IDM_ACTUAL = 0x1520, IDM_FULLSCREEN = 0x1530, IDM_HELP = 0x1540;
constexpr UINT IDM_ROTATE_CW = 0x1550, IDM_ROTATE_CCW = 0x1560, IDM_FLIP_H = 0x1570, IDM_FLIP_V = 0x1580;
constexpr UINT IDM_OPEN = 0x1590, IDM_RELOAD = 0x15A0, IDM_SAVE = 0x15B0, IDM_SAVE_AS = 0x15C0;
constexpr UINT IDM_COLORMAP = 0x15D0;  // + 16 * ColorMap
constexpr UINT IDM_COLOR_BAR = 0x1600;

// Keys that are not in a menu: the [Instance] section of deneb_keys.ini. Ids above the window-menu ones.
enum : uint32_t {
    IDC_NEXT = 0x2001, IDC_PREV, IDC_FIRST, IDC_LAST, IDC_SCROLL_UP, IDC_SCROLL_DOWN, IDC_ZOOM_IN, IDC_ZOOM_OUT,
    IDC_ZOOM_200, IDC_ZOOM_400, IDC_ZOOM_800, IDC_ZOOM_1600, IDC_ZOOM_3200, IDC_ZOOM_6400, IDC_ZOOM_12800,  // consecutive
    IDC_CH_COMPOSITE, IDC_CH_RED, IDC_CH_GREEN, IDC_CH_BLUE, IDC_CH_ALPHA,  // consecutive
    IDC_LEVELS, IDC_PAUSE, IDC_FRAME_NEXT, IDC_FRAME_PREV, IDC_COPY, IDC_COPY_PATH, IDC_CROP, IDC_UNDO, IDC_REDO,
    IDC_CLEAR_ADJUST, IDC_CLOSE, IDC_SELECT_ALL, IDC_DELETE, IDC_CANCEL,
    IDC_FRAME_FIRST, IDC_FRAME_LAST, IDC_PAGE_NEXT, IDC_PAGE_PREV, IDC_AUTO_COLOR, IDC_OPEN_EXTERNAL,
};
struct InstanceKey { uint32_t id; const wchar_t* name; const wchar_t* keys; };
const InstanceKey kInstanceKeys[] = {
    {IDC_NEXT, L"Next image", L"PageDown, Right, Space"}, {IDC_PREV, L"Previous image", L"PageUp, Left, Backspace"},
    {IDC_FIRST, L"First image", L"Home"}, {IDC_LAST, L"Last image", L"End"},
    {IDC_SCROLL_UP, L"Scroll up", L"Up"}, {IDC_SCROLL_DOWN, L"Scroll down", L"Down"},
    {IDC_ZOOM_IN, L"Zoom in", L"Plus, NumpadPlus"}, {IDC_ZOOM_OUT, L"Zoom out", L"Minus, NumpadMinus"},
    {IDC_ZOOM_200, L"Zoom 200%", L"2"}, {IDC_ZOOM_400, L"Zoom 400%", L"3"}, {IDC_ZOOM_800, L"Zoom 800%", L"4"},
    {IDC_ZOOM_1600, L"Zoom 1600%", L"5"}, {IDC_ZOOM_3200, L"Zoom 3200%", L"6"}, {IDC_ZOOM_6400, L"Zoom 6400%", L"7"},
    {IDC_ZOOM_12800, L"Zoom 12800%", L"8"},
    {IDC_CH_COMPOSITE, L"Channel composite", L"^0"}, {IDC_CH_RED, L"Channel red", L"^1"},
    {IDC_CH_GREEN, L"Channel green", L"^2"}, {IDC_CH_BLUE, L"Channel blue", L"^3"}, {IDC_CH_ALPHA, L"Channel alpha", L"^4"},
    {IDC_LEVELS, L"Levels", L"L"}, {IDC_PAUSE, L"Pause animation", L"P"},
    // Frames of an animation, or pages of a multi-page file. New keys are items of their own: an item already in a
    // user's deneb_keys.ini keeps the keys written there, so a key added to its defaults would never reach them.
    {IDC_FRAME_NEXT, L"Next frame", L"Period"}, {IDC_FRAME_PREV, L"Previous frame", L"Comma"},
    {IDC_PAGE_NEXT, L"Next page", L"^PageDown"}, {IDC_PAGE_PREV, L"Previous page", L"^PageUp"},
    {IDC_FRAME_FIRST, L"First frame", L"^Home"}, {IDC_FRAME_LAST, L"Last frame", L"^End"},
    {IDC_COPY, L"Copy", L"^C"}, {IDC_COPY_PATH, L"Copy path", L"^+C"},
    {IDC_CROP, L"Crop to selection", L"^X"}, {IDC_UNDO, L"Undo", L"^Z"}, {IDC_REDO, L"Redo", L"^Y"},
    {IDC_CLEAR_ADJUST, L"Clear adjustments", L"^R"}, {IDC_AUTO_COLOR, L"Auto colour", L"T"},
    {IDC_OPEN_EXTERNAL, L"Open in external editor", L"Q"},
    {IDC_CLOSE, L"Close window", L"^W"}, {IDC_SELECT_ALL, L"Select all", L"^A"},
    {IDC_DELETE, L"Delete file", L"Delete"},
    {IDC_CANCEL, L"Cancel: clear selection, leave full screen, quit", L"Esc"},
};
constexpr uint32_t kFilterCount = 5, kBackgroundCount = 4;
// Wheel zoom per notch (Config > Wheel zoom; Deneb.ini wheel-zoom = levels or a factor). 0 = the zoom levels.
constexpr double kWheelSteps[] = {2.0, 0, 1.25, 1.1};
const wchar_t* const kWheelLabels[] = {L"Coarse: \u00D72 per notch", L"Levels: 100, 150, 200, 300% \u2026 (default)",
                                       L"Smooth: \u00D71.25 per notch", L"Fine: \u00D71.1 per notch"};
constexpr uint32_t kWheelCount = uint32_t(std::size(kWheelSteps));

const double kLadder[] = {1.0 / 64, 1.0 / 48, 1.0 / 32, 1.0 / 24, 1.0 / 16, 1.0 / 12, 1.0 / 8, 1.0 / 6, 1.0 / 4, 1.0 / 3, 1.0 / 2,
                          2.0 / 3, 1, 1.5, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256};
constexpr double kMinZoom = 1.0 / 256, kMaxZoom = 256;
// Wheel deltas that are not whole notches (120) come from precision touchpads (two-finger scroll; a pinch arrives
// as Ctrl+wheel) and high-resolution wheels: they zoom continuously, in proportion to the delta.
constexpr double kFineLog2PerDelta = 1.0 / 240;                   // plain: x sqrt(2) per 120, the ladder's mean step
const double kFineCtrlLog2PerDelta = std::log2(1.1) / WHEEL_DELTA;  // Ctrl: x1.1 per 120, as a Ctrl notch
constexpr double kFineGestureMs = 200;  // a whole notch this soon after a fine delta belongs to the same gesture
constexpr double kFineDetent = 40;      // wheel units held at exactly 100% when a fine zoom passes it

struct DirResult {
    std::wstring forPath;
    std::vector<std::wstring> files;
    uint32_t seq = 0;
};

const wchar_t* kHelp =
    L"Deneb  -  keyboard & mouse\n"
    L"\n"
    L"PageDown / Right / Space     next image (prefetched)\n"
    L"PageUp / Left / Backspace    previous image\n"
    L"Home / End                   first / last image\n"
    L"Wheel                        zoom at cursor (step: Alt+Space > Config)\n"
    L"Ctrl+Wheel                   fine zoom      Shift+Wheel  next/prev\n"
    L"Middle click                 100% / back to fit\n"
    L"Left drag                    pan\n"
    L"Right drag / Shift+drag      select ROI     Ctrl+A  select all\n"
    L"F / 0                        fit to window / reset zoom (as opened)\n"
    L"1 .. 8                       100% 200% 400% ... 12800%\n"
    L"+ / -                        zoom in / out\n"
    L"R / Shift+R                  rotate clockwise / counter-clockwise\n"
    L"M / Shift+M                  flip horizontal / vertical (Save, Copy: as shown)\n"
    L"Ctrl+0..4                    channel: composite / R / G / B / A (one alone: gray)\n"
    L"L                            levels: full bit depth / auto min-max\n"
    L"Colour bar click / drag      clipping warning: upper half at or above, lower half at\n"
    L"                             or below; drag 1 a pixel; right-click clears\n"
    L"                             (Alt+Space > View > Display colour map)\n"
    L"P                            play / pause: animation, multi-page TIFF\n"
    L". / ,   Ctrl+PgDn / PgUp     next / previous frame or page\n"
    L"Ctrl+Home / Ctrl+End         first / last frame or page\n"
    L"G / V                        pixel grid / pixel values\n"
    L"S                            zoom filter: smooth / nearest neighbour\n"
    L"                             (zoomed in: only with the grid off)\n"
    L"Ctrl+C                       copy ROI or image (bitmap + 16-bit PNG)\n"
    L"Ctrl+X / Ctrl+Z              crop to ROI / undo (crop or adjustment)\n"
    L"Ctrl+S                       save crop, adjustments, rotation over the file (asks)\n"
    L"Ctrl+Shift+S                 save ROI or image as (PNG, TIFF, JPH; JPEG: lossless crop)\n"
    L"B (held) + mouse             brightness up/down, contrast right/left\n"
    L"N (held) + mouse             colour temperature up/down, saturation right/left\n"
    L"                             (of the ROI when one is selected)\n"
    L"C (held) + left drag         curve: add or move a point; right-click removes one\n"
    L"                             (of the ROI when one is selected; a channel shown alone: its own)\n"
    L"T                            auto colour (gray: auto contrast), as curves; of the ROI when selected\n"
    L"Ctrl+Y / Ctrl+R              redo / clear curves, tone and colour adjustments\n"
    L"Ctrl+Shift+C                 copy file path\n"
    L"Ctrl+O / drop file           open        F5  reload      Q  external editor (Deneb.ini)\n"
    L"Delete                       move the file to the Recycle Bin\n"
    L"I / Tab                      info panel / status panel\n"
    L"F11 / Enter / double-click   full screen\n"
    L"Esc                          clear ROI > exit full screen > quit\n"
    L"Alt+Space                    window menu: File, zoom, rotate, colour map, Config, About\n"
    L"F1                           this help";

std::wstring W(const std::string& s) { return Utf8ToWide(s); }

std::wstring FormatSample(const Image& img, double v)
{
    wchar_t buf[64];
    if (img.type == PixelType::F32) swprintf(buf, 64, L"%.5g", v);
    else swprintf(buf, 64, L"%.0f", v);
    return buf;
}

// The view's orientation in words (status bar, toasts, Save's note). 5 and 7 are a quarter turn and a mirror.
const wchar_t* OrientationText(int o)
{
    switch (o) {
    case 2: return L"flipped horizontally";
    case 3: return L"rotated 180°";
    case 4: return L"flipped vertically";
    case 5: return L"rotated 90°, flipped horizontally";
    case 6: return L"rotated 90°";
    case 7: return L"rotated 270°, flipped horizontally";
    case 8: return L"rotated 270°";
    default: return L"as in the file";
    }
}

// The same, short, for the status bar.
const wchar_t* OrientationShort(int o)
{
    static const wchar_t* const kShort[9] = {L"", L"", L"flip H", L"rot 180°", L"flip V", L"rot 90° flip H", L"rot 90°", L"rot 270° flip H", L"rot 270°"};
    return kShort[o >= 1 && o <= 8 ? o : 1];
}

std::wstring TypeText(const Image& img)
{
    std::wstring s = img.srcChannels == 1 ? L"Gray" : img.srcChannels == 2 ? L"Gray+A" : img.srcChannels == 3 ? L"RGB" : L"RGBA";
    if (img.type == PixelType::F32) s += L" float";
    else s += L" " + std::to_wstring(img.bitDepth) + L"-bit";
    return s;
}
}

// ---------------------------------------------------------------------------------------------- startup
int App::Run(const std::wstring& path, const ShotOptions& shot)
{
    shot_ = shot;
    Log("entry at %.1f ms", MsSinceProcessStart());
    // 1) Start decoding before anything else exists.
    loader_.Start(&renderer_, nullptr, WM_APP_LOADED, 3);
    MEMORYSTATUSEX ms{sizeof(ms)};
    if (GlobalMemoryStatusEx(&ms)) loader_.SetBudget(std::clamp<uint64_t>(ms.ullTotalPhys * 2 / 5, uint64_t(1) << 30, uint64_t(12) << 30));
    if (!path.empty()) {
        // CUDA is NOT initialised here: it serialises with D3D11 device creation inside the driver
        // (both load large driver DLLs under the loader lock). It starts right after the first frame.
        currentPath_ = path;
        files_ = {path};
        index_ = 0;
        loader_.Request({path});
    }
    // Preferences before the first frame (the GDI frame already uses them). Automated shots keep the defaults.
    if (shot_.out.empty()) settings_.Load();
    view_.filter = settings_.filter;
    view_.grid = settings_.grid;
    view_.values = settings_.values;
    showInfo_ = settings_.info;
    showStatus_ = settings_.statusPanel;
    background_ = settings_.background;
    if (!shot_.background.empty()) ParseBackground(shot_.background, background_);
    wheelStep_ = settings_.wheelStep;
    if (!shot_.gpuCodec.empty()) settings_.gpuDecode = shot_.gpuCodec != L"off" && shot_.gpuCodec != L"0";
    loader_.SetGpuDecode(settings_.gpuDecode);  // CUDA is not up yet: every decode so far is on the CPU anyway
    // Before any upload: those wait for the device, which is made after this.
    renderer_.SetStreamBudget(uint64_t(shot_.vramBudgetMB ? shot_.vramBudgetMB : settings_.vramBudgetMB) << 20);
    if (settings_.maxThreads) SetMaxThreads(settings_.maxThreads);  // the default (all but one) is already in force
    if (!shot_.filter.empty()) ParseFilter(shot_.filter, view_.filter);
    if (!shot_.grid.empty()) view_.grid = shot_.grid != L"off" && shot_.grid != L"0";
    if (!shot_.statusPanel.empty()) showStatus_ = shot_.statusPanel != L"off" && shot_.statusPanel != L"0";
    if (view_.filter != ZoomFilter::Nearest) lastSmooth_ = view_.filter;
    // 2) Window (hidden) and, in parallel, the Direct3D device on a background thread: NVIDIA driver
    //    start-up can take hundreds of ms, so the first frame is drawn with GDI and never waits for it.
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);
    hwnd_ = CreateWindowExW(WS_EX_ACCEPTFILES, kClassName, L"Deneb", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1280, 800,
        nullptr, nullptr, inst, this);
    if (!hwnd_) return 1;
    Log("window created at %.1f ms", MsSinceProcessStart());
    loader_.SetNotifyWindow(hwnd_);
    clock_.Init(hwnd_, WM_APP_ANIM_TICK);  // no timer or thread until an animation plays
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));

    // 3) Size the window to the first image (bounded wait), show it with the image already drawn (GDI).
    EntryPtr first = path.empty() ? nullptr : loader_.WaitFor(path, 1500, true);
    const Image* firstImg = first ? (first->image ? first->image.get() : first->preview.get()) : nullptr;
    Log("first image ready at %.1f ms", MsSinceProcessStart());
    PlaceInitialWindow(firstImg);
    if (!shot_.out.empty()) {
        RECT r{0, 0, shot_.width, shot_.height};
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_ACCEPTFILES, GetDpiForWindow(hwnd_));
        SetWindowPos(hwnd_, nullptr, 40, 40, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (first) ShowEntry(first, !first->done);
    UpdateTitle();
    Log("window placed at %.1f ms", MsSinceProcessStart());
    // No open animation: DWM would otherwise fade the window in over ~150 ms although the image is
    // already drawn. Transitions come back with the GPU display, so minimize/maximize still animate.
    BOOL noTransitions = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
    // Show without activation first: the first WM_ACTIVATE initialises IME/text services (~100+ ms),
    // so the image is painted before that cost is paid.
    g_traceMessages = LogEnabled();
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    g_traceMessages = false;
    UpdateWindow(hwnd_);
    GdiFlush();
    firstPaintMs_ = MsSinceProcessStart();
    Log("first paint at %.1f ms (%s)", firstPaintMs_, swapReady_ ? "GPU" : "GDI");
    if (shot_.out.empty() && !shot_.noActivate) {  // automated shots and --no-activate never take the keyboard focus (keys typed elsewhere would land here)
        SetForegroundWindow(hwnd_);
        SetActiveWindow(hwnd_);
    }
    Log("window activated at %.1f ms", MsSinceProcessStart());
    BuildWindowMenu();
    // Direct3D only after the first frame: the driver start-up holds the loader lock for hundreds of ms
    // and would stall ShowWindow (theme/IME DLL loads) if it ran concurrently.
    std::thread([this] {
        std::string err;
        const bool ok = renderer_.CreateDevice(err);
        Log("device %s at %.1f ms (%s)", ok ? "ready" : "FAILED", MsSinceProcessStart(), ok ? renderer_.AdapterName().c_str() : err.c_str());
        if (!ok) deviceError_ = err;
        loader_.SetDeviceReady();
        PostMessageW(hwnd_, WM_APP_DEVICE, ok ? 1 : 0, 0);
    }).detach();
    if (!path.empty()) StartDirScan(path);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    // Instant exit: no teardown of caches, threads, CUDA.
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

void App::OnDeviceReady(bool ok)
{
    BOOL noTransitions = FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
    // Animations start only now, never before the first frame is up: frame 1 is on screen meanwhile.
    displayReady_ = true;
    const bool animated = shown_ && !shownIsPreview_ && shown_->image && image_ == shown_->image && image_->animated;
    if (!ok) {
        Toast(L"Direct3D unavailable - software display (" + W(deviceError_) + L")", 4000);
        if (animated) StartAnimation();
        return;
    }
    // The swap chain gets a window of its own (see surface_). Nothing is drawn in it until the first frame is
    // presented: the GDI frame of the frame window shows through meanwhile.
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = SurfaceProc;
    wc.hInstance = inst;
    wc.lpszClassName = kSurfaceClassName;
    RegisterClassExW(&wc);
    surfaceW_ = std::max(1, clientW_);
    surfaceH_ = std::max(1, clientH_);
    surface_ = CreateWindowExW(WS_EX_NOPARENTNOTIFY, kSurfaceClassName, nullptr, WS_CHILD | WS_VISIBLE | WS_DISABLED, 0, 0, surfaceW_,
        surfaceH_, hwnd_, nullptr, inst, nullptr);
    std::string err;
    if (!surface_ || !renderer_.AttachWindow(surface_, err)) {
        if (surface_) DestroyWindow(surface_);
        else err = Format("window creation failed (%lu)", GetLastError());
        surface_ = nullptr;
        Toast(L"Swap chain failed - software display (" + W(err) + L")", 4000);
        if (animated) StartAnimation();
        return;
    }
    swapReady_ = true;
    if (shot_.hdrPeak > 0) renderer_.ForceHdrDisplay(shot_.hdrPeak, shot_.hdrWhite);
    hud_.Init(renderer_, DpiScale());
    Render();
    Log("GPU display active at %.1f ms", MsSinceProcessStart());
    // CUDA only now: it would otherwise contend with the D3D driver start-up.
    WarmUpJpeg2000();
    if (animated) StartAnimation();
}

// A new window size and the frame drawn for it reach the screen separately: Windows shows whichever it has when it
// composes, so for a moment it can show a frame that was drawn for the other size. That frame is never scaled (the
// swap chain is not stretched), only cut off by the window, so what counts is that the window is never the larger of
// the two: the part beyond the frame would be empty.
//  - growing: the frame of the new size is presented here, before Windows applies the size (the window cuts it off
//    until then);
//  - shrinking: the frame of the old size stays until the size is applied (the smaller window cuts it off), and the
//    new one follows in WM_SIZE.
void App::PresizeClient(int w, int h)
{
    if (w <= 0 || h <= 0 || (w == clientW_ && h == clientH_) || !IsWindowVisible(hwnd_)) return;
    if (w >= clientW_ && h >= clientH_) {
        ResizeClient(w, h);
        presized_ = true;
    } else {
        // Wider but lower, or the reverse: the surface at least covers what is coming (beyond the old frame it shows
        // the background colour, never what GDI left in the frame window).
        SizeSurface(std::max(w, surfaceW_), std::max(h, surfaceH_));
    }
}

void App::ResizeClient(int w, int h)
{
    clientW_ = w;
    clientH_ = h;
    if (swapReady_) renderer_.Resize(UINT(std::max(1, w)), UINT(std::max(1, h)));
    if (autoFit_) AutoFit(false);
    else ClampView();
    if (swapReady_ && IsWindowVisible(hwnd_)) {
        // Drawn here and now: the WM_PAINT of the resize would only present the same frame again (and wait for the
        // display to take this one first). Render asks for another frame itself when it wants one.
        ValidateRect(hwnd_, nullptr);
        Render();
        SizeSurface(w, h);  // after the frame: the surface never shows a frame of another size scaled or with a gap
    } else {
        SizeSurface(w, h);
        Invalidate();
    }
}

void App::SizeSurface(int w, int h)
{
    w = std::max(1, w);
    h = std::max(1, h);
    if (!surface_ || (w == surfaceW_ && h == surfaceH_)) return;
    surfaceW_ = w;
    surfaceH_ = h;
    // No redraw: neither window draws with GDI once the swap chain is up.
    SetWindowPos(surface_, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS | SWP_NOREDRAW | SWP_NOSENDCHANGING);
}

void App::WarmUpJpeg2000()
{
    if (!settings_.gpuDecode) return;  // GPU decode off: CUDA never starts (no context, no GPU memory)
    if (!currentPath_.empty() && IsJpeg2000Name(currentPath_)) { nvj2k::StartInit(); return; }
    for (const auto& f : files_)
        if (IsJpeg2000Name(f)) { nvj2k::StartInit(); return; }
}

void App::GdiPaint()
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd_, &ps);
    const int w = clientW_, h = clientH_;
    if (w > 0 && h > 0) {
        const uint32_t bg = BackgroundColor(background_);
        if (image_) RenderViewBGRA(*GdiImage(), view_, w, h, bg, gdiBuffer_);
        else gdiBuffer_.assign(size_t(w) * h, bg);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        SetDIBitsToDevice(dc, 0, 0, UINT(w), UINT(h), 0, 0, 0, UINT(h), gdiBuffer_.data(), &bi, DIB_RGB_COLORS);
        std::wstring msg;
        if (shown_ && shown_->path == CurrentSource() && shown_->done && !shown_->image)
            msg = L"Cannot open " + FileNameOf(currentPath_) + L"\n" + W(shown_->error);
        else if (!image_ && !currentPath_.empty()) msg = L"Loading " + FileNameOf(currentPath_) + L"\u2026";
        if (!msg.empty()) GdiMessage(dc, msg, msg.rfind(L"Cannot open", 0) == 0, w, h, bg);
    }
    EndPaint(hwnd_, &ps);
}

// Hud::CenterMessage in GDI, for the frames before Direct3D is up: the same face, size, box and colours, so the
// switch to the Direct3D frame changes nothing in the text. The font is made only when a message is drawn.
void App::GdiMessage(HDC dc, const std::wstring& msg, bool error, int w, int h, uint32_t bg)
{
    const float s = DpiScale();
    if (!gdiFont_ || gdiFontScale_ != s) {
        if (gdiFont_) DeleteObject(gdiFont_);
        gdiFont_ = CreateFontW(-int(std::lround(18.0f * s)), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI Semilight");
        gdiFontScale_ = s;
    }
    HGDIOBJ oldFont = SelectObject(dc, gdiFont_);
    RECT t{0, 0, w, h};
    DrawTextW(dc, msg.c_str(), int(msg.size()), &t, DT_CALCRECT | DT_CENTER | DT_NOPREFIX);
    const int tw = t.right - t.left, th = t.bottom - t.top;
    RECT text{(w - tw) / 2, (h - th) / 2, (w - tw) / 2 + tw, (h - th) / 2 + th};
    // The box: RGB(0.04, 0.045, 0.055) at 85 % over the background, corners of 8 DIP.
    const int pad = int(std::lround(14.0f * s)), round = int(std::lround(16.0f * s));
    auto over = [&](float box, uint32_t shift) { return BYTE(std::lround(box * 255.0f * 0.85f + float((bg >> shift) & 0xFF) * 0.15f)); };
    HBRUSH brush = CreateSolidBrush(RGB(over(0.04f, 16), over(0.045f, 8), over(0.055f, 0)));
    HGDIOBJ oldBrush = SelectObject(dc, brush), oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, text.left - pad, text.top - pad, text.right + pad + 1, text.bottom + pad + 1, round, round);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(brush);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, error ? RGB(255, 140, 128) : RGB(235, 240, 247));
    DrawTextW(dc, msg.c_str(), int(msg.size()), &text, DT_CENTER | DT_NOPREFIX);
    SelectObject(dc, oldFont);
}

float App::DpiScale() const { return hwnd_ ? float(GetDpiForWindow(hwnd_)) / 96.0f : 1.0f; }

void App::PlaceInitialWindow(const Image* img)
{
    POINT cursor;
    GetCursorPos(&cursor);
    HMONITOR mon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    const RECT wa = mi.rcWork;
    const int waW = wa.right - wa.left, waH = wa.bottom - wa.top;
    int cw = int(waW * 0.6), ch = int(waH * 0.6);
    if (img) {
        const double fit = std::min({1.0, waW * 0.9 / img->FullWidth(), waH * 0.9 / img->FullHeight()});
        cw = std::max(int(std::ceil(img->FullWidth() * fit)), 520);
        ch = std::max(int(std::ceil(img->FullHeight() * fit)), 360);
    }
    const UINT dpi = GetDpiForWindow(hwnd_);
    RECT r{0, 0, cw, ch};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_ACCEPTFILES, dpi);
    const int ww = std::min<int>(r.right - r.left, waW), wh = std::min<int>(r.bottom - r.top, waH);
    SetWindowPos(hwnd_, nullptr, wa.left + (waW - ww) / 2, wa.top + (waH - wh) / 2, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
}

void App::OpenPath(const std::wstring& path)
{
    wchar_t full[MAX_PATH * 4];
    DWORD n = GetFullPathNameW(path.c_str(), DWORD(std::size(full)), full, nullptr);
    const std::wstring p = n ? std::wstring(full, n) : path;
    if (swapReady_ && settings_.gpuDecode && IsJpeg2000Name(p)) nvj2k::StartInit();
    StopAnimation();
    ResetPages();
    files_ = {p};
    index_ = 0;
    navDir_ = 1;
    currentPath_ = p;
    autoFit_ = true;
    original_.reset();
    loader_.Request({p});
    if (EntryPtr e = loader_.Get(p)) ShowEntry(e);
    else { shown_.reset(); image_.reset(); gpu_.reset(); }
    StartDirScan(p);
    UpdateTitle();
    Invalidate();
}

void App::StartDirScan(const std::wstring& path)
{
    HWND hwnd = hwnd_;
    const uint32_t seq = ++scanSeq_;
    std::thread([hwnd, path, seq] {
        auto* r = new DirResult{path, ListImages(DirectoryOf(path)), seq};
        if (!PostMessageW(hwnd, WM_APP_DIRLIST, 0, reinterpret_cast<LPARAM>(r))) delete r;
    }).detach();
}

// ---------------------------------------------------------------------------------------------- navigation
void App::OnLoaded()
{
    if (currentPath_.empty()) return;
    EntryPtr e = loader_.GetShowable(CurrentSource());
    if (e && e->done) {
        if (e != shown_ || shownIsPreview_) {
            if (navStartMs_ > 0) Log("  [%d] shown %.0f ms after the key (decode miss)", index_ + 1, NowMs() - navStartMs_);
            ShowEntry(e);
            RequestAround();
        }
    } else if (e && e->preview && (e != shown_ || !shownIsPreview_)) {
        // Show the preview unless the user is zoomed in on a same-size image (it would look blocky).
        const bool sameSize = image_ && image_->FullWidth() == e->preview->FullWidth() && image_->FullHeight() == e->preview->FullHeight();
        if (!image_ || autoFit_ || !sameSize || view_.zoom * e->preview->scale <= 1.5) ShowEntry(e, true);
    }
    Invalidate();
}

void App::ShowEntry(const EntryPtr& e, bool preview)
{
    StopAnimation();
    const ImagePtr prev = image_;
    shown_ = e;
    shownIsPreview_ = preview;
    original_.reset();
    originalGpu_.reset();
    cropX_ = cropY_ = 0;
    cropWasLast_ = false;
    const bool savedOverThis = !savedOver_.empty() && !_wcsicmp(e->path.c_str(), savedOver_.c_str());
    if (!preview && savedOverThis) {
        // Just saved over itself with its brightness / contrast, or turned: that is in the file, this image has it.
        adjusts_.erase(ToLower(savedOver_));
        orients_.erase(ToLower(savedOver_));
        savedOver_.clear();
    }
    const ImagePtr img = preview ? e->preview : e->image;
    const GpuImagePtr gpu = preview ? e->previewGpu : e->gpu;  // may still be uploading: Render() asks for it
    const int prevOrient = view_.orientation;
    view_.orientation = savedOverThis ? 1 : OrientationOf(e->path);
    if (view_.orientation != 1 && !preview) Log("  shown %s (as last time)", WideToUtf8(OrientationText(view_.orientation)).c_str());
    if (img) {
        image_ = img;
        gpu_ = gpu;
        const bool sameSize = prev && prev->FullWidth() == image_->FullWidth() && prev->FullHeight() == image_->FullHeight();
        // The view stays for an image that is shown the same size (the selection, in pixels of the file, for one
        // that is the same size).
        const bool sameShown = prev && (OrientationSwaps(prevOrient) ? prev->FullHeight() : prev->FullWidth()) == DisplayWidth() &&
                               (OrientationSwaps(prevOrient) ? prev->FullWidth() : prev->FullHeight()) == DisplayHeight();
        if (!sameSize) {
            hasRoi_ = false;
            if (view_.channelMode > image_->srcChannels && !(view_.channelMode == 4 && (image_->srcChannels == 2 || image_->srcChannels == 4)))
                view_.channelMode = 0;
        }
        if (autoFit_ || !sameShown) AutoFit(false);
        ClampView();
        ResetLevels();
    } else {
        image_.reset();
        gpu_.reset();
    }
    animIndex_ = 0;
    animPaused_ = false;
    if (!preview && img && img->animated && displayReady_) StartAnimation();
    if (!preview && img) pageCount_ = img->pageCount;  // a page that cannot be read keeps the count (the others can)
    if (pagePlaying_) SetTimer(hwnd_, TIMER_PAGE, kPageMs, nullptr);  // the next page once this one has been up a while
    UpdateTitle();
}

void App::Navigate(int target)
{
    if (files_.empty()) return;
    const int n = int(files_.size());
    if (target < 0 || target >= n) {
        Toast(target < 0 ? L"First image" : L"Last image", 900);
        return;
    }
    if (target == index_ && shown_) return;
    StopAnimation();
    ResetPages();
    navDir_ = target >= index_ ? 1 : -1;
    index_ = target;
    currentPath_ = files_[size_t(index_)];
    EntryPtr cached = loader_.Get(currentPath_);
    Log("navigate -> [%d] %s (%s)", index_ + 1, WideToUtf8(FileNameOf(currentPath_)).c_str(), cached ? "cached, shown instantly" : "not ready, decoding");
    navStartMs_ = NowMs();
    if (cached) ShowEntry(cached);
    else if (EntryPtr pe = loader_.GetShowable(currentPath_)) ShowEntry(pe, true);
    RequestAround();
    UpdateTitle();
    Invalidate();
}

void App::RequestAround()
{
    if (files_.empty() || index_ < 0) return;
    std::vector<std::wstring> want{CurrentSource()};
    if (MultiPage()) {
        // The next two pages the way they are going (round to the first while they play) and the one before.
        const int pages = int(pageCount_);
        const auto page = [&](int p) {
            if (pagePlaying_) p = (p % pages + pages) % pages;
            if (p >= 0 && p < pages && p != int(page_)) want.push_back(PageSource(currentPath_, uint32_t(p)));
        };
        page(int(page_) + pageDir_);
        page(int(page_) + 2 * pageDir_);
        page(int(page_) - pageDir_);
    }
    const int n = int(files_.size());
    for (int k = 1; k <= 3; ++k) {
        int i = index_ + navDir_ * k;
        if (i >= 0 && i < n) want.push_back(files_[size_t(i)]);
    }
    int back = index_ - navDir_;
    if (back >= 0 && back < n) want.push_back(files_[size_t(back)]);
    loader_.Request(want);
}

void App::UpdateTitle()
{
    std::wstring t;
    if (!currentPath_.empty()) {
        t = FileNameOf(currentPath_);
        if (MultiPage()) t += L" (page " + std::to_wstring(page_ + 1) + L"/" + std::to_wstring(pageCount_) + L")";
        if (original_) t += L" (cropped)";
        if (files_.size() > 1) t += L"  [" + std::to_wstring(index_ + 1) + L"/" + std::to_wstring(files_.size()) + L"]";
        t += L" - ";
    }
    t += L"Deneb";
    SetWindowTextW(hwnd_, t.c_str());
}

// ---------------------------------------------------------------------------------------------- animation
// Frame 1 is the cached still (decoded and prefetched like any image). Playback starts once the display is up:
// a Player decodes the following frames on its own thread, FrameClock posts WM_APP_ANIM_TICK when the next one
// is due, and each frame is uploaded into animGpu_. Every message carries animToken_, so nothing from a stopped
// playback (a late tick, a frame posted while navigating away) is ever acted on.
void App::StartAnimation()
{
    StopAnimation();
    if (!shown_ || shownIsPreview_ || !shown_->image || !shown_->image->animated || original_ || !shot_.out.empty()) return;
    ++animToken_;
    animIndex_ = 0;
    animDueMs_ = -1;
    animDelay_ = 0;
    animWaiting_ = animStep_ = false;
    animShownMs_ = NowMs();
    player_.Start(ShownFile(), *shown_->image, hwnd_, WM_APP_ANIM_FRAME, animToken_);
}

void App::StopAnimation()
{
    if (!player_.Active()) return;
    player_.Stop();  // never waits for the decoder
    clock_.Cancel();
    ++animToken_;
    animGpu_.reset();  // gpu_ keeps it while the last frame stays on screen
    animDueMs_ = -1;
    animWaiting_ = animStep_ = false;
}

void App::OnAnimTick(WPARAM token)
{
    if (token != animToken_ || !player_.Active() || animPaused_ || animDueMs_ < 0) return;
    if (NowMs() < animDueMs_ - 1.0) {  // a tick from an earlier Arm: wait for the current one
        clock_.Arm(animDueMs_, animToken_);
        return;
    }
    AdvanceFrame();
}

void App::OnAnimNotify(WPARAM token)
{
    if (token != animToken_ || !player_.Active()) return;
    double first = 0;
    if (animDueMs_ < 0 && player_.FirstDelay(first)) {
        animDelay_ = first;
        animDueMs_ = animShownMs_ + first;
        if (!animPaused_) clock_.Arm(animDueMs_, animToken_);
    }
    if (animStep_) {
        AnimFrame f;
        if (player_.Pop(f)) {
            animStep_ = false;
            Log("anim step -> frame %u", f.index + 1);
            ShowAnimFrame(f);
        } else {
            player_.WantNotify();
        }
    } else if (animWaiting_ && !animPaused_) {
        animWaiting_ = false;
        AdvanceFrame();
    }
}

void App::AdvanceFrame()
{
    if (original_) return;  // cropped: stays on the cropped frame
    const double now = NowMs();
    if (IsIconic(hwnd_)) {  // minimized: the decoder idles on its full queue
        animDueMs_ = now + 250;
        clock_.Arm(animDueMs_, animToken_);
        return;
    }
    AnimFrame f;
    if (!player_.Pop(f)) {
        animWaiting_ = true;  // shown as soon as the decoder delivers it
        player_.WantNotify();
        return;
    }
    // More than a whole frame late (frames faster than the display can show them): skip to keep the speed.
    double due = animDueMs_ >= 0 ? animDueMs_ : now;
    AnimFrame g;
    while (now - due > f.delayMs && player_.Pop(g)) {
        due += f.delayMs;
        player_.Recycle(std::move(f.image));
        f = std::move(g);
    }
    const uint32_t index = f.index;
    ShowAnimFrame(f);
    if (LogEnabled()) Log("anim frame %u: %.1f ms after due, shown in %.1f ms", index + 1, now - due, NowMs() - now);
    animDueMs_ = (now - due > 40 ? NowMs() : due) + animDelay_;
    clock_.Arm(animDueMs_, animToken_);
}

void App::ShowAnimFrame(AnimFrame& f)
{
    if (!f.image) return;
    if (swapReady_) {
        if (!animGpu_ || !renderer_.UpdateImage(*animGpu_, *f.image)) {
            std::string err;
            animGpu_ = renderer_.Upload(*f.image, err, true);
            if (!animGpu_) {
                Log("animation: upload failed: %s", err.c_str());
                StopAnimation();
                return;
            }
        }
        gpu_ = animGpu_;
    } else {
        gpu_.reset();  // software display paints image_
    }
    ImagePtr prev = std::move(image_);
    image_ = std::move(f.image);
    animIndex_ = f.index;
    animDelay_ = f.delayMs;
    animShownMs_ = NowMs();
    if (!prev || prev->width != image_->width || prev->height != image_->height) {
        hasRoi_ = false;
        if (autoFit_) AutoFit(false);
        ClampView();
    }
    if (prev && !(shown_ && prev == shown_->image)) player_.Recycle(std::move(prev));
    if (swapReady_) Render();
    else Invalidate();
}

void App::ToggleAnimPause()
{
    if (!player_.Active()) return;
    if (original_) {
        Toast(L"Undo the crop (Ctrl+Z) to play", 1200);
        return;
    }
    animPaused_ = !animPaused_;
    if (animPaused_) {
        clock_.Cancel();
        animWaiting_ = false;
    } else {
        // Not timed yet when frame 1's delay never arrived (a step back right after playback started): play on
        // from the frame on screen.
        double first = 0;
        animDueMs_ = NowMs() + (animDueMs_ >= 0 || !player_.FirstDelay(first) ? animDelay_ : first);
        clock_.Arm(animDueMs_, animToken_);
    }
    Toast(animPaused_ ? L"Animation paused" : L"Animation playing", 800);
}

void App::StepFrame(int dir)
{
    if (!player_.Active() || original_) return;
    if (!animPaused_) {
        animPaused_ = true;
        clock_.Cancel();
        animWaiting_ = false;
    }
    if (dir > 0) {
        AnimFrame f;
        if (player_.Pop(f)) {
            ShowAnimFrame(f);
        } else {
            animStep_ = true;
            player_.WantNotify();
        }
    } else {
        // No random access: the player decodes again from the first frame up to the target.
        const uint32_t count = player_.FrameCount();
        if (animIndex_ == 0 && !count) return;  // where the last frame is is not known yet
        player_.Seek(animIndex_ > 0 ? animIndex_ - 1 : count - 1);
        animStep_ = true;
    }
    Invalidate();
}

std::wstring App::AnimText() const
{
    if (!image_ || !image_->animated || image_->IsPreview()) return {};
    if (player_.Active() && player_.Ended()) return {};  // a single frame after all, or it cannot be played
    uint32_t count = player_.Active() ? player_.FrameCount() : 0;
    if (!count && shown_ && shown_->image) count = shown_->image->frameCount;
    std::wstring s = L"   frame " + std::to_wstring(animIndex_ + 1);
    if (count) s += L"/" + std::to_wstring(count);
    if (animPaused_) s += L" (paused)";
    return s;
}

// First / last frame of an animation, paused there. Where the last one is is known once the decoder has counted
// the frames (from the header, or at the end of the first loop).
void App::SeekFrame(bool last)
{
    if (!player_.Active() || original_) return;
    const uint32_t count = player_.FrameCount();
    if (last && !count) {
        Toast(L"Last frame not known yet", 900);
        return;
    }
    if (!animPaused_) {
        animPaused_ = true;
        clock_.Cancel();
        animWaiting_ = false;
    }
    const uint32_t target = last ? count - 1 : 0;
    if (target != animIndex_) {
        player_.Seek(target);
        animStep_ = true;
    }
    Invalidate();
}

// ---------------------------------------------------------------------------------------------- pages
// A multi-page file opens on its first page, exactly as a single-page one. Once a page is decoded its count is
// known, and every other page is a source of its own ("path|N") the loader decodes, prefetches and caches like a
// file: the way the pages are going is decoded ahead, so stepping through a stack is as fast as through a folder.
void App::ResetPages()
{
    SetPagePlay(false);
    page_ = 0;
    pageCount_ = 0;
    pageDir_ = 1;
}

void App::ShowPage(uint32_t page, int dir)
{
    if (!MultiPage() || page >= pageCount_ || page == page_ || currentPath_.empty()) return;
    pageDir_ = dir ? dir : page > page_ ? 1 : -1;
    page_ = page;
    EntryPtr cached = loader_.Get(CurrentSource());
    Log("page -> %u/%u of %s (%s)", page_ + 1, pageCount_, WideToUtf8(FileNameOf(currentPath_)).c_str(),
        cached ? "cached, shown instantly" : "not ready, decoding");
    if (cached) ShowEntry(cached);  // else the page on screen stays until it comes
    RequestAround();
    UpdateTitle();
    Invalidate();
}

void App::SetPagePlay(bool on)
{
    pagePlaying_ = on && MultiPage();
    if (pagePlaying_) {
        SetTimer(hwnd_, TIMER_PAGE, kPageMs, nullptr);
        RequestAround();  // the first page after the last
    } else if (hwnd_) {
        KillTimer(hwnd_, TIMER_PAGE);
    }
}

// The page on screen has been up for kPageMs: the next one. A page still decoding holds the playback (OnLoaded shows
// it and arms the timer again), so no page is skipped.
void App::OnPageTick()
{
    KillTimer(hwnd_, TIMER_PAGE);
    if (!pagePlaying_ || !MultiPage() || original_) return;
    if (!shown_ || shown_->path != CurrentSource() || IsIconic(hwnd_)) {
        if (IsIconic(hwnd_)) SetTimer(hwnd_, TIMER_PAGE, 250, nullptr);
        return;
    }
    ShowPage((page_ + 1) % pageCount_, 1);
}

std::wstring App::PageText() const
{
    if (!MultiPage()) return {};
    return L"   page " + std::to_wstring(page_ + 1) + L"/" + std::to_wstring(pageCount_) + (pagePlaying_ ? L" (playing)" : L"");
}

void App::StepPageOrFrame(int dir)
{
    if (player_.Active()) {
        StepFrame(dir);
        return;
    }
    if (!MultiPage()) return;
    SetPagePlay(false);
    const int target = int(page_) + dir;
    if (target < 0 || target >= int(pageCount_)) Toast(target < 0 ? L"First page" : L"Last page", 900);
    else ShowPage(uint32_t(target));
}

void App::GoToFirstOrLast(bool last)
{
    if (player_.Active()) {
        SeekFrame(last);
        return;
    }
    if (!MultiPage()) return;
    SetPagePlay(false);
    ShowPage(last ? pageCount_ - 1 : 0);
}

void App::TogglePlay()
{
    if (player_.Active()) {
        ToggleAnimPause();
        return;
    }
    if (!MultiPage()) return;
    if (original_) {
        Toast(L"Undo the crop (Ctrl+Z) to play", 1200);
        return;
    }
    SetPagePlay(!pagePlaying_);
    Toast(pagePlaying_ ? L"Pages playing" : L"Pages paused", 800);
    Invalidate();
}

// ---------------------------------------------------------------------------------------------- view
void App::AutoFit(bool allowUpscale)
{
    if (!image_) return;
    fitUpscale_ = allowUpscale;
    const double vw = clientW_, vh = clientH_, iw = DisplayWidth(), ih = DisplayHeight();
    double z = std::min(vw / iw, vh / ih);
    if (!allowUpscale) z = std::min(z, 1.0);
    view_.zoom = std::clamp(z, kMinZoom, kMaxZoom);
    view_.originX = (vw - iw * view_.zoom) * 0.5;
    view_.originY = (vh - ih * view_.zoom) * 0.5;
    ClampView();
}

void App::ClampView()
{
    if (!image_) return;
    const double vw = clientW_, vh = clientH_;
    const double w = DisplayWidth() * view_.zoom, h = DisplayHeight() * view_.zoom;
    view_.originX = w <= vw ? (vw - w) * 0.5 : std::clamp(view_.originX, vw - w, 0.0);
    view_.originY = h <= vh ? (vh - h) * 0.5 : std::clamp(view_.originY, vh - h, 0.0);
    if (view_.zoom >= 1.0) {  // pixel-aligned cells for crisp nearest-neighbour
        view_.originX = std::round(view_.originX);
        view_.originY = std::round(view_.originY);
    }
}

void App::ZoomAt(double z, double cx, double cy)
{
    if (!image_) return;
    z = std::clamp(z, kMinZoom, kMaxZoom);
    const double ix = (cx - view_.originX) / view_.zoom, iy = (cy - view_.originY) / view_.zoom;
    view_.zoom = z;
    view_.originX = cx - ix * z;
    view_.originY = cy - iy * z;
    autoFit_ = false;
    ClampView();
    Invalidate();
}

void App::ZoomStep(int dir, double cx, double cy)
{
    double z = view_.zoom;
    if (dir > 0) {
        for (double l : kLadder) if (l > z * 1.0001) { z = l; break; }
    } else {
        for (int i = int(std::size(kLadder)) - 1; i >= 0; --i) if (kLadder[i] < z * 0.9999) { z = kLadder[i]; break; }
    }
    ZoomAt(z, cx, cy);
}

POINT App::ZoomAnchor() const
{
    if (mouse_.x >= 0 && mouse_.y >= 0 && mouse_.x < clientW_ && mouse_.y < clientH_) return mouse_;
    return POINT{LONG(clientW_ / 2), LONG(clientH_ / 2)};
}

// Wheel zoom at client point p. Whole notches step the ladder (Ctrl: x1.1), exactly as a mouse wheel always has.
// Fine deltas (touchpad, high-resolution wheel) zoom by 2^(delta * rate). The image point under the cursor is kept
// for the gesture, so the origin rounding at >= 100% cannot make the image creep away from the cursor over dozens
// of small steps.
void App::WheelZoom(int delta, bool ctrl, POINT p)
{
    const double before = view_.zoom, now = NowMs();
    const bool newGesture = now - fineLastMs_ > kFineGestureMs;
    const bool fine = delta % WHEEL_DELTA != 0 || !newGesture;
    if (fine) fineLastMs_ = now;
    const double step = wheelStep_;  // 0: the zoom levels
    if (!fine) {
        for (int n = std::abs(delta) / WHEEL_DELTA, dir = delta > 0 ? 1 : -1; n > 0; --n) {
            if (ctrl) ZoomAt(view_.zoom * (dir > 0 ? 1.1 : 1 / 1.1), p.x, p.y);
            else if (step > 0) {
                // A factor per notch; a step across 100% lands on 100%, as the levels do.
                const double cur = view_.zoom, z = cur * (dir > 0 ? step : 1 / step);
                ZoomAt((cur < 1) != (z < 1) && cur != 1.0 ? 1.0 : z, p.x, p.y);
            } else ZoomStep(dir, p.x, p.y);
        }
    } else if (image_) {
        // Ctrl holds for the rest of the gesture: if a pinch's Ctrl flag goes missing on some messages, the rate
        // still does not alternate between the two.
        fineCtrl_ = (fineCtrl_ && !newGesture) || ctrl;
        // The same total as notches: the levels' mean step (sqrt(2)), or the chosen factor, per 120.
        const double perDelta = fineCtrl_ ? kFineCtrlLog2PerDelta : step > 0 ? std::log2(step) / WHEEL_DELTA : kFineLog2PerDelta;
        // The anchor is kept, per axis, while it is still under the cursor (within the rounding). It is taken anew
        // when something else moved the view: edge clamping or centring, a pan, another image, the cursor.
        const double ix = (p.x - view_.originX) / view_.zoom, iy = (p.y - view_.originY) / view_.zoom;
        if (newGesture || p.x != fineCursor_.x || p.y != fineCursor_.y) {
            fineCursor_ = p;
            fineIx_ = ix;
            fineIy_ = iy;
            fineDetent_ = 0;
        }
        if (std::abs(ix - fineIx_) * view_.zoom > 1) fineIx_ = ix;
        if (std::abs(iy - fineIy_) * view_.zoom > 1) fineIy_ = iy;
        // 100% detent: a fine zoom that reaches or passes 100% stops there until kFineDetent units have gone by.
        const double cur = view_.zoom;
        double z = cur * std::exp2(delta * perDelta);
        bool held = true;
        if (cur == 1.0) fineDetent_ += delta;
        else if ((cur < 1) != (z < 1) || z == 1.0) fineDetent_ = std::log2(z) / perDelta;
        else held = false;
        if (held) {
            if (std::abs(fineDetent_) <= kFineDetent) z = 1.0;
            else {
                z = std::exp2((fineDetent_ - std::copysign(kFineDetent, fineDetent_)) * perDelta);
                fineDetent_ = 0;
            }
        }
        // Same limits as notches: the ladder's ends (a zoom-out never jumps in when fit is below 1/64); Ctrl and a
        // factor: all.
        z = fineCtrl_ || step > 0 ? std::clamp(z, kMinZoom, kMaxZoom) : std::clamp(z, std::min(cur, kLadder[0]), kLadder[std::size(kLadder) - 1]);
        if (z != cur) {
            view_.zoom = z;
            view_.originX = p.x - fineIx_ * z;
            view_.originY = p.y - fineIy_ * z;
            autoFit_ = false;
            ClampView();
            Invalidate();
        }
    }
    if (LogEnabled() && image_)
        Log("wheel %+d%s %s: zoom %.4f -> %.4f, image point under the cursor (%.2f, %.2f)", delta, ctrl ? " ctrl" : "",
            fine ? (fineCtrl_ ? "fine/ctrl-rate" : "fine") : "notch", before, view_.zoom, (p.x - view_.originX) / view_.zoom, (p.y - view_.originY) / view_.zoom);
}

void App::ResetLevels()
{
    if (!image_) return;
    Image& img = *image_;
    const float nominal = float(img.NominalMax());
    ComputeStats(img);
    bool useAuto = levelsMode_ == 1;
    // PQ / HLG / BT.2020: full bit depth = the whole signal range through the colour transform; auto levels shows
    // the raw signal min..max instead (no transform), like any other image.
    view_.colorManage = levelsMode_ == 0;
    if (img.type == PixelType::F32 && !useAuto && !img.color.Managed()) {
        // Float data outside [0,1] (raw sensor values, depth, ...) is shown min..max.
        for (uint32_t c = 0; c < std::min(img.channels, 3u); ++c)
            if (img.maxV[c] > 1.0f || img.minV[c] < 0.0f) useAuto = true;
    }
    float lo = 0, hi = nominal;
    if (useAuto) {
        const uint32_t colorCh = img.isGray ? 1 : 3;
        lo = img.minV[0];
        hi = img.maxV[0];
        for (uint32_t c = 1; c < std::min(colorCh, img.channels); ++c) {
            lo = std::min(lo, img.minV[c]);
            hi = std::max(hi, img.maxV[c]);
        }
        if (hi <= lo) hi = lo + (img.type == PixelType::F32 ? 1e-6f : 1.0f);
    }
    for (int c = 0; c < 3; ++c) { view_.lo[c] = lo; view_.hi[c] = hi; }
    view_.lo[3] = 0;
    view_.hi[3] = nominal;
    // The clipping marks are values of the depth they were put on: an image of another depth goes without them.
    if (img.NominalMax() != clipScale_) view_.clipHiOn = view_.clipLoOn = false;
}

bool App::ScreenToImage(int sx, int sy, int& ix, int& iy) const
{
    if (!image_ || image_->IsPreview()) return false;
    double x, y;
    WindowToImage(sx + 0.5, sy + 0.5, x, y);
    ix = int(std::floor(x));
    iy = int(std::floor(y));
    return ix >= 0 && iy >= 0 && ix < int(image_->width) && iy < int(image_->height);
}

uint32_t App::DisplayWidth() const
{
    return !image_ ? 0 : OrientationSwaps(view_.orientation) ? image_->FullHeight() : image_->FullWidth();
}

uint32_t App::DisplayHeight() const
{
    return !image_ ? 0 : OrientationSwaps(view_.orientation) ? image_->FullWidth() : image_->FullHeight();
}

void App::WindowToImage(double sx, double sy, double& ix, double& iy) const
{
    const double w = image_ ? image_->FullWidth() : 0, h = image_ ? image_->FullHeight() : 0;
    OrientedToImage(view_.orientation, w, h, (sx - view_.originX) / view_.zoom, (sy - view_.originY) / view_.zoom, ix, iy);
}

void App::ImageToWindow(double ix, double iy, double& sx, double& sy) const
{
    const double w = image_ ? image_->FullWidth() : 0, h = image_ ? image_->FullHeight() : 0;
    double dx, dy;
    ImageToOriented(view_.orientation, w, h, ix, iy, dx, dy);
    sx = view_.originX + dx * view_.zoom;
    sy = view_.originY + dy * view_.zoom;
}

void App::ImageRectToWindow(double x0, double y0, double x1, double y1, float r[4]) const
{
    double ax, ay, bx, by;
    ImageToWindow(x0, y0, ax, ay);
    ImageToWindow(x1, y1, bx, by);
    r[0] = float(std::min(ax, bx));
    r[1] = float(std::min(ay, by));
    r[2] = float(std::max(ax, bx));
    r[3] = float(std::max(ay, by));
}

int App::OrientationOf(const std::wstring& source) const
{
    const auto it = orients_.find(ToLower(SourceFile(source)));
    return it == orients_.end() ? 1 : it->second;
}

void App::SetOrientation(int o)
{
    if (!image_ || currentPath_.empty() || o < 1 || o > 8) return;
    // The image point at the window's centre stays there; a view fitted to the window is fitted again.
    double cx, cy;
    WindowToImage(clientW_ * 0.5, clientH_ * 0.5, cx, cy);
    view_.orientation = o;
    Log("orientation -> %d (%s) of %s", o, WideToUtf8(OrientationText(o)).c_str(), WideToUtf8(FileNameOf(currentPath_)).c_str());
    const std::wstring key = ToLower(currentPath_);  // every page of the file
    if (o == 1) orients_.erase(key);
    else orients_[key] = o;
    if (autoFit_) {
        AutoFit(fitUpscale_);
    } else {
        double sx, sy;
        ImageToWindow(cx, cy, sx, sy);
        view_.originX += clientW_ * 0.5 - sx;
        view_.originY += clientH_ * 0.5 - sy;
        ClampView();
    }
    Invalidate();
}

void App::Orient(int by)
{
    if (!image_) return;
    SetOrientation(ComposeOrientation(view_.orientation, by));
    std::wstring t = OrientationText(view_.orientation);
    t[0] = wchar_t(towupper(t[0]));
    Toast(t, 900);
}

// View > Colour map: false colour for the session, for every gray image and every channel shown alone (Ctrl+1..4); RGB
// keeps its colours. Not saved: each launch starts gray, so the CPU first frame never needs it.
bool App::GrayView() const
{
    return image_ && (image_->srcChannels <= 2 || view_.channelMode != 0);
}

bool App::ColorMapped() const
{
    return view_.colorMap != 0 && GrayView();
}

void App::SetColorMap(uint32_t m)
{
    if (m >= kColorMapCount) return;
    view_.colorMap = m;
    Log("colour map -> %s", WideToUtf8(ColorMapLabel(ColorMap(m))).c_str());
    std::wstring t = std::wstring(L"Colour map: ") + ColorMapLabel(ColorMap(m));
    if (m != 0 && image_ && !ColorMapped()) t += L"  (gray images, or one channel: Ctrl+1..4)";
    Toast(t, 1100);
    Invalidate();
}

// View > Display colour map: the colour map as a bar at the left edge, from the window's low end (bottom) to its
// high end, for a gray view. A click on it puts a clipping warning mark there: in its upper half the high one
// (pixels at or above it are painted its colour), in its lower half the low one (at or below). Held, the mark then
// follows the mouse one value a pixel, whatever the bar's scale, so a 16-bit mark is set to the unit. A right-click
// clears a mark (on its arrow) or both. For the session, like the colour map; off clears the marks.
namespace {
int BarChannel(const ViewState& v) { return v.channelMode == 0 ? 0 : int(v.channelMode) - 1; }

float BarY(const ViewState& v, const D2D1_RECT_F& bar, double value)
{
    const int c = BarChannel(v);
    const double range = double(v.hi[c]) - v.lo[c];
    const double f = range != 0 ? std::clamp((value - v.lo[c]) / range, 0.0, 1.0) : 0.0;
    return float(bar.bottom - f * (bar.bottom - bar.top));
}

double BarValue(const ViewState& v, const D2D1_RECT_F& bar, float y)
{
    const int c = BarChannel(v);
    const double f = std::clamp(double(bar.bottom - y) / (bar.bottom - bar.top), 0.0, 1.0);
    return v.lo[c] + f * (double(v.hi[c]) - v.lo[c]);
}
} // namespace

void App::SetColorBar(bool on)
{
    colorBar_ = on;
    if (!on) {
        barDrag_ = -1;
        if (GetCapture() == hwnd_) ReleaseCapture();
        view_.clipHiOn = view_.clipLoOn = false;
    }
    Log("colour map bar %s", on ? "on" : "off");
    // Short enough for a small window; F1 has the rest (drag, right-click).
    const wchar_t* t = !on ? L"Colour bar off" : image_ && !GrayView() ? L"Colour bar: gray images, or one channel (Ctrl+1..4)"
                                                                       : L"Colour bar: click it for a clipping warning (F1)";
    Toast(t, on ? 2000 : 900);
    Invalidate();
}

// The bar's place (client px): at the left edge, below the info panel if there is room, above the status panel,
// at most 480 px high; its ends' values are written above and below it. False: not shown.
bool App::ColorBarRect(D2D1_RECT_F& bar) const
{
    if (!colorBar_ || !GrayView() || clientW_ <= 0 || clientH_ <= 0) return false;
    const float s = DpiScale(), label = std::round(22 * s), margin = std::round(10 * s), least = 64 * s;
    const float bottom = std::round(float(clientH_) - margin - label - (showStatus_ ? hud_.StatusBarHeight() : 0.0f));
    float top = margin + label;
    if (infoBottom_ > 0 && bottom - (infoBottom_ + margin + label) >= least) top = std::round(infoBottom_ + margin + label);
    if (bottom - top < least) return false;
    const float h = std::min(bottom - top, std::round(480 * s));
    bar.top = std::round(top + (bottom - top - h) / 2);
    bar.bottom = bar.top + h;
    bar.left = std::round(16 * s);
    bar.right = bar.left + std::round(14 * s);
    return true;
}

// The marks' arrows sit at their values; their labels move apart when they would cover each other, high above.
void App::ColorBarMarks(const D2D1_RECT_F& bar, float arrowY[2], float labelY[2]) const
{
    arrowY[0] = labelY[0] = BarY(view_, bar, view_.clipLo);
    arrowY[1] = labelY[1] = BarY(view_, bar, view_.clipHi);
    const float gap = 20 * DpiScale();
    if (view_.clipLoOn && view_.clipHiOn && labelY[0] - labelY[1] < gap) {
        const float mid = (arrowY[0] + arrowY[1]) / 2;
        labelY[1] = mid - gap / 2;
        labelY[0] = mid + gap / 2;
    }
}

// What client point (x, y) is over: 0 / 1 the low / high mark (its arrow or label), 2 the bar, -1 neither.
int App::ColorBarHit(int x, int y) const
{
    D2D1_RECT_F bar;
    if (!ColorBarRect(bar)) return -1;
    const float s = DpiScale(), fx = float(x), fy = float(y);
    float arrowY[2], labelY[2];
    ColorBarMarks(bar, arrowY, labelY);
    const bool on[2] = {view_.clipLoOn, view_.clipHiOn};
    for (int i = 1; i >= 0; --i)
        if (on[i] && fx >= bar.left - 4 * s && fx <= bar.right + 130 * s &&
            (std::fabs(fy - labelY[i]) <= 10 * s || (fx <= bar.right + 12 * s && std::fabs(fy - arrowY[i]) <= 6 * s)))
            return i;
    if (fx >= bar.left - 6 * s && fx <= bar.right + 6 * s && fy >= bar.top - 6 * s && fy <= bar.bottom + 6 * s) return 2;
    return -1;
}

// A button pressed at (x, y): false when that is not on the bar (the press is then a pan or a selection).
bool App::ColorBarPress(int x, int y, bool right)
{
    const int hit = ColorBarHit(x, y);
    if (hit < 0) return false;
    if (right) {
        if (hit != 1) SetClipMark(0, false, 0);
        if (hit != 0) SetClipMark(1, false, 0);
        return true;
    }
    int mark = hit;
    if (hit == 2) {
        D2D1_RECT_F bar;
        ColorBarRect(bar);
        mark = float(y) < (bar.top + bar.bottom) / 2 ? 1 : 0;
        SetClipMark(mark, true, ClipMarkValue(BarValue(view_, bar, float(y))));
    }
    barDrag_ = mark;
    barDragY_ = y;
    barDragValue_ = mark ? view_.clipHi : view_.clipLo;
    SetCapture(hwnd_);
    return true;
}

// The held mark follows the mouse: up a pixel, one more (a float image: a power of ten near a thousandth of the window).
void App::ColorBarDrag(int y)
{
    if (barDrag_ < 0 || !image_) return;
    double step = 1;
    if (image_->type == PixelType::F32) {
        const int c = BarChannel(view_);
        const double range = std::max(std::fabs(double(view_.hi[c]) - view_.lo[c]), 1e-12);
        step = std::pow(10.0, std::floor(std::log10(range / 1000)));
    }
    SetClipMark(barDrag_, true, ClipMarkValue(barDragValue_ + double(barDragY_ - y) * step));
}

void App::ColorBarRelease()
{
    if (barDrag_ < 0) return;
    const int i = barDrag_;
    barDrag_ = -1;
    const double v = i ? view_.clipHi : view_.clipLo;
    if (v != barDragValue_) Log("clip %s -> %.10g (dragged)", i ? "high" : "low", v);
    if (GetCapture() == hwnd_) ReleaseCapture();
    Invalidate();
}

// What a mark can be: a value a pixel can have (an integer image: a whole number, 0..its maximum).
double App::ClipMarkValue(double v) const
{
    if (!image_ || image_->type == PixelType::F32) return v;
    return std::clamp(std::round(v), 0.0, image_->NominalMax());
}

void App::SetClipMark(int i, bool on, double value)
{
    bool& markOn = i ? view_.clipHiOn : view_.clipLoOn;
    double& mark = i ? view_.clipHi : view_.clipLo;
    if (markOn == on && (!on || mark == value)) return;
    markOn = on;
    if (on) {
        mark = value;
        if (image_) clipScale_ = image_->NominalMax();
    }
    if (barDrag_ < 0) {  // a drag is logged where it ends
        if (on) Log("clip %s -> %.10g", i ? "high" : "low", value);
        else Log("clip %s cleared", i ? "high" : "low");
    }
    Invalidate();
}

void App::DrawColorBar()
{
    D2D1_RECT_F bar;
    if (!image_ || !ColorBarRect(bar)) return;
    const int c = BarChannel(view_);
    const ColorMap map = view_.colorMap < kColorMapCount ? ColorMap(view_.colorMap) : ColorMap::Gray;
    Hud::BarMark marks[2];
    float arrowY[2], labelY[2];
    ColorBarMarks(bar, arrowY, labelY);
    for (int i = 0; i < 2; ++i) {
        marks[i].on = i ? view_.clipHiOn : view_.clipLoOn;
        marks[i].arrowY = arrowY[i];
        marks[i].labelY = labelY[i];
        ClipColor(map, i == 1, marks[i].rgb);
        marks[i].label = (i ? L"\u2265 " : L"\u2264 ") + FormatSample(*image_, i ? view_.clipHi : view_.clipLo);
    }
    hud_.ColorBar(bar, uint32_t(map), FormatSample(*image_, view_.hi[c]), FormatSample(*image_, view_.lo[c]), marks);
}

// ---------------------------------------------------------------------------------------------- tools
ImagePtr App::SelectionImage() const
{
    if (!image_ || image_->IsPreview()) return nullptr;
    if (!hasRoi_) return image_;
    return CropImage(*image_, uint32_t(roiX0_), uint32_t(roiY0_), uint32_t(roiX1_ - roiX0_), uint32_t(roiY1_ - roiY0_));
}

void App::CopySelection()
{
    ImagePtr img = SelectionImage();
    if (!img) return;
    std::string err;
    if (!(img = OutputImage(img, err))) { Toast(L"Copy failed: " + W(err), 3000); return; }
    // The file's ICC profile into the PNG, as Save writes it. Not its EXIF: a paste can upload the PNG as it is
    // (camera, place, time), and nobody asked for those by copying pixels.
    SourceMeta meta;
    ReadSourceMeta(ShownFile(), meta, ShownPage());
    meta.exif.Clear();
    if (CopyToClipboard(hwnd_, *img, view_, err, &meta)) {
        std::wstring what = img->type == PixelType::U16 ? L"bitmap + 16-bit PNG" : img->type == PixelType::F32 ? L"bitmap" : L"bitmap + PNG";
        Toast(L"Copied " + std::to_wstring(img->width) + L"×" + std::to_wstring(img->height) + L" (" + what + L")");
    } else {
        Toast(L"Copy failed: " + W(err));
    }
}

void App::CropToSelection()
{
    if (!image_ || !hasRoi_) { Toast(L"Select a region first (right-drag)"); return; }
    ImagePtr crop = SelectionImage();
    std::string err;
    GpuImagePtr gpu = renderer_.Upload(*crop, err);
    if (!gpu) { Toast(L"Crop failed: " + W(err)); return; }
    if (!original_) {
        original_ = image_;
        originalGpu_ = gpu_;
    }
    if (player_.Active() && !animPaused_) ToggleAnimPause();  // the crop is of the frame on screen
    SetPagePlay(false);
    crop->statsValid = false;
    image_ = crop;
    gpu_ = gpu;
    hasRoi_ = false;
    cropX_ += roiX0_;      // regions of brightness / contrast are kept relative to the uncropped file
    cropY_ += roiY0_;
    cropWasLast_ = true;
    autoFit_ = true;
    AutoFit(true);
    ResetLevels();
    UpdateTitle();
    Toast(L"Cropped to " + std::to_wstring(crop->width) + L"×" + std::to_wstring(crop->height) + L"  (Ctrl+Z undo, Ctrl+S save, Ctrl+Shift+S save as)");
    Invalidate();
}

void App::UndoCrop()
{
    if (!original_) return;
    image_ = original_;
    gpu_ = originalGpu_;
    original_.reset();
    originalGpu_.reset();
    hasRoi_ = false;
    cropX_ = cropY_ = 0;
    cropWasLast_ = false;
    autoFit_ = true;
    AutoFit(false);
    ResetLevels();
    UpdateTitle();
    Invalidate();
}

// Save: the edits on screen (a crop, tone / colour adjustments, a turn) go into the file itself, in its own format,
// once a question has been answered: a viewer should not change an original by a slip of the keys. What cannot go
// there opens Save as instead: nothing edited, a selection (Save as writes the region), a multi-page file (its
// other pages would be lost), a format Deneb does not write, a JPEG that cannot stay its own blocks.
void App::Save()
{
    if (!SelectionImage()) return;
    const bool adjusted = HasAdjustment(), turned = view_.orientation != 1;
    if (hasRoi_ || (!original_ && !adjusted && !turned)) { SaveAs(); return; }
    const std::wstring ext = ExtensionOf(currentPath_), name = FileNameOf(currentPath_);
    const bool jpeg = ext == L"jpg" || ext == L"jpeg" || ext == L"jpe" || ext == L"jfif";
    std::wstring why;
    if (MultiPage()) why = L"saving over this file would keep only this page";
    else if (player_.Active() || image_->animated) why = L"saving over this animation would keep only this frame";  // an APNG
    else if (jpeg && !JpegCropPossible()) why = L"Deneb writes a JPEG only as a lossless crop of its blocks, and this one has none";
    else if (jpeg && adjusted) why = L"a JPEG cannot hold tone or colour adjustments without re-encoding";
    else if (!jpeg && ext != L"png" && ext != L"tif" && ext != L"tiff" && ext != L"jph") why = L"Deneb does not write ." + ext + L" files";
    if (!why.empty()) { Toast(L"Save as: " + why, 3500); SaveAs(); return; }

    std::wstring changes;
    auto add = [&](const std::wstring& s) { changes += (changes.empty() ? L"" : L", ") + s; };
    if (original_) add(L"cropped to " + std::to_wstring(image_->width) + L"×" + std::to_wstring(image_->height));
    if (adjusted) add(L"tone / colour adjusted");
    if (turned) add(OrientationText(view_.orientation));
    const std::wstring content = name + L"\n" + changes + L"\n\nThe original cannot be brought back.";
    enum { kSave = 100, kSaveAs };
    const TASKDIALOG_BUTTON buttons[] = {{kSave, L"&Save"}, {kSaveAs, L"Save &as ..."}};
    TASKDIALOGCONFIG tc{sizeof(tc)};
    tc.hwndParent = hwnd_;
    tc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    tc.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    tc.pButtons = buttons;
    tc.cButtons = UINT(std::size(buttons));
    tc.nDefaultButton = IDCANCEL;  // as Windows' own "replace the file?": Enter by habit changes nothing
    tc.pszWindowTitle = L"Save";
    tc.pszMainInstruction = L"Save the changes over the original file?";
    tc.pszContent = content.c_str();
    tc.pszMainIcon = TD_WARNING_ICON;
    int button = IDCANCEL;
    if (FAILED(TaskDialogIndirect(&tc, &button, nullptr, nullptr))) return;
    if (button == kSaveAs) { SaveAs(); return; }
    if (button != kSave) return;
    std::string err;
    std::wstring note;
    const bool ok = WriteOutput(currentPath_, 1, image_, err, note);
    Log("save over %s: %s", WideToUtf8(name).c_str(), ok ? "ok" : err.c_str());
    Toast(ok ? L"Saved " + name + note : L"Save failed: " + W(err), ok ? 2800 : 4000);
}

void App::SaveAs()
{
    ImagePtr img = SelectionImage();
    if (!img) return;
    if (!comInit_) comInit_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    IFileSaveDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    // A JPEG with no adjustment is offered as a lossless JPEG crop: the file's own blocks, no re-encoding. It is the
    // type first given when there is something to cut (else the name proposed would be the file itself).
    // Brightness / contrast / colour cannot go into the blocks, so an adjusted JPEG is saved as the others.
    const bool jpegCrop = JpegCropPossible() && !HasAdjustment();
    const bool jpegFirst = jpegCrop && (hasRoi_ || original_ || view_.orientation != 1);
    const COMDLG_FILTERSPEC types[] = {{L"PNG (lossless, 8/16-bit)", L"*.png"}, {L"TIFF (lossless, deflate)", L"*.tif"},
                                       {L"JPH - HTJ2K lossless", L"*.jph"},
                                       {L"JPEG - lossless crop / rotation (no re-encoding)", L"*.jpg;*.jpeg"}};
    dlg->SetFileTypes(UINT(std::size(types)) - (jpegCrop ? 0 : 1), types);
    const bool isFloat = img->type == PixelType::F32;
    dlg->SetFileTypeIndex(jpegFirst ? 4 : isFloat ? 2 : 1);
    dlg->SetDefaultExtension(jpegFirst ? L"jpg" : isFloat ? L"tif" : L"png");
    std::wstring stem = StemOf(currentPath_);
    if (ExtensionOf(stem).size() && (ExtensionOf(currentPath_) == L"gz" || ExtensionOf(currentPath_) == L"zst")) stem = StemOf(stem);
    if (MultiPage()) stem += L"_p" + std::to_wstring(page_ + 1);
    if (hasRoi_) stem += L"_x" + std::to_wstring(roiX0_) + L"_y" + std::to_wstring(roiY0_) + L"_" + std::to_wstring(img->width) + L"x" + std::to_wstring(img->height);
    else if (original_) stem += L"_crop";
    static const wchar_t* const kTurned[9] = {L"", L"", L"_fh", L"_r180", L"_fv", L"_r90fh", L"_r90", L"_r270fh", L"_r270"};
    stem += kTurned[view_.orientation >= 1 && view_.orientation <= 8 ? view_.orientation : 1];
    dlg->SetFileName(stem.c_str());
    if (!currentPath_.empty()) {
        IShellItem* folder = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(DirectoryOf(currentPath_).c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
            dlg->SetFolder(folder);
            folder->Release();
        }
    }
    if (SUCCEEDED(dlg->Show(hwnd_))) {
        IShellItem* item = nullptr;
        PWSTR out = nullptr;
        UINT typeIndex = 1;
        dlg->GetFileTypeIndex(&typeIndex);
        if (SUCCEEDED(dlg->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &out))) {
            std::wstring path = out;
            CoTaskMemFree(out);
            std::string err;
            std::wstring note;
            const bool ok = WriteOutput(path, typeIndex, img, err, note);
            Toast(ok ? L"Saved " + FileNameOf(path) + note : L"Save failed: " + W(err), ok ? 2800 : 4000);
        }
        if (item) item->Release();
    }
    dlg->Release();
}

bool App::HasAdjustment() const
{
    const FileAdjust* fa = AdjustOf(ShownPath());
    return fa && !fa->set.Empty();
}

// raw (SelectionImage(): the selection, or the whole image) with the file's brightness / contrast baked in.
bool App::BakeForOutput(const ImagePtr& raw, BakedImage& baked, std::string& err)
{
    const FileAdjust* fa = AdjustOf(ShownPath());
    if (!fa) return false;
    const uint32_t x = hasRoi_ ? uint32_t(std::max(0, roiX0_)) : 0, y = hasRoi_ ? uint32_t(std::max(0, roiY0_)) : 0;
    return BakeAdjust(swapReady_ ? &renderer_ : nullptr, swapReady_ ? gpu_.get() : nullptr, *image_, fa->set, cropX_, cropY_, SourceWidth(),
                       SourceHeight(), x, y, raw->width, raw->height, baked, err);
}

// What Save and Copy write out: the pixels of raw as displayed, brightness / contrast included (raw itself
// when there are none). Nullptr with err.
ImagePtr App::OutputImage(const ImagePtr& raw, std::string& err)
{
    ImagePtr out = raw;
    if (HasAdjustment()) {
        if (!BakeForOutput(raw, baked_, err)) return nullptr;
        if (!(out = BakedHostImage(swapReady_ ? &renderer_ : nullptr, baked_, *raw, err))) return nullptr;
    }
    // Turned / flipped as shown: the pixels themselves, in a copy (the image on screen stays as the file has it).
    if (view_.orientation != 1) out = OrientedImage(*out, view_.orientation);
    return out;
}

bool App::WriteOutput(const std::wstring& path, UINT typeIndex, const ImagePtr& raw, std::string& err, std::wstring& note)
{
    note.clear();
    if (MultiPage() && _wcsicmp(path.c_str(), currentPath_.c_str()) == 0) {
        // Checked before anything is written: the TIFF encoder writes straight into the file.
        err = Format("this file has %u pages, and saving over it would keep only this one: save it under another name", pageCount_);
        return false;
    }
    const std::wstring ext = ExtensionOf(path);
    const bool named = ext == L"png" || ext == L"tif" || ext == L"tiff" || ext == L"jph";
    // A JPEG name is always a lossless JPEG crop (or an error): never PNG / TIFF data under a .jpg name.
    const bool jpeg = ext == L"jpg" || ext == L"jpeg" || ext == L"jpe" || ext == L"jfif" || (!named && typeIndex == 4);
    const bool tiff = !jpeg && (ext == L"tif" || ext == L"tiff" || (!named && typeIndex == 2));
    const bool jph = !jpeg && !tiff && (ext == L"jph" || (!named && typeIndex == 3));
    const bool adjusted = HasAdjustment();
    const int orient = view_.orientation;
    Renderer* renderer = swapReady_ ? &renderer_ : nullptr;
    bool ok = false;
    Buffer data;
    if (jpeg) {
        ok = WriteJpegCrop(path, raw, err, note);
    } else if (jph) {
        std::string via;
        // Encoding .jph on the GPU needs nvJPEG2000 up. It starts with the first JPEG 2000 file; with the GPU
        // codec on, saving one is as good a moment (never when the codec is off: CUDA then never starts).
        if (settings_.gpuDecode && swapReady_) {
            nvj2k::StartInit();
            nvj2k::WaitReady(3000);
        }
        if (adjusted && orient == 1) {
            ok = BakeForOutput(raw, baked_, err) && EncodeBakedJph(renderer, baked_, *raw, data, err, via);
            if (ok) note = L"  \u00B7  adjustments applied, " + W(via);
        } else {
            // Turned: the pixels on the CPU (adjusted ones read back), then encoded as a plain image.
            const ImagePtr out = orient != 1 ? OutputImage(raw, err) : raw;
            ok = out != nullptr;
            if (ok) {
                baked_.image = out;
                baked_.onGpu = false;
                baked_.planes.count = 0;
                ok = EncodeBakedJph(renderer, baked_, *out, data, err, via);
            }
            if (ok && adjusted) note = L"  \u00B7  adjustments applied, " + W(via);
        }
        if (ok) ok = WriteWholeFile(path, data.data(), data.size(), err);
    } else {
        // The file's ICC profile and EXIF (read from its headers now, before anything is written over it); the
        // image's CICP colour comes with it. JPH carries none of these.
        SourceMeta meta;
        ReadSourceMeta(ShownFile(), meta, ShownPage());
        ImagePtr out = raw;
        if (!(out = OutputImage(raw, err))) ok = false;
        else if (tiff) ok = EncodeTiff(*out, path, err, &meta);
        else {
            ok = EncodePng(*out, data, err, &meta);
            if (ok) ok = WriteWholeFile(path, data.data(), data.size(), err);
        }
        if (ok && adjusted) note = L"  \u00B7  adjustments applied";
    }
    if (!ok) return false;
    if (orient != 1 && !jpeg) note += L"  \u00B7  " + std::wstring(OrientationText(orient)) + L" as shown";
    if (_wcsicmp(path.c_str(), currentPath_.c_str()) == 0) {
        // A crop is read again too: on screen it would stay one, to be undone into pixels the file no longer has.
        if (adjusted || jpeg || orient != 1 || original_) {
            // The adjustment (or the crop, the turn) is in the file now. Read it again; an adjustment or a turn stops
            // being applied the moment the new image is on screen. Until then the old one stays as it was, so nothing
            // flickers.
            if (adjusted || orient != 1) savedOver_ = path;
            StopAnimation();
            loader_.Evict(currentPath_);
            shown_.reset();
            loader_.Request({currentPath_});
        }
    } else {
        adjusts_.erase(ToLower(path));  // another file that had been adjusted (or turned) earlier in this session
        orients_.erase(ToLower(path));
    }
    return true;
}

bool App::JpegCropPossible() const
{
    // DecodeJpeg's own image (stb / WIC fallbacks may treat EXIF orientation otherwise), lossy: it has DCT blocks.
    const Image* src = original_ ? original_.get() : image_.get();
    return src && !src->IsPreview() && src->decoder.rfind("libjpeg-turbo", 0) == 0 &&
           src->format.rfind("JPEG", 0) == 0 && src->format.find("lossless") == std::string::npos;
}

bool App::WriteJpegCrop(const std::wstring& path, const ImagePtr& raw, std::string& err, std::wstring& note)
{
    if (!JpegCropPossible()) {
        err = "only a lossy JPEG is saved as JPEG, as a lossless crop of its blocks (Deneb does not re-encode): choose PNG, TIFF or JPH";
        return false;
    }
    if (HasAdjustment()) {
        err = "a lossless JPEG crop cannot hold brightness / contrast or colour: save as PNG, TIFF or JPH, or undo them";
        return false;
    }
    // The region in pixels of the uncropped file as shown, which is what DecodeJpeg returned.
    const uint32_t x = uint32_t(cropX_ + (hasRoi_ ? std::max(0, roiX0_) : 0));
    const uint32_t y = uint32_t(cropY_ + (hasRoi_ ? std::max(0, roiY0_) : 0));
    Buffer src, out;
    JpegCropInfo kept;
    const int orient = view_.orientation;  // into the EXIF orientation tag: the blocks stay as they are
    if (!ReadJpegFile(ShownFile(), src, err) ||
        !CropJpegLossless(src.data(), src.size(), x, y, raw->width, raw->height, out, kept, err, orient))
        return false;
    // Through a temporary file, so saving over the source JPEG never leaves it half written. A file that is there
    // is replaced with ReplaceFile, which keeps its creation time, attributes and security.
    const std::wstring tmp = path + L".deneb-tmp";
    if (!WriteWholeFile(tmp, out.data(), out.size(), err)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    const bool exists = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (exists ? !ReplaceFileW(path.c_str(), tmp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS,
                               nullptr, nullptr)
               : !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        err = Format("cannot replace the file (error %lu)", GetLastError());
        DeleteFileW(tmp.c_str());
        return false;
    }
    note = kept.whole ? (orient == 1 ? L"  ·  the JPEG as it is" : L"  ·  the JPEG's own blocks") : L"  ·  lossless JPEG crop";
    if (orient != 1) note += L", " + std::wstring(OrientationText(orient)) + L" by its EXIF orientation";
    if (kept.grown)
        note += L", widened to its " + std::to_wstring(kept.mcuW) + L"×" + std::to_wstring(kept.mcuH) + L" px blocks: " +
                std::to_wstring(kept.w) + L"×" + std::to_wstring(kept.h) + L" at (" + std::to_wstring(kept.x) + L", " +
                std::to_wstring(kept.y) + L")";
    return true;
}

void App::OpenDialog()
{
    if (!comInit_) comInit_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    std::wstring spec;
    for (const wchar_t* const* e = SupportedExtensions(); *e; ++e) spec += std::wstring(L"*.") + *e + L";*." + *e + L".gz;";
    const COMDLG_FILTERSPEC types[] = {{L"Images", spec.c_str()}, {L"All files", L"*.*"}};
    dlg->SetFileTypes(2, types);
    if (SUCCEEDED(dlg->Show(hwnd_))) {
        IShellItem* item = nullptr;
        PWSTR out = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &out))) {
            OpenPath(out);
            CoTaskMemFree(out);
        }
        if (item) item->Release();
    }
    dlg->Release();
}

void App::Reload()
{
    if (currentPath_.empty()) return;
    StopAnimation();
    for (uint32_t p = 0; p < std::max(pageCount_, 1u); ++p) loader_.Evict(PageSource(currentPath_, p));
    shown_.reset();
    loader_.Request({CurrentSource()});
    StartDirScan(currentPath_);
    Toast(L"Reloading", 700);
}

// Q: the file on screen opened in the program set as [External] editor in Deneb.ini, as it is on disk (an edit not
// saved yet is not in it, which the toast says). None set: nothing happens. The value is the program's path
// (environment variables such as %LOCALAPPDATA% are expanded), quoted when arguments follow it; "%1" in them stands
// for the file, else the file comes last. It starts in the image's folder; Deneb does not wait for it.
void App::OpenExternal()
{
    const std::wstring file = ShownFile();
    if (file.empty()) return;
    const std::wstring value = ExternalEditor();
    if (value.empty()) return;
    std::wstring exe = value, args;
    if (value[0] == L'"') {
        const size_t q = value.find(L'"', 1);
        exe = value.substr(1, q == std::wstring::npos ? std::wstring::npos : q - 1);
        if (q != std::wstring::npos) {
            args = value.substr(q + 1);
            const size_t a = args.find_first_not_of(L" \t");
            args = a == std::wstring::npos ? std::wstring() : args.substr(a);
        }
    }
    wchar_t expanded[MAX_PATH * 4];
    const DWORD n = ExpandEnvironmentStringsW(exe.c_str(), expanded, DWORD(std::size(expanded)));
    if (n > 0 && n <= std::size(expanded)) exe = expanded;
    const std::wstring quoted = L"\"" + file + L"\"";
    if (const size_t at = args.find(L"%1"); at == std::wstring::npos) args += (args.empty() ? L"" : L" ") + quoted;
    else args.replace(at, 2, at > 0 && args[at - 1] == L'"' ? file : quoted);
    std::wstring line = L"\"" + exe + L"\" " + args;
    const std::wstring folder = DirectoryOf(file);
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    std::wstring program = FileNameOf(exe);
    if (const size_t dot = program.rfind(L'.'); dot != std::wstring::npos && dot > 0) program.resize(dot);
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.empty() ? nullptr : folder.c_str(), &si, &pi)) {
        Toast(L"External editor not started: " + exe + L" (Deneb.ini [External] editor)", 4000);
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    const bool unsaved = original_ || HasAdjustment() || view_.orientation != 1;
    // Long enough to be seen: an editor can take many seconds to show its window (GIMP loads fonts and plug-ins).
    Toast(L"Starting " + program + L" \u2026" + (unsaved ? L" (as saved: the edits here are not in it)" : L""), 3000);
}

// Delete: the file on screen goes to the Recycle Bin and the next one comes up. The question before it can be
// turned off in the dialog ("Don't ask me again") and back on in Config.
void App::DeleteCurrent()
{
    if (currentPath_.empty()) return;
    const std::wstring path = currentPath_, name = FileNameOf(path);
    if (settings_.confirmDelete) {
        TASKDIALOGCONFIG tc{sizeof(tc)};
        tc.hwndParent = hwnd_;
        tc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
        tc.dwCommonButtons = TDCBF_YES_BUTTON | TDCBF_NO_BUTTON;
        tc.pszWindowTitle = L"Delete file";
        tc.pszMainInstruction = L"Move this file to the Recycle Bin?";
        tc.pszContent = name.c_str();
        tc.pszVerificationText = L"Don't ask me again";
        tc.nDefaultButton = IDYES;
        SHSTOCKICONINFO icon{sizeof(icon)};
        if (SUCCEEDED(SHGetStockIconInfo(SIID_RECYCLER, SHGSI_ICON | SHGSI_LARGEICON, &icon))) {
            tc.dwFlags |= TDF_USE_HICON_MAIN;
            tc.hMainIcon = icon.hIcon;
        }
        int button = IDNO;
        BOOL dontAsk = FALSE;
        const HRESULT hr = TaskDialogIndirect(&tc, &button, nullptr, &dontAsk);
        if (icon.hIcon) DestroyIcon(icon.hIcon);
        if (FAILED(hr) || button != IDYES) return;
        if (dontAsk) {
            settings_.confirmDelete = false;
            Remember(L"confirm-delete");
        }
    }
    std::wstring from = path;
    from.push_back(L'\0');  // a double-null-terminated list
    SHFILEOPSTRUCTW op{};
    op.hwnd = hwnd_;
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    // Recycle Bin only: a file that cannot go there (a network share, too large) asks before it is deleted for good.
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_WANTNUKEWARNING;
    if (SHFileOperationW(&op) != 0 || op.fAnyOperationsAborted || GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        Toast(L"Not deleted: " + name, 2000);
        return;
    }
    deleteSeq_ = scanSeq_;  // folder lists read before now may still hold the file
    loader_.Evict(path);
    const std::wstring key = ToLower(path), pageKeys = key + L"|";  // the file, and any of its pages
    for (auto it = adjusts_.begin(); it != adjusts_.end();)
        it = it->first == key || it->first.rfind(pageKeys, 0) == 0 ? adjusts_.erase(it) : std::next(it);
    orients_.erase(key);
    if (_wcsicmp(path.c_str(), savedOver_.c_str()) == 0) savedOver_.clear();
    hasRoi_ = false;
    int at = FindPath(files_, path);
    if (at >= 0) files_.erase(files_.begin() + at);
    else at = std::max(index_, 0);
    if (files_.empty()) {  // the folder list had not come yet, or that was the last image in the folder
        files_ = ListImages(DirectoryOf(path));
        at = 0;
        while (at < int(files_.size()) && StrCmpLogicalW(FileNameOf(files_[size_t(at)]).c_str(), name.c_str()) < 0) ++at;
    }
    Toast(L"Moved to the Recycle Bin: " + name, 1800);
    if (files_.empty()) {
        StopAnimation();
        ResetPages();
        loader_.Request({});
        index_ = -1;
        currentPath_.clear();
        UpdateTitle();
    } else {
        // The image after it (the one before, when it was the last); a deleted image never stays on screen.
        index_ = at;
        shown_.reset();
        Navigate(std::min(at, int(files_.size()) - 1));
        if (shown_) { Invalidate(); return; }
    }
    shown_.reset();
    shownIsPreview_ = false;
    image_.reset();
    gpu_.reset();
    original_.reset();
    originalGpu_.reset();
    Invalidate();
}

void App::ToggleFullscreen()
{
    DWORD style = DWORD(GetWindowLongW(hwnd_, GWL_STYLE));
    if (!fullscreen_) {
        MONITORINFO mi{sizeof(mi)};
        if (GetWindowPlacement(hwnd_, &placement_) && GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) {
            // WS_SYSMENU keeps the window menu (Alt+Space) in full screen; without a caption it draws nothing.
            SetWindowLongW(hwnd_, GWL_STYLE, LONG((style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_SYSMENU));
            SetWindowPos(hwnd_, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            fullscreen_ = true;
        }
    } else {
        SetWindowLongW(hwnd_, GWL_STYLE, LONG((style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW));
        SetWindowPlacement(hwnd_, &placement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        fullscreen_ = false;
    }
    if (autoFit_) AutoFit(false);
    Invalidate();
}

void App::Toast(const std::wstring& text, double ms)
{
    toast_ = text;
    toastUntil_ = NowMs() + ms;
    SetTimer(hwnd_, TIMER_TOAST, UINT(ms) + 30, nullptr);
    Invalidate();
}

// ---------------------------------------------------------------------------------------------- brightness / contrast
App::FileAdjust* App::AdjustOf(const std::wstring& path)
{
    const auto it = adjusts_.find(ToLower(path));
    return it == adjusts_.end() ? nullptr : &it->second;
}

const App::FileAdjust* App::AdjustOf(const std::wstring& path) const
{
    const auto it = adjusts_.find(ToLower(path));
    return it == adjusts_.end() ? nullptr : &it->second;
}

std::wstring App::AdjustSummary() const  // status panel: "Adj B+12 C-5 \u00B7 2 ROI"
{
    const FileAdjust* fa = AdjustOf(ShownPath());
    if (!fa || fa->set.Empty()) return {};
    std::wstring s = fa->set.base.IsIdentity() ? std::wstring(L"Adj ") : L"Adj " + AdjustText(fa->set.base);
    bool more = !fa->set.base.IsIdentity();
    if (fa->set.HasCurve()) {
        s += (more ? L" \u00B7 " : L"") + CurveText(fa->set.curves);
        more = true;
    }
    if (!fa->set.rois.empty()) {
        if (more) s += L" \u00B7 ";
        s += std::to_wstring(fa->set.rois.size()) + L" ROI";
    }
    return s + L"   ";
}

// The square of B, N and C: in the lower right corner, above the status panel, so the middle of the image stays
// in view while adjusting; its side 40% of the window's shorter side (320 px of a 1200 x 800 window).
RECT App::AdjustSquare() const
{
    const int side = std::max(40, std::min(clientW_, clientH_) * 2 / 5);
    const int margin = std::max(8, side / 16);
    const int right = clientW_ - margin;
    const int bottom = clientH_ - margin - (showStatus_ ? int(std::ceil(hud_.StatusBarHeight())) : 0);
    const int left = std::max(0, right - side), top = std::max(0, bottom - side);
    return RECT{left, top, left + side, top + side};
}

void App::StartAdjust(AdjustMode mode)
{
    // The selection is the target when there is one, else the whole image. A region adjusted before continues
    // with its values (it now follows the new selection); elsewhere a region starts from the image's own
    // adjustment, so nothing jumps the moment B or N goes down.
    if (Adjusting() || !image_ || Preview() || panning_ || selecting_ || ShownPath().empty() || !savedOver_.empty()) return;
    if (mode == AdjustMode::Color && image_->srcChannels < 3) {
        Toast(L"Color balance applies to RGB images", 1500);
        return;
    }
    FileAdjust& fa = adjusts_[ToLower(ShownPath())];
    AdjustSet& set = fa.set;
    const AdjustSet before = set;
    const int target = TargetRegion(set);
    if (target == -2) return;
    adjustBefore_ = before;
    adjustIndex_ = target;
    adjustStart_ = target >= 0 ? set.rois[size_t(target)].adj : set.base;
    adjustMode_ = mode;
    // The square with its rulers comes up in the lower right corner, its centre 0 and its edges 100, and the cursor
    // starts on the values the target has: Tone (B): up = brighter, right = more contrast; Color (N): up = warmer,
    // right = more saturated. Every value is inside the square, whatever the target had.
    adjustSquare_ = AdjustSquare();
    const double half = double(adjustSquare_.right - adjustSquare_.left) * 0.5;
    const double cx = (adjustSquare_.left + adjustSquare_.right) * 0.5, cy = (adjustSquare_.top + adjustSquare_.bottom) * 0.5;
    const bool color = mode == AdjustMode::Color;
    const int vx = color ? adjustStart_.saturation : adjustStart_.contrast, vy = color ? adjustStart_.temperature : adjustStart_.brightness;
    adjustCursor_ = POINT{LONG(std::lround(cx + vx / 100.0 * half)), LONG(std::lround(cy - vy / 100.0 * half))};
    POINT c = adjustCursor_;
    ClientToScreen(hwnd_, &c);
    SetCursorPos(c.x, c.y);
    SetCapture(hwnd_);
    Invalidate();
}

void App::MoveAdjust(int x, int y)
{
    // The rulers: the centre is 0 and an edge 100. An axis the cursor has not left (the pixel it started on) keeps
    // the value it started with exactly, whatever the rounding of a small square.
    const double half = double(adjustSquare_.right - adjustSquare_.left) * 0.5;
    const double cx = (adjustSquare_.left + adjustSquare_.right) * 0.5, cy = (adjustSquare_.top + adjustSquare_.bottom) * 0.5;
    const int vx = std::clamp(int(std::lround((x - cx) / half * 100.0)), -100, 100);
    const int vy = std::clamp(int(std::lround((cy - y) / half * 100.0)), -100, 100);
    Adjust a = adjustStart_;
    if (adjustMode_ == AdjustMode::Color) {
        if (x != adjustCursor_.x) a.saturation = vx;
        if (y != adjustCursor_.y) a.temperature = vy;
    } else {
        if (x != adjustCursor_.x) a.contrast = vx;
        if (y != adjustCursor_.y) a.brightness = vy;
    }
    FileAdjust* fa = AdjustOf(ShownPath());
    if (!fa) return;
    if (adjustIndex_ < 0) fa->set.base = a;
    else if (size_t(adjustIndex_) < fa->set.rois.size()) fa->set.rois[size_t(adjustIndex_)].adj = a;
    Invalidate();
}

int App::TargetRegion(AdjustSet& set)
{
    if (!hasRoi_) return -1;
    const double w = SourceWidth(), h = SourceHeight();
    if (!w || !h) return -2;
    const float x0 = float((cropX_ + roiX0_) / w), y0 = float((cropY_ + roiY0_) / h);
    const float x1 = float((cropX_ + roiX1_) / w), y1 = float((cropY_ + roiY1_) / h);
    const float mx = (x0 + x1) * 0.5f, my = (y0 + y1) * 0.5f;
    int found = -1;
    for (size_t i = 0; i < set.rois.size(); ++i)
        if (mx >= set.rois[i].x0 && mx < set.rois[i].x1 && my >= set.rois[i].y0 && my < set.rois[i].y1) found = int(i);
    if (found >= 0) {  // adjusted before: it goes on from its values and curves and now follows this selection
        RoiAdjust& r = set.rois[size_t(found)];
        r.x0 = x0;
        r.y0 = y0;
        r.x1 = x1;
        r.y1 = y1;
        return found;
    }
    if (set.rois.size() >= kMaxRoiAdjust) {
        Toast(L"Up to 16 adjusted regions (Ctrl+R clears them)", 1800);
        return -2;
    }
    RoiAdjust r;
    r.x0 = x0;
    r.y0 = y0;
    r.x1 = x1;
    r.y1 = y1;
    r.adj = set.base;
    std::copy(set.curves, set.curves + kCurveCount, r.curves);
    set.rois.push_back(r);
    return int(set.rois.size()) - 1;
}

// End of the gesture (key released, capture or focus lost). cancel: Esc, the image goes back to what it was.
void App::EndAdjust(bool cancel)
{
    if (!Adjusting()) return;
    const AdjustMode mode = adjustMode_;
    adjustMode_ = AdjustMode::None;
    curveDrag_ = curveHot_ = -1;
    const std::wstring path = ShownPath(), key = ToLower(path);
    const auto it = adjusts_.find(key);
    if (it != adjusts_.end()) {
        AdjustSet& set = it->second.set;
        if (cancel) {
            set = adjustBefore_;
        } else if (mode == AdjustMode::Curve) {
            Curve* edited = adjustIndex_ < 0 ? set.curves
                            : size_t(adjustIndex_) < set.rois.size() ? set.rois[size_t(adjustIndex_)].curves : nullptr;
            if (edited)
                for (uint32_t c = 0; c < kCurveCount; ++c)
                    if (edited[c].IsIdentity()) edited[c].points.clear();  // back on the diagonal: no curve at all
            if (!edited || std::equal(edited, edited + kCurveCount, curveStart_)) {
                set = adjustBefore_;  // C tapped, or every change taken back: nothing happened (a region made goes too)
            } else {
                it->second.history.Record(adjustBefore_, set);
                cropWasLast_ = false;
            }
        } else {
            const Adjust now = adjustIndex_ >= 0 && size_t(adjustIndex_) < set.rois.size() ? set.rois[size_t(adjustIndex_)].adj : set.base;
            if (now == adjustStart_) set = adjustBefore_;  // key tapped without moving: nothing happened
            else {
                it->second.history.Record(adjustBefore_, set);
                cropWasLast_ = false;
            }
        }
        if (mode == AdjustMode::Curve && LogEnabled()) {
            std::string pts = adjustIndex_ >= 0 ? Format(" region %d of %zu", adjustIndex_, set.rois.size()) : std::string(" image");
            const Curve* shown = adjustIndex_ >= 0 && size_t(adjustIndex_) < set.rois.size() ? set.rois[size_t(adjustIndex_)].curves : set.curves;
            for (uint32_t k = 0; k < kCurveCount; ++k) {
                const Curve& c = shown[k];
                pts += " [";
                for (const CurvePoint& p : c.points) pts += Format("%s%.3f,%.3f", &p == c.points.data() ? "" : " ", p.x, p.y);
                pts += "]";
            }
            Log("curve gesture %s, undo %s:%s", cancel ? "cancelled" : set == adjustBefore_ ? "changed nothing" : "recorded",
                it->second.history.CanUndo() ? "yes" : "no", pts.c_str());
        }
        if (set.Empty() && !it->second.history.CanUndo() && !it->second.history.CanRedo()) adjusts_.erase(it);
    }
    if (GetCapture() == hwnd_) ReleaseCapture();
    Invalidate();
}

void App::StartCurve()
{
    if (Adjusting() || !image_ || Preview() || panning_ || selecting_ || barDrag_ >= 0 || ShownPath().empty() || !savedOver_.empty()) return;
    if (view_.channelMode == 4) {
        Toast(L"Curves: not of the alpha channel (Ctrl+0: composite)", 1800);
        return;
    }
    const bool rgb = image_->srcChannels >= 3;
    curveChannel_ = rgb && view_.channelMode >= 1 && view_.channelMode <= 3 ? view_.channelMode : uint32_t(kCurveMaster);
    AdjustSet& set = adjusts_[ToLower(ShownPath())].set;
    const AdjustSet before = set;
    const int target = TargetRegion(set);
    if (target == -2) return;
    adjustBefore_ = before;
    adjustIndex_ = target;
    const Curve* start = target >= 0 ? set.rois[size_t(target)].curves : set.curves;
    for (uint32_t c = 0; c < kCurveCount; ++c) {
        curveStart_[c] = start[c];
        if (curveStart_[c].IsIdentity()) curveStart_[c].points.clear();
    }
    adjustMode_ = AdjustMode::Curve;
    adjustSquare_ = AdjustSquare();
    curveDrag_ = -1;
    CurveHistogram();
    POINT p{};
    GetCursorPos(&p);
    ScreenToClient(hwnd_, &p);
    curveHot_ = CurvePointAt(p.x, p.y);
    SetCapture(hwnd_);  // held until C is released: a capture lost ends the gesture
    Invalidate();
}

void App::CurveHistogram()
{
    std::fill(std::begin(curveBins_), std::end(curveBins_), 0u);
    if (!image_) return;
    const double t0 = NowMs();
    // Of the region being adjusted (its part on screen), else of the whole image.
    int rect[4];
    const int* r = nullptr;
    if (const FileAdjust* fa = AdjustOf(ShownPath()); fa && adjustIndex_ >= 0 && size_t(adjustIndex_) < fa->set.rois.size()) {
        if (!RoiPixelRect(fa->set.rois[size_t(adjustIndex_)], *image_, SourceWidth(), SourceHeight(), cropX_, cropY_, rect)) return;
        r = rect;
    }
    std::string err;
    if (swapReady_ && gpu_ && renderer_.Histogram(*gpu_, *image_, r, curveBins_, err)) {
        Log("curve histogram on the GPU%s: %.2f ms", r ? " (region)" : "", NowMs() - t0);
        return;
    }
    SampleHistogram(*image_, r, curveBins_);
    Log("curve histogram on the CPU%s (%s): %.2f ms", r ? " (region)" : "", err.c_str(), NowMs() - t0);
}

Curve* App::TargetCurves()
{
    FileAdjust* fa = AdjustOf(ShownPath());
    if (!fa || adjustMode_ != AdjustMode::Curve) return nullptr;
    if (adjustIndex_ < 0) return fa->set.curves;
    return size_t(adjustIndex_) < fa->set.rois.size() ? fa->set.rois[size_t(adjustIndex_)].curves : nullptr;
}

const Curve* App::TargetCurves() const
{
    return const_cast<App*>(this)->TargetCurves();
}

void App::AutoColor()
{
    if (Adjusting() || !image_ || Preview() || panning_ || selecting_ || barDrag_ >= 0 || ShownPath().empty() || !savedOver_.empty()) return;
    const std::wstring key = ToLower(ShownPath());
    FileAdjust& fa = adjusts_[key];
    AdjustSet& set = fa.set;
    const AdjustSet before = set;
    const int target = TargetRegion(set);
    if (target == -2) return;
    // From the target's own pixels, never the adjusted ones: T twice gives the same curves.
    int rect[4];
    const int* r = nullptr;
    if (target >= 0) {
        if (!RoiPixelRect(set.rois[size_t(target)], *image_, SourceWidth(), SourceHeight(), cropX_, cropY_, rect)) {
            set = before;
            return;
        }
        r = rect;
    }
    const double t0 = NowMs();
    Curve curves[kCurveCount];
    AutoCurves(*image_, r, curves);
    Curve* dst = target >= 0 ? set.rois[size_t(target)].curves : set.curves;
    const std::wstring what = std::wstring(image_->srcChannels >= 3 ? L"Auto colour" : L"Auto contrast") + (target >= 0 ? L" \u00B7 ROI" : L"");
    const bool same = std::equal(curves, curves + kCurveCount, dst);
    if (LogEnabled()) {
        std::string pts;
        for (const Curve& c : curves) {
            pts += " [";
            for (const CurvePoint& p : c.points) pts += Format("%s%.4f,%.4f", &p == c.points.data() ? "" : " ", p.x, p.y);
            pts += "]";
        }
        Log("auto colour of the %s: %.1f ms%s:%s", target >= 0 ? "region" : "image", NowMs() - t0, same ? ", no change" : "", pts.c_str());
    }
    if (same) {  // as it is already (a region made for it goes again)
        set = before;
        if (set.Empty() && !fa.history.CanUndo() && !fa.history.CanRedo()) adjusts_.erase(key);
        Toast(what + L": no change", 1200);
        return;
    }
    std::copy(curves, curves + kCurveCount, dst);
    fa.history.Record(before, set);
    cropWasLast_ = false;
    Toast(what, 1200);
    Invalidate();
}

bool App::CurveAt(int x, int y, float& u, float& v) const
{
    const float span = float(std::max(1L, adjustSquare_.right - adjustSquare_.left - 1));
    u = float(x - adjustSquare_.left) / span;
    v = float(adjustSquare_.bottom - 1 - y) / span;
    return u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f;
}

int App::CurvePointAt(int x, int y) const
{
    const Curve* curves = TargetCurves();
    if (!curves) return -1;
    const Curve& c = curves[curveChannel_];
    static const CurvePoint kEnds[2] = {{0, 0}, {1, 1}};  // a curve not made yet: its ends
    const CurvePoint* pts = c.points.empty() ? kEnds : c.points.data();
    const size_t n = c.points.empty() ? 2 : c.points.size();
    const float span = float(std::max(1L, adjustSquare_.right - adjustSquare_.left - 1));
    const float reach = 8.0f * DpiScale();
    int best = -1;
    float bestD = reach * reach;
    for (size_t i = 0; i < n; ++i) {
        const float dx = adjustSquare_.left + pts[i].x * span - float(x), dy = adjustSquare_.bottom - 1 - pts[i].y * span - float(y);
        if (dx * dx + dy * dy <= bestD) {
            bestD = dx * dx + dy * dy;
            best = int(i);
        }
    }
    return best;
}

Curve* App::EditedCurve()
{
    Curve* curves = TargetCurves();
    return curves ? &curves[curveChannel_] : nullptr;
}

// Points keep at least this far apart in x (curve units): about four pixels of the square at its usual size.
constexpr float kCurveGap = 1.0f / 128;

void App::CurvePress(int x, int y, bool right)
{
    Curve* c = EditedCurve();
    if (!c) return;
    float u, v;
    const bool inside = CurveAt(x, y, u, v);
    int hit = CurvePointAt(x, y);
    if (right) {  // a point goes; an end goes back to its corner
        if (hit < 0 || c->points.empty()) return;
        const size_t last = c->points.size() - 1;
        if (hit == 0) c->points[0] = CurvePoint{0, 0};
        else if (size_t(hit) == last) c->points[last] = CurvePoint{1, 1};
        else c->points.erase(c->points.begin() + hit);
        if (c->IsIdentity()) c->points.clear();
        curveDrag_ = -1;
        curveHot_ = CurvePointAt(x, y);
        Invalidate();
        return;
    }
    if (hit < 0 && !inside) return;
    std::vector<CurvePoint>& pts = c->points;
    if (pts.empty()) pts = {CurvePoint{0, 0}, CurvePoint{1, 1}};
    u = std::clamp(u, 0.0f, 1.0f);
    v = std::clamp(v, 0.0f, 1.0f);
    if (hit >= 0) {  // taken where it was grabbed: it does not jump to the cursor
        curveGrabU_ = pts[size_t(hit)].x - u;
        curveGrabV_ = pts[size_t(hit)].y - v;
    } else {
        // Beyond an end, that end comes to the cursor; between two points a new one, unless one is as good as
        // there already (that one comes).
        curveGrabU_ = curveGrabV_ = 0;
        if (u <= pts.front().x + kCurveGap) {
            hit = 0;
        } else if (u >= pts.back().x - kCurveGap) {
            hit = int(pts.size() - 1);
        } else {
            size_t k = 1;
            while (pts[k].x < u) ++k;  // pts[k - 1].x < u <= pts[k].x
            if (u - pts[k - 1].x < kCurveGap) hit = int(k - 1);
            else if (pts[k].x - u < kCurveGap) hit = int(k);
            else if (pts.size() >= kMaxCurvePoints) {
                Toast(L"Up to 16 points on a curve (right-click takes one away)", 1800);
                return;
            } else {
                pts.insert(pts.begin() + ptrdiff_t(k), CurvePoint{u, v});
                hit = int(k);
            }
        }
    }
    curveDrag_ = hit;
    CurveMove(x, y);
}

void App::CurveMove(int x, int y)
{
    Curve* c = EditedCurve();
    if (!c) return;
    if (curveDrag_ < 0 || size_t(curveDrag_) >= c->points.size()) {
        curveHot_ = CurvePointAt(x, y);
        Invalidate();  // the value under the cursor follows it
        return;
    }
    float u, v;
    CurveAt(x, y, u, v);
    std::vector<CurvePoint>& pts = c->points;
    const size_t i = size_t(curveDrag_), last = pts.size() - 1;
    const float lo = i == 0 ? 0.0f : pts[i - 1].x + kCurveGap, hi = i == last ? 1.0f : pts[i + 1].x - kCurveGap;
    pts[i] = CurvePoint{std::clamp(u + curveGrabU_, lo, std::max(lo, hi)), std::clamp(v + curveGrabV_, 0.0f, 1.0f)};
    curveHot_ = curveDrag_;
    Invalidate();
}

void App::DrawCurveOverlay()
{
    const Curve* curves = TargetCurves();
    if (!curves) return;
    const bool rgb = image_->srcChannels >= 3;
    const Curve& curve = curves[curveChannel_];
    Hud::CurveView cv;
    cv.bins = curveBins_;
    cv.planes = !rgb ? 1u : curveChannel_ == kCurveMaster ? 7u : 1u << (curveChannel_ - 1);
    cv.curve = &curve;
    // The composite view over channel curves (auto colour leaves its colour part there): the master works on what
    // they give, so the histogram is of that, each bin spread over the codes its range goes to.
    uint32_t through[768];
    if (rgb && curveChannel_ == kCurveMaster) {
        bool any = false;
        for (uint32_t c = 0; c < 3; ++c) {
            cv.channels[c] = &curves[kCurveRed + c];
            const Curve& k = curves[kCurveRed + c];
            const uint32_t* in = curveBins_ + c * 256;
            uint32_t* out = through + c * 256;
            if (k.Empty()) {
                std::copy(in, in + 256, out);
                continue;
            }
            any = true;
            double acc[256] = {};
            double a = k.At(0.0) * 256.0;
            for (int i = 0; i < 256; ++i) {
                const double b = k.At((i + 1) / 256.0) * 256.0, lo = std::clamp(std::min(a, b), 0.0, 255.999), hi = std::clamp(std::max(a, b), 0.0, 255.999);
                if (hi - lo < 1e-6) acc[int(lo)] += in[i];
                else
                    for (int j = int(lo); j <= int(hi); ++j) acc[j] += in[i] * (std::min(hi, j + 1.0) - std::max(lo, double(j))) / (hi - lo);
                a = b;
            }
            for (int j = 0; j < 256; ++j) out[j] = uint32_t(acc[j] + 0.5);
        }
        if (any) cv.bins = through;
    }
    static const float kInk[kCurveCount][3] = {{1, 1, 1}, {1, 0.45f, 0.45f}, {0.45f, 1, 0.45f}, {0.55f, 0.7f, 1}};
    std::copy(kInk[curveChannel_], kInk[curveChannel_] + 3, cv.rgb);
    cv.hot = curveHot_;
    static const wchar_t* const kName[kCurveCount] = {L"RGB", L"Red", L"Green", L"Blue"};
    cv.title = std::wstring(adjustIndex_ >= 0 ? L"ROI curve" : L"Curve") + (rgb ? L" \u00B7 " + std::wstring(kName[curveChannel_]) : L"");
    // In -> out in the image's own units: of the point under the cursor (or dragged), else of the cursor's column.
    double in = -1, out = 0;
    if (curveHot_ >= 0 && size_t(curveHot_) < curve.points.size()) {
        in = curve.points[size_t(curveHot_)].x;
        out = curve.points[size_t(curveHot_)].y;
    } else if (float u, v; CurveAt(mouse_.x, mouse_.y, u, v)) {
        in = u;
        out = curve.At(u);
    }
    if (in >= 0) {
        const double nominal = image_->NominalMax();
        wchar_t buf[96];
        if (image_->type == PixelType::F32) swprintf(buf, 96, L"%.3f \u2192 %.3f", in * nominal, out * nominal);
        else swprintf(buf, 96, L"%.0f \u2192 %.0f", std::floor(in * nominal + 0.5), std::floor(out * nominal + 0.5));
        cv.value = buf;
    }
    hud_.CurveOverlay(adjustSquare_, cv);
}

// Ctrl+Z: the last adjustment, or the crop when it was the last thing done (or no adjustment can be undone).
void App::UndoAdjust()
{
    FileAdjust* fa = AdjustOf(ShownPath());
    const bool hasStep = fa && fa->history.CanUndo();
    if (original_ && (cropWasLast_ || !hasStep)) { UndoCrop(); return; }
    if (hasStep && fa->history.Undo(fa->set)) {
        cropWasLast_ = false;
        Invalidate();
    }
}

void App::RedoAdjust()
{
    FileAdjust* fa = AdjustOf(ShownPath());
    if (fa && fa->history.Redo(fa->set)) {
        cropWasLast_ = false;
        Invalidate();
    }
}

// All Clear: every adjustment of the file, as one undoable step.
void App::ClearAdjust()
{
    FileAdjust* fa = AdjustOf(ShownPath());
    if (!fa || fa->set.Empty()) return;
    const AdjustSet before = fa->set;
    fa->set = AdjustSet{};
    fa->history.Record(before, fa->set);
    cropWasLast_ = false;
    Toast(L"Adjustments cleared (Ctrl+Z to undo)", 1500);
    Invalidate();
}

// The image for the CPU (GDI) display, which has no shader: the adjustment is baked into a copy, made again
// only when the image or its adjustment changes; a view turned or flipped gets a copy in that orientation (the
// view's origin and zoom place the image as shown). The GPU display never calls this.
const Image* App::GdiImage()
{
    const Image* base = GdiAdjustedImage();
    const int o = view_.orientation;
    if (!base || o == 1) return base;
    if (!gdiOriented_ || gdiOrientedFor_.lock() != image_ || gdiOrientedFrom_ != base || gdiOrientedAs_ != o) {
        gdiOriented_ = OrientedImage(*base, o);
        gdiOrientedFor_ = image_;
        gdiOrientedFrom_ = base;
        gdiOrientedAs_ = o;
    }
    return gdiOriented_.get();
}

const Image* App::GdiAdjustedImage()
{
    const FileAdjust* fa = AdjustOf(ShownPath());
    if (!image_ || !fa || fa->set.Empty()) return image_.get();
    if (gdiAdjustedFor_.lock() != image_ || !(gdiAdjustedSet_ == fa->set)) {
        gdiOriented_.reset();  // made from the copy before
        gdiAdjusted_ = CropImage(*image_, 0, 0, image_->width, image_->height);
        if (gdiAdjusted_) {
            gdiAdjusted_->scale = image_->scale;  // a preview stays one (it is drawn at view_.zoom * scale)
            gdiAdjusted_->fullWidth = image_->fullWidth;
            gdiAdjusted_->fullHeight = image_->fullHeight;
            ApplyAdjust(*gdiAdjusted_, fa->set, cropX_, cropY_, SourceWidth(), SourceHeight());
        }
        gdiAdjustedFor_ = image_;
        gdiAdjustedSet_ = fa->set;
    }
    return gdiAdjusted_ ? gdiAdjusted_.get() : image_.get();
}

// ---------------------------------------------------------------------------------------------- HUD text
std::wstring App::StatusLeft() const
{
    std::wstring s;
    if (files_.size() > 1) s += L"[" + std::to_wstring(index_ + 1) + L"/" + std::to_wstring(files_.size()) + L"]  ";
    if (!currentPath_.empty()) s += FileNameOf(currentPath_);
    if (shown_ && shown_->path != CurrentSource()) s += L"   (loading…)";
    if (image_) {
        s += L"   " + std::to_wstring(image_->FullWidth()) + L"×" + std::to_wstring(image_->FullHeight()) + L"  " + TypeText(*image_);
        if (image_->IsPreview()) s += L"   (preview 1/" + std::to_wstring(image_->scale) + L", decoding full resolution…)";
        s += AnimText();
        s += PageText();
        if (view_.orientation != 1) s += L"   " + std::wstring(OrientationShort(view_.orientation));
        if (ColorMapped()) s += L"   " + std::wstring(ColorMapLabel(ColorMap(view_.colorMap)));
        s += L"   " + W(image_->format);
        if (image_->color.Managed()) {
            s += L"   " + W(ColorShortName(image_->color));
            if (!view_.colorManage) s += L", raw signal";
            else if (renderer_.Output().hdr) s += L", HDR display";
            else s += image_->color.IsHdr() ? L", tone-mapped" : L" → sRGB";
        }
        if (!image_->decoder.empty()) {
            wchar_t buf[96];
            swprintf(buf, 96, L"   %hs %.0f ms", image_->decoder.c_str(), image_->decodeMs + image_->inflateMs);
            s += buf;
        }
    }
    return s;
}

std::wstring App::StatusRight() const
{
    std::wstring s;
    int ix, iy;
    if (image_ && ScreenToImage(mouse_.x, mouse_.y, ix, iy)) {
        const Image& img = *image_;
        s += L"(" + std::to_wstring(ix) + L", " + std::to_wstring(iy) + L")  ";
        if (img.srcChannels <= 2) {
            s += FormatSample(img, img.Sample(uint32_t(ix), uint32_t(iy), 0));
            if (img.srcChannels == 2) s += L"  A " + FormatSample(img, img.Sample(uint32_t(ix), uint32_t(iy), 1));
        } else {
            s += L"R " + FormatSample(img, img.Sample(uint32_t(ix), uint32_t(iy), 0)) + L"  G " + FormatSample(img, img.Sample(uint32_t(ix), uint32_t(iy), 1)) +
                 L"  B " + FormatSample(img, img.Sample(uint32_t(ix), uint32_t(iy), 2));
            if (img.srcChannels == 4) s += L"  A " + FormatSample(img, img.Sample(uint32_t(ix), uint32_t(iy), 3));
        }
        s += L"   ";
    }
    s += AdjustSummary();
    if (hasRoi_) s += L"ROI " + std::to_wstring(roiX1_ - roiX0_) + L"\u00D7" + std::to_wstring(roiY1_ - roiY0_) + L"   ";
    static const wchar_t* kCh[] = {L"", L"[R] ", L"[G] ", L"[B] ", L"[A] "};
    s += kCh[std::min(view_.channelMode, 4u)];
    if (levelsMode_ == 1 || (image_ && image_->type == PixelType::F32)) {
        wchar_t buf[64];
        swprintf(buf, 64, L"[%.4g..%.4g] ", view_.lo[0], view_.hi[0]);
        s += buf;
    }
    wchar_t z[32];
    swprintf(z, 32, view_.zoom >= 1 ? L"%.0f%%" : L"%.1f%%", view_.zoom * 100);
    s += z;
    return s;
}

std::wstring App::InfoText() const
{
    std::wstring s;
    wchar_t buf[512];
    s += L"File      " + currentPath_ + L"\n";
    if (image_) {
        const Image& img = *image_;
        swprintf(buf, 512, L"Size      %u × %u   %s   (%u stored ch)\n", img.width, img.height, TypeText(img).c_str(), img.channels);
        s += buf;
        s += L"Format    " + W(img.format) + (img.details.empty() ? L"" : L"  -  " + W(img.details)) + L"\n";
        s += L"Decoder   " + W(img.decoder) + L"\n";
        s += L"Color     " + W(ColorDescription(img.color)) + L"\n";
        if (img.color.Managed()) {
            const OutputInfo& out = renderer_.Output();
            const ColorTransform ct = MakeColorTransform(img, out);
            if (!view_.colorManage)
                swprintf(buf, 512, L"Tone map  off: auto levels show the raw signal (L: colour-managed view)\n");
            else if (ct.toneMap)
                swprintf(buf, 512, L"Tone map  content peak %.0f cd/m² -> %.0f cd/m² %s (BT.2390 EETF on maxRGB)\n", ct.srcPeak,
                    ct.dstPeak, out.hdr ? L"display peak" : L"= SDR white");
            else
                swprintf(buf, 512, L"Tone map  none: content peak %.0f cd/m² fits %.0f cd/m²\n", ct.srcPeak, ct.dstPeak);
            s += buf;
            if (out.hdr) {
                swprintf(buf, 512, L"Output    HDR scRGB (FP16), display peak %.0f cd/m², SDR white %.0f cd/m²\n", out.peakNits, out.sdrWhiteNits);
                s += buf;
            }
        }
        swprintf(buf, 512, L"File      %.2f MB   pixels %.1f MB\n", img.fileBytes / 1048576.0, img.TotalBytes() / 1048576.0);
        s += buf;
        swprintf(buf, 512, L"Timing    read %.1f  gunzip %.1f  decode %.1f  upload %.1f ms\n", img.readMs, img.inflateMs, img.decodeMs, img.uploadMs);
        s += buf;
        if (gpu_ && gpu_->streamed) {
            const uint64_t tiles = gpu_->residentBytes.load(std::memory_order_relaxed);
            swprintf(buf, 512, L"GPU       %.1f MB streamed in %u px tiles (coarse levels %.1f + tiles %.1f), budget %.0f MB\n",
                (gpu_->pinnedBytes + tiles) / 1048576.0, gpu_->tileSize, gpu_->pinnedBytes / 1048576.0, tiles / 1048576.0,
                renderer_.StreamBudget() / 1048576.0);
            s += buf;
        } else if (gpu_) {
            swprintf(buf, 512, L"GPU       %.1f MB\n", (gpu_->bytes + gpu_->mipBytes.load(std::memory_order_relaxed)) / 1048576.0);
            s += buf;
        }
        if (img.animated) {
            const uint32_t count = player_.Active() && player_.FrameCount() ? player_.FrameCount() : shown_ && shown_->image ? shown_->image->frameCount : 0;
            const uint32_t loops = player_.Active() ? player_.Loops() : 0;
            std::wstring frames = count ? std::to_wstring(count) : L"?";
            swprintf(buf, 512, L"Animation frame %u/%s   %.0f ms   file loops: %s   %s\n", animIndex_ + 1, frames.c_str(), animDelay_,
                loops ? std::to_wstring(loops).c_str() : L"forever", !player_.Active() ? L"stopped" : animPaused_ ? L"paused" : L"playing");
            s += buf;
            if (player_.Active() && !player_.Error().empty()) s += L"          cannot play: " + W(player_.Error()) + L"\n";
        }
        if (img.statsValid) {
            if (img.srcChannels <= 2) swprintf(buf, 512, L"Range     %.6g .. %.6g\n", img.minV[0], img.maxV[0]);
            else swprintf(buf, 512, L"Range     R %.6g..%.6g  G %.6g..%.6g  B %.6g..%.6g\n", img.minV[0], img.maxV[0], img.minV[1], img.maxV[1], img.minV[2], img.maxV[2]);
            s += buf;
        }
        swprintf(buf, 512, L"Display   window %.6g .. %.6g   %s\n", view_.lo[0], view_.hi[0], levelsMode_ ? L"auto" : L"full bit depth");
        s += buf;
        if (const FileAdjust* fa = AdjustOf(ShownPath()); fa && !fa->set.Empty()) {
            const AdjustSet& set = fa->set;
            s += L"Adjust    " + (set.base.IsIdentity() ? std::wstring(L"image unchanged") : L"image " + AdjustText(set.base)) +
                 L"   (B + mouse, Ctrl+Z undo, Ctrl+R clear)\n";
            if (set.HasCurve()) {
                static const wchar_t* const kName[kCurveCount] = {L"master", L"R", L"G", L"B"};
                std::wstring line = L"          " + CurveText(set.curves) + L"  ";
                for (uint32_t c = 0; c < kCurveCount; ++c)
                    if (!set.curves[c].Empty()) line += L"  " + std::wstring(kName[c]) + L" " + std::to_wstring(set.curves[c].points.size()) + L" points";
                s += line + L"   (C + drag)\n";
            }
            for (size_t i = 0; i < set.rois.size(); ++i) {
                const int x0 = int(std::floor(set.rois[i].x0 * SourceWidth() + 0.5)), y0 = int(std::floor(set.rois[i].y0 * SourceHeight() + 0.5));
                const int x1 = int(std::floor(set.rois[i].x1 * SourceWidth() + 0.5)), y1 = int(std::floor(set.rois[i].y1 * SourceHeight() + 0.5));
                swprintf(buf, 512, L"          ROI %zu  (%d, %d) %d\u00D7%d   %s\n", i + 1, x0, y0, x1 - x0, y1 - y0, RoiAdjustText(set.rois[i]).c_str());
                s += buf;
            }
        }
    }
    swprintf(buf, 512, L"GPU       %hs\n", renderer_.AdapterName().c_str());
    s += buf;
    if (!settings_.gpuDecode) {
        s += L"J2K GPU   off (Config > GPU codec)\n";
    } else {
        s += L"J2K GPU   " + W(nvj2k::StatusText()) + L"\n";
        if (const std::string load = gpuload::StatusText(); !load.empty()) s += L"J2K load  " + W(load) + L"\n";
    }
    swprintf(buf, 512, L"Cache     %zu images, %.0f MB\n", const_cast<Loader&>(loader_).CachedCount(), const_cast<Loader&>(loader_).CachedBytes() / 1048576.0);
    s += buf;
    swprintf(buf, 512, L"Startup   first frame %.0f ms after launch", firstPaintMs_);
    s += buf;
    return s;
}

// ---------------------------------------------------------------------------------------------- render
bool App::TakeShot()
{
    // Waits for the full-resolution image, applies the requested view once, captures, exits.
    if (!image_ || image_->IsPreview() || !shown_ || !shown_->done || shown_->path != CurrentSource()) return false;
    if (shot_.page > 1 && page_ + 1 != shot_.page) {
        // --page: that page first (how many there are is known once the first one is on screen)
        if (shot_.page <= pageCount_) {
            ShowPage(shot_.page - 1);
            return false;
        }
        Log("shot: --page %u, but the file has %u page(s)", shot_.page, std::max(pageCount_, 1u));
        shot_.page = 0;
    }
    static bool applied = false;
    if (!applied) {
        if ((!shot_.saveAs.empty() || shot_.curveOverlay) && !gpu_) return false;  // baked / histogram on the GPU: wait for its copy
        applied = true;
        if (shot_.orient >= 1 && shot_.orient <= 8) SetOrientation(shot_.orient);
        if (shot_.colorMap >= 0 && uint32_t(shot_.colorMap) < kColorMapCount) view_.colorMap = uint32_t(shot_.colorMap);
        view_.channelMode = shot_.channel;
        levelsMode_ = shot_.autoLevels ? 1 : 0;
        ResetLevels();
        colorBar_ = shot_.colorBar;
        if (shot_.clipHighOn) SetClipMark(1, true, ClipMarkValue(shot_.clipHigh));
        if (shot_.clipLowOn) SetClipMark(0, true, ClipMarkValue(shot_.clipLow));
        showInfo_ = shot_.info;
        showHelp_ = shot_.help;
        if (shot_.crop[2] > 0) {  // as right-drag + C: what follows speaks of the crop
            hasRoi_ = true;
            roiX0_ = shot_.crop[0]; roiY0_ = shot_.crop[1];
            roiX1_ = roiX0_ + shot_.crop[2]; roiY1_ = roiY0_ + shot_.crop[3];
            CropToSelection();
        }
        if (shot_.roi[0] >= 0) {
            hasRoi_ = true;
            roiX0_ = shot_.roi[0]; roiY0_ = shot_.roi[1]; roiX1_ = shot_.roi[2]; roiY1_ = shot_.roi[3];
        }
        // The rectangles of the options are pixels of the image on screen; an adjustment keeps them relative to the
        // uncropped file, as the gesture does.
        const auto region = [&](int x0, int y0, int x1, int y1, const Adjust& a) {
            const double w = SourceWidth(), h = SourceHeight();
            return RoiAdjust{float((cropX_ + x0) / w), float((cropY_ + y0) / h), float((cropX_ + x1) / w), float((cropY_ + y1) / h), a};
        };
        if (!shot_.curves[0].empty() || !shot_.curves[1].empty() || !shot_.curves[2].empty() || !shot_.curves[3].empty()) {
            FileAdjust& fa = adjusts_[ToLower(ShownPath())];
            for (uint32_t c = 0; c < kCurveCount; ++c)
                if (!shot_.curves[c].empty() && !ParseCurve(shot_.curves[c], fa.set.curves[c]))
                    Log("shot: cannot read curve %u \"%s\" (x,y;x,y;... in 0..1)", c, WideToUtf8(shot_.curves[c]).c_str());
        }
        if (shot_.hasAdjust || !shot_.roiAdjusts.empty() || shot_.adjustOverlay) {
            FileAdjust& fa = adjusts_[ToLower(ShownPath())];
            if (shot_.hasAdjust) {
                const Adjust adj{shot_.adjust[0], shot_.adjust[1], shot_.adjust[2], shot_.adjust[3]};
                if (shot_.roi[0] >= 0)  // --adjust / --color with --roi: the adjustment of that region
                    fa.set.rois.push_back(region(roiX0_, roiY0_, roiX1_, roiY1_, adj));
                else fa.set.base = adj;
            }
            for (const std::wstring& spec : shot_.roiAdjusts) {
                RoiAdjust r;
                if (ParseRoiAdjust(spec, image_->width, image_->height, r)) {
                    const auto px = [&](float n, uint32_t size) { return int(n * size + 0.5f); };
                    fa.set.rois.push_back(region(px(r.x0, image_->width), px(r.y0, image_->height),
                                                px(r.x1, image_->width), px(r.y1, image_->height), r.adj));
                }
            }
            if (shot_.adjustOverlay) {  // the square and rulers as they look while B or N is held
                adjustMode_ = shot_.colorOverlay ? AdjustMode::Color : AdjustMode::Tone;
                adjustSquare_ = AdjustSquare();
                adjustStart_ = Adjust{shot_.adjustStart[0], shot_.adjustStart[1], shot_.adjustStart[2], shot_.adjustStart[3]};
                adjustIndex_ = shot_.adjustOverlayRegion ? int(fa.set.rois.size()) - 1 : -1;
            }
        }
        if (!shot_.roiCurves.empty()) {
            FileAdjust& fa = adjusts_[ToLower(ShownPath())];
            for (const std::wstring& spec : shot_.roiCurves) {
                RoiAdjust r;
                uint32_t c = 0;
                if (!ParseRoiCurve(spec, image_->width, image_->height, r, c)) {
                    Log("shot: cannot read region curve \"%s\" (x0,y0,x1,y1:m|r|g|b:x,y;...)", WideToUtf8(spec).c_str());
                    continue;
                }
                const auto px = [&](float n, uint32_t size) { return int(n * size + 0.5f); };
                RoiAdjust g = region(px(r.x0, image_->width), px(r.y0, image_->height), px(r.x1, image_->width), px(r.y1, image_->height), Adjust{});
                auto same = std::find_if(fa.set.rois.rbegin(), fa.set.rois.rend(), [&](const RoiAdjust& o) {
                    return o.x0 == g.x0 && o.y0 == g.y0 && o.x1 == g.x1 && o.y1 == g.y1;
                });
                if (same != fa.set.rois.rend()) {
                    same->curves[c] = r.curves[c];
                } else {
                    g.curves[c] = r.curves[c];
                    fa.set.rois.push_back(g);
                }
            }
        }
        if (shot_.autoColor) AutoColor();  // as T (with --roi: of that region)
        if (shot_.curveOverlay) {  // as while C is held, over the channel shown (with --roi: of that region)
            AdjustSet& set = adjusts_[ToLower(ShownPath())].set;
            adjustIndex_ = TargetRegion(set);
            if (adjustIndex_ == -2) adjustIndex_ = -1;
            adjustMode_ = AdjustMode::Curve;
            adjustSquare_ = AdjustSquare();
            curveChannel_ = image_->srcChannels >= 3 && view_.channelMode >= 1 && view_.channelMode <= 3 ? view_.channelMode : uint32_t(kCurveMaster);
            CurveHistogram();
        }
        if (!shot_.saveAs.empty()) {
            std::string err;
            std::wstring note;
            const bool ok = WriteOutput(shot_.saveAs, 0, SelectionImage(), err, note);
            Log("shot save %s: %s%s", WideToUtf8(shot_.saveAs).c_str(), ok ? "saved" : err.c_str(), WideToUtf8(note).c_str());
        }
        if (shot_.zoom > 0) {
            const double cx = shot_.cx >= 0 ? shot_.cx : image_->width * 0.5, cy = shot_.cy >= 0 ? shot_.cy : image_->height * 0.5;
            view_.zoom = shot_.zoom;
            view_.originX = view_.originY = 0;
            double sx, sy;
            ImageToWindow(cx, cy, sx, sy);
            view_.originX = clientW_ * 0.5 - sx;
            view_.originY = clientH_ * 0.5 - sy;
            autoFit_ = false;
            ClampView();
        }
        mouse_ = POINT{clientW_ / 2, clientH_ / 2};
    }
    return true;
}

// HDR images on an HDR monitor get an FP16 scRGB swap chain; everything else (and every SDR monitor) stays on the
// BGRA8 one. The monitor is only queried while an HDR image is on screen.
void App::UpdateOutput()
{
    const bool hdrImage = image_ && image_->color.IsHdr() && view_.colorManage;
    if (hdrImage && !displayQueried_) {
        renderer_.QueryDisplay();
        displayQueried_ = true;
    }
    renderer_.SetHdrOutput(hdrImage);
    const OutputInfo& out = renderer_.Output();
    hud_.SetWhiteScale(out.hdr ? out.sdrWhiteNits / kScRgbUnit : 0.0f);
}

void App::Render()
{
    const double frameStart = LogEnabled() ? NowMs() : 0;  // --log: where a slow frame spent its time
    double frameImage = 0, frameOverlay = 0;
    if (image_ && !gpu_ && shown_ && !original_) gpu_ = loader_.EnsureGpu(shown_, shownIsPreview_);
    // (savedOver_: the shot waits until a file saved over itself is back on screen)
    const bool shooting = !shot_.out.empty() && swapReady_ && TakeShot() && savedOver_.empty();
    UpdateOutput();
    if (clientW_ > 0 && clientH_ > 0) renderer_.Resize(UINT(clientW_), UINT(clientH_));  // no-op unless a resize was missed or failed
    const uint32_t bg = BackgroundColor(background_);
    renderer_.BeginFrame(float((bg >> 16) & 0xFF) / 255, float((bg >> 8) & 0xFF) / 255, float(bg & 0xFF) / 255);
    // Brightness / contrast of the file on screen, if any: applied by the image shader (what a save bakes in).
    const FileAdjust* adjustFile = AdjustOf(ShownPath());
    AdjustConstants adjustConstants;
    const AdjustConstants* adjust = nullptr;
    CurveTable* curveTable = nullptr;
    if (adjustFile && adjustFile->set.AnyCurve()) {
        if (!curveTable_) curveTable_ = std::make_unique<CurveTable>();
        curveTable = curveTable_.get();
    }
    if (adjustFile && image_ &&
        FillAdjustConstants(adjustConstants, adjustFile->set, *image_, SourceWidth(), SourceHeight(), cropX_, cropY_, curveTable))
        adjust = &adjustConstants;
    if (image_ && gpu_) {
        renderer_.DrawImage(*gpu_, *image_, view_, adjust, curveTable);
        if (renderer_.StreamPending()) Invalidate();  // tiles of a streamed image still to come: the next frame
    }
    if (frameStart) frameImage = NowMs();
    if (hud_.Begin()) {
        // While B or N is held (C with a selection), every adjusted region of the file is outlined; the one being
        // adjusted stands out.
        if (Adjusting() && (adjustMode_ != AdjustMode::Curve || adjustIndex_ >= 0) && adjustFile && image_) {
            for (size_t i = 0; i < adjustFile->set.rois.size(); ++i) {
                int p[4];
                if (!RoiPixelRect(adjustFile->set.rois[i], *image_, SourceWidth(), SourceHeight(), cropX_, cropY_, p)) continue;
                float r[4];
                ImageRectToWindow(p[0], p[1], p[2], p[3], r);
                hud_.AdjustRegion(r[0], r[1], r[2], r[3], RoiAdjustText(adjustFile->set.rois[i]), int(i) == adjustIndex_);
            }
        }
        if (hasRoi_ && image_) {
            float r[4];
            ImageRectToWindow(roiX0_, roiY0_, roiX1_, roiY1_, r);
            const float x0 = r[0], y0 = r[1], x1 = r[2], y1 = r[3];
            std::wstring label = L"(" + std::to_wstring(roiX0_) + L", " + std::to_wstring(roiY0_) + L")  " +
                                 std::to_wstring(roiX1_ - roiX0_) + L"×" + std::to_wstring(roiY1_ - roiY0_);
            hud_.Selection(x0, y0, x1, y1, label);
        }
        if (currentPath_.empty()) {
            hud_.CenterMessage(L"Drop an image here or press Ctrl+O\nF1 for help", false);
        } else if (shown_ && shown_->path == CurrentSource() && !shown_->image) {
            hud_.CenterMessage(L"Cannot open " + FileNameOf(currentPath_) + L"\n" + W(shown_->error), true);
        } else if (!image_) {
            hud_.CenterMessage(L"Loading " + FileNameOf(currentPath_) + L"…", false);
        }
        if (showStatus_ && !sizing_) hud_.StatusBar(StatusLeft(), StatusRight());
        infoBottom_ = showInfo_ ? hud_.Panel(InfoText(), 0, true).bottom : 0.0f;
        DrawColorBar();
        if (showHelp_) hud_.Panel(kHelp, 2, true);
        if (adjustMode_ == AdjustMode::Curve && adjustFile && image_) {
            DrawCurveOverlay();
        } else if (Adjusting() && adjustFile) {
            const std::vector<RoiAdjust>& rois = adjustFile->set.rois;
            const Adjust a = adjustIndex_ >= 0 && size_t(adjustIndex_) < rois.size() ? rois[size_t(adjustIndex_)].adj : adjustFile->set.base;
            if (adjustMode_ == AdjustMode::Color)
                hud_.AdjustOverlay(adjustSquare_, a.saturation, a.temperature, L'S', L'T');
            else
                hud_.AdjustOverlay(adjustSquare_, a.contrast, a.brightness, L'C', L'B');
        }
        const double now = NowMs();
        if (!toast_.empty() && now < toastUntil_) hud_.Toast(toast_, float(std::min(1.0, (toastUntil_ - now) / 300.0)));
        hud_.End();
    }
    if (frameStart) frameOverlay = NowMs();
    if (shooting && gpu_ && !renderer_.StreamPending()) {
        if (shot_.copy) CopySelection();
        std::vector<uint8_t> rgb;
        UINT w = 0, h = 0;
        if (shot_.gdi) {
            // The CPU (first-frame) renderer instead of the GPU frame: image only, no overlay.
            const double t0 = NowMs();
            RenderViewBGRA(*GdiImage(), view_, clientW_, clientH_, bg, gdiBuffer_);
            Log("gdi frame %dx%d: %.1f ms", clientW_, clientH_, NowMs() - t0);
            w = UINT(clientW_);
            h = UINT(clientH_);
            rgb.resize(size_t(w) * h * 3);
            for (size_t i = 0, n = size_t(w) * h; i < n; ++i) {
                const uint32_t p = gdiBuffer_[i];
                rgb[i * 3] = uint8_t(p >> 16);
                rgb[i * 3 + 1] = uint8_t(p >> 8);
                rgb[i * 3 + 2] = uint8_t(p);
            }
        }
        std::vector<float> scRgb;
        if (shot_.gdi || renderer_.CaptureBackBuffer(rgb, w, h, &scRgb)) {
            if (!scRgb.empty()) {
                // HDR output: also the raw linear scRGB values (uint32 width, height, then float RGB rows).
                Buffer raw;
                raw.Resize(8 + scRgb.size() * sizeof(float));
                const uint32_t dims[2] = {w, h};
                std::memcpy(raw.data(), dims, 8);
                std::memcpy(raw.data() + 8, scRgb.data(), scRgb.size() * sizeof(float));
                std::string err;
                WriteWholeFile(shot_.out + L".scrgb", raw.data(), raw.size(), err);
            }
            Image img;
            img.Allocate(w, h, 3, PixelType::U8, 8);
            for (size_t i = 0, n = size_t(w) * h; i < n; ++i) {
                std::memcpy(img.pixels.data() + i * 4, rgb.data() + i * 3, 3);
                img.pixels.data()[i * 4 + 3] = 255;
            }
            Buffer png;
            std::string err;
            if (EncodePng(img, png, err)) WriteWholeFile(shot_.out, png.data(), png.size(), err);
            Log("shot saved: %s", WideToUtf8(shot_.out).c_str());
        }
        TerminateProcess(GetCurrentProcess(), 0);
    }
    renderer_.Present();
    if (panning_ && panLog_.start) {
        const double now = NowMs();
        panLog_.maxGap = std::max(panLog_.maxGap, now - panLog_.last);
        panLog_.last = now;
        ++panLog_.frames;
    }
    if (frameStart) {
        // Present waits for the display to take the frame before: up to one refresh of it is no delay.
        const double now = NowMs();
        if (now - frameStart > 50 || frameOverlay - frameStart > 20)
            Log("slow frame: %.1f ms (image %.1f, overlay %.1f, present %.1f)", now - frameStart, frameImage - frameStart,
                frameOverlay - frameImage, now - frameOverlay);
    }
}

// ---------------------------------------------------------------------------------------------- input
unsigned App::KeyMods()
{
    return (GetKeyState(VK_CONTROL) < 0 ? Keymap::Ctrl : 0) | (GetKeyState(VK_SHIFT) < 0 ? Keymap::Shift : 0) | (GetKeyState(VK_MENU) < 0 ? Keymap::Alt : 0);
}

void App::OnKey(WPARAM vk)
{
    // Every key is a command: menu items and the [Instance] list, both with the keys of deneb_keys.ini.
    const uint32_t id = keymap_.Find(uint32_t(vk), KeyMods());
    if (!id) return;
    if (id == IDM_FILTER) SetFilter(view_.filter == ZoomFilter::Nearest ? lastSmooth_ : ZoomFilter::Nearest);  // its key toggles
    else if (!OnWindowMenu(id)) DoCommand(id);
}

void App::DoCommand(uint32_t id)
{
    const POINT a = ZoomAnchor();
    switch (id) {
    case IDC_NEXT: Navigate(index_ + 1); break;
    case IDC_PREV: Navigate(index_ - 1); break;
    case IDC_FIRST: Navigate(0); break;
    case IDC_LAST: Navigate(int(files_.size()) - 1); break;
    case IDC_SCROLL_UP: view_.originY += clientH_ * 0.15; ClampView(); Invalidate(); break;
    case IDC_SCROLL_DOWN: view_.originY -= clientH_ * 0.15; ClampView(); Invalidate(); break;
    case IDC_ZOOM_IN: ZoomStep(+1, a.x, a.y); break;
    case IDC_ZOOM_OUT: ZoomStep(-1, a.x, a.y); break;
    case IDC_LEVELS:
        levelsMode_ ^= 1;
        ResetLevels();
        Toast(levelsMode_ ? L"Levels: auto (min..max)" : L"Levels: full bit depth", 1100);
        Invalidate();
        break;
    case IDC_PAUSE: TogglePlay(); break;
    case IDC_FRAME_NEXT: case IDC_PAGE_NEXT: StepPageOrFrame(+1); break;
    case IDC_FRAME_PREV: case IDC_PAGE_PREV: StepPageOrFrame(-1); break;
    case IDC_FRAME_FIRST: GoToFirstOrLast(false); break;
    case IDC_FRAME_LAST: GoToFirstOrLast(true); break;
    case IDC_COPY: CopySelection(); break;
    case IDC_COPY_PATH:
        if (!currentPath_.empty() && OpenClipboard(hwnd_)) {
            EmptyClipboard();
            HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (currentPath_.size() + 1) * sizeof(wchar_t));
            if (h) { std::memcpy(GlobalLock(h), currentPath_.c_str(), (currentPath_.size() + 1) * sizeof(wchar_t)); GlobalUnlock(h); SetClipboardData(CF_UNICODETEXT, h); }
            CloseClipboard();
            Toast(L"Copied path");
        }
        break;
    case IDC_CROP: CropToSelection(); break;
    case IDC_UNDO: UndoAdjust(); break;
    case IDC_REDO: RedoAdjust(); break;
    case IDC_CLEAR_ADJUST: ClearAdjust(); break;
    case IDC_AUTO_COLOR: AutoColor(); break;
    case IDC_OPEN_EXTERNAL: OpenExternal(); break;
    case IDC_CLOSE: PostMessageW(hwnd_, WM_CLOSE, 0, 0); break;
    case IDC_SELECT_ALL:
        if (image_ && !Preview()) { hasRoi_ = true; roiX0_ = roiY0_ = 0; roiX1_ = int(image_->width); roiY1_ = int(image_->height); Invalidate(); }
        break;
    case IDC_CH_COMPOSITE: case IDC_CH_RED: case IDC_CH_GREEN: case IDC_CH_BLUE: case IDC_CH_ALPHA:
        view_.channelMode = id - IDC_CH_COMPOSITE;
        Invalidate();
        break;
    case IDC_DELETE: DeleteCurrent(); break;
    case IDC_CANCEL:
        if (showHelp_) showHelp_ = false;
        else if (hasRoi_) hasRoi_ = false;
        else if (fullscreen_) ToggleFullscreen();
        else PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        Invalidate();
        break;
    default:
        if (id >= IDC_ZOOM_200 && id <= IDC_ZOOM_12800) ZoomAt(double(2 << (id - IDC_ZOOM_200)), a.x, a.y);
        break;
    }
}

// ---------------------------------------------------------------------------------------------- preferences
void App::SetFilter(ZoomFilter f)
{
    view_.filter = f;
    if (f != ZoomFilter::Nearest) lastSmooth_ = f;
    Remember(L"filter");
    Toast(std::wstring(L"Zoom filter: ") + FilterLabel(f), 1100);
    Invalidate();
}

void App::SetGrid(bool on)
{
    view_.grid = on;
    Remember(L"grid");
    Toast(on ? L"Pixel grid on" : L"Pixel grid off", 900);
    Invalidate();
}

void App::SetValues(bool on)
{
    view_.values = on;
    Remember(L"values");
    Toast(on ? L"Pixel values on" : L"Pixel values off", 900);
    Invalidate();
}

void App::SetInfo(bool on)
{
    showInfo_ = on;
    Remember(L"info");
    Invalidate();
}

void App::SetStatusPanel(bool on)
{
    showStatus_ = on;
    Remember(L"status-panel");
    Toast(on ? L"Status panel on" : L"Status panel off (Tab shows it again)", 1100);
    Invalidate();
}

void App::SetBackground(Background b)
{
    background_ = b;
    Remember(L"background");
    Toast(std::wstring(L"Background: ") + BackgroundLabel(b), 900);
    Invalidate();
}

void App::SetWheelStep(double step)
{
    wheelStep_ = step;
    Remember(L"wheel-zoom");
    std::wstring label;
    for (uint32_t i = 0; i < kWheelCount; ++i)
        if (kWheelSteps[i] == step) label = kWheelLabels[i];
    Toast(L"Wheel zoom: " + label, 1100);
}

void App::SetGpuDecode(bool on)
{
    settings_.gpuDecode = on;
    loader_.SetGpuDecode(on);
    Remember(L"gpu-decode");
    if (on && swapReady_) WarmUpJpeg2000();
    Toast(on ? L"GPU codec on: JPEG 2000 decodes on the GPU, .jph saves straight from GPU memory"
             : L"GPU codec off: JPEG 2000 decodes on the CPU, .jph saves with OpenJPH", 2200);
    Invalidate();
}

void App::SetConfirmDelete(bool on)
{
    settings_.confirmDelete = on;
    Remember(L"confirm-delete");
    Toast(on ? L"Delete asks before moving a file to the Recycle Bin" : L"Delete moves files to the Recycle Bin without asking", 1500);
}

// Preferences stick as soon as they change, from a key or the menu; only the changed key is written.
void App::Remember(const wchar_t* key)
{
    settings_.filter = view_.filter;
    settings_.grid = view_.grid;
    settings_.values = view_.values;
    settings_.info = showInfo_;
    settings_.statusPanel = showStatus_;
    settings_.background = background_;
    settings_.wheelStep = wheelStep_;
    if (shot_.out.empty()) settings_.Save(key);
}

void App::BuildWindowMenu()
{
    HMENU sys = GetSystemMenu(hwnd_, FALSE);
    if (!sys || configMenu_) return;
    // Every item is a command whose keys deneb_keys.ini names ([section] item=keys); the menu shows the first one.
    static const wchar_t kFilterSec[] = L"Config/Zoom filter", kBackgroundSec[] = L"Config/Background";
    std::vector<KeyCommand> cmds;
    // Open, Reload and Save were keys of [Instance] before the File menu: their keys move here.
    cmds.push_back({IDM_OPEN, L"File", L"&Load ...", L"^O", L"Instance", L"Open"});
    cmds.push_back({IDM_RELOAD, L"File", L"&Reload", L"F5", L"Instance", L"Reload"});
    cmds.push_back({IDM_SAVE, L"File", L"&Save", L"^S", L"Instance", L"Save"});
    cmds.push_back({IDM_SAVE_AS, L"File", L"Save &as ...", L"^+S"});
    cmds.push_back({IDM_FIT, L"View", L"Fi&t to window", L"F"});
    cmds.push_back({IDM_RESET_ZOOM, L"View", L"Reset &zoom", L"0, Numpad0"});
    cmds.push_back({IDM_ACTUAL, L"View", L"&100%", L"1"});
    cmds.push_back({IDM_FULLSCREEN, L"View", L"F&ull screen", L"F11, Enter"});
    cmds.push_back({IDM_ROTATE_CW, L"View", L"&Rotate clockwise", L"R"});
    cmds.push_back({IDM_ROTATE_CCW, L"View", L"Rotate &counter-clockwise", L"+R"});
    cmds.push_back({IDM_FLIP_H, L"View", L"Flip &horizontal", L"M"});
    cmds.push_back({IDM_FLIP_V, L"View", L"Flip &vertical", L"+M"});
    static const wchar_t* const kColorMapItems[kColorMapCount] = {L"Colour map: &Gray", L"Colour map: Viri&dis", L"Colour map: &Inferno"};
    for (uint32_t i = 0; i < kColorMapCount; ++i) cmds.push_back({IDM_COLORMAP + 16 * i, L"View", kColorMapItems[i], L""});
    cmds.push_back({IDM_COLOR_BAR, L"View", L"Display colour &map", L""});
    cmds.push_back({IDM_GRID, L"Config", L"Pixel &grid", L"G"});
    cmds.push_back({IDM_VALUES, L"Config", L"Pixel &values", L"V"});
    cmds.push_back({IDM_INFO, L"Config", L"&Info panel", L"I"});
    cmds.push_back({IDM_STATUS, L"Config", L"&Status panel", L"Tab"});
    cmds.push_back({IDM_GPU_DECODE, L"Config", L"GPU &codec (JPEG 2000 decode + save)", L""});
    cmds.push_back({IDM_CONFIRM_DELETE, L"Config", L"&Ask before deleting", L""});
    for (uint32_t i = 0; i < kFilterCount; ++i)
        cmds.push_back({IDM_FILTER + 16 * i, kFilterSec, L"&" + std::wstring(FilterLabel(ZoomFilter(i))), i == 0 ? L"S" : L""});
    for (uint32_t i = 0; i < kBackgroundCount; ++i)
        cmds.push_back({IDM_BACKGROUND + 16 * i, kBackgroundSec, L"&" + std::wstring(BackgroundLabel(Background(i))), L""});
    // H no longer opens the help (F1 does): a file still holding the old defaults gives it up.
    cmds.push_back({IDM_HELP, L"Menu", L"&Help: all keys", L"F1, Slash", {}, {}, L"F1, H, Slash"});
    cmds.push_back({IDM_ABOUT, L"Menu", L"&About Deneb", L""});
    for (const InstanceKey& k : kInstanceKeys) cmds.push_back({k.id, L"Instance", k.name, k.keys});
    // C cycled the channels before it became the curve (held): Ctrl+0..4 pick them.
    Keymap::Drop(L"Instance", L"Next channel");
    Keymap::Drop(L"Instance", L"Previous channel");
    keymap_.Load(std::move(cmds));
    auto item = [&](HMENU menu, UINT id) { AppendMenuW(menu, MF_STRING, id, keymap_.MenuText(id).c_str()); };

    filterMenu_ = CreatePopupMenu();
    for (uint32_t i = 0; i < kFilterCount; ++i) item(filterMenu_, IDM_FILTER + 16 * i);
    wheelMenu_ = CreatePopupMenu();
    for (uint32_t i = 0; i < kWheelCount; ++i)
        AppendMenuW(wheelMenu_, MF_STRING, IDM_WHEEL + 16 * i, (L"&" + std::wstring(kWheelLabels[i])).c_str());
    backgroundMenu_ = CreatePopupMenu();
    for (uint32_t i = 0; i < kBackgroundCount; ++i) item(backgroundMenu_, IDM_BACKGROUND + 16 * i);
    configMenu_ = CreatePopupMenu();
    AppendMenuW(configMenu_, MF_POPUP, UINT_PTR(filterMenu_), L"Zoom &filter");
    AppendMenuW(configMenu_, MF_POPUP, UINT_PTR(wheelMenu_), L"&Wheel zoom");
    AppendMenuW(configMenu_, MF_SEPARATOR, 0, nullptr);
    item(configMenu_, IDM_GRID);
    item(configMenu_, IDM_VALUES);
    item(configMenu_, IDM_INFO);
    item(configMenu_, IDM_STATUS);
    AppendMenuW(configMenu_, MF_POPUP, UINT_PTR(backgroundMenu_), L"&Background");
    AppendMenuW(configMenu_, MF_SEPARATOR, 0, nullptr);
    item(configMenu_, IDM_GPU_DECODE);
    item(configMenu_, IDM_CONFIRM_DELETE);
    fileMenu_ = CreatePopupMenu();
    item(fileMenu_, IDM_OPEN);
    item(fileMenu_, IDM_RELOAD);
    AppendMenuW(fileMenu_, MF_SEPARATOR, 0, nullptr);
    item(fileMenu_, IDM_SAVE);
    item(fileMenu_, IDM_SAVE_AS);
    viewMenu_ = CreatePopupMenu();
    item(viewMenu_, IDM_FIT);
    item(viewMenu_, IDM_RESET_ZOOM);
    item(viewMenu_, IDM_ACTUAL);
    item(viewMenu_, IDM_FULLSCREEN);
    AppendMenuW(viewMenu_, MF_SEPARATOR, 0, nullptr);
    item(viewMenu_, IDM_ROTATE_CW);
    item(viewMenu_, IDM_ROTATE_CCW);
    item(viewMenu_, IDM_FLIP_H);
    item(viewMenu_, IDM_FLIP_V);
    AppendMenuW(viewMenu_, MF_SEPARATOR, 0, nullptr);
    for (uint32_t i = 0; i < kColorMapCount; ++i) item(viewMenu_, IDM_COLORMAP + 16 * i);
    item(viewMenu_, IDM_COLOR_BAR);
    AppendMenuW(sys, MF_SEPARATOR, 0, nullptr);
    // C&onfig: C is Close's, and Alt+Space, C must go on closing the window at once.
    AppendMenuW(sys, MF_POPUP, UINT_PTR(fileMenu_), L"&File");
    AppendMenuW(sys, MF_POPUP, UINT_PTR(viewMenu_), L"&View");
    AppendMenuW(sys, MF_POPUP, UINT_PTR(configMenu_), L"C&onfig");
    AppendMenuW(sys, MF_SEPARATOR, 0, nullptr);
    item(sys, IDM_HELP);
    item(sys, IDM_ABOUT);
}

void App::SyncWindowMenu()
{
    if (!configMenu_) return;
    CheckMenuRadioItem(filterMenu_, IDM_FILTER, IDM_FILTER + 16 * (kFilterCount - 1), IDM_FILTER + 16 * uint32_t(view_.filter), MF_BYCOMMAND);
    // A factor typed into Deneb.ini that is not one of the presets: nothing checked.
    for (uint32_t i = 0; i < kWheelCount; ++i) CheckMenuItem(wheelMenu_, IDM_WHEEL + 16 * i, MF_BYCOMMAND | MF_UNCHECKED);
    for (uint32_t i = 0; i < kWheelCount; ++i)
        if (kWheelSteps[i] == wheelStep_)
            CheckMenuRadioItem(wheelMenu_, IDM_WHEEL, IDM_WHEEL + 16 * (kWheelCount - 1), IDM_WHEEL + 16 * i, MF_BYCOMMAND);
    CheckMenuItem(configMenu_, IDM_GRID, MF_BYCOMMAND | (view_.grid ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(configMenu_, IDM_VALUES, MF_BYCOMMAND | (view_.values ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(configMenu_, IDM_INFO, MF_BYCOMMAND | (showInfo_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(configMenu_, IDM_STATUS, MF_BYCOMMAND | (showStatus_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuRadioItem(backgroundMenu_, IDM_BACKGROUND, IDM_BACKGROUND + 16 * (kBackgroundCount - 1),
        IDM_BACKGROUND + 16 * uint32_t(background_), MF_BYCOMMAND);
    CheckMenuItem(configMenu_, IDM_GPU_DECODE, MF_BYCOMMAND | (settings_.gpuDecode ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(configMenu_, IDM_CONFIRM_DELETE, MF_BYCOMMAND | (settings_.confirmDelete ? MF_CHECKED : MF_UNCHECKED));
    // No NVIDIA GPU (or a build without nvJPEG2000): nothing to switch.
    const bool gpuPossible = nvj2k::Compiled() && nvj2k::GetState() != nvj2k::State::Unavailable;
    EnableMenuItem(configMenu_, IDM_GPU_DECODE, MF_BYCOMMAND | (gpuPossible ? MF_ENABLED : MF_GRAYED));
    CheckMenuRadioItem(viewMenu_, IDM_COLORMAP, IDM_COLORMAP + 16 * (kColorMapCount - 1), IDM_COLORMAP + 16 * view_.colorMap, MF_BYCOMMAND);
    CheckMenuItem(viewMenu_, IDM_COLOR_BAR, MF_BYCOMMAND | (colorBar_ ? MF_CHECKED : MF_UNCHECKED));
    // Nothing on screen yet (or only its preview while it decodes): nothing to save or read again.
    const bool saveable = image_ && !image_->IsPreview();
    EnableMenuItem(fileMenu_, IDM_RELOAD, MF_BYCOMMAND | (currentPath_.empty() ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(fileMenu_, IDM_SAVE, MF_BYCOMMAND | (saveable ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(fileMenu_, IDM_SAVE_AS, MF_BYCOMMAND | (saveable ? MF_ENABLED : MF_GRAYED));
}

bool App::OnWindowMenu(UINT id)
{
    if (id >= IDM_FILTER && id < IDM_FILTER + 16 * kFilterCount) SetFilter(ZoomFilter((id - IDM_FILTER) / 16));
    else if (id == IDM_GRID) SetGrid(!view_.grid);
    else if (id == IDM_VALUES) SetValues(!view_.values);
    else if (id == IDM_INFO) SetInfo(!showInfo_);
    else if (id == IDM_STATUS) SetStatusPanel(!showStatus_);
    else if (id == IDM_GPU_DECODE) SetGpuDecode(!settings_.gpuDecode);
    else if (id == IDM_CONFIRM_DELETE) SetConfirmDelete(!settings_.confirmDelete);
    else if (id >= IDM_BACKGROUND && id < IDM_BACKGROUND + 16 * kBackgroundCount) SetBackground(Background((id - IDM_BACKGROUND) / 16));
    else if (id >= IDM_WHEEL && id < IDM_WHEEL + 16 * kWheelCount) SetWheelStep(kWheelSteps[(id - IDM_WHEEL) / 16]);
    else if (id == IDM_OPEN) OpenDialog();
    else if (id == IDM_RELOAD) Reload();
    else if (id == IDM_SAVE) Save();
    else if (id == IDM_SAVE_AS) SaveAs();
    else if (id == IDM_FIT || id == IDM_RESET_ZOOM) { autoFit_ = true; AutoFit(id == IDM_FIT); Invalidate(); }
    else if (id == IDM_ACTUAL) { const POINT a = ZoomAnchor(); ZoomAt(1.0, a.x, a.y); }
    else if (id == IDM_FULLSCREEN) ToggleFullscreen();
    else if (id == IDM_ROTATE_CW) Orient(6);  // EXIF orientations: a quarter clockwise, counter-clockwise, mirrored
    else if (id == IDM_ROTATE_CCW) Orient(8);
    else if (id == IDM_FLIP_H) Orient(2);
    else if (id == IDM_FLIP_V) Orient(4);
    else if (id >= IDM_COLORMAP && id < IDM_COLORMAP + 16 * kColorMapCount) SetColorMap((id - IDM_COLORMAP) / 16);
    else if (id == IDM_COLOR_BAR) SetColorBar(!colorBar_);
    else if (id == IDM_HELP) { showHelp_ = !showHelp_; Invalidate(); }
    else if (id == IDM_ABOUT) ShowAbout();
    else return false;
    return true;
}

void App::ShowAbout()
{
    MessageBoxW(hwnd_,
        L"D E N E B\n"
        L"" DENEB_VERSION L"\n"
        L"\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\n"
        L"Luciora Vision Research\n"
        L"embistel@luciora.kr",
        L"About Deneb", MB_OK);
}

LRESULT CALLBACK App::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    App* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        app = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        app->hwnd_ = hwnd;
    }
    return app ? app->Handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT App::Handle(UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_traceMessages) {
        const double t0 = MsSinceProcessStart();
        g_traceMessages = false;
        LRESULT r = Handle(msg, wp, lp);
        g_traceMessages = true;
        Log("  msg 0x%04X took %.1f ms (at %.1f)", msg, MsSinceProcessStart() - t0, t0);
        return r;
    }
    switch (msg) {
    case WM_PAINT:
        if (swapReady_) {
            PAINTSTRUCT ps;
            BeginPaint(hwnd_, &ps);
            EndPaint(hwnd_, &ps);
            // The size Windows announced (PresizeClient) is the size the window has by now; if it ever is not, the
            // window's own size counts.
            RECT rc;
            if (GetClientRect(hwnd_, &rc) && rc.right > 0 && rc.bottom > 0 && (rc.right != clientW_ || rc.bottom != clientH_) && !IsIconic(hwnd_)) {
                presized_ = false;
                ResizeClient(rc.right, rc.bottom);
            } else {
                Render();
            }
        } else {
            GdiPaint();
        }
        return 0;
    case WM_APP_DEVICE:
        OnDeviceReady(wp != 0);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_NCCALCSIZE: {
        // The client area Windows is about to apply: the last moment before it does (PresizeClient).
        const LRESULT r = DefWindowProcW(hwnd_, msg, wp, lp);
        if (wp && swapReady_ && !IsIconic(hwnd_)) {
            const RECT& c = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0];
            PresizeClient(c.right - c.left, c.bottom - c.top);
        }
        return r;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            const int w = LOWORD(lp), h = HIWORD(lp);
            if (presized_ && w == clientW_ && h == clientH_) {
                // The frame of this size is already out (PresizeClient): no second one for the resize itself.
                SizeSurface(w, h);
                ValidateRect(hwnd_, nullptr);
                if (renderer_.StreamPending()) Invalidate();
            } else {
                ResizeClient(w, h);
            }
            presized_ = false;
        }
        return 0;
    case WM_SIZING:
        sizing_ = true;
        break;
    case WM_EXITSIZEMOVE:
        if (sizing_) {
            sizing_ = false;
            Invalidate();
        }
        break;
    case WM_DISPLAYCHANGE:  // also sent when Windows HDR is switched on or off
        displayQueried_ = false;
        Invalidate();
        return 0;
    case WM_WINDOWPOSCHANGED: {
        const HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
        if (mon != monitor_) {
            monitor_ = mon;
            displayQueried_ = false;
            if (image_ && image_->color.IsHdr()) Invalidate();
        }
        break;
    }
    case WM_DPICHANGED: {
        const RECT* r = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        hud_.SetDpiScale(DpiScale());
        Invalidate();
        return 0;
    }
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = POINT{320, 240};
        return 0;
    case WM_APP_LOADED:
        OnLoaded();
        return 0;
    case WM_APP_ANIM_TICK:
        OnAnimTick(wp);
        return 0;
    case WM_APP_ANIM_FRAME:
        OnAnimNotify(wp);
        return 0;
    case WM_APP_DIRLIST: {
        std::unique_ptr<DirResult> r(reinterpret_cast<DirResult*>(lp));
        if (DirectoryOf(r->forPath) == DirectoryOf(currentPath_)) {
            if (r->seq <= deleteSeq_) {  // read before a file was deleted, which it may still list: read again
                StartDirScan(currentPath_);
                return 0;
            }
            std::vector<std::wstring> list = std::move(r->files);
            int idx = FindPath(list, currentPath_);
            if (idx < 0) {
                list.insert(list.begin(), currentPath_);
                idx = 0;
            }
            files_ = std::move(list);
            index_ = idx;
            // Warm up the GPU JPEG 2000 decoder when the folder holds such files (prefetch will use it),
            // but never while Direct3D is still starting (both stall on the driver's loader lock).
            if (swapReady_) WarmUpJpeg2000();
            RequestAround();
            UpdateTitle();
            Invalidate();
        }
        return 0;
    }
    case WM_TIMER:
        if (wp == TIMER_TOAST) {
            KillTimer(hwnd_, TIMER_TOAST);
            Invalidate();
        } else if (wp == TIMER_PAGE) {
            OnPageTick();
        }
        return 0;
    case WM_INITMENU:  // the window menu is about to open
        SyncWindowMenu();
        break;
    case WM_SYSCOMMAND:
        if (OnWindowMenu(UINT(wp & 0xFFF0))) return 0;
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (msg == WM_SYSKEYDOWN && wp != VK_F10 && wp != VK_RETURN && !keymap_.Find(uint32_t(wp), KeyMods())) break;
        if (Adjusting()) {  // the gesture owns the keyboard until B/N/C is released; Esc puts the image back
            if (wp == VK_ESCAPE && !(lp & 0x40000000)) EndAdjust(true);
            return 0;
        }
        if (wp == VK_DELETE && (lp & 0x40000000)) return 0;  // held down: one file per press, never a whole folder
        if ((wp == 'B' || wp == 'N' || wp == 'C') && !(lp & 0x40000000) && GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_SHIFT) >= 0 &&
            GetKeyState(VK_MENU) >= 0) {
            if (wp == 'C') StartCurve();
            else StartAdjust(wp == 'N' ? AdjustMode::Color : AdjustMode::Tone);
            return 0;
        }
        OnKey(wp);
        return 0;
    case WM_KEYUP:
        if ((wp == 'B' && adjustMode_ == AdjustMode::Tone) || (wp == 'N' && adjustMode_ == AdjustMode::Color) ||
            (wp == 'C' && adjustMode_ == AdjustMode::Curve))
            EndAdjust(false);
        return 0;
    case WM_KILLFOCUS:
        if (Adjusting()) EndAdjust(false);
        break;
    case WM_MOUSEWHEEL: {
        if (Adjusting()) return 0;
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_, &p);
        const bool ctrl = (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) != 0, shift = (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) != 0;
        if (!shift) {
            wheelAccum_ = 0;
            WheelZoom(GET_WHEEL_DELTA_WPARAM(wp), ctrl, p);
            return 0;
        }
        wheelAccum_ += GET_WHEEL_DELTA_WPARAM(wp);
        while (std::abs(wheelAccum_) >= WHEEL_DELTA) {
            const int dir = wheelAccum_ > 0 ? 1 : -1;
            wheelAccum_ -= dir * WHEEL_DELTA;
            Navigate(index_ - dir);
        }
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        if (adjustMode_ == AdjustMode::Curve) {  // the capture is the gesture's already: never taken again here
            CurvePress(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), msg == WM_RBUTTONDOWN);
            return 0;
        }
        if (Adjusting()) return 0;
        SetFocus(hwnd_);
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (ColorBarPress(x, y, msg == WM_RBUTTONDOWN)) return 0;  // View > Display colour map's bar
        const bool select = msg == WM_RBUTTONDOWN || (wp & MK_SHIFT);
        dragStart_ = POINT{x, y};
        SetCapture(hwnd_);
        if (select && image_ && !Preview()) {
            int ix, iy;
            ScreenToImage(x, y, ix, iy);
            roiAx_ = std::clamp(ix, 0, int(image_->width) - 1);
            roiAy_ = std::clamp(iy, 0, int(image_->height) - 1);
            selecting_ = true;
            hasRoi_ = false;
        } else {
            panning_ = true;
            if (LogEnabled()) { panLog_ = {}; panLog_.start = panLog_.last = NowMs(); }
            dragOriginX_ = view_.originX;
            dragOriginY_ = view_.originY;
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        mouse_ = POINT{x, y};
        if (adjustMode_ == AdjustMode::Curve) {
            CurveMove(x, y);
        } else if (Adjusting()) {
            MoveAdjust(x, y);
        } else if (barDrag_ >= 0) {
            ColorBarDrag(y);
        } else if (panning_) {
            ++panLog_.moves;
            view_.originX = dragOriginX_ + (x - dragStart_.x);
            view_.originY = dragOriginY_ + (y - dragStart_.y);
            ClampView();
        } else if (selecting_ && image_) {
            int ix, iy;
            ScreenToImage(x, y, ix, iy);
            ix = std::clamp(ix, 0, int(image_->width) - 1);
            iy = std::clamp(iy, 0, int(image_->height) - 1);
            if (std::abs(x - dragStart_.x) > 2 || std::abs(y - dragStart_.y) > 2) {
                hasRoi_ = true;
                roiX0_ = std::min(roiAx_, ix);
                roiY0_ = std::min(roiAy_, iy);
                roiX1_ = std::max(roiAx_, ix) + 1;
                roiY1_ = std::max(roiAy_, iy) + 1;
            }
        }
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&tme);
        Invalidate();
        return 0;
    }
    case WM_MOUSELEAVE:
        mouse_ = POINT{-1, -1};
        Invalidate();
        return 0;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
        if (adjustMode_ == AdjustMode::Curve && msg == WM_LBUTTONUP) {
            curveDrag_ = -1;
            Invalidate();
        }
        if (Adjusting()) return 0;
        if (barDrag_ >= 0) {
            ColorBarRelease();
            return 0;
        }
        if (panning_ || selecting_) {
            if (panning_ && panLog_.start) {
                const double ms = NowMs() - panLog_.start;
                Log("pan: %u frames in %.0f ms (%.1f a second), longest %.1f ms between two, %u mouse moves (%.0f a second)", panLog_.frames, ms,
                    panLog_.frames * 1000.0 / std::max(ms, 1.0), panLog_.maxGap, panLog_.moves, panLog_.moves * 1000.0 / std::max(ms, 1.0));
                panLog_ = {};
            }
            panning_ = selecting_ = false;
            ReleaseCapture();
            Invalidate();
        }
        return 0;
    case WM_CAPTURECHANGED:
        panning_ = selecting_ = false;
        barDrag_ = -1;
        if (Adjusting()) EndAdjust(false);
        return 0;
    case WM_LBUTTONDBLCLK:
        if (adjustMode_ == AdjustMode::Curve) {  // a quick second click is a click
            CurvePress(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), false);
            return 0;
        }
        if (Adjusting()) return 0;
        if (ColorBarPress(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), false)) return 0;  // two quick clicks on the bar: a click
        ToggleFullscreen();
        return 0;
    case WM_MBUTTONDOWN: {
        if (Adjusting()) return 0;
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (autoFit_ || view_.zoom < 0.999) ZoomAt(1.0, x, y);
        else { autoFit_ = true; AutoFit(false); Invalidate(); }
        return 0;
    }
    case WM_XBUTTONDOWN:
        if (Adjusting()) return 0;
        Navigate(index_ + (GET_XBUTTON_WPARAM(wp) == XBUTTON2 ? 1 : -1));
        return TRUE;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT p{};
            GetCursorPos(&p);
            ScreenToClient(hwnd_, &p);
            const bool bar = barDrag_ >= 0 || (!Adjusting() && !panning_ && !selecting_ && ColorBarHit(p.x, p.y) >= 0);
            if (adjustMode_ == AdjustMode::Curve) {  // on a point (or dragging one): it moves; elsewhere: a new one
                SetCursor(LoadCursorW(nullptr, curveDrag_ >= 0 || CurvePointAt(p.x, p.y) >= 0 ? IDC_SIZEALL : IDC_CROSS));
                return TRUE;
            }
            SetCursor(LoadCursorW(nullptr, bar ? IDC_SIZENS : (Adjusting() || panning_) ? IDC_SIZEALL :
                                                   (selecting_ || GetKeyState(VK_SHIFT) < 0) ? IDC_CROSS : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wp);
        wchar_t file[MAX_PATH * 4];
        if (DragQueryFileW(drop, 0, file, UINT(std::size(file)))) OpenPath(file);
        DragFinish(drop);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace deneb
