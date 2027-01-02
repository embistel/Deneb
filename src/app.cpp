#include "app.h"

#include "appshared.h"
#include "clipboard.h"
#include "cmyk.h"
#include "codec/bandmath.h"
#include "codec/bayer.h"
#include "codec/codec.h"
#include "codec/comic.h"
#include "codec/gpuload.h"
#include "codec/igpu.h"
#include "codec/exrgpu.h"
#include "codec/j2kgpu.h"
#include "codec/jxlencgpu.h"
#include "codec/jxlgpu.h"
#include "codec/avifgpu.h"
#include "codec/heifgpu.h"
#include "codec/nvj2k.h"
#include "codec/nvjpg.h"
#include "codec/xtrans_gpu.h"
#include "colormap.h"
#include "dirlist.h"
#include "gdiview.h"
#include "geo.h"
#include "keymap.h"
#include "light.h"
#include "relief.h"
#include "thumb/thumbreg.h"

#include <commctrl.h>
#include <d2d1.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <limits>
#include <thread>

namespace deneb {

namespace {
constexpr UINT WM_APP_LOADED = WM_APP + 1;
constexpr UINT WM_APP_DIRLIST = WM_APP + 2;
constexpr UINT WM_APP_DEVICE = WM_APP + 3;
constexpr UINT WM_APP_ANIM_TICK = WM_APP + 4;   // FrameClock: next frame due (wParam = playback token)
constexpr UINT WM_APP_ANIM_FRAME = WM_APP + 5;  // Player: frame ready / first delay known (wParam = token)
constexpr UINT WM_APP_SAVED = WM_APP + 6;       // a save's thread is done (App::OnSaved)
constexpr UINT WM_APP_EXIF = WM_APP + 7;        // the EXIF of a file is read (lParam = ExifRead*)
constexpr UINT WM_APP_XMP = WM_APP + 8;         // a file's XMP could not be written (lParam = XmpFailed*)
// WM_APP + 9, + 10: App::kMsgThumbs, App::kMsgBatch (browse.cpp); timers 4, 5: App::kTimerBrowse*
// WM_APP + 11: App::kMsgPageThumbs
constexpr UINT WM_APP_XMP_SIDECAR = WM_APP + 12;  // a sidecar newer than a file's XMP looked for (lParam = SidecarRead*)
constexpr UINT WM_APP_DEVICE_LOST = WM_APP + 13;  // Present found the device lost (App::OnDeviceLost)
constexpr UINT WM_APP_CONFIG = WM_APP + 14;       // deneb_config wrote settings (App::TakeConfigChanges)
// A game controller's report made up (checks without the device): wParam X, Y and Z, lParam Rx, Ry and Rz, as a 3D
// mouse's counts (about +-350 full deflection), 16 bits each from the lowest; wParam's bit 48: of a joystick; lParam's
// bits 48..55 the buttons held, bit 56: the report has them (else it has no axes).
constexpr UINT WM_APP_SPACE = WM_APP + 15;
// WM_APP + 17: App::kMsgUpscaled; timers 44, 45: App::kTimerUpscale* (upscaleview.cpp)
// WM_APP + 18: App::kMsgStripThumbs; timer 46: App::kTimerStrip (strip.cpp)
// WM_APP + 19, timer 48: App::kMsgRegion, App::kTimerRegion (the region statistics)
constexpr UINT WM_APP_AS_SHOT = WM_APP + 20;     // the light a picture was balanced for is read (lParam = AsShotRead*)
constexpr UINT WM_APP_LIGHT = WM_APP + 21;       // a picture's colours and light are read and measured (lParam = LightOf*)
constexpr UINT WM_APP_TILES = WM_APP + 16;        // tiles of a picture too large for the memory have been read (TileFetcher)
bool g_traceMessages = false;  // --log: time each message during the first ShowWindow
constexpr UINT_PTR TIMER_TOAST = 1;
constexpr UINT_PTR TIMER_PAGE = 2;   // the pages of a multi-page file playing (P)
constexpr UINT_PTR TIMER_PROGRESS = 3;  // frames while a save or a load is under way, for its bar (App::DrawProgress)
constexpr UINT_PTR TIMER_SPACE = 7;     // the 3D mouse's cap off its rest: the motion between its reports (App::SpaceStep)
constexpr UINT_PTR TIMER_KEYZOOM = 8;   // a zoom key held: its smooth zoom (App::KeyZoomStep)
constexpr UINT_PTR TIMER_KEYMOVE = 10;  // a pan key held (Shift+W A S D): the view moving (App::KeyMoveStep)
constexpr UINT_PTR TIMER_BUTTON = 11;   // a controller's button held: its key's repeats (App::ButtonRepeat)
constexpr UINT_PTR TIMER_LEVELS = 9;    // the levels strip's exposure readout and first-time hint fading (App::LevelsTick)
constexpr UINT kPageMs = 100;        // each page is shown at least this long while they play
const wchar_t* kClassName = kViewerWindowClass;  // (settings.h: deneb_config finds the open windows by it)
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
constexpr UINT IDM_INFO = 0x1120;
constexpr UINT IDM_GPU_DECODE = 0x1130;
constexpr UINT IDM_RAW_DEVELOP = 0x1170;
constexpr UINT IDM_CAMERA_COLOR = 0x1180;  // Settings > Camera colour
constexpr UINT IDM_STATUS = 0x1140;
constexpr UINT IDM_CONFIRM_DELETE = 0x1150;
constexpr UINT IDM_EXPLORER_BADGE = 0x1160;
constexpr UINT IDM_BACKGROUND = 0x1200;  // + 16 * Background
constexpr UINT IDM_ABOUT = 0x1300;
constexpr UINT IDM_FIT = 0x1500, IDM_RESET_ZOOM = 0x1510, IDM_ACTUAL = 0x1520, IDM_FULLSCREEN = 0x1530, IDM_HELP = 0x1540;
constexpr UINT IDM_ROTATE_CW = 0x1550, IDM_ROTATE_CCW = 0x1560, IDM_FLIP_H = 0x1570, IDM_FLIP_V = 0x1580;
constexpr UINT IDM_OPEN = 0x1590, IDM_RELOAD = 0x15A0, IDM_SAVE = 0x15B0, IDM_SAVE_AS = 0x15C0;
constexpr UINT IDM_COLORMAP = 0x15D0;  // + 16 * ColorMap, of the first three (IDM_COLOR_BAR follows)
constexpr UINT IDM_COLOR_BAR = 0x1600;
constexpr UINT IDM_TOOL = 0x19B0;  // + 16 * (Tool - 1): Adjust > Brightness / Contrast .. Curves (0x19B0..0x1A00)
constexpr UINT IDM_AUTO_COLOR = 0x1660, IDM_CLEAR_ADJUST = 0x1670, IDM_TOOL_BAR = 0x1680;
constexpr UINT IDM_MEASURE = 0x1690;  // + 16 * (Tool - ProfileH): Measure > Horizontal profile .. Region statistics
constexpr UINT IDM_RENAME = 0x16C0;   // File > Rename
constexpr UINT IDM_MOVE_TO = 0x16D0, IDM_COPY_TO = 0x16E0, IDM_MOVE_LAST = 0x16F0, IDM_COPY_LAST = 0x1700;  // File > Move to ...
constexpr UINT IDM_SHOW_IN_EXPLORER = 0x1710;  // File > Show in Explorer
constexpr UINT IDM_RATING = 0x1730;            // + 16 * stars: File > Rating > None, 1 .. 5 stars, then Rejected
constexpr uint32_t kRatingItems = 7;
constexpr UINT IDM_LABEL = 0x1840;             // + 16 * i: File > Label > None, Red, Yellow, Green, Blue, Purple
constexpr uint32_t kLabelItems = 6;
// The colour labels as Lightroom and Bridge name them (darktable takes the same names).
const wchar_t* const kLabelNames[kLabelItems] = {L"", L"Red", L"Yellow", L"Green", L"Blue", L"Purple"};
constexpr UINT IDM_TAGS = 0x17A0;              // Measure > Point tags
constexpr UINT IDM_SHOW_TAGS = 0x17B0;         // View > Show point tags and focus points
constexpr UINT IDM_LOCK_STRETCH = 0x17C0;      // View > Colour map > Lock stretch (it was View > Lock levels)
// 0x17D0 was View > Debayer (Shift+B): a Bayer FITS frame is a mosaic like a camera RAW's now, its sites on Ctrl+5 / 6.
constexpr UINT IDM_LENS = 0x1A10;             // View > Lens correction (camera RAW)
constexpr UINT IDM_FIT_WINDOW = 0x1A20;       // View > Fit window to image
constexpr UINT IDM_REMEMBER_POS = 0x1A30;     // Settings > Remember window position
constexpr UINT IDM_NAVIGATOR = 0x1A80;        // View > Navigator
constexpr UINT IDM_FIT_WIDTH = 0x1B80;        // View > Fit to width (0x1A90 is kTitleBarCommand)
constexpr UINT IDM_COLOUR_STATE = 0x1BD0;     // Adjust > Original / none / current
constexpr UINT IDM_CONTINUOUS = 0x1AB0;       // View > Continuous frames
constexpr UINT IDM_NEXT_FRAME = 0x1AC0;       // + 16 * Edge: View > Next frame > Left, Right, Above, Below (0x1AC0..0x1AF0)
constexpr UINT IDM_FIT_UPSCALE = 0x1AA0;      // Settings > Enlarge small images to the window
constexpr UINT IDM_RESIZE_ON_NEXT = 0x1A40;   // Settings > Fit the window on Next / Previous
constexpr UINT IDM_ZOOMED_IN = 0x1F70;        // + 16 * ZoomIn: View > Zoomed in
constexpr UINT IDM_UPSCALED = IDM_ZOOMED_IN + 16 * uint32_t(ZoomIn::Upscaled);
constexpr UINT IDM_ZOOMED_NEXT = 0x1FD0, IDM_ZOOMED_PREV = 0x1FE0;  // View > Zoomed in > Next step, Previous step
constexpr UINT IDM_SMOOTH_FILTER = 0x2800;    // + 16 * i, of kSmoothFilters: View > Zoomed in > Smooth: ...
constexpr uint32_t kSmoothCount = uint32_t(std::size(kSmoothFilters));
constexpr UINT IDM_REDEVELOP = 0x1A50;        // View > Redevelop RAW (the camera RAW on screen developed)
// View > Colour map > Auto: STF, Auto: min..max (A's auto stretch; they were View > Auto levels > Stretch, Min..max).
constexpr UINT IDM_STRETCH_STF = 0x1A60, IDM_STRETCH_MINMAX = 0x1A70;
constexpr UINT IDM_RELOAD_CONFIG = 0x1B10;    // Reload config (Deneb.ini, deneb_keys.ini read again): for a key, in no menu
constexpr UINT IDM_SETTINGS = 0x1B20;         // Settings ... (deneb_config.exe)
constexpr UINT IDM_COPY_FILE = 0x1B30;        // File > Copy file (to the clipboard, as Explorer's Ctrl+C)
constexpr UINT IDM_INPUT_3D = 0x1B40;         // Settings > 3D mouse (on / off)
constexpr UINT IDM_INPUT_JOY = 0x1B50;        // Settings > Joystick / gamepad (on / off)
constexpr UINT IDM_AUTO_STRETCH = 0x1B60;     // View > Colour map > Auto stretch (A; it was [Instance] Levels)
constexpr UINT IDM_FITS_AUTO_COLOR = 0x1B70;  // Settings > Open with auto colour (colour FITS; fits-auto-color)
// A or Ctrl+Shift+A on a colour picture, which the stretch leaves (App::ShownStretch).
const wchar_t* const kStretchGrayOnly =
    L"Auto stretch: gray images, one channel alone (Ctrl+1..4), Bayer sites (Ctrl+5, 6). A colour image's tone: levels (H), curves (C)";
// Settings > Layout > Icon bar, File slider, Frame slider: + 16 * Edge (Left .. Bottom); then Sliders at the pointer.
constexpr UINT IDM_LAYOUT_EDGE[3] = {0x1D00, 0x1D40, 0x1D80};
constexpr UINT IDM_SLIDER_HOVER = 0x1DC0;
const wchar_t* const kLayoutParts[3] = {L"Icon bar", L"File slider", L"Frame slider"};
const wchar_t* const kLayoutKeys[3] = {L"tool-bar-edge", L"file-slider", L"frame-slider"};
constexpr UINT IDM_BAYER = 0x17E0;            // + 16 * i: View > Bayer pattern > From the file, RGGB .. BGGR
constexpr uint32_t kBayerItems = 5;
constexpr UINT IDM_OPEN_EXTERNAL = 0x1900;     // File > Open in external editor (Q)
constexpr UINT IDM_COLOR_MANAGEMENT = 0x1910;  // Settings > Colour management
constexpr UINT IDM_CHOOSE_EDITOR = 0x1920;     // Settings > External editor
constexpr UINT IDM_COLORMAP_MORE = 0x1930;     // + 16 * (ColorMap - 3): View > Colour map > Log helix
// File > Save to (F9); Adjust > Quick colour apply (E) and Clear colour edit in the XMP.
constexpr UINT IDM_SAVE_TO = 0x1950, IDM_QUICK_COLOR = 0x1990, IDM_CLEAR_XMP_COLOR = 0x19A0;
constexpr UINT IDM_COLORMAP_TERRAIN = 0x1E00;   // View > Colour map > Terrain
// View > Bands: the file's own, + 16 * BandIndex, a formula typed; + 16 * i: a complex picture's amplitude, dB, phase, intensity.
constexpr UINT IDM_BANDS_OWN = 0x1E10, IDM_BAND_INDEX = 0x1E20, IDM_BAND_MATHS = 0x1E70, IDM_COMPLEX = 0x1E80;
constexpr uint32_t kComplexCount = 4;
constexpr BandOp kComplexOps[kComplexCount] = {BandOp::Pick, BandOp::Db, BandOp::Phase, BandOp::Intensity};
constexpr UINT IDM_RELIEF = 0x1EC0, IDM_RELIEF_HEIGHT = 0x1ED0;  // View > Colour map > Shaded relief; + 16 * i: Relief height
constexpr uint32_t kReliefHeights = 5;
constexpr float kReliefFactors[kReliefHeights] = {0, 1, 2, 5, 10};
// Adjust > Colour presets (its key brings the menu alone); + 16 * i: a preset of it, a preset of its Delete.
constexpr UINT IDM_PRESETS = 0x1F40, IDM_PRESET_SAVE = 0x1F50, IDM_PRESET_FOLDER = 0x1F60, IDM_PRESET = 0x3000, IDM_PRESET_DELETE = 0x3800;
// The menu item of colour map m, and the colour map of a menu item (-1: none).
constexpr UINT ColorMapId(uint32_t m) { return m < 3 ? IDM_COLORMAP + 16 * m : m == 3 ? IDM_COLORMAP_MORE : IDM_COLORMAP_TERRAIN; }
int ColorMapOfId(UINT id)
{
    for (uint32_t m = 0; m < kColorMapCount; ++m)
        if (id == ColorMapId(m)) return int(m);
    return -1;
}

// The types of Save as, in its list (IFileDialog's type index, from 1). The lossless JPEG crop comes last: it is left
// out when it cannot be made. 0: no type chosen (Save, a shot): the name's extension says.
enum : UINT { kTypePng = 1, kTypeTiff, kTypeJph, kTypeJpeg, kTypeWebp, kTypeJxl, kTypeBmp, kTypeJpegCrop };
const wchar_t* const kTypeNames[] = {L"", L"PNG", L"TIFF", L"JPH (HTJ2K)", L"JPEG", L"WebP", L"JPEG XL", L"BMP"};
static_assert(kTypePng == UINT(kBatchPng) && kTypeJpeg == UINT(kBatchJpeg) && kTypeWebp == UINT(kBatchWebp) &&
              kTypeJxl == UINT(kBatchJxl) && kTypeBmp == UINT(kBatchBmp));  // (Batch's own names of them)
bool IsJpegName(const std::wstring& ext) { return ext == L"jpg" || ext == L"jpeg" || ext == L"jpe" || ext == L"jfif"; }
// A WebP file compressed losslessly: saved over, it stays lossless.
bool LosslessWebp(const Image& img) { return img.format == "WebP" && img.details.rfind("lossless", 0) == 0; }
bool LosslessJxl(const Image& img) { return img.format == "JPEG XL" && img.details.rfind("lossless", 0) == 0; }

// Keys that are not in a menu: the [Instance] section of deneb_keys.ini. Ids above the window-menu ones.
enum : uint32_t {
    IDC_NEXT = 0x2001, IDC_PREV, IDC_FIRST, IDC_LAST, IDC_SCROLL_UP, IDC_SCROLL_DOWN, IDC_ZOOM_IN, IDC_ZOOM_OUT,
    IDC_ZOOM_200, IDC_ZOOM_400, IDC_ZOOM_800, IDC_ZOOM_1600, IDC_ZOOM_3200, IDC_ZOOM_6400, IDC_ZOOM_12800,  // consecutive
    IDC_CH_COMPOSITE, IDC_CH_RED, IDC_CH_GREEN, IDC_CH_BLUE, IDC_CH_ALPHA,  // consecutive
    IDC_PAUSE, IDC_FRAME_NEXT, IDC_FRAME_PREV, IDC_COPY, IDC_COPY_PATH, IDC_CROP, IDC_UNDO, IDC_REDO,
    IDC_CLOSE, IDC_SELECT_ALL, IDC_DELETE, IDC_CANCEL,
    IDC_FRAME_FIRST, IDC_FRAME_LAST, IDC_PAGE_NEXT, IDC_PAGE_PREV, IDC_OPEN_EXTERNAL, IDC_TAG_NEXT, IDC_TAG_PREV,
    IDC_BAYER_NEXT, IDC_BROWSE_PREV, IDC_BROWSE_NEXT, IDC_CH_CFA, IDC_CH_SITES,
    IDC_FINE_ZOOM_IN, IDC_FINE_ZOOM_OUT,  // x1.1 a notch (Ctrl+wheel)
    IDC_PAN,         // held: the mouse pans the image as a left drag does (Space)
    IDC_POPUP_MENU,  // the menu of File .. Batch at the pointer (the Menu key; File .. Measure a right click's, RButton=Menu)
    IDC_COPY_VIEW,   // the image as the window shows it, to the clipboard (Ctrl+Shift+C)
    IDC_PAN_LEFT, IDC_PAN_RIGHT, IDC_PAN_UP, IDC_PAN_DOWN,  // held: the view moves that way (Shift+A D W S); consecutive
    IDC_RESET_PANEL,      // the open adjust panel's values back, as its reset icon (a 3D mouse's left button)
    IDC_CONTROLLER_FINE,  // the 3D mouse's and the joystick's rates at a quarter, or back (its right button)
    IDC_BAND_NEXT,   // a multi-band TIFF's next band (Ctrl+B)
    IDC_NO_ADJUST,   // held: the image without its colour adjustments (`)
};
// was: the defaults of an earlier version (an item still holding exactly those takes the new ones once).
// wasName: its name in an earlier version (the keys written under it move to this one).
struct InstanceKey {
    uint32_t id; const wchar_t* name; const wchar_t* keys; const wchar_t* was = L""; const wchar_t* wasName = L"";
};
// The wheel is two keys, WheelUp and WheelDown (1.6.2), on the items it does: Shift+wheel next / previous image,
// the wheel zoom, Ctrl+wheel fine zoom. A file from before gets them added once (BuildWindowMenu).
const InstanceKey kInstanceKeys[] = {
    // Space was the next image's until it became Panning's (held, the mouse pans): a line still on that default lets it go.
    {IDC_NEXT, L"Next image", L"PageDown, Right, +WheelDown", L"PageDown, Right, Space, +WheelDown|PageDown, Right, Space"},
    {IDC_PREV, L"Previous image", L"PageUp, Left, Backspace, +WheelUp"},
    {IDC_FIRST, L"First image", L"Home"}, {IDC_LAST, L"Last image", L"End"},
    // Up / Down browse the folder (the list at the left): scrolling takes Shift with them.
    {IDC_BROWSE_PREV, L"Browse: previous image", L"Up"}, {IDC_BROWSE_NEXT, L"Browse: next image", L"Down"},
    {IDC_SCROLL_UP, L"Scroll up", L"+Up", L"Up"}, {IDC_SCROLL_DOWN, L"Scroll down", L"+Down", L"Down"},
    // Shift+W A S D move the view as a game's keys do; held, faster the longer (KeyMoveHold). Lock stretch and Show
    // point tags had Shift+A and Shift+D until then: they are on Ctrl+Shift now.
    {IDC_PAN_UP, L"Pan up", L"+W"}, {IDC_PAN_LEFT, L"Pan left", L"+A"},
    {IDC_PAN_DOWN, L"Pan down", L"+S"}, {IDC_PAN_RIGHT, L"Pan right", L"+D"},
    // A controller's buttons are keys (3DButton1 .., PadButton1 ..): a 3D mouse's two do what they did before they were.
    {IDC_RESET_PANEL, L"Reset the open panel", L"3DButton1"}, {IDC_CONTROLLER_FINE, L"Controllers: fine speed", L"3DButton2"},
    // From the wheel the zooms are the wheel's (at the cursor, the step of Settings > Wheel zoom, a touchpad smoothly);
    // from a key, a step of the zoom levels.
    {IDC_ZOOM_IN, L"Zoom in", L"Plus, NumpadPlus, WheelUp"}, {IDC_ZOOM_OUT, L"Zoom out", L"Minus, NumpadMinus, WheelDown"},
    {IDC_FINE_ZOOM_IN, L"Fine zoom in", L"^WheelUp"}, {IDC_FINE_ZOOM_OUT, L"Fine zoom out", L"^WheelDown"},
    {IDC_ZOOM_200, L"Zoom 200%", L"2"}, {IDC_ZOOM_400, L"Zoom 400%", L"3"}, {IDC_ZOOM_800, L"Zoom 800%", L"4"},
    {IDC_ZOOM_1600, L"Zoom 1600%", L"5"}, {IDC_ZOOM_3200, L"Zoom 3200%", L"6"}, {IDC_ZOOM_6400, L"Zoom 6400%", L"7"},
    {IDC_ZOOM_12800, L"Zoom 12800%", L"8"},
    // Ctrl+0..4 pick the channels (again): the rating, which had them a while as XnView has them, is on Alt+0..5.
    // The colour view is on Ctrl+` too, next to Ctrl+1 (1.6.1; a file holding Ctrl+0 alone takes both).
    {IDC_CH_COMPOSITE, L"Channel composite", L"^Backtick, ^0", L"^0"}, {IDC_CH_RED, L"Channel red", L"^1", L"!1"},
    {IDC_CH_GREEN, L"Channel green", L"^2", L"!2"}, {IDC_CH_BLUE, L"Channel blue", L"^3", L"!3"},
    {IDC_CH_ALPHA, L"Channel alpha", L"^4", L"!4"}, {IDC_CH_CFA, L"Channel CFA (Bayer sites in colour)", L"^5", L"", L"Channel CFA (camera RAW)"},
    {IDC_CH_SITES, L"Channel Bayer sites in grey", L"^6"},
    {IDC_PAUSE, L"Pause animation", L"P, Slash", L"P"},  // Slash was the help's (1.6.1)
    // Frames of an animation, or pages of a multi-page file. New keys are items of their own: an item already in a
    // user's deneb_keys.ini keeps the keys written there, so a key added to its defaults would never reach them.
    {IDC_FRAME_NEXT, L"Next frame", L"Period"}, {IDC_FRAME_PREV, L"Previous frame", L"Comma"},
    {IDC_PAGE_NEXT, L"Next page", L"^PageDown"}, {IDC_PAGE_PREV, L"Previous page", L"^PageUp"},
    {IDC_FRAME_FIRST, L"First frame", L"^Home"}, {IDC_FRAME_LAST, L"Last frame", L"^End"},
    // Ctrl+Shift+C was the path's until Copy view took it (after 1.6.5): a line still on that default gives it up. Copy view
    // comes first, so that a line the user changed and kept Ctrl+Shift+C in loses it to the view.
    {IDC_COPY, L"Copy", L"^C"}, {IDC_COPY_VIEW, L"Copy view", L"^+C"}, {IDC_COPY_PATH, L"Copy path", L"^!C", L"^+C"},
    {IDC_CROP, L"Crop to selection", L"^X"}, {IDC_UNDO, L"Undo", L"^Z"}, {IDC_REDO, L"Redo", L"^Y"},
    {IDC_TAG_NEXT, L"Next point tag", L"F3"}, {IDC_TAG_PREV, L"Previous point tag", L"+F3"},
    {IDC_BAYER_NEXT, L"Next Bayer pattern", L"^+B"},
    {IDC_BAND_NEXT, L"Next band (multi-band TIFF)", L"^B"},
    {IDC_CLOSE, L"Close window", L"^W"}, {IDC_SELECT_ALL, L"Select all", L"^A"},
    {IDC_DELETE, L"Delete file", L"Delete"},
    {IDC_CANCEL, L"Cancel: clear selection, leave full screen, quit", L"Esc"},
    // Last: a line of an earlier file that still gives Space to Next image keeps it there (the first item has a key).
    {IDC_PAN, L"Panning", L"Space"},
    {IDC_POPUP_MENU, L"PopupMenu", L"Menu"},
    {IDC_NO_ADJUST, L"Without colour adjustments", L"Backtick"},
};
constexpr uint32_t kFilterCount = kZoomFilterCount, kBackgroundCount = 4;

// The zoom levels. Below 1/64 only an image too large to be seen whole there goes (App::LowestLevel).
const double kLadder[] = {1.0 / 256, 1.0 / 192, 1.0 / 128, 1.0 / 96, 1.0 / 64, 1.0 / 48, 1.0 / 32, 1.0 / 24, 1.0 / 16, 1.0 / 12, 1.0 / 8, 1.0 / 6, 1.0 / 4, 1.0 / 3, 1.0 / 2,
                          2.0 / 3, 1, 1.5, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256};
constexpr double kMinZoom = 1.0 / 256, kMaxZoom = 256, kLowestLevel = 1.0 / 64;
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

struct ExifRead {
    std::wstring key;  // App::exifKey_ when it was asked for
    std::vector<ExifLine> lines;
    bool found = false;
};

struct AsShotRead {
    std::wstring key;  // App::asShotKey_ when it was asked for
    int kelvin = 0;
};

struct XmpFailed {
    std::wstring path;
    std::string err;
};

struct SidecarRead {  // App::AfterFrame
    std::wstring file, from;  // from: the sidecar written after the file; empty: none
    std::string merged;       // the file's own packet with its fields (TakeNewerSidecar)
};

// A rating as five stars (Hud draws them gold); rejected (-1) in words.
std::wstring Stars(int rating)
{
    if (rating < 0) return L"rejected";
    std::wstring s;
    for (int i = 1; i <= 5; ++i) s += i <= rating ? Hud::kStarOn : Hud::kStarOff;
    return s;
}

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

// A shot that cannot be taken (the file is missing or does not decode): why, on the standard error it was given (a
// pipe or a file), else on the console it was started from, and exit code 1, no window left waiting.
[[noreturn]] void ShotFailed(const std::wstring& why)
{
    const std::string s = "Deneb: no shot: " + WideToUtf8(why) + "\n";
    Log("%s", s.c_str());
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    if ((!h || h == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS))
        h = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    DWORD n = 0;
    if (h && h != INVALID_HANDLE_VALUE) WriteFile(h, s.data(), DWORD(s.size()), &n, nullptr);
    TerminateProcess(GetCurrentProcess(), 1);
    ExitProcess(1);  // (not reached)
}

std::wstring TypeText(const Image& img)
{
    std::wstring s = img.srcChannels == 1 ? L"Gray" : img.srcChannels == 2 ? L"Gray+A" : img.srcChannels == 3 ? L"RGB" : L"RGBA";
    if (img.IsCmyk()) s = L"CMYK";
    if (!img.cfa.empty() && !img.debayered) s = L"Bayer";
    if (img.type == PixelType::F32) s += L" float";
    else s += L" " + std::to_wstring(img.bitDepth) + L"-bit";
    if (!img.cfa.empty()) s += img.debayered ? L" debayered" : L" raw";
    return s;
}
}

// ---------------------------------------------------------------------------------------------- startup
int App::Run(const std::wstring& path, const ShotOptions& shot)
{
    shot_ = shot;
    Log("entry at %.1f ms", MsSinceProcessStart());
    if (shot_.igpu == L"force") {  // (tests) the integrated GPU up before the first decode, so that it decodes it too
        igpu::StartInit(path);
        jxlgpu::StartInit();
        avifgpu::StartInit();
        heifgpu::StartInit();
        j2kgpu::StartInit();
        exrgpu::StartInit();
        igpu::WaitReady(30000);
        jxlgpu::WaitReady(30000);
        avifgpu::WaitReady(30000);
        heifgpu::WaitReady(30000);
        j2kgpu::WaitReady(30000);
        exrgpu::WaitReady(30000);
    }
    // 1) Start decoding before anything else exists. (An X-Trans file's GPU develop waits for the window's device.)
    HoldXTransGpu();
    // The JPEG strip counts this computer has learned (codec.h), for the first image's decode too. Not in automated
    // shots, which keep the fixed rule.
    if (shot_.out.empty()) EnableJpegStripTuning(LoadJpegStripTuning());
    renderer_.OnTilesRead([this] { if (hwnd_) PostMessageW(hwnd_, WM_APP_TILES, 0, 0); });
    loader_.Start(&renderer_, nullptr, WM_APP_LOADED, 3);
    if (!path.empty()) {
        // CUDA is NOT initialised here: it serialises with D3D11 device creation inside the driver
        // (both load large driver DLLs under the loader lock). It starts right after the first frame.
        currentPath_ = path;
        files_ = {path};
        ++filesGen_;
        index_ = 0;
        loader_.Request({path});
    }
    // Preferences before the first frame (the GDI frame already uses them). Automated shots keep the defaults.
    if (shot_.out.empty()) settings_.Load();
    else if (shot_.noTags) settings_.pointTags = false;
    if (!shot_.out.empty())  // --tool-bar-edge, --file-slider, --frame-slider, an edge each as Settings > Layout keeps them
        for (int p = 0; p < 3; ++p)
            if (shot_.edges[p] >= 0) settings_.PutEdge(p, Edge(shot_.edges[p]));
    // Now, not later: the image requested above splits its decode by it as soon as it is read (max-1, the default, is
    // already in force).
    if (settings_.maxThreads != -1) SetMaxThreads(settings_.maxThreads);
    ramBudget_ = RamBudgetBytes(settings_.ramBudgetMB, PhysicalMemoryBytes());  // (Settings > Memory for decoded images)
    loader_.SetBudget(ramBudget_);
    gpuload::SetBusyPercent(int(settings_.gpuBusyPercent));
    view_.filter = settings_.filter;
    showInfo_ = settings_.info;
    showStatus_ = settings_.statusPanel;
    background_ = settings_.background;
    if (!shot_.background.empty()) ParseBackground(shot_.background, background_);
    wheelStep_ = settings_.wheelStep;
    browse_.sort = int(std::min(settings_.browseSort, 2u));  // the folder's list is put in it as it comes
    if (!shot_.gpuCodec.empty()) settings_.gpuDecode = shot_.gpuCodec != L"off" && shot_.gpuCodec != L"0";
    if (!shot_.igpu.empty()) settings_.igpu = shot_.igpu != L"off" && shot_.igpu != L"0";
    if (!shot_.colorManagement.empty()) settings_.colorManagement = shot_.colorManagement != L"off" && shot_.colorManagement != L"0";
    if (!shot_.displayColors.empty()) settings_.monitorColors = ParseMonitorColors(shot_.displayColors);
    if (!shot_.outOfGamut.empty()) settings_.fitGamut = shot_.outOfGamut != L"clip";
    SetGamutFit(settings_.fitGamut);
    if (shot_.quality >= 1 && shot_.quality <= 100) settings_.saveQuality = shot_.quality;
    if (!shot_.rawDevelop.empty()) settings_.rawDevelop = shot_.rawDevelop != L"off" && shot_.rawDevelop != L"0";
    if (!shot_.lens.empty()) settings_.lensCorrection = shot_.lens != L"off" && shot_.lens != L"0";
    if (!shot_.cameraColor.empty()) settings_.cameraColor = shot_.cameraColor != L"off" && shot_.cameraColor != L"0";
    if (!shot_.fitsAutoColor.empty()) settings_.fitsAutoColor = shot_.fitsAutoColor != L"off" && shot_.fitsAutoColor != L"0";
    loader_.SetRawDevelop(settings_.rawDevelop);
    loader_.SetGpuDecode(settings_.gpuDecode);  // CUDA is not up yet: every decode so far is on the CPU anyway
    loader_.SetIgpu(settings_.igpu);
    if (shot_.bayer >= -1) {
        bayerOn_ = shot_.bayer >= 0;
        bayerPattern_ = std::max(shot_.bayer, 0);
    }
    loader_.SetBayer(BayerOption());
    if (shot_.bands) bands_ = shot_.bands;
    loader_.SetBands(bands_);
    loader_.SetLens(settings_.lensCorrection);
    loader_.SetCameraColor(settings_.cameraColor);
    // --hdr-display: the display is HDR from the start, so a gain map's first decode is the HDR rendition already.
    if (shot_.managedDisplay) {
        renderer_.ForceHdrDisplay(shot_.hdrPeak, shot_.hdrWhite);
        loader_.SetGainMapOutput(renderer_.DisplayHeadroom(), renderer_.DisplaySdrWhiteNits());
    }
    // Before any upload: those wait for the device, which is made after this.
    renderer_.SetStreamBudget(uint64_t(shot_.vramBudgetMB ? shot_.vramBudgetMB : settings_.vramBudgetMB) << 20);
    if (!shot_.filter.empty()) ParseFilter(shot_.filter, view_.filter);
    if (!shot_.grid.empty())
        settings_.zoomIn = shot_.grid != L"off" && shot_.grid != L"0" ? ZoomIn::Values : view_.filter == ZoomFilter::Nearest ? ZoomIn::Nearest
                         : view_.filter == ZoomFilter::Linear ? ZoomIn::Linear : ZoomIn::Smooth;
    if (!shot_.filter.empty() && SmoothFilter(view_.filter)) settings_.smoothFilter = view_.filter;
    if (!shot_.zoomIn.empty()) ParseZoomIn(shot_.zoomIn, settings_.zoomIn);
    if (shot_.upscale) settings_.zoomIn = ZoomIn::Upscaled;
    if (settings_.zoomIn == ZoomIn::Upscaled && !UpscalerInstalled()) settings_.zoomIn = ZoomIn::Smooth;
    shot_.upscale = settings_.zoomIn == ZoomIn::Upscaled;
    if (!shot_.statusPanel.empty()) showStatus_ = shot_.statusPanel != L"off" && shot_.statusPanel != L"0";
    if (!shot_.statusStyle.empty()) settings_.statusStyle = shot_.statusStyle == L"island" ? StatusStyle::Island : StatusStyle::Bar;
    if (!shot_.adjustStyle.empty()) settings_.adjustStyle = shot_.adjustStyle == L"classic" ? AdjustStyle::Classic : AdjustStyle::Pads;
    if (!shot_.navigator.empty()) {
        static const wchar_t* const kCorners[] = {L"top-left", L"top-right", L"bottom-left", L"bottom-right"};
        settings_.navigator = shot_.navigator != L"off" && shot_.navigator != L"0";
        for (uint32_t i = 0; i < 4; ++i)
            if (shot_.navigator == kCorners[i]) settings_.navigatorCorner = Corner(i);
    }
    if (!shot_.continuous.empty()) {
        static const wchar_t* const kNext[] = {L"left", L"right", L"above", L"below"};
        settings_.continuous = shot_.continuous != L"off" && shot_.continuous != L"0";
        for (uint32_t i = 0; i < 4; ++i)
            if (shot_.continuous == kNext[i]) settings_.nextFrame = Edge(i);
    }
    if (!shot_.titleBar.empty()) settings_.titleBar = shot_.titleBar != L"off" && shot_.titleBar != L"0";
    if (!shot_.fitUpscale.empty()) settings_.fitUpscale = shot_.fitUpscale != L"off" && shot_.fitUpscale != L"0";
    if (!shot_.pointerValue.empty()) settings_.pointerValue = shot_.pointerValue != L"off" && shot_.pointerValue != L"0";
    if (shot_.debugInfo) settings_.debugInfo = true;
    if (view_.filter != ZoomFilter::Nearest) lastSmooth_ = view_.filter;
    TakeZoomIn(settings_.zoomIn);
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
    // Game controllers, when there are any: their reports come as WM_INPUT while the window is in front.
    RegisterControllers();
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));

    // 3) Size the window to the first image (bounded wait), show it with the image already drawn (GDI).
    EntryPtr first = path.empty() ? nullptr : loader_.WaitFor(path, 1500, true);
    EntryState firstNow = loader_.State(first);
    const Image* firstImg = firstNow.image ? firstNow.image.get() : firstNow.preview.get();
    Log("first image ready at %.1f ms", MsSinceProcessStart());
    PlaceInitialWindow(firstImg);
    if (!shot_.out.empty()) {
        RECT r{0, 0, shot_.width, shot_.height};
        AddFrame(r);
        SetWindowPos(hwnd_, nullptr, 40, 40, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    // Settings > Open in full screen: from the window placed for the image (F11 goes back to it), before the image is
    // fitted, so it is fitted to the screen.
    if (settings_.openFullScreen && shot_.out.empty()) ToggleFullscreen();
    if (first) ShowEntry(first, !firstNow.done);
    // Not held through the message loop below: the loader could drop the first image, and its memory would stay taken.
    first.reset();
    firstNow = {};
    UpdateTitle();
    Log("window placed at %.1f ms", MsSinceProcessStart());
    // No open animation: DWM would otherwise fade the window in over ~150 ms although the image is
    // already drawn. Transitions come back with the GPU display, so minimize/maximize still animate.
    BOOL noTransitions = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
    // Show without activation first: the first WM_ACTIVATE initialises IME/text services (~100+ ms),
    // so the image is painted before that cost is paid.
    g_traceMessages = LogEnabled();
    ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_SHOWNA : SW_SHOWNOACTIVATE);  // (the second would restore a maximized one)
    g_traceMessages = false;
    UpdateWindow(hwnd_);
    GdiFlush();
    firstPaintMs_ = MsSinceProcessStart();
    Log("first paint at %.1f ms (%s)", firstPaintMs_, swapReady_ ? "GPU" : "GDI");
    loader_.FirstFramePainted();
    if (MultiPage()) RequestAround();  // its other pages in the background, now that the first is on screen
    AfterFrame();
    if (shot_.out.empty()) StartColorPrep();  // the monitor's profile beside what follows (the first frame did not wait)
    if (shot_.out.empty() && showInfo_) RequestLight();  // the panel's, for the first frame it is in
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
        ReleaseXTransGpu();
        Log("device %s at %.1f ms (%s)", ok ? "ready" : "FAILED", MsSinceProcessStart(), ok ? renderer_.AdapterName().c_str() : err.c_str());
        if (!ok) deviceError_ = err;
        loader_.SetDeviceReady();
        PostMessageW(hwnd_, WM_APP_DEVICE, ok ? 1 : 0, 0);
    }).detach();
    if (!path.empty()) StartDirScan(path);

    // A frame is drawn when the display can take it (Renderer::FrameWaitHandle), not when WM_PAINT asks for it: the
    // messages that come until then are taken as they come, so the frame shows the view as the last of them left it
    // (a drag: where the mouse is by then) and nothing waits in a queue behind another frame. WM_PAINT is not asked
    // for meanwhile; the window stays invalid, so the WM_PAINT of anyone else's message loop (a menu, a dialog, the
    // window being moved) draws it at once.
    // The window's thread above the decoders' (ABOVE_NORMAL, every core but one): a frame takes it a few ms, and
    // without this a gigapixel decode beside it halves the frame rate of whatever moves (a pan, the browse list).
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    MSG msg;
    for (;;) {
        // A frame is also owed when the window is invalid, not only when WM_PAINT was retrieved to say so:
        // WM_PAINT is the lowest-priority message and is generated only while the queue is empty, so a mouse
        // whose moves keep the queue non-empty (a fast drag) can starve it for as long as the drag lasts, and
        // no frame is drawn though every move asked for one. The update region says the same thing without
        // waiting for the queue to drain; Render validates it as it draws.
        RECT updateRect{};
        const bool invalid = hwnd_ && swapReady_ && !IsIconic(hwnd_) && GetUpdateRect(hwnd_, &updateRect, FALSE) != 0;
        if (invalid && !frameAsked_) frameAsked_ = NowMs();
        if (framePending_ || invalid) {
            // The display before the messages: while those keep coming, MsgWaitForMultipleObjectsEx reports them
            // every time and never the handle. A display that takes no frame is waited for kFrameWaitMs in all.
            const HANDLE wait = renderer_.FrameWaitHandle();
            DWORD r = wait ? WaitForSingleObject(wait, 0) : WAIT_FAILED;
            if (r == WAIT_TIMEOUT) {
                const double left = frameAsked_ + Renderer::kFrameWaitMs - NowMs();
                if (left > 0) r = MsgWaitForMultipleObjectsEx(1, &wait, DWORD(left) + 1, QS_ALLINPUT & ~QS_PAINT, MWMO_INPUTAVAILABLE);
            }
            if (r != WAIT_OBJECT_0 + 1) {
                if (wait) renderer_.FrameWaited(r == WAIT_OBJECT_0);
                Paint();
                continue;
            }
            if (!PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE | PM_QS_INPUT | PM_QS_POSTMESSAGE | PM_QS_SENDMESSAGE)) continue;
            if (msg.message == WM_QUIT) break;
        } else if (GetMessageW(&msg, nullptr, 0, 0) <= 0) {
            break;
        }
        TranslateMessage(&msg);
        loopPaint_ = msg.message == WM_PAINT && msg.hwnd == hwnd_;
        DispatchMessageW(&msg);
        loopPaint_ = false;
    }
    // Instant exit: no teardown of caches, threads, CUDA. What XMP is still to be written is, first.
    if (xmpWriter_) xmpWriter_->Wait();
    if (restart_) {  // OnDeviceLost: a new Deneb, with a new device, once this one has written all it had to
        wchar_t buf[MAX_PATH * 4];
        const std::wstring exe(buf, GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf))));
        std::wstring line = L"\"" + exe + L"\"" + (restartOn_.empty() ? L"" : L" \"" + restartOn_ + L"\"");
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

// The display device is gone (Renderer::DeviceLost: a driver update or reset, the GPU removed): nothing drawn reaches
// the screen any more. Direct3D is not made anew within a run (every texture, buffer and view of the renderer, the
// overlay's Direct2D device, the loader's uploads and CUDA's registrations would have to be), so Deneb offers to
// start again on the same file, as closing and opening it again would. No toast: it would be drawn by the lost device.
void App::OnDeviceLost()
{
    if (!shot_.out.empty()) return;  // an automated shot: its log says so
    const std::wstring file = currentPath_.empty() ? std::wstring() : SourceFile(currentPath_);
    const bool unsaved = original_ || HasAdjustment() || view_.orientation != 1;  // (as OpenExternal says)
    const std::wstring msg = L"The graphics driver was reset or updated, and Deneb's display stopped with it.\n\n" +
                             std::wstring(unsaved ? L"The edits to this image are not saved: starting again loses them.\n\n" : L"") +
                             L"Start Deneb again" + (file.empty() ? std::wstring(L"?") : L" on " + FileNameOf(file) + L"?");
    // With edits, No is the default: the answer that keeps them.
    if (MessageBoxW(hwnd_, msg.c_str(), L"Deneb", MB_YESNO | MB_ICONWARNING | (unsaved ? MB_DEFBUTTON2 : 0)) != IDYES) return;
    restart_ = true;
    restartOn_ = file;
    PostMessageW(hwnd_, WM_CLOSE, 0, 0);  // a save under way finishes first, as for any close
}

void App::OnDeviceReady(bool ok)
{
    BOOL noTransitions = FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
    // Animations start only now, never before the first frame is up: frame 1 is on screen meanwhile.
    displayReady_ = true;
    const bool animated = image_ && image_->animated && !shownIsPreview_ && image_ == loader_.ImageOf(shown_);
    if (!ok) {
        loader_.EndGpuHold();  // CUDA starts with the GPU display: not now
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
        loader_.EndGpuHold();
        Toast(L"Swap chain failed - software display (" + W(err) + L")", 4000);
        if (animated) StartAnimation();
        return;
    }
    swapReady_ = true;
    if (shot_.managedDisplay) renderer_.ForceHdrDisplay(shot_.hdrPeak, shot_.hdrWhite);
    hud_.Init(renderer_, DpiScale());
    Render();
    Log("GPU display active at %.1f ms", MsSinceProcessStart());
    gpuDisplayAt_ = NowMs();
    // CUDA only now: it would otherwise contend with the D3D driver start-up.
    WarmUpGpuDecode();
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
    if (autoFit_) Refit();
    else ClampView();
    if (swapReady_ && IsWindowVisible(hwnd_)) {
        // Drawn here and now: the WM_PAINT of the resize would only present the same frame again (and wait for the
        // display to take this one first), so Render leaves none to come. It asks for another frame itself when it
        // wants one.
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

// CUDA (nvJPEG2000, and nvJPEG on it) started for a folder with files a GPU decoder takes: JPEG 2000 or JPEG; the
// integrated GPU's JPEG engine for one with JPEG files, its JPEG XL compute for one with JPEG XL files, its HTJ2K
// wavelet for one with JPEG 2000 or DICOM files (whose frames may be HTJ2K), its OpenEXR floats for one with OpenEXR
// files (Settings > Integrated GPU on).
void App::WarmUpGpuDecode()
{
    if (!settings_.gpuDecode) return;  // GPU decode off: CUDA never starts (no context, no GPU memory)
    bool gpu = !currentPath_.empty() && IsGpuDecodeName(currentPath_);
    bool jpeg = gpu && !IsJpeg2000Name(currentPath_);
    for (size_t i = 0; i < files_.size() && !jpeg; ++i)
        if (IsGpuDecodeName(files_[i])) {
            gpu = true;
            jpeg = !IsJpeg2000Name(files_[i]);
        }
    // A TIFF whose strips / tiles are JPEG or JPEG 2000: the GPUs share them with the CPU (codec/tiff.cpp). Known once it
    // is open, so the next ones have them (ShowEntry).
    const bool tiffJpeg = image_ && image_->format == "TIFF" && image_->details.rfind("JPEG", 0) == 0 && image_->details.rfind("JPEG XL", 0) != 0;
    if (tiffJpeg) {
        gpu = true;
        jpeg = jpeg || image_->details.rfind("JPEG 2000", 0) != 0;
    }
    if (gpu) nvj2k::StartInit();
    if (!settings_.igpu) return;
    if (jpeg) igpu::StartInit(!currentPath_.empty() && !IsJpeg2000Name(currentPath_) && !tiffJpeg ? currentPath_ : std::wstring());
    auto j2kName = [](const std::wstring& f) { return IsJpeg2000Name(f) || IsDicomName(f); };
    bool j2k = (!currentPath_.empty() && j2kName(currentPath_)) || (image_ && image_->format.rfind("DICOM", 0) == 0);  // (a DICOM file often has no extension)
    for (size_t i = 0; i < files_.size() && !j2k; ++i) j2k = j2kName(files_[i]);
    if (j2k) j2kgpu::StartInit();
    bool jxl = !currentPath_.empty() && IsJxlName(currentPath_);
    for (size_t i = 0; i < files_.size() && !jxl; ++i) jxl = IsJxlName(files_[i]);
    if (jxl) jxlgpu::StartInit();
    bool avif = !currentPath_.empty() && IsAvifName(currentPath_);
    for (size_t i = 0; i < files_.size() && !avif; ++i) avif = IsAvifName(files_[i]);
    if (avif) avifgpu::StartInit();
    bool heif = !currentPath_.empty() && IsHeifName(currentPath_);
    for (size_t i = 0; i < files_.size() && !heif; ++i) heif = IsHeifName(files_[i]);
    if (heif) heifgpu::StartInit();
    bool exr = !currentPath_.empty() && IsExrName(currentPath_);
    for (size_t i = 0; i < files_.size() && !exr; ++i) exr = IsExrName(files_[i]);
    if (exr) exrgpu::StartInit();
    KeepFramesForIgpu();
}

bool App::IgpuStarting()
{
    return igpu::GetState() == igpu::State::Starting || j2kgpu::GetState() == j2kgpu::State::Starting || jxlgpu::GetState() == jxlgpu::State::Starting ||
           avifgpu::GetState() == avifgpu::State::Starting || heifgpu::GetState() == heifgpu::State::Starting || exrgpu::GetState() == exrgpu::State::Starting;
}

bool App::StartIsOver()
{
    constexpr double kMostMs = 5000;
    if (!startOver_ && swapReady_)
        startOver_ = !shot_.out.empty() || NowMs() - gpuDisplayAt_ > kMostMs ||
                     (thumbsStarted_ && nvj2k::GetState() != nvj2k::State::Initializing && !IgpuStarting());
    return startOver_;
}

// While the integrated GPU's engines start and another GPU draws the window, frames go on, each the last one again. Beside a
// still window the two drivers can hold each other up for 0.45 s, and with them every Direct3D call of this process (a zoom
// begun just then stood still that long) and CUDA's start (0.6 s instead of 0.15); seldom while frames are shown.
void App::KeepFramesForIgpu()
{
    constexpr double kMostMs = 3000;  // (a start that hangs)
    if (!renderer_.Discrete() || !shot_.out.empty() || !IgpuStarting()) {
        if (igpuSince_) Log("frames kept coming for %.0f ms while the integrated GPU started", NowMs() - igpuSince_);
        igpuSince_ = 0;
        return;
    }
    if (!igpuSince_) igpuSince_ = NowMs();
    if (NowMs() - igpuSince_ < kMostMs) InvalidateOverlay();
}

void App::GdiPaint()
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd_, &ps);
    const int w = clientW_, h = clientH_;
    if (w > 0 && h > 0) {
        const uint32_t bg = BackgroundColor(background_);
        if (image_) {
            // The first frames (GDI, nearest neighbour, before the GPU's) are drawn as stored until the monitor's
            // profile, read beside them (StartColorPrep), is there: they never wait for it. A shot converts.
            std::shared_ptr<const ColorConversion> conv;
            if (!shot_.out.empty() || ColorReady()) {
                UpdateColorConversion();
                conv = SrgbConversion();
            }
            RenderViewBGRA(*GdiImage(), view_, w, h, bg, gdiBuffer_, conv.get(), image_->color.IsHdr() && renderer_.MonitorIsHdr(hwnd_));
        }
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
        std::string why;
        if (ShownFailed(why)) msg = L"Cannot open " + FileNameOf(currentPath_) + L"\n" + W(why);
        else if (!image_ && !currentPath_.empty()) msg = L"Loading " + FileNameOf(currentPath_) + L"\u2026";
        if (!msg.empty()) GdiMessage(dc, msg, msg.rfind(L"Cannot open", 0) == 0, w, h, bg);
    }
    EndPaint(hwnd_, &ps);
    AfterFrame();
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

namespace {
// The zoom an image of iw x ih opens at in a window of its own: 100%, or less so it takes 90% of the work area at most.
double OpeningZoom(double iw, double ih, const RECT& wa)
{
    return std::min({1.0, (wa.right - wa.left) * 0.9 / std::max(iw, 1.0), (wa.bottom - wa.top) * 0.9 / std::max(ih, 1.0)});
}

RECT WorkArea(HMONITOR mon)
{
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    return mi.rcWork;
}
}  // namespace

RECT App::WindowRectFor(int cw, int ch, const RECT& wa, POINT c, bool corner, SIZE* client, SIZE least) const
{
    const int w = std::max(cw, int(least.cx)), h = std::max(ch, int(least.cy));
    RECT r{0, 0, w, h};
    AddFrame(r);
    const int ww = std::min<int>(r.right - r.left, wa.right - wa.left), wh = std::min<int>(r.bottom - r.top, wa.bottom - wa.top);
    if (client) *client = SIZE{w - (r.right - r.left - ww), h - (r.bottom - r.top - wh)};
    const int x = std::clamp<int>(corner ? c.x : c.x - ww / 2, wa.left, wa.right - ww);
    const int y = std::clamp<int>(corner ? c.y : c.y - wh / 2, wa.top, wa.bottom - wh);
    return RECT{x, y, x + ww, y + wh};
}

// The window sized to the first image (OpeningZoom), or as Settings > Window size has it: as the last one was as it closed, or
// always one size. In the middle of the monitor the pointer is on; with Settings > Remember window position, its top-left corner where the last window closed, while that monitor is still there (the
// probe starts there and goes a little in: a window's rect starts in its invisible resize border, off a left edge).
void App::PlaceInitialWindow(const Image* img)
{
    POINT at{settings_.windowX, settings_.windowY};
    const RECT probe{at.x, at.y, at.x + 64, at.y + 64};
    HMONITOR mon = settings_.rememberPosition && settings_.windowPosSet && shot_.out.empty() ? MonitorFromRect(&probe, MONITOR_DEFAULTTONULL) : nullptr;
    const bool corner = mon != nullptr;
    if (!corner) {
        GetCursorPos(&at);
        mon = MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST);
    }
    const RECT wa = WorkArea(mon);
    int cw = int((wa.right - wa.left) * 0.6), ch = int((wa.bottom - wa.top) * 0.6);
    if (img) {
        const double z = OpeningZoom(img->FullWidth(), img->FullHeight(), wa);
        cw = int(std::ceil(img->FullWidth() * z));
        ch = int(std::ceil(img->FullHeight() * z));
    }
    SIZE least{520, 360};
    bool maximized = false;
    if (settings_.windowSize == WindowSize::Fixed || (settings_.windowSize == WindowSize::Last && settings_.lastW > 0)) {
        const bool last = settings_.windowSize == WindowSize::Last;
        cw = last ? settings_.lastW : settings_.windowW;
        ch = last ? settings_.lastH : settings_.windowH;
        maximized = last && settings_.lastMaximized;
        least = SIZE{1, 1};  // (WM_GETMINMAXINFO's is enough: it is what was asked for)
    }
    if (!corner) at = POINT{(wa.left + wa.right) / 2, (wa.top + wa.bottom) / 2};
    const RECT r = WindowRectFor(cw, ch, wa, at, corner, nullptr, least);
    SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | (settings_.titleBar ? 0 : SWP_FRAMECHANGED));  // (its client area then too if the size is no other)
    if (!maximized) return;
    // Maximized without ShowWindow, which would show it now, still empty, and activate it: the state, the place it goes back
    // to, then its rectangle as Windows makes a maximized one.
    SetWindowLongW(hwnd_, GWL_STYLE, GetWindowLongW(hwnd_, GWL_STYLE) | WS_MAXIMIZE);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    WINDOWPLACEMENT wp{sizeof(wp)};
    wp.showCmd = SW_HIDE;
    wp.ptMinPosition = wp.ptMaxPosition = POINT{-1, -1};
    wp.rcNormalPosition = r;  // from the work area's corner (as SaveWindowPosition reads it)
    OffsetRect(&wp.rcNormalPosition, mi.rcMonitor.left - mi.rcWork.left, mi.rcMonitor.top - mi.rcWork.top);
    SetWindowPlacement(hwnd_, &wp);
    const UINT dpi = GetDpiForWindow(hwnd_);
    const int bx = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi),
              by = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
    SetWindowPos(hwnd_, nullptr, wa.left - bx, wa.top - by, wa.right - wa.left + 2 * bx, wa.bottom - wa.top + 2 * by,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

// The window sized so its client area shows the image at zoom whole (520 x 360 at least, the work area at most), its
// centre where it is (kept inside the work area), and the point of the image in the middle of the view with it.
void App::SizeWindowToImage(double zoom)
{
    RECT wr;
    GetWindowRect(hwnd_, &wr);
    SIZE client{};
    const RECT r = WindowRectFor(int(std::ceil(DisplayWidth() * zoom - 1e-6)), int(std::ceil(DisplayHeight() * zoom - 1e-6)),
                                 WorkArea(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST)),
                                 POINT{(wr.left + wr.right) / 2, (wr.top + wr.bottom) / 2}, false, &client);
    // Set before the size changes: the frame drawn as it does (PresizeClient, WM_SIZE) shows the view as it ends.
    const double ix = (clientW_ * 0.5 - view_.originX) / view_.zoom, iy = (clientH_ * 0.5 - view_.originY) / view_.zoom;
    view_.zoom = zoom;
    view_.originX = client.cx * 0.5 - ix * zoom;
    view_.originY = client.cy * 0.5 - iy * zoom;
    if (!EqualRect(&r, &wr)) {
        const bool fit = autoFit_;
        autoFit_ = false;  // the zoom as it is: a fit as the size changes would stop at 100% (after F, past it)
        SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        autoFit_ = fit;
    }
    ClampView();
    Invalidate();
}

// View > Fit window to image (Shift+F): the window the size of the image as it is shown. A maximized window is
// restored first; full screen has no window to fit.
void App::FitWindowToImage()
{
    if (!image_ || IsIconic(hwnd_)) return;
    if (fullscreen_) {
        Toast(L"Full screen: leave it first to fit the window", 1500);
        return;
    }
    const double zoom = view_.zoom;
    if (IsZoomed(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    SizeWindowToImage(zoom);
}

// Settings > Fit the window on Next / Previous: the window as a file opens in (OpeningZoom), the view fitted to
// it. Not with the browse list up, in full screen, maximized or minimized, nor fitted to the width (W): the window keeps its own.
void App::SizeWindowToNext()
{
    if (!image_ || !shot_.out.empty() || (autoFit_ && fitWidth_) || fullscreen_ || browse_.on || !IsWindowVisible(hwnd_) || IsZoomed(hwnd_) || IsIconic(hwnd_)) return;
    SizeWindowToImage(OpeningZoom(DisplayWidth(), DisplayHeight(), WorkArea(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST))));
    AutoFit(settings_.fitUpscale);
    Invalidate();
}

namespace {
// The JPEG strip counts learned in this run, into Deneb.ini with those another Deneb window may have written since.
void KeepJpegStripTuning()
{
    const std::string was = LoadJpegStripTuning(), now = JpegStripTuning(was);
    if (now != was) SaveJpegStripTuning(now);
}
}

// Settings > Remember window position: the window's top-left corner as it is in a window (maximized, minimized or in
// full screen: as it was before), into Deneb.ini as it closes. Settings > Window size, as the last window: its size so, and
// whether it was maximized.
void App::SaveWindowPosition()
{
    const bool size = settings_.windowSize == WindowSize::Last;
    if ((!settings_.rememberPosition && !size) || !shot_.out.empty()) return;
    RECT r{};
    bool maximized = false;
    if (!fullscreen_ && !IsZoomed(hwnd_) && !IsIconic(hwnd_)) {
        GetWindowRect(hwnd_, &r);
    } else {
        WINDOWPLACEMENT wp{sizeof(wp)};
        if (fullscreen_) wp = placement_;
        else if (!GetWindowPlacement(hwnd_, &wp)) return;
        maximized = wp.showCmd == SW_SHOWMAXIMIZED || (wp.showCmd == SW_SHOWMINIMIZED && (wp.flags & WPF_RESTORETOMAXIMIZED));
        // Workspace coordinates: from the corner of the work area, not of the monitor, when the taskbar is at its top
        // or left.
        r = wp.rcNormalPosition;
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi))
            OffsetRect(&r, mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top);
    }
    if (settings_.rememberPosition) {
        settings_.windowX = r.left;
        settings_.windowY = r.top;
        settings_.windowPosSet = true;
        settings_.Save(L"window-position");
    }
    if (size) {
        RECT frame{};
        AddFrame(frame);
        settings_.lastW = std::max<int>(100, (r.right - r.left) - (frame.right - frame.left));
        settings_.lastH = std::max<int>(100, (r.bottom - r.top) - (frame.bottom - frame.top));
        settings_.lastMaximized = maximized;
        settings_.Save(L"window-last-size");
    }
}

void App::OpenPath(const std::wstring& path)
{
    wchar_t full[MAX_PATH * 4];
    DWORD n = GetFullPathNameW(path.c_str(), DWORD(std::size(full)), full, nullptr);
    const std::wstring p = n ? std::wstring(full, n) : path;
    if (swapReady_ && settings_.gpuDecode && IsGpuDecodeName(p)) {
        nvj2k::StartInit();
        if (!IsJpeg2000Name(p) && settings_.igpu) igpu::StartInit(p);
        if (IsJpeg2000Name(p) && settings_.igpu) j2kgpu::StartInit();
    }
    if (swapReady_ && settings_.gpuDecode && settings_.igpu && IsDicomName(p)) j2kgpu::StartInit();
    if (swapReady_ && settings_.gpuDecode && settings_.igpu && IsJxlName(p)) jxlgpu::StartInit();
    if (swapReady_ && settings_.gpuDecode && settings_.igpu && IsAvifName(p)) avifgpu::StartInit();
    if (swapReady_ && settings_.gpuDecode && settings_.igpu && IsHeifName(p)) heifgpu::StartInit();
    if (swapReady_ && settings_.gpuDecode && settings_.igpu && IsExrName(p)) exrgpu::StartInit();
    if (swapReady_) KeepFramesForIgpu();
    StopAnimation();
    ResetPages();
    // Images picked in the browse list are the folder's: another folder opened lets go of them (the same folder: kept).
    if (!picked_.empty() && _wcsicmp(DirectoryOf(p).c_str(), DirectoryOf(currentPath_).c_str()) != 0) PickNone();
    files_ = {p};
    ++filesGen_;
    index_ = 0;
    navDir_ = 1;
    currentPath_ = p;
    autoFit_ = true;
    fitWidth_ = midFitWidth_ = false;
    original_.reset();
    stripTo_.clear();
    stripMiddle_ = -1;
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

void App::RequestExif()
{
    if (!image_ || currentPath_.empty()) return;
    const std::wstring file = ShownFile();
    const uint32_t page = ShownPage();
    const std::wstring key = file + L"|" + std::to_wstring(page);
    if (key == exifKey_) return;
    exifKey_ = key;
    exifLines_.clear();
    exifFound_ = exifReady_ = false;
    if (!shot_.out.empty()) {  // a screenshot is one frame: read it now
        exifLines_ = ReadExifLines(file, page, exifFound_);
        exifReady_ = true;
        return;
    }
    // Only the headers are read, but the file may be on a slow drive: not on the window's thread.
    HWND hwnd = hwnd_;
    std::thread([hwnd, key, file, page] {
        auto* r = new ExifRead{key};
        try {
            r->lines = ReadExifLines(file, page, r->found);
        } catch (...) {
            r->lines.clear();
        }
        if (!PostMessageW(hwnd, WM_APP_EXIF, 0, reinterpret_cast<LPARAM>(r))) delete r;
    }).detach();
}

// As the EXIF's lines: of the headers alone, on a thread of its own (a slow drive; a RAW's are LibRaw's to read).
void App::RequestAsShot()
{
    if (!image_ || currentPath_.empty()) return;
    const std::wstring file = ShownFile();
    const uint32_t page = ShownPage();
    const std::wstring key = file + L"|" + std::to_wstring(page);
    if (key == asShotKey_) return;
    asShotKey_ = key;
    asShot_ = 0;
    asShotReady_ = false;
    if (!shot_.out.empty()) {
        asShot_ = ReadAsShotLight(file, page).kelvin;
        asShotReady_ = true;
        return;
    }
    HWND hwnd = hwnd_;
    std::thread([hwnd, key, file, page] {
        auto* r = new AsShotRead{key};
        try {
            r->kelvin = ReadAsShotLight(file, page).kelvin;
        } catch (...) {
            r->kelvin = 0;
        }
        if (!PostMessageW(hwnd, WM_APP_AS_SHOT, 0, reinterpret_cast<LPARAM>(r))) delete r;
    }).detach();
}

// The headers once more and some of the pixels (ReadLight), on a thread of its own once the picture is whole. A moving
// picture's frames are one job: its first. One read ahead is there with the picture (NextLight).
void App::RequestLight()
{
    if (!image_ || currentPath_.empty() || (Preview() && !image_->tiles)) {
        lightKey_.clear();
        lightReady_ = false;
        return;
    }
    const std::wstring key = ShownFile() + L"|" + std::to_wstring(ShownPage());
    if (key == lightKey_ && (image_->animated || lightOf_.lock() == image_)) return;
    lightKey_ = key;
    lightOf_ = image_;
    lightReady_ = lightAsked_ = false;
    if (!shot_.out.empty()) {
        TakeLight(ReadLight(*image_, ShownFile(), ShownPage()));
        return;
    }
    for (const LightOf& k : lightKept_)
        if (k.key == key && k.of.lock() == image_) {
            TakeLight(k.info);
            break;
        }
    NextLight();
}

void App::TakeLight(const LightInfo& info)
{
    light_ = info;
    lightGraph_ = image_ && MakeLightCurve(*image_, light_, lightCurve_);
    lightReady_ = true;
}

// The picture on screen first; once it has its light, those the loader has read ahead, one at a time and giving way to
// everything else, so that the panel has theirs as they come up. Two threads at the most: with the arrow key held down the
// pictures passed by are not measured one after the other, and a slow drive does not hold up the next.
void App::NextLight()
{
    if (!shot_.out.empty() || lightJobs_ >= 2) return;
    if (!lightReady_ && !lightAsked_ && !lightKey_.empty()) {
        if (const std::shared_ptr<const Image> img = lightOf_.lock()) {
            lightAsked_ = true;
            StartLight(img, ShownFile(), ShownPage(), lightKey_, false);
        }
        return;
    }
    if (!lightReady_ || lightJobs_ || !showInfo_ || browse_.on) return;
    for (const std::wstring& source : lightAhead_) {
        const EntryPtr e = loader_.Get(source);
        const ImagePtr img = e ? loader_.ImageOf(e) : nullptr;
        if (!img) continue;
        uint32_t page = 0;
        const std::wstring file = SourceFile(source, &page), key = file + L"|" + std::to_wstring(page);
        if (std::any_of(lightKept_.begin(), lightKept_.end(), [&](const LightOf& k) { return k.key == key && k.of.lock() == img; })) continue;
        StartLight(img, file, page, key, true);
        return;
    }
}

void App::StartLight(std::shared_ptr<const Image> img, const std::wstring& file, uint32_t page, const std::wstring& key, bool ahead)
{
    ++lightJobs_;
    std::thread([hwnd = hwnd_, gen = lightGen_, key, file, page, ahead, img = std::move(img)]() mutable {
        if (ahead) {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            SetThreadBackground(true);
        }
        auto* r = new LightOf{key, img, {}, gen};
        try {
            const double t0 = NowMs();
            r->info = ReadLight(*img, file, page);
            if (LogEnabled()) Log("light of %ux%u read in %.1f ms%s", img->width, img->height, NowMs() - t0, ahead ? " ahead" : "");
        } catch (...) {
            r->info = LightInfo();
        }
        img.reset();
        if (!PostMessageW(hwnd, WM_APP_LIGHT, 0, reinterpret_cast<LPARAM>(r))) delete r;
    }).detach();
}

void App::OnLight(std::unique_ptr<LightOf> r)
{
    --lightJobs_;
    const std::shared_ptr<const Image> of = r->of.lock();
    if (of && r->gen == lightGen_) {
        if (!lightReady_ && r->key == lightKey_ && of == lightOf_.lock()) {  // still the picture on screen
            TakeLight(r->info);
            if (showInfo_ || slider_.infoHeld) Invalidate();
        }
        std::erase_if(lightKept_, [](const LightOf& k) { return k.of.expired(); });
        if (lightKept_.size() >= 32) lightKept_.erase(lightKept_.begin());
        lightKept_.push_back(std::move(*r));
    }
    NextLight();
}

// What was read of the files no longer counts: one was written, or is read again.
void App::DropLight()
{
    lightKey_.clear();
    lightKept_.clear();
    ++lightGen_;
}

std::wstring App::AsShotText(int shown) const
{
    if (!asShotReady_ || !asShot_) return {};
    return shown == asShot_ ? L"As shot" : L"As shot " + std::to_wstring(asShot_) + L"K";
}

// ---------------------------------------------------------------------------------------------- XMP
void App::FileXmp::Refresh()
{
    rating = xmp.Rating();
    label = xmp.Label();
    tags = xmp.Tags();
    areas.reset();
    xmp.Adjustment(kept);
    lines = xmp.Describe();
}

void App::FileXmp::Read()
{
    Refresh();
    if (!xmp.Original(original)) original = kept;
}

void App::FileXmp::Keep(const AdjustSet& set, bool cameraRaw)
{
    xmp.SetAdjustment(set, cameraRaw);
    xmp.SetOriginal(original);
    Refresh();
}

const App::FileXmp* App::XmpOf(const std::wstring& file) const
{
    const auto it = xmps_.find(ToLower(file));
    return it == xmps_.end() ? nullptr : &it->second;
}

App::FileXmp& App::XmpFor(const std::wstring& file)
{
    auto [it, fresh] = xmps_.try_emplace(ToLower(file));
    if (fresh) {  // asked for before the image brought it (still loading): from the file now
        bool sidecar = false;
        const std::string packet = ReadXmpPacket(file, &sidecar);
        it->second.sidecar = sidecar;
        if (sidecar) it->second.sidecarName = FileNameOf(XmpSidecarOf(file));
        if (!packet.empty()) it->second.xmp.Parse(packet);
        it->second.Read();
    }
    TakeSidecarNow(it->second, file);  // about to change: with the newer sidecar's rating and label
    return it->second;
}

void App::TakeSidecarNow(FileXmp& fx, const std::wstring& file)
{
    if (!fx.sidecarLater) return;
    fx.sidecarLater = false;
    std::string packet = fx.xmp.Serialize(0);
    std::wstring from;
    if (TakeNewerSidecar(file, packet, &from)) TakeSidecarFields(fx, packet, from);
}

// The rating and label of the sidecar that merged has them from (TakeNewerSidecar); the rest stays as it is (point
// tags being edited among it).
void App::TakeSidecarFields(FileXmp& fx, const std::string& merged, const std::wstring& from)
{
    Xmp x;
    if (!x.Parse(merged)) return;
    fx.xmp.SetRating(x.Rating());
    fx.xmp.SetLabel(x.Label());
    fx.rating = fx.xmp.Rating();
    fx.label = fx.xmp.Label();
    fx.lines = fx.xmp.Describe();
    fx.sidecar = true;
    fx.sidecarName = FileNameOf(from);
}

void App::AfterFrame()
{
    if (xmpLater_.empty() || !firstPaintMs_) return;
    HWND hwnd = hwnd_;
    std::thread([hwnd, later = std::move(xmpLater_)]() mutable {
        for (auto& [file, packet] : later) {
            auto* r = new SidecarRead{file, {}, std::move(packet)};
            try {
                if (!TakeNewerSidecar(file, r->merged, &r->from)) r->from.clear();
            } catch (...) {
                r->from.clear();
            }
            if (!PostMessageW(hwnd, WM_APP_XMP_SIDECAR, 0, reinterpret_cast<LPARAM>(r))) delete r;
        }
    }).detach();
    xmpLater_.clear();
}

void App::TakeXmp(const std::wstring& source, const Image& img)
{
    if (!img.xmpRead) return;
    uint32_t page = 0;
    const std::wstring file = SourceFile(source, &page);
    auto [it, fresh] = xmps_.try_emplace(ToLower(file));
    if (!fresh) return;  // Deneb's copy: as the file is now (the image may have been read before Deneb wrote it)
    FileXmp& fx = it->second;
    fx.sidecar = !img.xmpSidecar.empty();
    fx.sidecarName = FileNameOf(img.xmpSidecar);
    if (!img.xmp.empty()) fx.xmp.Parse(img.xmp);
    fx.Read();
    if (img.xmpSidecarLater) {
        fx.sidecarLater = true;
        if (!shot_.out.empty()) TakeSidecarNow(fx, file);  // a screenshot is one frame: now
        else xmpLater_.push_back({file, img.xmp});
    }
    // An adjustment kept in the XMP is applied, as if it had just been made (the XMP is of the first page). A K curve
    // (the batch's quick colour puts one into any file's XMP) is of CMYK pictures only.
    AdjustSet kept = fx.kept;
    if (!img.IsCmyk()) kept.curves[kCurveK] = Curve{};
    if (page == 0 && !kept.Empty() && !AdjustOf(source)) {
        adjusts_[ToLower(source)].set = kept;
        Log("  XMP adjustment applied: %s", WideToUtf8(AdjustText(kept.base)).c_str());
    }
}

void App::StoreXmp(const std::wstring& file)
{
    const auto it = xmps_.find(ToLower(file));
    if (it == xmps_.end()) return;
    if (!xmpWriter_) {
        HWND hwnd = hwnd_;
        xmpWriter_ = std::make_unique<XmpWriter>([hwnd](const std::wstring& path, bool ok, const std::string& err) {
            Log("XMP %s: %s%s", ok ? "written" : "NOT written", WideToUtf8(FileNameOf(path)).c_str(), ok ? "" : (" (" + err + ")").c_str());
            if (ok) return;
            auto* f = new XmpFailed{path, err};
            if (!PostMessageW(hwnd, WM_APP_XMP, 0, reinterpret_cast<LPARAM>(f))) delete f;
        });
    }
    TakeSidecarNow(it->second, file);  // (point tags changed before the look after the frame came back)
    it->second.sidecar = !XmpInsideFile(file) || HasXmpSidecar(file);  // (another program's beside the file: written too)
    if (it->second.sidecar && it->second.sidecarName.empty()) it->second.sidecarName = FileNameOf(XmpSidecarOf(file));
    xmpWriter_->Put(file, it->second.xmp);
}

void App::WaitXmp(const std::wstring& file)
{
    if (xmpWriter_) xmpWriter_->Wait(file);
}

void App::SetRating(int stars)
{
    if (currentPath_.empty() || (!image_ && !browse_.on)) return;
    // The browse list up: the highlighted file, whether its image is up yet or not.
    const std::wstring file = browse_.on ? currentPath_ : ShownFile();
    if (!XmpWritable(file)) return;
    FileXmp& fx = XmpFor(file);
    stars = std::clamp(stars, -1, 5);
    if (fx.rating != stars) {
        fx.xmp.SetRating(stars);
        fx.Refresh();
        StoreXmp(file);
    }
    Toast(stars > 0 ? Stars(stars) + L"   " + FileNameOf(file) : stars < 0 ? L"Rejected: " + FileNameOf(file) : L"No rating: " + FileNameOf(file), 1200);
    Invalidate();
}

void App::SetLabel(const std::wstring& wanted)
{
    if (currentPath_.empty() || (!image_ && !browse_.on)) return;
    const std::wstring file = browse_.on ? currentPath_ : ShownFile();
    if (!XmpWritable(file)) return;
    FileXmp& fx = XmpFor(file);
    const std::wstring label = _wcsicmp(fx.label.c_str(), wanted.c_str()) ? wanted : std::wstring();  // its own again: none
    if (fx.label != label) {
        fx.xmp.SetLabel(label);
        fx.Refresh();
        StoreXmp(file);
    }
    Toast(label.empty() ? L"No label: " + FileNameOf(file) : L"● " + label + L"   " + FileNameOf(file), 1200);
    Invalidate();
}

int App::InfoLinkAt(int x, int y) const
{
    if (!showInfo_ && !slider_.infoHeld) return -1;
    for (size_t i = 0; i < infoLinks_.size(); ++i) {
        const D2D1_RECT_F& r = infoLinks_[i].first;
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return int(i);
    }
    return -1;
}

int App::StarAt(int x, int y) const
{
    if ((!showInfo_ && !slider_.infoHeld) || infoStars_.size() != 5) return 0;
    for (size_t i = 0; i < infoStars_.size(); ++i) {
        const D2D1_RECT_F& r = infoStars_[i];
        const float pad = 2.0f;  // the stars touch: between two the right one
        if (x >= r.left - pad && x < r.right + (i + 1 < infoStars_.size() ? 0.0f : pad) && y >= r.top - pad && y < r.bottom + pad) return int(i) + 1;
    }
    return 0;
}

bool App::InfoPress(int x, int y)
{
    if (const int star = StarAt(x, y); star > 0) {  // the rating; its own star again: none
        const FileXmp* fx = XmpOf(ShownFile());
        SetRating(fx && fx->rating == star ? 0 : star);
        return true;
    }
    if (const int link = InfoLinkAt(x, y); link >= 0) {  // the GPS place: the map
        const std::wstring& url = infoLinks_[size_t(link)].second;
        if (INT_PTR(ShellExecuteW(hwnd_, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) Toast(L"Cannot open the map", 2000);
        return true;
    }
    return false;
}

bool App::XmpEditable()
{
    return currentPath_.empty() || XmpWritable(ShownFile());
}

std::shared_ptr<const Xmp> App::SourceXmp() const
{
    const FileXmp* fx = image_ && !currentPath_.empty() ? XmpOf(ShownFile()) : nullptr;
    if (!fx) return nullptr;
    auto out = std::make_shared<Xmp>(fx->xmp);
    out->SetAdjustment({});
    out->SetOriginal({});
    out->DropPixelFields();
    out->AreasAsShown(StoredTurn(), SourceWidth(), SourceHeight());
    if (ShownPage() != 0) out->MapRegions([](double&, double&, double&, double&) { return false; }, 0, 0);  // the first page's
    if (out->Empty()) return nullptr;
    return out;
}

// ---------------------------------------------------------------------------------------------- navigation
void App::OnLoaded()
{
    if (currentPath_.empty()) return;
    if (pageThumbsStarted_) pageThumbs_.Retry();  // the page row's thumbnails of pages the loader was reading
    if (!stripTo_.empty() && stripTo_ == CurrentSource() && image_)  // (continuous frames: one that cannot be read is passed over)
        if (const EntryPtr to = loader_.Get(stripTo_); to && !to->image) {
            StripStay();
            RequestAround();
            Invalidate();
            return;
        }
    EntryPtr e = loader_.GetShowable(CurrentSource());
    const EntryState now = loader_.State(e);
    if (now.done && !now.uploading) {
        if (e != shown_ || shownIsPreview_) {
            if (navStartMs_ > 0) Log("  [%d] shown %.0f ms after the key (decode miss)", index_ + 1, NowMs() - navStartMs_);
            ShowEntry(e);
            RequestAround();
        }
    } else if (now.preview && (e != shown_ || !shownIsPreview_)) {
        // Show the preview unless the user is zoomed in on a same-size image (it would look blocky).
        const bool sameSize = image_ && image_->FullWidth() == now.preview->FullWidth() && image_->FullHeight() == now.preview->FullHeight();
        if (!image_ || autoFit_ || !sameSize || view_.zoom * now.preview->scale <= 1.5) ShowEntry(e, true);
    }
    if (showInfo_ && !browse_.on) {  // its light beside its first frame, or a neighbour's ahead
        RequestLight();
        NextLight();
    }
    Invalidate();
}

bool App::ShownFailed(std::string& why) const
{
    // (an image on screen that is no preview: nothing failed, and no frame waits for the loader's lock to know it)
    if (!shown_ || (image_ && !shownIsPreview_) || !shown_->done || shown_->path != CurrentSource()) return false;
    EntryState now = loader_.State(shown_);
    if (!now.done || now.image) return false;
    why = std::move(now.error);
    return true;
}

void App::ShowEntry(const EntryPtr& e, bool preview)
{
    const EntryState now = loader_.State(e);
    if (preview && !now.preview && now.image) preview = false;  // the image came meanwhile, and took the preview's place
    if (!shot_.out.empty() && !preview && now.done && !now.image && e->path == CurrentSource())
        ShotFailed(L"cannot open " + currentPath_ + L": " + Utf8ToWide(now.error.empty() ? "decode failed" : now.error));
    // The frame the view was moved onto (continuous frames): it stays where it is on screen, not fitted nor put where the last was.
    StripFrame place;
    bool placed = false;
    if (!stripTo_.empty() && stripTo_ == e->path)
        if (const ImagePtr& to = preview ? now.preview : now.image) placed = StripPlace(e->path, *to, place);
    if (!placed || !preview) stripTo_.clear();
    const std::wstring stripFrom = placed ? ShownPath() : std::wstring();
    const ViewState viewWas = view_;
    if (!placed && !(shown_ && shown_->path == e->path)) {
        stripMiddle_ = -1;
        stripRoiOf_.clear();
    }
    StopAnimation();
    const bool sameFile = shown_ && !_wcsicmp(SourceFile(shown_->path).c_str(), SourceFile(e->path).c_str());
    if (!sameFile) {
        if (tagDrag_ >= 0) TagRelease(true);
        tagSel_ = tagHot_ = -1;  // another file: its own tags
        tagClick_ = false;
    }
    const ImagePtr prev = image_;
    const bool stillIt = prev && (shown_ ? shown_->path : reloaded_) == e->path;
    reloaded_.clear();
    shown_ = e;
    shownIsPreview_ = preview;
    original_.reset();
    originalGpu_.reset();
    cropX_ = cropY_ = 0;
    cropWasLast_ = false;
    const bool savedOverThis = !savedOver_.empty() && !_wcsicmp(e->path.c_str(), savedOver_.c_str());
    if (!preview && savedOverThis) {
        // Just saved over itself with its brightness / contrast, or turned: that is in the file, this image has it.
        // (Kept in its XMP instead, as FinishOutput read it again: applied as when it was opened.)
        adjusts_.erase(ToLower(savedOver_));
        orients_.erase(ToLower(savedOver_));
        FileAdjust now;
        now.set = XmpFor(savedOver_).kept;
        now.own = savedOwn_;
        if (e->image && !e->image->IsCmyk()) now.set.curves[kCurveK] = Curve{};
        if (!now.set.Empty() || !now.own.Empty()) adjusts_[ToLower(savedOver_)] = now;
        savedOver_.clear();
    }
    const ImagePtr img = preview ? now.preview : now.image;
    const GpuImagePtr gpu = preview ? now.previewGpu : now.gpu;  // may still be uploading: Render() asks for it
    if (img) TakeXmp(e->path, *img);
    const int prevOrient = view_.orientation;
    view_.orientation = savedOverThis ? 1 : OrientationOf(e->path);
    if (view_.orientation != 1 && !preview) Log("  shown %s (as last time)", WideToUtf8(OrientationText(view_.orientation)).c_str());
    bool fitted = false;  // the view fitted to it (not a zoom kept for an image shown the same size)
    if (img) {
        image_ = img;
        gpu_ = gpu;
        // What its colours mean (colorprofile.h): read once for each file shown, kept through a crop or the frames
        // of an animation.
        imageProfile_ = ImageProfile(*img);
        imageProfileWide_ = false;
        const bool sameSize = prev && prev->FullWidth() == image_->FullWidth() && prev->FullHeight() == image_->FullHeight();
        // The view stays for an image that is shown the same size (the selection, in pixels of the file, for one
        // that is the same size).
        const bool sameShown = prev && (OrientationSwaps(prevOrient) ? prev->FullHeight() : prev->FullWidth()) == DisplayWidth() &&
                               (OrientationSwaps(prevOrient) ? prev->FullWidth() : prev->FullHeight()) == DisplayHeight();
        const bool hadRoi = hasRoi_;
        if (!sameSize) {
            hasRoi_ = false;
            if (view_.channelMode > image_->srcChannels &&
                !(view_.channelMode == 4 && (image_->srcChannels == 2 || image_->srcChannels == 4 || image_->IsCmyk())))
                view_.channelMode = 0;
        }
        if (!autoFit_) fitWidth_ = false;  // (zoomed since)
        fitted = !placed && (autoFit_ || !sameShown);
        if (prev && fitted && !autoFit_ && sameFile && Comic()) {
            // Zoomed into a comic book whose pages are not all of one size: this one as wide on screen as the last, at the
            // same place of it.
            const double was = OrientationSwaps(prevOrient) ? prev->FullHeight() : prev->FullWidth(),
                         high = OrientationSwaps(prevOrient) ? prev->FullWidth() : prev->FullHeight();
            const double x = (clientW_ * 0.5 - view_.originX) / (was * view_.zoom), y = (clientH_ * 0.5 - view_.originY) / (high * view_.zoom);
            view_.zoom = std::clamp(view_.zoom * was / DisplayWidth(), MinZoom(), kMaxZoom);
            view_.originX = clientW_ * 0.5 - x * DisplayWidth() * view_.zoom;
            view_.originY = clientH_ * 0.5 - y * DisplayHeight() * view_.zoom;
            fitted = false;
        }
        // Enlarged to the window with that option, but for a page or the full image of a file taken back to 100% (Reset zoom).
        if (fitted && fitWidth_ && stillIt) Refit();  // (its full image after the preview, or read again: where it was panned to)
        else if (fitted) AutoFit(settings_.fitUpscale && (!sameFile || !autoFit_ || fitUpscale_));
        if (placed) {
            if (stripFrom != e->path) {
                hasRoi_ = hadRoi;
                StripParkRoi(stripFrom);
                StripTakeRoi(e->path);
            }
            StripRebase(place, prev.get());
        } else {
            ClampView();
        }
        FitStretch();
        if (placed && StripSharesWindow(*prev, *img)) {  // the strip goes on through the same values' window
            std::copy(viewWas.lo, viewWas.lo + 4, view_.lo);
            std::copy(viewWas.hi, viewWas.hi + 4, view_.hi);
            std::copy(viewWas.mid, viewWas.mid + 3, view_.mid);
            view_.colorManage = viewWas.colorManage;
        }
        if (!preview) AutoColorOnOpen(savedOverThis);
        if (!preview && bandsAsked_) SayBands(*img);
    } else {
        image_.reset();
        gpu_.reset();
    }
    animIndex_ = 0;
    animPaused_ = false;
    if (!preview && img && img->animated && displayReady_) StartAnimation();
    if (swapReady_ && !preview && img && !img->tiles && img->format == "TIFF" && img->details.rfind("JPEG", 0) == 0) WarmUpGpuDecode();
    if (!preview && img) pageCount_ = img->pageCount;  // a page that cannot be read keeps the count (the others can)
    else if (!preview && e->pages) pageCount_ = e->pages;  // (a comic book opened on one)
    if (pagePlaying_) SetTimer(hwnd_, TIMER_PAGE, kPageMs, nullptr);  // the next page once this one has been up a while
    UpdateTitle();
    if (browse_.on && !preview) BrowseShown(e);
    // After the rest: the window's new size is drawn at once, so the view must be this image's by then. Its preview
    // sizes it; its full image, shown the same size, then leaves it as it is.
    if (sizeOnShow_) {
        if (img && fitted) SizeWindowToNext();
        if (!preview) sizeOnShow_ = false;
    }
}

int App::StepTarget(int dir, bool repeat)
{
    const int n = int(files_.size()), t = index_ + dir;
    if (!settings_.loopFolder || n < 2 || index_ < 0 || (t >= 0 && t < n)) return t;
    if (!repeat) Toast(dir > 0 ? L"Round to the first image" : L"Round to the last image", 900);
    return (t + n) % n;
}

void App::Navigate(int target, bool request)
{
    if (files_.empty()) return;
    const int n = int(files_.size());
    if (target < 0 || target >= n) {
        Toast(target < 0 ? L"First image" : L"Last image", 900);
        return;
    }
    if (target == index_ && shown_) return;
    if (!stripGoing_) stripTo_.clear();
    sizeOnShow_ = settings_.resizeOnNext && !stripGoing_;  // Settings > Fit the window on Next / Previous (ShowEntry)
    StopAnimation();
    ResetPages();
    navDir_ = target >= index_ ? 1 : -1;
    index_ = target;
    currentPath_ = files_[size_t(index_)];
    EntryPtr cached = loader_.Get(currentPath_);
    Log("navigate -> [%d] %s (%s)", index_ + 1, WideToUtf8(FileNameOf(currentPath_)).c_str(), cached ? "cached, shown instantly" : "not ready, decoding");
    navStartMs_ = NowMs();
    bool shown = true;
    if (cached) ShowEntry(cached);
    else if (EntryPtr pe = loader_.GetShowable(currentPath_)) ShowEntry(pe, true);
    else shown = false;
    if (request) RequestAround();
    UpdateTitle();
    // Not read yet: the image on screen stays as it is drawn (only the HUD has news) until OnLoaded shows it.
    if (shown) Invalidate();
    else InvalidateOverlay();
}

void App::RequestAround()
{
    if (files_.empty() || index_ < 0) return;
    KeepComic(currentPath_);
    std::vector<std::wstring> want{CurrentSource()};
    // Continuous frames: the two on either side are on screen with this one, first those next to it.
    const bool strip = settings_.continuous;
    // A camera RAW's second page (the camera's picture) only when asked for: read ahead, every RAW opened would decode
    // a 25 to 45 MP JPEG beside it (a tenth of a second, 100 MB of the cache).
    if (MultiPage() && !IsRawFileName(currentPath_)) {
        // The next two pages the way they are going (round to the first while they play) and the one before.
        const int pages = int(pageCount_);
        const auto page = [&](int p) {
            if (pagePlaying_) p = (p % pages + pages) % pages;
            if (p >= 0 && p < pages && p != int(page_)) want.push_back(PageSource(currentPath_, uint32_t(p)));
        };
        // (A comic book's are turned faster, and as it is riffled through a few are passed while one is put on the GPU.)
        const int ahead = !Comic() ? 2 : riffle_.dir || riffle_.coast ? 8 : 3;
        if (strip)
            for (int k = 1; k <= 2; ++k)
                for (const int side : {pageDir_, -pageDir_}) page(int(page_) + side * k);
        for (int k = strip ? 3 : 1; k <= ahead; ++k) page(int(page_) + k * pageDir_);
        if (!strip) page(int(page_) - pageDir_);
    }
    const int n = int(files_.size());
    // With Settings > Loop through the folder the ones round the end too, so going round is as quick as going on.
    const auto readAhead = [&](int i) {
        if (settings_.loopFolder && n > 1) i = (i % n + n) % n;
        if (i < 0 || i >= n || i == index_) return;
        if (std::find(want.begin(), want.end(), files_[size_t(i)]) == want.end()) want.push_back(files_[size_t(i)]);
    };
    if (strip && !(MultiPage() && !IsRawFileName(currentPath_)))
        for (int k = 1; k <= 2; ++k)
            for (const int side : {navDir_, -navDir_}) readAhead(index_ + side * k);
    for (int k = 1; k <= 3; ++k) readAhead(index_ + navDir_ * k);
    readAhead(index_ - navDir_);
    const size_t nearEnd = want.size();
    lightAhead_.assign(want.begin() + 1, want.begin() + std::min<ptrdiff_t>(ptrdiff_t(want.size()), 9));
    // The file's other pages in the background, as many as fit nine tenths of the memory budget beside the near ones
    // (counted as decoded and on the GPU): nearest first, the way they are going first (round to the first while they
    // play), so that those farther away are let go as it moves. Loader::Request keeps to the budget as they decode. Only
    // once a page of it is on screen and the window is painted: nothing of this before the first frame.
    if (MultiPage() && !IsRawFileName(currentPath_) && firstPaintMs_ > 0 && image_ && ShownFile() == currentPath_) {
        if (shot_.out.empty() && Comic()) StartPageThumbs();
        const int pages = int(pageCount_);
        const uint64_t page = std::max<uint64_t>(1, image_->TotalBytes()), room = ramBudget_ / 10 * 9,
                       nearBytes = uint64_t(nearEnd) * page * 2;
        const size_t most = room > nearBytes ? size_t(std::min<uint64_t>((room - nearBytes) / page, 4096)) : 0;
        std::vector<uint8_t> seen(size_t(pages), 0);  // the pages wanted already
        seen[page_] = 1;
        size_t wanted = 1;
        for (size_t i = 1; i < nearEnd; ++i) {
            uint32_t p = 0;
            if (SourceFile(want[i], &p) == currentPath_ && p < uint32_t(pages) && !seen[p]) {
                seen[p] = 1;
                ++wanted;
            }
        }
        size_t added = 0;
        for (int d = 1; d < pages && added < most; ++d)
            for (const int side : {pageDir_, -pageDir_}) {
                int p = int(page_) + side * d;
                if (pagePlaying_) p = (p % pages + pages) % pages;
                if (p < 0 || p >= pages || seen[size_t(p)] || added >= most) continue;
                seen[size_t(p)] = 1;
                want.push_back(PageSource(currentPath_, uint32_t(p)));
                ++added;
            }
        wanted += added;  // every page wanted: the page row has them all (SyncPageThumbs)
        if (currentPath_ != readAheadFile_ || added != readAheadMost_) {
            Log("read ahead: %zu of %d pages of %s in the background (%.0f MB a page, budget %.1f GB)", added, pages,
                WideToUtf8(FileNameOf(currentPath_)).c_str(), double(page) / 1048576.0, ramBudget_ / 1073741824.0);
            readAheadFile_ = currentPath_;
            readAheadMost_ = added;
        }
        readAheadAll_ = wanted >= size_t(pages);
    } else {
        readAheadAll_ = false;
    }
    loader_.Request(want, nearEnd);
}

void App::UpdateTitle()
{
    std::wstring t;
    if (!currentPath_.empty()) {
        t = FileNameOf(currentPath_);
        if (MultiPage()) {
            const std::wstring name = IsComicName(currentPath_) ? ComicPageName(currentPath_, page_) : std::wstring();
            t += L" (page " + std::to_wstring(page_ + 1) + L"/" + std::to_wstring(pageCount_) + (name.empty() ? L"" : L": " + name) + L")";
        }
        if (original_) t += L" (cropped)";
        if (files_.size() > 1) t += L"  [" + std::to_wstring(index_ + 1) + L"/" + std::to_wstring(files_.size()) + L"]";
        t += L" - ";
    }
    t += L"Deneb";
    title_ = t;
    SetWindowTextW(hwnd_, t.c_str());
    if (captionHot_ >= 0) InvalidateOverlay();
}

// ---------------------------------------------------------------------------------------------- animation
// Frame 1 is the cached still (decoded and prefetched like any image). Playback starts once the display is up:
// a Player decodes the following frames on its own thread, FrameClock posts WM_APP_ANIM_TICK when the next one
// is due, and each frame is uploaded into animGpu_. Every message carries animToken_, so nothing from a stopped
// playback (a late tick, a frame posted while navigating away) is ever acted on.
void App::StartAnimation()
{
    StopAnimation();
    const ImagePtr still = shownIsPreview_ ? nullptr : loader_.ImageOf(shown_);
    if (!still || !still->animated || original_ || (!shot_.out.empty() && !shot_.pageRow && shot_.continuous.empty()))
        return;  // (a shot: a still, but for --page-row: the frames' row, and --continuous)
    ++animToken_;
    animIndex_ = 0;
    animDueMs_ = -1;
    animDelay_ = 0;
    animWaiting_ = animStep_ = false;
    animShownMs_ = NowMs();
    pageRow_.framePx = pageRow_.frameFocus = 0;  // a new player has no thumbnails asked of it
    // Its frame cache: Settings > Memory for decoded images less what the loader keeps (auto: the player's own figure).
    const uint64_t cacheBudget = settings_.ramBudgetMB ? std::max<uint64_t>(1, ramBudget_ - std::min(ramBudget_, loader_.CachedBytes())) : 0;
    player_.Start(ShownFile(), *still, hwnd_, WM_APP_ANIM_FRAME, animToken_, cacheBudget);
}

void App::StopAnimation()
{
    if (!player_.Active()) return;
    player_.Stop();  // never waits for the decoder
    clock_.Cancel();
    ++animToken_;
    animGpu_.reset();  // gpu_ keeps it while the last frame stays on screen
    animDueMs_ = -1;
    animWaiting_ = animStep_ = animHeld_ = animHoldOff_ = false;
}

void App::OnAnimTick(WPARAM token)
{
    if (token != animToken_ || !player_.Active() || animPaused_ || animHeld_ || animDueMs_ < 0) return;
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
        if (!animPaused_ && !animHeld_) clock_.Arm(animDueMs_, animToken_);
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
    StripFrame place;  // (continuous frames: the one the view was moved onto stays where it is)
    const StripKind strip = stripToFrame_ == int(f.index) ? StripNow() : StripKind::None;
    const bool placed = strip == StripKind::Frames && StripPlaceOf(strip, int(f.index), place);
    stripToFrame_ = -1;
    if (!placed) stripMiddle_ = -1;
    ImagePtr prev = std::move(image_);
    image_ = std::move(f.image);
    animIndex_ = f.index;
    if (placed) StripRebase(place, prev.get());
    animDelay_ = f.delayMs;
    animShownMs_ = NowMs();
    if (!prev || prev->width != image_->width || prev->height != image_->height) {
        hasRoi_ = false;
        if (autoFit_) Refit();
        ClampView();
    }
    if (prev && prev != loader_.ImageOf(shown_)) player_.Recycle(std::move(prev));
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
        animHeld_ = false;
        animHoldOff_ = true;  // (with the pointer over the row: asked for, it plays there too)
        PlayAnimation();
    }
    Toast(animPaused_ ? L"Animation paused" : L"Animation playing", 800);
}

void App::PlayAnimation()
{
    player_.PlayOn();
    // Not timed yet when frame 1's delay never arrived (a step back right after playback started): play on
    // from the frame on screen.
    double first = 0;
    animDueMs_ = NowMs() + (animDueMs_ >= 0 || !player_.FirstDelay(first) ? animDelay_ : first);
    clock_.Arm(animDueMs_, animToken_);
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
    if (!image_ || !image_->animated || Decoding()) return {};
    if (player_.Active() && player_.Ended()) return {};  // a single frame after all, or it cannot be played
    return animPaused_ ? L"   (paused)" : std::wstring();  // the frame is on the status bar's strip (StatusPages)
}

StatusStrip App::StatusPages() const
{
    StatusStrip s;
    if (!image_ || Decoding()) return s;
    if (image_->animated) {
        if (player_.Active() && player_.Ended()) return s;  // a single frame after all, or it cannot be played
        uint32_t count = player_.Active() ? player_.FrameCount() : 0;
        if (!count)
            if (const ImagePtr still = loader_.ImageOf(shown_)) count = still->frameCount;
        s.show = true;
        s.index = animIndex_;
        s.count = count;
        return s;
    }
    if (MultiPage()) {
        s.show = true;
        s.index = page_;
        s.count = pageCount_;
    }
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
    PageRowHide();
    pageRow_.appear = 0;  // another file's: gone at once
    if (pageThumbsStarted_) pageThumbs_.ChangeReach(12);  // (no more of a whole comic book's)
    SetPagePlay(false);
    page_ = 0;
    pageCount_ = 0;
    pageDir_ = 1;
}

void App::ShowPage(uint32_t page, int dir)
{
    if (!MultiPage() || page >= pageCount_ || page == page_ || currentPath_.empty()) return;
    if (!stripGoing_) stripTo_.clear();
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
    // The page itself is on the status bar's strip (StatusPages).
    return MultiPage() && pagePlaying_ ? L"   (playing)" : std::wstring();
}

void App::StepPageOrFrame(int dir)
{
    if (player_.Active()) {
        StepFrame(dir);
        return;
    }
    if (!MultiPage()) return;
    SetPagePlay(false);
    if (riffle_.dir || riffle_.coast) {  // a page at a time again
        pageRow_.fling = false;
        riffle_ = Riffle{};
    }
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
    const double vw = clientW_, vh = clientH_, iw = DisplayWidth(), ih = DisplayHeight();
    if (fitWidth_) {  // from its top, where it is higher than the window (from the side the strip begins at, where wider); else in the middle
        fitHeight_ = FitsHeight();
        view_.zoom = SideZoom();
        const double spareX = vw - iw * view_.zoom, spareY = vh - ih * view_.zoom;
        view_.originX = spareX >= 0 || !fitHeight_ ? spareX * 0.5 : StripSign() > 0 ? 0.0 : spareX;
        view_.originY = spareY >= 0 || fitHeight_ ? spareY * 0.5 : 0.0;
        ClampView();
        return;
    }
    fitUpscale_ = allowUpscale;
    double z = FitZoom();
    if (!allowUpscale) z = std::min(z, 1.0);
    view_.zoom = std::min(z, kMaxZoom);
    view_.originX = (vw - iw * view_.zoom) * 0.5;
    view_.originY = (vh - ih * view_.zoom) * 0.5;
    ClampView();
}

void App::Refit()
{
    if (!fitWidth_ || !image_) { AutoFit(settings_.fitUpscale && fitUpscale_); return; }
    if (fitHeight_ != FitsHeight()) { AutoFit(true); return; }  // (the strip goes the other way now, or the window has another shape)
    // To the width: what is at the window's top stays there; to the height: what is at its left.
    const double z = SideZoom();
    view_.originX = fitHeight_ ? view_.originX * z / view_.zoom : (clientW_ - DisplayWidth() * z) * 0.5;
    view_.originY = fitHeight_ ? (clientH_ - DisplayHeight() * z) * 0.5 : view_.originY * z / view_.zoom;
    view_.zoom = z;
    ClampView();
}

void App::FitWhole(bool allowUpscale)
{
    autoFit_ = true;
    fitWidth_ = midFitWidth_ = false;
    AutoFit(allowUpscale);
}

// View > Fit to width (W): the image as wide as the window, or as high (FitsHeight), small ones enlarged, and every one
// after it, until the zoom is changed or the whole image is fitted (F, 0). With continuous frames it is the side across the
// strip, which goes on beyond the window: from the whole image it begins at the top (or the side the strip begins at);
// zoomed in, what is at the window's middle stays there.
void App::FitToWidth()
{
    if (!image_) return;
    const bool whole = autoFit_ && !fitWidth_, already = autoFit_ && fitWidth_;
    const double ix = (clientW_ * 0.5 - view_.originX) / view_.zoom, iy = (clientH_ * 0.5 - view_.originY) / view_.zoom;
    autoFit_ = fitWidth_ = true;
    midFitWidth_ = false;
    if (already) {
        Refit();
    } else {
        AutoFit(true);
        if (!whole) {
            if (fitHeight_) view_.originX = clientW_ * 0.5 - ix * view_.zoom;
            else view_.originY = clientH_ * 0.5 - iy * view_.zoom;
            ClampView();
        }
    }
    Invalidate();
}

void App::SetFitUpscale(bool on)
{
    settings_.fitUpscale = on;
    Remember(L"fit-upscale");
    if (autoFit_ && !fitWidth_) AutoFit(on);
    Log("small images %s", on ? "enlarged to the window" : "at 100%");
    Toast(on ? L"Images smaller than the window are enlarged to it" : L"Images smaller than the window open at 100 %", 1500);
    Invalidate();
}

// The zoom at which the whole image just fits the window.
double App::FitZoom() const
{
    return std::min(std::max(clientW_, 1) / double(DisplayWidth()), std::max(clientH_, 1) / double(DisplayHeight()));
}

// Frames joined: the side across the strip, whatever the image's shape. Continuous frames off: the image's shape in the
// window alone, the side it meets first, so that all of it is seen.
bool App::FitsHeight() const
{
    if (settings_.continuous) return StripAcross();
    return image_ && double(clientH_) * DisplayWidth() < double(clientW_) * DisplayHeight();
}

double App::SideZoom() const
{
    return std::min(FitsHeight() ? std::max(clientH_, 1) / double(DisplayHeight()) : std::max(clientW_, 1) / double(DisplayWidth()), kMaxZoom);
}

// How far out the view goes: the whole of the image can always be seen.
double App::MinZoom() const { return std::min(kMinZoom, FitZoom()); }
double App::LowestLevel() const { return std::min(kLowestLevel, FitZoom()); }

void App::ClampView()
{
    if (!image_) return;
    if (const StripKind strip = StripNow(); strip != StripKind::None) {
        ClampStrip(strip);
    } else {
        const double vw = clientW_, vh = clientH_;
        const double w = DisplayWidth() * view_.zoom, h = DisplayHeight() * view_.zoom;
        view_.originX = w <= vw ? (vw - w) * 0.5 : std::clamp(view_.originX, vw - w, 0.0);
        view_.originY = h <= vh ? (vh - h) * 0.5 : std::clamp(view_.originY, vh - h, 0.0);
    }
    if (view_.zoom >= 1.0) {  // pixel-aligned cells for crisp nearest-neighbour
        view_.originX = std::round(view_.originX);
        view_.originY = std::round(view_.originY);
    }
}

void App::ZoomAt(double z, double cx, double cy)
{
    if (!image_) return;
    z = std::clamp(z, MinZoom(), kMaxZoom);
    const double ix = (cx - view_.originX) / view_.zoom, iy = (cy - view_.originY) / view_.zoom;
    view_.zoom = z;
    view_.originX = cx - ix * z;
    view_.originY = cy - iy * z;
    autoFit_ = false;
    ClampView();
    Invalidate();
}

double App::LadderZoom(double z, int dir) const
{
    if (dir > 0) {
        for (double l : kLadder) if (l > z * 1.0001) return l;
    } else {
        const double lowest = image_ ? LowestLevel() : kLowestLevel;  // the last step out ends there
        if (z <= lowest * 1.0001) return z;
        for (int i = int(std::size(kLadder)) - 1; i >= 0; --i) if (kLadder[i] < z * 0.9999) return std::max(kLadder[i], lowest);
        return lowest;
    }
    return z;
}

void App::ZoomStep(int dir, double cx, double cy) { ZoomAt(LadderZoom(view_.zoom, dir), cx, cy); }

// A wheel notch glides to its zoom in kZoomGlideMs, eased out (most of the way in the first frames, so it answers at
// once): some five frames at 60 Hz, more on a faster display, where a jump of a whole level was one.
constexpr double kZoomGlideMs = 75;

void App::GlideZoom(double z, POINT p)
{
    if (!image_) return;
    ZoomGlide& g = zoomGlide_;
    g.to = std::clamp(z, MinZoom(), kMaxZoom);
    g.from = view_.zoom;
    g.image = image_.get();
    g.at = p;
    g.ix = (p.x - view_.originX) / view_.zoom;
    g.iy = (p.y - view_.originY) / view_.zoom;
    g.startMs = NowMs();
    g.setX = view_.originX;
    g.setY = view_.originY;
    g.setZoom = view_.zoom;
    g.frames = 0;
    g.on = g.to != g.from;
    autoFit_ = false;
    Invalidate();
}

void App::ZoomGlideStep()
{
    ZoomGlide& g = zoomGlide_;
    if (!g.on) return;
    // Something else moved the view meanwhile (a drag, a key, a fit, another image): it has the view now.
    if (!image_ || image_.get() != g.image || view_.zoom != g.setZoom || view_.originX != g.setX || view_.originY != g.setY) {
        g.on = false;
        return;
    }
    const double t = std::min(1.0, (NowMs() - g.startMs) / kZoomGlideMs), e = 1 - (1 - t) * (1 - t);
    const double z = t >= 1 ? g.to : g.from * std::pow(g.to / g.from, e);  // evenly in scale, as the levels go
    view_.zoom = z;
    view_.originX = g.at.x - g.ix * z;
    view_.originY = g.at.y - g.iy * z;
    ClampView();
    g.setX = view_.originX;
    g.setY = view_.originY;
    g.setZoom = view_.zoom;
    ++g.frames;
    if (t >= 1) {
        g.on = false;
        Log("wheel zoom glided to %.4f: %d frames, %.0f ms", view_.zoom, g.frames, NowMs() - g.startMs);
    } else Invalidate();  // the next frame (this one, from Render, shows this step)
}

void App::EndZoomGlide()
{
    if (!zoomGlide_.on) return;
    zoomGlide_.startMs = NowMs() - kZoomGlideMs;  // its last step
    ZoomGlideStep();
    Invalidate();
}

POINT App::ZoomAnchor() const
{
    if (mouse_.x >= 0 && mouse_.y >= 0 && mouse_.x < clientW_ && mouse_.y < clientH_) return mouse_;
    return POINT{LONG(clientW_ / 2), LONG(clientH_ / 2)};
}

// Wheel zoom at client point p. Whole notches step the ladder (fineRate: x1.1), exactly as a mouse wheel always has.
// Fine deltas (touchpad, high-resolution wheel) zoom by 2^(delta * rate). The image point under the cursor is kept
// for the gesture, so the origin rounding at >= 100% cannot make the image creep away from the cursor over dozens
// of small steps. fineRate: Fine zoom in / out (Ctrl+wheel by default, so a pinch, which arrives as
// Ctrl+wheel, too).
void App::WheelZoom(int delta, bool fineRate, POINT p, bool glide)
{
    const double before = view_.zoom, now = NowMs();
    const bool newGesture = now - fineLastMs_ > kFineGestureMs;
    const bool fine = delta % WHEEL_DELTA != 0 || !newGesture;
    if (fine) fineLastMs_ = now;
    const double step = wheelStep_;  // 0: the zoom levels
    if (!fine) {
        // The notches from the zoom a glide is headed for: a quick spin adds them all up.
        double z = zoomGlide_.on ? zoomGlide_.to : view_.zoom;
        for (int n = std::abs(delta) / WHEEL_DELTA, dir = delta > 0 ? 1 : -1; n > 0; --n) {
            if (fineRate) z *= dir > 0 ? 1.1 : 1 / 1.1;
            else if (step > 0) {
                // A factor per notch; a step across 100% lands on 100%, as the levels do.
                const double next = z * (dir > 0 ? step : 1 / step);
                z = (z < 1) != (next < 1) && z != 1.0 ? 1.0 : next;
            } else z = LadderZoom(z, dir);
        }
        if (glide) GlideZoom(z, p);
        else {
            EndZoomGlide();
            ZoomAt(z, p.x, p.y);
        }
    } else if (image_) {
        EndZoomGlide();  // (a touchpad goes on from where the notches were headed)
        // Ctrl holds for the rest of the gesture: if a pinch's Ctrl flag goes missing on some messages, the rate
        // still does not alternate between the two.
        fineCtrl_ = (fineCtrl_ && !newGesture) || fineRate;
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
        // Same limits as notches: the levels' ends (a zoom-out never jumps in when the view is further out already);
        // Ctrl and a factor: all.
        z = std::clamp(z, fineCtrl_ || step > 0 ? MinZoom() : std::min(cur, LowestLevel()), kMaxZoom);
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
        Log("wheel %+d%s %s: zoom %.4f -> %.4f, image point under the cursor (%.2f, %.2f)", delta, fineRate ? " fine-rate" : "",
            fine ? (fineCtrl_ ? "fine/fine-rate" : "fine") : zoomGlide_.on ? "notch, gliding" : "notch", before,
            zoomGlide_.on ? zoomGlide_.to : view_.zoom, (p.x - view_.originX) / view_.zoom, (p.y - view_.originY) / view_.zoom);
}

void App::MeasureShownStretch()
{
    if (!image_ || stretchOf_.lock() == image_) return;
    // Measured when it was read ahead (Loader::MeasureStretchAhead), or now; then kept with it for the next time it
    // is shown.
    const bool cached = shown_ && !shownIsPreview_ && loader_.ImageOf(shown_) == image_;
    const std::shared_ptr<const StretchStats> ahead = cached ? loader_.Stretch(shown_) : nullptr;
    if (ahead) {
        stretchStats_ = *ahead;
    } else {
        stretchStats_ = MeasureStretch(*image_);
        if (cached) loader_.KeepStretch(shown_, image_, stretchStats_);
    }
    stretchOf_ = image_;
    if (LogEnabled())
        Log("stretch: median %.6g, MADN %.6g of %.6g..%.6g, %s %.1f ms%s", stretchStats_.median[0], stretchStats_.madn[0],
            stretchStats_.base0, stretchStats_.base1, ahead ? "measured ahead in" : "measured now in", stretchStats_.ms,
            stretchStats_.gpu ? " on the GPU" : " on the CPU");
}

void App::FitStretch()
{
    // The images read ahead are measured for it (and a colour FITS picture for its auto colour).
    loader_.SetAutoStretch(astroStretchOn_ && settings_.stretchStf, stretchOn_ && settings_.stretchStf);
    loader_.SetFitsAutoColor(settings_.fitsAutoColor);
    if (!image_) return;
    Image& img = *image_;
    const float nominal = float(img.NominalMax());
    ComputeStats(img);
    ComputeLightPeak(img);
    lockApplied_ = false;
    stretchFlat_ = false;
    // (A lock is a stretch: a gray view's alone, as ShownStretch has it.)
    if (lock_.on && StretchView() && img.type == lock_.type && (img.NominalMax() == lock_.nominal || (img.depthGuessed && lock_.guessed)) && img.isGray == lock_.gray) {
        std::copy(lock_.lo, lock_.lo + 4, view_.lo);
        std::copy(lock_.hi, lock_.hi + 4, view_.hi);
        std::copy(lock_.mid, lock_.mid + 3, view_.mid);
        if (img.inverted != lock_.inverted)  // (DICOM MONOCHROME1 after MONOCHROME2, or the other way)
            for (int c = 0; c < 3; ++c) std::swap(view_.lo[c], view_.hi[c]);
        view_.colorManage = lock_.colorManage;
        lockApplied_ = true;
        return;
    }
    const Stretching mode = ShownStretch();
    for (float& m : view_.mid) m = 0.5f;
    if (img.IsCmyk()) {
        // Inks: the window is on the light they leave of the paper (image.hlsl), nominal - ink. Full: all of it; an
        // auto stretch: min..max of that light, of the ink shown alone, or the widest of the three colours (K's window
        // is the colours' mean: one window for the three takes it too).
        view_.colorManage = true;
        float lo = 0, hi = nominal;
        if (mode != Stretching::Full) {
            const uint32_t first = view_.channelMode ? view_.channelMode - 1 : 0, last = view_.channelMode ? first : 2;
            lo = nominal, hi = 0;
            for (uint32_t c = first; c <= std::min(last, 3u); ++c) {
                lo = std::min(lo, nominal - img.maxV[c]);
                hi = std::max(hi, nominal - img.minV[c]);
            }
            if (hi <= lo) hi = lo + 1;
        }
        for (int c = 0; c < 4; ++c) { view_.lo[c] = c < 3 ? lo : 0; view_.hi[c] = c < 3 ? hi : nominal; }
        if (img.NominalMax() != clipScale_) view_.clipHiOn = view_.clipLoOn = false;
        return;
    }
    if (mode == Stretching::Stf) {
        // The STF: the window from just below the sky background to the top, and the midtones balance that
        // brings the background to a quarter of full brightness (stretch.h).
        MeasureShownStretch();
        // A gray view's alone and a Bayer frame's sites (ShownStretch): a gray image's one channel, or one channel of a
        // colour image shown by itself, fitted to that channel's own statistics (unlinked; a frame's sites each by their
        // colour's, so its sky comes out grey and not as green as the sensor saw it).
        StretchStats stats = stretchStats_;
        if (img.depthGuessed) stats.base1 = std::max(stats.base1, StripNominal(img));  // (room for the deepest frame of a strip)
        const Stretch st = AutoStretch(img, stats, false);
        view_.colorManage = false;
        for (int c = 0; c < 3; ++c) {
            view_.lo[c] = st.lo[c];
            view_.hi[c] = st.hi[c];
            view_.mid[c] = st.mid[c];
        }
        view_.lo[3] = 0;
        view_.hi[3] = nominal;
        stretchFlat_ = !st.stretched;
        if (img.NominalMax() != clipScale_) view_.clipHiOn = view_.clipLoOn = false;
        if (img.inverted)
            for (int c = 0; c < 3; ++c) std::swap(view_.lo[c], view_.hi[c]);
        return;
    }
    bool useAuto = mode == Stretching::MinMax;
    // A DICOM file with a window of its own (Window Center / Width, or a VOI LUT's range) opens through it, as a
    // DICOM viewer shows it, in place of its full bit depth (one among its values: Image::UsesFileWindow).
    const bool fileWindow = mode == Stretching::Full && img.UsesFileWindow();
    // PQ / HLG / BT.2020: full bit depth = the whole signal range through the colour transform; an auto stretch
    // shows the raw signal min..max instead (no transform), like any other image.
    view_.colorManage = mode == Stretching::Full;
    if (img.type == PixelType::F32 && !useAuto && !fileWindow && !img.color.Managed()) {
        // Float data outside [0,1] (raw sensor values, depth, ...) is shown min..max.
        for (uint32_t c = 0; c < std::min(img.channels, 3u); ++c)
            if (img.maxV[c] > 1.0f || img.minV[c] < 0.0f) useAuto = true;
    }
    float lo = 0, hi = float(StripNominal(img));
    if (useAuto) {
        const uint32_t colorCh = img.isGray ? 1u : img.IsRawBayer() ? 3u : img.channels;  // a mosaic's statistics are of its demosaiced pixels
        lo = img.minV[0];
        hi = img.maxV[0];
        for (uint32_t c = 1; c < std::min(3u, colorCh); ++c) {
            lo = std::min(lo, img.minV[c]);
            hi = std::max(hi, img.maxV[c]);
        }
        if (hi <= lo) hi = lo + (img.type == PixelType::F32 ? 1e-6f : 1.0f);
    } else if (fileWindow) {
        lo = img.windowLo;
        hi = img.windowHi;
    }
    // Inverted (MONOCHROME1): the window turned round, its low end white (the views take lo above hi).
    if (img.inverted) std::swap(lo, hi);
    for (int c = 0; c < 3; ++c) { view_.lo[c] = lo; view_.hi[c] = hi; }
    // Min..max of one channel of a colour image shown by itself (or a Bayer frame's sites): that channel's own, as the
    // STF fits it.
    if (mode == Stretching::MinMax && !img.isGray && img.srcChannels >= 3) {
        for (int c = 0; c < 3; ++c) {
            float l = img.minV[c], h = img.maxV[c];
            if (h <= l) h = l + (img.type == PixelType::F32 ? 1e-6f : 1.0f);
            if (img.inverted) std::swap(l, h);
            view_.lo[c] = l;
            view_.hi[c] = h;
        }
    }
    view_.lo[3] = 0;
    view_.hi[3] = nominal;
    // The clipping marks are values of the depth they were put on: an image of another depth goes without them.
    if (img.NominalMax() != clipScale_) view_.clipHiOn = view_.clipLoOn = false;
}

std::wstring App::StretchText() const
{
    const Stretching shown = ShownStretch();
    std::wstring t;
    if (lockApplied_ && lock_.byHand && image_) {
        return L"by hand (" + FormatSample(*image_, std::min(view_.lo[0], view_.hi[0])) + L".." +
               FormatSample(*image_, std::max(view_.lo[0], view_.hi[0])) + (image_->inverted ? L"), inverted" : L")");
    }
    if (shown == Stretching::Full && image_ && image_->UsesFileWindow()) t = L"the file's window (" + Utf8ToWide(image_->windowText) + L")";
    else if (shown == Stretching::Full && image_ && !StretchView())
        t = L"full bit depth (a colour image: the stretch is for gray images, one channel alone and Bayer sites)";
    else if (shown == Stretching::Full)
        t = StretchMode() == Stretching::Stf ? L"full bit depth (the log helix, in place of the STF)" : L"full bit depth";
    else if (shown == Stretching::MinMax) t = L"auto, min..max";
    else t = stretchFlat_ ? L"auto, STF (no spread to stretch: min..max)" : L"auto, STF";
    if (image_ && image_->inverted) t += L", inverted";
    return t;
}

bool App::ScreenToImage(int sx, int sy, int& ix, int& iy) const
{
    if (!image_ || Decoding()) return false;
    double x, y;
    WindowToImage(sx + 0.5, sy + 0.5, x, y);
    ix = int(std::floor(x));
    iy = int(std::floor(y));
    return ix >= 0 && iy >= 0 && ix < int(image_->FullWidth()) && iy < int(image_->FullHeight());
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

// The bar's turn buttons: rotate (clockwise; the right button counter-clockwise), flip (horizontally; the right button
// vertically).
void App::ToolButton(int b, bool right)
{
    if (b == 0) Orient(right ? 8 : 6);
    else Orient(right ? 4 : 2);
}

namespace {
// The orientation of a turn of the buttons' icons: quarter quarters clockwise, then the flips across the screen.
int LookOrientation(int quarter, bool h, bool v)
{
    static const int kQuarter[4] = {1, 6, 3, 8};
    return ComposeOrientation(ComposeOrientation(kQuarter[quarter & 3], h ? 2 : 1), v ? 4 : 1);
}
}  // namespace

int App::FileTurn() const
{
    return image_ ? (original_ ? original_ : image_)->orientation : 1;
}

const App::TurnLook& App::Look() const
{
    const int shown = ComposeOrientation(FileTurn(), view_.orientation);
    const std::wstring path = image_ ? ShownPath() : std::wstring();
    if (turnLook_.path == path && LookOrientation(turnLook_.quarter, turnLook_.h, turnLook_.v) == shown) return turnLook_;
    static const int kPlainest[12][3] = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {3, 0, 0}, {0, 1, 0}, {0, 0, 1},
                                         {1, 1, 0}, {1, 0, 1}, {2, 1, 0}, {2, 0, 1}, {3, 1, 0}, {3, 0, 1}};
    turnLook_ = TurnLook{0, false, false, path};
    for (const auto& t : kPlainest)
        if (LookOrientation(t[0], t[1] != 0, t[2] != 0) == shown) {
            turnLook_.quarter = t[0];
            turnLook_.h = t[1] != 0;
            turnLook_.v = t[2] != 0;
            break;
        }
    return turnLook_;
}

void App::Orient(int by)
{
    if (!image_) return;
    // The buttons' look, each key changing its own (by turns after what is shown, across the screen's axes).
    TurnLook look = Look();
    if (by == 6 || by == 8) {
        look.quarter = (look.quarter + (by == 6 ? 1 : 3)) & 3;
        std::swap(look.h, look.v);
    } else if (by == 3) {
        look.quarter = (look.quarter + 2) & 3;
    } else if (by == 2) {
        look.h = !look.h;
    } else if (by == 4) {
        look.v = !look.v;
    }
    if (look.h && look.v) {  // both flips: a half turn, for the flip icon has one flip to show
        look.quarter = (look.quarter + 2) & 3;
        look.h = look.v = false;
    }
    SetOrientation(ComposeOrientation(view_.orientation, by));
    turnLook_ = look;  // Look() keeps it when it is what is shown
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

bool App::StretchView() const
{
    return GrayView() || (image_ && view_.cfa != 0 && image_->BayerSites());
}

bool App::ColorMapped() const
{
    return view_.colorMap != 0 && GrayView();
}

bool App::HelixShown() const
{
    return view_.colorMap == uint32_t(ColorMap::LogHelix) && GrayView();
}

App::Stretching App::ShownStretch() const
{
    const Stretching mode = StretchMode();
    // The stretch is the colour map's: a gray view's alone (a gray image, or one channel shown by itself), and a Bayer
    // frame's sites (StretchView). A colour picture is shown at its full bit depth; its tone is the tone levels' (H)
    // and the curves' (C).
    if (!StretchView()) return Stretching::Full;
    // A camera RAW's mosaic is not stretched: LibRaw's brightness curve is already in what it shows.
    return mode == Stretching::Stf && (HelixShown() || (image_ && image_->IsRawBayer())) ? Stretching::Full : mode;
}

void App::SetColorMap(uint32_t m)
{
    if (m >= kColorMapCount) return;
    const bool helixWas = HelixShown();
    view_.colorMap = m;
    if (HelixShown() != helixWas && StretchMode() == Stretching::Stf) FitStretch();  // the stretch, or full bit depth for the helix
    Log("colour map -> %s", WideToUtf8(ColorMapLabel(ColorMap(m))).c_str());
    std::wstring t = std::wstring(L"Colour map: ") + ColorMapLabel(ColorMap(m));
    if (view_.MapShapeNow() != 0) t += L", " + MapShapeText(ColorMap(m), view_.MapShapeNow());  // as varied on its bar
    if (m != 0 && image_ && !ColorMapped()) t += L"  (gray images, or one channel: Ctrl+1..4)";
    else if (HelixShown() && StretchMode() == Stretching::Stf) t += L"  (in place of the STF: full bit depth)";
    Toast(t, 1100);
    Invalidate();
}

// View > Colour map > Shaded relief (Alt+R): a gray image's values as heights, lit from the upper left (relief.h). For the
// session, as the colour map; its shader is made with the first frame that has it.
std::wstring App::ReliefText() const
{
    wchar_t t[48];
    if (view_.reliefFactor > 0) swprintf(t, 48, L"\u00D7%g", view_.reliefFactor);
    else if (!image_) return L"auto";
    else {
        const ReliefGround g = ReliefGroundOf(*image_, view_);
        if (!g.located) return L"auto";
        swprintf(t, 48, L"auto \u00D7%.1f", ReliefExaggeration(g, 0, view_.zoom));
    }
    return t;
}

void App::SetRelief(bool on, float factor)
{
    view_.relief = on;
    view_.reliefFactor = factor;
    Log("shaded relief %s, height %g", on ? "on" : "off", factor);
    std::wstring t = on ? L"Shaded relief: heights " + ReliefText() : std::wstring(L"Shaded relief: off");
    if (on && image_ && !GrayView()) t += L"  (gray images, or one channel: Ctrl+1..4)";
    Toast(t, 1500);
    Invalidate();
}

// View > Colour map > Display colour map: the colour map as a bar at the edge opposite the icon bar's (the left one
// unless it moved: Settings > Layout), from the window's low end (its bottom, or its left end along the top or bottom
// edge) to its high end, for a gray view. A click on it puts a clipping warning mark there: in its upper half the high one
// (pixels at or above it are painted its colour), in its lower half the low one (at or below). Held, the mark then
// follows the mouse one value a pixel, whatever the bar's scale, so a 16-bit mark is set to the unit. A right-click
// clears a mark (on its arrow) or both; the right button dragged sideways varies the map (SetMapShape). For the
// session, like the colour map; off clears the marks.
namespace {
int BarChannel(const ViewState& v) { return v.channelMode == 0 ? 0 : int(v.channelMode) - 1; }

bool BarAcross(const D2D1_RECT_F& bar) { return bar.right - bar.left > bar.bottom - bar.top; }  // along the top or bottom

// Where value is along the bar: its y (its x along the top or bottom edge).
float BarY(const ViewState& v, const D2D1_RECT_F& bar, double value)
{
    const int c = BarChannel(v);
    const double range = double(v.hi[c]) - v.lo[c];
    double f = range != 0 ? std::clamp((value - v.lo[c]) / range, 0.0, 1.0) : 0.0;
    if (c < 3) f = Mtf(v.mid[c], f);  // the bar is of what is shown: through the stretch
    return BarAcross(bar) ? float(bar.left + f * (bar.right - bar.left)) : float(bar.bottom - f * (bar.bottom - bar.top));
}

double BarValue(const ViewState& v, const D2D1_RECT_F& bar, float at)
{
    const int c = BarChannel(v);
    double f = BarAcross(bar) ? std::clamp(double(at - bar.left) / (bar.right - bar.left), 0.0, 1.0)
                              : std::clamp(double(bar.bottom - at) / (bar.bottom - bar.top), 0.0, 1.0);
    if (c < 3) f = Mtf(1.0 - v.mid[c], f);  // the stretch's inverse
    return v.lo[c] + f * (double(v.hi[c]) - v.lo[c]);
}

// A point's place along the bar the way its values go up (a drag's measure): -y, or x along the top or bottom.
int BarUp(const D2D1_RECT_F& bar, int x, int y) { return BarAcross(bar) ? x : -y; }
} // namespace

void App::SetColorBar(bool on)
{
    colorBar_ = on;
    if (!on) {
        barDrag_ = barHot_ = -1;
        if (GetCapture() == hwnd_) ReleaseCapture();
        view_.clipHiOn = view_.clipLoOn = false;
    }
    Log("colour map bar %s", on ? "on" : "off");
    // Short enough for a small window; Settings' Keys & help page has the rest (drag, right-click).
    const wchar_t* t = !on ? L"Colour bar off" : image_ && !GrayView() ? L"Colour bar: gray images, or one channel (Ctrl+1..4)"
                                                                       : L"Colour bar: click it for a clipping warning";
    Toast(t, on ? 2000 : 900);
    Invalidate();
}

// The bar's place (client px), at the edge opposite the icon bar's: at the left (right) edge below the info panel if
// there is room, above the status panel, at most 480 px high, its ends' values above and below it; along the bottom
// (top) edge at most 480 px wide, in the middle, its ends' values either side. Not while a slider is up (they take
// the edges). False: not shown.
bool App::ColorBarRect(D2D1_RECT_F& bar) const
{
    if (!colorBar_ || browse_.on || pageRow_.on || !GrayView() || clientW_ <= 0 || clientH_ <= 0) return false;
    const Edge edge = Opposite(settings_.toolBarEdge);
    const float s = DpiScale(), label = std::round(22 * s), margin = std::round(10 * s), least = 64 * s;
    const float status = StatusRoom(), thick = std::round(14 * s), off = std::round(16 * s);
    if (!Across(edge)) {
        const float bottom = std::round(float(clientH_) - margin - label - status);
        float top = margin + label;
        if (edge == Edge::Left && infoBottom_ > 0 && bottom - (infoBottom_ + margin + label) >= least)
            top = std::round(infoBottom_ + margin + label);
        if (bottom - top < least) return false;
        const float h = std::min(bottom - top, std::round(480 * s));
        bar.top = std::round(top + (bottom - top - h) / 2);
        bar.bottom = bar.top + h;
        bar.left = edge == Edge::Left ? off : float(clientW_) - off - thick;
        bar.right = bar.left + thick;
        return true;
    }
    const float room = std::round(96 * s), left = margin + room, right = float(clientW_) - margin - room;
    if (right - left < least) return false;
    const float w = std::min(right - left, std::round(480 * s));
    bar.left = std::round((left + right - w) / 2);
    bar.right = bar.left + w;
    float top = off;
    if (edge == Edge::Top && infoBottom_ > 0) top = std::round(infoBottom_ + margin);  // below the info panel
    bar.top = edge == Edge::Top ? top : float(clientH_) - status - off - thick;
    bar.bottom = bar.top + thick;
    return bar.bottom <= float(clientH_) - status;
}

// The marks' arrows sit at their values; their labels move apart when they would cover each other, high above.
void App::ColorBarMarks(const D2D1_RECT_F& bar, float arrowY[2], float labelY[2]) const
{
    arrowY[0] = labelY[0] = BarY(view_, bar, view_.clipLo);
    arrowY[1] = labelY[1] = BarY(view_, bar, view_.clipHi);
    // Up the bar (its values' way): -y, or +x along the top or bottom, where the labels sit side by side.
    const float dir = BarAcross(bar) ? 1.0f : -1.0f, gap = (BarAcross(bar) ? 100 : 20) * DpiScale();
    if (view_.clipLoOn && view_.clipHiOn && (labelY[1] - labelY[0]) * dir < gap) {
        const float mid = (arrowY[0] + arrowY[1]) / 2;
        labelY[1] = mid + dir * gap / 2;
        labelY[0] = mid - dir * gap / 2;
    }
}

// The ends' tabs: below and above the bar, as wide as the value written on them (Consolas, a digit 0.55 of its size).
bool App::ColorBarEnd(const D2D1_RECT_F& bar, int end, D2D1_RECT_F& tab) const
{
    if (!image_ || BarChannel(view_) > 2) return false;  // alpha: a window of its own (0..full), not the levels
    const float s = DpiScale(), h = std::round(17 * s);
    const int c = BarChannel(view_);
    const size_t chars = FormatSample(*image_, end ? view_.hi[c] : view_.lo[c]).size();
    if (BarAcross(bar)) {  // either side of it: the low end's left, the high end's right
        const float width = std::round(float(chars) * 7.2f * s + 9 * s);
        tab.top = std::round((bar.top + bar.bottom) / 2 - h / 2);
        tab.bottom = tab.top + h;
        tab.left = end ? bar.right + std::round(4 * s) : bar.left - std::round(4 * s) - width;
        tab.right = tab.left + width;
        return true;
    }
    const float width = std::max(float(chars) * 7.2f * s + 5 * s, bar.right - bar.left + 3 * s);
    if (Opposite(settings_.toolBarEdge) == Edge::Right) {  // at the right edge: reaching left from it
        tab.right = bar.right + std::round(3 * s);
        tab.left = std::round(bar.right - width);
    } else {
        tab.left = bar.left - std::round(3 * s);
        tab.right = std::round(bar.left + width);
    }
    tab.top = end ? bar.top - std::round(3 * s) - h : bar.bottom + std::round(3 * s);
    tab.bottom = tab.top + h;
    return true;
}

// What client point (x, y) is over: 3 / 4 the tab of the bar's low / high end; 0 / 1 the low / high mark (its arrow
// or label); 2 the bar; -1 none. The tabs first: a mark's label near an end can sit over one.
int App::ColorBarHit(int x, int y) const
{
    D2D1_RECT_F bar;
    if (!ColorBarRect(bar)) return -1;
    const float s = DpiScale(), fx = float(x), fy = float(y);
    for (int end = 1; end >= 0; --end) {
        D2D1_RECT_F tab;
        if (ColorBarEnd(bar, end, tab) && fx >= tab.left - 3 * s && fx <= tab.right + 3 * s && fy >= tab.top - 2 * s && fy <= tab.bottom + 2 * s)
            return 3 + end;
    }
    float arrowY[2], labelY[2];
    ColorBarMarks(bar, arrowY, labelY);
    const bool on[2] = {view_.clipLoOn, view_.clipHiOn};
    const Edge edge = Opposite(settings_.toolBarEdge);
    for (int i = 1; i >= 0; --i) {
        if (!on[i]) continue;
        // A mark's arrow and its label sit on the window's side of the bar.
        if (!BarAcross(bar)) {
            const bool right = edge == Edge::Left;  // the side they sit on
            const bool reach = right ? fx >= bar.left - 4 * s && fx <= bar.right + 130 * s : fx >= bar.left - 130 * s && fx <= bar.right + 4 * s;
            const bool nearBar = right ? fx <= bar.right + 12 * s : fx >= bar.left - 12 * s;
            if (reach && (std::fabs(fy - labelY[i]) <= 10 * s || (nearBar && std::fabs(fy - arrowY[i]) <= 6 * s))) return i;
        } else {
            const bool below = edge == Edge::Top;
            const float d = below ? fy - bar.bottom : bar.top - fy;  // how far past the bar on that side
            if ((std::fabs(fx - labelY[i]) <= 45 * s && d >= 8 * s && d <= 36 * s) || (std::fabs(fx - arrowY[i]) <= 6 * s && d >= -1 && d <= 12 * s))
                return i;
        }
    }
    if (BarAcross(bar) ? fy >= bar.top - 6 * s && fy <= bar.bottom + 6 * s && fx >= bar.left && fx <= bar.right
                       : fx >= bar.left - 6 * s && fx <= bar.right + 6 * s && fy >= bar.top && fy <= bar.bottom)
        return 2;
    return -1;
}

// A button pressed at (x, y): false when that is not on the bar (the press is then a pan or a selection).
bool App::ColorBarPress(int x, int y, bool right)
{
    const int hit = ColorBarHit(x, y);
    if (hit < 0) return false;
    if (right) {  // sideways, the map's variation; let go where it was pressed, a right-click (ColorBarRelease)
        barDrag_ = 5;
        barShapeHit_ = hit;
        barShapeX_ = x;
        barShapeFrom_ = view_.MapShapeNow();
        barShapeMoved_ = false;
        SetCapture(hwnd_);
        return true;
    }
    if (hit >= 3) {  // an end: the left button holds it
        if (!image_) return true;
        D2D1_RECT_F bar;
        ColorBarRect(bar);
        const int c = BarChannel(view_);
        std::copy(view_.lo, view_.lo + 3, barEndLo_);
        std::copy(view_.hi, view_.hi + 3, barEndHi_);
        barEndStep_ = (double(view_.hi[c]) - view_.lo[c]) / std::max(1.0f, BarAcross(bar) ? bar.right - bar.left : bar.bottom - bar.top);
        barEndMoved_ = 0;
        barDrag_ = hit;
        barDragY_ = BarUp(bar, x, y);
        SetCapture(hwnd_);
        Invalidate();
        return true;
    }
    int mark = hit;
    D2D1_RECT_F bar{};
    ColorBarRect(bar);
    if (hit == 2) {
        mark = BarAcross(bar) ? (float(x) > (bar.left + bar.right) / 2 ? 1 : 0) : (float(y) < (bar.top + bar.bottom) / 2 ? 1 : 0);
        SetClipMark(mark, true, ClipMarkValue(BarValue(view_, bar, BarAcross(bar) ? float(x) : float(y))));
    }
    barDrag_ = mark;
    barDragY_ = BarUp(bar, x, y);
    barDragValue_ = mark ? view_.clipHi : view_.clipLo;
    SetCapture(hwnd_);
    return true;
}

// The held mark follows the mouse: up a pixel, one more (a float image: a power of ten near a thousandth of the window).
void App::ColorBarDrag(int x, int y)
{
    if (barDrag_ < 0 || !image_) return;
    if (barDrag_ == 5) {
        // The right button: to the right, the map further from itself (Gray and Inferno lighter, Viridis's hues
        // further apart, the helix turning faster), half its way in 200 pixels; Shift: a tenth of that.
        const float s = DpiScale();
        if (!barShapeMoved_ && std::abs(x - barShapeX_) < 4 * s) return;  // not yet a drag: a right-click
        barShapeMoved_ = true;
        const float rate = (GetKeyState(VK_SHIFT) < 0 ? 0.1f : 1.0f) / (200.0f * s);
        barShapeFrom_ = std::clamp(barShapeFrom_ + float(x - barShapeX_) * rate, -1.0f, 1.0f);
        barShapeX_ = x;
        // A few pixels about the map as it is: that (the value dragged on keeps its place, so it goes on through).
        SetMapShape(std::fabs(barShapeFrom_) < 0.02f ? 0.0f : barShapeFrom_, true);
        return;
    }
    D2D1_RECT_F bar{};
    if (!ColorBarRect(bar)) return;  // (gone under a slider)
    y = -BarUp(bar, x, y);  // up the bar is a smaller y, as at the left edge
    if (barDrag_ >= 3) {
        // An end: up the bar, the way its values go (lo to hi, which an inverted image has the other way round), by
        // the window's width over the bar's height a pixel, as it was pressed; Shift: a tenth of that.
        barEndMoved_ += double(-barDragY_ - y) * barEndStep_ * (GetKeyState(VK_SHIFT) < 0 ? 0.1 : 1.0);
        barDragY_ = -y;
        const bool high = barDrag_ == 4, integer = image_->type != PixelType::F32;
        const double full = image_->NominalMax();
        const int c = BarChannel(view_);
        // The ends keep their order and a gap: a whole value of an integer image, a millionth of the window of a float one.
        const double sign = barEndHi_[c] >= barEndLo_[c] ? 1 : -1;
        const double gap = integer ? 1 : std::max(1e-6 * std::fabs(double(barEndHi_[c]) - barEndLo_[c]), 1e-12);
        double moved = integer ? std::round(barEndMoved_) : barEndMoved_;
        // (the held end of channel c: the others go by as much)
        const double held = (high ? barEndHi_[c] : barEndLo_[c]) + moved, other = high ? barEndLo_[c] : barEndHi_[c];
        double v = held;
        if (integer) v = std::clamp(v, 0.0, full);
        if (high && sign * (v - other) < gap) v = other + sign * gap;
        if (!high && sign * (other - v) < gap) v = other - sign * gap;
        moved = v - (high ? barEndHi_[c] : barEndLo_[c]);
        float* ends = high ? view_.hi : view_.lo;
        const float* from = high ? barEndHi_ : barEndLo_;
        bool changed = false;
        for (int k = 0; k < 3; ++k) {
            const float nv = float(from[k] + moved);
            changed |= nv != ends[k];
            ends[k] = nv;
        }
        if (changed) {
            CaptureStretchLock();  // kept for the images after this one, as Lock stretch keeps it
            lock_.byHand = true;
        }
        Invalidate();
        return;
    }
    double step = 1;
    if (image_->type == PixelType::F32) {
        const int c = BarChannel(view_);
        const double range = std::max(std::fabs(double(view_.hi[c]) - view_.lo[c]), 1e-12);
        step = std::pow(10.0, std::floor(std::log10(range / 1000)));
    }
    SetClipMark(barDrag_, true, ClipMarkValue(barDragValue_ + double(-barDragY_ - y) * step));
}

void App::ColorBarRelease()
{
    if (barDrag_ < 0) return;
    const int i = barDrag_;
    barDrag_ = -1;
    if (i == 5) {
        if (GetCapture() == hwnd_) ReleaseCapture();
        if (barShapeMoved_) {
            const ColorMap m = view_.colorMap < kColorMapCount ? ColorMap(view_.colorMap) : ColorMap::Gray;
            Log("colour map %s varied: %.3f (%s)", WideToUtf8(ColorMapLabel(m)).c_str(), view_.MapShapeNow(),
                WideToUtf8(MapShapeText(m, view_.MapShapeNow())).c_str());
        } else if (barShapeHit_ < 3) {  // a right-click: a mark cleared (on its arrow), or both
            if (barShapeHit_ != 1) SetClipMark(0, false, 0);
            if (barShapeHit_ != 0) SetClipMark(1, false, 0);
        }
        Invalidate();
        return;
    }
    if (i >= 3) {
        const int c = BarChannel(view_);
        if (view_.lo[c] != barEndLo_[c] || view_.hi[c] != barEndHi_[c])
            Log("levels by hand: %.10g..%.10g (was %.10g..%.10g)", view_.lo[c], view_.hi[c], barEndLo_[c], barEndHi_[c]);
        if (GetCapture() == hwnd_) ReleaseCapture();
        Invalidate();
        return;
    }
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

void App::SetMapShape(float shape, bool toast)
{
    const uint32_t m = view_.colorMap < kColorMapCount ? view_.colorMap : 0;
    shape = std::clamp(shape, -1.0f, 1.0f);
    view_.mapShape[m] = shape;
    if (toast) {
        std::wstring t = std::wstring(ColorMapLabel(ColorMap(m))) + L": " + MapShapeText(ColorMap(m), shape);
        if (shape != 0 && barDrag_ == 5) t += L"  \u00B7  two right clicks: as it is";
        Toast(t, 1500);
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
    Hud::BarEnd ends[2];
    for (int i = 0; i < 2; ++i) {
        ends[i].text = FormatSample(*image_, i ? view_.hi[c] : view_.lo[c]);
        ends[i].tab = ColorBarEnd(bar, i, ends[i].rect);
        ends[i].lit = barDrag_ == 3 + i || (barDrag_ < 0 && barHot_ == 3 + i);
    }
    // A DICOM file's own window (its Window Center / Width), which it opens through: where it is on the bar while the
    // levels are another window (auto, or set by hand on the bar's ends).
    Hud::BarSpan span;
    if (image_->HasFileWindow() && c < 3) {
        const double w0 = image_->windowLo, w1 = image_->windowHi;
        const float y0 = BarY(view_, bar, w0), y1 = BarY(view_, bar, w1);
        const double a = std::min(view_.lo[c], view_.hi[c]), z = std::max(view_.lo[c], view_.hi[c]);
        const bool in0 = w0 > a && w0 < z, in1 = w1 > a && w1 < z, same = w0 == a && w1 == z;
        if (!same && (std::fabs(y0 - y1) >= 1 || in0 || in1)) {
            span.on = true;
            span.top = std::min(y0, y1);
            span.bottom = std::max(y0, y1);
            span.topTick = y0 < y1 ? in0 : in1;
            span.bottomTick = y0 < y1 ? in1 : in0;
        }
    }
    hud_.ColorBar(bar, uint32_t(map), ends, span, marks, int(Opposite(settings_.toolBarEdge)), view_.MapShapeNow());
}

// ---------------------------------------------------------------------------------------------- tools
void App::RectInMemory(const int full[4], int out[4]) const
{
    const double s = image_->tiles ? image_->scale : 1.0;
    out[0] = std::min(int(std::floor(full[0] / s)), int(image_->width));
    out[1] = std::min(int(std::floor(full[1] / s)), int(image_->height));
    out[2] = std::min(int(std::ceil(full[2] / s)), int(image_->width));
    out[3] = std::min(int(std::ceil(full[3] / s)), int(image_->height));
}

bool App::WholeFits() const
{
    if (!image_) return false;
    uint64_t bytes = uint64_t(image_->FullWidth()) * image_->FullHeight() * image_->PixelBytes();
    if (image_->tiles) bytes = std::max(bytes, image_->tiles->WholeBytes());
    return bytes <= TiffMemoryBudget() && bytes <= FreeMemory() / 4 * 3;
}

bool App::NeedWhole()
{
    if (!image_ || !image_->tiles || !WholeFits()) return false;
    if (shown_) {  // (else asked for already)
        loader_.DecodeWhole(CurrentSource());
        shown_.reset();
        loader_.Request({CurrentSource()});
    }
    wchar_t text[128];
    swprintf(text, std::size(text), L"This needs every pixel: decoding the whole image (%.1f GB)",
             double(image_->FullWidth()) * image_->FullHeight() * image_->PixelBytes() / (1 << 30));
    Toast(text, 2500);
    return true;
}

ImagePtr App::SelectionImage()
{
    if (!image_ || Decoding()) return nullptr;
    if (image_->tiles) {
        if (!hasRoi_) {
            if (!NeedWhole()) Toast(L"Too large for the memory to take whole: select a part first (right-drag)", 3000);
            return nullptr;
        }
        const int rect[4] = {std::max(roiX0_, 0), std::max(roiY0_, 0), std::min(roiX1_, int(image_->FullWidth())), std::min(roiY1_, int(image_->FullHeight()))};
        if (rect[2] <= rect[0] || rect[3] <= rect[1]) return nullptr;
        if (ImagePtr had = tilePart_.lock(); had && tilePartOf_.lock() == image_ && std::equal(rect, rect + 4, tilePartRect_)) return had;
        const uint32_t w = uint32_t(rect[2] - rect[0]), h = uint32_t(rect[3] - rect[1]);
        // Half of the memory free now: what is done with it (turned, adjusted, encoded) takes as much again.
        MEMORYSTATUSEX ms{sizeof(ms)};
        const uint64_t bytes = uint64_t(w) * h * image_->PixelBytes(), most = GlobalMemoryStatusEx(&ms) ? ms.ullAvailPhys / 2 : uint64_t(2) << 30;
        if (bytes > most) {
            wchar_t text[160];
            swprintf(text, std::size(text), L"%u\u00D7%u is too large for the memory (%.1f GB, %.1f GB free): select a smaller part", w, h,
                     double(bytes) / (1 << 30), double(ms.ullAvailPhys) / (1 << 30));
            Toast(text, 3500);
            return nullptr;
        }
        const HCURSOR cursor = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        const double t0 = NowMs();
        std::string err;
        ImagePtr part = image_->tiles->Read(0, uint32_t(rect[0]), uint32_t(rect[1]), w, h, err);
        SetCursor(cursor);
        Log("selection %ux%u at (%d, %d) read from the file: %s, %.1f ms", w, h, rect[0], rect[1], part ? "done" : err.c_str(), NowMs() - t0);
        if (!part) {
            Toast(L"The selection cannot be read: " + W(err), 3500);
            return nullptr;
        }
        // The bits its samples use were found from the picture in memory, whose peaks are lower: enough of them for this part.
        if (part->type == PixelType::U16 && part->bitDepth < 16 && !part->IsCmyk()) {
            ComputeStats(*part);
            float most = 0;
            for (uint32_t c = 0; c < std::min(part->isGray ? 1u : 3u, part->channels); ++c) most = std::max(most, part->maxV[c]);
            while (part->bitDepth < 16 && most >= float(1u << part->bitDepth)) ++part->bitDepth;
        }
        part->color = image_->color;  // (what CropImage takes along)
        part->alphaOnBackground = image_->alphaOnBackground;
        part->format = image_->format;
        part->decoder = image_->decoder;
        part->details = Format("crop %ux%u at (%d, %d)", w, h, rect[0], rect[1]);
        if (image_->geo) part->geo = std::make_shared<const GeoRef>(image_->geo->Cropped(uint32_t(rect[0]), uint32_t(rect[1]), w, h));
        part->bandPick = image_->bandPick;
        tilePart_ = part;
        tilePartOf_ = image_;
        std::copy(rect, rect + 4, tilePartRect_);
        return part;
    }
    if (!hasRoi_) return image_;
    return CropImage(*image_, uint32_t(roiX0_), uint32_t(roiY0_), uint32_t(roiX1_ - roiX0_), uint32_t(roiY1_ - roiY0_));
}

void App::CopySelection()
{
    ImagePtr img = PixelsForOutput(SelectionImage());
    if (!img) return;
    std::string err;
    if (!(img = OutputImage(img, err))) { Toast(L"Copy failed: " + W(err), 3000); return; }
    // The file's ICC profile into the PNG, as Save writes it. Not its EXIF: a paste can upload the PNG as it is
    // (camera, place, time), and nobody asked for those by copying pixels.
    SourceMeta meta;
    ReadSourceMeta(ShownFile(), meta, ShownPage());
    AddExifSpaceIcc(meta, ShownFile());  // (a camera JPEG's Adobe RGB, from the EXIF left out below)
    meta.exif.Clear();
    if (CopyToClipboard(hwnd_, *img, view_, err, &meta)) {
        std::wstring what = img->type == PixelType::U16 ? L"bitmap + 16-bit PNG" : img->type == PixelType::F32 ? L"bitmap" : L"bitmap + PNG";
        Toast(L"Copied " + std::to_wstring(img->width) + L"×" + std::to_wstring(img->height) + L" (" + what + L")");
    } else {
        Toast(L"Copy failed: " + W(err));
    }
}

// Copy view (Ctrl+Shift+C): the part of the image the window shows, as Deneb draws it there (zoom, rotation, filter,
// adjustments, colour map, pixel grid and values), drawn again on its own, nothing that is drawn over it (marks,
// panels, icons): an sRGB bitmap. The image's colours go to sRGB's, not the monitor's; an HDR image is as on an SDR
// monitor. Of continuous frames, those beside it that are drawn from their pixels as well (not the thumbnails).
bool App::ViewPixels(std::vector<uint8_t>& rgb, uint32_t& cw, uint32_t& ch, bool& partial, const wchar_t*& why)
{
    if (!image_ || !gpu_ || !swapReady_) { why = L"Copy view: no image on screen"; return false; }
    const int w = int(renderer_.Width()), h = int(renderer_.Height());
    double left = view_.originX, top = view_.originY, right = left + DisplayWidth() * view_.zoom, bottom = top + DisplayHeight() * view_.zoom;
    StripBegin();
    for (const StripPicture& p : stripShown_) {
        if (!p.gpu) continue;
        left = std::min(left, p.frame.x);
        top = std::min(top, p.frame.y);
        right = std::max(right, p.frame.x + p.frame.w);
        bottom = std::max(bottom, p.frame.y + p.frame.h);
    }
    const int x0 = std::clamp(int(std::lround(left)), 0, w), y0 = std::clamp(int(std::lround(top)), 0, h);
    const int x1 = std::clamp(int(std::lround(right)), 0, w), y1 = std::clamp(int(std::lround(bottom)), 0, h);
    if (x1 <= x0 || y1 <= y0) { why = L"Copy view: the image is outside the window"; return false; }
    const auto toSrgb = [this](const Image& img) {  // (null: drawn as stored, which is sRGB already)
        std::string err;
        const ColorProfile src = settings_.colorManagement ? ImageProfile(img) : ColorProfile{};
        return !settings_.colorManagement || src.IsSrgb() ? nullptr : ColorConversion::Make(src, DisplayColorFromFile({}), err);
    };
    AdjustConstants adjustConstants;
    CurveTable* curveTable = nullptr;
    const AdjustConstants* adjust = DrawAdjust(adjustConstants, curveTable);
    cw = uint32_t(x1 - x0);
    ch = uint32_t(y1 - y0);
    why = L"Copy view failed: the image could not be drawn";
    return renderer_.RenderView(*gpu_, *image_, view_, adjust, curveTable, toSrgb(*image_), UINT(x0), UINT(y0), cw, ch, rgb, partial,
                                [&] { StripDraw([&](const ImagePtr& img) { return toSrgb(*img); }); });
}

void App::CopyView()
{
    const double t0 = NowMs();
    std::vector<uint8_t> rgb;
    uint32_t cw = 0, ch = 0;
    bool partial = false;
    const wchar_t* why = L"";
    if (!ViewPixels(rgb, cw, ch, partial, why)) { Toast(why, 2500); return; }
    const double t1 = NowMs();
    std::string err;
    const bool copied = CopyRgbToClipboard(hwnd_, rgb.data(), cw, ch, err);
    Log("copy view %ux%u: drawn and read in %.1f ms, onto the clipboard in %.1f ms%s", cw, ch, t1 - t0, NowMs() - t1,
        partial ? " (tiles still to come)" : "");
    if (copied)
        Toast(L"Copied the view " + std::to_wstring(cw) + L"×" + std::to_wstring(ch) +
                  (partial ? L" (still loading here: not all of it at full detail yet)" : L""),
              partial ? 2500 : 1800);
    else
        Toast(L"Copy view failed: " + W(err));
}

const AdjustConstants* App::DrawAdjust(AdjustConstants& c, CurveTable*& curve)
{
    // Brightness / contrast of the file on screen, if any: applied by the image shader (what a save bakes in).
    curve = nullptr;
    if (keyNoAdjust_) return nullptr;
    const FileAdjust* adjustFile = AdjustOf(ShownPath());
    if (adjustFile && adjustFile->set.NeedsCurveTable()) {
        if (!curveTable_) curveTable_ = std::make_unique<CurveTable>();
        curve = curveTable_.get();
    }
    if (adjustFile && image_ && FillAdjustConstants(c, adjustFile->set, *image_, SourceWidth(), SourceHeight(), cropX_, cropY_, curve))
        return &c;
    return nullptr;
}

void App::CropToSelection()
{
    if (!image_ || !hasRoi_) { Toast(L"Select a region first (right-drag)"); return; }
    ImagePtr crop = SelectionImage();
    if (!crop) return;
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
    FitWhole(true);
    FitStretch();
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
    FitWhole(settings_.fitUpscale);
    FitStretch();
    UpdateTitle();
    Invalidate();
}

namespace {
// An adjustment as the XMP keeps it: curves that change nothing are none.
AdjustSet XmpForm(AdjustSet s)
{
    for (Curve& c : s.curves)
        if (c.IsIdentity()) c.points.clear();
    return s;
}
}

bool App::XmpCanHold(bool turnAside) const
{
    if (!image_ || currentPath_.empty() || hasRoi_ || original_ || (view_.orientation != 1 && !turnAside) || ShownPage() != 0 ||
        MultiPage() || image_->animated)
        return false;
    const FileAdjust* fa = AdjustOf(ShownPath());
    return XmpForm(fa ? fa->set : AdjustSet{}).rois.empty();
}

bool App::XmpKeepable() const
{
    if (!XmpCanHold()) return false;
    const FileAdjust* fa = AdjustOf(ShownPath());
    const FileXmp* fx = XmpOf(ShownFile());
    return !(XmpForm(fa ? fa->set : AdjustSet{}) == XmpForm(fx ? fx->kept : AdjustSet{}));
}

bool App::AdjustInXmpPossible() const
{
    const FileAdjust* fa = image_ ? AdjustOf(ShownPath()) : nullptr;
    return fa && !fa->set.Empty() && XmpForm(fa->set).rois.empty();
}

void App::KeepAdjustInXmp()
{
    const std::wstring file = ShownFile();
    const FileAdjust* fa = AdjustOf(ShownPath());
    const AdjustSet set = XmpForm(fa ? fa->set : AdjustSet{});
    FileXmp& fx = XmpFor(file);
    fx.Keep(set, !image_->IsCmyk());
    if (fx.original.Empty()) fx.original = fx.kept;  // the first one saved
    StoreXmp(file);
    if (browse_.on && browse_.snapValid && !_wcsicmp(browse_.snapPath.c_str(), ShownPath().c_str()))
        browse_.snap = fa ? fa->set : AdjustSet{};  // kept now: nothing left for the list to keep
    Toast(set.Empty() ? L"Adjustment removed from the XMP of " + FileNameOf(file) +
                            (fx.original.Empty() ? std::wstring() : L"  \u00B7  the original stays there to go back to")
                      : L"Adjustment kept in the XMP of " + FileNameOf(file) + L"  \u00B7  the pixels unchanged", 2200);
    Invalidate();
}

namespace {

const uint32_t kQualities[] = {100, 95, 92, 90, 85, 80, 75, 70, 60, 50};  // Save as's quality list (and the setting's)

}  // namespace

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
    if (image_->tiles) {  // raw is all of it there is; adjusted as on screen, in the bits the picture shown has
        const uint32_t bits = raw->bitDepth;
        raw->bitDepth = image_->bitDepth;
        const bool ok = BakeAdjust(nullptr, nullptr, *raw, fa->set, cropX_ + int(x), cropY_ + int(y), SourceWidth(), SourceHeight(), 0, 0,
                                   raw->width, raw->height, baked, err);
        raw->bitDepth = bits;
        return ok;
    }
    return BakeAdjust(swapReady_ ? &renderer_ : nullptr, swapReady_ ? gpu_.get() : nullptr, *image_, fa->set, cropX_, cropY_, SourceWidth(),
                       SourceHeight(), x, y, raw->width, raw->height, baked, err);
}

// raw (SelectionImage(): the selection, or the whole image) with the file's adjustments baked in on the GPU and read
// back; raw itself when it has none. Nullptr with err.
ImagePtr App::AdjustedImage(const ImagePtr& raw, std::string& err)
{
    if (!HasAdjustment()) return raw;
    if (!BakeForOutput(raw, baked_, err)) return nullptr;
    return BakedHostImage(swapReady_ ? &renderer_ : nullptr, baked_, *raw, err);
}

// What Save and Copy write out: the pixels of raw as displayed, brightness / contrast included (raw itself
// when there are none). Nullptr with err.
ImagePtr App::PixelsForOutput(const ImagePtr& raw)
{
    // A GPU decoder's pixels (nvJPEG's, the iGPU JPEG engine's) differ from libjpeg-turbo's by a level or a few here
    // and there (their IDCT and chroma upsampling), and which decoded the image on screen depends on the moment (the
    // file Deneb opened with, a GPU busy with another file, the power state). Pixels written out are libjpeg-turbo's, as Batch writes them: one file saves the same
    // whatever showed it. The image on screen becomes that decode, cropped as it was, and stays it (a second save
    // decodes nothing). When the file cannot be decoded so again (gone, changed since): raw as it is, logged.
    // JPEG XL whose last steps the iGPU took (a recompressed JPEG's pixels as libjpeg-turbo's of the original, a lossy
    // image's within a level or two of libjxl's): written out as libjxl alone decodes the file.
    const ImagePtr full = original_ ? original_ : image_;
    // A gain map's HDR rendition on screen (an HDR monitor): what is written is the file's own picture, the SDR base
    // it was made of, as on an SDR monitor (and from Batch). The screen keeps the rendition.
    if (raw && full && full->sdrBase && (raw == image_ || hasRoi_)) {
        ImagePtr base = full->sdrBase;
        if (IsGpuJpegDecoder(base->decoder)) {
            // Its base from nvJPEG: written as libjpeg-turbo decodes the file, as on an SDR monitor (below).
            const std::wstring file = ShownFile();
            std::string err;
            Buffer data;
            ImagePtr cpu;
            if (ReadWholeFile(file, data, err)) {
                DecodeOptions opt;  // (no headroom: the SDR picture)
                opt.jpegPath = CpuGpu::ForceCpu;
                cpu = DecodeMemory(data.data(), data.size(), FileNameOf(file), err, opt);
            }
            if (cpu && cpu->width == base->width && cpu->height == base->height && cpu->type == base->type && cpu->channels == base->channels &&
                cpu->decoder.rfind("libjpeg-turbo", 0) == 0) {
                cpu->decoderWhy = "decoded again on the CPU for a save, to write libjpeg-turbo's pixels";
                base = cpu;
            } else {
                Log("save: %s not decoded again on the CPU (%s): the pixels of %s written", WideToUtf8(FileNameOf(file)).c_str(),
                    cpu ? "the file is not what was shown" : err.c_str(), base->decoder.c_str());
            }
        }
        if (original_) base = CropImage(*base, uint32_t(cropX_), uint32_t(cropY_), image_->width, image_->height);
        if (raw != image_) base = CropImage(*base, uint32_t(roiX0_), uint32_t(roiY0_), uint32_t(roiX1_ - roiX0_), uint32_t(roiY1_ - roiY0_));
        if (base == full->sdrBase) base = CropImage(*base, 0, 0, base->width, base->height);  // (the shared base stays as it is)
        // What the loader read with it, as raw has it.
        base->xmp = raw->xmp;
        base->xmpRead = raw->xmpRead;
        base->xmpSidecar = raw->xmpSidecar;
        base->xmpSidecarLater = raw->xmpSidecarLater;
        base->icc.Resize(raw->icc.size());
        if (!raw->icc.empty()) std::memcpy(base->icc.data(), raw->icc.data(), raw->icc.size());
        base->exifSpace = raw->exifSpace;
        base->readMs = raw->readMs;
        base->fileBytes = raw->fileBytes;
        base->orientation = raw->orientation;
        base->details = raw->details;
        return base;
    }
    const bool jxl = full && full->decoder == jxlgpu::kDecoderName;
    if (!raw || !full || !(jxl || IsGpuJpegDecoder(full->decoder)) || (raw != image_ && !hasRoi_)) return raw;
    const double t0 = NowMs();
    const std::wstring file = ShownFile();
    std::string err;
    Buffer data;
    ImagePtr cpu;
    if (ReadWholeFile(file, data, err)) {
        DecodeOptions opt;
        opt.j2kPath = opt.jpegPath = opt.jxlPath = CpuGpu::ForceCpu;
        opt.page = full->page;  // (a TIFF of JPEG tiles: this page, its bands)
        opt.bands = full->bandPick;
        opt.sourcePath = file;
        cpu = DecodeMemory(data.data(), data.size(), FileNameOf(file), err, opt);
    }
    if (cpu && (cpu->width != full->width || cpu->height != full->height || cpu->channels != full->channels ||
                cpu->type != full->type || (jxl ? cpu->decoder != "libjxl" : cpu->decoder.rfind(full->format == "TIFF" ? "libtiff" : "libjpeg-turbo", 0) != 0))) {
        err = "the file is not what was shown (changed since?)";
        cpu.reset();
    }
    // What the loader read with it: XMP, ICC profile.
    if (cpu) {
        cpu->xmp = full->xmp;
        cpu->xmpRead = full->xmpRead;
        cpu->xmpSidecar = full->xmpSidecar;
        cpu->xmpSidecarLater = full->xmpSidecarLater;
        cpu->icc.Resize(full->icc.size());
        if (!full->icc.empty()) std::memcpy(cpu->icc.data(), full->icc.data(), full->icc.size());
        cpu->exifSpace = full->exifSpace;
        cpu->readMs = full->readMs;
        cpu->fileBytes = full->fileBytes;
        cpu->decoderWhy = jxl ? "decoded again by libjxl alone for a save, to write libjxl's pixels"
                              : "decoded again on the CPU for a save, to write libjpeg-turbo's pixels";
    }
    ImagePtr crop;
    if (cpu && original_) {
        crop = CropImage(*cpu, uint32_t(cropX_), uint32_t(cropY_), image_->width, image_->height);
        if (crop->width != image_->width || crop->height != image_->height) {
            err = "the crop does not fit the file";
            cpu.reset();
        } else {
            crop->details = image_->details;
            crop->statsValid = false;
        }
    }
    GpuImagePtr cpuGpu, cropGpu;
    if (cpu && swapReady_ && (!(cpuGpu = renderer_.Upload(*cpu, err)) || (crop && !(cropGpu = renderer_.Upload(*crop, err)))))
        cpu.reset();
    if (!cpu) {
        Log("save: %s not decoded again on the CPU (%s): the pixels of %s written", WideToUtf8(FileNameOf(file)).c_str(), err.c_str(),
            full->decoder.c_str());
        return raw;
    }
    const bool whole = raw == image_;
    if (original_) {
        original_ = cpu;
        originalGpu_ = cpuGpu;
        image_ = crop;
        gpu_ = cropGpu;
    } else {
        image_ = cpu;
        gpu_ = cpuGpu;
    }
    Log("save: %s decoded again on the CPU in %.1f ms (%s's pixels written, not those of %s)", WideToUtf8(FileNameOf(file)).c_str(),
        NowMs() - t0, jxl ? "libjxl" : "libjpeg-turbo", full->decoder.c_str());
    Invalidate();
    return whole ? image_ : SelectionImage();
}

ImagePtr App::OutputImage(const ImagePtr& raw, std::string& err)
{
    ImagePtr out = AdjustedImage(raw, err);
    // Turned / flipped as shown: the pixels themselves, in a copy (the image on screen stays as the file has it).
    if (out && view_.orientation != 1) out = OrientedImage(*out, view_.orientation);
    return out;
}

namespace {
// data into path, through a temporary file (WriteFileSafely), as progress's stage "Writing" from `from` to the end.
bool WriteSafely(const std::wstring& path, const Buffer& data, double from, Progress& progress, std::string& err)
{
    progress.Stage(L"Writing", from, 1);
    return WriteFileSafely(path, err, [&](const std::wstring& tmp) { return WriteWholeFile(tmp, data.data(), data.size(), err, &progress); });
}

// Whether a region (its centre and size, those of the part being 0..1) is in the part: a point; of an area at least a
// quarter, which is then cut to it.
bool Kept(double& x, double& y, double& w, double& h)
{
    if (!(w > 0) || !(h > 0)) return x >= 0 && y >= 0 && x <= 1 && y <= 1;
    const double x0 = std::max(0.0, x - w / 2), x1 = std::min(1.0, x + w / 2), y0 = std::max(0.0, y - h / 2), y1 = std::min(1.0, y + h / 2);
    if (x1 <= x0 || y1 <= y0 || (x1 - x0) * (y1 - y0) < 0.25 * w * h) return false;
    if (x1 - x0 < w - 1e-9) x = (x0 + x1) / 2, w = x1 - x0;
    if (y1 - y0 < h - 1e-9) y = (y0 + y1) / 2, h = y1 - y0;
    return true;
}

// xmp for a file whose orientation tag is `tag`: other programs' areas are of the image as stored in it.
std::shared_ptr<const Xmp> ForTag(const std::shared_ptr<const Xmp>& xmp, int tag)
{
    if (!xmp || tag <= 1) return xmp;
    auto out = std::make_shared<Xmp>(*xmp);
    out->AreasAsStored(tag);
    return out;
}

// The regions of xmp (tags, other programs' areas), normalised to the file as shown (sw x sh), moved into a file written of its
// part (x, y) w x h, turned by orient (EXIF-style), then cut to size's part and resized to it; those outside go. Null
// when nothing is left of xmp.
std::shared_ptr<const Xmp> RegionsMoved(const std::shared_ptr<const Xmp>& xmp, double sw, double sh, double x, double y, double w,
                                        double h, int orient, uint32_t outW, uint32_t outH, uint32_t cx, uint32_t cy, uint32_t cw, uint32_t ch)
{
    if (!xmp || !sw || !sh || !w || !h) return xmp;
    const bool swap = orient >= 5 && orient <= 8;
    const double tw = swap ? h : w, th = swap ? w : h;  // turned
    const bool cut = outW && outH && cw && ch && (cw < tw || ch < th);
    auto out = std::make_shared<Xmp>(*xmp);
    out->MapRegions([&](double& nx, double& ny, double& nw, double& nh) {
        double px = (nx * sw - x) / w, py = (ny * sh - y) / h, rw = nw * sw / w, rh = nh * sh / h;
        if (!Kept(px, py, rw, rh)) return false;
        double qx = px, qy = py;
        switch (orient) {
        case 2: qx = 1 - px; break;
        case 3: qx = 1 - px; qy = 1 - py; break;
        case 4: qy = 1 - py; break;
        case 5: qx = py; qy = px; break;
        case 6: qx = 1 - py; qy = px; break;
        case 7: qx = 1 - py; qy = 1 - px; break;
        case 8: qx = py; qy = 1 - px; break;
        default: break;
        }
        if (swap) std::swap(rw, rh);
        if (cut) {
            qx = (qx * tw - cx) / cw;
            qy = (qy * th - cy) / ch;
            rw *= tw / cw;
            rh *= th / ch;
            if (!Kept(qx, qy, rw, rh)) return false;
        }
        nx = qx, ny = qy, nw = rw, nh = rh;
        return true;
    }, outW && outH ? outW : uint32_t(tw), outW && outH ? outH : uint32_t(th));
    if (out->Empty()) return nullptr;
    return out;
}

// img turned as shown (orient), as progress's stage "Turning" (the first 5 % of the bar); from: where the next begins.
ImagePtr Turned(const ImagePtr& img, int orient, Progress& progress, double& from)
{
    from = 0;
    if (orient == 1) return img;
    progress.Stage(L"Turning", 0, 0.05);
    from = 0.05;
    return OrientedImage(*img, orient);
}

// img cut to its part (cx, cy) cw x ch (0 wide: all of it), then resampled to w x h (0 x 0, or the size it has:
// not), as progress's stage "Resizing", a third of the bar; from: where the next begins. Null when it was cancelled.
// upscaler: what enlarges it ("Upscaling", most of the bar), null for the filter; where it cannot, the filter does. how:
// which of them did, for the note.
ImagePtr Resized(ImagePtr img, uint32_t w, uint32_t h, uint32_t cx, uint32_t cy, uint32_t cw, uint32_t ch, Progress& progress,
                 double& from, ImageUpscaler* upscaler, std::wstring& how)
{
    if (!w || !h) return img;
    const double at = from, to = from + (upscaler ? 0.7 : 0.35);
    progress.Stage(upscaler ? L"Upscaling" : L"Resizing", at, to);
    from = to;
    if (cw && ch && (cw < img->width || ch < img->height)) img = CropImage(*img, cx, cy, cw, ch);
    if (img->width == w && img->height == h) return img;
    if (upscaler) {
        std::string err;
        const wchar_t* const no = ImageUpscaler::Not(*img);
        const ImagePtr large = no ? nullptr : upscaler->Resize(*img, w, h, progress, err);
        upscaler->Close();
        if (large) how = L" by AI upscaling (" + std::wstring(upscaler->Name()) + L")";
        if (large || progress.Cancelled()) return large;
        how = L" with the filter (AI upscaling " + (no ? L"is " + std::wstring(no) : L"failed: " + W(err)) + L")";
        progress.Stage(L"Resizing", at, to);
    }
    return ResizeImage(*img, w, h, &progress);
}
}

// What is written follows the name's extension; with none Deneb writes (or none at all), the type chosen in Save as.
// A JPEG name is the lossless crop of a JPEG file when that type was chosen, or with no type (Save, a shot) when the
// crop can be made: nothing adjusted or resized. Else it is JPEG, encoded again: never PNG / TIFF data under a .jpg.
bool App::PrepareOutput(const std::wstring& path, UINT typeIndex, const ImagePtr& given, SaveJob& job, std::string& err, OutputSize size,
                        const SaveOptions& opt)
{
    if (!given) { err = "the pixels cannot be read"; return false; }
    ImagePtr raw = given;  // libjpeg-turbo's pixels in place of nvJPEG's, below, when pixels are written
    if (MultiPage() && _wcsicmp(path.c_str(), currentPath_.c_str()) == 0) {
        err = Format("this file has %u pages, and saving over it would keep only this one: save it under another name", pageCount_);
        return false;
    }
    const std::wstring ext = ExtensionOf(path);
    // adjusted: in the pixels. Kept in the XMP instead, the adjustment goes into the file's own (its pixels as the
    // file has them), as Save's Keep in the XMP leaves it.
    const bool adjustInXmp = opt.adjustInXmp && AdjustInXmpPossible();
    const bool adjusted = HasAdjustment() && !adjustInXmp, resized = size.Any();
    const AdjustSet keptSet = adjustInXmp ? XmpForm(AdjustOf(ShownPath())->set) : AdjustSet{};
    const bool cameraRaw = !image_->IsCmyk();
    // The original beside it, in the file itself also without one; not once the pixels have an adjustment in them.
    const bool withOriginal = adjustInXmp || (!adjusted && _wcsicmp(path.c_str(), currentPath_.c_str()) == 0);
    const AdjustSet original = withOriginal ? OriginalSet() : AdjustSet{};
    auto withAdjust = [adjustInXmp, keptSet, cameraRaw, original](std::shared_ptr<const Xmp> x) -> std::shared_ptr<const Xmp> {
        if (!adjustInXmp && original.Empty()) return x;
        auto out = x ? std::make_shared<Xmp>(*x) : std::make_shared<Xmp>();
        out->SetAdjustment(keptSet, cameraRaw);
        out->SetOriginal(original);
        return out;
    };
    const std::wstring keptNote = adjustInXmp ? L"  \u00B7  the adjustment kept in its XMP" : L"";
    const int orient = view_.orientation;
    UINT kind = typeIndex >= kTypePng && typeIndex <= kTypeJpegCrop ? typeIndex : kTypePng;
    if (IsJpegName(ext)) {
        // Its own blocks keep a turn in the EXIF tag: a turn into the pixels is an encoding again.
        if (kind != kTypeJpeg && kind != kTypeJpegCrop)
            kind = JpegCropPossible() && !adjusted && !resized && (orient == 1 || opt.turnInTag) ? kTypeJpegCrop : kTypeJpeg;
    } else if (ext == L"png") {
        kind = kTypePng;
    } else if (ext == L"tif" || ext == L"tiff") {
        kind = kTypeTiff;
    } else if (ext == L"jph") {
        kind = kTypeJph;
    } else if (ext == L"webp") {
        kind = kTypeWebp;
    } else if (ext == L"jxl") {
        kind = kTypeJxl;
    } else if (ext == L"bmp") {
        kind = kTypeBmp;
    } else if (kind == kTypeJpegCrop) {
        kind = kTypeJpeg;  // a name of its own (.jfi): the crop is for .jpg names only
    }
    const bool jpeg = kind == kTypeJpegCrop;
    if (!jpeg) raw = PixelsForOutput(raw);  // a lossless crop cuts the file's own blocks: no pixels to write
    const bool tiff = kind == kTypeTiff, jph = kind == kTypeJph;
    // lossy: the 8-bit ones, which what they cannot hold is refused as (JPEG, WebP, BMP).
    const bool lossy = kind == kTypeJpeg || kind == kTypeWebp || kind == kTypeBmp;
    // A turn kept in the orientation tag (JPH, BMP and JPEG XL have none written: see Save): the pixels go in not
    // turned, and the tag says how to show them, as it would have on screen. (A JPEG's own blocks always keep it there.)
    const bool turnTag = opt.turnInTag && orient != 1 && !jph && kind != kTypeBmp && kind != kTypeJxl;
    Renderer* renderer = swapReady_ ? &renderer_ : nullptr;
    job.path = path;
    job.name = FileNameOf(path);
    job.over = _wcsicmp(path.c_str(), currentPath_.c_str()) == 0;
    // A crop is read again too: on screen it would stay one, to be undone into pixels the file no longer has. So is
    // a file encoded again (its pixels are not quite those on screen) or resized.
    job.reload = job.over && (adjusted || jpeg || lossy || resized || orient != 1 || original_);
    job.dropAdjust = job.over && (adjusted || orient != 1);
    if (const FileAdjust* fa = AdjustOf(ShownPath()); fa && job.dropAdjust && !adjusted) {
        job.own = ColourStateNow() == ColourState::Current ? fa->set : fa->own;
        job.own.rois.clear();
    }
    job.from = ShownFile();
    // The file's XMP goes into the one written (beside a .jph), its tags moved with the part written; what Deneb is
    // still writing into it lands first (the file is read, or replaced).
    WaitXmp(job.from);
    if (!job.over) WaitXmp(path);
    if (const auto it = xmps_.find(ToLower(job.from)); it != xmps_.end()) TakeSidecarNow(it->second, job.from);
    const std::shared_ptr<const Xmp> xmpBase = SourceXmp();
    const double srcW = SourceWidth(), srcH = SourceHeight();
    const bool roi = hasRoi_ && raw != image_;
    const double partX = cropX_ + (roi ? std::max(0, roiX0_) : 0), partY = cropY_ + (roi ? std::max(0, roiY0_) : 0);
    const std::shared_ptr<const Xmp> xmpOut = withAdjust(RegionsMoved(xmpBase, srcW, srcH, partX, partY, raw->width, raw->height,
                                                                      orient, size.width, size.height, size.cropX, size.cropY,
                                                                      size.cropW, size.cropH));
    const std::wstring turned =
        orient != 1 ? L"  \u00B7  " + std::wstring(OrientationText(orient)) + (turnTag ? L" by its orientation tag" : L" as shown") : std::wstring();
    std::wstring resizedTo;
    if (resized) {
        resizedTo = L"  \u00B7  resized to " + std::to_wstring(size.width) + L"\u00D7" + std::to_wstring(size.height);
        if (size.cropW) resizedTo += L" (cut to " + std::to_wstring(size.cropW) + L"\u00D7" + std::to_wstring(size.cropH) + L" first)";
    }
    // The pixels written not framed as the file's: what its EXIF says of where the camera focused does not go along.
    const bool reframed = original_ || roi || size.cropW || (!turnTag && orient >= 2 && orient <= 4);
    const uint32_t outW = size.width, outH = size.height;
    const uint32_t keptW = size.cropW ? size.cropW : OrientationSwaps(orient) ? raw->height : raw->width;
    const uint32_t keptH = size.cropH ? size.cropH : OrientationSwaps(orient) ? raw->width : raw->height;
    const std::shared_ptr<ImageUpscaler> upscaler =
        resized && ImageUpscaler::Enlarges(keptW, keptH, outW, outH) ? UpscalerFor(size.enlarge) : nullptr;

    // Nothing for the pixels (no adjustment in them, no crop, selection or size, a turn kept in the tag) and a name of
    // the file's own type: the file itself, copied, its orientation tag set to show it as it is shown (the one it had,
    // then the view's turn), then its XMP written (the adjustment kept in it). Nothing encoded again. Saved over
    // itself, so: only the tag and the XMP change.
    auto kindOf = [](const std::wstring& e) { return IsJpegName(e) ? std::wstring(L"jpg") : e == L"tiff" ? std::wstring(L"tif") : e; };
    // Not of bands asked for (Ctrl+B, View > Bands): what is shown is written then, the band or the index alone.
    const std::wstring source = ShownFile();
    const bool bandsPicked = BandOpOf(image_->bandPick) != BandOp::Pick || (bands_ && image_->bandPick == bands_);
    if ((job.over ? turnTag : !bandsPicked) && !adjusted && !resized && (orient == 1 || turnTag) && !original_ && !hasRoi_ && !MultiPage() &&
        ShownPage() == 0 && !image_->animated && !player_.Active() && !source.empty() && !ext.empty() &&
        kindOf(ext) == kindOf(ExtensionOf(source))) {
        const int tag = turnTag ? ComposeOrientation(image_->orientation, orient) : 0;
        const bool tiffFile = kindOf(ext) == L"tif";
        const std::shared_ptr<const Xmp> xmpCopied = ForTag(xmpOut, tag ? tag : StoredTurn());
        job.work = [=](Progress& progress, std::string& err, std::wstring& note) {
            progress.Stage(L"Copying", 0, 0.9);
            if (!WriteFileSafely(path, err, [&](const std::wstring& tmp) {
                    if (tag && !tiffFile) {  // JPEG, PNG, WebP: read, the tag set, written
                        Buffer file;
                        return ReadWholeFile(source, file, err, &progress) && SetFileOrientation(file, tag, err) &&
                               WriteWholeFile(tmp, file.data(), file.size(), err);
                    }
                    if (!CopyFileW(source.c_str(), tmp.c_str(), FALSE)) {
                        err = Format("cannot copy the file (error %lu)", GetLastError());
                        return false;
                    }
                    SetFileAttributesW(tmp.c_str(), FILE_ATTRIBUTE_NORMAL);
                    return !tag || TiffSetOrientation(tmp, tag, err);
                }))
                return false;
            progress.Stage(L"Writing", 0.9, 1);
            note = tag ? L"  \u00B7  its pixels as they are, " + std::wstring(OrientationText(orient)) + L" by its orientation tag"
                       : L"  \u00B7  a copy of the file";
            if (xmpCopied) {
                std::string e;
                if (!WriteXmp(path, *xmpCopied, e, XmpWrite::Replace)) note += L"  \u00B7  its XMP not written: " + W(e);
            }
            note += keptNote;
            return true;
        };
        return true;
    }
    if (job.over && BandsLeftOut()) {
        err = "saving over this file would keep only what is shown of its bands: save it under another name";
        return false;
    }

    if (jpeg) {
        if (!JpegCropPossible()) {
            err = "a lossless JPEG crop is made of a lossy JPEG file's own blocks, and this image has none: choose JPEG, PNG, TIFF or JPH";
            return false;
        }
        if (adjusted) {
            err = "a lossless JPEG crop cannot hold brightness / contrast or colour: choose JPEG (encoded again), PNG, TIFF or JPH, or undo them";
            return false;
        }
        if (resized) {
            err = "a lossless JPEG crop keeps the image's own size: choose JPEG (encoded again), PNG, TIFF or JPH";
            return false;
        }
        // The region in pixels of the uncropped file as shown, which is what DecodeJpeg returned; the turn goes into
        // the EXIF orientation tag (the blocks stay as they are).
        const uint32_t x = uint32_t(cropX_ + (hasRoi_ ? std::max(0, roiX0_) : 0));
        const uint32_t y = uint32_t(cropY_ + (hasRoi_ ? std::max(0, roiY0_) : 0));
        const uint32_t w = raw->width, h = raw->height;
        const std::wstring file = ShownFile();
        const uint32_t page = ShownPage();  // (a comic book's: a JPEG of its own)
        const int tag = ComposeOrientation(StoredTurn(), orient);
        job.work = [=](Progress& progress, std::string& err, std::wstring& note) {
            Buffer src, out;
            JpegCropInfo kept;
            progress.Stage(L"Reading", 0, 0.15);
            if (!ReadJpegFile(file, src, err, &progress, page)) return false;
            progress.Stage(L"Cropping", 0.15, 0.8);
            if (!CropJpegLossless(src.data(), src.size(), x, y, w, h, out, kept, err, orient, &progress)) return false;
            src.Clear();
            // The file's XMP came with its markers: the one of the part kept (widened to its blocks) instead.
            const auto xmp = ForTag(withAdjust(RegionsMoved(xmpBase, srcW, srcH, kept.x, kept.y, kept.w, kept.h, orient, 0, 0, 0, 0, 0, 0)), tag);
            if (!EmbedXmp(out, xmp.get(), err)) return false;
            if (!WriteSafely(path, out, 0.8, progress, err)) return false;
            note = kept.whole ? (orient == 1 ? L"  \u00B7  the JPEG as it is" : L"  \u00B7  the JPEG's own blocks") : L"  \u00B7  lossless JPEG crop";
            if (orient != 1) note += L", " + std::wstring(OrientationText(orient)) + L" by its EXIF orientation";
            note += keptNote;
            if (kept.grown)
                note += L", widened to its " + std::to_wstring(kept.mcuW) + L"\u00D7" + std::to_wstring(kept.mcuH) + L" px blocks: " +
                        std::to_wstring(kept.w) + L"\u00D7" + std::to_wstring(kept.h) + L" at (" + std::to_wstring(kept.x) + L", " +
                        std::to_wstring(kept.y) + L")";
            return true;
        };
        return true;
    }

    if (jph) {
        // Encoding .jph on the GPU needs nvJPEG2000 up. It starts with the first JPEG 2000 file; with the GPU
        // codec on, saving one is as good a moment (never when the codec is off: CUDA then never starts).
        if (settings_.gpuDecode && swapReady_) {
            nvj2k::StartInit();
            nvj2k::WaitReady(3000);
        }
        const auto data = std::make_shared<Buffer>();
        ImagePtr host;
        std::string via;
        if (adjusted && orient == 1 && !resized) {
            // Baked on the GPU, and encoded there too when nvJPEG2000 takes its buffers: then only the writing is left.
            if (!BakeForOutput(raw, baked_, err) || !EncodeBakedJphOnGpu(renderer, baked_, *raw, *data, host, err, via)) return false;
        } else if (!(host = adjusted ? AdjustedImage(raw, err) : raw)) {  // turned or resized: the pixels (adjusted ones read back), on the CPU
            return false;
        }
        const uint32_t page = ShownPage();
        const bool swaps = OrientationSwaps(orient);
        const uint32_t jphW = resized ? outW : swaps ? raw->height : raw->width, jphH = resized ? outH : swaps ? raw->width : raw->height;
        job.work = [=](Progress& progress, std::string& err, std::wstring& note) {
            SourceMeta meta;
            ReadSourceMeta(source, meta, page);  // (before the file is written over)
            meta.reframed = reframed;
            std::string v = via;
            std::wstring by;
            double from = 0;
            if (host) {
                const ImagePtr img = Resized(Turned(host, orient, progress, from), outW, outH, size.cropX, size.cropY, size.cropW,
                                             size.cropH, progress, from, upscaler.get(), by);
                if (!img) { err = "cancelled"; return false; }
                progress.Stage(L"Encoding", from, 0.9);
                if (!EncodeHostJph(*img, *data, err, v, &progress)) return false;
                from = 0.9;
            }
            AddJphExif(*data, meta, jphW, jphH);
            if (!WriteSafely(path, *data, from, progress, err)) return false;
            // XMP beside it (name.jph.xmp): written, or (when it had one) left with nothing the pixels make untrue.
            if (xmpOut || HasXmpSidecar(path)) {
                std::string e;
                if (!WriteXmp(path, xmpOut ? *xmpOut : Xmp(), e, XmpWrite::Replace)) note = L"  \u00B7  its XMP not written: " + W(e);
            }
            if (adjusted) note += L"  \u00B7  adjustments applied, " + W(v);
            note += keptNote + resizedTo + by + turned;
            return true;
        };
        return true;
    }

    // PNG, TIFF, JPEG, WebP, JPEG XL, BMP: with the file's ICC profile and EXIF (read from its headers on the save's
    // thread, before the file is replaced); PNG with the image's CICP colour too, JPEG XL its colour when it has no
    // profile. JPEG, WebP and BMP are 8-bit: what they cannot hold is refused here, before anything is done (as a
    // float image is for JPEG XL and BMP).
    if (lossy && (raw->type == PixelType::F32 || raw->color.IsHdr())) {
        const char* format = kind == kTypeJpeg ? "JPEG" : kind == kTypeBmp ? "BMP" : "WebP";
        err = raw->type == PixelType::F32 ? Format("%s cannot store float samples: save as TIFF", format)
                                          : Format("8-bit %s cannot hold an HDR image: save as PNG, which keeps it", format);
        return false;
    }
    if (kind == kTypeJxl && raw->type == PixelType::F32) { err = "JPEG XL cannot store float samples: save as TIFF"; return false; }
    const ImagePtr host = adjusted ? AdjustedImage(raw, err) : raw;
    if (!host) return false;
    const std::wstring file = ShownFile();
    const uint32_t page = ShownPage();
    const int quality = int(settings_.saveQuality);
    // Lossless WebP, lossless JPEG XL: chosen in Save as; saved over, a lossless one stays so (at its own size).
    const bool webpLossless = kind == kTypeWebp && (opt.lossless || (job.over && !resized && LosslessWebp(original_ ? *original_ : *image_)));
    const bool jxlLossless = kind == kTypeJxl && (opt.lossless || (job.over && !resized && LosslessJxl(original_ ? *original_ : *image_)));
    std::wstring how;
    if (kind == kTypeJpeg) how = L"  \u00B7  JPEG quality " + std::to_wstring(quality);
    else if (kind == kTypeWebp) how = webpLossless ? L"  \u00B7  lossless WebP" : L"  \u00B7  WebP quality " + std::to_wstring(quality);
    else if (kind == kTypeJxl) how = jxlLossless ? L"  \u00B7  lossless JPEG XL" : L"  \u00B7  JPEG XL quality " + std::to_wstring(quality);
    if (lossy && raw->type == PixelType::U16) how += L", 8-bit";
    if (kind == kTypeJpeg && (raw->srcChannels == 2 || raw->srcChannels == 4)) how += L", transparency on white";
    // Turned by the tag: the pixels not turned, so the size and the part cut (of the image as shown) are turned back.
    uint32_t partW = outW, partH = outH, cutX = size.cropX, cutY = size.cropY, cutW = size.cropW, cutH = size.cropH;
    if (turnTag && resized) {
        if (OrientationSwaps(orient)) std::swap(partW, partH);
        if (cutW && cutH) {
            double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            OrientedToImage(orient, host->width, host->height, size.cropX, size.cropY, x0, y0);
            OrientedToImage(orient, host->width, host->height, double(size.cropX) + size.cropW, double(size.cropY) + size.cropH, x1, y1);
            cutX = uint32_t(std::lround(std::min(x0, x1)));
            cutY = uint32_t(std::lround(std::min(y0, y1)));
            cutW = uint32_t(std::lround(std::fabs(x1 - x0)));
            cutH = uint32_t(std::lround(std::fabs(y1 - y0)));
        }
    }
    job.work = [=, xmpOut = ForTag(xmpOut, turnTag ? orient : 1)](Progress& progress, std::string& err, std::wstring& note) {
        SourceMeta meta;
        ReadSourceMeta(file, meta, page);
        meta.reframed = reframed;
        AddExifSpaceIcc(meta, file);
        meta.orientation = turnTag ? orient : 1;
        if (xmpOut) {
            Xmp stamped = *xmpOut;
            stamped.Touch();
            meta.xmp = stamped.Serialize(kXmpPadding);  // a TIFF's (the others' goes in after)
        }
        double from = 0;
        std::wstring by;
        const ImagePtr img = Resized(Turned(host, turnTag ? 1 : orient, progress, from), partW, partH, cutX, cutY, cutW, cutH,
                                     progress, from, upscaler.get(), by);
        if (!img) { err = "cancelled"; return false; }
        bool ok = false;
        if (tiff) {
            ok = WriteFileSafely(path, err, [&](const std::wstring& tmp) {
                progress.Stage(L"Encoding", from, 1);
                return EncodeTiff(*img, tmp, err, &meta, &progress);
            });
        } else {
            Buffer data;
            progress.Stage(L"Encoding", from, 0.93);
            if (kind == kTypeJpeg) ok = EncodeJpeg(*img, quality, data, err, &meta, &progress);
            else if (kind == kTypeWebp) ok = EncodeWebp(*img, quality, webpLossless, data, err, &meta, &progress);
            else if (kind == kTypeJxl) ok = EncodeJxl(*img, quality, jxlLossless, data, err, &meta, &progress);
            else if (kind == kTypeBmp) ok = EncodeBmp(*img, data, err);
            else ok = EncodePng(*img, data, err, &meta, &progress);
            // (JPEG XL has its XMP as a box, from meta; a BMP can hold none: its XMP goes beside it, as a JPH's)
            ok = ok && ((kind == kTypeJxl || kind == kTypeBmp) || EmbedXmp(data, xmpOut.get(), err)) && WriteSafely(path, data, 0.93, progress, err);
        }
        if (!ok) return false;
        std::wstring xmpNote;
        if (kind == kTypeBmp && (xmpOut || HasXmpSidecar(path))) {
            // XMP beside it (name.bmp.xmp): written, or (when it had one) left with nothing the pixels make untrue.
            std::string e;
            if (!WriteXmp(path, xmpOut ? *xmpOut : Xmp(), e, XmpWrite::Replace)) xmpNote = L"  \u00B7  its XMP not written: " + W(e);
        }
        note = how + xmpNote;
        if (adjusted) note += L"  \u00B7  adjustments applied";
        note += keptNote + resizedTo + by + turned;
        return true;
    };
    return true;
}

// What enlarges images for a file as chosen: null for the filter, and without upscaling installed.
std::unique_ptr<ImageUpscaler> App::UpscalerFor(EnlargeWith enlarge)
{
    if (enlarge == EnlargeWith::Filter || !UpscalerInstalled()) return nullptr;
    return std::make_unique<ImageUpscaler>(renderer_.Device(), enlarge == EnlargeWith::Detailed ? kUpscaleDetailed : kUpscaleFast,
                                           LoadUpscaleSpeed(renderer_.AdapterName()));
}

void App::FinishOutput(const SaveJob& job)
{
    // The XMP of the file written, as it is now: read again (the one on screen's at once: its rating, its tags).
    xmps_.erase(ToLower(job.path));
    if (job.over) XmpFor(job.path);
    if (job.over) {
        if (job.reload) {
            // The adjustment (or the crop, the turn) is in the file now. Read it again; an adjustment or a turn stops
            // being applied the moment the new image is on screen. Until then the old one stays as it was, so nothing
            // flickers.
            if (job.dropAdjust) {
                savedOver_ = currentPath_;
                savedOwn_ = job.own;
            }
            StopAnimation();
            loader_.Evict(currentPath_);
            shown_.reset();
            loader_.Request({currentPath_});
        }
    } else {
        adjusts_.erase(ToLower(job.path));  // another file that had been adjusted (or turned) earlier in this session
        orients_.erase(ToLower(job.path));
        loader_.Evict(job.path);            // ... or decoded before (a neighbour): read again when it is wanted
    }
}

bool App::WriteOutput(const std::wstring& path, UINT typeIndex, const ImagePtr& raw, std::string& err, std::wstring& note,
                      OutputSize size, const SaveOptions& opt)
{
    SaveJob job;
    note.clear();
    if (!PrepareOutput(path, typeIndex, raw, job, err, size, opt) || !job.work(job.progress, err, note)) return false;
    FinishOutput(job);
    return true;
}

void App::StartSave(const std::wstring& path, UINT typeIndex, const ImagePtr& raw, OutputSize size, const SaveOptions& opt)
{
    if (save_) return;
    save_ = std::make_unique<SaveJob>();
    save_->name = FileNameOf(path);
    save_->started = NowMs();
    save_->progress.Stage(L"Preparing", 0, 0.03);
    // The bar is up before this thread's part (adjustments baked in, read back). (A shot starts it in a frame.)
    if (swapReady_ && hud_.Ready() && shot_.out.empty()) Render();
    std::string err;
    if (!PrepareOutput(path, typeIndex, raw, *save_, err, size, opt)) {
        Log("save %s: %s", WideToUtf8(path).c_str(), err.c_str());
        save_.reset();
        Toast(L"Save failed: " + W(err), 4000);
        Invalidate();
        return;
    }
    SaveJob* job = save_.get();
    const HWND hwnd = hwnd_;
    job->thread = std::thread([job, hwnd] {
        job->ok = job->work(job->progress, job->err, job->note);
        PostMessageW(hwnd, WM_APP_SAVED, 0, 0);
    });
    Invalidate();
}

void App::OnSaved()
{
    if (!save_) return;
    exifKey_.clear();  // a file was written: the panel reads the EXIF of the file on screen again
    asShotKey_.clear();
    DropLight();
    const std::unique_ptr<SaveJob> job = std::move(save_);
    job->thread.join();
    if (job->finish) {  // a file moved or copied
        job->finish(*job);
        Invalidate();
        if (closeAfterSave_) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        return;
    }
    Log("save %s%s: %s in %.0f ms", job->over ? "over " : "", WideToUtf8(job->path).c_str(), job->ok ? "ok" : job->err.c_str(),
        NowMs() - job->started);
    if (job->ok) {
        FinishOutput(*job);
        Toast(L"Saved " + job->name + job->note, 2800);
    } else if (job->err == "cancelled") {
        Toast(L"Save cancelled: nothing was written", 2500);
    } else {
        Toast(L"Save failed: " + W(job->err), 4000);
    }
    Invalidate();
    if (closeAfterSave_) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

// While a save is being written, Esc cancels it and closing the window waits for it (WM_CLOSE); the window moves,
// sizes and paints. Every other key or button only says so: nothing on screen changes under the save.
bool App::SaveBlocks(UINT msg, WPARAM wp, LPARAM lp)
{
    if (!save_) return false;
    switch (msg) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (wp == VK_ESCAPE) {
            if (!save_->progress.Cancelled()) Log("save cancelled");
            save_->progress.Cancel();
            Invalidate();
            return true;
        }
        if (msg == WM_SYSKEYDOWN && wp == VK_F4) return false;  // Alt+F4: closes once the save is done
        if (wp == VK_SHIFT || wp == VK_CONTROL || wp == VK_MENU || (lp & 0x40000000)) return true;
        break;
    case WM_DROPFILES:
        DragFinish(reinterpret_cast<HDROP>(wp));
        break;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) >= 0xF000) return false;  // SC_*: the window moved, sized, closed, ...
        break;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_XBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDBLCLK:
    case WM_MOUSEWHEEL:
        break;
    default:
        return false;
    }
    Toast((save_->title.empty() ? L"Saving " + save_->name : save_->title) + L"\u2026  Esc cancels", 1500);
    return true;
}

// While a job is under way: Esc stops it, every other key and the mouse do nothing (the window can be moved, sized and
// closed).
bool App::BatchBlocks(UINT msg, WPARAM wp, LPARAM lp)
{
    if (!batch_) return false;
    switch (msg) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (wp == VK_ESCAPE && !(lp & 0x40000000)) CancelBatch();
        return msg == WM_KEYDOWN || wp != VK_F4;  // Alt+F4: closed once the job has stopped
    case WM_DROPFILES:
        DragFinish(reinterpret_cast<HDROP>(wp));
        return true;
    case WM_SYSCOMMAND:  // SC_*: the window moved, sized, closed ...; the menu's commands stay blocked
        return (wp & 0xFFF0) < 0xF000;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_XBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDBLCLK:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        return true;
    }
    return false;
}

int App::ProgressNow(std::wstring& text, double& at, double& upTo, bool& known)
{
    if (batch_) {
        const size_t done = batch_->done, total = std::max<size_t>(batch_->files.size(), 1);
        at = upTo = (double(done) + batch_->part) / double(total);
        known = true;
        text = batch_->title + L"  " + std::to_wstring(done) + L" / " + std::to_wstring(total) + L"  \u00B7  " +
               (batch_->cancel ? std::wstring(L"stopping\u2026")
                               : FileNameOf(batch_->files[std::min<size_t>(batch_->at, total - 1)]) + L"  \u00B7  Esc stops");
        return 2;
    }
    const auto stage = [&](const wchar_t* label) {
        return std::wstring(label ? label : L"") + (known ? L" " + std::to_wstring(int(at * 100)) + L"%" : L"\u2026");
    };
    if (save_) {
        if (NowMs() - save_->started < save_->showAfter) return 1;
        save_->progress.Read(at, upTo, known);
        text = (save_->title.empty() ? L"Saving " + save_->name : save_->title) + L"  \u00B7  " +
               (save_->progress.Cancelled() ? std::wstring(L"cancelling\u2026") : stage(save_->progress.Label()) + L"  \u00B7  Esc cancels");
        return 2;
    }
    if (currentPath_.empty()) return 0;
    const std::wstring want = CurrentSource();
    if (shown_ && shown_->path == want && shown_->done && !shownIsPreview_) return 0;  // on screen, or why it cannot be
    const wchar_t* label = nullptr;
    double ms = 0;
    if (!loader_.LoadProgress(want, at, upTo, known, label, ms) || ms < 300) return 1;
    text = L"Loading " + FileNameOf(currentPath_) + L"  \u00B7  " + stage(label);
    return 2;
}

// ---------------------------------------------------------------------------------------------- the quick help (F1)
namespace {

bool IsModifier(WPARAM vk) { return vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU; }

// A key as its cap has it, short.
std::wstring CapName(uint32_t vk)
{
    switch (vk) {
    case VK_LEFT: return L"\u2190";
    case VK_RIGHT: return L"\u2192";
    case VK_UP: return L"\u2191";
    case VK_DOWN: return L"\u2193";
    case VK_PRIOR: return L"PgUp";
    case VK_NEXT: return L"PgDn";
    case VK_DELETE: return L"Del";
    case VK_INSERT: return L"Ins";
    case VK_ADD: return L"Num +";
    case VK_SUBTRACT: return L"Num \u2212";
    case VK_MULTIPLY: return L"Num *";
    case VK_DIVIDE: return L"Num /";
    case Keymap::WheelUp: return L"Wheel \u2191";
    case Keymap::WheelDown: return L"Wheel \u2193";
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return L"Num " + std::to_wstring(vk - VK_NUMPAD0);
    if (vk >= VK_OEM_1 && vk <= VK_OEM_102)  // the punctuation, as the keyboard in use has it
        if (const UINT c = MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0x7FFF; c > L' ') return std::wstring(1, wchar_t(c));
    return Keymap::ChordText(vk, 0);
}

std::wstring CapName(const Keymap::Chord& c)
{
    const std::wstring name = CapName(c.vk), chord = Keymap::ChordText(VK_SPACE, c.mods);
    return chord.substr(0, chord.size() - Keymap::ChordText(VK_SPACE, 0).size()) + name;
}

// What a command does in the few letters a key cap has room for; one that is not here (any can be given a key): the
// name its menu gives it.
struct ShortName { uint32_t id; const wchar_t* text; };
const ShortName kShortNames[] = {
    {IDC_NEXT, L"Next image"}, {IDC_PREV, L"Previous image"}, {IDC_FIRST, L"First image"}, {IDC_LAST, L"Last image"},
    {IDC_BROWSE_PREV, L"Browse list"}, {IDC_BROWSE_NEXT, L"Browse list"}, {IDC_RESET_PANEL, L"Reset the panel"},
    {IDC_CONTROLLER_FINE, L"Fine speed"}, {IDC_ZOOM_200, L"200%"}, {IDC_ZOOM_400, L"400%"}, {IDC_ZOOM_800, L"800%"},
    {IDC_ZOOM_1600, L"1600%"}, {IDC_ZOOM_3200, L"3200%"}, {IDC_ZOOM_6400, L"6400%"}, {IDC_ZOOM_12800, L"12800%"},
    {IDC_CH_COMPOSITE, L"All channels"}, {IDC_CH_RED, L"Red alone"}, {IDC_CH_GREEN, L"Green alone"}, {IDC_CH_BLUE, L"Blue alone"},
    {IDC_CH_ALPHA, L"Alpha alone"}, {IDC_CH_CFA, L"Bayer sites"}, {IDC_CH_SITES, L"Bayer, in gray"}, {IDC_PAUSE, L"Play or pause"},
    {IDC_FRAME_PREV, L"Previous frame"}, {IDC_PAGE_PREV, L"Previous page"}, {IDC_CROP, L"Crop"}, {IDC_TAG_NEXT, L"Next tag"},
    {IDC_TAG_PREV, L"Previous tag"}, {IDC_BAYER_NEXT, L"Bayer pattern"}, {IDC_BAND_NEXT, L"Next band"}, {IDC_CANCEL, L"Close, quit"},
    {IDC_PAN, L"Hold: the mouse pans"}, {IDC_POPUP_MENU, L"Menu"}, {IDC_NO_ADJUST, L"Hold: unedited"},
    {IDM_OPEN, L"Open"}, {IDM_RENAME, L"Rename"}, {IDM_MOVE_TO, L"Move to"}, {IDM_COPY_TO, L"Copy to"}, {IDM_MOVE_LAST, L"Move to last"},
    {IDM_COPY_LAST, L"Copy to last"}, {IDM_COPY_FILE, L"Copy the file"}, {IDM_OPEN_EXTERNAL, L"External editor"}, {IDM_SAVE_AS, L"Save as"},
    {IDM_SAVE_TO, L"Save to"}, {IDM_FIT_WIDTH, L"Fit to width"}, {IDM_FIT_WINDOW, L"Window to image"}, {IDM_ROTATE_CW, L"Rotate right"},
    {IDM_ROTATE_CCW, L"Rotate left"},
    {IDM_FLIP_H, L"Flip left-right"}, {IDM_FLIP_V, L"Flip up-down"}, {IDM_SHOW_TAGS, L"Show tags"}, {IDM_LENS, L"Lens correction"},
    {IDM_BAND_MATHS, L"Band maths"}, {IDM_COLOR_BAR, L"Colour bar"}, {IDM_TOOL, L"Brightness"}, {IDM_TOOL + 16, L"Tone levels"},
    {IDM_TOOL + 32, L"Colour circle"}, {IDM_CLEAR_ADJUST, L"Clear colours"}, {IDM_COLOUR_STATE, L"Original colours"}, {IDM_QUICK_COLOR, L"Quick colour"}, {IDM_PRESET_SAVE, L"Save preset"},
    {IDM_MEASURE, L"Row profile"}, {IDM_MEASURE + 16, L"Column profile"}, {IDM_MEASURE + 32, L"Region statistics"}, {IDM_HELP, L"This help"},
    {IDM_FILTER, L"Smooth or pixels"}, {IDM_ZOOMED_NEXT, L"Pixels to smooth"}, {IDM_ZOOMED_PREV, L"Smooth to pixels"},
    {IDM_UPSCALED, L"Upscaled"}, {IDM_CONTINUOUS, L"Joined frames"},
    {IDM_SETTINGS, L"Settings"},
    {IDM_LABEL + 16, L"Red label"}, {IDM_LABEL + 32, L"Yellow label"}, {IDM_LABEL + 48, L"Green label"}, {IDM_LABEL + 64, L"Blue label"},
    {IDM_LABEL + 80, L"Purple label"},
};

std::wstring ShortNameOf(const Keymap& keys, uint32_t id)
{
    if (!id) return {};
    for (const ShortName& n : kShortNames)
        if (n.id == id) return n.text;
    std::wstring s = keys.Name(id);  // without its dots, and what it says in brackets
    if (s.size() > 4 && s.compare(s.size() - 4, 4, L" ...") == 0) s.resize(s.size() - 4);
    return s.substr(0, std::max<size_t>(1, s.find(L" (")));
}

} // namespace

std::vector<std::wstring> HelpKeys(const Keymap& keys, std::initializer_list<uint32_t> ids, size_t each)
{
    std::vector<std::wstring> caps;
    if (ids.size() < 3) {
        for (const uint32_t id : ids) {
            const std::vector<Keymap::Chord> all = keys.Keys(id);
            for (size_t i = 0; i < all.size() && i < each; ++i) caps.push_back(CapName(all[i]));
        }
        return caps;
    }
    // Several of a kind: on one cap when they are alike ("Alt+1 … 5", "Shift+W A S D"), else the first and the last.
    std::vector<Keymap::Chord> first;
    for (const uint32_t id : ids)
        if (const std::vector<Keymap::Chord> all = keys.Keys(id); !all.empty()) first.push_back(all[0]);
    if (first.empty()) return caps;
    bool alike = first.size() == ids.size(), run = alike;
    for (size_t i = 1; i < first.size(); ++i) {
        alike &= first[i].mods == first[0].mods && first[i].vk < 0x100;
        run &= first[i].vk == first[i - 1].vk + 1;
    }
    if (!alike) {
        caps.push_back(CapName(first.front()));
        if (first.size() > 1) caps.push_back(CapName(first.back()));
        return caps;
    }
    std::wstring s = CapName(first[0]);
    if (run) s += L" \u2026 " + CapName(first.back().vk);
    else
        for (size_t i = 1; i < first.size(); ++i) s += L" " + CapName(first[i].vk);
    caps.push_back(std::move(s));
    return caps;
}

// A row of the help; one whose commands have no key is left out.
void HelpAdd(Hud::HelpGroup& g, std::vector<std::wstring> caps, const wchar_t* text)
{
    if (!caps.empty()) g.rows.push_back({std::move(caps), text});
}

std::vector<std::wstring> App::BrowseListKeys() { return HelpKeys(keymap_, {IDC_BROWSE_PREV, IDC_BROWSE_NEXT}); }

// F1's page: 1 what each key and the mouse do as things are (no panel, no list open), with Ctrl, Shift or Alt held what
// they do with it; 2 the folder and its files; 3 brightness and colour. Every key is read from the keymap.
void App::DrawHelp()
{
    Hud::HelpView v;
    v.page = helpPage_;
    v.bottom = StatusRoom();
    v.edge = int(settings_.fileSlider);
    const auto keys = [&](std::initializer_list<uint32_t> ids, size_t each = 1) { return HelpKeys(keymap_, ids, each); };
    const auto first = [&](uint32_t id) {
        const std::vector<std::wstring> k = keys({id});
        return k.empty() ? std::wstring() : k[0];
    };
    v.nextKey = first(IDM_HELP);
    v.closeKey = first(IDC_CANCEL);
    const std::wstring select = rButtonMenu_ ? L"Shift+drag" : L"Right drag";

    if (helpPage_ == 1) {
        const unsigned mods = GetFocus() == hwnd_ ? KeyMods() : 0;
        const auto label = [&](uint32_t vk) { return ShortNameOf(keymap_, keymap_.Find(vk, mods)); };
        const auto key = [&](uint32_t vk, float x, float y, float w = 1, const wchar_t* name = nullptr) {
            Hud::HelpKey k;
            k.x = x; k.y = y > 0 ? y + 0.07f : 0; k.w = w; k.h = y > 0 ? 1.0f : 0.89f;
            k.name = name ? name : CapName(vk);
            k.modifier = IsModifier(vk);
            k.held = (vk == VK_CONTROL && (mods & Keymap::Ctrl)) || (vk == VK_SHIFT && (mods & Keymap::Shift)) ||
                     (vk == VK_MENU && (mods & Keymap::Alt));
            if (!k.modifier) k.label = label(vk);
            if (mods == Keymap::Alt && k.label.empty()) k.label = vk == VK_SPACE ? L"Window menu" : vk == VK_F4 ? L"Close" : L"";  // Windows' own
            v.keys.push_back(std::move(k));
        };
        // A row of keys by their places (scan codes), so each letter is where the keyboard in use has it.
        const auto row = [&](std::initializer_list<UINT> scans, float x, float y) {
            for (const UINT s : scans) key(MapVirtualKeyW(s, MAPVK_VSC_TO_VK), x, y), x += 1;
        };
        key(VK_ESCAPE, 0, 0);
        for (uint32_t i = 0; i < 12; ++i) key(VK_F1 + i, 2.0f + float(i) + 0.5f * float(i / 4), 0);
        row({0x29, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13}, 0, 1);
        key(VK_BACK, 13, 1, 2);
        key(VK_TAB, 0, 2, 1.5f);
        row({0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B}, 1.5f, 2);
        key(VK_OEM_5, 13.5f, 2, 1.5f);
        key(VK_CAPITAL, 0, 3, 1.75f, L"Caps");
        row({0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28}, 1.75f, 3);
        key(VK_RETURN, 12.75f, 3, 2.25f);
        key(VK_SHIFT, 0, 4, 2.25f, L"Shift");
        row({0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35}, 2.25f, 4);
        key(VK_SHIFT, 12.25f, 4, 2.75f, L"Shift");
        key(VK_CONTROL, 0, 5, 1.25f, L"Ctrl");
        key(VK_LWIN, 1.25f, 5, 1.25f, L"Win");
        key(VK_MENU, 2.5f, 5, 1.25f, L"Alt");
        key(VK_SPACE, 3.75f, 5, 6.25f);
        key(VK_MENU, 10, 5, 1.25f, L"Alt");
        key(VK_RWIN, 11.25f, 5, 1.25f, L"Win");
        key(VK_APPS, 12.5f, 5, 1.25f);
        key(VK_CONTROL, 13.75f, 5, 1.25f, L"Ctrl");
        const uint32_t block[2][3] = {{VK_INSERT, VK_HOME, VK_PRIOR}, {VK_DELETE, VK_END, VK_NEXT}};
        for (uint32_t r = 0; r < 2; ++r)
            for (uint32_t c = 0; c < 3; ++c) key(block[r][c], 15.25f + float(c), 1.0f + float(r));
        key(VK_UP, 16.25f, 4);
        key(VK_LEFT, 15.25f, 5);
        key(VK_DOWN, 16.25f, 5);
        key(VK_RIGHT, 17.25f, 5);

        const bool shift = (mods & Keymap::Shift) != 0;
        const uint32_t up = keymap_.Find(Keymap::WheelUp, mods), down = keymap_.Find(Keymap::WheelDown, mods);
        std::wstring wheel = up == IDC_ZOOM_IN && down == IDC_ZOOM_OUT ? L"Zoom"
                             : up == IDC_FINE_ZOOM_IN && down == IDC_FINE_ZOOM_OUT ? L"Fine zoom"
                             : up == IDC_PREV && down == IDC_NEXT ? L"Previous, next image"
                             : up == IDC_NEXT && down == IDC_PREV ? L"Next, previous image" : L"";
        if (wheel.empty() && (up || down))
            wheel = (up ? L"\u2191 " + ShortNameOf(keymap_, up) : L"") + (up && down ? L"   " : L"") + (down ? L"\u2193 " + ShortNameOf(keymap_, down) : L"");
        const bool ctrl = (mods & Keymap::Ctrl) != 0;
        v.mouse[Hud::kMouseLeft] = {{L"Left drag"}, ctrl && !shift && IsProfile(measure_) ? L"The profile's line" : ctrl || shift ? L"Select a region" : L"Pan"};
        v.mouse[Hud::kMouseDouble] = {{L"Double-click"}, L"Full screen"};
        v.mouse[Hud::kMouseSide] = {{L"Side buttons"}, L"Previous, next image"};
        v.mouse[Hud::kMouseWheel] = {{L"Wheel"}, wheel};
        v.mouse[Hud::kMouseMiddle] = {{L"Middle click"}, L"100%, or fit to window"};
        if (rButtonMenu_) v.mouse[Hud::kMouseRight] = {{L"Right click"}, L"Menu"};
        else v.mouse[Hud::kMouseRight] = {{L"Right drag"}, L"Select a region"};

        Hud::HelpGroup g{L"Hold Ctrl, Shift or Alt for more"};
        // First the keys that are not on the drawn keyboard, when no key on it does the same.
        const auto extra = [&](uint32_t vk) {
            const uint32_t id = keymap_.Find(vk, mods);
            if (!id) return;
            for (const Keymap::Chord& c : keymap_.Keys(id))
                if (c.mods == mods && c.vk != vk && c.vk < 0x100 && !(c.vk >= VK_NUMPAD0 && c.vk <= VK_DIVIDE) && !(c.vk >= VK_F13 && c.vk <= VK_F24)) return;
            if (g.rows.size() < 3) g.rows.push_back({{CapName({vk, mods})}, ShortNameOf(keymap_, id)});
        };
        for (uint32_t vk = VK_NUMPAD0; vk <= VK_DIVIDE; ++vk) extra(vk);
        for (uint32_t vk = VK_F13; vk <= VK_F24; ++vk) extra(vk);
        for (const auto& d : controllerAxes_)  // a controller that is there (it has moved): its buttons
            for (uint32_t i = 0; i < Keymap::kButtons; ++i) extra((d.second.kind == kInput3dMouse ? Keymap::Button3d : Keymap::ButtonPad) + i);
        HelpAdd(g, keys({IDM_OPEN}), L"Open a file");
        HelpAdd(g, keys({IDM_SAVE, IDM_SAVE_AS}), L"Save, save as");
        HelpAdd(g, keys({IDC_COPY, IDC_COPY_VIEW}), L"Copy, copy the view");
        HelpAdd(g, keys({IDC_SELECT_ALL, IDC_CROP}), L"Select all, crop");
        HelpAdd(g, keys({IDC_UNDO, IDC_REDO}), L"Undo, redo");
        HelpAdd(g, keys({IDC_CH_RED, IDC_CH_GREEN, IDC_CH_BLUE, IDC_CH_ALPHA}), L"One channel alone");
        HelpAdd(g, {L"Alt+Space"}, L"Menu, and settings");
        HelpAdd(g, keys({IDC_PAN_UP, IDC_PAN_LEFT, IDC_PAN_DOWN, IDC_PAN_RIGHT}), L"Pan");
        v.groups.push_back(std::move(g));
    } else if (helpPage_ == 2) {
        v.intro = L"The browse list: the folder's images over the one on screen, the highlighted one larger. Stop on one, and it opens "
                  L"after half a second.";
        Hud::HelpGroup images{L"Image by image"}, rating{L"Rating and label"}, file{L"The file"};
        HelpAdd(images, keys({IDC_NEXT}, 2), L"Next image");
        HelpAdd(images, keys({IDC_PREV}, 2), L"Previous image");
        HelpAdd(images, keys({IDC_FIRST, IDC_LAST}), L"First, last image");
        HelpAdd(images, keys({IDC_FRAME_PREV, IDC_FRAME_NEXT}), L"Previous, next page or frame");
        HelpAdd(images, keys({IDC_PAUSE}), L"Play or pause them");
        HelpAdd(rating, keys({IDM_RATING, IDM_RATING + 16, IDM_RATING + 32, IDM_RATING + 48, IDM_RATING + 64, IDM_RATING + 80}), L"Stars, 0 for none");
        HelpAdd(rating, keys({IDM_LABEL + 16, IDM_LABEL + 32, IDM_LABEL + 48, IDM_LABEL + 64}), L"Red, yellow, green, blue label");
        file.rows.push_back({{L"Drop"}, L"Open a file dropped on the window"});
        HelpAdd(file, keys({IDM_OPEN}), L"Open");
        HelpAdd(file, keys({IDM_RELOAD}), L"Read it again");
        HelpAdd(file, keys({IDM_RENAME}), L"Rename");
        HelpAdd(file, keys({IDM_MOVE_TO, IDM_COPY_TO}), L"Move, copy to a folder");
        HelpAdd(file, keys({IDM_MOVE_LAST, IDM_COPY_LAST}), L"The same, to the last folder");
        HelpAdd(file, keys({IDC_DELETE}), L"Delete, to the Recycle Bin");
        HelpAdd(file, keys({IDM_COPY_FILE}), L"Copy the file, to paste it in a folder or a mail");
        HelpAdd(file, keys({IDC_COPY_PATH}), L"Copy its path");
        HelpAdd(file, keys({IDM_SHOW_IN_EXPLORER}), L"Show in Explorer");
        HelpAdd(file, keys({IDM_OPEN_EXTERNAL}), L"Open in the external editor");
        HelpAdd(file, keys({IDM_SAVE}), L"Save crop, turn and colours into it");
        HelpAdd(file, keys({IDM_SAVE_AS}), L"Save as another file, or in another size");
        HelpAdd(file, keys({IDM_SAVE_TO}), L"Save to a folder, converted or resized");
        rating.column = 1;
        file.column = 2;
        v.groups = {std::move(images), BrowseHelp(), std::move(rating), std::move(file)};
        // What the pointer brings up at each edge of the window.
        Hud::HelpGroup edges{L"The pointer at the window's edges"};
        edges.column = 2;
        static const wchar_t* const kEdges[4] = {L"Left", L"Right", L"Top", L"Bottom"};
        const auto edge = [&](bool on, Edge e, const wchar_t* text) {
            if (on) edges.rows.push_back({{kEdges[uint32_t(e) & 3]}, text});
        };
        edge(settings_.sliderHover, settings_.fileSlider, L"The browse list");
        edge(settings_.sliderHover, settings_.frameSlider, L"Frames or pages");
        edge(settings_.toolBar == ToolBarMode::Pointer, settings_.toolBarEdge, L"The tool icons");
        edge(settings_.infoHover, FreeEdge(), L"What the info panel has");
        if (!edges.rows.empty()) v.groups.push_back(std::move(edges));
    } else {
        v.tools[0] = {first(IDM_TOOL), L"Brightness / Contrast", L"One point in a square: contrast across, brightness up and down."};
        v.tools[1] = {first(IDM_TOOL + 16), L"Tone levels",
                      L"Three handles. Across: black, gamma, white. Up and down: shadows, midtones, highlights. Beside them, or the wheel: "
                      L"the exposure."};
        v.tools[2] = {first(IDM_TOOL + 32), L"Colour circle",
                      L"The point: red, green and blue. The ring: the hue. The circle inside, in or out: the saturation. The wheel: the "
                      L"temperature."};
        v.tools[3] = {first(IDM_TOOL + 48), L"Curves", L"Drag to add or move a point, right-click one to take it out."};
        v.classic = ClassicStyle();
        if (v.classic) {
            v.tools[0].text = L"Sliders: brightness, contrast.";
            v.tools[1].text = L"Sliders: exposure, black, gamma, white, shadows, midtones, highlights. Click a number to type it.";
            v.tools[2].title = L"Colour balance";
            v.tools[2].text = L"Sliders: temperature, tint, red, green, blue, hue, saturation.";
        }
        Hud::HelpGroup panel{L"In an open panel"}, image{L"With one key"}, scope{L"What it changes"};
        panel.rows = {{{L"Click", L"Drag"}, L"Set the value under the pointer"},
                      {{L"Shift+drag"}, L"Keep to one direction"},
                      {{L"Right-click"}, L"Back to 0"}};
        if (v.classic) {
            panel.rows[1] = {{L"Shift+drag"}, L"One direction; on a slider, finer"};
            panel.rows.push_back({{L"Wheel"}, L"A slider's value by 1, with Ctrl by 10"});
        }
        if (v.closeKey == L"Esc") {
            panel.rows.push_back({{L"Esc"}, L"Take the drag back; after it, close the panel"});
        } else {
            panel.rows.push_back({{L"Esc"}, L"Take the drag back"});
            HelpAdd(panel, {v.closeKey}, L"Close the panel");
        }
        HelpAdd(image, keys({IDM_AUTO_COLOR}), L"Auto colour: no cast, the tones spread out");
        HelpAdd(image, keys({IDM_QUICK_COLOR}), L"Your last colour edit, on this image too");
        HelpAdd(image, keys({IDM_PRESETS}), L"Colour presets: put one on the image");
        HelpAdd(image, keys({IDM_PRESET_SAVE}), L"Save this edit as a colour preset");
        HelpAdd(image, keys({IDC_UNDO, IDC_REDO}), L"Undo, redo");
        HelpAdd(image, keys({IDM_COLOUR_STATE}), L"The original, none, and back to yours");
        HelpAdd(image, keys({IDM_CLEAR_ADJUST}), L"Clear every adjustment");
        scope.rows.push_back({{select}, L"Do this first to adjust that region alone"});
        HelpAdd(scope, keys({IDC_CH_RED, IDC_CH_GREEN, IDC_CH_BLUE}), L"One channel shown: the curve is for it alone");
        HelpAdd(scope, keys({IDM_SAVE}), L"Save into the file. Until then it stays as it is");
        HelpAdd(scope, keys({IDM_SAVE_AS}), L"Save as another file");
        v.groups = {std::move(panel), std::move(image), std::move(scope)};
    }
    hud_.Help(v);
}

void App::DrawProgress()
{
    std::wstring text;
    double at = 0, upTo = 0;
    bool known = false;
    const int state = ProgressNow(text, at, upTo, known);
    if (state && !progressTimer_) {  // frames go on coming while it is under way, for the bar to move
        SetTimer(hwnd_, TIMER_PROGRESS, 50, nullptr);
        progressTimer_ = true;
    }
    if (state == 2) {
        float bottom = float(clientH_) - StatusRoom();
        if (browse_.on && settings_.fileSlider == Edge::Bottom) bottom = LayOutBrowse().box.top;  // over the list, not on it
        hud_.ProgressBar(text, at, upTo, known, NowMs() / 1000.0, bottom);
        TaskbarProgress((save_ && save_->progress.Cancelled()) || (batch_ && batch_->cancel) ? TBPF_PAUSED : known || at > 0 ? TBPF_NORMAL : TBPF_INDETERMINATE, at);
    } else {
        TaskbarProgress(TBPF_NOPROGRESS, 0);
    }
}

void App::TaskbarProgress(int state, double at)
{
    if (state == taskbarState_ && (state == TBPF_NOPROGRESS || state == TBPF_INDETERMINATE || std::abs(at - taskbarAt_) < 0.004)) return;
    if (!taskbar_) {
        if (state == TBPF_NOPROGRESS) return;
        if (!comInit_) comInit_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
        if (FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&taskbar_))) || FAILED(taskbar_->HrInit())) {
            if (taskbar_) taskbar_->Release();
            taskbar_ = nullptr;
            taskbarState_ = state;  // not again until it changes
            return;
        }
    }
    taskbar_->SetProgressState(hwnd_, TBPFLAG(state));
    if (state == TBPF_NORMAL || state == TBPF_PAUSED) taskbar_->SetProgressValue(hwnd_, ULONGLONG(std::clamp(at, 0.0, 1.0) * 1000), 1000);
    taskbarState_ = state;
    taskbarAt_ = at;
}

bool App::JpegCropPossible() const
{
    // DecodeJpeg's own image, or a GPU decoder's (nearly the same pixels, EXIF orientation applied the same way; stb /
    // WIC fallbacks may treat it otherwise), lossy: it has DCT blocks. The crop is cut from the file, not the pixels.
    const Image* src = original_ ? original_.get() : image_.get();
    if (src && src->tiles) {  // (from the file, too: of a progressive one with all of its coefficients in memory)
        const uint64_t need = src->tiles->WholeBytes();
        if (need > uint64_t(src->FullWidth()) * src->FullHeight() * src->PixelBytes() && need > FreeMemory() / 4 * 3) return false;
    }
    return src && (!src->IsPreview() || src->tiles) && (src->decoder.rfind("libjpeg-turbo", 0) == 0 || IsGpuJpegDecoder(src->decoder)) &&
           src->format.rfind("JPEG", 0) == 0 && src->format.find("lossless") == std::string::npos;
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
    exifKey_.clear();
    asShotKey_.clear();
    DropLight();
    WaitXmp(currentPath_);
    xmps_.erase(ToLower(currentPath_));  // read again with the image
    StopAnimation();
    for (uint32_t p = 0; p < std::max(pageCount_, 1u); ++p) loader_.Evict(PageSource(currentPath_, p));
    reloaded_ = ShownPath();
    shown_.reset();
    loader_.Request({CurrentSource()});
    StartDirScan(currentPath_);
    Toast(L"Reloading", 700);
}

// Q: the file on screen opened in the program set as [External] editor in Deneb.ini, as it is on disk (an edit not
// saved yet is not in it, which the toast says). None set: nothing happens. The value is the program's path
// (environment variables such as %LOCALAPPDATA% are expanded), quoted when arguments follow it; "%1" in them stands
// for the file, else the file comes last. It starts in the image's folder; Deneb does not wait for it.
// The [External] editor value: the program (environment variables expanded) and the arguments after it.
void SplitEditor(const std::wstring& value, std::wstring& exe, std::wstring& args)
{
    exe = value;
    args.clear();
    if (!value.empty() && value[0] == L'"') {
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
}

// The editor's name as the File menu shows it ("GIMP 2.10" from its version resource, else "gimp-2.10"); empty when
// none is set.
std::wstring EditorName(const std::wstring& value)
{
    if (value.empty()) return {};
    std::wstring exe, args;
    SplitEditor(value, exe, args);
    std::wstring name = FileNameOf(exe);
    if (const size_t dot = name.rfind(L'.'); dot != std::wstring::npos && dot > 0) name.resize(dot);
    return name;
}

void App::OpenExternal()
{
    const std::wstring file = ShownFile();
    if (file.empty()) return;
    std::wstring value = ExternalEditor();
    if (value.empty()) {  // none yet: the program is asked for, and kept
        if (!ChooseExternalEditor()) return;
        value = ExternalEditor();
        if (value.empty()) return;
    }
    std::wstring exe, args;
    SplitEditor(value, exe, args);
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
    WaitXmp(path);  // what Deneb is writing into it, first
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
    CarrySidecar(path, L"", false);  // its name.ext.xmp goes with it
    DropCurrent(path, L"Moved to the Recycle Bin: " + name);
}

// Delete with images picked in the browse list: all of them, always asked first (No is Enter's).
void App::DeletePicked()
{
    std::vector<std::wstring> files = PickedFiles();
    if (files.empty()) return;
    const std::wstring what = files.size() == 1 ? FileNameOf(files[0]) : std::to_wstring(files.size()) + L" selected images of " + DirectoryOf(files[0]);
    TASKDIALOGCONFIG tc{sizeof(tc)};
    tc.hwndParent = hwnd_;
    tc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    tc.dwCommonButtons = TDCBF_YES_BUTTON | TDCBF_NO_BUTTON;
    tc.pszWindowTitle = L"Delete files";
    tc.pszMainInstruction = L"Move the selected images to the Recycle Bin?";
    tc.pszContent = what.c_str();
    tc.nDefaultButton = IDNO;
    tc.pszMainIcon = TD_WARNING_ICON;
    int button = IDNO;
    if (FAILED(TaskDialogIndirect(&tc, &button, nullptr, nullptr)) || button != IDYES) return;
    StartFileJob(BatchKind::Delete, L"Deleting (to the Recycle Bin)", L"", std::move(files));
}

void App::DropCurrent(const std::wstring& path, const std::wstring& toast)
{
    const std::wstring name = FileNameOf(path);
    deleteSeq_ = scanSeq_;  // folder lists read before now may still hold the file
    loader_.Evict(path);
    const std::wstring key = ToLower(path), pageKeys = key + L"|";  // the file, and any of its pages
    for (auto it = adjusts_.begin(); it != adjusts_.end();)
        it = it->first == key || it->first.rfind(pageKeys, 0) == 0 ? adjusts_.erase(it) : std::next(it);
    orients_.erase(key);
    xmps_.erase(key);
    picked_.erase(key);
    if (_wcsicmp(path.c_str(), savedOver_.c_str()) == 0) savedOver_.clear();
    hasRoi_ = false;
    int at = FindPath(files_, path);
    if (at >= 0) files_.erase(files_.begin() + at);
    else at = std::max(index_, 0);
    ++filesGen_;
    if (files_.empty()) {  // the folder list had not come yet, or that was the last image in the folder
        files_ = ListImages(DirectoryOf(path));
        at = 0;
        while (at < int(files_.size()) && StrCmpLogicalW(FileNameOf(files_[size_t(at)]).c_str(), name.c_str()) < 0) ++at;
    }
    Toast(toast, 2000);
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

namespace {

constexpr int kRenameDialog = 101, kRenameEdit = 1001;  // res/deneb.rc

// The Rename dialog over the middle of the window: the name in an edit box with the part before the extension
// selected, as Explorer does; OK takes what is in the box. lParam: the name, in and out.
INT_PTR CALLBACK RenameProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        const std::wstring& name = *reinterpret_cast<const std::wstring*>(lp);
        const HWND edit = GetDlgItem(dlg, kRenameEdit);
        SendMessageW(edit, EM_LIMITTEXT, 255, 0);  // the longest name a folder takes
        SetWindowTextW(edit, name.c_str());
        const size_t dot = name.find_last_of(L'.');
        SendMessageW(edit, EM_SETSEL, 0, dot == std::wstring::npos || dot == 0 ? -1 : LPARAM(dot));
        RECT owner{}, me{};
        GetWindowRect(GetWindow(dlg, GW_OWNER), &owner);
        GetWindowRect(dlg, &me);
        SetWindowPos(dlg, nullptr, (owner.left + owner.right - (me.right - me.left)) / 2,
                     (owner.top + owner.bottom - (me.bottom - me.top)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetFocus(edit);
        return FALSE;  // the focus is set
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) {
            const HWND edit = GetDlgItem(dlg, kRenameEdit);
            std::wstring text(size_t(GetWindowTextLengthW(edit)) + 1, L'\0');
            text.resize(size_t(GetWindowTextW(edit, text.data(), int(text.size()))));
            *reinterpret_cast<std::wstring*>(GetWindowLongPtrW(dlg, DWLP_USER)) = text;
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

// A point tag's label, in the Rename dialog: next to the tag (below it, else above), the label selected.
struct TagAsk {
    std::wstring label;
    POINT at;    // the tag (screen px)
    int number;  // the tag's, for the caption
    std::wstring caption = {};  // another caption (the levels' values: App::LevelsAsk)
};

INT_PTR CALLBACK TagLabelProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        const TagAsk& a = *reinterpret_cast<const TagAsk*>(lp);
        SetWindowTextW(dlg, (a.caption.empty() ? L"Tag " + std::to_wstring(a.number) + L": label" : a.caption).c_str());
        const HWND edit = GetDlgItem(dlg, kRenameEdit);
        SendMessageW(edit, EM_LIMITTEXT, 200, 0);
        SetWindowTextW(edit, a.label.c_str());
        SendMessageW(edit, EM_SETSEL, 0, -1);
        RECT me{};
        GetWindowRect(dlg, &me);
        const int w = me.right - me.left, h = me.bottom - me.top, gap = MulDiv(24, int(GetDpiForWindow(dlg)), 96);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromPoint(a.at, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT& wa = mi.rcWork;
        int x = std::clamp(int(a.at.x) - w / 2, int(wa.left), std::max(int(wa.left), int(wa.right) - w));
        int y = a.at.y + gap + h <= wa.bottom ? a.at.y + gap : a.at.y - gap - h;
        y = std::clamp(y, int(wa.top), std::max(int(wa.top), int(wa.bottom) - h));
        SetWindowPos(dlg, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetFocus(edit);
        return FALSE;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) {
            const HWND edit = GetDlgItem(dlg, kRenameEdit);
            std::wstring text(size_t(GetWindowTextLengthW(edit)) + 1, L'\0');
            text.resize(size_t(GetWindowTextW(edit, text.data(), int(text.size()))));
            reinterpret_cast<TagAsk*>(GetWindowLongPtrW(dlg, DWLP_USER))->label = text;
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

std::wstring SystemMessage(DWORD err)
{
    wchar_t* text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, err, 0,
                   reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::wstring s = text ? text : L"error " + std::to_wstring(err);
    if (text) LocalFree(text);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L'.')) s.pop_back();
    return s;
}

}  // namespace

// ---------------------------------------------------------------------------------------------- point tags
// Spots of the image (D), kept in its XMP as MWG point regions: normalised to the whole file as shown unturned (a
// crop of it on screen shows those inside it). Of the first page of a multi-page file.
namespace {

const wchar_t* const kFocusStays = L"AF is the camera's own record: it stays (a double-click gives it a label)";
const wchar_t* const kAreaStays = L"Another program's area: it stays as that program keeps it";

std::wstring TrimLabel(std::wstring label)
{
    while (!label.empty() && iswspace(label.back())) label.pop_back();
    label.erase(0, std::min(label.size(), label.find_first_not_of(L" \t")));
    return label;
}

}  // namespace

std::vector<XmpTag>* App::ShownTags()
{
    if (!image_ || currentPath_.empty() || ShownPage() != 0) return nullptr;
    const auto it = xmps_.find(ToLower(ShownFile()));
    return it == xmps_.end() ? nullptr : &it->second.tags;
}

const std::vector<XmpTag>* App::ShownTags() const
{
    return const_cast<App*>(this)->ShownTags();
}

bool App::TagToWindow(const XmpTag& t, double& x, double& y) const
{
    const double w = SourceWidth(), h = SourceHeight();
    if (!image_ || !w || !h) return false;
    ImageToWindow(t.x * w - cropX_, t.y * h - cropY_, x, y);
    return true;
}

bool App::WindowToTag(double x, double y, double& nx, double& ny) const
{
    const double w = SourceWidth(), h = SourceHeight();
    if (!image_ || !w || !h) return false;
    double ix, iy;
    WindowToImage(x, y, ix, iy);
    if (ix < 0 || iy < 0 || ix > image_->FullWidth() || iy > image_->FullHeight()) return false;
    nx = (ix + cropX_) / w;
    ny = (iy + cropY_) / h;
    return true;
}

int App::TagAt(int x, int y) const
{
    if (!TagsShown()) return -1;
    static const std::vector<XmpTag> kNone;
    const std::vector<XmpTag>* tags = ShownTags();
    if (!tags) tags = &kNone;
    // On a tag's label or triangle (of two on one another, the one on top: as DrawTags, the selected one, the one
    // under the pointer, then the last) ...
    const float px = x + 0.5f, py = y + 0.5f;
    const int n = int(std::min(tagBoxes_.size(), tags->size()));
    const auto on = [&](int i) {
        if (i != kFocusTag && (i < 0 || i >= n)) return false;
        const D2D1_RECT_F& b = i == kFocusTag ? focusBox_ : tagBoxes_[size_t(i)];
        return b.right > b.left && px >= b.left && px < b.right && py >= b.top && py < b.bottom;
    };
    if (on(tagSel_)) return tagSel_;
    if (on(tagHot_)) return tagHot_;
    for (int i = n; i-- > 0;)
        if (on(i)) return i;
    if (on(kFocusTag)) return kFocusTag;
    const std::vector<XmpArea>& areas = ShownAreas();
    for (size_t i = 0; i < areas.size(); ++i)
        if (const D2D1_RECT_F& b = areaBoxes_.size() == areas.size() ? areaBoxes_[i] : D2D1_RECT_F{}; x >= b.left && x < b.right && y >= b.top && y < b.bottom)
            return kAreaTags - int(i);
    // ... on the frame of the selected rectangle,
    if (tagSel_ >= 0 && tagSel_ < n && (*tags)[size_t(tagSel_)].IsArea() && TagSidesAt((*tags)[size_t(tagSel_)], x, y) >= 0) return tagSel_;
    // ... or near its spot.
    const double reach = 12.0 * DpiScale();
    int found = -1;
    double best = reach * reach;
    const auto reached = [&](const XmpTag& t, int i) {
        double tx, ty;
        if (!TagToWindow(t, tx, ty)) return;
        const double d = (tx - x - 0.5) * (tx - x - 0.5) + (ty - y - 0.5) * (ty - y - 0.5);
        if (d <= best) {  // the nearest (of two on one another, the later)
            best = d;
            found = i;
        }
    };
    if (XmpTag f; FocusListed(&f)) reached(f, kFocusTag);
    for (size_t i = 0; i < tags->size(); ++i)
        if (!(*tags)[i].IsArea()) reached((*tags)[i], int(i));
    if (found != -1) return found;
    // ... or on a rectangle's frame: the smallest's; then another program's.
    double least = 9;
    for (size_t i = 0; i < tags->size(); ++i) {
        const XmpTag& t = (*tags)[i];
        if (t.IsArea() && t.w * t.h < least && TagSidesAt(t, x, y) >= 0) least = t.w * t.h, found = int(i);
    }
    for (size_t i = 0; i < areas.size() && found == -1; ++i)
        if (const XmpArea& a = areas[i]; TagSidesAt({a.x, a.y, L"", a.w, a.h}, x, y) >= 0) found = kAreaTags - int(i);
    return found;
}

int App::StoredTurn() const
{
    const Image* whole = original_ ? original_.get() : image_.get();
    return !whole ? 1 : whole->orientation != 1 ? whole->orientation : whole->storedTurn;
}

const std::vector<XmpArea>& App::ShownAreas() const
{
    static const std::vector<XmpArea> kNone;
    if (measure_ != Tool::Tag || !ToolsShown() || !image_ || currentPath_.empty() || ShownPage() != 0) return kNone;
    const FileXmp* fx = XmpOf(ShownFile());
    if (!fx) return kNone;
    if (!fx->areas) fx->areas = fx->xmp.Areas(StoredTurn(), SourceWidth(), SourceHeight());
    return *fx->areas;
}

std::wstring App::TagText(int tag) const
{
    if (tag == kFocusTag) return L"AF: " + FocusText();
    if (tag <= kAreaTags) {
        const XmpArea& a = ShownAreas()[size_t(kAreaTags - tag)];
        return a.name.empty() ? a.type : a.name + L"  (" + a.type + L")";
    }
    XmpTag t;
    if (!TagSpot(tag, t)) return {};
    return L"Tag " + std::to_wstring(tag + 1) + L" of " + std::to_wstring(ShownTags()->size()) + (t.label.empty() ? std::wstring() : L": " + t.label);
}

bool App::TagRect(const XmpTag& t, float r[4]) const
{
    const double w = SourceWidth(), h = SourceHeight();
    if (!t.IsArea() || !image_ || !w || !h) return false;
    ImageRectToWindow((t.x - t.w / 2) * w - cropX_, (t.y - t.h / 2) * h - cropY_, (t.x + t.w / 2) * w - cropX_, (t.y + t.h / 2) * h - cropY_, r);
    return true;
}

int App::TagSidesAt(const XmpTag& t, int x, int y) const
{
    float r[4];
    if (!TagRect(t, r)) return -1;
    const float reach = 5 * DpiScale(), px = float(x) + 0.5f, py = float(y) + 0.5f;
    if (px < r[0] - reach || px > r[2] + reach || py < r[1] - reach || py > r[3] + reach) return -1;
    if (r[2] - r[0] < 3 * reach && r[3] - r[1] < 3 * reach) return 0;  // small: no room for its sides and it
    int sides = 0;
    const float left = std::abs(px - r[0]), right = std::abs(px - r[2]), top = std::abs(py - r[1]), bottom = std::abs(py - r[3]);
    if (std::min(left, right) <= reach) sides |= left < right ? 1 : 2;
    if (std::min(top, bottom) <= reach) sides |= top < bottom ? 4 : 8;
    return sides ? sides : -1;  // inside: the image's
}

int App::ImageSides(const XmpTag& t, int sides) const
{
    float r[4];
    if (!TagRect(t, r)) return 0;
    const double cx = (r[0] + r[2]) / 2, cy = (r[1] + r[3]) / 2;
    double mx, my;
    WindowToImage(cx, cy, mx, my);
    int out = 0;
    const double ends[4][2] = {{r[0], cy}, {r[2], cy}, {cx, r[1]}, {cx, r[3]}};
    for (int i = 0; i < 4; ++i) {
        if (!(sides & (1 << i))) continue;
        double ix, iy;
        WindowToImage(ends[i][0], ends[i][1], ix, iy);
        out |= std::abs(ix - mx) > std::abs(iy - my) ? (ix < mx ? 1 : 2) : (iy < my ? 4 : 8);
    }
    return out;
}

LPCWSTR App::TagCursor(int x, int y) const
{
    const int i = TagAt(x, y);
    if (i == -1) return nullptr;
    if (i < 0) return IDC_HAND;  // AF, another program's: a click selects it
    XmpTag t;
    const D2D1_RECT_F b = size_t(i) < tagBoxes_.size() ? tagBoxes_[size_t(i)] : D2D1_RECT_F{};
    if (!TagSpot(i, t) || !t.IsArea() || (x >= b.left && x < b.right && y >= b.top && y < b.bottom)) return IDC_SIZEALL;
    switch (TagSidesAt(t, x, y)) {
    case 1: case 2: return IDC_SIZEWE;
    case 4: case 8: return IDC_SIZENS;
    case 1 | 4: case 2 | 8: return IDC_SIZENWSE;
    case 2 | 4: case 1 | 8: return IDC_SIZENESW;
    default: return IDC_SIZEALL;
    }
}

bool App::TagPress(int x, int y, bool right)
{
    if (measure_ != Tool::Tag || !ToolsShown() || !image_) return false;
    const int i = TagAt(x, y);
    if (i == kFocusTag) {
        if (right) Toast(kFocusStays, 2200);
        else tagSel_ = kFocusTag;
        Invalidate();
        return true;
    }
    if (i <= kAreaTags) {
        if (right) Toast(kAreaStays, 2200);
        else tagSel_ = i;
        Invalidate();
        return true;
    }
    if (i < 0) return false;
    if (!XmpEditable()) return true;
    if (right) {
        RemoveTag(i);
        return true;
    }
    tagCursor_ = TagCursor(x, y);
    tagSel_ = tagDrag_ = i;
    tagMoved_ = false;
    tagFrom_ = (*ShownTags())[size_t(i)];
    const D2D1_RECT_F b = size_t(i) < tagBoxes_.size() ? tagBoxes_[size_t(i)] : D2D1_RECT_F{};
    const bool text = x >= b.left && x < b.right && y >= b.top && y < b.bottom;  // its label: all of it moves
    tagSides_ = tagFrom_.IsArea() && !text ? ImageSides(tagFrom_, std::max(0, TagSidesAt(tagFrom_, x, y))) : 0;
    dragStart_ = POINT{x, y};
    SetCapture(hwnd_);
    Invalidate();
    return true;
}

void App::TagMove(int x, int y)
{
    std::vector<XmpTag>* tags = ShownTags();
    if (tagDrag_ < 0 || !tags || tagDrag_ >= int(tags->size())) return;
    if (!tagMoved_ && std::abs(x - dragStart_.x) <= 2 && std::abs(y - dragStart_.y) <= 2) return;  // a click yet
    if (tagFrom_.IsArea()) {  // a rectangle, or the sides of it held: in whole pixels, on the image
        const double sw = SourceWidth(), sh = SourceHeight();
        double ax, ay, bx, by;
        WindowToImage(dragStart_.x, dragStart_.y, ax, ay);
        WindowToImage(x, y, bx, by);
        const double dx = bx - ax, dy = by - ay;
        double x0 = (tagFrom_.x - tagFrom_.w / 2) * sw, x1 = (tagFrom_.x + tagFrom_.w / 2) * sw;
        double y0 = (tagFrom_.y - tagFrom_.h / 2) * sh, y1 = (tagFrom_.y + tagFrom_.h / 2) * sh;
        if (!tagSides_) {
            const double w = x1 - x0, h = y1 - y0;
            x0 = std::clamp(std::round(x0 + dx), 0.0, std::max(0.0, sw - w)), x1 = x0 + w;
            y0 = std::clamp(std::round(y0 + dy), 0.0, std::max(0.0, sh - h)), y1 = y0 + h;
        } else {  // (a side does not pass the one across)
            if (tagSides_ & 1) x0 = std::clamp(std::round(x0 + dx), 0.0, std::max(0.0, x1 - 1));
            if (tagSides_ & 2) x1 = std::clamp(std::round(x1 + dx), std::min(sw, x0 + 1), sw);
            if (tagSides_ & 4) y0 = std::clamp(std::round(y0 + dy), 0.0, std::max(0.0, y1 - 1));
            if (tagSides_ & 8) y1 = std::clamp(std::round(y1 + dy), std::min(sh, y0 + 1), sh);
        }
        XmpTag& t = (*tags)[size_t(tagDrag_)];
        t.x = (x0 + x1) / 2 / sw, t.w = (x1 - x0) / sw;
        t.y = (y0 + y1) / 2 / sh, t.h = (y1 - y0) / sh;
        tagMoved_ = true;
        Invalidate();
        return;
    }
    // The tag keeps where it was from the pointer when it was taken; it stays on the image.
    double fx, fy, ix, iy;
    TagToWindow(tagFrom_, fx, fy);
    WindowToImage(x + fx - dragStart_.x, y + fy - dragStart_.y, ix, iy);
    ix = std::clamp(ix, 0.0, double(image_->FullWidth()));
    iy = std::clamp(iy, 0.0, double(image_->FullHeight()));
    XmpTag& t = (*tags)[size_t(tagDrag_)];
    t.x = (ix + cropX_) / SourceWidth();
    t.y = (iy + cropY_) / SourceHeight();
    tagMoved_ = true;
    Invalidate();
}

void App::TagRelease(bool cancel)
{
    if (tagDrag_ < 0) return;
    const int i = tagDrag_;
    tagDrag_ = -1;
    if (GetCapture() == hwnd_) ReleaseCapture();
    std::vector<XmpTag>* tags = ShownTags();
    if (tags && i < int(tags->size()) && tagMoved_) {
        if (cancel) (*tags)[size_t(i)] = tagFrom_;
        else StoreTags();
    }
    tagMoved_ = false;
    Invalidate();
}

void App::AddTag(double nx, double ny) { AddTag(XmpTag{std::clamp(nx, 0.0, 1.0), std::clamp(ny, 0.0, 1.0), L""}); }

void App::AddTag(const XmpTag& t)
{
    if (!image_ || currentPath_.empty() || ShownPage() != 0 || !XmpEditable()) return;
    FileXmp& fx = XmpFor(ShownFile());
    fx.tags.push_back(t);
    tagSel_ = int(fx.tags.size()) - 1;
    Invalidate();
    UpdateWindow(hwnd_);  // the marker on screen before its label is asked for
    EditTagLabel(tagSel_, true);
}

void App::LabelFocus()
{
    XmpTag f;
    if (!FocusListed(&f) || currentPath_.empty() || ShownPage() != 0 || !XmpEditable()) return;
    tagSel_ = kFocusTag;
    double x, y;
    TagToWindow(f, x, y);
    POINT at{LONG(std::clamp(x, 0.0, double(clientW_))), LONG(std::clamp(y, 0.0, double(clientH_)))};
    ClientToScreen(hwnd_, &at);
    const std::wstring file = ShownFile();
    TagAsk ask{L"", at, 0, L"AF: a label makes it a tag"};
    const bool ok = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kRenameDialog), hwnd_, TagLabelProc, LPARAM(&ask)) == IDOK;
    f.label = TrimLabel(ask.label);
    if (!ok || f.label.empty() || !image_ || ShownFile() != file || !FocusListed()) return;  // (the dialog's loop ran the window's messages)
    FileXmp& fx = XmpFor(file);
    fx.tags.push_back(f);
    tagSel_ = int(fx.tags.size()) - 1;
    StoreTags();
    Toast(L"Tag " + std::to_wstring(tagSel_ + 1) + L": " + f.label + L"  \u00B7  in the XMP of " + FileNameOf(file), 1800);
    Invalidate();
}

void App::EditTagLabel(int i, bool fresh)
{
    if (i == kFocusTag) {
        LabelFocus();
        return;
    }
    if (i <= kAreaTags) {
        Toast(kAreaStays, 2200);
        return;
    }
    std::vector<XmpTag>* tags = ShownTags();
    if (!tags || i < 0 || i >= int(tags->size()) || !XmpEditable()) return;
    tagSel_ = i;
    double x, y;
    TagToWindow((*tags)[size_t(i)], x, y);
    if (float r[4]; TagRect((*tags)[size_t(i)], r)) y = r[3];  // (below a rectangle)
    POINT at{LONG(std::clamp(x, 0.0, double(clientW_))), LONG(std::clamp(y, 0.0, double(clientH_)))};
    ClientToScreen(hwnd_, &at);
    TagAsk ask{(*tags)[size_t(i)].label, at, i + 1};
    const bool ok = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kRenameDialog), hwnd_, TagLabelProc, LPARAM(&ask)) == IDOK;
    tags = ShownTags();  // (the dialog's loop ran the window's messages)
    if (!tags || i >= int(tags->size())) return;
    const std::wstring label = TrimLabel(ask.label);
    const bool changed = ok && label != (*tags)[size_t(i)].label;
    if (changed) (*tags)[size_t(i)].label = label;
    if (changed || fresh) StoreTags();
    if (fresh) Toast(L"Tag " + std::to_wstring(i + 1) + (label.empty() || !ok ? std::wstring() : L": " + label) + L"  \u00B7  in the XMP of " + FileNameOf(ShownFile()), 1800);
    Invalidate();
}

void App::RemoveTag(int i)
{
    std::vector<XmpTag>* tags = ShownTags();
    if (!tags || i < 0 || i >= int(tags->size()) || !XmpEditable()) return;
    const std::wstring label = (*tags)[size_t(i)].label;
    tags->erase(tags->begin() + i);
    tagSel_ = tags->empty() ? -1 : std::min(i, int(tags->size()) - 1);
    tagHot_ = -1;
    StoreTags();
    Toast(L"Tag " + std::to_wstring(i + 1) + (label.empty() ? std::wstring() : L" (" + label + L")") + L" removed", 1500);
    Invalidate();
}

void App::JumpToTag(int i)
{
    XmpTag t;
    if (!TagSpot(i, t)) return;
    tagSel_ = i;
    double x, y;
    TagToWindow(t, x, y);
    // At 100% (a large image fitted to the window shows a spot as a speck), or as near as it is; centred.
    // A rectangle: all of it, when it is larger than the window at that.
    double zoom = std::max(view_.zoom, 1.0);
    if (float r[4]; TagRect(t, r)) {
        const double room = 60.0 * DpiScale();
        zoom = std::min(zoom, std::min(std::max(50.0, clientW_ - 2 * room) / (r[2] - r[0]), std::max(50.0, clientH_ - 2 * room) / (r[3] - r[1])) * view_.zoom);
    }
    ZoomAt(zoom, x, y);
    TagToWindow(t, x, y);
    view_.originX += std::floor(clientW_ * 0.5 - x);
    view_.originY += std::floor(clientH_ * 0.5 - y);
    autoFit_ = false;
    ClampView();
    Invalidate();
}

void App::StepTag(int dir)
{
    const int rows = TagRows();
    if (!rows) {
        Toast(L"No tags here (D: a click puts one)", 1500);
        return;
    }
    const int now = TagRow(tagSel_), next = TagOfRow(now < 0 ? (dir > 0 ? 0 : rows - 1) : ((now + dir) % rows + rows) % rows);
    JumpToTag(next);
    Toast(TagText(next), 1500);
}

int App::TagRows() const
{
    const std::vector<XmpTag>* tags = ShownTags();
    return (tags ? int(tags->size()) : 0) + (FocusListed() ? 1 : 0) + int(ShownAreas().size());
}

int App::TagRow(int tag) const
{
    const std::vector<XmpTag>* tags = ShownTags();
    const bool af = FocusListed();
    if (tag == kFocusTag) return af ? 0 : -1;
    if (tag <= kAreaTags) return kAreaTags - tag < int(ShownAreas().size()) ? (af ? 1 : 0) + (tags ? int(tags->size()) : 0) + kAreaTags - tag : -1;
    return tags && tag >= 0 && tag < int(tags->size()) ? tag + (af ? 1 : 0) : -1;
}

int App::TagOfRow(int row) const
{
    if (row < 0 || row >= TagRows()) return -1;
    const int tag = FocusListed() ? row - 1 : row, n = ShownTags() ? int(ShownTags()->size()) : 0;
    return tag < 0 ? kFocusTag : tag < n ? tag : kAreaTags - (tag - n);
}

bool App::TagSpot(int tag, XmpTag& at) const
{
    if (tag == kFocusTag) return FocusListed(&at);
    if (tag <= kAreaTags) {
        const std::vector<XmpArea>& areas = ShownAreas();
        if (kAreaTags - tag >= int(areas.size())) return false;
        const XmpArea& a = areas[size_t(kAreaTags - tag)];
        at = {a.x, a.y, a.name, a.w, a.h};
        return true;
    }
    const std::vector<XmpTag>* tags = ShownTags();
    if (!tags || tag < 0 || tag >= int(tags->size())) return false;
    at = (*tags)[size_t(tag)];
    return true;
}

void App::StoreTags()
{
    if (!image_ || currentPath_.empty()) return;
    const auto it = xmps_.find(ToLower(ShownFile()));
    if (it == xmps_.end()) return;
    it->second.xmp.SetTags(it->second.tags, SourceWidth(), SourceHeight());
    StoreXmp(ShownFile());
}

bool App::TagsShown() const
{
    return settings_.pointTags || (measure_ == Tool::Tag && ToolsShown());
}

void App::DrawTags()
{
    tagBoxes_.clear();
    focusBox_ = {};
    static const std::vector<XmpTag> kNone;
    const std::vector<XmpTag>* tags = ShownTags();
    if (!tags) tags = &kNone;
    if (!TagsShown()) return;
    const bool open = measure_ == Tool::Tag && ToolsShown();
    const D2D1_RECT_F panel = open ? MeasurePanelRect() : ToolPanelRect();  // the labels keep out of the open panel
    tagBoxes_.assign(tags->size(), D2D1::RectF(0, 0, 0, 0));
    const float margin = 60.0f * DpiScale();
    const auto away = [&](const float r[4]) { return r[2] < -margin || r[3] < -margin || r[0] > clientW_ + margin || r[1] > clientH_ + margin; };
    // Other programs' areas, under the tags: the selected one and the one under the pointer last.
    const std::vector<XmpArea>& areas = ShownAreas();
    areaBoxes_.assign(areas.size(), D2D1::RectF(0, 0, 0, 0));
    for (int pass = 0; pass < 2; ++pass)
        for (size_t i = 0; i < areas.size(); ++i) {
            const XmpArea& a = areas[i];
            const int is = kAreaTags - int(i), state = is == tagSel_ ? 2 : is == tagHot_ ? 1 : 0;
            float r[4];
            if ((state != 0) != (pass == 1) || !TagRect({a.x, a.y, L"", a.w, a.h}, r) || away(r)) continue;
            areaBoxes_[i] = hud_.TagFrame(r, a.name.empty() ? a.type : a.name, L"", state, false, &panel, false, true);
        }
    const auto draw = [&](size_t i) {
        if (float r[4]; TagRect((*tags)[i], r)) {
            if (away(r)) return;
            const int state = int(i) == tagSel_ ? 2 : int(i) == tagHot_ ? 1 : 0;
            std::wstring label = (*tags)[i].label;
            if (int(i) == tagDrag_ && tagSides_ && tagMoved_)  // its size, while it changes
                label += (label.empty() ? L"" : L"  ") + SizeText((*tags)[i]);
            tagBoxes_[i] = hud_.TagFrame(r, std::to_wstring(i + 1), label, state, !open && state == 0, open ? &panel : nullptr, open && state == 2);
            return;
        }
        double x, y;
        if (!TagToWindow((*tags)[i], x, y) || x < -margin || y < -margin || x > clientW_ + margin || y > clientH_ + margin) return;
        const int state = int(i) == tagSel_ ? 2 : int(i) == tagHot_ ? 1 : 0;
        tagBoxes_[i] = hud_.TagMarker(float(x), float(y), std::to_wstring(i + 1), (*tags)[i].label, state, !open && state == 0, open ? &panel : nullptr);
    };
    DrawFocusPoints();
    const auto drawFocus = [&] {
        XmpTag f;
        double x, y;
        if (!FocusListed(&f) || !TagToWindow(f, x, y)) return;
        // Over the frames (what was focused stays in view), or at the window's top when they begin above it.
        float top = float(clientH_), own = float(clientH_), r[4];
        for (const FocusPoints::Point& p : (original_ ? original_ : image_)->focus->points) {
            FocusRect(p, r);
            top = std::min(top, r[1]);
            if (p.x == float(f.x) && p.y == float(f.y)) own = std::min(own, r[1]);
        }
        if (x < 0 || y < 0 || x > clientW_ || y > clientH_) return;
        const int state = tagSel_ == kFocusTag ? 2 : tagHot_ == kFocusTag ? 1 : 0;
        focusBox_ = hud_.TagMarker(float(x), std::max(top, std::min(own, 40.0f * DpiScale())) - 2.0f * DpiScale(), L"AF", L"", state,
                                   !open && state == 0, open ? &panel : nullptr, true);
    };
    if (tagHot_ != kFocusTag && tagSel_ != kFocusTag) drawFocus();
    // In order, the one under the pointer and the selected one last: on top (TagAt looks in the same order).
    for (size_t i = 0; i < tags->size(); ++i)
        if (int(i) != tagHot_ && int(i) != tagSel_) draw(i);
    if (tagHot_ >= 0 && tagHot_ < int(tags->size()) && tagHot_ != tagSel_) draw(size_t(tagHot_));
    if (tagSel_ >= 0 && tagSel_ < int(tags->size())) draw(size_t(tagSel_));
    if (tagHot_ == kFocusTag || tagSel_ == kFocusTag) drawFocus();
    if (selecting_ && tagRect_ && tagNew_[2]) {  // the one being drawn
        float r[4];
        ImageRectToWindow(tagNew_[0], tagNew_[1], tagNew_[2], tagNew_[3], r);
        hud_.TagFrame(r, std::to_wstring(tags->size() + 1), std::to_wstring(tagNew_[2] - tagNew_[0]) + L"\u00D7" + std::to_wstring(tagNew_[3] - tagNew_[1]),
                      2, false, &panel, false);
    }
}

std::wstring App::SizeText(const XmpTag& t) const
{
    return std::to_wstring(std::lround(t.w * SourceWidth())) + L"\u00D7" + std::to_wstring(std::lround(t.h * SourceHeight()));
}

size_t App::FocusCount() const
{
    const Image* whole = original_ ? original_.get() : image_.get();  // (a cropped view's own pixels know nothing of it)
    if (!whole || !whole->focus || !SourceWidth() || !SourceHeight()) return 0;
    // A picture of another shape than the one the camera took is a part of it: where its points are in that is not known.
    const double shape = double(SourceWidth()) / SourceHeight() / whole->focus->aspect;
    return std::abs(shape - 1) < 0.02 ? whole->focus->points.size() : 0;
}

bool App::FocusSpot(XmpTag& at) const
{
    if (!FocusCount()) return false;
    const std::vector<FocusPoints::Point>& points = (original_ ? original_ : image_)->focus->points;
    // Of several, the one nearest the middle of those in focus: a place that was focused, not one between two.
    const bool any = std::any_of(points.begin(), points.end(), [](const FocusPoints::Point& p) { return p.sharp; });
    double mx = 0, my = 0, n = 0, best = 1e9;
    for (const FocusPoints::Point& p : points)
        if (p.sharp || !any) mx += p.x, my += p.y, n += 1;
    for (const FocusPoints::Point& p : points) {
        if (!p.sharp && any) continue;
        const double d = (p.x - mx / n) * (p.x - mx / n) + (p.y - my / n) * (p.y - my / n);
        if (d < best) best = d, at = {p.x, p.y, L""};
    }
    return true;
}

int App::TagOnFocus() const
{
    XmpTag f;
    const std::vector<XmpTag>* tags = ShownTags();
    if (!tags || tags->empty() || !FocusSpot(f)) return -1;
    for (size_t i = 0; i < tags->size(); ++i)
        if (!(*tags)[i].IsArea() && std::abs((*tags)[i].x - f.x) < 2e-4 && std::abs((*tags)[i].y - f.y) < 2e-4) return int(i);
    return -1;
}

bool App::FocusListed(XmpTag* at) const
{
    XmpTag f;
    if (!FocusSpot(f) || TagOnFocus() >= 0) return false;
    if (at) *at = f;
    return true;
}

std::wstring App::FocusText() const
{
    const size_t n = FocusCount();
    if (!n) return {};
    const std::vector<FocusPoints::Point>& points = (original_ ? original_ : image_)->focus->points;
    const bool any = std::any_of(points.begin(), points.end(), [](const FocusPoints::Point& p) { return p.sharp; });
    if (!any) return n == 1 ? std::wstring(L"not confirmed") : L"not confirmed (" + std::to_wstring(n) + L")";  // (short: the list's row)
    return n == 1 ? std::wstring(L"focus point") : std::to_wstring(n) + L" focus points";
}

void App::FocusRect(const FocusPoints::Point& p, float r[4]) const
{
    const float least = 12 * DpiScale(), spot = 30 * DpiScale();  // the smallest frame; one whose size the file does not say
    const double w = SourceWidth(), h = SourceHeight(), x = p.x * w - cropX_, y = p.y * h - cropY_, rx = p.w * w / 2, ry = p.h * h / 2;
    ImageRectToWindow(x - rx, y - ry, x + rx, y + ry, r);
    const float cx = (r[0] + r[2]) / 2, cy = (r[1] + r[3]) / 2, most = p.w > 0 && p.h > 0 ? least : spot;
    const float hw = std::max(r[2] - r[0], most) / 2, hh = std::max(r[3] - r[1], most) / 2;
    r[0] = cx - hw, r[1] = cy - hh, r[2] = cx + hw, r[3] = cy + hh;
}

void App::DrawFocusPoints()
{
    if (!FocusCount()) return;
    const int tag = TagOnFocus(), is = tag >= 0 ? tag : kFocusTag;  // (a tag made of it lights them too)
    const int state = tagSel_ == is ? 2 : tagHot_ == is ? 1 : 0;
    for (const FocusPoints::Point& p : (original_ ? original_ : image_)->focus->points) {
        float r[4];
        FocusRect(p, r);
        if (r[2] < 0 || r[3] < 0 || r[0] > clientW_ || r[1] > clientH_) continue;
        hud_.FocusFrame(r[0], r[1], r[2], r[3], p.sharp, state);
    }
}

namespace {
constexpr float kTagRowH = 22.0f, kTagHintH = 58.0f;  // at 100%
}

D2D1_RECT_F App::TagRowRect(int row) const
{
    const float s = DpiScale(), pad = std::round(10 * s), title = std::round(28 * s), h = std::round(kTagRowH * s);
    const D2D1_RECT_F p = MeasurePanelRect();
    const float top = p.top + title + float(row) * h;
    return D2D1::RectF(p.left + pad - std::round(4 * s), top, p.right - pad + std::round(4 * s), top + h);
}

int App::TagRowFirst() const
{
    const float s = DpiScale();
    const D2D1_RECT_F p = MeasurePanelRect();
    const float listTop = TagRowRect(0).top, hintTop = p.bottom - std::round(10 * s) - std::round(kTagHintH * s);
    const int rows = std::max(1, int((hintTop - listTop) / std::round(kTagRowH * s)));
    return std::max(0, TagRow(tagSel_) - rows + 1);
}

int App::TagRowAt(int x, int y) const
{
    if (measure_ != Tool::Tag || !InMeasurePanel(x, y) || InAdjustPanel(x, y)) return -1;
    const float s = DpiScale();
    const float hintTop = MeasurePanelRect().bottom - std::round(10 * s) - std::round(kTagHintH * s);
    const int first = TagRowFirst();
    for (int row = 0, rows = TagRows(); first + row < rows; ++row) {
        const D2D1_RECT_F r = TagRowRect(row);
        if (r.bottom > hintTop) break;
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return first + row;
    }
    return -1;
}

void App::DrawTagPanel()
{
    const float s = DpiScale();
    Hud::TagListView v;
    v.box = MeasurePanelRect();
    const std::vector<XmpTag>* tags = ShownTags();
    const size_t n = tags ? tags->size() : 0;
    const int rows = TagRows(), onFocus = TagOnFocus();
    const bool af = FocusListed();
    v.title = L"Tags" + (af || n ? L" \u00B7 " + (af ? std::wstring(n ? L"AF + " : L"AF") : std::wstring()) + (n ? std::to_wstring(n) : L"") : std::wstring());
    if (ShownPage() != 0) v.title += L" (of page 1)";
    for (int row = 0; row < rows; ++row) {
        const int i = TagOfRow(row);
        XmpTag t;
        if (!TagSpot(i, t)) break;
        v.names.push_back(i == kFocusTag ? L"AF" : i <= kAreaTags ? L"\u00B7" : std::to_wstring(i + 1));
        v.labels.push_back(i == kFocusTag ? FocusText() : i <= kAreaTags ? TagText(i) : i == onFocus ? t.label + L"  (AF)" : t.label);
        v.where.push_back(t.IsArea() ? SizeText(t) : L"(" + std::to_wstring(int(std::floor(t.x * SourceWidth()))) + L", " +
                          std::to_wstring(int(std::floor(t.y * SourceHeight()))) + L")");
    }
    v.first = TagRowFirst();
    v.selected = TagRow(tagSel_);
    v.hot = mouse_.x >= 0 ? TagRowAt(mouse_.x, mouse_.y) : -1;
    v.listTop = TagRowRect(0).top;
    v.rowH = std::round(kTagRowH * s);
    v.hintTop = v.box.bottom - std::round(10 * s) - std::round(kTagHintH * s);
    v.hint = tagSel_ == kFocusTag && af ? L"AF: where the camera focused\nDouble-click: a label makes it a tag\nF3: next"
             : tagSel_ <= kAreaTags ? L"Another program's area:\nit stays as that program keeps it\nF3: next"
                                    : L"Click: a point \u00B7 Ctrl+drag: a rectangle\nDrag: move, size \u00B7 right-click: remove\nDouble-click: label \u00B7 F3: next";
    hud_.TagList(v);
}

// F2: the file on screen gets a new name in its folder, asked in a small dialog. Another file of that name is never
// replaced. Nothing is read again: the image stays on screen, and what Deneb keeps for the file (its adjustments and
// turn, its decoded pages) goes on under the new name.
void App::RenameCurrent()
{
    if (currentPath_.empty()) return;
    const std::wstring path = currentPath_, name = FileNameOf(path), folder = path.substr(0, path.size() - name.size());
    std::wstring wanted = name;
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kRenameDialog), hwnd_, RenameProc, LPARAM(&wanted)) != IDOK)
        return;
    // As Explorer: spaces round the name go, and dots at its end (Windows would drop those itself).
    while (!wanted.empty() && (wanted.back() == L' ' || wanted.back() == L'.')) wanted.pop_back();
    wanted.erase(0, std::min(wanted.size(), wanted.find_first_not_of(L' ')));
    if (wanted.empty() || wanted == name) return;
    if (wanted.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) {
        Toast(L"Not renamed: a file name cannot have \\ / : * ? \" < > |", 3000);
        return;
    }
    const std::wstring target = folder + wanted;
    WaitXmp(path);  // what Deneb is writing into it, under its old name
    if (!MoveFileExW(path.c_str(), target.c_str(), 0)) {  // never MOVEFILE_REPLACE_EXISTING
        const DWORD err = GetLastError();
        const bool taken = err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS;
        Log("rename %s -> %s failed: %lu", WideToUtf8(name).c_str(), WideToUtf8(wanted).c_str(), err);
        Toast(L"Not renamed: " + (taken ? wanted + L" is already there" : SystemMessage(err)), 3000);
        return;
    }
    Log("renamed %s -> %s", WideToUtf8(name).c_str(), WideToUtf8(wanted).c_str());
    loader_.Rename(path, target);
    CarrySidecar(path, target, false);
    CarryFileState(path, target);
    if (!_wcsicmp(savedOver_.c_str(), path.c_str())) savedOver_ = target;
    currentPath_ = target;
    if (const int at = FindPath(files_, path); at >= 0) files_[size_t(at)] = target;
    ++filesGen_;
    deleteSeq_ = scanSeq_;  // a folder list read before now may still have the old name
    StartDirScan(target);   // and the new name may sort elsewhere in the folder
    if (player_.Active()) StartAnimation();  // its decoder goes on from the file under its new name
    RequestAround();
    UpdateTitle();
    Toast(L"Renamed: " + wanted, 1800);
    Invalidate();
}

void App::CarryFileState(const std::wstring& fromPath, const std::wstring& toPath)
{
    const std::wstring from = ToLower(fromPath), to = ToLower(toPath);
    if (from == to) return;
    std::vector<std::pair<std::wstring, FileAdjust>> moved;  // the file's, and its pages' ("file|N")
    for (auto it = adjusts_.begin(); it != adjusts_.end();) {
        if (it->first == from || it->first.rfind(from + L"|", 0) == 0) {
            moved.emplace_back(to + it->first.substr(from.size()), std::move(it->second));
            it = adjusts_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto& [key, adjust] : moved) adjusts_[key] = std::move(adjust);
    if (const auto it = orients_.find(from); it != orients_.end()) {
        const int o = it->second;
        orients_.erase(it);
        orients_[to] = o;
    }
    if (auto it = xmps_.find(from); it != xmps_.end()) {
        FileXmp fx = std::move(it->second);
        xmps_.erase(it);
        xmps_[to] = std::move(fx);
    }
    if (picked_.erase(from)) picked_.insert(to);
}

namespace {

constexpr int kFolderDialog = 102, kFolderCombo = 1002, kFolderLabel = 1003, kFolderBrowse = 1004, kFolderIcon = 1005;  // res/deneb.rc
// res/deneb.rc: the size in Save as's dialog (the box has the id above), its note, its options and its picture; and what
// lies over the box: the width, the button that links it to the height (the x between them), the height, and ( the % ).
constexpr int kSizeNote = 1006, kSizeFitLabel = 1007, kSizeFitCrop = 1008, kSizeFitStretch = 1009, kSizeFitInside = 1010,
              kSizePreview = 1011;
constexpr int kSizeW = 1066, kSizeLink = 1067, kSizeH = 1068, kSizeOpen = 1069, kSizePercent = 1070, kSizeClose = 1071;

// The slots of F7's, F8's and F9's dialog (made in FolderProc, not in res/deneb.rc): the list of the nine and the line
// under it. Save to's, made there as well: the size's box (the words and the options for another shape are Save as's
// ids), the colour preset's list, the colour edit's box, the format with its quality (the words, the lists and the note under them).
constexpr int kSlotList = 1012, kSlotNote = 1013;
constexpr int kFormatLabel = 1014, kFormat = 1015, kFormatQualityLabel = 1016, kFormatQuality = 1017, kFormatNote = 1018;
constexpr int kSaveToSizeLabel = 1019, kSaveToSize = 1020, kSaveToBakeLabel = 1021, kSaveToBake = 1022,
              kSaveToPresetLabel = 1060, kSaveToPreset = 1061;
// What enlarges an image from 150% up, in both (with upscaling installed only): the word, the box to tick for a network in
// place of the filter, the list of the two networks, and in Save as the note under them.
constexpr int kEnlargeLabel = 1062, kEnlarge = 1063, kEnlargeNote = 1064, kEnlargeUse = 1065;
const wchar_t* const kEnlargeUseText = L"Use upsc&ale (150 % and up)";  // (as in res/deneb.rc)

// The qualities offered: the presets, and the setting when it is another number.
std::vector<uint32_t> QualityChoices(uint32_t now)
{
    std::vector<uint32_t> q(std::begin(kQualities), std::end(kQualities));
    if (std::find(q.begin(), q.end(), now) == q.end()) {
        q.push_back(now);
        std::sort(q.rbegin(), q.rend());
    }
    return q;
}

// The quality list of a type: JPEG the presets; WebP and JPEG XL Lossless, then the presets; PNG, TIFF and JPH one item
// that says what they are, BMP one that says it is 8-bit, the box greyed (UpdateSave, ShowFormat). An item's data: its
// quality, 0 for lossless.
void FillQualities(HWND box, UINT type, const std::vector<uint32_t>& qualities, uint32_t quality, bool lossless)
{
    SendMessageW(box, CB_RESETCONTENT, 0, 0);
    auto add = [&](const std::wstring& text, uint32_t data, bool chosen) {
        const LRESULT at = SendMessageW(box, CB_ADDSTRING, 0, LPARAM(text.c_str()));
        SendMessageW(box, CB_SETITEMDATA, WPARAM(at), LPARAM(data));
        if (chosen) SendMessageW(box, CB_SETCURSEL, WPARAM(at), 0);
    };
    const bool either = type == kTypeWebp || type == kTypeJxl;  // lossless, or at a quality
    if (type != kTypeJpeg && !either) {
        add(type == kTypeBmp ? L"8-bit" : L"Lossless", 0, true);
        return;
    }
    lossless = lossless && either;
    if (either) add(L"Lossless", 0, lossless);
    for (uint32_t q : qualities) add(std::to_wstring(q) + (q == 90 ? L" (default)" : L""), q, !lossless && q == quality);
}

struct FolderAsk {
    bool move = true;
    std::wstring name, here;            // the file, and its folder (where Browse starts when the box is empty)
    std::vector<std::wstring> recent;   // the drop-down list, newest first
    std::wstring text;                  // in: the box's text; out: what was in it at OK
    HICON icons[2] = {};                // the dialog's own (move or copy) and the folder button's
    FolderSlots slots;                  // keys 1 to 9 (a change made in the dialog is saved at once)
    int slot = -1;                      // out: the slot the file went by (-1: the box)
    bool typed = false;                 // something was typed in the box: 1 to 9 are its text from then on
    // Save to: each file is saved to the folder as a new one, with what is chosen here done to it. The format they get
    // (kTypePng .., 0: as they are) with JPEG's, WebP's and JPEG XL's quality (lossless for the last two); the size as
    // Save as takes it (sizes: the drop-down list; size out: as typed, empty: none), fit for a width and a
    // height; bake: the colour edit kept in a file's XMP into its pixels, and out of its XMP; and a colour preset (Adjust >
    // Colour presets) in place of that edit, one of those there are (-1: none).
    bool save = false;
    bool laidOut = false;               // the dialog is laid out (LayOutAskDialog ran): RefitNote may move things
    UINT type = 0;
    uint32_t quality = 90;
    bool lossless = false;
    bool many = false;                  // more than one file
    const bool* gpuJph = nullptr;       // .jph files are encoded on an NVIDIA GPU, made ready as JPH is chosen (once this is true); so
                                        // is what the graphics card does of lossy JPEG XL
    HICON pins[2] = {};                 // a pinned slot's and one not pinned
    int pinPx = 16;                     // their size
    std::vector<std::wstring> sizes;
    std::wstring size;
    ResizeFit fit = ResizeFit::Crop;
    bool upscaler = false;              // upscaling is installed: what enlarges them from 150% up is asked
    EnlargeWith enlarge = EnlargeWith::Filter;
    bool bake = true;
    struct Preset {
        std::wstring name, what;  // what it has, in a few words
        bool look = false;        // a stretch, a colour map or the relief too, for gray images
    };
    std::vector<Preset> presets;
    int preset = -1;
};

// A glyph of Windows' icon font (Segoe Fluent Icons, else Segoe MDL2 Assets on Windows 10) as an icon of px pixels
// in one colour, its edges smooth (alpha). Null when neither font is there.
HICON GlyphIcon(wchar_t glyph, int px, COLORREF color)
{
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return nullptr;
    HFONT font = nullptr;
    for (const wchar_t* face : {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}) {
        font = CreateFontW(-px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                           ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
        wchar_t got[LF_FACESIZE] = {};
        const HGDIOBJ was = SelectObject(dc, font);
        GetTextFaceW(dc, LF_FACESIZE, got);
        SelectObject(dc, was);
        if (_wcsicmp(got, face) == 0) break;
        DeleteObject(font);
        font = nullptr;
    }
    HICON icon = nullptr;
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), px, -px, 1, 32, BI_RGB};
    void* bits = nullptr;
    HBITMAP image = font ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    HBITMAP mask = image ? CreateBitmap(px, px, 1, 1, nullptr) : nullptr;
    if (mask) {
        // White on black: the coverage of each pixel, which becomes the alpha of the colour.
        const HGDIOBJ oldBitmap = SelectObject(dc, image), oldFont = SelectObject(dc, font);
        std::fill_n(static_cast<uint32_t*>(bits), size_t(px) * size_t(px), 0u);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT r{0, 0, px, px};
        DrawTextW(dc, &glyph, 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        GdiFlush();
        const uint32_t rgb = (uint32_t(GetRValue(color)) << 16) | (uint32_t(GetGValue(color)) << 8) | GetBValue(color);
        uint32_t* p = static_cast<uint32_t*>(bits);
        for (size_t i = 0; i < size_t(px) * size_t(px); ++i) p[i] = ((p[i] >> 8) & 0xFF) << 24 | rgb;  // green: the coverage
        SelectObject(dc, oldFont);
        SelectObject(dc, oldBitmap);
        ICONINFO ii{TRUE, 0, 0, mask, image};
        icon = CreateIconIndirect(&ii);
    }
    if (mask) DeleteObject(mask);
    if (image) DeleteObject(image);
    if (font) DeleteObject(font);
    DeleteDC(dc);
    return icon;
}

// The box's field is taller than its edit, which sits in the middle of it: the theme paints the field round the
// edit in the dialog's gray. Once the box has painted itself, the strips above and below the edit become the edit's
// white, so the field looks as one.
LRESULT CALLBACK FolderBoxProc(HWND combo, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR)
{
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(combo, FolderBoxProc, id);
    const LRESULT result = DefSubclassProc(combo, msg, wp, lp);
    if (msg == WM_PAINT || msg == WM_PRINTCLIENT) {
        COMBOBOXINFO cbi{sizeof(cbi)};
        if (GetComboBoxInfo(combo, &cbi) && cbi.hwndItem) {
            RECT e{};
            GetWindowRect(cbi.hwndItem, &e);
            MapWindowPoints(nullptr, combo, reinterpret_cast<POINT*>(&e), 2);
            const RECT above{cbi.rcItem.left, cbi.rcItem.top, cbi.rcItem.right, e.top};
            const RECT below{cbi.rcItem.left, e.bottom, cbi.rcItem.right, cbi.rcItem.bottom};
            const HDC dc = msg == WM_PRINTCLIENT ? HDC(wp) : GetDC(combo);
            if (dc) {
                if (above.bottom > above.top) FillRect(dc, &above, GetSysColorBrush(COLOR_WINDOW));
                if (below.bottom > below.top) FillRect(dc, &below, GetSysColorBrush(COLOR_WINDOW));
                if (msg == WM_PAINT) ReleaseDC(combo, dc);
            }
        }
    }
    return result;
}

// How high a static's words are in its font at width, wrapped (0: none).
int TextHeight(HWND line, int width)
{
    std::wstring text(size_t(GetWindowTextLengthW(line)) + 1, L'\0');
    text.resize(size_t(GetWindowTextW(line, text.data(), int(text.size()))));
    RECT need{0, 0, width, 0};
    if (HDC dc = GetDC(line)) {
        const HGDIOBJ was = SelectObject(dc, HGDIOBJ(SendMessageW(line, WM_GETFONT, 0, 0)));
        DrawTextW(dc, text.c_str(), int(text.size()), &need, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(dc, was);
        ReleaseDC(line, dc);
    }
    return int(need.bottom);
}

// The Move to / Copy to / Save to dialog laid out in pixels: the icon (glyph) at the left; to its right the line saying what
// goes where and under it the box, the folder button and OK, all three as high as a button; under them the note,
// two lines, when there is one. No Cancel: Esc and the X do that. icons: the dialog's own and the folder button's, made here (DestroyIcon them after).
void LayOutAskDialog(HWND dlg, wchar_t glyph, HICON (&icons)[2])
{
    const HWND icon = GetDlgItem(dlg, kFolderIcon), label = GetDlgItem(dlg, kFolderLabel), combo = GetDlgItem(dlg, kFolderCombo);
    const HWND browse = GetDlgItem(dlg, kFolderBrowse), ok = GetDlgItem(dlg, IDOK), note = GetDlgItem(dlg, kSizeNote);
    RECT u{7, 7, 50, 14}, g{4, 4, 9, 9};  // margins, OK's width, a button's height; gaps, a line of text
    MapDialogRect(dlg, &u);
    MapDialogRect(dlg, &g);
    const int mx = u.left, my = u.top, okW = u.right, gapX = g.left, gapY = g.top, lineH = g.bottom;
    const int dpi = int(GetDpiForWindow(dlg));
    const int iconPx = MulDiv(32, dpi, 96);
    RECT client{};
    GetClientRect(dlg, &client);
    const int w = client.right;
    // The box goes in its place first (moving a combo box sets its field's height back from its font); then its field
    // grows until the box is a button high, and the buttons take the height it came to.
    const int want = u.bottom;
    const int x0 = mx + iconPx + 2 * gapX, rowY = my + lineH + gapY;
    const int okX = w - mx - okW, browseX = browse ? okX - gapX - want : okX;
    RECT dropped{};
    SendMessageW(combo, CB_GETDROPPEDCONTROLRECT, 0, LPARAM(&dropped));
    SetWindowPos(combo, nullptr, x0, rowY, browseX - gapX - x0, dropped.bottom - dropped.top, SWP_NOZORDER | SWP_NOACTIVATE);
    RECT r{};
    GetWindowRect(combo, &r);
    const LRESULT field = SendMessageW(combo, CB_GETITEMHEIGHT, WPARAM(-1), 0);
    if (field > 0) SendMessageW(combo, CB_SETITEMHEIGHT, WPARAM(-1), LPARAM(field + (want - (r.bottom - r.top))));
    GetWindowRect(combo, &r);
    const int h = r.bottom - r.top, bottom = rowY + h;
    // The edit in the box stays at the top of the taller field (an edit draws its line at its top): it goes to the
    // middle, one line high.
    COMBOBOXINFO cbi{sizeof(cbi)};
    if (GetComboBoxInfo(combo, &cbi) && cbi.hwndItem) {
        TEXTMETRICW tm{};
        if (HDC dc = GetDC(cbi.hwndItem)) {
            const HGDIOBJ was = SelectObject(dc, HGDIOBJ(SendMessageW(cbi.hwndItem, WM_GETFONT, 0, 0)));
            GetTextMetricsW(dc, &tm);
            SelectObject(dc, was);
            ReleaseDC(cbi.hwndItem, dc);
        }
        const int line = int(tm.tmHeight), field = int(cbi.rcItem.bottom - cbi.rcItem.top);
        if (line > 0 && line < field) {
            SetWindowPos(cbi.hwndItem, nullptr, cbi.rcItem.left, cbi.rcItem.top + (field - line) / 2, cbi.rcItem.right - cbi.rcItem.left, line,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            SetWindowSubclass(combo, FolderBoxProc, 1, 0);
        }
    }
    SetWindowPos(label, nullptr, x0, my, w - mx - x0, lineH, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(ok, nullptr, okX, rowY, okW, h, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(icon, nullptr, mx, my + (bottom - my - iconPx) / 2, iconPx, iconPx, SWP_NOZORDER | SWP_NOACTIVATE);
    // Blue, as Windows marks what a dialog is about.
    icons[0] = GlyphIcon(glyph, iconPx, GetSysColor(COLOR_HOTLIGHT));
    if (icons[0]) SendMessageW(icon, STM_SETICON, WPARAM(icons[0]), 0);
    int end = bottom;  // the lowest control
    if (browse) {
        SetWindowPos(browse, nullptr, browseX, rowY, h, h, SWP_NOZORDER | SWP_NOACTIVATE);  // square
        icons[1] = GlyphIcon(L'\uED25', MulDiv(h, 9, 16), GetSysColor(COLOR_BTNTEXT));  // an open folder
        if (icons[1]) {
            SendMessageW(browse, BM_SETIMAGE, IMAGE_ICON, LPARAM(icons[1]));
        } else {  // no icon font: the word, in a button wide enough for it
            SetWindowLongPtrW(browse, GWL_STYLE, GetWindowLongPtrW(browse, GWL_STYLE) & ~LONG_PTR(BS_ICON));
            SetWindowTextW(browse, L"&Browse \u2026");
        }
        // The button's name (for Alt+B and screen readers) is "Browse"; the pointer over it says so too.
        if (HWND tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP, 0, 0, 0, 0, dlg, nullptr,
                                       GetModuleHandleW(nullptr), nullptr)) {
            TTTOOLINFOW ti{sizeof(ti)};
            ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            ti.hwnd = dlg;
            ti.uId = UINT_PTR(browse);
            ti.lpszText = const_cast<wchar_t*>(L"Choose a folder (Alt+B)");
            SendMessageW(tip, TTM_ADDTOOLW, 0, LPARAM(&ti));
        }
    }
    if (note) {
        SetWindowPos(note, nullptr, x0, end + gapY, w - mx - x0, 2 * lineH, SWP_NOZORDER | SWP_NOACTIVATE);
        end += gapY + 2 * lineH;
    }
    // Save to's, under the box, a row at a time, each with its word before it (a wide one: "If the ratio differs:"):
    // the size's box, how an image of another shape meets a width and a height, the colour preset, the colour edit's
    // place, and the format with its quality, the two lists in one row; under them the note, as many lines as its words take.
    if (const HWND format = GetDlgItem(dlg, kFormat)) {
        RECT sb{70, 56, 42, 50}, sc{10, 90, 0, 0}, sd{82, 60, 34, 0};  // the word's width, its three options', their height; the size box's width; the two lists', the quality's word's
        MapDialogRect(dlg, &sb);
        MapDialogRect(dlg, &sc);
        MapDialogRect(dlg, &sd);
        const int wordW = sb.left, cx = x0 + wordW;  // cx: where a row's controls begin
        const auto word = [&](int id, int at, int high) { SetWindowPos(GetDlgItem(dlg, id), nullptr, x0, at + (high - lineH) / 2, wordW, lineH, SWP_NOZORDER | SWP_NOACTIVATE); };
        int y = end + 2 * gapY;
        const HWND size = GetDlgItem(dlg, kSaveToSize);
        SetWindowPos(size, nullptr, cx, y, sc.top, 12 * h, SWP_NOZORDER | SWP_NOACTIVATE);  // (12 sizes in its list)
        GetWindowRect(size, &r);
        const int boxH = int(r.bottom - r.top);
        word(kSaveToSizeLabel, y, boxH);
        end = y + boxH;
        y = end + gapY;
        word(kSizeFitLabel, y, sc.left);
        int rx = cx;
        for (const int id : {kSizeFitCrop, kSizeFitStretch, kSizeFitInside}) {  // greyed until a width and a height is typed (ShowFormat)
            const int wide = id == kSizeFitCrop ? sb.top : id == kSizeFitStretch ? sb.right : sb.bottom;
            SetWindowPos(GetDlgItem(dlg, id), nullptr, rx, y, wide, sc.left, SWP_NOZORDER | SWP_NOACTIVATE);
            rx += wide;
        }
        end = y + sc.left;
        if (const HWND enlarge = GetDlgItem(dlg, kEnlarge)) {
            y = end + gapY;
            const int useW = sb.top + sb.right + sb.bottom;  // as far as the three options above
            SetWindowPos(enlarge, nullptr, cx + useW, y, w - mx - cx - useW, 12 * h, SWP_NOZORDER | SWP_NOACTIVATE);
            GetWindowRect(enlarge, &r);
            const int high = int(r.bottom - r.top);
            SetWindowPos(GetDlgItem(dlg, kEnlargeUse), nullptr, cx, y + (high - sc.left) / 2, useW, sc.left, SWP_NOZORDER | SWP_NOACTIVATE);
            word(kEnlargeLabel, y, high);
            end = y + high;
        }
        y = end + 2 * gapY;
        const HWND preset = GetDlgItem(dlg, kSaveToPreset);  // as wide as the row: names are long
        SetWindowPos(preset, nullptr, cx, y, w - mx - cx, 12 * h, SWP_NOZORDER | SWP_NOACTIVATE);
        GetWindowRect(preset, &r);
        word(kSaveToPresetLabel, y, int(r.bottom - r.top));
        end = y + int(r.bottom - r.top);
        y = end + 2 * gapY;
        word(kSaveToBakeLabel, y, sc.left);
        SetWindowPos(GetDlgItem(dlg, kSaveToBake), nullptr, cx, y, w - mx - cx, sc.left, SWP_NOZORDER | SWP_NOACTIVATE);
        end = y + sc.left;
        y = end + 2 * gapY;
        int x = x0;
        const auto put = [&](int id, int width, bool list) {
            const HWND c = GetDlgItem(dlg, id);
            SetWindowPos(c, nullptr, x, y, width, list ? 12 * h : lineH, SWP_NOZORDER | SWP_NOACTIVATE);
            x += width;
        };
        put(kFormatLabel, wordW, false);
        put(kFormat, sd.left, true);
        x += 3 * gapX;
        put(kFormatQualityLabel, sd.bottom, false);
        put(kFormatQuality, sd.top, true);
        GetWindowRect(format, &r);
        const int high = r.bottom - r.top;
        for (const int id : {kFormatLabel, kFormatQualityLabel}) {  // the words to the middle of the lists
            const HWND c = GetDlgItem(dlg, id);
            RECT t{};
            GetWindowRect(c, &t);
            MapWindowPoints(nullptr, dlg, reinterpret_cast<POINT*>(&t), 2);
            SetWindowPos(c, nullptr, t.left, y + (high - lineH) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        const int noteH = std::max(TextHeight(GetDlgItem(dlg, kFormatNote), w - mx - x0), lineH);
        SetWindowPos(GetDlgItem(dlg, kFormatNote), nullptr, x0, y + high + gapY, w - mx - x0, noteH, SWP_NOZORDER | SWP_NOACTIVATE);
        end = y + high + gapY + noteH;
    }
    // Move to's slots: under the box, as wide as the row, all nine rows seen (its frame measured once it is placed);
    // their line under them.
    if (const HWND slots = GetDlgItem(dlg, kSlotList)) {
        const int y = end + 2 * gapY, width = w - mx - x0;
        SetWindowPos(slots, nullptr, x0, y, width, 10 * h, SWP_NOZORDER | SWP_NOACTIVATE);
        RECT row{}, outer{}, inner{};
        ListView_GetItemRect(slots, 0, &row, LVIR_BOUNDS);
        GetWindowRect(slots, &outer);
        GetClientRect(slots, &inner);
        const int listH = (outer.bottom - outer.top) - inner.bottom + kSlotCount * (row.bottom - row.top);
        SetWindowPos(slots, nullptr, 0, 0, width, listH, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        end = y + listH;
        if (const HWND line = GetDlgItem(dlg, kSlotNote)) {
            const int lineHeight = std::max(TextHeight(line, width), lineH);  // as many lines as its words take at that width
            SetWindowPos(line, nullptr, x0, end + gapY, width, lineHeight, SWP_NOZORDER | SWP_NOACTIVATE);
            end += gapY + lineHeight;
        }
    }
    // The window fits round it: as wide as it was, as high as the controls and the margins.
    RECT win{};
    GetWindowRect(dlg, &win);
    SetWindowPos(dlg, nullptr, 0, 0, win.right - win.left, (win.bottom - win.top) - client.bottom + end + my,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    reinterpret_cast<FolderAsk*>(GetWindowLongPtrW(dlg, DWLP_USER))->laidOut = true;
}

std::wstring ComboText(HWND combo)
{
    std::wstring text(size_t(GetWindowTextLengthW(combo)) + 1, L'\0');
    text.resize(size_t(GetWindowTextW(combo, text.data(), int(text.size()))));
    return text;
}

bool IsFolder(const std::wstring& path)
{
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// Windows' own folder picker, starting at start (else at here). Empty: cancelled.
std::wstring PickFolder(HWND owner, const wchar_t* title, std::wstring start, const std::wstring& here)
{
    IFileOpenDialog* pick = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pick)))) return {};
    DWORD opts = 0;
    pick->GetOptions(&opts);
    pick->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    pick->SetTitle(title);
    if (!IsFolder(start)) start = here;
    IShellItem* at = nullptr;
    if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&at)))) {
        pick->SetFolder(at);
        at->Release();
    }
    std::wstring folder;
    if (SUCCEEDED(pick->Show(owner))) {
        IShellItem* got = nullptr;
        if (SUCCEEDED(pick->GetResult(&got))) {
            wchar_t* p = nullptr;
            if (SUCCEEDED(got->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                folder = p;
                CoTaskMemFree(p);
            }
            got->Release();
        }
    }
    pick->Release();
    return folder;
}

// Browse: Windows' own folder picker, starting at the folder in the box (else the file's own).
void BrowseFolder(HWND dlg, FolderAsk& ask)
{
    const HWND combo = GetDlgItem(dlg, kFolderCombo);
    const std::wstring folder = PickFolder(dlg, ask.save ? L"Save to" : ask.move ? L"Move to" : L"Copy to", ComboText(combo), ask.here);
    if (folder.empty()) return;
    SetWindowTextW(combo, folder.c_str());
    SetFocus(GetDlgItem(dlg, IDOK));
}

std::wstring ResolveFolder(std::wstring text, const std::wstring& here);

// The slots in their list: the key, the folder (its middle cut out to fit: the drive and the last folder are seen;
// whole in the row's tip), the pin drawn after (DrawSlot). The folder's column takes the width the other two leave.
void ShowSlots(HWND dlg, const FolderAsk& ask)
{
    const HWND list = GetDlgItem(dlg, kSlotList);
    if (!list) return;
    RECT client{};
    GetClientRect(list, &client);
    const int width = std::max(40, int(client.right) - ListView_GetColumnWidth(list, 0) - ListView_GetColumnWidth(list, 2));
    ListView_SetColumnWidth(list, 1, width);
    const HDC dc = CreateCompatibleDC(nullptr);
    const HGDIOBJ old = SelectObject(dc, HGDIOBJ(SendMessageW(list, WM_GETFONT, 0, 0)));
    const int room = width - MulDiv(14, int(GetDpiForWindow(list)), 96);  // the cell's margins
    for (int i = 0; i < kSlotCount; ++i) {
        const std::wstring& folder = ask.slots.folder[i];
        std::wstring text = folder.empty() ? std::wstring(L"(empty)") : folder;
        if (!folder.empty()) {
            text.resize(folder.size() + 8, L'\0');  // DT_MODIFYSTRING writes the ellipsis into the string
            RECT r{0, 0, room, 100};
            DrawTextW(dc, text.data(), int(folder.size()), &r, DT_PATH_ELLIPSIS | DT_MODIFYSTRING | DT_SINGLELINE | DT_NOPREFIX);
            text.resize(wcslen(text.c_str()));
        }
        ListView_SetItemText(list, i, 1, text.data());
    }
    SelectObject(dc, old);
    DeleteDC(dc);
    InvalidateRect(list, nullptr, FALSE);
}

void SelectSlot(HWND dlg, int i)
{
    const HWND list = GetDlgItem(dlg, kSlotList);
    if (!list || i < 0 || i >= kSlotCount) return;
    ListView_SetItemState(list, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(list, i, FALSE);
}

// A change of the slots: made to them as Deneb.ini has them now (another window may have changed them), saved at
// once (a pin stays even when the dialog is cancelled), and shown; slot i selected.
template <class Change>
void ChangeSlots(HWND dlg, FolderAsk& ask, int i, Change change)
{
    FolderSlots slots = LoadFolderSlots();
    change(slots);
    SaveFolderSlots(slots);
    ask.slots = slots;
    ShowSlots(dlg, ask);
    SelectSlot(dlg, i);
}

ResizeFit CheckedFit(HWND dlg);  // the option chosen for another ratio (below, with Save as's dialog)
void FillEnlarge(HWND dlg, EnlargeWith now);
EnlargeWith ChosenEnlarge(HWND dlg);

// Save to: the size in its box as the job takes it (nothing typed: none, empty). false: not a size (the note under
// the format says why, as it does while typing); the box has the focus, and the dialog stays.
bool SaveSizeChosen(HWND dlg, FolderAsk& ask)
{
    BatchSize probe;
    std::wstring norm, why;
    ask.size.clear();
    if (BatchSizeOf(ComboText(GetDlgItem(dlg, kSaveToSize)), 3000, 2000, CheckedFit(dlg), probe, norm, why)) ask.size = norm;
    else if (!why.empty()) {
        SetFocus(GetDlgItem(dlg, kSaveToSize));
        MessageBeep(MB_ICONWARNING);
        return false;
    }
    return true;
}

// Key i+1, or its slot double-clicked: the file goes to that slot's folder (made again when it is gone, as one
// typed). An empty slot only beeps.
void SendBySlot(HWND dlg, FolderAsk& ask, int i)
{
    if (i < 0 || i >= kSlotCount) return;
    if (ask.slots.folder[i].empty()) {
        MessageBeep(MB_ICONWARNING);
        SelectSlot(dlg, i);
        return;
    }
    if (ask.save && !SaveSizeChosen(dlg, ask)) return;
    ask.slot = i;
    ask.text = ask.slots.folder[i];
    EndDialog(dlg, IDOK);
}

// Ctrl+1 to 9: the folder in the box into that slot, pinned (out of the slot it was in, if any).
void BoxIntoSlot(HWND dlg, FolderAsk& ask, int i)
{
    const std::wstring folder = ResolveFolder(ComboText(GetDlgItem(dlg, kFolderCombo)), ask.here);
    const DWORD attr = folder.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(folder.c_str());
    if (folder.empty() || (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY))) {
        MessageBeep(MB_ICONWARNING);  // nothing there, or a file
        return;
    }
    ChangeSlots(dlg, ask, i, [&](FolderSlots& s) { PutInSlot(s, i, folder, true); });
}

void ChooseForSlot(HWND dlg, FolderAsk& ask, int i)
{
    const std::wstring title = L"The folder of key " + std::to_wstring(i + 1);
    const std::wstring start = ask.slots.folder[i].empty() ? ComboText(GetDlgItem(dlg, kFolderCombo)) : ask.slots.folder[i];
    const std::wstring folder = PickFolder(dlg, title.c_str(), start, ask.here);
    if (!folder.empty()) ChangeSlots(dlg, ask, i, [&](FolderSlots& s) { PutInSlot(s, i, folder, true); });
}

void TogglePin(HWND dlg, FolderAsk& ask, int i)
{
    ChangeSlots(dlg, ask, i, [&](FolderSlots& s) { s.pinned[i] = !s.pinned[i] && !s.folder[i].empty(); });
}

void EmptySlot(HWND dlg, FolderAsk& ask, int i)
{
    ChangeSlots(dlg, ask, i, [&](FolderSlots& s) { PutInSlot(s, i, L"", false); });
}

// A slot's menu (right-click, the menu key, Shift+F10) at `at` (screen).
void SlotMenu(HWND dlg, FolderAsk& ask, int i, POINT at)
{
    enum : UINT { kSend = 1, kPin, kBox, kChoose, kEmpty };
    const bool has = !ask.slots.folder[i].empty();
    const std::wstring key = std::to_wstring(i + 1);
    const HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING | (has ? 0 : MF_GRAYED), kSend,
                ((ask.save ? L"&Save there\t" : ask.move ? L"&Move there\t" : L"&Copy there\t") + key).c_str());
    AppendMenuW(menu, MF_STRING | (has ? 0 : MF_GRAYED) | (ask.slots.pinned[i] ? MF_CHECKED : 0), kPin, L"&Pinned\tSpace");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kBox, (L"Put the folder in the &box here\tCtrl+" + key).c_str());
    AppendMenuW(menu, MF_STRING, kChoose, L"C&hoose a folder ...");
    AppendMenuW(menu, MF_STRING | (has ? 0 : MF_GRAYED), kEmpty, L"&Empty the slot\tDelete");
    if (has) SetMenuDefaultItem(menu, kSend, FALSE);
    const UINT got = UINT(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, dlg, nullptr));
    DestroyMenu(menu);
    if (got == kSend) SendBySlot(dlg, ask, i);
    else if (got == kPin) TogglePin(dlg, ask, i);
    else if (got == kBox) BoxIntoSlot(dlg, ask, i);
    else if (got == kChoose) ChooseForSlot(dlg, ask, i);
    else if (got == kEmpty) EmptySlot(dlg, ask, i);
}

// The pin of a slot with a folder, in the last column: blue when pinned, gray when not (a click there toggles it).
// An empty slot's row is gray.
LRESULT DrawSlot(NMLVCUSTOMDRAW& cd, const FolderAsk& ask)
{
    const int i = int(cd.nmcd.dwItemSpec);
    const bool has = i >= 0 && i < kSlotCount && !ask.slots.folder[i].empty();
    switch (cd.nmcd.dwDrawStage) {
    case CDDS_PREPAINT:
        return CDRF_NOTIFYITEMDRAW;
    case CDDS_ITEMPREPAINT:
        if (!has) {
            cd.clrText = GetSysColor(COLOR_GRAYTEXT);
            return CDRF_NEWFONT;
        }
        return CDRF_NOTIFYPOSTPAINT;
    case CDDS_ITEMPOSTPAINT: {
        const HICON icon = has ? ask.pins[ask.slots.pinned[i] ? 0 : 1] : nullptr;
        RECT r{};
        if (icon && ListView_GetSubItemRect(cd.nmcd.hdr.hwndFrom, i, 2, LVIR_BOUNDS, &r))
            DrawIconEx(cd.nmcd.hdc, r.left + (r.right - r.left - ask.pinPx) / 2, r.top + (r.bottom - r.top - ask.pinPx) / 2, icon,
                       ask.pinPx, ask.pinPx, 0, nullptr, DI_NORMAL);
        return CDRF_DODEFAULT;
    }
    }
    return CDRF_DODEFAULT;
}

// The keys of the slots, in the box, the list and the buttons of Move to's dialog: 1 to 9 send the file to that
// slot's folder (in the box only until something is typed there: from then on they are its text), Ctrl+1 to 9 put
// the folder in the box into that slot. The list takes no other letters (it has no search by typing). id: kSlotKeysBox
// for the box's edit, kSlotKeysFormat for the format's list (a letter picks one there), kSlotKeysPlain for Save to's
// options (a digit sends, as everywhere; the other keys are theirs: Space marks the box).
constexpr UINT_PTR kSlotKeysBox = 1, kSlotKeysOther = 2, kSlotKeysFormat = 3, kSlotKeysPlain = 4;
LRESULT CALLBACK SlotKeysProc(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data)
{
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(w, SlotKeysProc, id);
    const HWND dlg = HWND(data);
    FolderAsk* ask = reinterpret_cast<FolderAsk*>(GetWindowLongPtrW(dlg, DWLP_USER));
    const bool box = id == kSlotKeysBox;
    if (!ask) return DefSubclassProc(w, msg, wp, lp);
    const auto digit = [](WPARAM c) { return c >= L'1' && c <= L'9'; };
    switch (msg) {
    case WM_GETDLGCODE:  // a button takes a digit for a mnemonic: it is to come here instead
        if (lp && reinterpret_cast<const MSG*>(lp)->message == WM_CHAR && digit(reinterpret_cast<const MSG*>(lp)->wParam))
            return DefSubclassProc(w, msg, wp, lp) | DLGC_WANTCHARS;
        break;
    case WM_KEYDOWN:
        if (GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0 && (digit(wp) || (wp >= VK_NUMPAD1 && wp <= VK_NUMPAD9))) {
            BoxIntoSlot(dlg, *ask, digit(wp) ? int(wp - L'1') : int(wp - VK_NUMPAD1));
            MSG m;
            while (PeekMessageW(&m, w, WM_CHAR, WM_CHAR, PM_REMOVE)) {}  // the control character Ctrl+digit may make
            return 0;
        }
        if (box && wp == VK_DELETE) ask->typed = true;
        break;
    case WM_CHAR:
        if (digit(wp) && (!box || !ask->typed)) {
            SendBySlot(dlg, *ask, int(wp - L'1'));
            return 0;
        }
        if (id == kSlotKeysOther) return 0;
        if (box && (wp >= 0x20 || wp == 0x08 || wp == 0x16 || wp == 0x18 || wp == 0x1A)) ask->typed = true;  // a letter, Backspace, Ctrl+V, X, Z
        break;
    case WM_PASTE:
    case WM_CUT:
    case WM_CLEAR:
    case WM_UNDO:
        if (box) ask->typed = true;
        break;
    }
    return DefSubclassProc(w, msg, wp, lp);
}

// Save to's note (its words change with what is chosen) as high as its words: the slots under it and the dialog go
// with it, the dialog staying over the middle of the window.
void RefitNote(HWND dlg)
{
    const FolderAsk& ask = *reinterpret_cast<const FolderAsk*>(GetWindowLongPtrW(dlg, DWLP_USER));
    const HWND note = GetDlgItem(dlg, kFormatNote);
    if (!ask.laidOut || !note) return;
    RECT r{};
    GetWindowRect(note, &r);
    MapWindowPoints(nullptr, dlg, reinterpret_cast<POINT*>(&r), 2);
    RECT u{0, 0, 0, 9};  // a line of text
    MapDialogRect(dlg, &u);
    const int want = std::max(TextHeight(note, int(r.right - r.left)), int(u.bottom)), delta = want - int(r.bottom - r.top);
    if (!delta) return;
    SetWindowPos(note, nullptr, 0, 0, r.right - r.left, want, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    for (const int id : {kSlotList, kSlotNote}) {
        if (const HWND c = GetDlgItem(dlg, id)) {
            RECT t{};
            GetWindowRect(c, &t);
            MapWindowPoints(nullptr, dlg, reinterpret_cast<POINT*>(&t), 2);
            SetWindowPos(c, nullptr, t.left, t.top + delta, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    RECT win{}, owner{};
    GetWindowRect(dlg, &win);
    GetWindowRect(GetWindow(dlg, GW_OWNER), &owner);
    const int high = win.bottom - win.top + delta;
    SetWindowPos(dlg, nullptr, win.left, (owner.top + owner.bottom - high) / 2, win.right - win.left, high, SWP_NOZORDER | SWP_NOACTIVATE);
}

// What the format chosen means for the files, in the note under it; the quality's list is of that format. Save to's
// note says the size and the colour edit too, a line each, and its three options are for a width and a height typed.
void ShowFormat(HWND dlg, const FolderAsk& ask)
{
    const HWND box = GetDlgItem(dlg, kFormatQuality);
    const bool lossy = ask.type == kTypeJpeg || ask.type == kTypeWebp || ask.type == kTypeJxl;  // encoded at a quality
    FillQualities(box, ask.type, QualityChoices(ask.quality), ask.quality, ask.lossless);
    if (!ask.type) SendMessageW(box, CB_RESETCONTENT, 0, 0);
    EnableWindow(box, lossy);
    EnableWindow(GetDlgItem(dlg, kFormatQualityLabel), lossy);
    std::wstring text;
    if (!ask.type) {
        text = ask.many ? L"The files as they are." : L"The file as it is.";
    } else {
        text = (ask.many ? L"Converted: each is written as a new " : L"Converted: it is written as a new ") + std::wstring(kTypeNames[ask.type]) +
               (ask.type == kTypeBmp ? L" file, 8-bit, without its ICC profile, EXIF or XMP." : L" file, with its EXIF, ICC profile and XMP.");
        if (ask.type == kTypeJxl) text += L" Float images are left alone.";
        else if (lossy) text += L" HDR and float images are left alone.";
    }
    BatchSize size;
    std::wstring norm, why;
    const bool sized = BatchSizeOf(ComboText(GetDlgItem(dlg, kSaveToSize)), 3000, 2000, CheckedFit(dlg), size, norm, why);
    for (const int id : {kSizeFitLabel, kSizeFitCrop, kSizeFitStretch, kSizeFitInside}) EnableWindow(GetDlgItem(dlg, id), sized && size.box);
    for (const int id : {kEnlargeLabel, kEnlargeUse}) EnableWindow(GetDlgItem(dlg, id), sized);  // (none without upscaling)
    EnableWindow(GetDlgItem(dlg, kEnlarge), sized && ask.enlarge != EnlargeWith::Filter);
    if (!ask.type && (ask.bake || sized || ask.preset >= 0))  // not copied as they are: written again, in the type each has
        text += std::wstring(ask.many ? L" Those with something to do are written again in their own type" : L" With something to do, it is written again in its own type") +
                L" (lossy ones at quality " + std::to_wstring(ask.quality) + L"), one of a type Deneb cannot write as a PNG.";
    if (sized) {
        const ResizeFit fit = CheckedFit(dlg);
        if (!size.box && norm.back() == L'%') text += L"\nResized to " + norm;
        else if (!size.box && norm.back() == L',') text += L"\nResized to " + norm.substr(0, norm.size() - 1) + L" px wide";
        else if (!size.box && norm.front() == L',') text += L"\nResized to " + norm.substr(1) + L" px high";
        else if (!size.box) text += L"\nResized to " + norm + L" px on the long side";
        else {
            const size_t comma = norm.find(L',');
            const std::wstring px = comma == std::wstring::npos ? norm : norm.substr(0, comma) + L" \u00D7 " + norm.substr(comma + 1);
            text += L"\nResized to " + (fit == ResizeFit::Inside ? std::wstring(L"fit inside ") : std::wstring()) + px + L" px";
            if (fit == ResizeFit::Crop) text += L", an image of another shape cut to fill it (the middle part kept)";
            else if (fit == ResizeFit::Stretch) text += L", an image of another shape stretched to it";
        }
        if (ask.upscaler && ask.enlarge != EnlargeWith::Filter)
            text += std::wstring(L"\nFrom 150 % up AI upscaling (") + (ask.enlarge == EnlargeWith::Detailed ? L"Detailed" : L"Fast") +
                    L") enlarges an 8-bit RGB or gray image without transparency; the filter any other, and DICOM and FITS";
    } else if (!why.empty()) {
        text += L"\n" + why;
    }
    if (ask.preset >= 0) {
        const FolderAsk::Preset& p = ask.presets[size_t(ask.preset)];
        text += L"\nThe colour preset \u201C" + p.name + L"\u201D (" + p.what + (ask.bake ? L") goes into the pixels" : L") goes into the XMP of the new file") +
                L", in place of a file's own colour edit.";
        if (p.look)
            text += ask.bake ? L" Its stretch and colour map are for gray images." : L" Its stretch and colour map are left out: they go into the pixels alone.";
    } else if (ask.bake) text += L"\nA file's colour edit, its XMP's or one made here with the list closed, goes into its pixels, and out of its XMP.";
    text += L"\nThe originals stay.";
    SetDlgItemTextW(dlg, kFormatNote, text.c_str());
    RefitNote(dlg);
}

// A control of the dialog's, in its font (made at the origin: LayOutAskDialog places it).
HWND MakeAskControl(HWND dlg, const wchar_t* cls, const wchar_t* text, DWORD style, int id)
{
    const HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 200, dlg, HMENU(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, SendMessageW(dlg, WM_GETFONT, 0, 0), FALSE);
    return c;
}

// Save to's, made under the folder's box, above the format: the size's box (the sizes used before in its list; empty:
// as it is), under it what to do when the ratio differs (Save as's three, for a width and a height), the colour
// presets' list, and the colour edit's box. The format's and the slots' come after (MakeFormats, MakeSlots).
void MakeSaveOptions(HWND dlg, FolderAsk& ask)
{
    MakeAskControl(dlg, L"STATIC", L"Si&ze:", 0, kSaveToSizeLabel);
    const HWND size = MakeAskControl(dlg, L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL, kSaveToSize);
    for (const std::wstring& s : ask.sizes) SendMessageW(size, CB_ADDSTRING, 0, LPARAM(s.c_str()));
    MakeAskControl(dlg, L"STATIC", L"If the ratio &differs:", 0, kSizeFitLabel);
    const DWORD option = WS_TABSTOP | BS_AUTORADIOBUTTON;
    MakeAskControl(dlg, L"BUTTON", L"&Crop to fill", option | WS_GROUP, kSizeFitCrop);
    MakeAskControl(dlg, L"BUTTON", L"S&tretch", option, kSizeFitStretch);
    MakeAskControl(dlg, L"BUTTON", L"&Fit inside", option, kSizeFitInside);
    CheckRadioButton(dlg, kSizeFitCrop, kSizeFitInside, kSizeFitCrop + int(ask.fit));
    if (ask.upscaler) {
        MakeAskControl(dlg, L"STATIC", L"Enlarging:", WS_GROUP, kEnlargeLabel);
        const HWND use = MakeAskControl(dlg, L"BUTTON", kEnlargeUseText, WS_TABSTOP | BS_AUTOCHECKBOX, kEnlargeUse);
        const HWND enlarge = MakeAskControl(dlg, L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kEnlarge);
        FillEnlarge(dlg, ask.enlarge);
        SetWindowSubclass(use, SlotKeysProc, kSlotKeysPlain, DWORD_PTR(dlg));
        SetWindowSubclass(enlarge, SlotKeysProc, kSlotKeysFormat, DWORD_PTR(dlg));
    }
    MakeAskControl(dlg, L"STATIC", L"Colour p&reset:", WS_GROUP, kSaveToPresetLabel);
    const HWND preset = MakeAskControl(dlg, L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kSaveToPreset);
    SendMessageW(preset, CB_ADDSTRING, 0, LPARAM(ask.presets.empty() ? L"None saved yet (Adjust > Colour presets)" : L"None: each file's own colours"));
    for (const FolderAsk::Preset& p : ask.presets) SendMessageW(preset, CB_ADDSTRING, 0, LPARAM(p.name.c_str()));
    SendMessageW(preset, CB_SETCURSEL, WPARAM(ask.preset + 1), 0);
    EnableWindow(preset, !ask.presets.empty());
    SetWindowSubclass(preset, SlotKeysProc, kSlotKeysFormat, DWORD_PTR(dlg));
    MakeAskControl(dlg, L"STATIC", L"Colour &edit:", 0, kSaveToBakeLabel);
    const HWND bake = MakeAskControl(dlg, L"BUTTON", L"&Put into the pixels, and out of the XMP", WS_TABSTOP | BS_AUTOCHECKBOX, kSaveToBake);
    CheckDlgButton(dlg, kSaveToBake, ask.bake ? BST_CHECKED : BST_UNCHECKED);
    // A digit pressed there sends to a slot, as everywhere in the dialog; the other keys stay the boxes' own.
    for (const HWND c : {GetDlgItem(dlg, kSizeFitCrop), GetDlgItem(dlg, kSizeFitStretch), GetDlgItem(dlg, kSizeFitInside), bake})
        SetWindowSubclass(c, SlotKeysProc, kSlotKeysPlain, DWORD_PTR(dlg));
}

// Save to's format with its quality, made under the colour edit's box, and the note under them (ShowFormat's).
void MakeFormats(HWND dlg, const FolderAsk& ask)
{
    MakeAskControl(dlg, L"STATIC", L"F&ormat:", 0, kFormatLabel);
    const HWND format = MakeAskControl(dlg, L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kFormat);
    MakeAskControl(dlg, L"STATIC", L"&Quality:", 0, kFormatQualityLabel);
    MakeAskControl(dlg, L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, kFormatQuality);
    MakeAskControl(dlg, L"STATIC", L"", SS_NOPREFIX, kFormatNote);
    for (const UINT t : {0u, UINT(kTypeJpeg), UINT(kTypePng), UINT(kTypeTiff), UINT(kTypeJph), UINT(kTypeWebp), UINT(kTypeJxl), UINT(kTypeBmp)}) {
        const LRESULT at = SendMessageW(format, CB_ADDSTRING, 0, LPARAM(t ? kTypeNames[t] : L"As it is"));
        SendMessageW(format, CB_SETITEMDATA, WPARAM(at), LPARAM(t));
        if (t == ask.type) SendMessageW(format, CB_SETCURSEL, WPARAM(at), 0);
    }
    SetWindowSubclass(format, SlotKeysProc, kSlotKeysFormat, DWORD_PTR(dlg));
    ShowFormat(dlg, ask);
}

// Move to's slots, made under the box: the list (no header; a key, the folder, the pin), its line, and the keys.
void MakeSlots(HWND dlg, FolderAsk& ask)
{
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&icc);
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    const LPARAM font = LPARAM(SendMessageW(dlg, WM_GETFONT, 0, 0));
    const HWND list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"Folder slots",
                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_NOCOLUMNHEADER, 0, 0, 0, 0, dlg,
                                      HMENU(INT_PTR(kSlotList)), inst, nullptr);
    if (!list) return;
    SendMessageW(list, WM_SETFONT, WPARAM(font), FALSE);
    // The light selection and the hover of Explorer's lists (uxtheme is loaded already: the dialog is themed).
    using SetThemeFn = HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR);
    if (const HMODULE ux = GetModuleHandleW(L"uxtheme.dll"))
        if (const auto setTheme = reinterpret_cast<SetThemeFn>(GetProcAddress(ux, "SetWindowTheme"))) setTheme(list, L"Explorer", nullptr);
    ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP);
    const int dpi = int(GetDpiForWindow(dlg));
    const int rowPx = MulDiv(22, dpi, 96);
    // An image list of one pixel's width only makes the rows that high.
    if (HIMAGELIST rows = ImageList_Create(1, rowPx, ILC_COLOR32, 1, 0)) ListView_SetImageList(list, rows, LVSIL_SMALL);
    LVCOLUMNW c{LVCF_WIDTH};
    c.cx = MulDiv(26, dpi, 96);
    ListView_InsertColumn(list, 0, &c);
    c.cx = 100;
    ListView_InsertColumn(list, 1, &c);
    c.cx = rowPx + MulDiv(6, dpi, 96);
    ListView_InsertColumn(list, 2, &c);
    for (int i = 0; i < kSlotCount; ++i) {
        std::wstring key = std::to_wstring(i + 1);
        LVITEMW item{LVIF_TEXT};
        item.iItem = i;
        item.pszText = key.data();
        ListView_InsertItem(list, &item);
    }
    ask.pinPx = MulDiv(16, dpi, 96);
    ask.pins[0] = GlyphIcon(L'\uE841', ask.pinPx, GetSysColor(COLOR_HOTLIGHT));  // pinned: filled, blue
    ask.pins[1] = GlyphIcon(L'\uE718', ask.pinPx, GetSysColor(COLOR_GRAYTEXT));  // not: an outline, gray
    CreateWindowExW(0, L"STATIC",
                    L"1\u20139 send it to that slot's folder (Enter: to the box's), Ctrl+1\u20139 put the box's folder in that slot. "
                    L"A pinned slot keeps its folder; the others take the folders used. Right-click a slot for more.",
                    WS_CHILD | WS_VISIBLE | SS_NOPREFIX, 0, 0, 0, 0, dlg, HMENU(INT_PTR(kSlotNote)), inst, nullptr);
    SendDlgItemMessageW(dlg, kSlotNote, WM_SETFONT, WPARAM(font), FALSE);
    // The keys, wherever the focus is.
    COMBOBOXINFO cbi{sizeof(cbi)};
    if (GetComboBoxInfo(GetDlgItem(dlg, kFolderCombo), &cbi) && cbi.hwndItem) SetWindowSubclass(cbi.hwndItem, SlotKeysProc, kSlotKeysBox, DWORD_PTR(dlg));
    for (const HWND other : {list, GetDlgItem(dlg, kFolderBrowse), GetDlgItem(dlg, IDOK)})
        if (other) SetWindowSubclass(other, SlotKeysProc, kSlotKeysOther, DWORD_PTR(dlg));
}

// The Move to / Copy to / Save to dialog over the middle of the window: the folder in an editable box (the last one
// used, ready for Enter), the recent ones in its list, Browse for another; under them, in Save to only, what is done
// to the files (the size, the colour edit, the format), and the nine slots, keys 1 to 9. lParam: the FolderAsk.
INT_PTR CALLBACK FolderProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        FolderAsk& ask = *reinterpret_cast<FolderAsk*>(lp);
        if (ask.save) {  // what is done to the files: Copy to and Move to take them as they are
            MakeSaveOptions(dlg, ask);
            MakeFormats(dlg, ask);
        }
        MakeSlots(dlg, ask);
        SetWindowTextW(dlg, ask.save ? L"Save to" : ask.move ? L"Move to" : L"Copy to");
        SetDlgItemTextW(dlg, kFolderLabel, ((ask.save ? L"Save " : ask.move ? L"Move " : L"Copy ") + ask.name + L" to:").c_str());
        SetDlgItemTextW(dlg, IDOK, ask.save ? L"&Save" : ask.move ? L"&Move" : L"&Copy");
        const HWND combo = GetDlgItem(dlg, kFolderCombo);
        int widest = 0;
        if (HDC dc = GetDC(combo)) {
            const HGDIOBJ old = SelectObject(dc, HGDIOBJ(SendMessageW(combo, WM_GETFONT, 0, 0)));
            for (const std::wstring& f : ask.recent) {
                SendMessageW(combo, CB_ADDSTRING, 0, LPARAM(f.c_str()));
                SIZE size{};
                if (GetTextExtentPoint32W(dc, f.c_str(), int(f.size()), &size)) widest = std::max(widest, int(size.cx));
            }
            SelectObject(dc, old);
            ReleaseDC(combo, dc);
        }
        COMBOBOXINFO info{sizeof(info)};
        if (GetComboBoxInfo(combo, &info) && info.hwndItem) SHAutoComplete(info.hwndItem, SHACF_FILESYS_DIRS);
        const int pad = GetSystemMetrics(SM_CXVSCROLL) + 12;  // a long path is seen whole in the list (never narrower than the box)
        if (widest > 0) SendMessageW(combo, CB_SETDROPPEDWIDTH, WPARAM(std::min(widest + pad, 1200)), 0);
        // Last: a combo box sets its height back from its font when it is moved or its list changes. Move: a folder
        // with an arrow; copy: two sheets; save: a disk.
        LayOutAskDialog(dlg, ask.save ? L'\uE74E' : ask.move ? L'\uE8DE' : L'\uE8C8', ask.icons);
        if (ask.save)  // Save: Tab goes through the size, the colour edit, the format and the slots to it, not to it first
            SetWindowPos(GetDlgItem(dlg, IDOK), HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        // The box's text once it has its size: a combo box that is sized takes the first item of its list that starts
        // with its text in place of it (D:\Photos would become D:\Photos\sent).
        SetWindowTextW(combo, ask.text.c_str());
        SendMessageW(combo, CB_SETEDITSEL, 0, MAKELPARAM(0, -1));
        ShowSlots(dlg, ask);  // once the list has its width
        RECT owner{}, me{};
        GetWindowRect(GetWindow(dlg, GW_OWNER), &owner);
        GetWindowRect(dlg, &me);
        SetWindowPos(dlg, nullptr, (owner.left + owner.right - (me.right - me.left)) / 2,
                     (owner.top + owner.bottom - (me.bottom - me.top)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetFocus(combo);
        return FALSE;  // the focus is set
    }
    case WM_COMMAND: {
        FolderAsk& ask = *reinterpret_cast<FolderAsk*>(GetWindowLongPtrW(dlg, DWLP_USER));
        if (LOWORD(wp) == kFolderBrowse) {
            BrowseFolder(dlg, ask);
            return TRUE;
        }
        if ((LOWORD(wp) == kFormat || LOWORD(wp) == kFormatQuality) && HIWORD(wp) == CBN_SELCHANGE) {
            const LRESULT at = SendMessageW(HWND(lp), CB_GETCURSEL, 0, 0);
            const UINT data = at < 0 ? 0 : UINT(SendMessageW(HWND(lp), CB_GETITEMDATA, WPARAM(at), 0));
            if (LOWORD(wp) == kFormat) {
                ask.type = data;
                if (data == kTypeJph && ask.gpuJph && *ask.gpuJph) nvj2k::StartEncoder();  // (half a second, while the folder is chosen)
                if (data == kTypeJxl && !ask.lossless && ask.gpuJph && *ask.gpuJph) jxlencgpu::Start();
                ShowFormat(dlg, ask);
            } else {  // (kept while the format changes)
                if (data) ask.quality = data;
                ask.lossless = !data;
            }
            return TRUE;
        }
        // Save to's: the note under the format says what is chosen, as it changes.
        if (LOWORD(wp) == kSaveToSize && (HIWORD(wp) == CBN_EDITCHANGE || HIWORD(wp) == CBN_SELCHANGE)) {
            ShowFormat(dlg, ask);
            return TRUE;
        }
        if ((LOWORD(wp) == kEnlarge && HIWORD(wp) == CBN_SELCHANGE) || (LOWORD(wp) == kEnlargeUse && HIWORD(wp) == BN_CLICKED)) {
            ask.enlarge = ChosenEnlarge(dlg);
            ShowFormat(dlg, ask);
            return TRUE;
        }
        if (LOWORD(wp) == kSaveToPreset && HIWORD(wp) == CBN_SELCHANGE) {
            ask.preset = std::max(int(SendMessageW(HWND(lp), CB_GETCURSEL, 0, 0)), 0) - 1;
            ShowFormat(dlg, ask);
            return TRUE;
        }
        if (LOWORD(wp) == kSaveToBake && HIWORD(wp) == BN_CLICKED) {
            ask.bake = IsDlgButtonChecked(dlg, kSaveToBake) == BST_CHECKED;
            ShowFormat(dlg, ask);
            return TRUE;
        }
        if ((LOWORD(wp) == kSizeFitCrop || LOWORD(wp) == kSizeFitStretch || LOWORD(wp) == kSizeFitInside) && HIWORD(wp) == BN_CLICKED) {
            ShowFormat(dlg, ask);
            return TRUE;
        }
        if (LOWORD(wp) == IDOK) {
            // Enter in the slots: the selected one's folder; else the box's.
            const HWND list = GetDlgItem(dlg, kSlotList);
            const int i = list && GetFocus() == list ? ListView_GetNextItem(list, -1, LVNI_SELECTED) : -1;
            if (i >= 0) {
                SendBySlot(dlg, ask, i);
                return TRUE;
            }
            if (ask.save && !SaveSizeChosen(dlg, ask)) return TRUE;
            ask.text = ComboText(GetDlgItem(dlg, kFolderCombo));
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    case WM_NOTIFY: {
        const NMHDR& n = *reinterpret_cast<const NMHDR*>(lp);
        if (n.idFrom != kSlotList) break;
        FolderAsk& ask = *reinterpret_cast<FolderAsk*>(GetWindowLongPtrW(dlg, DWLP_USER));
        LRESULT result = 0;
        if (n.code == NM_CUSTOMDRAW) {
            result = DrawSlot(*reinterpret_cast<NMLVCUSTOMDRAW*>(lp), ask);
        } else if (n.code == NM_CLICK || n.code == NM_DBLCLK) {
            // A click on the pin toggles it; a double-click elsewhere sends the file there (an empty slot: asks its folder).
            LVHITTESTINFO hit{reinterpret_cast<const NMITEMACTIVATE*>(lp)->ptAction};
            ListView_SubItemHitTest(n.hwndFrom, &hit);
            const int i = hit.iItem;
            if (i >= 0 && i < kSlotCount) {
                const bool has = !ask.slots.folder[i].empty();
                if (n.code == NM_CLICK && hit.iSubItem == 2 && has) TogglePin(dlg, ask, i);
                else if (n.code == NM_DBLCLK && hit.iSubItem != 2 && has) SendBySlot(dlg, ask, i);
                else if (n.code == NM_DBLCLK && hit.iSubItem != 2) ChooseForSlot(dlg, ask, i);
            }
        } else if (n.code == LVN_KEYDOWN) {
            const WORD key = reinterpret_cast<const NMLVKEYDOWN*>(lp)->wVKey;
            const int i = ListView_GetNextItem(n.hwndFrom, -1, LVNI_SELECTED);
            if (i >= 0 && key == VK_SPACE && !ask.slots.folder[i].empty()) TogglePin(dlg, ask, i);
            else if (i >= 0 && key == VK_DELETE && !ask.slots.folder[i].empty()) EmptySlot(dlg, ask, i);
        } else if (n.code == NM_SETFOCUS) {
            // Into the list by Tab: a slot is selected, so Enter, Space and Delete have one to act on.
            if (ListView_GetNextItem(n.hwndFrom, -1, LVNI_SELECTED) < 0) SelectSlot(dlg, 0);
        } else if (n.code == LVN_GETINFOTIPW) {
            NMLVGETINFOTIPW& tip = *reinterpret_cast<NMLVGETINFOTIPW*>(lp);
            const int i = tip.iItem;
            if (i >= 0 && i < kSlotCount && tip.pszText && tip.cchTextMax > 0) {
                const std::wstring& f = ask.slots.folder[i];
                const std::wstring text = f.empty() ? std::wstring(L"Empty: Ctrl+") + std::to_wstring(i + 1) + L" puts the folder in the box here"
                                                    : f + (ask.slots.pinned[i] ? L"\nPinned: it keeps this key" : L"\nNot pinned: another folder used may take this key");
                wcsncpy_s(tip.pszText, size_t(tip.cchTextMax), text.c_str(), _TRUNCATE);
            }
        }
        SetWindowLongPtrW(dlg, DWLP_MSGRESULT, result);
        return TRUE;
    }
    case WM_CONTEXTMENU: {
        const HWND list = GetDlgItem(dlg, kSlotList);
        if (!list || HWND(wp) != list) break;
        FolderAsk& ask = *reinterpret_cast<FolderAsk*>(GetWindowLongPtrW(dlg, DWLP_USER));
        POINT at{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        int i = -1;
        if (lp == -1) {  // the menu key, Shift+F10: under the selected slot
            i = ListView_GetNextItem(list, -1, LVNI_SELECTED);
            RECT r{};
            if (i >= 0 && ListView_GetItemRect(list, i, &r, LVIR_LABEL)) {
                at = {r.left, r.bottom};
                ClientToScreen(list, &at);
            }
        } else {
            LVHITTESTINFO hit{at};
            ScreenToClient(list, &hit.pt);
            i = ListView_HitTest(list, &hit);
        }
        if (i >= 0 && i < kSlotCount) {
            SelectSlot(dlg, i);
            SlotMenu(dlg, ask, i, at);
        }
        return TRUE;
    }
    }
    return FALSE;
}

// A folder as typed or pasted: quotes and spaces round it go, a path without a drive is taken from the file's own
// folder ("_reject" is the one next to the file), and it is made whole (.. and the like). No trailing backslash, but
// a drive's root keeps it ("D:\\").
std::wstring ResolveFolder(std::wstring text, const std::wstring& here)
{
    const auto trim = [&] {
        while (!text.empty() && (text.back() == L' ' || text.back() == L'"' || text.back() == L'\t')) text.pop_back();
        text.erase(0, std::min(text.size(), text.find_first_not_of(L" \"\t")));
    };
    trim();
    if (text.empty()) return {};
    if (PathIsRelativeW(text.c_str())) text = here + L"\\" + text;
    std::wstring full(32768, L'\0');
    const DWORD n = GetFullPathNameW(text.c_str(), DWORD(full.size()), full.data(), nullptr);
    if (n == 0 || n >= full.size()) return {};
    full.resize(n);
    while (full.size() > 3 && (full.back() == L'\\' || full.back() == L'/')) full.pop_back();
    if (full.size() == 2 && full[1] == L':') full += L'\\';
    return full;
}

std::wstring JoinPath(const std::wstring& folder, const std::wstring& name)
{
    return folder.empty() || folder.back() == L'\\' ? folder + name : folder + L'\\' + name;
}

bool SameFolder(std::wstring a, std::wstring b)
{
    while (!a.empty() && a.back() == L'\\') a.pop_back();
    while (!b.empty() && b.back() == L'\\') b.pop_back();
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

// name in folder, or "stem (2).ext", "stem (3).ext" ... when that is taken (as Explorer names a copy): never over
// another file. Empty when no number up to 9999 is free.
std::wstring FreeTarget(const std::wstring& folder, const std::wstring& name, const std::function<bool(const std::wstring&)>& taken = {})
{
    const auto free = [&](const std::wstring& p) {
        return GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES && !(taken && taken(p));
    };
    const std::wstring first = JoinPath(folder, name);
    if (free(first)) return first;
    const size_t dot = name.find_last_of(L'.');
    const std::wstring stem = dot == std::wstring::npos || dot == 0 ? name : name.substr(0, dot);
    const std::wstring ext = stem.size() == name.size() ? std::wstring() : name.substr(dot);
    for (int i = 2; i < 10000; ++i) {
        const std::wstring p = JoinPath(folder, stem + L" (" + std::to_wstring(i) + L")" + ext);
        if (free(p)) return p;
    }
    return {};
}

// A folder for a toast: whole when short, else its last two parts.
std::wstring ShortFolder(const std::wstring& folder)
{
    if (folder.size() <= 48) return folder;
    const size_t last = folder.find_last_of(L'\\');
    const size_t before = last == std::wstring::npos || last == 0 ? std::wstring::npos : folder.find_last_of(L'\\', last - 1);
    return before == std::wstring::npos ? folder : L"\u2026" + folder.substr(before);
}

// What the dialog of F7, F8 or F9 came to: the folder, made when it was not there. false: cancelled, or no folder (why
// says which, for a toast). verb: what was being done ("copied"), for the log and why. made: what the messages add
// when the folder is a new one (a slip in the path is seen).
bool AskedFolder(HWND owner, FolderAsk& a, const wchar_t* verb, std::wstring& folder, std::wstring& made, std::wstring& why)
{
    const INT_PTR answer = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kFolderDialog), owner, FolderProc, LPARAM(&a));
    for (HICON i : a.icons)
        if (i) DestroyIcon(i);
    for (HICON i : a.pins)
        if (i) DestroyIcon(i);
    if (answer != IDOK) return false;
    if (a.slot >= 0) Log("%s by key %d: %s", WideToUtf8(verb).c_str(), a.slot + 1, WideToUtf8(a.text).c_str());
    folder = ResolveFolder(a.text, a.here);
    if (folder.empty()) return false;
    const DWORD attr = GetFileAttributesW(folder.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        why = L"Not " + std::wstring(verb) + L": " + folder + L" is a file, not a folder";
        return false;
    }
    if (attr == INVALID_FILE_ATTRIBUTES) {
        const int e = SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);  // (those above it too; no dialog of its own)
        if (e != ERROR_SUCCESS && e != ERROR_ALREADY_EXISTS) {
            why = L"Folder not created: " + ShortFolder(folder) + L": " + SystemMessage(DWORD(e));
            return false;
        }
        Log("folder created: %s", WideToUtf8(folder).c_str());
        made = L" (new folder)";
    }
    return true;
}

struct CopyContext {
    const CopyGoOn* go;
    bool stopped = false;
};

DWORD CALLBACK CopyProgressRoutine(LARGE_INTEGER total, LARGE_INTEGER done, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE,
                                   LPVOID data)
{
    CopyContext& c = *static_cast<CopyContext*>(data);
    if (!(*c.go)(uint64_t(done.QuadPart), uint64_t(std::max<LONGLONG>(total.QuadPart, 1)))) c.stopped = true;
    return c.stopped ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
}

}  // namespace

bool CopyFileWhole(const std::wstring& from, const std::wstring& to, const CopyGoOn& go, std::string& err)
{
    const std::wstring tmp = to + L".deneb-tmp";
    CopyContext ctx{&go};
    BOOL cancel = FALSE;
    const bool copied = CopyFileExW(from.c_str(), tmp.c_str(), CopyProgressRoutine, &ctx, &cancel, COPY_FILE_FAIL_IF_EXISTS) != FALSE;
    if (copied && !ctx.stopped && MoveFileExW(tmp.c_str(), to.c_str(), 0)) return true;  // never MOVEFILE_REPLACE_EXISTING
    const DWORD e = GetLastError();
    DeleteFileW(tmp.c_str());
    err = ctx.stopped || e == ERROR_REQUEST_ABORTED ? "cancelled" : WideToUtf8(SystemMessage(e));
    return false;
}

bool SendFileTo(const std::wstring& from, const std::wstring& to, bool move, const CopyGoOn& go, std::string& err)
{
    if (move) {
        if (MoveFileExW(from.c_str(), to.c_str(), 0)) {  // never MOVEFILE_REPLACE_EXISTING
            CarrySidecar(from, to, false);  // its name.ext.xmp goes with it
            return true;
        }
        if (const DWORD e = GetLastError(); e != ERROR_NOT_SAME_DEVICE) {
            err = WideToUtf8(SystemMessage(e));
            return false;
        }
    }
    if (!CopyFileWhole(from, to, go, err)) return false;
    if (move && !DeleteFileW(from.c_str())) {  // (only now that the copy is whole)
        err = "copied, but not removed here: " + WideToUtf8(SystemMessage(GetLastError()));
        CarrySidecar(from, to, true);
        return false;
    }
    CarrySidecar(from, to, !move);
    return true;
}

// F7 / F8 (Shift+F7 / Shift+F8: to the last folder, without asking): the file on screen, or the images picked in the
// browse list, copied or moved as it is on disk (to convert on the way, or more: Save to). Another file of that name
// there is never replaced: the new one is "name (2).ext". A move goes on to the next image.
void App::SendCurrent(bool move, bool ask)
{
    if (currentPath_.empty() || save_) return;
    if (!comInit_) comInit_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));  // Browse, the box's completion
    // The images picked in the browse list, all of them; none picked: the one on screen.
    std::vector<std::wstring> picked = Picked() ? PickedFiles() : std::vector<std::wstring>{};
    const std::wstring path = picked.size() == 1 ? picked[0] : currentPath_, here = DirectoryOf(path);
    const std::wstring name = picked.size() <= 1 ? FileNameOf(path) : std::to_wstring(picked.size()) + L" selected images";
    const RecentFolders recent = LoadRecentFolders();
    std::wstring last = move ? recent.move : recent.copy;
    if (last.empty() && !recent.folders.empty()) last = recent.folders.front();
    std::wstring folder, made;  // made: what the messages add when the folder is a new one (a slip in the path is seen)
    if (!ask && !last.empty() && IsFolder(last)) {
        folder = last;
    } else {
        // F7 / F8, or Shift with no folder yet (or the last one gone): the dialog, with that folder ready for Enter.
        FolderAsk a;
        a.move = move;
        a.name = name;
        a.here = here;
        a.recent = recent.folders;
        a.text = last;
        a.slots = LoadFolderSlots();
        a.many = picked.size() > 1;
        std::wstring why;
        if (!AskedFolder(hwnd_, a, move ? L"moved" : L"copied", folder, made, why)) {
            if (!why.empty()) Toast(why, 3500);
            return;
        }
    }
    if (move && SameFolder(folder, here)) {
        Toast(name + (picked.size() > 1 ? L" are in " : L" is in ") + ShortFolder(folder) + L" already", 2500);
        return;
    }
    if (!picked.empty()) {
        StartFileJob(move ? BatchKind::Move : BatchKind::Copy, (move ? L"Moving to " : L"Copying to ") + ShortFolder(folder) + made, folder, std::move(picked));
        return;
    }
    const std::wstring target = FreeTarget(folder, name);
    if (target.empty()) {
        Toast(L"Not " + std::wstring(move ? L"moved" : L"copied") + L": no free name for " + name + L" in " + ShortFolder(folder), 3500);
        return;
    }
    const std::wstring where = ShortFolder(folder) + made + (FileNameOf(target) != name ? L" as " + FileNameOf(target) : L"");
    WaitXmp(path);  // what Deneb is writing into it, before it goes
    if (move) {
        // On the same drive a move is a rename: at once, nothing copied.
        if (MoveFileExW(path.c_str(), target.c_str(), 0)) {  // never MOVEFILE_REPLACE_EXISTING
            Log("moved %s -> %s", WideToUtf8(path).c_str(), WideToUtf8(target).c_str());
            RememberFolder(folder, FolderUse::Move);
            CarrySidecar(path, target, false);  // its name.ext.xmp goes with it
            CarryFileState(path, target);
            DropCurrent(path, L"Moved to " + where);
            return;
        }
        const DWORD err = GetLastError();
        if (err != ERROR_NOT_SAME_DEVICE) {
            Log("move %s -> %s failed: %lu", WideToUtf8(path).c_str(), WideToUtf8(target).c_str(), err);
            Toast(L"Not moved: " + SystemMessage(err), 3500);
            return;
        }
    }
    // A copy, or a move to another drive: the bytes are copied in the background (the bar, Esc cancels) through a
    // temporary file that takes the name only once it is whole; a move then deletes the file here.
    save_ = std::make_unique<SaveJob>();
    SaveJob& job = *save_;
    job.path = target;
    job.from = path;
    job.name = name;
    job.title = (move ? L"Moving " : L"Copying ") + name + L" to " + ShortFolder(folder);
    job.started = NowMs();
    job.showAfter = 300;
    job.progress.Stage(L"Copying", 0, 1);
    job.work = [path, target](Progress& progress, std::string& err, std::wstring&) {
        uint64_t had = 0;  // bytes already added
        return CopyFileWhole(path, target, [&](uint64_t copied, uint64_t total) {
            progress.SetTotal(total);
            if (copied > had) {
                progress.Add(copied - had);
                had = copied;
            }
            return !progress.Cancelled();
        }, err);
    };
    job.finish = [this, move, path, target, folder, where](SaveJob& done) {
        const char* verb = move ? "move" : "copy";
        Log("%s %s -> %s: %s in %.0f ms", verb, WideToUtf8(path).c_str(), WideToUtf8(target).c_str(), done.ok ? "ok" : done.err.c_str(),
            NowMs() - done.started);
        const std::wstring Verb = move ? L"Move" : L"Copy";
        if (!done.ok) {
            Toast(done.err == "cancelled" ? Verb + L" cancelled: nothing was changed" : L"Not " + std::wstring(move ? L"moved" : L"copied") + L": " + W(done.err), 3500);
            return;
        }
        RememberFolder(folder, move ? FolderUse::Move : FolderUse::Copy);
        if (!move) {
            CarrySidecar(path, target, true);  // its name.ext.xmp: a copy of it
            Toast(L"Copied to " + where, 2000);
            if (SameFolder(folder, DirectoryOf(path))) StartDirScan(currentPath_);  // the copy is one of this folder's images
            return;
        }
        // The file here goes only now that the copy is whole.
        if (!DeleteFileW(path.c_str())) {
            const DWORD e = GetLastError();
            Log("move: %s copied, not deleted: %lu", WideToUtf8(path).c_str(), e);
            Toast(L"Copied to " + where + L", but the file here was not removed: " + SystemMessage(e), 5000);
            CarrySidecar(path, target, true);
            return;
        }
        CarrySidecar(path, target, false);  // its name.ext.xmp goes with it
        CarryFileState(path, target);
        DropCurrent(path, L"Moved to " + where);
    };
    const HWND hwnd = hwnd_;
    SaveJob* running = save_.get();
    running->thread = std::thread([running, hwnd] {
        running->ok = running->work(running->progress, running->err, running->note);
        PostMessageW(hwnd, WM_APP_SAVED, 0, 0);
    });
    Invalidate();
}

// File > Save to (F9). Copy to and Move to take the files as they are; Save to makes new ones of them in a folder, as
// its dialog chooses: each file's colour edit (its XMP's, or one made in the window with the list closed) into its
// pixels (and out of its XMP), a size, a type. The images picked in the browse list, the list up or gone by itself
// (it goes 500 ms after the last key; the selection stays, and the dialog names how many), else the one on screen;
// the originals stay where they are.
void App::SaveTo()
{
    if (currentPath_.empty() || batch_ || save_) return;
    if (!comInit_) comInit_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));  // Browse, the box's completion
    std::vector<std::wstring> files = picked_.empty() ? std::vector<std::wstring>{currentPath_} : PickedFiles();
    const RecentFolders recent = LoadRecentFolders();
    std::wstring last = recent.save;
    if (last.empty() && !recent.folders.empty()) last = recent.folders.front();
    FolderAsk a;
    a.save = true;
    a.move = false;
    a.name = files.size() > 1 ? std::to_wstring(files.size()) + L" selected images" : FileNameOf(files.front());
    a.here = DirectoryOf(currentPath_);
    a.recent = recent.folders;
    a.text = last;
    a.slots = LoadFolderSlots();
    a.many = files.size() > 1;
    a.gpuJph = settings_.gpuDecode ? &swapReady_ : nullptr;
    a.quality = settings_.saveQuality;
    const RecentSizes sizes = LoadRecentSizes();
    a.sizes = sizes.sizes;
    a.fit = sizes.fit;
    a.upscaler = UpscalerInstalled();
    a.enlarge = sizes.enlarge;
    std::vector<ColorPreset> presets;  // as a.presets names them
    for (const std::wstring& name : ColorPresetNames()) {
        ColorPresetText text;
        if (!LoadColorPreset(ColorPresetPath(name), text)) continue;
        presets.push_back(ColorPresetOf(text));
        a.presets.push_back({name, ColorPresetSummary(presets.back()), presets.back().HasLook()});
    }
    std::wstring folder, made, why;
    if (!AskedFolder(hwnd_, a, L"saved", folder, made, why)) {
        if (!why.empty()) Toast(why, 3500);
        return;
    }
    if ((a.type == kTypeJpeg || a.type == kTypeWebp || a.type == kTypeJxl) && a.quality != settings_.saveQuality) {
        settings_.saveQuality = a.quality;
        if (shot_.out.empty()) settings_.Save(L"save-quality");
    }
    if (!a.size.empty() && shot_.out.empty()) RememberSize(a.size, a.fit, a.enlarge);
    SaveToOptions opt;
    opt.type = a.type;
    opt.quality = a.quality;
    opt.lossless = a.lossless;
    opt.bake = a.bake;
    opt.size = a.size;
    opt.fit = a.fit;
    opt.enlarge = a.enlarge;
    if (a.preset >= 0) opt.preset = std::make_shared<const ColorPreset>(presets[size_t(a.preset)]);
    std::wstring title = L"Saving to " + ShortFolder(folder) + made;
    if (a.type) title += L" as " + std::wstring(kTypeNames[a.type]);
    else if (!a.size.empty()) title += L", " + a.size;
    if (a.preset >= 0) title += L", preset \u201C" + a.presets[size_t(a.preset)].name + L"\u201D";
    StartSaveTo(title, folder, std::move(files), opt);
}

namespace {

constexpr uint32_t kMaxSide = 65535;                  // a side of a resized image, at most
constexpr uint64_t kMaxPixels = uint64_t(1) << 31;    // and its pixels

// What a size typed in the box of Save as makes of an image of w x h as shown.
struct SizeResult {
    uint32_t width = 0, height = 0;                       // the size it becomes
    uint32_t cropX = 0, cropY = 0, cropW = 0, cropH = 0;  // the part of the image kept first (0 wide: all of it)
    bool box = false;                                     // a width and a height: the fit decides
    uint32_t boxW = 0, boxH = 0;                          // and those two
    bool stretched = false;                               // squashed to another aspect ratio
    // Enlarged so far (from 150% up) that a network can do it, of an image of w x h.
    bool Upscales(uint32_t w, uint32_t h) const { return width && ImageUpscaler::Enlarges(cropW ? cropW : w, cropH ? cropH : h, width, height); }
};

// A percentage as the sizes have it: 50, 16.67.
std::wstring PercentText(double p)
{
    wchar_t buf[32];
    swprintf(buf, std::size(buf), L"%.2f", p);
    std::wstring t = buf;
    while (t.back() == L'0') t.pop_back();
    if (t.back() == L'.') t.pop_back();
    return t;
}

// "800,600" is that size; when the image has another aspect ratio, fit says how: its middle part cut to the ratio
// (Crop), squashed (Stretch), or the image inside the box, its ratio kept (Inside). "800" is the long side, "800," or
// ",600" one side (the other follows), "50%" scales it: the ratio stays, whatever fit says. x, X, the sign
// times, * or a space may stand for the comma. The text as the list keeps it ("800,600") into norm; false with why when it is no size (why
// empty: nothing typed).
bool ParseSize(const std::wstring& typed, uint32_t w, uint32_t h, ResizeFit fit, SizeResult& r, std::wstring& norm, std::wstring& why)
{
    const auto trim = [](std::wstring s) {
        const size_t a = s.find_first_not_of(L" \t"), b = s.find_last_not_of(L" \t");
        return a == std::wstring::npos ? std::wstring() : s.substr(a, b - a + 1);
    };
    // A whole number, or nothing (0); false when it is something else.
    const auto number = [](const std::wstring& s, uint64_t& n) {
        n = 0;
        for (wchar_t c : s) {
            if (c < L'0' || c > L'9') return false;
            n = std::min<uint64_t>(n * 10 + uint64_t(c - L'0'), uint64_t(1) << 40);
        }
        return true;
    };
    r = {};
    why.clear();
    std::wstring t = trim(typed);
    if (t.empty() || !w || !h) return false;
    why = L"Not a size";
    double fw = 0, fh = 0;
    if (t.back() == L'%') {
        t = trim(t.substr(0, t.size() - 1));
        wchar_t* end = nullptr;
        const double p = wcstod(t.c_str(), &end);
        if (t.empty() || *end || !(p > 0) || p > 10000) return false;
        fw = std::max(1.0, std::round(w * p / 100));
        fh = std::max(1.0, std::round(h * p / 100));
        norm = PercentText(p) + L'%';
    } else {
        static const wchar_t kSeparators[] = L",xX\u00D7* \t";
        const size_t sep = t.find_first_of(kSeparators);
        std::wstring a = trim(t.substr(0, sep)), b = sep == std::wstring::npos ? std::wstring() : t.substr(sep + 1);
        b.erase(0, std::min(b.size(), b.find_first_not_of(kSeparators)));  // "800 x 600": the x after the space
        b = trim(b);
        uint64_t bw = 0, bh = 0;
        if (!number(a, bw) || !number(b, bh) || (!bw && !bh)) return false;
        norm = sep == std::wstring::npos ? std::to_wstring(bw)
                                         : (bw ? std::to_wstring(bw) : L"") + L"," + (bh ? std::to_wstring(bh) : L"");
        const bool longSide = sep == std::wstring::npos;
        if (longSide) bh = bw;
        r.box = bw && bh && !longSide;
        if (r.box) {
            r.boxW = uint32_t(std::min<uint64_t>(bw, UINT32_MAX));
            r.boxH = uint32_t(std::min<uint64_t>(bh, UINT32_MAX));
        }
        if (bw && bh && (longSide || fit == ResizeFit::Inside)) {  // inside the box: the side that touches it is exact
            const double sx = double(bw) / w, sy = double(bh) / h;
            fw = sx <= sy ? double(bw) : std::max(1.0, std::round(w * sy));
            fh = sx <= sy ? std::max(1.0, std::round(h * sx)) : double(bh);
        } else if (bw && bh) {
            fw = double(bw);
            fh = double(bh);
            // The ratio the image has, to a pixel of the box: nothing to cut, nothing squashed.
            const double ratio = double(w) / h, want = double(bw) / double(bh);
            const bool same = std::abs(std::round(bh * ratio) - double(bw)) < 1 || std::abs(std::round(bw / ratio) - double(bh)) < 1;
            if (!same && fit == ResizeFit::Stretch) {
                r.stretched = true;
            } else if (!same) {  // Crop: the middle part of the image with the box's ratio
                if (ratio > want) {
                    r.cropH = h;
                    r.cropW = uint32_t(std::clamp(std::round(h * want), 1.0, double(w)));
                    r.cropX = (w - r.cropW) / 2;
                } else {
                    r.cropW = w;
                    r.cropH = uint32_t(std::clamp(std::round(w / want), 1.0, double(h)));
                    r.cropY = (h - r.cropH) / 2;
                }
            }
        } else if (bw) {
            fw = double(bw);
            fh = std::max(1.0, std::round(double(h) * bw / w));
        } else {
            fh = double(bh);
            fw = std::max(1.0, std::round(double(w) * bh / h));
        }
    }
    if (fw > kMaxSide || fh > kMaxSide || fw * fh > double(kMaxPixels)) {
        why = L"Too large: at most " + std::to_wstring(kMaxSide) + L" px a side";
        return false;
    }
    r.width = uint32_t(fw);
    r.height = uint32_t(fh);
    why.clear();
    return true;
}

struct SizeAsk {
    std::wstring what;                 // what is resized: "photo.jpg", "the selection of photo.jpg"
    uint32_t width = 0, height = 0;    // its size as shown (turned)
    std::vector<std::wstring> sizes;   // the drop-down list under "As it is", newest first
    // What the three fields say, as ParseSize takes it, by the field typed in last: "50%" the scale, "1920," or ",1080" a
    // side with the other linked to it, "800,600" both sides, not linked. So a size used again on an image of another shape
    // means the same there. Empty: the image's own size.
    std::wstring typed;
    bool blank = false;                // a field is empty while it is typed in: no size for now
    bool linked = true;                // the width and the height keep the image's ratio
    bool byHeight = false;             // the height was typed last, not the width
    bool filling = false;              // the fields are being set here, not typed in
    bool linkHot = false;              // the pointer is over the link
    std::wstring text;                 // out: the size as the list keeps it
    ResizeFit fit = ResizeFit::Crop;   // in and out: the option chosen
    bool upscaler = false;             // upscaling is installed: what enlarges it is asked
    std::function<const wchar_t*()> askUpscaler;  // says so, once a size is typed (it may look through all the pixels)
    const wchar_t* upscalerNot = nullptr;  // why it is not for this image (null: it is)
    EnlargeWith enlarge = EnlargeWith::Filter;  // in and out
    SizeResult result;                 // out: what the size makes
    SizeResult shown;                  // what the fields make now, for the picture (0 wide: no size)
    HICON chain = nullptr;             // the link's picture while it links
    // The size typed changes the image (its own size, 100%: it stays as it is).
    bool Changes() const { return shown.width && (shown.cropW || shown.width != width || shown.height != height); }
};

ResizeFit CheckedFit(HWND dlg)
{
    if (IsDlgButtonChecked(dlg, kSizeFitStretch) == BST_CHECKED) return ResizeFit::Stretch;
    if (IsDlgButtonChecked(dlg, kSizeFitInside) == BST_CHECKED) return ResizeFit::Inside;
    return ResizeFit::Crop;
}

// What enlarges an image, as last chosen: the box ticked for a network, not ticked for the filter; and the two networks,
// for a file the better one until the other is chosen.
void FillEnlarge(HWND dlg, EnlargeWith now)
{
    const HWND list = GetDlgItem(dlg, kEnlarge);
    for (const wchar_t* t : {L"Fast", L"Detailed"}) SendMessageW(list, CB_ADDSTRING, 0, LPARAM(t));
    SendMessageW(list, CB_SETCURSEL, now == EnlargeWith::Fast ? 0 : 1, 0);
    CheckDlgButton(dlg, kEnlargeUse, now != EnlargeWith::Filter ? BST_CHECKED : BST_UNCHECKED);
}

EnlargeWith ChosenEnlarge(HWND dlg)
{
    if (IsDlgButtonChecked(dlg, kEnlargeUse) != BST_CHECKED) return EnlargeWith::Filter;
    return SendDlgItemMessageW(dlg, kEnlarge, CB_GETCURSEL, 0, 0) == 0 ? EnlargeWith::Fast : EnlargeWith::Detailed;
}

// A size of the list as the three fields have it for this image: the width, the height, and the percentage when both sides
// have the same one ("": another shape). false: it makes no size of this image (300% of one that is too large for it).
struct SizeFields {
    std::wstring w, h, percent;
    bool box = false;  // both sides typed, of another shape than the image's: not linked
};
bool FieldsOf(const SizeAsk& ask, const std::wstring& typed, SizeFields& f)
{
    f = {std::to_wstring(ask.width), std::to_wstring(ask.height), L"100"};
    if (typed.empty()) return true;
    SizeResult r;
    std::wstring norm, why;
    if (!ParseSize(typed, ask.width, ask.height, ResizeFit::Inside, r, norm, why)) {
        f = {};
        return false;
    }
    f.box = r.box && (r.width != r.boxW || r.height != r.boxH);
    f.w = std::to_wstring(f.box ? r.boxW : r.width);
    f.h = std::to_wstring(f.box ? r.boxH : r.height);
    f.percent = f.box ? std::wstring() : norm.back() == L'%' ? norm.substr(0, norm.size() - 1) : PercentText(r.width * 100.0 / ask.width);
    return true;
}

// The three fields say what ask.typed makes, but the one being typed in (0: none), which stays as it is typed.
void FillSizeFields(HWND dlg, SizeAsk& ask, int typing)
{
    SizeFields f;
    FieldsOf(ask, ask.typed, f);
    ask.filling = true;
    const auto put = [&](int id, const std::wstring& text) {
        if (id != typing && ComboText(GetDlgItem(dlg, id)) != text) SetDlgItemTextW(dlg, id, text.c_str());
    };
    put(kSizeW, f.w);
    put(kSizeH, f.h);
    put(kSizePercent, f.percent);
    ask.filling = false;
}

// The link between the width and the height as it is now: its picture, and its name for a screen reader.
void ShowSizeLink(HWND dlg, const SizeAsk& ask)
{
    SetDlgItemTextW(dlg, kSizeLink, ask.linked ? L"Un&link width and height" : L"&Link width and height");
    InvalidateRect(GetDlgItem(dlg, kSizeLink), nullptr, FALSE);
}

// Something was typed in one of the fields: the size by it, and the others follow. A whole size pasted ("800x600", "50%") is taken
// as one.
void SizeFieldTyped(HWND dlg, SizeAsk& ask, int id)
{
    std::wstring t = ComboText(GetDlgItem(dlg, id));
    t.erase(std::remove(t.begin(), t.end(), L' '), t.end());
    ask.blank = t.empty();
    if (ask.blank) return;
    if (t.find_first_not_of(id == kSizePercent ? L"0123456789." : L"0123456789") != std::wstring::npos) {
        ask.typed = t;
        SizeFields f;
        if (!FieldsOf(ask, t, f)) return;  // (the note says it is no size)
        ask.linked = ask.linked && !f.box;
        ShowSizeLink(dlg, ask);
        FillSizeFields(dlg, ask, 0);
        return;
    }
    if (id == kSizePercent) {
        ask.typed = t + L"%";
    } else {
        ask.byHeight = id == kSizeH;
        const std::wstring other = ask.linked ? std::wstring() : ComboText(GetDlgItem(dlg, ask.byHeight ? kSizeW : kSizeH));
        ask.blank = !ask.linked && other.empty();
        if (ask.blank) return;
        ask.typed = ask.byHeight ? other + L"," + t : t + L"," + other;
    }
    FillSizeFields(dlg, ask, id);
}

// The link clicked. Linked again, the side typed last stays and the other follows it, when the shape was another one.
void ToggleSizeLink(HWND dlg, SizeAsk& ask)
{
    ask.linked = !ask.linked;
    SizeFields f;
    if (ask.linked && FieldsOf(ask, ask.typed, f) && f.box) ask.typed = ask.byHeight ? L"," + f.h : f.w + L",";
    ask.blank = false;
    FillSizeFields(dlg, ask, 0);
    ShowSizeLink(dlg, ask);
}

// Line i of the list taken (0: the image's own size). Both sides of another shape come unlinked, anything else linked.
void TakeSizeLine(HWND dlg, SizeAsk& ask, size_t i)
{
    if (i > ask.sizes.size()) return;
    ask.typed = i ? ask.sizes[i - 1] : std::wstring();
    SizeFields f;
    FieldsOf(ask, ask.typed, f);
    ask.linked = !f.box;
    ask.blank = false;
    FillSizeFields(dlg, ask, 0);
    ShowSizeLink(dlg, ask);
}

// The list: the image as it is, then the sizes used, as they come out for this image ("1920 x 1280  ( 32% )"). Those that
// make none of it, or the same as one above, are left out of it (and of ask.sizes, so the lines count alike).
void FillSizeList(HWND dlg, SizeAsk& ask, const std::wstring& asItIs)
{
    const HWND combo = GetDlgItem(dlg, kFolderCombo);
    SendMessageW(combo, CB_ADDSTRING, 0, LPARAM(asItIs.c_str()));
    std::vector<std::wstring> lines, kept;
    for (const std::wstring& s : ask.sizes) {
        SizeFields f;
        if (!FieldsOf(ask, s, f)) continue;
        const std::wstring line = f.w + L" \u00D7 " + f.h + (f.percent.empty() ? L"" : L"  ( " + f.percent + L"% )");
        if (std::find(lines.begin(), lines.end(), line) != lines.end()) continue;
        lines.push_back(line);
        kept.push_back(s);
        SendMessageW(combo, CB_ADDSTRING, 0, LPARAM(line.c_str()));
    }
    ask.sizes = std::move(kept);
}

constexpr UINT kSizePicked = WM_APP + 1, kSizeListClosed = WM_APP + 2;  // Save as's dialog, to itself: the size's list

void FocusSizeField(HWND dlg, int id)
{
    SetFocus(GetDlgItem(dlg, id));
    SendDlgItemMessageW(dlg, id, EM_SETSEL, 0, -1);
}

// The keys of the three fields: digits (and a point in the percentage); an x, as in 800x600, goes on to the height; Down and
// F4 open the list, as in any combo box. And the pointer over the link. id: the control's, data: its SizeAsk.
LRESULT CALLBACK SizeFieldProc(HWND w, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data)
{
    const HWND dlg = GetParent(w);
    SizeAsk& ask = *reinterpret_cast<SizeAsk*>(data);
    switch (msg) {
    case WM_NCDESTROY:
        RemoveWindowSubclass(w, SizeFieldProc, id);
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (wp == VK_DOWN || (wp == VK_F4 && msg == WM_KEYDOWN)) {
            const HWND combo = GetDlgItem(dlg, kFolderCombo);
            SetFocus(combo);
            SendMessageW(combo, CB_SHOWDROPDOWN, TRUE, 0);
            return 0;
        }
        break;
    case WM_CHAR: {
        if (wp < 0x20 || id == kSizeLink) break;
        if (id != kSizePercent && wcschr(L"xX*,\u00D7", wchar_t(wp))) {
            if (id == kSizeW) FocusSizeField(dlg, kSizeH);
            return 0;
        }
        if (wp == L',') wp = L'.';
        const bool point = id == kSizePercent && wp == L'.' && ComboText(w).find(L'.') == std::wstring::npos;
        if ((wp < L'0' || wp > L'9') && !point) return 0;
        break;
    }
    case WM_MOUSEMOVE:
        if (id == kSizeLink && !ask.linkHot) {
            ask.linkHot = true;
            TRACKMOUSEEVENT leave{sizeof(leave), TME_LEAVE, w, 0};
            TrackMouseEvent(&leave);
            InvalidateRect(w, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        if (id == kSizeLink) {
            ask.linkHot = false;
            InvalidateRect(w, nullptr, FALSE);
        }
        break;
    }
    return DefSubclassProc(w, msg, wp, lp);
}

// The combo box under the fields: its frame, its arrow and its list are Windows' own, its edit is not there. Once it has
// painted itself its field becomes white (as FolderBoxProc), framed blue while one of the three is typed in; a click
// beside them goes to the one that is nearest.
LRESULT CALLBACK SizeBoxProc(HWND combo, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR)
{
    const HWND dlg = GetParent(combo);
    COMBOBOXINFO cbi{sizeof(cbi)};
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(combo, SizeBoxProc, id);
    if ((msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) && GetComboBoxInfo(combo, &cbi)) {
        const POINT at{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (at.x < cbi.rcButton.left) {
            RECT link{}, open{};
            GetWindowRect(GetDlgItem(dlg, kSizeLink), &link);
            GetWindowRect(GetDlgItem(dlg, kSizeOpen), &open);
            POINT screen = at;
            ClientToScreen(combo, &screen);
            FocusSizeField(dlg, screen.x < link.left ? kSizeW : screen.x < open.left ? kSizeH : kSizePercent);
            return 0;
        }
    }
    const LRESULT result = DefSubclassProc(combo, msg, wp, lp);
    if ((msg == WM_PAINT || msg == WM_PRINTCLIENT) && GetComboBoxInfo(combo, &cbi)) {
        if (const HDC dc = msg == WM_PRINTCLIENT ? HDC(wp) : GetDC(combo)) {
            FillRect(dc, &cbi.rcItem, GetSysColorBrush(COLOR_WINDOW));
            const int focus = GetDlgCtrlID(GetFocus());
            if (GetParent(GetFocus()) == dlg && (focus == kSizeW || focus == kSizeH || focus == kSizePercent || focus == kSizeLink)) {
                RECT all{};
                GetClientRect(combo, &all);
                FrameRect(dc, &all, GetSysColorBrush(COLOR_HIGHLIGHT));
            }
            if (msg == WM_PAINT) ReleaseDC(combo, dc);
        }
    }
    return result;
}

// The three fields, the link and the words between them laid out in the combo box's field, each as wide as what it takes.
void LayOutSizeFields(HWND dlg, SizeAsk& ask)
{
    const HWND combo = GetDlgItem(dlg, kFolderCombo);
    COMBOBOXINFO cbi{sizeof(cbi)};
    if (!GetComboBoxInfo(combo, &cbi) || !cbi.hwndItem) return;
    RECT field = cbi.rcItem;
    MapWindowPoints(combo, dlg, reinterpret_cast<POINT*>(&field), 2);
    const HDC dc = GetDC(combo);
    const HGDIOBJ was = SelectObject(dc, HGDIOBJ(SendMessageW(combo, WM_GETFONT, 0, 0)));
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    const auto wide = [&](const wchar_t* t) {
        SIZE s{};
        GetTextExtentPoint32W(dc, t, int(wcslen(t)), &s);
        return int(s.cx);
    };
    const int line = int(tm.tmHeight), high = int(field.bottom - field.top), gap = std::max(2, line / 4);
    const int side = wide(L"00000") + gap, percent = wide(L"100.00") + gap, open = wide(L"("), close = wide(L"% )") + 1;
    SelectObject(dc, was);
    ReleaseDC(combo, dc);
    int x = field.left + gap;
    const auto put = [&](int id, int w, bool whole) {
        const int h = whole ? high : std::min(line, high);
        SetWindowPos(GetDlgItem(dlg, id), nullptr, x, field.top + (high - h) / 2, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        x += w;
    };
    put(kSizeW, side, false);
    put(kSizeLink, high + gap, true);
    put(kSizeH, side, false);
    x += 2 * gap;
    put(kSizeOpen, open, false);
    put(kSizePercent, percent, false);
    put(kSizeClose, close, false);
    // The combo box's own edit has no room: it is there only for the keys of the open list.
    SetWindowPos(cbi.hwndItem, nullptr, cbi.rcItem.left, cbi.rcItem.top, 0, 0, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowSubclass(combo, SizeBoxProc, 1, 0);
    for (const int id : {kSizeW, kSizeH, kSizePercent}) {
        SendDlgItemMessageW(dlg, id, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
        SendDlgItemMessageW(dlg, id, EM_LIMITTEXT, 24, 0);  // (a whole size can be pasted)
        SetWindowSubclass(GetDlgItem(dlg, id), SizeFieldProc, UINT_PTR(id), DWORD_PTR(&ask));
    }
    SetWindowSubclass(GetDlgItem(dlg, kSizeLink), SizeFieldProc, UINT_PTR(kSizeLink), DWORD_PTR(&ask));
    ask.chain = GlyphIcon(L'\uE71B', line, GetSysColor(COLOR_HOTLIGHT));
    if (HWND tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP, 0, 0, 0, 0, dlg, nullptr,
                                   GetModuleHandleW(nullptr), nullptr)) {
        TTTOOLINFOW ti{sizeof(ti)};
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = dlg;
        ti.uId = UINT_PTR(GetDlgItem(dlg, kSizeLink));
        ti.lpszText = const_cast<wchar_t*>(L"A chain: width and height keep the image's ratio. An \u00D7: each on its own. Click to change (Alt+L)");
        SendMessageW(tip, TTM_ADDTOOLW, 0, LPARAM(&ti));
    }
}

// The link between the width and the height: a blue chain on light blue while it links them, a plain x while it does not.
void DrawSizeLink(const DRAWITEMSTRUCT& di, const SizeAsk& ask)
{
    const COLORREF paper = GetSysColor(COLOR_WINDOW), accent = GetSysColor(COLOR_HOTLIGHT);
    const int tint = (di.itemState & ODS_SELECTED) ? 72 : (ask.linked ? 26 : 0) + (ask.linkHot ? 26 : 0);  // of 255
    const auto mix = [&](int p, int a) { return BYTE(p + (a - p) * tint / 255); };
    RECT r = di.rcItem;
    FillRect(di.hDC, &r, GetSysColorBrush(COLOR_WINDOW));
    InflateRect(&r, -1, -1);
    const HBRUSH ground = CreateSolidBrush(RGB(mix(GetRValue(paper), GetRValue(accent)), mix(GetGValue(paper), GetGValue(accent)),
                                               mix(GetBValue(paper), GetBValue(accent))));
    FillRect(di.hDC, &r, ground);
    DeleteObject(ground);
    if (ask.linked && ask.chain) {
        ICONINFO ii{};
        BITMAP bm{};
        if (GetIconInfo(ask.chain, &ii)) {
            GetObjectW(ii.hbmColor, sizeof(bm), &bm);
            DeleteObject(ii.hbmColor);
            DeleteObject(ii.hbmMask);
        }
        DrawIconEx(di.hDC, (r.left + r.right - bm.bmWidth) / 2, (r.top + r.bottom - bm.bmHeight) / 2, ask.chain, bm.bmWidth, bm.bmHeight, 0,
                   nullptr, DI_NORMAL);
    } else {  // (linked with no icon font: the x is blue)
        SetBkMode(di.hDC, TRANSPARENT);
        SetTextColor(di.hDC, ask.linked ? accent : GetSysColor(COLOR_WINDOWTEXT));
        DrawTextW(di.hDC, L"\u00D7", 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    if ((di.itemState & ODS_FOCUS) && !(di.itemState & ODS_NOFOCUSRECT)) DrawFocusRect(di.hDC, &r);
}

// The note under the picture: what the fields make with the option chosen (ask.shown), or why they make nothing. The options
// count only for a width and a height of another shape than the image's.
void ShowSizeNote(HWND dlg, const SizeAsk& ask, const std::wstring& why)
{
    const SizeResult& r = ask.shown;
    InvalidateRect(GetDlgItem(dlg, kSizePreview), nullptr, FALSE);
    std::wstring text = why;
    const bool inside = r.box && !r.cropW && !r.stretched && (r.width != r.boxW || r.height != r.boxH);
    if (r.width) {
        text = L"\u2192 " + std::to_wstring(r.width) + L" \u00D7 " + std::to_wstring(r.height) + L" px";
        if (r.cropW) text += r.cropW < ask.width ? L", its left and right cut off" : L", its top and bottom cut off";
        if (r.stretched) text += L", stretched";
        if (inside) text += L", inside " + std::to_wstring(r.boxW) + L" \u00D7 " + std::to_wstring(r.boxH);
        const bool larger = r.cropW ? r.width > r.cropW : r.width > ask.width || r.height > ask.height;
        const bool upscales = ask.upscaler && r.Upscales(ask.width, ask.height) && !ask.upscalerNot;
        if (larger) text += upscales && ChosenEnlarge(dlg) != EnlargeWith::Filter ? L", enlarged by the AI upscaler" : L", enlarged";
    }
    SetDlgItemTextW(dlg, kSizeNote, text.c_str());
    for (int id : {kSizeFitLabel, kSizeFitCrop, kSizeFitStretch, kSizeFitInside})
        EnableWindow(GetDlgItem(dlg, id), r.width && (r.cropW || r.stretched || inside));
}

// What enlarges the image, with upscaling installed: the box can be ticked at any size, and the note under it says from
// where up that counts, or what makes the size typed, or why a network cannot (known once there is a size).
void ShowEnlarge(HWND dlg, const SizeAsk& ask, bool sized)
{
    if (!ask.upscaler) return;
    const bool use = ChosenEnlarge(dlg) != EnlargeWith::Filter, can = ask.shown.Upscales(ask.width, ask.height);
    for (const int id : {kEnlargeLabel, kEnlargeUse}) EnableWindow(GetDlgItem(dlg, id), !ask.upscalerNot);
    EnableWindow(GetDlgItem(dlg, kEnlarge), use && !ask.upscalerNot);
    SetDlgItemTextW(dlg, kEnlargeNote, ask.upscalerNot          ? (L"AI upscaling: " + std::wstring(ask.upscalerNot)).c_str()
                                       : !sized || !ask.shown.width ? L"Applied when the image is enlarged to 150 % or more"
                                       : !can                   ? L"Applied from 150 % up: this size is made by the filter (Lanczos)"
                                       : use                    ? L"Made by the AI upscaler: the fine detail in the file is the network's own"
                                                                : L"Made by the filter (Lanczos)");
}

// The picture under the options of Save as's size: the image as shown (its shape) at the left, an arrow, and what
// the size makes of it at the right, each as large as its place allows, with its size in pixels under it. A circle
// in the middle of the image goes along: it stays round while the ratio is kept and is squashed with the image when
// it is stretched. Crop to fill: the part of the image kept is blue, the parts cut off hatched. Fit inside: the box
// typed is dashed round the result. Not a size: the image alone.
void DrawSizePreview(const DRAWITEMSTRUCT& di, const SizeAsk& ask)
{
    static ID2D1Factory* const factory = [] {
        ID2D1Factory* f = nullptr;
        return SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &f)) ? f : nullptr;
    }();
    const int cw = di.rcItem.right - di.rcItem.left, ch = di.rcItem.bottom - di.rcItem.top;
    if (cw <= 0 || ch <= 0 || !ask.width || !ask.height) return;
    // Drawn off screen and copied at once: the picture changes with every key typed, without flickering.
    const HDC dc = CreateCompatibleDC(di.hDC);
    const HBITMAP bmp = CreateCompatibleBitmap(di.hDC, cw, ch);
    const HGDIOBJ oldBmp = SelectObject(dc, bmp);
    const RECT all{0, 0, cw, ch};
    FillRect(dc, &all, GetSysColorBrush(COLOR_BTNFACE));
    const HGDIOBJ oldFont = SelectObject(dc, HGDIOBJ(SendMessageW(GetParent(di.hwndItem), WM_GETFONT, 0, 0)));
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    const float line = float(std::max<LONG>(tm.tmHeight, 8));
    const float stroke = std::max(1.0f, std::round(line / 16));
    // The shapes over the line of sizes; each in a place half again as wide as high, the arrow between them.
    const float shapeH = std::floor(float(ch) - line - std::round(line / 3));
    const float slotW = std::round(shapeH * 1.6f), arrowW = std::round(shapeH * 0.9f);
    const D2D1_RECT_F leftSlot{stroke, stroke, slotW - stroke, shapeH - stroke};
    const D2D1_RECT_F rightSlot{slotW + arrowW + stroke, stroke, 2 * slotW + arrowW - stroke, shapeH - stroke};
    // w x h as large as it fits in `in`, in its middle, on whole pixels.
    const auto fit = [](double w, double h, const D2D1_RECT_F& in) {
        const double s = std::min((in.right - in.left) / w, (in.bottom - in.top) / h);
        const float fw = float(std::max(3.0, std::round(w * s))), fh = float(std::max(3.0, std::round(h * s)));
        const float x = std::round(in.left + (in.right - in.left - fw) / 2), y = std::round(in.top + (in.bottom - in.top - fh) / 2);
        return D2D1::RectF(x, y, x + fw, y + fh);
    };
    const auto color = [](COLORREF c) { return D2D1::ColorF(GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f); };

    const SizeResult& r = ask.shown;
    const bool sized = r.width && r.height;
    const double W = ask.width, H = ask.height, radius = 0.3 * std::min(W, H);
    const D2D1_RECT_F src = fit(W, H, leftSlot);
    D2D1_RECT_F result{}, box{};  // box: Fit inside's, when it is larger than the result
    bool hasBox = false;
    if (sized && r.box && !r.cropW && !r.stretched && (r.width != r.boxW || r.height != r.boxH)) {
        box = fit(r.boxW, r.boxH, rightSlot);
        const double s = (box.right - box.left) / r.boxW;
        const float fw = float(std::max(3.0, std::round(r.width * s))), fh = float(std::max(3.0, std::round(r.height * s)));
        const float x = std::round((box.left + box.right - fw) / 2), y = std::round((box.top + box.bottom - fh) / 2);
        result = D2D1::RectF(x, y, x + fw, y + fh);
        hasBox = true;
    } else if (sized) {
        result = fit(r.width, r.height, rightSlot);
    }

    ID2D1DCRenderTarget* rt = nullptr;
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);  // a unit: a pixel
    ID2D1SolidColorBrush *accent = nullptr, *ink = nullptr, *face = nullptr;
    ID2D1StrokeStyle* dash = nullptr;
    if (factory && SUCCEEDED(factory->CreateDCRenderTarget(&props, &rt)) && SUCCEEDED(rt->BindDC(dc, &all)) &&
        SUCCEEDED(rt->CreateSolidColorBrush(color(GetSysColor(COLOR_HOTLIGHT)), &accent)) &&
        SUCCEEDED(rt->CreateSolidColorBrush(color(GetSysColor(COLOR_BTNTEXT)), &ink)) &&
        SUCCEEDED(rt->CreateSolidColorBrush(color(GetSysColor(COLOR_BTNFACE)), &face))) {
        const float dashes[] = {3, 2};
        factory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                                                               D2D1_LINE_JOIN_MITER, 10, D2D1_DASH_STYLE_CUSTOM),
                                   dashes, UINT32(std::size(dashes)), &dash);
        // A frame drawn inside r, on whole pixels.
        const auto frame = [&](const D2D1_RECT_F& f, ID2D1Brush* b, ID2D1StrokeStyle* style = nullptr) {
            const float h = stroke / 2;
            rt->DrawRectangle(D2D1::RectF(f.left + h, f.top + h, f.right - h, f.bottom - h), b, stroke, style);
        };
        // The circle of the image's middle, in the picture of the part (x, y) w x h of the image drawn as `to`.
        const auto circle = [&](double x, double y, double w, double h, const D2D1_RECT_F& to) {
            const double sx = (to.right - to.left) / w, sy = (to.bottom - to.top) / h;
            const D2D1_ELLIPSE e = D2D1::Ellipse(D2D1::Point2F(float(to.left + (W / 2 - x) * sx), float(to.top + (H / 2 - y) * sy)),
                                                 float(radius * sx), float(radius * sy));
            rt->PushAxisAlignedClip(to, D2D1_ANTIALIAS_MODE_ALIASED);
            accent->SetOpacity(0.28f);
            rt->FillEllipse(e, accent);
            accent->SetOpacity(1);
            rt->DrawEllipse(e, accent, stroke);
            rt->PopAxisAlignedClip();
        };
        rt->BeginDraw();
        rt->Clear(color(GetSysColor(COLOR_BTNFACE)));

        // The image; with Crop to fill, the part kept.
        D2D1_RECT_F kept = src;
        if (sized && r.cropW && r.cropH) {
            const double sx = (src.right - src.left) / W, sy = (src.bottom - src.top) / H;
            kept = D2D1::RectF(std::round(float(src.left + r.cropX * sx)), std::round(float(src.top + r.cropY * sy)),
                               std::round(float(src.left + (r.cropX + r.cropW) * sx)), std::round(float(src.top + (r.cropY + r.cropH) * sy)));
        }
        accent->SetOpacity(0.14f);
        rt->FillRectangle(kept, accent);
        circle(0, 0, W, H, src);
        // The parts cut off: gray, hatched, over the image.
        const D2D1_RECT_F cuts[] = {{src.left, src.top, src.right, kept.top}, {src.left, kept.bottom, src.right, src.bottom},
                                    {src.left, src.top, kept.left, src.bottom}, {kept.right, src.top, src.right, src.bottom}};
        for (const D2D1_RECT_F& c : cuts) {
            if (c.right - c.left < 1 || c.bottom - c.top < 1) continue;
            rt->PushAxisAlignedClip(c, D2D1_ANTIALIAS_MODE_ALIASED);
            face->SetOpacity(0.75f);
            rt->FillRectangle(c, face);
            ink->SetOpacity(0.35f);
            const float step = 4 * stroke, span = src.bottom - src.top;
            for (float x = src.left - span; x < src.right; x += step)
                rt->DrawLine(D2D1::Point2F(x, src.bottom), D2D1::Point2F(x + span, src.top), ink, stroke * 0.75f);
            rt->PopAxisAlignedClip();
        }
        ink->SetOpacity(0.55f);
        frame(src, ink);
        if (sized && r.cropW) frame(kept, accent);

        if (sized) {
            // The arrow, in the middle of the gap.
            const float y = std::round(shapeH / 2) + 0.5f, x0 = slotW + arrowW * 0.22f, x1 = slotW + arrowW * 0.78f, head = arrowW * 0.14f;
            ink->SetOpacity(0.6f);
            rt->DrawLine(D2D1::Point2F(x0, y), D2D1::Point2F(x1, y), ink, stroke);
            rt->DrawLine(D2D1::Point2F(x1 - head, y - head), D2D1::Point2F(x1, y), ink, stroke);
            rt->DrawLine(D2D1::Point2F(x1 - head, y + head), D2D1::Point2F(x1, y), ink, stroke);
            // The result: the part kept (or all of the image) as large as the result is drawn.
            if (hasBox) {
                ink->SetOpacity(0.5f);
                frame(box, ink, dash);
            }
            accent->SetOpacity(0.14f);
            rt->FillRectangle(result, accent);
            if (r.cropW && r.cropH) circle(r.cropX, r.cropY, r.cropW, r.cropH, result);
            else circle(0, 0, W, H, result);
            accent->SetOpacity(1);
            frame(result, accent);
        }
        rt->EndDraw();
    }
    if (dash) dash->Release();
    if (face) face->Release();
    if (ink) ink->Release();
    if (accent) accent->Release();
    if (rt) rt->Release();

    // Under each shape its size, in the dialog's font.
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    const auto label = [&](float centre, uint32_t w, uint32_t h) {
        const std::wstring t = std::to_wstring(w) + L" \u00D7 " + std::to_wstring(h);
        RECT tr{LONG(centre - slotW / 2 - arrowW / 2), LONG(ch - line), LONG(centre + slotW / 2 + arrowW / 2), ch};
        DrawTextW(dc, t.c_str(), int(t.size()), &tr, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
    };
    label(slotW / 2, ask.width, ask.height);
    if (sized) label(slotW + arrowW + slotW / 2, r.width, r.height);

    BitBlt(di.hDC, di.rcItem.left, di.rcItem.top, cw, ch, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

}  // namespace

namespace {

// res/deneb.rc: Save as. The size's fields, options, picture and note have the ids ShowSizeNote and DrawSizePreview know
// (kFolderCombo, kSize*); the lines between the parts are rules of their own.
constexpr int kSaveDialog = 104, kSaveWhere = 1003, kSaveName = 1020, kSaveTypeLabel = 1021, kSaveType = 1022,
              kSaveQualityLabel = 1023, kSaveQuality = 1024, kSaveAdjustLabel = 1025, kSaveInPixels = 1026, kSaveInXmp = 1027,
              kSaveSizeLabel = 1028, kSaveSummary = 1029, kSaveNameLabel = 1030, kSaveRule1 = 1031, kSaveRule2 = 1032,
              kSaveAdjustNote = 1033, kSaveRule3 = 1034, kSaveRule4 = 1035, kSaveSize = 1036, kSaveFolder = 1037, kSaveRule0 = 1038,
              kSaveTurnLabel = 1042, kSaveInTag = 1043, kSaveTurnPixels = 1044, kSaveTurnNote = 1045, kSaveRuleTurn = 1046;

// The type a name's extension says (0: none Deneb writes), and the extension a type gets.
UINT TypeOfExtension(const std::wstring& ext)
{
    if (IsJpegName(ext)) return kTypeJpeg;
    if (ext == L"png") return kTypePng;
    if (ext == L"tif" || ext == L"tiff") return kTypeTiff;
    if (ext == L"jph") return kTypeJph;
    if (ext == L"webp") return kTypeWebp;
    if (ext == L"jxl") return kTypeJxl;
    if (ext == L"bmp") return kTypeBmp;
    return 0;
}

const wchar_t* ExtensionOfType(UINT type)
{
    switch (type) {
    case kTypeTiff: return L"tif";
    case kTypeJph: return L"jph";
    case kTypeJpeg: return L"jpg";
    case kTypeWebp: return L"webp";
    case kTypeJxl: return L"jxl";
    case kTypeBmp: return L"bmp";
    default: return L"png";
    }
}

// The top of Save's and Save as's dialogs, as F7's: an icon (a glyph, blue as Windows marks what a dialog is about) at
// the left and beside it three lines: the file's name (semibold), its size, its folder (the middle of a long path
// left out, so its end shows). The icon and the font are made here and freed after the dialog (Free).
struct Header {
    HICON icon = nullptr;
    HFONT bold = nullptr;
    void Free()
    {
        if (icon) DestroyIcon(icon);
        if (bold) DeleteObject(bold);
        icon = nullptr;
        bold = nullptr;
    }
};

void PlaceHeader(HWND dlg, wchar_t glyph, const std::wstring& name, const std::wstring& size, const std::wstring& folder, Header& h)
{
    RECT u{7, 0, 4, 0};  // the margin, a gap
    MapDialogRect(dlg, &u);
    const int mx = u.left, gapX = u.right;
    const int iconPx = MulDiv(32, int(GetDpiForWindow(dlg)), 96);
    RECT client{};
    GetClientRect(dlg, &client);
    const int x0 = mx + iconPx + 2 * gapX;
    int top = INT_MAX, bottom = 0;
    for (int id : {kSaveWhere, kSaveSize, kSaveFolder}) {
        const HWND c = GetDlgItem(dlg, id);
        RECT r{};
        GetWindowRect(c, &r);
        MapWindowPoints(nullptr, dlg, reinterpret_cast<POINT*>(&r), 2);
        top = std::min(top, int(r.top));
        bottom = std::max(bottom, int(r.bottom));
        SetWindowPos(c, nullptr, x0, r.top, client.right - mx - x0, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    SetDlgItemTextW(dlg, kSaveWhere, name.c_str());
    SetDlgItemTextW(dlg, kSaveSize, size.c_str());
    SetDlgItemTextW(dlg, kSaveFolder, folder.c_str());
    const HWND icon = GetDlgItem(dlg, kFolderIcon);
    h.icon = GlyphIcon(glyph, iconPx, GetSysColor(COLOR_HOTLIGHT));
    if (h.icon) SendMessageW(icon, STM_SETICON, WPARAM(h.icon), 0);
    SetWindowPos(icon, nullptr, mx, (top + bottom - iconPx) / 2, iconPx, iconPx, SWP_NOZORDER | SWP_NOACTIVATE);
    LOGFONTW lf{};
    const HFONT font = HFONT(SendMessageW(dlg, WM_GETFONT, 0, 0));
    if (font && GetObjectW(font, sizeof(lf), &lf)) {
        lf.lfWeight = FW_SEMIBOLD;
        h.bold = CreateFontIndirectW(&lf);
        if (h.bold) SendDlgItemMessageW(dlg, kSaveWhere, WM_SETFONT, WPARAM(h.bold), FALSE);
    }
}

// A text's control made as high as the longest of texts takes at its width (one line at least); the controls under
// it move by as much, and the dialog's bottom with them.
void FitText(HWND dlg, int id, std::initializer_list<std::wstring> texts)
{
    const HWND c = GetDlgItem(dlg, id);
    RECT r{};
    GetWindowRect(c, &r);
    MapWindowPoints(nullptr, dlg, reinterpret_cast<POINT*>(&r), 2);
    const HDC dc = GetDC(c);
    const HGDIOBJ was = SelectObject(dc, HFONT(SendMessageW(c, WM_GETFONT, 0, 0)));
    int h = 0;
    for (const std::wstring& t : texts) {
        RECT m{0, 0, r.right - r.left, 0};
        DrawTextW(dc, t.empty() ? L"X" : t.c_str(), -1, &m, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
        h = std::max(h, int(m.bottom));
    }
    SelectObject(dc, was);
    ReleaseDC(c, dc);
    const int delta = h - (r.bottom - r.top);
    if (!delta) return;
    SetWindowPos(c, nullptr, 0, 0, r.right - r.left, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    for (HWND k = GetWindow(dlg, GW_CHILD); k; k = GetWindow(k, GW_HWNDNEXT)) {
        RECT kr{};
        GetWindowRect(k, &kr);
        MapWindowPoints(nullptr, dlg, reinterpret_cast<POINT*>(&kr), 2);
        if (k != c && kr.top >= r.bottom) SetWindowPos(k, nullptr, kr.left, kr.top + delta, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    RECT win{};
    GetWindowRect(dlg, &win);
    SetWindowPos(dlg, nullptr, 0, 0, win.right - win.left, win.bottom - win.top + delta, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// The parts of a dialog one under the other: the controls of each, top to bottom, and whether it is wanted.
using Rows = std::vector<std::pair<std::vector<int>, bool>>;
// Where every control is with all the parts there, and the dialog's height then (DropRows notes it at first).
struct AllRows {
    std::vector<std::pair<HWND, RECT>> at;
    int height = 0;
};

struct SaveAsk {
    std::wstring file, dims;            // the top's lines: the file's name, the size of what is saved
    std::wstring folder;                // where it goes: the file's own folder (the top's third line)
    std::wstring name;                  // in: the name proposed, no extension (the size goes after it); out: the one to write, with its extension
    std::wstring plain;                 // in: the one for the image as it is: with a number when that file is there
    UINT type = kTypePng;               // in and out: kTypePng .. kTypeWebp
    std::vector<UINT> types;            // the types offered (no JPEG or WebP for a float image)
    std::vector<uint32_t> qualities;    // the presets, and the setting when it is another number
    uint32_t quality = 90;              // in and out: JPEG's and WebP's
    bool lossless = false;              // in and out: WebP lossless (the first item of its list)
    bool turn = false;                  // the view is turned or flipped: where that goes is asked
    bool inTag = true;                  // in and out: in the orientation tag (when the type has one; JPH has not)
    bool adjust = false;                // an adjustment is applied: where it goes is asked
    bool xmpPossible = false;           // ... and it is of the whole image: it can be kept in the XMP
    bool inXmp = false;                 // in and out
    UINT copyType = 0;                  // nothing cut: the type of the file itself (a copy of it can do)
    bool jpegBlocks = false;            // a JPEG's own blocks can be cut (JpegCropPossible)
    SizeAsk size;                       // in and out: the size typed, its options, its picture
    bool sized = false;                 // the fields have another size than the image's, or none: the parts under them show
    std::wstring sizeSuffix;            // the "_800x600" the name was given (it follows the size while it is there)
    bool naming = false;                // the name is being set here, not typed
    Header header;
    AllRows rows;
};

std::wstring DlgText(HWND dlg, int id) { return ComboText(GetDlgItem(dlg, id)); }

UINT ChosenType(HWND dlg)
{
    const HWND box = GetDlgItem(dlg, kSaveType);
    const LRESULT at = SendMessageW(box, CB_GETCURSEL, 0, 0);
    return at < 0 ? kTypePng : UINT(SendMessageW(box, CB_GETITEMDATA, WPARAM(at), 0));
}

// The name as it will be written: trimmed (spaces, and dots at the end, as Windows drops them), with the type's
// extension when it has none Deneb writes. Empty, with why, when it cannot be a name.
std::wstring FinalName(const std::wstring& typed, UINT type, std::wstring& why)
{
    std::wstring name = typed;
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
    while (!name.empty() && name.front() == L' ') name.erase(0, 1);
    why.clear();
    if (name.empty()) {
        why = L"Type a name";
        return {};
    }
    if (name.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos) {
        why = L"A name cannot hold \\ / : * ? \" < > |";
        return {};
    }
    if (!TypeOfExtension(ExtensionOf(name))) name += std::wstring(L".") + ExtensionOfType(type);
    return name;
}

// The size the name carries while it is the one given: _800x600 for what the fields make now (none for the image as it
// is; as it was while they have no size).
std::wstring SizeSuffix(const SaveAsk& ask)
{
    if (ask.size.blank || (ask.sized && !ask.size.shown.width)) return ask.sizeSuffix;
    if (!ask.size.Changes()) return {};
    return L"_" + std::to_wstring(ask.size.shown.width) + L"x" + std::to_wstring(ask.size.shown.height);
}

// The name in the box set here (the type's extension, the size): the part before the extension selected when asked,
// as Rename does, else the selection kept.
void SetName(HWND dlg, SaveAsk& ask, const std::wstring& name, bool select)
{
    const HWND edit = GetDlgItem(dlg, kSaveName);
    DWORD from = 0, to = 0;
    SendMessageW(edit, EM_GETSEL, WPARAM(&from), LPARAM(&to));
    ask.naming = true;
    SetWindowTextW(edit, name.c_str());
    ask.naming = false;
    const size_t dot = name.find_last_of(L'.');
    const LPARAM stem = dot == std::wstring::npos || dot == 0 ? LPARAM(name.size()) : LPARAM(dot);
    if (select) SendMessageW(edit, EM_SETSEL, 0, stem);
    else SendMessageW(edit, EM_SETSEL, std::min<WPARAM>(from, WPARAM(stem)), std::min<LPARAM>(LPARAM(to), stem));
}

// The parts not wanted (the size's options while the image stays as it is, where an adjustment goes when there is none)
// are hidden and those under them go up; the dialog gets shorter by as much. Wanted again, they are back (enabled: what
// each choice allows is set after this).
void DropRows(HWND dlg, const Rows& rows, AllRows& all)
{
    const bool first = all.at.empty(), seen = IsWindowVisible(dlg) != FALSE;
    if (first) {
        for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
            RECT r{};
            GetWindowRect(c, &r);
            MapWindowPoints(nullptr, dlg, reinterpret_cast<POINT*>(&r), 2);
            all.at.emplace_back(c, r);
        }
        RECT win{};
        GetWindowRect(dlg, &win);
        all.height = win.bottom - win.top;
    }
    // Drawn once, when all are in their places. (Not before it is shown: redrawing on again would show it.)
    if (seen) SendMessageW(dlg, WM_SETREDRAW, FALSE, 0);
    const auto home = [&](int id) {
        const HWND c = GetDlgItem(dlg, id);
        for (const auto& [w, r] : all.at)
            if (w == c) return r;
        return RECT{};
    };
    std::vector<int> tops;
    for (const auto& row : rows) {
        int top = INT_MAX;
        for (int id : row.first) top = std::min(top, int(home(id).top));
        tops.push_back(top);
    }
    int shift = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        for (int id : rows[i].first) {
            const HWND c = GetDlgItem(dlg, id);
            if (!rows[i].second) {
                ShowWindow(c, SW_HIDE);
                EnableWindow(c, FALSE);
                continue;
            }
            if (!(GetWindowLongPtrW(c, GWL_STYLE) & WS_VISIBLE)) {
                EnableWindow(c, TRUE);
                ShowWindow(c, SW_SHOWNA);
            }
            const RECT r = home(id);
            SetWindowPos(c, nullptr, r.left, r.top - shift, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (!rows[i].second && i + 1 < rows.size()) shift += tops[i + 1] - tops[i];
    }
    if (seen) SendMessageW(dlg, WM_SETREDRAW, TRUE, 0);
    RECT win{};
    GetWindowRect(dlg, &win);
    SetWindowPos(dlg, nullptr, 0, 0, win.right - win.left, all.height - shift, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (seen) RedrawWindow(dlg, nullptr, nullptr, RDW_ERASE | RDW_FRAME | RDW_INVALIDATE | RDW_ALLCHILDREN);
}

// Save as's parts: the size's options, picture and note while it is another than the image's, and where a turn and an
// adjustment go when there are.
void PlaceParts(HWND dlg, SaveAsk& ask)
{
    DropRows(dlg, {{{kFolderIcon, kSaveWhere, kSaveSize, kSaveFolder}, true},
                   {{kSaveRule0}, true},
                   {{kSaveNameLabel, kSaveName}, true},
                   {{kSaveRule1}, true},
                   {{kSaveSizeLabel, kFolderCombo, kSizeW, kSizeLink, kSizeH, kSizeOpen, kSizePercent, kSizeClose}, true},
                   {{kEnlargeLabel, kEnlargeUse, kEnlarge}, ask.size.upscaler},
                   {{kEnlargeNote}, ask.size.upscaler},
                   {{kSizeFitLabel, kSizeFitCrop, kSizeFitStretch, kSizeFitInside}, ask.sized},
                   {{kSizePreview}, ask.sized},
                   {{kSizeNote}, ask.sized},
                   {{kSaveRule2}, true},
                   {{kSaveTurnLabel, kSaveInTag, kSaveTurnPixels}, ask.turn},
                   {{kSaveTurnNote}, ask.turn},
                   {{kSaveRuleTurn}, ask.turn},
                   {{kSaveAdjustLabel, kSaveInXmp, kSaveInPixels}, ask.adjust},
                   {{kSaveAdjustNote}, ask.adjust},
                   {{kSaveRule3}, ask.adjust},
                   {{kSaveTypeLabel, kSaveType, kSaveQualityLabel, kSaveQuality}, true},
                   {{kSaveSummary}, true},
                   {{kSaveRule4}, true},
                   {{IDOK, IDCANCEL}, true}}, ask.rows);
}

// The dialog inside the work area of its monitor, moved up (and left) as far as it takes.
void KeepOnMonitor(HWND dlg)
{
    MONITORINFO mi{sizeof(mi)};
    RECT r{};
    GetWindowRect(dlg, &r);
    if (!GetMonitorInfoW(MonitorFromWindow(dlg, MONITOR_DEFAULTTONEAREST), &mi)) return;
    const int x = std::max(std::min(r.left, mi.rcWork.right - (r.right - r.left)), mi.rcWork.left);
    const int y = std::max(std::min(r.top, mi.rcWork.bottom - (r.bottom - r.top)), mi.rcWork.top);
    if (x != r.left || y != r.top) SetWindowPos(dlg, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// The first line of the size's list: the image as it is.
std::wstring AsItIs(const SaveAsk& ask)
{
    return L"As it is (" + std::to_wstring(ask.size.width) + L" \u00D7 " + std::to_wstring(ask.size.height) + L")";
}

// After any change: what the turn's and the adjustment's choices do, the quality box for the types encoded at one,
// the line under it (what is written, a file of that name already there), and Save for a name (and a size) that can
// be. With another size than the image's its options, its picture and its note show, and the dialog is as much higher.
void UpdateSave(HWND dlg, SaveAsk& ask)
{
    const UINT type = ChosenType(dlg);
    const bool tagType = type != kTypeJph && type != kTypeBmp && type != kTypeJxl;  // (JPH and BMP have no tag; a JPEG XL's pixels are turned)
    const bool inTag = ask.turn && tagType && ask.inTag;
    if (ask.turn) {
        // JPH and BMP have no tag, a JPEG XL's pixels are turned: the choice made stays for the other types.
        EnableWindow(GetDlgItem(dlg, kSaveInTag), tagType);
        CheckRadioButton(dlg, kSaveInTag, kSaveTurnPixels, inTag ? kSaveInTag : kSaveTurnPixels);
        const bool jpegType = type == kTypeJpeg || type == kTypeJpegCrop;
        const std::wstring tagged = type == kTypePng ? L"PNG" : type == kTypeTiff ? L"TIFF" : L"WebP";
        SetDlgItemTextW(dlg, kSaveTurnNote,
                        (!tagType   ? std::wstring(type == kTypeJxl ? L"Deneb turns the pixels of a JPEG XL: its orientation tag is left as it is."
                                                                                     : std::wstring(type == kTypeBmp ? L"BMP" : L"JPH") + L" has no orientation tag: the pixels are turned.")
                         : !inTag   ? std::wstring(L"The pixels turned: every program shows them so.")
                         : jpegType ? std::wstring(L"The pixels stay as they are, the EXIF orientation tag turns the image: "
                                                   L"Deneb and other programs follow it.")
                                    : L"The pixels stay as they are, the orientation tag turns the image: Deneb follows it; "
                                      L"some programs do not read it in a " + tagged + L".")
                            .c_str());
    }
    const bool inXmp = ask.adjust && IsDlgButtonChecked(dlg, kSaveInXmp) == BST_CHECKED;
    const bool pixelsAsTheyAre = (!ask.adjust || inXmp) && (!ask.turn || inTag);
    if (ask.adjust) {
        SetDlgItemTextW(dlg, kSaveAdjustNote,
                        !ask.xmpPossible ? L"An adjustment of a region goes into the pixels only."
                        : inXmp ? L"The pixels stay as they are, the adjustment goes into the file's XMP: Deneb applies it, "
                                  L"other programs show the image without it."
                                : L"The adjustment in the pixels: every program shows it.");
    }
    // What the fields make. While one of them is empty the parts stay as they are: a size is being typed.
    std::wstring norm, sizeWhy = L"Type a size";
    ask.size.shown = {};
    if (!ask.size.blank && !ask.size.typed.empty() &&
        !ParseSize(ask.size.typed, ask.size.width, ask.size.height, CheckedFit(dlg), ask.size.shown, norm, sizeWhy))
        ask.size.shown = {};
    const bool sizeOk = !ask.size.blank && (ask.size.typed.empty() || ask.size.shown.width);
    const bool sized = ask.size.blank ? ask.sized : !sizeOk || ask.size.Changes();
    if (ask.sized != sized) {
        ask.sized = sized;
        PlaceParts(dlg, ask);
        KeepOnMonitor(dlg);
    }
    if (ask.sized) {
        if (ask.size.askUpscaler) ask.size.upscalerNot = ask.size.askUpscaler();
        ask.size.askUpscaler = nullptr;
        ShowSizeNote(dlg, ask.size, sizeWhy);
    }
    ShowEnlarge(dlg, ask.size, ask.sized);
    const bool resized = ask.size.Changes();
    const bool copy = !resized && pixelsAsTheyAre && ask.copyType && type == ask.copyType;
    const bool blocks = !copy && !resized && pixelsAsTheyAre && ask.jpegBlocks && type == kTypeJpeg;
    const bool lossy = (type == kTypeJpeg || type == kTypeWebp || type == kTypeJxl) && !copy && !blocks;  // the quality's box
    EnableWindow(GetDlgItem(dlg, kSaveQualityLabel), lossy);
    EnableWindow(GetDlgItem(dlg, kSaveQuality), lossy);
    std::wstring why;
    const std::wstring name = FinalName(DlgText(dlg, kSaveName), type, why);
    std::wstring text;
    if (name.empty() || !sizeOk) {
        text = name.empty() ? why : sizeWhy;
    } else {
        static const wchar_t* const kNames[] = {L"", L"PNG", L"TIFF", L"JPH (HTJ2K)", L"JPEG", L"WebP", L"JPEG XL", L"BMP"};
        if (copy) {
            text = inTag ? L"The file's pixels as they are, turned by its orientation tag: nothing encoded again"
                         : L"A copy of the file: nothing encoded again";
        } else if (blocks) {
            text = inTag ? L"JPEG: the file's own blocks, cut without loss, turned by the EXIF tag" : L"JPEG: the file's own blocks, cut without loss";
        } else if (lossy) {
            const HWND box = GetDlgItem(dlg, kSaveQuality);
            const LRESULT at = SendMessageW(box, CB_GETCURSEL, 0, 0);
            const uint32_t q = at < 0 ? ask.quality : uint32_t(SendMessageW(box, CB_GETITEMDATA, WPARAM(at), 0));
            text = std::wstring(kNames[type]) + (q ? L" at quality " + std::to_wstring(q) : std::wstring(L", lossless"));
        } else {
            text = std::wstring(kNames[type]) + (type == kTypeBmp ? L", 8-bit" : L", lossless");
        }
        if (inTag && !copy && !blocks) text += L", turned by its orientation tag";
        const std::wstring path = ask.folder + L"\\" + name;
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) text += L"\n" + name + L" is there already: Save replaces it";
    }
    SetDlgItemTextW(dlg, kSaveSummary, text.c_str());
    EnableWindow(GetDlgItem(dlg, IDOK), !name.empty() && sizeOk);
}

// The size typed, taken from the list or made another way: its parts and the line on what is written, and the name given
// follows it, photo_2 as it is and photo_800x600 in another size. A name typed stays; of one that still ends with the
// size given only that changes.
void SizeChanged(HWND dlg, SaveAsk& ask)
{
    UpdateSave(dlg, ask);
    const std::wstring was = ask.sizeSuffix, now = SizeSuffix(ask);
    if (now == was) return;
    ask.sizeSuffix = now;
    const std::wstring name = DlgText(dlg, kSaveName), ext = ExtensionOf(name);
    std::wstring stem = ext.empty() ? name : name.substr(0, name.size() - ext.size() - 1);
    const auto given = [&](const std::wstring& suffix) { return suffix.empty() ? ask.plain : ask.name + suffix; };
    if (!was.empty() && stem != given(was) && stem.size() > was.size() && stem.compare(stem.size() - was.size(), std::wstring::npos, was) == 0)
        ask.name = ask.plain = stem.substr(0, stem.size() - was.size());  // another name typed before the size: the one given from now on
    if (stem != given(was)) return;
    stem = given(now);
    SetName(dlg, ask, stem + (ext.empty() ? L"" : L"." + ext), false);
}

// Save as's dialog, in parts one under the other: the file name, as Rename asks it (the part before the extension
// selected; it goes in the folder of the file on screen); the size (the image's own until another is typed or taken from
// the list: then what to do when the ratio differs, a picture and a note are under it) and what enlarges it;
// where a turn goes and where an adjustment goes, when there are; the type and its quality, and a line on what is written; Save and
// Cancel.
INT_PTR CALLBACK SaveAsProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        SaveAsk& ask = *reinterpret_cast<SaveAsk*>(lp);
        PlaceHeader(dlg, L'\uE792', ask.file, ask.dims, ask.folder, ask.header);
        // The types and the qualities of the first; where the adjustment goes.
        const HWND types = GetDlgItem(dlg, kSaveType);
        for (UINT t : ask.types) {
            const LRESULT at = SendMessageW(types, CB_ADDSTRING, 0, LPARAM(kTypeNames[t]));
            SendMessageW(types, CB_SETITEMDATA, WPARAM(at), LPARAM(t));
            if (t == ask.type) SendMessageW(types, CB_SETCURSEL, WPARAM(at), 0);
        }
        if (SendMessageW(types, CB_GETCURSEL, 0, 0) < 0) SendMessageW(types, CB_SETCURSEL, 0, 0);
        FillQualities(GetDlgItem(dlg, kSaveQuality), ChosenType(dlg), ask.qualities, ask.quality, ask.lossless);
        CheckRadioButton(dlg, kSaveInPixels, kSaveInXmp, ask.xmpPossible && ask.inXmp ? kSaveInXmp : kSaveInPixels);
        if (!ask.xmpPossible) EnableWindow(GetDlgItem(dlg, kSaveInXmp), FALSE);
        // The size: the image's own in the fields; the list has that first, then the sizes used.
        CheckRadioButton(dlg, kSizeFitCrop, kSizeFitInside,
                         ask.size.fit == ResizeFit::Stretch ? kSizeFitStretch : ask.size.fit == ResizeFit::Inside ? kSizeFitInside : kSizeFitCrop);
        FillEnlarge(dlg, ask.size.enlarge);
        FillSizeList(dlg, ask.size, AsItIs(ask));
        LayOutSizeFields(dlg, ask.size);
        FillSizeFields(dlg, ask.size, 0);
        ShowSizeLink(dlg, ask.size);
        const HWND edit = GetDlgItem(dlg, kSaveName);
        SendMessageW(edit, EM_LIMITTEXT, 255, 0);  // the longest name a folder takes
        SetName(dlg, ask, ask.plain + L"." + ExtensionOfType(ChosenType(dlg)), true);
        // Over the middle of the window, and as high up as it must be for the size's parts to have their place under it.
        ask.sized = true;
        PlaceParts(dlg, ask);
        RECT owner{}, me{};
        GetWindowRect(GetWindow(dlg, GW_OWNER), &owner);
        GetWindowRect(dlg, &me);
        const int high = me.bottom - me.top;
        ask.sized = false;
        PlaceParts(dlg, ask);
        GetWindowRect(dlg, &me);
        SetWindowPos(dlg, nullptr, (owner.left + owner.right - (me.right - me.left)) / 2,
                     (owner.top + owner.bottom - (me.bottom - me.top)) / 2, me.right - me.left, high, SWP_NOZORDER | SWP_NOACTIVATE);
        KeepOnMonitor(dlg);
        SetWindowPos(dlg, nullptr, 0, 0, me.right - me.left, me.bottom - me.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        UpdateSave(dlg, ask);
        SetFocus(edit);
        return FALSE;  // the focus is set
    }
    case WM_DRAWITEM: {
        const auto* ask = reinterpret_cast<const SaveAsk*>(GetWindowLongPtrW(dlg, DWLP_USER));
        if ((wp != kSizePreview && wp != kSizeLink) || !ask) break;
        const DRAWITEMSTRUCT& di = *reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
        if (wp == kSizeLink) DrawSizeLink(di, ask->size);
        else DrawSizePreview(di, ask->size);
        return TRUE;
    }
    case WM_CTLCOLORSTATIC: {  // the words between the size's fields: on white, as the fields
        const int id = GetDlgCtrlID(HWND(lp));
        if (id != kSizeOpen && id != kSizeClose) break;
        SetBkColor(HDC(wp), GetSysColor(COLOR_WINDOW));
        SetTextColor(HDC(wp), GetSysColor(COLOR_WINDOWTEXT));
        return INT_PTR(GetSysColorBrush(COLOR_WINDOW));
    }
    case kSizePicked: {  // a line of the size's list taken, and the list closed: none is chosen, so each can be taken again
        auto* ask = reinterpret_cast<SaveAsk*>(GetWindowLongPtrW(dlg, DWLP_USER));
        const LRESULT at = SendDlgItemMessageW(dlg, kFolderCombo, CB_GETCURSEL, 0, 0);
        SendDlgItemMessageW(dlg, kFolderCombo, CB_SETCURSEL, WPARAM(-1), 0);
        if (!ask || at < 0) return TRUE;
        TakeSizeLine(dlg, ask->size, size_t(at));
        SizeChanged(dlg, *ask);
        return TRUE;
    }
    case kSizeListClosed:  // the keys go back to the fields
        if (IsChild(GetDlgItem(dlg, kFolderCombo), GetFocus()) || GetFocus() == GetDlgItem(dlg, kFolderCombo)) FocusSizeField(dlg, kSizeW);
        return TRUE;
    case WM_COMMAND: {
        auto* p = reinterpret_cast<SaveAsk*>(GetWindowLongPtrW(dlg, DWLP_USER));
        if (!p) break;
        SaveAsk& ask = *p;
        const int id = LOWORD(wp), code = HIWORD(wp);
        if (id == kSaveName && code == EN_CHANGE) {
            // A name typed with an extension Deneb writes: the type follows it.
            if (!ask.naming) {
                const UINT t = TypeOfExtension(ExtensionOf(DlgText(dlg, kSaveName)));
                const HWND types = GetDlgItem(dlg, kSaveType);
                for (int i = 0, n = int(SendMessageW(types, CB_GETCOUNT, 0, 0)); t && t != ChosenType(dlg) && i < n; ++i)
                    if (UINT(SendMessageW(types, CB_GETITEMDATA, WPARAM(i), 0)) == t) {
                        SendMessageW(types, CB_SETCURSEL, WPARAM(i), 0);
                        FillQualities(GetDlgItem(dlg, kSaveQuality), t, ask.qualities, ask.quality, ask.lossless);
                    }
            }
            UpdateSave(dlg, ask);
            return TRUE;
        }
        if (id == kSaveType && code == CBN_SELCHANGE) {
            // Another type: its qualities, and the name's extension follows it.
            FillQualities(GetDlgItem(dlg, kSaveQuality), ChosenType(dlg), ask.qualities, ask.quality, ask.lossless);
            const std::wstring name = DlgText(dlg, kSaveName);
            const std::wstring ext = ExtensionOf(name);
            std::wstring stem = TypeOfExtension(ext) ? name.substr(0, name.size() - ext.size() - 1) : name;
            while (!stem.empty() && stem.back() == L'.') stem.pop_back();
            SetName(dlg, ask, stem + L"." + ExtensionOfType(ChosenType(dlg)), false);
            UpdateSave(dlg, ask);
            return TRUE;
        }
        if (id == kSaveQuality && code == CBN_SELCHANGE) {
            // The choice is kept while the type changes: a quality for JPEG and WebP, lossless for WebP.
            const HWND box = GetDlgItem(dlg, kSaveQuality);
            const LRESULT at = SendMessageW(box, CB_GETCURSEL, 0, 0);
            const uint32_t q = at < 0 ? ask.quality : uint32_t(SendMessageW(box, CB_GETITEMDATA, WPARAM(at), 0));
            if (q) ask.quality = q;
            ask.lossless = !q;
            UpdateSave(dlg, ask);
            return TRUE;
        }
        if (((id == kSaveInPixels || id == kSaveInXmp || id == kEnlargeUse) && code == BN_CLICKED) || (id == kEnlarge && code == CBN_SELCHANGE)) {
            UpdateSave(dlg, ask);
            return TRUE;
        }
        if ((id == kSaveInTag || id == kSaveTurnPixels) && code == BN_CLICKED) {
            ask.inTag = id == kSaveInTag;
            UpdateSave(dlg, ask);
            return TRUE;
        }
        if (id == kSizeW || id == kSizeH || id == kSizePercent) {
            if (code == EN_CHANGE && !ask.size.filling) {
                SizeFieldTyped(dlg, ask.size, id);
                SizeChanged(dlg, ask);
            } else if (code == EN_KILLFOCUS && ask.size.blank) {  // left empty: what it was before
                ask.size.blank = false;
                FillSizeFields(dlg, ask.size, 0);
                SizeChanged(dlg, ask);
            }
            if (code == EN_SETFOCUS || code == EN_KILLFOCUS) InvalidateRect(GetDlgItem(dlg, kFolderCombo), nullptr, FALSE);
            return TRUE;
        }
        if (id == kSizeLink) {
            if (code == BN_CLICKED || code == BN_DBLCLK) {  // (a second click soon after the first one counts too)
                ToggleSizeLink(dlg, ask.size);
                SizeChanged(dlg, ask);
            } else if (code == BN_SETFOCUS || code == BN_KILLFOCUS) {
                InvalidateRect(GetDlgItem(dlg, kFolderCombo), nullptr, FALSE);
            }
            return TRUE;
        }
        if (id == kFolderCombo) {  // the size's list: the box has its line only after these
            if (code == CBN_SELENDOK) PostMessageW(dlg, kSizePicked, 0, 0);
            else if (code == CBN_CLOSEUP) PostMessageW(dlg, kSizeListClosed, 0, 0);
            return TRUE;
        }
        if ((id == kSizeFitCrop || id == kSizeFitStretch || id == kSizeFitInside) && code == BN_CLICKED) {
            SizeChanged(dlg, ask);
            return TRUE;
        }
        if (id == IDOK) {
            std::wstring why;
            ask.type = ChosenType(dlg);
            ask.name = FinalName(DlgText(dlg, kSaveName), ask.type, why);
            if (ask.name.empty()) return TRUE;
            // The type of the extension typed (a .tiff is TIFF, whatever the list says).
            if (const UINT t = TypeOfExtension(ExtensionOf(ask.name))) ask.type = t;
            ask.inXmp = ask.adjust && IsDlgButtonChecked(dlg, kSaveInXmp) == BST_CHECKED;
            if (ask.size.blank) return TRUE;
            if (!ask.size.typed.empty()) {
                std::wstring norm;
                ask.size.fit = CheckedFit(dlg);
                if (!ParseSize(ask.size.typed, ask.size.width, ask.size.height, ask.size.fit, ask.size.result, norm, why)) return TRUE;
                ask.size.text = norm;
            }
            if (ask.size.upscaler) ask.size.enlarge = ChosenEnlarge(dlg);
            const std::wstring path = ask.folder + L"\\" + ask.name;
            if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                const std::wstring question = ask.name + L" is there already.\nReplace it?";
                if (MessageBoxW(dlg, question.c_str(), L"Save as", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return TRUE;
            }
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    }
    return FALSE;
}

}  // namespace

void App::SaveAs()
{
    const ImagePtr img = SelectionImage();
    if (save_ || !img) return;
    SaveAsk a;
    // In the folder of the file on screen (D: for a drive's root); an image from no file (pasted): in Pictures.
    a.file = currentPath_.empty() ? std::wstring(L"Image (no file)") : FileNameOf(currentPath_);
    a.folder = DirectoryOf(currentPath_);
    if (a.folder.empty()) {
        PWSTR pictures = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pictures))) a.folder = pictures;
        CoTaskMemFree(pictures);
    }
    a.size.width = img->width;
    a.size.height = img->height;
    if (OrientationSwaps(view_.orientation)) std::swap(a.size.width, a.size.height);
    a.dims = std::wstring(hasRoi_ ? L"The selection: " : original_ ? L"Cropped: " : L"") + std::to_wstring(a.size.width) + L" \u00D7 " +
             std::to_wstring(a.size.height) + L" px";
    // The name proposed: the file's, with what was done to it (the page, the part, the turn); a size typed in the dialog
    // goes after it there.
    std::wstring stem = currentPath_.empty() ? std::wstring(L"image") : StemOf(currentPath_);
    if (ExtensionOf(stem).size() && (ExtensionOf(currentPath_) == L"gz" || ExtensionOf(currentPath_) == L"zst")) stem = StemOf(stem);
    if (MultiPage()) stem += L"_p" + std::to_wstring(page_ + 1);
    if (hasRoi_) stem += L"_x" + std::to_wstring(roiX0_) + L"_y" + std::to_wstring(roiY0_) + L"_" + std::to_wstring(img->width) + L"x" + std::to_wstring(img->height);
    else if (original_) stem += L"_crop";
    static const wchar_t* const kTurned[9] = {L"", L"", L"_fh", L"_r180", L"_fv", L"_r90fh", L"_r90", L"_r270fh", L"_r270"};
    stem += kTurned[view_.orientation >= 1 && view_.orientation <= 8 ? view_.orientation : 1];
    a.name = stem;
    // The types: the one last saved here, else (none yet, or a float image, which JPEG, WebP, JPEG XL and BMP cannot hold) the
    // file's own when Deneb writes it, else PNG (TIFF for a float image).
    const bool isFloat = img->type == PixelType::F32;
    for (UINT t : {kTypePng, kTypeTiff, kTypeJph, kTypeJpeg, kTypeWebp, kTypeJxl, kTypeBmp})
        if (!isFloat || (t != kTypeJpeg && t != kTypeWebp && t != kTypeJxl && t != kTypeBmp)) a.types.push_back(t);
    const std::wstring file = ShownFile();
    const bool comic = IsComicName(file);  // (a page's own type is that of the picture in the book)
    const UINT own = TypeOfExtension(ExtensionOf(comic ? ComicPageName(file, ShownPage()) : file));
    const LastSaveType last = LoadSaveType();
    const UINT lastType = TypeOfExtension(last.ext);
    const auto offered = [&](UINT t) { return t && std::find(a.types.begin(), a.types.end(), t) != a.types.end(); };
    a.type = offered(lastType) ? lastType : offered(own) ? own : isFloat ? kTypeTiff : kTypePng;
    // A name of a file already there (the file itself, when nothing was cut or turned) gets a number: photo_2.jpg.
    // (Resized, the size in the name makes it another; one saved at that size before is asked about.)
    a.plain = stem;
    const std::wstring ending = std::wstring(L".") + ExtensionOfType(a.type);
    for (int n = 2; n < 1000 && GetFileAttributesW((a.folder + L"\\" + a.plain + ending).c_str()) != INVALID_FILE_ATTRIBUTES; ++n)
        a.plain = stem + L"_" + std::to_wstring(n);
    a.quality = settings_.saveQuality;
    a.qualities = QualityChoices(a.quality);
    a.lossless = LosslessWebp(original_ ? *original_ : *image_) || LosslessJxl(original_ ? *original_ : *image_) ||  // a lossless WebP or JPEG XL stays so, unless asked
                 (last.lossless && a.type == lastType);
    a.adjust = HasAdjustment();
    a.xmpPossible = AdjustInXmpPossible();
    a.inXmp = settings_.saveAsXmp;
    a.turn = view_.orientation != 1;
    if (!hasRoi_ && !original_ && !MultiPage() && ShownPage() == 0 && !image_->animated && !comic) a.copyType = own;
    a.jpegBlocks = JpegCropPossible();
    const RecentSizes recent = LoadRecentSizes();
    a.size.sizes = recent.sizes;
    a.size.fit = recent.fit;
    a.size.enlarge = recent.enlarge;
    a.size.upscaler = UpscalerInstalled();
    if (a.size.upscaler)
        a.size.askUpscaler = [&] { return MeasuredImage(*image_) ? ImageUpscaler::Not(*image_) : ImageUpscaler::Not(*img); };
    const INT_PTR answer = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kSaveDialog), hwnd_, SaveAsProc, LPARAM(&a));
    a.header.Free();
    if (a.size.chain) DestroyIcon(a.size.chain);
    if (answer != IDOK) return;
    const bool remember = shot_.out.empty();
    const bool resized = a.size.Changes();
    if (resized && remember) RememberSize(a.size.text, a.size.fit, a.size.enlarge);
    else if (remember && a.size.upscaler && a.size.enlarge != recent.enlarge) RememberSize(L"", recent.fit, a.size.enlarge);
    if (remember) RememberSaveType({ExtensionOfType(a.type), (a.type == kTypeWebp || a.type == kTypeJxl) && a.lossless});
    if ((a.type == kTypeJpeg || a.type == kTypeWebp || a.type == kTypeJxl) && a.quality != settings_.saveQuality) {
        settings_.saveQuality = a.quality;
        if (remember) settings_.Save(L"save-quality");
    }
    if (a.xmpPossible && a.inXmp != settings_.saveAsXmp) {
        settings_.saveAsXmp = a.inXmp;
        if (remember) settings_.Save(L"save-as-xmp");
    }
    const SizeResult& r = a.size.result;
    const OutputSize size = resized ? OutputSize{r.width, r.height, r.cropX, r.cropY, r.cropW, r.cropH, a.size.enlarge} : OutputSize{};
    SaveOptions opt;
    opt.adjustInXmp = a.inXmp;
    opt.lossless = (a.type == kTypeWebp || a.type == kTypeJxl) && a.lossless;
    opt.turnInTag = a.turn && a.inTag && a.type != kTypeJph && a.type != kTypeBmp && a.type != kTypeJxl;
    // A JPEG name as type 0: its own blocks when they can be, else encoded again (PrepareOutput).
    StartSave(a.folder + L"\\" + a.name, a.type == kTypeJpeg ? 0 : a.type, img, size, opt);
}

namespace {

// res/deneb.rc: Save (Ctrl+S). Its top (the icon and the three lines) has the ids of Save as's, its choices of where
// a turn and an adjustment go too.
constexpr int kSaveOverDialog = 105, kSaveQuestion = 1040, kSaveDetail = 1041;

struct SaveOverAsk {
    std::wstring name, size, folder;    // the top's lines: the file, its size, its folder
    std::wstring question, detail;      // the part under them: what Save does to the file
    bool cropped = false;               // the pixels change whatever is chosen
    bool turn = false;                  // the turn's part: where it goes
    bool tagPossible = false, turnPixelsPossible = false;
    bool inTag = true;                  // in and out
    std::wstring tagNote, turnPixelsNote;
    bool adjust = false;                // the adjustment's part: where it goes
    bool xmpPossible = false, pixelsPossible = false;
    bool inXmp = true;                  // in and out
    std::wstring xmpNote, pixelsNote;   // what each choice does, or why it cannot be
    bool okSafe = false;                // without the parts: OK changes no pixels (Enter takes it)
    Header header;
};

// What a choice does, under its radio buttons (and why the other cannot be, when it cannot).
std::wstring ChoiceNote(bool keep, bool keepPossible, bool pixelsPossible, const std::wstring& keepNote, const std::wstring& pixelsNote)
{
    std::wstring note = keep ? keepNote : pixelsNote;
    if (keep && !pixelsPossible) note += L"\n" + pixelsNote;
    if (!keep && !keepPossible) note += L"\n" + keepNote;
    return note;
}
std::wstring TurnNote(const SaveOverAsk& a, bool inTag)
{
    return ChoiceNote(inTag, a.tagPossible, a.turnPixelsPossible, a.tagNote, a.turnPixelsNote);
}
std::wstring AdjustNote(const SaveOverAsk& a, bool inXmp)
{
    return ChoiceNote(inXmp, a.xmpPossible, a.pixelsPossible, a.xmpNote, a.pixelsNote);
}

// The notes of the choices, and the default button: OK when no pixels are written, else Cancel, as Windows' own
// "replace the file?" (Enter by habit changes nothing).
void UpdateSaveOver(HWND dlg, SaveOverAsk& ask)
{
    bool safe = ask.okSafe;
    if (ask.turn || ask.adjust) {
        const bool inTag = !ask.turn || IsDlgButtonChecked(dlg, kSaveInTag) == BST_CHECKED;
        const bool inXmp = !ask.adjust || IsDlgButtonChecked(dlg, kSaveInXmp) == BST_CHECKED;
        if (ask.turn) SetDlgItemTextW(dlg, kSaveTurnNote, TurnNote(ask, inTag).c_str());
        if (ask.adjust) SetDlgItemTextW(dlg, kSaveAdjustNote, AdjustNote(ask, inXmp).c_str());
        safe = !ask.cropped && inTag && inXmp;
    }
    const int def = safe ? IDOK : IDCANCEL, other = safe ? IDCANCEL : IDOK;
    SendMessageW(dlg, DM_SETDEFID, WPARAM(def), 0);
    SendMessageW(GetDlgItem(dlg, def), BM_SETSTYLE, BS_DEFPUSHBUTTON, TRUE);
    SendMessageW(GetDlgItem(dlg, other), BM_SETSTYLE, BS_PUSHBUTTON, TRUE);
}

// Save's dialog, in parts as Save as's: the file (its name, size and folder, the icon beside them); the question,
// with what was done to the image; where the turn goes and where the adjustment goes, when there are; OK and Cancel.
INT_PTR CALLBACK SaveOverProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        SaveOverAsk& ask = *reinterpret_cast<SaveOverAsk*>(lp);
        PlaceHeader(dlg, L'\uE74E', ask.name, ask.size, ask.folder, ask.header);  // a floppy disk
        if (ask.header.bold) SendDlgItemMessageW(dlg, kSaveQuestion, WM_SETFONT, WPARAM(ask.header.bold), FALSE);
        SetDlgItemTextW(dlg, kSaveQuestion, ask.question.c_str());
        SetDlgItemTextW(dlg, kSaveDetail, ask.detail.c_str());
        CheckRadioButton(dlg, kSaveInTag, kSaveTurnPixels,
                         ask.tagPossible && (ask.inTag || !ask.turnPixelsPossible) ? kSaveInTag : kSaveTurnPixels);
        EnableWindow(GetDlgItem(dlg, kSaveInTag), ask.tagPossible);
        EnableWindow(GetDlgItem(dlg, kSaveTurnPixels), ask.turnPixelsPossible);
        CheckRadioButton(dlg, kSaveInPixels, kSaveInXmp, ask.xmpPossible && (ask.inXmp || !ask.pixelsPossible) ? kSaveInXmp : kSaveInPixels);
        EnableWindow(GetDlgItem(dlg, kSaveInXmp), ask.xmpPossible);
        EnableWindow(GetDlgItem(dlg, kSaveInPixels), ask.pixelsPossible);
        AllRows all;
        DropRows(dlg, {{{kFolderIcon, kSaveWhere, kSaveSize, kSaveFolder}, true},
                       {{kSaveRule0}, true},
                       {{kSaveQuestion}, true},
                       {{kSaveDetail}, true},
                       {{kSaveRuleTurn}, ask.turn},
                       {{kSaveTurnLabel, kSaveInTag, kSaveTurnPixels}, ask.turn},
                       {{kSaveTurnNote}, ask.turn},
                       {{kSaveRule3}, ask.adjust},
                       {{kSaveAdjustLabel, kSaveInXmp, kSaveInPixels}, ask.adjust},
                       {{kSaveAdjustNote}, ask.adjust},
                       {{kSaveRule4}, true},
                       {{IDOK, IDCANCEL}, true}}, all);
        // The texts as high as their lines: a note as high as the longer of its two choices'.
        FitText(dlg, kSaveDetail, {ask.detail});
        if (ask.turn) FitText(dlg, kSaveTurnNote, {TurnNote(ask, true), TurnNote(ask, false)});
        if (ask.adjust) FitText(dlg, kSaveAdjustNote, {AdjustNote(ask, true), AdjustNote(ask, false)});
        UpdateSaveOver(dlg, ask);
        RECT owner{}, me{};
        GetWindowRect(GetWindow(dlg, GW_OWNER), &owner);
        GetWindowRect(dlg, &me);
        SetWindowPos(dlg, nullptr, (owner.left + owner.right - (me.right - me.left)) / 2,
                     (owner.top + owner.bottom - (me.bottom - me.top)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        const int focus = ask.turn     ? (IsDlgButtonChecked(dlg, kSaveInTag) == BST_CHECKED ? kSaveInTag : kSaveTurnPixels)
                          : ask.adjust ? (IsDlgButtonChecked(dlg, kSaveInXmp) == BST_CHECKED ? kSaveInXmp : kSaveInPixels)
                          : ask.okSafe ? IDOK
                                       : IDCANCEL;
        SetFocus(GetDlgItem(dlg, focus));
        return FALSE;  // the focus is set
    }
    case WM_COMMAND: {
        auto* p = reinterpret_cast<SaveOverAsk*>(GetWindowLongPtrW(dlg, DWLP_USER));
        if (!p) break;
        const int id = LOWORD(wp);
        if ((id == kSaveInPixels || id == kSaveInXmp || id == kSaveInTag || id == kSaveTurnPixels) && HIWORD(wp) == BN_CLICKED) {
            UpdateSaveOver(dlg, *p);
            return TRUE;
        }
        if (id == IDOK) {
            p->inTag = p->turn && IsDlgButtonChecked(dlg, kSaveInTag) == BST_CHECKED;
            p->inXmp = p->adjust && IsDlgButtonChecked(dlg, kSaveInXmp) == BST_CHECKED;
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    }
    return FALSE;
}

}  // namespace

// Save: the edits on screen (a crop, tone / colour adjustments, a turn) go into the file itself, in its own format,
// once a dialog has been answered: a viewer should not change an original by a slip of the keys. What cannot go
// there opens Save as instead: nothing edited, a selection (Save as writes the region), a multi-page file (its
// other pages would be lost), a format Deneb does not write, a JPEG that would not stay what it was.
// Two edits can leave the pixels as they are (each the default): a turn or flip kept in the file's orientation tag
// (JPEG, PNG, WebP, TIFF), and an adjustment of the whole image kept in its XMP. Into the pixels, a JPEG goes in as its
// own blocks (a lossless crop) when they need not change, else it is encoded again at the quality of Save as, which
// the dialog says; a WebP is always encoded again, losslessly when it was lossless.
void App::Save()
{
    if (save_ || !image_ || Decoding()) return;
    if (image_->tiles) {  // (one that does not fit in the memory is never whole: a part of it, under another name)
        if (!NeedWhole()) SaveAs();
        return;
    }
    const bool adjusted = HasAdjustment(), turned = view_.orientation != 1;
    const bool keepable = XmpKeepable();
    const Image& src = original_ ? *original_ : *image_;
    SaveOverAsk a;
    a.name = FileNameOf(currentPath_);
    a.size = std::to_wstring(src.FullWidth()) + L" \u00D7 " + std::to_wstring(src.FullHeight()) + L" px";
    a.folder = DirectoryOf(currentPath_);
    // The file's XMP, and a sidecar beside it (another program's) too; else the sidecar.
    const bool inside = XmpInsideFile(currentPath_), beside = HasXmpSidecar(currentPath_);
    const std::wstring xmpIn = inside ? (beside ? L"the file's XMP and " + FileNameOf(XmpSidecarOf(currentPath_)) : L"the file's XMP")
                                      : FileNameOf(XmpSidecarOf(currentPath_));
    const std::wstring where = L"in " + xmpIn;
    if (keepable && !adjusted) {
        // The adjustment taken off (Ctrl+R): it can go from the XMP.
        a.question = L"Remove the adjustment kept in the XMP?";
        a.detail = L"The pixels stay as they are: only " + xmpIn + (inside && beside ? L" change." : L" changes.");
        if (const AdjustSet original = OriginalSet(); !original.Empty())
            a.detail += L"\nThe original stays there to go back to: " + ColourSummary(original);
        a.okSafe = true;
        const INT_PTR answer = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kSaveOverDialog), hwnd_, SaveOverProc, LPARAM(&a));
        a.header.Free();
        if (answer == IDOK) KeepAdjustInXmp();
        return;
    }
    if (hasRoi_ || (!original_ && !adjusted && !turned)) { SaveAs(); return; }
    const std::wstring ext = ExtensionOf(currentPath_);
    const bool jpeg = IsJpegName(ext), webp = ext == L"webp", tif = ext == L"tif" || ext == L"tiff", png = ext == L"png", jxl = ext == L"jxl";
    const bool still = !MultiPage() && !player_.Active() && !image_->animated;
    // What leaves the pixels as they are: the adjustment in the XMP, the turn in the orientation tag.
    const bool xmpPossible = adjusted && XmpCanHold(true);
    const bool tagPossible = turned && still && (jpeg || png || webp || tif);  // (not a JPEG XL's: its pixels are turned, as a JPH's)
    // Into the pixels, a JPEG is encoded again but when only its blocks are cut.
    const bool reencode = jpeg && (adjusted || turned || !JpegCropPossible());
    std::wstring why;
    if (MultiPage()) why = L"saving over this file would keep only this page";
    else if (player_.Active() || image_->animated) why = L"saving over this animation would keep only this frame";  // an APNG
    else if (BandsLeftOut()) why = L"saving over this file would keep only what is shown of its bands";
    else if (reencode && src.format != "JPEG") why = L"this " + W(src.format) + L" would become an 8-bit lossy JPEG";
    else if (!jpeg && !webp && !png && !tif && !jxl && ext != L"jph" && ext != L"bmp") why = L"Deneb does not write ." + ext + L" files";
    const bool asItIs = !original_ && (!adjusted || xmpPossible) && (!turned || tagPossible);  // every pixel can stay
    if (!why.empty() && !asItIs) { Toast(L"Save as: " + why, 3500); SaveAs(); return; }

    // What was done, and how the pixels would go in.
    std::wstring changes;
    auto add = [&](const std::wstring& s) { changes += (changes.empty() ? L"" : L"  \u00B7  ") + s; };
    if (original_) add(L"Cropped to " + std::to_wstring(image_->width) + L" \u00D7 " + std::to_wstring(image_->height));
    if (turned) add(OrientationText(view_.orientation));
    if (adjusted) {
        const FileAdjust* fa = AdjustOf(ShownPath());
        const bool cmyk = image_->IsCmyk();
        std::wstring what = fa && !fa->set.base.IsIdentity() ? AdjustText(fa->set.base, cmyk) : std::wstring();
        if (fa && fa->set.HasCurve()) what += (what.empty() ? L"" : L"  ") + CurveText(fa->set.curves, cmyk);
        add(what.empty() ? std::wstring(L"Tone / colour adjusted") : L"Adjusted: " + what);
    }
    if (!changes.empty()) changes[0] = wchar_t(towupper(changes[0]));
    const std::wstring quality = std::to_wstring(settings_.saveQuality);
    std::wstring how;
    if (jpeg) how = L", encoded again as JPEG at quality " + quality;
    else if (webp) how = LosslessWebp(src) ? L", encoded again as lossless WebP" : L", encoded again as WebP at quality " + quality;
    else if (jxl) how = LosslessJxl(src) ? L", encoded again as lossless JPEG XL" : L", encoded again as JPEG XL at quality " + quality;
    const std::wstring cannot = L"Not into the pixels of this file: " + why + L". Save as writes a new file.";
    a.question = L"Save the changes into this file?";
    a.detail = changes;
    if (original_) a.detail += L"\nThe crop goes into the pixels: what is cut off cannot be brought back.";
    a.cropped = original_ != nullptr;
    // The turn: the tag (EXIF's in a JPEG, PNG or WebP; a TIFF's own, which EXIF copies), or the pixels (every other
    // type's: JPH, BMP, JPEG XL).
    a.turn = turned;
    a.tagPossible = tagPossible;
    a.turnPixelsPossible = why.empty();
    const std::wstring typeName = jpeg ? L"JPEG" : png ? L"PNG" : webp ? L"WebP" : tif ? L"TIFF" : ext == L"jph" ? L"JPH" : jxl ? L"JPEG XL"
                               : ext == L"bmp" ? L"BMP" : L"." + ext;
    a.tagNote = !tagPossible && jxl ? L"Deneb turns the pixels of a JPEG XL file: its orientation tag is left as it is."
                : !tagPossible         ? L"A " + typeName + L" file has no orientation tag: the pixels are turned."
                : jpeg       ? L"The pixels stay as they are: only the EXIF orientation tag changes, which Deneb and other "
                               L"programs follow."
                             : L"The pixels stay as they are: only the orientation tag changes. Deneb follows it; some "
                               L"programs do not read it in a " + typeName + L".";
    a.turnPixelsNote = a.turnPixelsPossible ? L"The pixels turned" + how + (jpeg || (webp && !LosslessWebp(src)) || (jxl && !LosslessJxl(src))
                                                                               ? L": the original cannot be brought back."
                                                                               : L": nothing is lost, it can be turned back.")
                                            : cannot;
    // The adjustment: the XMP, or the pixels.
    a.adjust = adjusted;
    a.xmpPossible = xmpPossible;
    a.pixelsPossible = why.empty();
    const bool beside1 = ColourStateNow() == ColourState::Current && !OriginalSet().Empty();
    a.xmpNote = xmpPossible ? L"The pixels stay as they are: Deneb applies the adjustment each time it opens the file (" + where +
                                  (beside1 ? L"). The original stays there beside it." : L"). Ctrl+R, then Ctrl+S takes it out.")
                : original_ ? L"With a crop, the adjustment goes into the pixels."
                            : L"An adjustment of a region goes into the pixels only.";
    a.pixelsNote = a.pixelsPossible ? L"Into the pixels" + how + L": the original cannot be brought back." : cannot;
    const INT_PTR answer = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kSaveOverDialog), hwnd_, SaveOverProc, LPARAM(&a));
    a.header.Free();
    if (answer != IDOK) return;
    const bool inXmp = a.adjust && a.inXmp && xmpPossible, inTag = a.turn && a.inTag && tagPossible;
    if (inXmp && !turned && !original_) {  // only the XMP changes
        KeepAdjustInXmp();
        return;
    }
    SaveOptions opt;
    opt.adjustInXmp = inXmp;
    opt.turnInTag = inTag;
    StartSave(currentPath_, 0, image_, {}, opt);
}

// The file Explorer shows is the file on disk (a page of a TIFF: its file). Gone since it was opened: its folder. With
// images picked in the browse list Explorer has all of them selected (but those that are gone).
void App::ShowInExplorer()
{
    const std::vector<std::wstring> files = Picked() ? PickedFiles() : std::vector<std::wstring>{ShownFile()};
    if (files.empty() || files.front().empty()) return;
    const std::wstring& file = files.front();
    if (!comInit_) comInit_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    HRESULT hr = E_FAIL;
    const ShellFiles there(files);
    if (there.folder && !there.items.empty()) {
        std::vector<PCUITEMID_CHILD> items(there.items.begin(), there.items.end());
        hr = SHOpenFolderAndSelectItems(there.folder, UINT(items.size()), items.data(), 0);
    }
    if (SUCCEEDED(hr)) return;
    const std::wstring folder = DirectoryOf(file);
    if (IsFolder(folder) && INT_PTR(ShellExecuteW(hwnd_, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32)
        Toast(FileNameOf(file) + L" is no longer there: its folder is shown", 2500);
    else
        Toast(L"Not shown in Explorer: " + FileNameOf(file) + L" and its folder are gone", 2500);
}

// Alt+C: the file on disk onto the clipboard as Explorer's Ctrl+C puts it (the browse list up: the highlighted one,
// as F8 takes it). Pasted into a folder it is copied there; into a mail or a chat, attached. A crop or an adjustment
// not saved is not in it: Ctrl+C copies what is on screen.
void App::CopyShownFile()
{
    if (Picked()) {  // the images picked in it, all of them
        const std::vector<std::wstring> files = PickedFiles();
        if (!comInit_) comInit_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
        std::string err;
        if (CopyFilesToClipboard(hwnd_, files, err)) Toast(L"Copied " + std::to_wstring(files.size()) + (files.size() == 1 ? L" file" : L" files"));
        else Toast(L"Files not copied: " + W(err), 2500);
        return;
    }
    const std::wstring file = currentPath_;
    if (file.empty()) return;
    const DWORD attr = GetFileAttributesW(file.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        Toast(L"Not copied: " + FileNameOf(file) + L" is no longer there", 2500);
        return;
    }
    if (!comInit_) comInit_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));  // the shell's item list
    std::string err;
    if (CopyFilesToClipboard(hwnd_, {file}, err)) Toast(L"Copied the file: " + FileNameOf(file));
    else Toast(L"File not copied: " + W(err), 2500);
}

void App::ToggleFullscreen()
{
    DWORD style = DWORD(GetWindowLongW(hwnd_, GWL_STYLE));
    if (!fullscreen_) {
        MONITORINFO mi{sizeof(mi)};
        if (GetWindowPlacement(hwnd_, &placement_) && GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) {
            // WS_SYSMENU keeps the window menu (Alt+Space) in full screen; without a caption it draws nothing.
            SetWindowLongW(hwnd_, GWL_STYLE, LONG((style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_SYSMENU));
            // (A window not shown yet, opening full screen, is not activated: Run shows it first.)
            SetWindowPos(hwnd_, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED | (IsWindowVisible(hwnd_) ? 0 : SWP_NOACTIVATE));
            fullscreen_ = true;
        }
    } else {
        SetWindowLongW(hwnd_, GWL_STYLE, LONG((style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW));
        SetWindowPlacement(hwnd_, &placement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        fullscreen_ = false;
    }
    if (autoFit_) Refit();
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
// A page of a multi-page file has its own adjustment ("file|N"), but a DICOM file's frames are one series, read with
// one adjustment: theirs is the file's, so it stays as they are paged through. So is a comic book's.
std::wstring App::AdjustKey(const std::wstring& source) const
{
    uint32_t page = 0;
    const std::wstring file = SourceFile(source, &page);
    if (page > 0 && (IsDicomName(file) || IsComicName(file) || (image_ && image_->format.rfind("DICOM", 0) == 0 && !_wcsicmp(file.c_str(), ShownFile().c_str()))))
        return ToLower(file);
    return ToLower(source);
}

App::FileAdjust* App::AdjustOf(const std::wstring& path)
{
    const auto it = adjusts_.find(AdjustKey(path));
    return it == adjusts_.end() ? nullptr : &it->second;
}

const App::FileAdjust* App::AdjustOf(const std::wstring& path) const
{
    const auto it = adjusts_.find(AdjustKey(path));
    return it == adjusts_.end() ? nullptr : &it->second;
}

std::wstring App::AdjustSummary() const  // status panel: "Adj B+12 C-5 \u00B7 2 ROI"
{
    const FileAdjust* fa = AdjustOf(ShownPath());
    if (!fa || fa->set.Empty()) return {};
    if (keyNoAdjust_) return L"Adj off   ";
    const bool cmyk = image_ && image_->IsCmyk();
    std::wstring s = fa->set.base.IsIdentity() ? std::wstring(L"Adj ") : L"Adj " + AdjustText(fa->set.base, cmyk);
    bool more = !fa->set.base.IsIdentity();
    if (fa->set.HasCurve()) {
        s += (more ? L" \u00B7 " : L"") + CurveText(fa->set.curves, cmyk);
        more = true;
    }
    if (!fa->set.rois.empty()) {
        if (more) s += L" \u00B7 ";
        s += std::to_wstring(fa->set.rois.size()) + L" ROI";
    }
    return s + L"   ";
}

// ---------------------------------------------------------------------------------------------- adjustment tools
// The icon bar: lower right, one icon a tool (Tone, Light, Rgb, Hue, Curve, top to bottom). Shots leave the tools
// out unless they ask for them (--tool, --tool-hover): the pictures of the docs stay as they were.
bool App::ToolsShown() const
{
    if (!image_ || clientW_ <= 0 || clientH_ <= 0) return false;
    return shot_.out.empty() || !shot_.tool.empty() || !shot_.toolHover.empty();
}

// Hidden (Settings > Adjust tool icons off), a panel a key or the menu opens still shows, where the bar was.
bool App::ToolBarShown() const
{
    return ToolBarFixed() || (settings_.toolBar == ToolBarMode::Pointer && slider_.toolsHeld && ToolsShown());
}

bool App::ToolBarFixed() const
{
    if (!ToolsShown()) return false;
    if (!shot_.out.empty()) return !shot_.noToolBar;
    return settings_.toolBar == ToolBarMode::On || (settings_.toolBar == ToolBarMode::Pointer && (tool_ != Tool::None || measure_ != Tool::None));
}

// The bar: two parts along its edge (Settings > Layout > Icon bar; the right one unless moved). At its start (the top,
// or the left along the top or bottom edge) the measure tools (and the tags), then a little apart the turn buttons;
// at its end (the lower right by default, over the status bar when it is shown) the adjust tools (never over the first
// part: when the window is too small the icons get smaller, then the second part goes past the end).
App::BarLayout App::ToolBarLayout() const
{
    const float s = DpiScale();
    BarLayout b{std::round(36 * s), std::round(2 * s), std::round(4 * s), std::round(12 * s), std::round(10 * s)};
    const float status = StatusRoom();
    const float length = Across(settings_.toolBarEdge) ? float(clientW_) : float(clientH_) - status - BarStart();
    const float room = length - 2 * b.margin - 4 * b.pad - float(kBarCount - 2) * b.gap;
    const float want = float(kBarCount) * b.icon + 2 * b.section;
    if (room < want) {  // the icons and the gaps between the sections smaller together
        const float k = std::max(24.0f / 36.0f, room / want);
        b.icon = std::floor(b.icon * k);
        b.section = std::floor(b.section * k);
    }
    return b;
}

// With the title bar hidden its place at the picture's top is the title strip's, where the window's buttons come up.
float App::BarStart() const
{
    const float room = TopRoom();
    return room > 0 ? room - std::round(6 * DpiScale()) : 0.0f;  // (its margin after that)
}

D2D1_RECT_F App::ToolBarRect() const
{
    const BarLayout b = ToolBarLayout();
    const D2D1_RECT_F first = ToolIconRect(kToolCount), last = ToolIconRect(kToolCount - 1);
    return D2D1::RectF(std::min(first.left, last.left) - b.pad, std::min(first.top, last.top) - b.pad,
                       std::max(first.right, last.right) + b.pad, std::max(first.bottom, last.bottom) + b.pad);
}

D2D1_RECT_F App::ClearOfBar(D2D1_RECT_F r, float gap) const
{
    if (!ToolBarShown()) return r;
    const D2D1_RECT_F bar = ToolBarRect();
    if (r.right <= bar.left || r.left >= bar.right || r.bottom <= bar.top || r.top >= bar.bottom) return r;
    const bool wide = r.right - r.left >= r.bottom - r.top;
    const auto shift = [&](float dx, float dy) { r = D2D1::RectF(r.left + dx, r.top + dy, r.right + dx, r.bottom + dy); };
    switch (settings_.toolBarEdge) {
    case Edge::Right: if (wide) r.right = std::min(r.right, bar.left - gap); else shift(std::min(0.0f, bar.left - gap - r.right), 0); break;
    case Edge::Left: if (wide) r.left = std::max(r.left, bar.right + gap); else shift(std::max(0.0f, bar.right + gap - r.left), 0); break;
    case Edge::Bottom: if (!wide) r.bottom = std::min(r.bottom, bar.top - gap); else shift(0, std::min(0.0f, bar.top - gap - r.bottom)); break;
    case Edge::Top: if (!wide) r.top = std::max(r.top, bar.bottom + gap); else shift(0, std::max(0.0f, bar.bottom + gap - r.top)); break;
    }
    return r;
}

D2D1_RECT_F App::ToolIconRect(int i) const
{
    const BarLayout b = ToolBarLayout();
    const Edge edge = settings_.toolBarEdge;
    const float status = StatusRoom(), step = b.icon + b.gap;
    const float length = Across(edge) ? float(clientW_) : float(clientH_) - status;  // along the edge
    const float start = Across(edge) ? 0.0f : BarStart();
    const int upper = kBarCount - kToolCount;  // the first part's icons
    float at = 0;  // the icon's start along the bar
    if (i >= kToolCount) {  // the measure tools, then the turn buttons
        const int slot = i >= kIconCount ? (kIconCount - kToolCount) + (i - kIconCount) : i - kToolCount;
        at = start + b.margin + b.pad + float(slot) * step + (i >= kIconCount ? b.section : 0.0f);
    } else {  // the adjust tools
        const float upperEnd = start + b.margin + 2 * b.pad + float(upper) * b.icon + float(upper - 1) * b.gap + b.section;
        const float extent = 2 * b.pad + float(kToolCount) * b.icon + float(kToolCount - 1) * b.gap;
        const float lowerStart = std::max(upperEnd + b.section, std::floor(length - b.margin - extent));
        at = lowerStart + b.pad + float(i) * step;
    }
    const float off = b.margin + b.pad;  // the icons' outer side from the edge
    switch (edge) {
    case Edge::Left: return D2D1::RectF(off, at, off + b.icon, at + b.icon);
    case Edge::Top: return D2D1::RectF(at, off + BarStart(), at + b.icon, off + BarStart() + b.icon);
    case Edge::Bottom: {
        const float bottom = float(clientH_) - status - off;
        return D2D1::RectF(at, bottom - b.icon, at + b.icon, bottom);
    }
    default: {
        const float right = float(clientW_) - off;
        return D2D1::RectF(right - b.icon, at, right, at + b.icon);
    }
    }
}

int App::ToolIconAt(int x, int y) const
{
    if (!ToolBarShown() || BarUnderSlider()) return -1;
    for (int i = 0; i < kBarCount; ++i) {
        const D2D1_RECT_F r = ToolIconRect(i);
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return i;
    }
    return -1;
}

// The panel: beside the bar on the window's side (left of it at the right edge), level with its icon's part: an
// adjust tool's with its end level with the bar's end (its bottom at the right or left edge, its right end at the top
// or bottom), the region statistics' and the tags' with its start level with the bar's start. A title row, then the
// control's square, 40% of the window's shorter side (at most 360 px at 100%), smaller when the window has no room.
D2D1_RECT_F App::PanelRect(bool measure) const
{
    const float s = DpiScale(), m = std::round(10 * s), pad = std::round(10 * s), title = std::round(24 * s);
    const D2D1_RECT_F bar = ToolBarRect();
    const bool shown = ToolBarShown(), top = measure;
    const Edge edge = settings_.toolBarEdge;
    const float w = float(clientW_), bottomEdge = float(clientH_) - StatusRoom();
    // An adjust tool's panel has a foot under its square (the reset icon, the curves' R G B buttons, the levels'
    // Auto). Every adjust tool has the same square, the tone levels' strip too: its heights get the room.
    const float foot = std::round(30 * s), below = top ? pad : foot, gap = std::round(6 * s);
    float side = std::min(float(std::min(clientW_, clientH_)) * 0.4f, std::round(360 * s));
    if (!measure && ClassicPanel()) {  // the sliders: as wide as the square's panel, as high as their rows, less when the window has no room; the same place
        int first = 0, last = 0;
        ClassicRange(first, last);
        const float height = title + foot + ClassicHeight(), least = title + foot + 15 * float(last - first) * s;
        // (The square's width as it is worked out below; the sliders keep to 260 px at 100% in a window too small for that.)
        const auto width = [&](float high) { return std::max(std::floor(std::min(side, high - title - foot)) + 2 * pad, std::round(260 * s)); };
        if (!Across(edge)) {
            const float inner = edge == Edge::Right ? (shown ? bar.left - gap : bar.right) : (shown ? bar.right + gap : bar.left);
            const float wide = std::max(std::min(width(bar.bottom - m), edge == Edge::Right ? inner - m : w - m - inner), std::round(180 * s));
            const float level = std::min(bar.bottom, bottomEdge);  // (a bar too long for the window goes under the status panel)
            const float high = std::max(std::min(height, level - m), least), bottom = std::max(level, m + high);
            const float left = edge == Edge::Right ? inner - wide : inner;
            return D2D1::RectF(left, bottom - high, left + wide, bottom);
        }
        const float inner = edge == Edge::Bottom ? (shown ? bar.top - gap : bar.bottom) : (shown ? bar.bottom + gap : bar.top);
        const float room = edge == Edge::Bottom ? inner - m : bottomEdge - m - inner, high = std::max(std::min(height, room), least);
        const float wide = std::max(std::min(width(room), bar.right - m), std::round(180 * s)), left = std::max(m, bar.right - wide);
        return edge == Edge::Bottom ? D2D1::RectF(left, inner - high, left + wide, inner) : D2D1::RectF(left, inner, left + wide, inner + high);
    }
    if (!Across(edge)) {
        const float inner = edge == Edge::Right ? (shown ? bar.left - gap : bar.right) : (shown ? bar.right + gap : bar.left);
        side = std::min(side, (edge == Edge::Right ? inner - m : w - m - inner) - 2 * pad);
        side = std::min(side, bar.bottom - m - title - below);
        side = std::floor(std::max(side, 60.0f));
        const float left = edge == Edge::Right ? inner - side - 2 * pad : inner;
        if (top) return D2D1::RectF(left, bar.top, left + side + 2 * pad, bar.top + title + side + pad);
        const float bottom = std::max(bar.bottom, m + title + side + foot);
        return D2D1::RectF(left, bottom - title - side - foot, left + side + 2 * pad, bottom);
    }
    // Along the top or bottom: above (below) the bar, the measure tools' at its left end, the adjust tools' at its right.
    const float inner = edge == Edge::Bottom ? (shown ? bar.top - gap : bar.bottom) : (shown ? bar.bottom + gap : bar.top);
    side = std::min(side, (edge == Edge::Bottom ? inner - m : bottomEdge - m - inner) - title - below);
    side = std::min(side, (top ? w - m - bar.left : bar.right - m) - 2 * pad);
    side = std::floor(std::max(side, 60.0f));
    const float width = side + 2 * pad, height = title + side + below;
    const float left = top ? bar.left : std::max(m, bar.right - width);
    return edge == Edge::Bottom ? D2D1::RectF(left, inner - height, left + width, inner) : D2D1::RectF(left, inner, left + width, inner + height);
}

// Both open: the two stand one over the other (beside each other with the bar along the top or bottom). Where the window
// has no room for that the measure panel gives way: first it ends short of the adjust panel, as long as what is in it
// still fits, then it goes to the adjust panel's other side from the bar.
D2D1_RECT_F App::MeasurePanelRect() const
{
    D2D1_RECT_F r = PanelRect(true);
    if (!AdjustOpen()) return r;
    const D2D1_RECT_F a = PanelRect(false);
    const float s = DpiScale(), gap = std::round(6 * s), m = std::round(10 * s);
    if (r.right + gap <= a.left || r.left >= a.right + gap || r.bottom + gap <= a.top || r.top >= a.bottom + gap) return r;
    const Edge edge = settings_.toolBarEdge;
    if (!Across(edge)) {
        if (a.top - gap - r.top >= std::round(210 * s)) {
            r.bottom = a.top - gap;
            return r;
        }
        const float wide = std::min(r.right - r.left, edge == Edge::Right ? a.left - gap - m : float(clientW_) - m - a.right - gap);
        if (wide < std::round(120 * s)) return r;  // (no room at all: under the adjust panel)
        r.left = edge == Edge::Right ? a.left - gap - wide : a.right + gap;
        r.right = r.left + wide;
        return r;
    }
    if (a.left - gap - r.left >= std::round(300 * s)) {
        r.right = a.left - gap;
        return r;
    }
    const float high = std::min(r.bottom - r.top, edge == Edge::Bottom ? a.top - gap - TopRoom() - m : float(clientH_) - StatusRoom() - m - a.bottom - gap);
    if (high < std::round(120 * s)) return r;
    r.top = edge == Edge::Bottom ? a.top - gap - high : a.bottom + gap;
    r.bottom = r.top + high;
    return r;
}

// The foot's tabs hang from the square's bottom border (no gap), the reset tab at the left end, the R G B tabs,
// joined in a row (one border between two), after it.
D2D1_RECT_F App::PanelResetRect() const
{
    const RECT sq = ToolControlRect();
    const float h = std::round(24 * DpiScale());
    return D2D1::RectF(float(sq.left), float(sq.bottom), float(sq.left) + h, float(sq.bottom) + h);
}

D2D1_RECT_F App::PanelChannelRect(int c) const
{
    const float s = DpiScale(), h = std::round(24 * s), w = std::round(32 * s);
    const D2D1_RECT_F reset = PanelResetRect();
    const float left = reset.right + std::round(8 * s) + float(c) * w;  // the border between two on where they meet
    return D2D1::RectF(left, reset.top, left + w, reset.top + h);
}

// The levels' Auto, and the colours' Auto WB (not of CMYK inks, which are no light).
bool App::PanelHasAuto() const { return tool_ == Tool::Levels || (tool_ == Tool::Color && image_ && !image_->IsCmyk()); }

// After the reset tab; the colour sliders', whose foot has the presets there, at the right of the title, over the
// temperature.
D2D1_RECT_F App::PanelAutoRect() const
{
    const float s = DpiScale(), h = std::round(24 * s), w = std::round((tool_ == Tool::Color ? 62 : 48) * s);
    if (tool_ == Tool::Color && ClassicPanel()) {
        const D2D1_RECT_F panel = ToolPanelRect();
        const float right = float(ToolControlRect().right), top = panel.top + std::round(s);
        return D2D1::RectF(right - w, top, right, top + std::round(21 * s));
    }
    const D2D1_RECT_F reset = PanelResetRect();
    const float left = reset.right + std::round(8 * s);
    return D2D1::RectF(left, reset.top, left + w, reset.top + h);
}

D2D1_RECT_F App::PanelFootEnd() const
{
    return PanelHasAuto() && !(tool_ == Tool::Color && ClassicPanel()) ? PanelAutoRect()
           : tool_ == Tool::Curve && CurveChannels() ? PanelChannelRect(int(CurveChannels()) - 1) : PanelResetRect();
}

// At the foot's right end, None, Original and Current joined in a row; where there is no room for the three, the one
// shown alone (none where there is no room for that). In the classic style the colour presets' tab is between them
// and the others, where there is room for it too.
constexpr float kStateWidth[3] = {42, 57, 55};

int App::PanelStateTabs() const
{
    const float s = DpiScale(), room = float(ToolControlRect().right) - PanelFootEnd().right - std::round(6 * s);
    float total = 0;
    for (const float w : kStateWidth) total += std::round(w * s);
    return total <= room ? 3 : std::round(kStateWidth[1] * s) <= room ? 1 : 0;
}

D2D1_RECT_F App::PanelStateRect(int i) const
{
    const int tabs = PanelStateTabs();
    if (tabs == 0 || (tabs == 1 && i != (keyNoAdjust_ ? 0 : int(ColourStateNow())))) return D2D1::RectF(0, 0, 0, 0);
    const float s = DpiScale();
    const D2D1_RECT_F before = PanelFootEnd();
    float right = float(ToolControlRect().right);
    if (tabs == 1) return D2D1::RectF(right - std::round(kStateWidth[1] * s), before.top, right, before.bottom);
    for (int k = 2; k > i; --k) right -= std::round(kStateWidth[k] * s);
    return D2D1::RectF(right - std::round(kStateWidth[i] * s), before.top, right, before.bottom);
}

D2D1_RECT_F App::PanelPresetsRect() const
{
    const float s = DpiScale(), gap = std::round(8 * s);
    const D2D1_RECT_F before = PanelFootEnd();
    const float left = before.right + gap, right = left + std::round(62 * s);
    float end = float(ToolControlRect().right);
    for (int i = 0; i < 3; ++i)
        if (const D2D1_RECT_F state = PanelStateRect(i); state.right > state.left) end = std::min(end, state.left - std::round(6 * s));
    if (!ClassicStyle() || right > end) return D2D1::RectF(0, 0, 0, 0);
    return D2D1::RectF(left, before.top, right, before.bottom);
}

int App::PanelButtonAt(int x, int y) const
{
    if (!ToolsShown() || int(tool_) < 1 || int(tool_) > int(kToolCount) || !image_) return -1;
    if (tool_ == Tool::Color && image_->srcChannels < 3) return -1;  // not usable (ToolUsable)
    if (tool_ == Tool::Curve && view_.channelMode == 4 && !image_->IsCmyk()) return -1;  // alpha
    const auto in = [&](const D2D1_RECT_F& r) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; };
    if (in(PanelResetRect())) return 3;
    if (PanelHasAuto() && in(PanelAutoRect())) return 4;
    if (in(PanelPresetsRect())) return 7;
    for (int i = 0; i < 3; ++i)
        if (in(PanelStateRect(i))) return 8 + i;
    if (tool_ == Tool::Curve)
        for (int c = 0; c < int(CurveChannels()); ++c)
            if (in(PanelChannelRect(c))) return c < 3 ? c : 5;
    return -1;
}

RECT App::ToolControlRect() const
{
    const float s = DpiScale(), pad = std::round(10 * s), title = std::round(24 * s);
    const D2D1_RECT_F p = ToolPanelRect();
    const LONG left = LONG(p.left + pad), top = LONG(p.top + title), side = LONG(p.right - pad) - left;
    if (tool_ == Tool::Levels || ClassicPanel()) return RECT{left, top, left + side, LONG(p.bottom - std::round(30 * s))};  // the strip, the sliders
    return RECT{left, top, left + side, top + side};
}

RECT App::MeasureControlRect() const
{
    const float s = DpiScale(), pad = std::round(10 * s);
    const D2D1_RECT_F p = MeasurePanelRect();
    return RECT{LONG(p.left + pad), LONG(p.top + std::round(24 * s)), LONG(p.right - pad), LONG(p.bottom - pad)};
}

bool App::InAdjustPanel(int x, int y) const
{
    if (!AdjustOpen()) return false;
    const D2D1_RECT_F p = ToolPanelRect();
    return x >= p.left && x < p.right && y >= p.top && y < p.bottom;
}

bool App::InMeasurePanel(int x, int y) const
{
    if (measure_ == Tool::None || IsProfile(measure_) || !ToolsShown()) return false;
    const D2D1_RECT_F p = MeasurePanelRect();
    return x >= p.left && x < p.right && y >= p.top && y < p.bottom;
}

bool App::ToolUsable(Tool t, bool toast)
{
    if (image_ && image_->tiles && IsMeasure(t) && t != Tool::Tag && !WholeFits()) {
        if (toast) Toast(L"Measured from every pixel, and this image is too large for the memory: crop a part of it first (right-drag, Crop)", 3500);
        return false;
    }
    if (toast && IsMeasure(t) && t != Tool::Tag) NeedWhole();  // (the tool is there meanwhile, and measures once it is)
    if (!image_ || IsMeasure(t)) return true;
    if (t == Tool::Color && image_->srcChannels < 3) {
        if (toast) Toast(L"R G B, hue and saturation: of RGB images only", 1500);
        return false;
    }
    if (t == Tool::Curve && view_.channelMode == 4 && !image_->IsCmyk()) {  // (a CMYK picture's fourth is K)
        if (toast) Toast(L"Curves: not of the alpha channel (Ctrl+`: colour)", 1800);
        return false;
    }
    return true;
}

void App::SetMeasure(Tool t)
{
    if (toolDrag_) ToolRelease(false);
    if (measureDrag_) MeasureRelease();
    if (t == measure_) t = Tool::None;
    if (t != Tool::None && !ToolUsable(t, true)) return;
    measure_ = t;
    if (IsProfile(t)) {  // none put yet: the row (column) at the window's middle, or the image's where that is off it
        ProfileLine& line = lines_[t == Tool::ProfileV ? 1 : 0];
        if (!line.set && image_) {
            const int extent = int(t == Tool::ProfileV ? DisplayWidth() : DisplayHeight());
            const double at = t == Tool::ProfileV ? (clientW_ * 0.5 - view_.originX) / view_.zoom : (clientH_ * 0.5 - view_.originY) / view_.zoom;
            line.set = extent > 0;
            line.center = at >= 0 && at < extent ? int(at) : extent / 2;
            line.half = 0;
        }
    }
    if ((IsProfile(t) || t == Tool::Stats) && shot_.out.empty() && ToolsShown() && !measureSaid_[IsProfile(t) ? 0 : 1]) {
        measureSaid_[IsProfile(t) ? 0 : 1] = true;
        Toast(t == Tool::Stats ? L"Ctrl+drag (or the right button): the region measured"
                               : t == Tool::ProfileH ? L"Ctrl+click: the row measured, Ctrl+drag: a band of rows" : L"Ctrl+click: the column measured, Ctrl+drag: a band of columns", 2600);
    }
    if (LogEnabled() && t != Tool::None && ToolsShown()) {
        const RECT sq = MeasureControlRect();
        Log("tool %d open: control %ld,%ld %ldx%ld", int(t), sq.left, sq.top, sq.right - sq.left, sq.bottom - sq.top);
    }
    Invalidate();
}

void App::SetTool(Tool t)
{
    if (IsMeasure(t)) {
        SetMeasure(t);
        return;
    }
    if (toolDrag_) ToolRelease(false);
    EndSpaceEdit();
    if (t == tool_) t = Tool::None;
    if (t != Tool::None && !ToolUsable(t, true)) return;
    if (measureDrag_) MeasureRelease();
    tool_ = t;
    curveHot_ = curveDrag_ = -1;
    panelHot_ = -1;
    colorHot_ = colorPart_ = ColorPart::None;
    levelsHot_ = levelsPart_ = -1;
    levelsWheel_ = 0;
    classicHot_ = {};
    classicRow_ = classicJump_ = -1;
    if (LevelsStrip() && settings_.levelsHint && shot_.out.empty() && ToolsShown()) {  // the first time: which way they go
        levelsHintUntil_ = NowMs() + 6000;
        settings_.levelsHint = false;
        Remember(L"levels-hint");
        StartLevelsTimer();
    }
    if (LogEnabled() && t != Tool::None && ToolsShown()) {
        const RECT sq = ToolControlRect();
        Log("tool %d open: control %ld,%ld %ldx%ld, wheel radius %.1f", int(t), sq.left, sq.top, sq.right - sq.left, sq.bottom - sq.top,
            WheelRadius(sq, DpiScale()));
    }
    Invalidate();
}

int App::PeekRegion(const AdjustSet& set) const
{
    if (!hasRoi_) return -1;
    const double w = SourceWidth(), h = SourceHeight();
    if (!w || !h) return -1;
    const float mx = (float((cropX_ + roiX0_) / w) + float((cropX_ + roiX1_) / w)) * 0.5f;
    const float my = (float((cropY_ + roiY0_) / h) + float((cropY_ + roiY1_) / h)) * 0.5f;
    int found = -1;
    for (size_t i = 0; i < set.rois.size(); ++i)
        if (mx >= set.rois[i].x0 && mx < set.rois[i].x1 && my >= set.rois[i].y0 && my < set.rois[i].y1) found = int(i);
    return found;
}

int App::TargetRegion(AdjustSet& set)
{
    if (!hasRoi_) return -1;
    const double w = SourceWidth(), h = SourceHeight();
    if (!w || !h) return -2;
    const float x0 = float((cropX_ + roiX0_) / w), y0 = float((cropY_ + roiY0_) / h);
    const float x1 = float((cropX_ + roiX1_) / w), y1 = float((cropY_ + roiY1_) / h);
    const int found = PeekRegion(set);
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

Adjust App::ShownAdjust() const
{
    const FileAdjust* fa = AdjustOf(ShownPath());
    if (!fa) return {};
    const AdjustSet& set = fa->set;
    const int i = toolDrag_ || spaceEdit_ ? adjustIndex_ : PeekRegion(set);
    return i >= 0 && size_t(i) < set.rois.size() ? set.rois[size_t(i)].adj : set.base;
}

const Curve* App::ShownCurves() const
{
    static const Curve kNone[kCurveCount];
    const FileAdjust* fa = AdjustOf(ShownPath());
    if (!fa) return kNone;
    const AdjustSet& set = fa->set;
    const int i = toolDrag_ || spaceEdit_ ? adjustIndex_ : PeekRegion(set);
    return i >= 0 && size_t(i) < set.rois.size() ? set.rois[size_t(i)].curves : set.curves;
}

bool App::BeginToolEdit()
{
    if (!image_ || Decoding() || ShownPath().empty() || !savedOver_.empty() || !BrowseEditable()) return false;
    const std::wstring key = AdjustKey(ShownPath());
    FileAdjust& fa = adjusts_[key];
    const AdjustSet before = fa.set;
    const int target = TargetRegion(fa.set);
    if (target == -2) {
        if (fa.set.Empty() && !fa.history.CanUndo() && !fa.history.CanRedo()) adjusts_.erase(key);
        return false;
    }
    adjustBefore_ = before;
    adjustIndex_ = target;
    const bool region = target >= 0;
    adjustStart_ = region ? fa.set.rois[size_t(target)].adj : fa.set.base;
    const Curve* curves = region ? fa.set.rois[size_t(target)].curves : fa.set.curves;
    for (uint32_t c = 0; c < kCurveCount; ++c) {
        curveStart_[c] = curves[c];
        if (curveStart_[c].IsIdentity()) curveStart_[c].points.clear();
    }
    return true;
}

// The colour circle (J): R at the top, then Y, G, C, B, M clockwise round the ring, each colour opposite its
// complement. A point p (in ring radii, y up) gives each channel its projection on that channel's direction: 100 at its
// own colour on the ring, -100 at its complement's, the three adding up to 0. Values that do not add up to 0 show where
// their projection lies.
namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kSin60 = 0.86602540378443864676;
const double kChannelDir[3][2] = {{0.0, 1.0}, {kSin60, -0.5}, {-kSin60, -0.5}};  // R, G, B

void CircleValues(double px, double py, int& r, int& g, int& b)
{
    const double reach = std::hypot(px, py);  // into the circle
    if (reach > 1.0) {
        px /= reach;
        py /= reach;
    }
    int v[3];
    for (int c = 0; c < 3; ++c) v[c] = std::clamp(int(std::lround(100.0 * (px * kChannelDir[c][0] + py * kChannelDir[c][1]))), -100, 100);
    r = v[0];
    g = v[1];
    b = v[2];
}

void CirclePoint(const Adjust& a, double& px, double& py)
{
    const int v[3] = {a.red, a.green, a.blue};
    px = py = 0;
    for (int c = 0; c < 3; ++c) {
        px += v[c] * kChannelDir[c][0] / 150.0;
        py += v[c] * kChannelDir[c][1] / 150.0;
    }
}

int WrapHue(double deg)  // -180..179
{
    double h = std::fmod(deg + 180.0, 360.0);
    if (h < 0) h += 360.0;
    return std::clamp(int(std::lround(h)) % 360 - 180, -180, 179);
}
}  // namespace

App::ColorPart App::ColorPartAt(int x, int y) const
{
    if (tool_ != Tool::Color || ClassicPanel() || !ToolsShown() || !image_ || image_->srcChannels < 3) return ColorPart::None;
    const RECT sq = ToolControlRect();
    if (x < sq.left || x >= sq.right || y < sq.top || y >= sq.bottom) return ColorPart::None;
    const double s = DpiScale(), cx = (sq.left + sq.right) * 0.5, cy = (sq.top + sq.bottom) * 0.5;
    const double wheel = WheelRadius(sq, float(s)), r = std::hypot(x - cx, y - cy);
    double hx = 0, hy = 0;
    if (ToolHandle(hx, hy) && std::hypot(hx - x, hy - y) <= 9.0 * s) return ColorPart::Rgb;  // the handle first
    const Adjust a = ShownAdjust();
    const double toRing = std::fabs(r - wheel), toCircle = std::fabs(r - SaturationRadius(float(wheel), a.saturation));
    const bool ring = r >= wheel - 8.0 * s && r <= wheel + 10.0 * s, circle = toCircle <= 6.0 * s;
    if (ring && (!circle || toRing <= toCircle)) return ColorPart::Hue;
    if (circle) return ColorPart::Saturation;
    return ColorPart::Rgb;
}

void App::ClearColorPart(ColorPart part, Adjust& a)
{
    switch (part) {
    case ColorPart::Rgb: a.red = a.green = a.blue = 0; break;
    case ColorPart::Hue: a.hue = 0; break;
    case ColorPart::Saturation: a.saturation = 0; break;
    default: break;
    }
}

bool App::ToolHandle(double& hx, double& hy) const
{
    return HandlePoint(ShownAdjust(), hx, hy);
}

bool App::HandlePoint(const Adjust& a, double& hx, double& hy) const
{
    const RECT sq = ToolControlRect();
    const double half = (sq.right - sq.left) * 0.5, cx = (sq.left + sq.right) * 0.5, cy = (sq.top + sq.bottom) * 0.5;
    const double wheel = WheelRadius(sq, DpiScale());
    switch (tool_) {
    case Tool::Tone:
        hx = cx + a.contrast / 100.0 * half;
        hy = cy - a.brightness / 100.0 * half;
        return true;
    case Tool::Color: {
        double px, py;
        CirclePoint(a, px, py);
        const double reach = std::max(1.0, std::hypot(px, py));  // (on the ring when it lies past it: a low colour temperature)
        px /= reach;
        py /= reach;
        hx = cx + px * wheel;
        hy = cy - py * wheel;
        return true;
    }
    default: return false;
    }
}

void App::SetToolValue(double x, double y, bool lock)
{
    const RECT sq = ToolControlRect();
    const double half = (sq.right - sq.left) * 0.5, cx = (sq.left + sq.right) * 0.5, cy = (sq.top + sq.bottom) * 0.5;
    const double wheel = WheelRadius(sq, DpiScale());
    const auto axis = [](double v) { return std::clamp(int(std::lround(v * 100.0)), -100, 100); };
    Adjust a = adjustStart_;
    // Shift: where the press found the handle is the anchor; the point keeps to one axis through it.
    double ax = 0, ay = 0;
    if (lock && !HandlePoint(adjustStart_, ax, ay)) lock = false;
    // B: across (the value along the bottom ruler) or up (the left one), whichever the point went further.
    const bool across = std::fabs(x - ax) >= std::fabs(y - ay);
    switch (tool_) {
    case Tool::Tone:  // right: more contrast, up: brighter
        if (!lock || across) a.contrast = axis((x - cx) / half);
        if (!lock || !across) a.brightness = axis((cy - y) / half);
        // The contrast turns about the image's median as the levels leave it, taken as it starts from 0.
        if (a.contrast == 0) a.pivot = 0;
        else if (a.pivot == 0) a.pivot = ContrastPivot();
        break;
    case Tool::Color: {
        const double px = (x - cx) / wheel, py = (cy - y) / wheel;
        if (colorPart_ == ColorPart::Hue) {
            // Round the ring: the hue turns as far as the pointer went round the centre since the press, either way
            // and as many times (the mark under a press on it stays under the pointer). At the centre the angle
            // means nothing: the hue stays.
            if (std::hypot(x - cx, y - cy) < 2.0) return;
            const double angle = std::atan2(px, py) * 180.0 / kPi;
            double step = std::fmod(angle - colorAngle_, 360.0);
            if (step > 180.0) step -= 360.0;
            if (step < -180.0) step += 360.0;
            colorAngle_ = angle;
            colorTurn_ += step;
            if (std::fabs(colorTurn_) >= 0.5) a.hue = WrapHue(adjustStart_.hue + colorTurn_);  // (180 stays 180)
            break;
        }
        if (colorPart_ == ColorPart::Saturation) {
            // In or out: the circle keeps the pointer's distance from it at the press.
            const double r = std::hypot(x - cx, y - cy);
            a.saturation = std::clamp(int(std::lround(adjustStart_.saturation + (r - colorRadius_) / (0.4 * wheel) * 100.0)), -100, 100);
            break;
        }
        double ux = px, uy = py;
        if (lock) {
            // Along the spoke (R-C, G-M or B-Y) the point went furthest along, kept inside the circle on it: one
            // channel gains what the other two lose.
            const double qx = (ax - cx) / wheel, qy = (cy - ay) / wheel, dx = px - qx, dy = py - qy;
            int best = 0;
            double t = 0;
            for (int c = 0; c < 3; ++c) {
                const double along = dx * kChannelDir[c][0] + dy * kChannelDir[c][1];
                if (std::fabs(along) > std::fabs(t)) {
                    best = c;
                    t = along;
                }
            }
            const double ex = kChannelDir[best][0] * (t < 0 ? -1 : 1), ey = kChannelDir[best][1] * (t < 0 ? -1 : 1);
            // How far the circle lets it go from q that way: |q + e d| = 1.
            const double qe = qx * ex + qy * ey, room = qe * qe - (qx * qx + qy * qy) + 1.0;
            const double reach = std::min(std::fabs(t), std::max(0.0, -qe + std::sqrt(std::max(0.0, room))));
            ux = qx + ex * reach;
            uy = qy + ey * reach;
        }
        CircleValues(ux, uy, a.red, a.green, a.blue);
        break;
    }
    default: return;
    }
    FileAdjust* fa = AdjustOf(ShownPath());
    if (!fa) return;
    if (adjustIndex_ < 0) fa->set.base = a;
    else if (size_t(adjustIndex_) < fa->set.rois.size()) fa->set.rois[size_t(adjustIndex_)].adj = a;
    Invalidate();
}

// The values of tool t back to 0 (the curves are not Adjust values: ResetTool clears them).
void App::ClearToolValues(Tool t, Adjust& a)
{
    switch (t) {
    case Tool::Tone: a.brightness = a.contrast = a.pivot = 0; break;
    case Tool::Levels: a.ClearLevels(); break;
    case Tool::Color: a.red = a.green = a.blue = a.hue = a.saturation = 0; break;
    default: break;
    }
}

// The reset icon: everything the open tool adjusts (of the image, or of the selected region) back to 0; the curves'
// every curve (the channels' too, not only the picked ones). One undo step.
void App::ResetTool()
{
    if (!BeginToolEdit()) return;
    if (FileAdjust* fa = AdjustOf(ShownPath())) {
        Adjust a = adjustStart_;
        ClearToolValues(tool_, a);
        if (adjustIndex_ < 0) fa->set.base = a;
        else if (size_t(adjustIndex_) < fa->set.rois.size()) fa->set.rois[size_t(adjustIndex_)].adj = a;
        if (tool_ == Tool::Curve)
            if (Curve* curves = TargetCurves())
                for (uint32_t c = 0; c < kCurveCount; ++c) curves[c].points.clear();
    }
    ToolRelease(false);
}

bool App::PanelPress(int x, int y, bool right)
{
    const int b = PanelButtonAt(x, y);
    if (b < 0) return false;
    if (b == 3) {
        ResetTool();
        return true;
    }
    if (b == 4 && tool_ == Tool::Color) {
        if (!right) AutoBalanceTool();
        return true;
    }
    if (b == 4) {  // Auto; right-click: how much of the samples it leaves beyond black and white
        if (!right) {
            AutoLevelsTool();
            return true;
        }
        static const double kClips[] = {0.1, 0.2, 0.5};
        double next = kClips[0];
        for (const double c : kClips)
            if (c > settings_.levelsAutoClip + 1e-9) {
                next = c;
                break;
            }
        settings_.levelsAutoClip = next;
        Remember(L"levels-auto-clip");
        Toast(L"Auto levels: " + std::wstring(next == 0.1 ? L"0.1" : next == 0.2 ? L"0.2" : L"0.5") + L"% of the samples beyond black and white",
              1800);
        return true;
    }
    if (right) return true;
    if (b >= 8) {
        if (PanelStateTabs() == 1) NextColourState();
        else SwitchColour(ColourState(b - 8));
        return true;
    }
    if (b == 7) {
        const D2D1_RECT_F r = PanelPresetsRect();
        ShowPresetMenu(POINT{LONG(r.left), LONG(r.top)}, true);
        return true;
    }
    if ((view_.channelMode >= 1 && view_.channelMode <= 3) || (view_.channelMode == 4 && image_->IsCmyk())) {
        Toast(L"One channel is shown alone: the buttons pick channels in the colour view (Ctrl+`)", 2200);
        return true;
    }
    const uint32_t all = CurveAll(), bit = b == 5 ? 8u : 1u << b;
    const uint32_t picked = (CurveMask() ^ bit) & all;  // from what is picked now (an RGB picture's three of the four)
    if (picked == 0) {
        Toast(L"At least one channel stays picked", 1400);
        return true;
    }
    // A CMYK picture's K kept as it was when an RGB picture changes the mask, and the other way round.
    curveMask_ = (curveMask_ & ~all) | picked;
    curveHot_ = -1;
    Invalidate();
    return true;
}

bool App::ToolPress(int x, int y, bool right, bool shift)
{
    if (!InAdjustPanel(x, y)) {
        if (!InMeasurePanel(x, y)) return false;
        if (measure_ == Tool::Stats) {  // (elsewhere in it the statistics only show)
            if (!right && InRegionHistogram(x, y)) ToggleHistogramRange();
        } else if (const int row = TagRowAt(x, y); row >= 0) {  // a row of the list: to that tag
            JumpToTag(TagOfRow(row));
        }
        return true;
    }
    if (PanelPress(x, y, right)) return true;
    if (!ToolUsable(tool_, true)) return true;
    if (ClassicPanel()) return ClassicPress(x, y, right);
    if (tool_ == Tool::Levels) return LevelsPress(x, y, right);
    const RECT sq = ToolControlRect();
    const bool inSquare = x >= sq.left && x < sq.right && y >= sq.top && y < sq.bottom;
    if (tool_ == Tool::Curve) {
        if (!BeginToolEdit()) return true;
        CurvePress(x, y, right);
        if (!right && curveDrag_ >= 0) {
            toolDrag_ = true;
            SetCapture(hwnd_);
        } else {
            ToolRelease(false);
        }
        return true;
    }
    // On the handle, it is taken where it is (a press alone moves nothing); elsewhere in the control it comes to the
    // cursor. The title row takes the press and does nothing. The colour circle: the ring takes the hue, the
    // saturation circle the saturation (ColorPartAt).
    double hx = 0, hy = 0;
    const bool onHandle = ToolHandle(hx, hy) && std::hypot(hx - x, hy - y) <= 9.0 * DpiScale();
    if (!inSquare && !onHandle) return true;
    const ColorPart part = tool_ == Tool::Color ? ColorPartAt(x, y) : ColorPart::None;
    if (!BeginToolEdit()) return true;
    if (right) {  // right-click: the tool's values back to 0 (the colour circle: those of the part under it)
        Adjust a = adjustStart_;
        if (tool_ == Tool::Color) ClearColorPart(part == ColorPart::None ? ColorPart::Rgb : part, a);
        else ClearToolValues(tool_, a);
        if (FileAdjust* fa = AdjustOf(ShownPath())) {
            if (adjustIndex_ < 0) fa->set.base = a;
            else if (size_t(adjustIndex_) < fa->set.rois.size()) fa->set.rois[size_t(adjustIndex_)].adj = a;
        }
        ToolRelease(false);
        return true;
    }
    colorPart_ = part;
    const bool point = tool_ != Tool::Color || part == ColorPart::Rgb;
    grabX_ = onHandle && point ? hx - x : 0.0;
    grabY_ = onHandle && point ? hy - y : 0.0;
    if (part == ColorPart::Hue || part == ColorPart::Saturation) {
        const double cx = (sq.left + sq.right) * 0.5, cy = (sq.top + sq.bottom) * 0.5;
        colorAngle_ = std::atan2(x - cx, cy - y) * 180.0 / kPi;
        colorTurn_ = 0;
        colorRadius_ = std::hypot(x - cx, y - cy);
        colorHot_ = part;
    }
    toolDrag_ = true;
    SetCapture(hwnd_);
    ToolMove(x, y, shift);
    return true;
}

void App::ToolMove(int x, int y, bool shift)
{
    if (!toolDrag_) return;
    if (tool_ == Tool::Curve) CurveMove(x, y);
    else if (ClassicPanel()) ClassicMove(x, shift);
    else if (tool_ == Tool::Levels) LevelsMove(x, y, shift);
    else SetToolValue(x + grabX_, y + grabY_, shift);
}

// One undo step a press: nothing changed (or every change taken back), nothing happened, and a region made for it
// goes again.
void App::ToolRelease(bool cancel)
{
    const bool held = toolDrag_;
    toolDrag_ = false;
    curveDrag_ = -1;
    colorPart_ = ColorPart::None;
    levelsPart_ = -1;
    levelsLock_ = 0;
    classicRow_ = -1;
    if (held && GetCapture() == hwnd_) ReleaseCapture();
    const auto it = adjusts_.find(AdjustKey(ShownPath()));
    if (it == adjusts_.end()) {
        Invalidate();
        return;
    }
    AdjustSet& set = it->second.set;
    if (cancel) {
        set = adjustBefore_;
    } else {
        const bool region = adjustIndex_ >= 0 && size_t(adjustIndex_) < set.rois.size();
        Curve* curves = region ? set.rois[size_t(adjustIndex_)].curves : set.curves;
        for (uint32_t c = 0; c < kCurveCount; ++c)
            if (curves[c].IsIdentity()) curves[c].points.clear();  // back on the diagonal: no curve at all
        const Adjust now = region ? set.rois[size_t(adjustIndex_)].adj : set.base;
        if (now == adjustStart_ && std::equal(curves, curves + kCurveCount, curveStart_)) {
            set = adjustBefore_;
        } else {
            it->second.history.Record(adjustBefore_, set);
            cropWasLast_ = false;
            NoteColourEdit(adjustBefore_, set);
        }
        if (tool_ != Tool::Curve && LogEnabled())
            Log("adjust press: %s -> %s", WideToUtf8(AdjustText(adjustStart_)).c_str(), WideToUtf8(AdjustText(now)).c_str());
        if (tool_ == Tool::Curve && LogEnabled()) {
            std::string pts = region ? Format(" region %d of %zu", adjustIndex_, set.rois.size()) : std::string(" image");
            for (uint32_t k = 0; k < kCurveCount; ++k) {
                pts += " [";
                for (const CurvePoint& p : curves[k].points) pts += Format("%s%.3f,%.3f", &p == curves[k].points.data() ? "" : " ", p.x, p.y);
                pts += "]";
            }
            Log("curve press: %s, undo %s:%s", set == adjustBefore_ ? "changed nothing" : "recorded", it->second.history.CanUndo() ? "yes" : "no",
                pts.c_str());
        }
    }
    if (set.Empty() && !it->second.history.CanUndo() && !it->second.history.CanRedo()) adjusts_.erase(it);
    Invalidate();
}

uint32_t App::CurveAll() const { return image_ && image_->IsCmyk() ? 15u : 7u; }

uint32_t App::CurveChannels() const { return !image_ || image_->srcChannels < 3 ? 0u : image_->IsCmyk() ? 4u : 3u; }

uint32_t App::CurveMask() const
{
    if (!image_ || image_->srcChannels < 3) return 7;
    const uint32_t all = CurveAll();
    if (view_.channelMode >= 1 && view_.channelMode <= 3) return 1u << (view_.channelMode - 1);
    if (view_.channelMode == 4 && all == 15) return 8;  // K shown alone
    return (curveMask_ & all) ? (curveMask_ & all) : all;
}

int App::CurvesOf(Curve* all, uint32_t mask, Curve* out[4]) const
{
    if (mask == CurveAll()) {
        out[0] = &all[kCurveMaster];
        return 1;
    }
    int n = 0;
    for (uint32_t c = 0; c < 3; ++c)
        if (mask >> c & 1u) out[n++] = &all[kCurveRed + c];
    if (mask & 8u) out[n++] = &all[kCurveK];
    return n;
}

// The histogram under the curve: of the selection (what a press adjusts), else of the whole image; made again only
// when one of them changes.
void App::UpdateCurveHistogram()
{
    if (tool_ != Tool::Curve || !image_ || !ToolsShown()) return;
    int want[4] = {-1, -1, -1, -1};
    if (hasRoi_) {
        want[0] = std::clamp(roiX0_, 0, int(image_->FullWidth()));
        want[1] = std::clamp(roiY0_, 0, int(image_->FullHeight()));
        want[2] = std::clamp(roiX1_, 0, int(image_->FullWidth()));
        want[3] = std::clamp(roiY1_, 0, int(image_->FullHeight()));
    }
    if (curveBinsOf_.lock() == image_ && std::equal(want, want + 4, curveBinsRect_)) return;
    std::copy(want, want + 4, curveBinsRect_);
    curveBinsOf_ = image_;
    std::fill(std::begin(curveBins_), std::end(curveBins_), 0u);
    const int* r = want[0] >= 0 ? want : nullptr;
    if (r && (r[2] <= r[0] || r[3] <= r[1])) return;
    const double t0 = NowMs();
    std::string err;
    if (swapReady_ && gpu_ && renderer_.Histogram(*gpu_, *image_, r, curveBins_, err)) {
        Log("curve histogram on the GPU%s: %.2f ms", r ? " (selection)" : "", NowMs() - t0);
        return;
    }
    int own[4];
    if (r) RectInMemory(r, own);
    SampleHistogram(*image_, r ? own : nullptr, curveBins_);
    Log("curve histogram on the CPU%s (%s): %.2f ms", r ? " (selection)" : "", err.c_str(), NowMs() - t0);
}

Curve* App::TargetCurves()
{
    FileAdjust* fa = AdjustOf(ShownPath());
    if (!fa) return nullptr;
    if (adjustIndex_ < 0) return fa->set.curves;
    return size_t(adjustIndex_) < fa->set.rois.size() ? fa->set.rois[size_t(adjustIndex_)].curves : nullptr;
}

void App::AutoColor()
{
    if (toolDrag_ || !image_ || Decoding() || panning_ || selecting_ || barDrag_ >= 0 || ShownPath().empty() || !savedOver_.empty() ||
        !BrowseEditable())
        return;
    if (image_->IsCmyk()) {  // its samples are taken as R G B light
        Toast(L"Auto colour: not for CMYK inks", 1200);
        return;
    }
    const std::wstring key = AdjustKey(ShownPath());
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
        RectInMemory(rect, rect);
        r = rect;
    }
    const double t0 = NowMs();
    Curve curves[kCurveCount];
    const bool linear = LinearColorImage(*image_);
    if (!linear) {
        AutoCurves(*image_, r, curves);
    } else if (!StfAutoCurves(r, curves)) {
        set = before;
        if (set.Empty() && !fa.history.CanUndo() && !fa.history.CanRedo()) adjusts_.erase(key);
        Toast(L"Auto colour: no spread of values to work from", 1200);
        return;
    }
    Curve* dst = target >= 0 ? set.rois[size_t(target)].curves : set.curves;
    const std::wstring what = std::wstring(linear ? L"Auto colour (STF of each colour)" : image_->srcChannels >= 3 ? L"Auto colour" : L"Auto contrast") +
                              (target >= 0 ? L" \u00B7 ROI" : L"");
    const bool same = std::equal(curves, curves + kCurveCount, dst);
    if (LogEnabled()) {
        std::string pts;
        for (const Curve& c : curves) {
            pts += " [";
            for (const CurvePoint& p : c.points) pts += Format("%s%.4f,%.4f", &p == c.points.data() ? "" : " ", p.x, p.y);
            pts += "]";
        }
        Log("auto colour of the %s%s: %.1f ms%s:%s", target >= 0 ? "region" : "image", linear ? " (linear: each colour's STF)" : "",
            NowMs() - t0, same ? ", no change" : "", pts.c_str());
    }
    if (same) {  // as it is already (a region made for it goes again)
        set = before;
        if (set.Empty() && !fa.history.CanUndo() && !fa.history.CanRedo()) adjusts_.erase(key);
        // T's result is the quick colour (E) all the same: a colour FITS frame opened with it (AutoColorOnOpen) gives
        // it to the next frames so, to see a series through one adjustment.
        if (!set.Empty()) NoteColourEdit(AdjustSet{}, set);
        Toast(what + (linear ? L": no change  \u00B7  E gives it to other frames" : L": no change"), linear ? 1800 : 1200);
        return;
    }
    std::copy(curves, curves + kCurveCount, dst);
    fa.history.Record(before, set);
    cropWasLast_ = false;
    NoteColourEdit(before, set);
    Toast(what, 1200);
    Invalidate();
}

bool App::StfAutoCurves(const int* rect, Curve curves[kCurveCount])
{
    for (uint32_t c = 0; c < kCurveCount; ++c) curves[c].points.clear();
    if (!image_) return false;
    const double white = AdjustMax(*image_);  // the curves' 1, also for a region's
    if (!rect) {
        MeasureShownStretch();
        return StfCurves(*image_, stretchStats_, white, curves + 1);
    }
    const ImagePtr part = CropImage(*image_, uint32_t(rect[0]), uint32_t(rect[1]), uint32_t(rect[2] - rect[0]), uint32_t(rect[3] - rect[1]));
    return part && StfCurves(*part, MeasureStretch(*part), white, curves + 1);
}

void App::AutoColorOnOpen(bool savedOver)
{
    if (!settings_.fitsAutoColor || !image_ || ShownPath().empty() || !LinearColorImage(*image_)) return;
    const std::wstring key = AdjustKey(ShownPath());
    if (!autoColored_.emplace(key, true).second || savedOver || adjusts_.count(key)) return;
    const double t0 = NowMs();
    Curve curves[kCurveCount];
    if (!StfAutoCurves(nullptr, curves)) return;
    FileAdjust& fa = adjusts_[key];
    const AdjustSet before = fa.set;
    std::copy(curves, curves + kCurveCount, fa.set.curves);
    fa.history.Record(before, fa.set);
    Log("  auto colour on open (each colour's STF as its curve): %.1f ms", NowMs() - t0);
}

void App::SetFitsAutoColor(bool on)
{
    settings_.fitsAutoColor = on;
    Remember(L"fits-auto-color");
    loader_.SetFitsAutoColor(on);
    if (on && !Decoding()) AutoColorOnOpen(false);  // the colour FITS on screen too, unless it has an adjustment
    Toast(on ? L"Auto colour on open: a colour FITS opens with T's colour (Ctrl+Z takes it off)"
             : L"Auto colour on open: off, a colour FITS opens as stored (linear)", 1800);
    Invalidate();
}

bool App::CurveAt(int x, int y, float& u, float& v) const
{
    const RECT sq = ToolControlRect();
    const float span = float(std::max(1L, sq.right - sq.left - 1));
    u = float(x - sq.left) / span;
    v = float(sq.bottom - 1 - y) / span;
    return u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f;
}

// Two points of different curves count as one place (a marker in the mix of their colours, one grab) when they are
// within this of each other (curve units: about a pixel of the square).
constexpr float kSamePlace = 0.004f;
// Points keep at least this far apart in x (curve units): about four pixels of the square at its usual size.
constexpr float kCurveGap = 1.0f / 128;

// The nearest point of the curves being edited (the master's, or the picked channels') within reach of (x, y).
bool App::CurveHit(int x, int y, float& px, float& py) const
{
    Curve* edited[4];
    const int n = CurvesOf(const_cast<Curve*>(ShownCurves()), CurveMask(), edited);
    const RECT sq = ToolControlRect();
    static const CurvePoint kEnds[2] = {{0, 0}, {1, 1}};  // a curve not made yet: its ends
    const float span = float(std::max(1L, sq.right - sq.left - 1));
    const float reach = 8.0f * DpiScale();
    bool found = false;
    float bestD = reach * reach;
    for (int k = 0; k < n; ++k) {
        const Curve& c = *edited[k];
        const CurvePoint* pts = c.points.empty() ? kEnds : c.points.data();
        const size_t count = c.points.empty() ? 2 : c.points.size();
        for (size_t i = 0; i < count; ++i) {
            const float dx = sq.left + pts[i].x * span - float(x), dy = sq.bottom - 1 - pts[i].y * span - float(y);
            if (dx * dx + dy * dy <= bestD) {
                bestD = dx * dx + dy * dy;
                px = pts[i].x;
                py = pts[i].y;
                found = true;
            }
        }
    }
    return found;
}

int App::CurvePointAt(int x, int y) const
{
    float px, py;
    return CurveHit(x, y, px, py) ? 0 : -1;
}

void App::UpdateCurveHot(int x, int y)
{
    float px, py;
    if (CurveHit(x, y, px, py)) {
        curveHot_ = 0;
        curveHotX_ = px;
        curveHotY_ = py;
    } else {
        curveHot_ = -1;
        curveHotX_ = curveHotY_ = -1;
    }
}

void App::CurvePress(int x, int y, bool right)
{
    Curve* all = TargetCurves();
    if (!all) return;
    Curve* edited[4];
    const int n = CurvesOf(all, CurveMask(), edited);
    float u, v;
    const bool inside = CurveAt(x, y, u, v);
    float hx = 0, hy = 0;
    const bool hit = CurveHit(x, y, hx, hy);
    const auto there = [&](const CurvePoint& p) { return std::fabs(p.x - hx) <= kSamePlace && std::fabs(p.y - hy) <= kSamePlace; };
    std::fill(std::begin(curveDragAt_), std::end(curveDragAt_), -1);
    curveDrag_ = -1;
    if (right) {  // a point goes (of every picked channel that has one there); an end goes back to its corner
        if (!hit) return;
        for (int k = 0; k < n; ++k) {
            Curve& c = *edited[k];
            const auto at = std::find_if(c.points.begin(), c.points.end(), there);
            if (at == c.points.end()) continue;
            const size_t i = size_t(at - c.points.begin()), last = c.points.size() - 1;
            if (i == 0) c.points[0] = CurvePoint{0, 0};
            else if (i == last) c.points[last] = CurvePoint{1, 1};
            else c.points.erase(at);
            if (c.IsIdentity()) c.points.clear();
        }
        UpdateCurveHot(x, y);
        Invalidate();
        return;
    }
    if (!hit && !inside) return;
    u = std::clamp(u, 0.0f, 1.0f);
    v = std::clamp(v, 0.0f, 1.0f);
    // On a point: every picked channel with a point there takes it (a channel with none stays out of it). Elsewhere
    // each picked channel gets a point there, or its nearest one comes.
    curveGrabU_ = hit ? hx - u : 0.0f;
    curveGrabV_ = hit ? hy - v : 0.0f;
    bool any = false, full = false;
    for (int k = 0; k < n; ++k) {
        Curve& c = *edited[k];
        std::vector<CurvePoint> pts = c.points;
        if (pts.empty()) pts = {CurvePoint{0, 0}, CurvePoint{1, 1}};
        int at = -1;
        if (hit) {
            const auto found = std::find_if(pts.begin(), pts.end(), there);
            if (found != pts.end()) at = int(found - pts.begin());
        } else if (u <= pts.front().x + kCurveGap) {  // beyond an end, that end comes to the cursor
            at = 0;
        } else if (u >= pts.back().x - kCurveGap) {
            at = int(pts.size() - 1);
        } else {  // between two points a new one, unless one is as good as there already (that one comes)
            size_t j = 1;
            while (pts[j].x < u) ++j;  // pts[j - 1].x < u <= pts[j].x
            if (u - pts[j - 1].x < kCurveGap) at = int(j - 1);
            else if (pts[j].x - u < kCurveGap) at = int(j);
            else if (pts.size() >= kMaxCurvePoints) full = true;
            else {
                pts.insert(pts.begin() + ptrdiff_t(j), CurvePoint{u, v});
                at = int(j);
            }
        }
        if (at < 0) continue;
        c.points = std::move(pts);
        curveDragAt_[k] = at;
        any = true;
    }
    if (full && !any) Toast(L"Up to 16 points on a curve (right-click takes one away)", 1800);
    if (!any) return;
    curveDrag_ = 0;
    CurveMove(x, y);
}

void App::CurveMove(int x, int y)
{
    Curve* all = TargetCurves();
    if (!all) return;
    if (curveDrag_ < 0) {
        UpdateCurveHot(x, y);
        Invalidate();  // the value under the cursor follows it
        return;
    }
    Curve* edited[4];
    const int n = CurvesOf(all, CurveMask(), edited);
    float u, v;
    CurveAt(x, y, u, v);
    // The channels dragged together keep together: the room between neighbours is the narrowest of theirs.
    float lo = 0.0f, hi = 1.0f;
    bool any = false;
    for (int k = 0; k < n; ++k) {
        const std::vector<CurvePoint>& pts = edited[k]->points;
        const int at = curveDragAt_[k];
        if (at < 0 || size_t(at) >= pts.size()) continue;
        const size_t i = size_t(at), last = pts.size() - 1;
        if (i > 0) lo = std::max(lo, pts[i - 1].x + kCurveGap);
        if (i < last) hi = std::min(hi, pts[i + 1].x - kCurveGap);
        any = true;
    }
    if (!any) return;
    const CurvePoint now{std::clamp(u + curveGrabU_, lo, std::max(lo, hi)), std::clamp(v + curveGrabV_, 0.0f, 1.0f)};
    for (int k = 0; k < n; ++k) {
        std::vector<CurvePoint>& pts = edited[k]->points;
        const int at = curveDragAt_[k];
        if (at >= 0 && size_t(at) < pts.size()) pts[size_t(at)] = now;
    }
    curveHot_ = 0;
    curveHotX_ = now.x;
    curveHotY_ = now.y;
    Invalidate();
}

void App::DrawCurveOverlay(const RECT& square, const Hud::PanelFootView& foot)
{
    const Curve* curves = ShownCurves();
    const bool rgb = image_->srcChannels >= 3;
    const uint32_t mask = CurveMask(), all = CurveAll(), channels = CurveChannels();
    const bool cmyk = image_->IsCmyk();
    // one channel shown alone (a CMYK picture's K too)
    const bool pinned = rgb && ((view_.channelMode >= 1 && view_.channelMode <= 3) || (cmyk && view_.channelMode == 4));
    Curve* edited[4];
    CurvesOf(const_cast<Curve*>(curves), mask, edited);
    const Curve& curve = *edited[0];  // the first curve being edited: the one the value shows
    Hud::CurveView cv;
    cv.bins = curveBins_;
    cv.planes = !rgb ? 1u : pinned ? mask : all;
    cv.mask = mask;
    cv.sub = rgb && mask != all;
    cv.cmyk = cmyk;
    cv.hover = panelHot_ >= 0 && panelHot_ < 3 ? 1u << panelHot_ : panelHot_ == 5 ? 8u : 0u;
    cv.curve = pinned ? nullptr : &curves[kCurveMaster];
    const auto curveOf = [&](uint32_t c) -> const Curve& { return curves[c < 3 ? kCurveRed + c : kCurveK]; };
    if (rgb)
        for (uint32_t c = 0; c < channels; ++c)
            if (!pinned || (mask >> c & 1u)) cv.channels[c] = &curveOf(c);
    // The composite view over channel curves (auto colour leaves its colour part there): the master works on what
    // they give, so the histogram is of that, each bin spread over the codes its range goes to.
    uint32_t through[kHistogramBins];
    if (rgb && mask == all) {
        bool any = false;
        for (uint32_t c = 0; c < channels; ++c) {
            const Curve& k = curveOf(c);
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
    cv.hotX = curveHot_ >= 0 ? curveHotX_ : -1.0f;
    cv.hotY = curveHot_ >= 0 ? curveHotY_ : -1.0f;
    // In -> out in the image's own units: of the point under the cursor (or dragged), else of the cursor's column.
    double in = -1, out = 0;
    if (curveHot_ >= 0) {
        in = curveHotX_;
        out = curveHotY_;
    } else if (float u, v; CurveAt(mouse_.x, mouse_.y, u, v)) {
        in = u;
        out = curve.At(u);
    }
    if (in >= 0) {
        const double nominal = AdjustMax(*image_);
        wchar_t buf[96];
        if (image_->type == PixelType::F32) swprintf(buf, 96, nominal > 1 ? L"%.1f \u2192 %.1f" : L"%.3f \u2192 %.3f", in * nominal, out * nominal);
        else swprintf(buf, 96, L"%.0f \u2192 %.0f", std::floor(in * nominal + 0.5), std::floor(out * nominal + 0.5));
        cv.value = buf;
    }
    // The original's curves, where they are others (a channel's while it is shown, one not picked left out).
    const AdjustSet was = MarkedOriginal();
    if (!was.Empty()) {
        const auto other = [](const Curve& p, const Curve& q) {
            for (int i = 0; i <= 64; ++i) {
                const double u = i / 64.0;
                if (std::fabs((p.Empty() ? u : p.At(u)) - (q.Empty() ? u : q.At(u))) > 0.003) return true;
            }
            return false;
        };
        if (!pinned && other(was.curves[kCurveMaster], curves[kCurveMaster])) cv.was = &was.curves[kCurveMaster];
        for (uint32_t c = 0; c < channels && rgb; ++c)
            if (const Curve& k = was.curves[c < 3 ? kCurveRed + c : kCurveK]; (mask >> c & 1u) && other(k, curveOf(c))) cv.wasChannels[c] = &k;
    }
    cv.foot = &foot;
    hud_.CurveOverlay(square, cv);
}

// ---------------------------------------------------------------------------------------------- levels strip
// Where the strip puts its values (client px): across, a value of the image (1.0 its white) from left to one, and
// past it (an image with headroom) on a log2 scale up to right at the headroom's top; up, a handle's height from
// bottom (-100) through mid (0) to top (+100). The markers' row under it all.
struct LevelsAxes {
    double left = 0, right = 0, one = 0, top = 0, bottom = 0, mid = 0, markerTop = 0, markerBottom = 0, head = 1;
    double X(double v) const
    {
        if (!(v > 0)) return left;
        if (v <= 1.0 || head <= 1.0) return left + (one - left) * std::min(v, 1.0);
        return one + (right - one) * std::min(1.0, std::log2(v) / std::log2(head));
    }
    double V(double x) const
    {
        if (x <= one || head <= 1.0) return (x - left) / (one - left);
        return std::exp2(std::min(1.0, (x - one) / (right - one)) * std::log2(head));
    }
    double Y(double h) const { return mid - h / 100.0 * (mid - top); }
    int H(double y) const { return std::clamp(int(std::lround((mid - y) / (mid - top) * 100.0)), -100, 100); }
};

namespace {
constexpr double kLvZone = 0.12;    // the strip's part past 1.0 (an image with headroom)
constexpr double kLvReach = 22;     // px at 100%: a press this near a handle takes it
constexpr double kLvLock = 6;       // px at 100%: Shift's axis is the way the pointer went this far
constexpr double kLvDetent = 6;     // px at 100%: the white point holds at 1.0 this near it
constexpr double kLvEvMs = 1200;    // the exposure's readout after a wheel notch
constexpr int kLvBins = 1024, kLvHeadBins = 128;  // the samples counted: 0..1, then the headroom on a log2 scale

int LevelsBin(float v, double head)
{
    if (!(v > 0)) return 0;
    if (v < 1.0f || head <= 1.0) return std::min(int(v * kLvBins), kLvBins - 1);
    return kLvBins + std::min(kLvHeadBins - 1, int(std::log2(double(v)) / std::log2(head) * kLvHeadBins));
}

void LevelsBinRange(int b, double head, double& v0, double& v1)
{
    if (b < kLvBins) {
        v0 = double(b) / kLvBins;
        v1 = double(b + 1) / kLvBins;
        return;
    }
    const double k = std::log2(std::max(head, 1.0)) / kLvHeadBins;
    v0 = std::exp2(double(b - kLvBins) * k);
    v1 = std::exp2(double(b - kLvBins + 1) * k);
}

// n spread over the columns [x0, x1) (column i: [i, i + 1)) by how much of each it covers.
void Spread(std::vector<double>& cols, double x0, double x1, double n)
{
    if (cols.empty()) return;
    const double last = double(cols.size()) - 1e-6;
    double lo = std::clamp(std::min(x0, x1), 0.0, last), hi = std::clamp(std::max(x0, x1), 0.0, last);
    if (hi - lo < 1e-9) {
        cols[size_t(lo)] += n;
        return;
    }
    for (size_t i = size_t(lo); i <= size_t(hi); ++i) cols[i] += n * (std::min(hi, i + 1.0) - std::max(lo, double(i))) / (hi - lo);
}

// The columns smoothed a little (1 2 3 2 1) as the curves' histogram is, as heights 0..1 of their tallest between
// from and to (the ends, where the clipped values pile up, left out of that).
std::vector<double> Heights(const std::vector<double>& cols, size_t from, size_t to)
{
    std::vector<double> h(cols.size());
    for (size_t i = 0; i < cols.size(); ++i) {
        static const double kW[5] = {1, 2, 3, 2, 1};
        double sum = 0, weight = 0;
        for (int k = -2; k <= 2; ++k) {
            const ptrdiff_t j = ptrdiff_t(i) + k;
            if (j < 0 || size_t(j) >= cols.size()) continue;
            sum += kW[k + 2] * cols[size_t(j)];
            weight += kW[k + 2];
        }
        h[i] = sum / weight;
    }
    double most = 0;
    for (size_t i = from; i < std::min(to, h.size()); ++i) most = std::max(most, h[i]);
    if (most <= 0)
        for (const double v : h) most = std::max(most, v);
    if (most > 0)
        for (double& v : h) v = std::min(1.0, v / most);
    return h;
}

std::wstring EvText(double ev)
{
    wchar_t b[32];
    swprintf(b, std::size(b), L"%+.2f EV", std::fabs(ev) < 0.005 ? 0.0 : ev);
    return b;
}
}  // namespace

LevelsAxes App::LevelsGeometry() const
{
    const RECT sq = ToolControlRect();
    const double s = DpiScale();
    // Edge to edge, as B's square: 0 and the heights' -100 on the frame's left and bottom edges, 1.0 (or the
    // headroom's end) and +100 on its right and top ones; the markers on the bottom ruler, over the histograms.
    LevelsAxes ax;
    ax.head = image_ ? AdjustHeadroom(*image_) : 1.0;
    ax.left = sq.left + 1;
    ax.right = sq.right - 1;
    ax.markerBottom = sq.bottom - 2;
    ax.markerTop = ax.markerBottom - std::round(15 * s);  // the handles' marks on the bottom ruler, B's length
    ax.bottom = sq.bottom - 1;
    ax.top = sq.top + 1;
    ax.mid = std::floor((ax.top + ax.bottom) * 0.5) + 0.5;
    ax.one = ax.head > 1.0 ? std::round(ax.left + (ax.right - ax.left) * (1.0 - kLvZone)) : ax.right;
    return ax;
}

int App::LevelsTop() const
{
    const double head = image_ ? AdjustHeadroom(*image_) : 1.0;
    return std::clamp(int(std::lround(head * kLevelsUnit)), kLevelsUnit, kLevelsMaxWhite);
}

bool App::LevelsHandlePoint(const Adjust& a, int part, double& hx, double& hy) const
{
    const LevelsAxes ax = LevelsGeometry();
    const double bp = a.black / double(kLevelsUnit), wp = a.white / double(kLevelsUnit);
    switch (part) {
    case kLvBlack: hx = ax.X(bp); hy = ax.Y(a.shadow); return true;
    case kLvMid: hx = ax.X(bp + std::clamp(a.mid, kMidMin, kMidMax) / 1000.0 * (wp - bp)); hy = ax.Y(a.midContrast); return true;
    case kLvWhite: hx = ax.X(wp); hy = ax.Y(a.highlight); return true;
    default: return false;
    }
}

int App::LevelsHandleAt(int x, int y) const
{
    if (!LevelsStrip() || !ToolsShown() || !image_) return -1;
    const LevelsAxes ax = LevelsGeometry();
    const Adjust a = ShownAdjust();
    const double s = DpiScale();
    const bool row = y >= ax.markerTop - 3 * s && y <= ax.markerBottom + 4 * s;  // the marks' (the bottom ruler)
    int best = -1;
    double bestD = kLvReach * s;
    for (const int p : {kLvMid, kLvBlack, kLvWhite}) {  // the mid first: drawn over the others, it wins a tie
        double hx = 0, hy = 0;
        LevelsHandlePoint(a, p, hx, hy);
        double d = std::hypot(hx - x, hy - y);
        if (row && std::fabs(hx - x) <= 9 * s) d = std::min(d, std::fabs(hx - x));
        if (d < bestD) {
            bestD = d;
            best = p;
        }
    }
    return best;
}

void App::StoreTarget(const Adjust& a)
{
    FileAdjust* fa = AdjustOf(ShownPath());
    if (!fa) return;
    if (adjustIndex_ < 0) fa->set.base = a;
    else if (size_t(adjustIndex_) < fa->set.rois.size()) fa->set.rois[size_t(adjustIndex_)].adj = a;
    Invalidate();
}

bool App::LevelsPress(int x, int y, bool right)
{
    const RECT sq = ToolControlRect();
    const int part = LevelsHandleAt(x, y);
    if (part < 0 && (x < sq.left || x >= sq.right || y < sq.top || y >= sq.bottom)) return true;  // the title row
    levelsHintUntil_ = 0;
    if (right) {  // a handle's values back, elsewhere all of them
        LevelsReset(part);
        return true;
    }
    if (!BeginToolEdit()) return true;
    levelsPart_ = part >= 0 ? part : kLvExposure;
    levelsLock_ = 0;
    levelsPressX_ = x;
    levelsPressY_ = y;
    toolDrag_ = true;
    SetCapture(hwnd_);
    Invalidate();
    return true;
}

void App::LevelsMove(int x, int y, bool shift)
{
    if (levelsPart_ < 0) return;
    double dx = x - levelsPressX_, dy = y - levelsPressY_;
    if (!shift) levelsLock_ = 0;
    else if (levelsLock_ == 0 && std::hypot(dx, dy) >= kLvLock * DpiScale()) levelsLock_ = std::fabs(dx) >= std::fabs(dy) ? 1 : 2;
    if (shift && levelsLock_ == 0) dx = dy = 0;  // which way: not clear yet
    if (levelsLock_ == 1) dy = 0;
    if (levelsLock_ == 2) dx = 0;
    Adjust a = adjustStart_;
    LevelsDrag(a, levelsPart_, dx, dy);
    StoreTarget(a);
}

// A handle follows the pointer from where the press found it (a value not moved stays as it was); the mid keeps
// its place between black and white as a part of the way. Elsewhere across: the white point follows the pointer,
// black with it (Expose); right darker, left brighter. The white point holds at 1.0 a little (an image with headroom).
void App::LevelsDrag(Adjust& a, int part, double dx, double dy) const
{
    const LevelsAxes ax = LevelsGeometry();
    const double s = DpiScale(), unit = kLevelsUnit;
    const Adjust& a0 = adjustStart_;
    const int top = LevelsTop();
    const auto at = [&](double v) { return int(std::lround(v * unit)); };
    double hx = 0, hy = 0;
    if (part != kLvExposure) LevelsHandlePoint(a0, part, hx, hy);
    switch (part) {
    case kLvBlack:
        if (dx != 0) a.black = std::clamp(at(ax.V(hx + dx)), 0, std::max(0, a0.white - kLevelsGap));
        if (dy != 0) a.shadow = ax.H(hy + dy);
        break;
    case kLvMid:
        if (dx != 0) {
            const double bp = a0.black / unit, wp = a0.white / unit;
            a.mid = std::clamp(int(std::lround((ax.V(hx + dx) - bp) / std::max(wp - bp, 1e-6) * 1000.0)), kMidMin, kMidMax);
        }
        if (dy != 0) a.midContrast = ax.H(hy + dy);
        break;
    case kLvWhite:
        if (dx != 0) {
            const double x = hx + dx;
            const int w = ax.head > 1.0 && std::fabs(x - ax.one) <= kLvDetent * s ? kLevelsUnit : at(ax.V(x));
            a.white = std::clamp(w, a0.black + kLevelsGap, std::max(top, a0.black + kLevelsGap));
        }
        if (dy != 0) a.highlight = ax.H(hy + dy);
        break;
    default: {  // the exposure
        if (dx == 0) break;
        const double wp0 = a0.white / unit, ref = std::min(wp0, top / unit);  // (one past the strip's end: from its end)
        double wp = wp0 * std::max(ax.V(ax.X(ref) + dx), 1e-6) / ref;
        const double to = ax.head > 1.0 ? ax.X(wp) : ax.left + (ax.one - ax.left) * wp;  // (below 0 EV: past the strip's end)
        if ((ax.head > 1.0 || a0.white != kLevelsUnit) && std::fabs(to - ax.one) <= kLvDetent * s) wp = 1.0;
        Expose(a, a0, wp, kLevelsMaxWhite);
        break;
    }
    }
}

void App::LevelsReset(int part)
{
    if (!BeginToolEdit()) return;
    Adjust a = adjustStart_;
    switch (part) {
    case kLvBlack: a.black = a.shadow = 0; break;
    case kLvMid: a.mid = 500; a.midContrast = 0; break;
    case kLvWhite: a.white = kLevelsUnit; a.highlight = 0; break;
    default: a.ClearLevels(); break;
    }
    a.black = std::clamp(a.black, 0, std::max(0, a.white - kLevelsGap));
    StoreTarget(a);
    ToolRelease(false);
}

// A notch a third of an EV, onto the thirds (from +0.5 EV up a notch is +0.67); up brighter. One undo step a notch.
bool App::LevelsWheel(int delta, POINT p)
{
    if (!LevelsStrip() || !ToolsShown() || !image_ || !ToolUsable(tool_, false)) return false;
    const RECT sq = ToolControlRect();
    if (p.x < sq.left || p.x >= sq.right || p.y < sq.top || p.y >= sq.bottom) return false;
    levelsWheel_ += delta;
    const int notches = levelsWheel_ / WHEEL_DELTA;
    if (!notches) return true;
    levelsWheel_ -= notches * WHEEL_DELTA;
    if (!BeginToolEdit()) return true;
    const bool linear = image_->color.IsLinear();
    const double thirds = LevelsEv(adjustStart_.white, linear) * 3.0;
    const double ev = (notches > 0 ? std::floor(thirds + 0.02) + notches : std::ceil(thirds - 0.02) + notches) / 3.0;
    Adjust a = adjustStart_;
    Expose(a, adjustStart_, std::exp2(-ev / (linear ? 1.0 : 2.2)), kLevelsMaxWhite);
    StoreTarget(a);
    ToolRelease(false);
    levelsHintUntil_ = 0;
    levelsEvUntil_ = NowMs() + kLvEvMs;
    StartLevelsTimer();
    return true;
}

bool App::LevelsDoubleClick(int x, int y)
{
    if (!LevelsStrip() || !InAdjustPanel(x, y) || PanelButtonAt(x, y) >= 0 || !ToolUsable(tool_, false)) return false;
    const RECT sq = ToolControlRect();
    const int part = LevelsHandleAt(x, y);
    if (part < 0 && (x < sq.left || x >= sq.right || y < sq.top || y >= sq.bottom)) return true;
    LevelsReset(part);
    return true;
}

bool App::AskText(POINT at, const std::wstring& caption, std::wstring& text)
{
    ClientToScreen(hwnd_, &at);
    TagAsk ask{text, at, 0, caption};
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kRenameDialog), hwnd_, TagLabelProc, LPARAM(&ask)) != IDOK) return false;
    text = ask.label;
    return true;
}

// The middle button on a handle: its two values in a box by it ("0.02, 15"; the white point also as "+1EV"), a
// missing second one kept.
bool App::LevelsAsk(int x, int y)
{
    if (!LevelsStrip() || !InAdjustPanel(x, y)) return false;
    const int part = LevelsHandleAt(x, y);
    if (part < 0 || !ToolUsable(tool_, false)) return true;
    const Adjust a = ShownAdjust();
    double hx = 0, hy = 0;
    LevelsHandlePoint(a, part, hx, hy);
    POINT at{LONG(hx), LONG(hy)};
    ClientToScreen(hwnd_, &at);
    TagAsk ask{L"", at, 0};
    wchar_t gamma[32];
    swprintf(gamma, std::size(gamma), L"%.2f", LevelsGamma(a.mid));
    switch (part) {
    case kLvBlack:
        ask.caption = L"Black point, shadows (-100..100)";
        ask.label = PointText(a.black) + L", " + std::to_wstring(a.shadow);
        break;
    case kLvMid:
        ask.caption = L"Gamma, midtone contrast (-100..100)";
        ask.label = gamma + (L", " + std::to_wstring(a.midContrast));
        break;
    default:
        ask.caption = L"White point (or EV, as +1EV), highlights (-100..100)";
        ask.label = PointText(a.white) + L", " + std::to_wstring(a.highlight);
        break;
    }
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kRenameDialog), hwnd_, TagLabelProc, LPARAM(&ask)) != IDOK) return true;
    std::wstring text = ask.label;
    for (wchar_t& c : text)
        if (c == L';' || c == L'\t') c = L',';
    size_t cut = text.find(L',');
    if (cut == std::wstring::npos) {  // "0.02 15": a space between them
        const size_t first = text.find_first_not_of(L' ');
        cut = first == std::wstring::npos ? std::wstring::npos : text.find(L' ', first);
    }
    const std::wstring one = cut == std::wstring::npos ? text : text.substr(0, cut), two = cut == std::wstring::npos ? L"" : text.substr(cut + 1);
    const auto number = [](const std::wstring& t, double& v, bool& ev) {
        const wchar_t* p = t.c_str();
        while (*p == L' ') ++p;
        if (!*p) return false;
        wchar_t* end = nullptr;
        v = wcstod(p, &end);
        if (end == p) return false;
        while (*end == L' ') ++end;
        ev = _wcsnicmp(end, L"ev", 2) == 0;
        if (ev) end += 2;
        while (*end == L' ') ++end;
        return *end == 0 && std::isfinite(v);
    };
    double v1 = 0, v2 = 0;
    bool ev1 = false, ev2 = false;
    const bool has1 = number(one, v1, ev1), has2 = number(two, v2, ev2);
    if ((!has1 && !one.empty() && one.find_first_not_of(L' ') != std::wstring::npos) || (!has2 && two.find_first_not_of(L' ') != std::wstring::npos) ||
        (ev1 && part != kLvWhite) || ev2 || (!has1 && !has2)) {
        Toast(L"Two numbers, as \"" + PointText(a.white) + L", 0\" (the white point may be an EV, as \"+1EV\")", 2400);
        return true;
    }
    if (!BeginToolEdit()) return true;
    Adjust n = adjustStart_;
    const int height = std::clamp(int(std::lround(v2)), -100, 100);
    const auto point = [](double v) { return int(std::lround(std::clamp(v, 0.0, 10.0) * kLevelsUnit)); };
    switch (part) {
    case kLvBlack:
        if (has1) n.black = std::clamp(point(v1), 0, std::max(0, n.white - kLevelsGap));
        if (has2) n.shadow = height;
        break;
    case kLvMid:
        if (has1 && v1 > 0) n.mid = MidOfGamma(v1);
        if (has2) n.midContrast = height;
        break;
    default:
        if (has1) {
            const int w = ev1 ? WhiteOfEv(v1, image_->color.IsLinear()) : point(v1);
            n.white = std::clamp(w, n.black + kLevelsGap, std::max(LevelsTop(), n.black + kLevelsGap));
        }
        if (has2) n.highlight = height;
        break;
    }
    StoreTarget(n);
    ToolRelease(false);
    return true;
}

// The Auto button: black and white where the darkest and lightest levelsAutoClip of the samples (of the selection,
// else of the image) are, as the levels take them (after the curves); the mid's place, the heights stay.
void App::AutoLevelsTool()
{
    if (!image_ || !ToolUsable(tool_, true)) return;
    UpdateLevelsSamples();
    const Curve* curves = ShownCurves();
    const ToneSamples* samples = &levelsSamples_;
    ToneSamples curved;
    if (HasCurves(curves)) {
        const ToneMap tm(Adjust{}, curves, image_->srcChannels >= 3);
        curved = levelsSamples_;
        for (uint32_t c = 0; c < curved.planes; ++c)
            for (float& v : curved.v[c]) v = float(tm.Curved(c, v));
        samples = &curved;
    }
    int black = 0, white = kLevelsUnit;
    if (!AutoLevels(*samples, settings_.levelsAutoClip / 100.0, black, white)) {
        Toast(L"Auto levels: the image is all but flat", 1500);
        return;
    }
    if (!BeginToolEdit()) return;
    Adjust a = adjustStart_;
    a.white = std::clamp(white, kLevelsGap, std::max(LevelsTop(), kLevelsGap));
    a.black = std::clamp(black, 0, a.white - kLevelsGap);
    const bool same = a == adjustStart_;
    StoreTarget(a);
    ToolRelease(false);
    wchar_t clip[16];
    swprintf(clip, std::size(clip), L"%g", settings_.levelsAutoClip);
    Toast(same ? L"Auto levels: no change"
               : L"Auto levels: " + PointText(a.black) + L" .. " + PointText(a.white) + L" (" + clip + L"% beyond each)",
          1600);
}

// The colours' Auto WB button: R G B of the light the picture looks to have been taken in (of the selection, else of the
// image), from the samples as the curves, the levels and the tone leave them, never as the colours do: pressed twice it
// gives the same. Hue and saturation stay.
void App::AutoBalanceTool()
{
    if (!image_ || image_->IsCmyk() || !ToolUsable(tool_, true)) return;
    UpdateLevelsSamples();
    const double t0 = NowMs();
    const bool linear = image_->color.IsLinear();
    WhiteBalance wb;
    double share = 0;
    if (!AutoWhiteBalance(levelsSamples_, ToneMap(ShownAdjust(), ShownCurves(), true), linear, wb, share)) {
        Toast(L"Auto white balance: nothing in the image to go by", 1800);
        return;
    }
    if (!BeginToolEdit()) return;
    Adjust a = adjustStart_;
    a.red = a.green = a.blue = 0;
    SetWhiteBalance(a, wb, linear);
    const bool same = a == adjustStart_;
    StoreTarget(a);
    ToolRelease(false);
    wb = WhiteBalanceOf(a, linear);
    const int kelvin = Kelvins().Shown(wb.mired);
    Log("auto white balance: %dK tint %+.1f, gray share %.3f: %.1f ms", kelvin, wb.tint, share, NowMs() - t0);
    const int tint = int(std::lround(wb.tint));
    Toast(same ? L"Auto white balance: no change"
               : L"Auto white balance: " + std::to_wstring(kelvin) + L"K  Tint" + SignedText(tint) +
                     (share < kGrayShare ? L"  \u00B7  little gray in the image: part of the way" : L""),
          share < kGrayShare && !same ? 2600 : 1600);
}

void App::UpdateLevelsSamples()
{
    if (!image_) return;
    int want[4] = {-1, -1, -1, -1};
    if (hasRoi_) {
        const int roi[4] = {std::max(roiX0_, 0), std::max(roiY0_, 0), std::max(roiX1_, 0), std::max(roiY1_, 0)};
        RectInMemory(roi, want);
    }
    if (levelsSamplesOf_.lock() == image_ && std::equal(want, want + 4, levelsSamplesRect_)) return;
    std::copy(want, want + 4, levelsSamplesRect_);
    levelsSamplesOf_ = image_;
    levelsSamples_ = ToneSamples{};
    for (std::vector<uint32_t>& b : levelsBins_) b.clear();
    const int* r = want[0] >= 0 ? want : nullptr;
    if (r && (r[2] <= r[0] || r[3] <= r[1])) return;
    const double t0 = NowMs();
    SampleTones(*image_, r, levelsSamples_);
    levelsBinsHead_ = AdjustHeadroom(*image_);
    for (uint32_t c = 0; c < levelsSamples_.planes; ++c) {
        levelsBins_[c].assign(size_t(kLvBins + kLvHeadBins), 0u);
        for (const float v : levelsSamples_.v[c]) ++levelsBins_[c][size_t(LevelsBin(v, levelsBinsHead_))];
    }
    Log("levels samples%s: %zu x %u, the largest %.4g, headroom %.3g: %.2f ms", r ? " (selection)" : "", levelsSamples_.v[0].size(),
        levelsSamples_.planes, levelsSamples_.most, levelsBinsHead_, NowMs() - t0);
}

// The median of what the levels make of the target's samples (all planes together): from the counts, each bin's
// middle through the levels into 1024 bins of the output.
int App::ContrastPivot()
{
    UpdateLevelsSamples();
    if (levelsBins_[0].empty()) return 0;
    const ToneMap tm(adjustStart_, curveStart_, image_->srcChannels >= 3);
    std::vector<double> out(1024, 0.0);
    double total = 0;
    for (uint32_t c = 0; c < levelsSamples_.planes; ++c)
        for (int b = 0; b < int(levelsBins_[c].size()); ++b) {
            const uint32_t n = levelsBins_[c][size_t(b)];
            if (!n) continue;
            double v0, v1;
            LevelsBinRange(b, levelsBinsHead_, v0, v1);
            const double o = tm.Leveled(c, 0.5 * (v0 + v1));
            out[size_t(std::clamp(int(o * 1024.0), 0, 1023))] += n;
            total += n;
        }
    double seen = 0;
    for (int i = 0; i < 1024; ++i) {
        seen += out[size_t(i)];
        if (seen >= total * 0.5) {
            const int pivot = std::clamp(int(std::lround((i + 0.5) / 1024.0 * kLevelsUnit)), 1, kLevelsUnit - 1);
            Log("contrast pivot: the median %.4f", pivot / double(kLevelsUnit));
            return pivot;
        }
    }
    return 0;
}

bool App::LevelsEvShown() const
{
    if (!LevelsStrip()) return false;
    if (toolDrag_ && (levelsPart_ == kLvWhite || levelsPart_ == kLvExposure)) return true;
    if (spaceEdit_) return true;
    return NowMs() < levelsEvUntil_;
}

void App::StartLevelsTimer()
{
    if (levelsTimer_ || !hwnd_) return;
    levelsTimer_ = SetTimer(hwnd_, TIMER_LEVELS, 50, nullptr) != 0;
}

void App::LevelsTick()
{
    const double now = NowMs();
    if (now >= levelsEvUntil_ && now >= levelsHintUntil_) {
        KillTimer(hwnd_, TIMER_LEVELS);
        levelsTimer_ = false;
    }
    if (LevelsStrip()) InvalidateOverlay();
}

void App::DrawLevels(const RECT& sq, const Hud::PanelFootView& foot, float titleEnd)
{
    const LevelsAxes ax = LevelsGeometry();
    const double s = DpiScale();
    const Adjust a = ShownAdjust();
    const bool linear = image_->color.IsLinear();
    Hud::LevelsView v;
    v.frame = D2D1::RectF(float(sq.left), float(sq.top), float(sq.right), float(sq.bottom));
    v.left = float(ax.left);
    v.one = float(ax.one);
    v.right = float(ax.right);
    v.top = float(ax.top);
    v.mid = float(ax.mid);
    v.bottom = float(ax.bottom);
    v.markerTop = float(ax.markerTop);
    for (int p = 0; p < 3; ++p) {
        double hx = 0, hy = 0;
        LevelsHandlePoint(a, p, hx, hy);
        v.handle[p] = D2D1::Point2F(float(hx), float(hy));
    }
    v.hot = levelsHot_;
    v.active = toolDrag_ ? levelsPart_ : -1;
    // The headroom's ticks: a whole EV each (as the readout counts them), a label where there is room for one.
    if (ax.head > 1.0) {
        const double k = linear ? 1.0 : 2.2;
        double labelled = ax.one;
        for (int n = 1; n < 64; ++n) {
            const double value = std::exp2(n / k);
            if (value > ax.head * 1.0001) break;
            const double x = ax.X(value);
            const bool room = x - labelled >= 22 * s;
            v.ticks.push_back({float(x), room ? (n == 1 ? std::wstring(L"\u22121EV") : L"\u2212" + std::to_wstring(n)) : std::wstring()});
            if (room) labelled = x;
        }
    }
    // The histograms: the samples as the handles take them (through the curves), and as they come out (the levels,
    // then brightness / contrast) with what ends up at black or at white.
    if (!levelsBins_[0].empty()) {
        const ToneMap tm(a, ShownCurves(), image_->srcChannels >= 3);
        const size_t cols = size_t(std::max(2.0, ax.right - ax.left + 1));
        std::vector<double> in(cols, 0.0), out(cols, 0.0);
        double high = 0, low = 0, total = 0;
        // Clipped: what comes out at black or white itself (a dark value kept above 0 is not: linear data, an
        // astronomical image's sky, sits a hair above it with its detail).
        const double edge = 1e-6;
        // An integer image's samples a code apart (8-bit: a 255th, four bins): each spread over its code's width, its
        // bin's middle put on the code (bins and codes do not line up), so that the codes tile the line and a stretch
        // shows a smooth outline rather than a comb.
        const double codes = image_->type == PixelType::F32 ? 0.0 : std::max(1.0, AdjustMax(*image_)), code = codes > 0 ? 1.0 / codes : 0.0;
        for (uint32_t c = 0; c < levelsSamples_.planes; ++c)
            for (int b = 0; b < int(levelsBins_[c].size()); ++b) {
                const uint32_t n = levelsBins_[c][size_t(b)];
                if (!n) continue;
                double v0, v1;
                LevelsBinRange(b, levelsBinsHead_, v0, v1);
                if (v1 - v0 < code) {
                    const double m = std::round(0.5 * (v0 + v1) * codes) * code;
                    v0 = std::max(0.0, m - 0.5 * code);
                    v1 = std::min(1.0, m + 0.5 * code);
                }
                total += n;
                Spread(in, ax.X(tm.Curved(c, v0)) - ax.left, ax.X(tm.Curved(c, v1)) - ax.left, n);
                const double o0 = tm.Out(c, v0), o1 = tm.Out(c, v1), om = tm.Out(c, 0.5 * (v0 + v1));
                if (om >= 1.0 - edge) high += n;
                else if (om <= edge) low += n;
                Spread(out, ax.X(std::clamp(o0, 0.0, 1.0)) - ax.left, ax.X(std::clamp(o1, 0.0, 1.0)) - ax.left, n);
            }
        const size_t oneCol = size_t(std::max(0.0, ax.one - ax.left));
        const std::vector<double> hin = Heights(in, 2, cols - 2), hout = Heights(out, 2, oneCol > 2 ? oneCol - 1 : cols);
        const double span = (ax.bottom - ax.top) * 0.86;
        for (size_t i = 0; i < cols; ++i) {
            const float x = float(ax.left + double(i) + 0.5);
            v.input.push_back(D2D1::Point2F(x, float(ax.bottom - hin[i] * span)));
            if (i <= oneCol) v.output.push_back(D2D1::Point2F(x, float(ax.bottom - hout[i] * span)));
        }
        // The clipped parts: shown from 0.05% of the samples, the bar's height its square root (a quarter: full).
        const auto clip = [&](double part, float& bar, std::wstring& text) {
            if (total <= 0 || part / total < 0.0005) return;
            const double f = part / total;
            bar = float(std::min(1.0, std::sqrt(f / 0.25)));
            wchar_t b[24];
            swprintf(b, std::size(b), f >= 0.1 ? L"%.0f%%" : f >= 0.01 ? L"%.1f%%" : L"%.2f%%", f * 100.0);
            text = b;
        };
        clip(high, v.clipHigh, v.clipHighText);
        clip(low, v.clipLow, v.clipLowText);
    }
    // The tone curve the handles make: each column's value (past 1.0, the headroom's) to what the levels make of it,
    // 0 at the bottom and 1.0 at the top (the curves, B and the colour are not in it: it is the levels' alone).
    for (double x = ax.left; x <= ax.right + 0.01; x += 1.0) {
        const double out = LevelsValue(ax.V(x), a);
        v.curve.push_back(D2D1::Point2F(float(x), float(ax.bottom - out * (ax.bottom - ax.top))));
    }
    if (const AdjustSet was = MarkedOriginal(); !was.Empty()) {  // the original's, where it is another
        float apart = 0;
        for (const D2D1_POINT_2F& p : v.curve) {
            v.was.push_back(D2D1::Point2F(p.x, float(ax.bottom - LevelsValue(ax.V(p.x), was.base) * (ax.bottom - ax.top))));
            apart = std::max(apart, std::fabs(v.was.back().y - p.y));
        }
        if (apart < 0.5f) v.was.clear();
    }
    // Each handle's values, as B shows its two: where it stands (the black and white points, the mid as its gamma)
    // and its height.
    wchar_t gamma[32];
    swprintf(gamma, std::size(gamma), L"\u03B3%.2f", LevelsGamma(a.mid));
    v.xText[0] = PointText(a.black);
    v.xText[1] = gamma;
    v.xText[2] = PointText(a.white);
    v.yText[0] = L"Sh" + SignedText(a.shadow);
    v.yText[1] = L"Mc" + SignedText(a.midContrast);
    v.yText[2] = L"Hi" + SignedText(a.highlight);
    // What they apply, in the title's row: the gamma and the exposure (the white point's, in EV), each lit while it
    // is set.
    v.gammaText = gamma;  // as the mid's value: "γ1.25"
    v.evText = EvText(LevelsEv(a.white, linear));
    v.gammaLit = toolDrag_ && levelsPart_ == kLvMid;
    v.evLit = LevelsEvShown();
    const D2D1_RECT_F panel = ToolPanelRect();
    v.readout = D2D1::RectF(titleEnd + std::round(8 * float(s)), panel.top, panel.right - std::round(10 * float(s)), panel.top + std::round(24 * float(s)));
    if (const double left = levelsHintUntil_ - NowMs(); left > 0) v.hint = float(std::clamp(left / 1000.0, 0.0, 1.0) * 0.9);
    v.foot = &foot;
    hud_.LevelsStrip(v);
}

void App::DrawToolBar()
{
    if (barAppear_ <= 0 || !ToolsShown() || BarUnderSlider()) return;
    const float appear = 1 - (1 - barAppear_) * (1 - barAppear_), from = std::round((1 - appear) * 14 * DpiScale());  // coming in from its edge
    const Edge edge = settings_.toolBarEdge;
    const float dx = edge == Edge::Left ? -from : edge == Edge::Right ? from : 0, dy = edge == Edge::Top ? -from : edge == Edge::Bottom ? from : 0;
    Hud::ToolBarView v;
    v.bar = ToolBarRect();
    v.edge = int(edge);
    for (int i = 0; i < kBarCount; ++i) {
        const D2D1_RECT_F at = ToolIconRect(i);
        v.icons[i] = D2D1::RectF(at.left + dx, at.top + dy, at.right + dx, at.bottom + dy);
        v.dim[i] = i < kIconCount ? !ToolUsable(Tool(i + 1), false) : !image_;
    }
    if (tool_ != Tool::None) v.open[int(tool_) - 1] = true;
    if (measure_ != Tool::None) v.open[int(measure_) - 1] = true;
    v.hot = toolHot_;
    const int fileTurn = FileTurn();
    const TurnLook& look = Look();
    v.quarter = look.quarter;
    v.flipH = look.h;
    v.flipV = look.v;
    if (toolHot_ >= 0 && toolHot_ < kBarCount) {
        // The label is the menu item's, with its key: "Brightness / Contrast   B". A turn button's then says what its
        // right button does ("right click: flip vertical   Shift+M") and how the image is turned now: flipped, by its
        // file's tag, and by the view (not saved).
        static const uint32_t kButtons[kButtonCount][2] = {{IDM_ROTATE_CW, IDM_ROTATE_CCW}, {IDM_FLIP_H, IDM_FLIP_V}};
        const auto label = [&](uint32_t id) {
            std::wstring t;
            for (const wchar_t c : keymap_.MenuText(id)) {
                if (c == L'\t') t += L"   ";
                else if (c != L'&') t += c;
            }
            return t;
        };
        const uint32_t id = toolHot_ < kToolCount                  ? IDM_TOOL + 16 * uint32_t(toolHot_)
                            : toolHot_ < kToolCount + kMeasureCount ? IDM_MEASURE + 16 * uint32_t(toolHot_ - kToolCount)
                            : toolHot_ < kIconCount                 ? IDM_TAGS
                                                                    : kButtons[toolHot_ - kIconCount][0];
        v.tip = label(id);
        if (toolHot_ >= kIconCount) {
            std::wstring right = label(kButtons[toolHot_ - kIconCount][1]);
            if (!right.empty()) right[0] = wchar_t(towlower(right[0]));
            v.tip += L"   \u00B7   right click: " + right;
            // The flip the icon shows, unless the tag or the view's turn is that flip alone (said just after).
            if (const int flip = look.h ? 2 : look.v ? 4 : 1; toolHot_ == kIconCount + 1 && flip != 1 && fileTurn != flip && view_.orientation != flip)
                v.tip += L"   \u00B7   " + std::wstring(OrientationText(flip));
            if (fileTurn != 1) v.tip += L"   \u00B7   in its tag: " + std::wstring(OrientationText(fileTurn));
            if (view_.orientation != 1) v.tip += L"   \u00B7   not saved: " + std::wstring(OrientationText(view_.orientation));
        }
    }
    hud_.SetDim(appear);
    hud_.ToolBar(v);
    hud_.SetDim(1.0f);
}

void App::DrawToolPanel()
{
    if (!ToolsShown()) return;
    if (IsProfile(measure_)) DrawProfile();
    else if (measure_ == Tool::Stats) DrawRegionStats();
    else if (measure_ == Tool::Tag) DrawTagPanel();
    if (tool_ == Tool::None) return;
    if (tool_ == Tool::Color) RequestAsShot();
    static const wchar_t* const kTitle[kToolCount] = {L"Brightness \u00B7 Contrast", L"Tone levels", L"RGB \u00B7 Hue \u00B7 Saturation", L"Curves"};
    // CMYK: C M Y where R G B are (the light each ink leaves: red up is cyan down; K goes with the tone, not the colour)
    const bool cmyk = image_->IsCmyk();
    std::wstring title = tool_ == Tool::Color && cmyk ? L"CMY \u00B7 Hue \u00B7 Saturation" : kTitle[int(tool_) - 1];
    if (tool_ == Tool::Curve && image_->srcChannels >= 3) {
        static const wchar_t* const kChannel[2][4] = {{L"Red", L"Green", L"Blue", L""}, {L"Cyan", L"Magenta", L"Yellow", L"Black"}};
        const uint32_t mask = CurveMask();
        if (mask == CurveAll()) {
            title += cmyk ? L" \u00B7 CMYK" : L" \u00B7 RGB";
        } else {
            title += L" \u00B7 ";
            for (uint32_t c = 0, n = 0; c < CurveChannels(); ++c)
                if (mask >> c & 1u) title += (n++ ? L" + " : L"") + std::wstring(kChannel[cmyk][c]);
        }
    }
    if (hasRoi_) title += L" \u00B7 ROI";
    const bool usable = ToolUsable(tool_, false);  // a gray image under J: the panel, dimmed
    const float titleEnd = hud_.ToolPanel(ToolPanelRect(), title);
    const RECT sq = ToolControlRect();
    const Adjust a = ShownAdjust();
    double hx = 0, hy = 0;
    ToolHandle(hx, hy);
    // The foot: the reset tab and, for the curves, the R G B tabs, hanging from the square's frame (the curves draw
    // it with their square, under their points).
    Hud::PanelFootView f;
    f.reset = PanelResetRect();
    f.resetHot = panelHot_ == 3;
    switch (tool_) {
    case Tool::Tone: f.resetActive = a.HasTone(); break;
    case Tool::Levels: f.resetActive = a.HasLevels(); break;
    case Tool::Color: f.resetActive = a.HasColor(); break;
    case Tool::Curve: f.resetActive = HasCurves(ShownCurves()); break;
    default: break;
    }
    const bool sliders = ClassicPanel();
    f.framed = tool_ != Tool::Color && !sliders;  // the circle and the sliders have no frame
    f.channels = tool_ == Tool::Curve && image_->srcChannels >= 3;
    f.cmyk = cmyk;
    f.count = cmyk ? 4 : 3;
    for (int c = 0; c < f.count; ++c) f.cell[c] = PanelChannelRect(c);
    f.mask = CurveMask();
    f.hot = panelHot_ >= 0 && panelHot_ < 3 ? panelHot_ : panelHot_ == 5 ? 3 : -1;
    f.autoTab = PanelHasAuto();
    if (tool_ == Tool::Color) f.autoName = L"Auto WB";
    f.autoCell = PanelAutoRect();
    f.autoHot = panelHot_ == 4;
    f.presets = PanelPresetsRect();
    f.presetsHot = panelHot_ == 7;
    {
        const FileAdjust* fa = AdjustOf(ShownPath());
        const ColourState now = ColourStateNow();
        for (int i = 0; i < 3; ++i) f.state[i] = PanelStateRect(i);
        f.stateOn = keyNoAdjust_ ? 0 : int(now);
        f.stateHot = panelHot_ >= 8 ? panelHot_ - 8 : -1;
        f.stateCan = 1u | (OriginalSet().Empty() ? 0u : 2u) | (now == ColourState::Current || (fa && !fa->own.Empty()) ? 4u : 0u);
    }
    hud_.SetDim(usable ? 1.0f : 0.35f);
    const AdjustSet was = MarkedOriginal();
    const bool marked = !was.Empty();
    if (sliders) DrawClassic(titleEnd);
    else switch (tool_) {
    case Tool::Tone: {
        const POINT at = {was.base.contrast, was.base.brightness};
        hud_.AdjustOverlay(sq, a.contrast, a.brightness, L"C", L"B", nullptr, nullptr,
                           marked && (at.x != a.contrast || at.y != a.brightness) ? &at : nullptr);
        break;
    }
    case Tool::Levels: DrawLevels(sq, f, titleEnd); break;
    case Tool::Color: {
        Hud::ColorWheelView w;
        w.r = a.red;
        w.g = a.green;
        w.b = a.blue;
        w.hue = a.hue;
        w.sat = a.saturation;
        w.hx = float(hx);
        w.hy = float(hy);
        w.hot = int(toolDrag_ ? colorPart_ : colorHot_);
        w.cmyk = cmyk;
        if (const Adjust& o = was.base; marked) {
            w.wasPoint = (o.red != a.red || o.green != a.green || o.blue != a.blue) && HandlePoint(o, hx, hy);
            w.wasX = float(hx);
            w.wasY = float(hy);
            w.wasHue = o.hue != a.hue;
            w.hueWas = o.hue;
            w.wasSat = o.saturation != a.saturation;
            w.satWas = o.saturation;
        }
        {
            const bool linear = image_->color.IsLinear();
            const WhiteBalance wb = WhiteBalanceOf(a, linear);
            const KelvinScale scale = Kelvins();
            const int kelvin = scale.Shown(wb.mired), tint = int(std::lround(wb.tint));
            const D2D1_RECT_F panel = ToolPanelRect();
            const float s = DpiScale();
            if (asShotReady_) w.balance = std::to_wstring(kelvin) + L"K  Tint" + SignedText(tint);  // (a few ms after the picture)
            w.balanceLit = kelvin != scale.Neutral() || tint != 0;
            w.asShot = AsShotText(kelvin);
            w.readout = D2D1::RectF(titleEnd + std::round(8 * s), panel.top, panel.right - std::round(10 * s), panel.top + std::round(24 * s));
            const double cx = (sq.left + sq.right) * 0.5, cy = (sq.top + sq.bottom) * 0.5, rad = WheelRadius(sq, s);
            for (int m = 500; m >= 20; m -= 10) {  // from the warmest light in the circle to 50000 K
                double v[3], px = 0, py = 0;
                if (!BalanceOf({double(m), 0.0}, linear, v)) continue;
                for (int c = 0; c < 3; ++c) {
                    px += v[c] * kChannelDir[c][0] / 150.0;
                    py += v[c] * kChannelDir[c][1] / 150.0;
                }
                if (std::hypot(px, py) < 0.97) w.daylight.push_back(D2D1::Point2F(float(cx + px * rad), float(cy - py * rad)));
            }
        }
        hud_.ColorWheel(sq, w);
        break;
    }
    case Tool::Curve: DrawCurveOverlay(sq, f); break;
    default: break;
    }
    if (sliders || (tool_ != Tool::Curve && tool_ != Tool::Levels)) hud_.PanelFoot(f);
    hud_.SetDim(1.0f);
}

// ---------------------------------------------------------------------------------------------- measure tools
namespace {
const wchar_t* ChannelName(const Image& img, uint32_t index)
{
    if (img.IsCmyk()) return index == 0 ? L"C" : index == 1 ? L"M" : index == 2 ? L"Y" : L"K";
    if (img.srcChannels >= 3) return index == 0 ? L"R" : index == 1 ? L"G" : index == 2 ? L"B" : L"A";
    return index == 0 ? L"" : L"A";
}

D2D1_COLOR_F ChannelInk(const Image& img, uint32_t index)
{
    if (img.IsCmyk()) {  // cyan, magenta, yellow; K the plain white of the others
        static const D2D1_COLOR_F kInk[3] = {D2D1::ColorF(0.3f, 0.85f, 1.0f, 1.0f), D2D1::ColorF(1.0f, 0.4f, 0.85f, 1.0f),
                                             D2D1::ColorF(1.0f, 0.9f, 0.3f, 1.0f)};
        return index < 3 ? kInk[index] : D2D1::ColorF(1, 1, 1, 1);
    }
    if (img.srcChannels < 3 || index > 2) return D2D1::ColorF(1, 1, 1, 1);
    static const D2D1_COLOR_F kInk[3] = {D2D1::ColorF(1.0f, 0.45f, 0.45f, 1.0f), D2D1::ColorF(0.45f, 1.0f, 0.45f, 1.0f),
                                         D2D1::ColorF(0.55f, 0.7f, 1.0f, 1.0f)};
    return kInk[index];
}

// A measured value: integers as they are (exact) or to two places (a mean), floats to six significant digits.
std::wstring StatValue(const Image& img, double v, bool exact)
{
    wchar_t buf[48];
    if (img.type == PixelType::F32) swprintf(buf, 48, L"%.6g", v);
    else if (exact) swprintf(buf, 48, L"%.0f", v);
    else swprintf(buf, 48, L"%.2f", v);
    return buf;
}

std::wstring Grouped(uint64_t n)  // 1234567 -> 1,234,567
{
    std::wstring s = std::to_wstring(n);
    for (ptrdiff_t i = ptrdiff_t(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), 1, L',');
    return s;
}
}  // namespace

MeasureChannels App::MeasuredChannels() const
{
    MeasureChannels ch;
    if (!image_) return ch;
    const Image& img = *image_;
    const uint32_t mode = view_.channelMode;
    if (img.IsCmyk()) {  // the four inks, or the one shown alone
        ch.count = mode >= 1 && mode <= 4 ? 1 : 4;
        for (uint32_t c = 0; c < ch.count; ++c) ch.index[c] = ch.count == 1 ? mode - 1 : c;
    } else if (mode == 4 && (img.srcChannels == 2 || img.srcChannels == 4)) {
        ch.count = 1;
        ch.index[0] = img.srcChannels == 2 ? 1 : 3;
    } else if (img.srcChannels >= 3 && mode >= 1 && mode <= 3) {
        ch.count = 1;
        ch.index[0] = mode - 1;
    } else if (img.srcChannels >= 3) {
        ch.count = 3;
        for (uint32_t c = 0; c < 3; ++c) ch.index[c] = c;
    } else {
        ch.count = 1;
    }
    return ch;
}

// min, max, mean and sd a channel, in columns:
//        min      max     mean       sd
//   R      0      255   120.53    45.21
// room: the characters a line has (0: enough). Columns alike where they fit, else each as wide as what is in it.
std::wstring App::StatsTable(const SampleStats* stats, const MeasureChannels& ch, size_t room) const
{
    if (!image_ || !ch.count) return {};
    const Image& img = *image_;
    static const wchar_t* const kHead[4] = {L"min", L"max", L"mean", L"sd"};
    std::wstring cells[4][4];
    size_t width = 4, own[4] = {3, 3, 4, 2}, gap = 2;
    for (uint32_t c = 0; c < ch.count; ++c) {
        const SampleStats& s = stats[c];
        if (!s.n) {
            for (std::wstring& cell : cells[c]) cell = L"-";
            continue;
        }
        cells[c][0] = StatValue(img, s.min, true);
        cells[c][1] = StatValue(img, s.max, true);
        cells[c][2] = StatValue(img, s.mean, false);
        cells[c][3] = StatValue(img, s.sd, false);
        for (size_t k = 0; k < 4; ++k) own[k] = std::max(own[k], cells[c][k].size());
    }
    for (const size_t o : own) width = std::max(width, o);
    const bool named = ch.count > 1 || *ChannelName(img, ch.index[0]);
    if (room && named + 4 * (width + gap) > room) {
        if (named + own[0] + own[1] + own[2] + own[3] + 4 * gap > room) gap = 1;
    } else {
        std::fill(std::begin(own), std::end(own), width);
    }
    const auto pad = [&](size_t k, const std::wstring& t) { return std::wstring(own[k] + gap - std::min(own[k], t.size()), L' ') + t; };
    std::wstring out = named ? L" " : L"";
    for (size_t k = 0; k < 4; ++k) out += pad(k, kHead[k]);
    for (uint32_t c = 0; c < ch.count; ++c) {
        out += L"\n";
        if (named) out += *ChannelName(img, ch.index[c]) ? ChannelName(img, ch.index[c]) : L" ";
        for (size_t k = 0; k < 4; ++k) out += pad(k, cells[c][k]);
    }
    return out;
}

D2D1_RECT_F App::ProfileBand(bool vertical) const
{
    const float s = DpiScale(), m = std::round(10 * s), gap = std::round(8 * s);
    const float w = float(clientW_), h = float(clientH_), status = StatusRoom();
    const D2D1_RECT_F bar = ToolBarRect();
    const bool barShown = ToolBarShown();
    const ProfileLine& line = lines_[vertical ? 1 : 0];
    const double at = (vertical ? view_.originX : view_.originY) + (line.center + 0.5) * view_.zoom;
    if (!vertical) {  // at the bottom (short of the bar), or at the top when the line is in the lower half
        const float thick = std::clamp(std::round(h * 0.24f), std::round(80 * s), std::round(220 * s));
        const bool top = line.set && at > (h - status) * 0.5;
        const D2D1_RECT_F r = top ? D2D1::RectF(m, m, w - m, m + thick) : D2D1::RectF(m, h - status - m - thick, w - m, h - status - m);
        return ClearOfPanel(barShown ? ClearOfBar(r, gap) : r, gap);
    }
    // At the right (left of the bar there), or at the left when the line is in the right half.
    const float thick = std::clamp(std::round(w * 0.22f), std::round(80 * s), std::round(240 * s));
    const bool left = line.set && at > w * 0.5;
    const D2D1_RECT_F r = left ? D2D1::RectF(m, m, m + thick, h - status - m) : D2D1::RectF(w - m - thick, m, w - m, h - status - m);
    (void)bar;
    const D2D1_RECT_F clear = barShown ? ClearOfBar(r, gap) : r;
    if (!AdjustOpen()) return clear;
    // Beside the adjust panel, all of its length, where it does not come over the line there; else cut short of it.
    const D2D1_RECT_F p = ToolPanelRect();
    if (clear.right <= p.left || clear.left >= p.right || clear.bottom <= p.top || clear.top >= p.bottom) return clear;
    const float dx = left ? p.right + gap - clear.left : p.left - gap - clear.right;
    const D2D1_RECT_F beside = D2D1::RectF(clear.left + dx, clear.top, clear.right + dx, clear.bottom);
    if (left ? beside.right <= w * 0.5f : beside.left >= w * 0.5f) return beside;
    return ClearOfPanel(clear, gap);
}

// r, a graph along the window (wide, or upright), cut short of the open adjust panel where they meet, at the end the
// panel is nearer to.
D2D1_RECT_F App::ClearOfPanel(D2D1_RECT_F r, float gap) const
{
    if (!AdjustOpen()) return r;
    const D2D1_RECT_F p = ToolPanelRect();
    if (r.right <= p.left || r.left >= p.right || r.bottom <= p.top || r.top >= p.bottom) return r;
    if (r.right - r.left >= r.bottom - r.top) {
        if (p.left + p.right >= r.left + r.right) r.right = std::max(r.left, p.left - gap);
        else r.left = std::min(r.right, p.right + gap);
    } else {
        if (p.top + p.bottom >= r.top + r.bottom) r.bottom = std::max(r.top, p.top - gap);
        else r.top = std::min(r.bottom, p.bottom + gap);
    }
    return r;
}

bool App::MeasurePress(int x, int y)
{
    if (!IsProfile(measure_) || !ToolsShown() || !image_ || Preview()) return false;
    const bool vertical = measure_ == Tool::ProfileV;
    ProfileLine& line = lines_[vertical ? 1 : 0];
    const double across = vertical ? (x + 0.5 - view_.originX) / view_.zoom : (y + 0.5 - view_.originY) / view_.zoom;
    const int extent = int(vertical ? DisplayWidth() : DisplayHeight());
    line.set = true;
    line.center = std::clamp(int(std::floor(across)), 0, std::max(0, extent - 1));
    line.half = 0;
    measureDrag_ = true;
    SetCapture(hwnd_);
    Invalidate();
    return true;
}

// Held: the band reaches from the line to the pointer, as far the other side (across: up-down for L, sideways for K).
void App::MeasureMove(int x, int y)
{
    if (!IsProfile(measure_)) return;
    const bool vertical = measure_ == Tool::ProfileV;
    ProfileLine& line = lines_[vertical ? 1 : 0];
    const double across = vertical ? (x + 0.5 - view_.originX) / view_.zoom : (y + 0.5 - view_.originY) / view_.zoom;
    const int extent = int(vertical ? DisplayWidth() : DisplayHeight());
    line.half = std::min({std::abs(int(std::floor(across)) - line.center), std::max(0, extent), kMaxProfileHalf});
    Invalidate();
}

void App::MeasureRelease()
{
    measureDrag_ = false;
    if (GetCapture() == hwnd_) ReleaseCapture();
    Invalidate();
}

void App::UpdateMeasure()
{
    if (!IsMeasure(measure_) || measure_ == Tool::Tag || !ToolsShown() || !image_ || Preview()) return;
    const MeasureChannels ch = MeasuredChannels();
    const Image& img = *image_;
    if (IsProfile(measure_)) {
        const bool vertical = measure_ == Tool::ProfileV;
        const ProfileLine& line = lines_[vertical ? 1 : 0];
        if (!line.set) {
            profileOk_ = spectrumOk_ = false;
            return;
        }
        // The positions whose pixels lie (in part) along the graph.
        const D2D1_RECT_F band = ProfileBand(vertical);
        const double o = vertical ? view_.originY : view_.originX;
        const double a0 = vertical ? band.top : band.left, a1 = vertical ? band.bottom : band.right;
        const int along = int(vertical ? DisplayHeight() : DisplayWidth());
        const int from = int(std::clamp(std::floor((a0 - o) / view_.zoom), 0.0, double(along)));
        const int to = int(std::clamp(std::ceil((a1 - o) / view_.zoom), double(from), double(along)));
        const int key[12] = {vertical ? 1 : 0, view_.orientation, line.center, line.half, from, to, int(ch.count),
                             int(ch.index[0]), int(ch.index[1]), int(ch.index[2]), int(ch.index[3]), 1};
        if (profileOf_.lock() == image_ && std::equal(key, key + 12, profileKey_)) {
            if (spectrumStale_ && !measureDrag_) {
                const double t0 = NowMs();
                spectrumOk_ = profileOk_ && MeasureSpectrum(profile_, ch.count, spectrum_);
                spectrumStale_ = false;
                Log("spectrum after the band drag: %.2f ms", NowMs() - t0);
            }
            return;
        }
        bool onlyBand = profileOf_.lock() == image_;  // the band's width alone changed (key 3): see the spectrum below
        for (int i = 0; i < 12 && onlyBand; ++i) onlyBand = i == 3 || key[i] == profileKey_[i];
        std::copy(key, key + 12, profileKey_);
        profileOf_ = image_;
        const double t0 = NowMs();
        profileOk_ = MeasureProfile(img, view_.orientation, vertical, line.center, line.half, from, to, ch, profile_);
        const double t1 = NowMs();
        // A band being dragged wider keeps the spectrum of its line until it is let go: the drag stays as quick as the
        // profile alone, a gigapixel image's too.
        spectrumStale_ = measureDrag_ && spectrumOk_ && onlyBand;
        if (!spectrumStale_) spectrumOk_ = profileOk_ && MeasureSpectrum(profile_, ch.count, spectrum_);
        if (LogEnabled()) {
            std::string vals;
            for (uint32_t c = 0; c < ch.count; ++c)
                vals += Format(" [n %llu min %.9g max %.9g mean %.9g sd %.9g]", (unsigned long long)profile_.stats[c].n, profile_.stats[c].min,
                               profile_.stats[c].max, profile_.stats[c].mean, profile_.stats[c].sd);
            Log("%s profile: positions %d..%d, band %d..%d, %.2f ms, spectrum %.2f ms:%s", vertical ? "vertical" : "horizontal", profile_.from,
                profile_.to, profile_.bandFrom, profile_.bandTo, t1 - t0, NowMs() - t1, vals.c_str());
        }
        return;
    }
    if (selecting_) return;  // N: measured when the selection is let go
    int rect[4];
    RegionMeasured(rect);
    const int key[9] = {rect[0], rect[1], rect[2], rect[3], int(ch.count), int(ch.index[0]), int(ch.index[1]), int(ch.index[2]), int(ch.index[3])};
    const bool sameImage = regionOf_.lock() == image_;
    if (sameImage && std::equal(key, key + 9, regionKey_)) return;
    const double t0 = NowMs();
    const bool shooting = !shot_.out.empty();
    // The view on the move: a few times a second, and once more when it has come to rest.
    constexpr double kEvery = 60;
    if (sameImage && !shooting && t0 - regionAt_ < kEvery && std::equal(key + 4, key + 9, regionKey_ + 4)) {
        SetTimer(hwnd_, kTimerRegion, UINT(kEvery), nullptr);
        return;
    }
    if (regionJob_) regionJob_->stop = true;
    regionJob_.reset();
    std::copy(key, key + 9, regionKey_);
    regionOf_ = image_;
    regionAt_ = t0;
    regionShown_ = Shown::None;
    shownSet_ = {};
    // At once from a few of its pixels, spread evenly over it (as they are, not a thumbnail's means): they say where the values
    // lie as well as all of them do, and take no time on a picture of any size. Every pixel is counted in the background,
    // once the view has been still for a moment (CountRegion).
    sparse_ = SparseImage(img, rect, sparseStep_, img.IsRawBayer() && !shooting ? kSparseRaw : kSparsePixels);
    regionAll_ = sparse_ && (sparseStep_ == 1 || shooting);
    const int all[4] = {0, 0, sparse_ ? int(sparse_->width) : 0, sparse_ ? int(sparse_->height) : 0};
    regionOk_ = sparse_ && (shooting ? MeasureRegion(img, rect, ch, region_) : MeasureRegion(*sparse_, all, ch, region_));
    if (regionOk_ && !regionAll_) SetTimer(hwnd_, kTimerRegion, 250, nullptr);
    if (LogEnabled()) {
        std::string vals;
        for (uint32_t c = 0; c < ch.count; ++c)
            vals += Format(" [n %llu min %.9g max %.9g mean %.9g sd %.9g]", (unsigned long long)region_.stats[c].n, region_.stats[c].min,
                           region_.stats[c].max, region_.stats[c].mean, region_.stats[c].sd);
        Log("region statistics: %d,%d..%d,%d, step %u, %.2f ms:%s", rect[0], rect[1], rect[2], rect[3], regionAll_ ? 1u : sparseStep_, NowMs() - t0,
            vals.c_str());
    }
}

bool App::RegionMeasured(int rect[4]) const
{
    const int w = int(image_->FullWidth()), h = int(image_->FullHeight());
    rect[0] = rect[1] = 0;
    rect[2] = w;
    rect[3] = h;
    if (hasRoi_) {
        rect[0] = roiX0_;
        rect[1] = roiY0_;
        rect[2] = roiX1_;
        rect[3] = roiY1_;
        return false;
    }
    const double dw = DisplayWidth(), dh = DisplayHeight(), z = view_.zoom;
    const double x0 = std::clamp(-view_.originX / z, 0.0, dw), x1 = std::clamp((clientW_ - view_.originX) / z, 0.0, dw);
    const double y0 = std::clamp(-view_.originY / z, 0.0, dh), y1 = std::clamp((clientH_ - view_.originY) / z, 0.0, dh);  // (under the status panel too: it is seen through)
    if (!(x1 - x0 > 0) || !(y1 - y0 > 0)) return true;  // (none of it on screen)
    double ax, ay, bx, by;
    OrientedToImage(view_.orientation, w, h, x0, y0, ax, ay);
    OrientedToImage(view_.orientation, w, h, x1, y1, bx, by);
    rect[0] = std::clamp(int(std::floor(std::min(ax, bx) + 1e-6)), 0, w);
    rect[1] = std::clamp(int(std::floor(std::min(ay, by) + 1e-6)), 0, h);
    rect[2] = std::clamp(int(std::ceil(std::max(ax, bx) - 1e-6)), rect[0], w);
    rect[3] = std::clamp(int(std::ceil(std::max(ay, by) - 1e-6)), rect[1], h);
    return rect[0] == 0 && rect[1] == 0 && rect[2] == w && rect[3] == h;
}

void App::CountRegion()
{
    KillTimer(hwnd_, kTimerRegion);
    if (measure_ != Tool::Stats || !ToolsShown() || !image_ || Preview() || selecting_) return;
    int rect[4];
    RegionMeasured(rect);
    if (regionOf_.lock() != image_ || !std::equal(rect, rect + 4, regionKey_)) {  // it moved on since: measured, and the timer set, anew
        Invalidate();
        return;
    }
    if (!regionOk_ || regionAll_ || regionJob_) return;
    auto job = std::make_shared<RegionJob>();
    job->image = image_;
    std::copy(rect, rect + 4, job->rect);
    job->ch = MeasuredChannels();
    regionJob_ = job;
    std::thread([job, hwnd = hwnd_] {
        SetThreadBackground(true);
        const double t0 = NowMs();
        const bool ok = MeasureRegion(*job->image, job->rect, job->ch, job->stats, &job->stop);
        if (ok && job->image->IsRawBayer()) job->sparse = SparseImage(*job->image, job->rect, job->step);
        job->ms = NowMs() - t0;
        job->image.reset();
        if (!ok) return;
        job->done = true;
        PostMessageW(hwnd, kMsgRegion, 0, 0);
    }).detach();
}

void App::OnRegionCounted()
{
    if (!regionJob_ || !regionJob_->done) return;  // (one given up meanwhile)
    region_ = std::move(regionJob_->stats);
    if (regionJob_->sparse) {
        sparse_ = regionJob_->sparse;
        sparseStep_ = regionJob_->step;
    }
    regionAll_ = true;
    regionShown_ = Shown::None;
    shownSet_ = {};
    if (LogEnabled()) {
        std::string vals;
        for (uint32_t c = 0; c < regionJob_->ch.count; ++c)
            vals += Format(" [n %llu min %.9g max %.9g mean %.9g sd %.9g]", (unsigned long long)region_.stats[c].n, region_.stats[c].min,
                           region_.stats[c].max, region_.stats[c].mean, region_.stats[c].sd);
        Log("region statistics, every pixel: %d,%d..%d,%d, %.2f ms in the background:%s", regionKey_[0], regionKey_[1], regionKey_[2], regionKey_[3],
            regionJob_->ms, vals.c_str());
    }
    regionJob_.reset();
    Invalidate();
}

// The histogram of the picture as it is adjusted now (the curves, levels, tone and colour, and the adjusted regions, as a
// save puts them in): which way it is made, and where that is from the pixels, made.
void App::UpdateShownStats()
{
    if (measure_ != Tool::Stats || !ToolsShown() || !regionOk_ || !sparse_ || regionOf_.lock() != image_) return;
    const FileAdjust* fa = keyNoAdjust_ ? nullptr : AdjustOf(ShownPath());
    if (!fa || fa->set.Empty()) {
        regionShown_ = Shown::None;
        shownSet_ = {};
        return;
    }
    if (regionShown_ != Shown::None && fa->set == shownSet_) return;
    shownSet_ = fa->set;
    if (image_->type != PixelType::F32 && !image_->IsCmyk() && fa->set.rois.empty() && !fa->set.base.hue && !fa->set.base.saturation) {
        regionShown_ = Shown::Moved;
        return;
    }
    const double t0 = NowMs();
    regionShown_ = Shown::None;
    const ImagePtr made = WidenedForAdjust(*sparse_);
    if (!made) return;
    const int step = int(sparseStep_);
    ApplyAdjust(*made, fa->set, (cropX_ + regionKey_[0]) / step, (cropY_ + regionKey_[1]) / step, (SourceWidth() + step - 1) / step,
                (SourceHeight() + step - 1) / step);
    std::copy(std::begin(sparse_->minV), std::end(sparse_->minV), std::begin(made->minV));  // (the same white: AdjustMax)
    std::copy(std::begin(sparse_->maxV), std::end(sparse_->maxV), std::begin(made->maxV));
    made->statsValid = sparse_->statsValid;
    const int all[4] = {0, 0, int(made->width), int(made->height)};
    if (MeasureRegion(*made, all, MeasuredChannels(), shownStats_)) regionShown_ = Shown::Sampled;
    Log("adjusted histogram: %.2f ms", NowMs() - t0);
}

bool App::InRegionHistogram(int x, int y) const
{
    const D2D1_RECT_F& h = regionHist_;
    return measure_ == Tool::Stats && regionOk_ && InMeasurePanel(x, y) && !InAdjustPanel(x, y) && x >= h.left && x < h.right && y >= h.top && y < h.bottom;
}

void App::ToggleHistogramRange()
{
    settings_.histogramFull = !settings_.histogramFull;
    Remember(L"histogram-range");
    Invalidate();
}

void App::DrawProfile()
{
    const bool vertical = measure_ == Tool::ProfileV;
    const ProfileLine& line = lines_[vertical ? 1 : 0];
    Hud::ProfileView v;
    v.vertical = vertical;
    v.band = ProfileBand(vertical);
    v.title = vertical ? L"Vertical profile" : L"Horizontal profile";
    const LineProfile& p = profile_;
    const MeasureChannels ch = MeasuredChannels();
    if (!line.set || !profileOk_ || !image_ || Preview() || profileOf_.lock() != image_ || p.to <= p.from) {
        hud_.Profile(v);
        return;
    }
    const Image& img = *image_;
    const int n = p.to - p.from, rows = p.bandTo - p.bandFrom;
    // Where the line is in the image's own pixels: the coordinate that stays along it (x or y), and n positions.
    int fx, fy, lx, ly;
    ShownToPixel(img, view_.orientation, vertical ? p.bandFrom : p.from, vertical ? p.from : p.bandFrom, fx, fy);
    ShownToPixel(img, view_.orientation, vertical ? p.bandTo - 1 : p.from, vertical ? p.from : p.bandTo - 1, lx, ly);
    const bool acrossIsY = vertical == OrientationSwaps(view_.orientation);
    const int c0 = acrossIsY ? std::min(fy, ly) : std::min(fx, lx), c1 = acrossIsY ? std::max(fy, ly) : std::max(fx, lx);
    v.title += std::wstring(L" · ") + (acrossIsY ? L"y " : L"x ") + std::to_wstring(c0);
    if (c1 > c0) v.title += L"–" + std::to_wstring(c1) + L" (" + std::to_wstring(rows) + L")";
    v.title += L" · " + std::to_wstring(n) + L" px";
    // A map: the line's length on the ground (the band's centre, from the first position measured to the last's end)
    if (img.geo && img.geo->Located()) {
        const double across = (p.bandFrom + p.bandTo) * 0.5;
        double ax, ay, bx, by;
        const double w = img.width, h = img.height;
        OrientedToImage(view_.orientation, w, h, vertical ? across : p.from, vertical ? p.from : across, ax, ay);
        OrientedToImage(view_.orientation, w, h, vertical ? across : p.to, vertical ? p.to : across, bx, by);
        if (const double m = img.geo->GroundLength(ax, ay, bx, by); std::isfinite(m)) v.title += L" · " + FormatMetres(m);
    }
    v.table = StatsTable(p.stats, ch);
    const bool inSpectrum = DrawSpectrum(v);

    // The values from the smallest to the largest sample of the band across the graph (a few px in from its edges).
    double lo = std::numeric_limits<double>::infinity(), hi = -lo;
    for (uint32_t c = 0; c < ch.count; ++c)
        if (p.stats[c].n) {
            lo = std::min(lo, p.stats[c].min);
            hi = std::max(hi, p.stats[c].max);
        }
    if (!(lo <= hi)) {
        hud_.Profile(v);
        return;
    }
    v.hiText = StatValue(img, hi, true);
    v.loText = StatValue(img, lo, true);
    if (hi - lo < (img.type == PixelType::F32 ? std::max(1e-12, std::fabs(hi) * 1e-6) : 0.5)) {  // flat: in the middle
        const double pad = img.type == PixelType::F32 ? std::max(1e-6, std::fabs(hi) * 0.01) : 1.0;
        lo -= pad;
        hi += pad;
    }
    const float s = DpiScale(), inset = std::round(6 * s);
    const D2D1_RECT_F& b = v.band;
    const auto value = [&](double val) {
        const double t = (val - lo) / (hi - lo);
        return vertical ? float(b.left + inset + t * (b.right - b.left - 2 * inset)) : float(b.bottom - inset - t * (b.bottom - b.top - 2 * inset));
    };
    const auto pt = [&](double along, float across) {
        return vertical ? D2D1::Point2F(across, float(along)) : D2D1::Point2F(float(along), across);
    };
    const double o = vertical ? view_.originY : view_.originX, z = view_.zoom;
    const double a0 = vertical ? b.top : b.left, a1 = vertical ? b.bottom : b.right;
    const bool spread = rows > 1 || z < 1.0;
    v.planes = ch.count;
    for (uint32_t c = 0; c < ch.count; ++c) {
        v.ink[c] = ChannelInk(img, ch.index[c]);
        std::vector<D2D1_POINT_2F>& mean = v.mean[c];
        std::vector<D2D1_POINT_2F>& range = v.spread[c];
        if (z >= 1.0) {  // a step a position, as wide as its pixels on screen
            for (int i = 0; i < n; ++i) {
                const double m = p.mean[c][size_t(i)];
                if (!std::isfinite(m)) continue;
                const double s0 = std::max(a0, o + (p.from + i) * z), s1 = std::min(a1, o + (p.from + i + 1) * z);
                if (s1 <= s0) continue;
                mean.push_back(pt(s0, value(m)));
                mean.push_back(pt(s1, value(m)));
                if (spread) {
                    range.push_back(pt((s0 + s1) * 0.5, value(p.lo[c][size_t(i)])));
                    range.push_back(pt((s0 + s1) * 0.5, value(p.hi[c][size_t(i)])));
                }
            }
        } else {  // several positions a screen px: their mean, and the smallest and largest of them
            for (double sp = std::floor(a0); sp < a1; sp += 1.0) {
                const int i0 = std::max(0, int(std::floor((sp - o) / z)) - p.from), i1 = std::min(n, int(std::floor((sp + 1 - o) / z)) - p.from);
                double sum = 0, mn = std::numeric_limits<double>::infinity(), mx = -mn;
                int k = 0;
                for (int i = i0; i < i1; ++i) {
                    const double m = p.mean[c][size_t(i)];
                    if (!std::isfinite(m)) continue;
                    sum += m;
                    mn = std::min(mn, p.lo[c][size_t(i)]);
                    mx = std::max(mx, p.hi[c][size_t(i)]);
                    ++k;
                }
                if (!k) continue;
                mean.push_back(pt(sp + 0.5, value(sum / k)));
                range.push_back(pt(sp + 0.5, value(mn)));
                range.push_back(pt(sp + 0.5, value(mx)));
            }
        }
    }
    // The line on the image, as long as the part measured; its band's edges.
    const double across = vertical ? view_.originX : view_.originY;
    v.line = true;
    v.lineAt = float(across + (line.center + 0.5) * z);
    v.edge0 = float(across + p.bandFrom * z);
    v.edge1 = float(across + p.bandTo * z);
    v.from = float(std::max(a0, o + p.from * z));
    v.to = float(std::min(a1, o + p.to * z));
    // The pointer along the graph: the position under it, its pixel on the line and the values there.
    const double m = vertical ? mouse_.y + 0.5 : mouse_.x + 0.5;
    const int i = int(std::floor((m - o) / z)) - p.from;
    if (mouse_.x >= 0 && !inSpectrum && m >= a0 && m < a1 && i >= 0 && i < n) {
        int px, py;
        ShownToPixel(img, view_.orientation, vertical ? line.center : p.from + i, vertical ? p.from + i : line.center, px, py);
        const std::wstring place = L"(" + std::to_wstring(px) + L", " + std::to_wstring(py) + L")";
        std::wstring text = place, stacked = place;
        bool any = false;
        for (uint32_t c = 0; c < ch.count; ++c) {
            const double val = p.mean[c][size_t(i)];
            const std::wstring one = std::wstring(ChannelName(img, ch.index[c])) + (*ChannelName(img, ch.index[c]) ? L" " : L"") +
                                     (std::isfinite(val) ? StatValue(img, val, rows == 1) : std::wstring(L"-"));
            text += L"  " + one;
            stacked += L"\n" + one;
            v.dots[c] = pt(m, std::isfinite(val) ? value(val) : (vertical ? b.left : b.bottom));
            any = any || std::isfinite(val);
        }
        v.cursor = any;
        v.cursorAt = float(m);
        v.readout = text;
        v.readoutStacked = stacked;
    }
    hud_.Profile(v);
}

D2D1_RECT_F App::SpectrumRect(bool vertical, const D2D1_RECT_F& b, D2D1_SIZE_F title) const
{
    const float s = DpiScale(), gap = std::round(6 * s), w = float(clientW_), h = float(clientH_);
    D2D1_RECT_F r;
    float length;
    if (!vertical) {  // above the graph at the bottom (below it at the top), right of the title and statistics
        const float thick = b.bottom - b.top, left = std::max(std::round((b.left + b.right) * 0.5f), b.left + title.width + 4 * s + gap);
        const bool atBottom = (b.top + b.bottom) * 0.5f > h * 0.5f;
        r = atBottom ? D2D1::RectF(left, b.top - gap - thick, b.right, b.top - gap) : D2D1::RectF(left, b.bottom + gap, b.right, b.bottom + gap + thick);
        if (ToolBarShown()) r = ClearOfBar(r, std::round(8 * s));
        r = ClearOfPanel(r, std::round(8 * s));
        length = r.right - r.left;
    } else {  // left of the graph at the right (right of it at the left), under the title and statistics
        const float thick = b.right - b.left, top = std::max(std::round((b.top + b.bottom) * 0.5f), b.top + title.height + 2 * s + gap);
        const bool atRight = (b.left + b.right) * 0.5f > w * 0.5f;
        r = atRight ? D2D1::RectF(b.left - gap - thick, top, b.left - gap, b.bottom) : D2D1::RectF(b.right + gap, top, b.right + gap + thick, b.bottom);
        r = ClearOfPanel(r, std::round(8 * s));
        length = r.bottom - r.top;
    }
    const float graph = vertical ? b.bottom - b.top : b.right - b.left;
    if (length < std::max(std::round(120 * s), graph * 0.25f) || r.left < 0 || r.top < 0 || r.right > w || r.bottom > h) return {};
    return r;
}

namespace {
std::wstring Sig(double v, int digits)  // v to that many significant digits; 1000 up to 10^7 whole (5909, not 5.91e+03)
{
    wchar_t buf[48];
    if (std::fabs(v) >= 1000 && std::fabs(v) < 1e7) swprintf(buf, 48, L"%.0f", v);
    else swprintf(buf, 48, L"%.*g", digits, v);
    return buf;
}
}  // namespace

// The spectrum of the profile on screen (spectrum_, made with it): its box, the line of each plane through its bins
// from 1 (more bins than pixels along: the largest of those a pixel takes; bin 0, the mean, is read but not drawn),
// the values of its ends, and under the pointer the bin's frequency, period and each plane's amplitude and phase. A
// wide one: the bin of the pointer's pixel that stands highest, so a peak is read where it is drawn.
bool App::DrawSpectrum(Hud::ProfileView& v)
{
    const LineSpectrum& sp = spectrum_;
    const LineProfile& p = profile_;
    const MeasureChannels ch = MeasuredChannels();
    if (!spectrumOk_ || sp.n != p.to - p.from || sp.n < 2 || !image_) return false;
    for (uint32_t c = 0; c < ch.count; ++c)
        if (sp.amp[c].size() != size_t(sp.n / 2 + 1)) return false;
    const bool vertical = v.vertical;
    const D2D1_RECT_F r = SpectrumRect(vertical, v.band, hud_.MonoTextSize(v.table.empty() ? v.title : v.title + L"\n" + v.table));
    if (r.right <= r.left || r.bottom <= r.top) return false;
    v.fft = true;
    v.fftBox = r;
    v.fftTitle = L"FFT";
    const Image& img = *image_;
    const int n = sp.n, bins = n / 2 + 1;
    // The amplitudes over the bins but the mean, at most five decades.
    // One under a billionth of the largest (the mean too) is the arithmetic's rounding: none.
    double zero = 0;
    for (uint32_t c = 0; c < ch.count; ++c)
        for (const double a : sp.amp[c]) zero = std::max(zero, a);
    zero *= 1e-9;
    double hi = 0, lo = std::numeric_limits<double>::infinity();
    for (uint32_t c = 0; c < ch.count; ++c)
        for (int k = 1; k < bins; ++k) {
            const double a = sp.amp[c][size_t(k)];
            if (a <= zero) continue;
            hi = std::max(hi, a);
            lo = std::min(lo, a);
        }
    const bool flat = !(hi > 0);
    if (flat) hi = lo = 1;
    lo = std::min(std::max(lo, hi * 1e-5), hi * 0.1);
    const double lhi = std::log10(hi), llo = std::log10(lo);
    if (!flat) {
        v.fftHiText = Sig(hi, 3);
        v.fftLoText = Sig(lo, 3);
    }
    v.fftEndText = L"0.5 /px";
    const float s = DpiScale(), inset = std::round(6 * s);
    const double a0 = (vertical ? r.top : r.left) + inset, a1 = (vertical ? r.bottom : r.right) - inset;
    const auto along = [&](int k) { return a0 + (a1 - a0) * (2.0 * k / n); };  // bin k: k / n a pixel, of 0.5
    const auto across = [&](double a) {
        const double t = a > zero && !flat ? std::clamp((std::log10(a) - llo) / (lhi - llo), 0.0, 1.0) : 0.0;
        return vertical ? float(r.left + inset + t * (r.right - r.left - 2 * inset)) : float(r.bottom - inset - t * (r.bottom - r.top - 2 * inset));
    };
    const auto pt = [&](double at, float to) { return vertical ? D2D1::Point2F(to, float(at)) : D2D1::Point2F(float(at), to); };
    const bool wide = double(bins) > a1 - a0;
    v.planes = ch.count;
    for (uint32_t c = 0; c < ch.count; ++c) {
        v.ink[c] = ChannelInk(img, ch.index[c]);
        const std::vector<double>& amp = sp.amp[c];
        std::vector<D2D1_POINT_2F>& line = v.fftLine[c];
        if (!wide) {
            for (int k = 1; k < bins; ++k) line.push_back(pt(along(k), across(amp[size_t(k)])));
            continue;
        }
        int col = std::numeric_limits<int>::min();
        double top = 0;
        for (int k = 1; k < bins; ++k) {
            const int at = int(std::floor(along(k)));
            if (at != col) {
                if (k > 1) line.push_back(pt(col + 0.5, across(top)));
                col = at;
                top = amp[size_t(k)];
            } else {
                top = std::max(top, amp[size_t(k)]);
            }
        }
        line.push_back(pt(col + 0.5, across(top)));
    }
    // The pointer in the box: its bin.
    if (mouse_.x < 0 || mouse_.x < r.left || mouse_.x >= r.right || mouse_.y < r.top || mouse_.y >= r.bottom) return false;
    const double m = (vertical ? mouse_.y : mouse_.x) + 0.5;
    int k = std::clamp(int(std::lround((m - a0) / (a1 - a0) * 0.5 * n)), 0, bins - 1);
    double at = along(k);
    if (wide) {  // the highest of the pointer's pixel
        const double px = std::floor(m);
        const int k0 = std::clamp(int(std::ceil((px - a0) / (a1 - a0) * 0.5 * n)), 0, bins - 1);
        const int k1 = std::clamp(int(std::ceil((px + 1 - a0) / (a1 - a0) * 0.5 * n)), k0 + 1, bins);
        double best = -1;
        for (int j = k1 > 1 ? std::max(k0, 1) : 0; j < k1; ++j)  // the mean only where it is all the pixel has
            for (uint32_t c = 0; c < ch.count; ++c)
                if (sp.amp[c][size_t(j)] > best) {
                    best = sp.amp[c][size_t(j)];
                    k = j;
                }
        at = px + 0.5;
    }
    std::wstring head = L"k " + std::to_wstring(k) + L" \u00B7 " + (k ? Sig(double(k) / n, 4) : std::wstring(L"0")) + L" /px";
    if (k) head += L" \u00B7 " + Sig(double(n) / k, 4) + L" px";
    std::wstring text = head, stacked = head;
    for (uint32_t c = 0; c < ch.count; ++c) {
        const double a = sp.amp[c][size_t(k)];
        const std::wstring name = ChannelName(img, ch.index[c]);
        std::wstring one = name + (name.empty() ? L"" : L" ");
        if (a > zero) {
            wchar_t phase[32];
            const double deg = sp.phase[c][size_t(k)] * 180.0 / 3.14159265358979323846;
            swprintf(phase, 32, L" \u2220%.1f\u00B0", std::fabs(deg) < 0.05 ? 0.0 : deg);
            one += Sig(a, 4) + phase;
        } else {
            one += L"0";
        }
        text += L"  " + one;
        stacked += L"\n" + one;
        v.fftDots[c] = pt(at, across(a));
    }
    v.fftCursor = true;
    v.fftCursorAt = float(at);
    v.fftReadout = text;
    v.fftReadoutStacked = stacked;
    return true;
}

void App::DrawRegionStats()
{
    int now[4];
    const bool whole = image_ && RegionMeasured(now);
    std::wstring title = std::wstring(L"Region statistics · ") + (hasRoi_ ? L"ROI" : whole || !image_ ? L"image" : L"on screen");
    hud_.ToolPanel(MeasurePanelRect(), title);
    regionHist_ = {};
    if (!regionOk_ || !image_ || Preview() || regionOf_.lock() != image_) return;
    const Image& img = *image_;
    const RegionStats& r = region_;
    const MeasureChannels ch = MeasuredChannels();
    const RECT sq = MeasureControlRect();
    const float s = DpiScale(), lineH = std::round(17 * s), gap = std::round(6 * s);
    Hud::RegionView v;
    // Under the histogram the values of its ends, then the size of the region and the table.
    const bool adjusted = regionShown_ != Shown::None, moved = regionShown_ == Shown::Moved;
    std::wstring size = std::to_wstring(regionKey_[2] - regionKey_[0]) + L" × " + std::to_wstring(regionKey_[3] - regionKey_[1]);
    if (!adjusted) size += L" = " + Grouped(uint64_t(regionKey_[2] - regionKey_[0]) * uint64_t(regionKey_[3] - regionKey_[1]));
    size += L" px";
    if (!regionAll_) size += L" · 1 in " + std::to_wstring(sparseStep_ * sparseStep_);
    if (adjusted) size += L" · the file's";  // (the histogram is of what the adjustment makes of them)
    // A map: the rectangle's area on the ground
    std::wstring ground;
    if (img.geo && img.geo->Located())
        if (const double m2 = img.geo->GroundArea(regionKey_[0], regionKey_[1], regionKey_[2], regionKey_[3]); std::isfinite(m2))
            ground = L" · " + FormatArea(m2);
    v.table = size + ground + L"\n" + StatsTable(r.stats, ch, size_t(10 * float(sq.right - sq.left) / std::max(1.0f, hud_.MonoTextSize(L"0000000000").width)));
    const float textTop = float(sq.bottom) - float(ch.count + 2) * lineH;
    v.text = D2D1::RectF(float(sq.left), textTop, float(sq.right), float(sq.bottom));
    v.hist = D2D1::RectF(float(sq.left), float(sq.top), float(sq.right), std::max(float(sq.top) + 20 * s, textTop - gap - lineH));
    regionHist_ = v.hist;
    // The bins of the axis: from 0 to white, as the curves have it, or from the smallest sample to the largest (integers: a
    // bin a code value; floats: bins over the range). A column of the box per bin, or several bins a column when there are
    // more of them than columns.
    double mn = std::numeric_limits<double>::infinity(), mx = -mn;
    for (uint32_t c = 0; c < ch.count; ++c)
        if (r.stats[c].n) {
            mn = std::min(mn, r.stats[c].min);
            mx = std::max(mx, r.stats[c].max);
        }
    if (!(mn <= mx) || r.bins[0].empty()) {
        hud_.RegionPanel(v);
        return;
    }
    const bool integer = img.type != PixelType::F32, full = settings_.histogramFull;
    const double top = AdjustMax(img), wide = 65535.0 / top;  // (an adjusted integer has 16 bits: WidenedForAdjust)
    const std::vector<uint64_t>* bins = !integer && full ? r.full : r.bins;
    const double lo = integer ? 0.0 : full ? 0.0 : r.lo, width = integer ? 1.0 : full ? top / kFloatBins : r.width;
    const int64_t last = int64_t(bins[0].size()) - 1;
    int64_t b0 = 0, b1 = last;
    if (integer) {
        b0 = full ? 0 : int64_t(mn);
        b1 = std::min(last, full ? int64_t(top) : int64_t(mx));
    }
    // What the adjustment makes of a value of channel c, where it takes each by itself (ToneMap, then the R G B gains).
    const bool rgb = img.srcChannels >= 3;
    std::optional<ToneMap> tone;
    float gains[9] = {};
    if (moved) {
        tone.emplace(shownSet_.base, shownSet_.curves, rgb);
        MakeColorMatrix(shownSet_.base, gains);
    }
    const auto made1 = [&](uint32_t c, double v) {
        const uint32_t at = ch.index[c];
        if (at >= (rgb ? 3u : 1u)) return v;  // alpha
        return std::clamp(tone->Out(rgb ? at : 0, v / top) * (rgb ? double(gains[at * 4]) : 1.0), 0.0, 1.0) * top;
    };
    if (adjusted && !full)  // as far as the adjusted values go too
        for (uint32_t c = 0; c < ch.count; ++c) {
            double from, to;
            if (moved) {
                from = made1(c, r.stats[c].min);
                to = made1(c, r.stats[c].max);
                if (from > to) std::swap(from, to);
            } else {
                const SampleStats& a = shownStats_.stats[c];
                if (!a.n) continue;
                from = integer ? a.min / wide : (a.min - lo) / width;
                to = integer ? a.max / wide : (a.max - lo) / width;
            }
            b0 = std::min(b0, int64_t(std::floor(std::max(from, -4.0 * kFloatBins))));
            b1 = std::max(b1, int64_t(std::ceil(std::min(to, integer ? double(last) : 5.0 * kFloatBins))));
        }
    const int64_t count = b1 - b0 + 1;
    const float left = v.hist.left + 2, inner = std::max(1.0f, v.hist.right - v.hist.left - 4), height = v.hist.bottom - v.hist.top - 4;
    const int64_t columns = int64_t(inner);
    const int64_t per = count <= columns ? 1 : (count + columns - 1) / columns;  // bins a column
    const size_t used = size_t((count + per - 1) / per);
    const float colW = inner / float(used);  // (all of the box: 256 bins on 220 columns are 128 wider ones)
    std::vector<uint64_t> sums[4];
    std::vector<double> own[4], made[4];  // the columns of the file's values, and of the adjusted ones
    for (uint32_t c = 0; c < ch.count; ++c) {
        sums[c].assign(used, 0);
        for (int64_t k = std::max<int64_t>(b0, 0); k <= last; ++k)  // (what is past white, a 12-bit image's stray code: in the last column)
            sums[c][std::min(used - 1, size_t((k - b0) / per))] += bins[c][size_t(k)];
        own[c].assign(sums[c].begin(), sums[c].end());
        if (!adjusted) continue;
        made[c].assign(used, 0.0);
        const auto place = [&](double value) { return (value + 0.5 - double(b0)) / double(per); };
        if (moved) {  // the codes, a few at a time where there are thousands, each where it comes out, spread over what its width becomes
            const int64_t white = std::min(last, int64_t(top)), step = std::max<int64_t>(1, (white + 1) / 2048);
            const auto put = [&](int64_t first, int64_t end, double from, double to) {  // codes [first, end]
                uint64_t n = 0;
                for (int64_t k = first; k <= end; ++k) n += bins[c][size_t(k)];
                if (n) Spread(made[c], place(made1(c, from)), place(made1(c, to)), double(n));
            };
            put(0, 0, 0, 0);  // (black and white themselves are a place, not a width)
            for (int64_t k = 1; k < white; k += step) put(k, std::min(white - 1, k + step - 1), double(k) - 0.5, double(std::min(white - 1, k + step - 1)) + 0.5);
            put(white, last, top, top);
            continue;
        }
        // The adjusted pixels, by the values a column stands for (floats from 0 to white: the same bins), as many as were counted.
        const RegionStats& a = shownStats_;
        const double times = a.stats[c].n ? double(r.stats[c].n) / double(a.stats[c].n) : 1.0;
        const std::vector<uint64_t>& from = !integer && full ? a.full[c] : a.bins[c];
        for (size_t k = 0; k < from.size(); ++k) {
            if (!from[k]) continue;
            const double value = integer ? double(k) / wide + 0.5 : full ? double(k) : (a.lo + (double(k) + 0.5) * a.width - lo) / width;
            made[c][size_t(std::clamp(int64_t(std::floor((value - double(b0)) / double(per))), int64_t(0), int64_t(used) - 1))] += times * double(from[k]);
        }
    }
    // One scale for every channel, as the curves' histogram has it: to the tallest column between black's and white's.
    const bool firstEnd = full || (integer && b0 == 0), lastEnd = full || (integer && b1 >= int64_t(top));
    // From 0 to white it is drawn as smooth as that one too; from the smallest to the largest value, each column as it is.
    std::vector<double> smooth[4], ownSmooth[4];
    double peak = 0;
    for (uint32_t c = 0; c < ch.count; ++c) {
        const double ownPeak = HistogramScale(own[c], firstEnd, lastEnd, ownSmooth[c]);
        peak = std::max(peak, adjusted ? HistogramScale(made[c], firstEnd, lastEnd, smooth[c]) : ownPeak);
    }
    if (peak <= 0) peak = 1;
    const float bottom = v.hist.bottom - 2;
    const auto steps = [&](const std::vector<double>& h, std::vector<D2D1_POINT_2F>& tops) {
        tops.push_back(D2D1::Point2F(left, bottom));
        for (size_t j = 0; j < used; ++j) {
            const float x0 = left + float(j) * colW, y = bottom - float(std::min(1.0, h[j] / peak)) * height * 0.9f;
            tops.push_back(D2D1::Point2F(x0, y));
            tops.push_back(D2D1::Point2F(x0 + colW, y));
        }
        tops.push_back(D2D1::Point2F(left + float(used) * colW, bottom));
    };
    v.planes = ch.count;
    for (uint32_t c = 0; c < ch.count; ++c) {
        v.ink[c] = ChannelInk(img, ch.index[c]);
        steps(adjusted ? smooth[c] : full ? ownSmooth[c] : own[c], v.tops[c]);
        if (adjusted) steps(full ? ownSmooth[c] : own[c], v.was[c]);
    }
    if (adjusted) v.note = L"adjusted";
    // A bin's values: integers the codes it holds, floats where it starts and ends.
    const auto binText = [&](int64_t first, int64_t end) {  // bins [first, end]
        if (integer) return first == end ? std::to_wstring(first) : std::to_wstring(first) + L"–" + std::to_wstring(end);
        return StatValue(img, lo + double(first) * width, true) + L"–" + StatValue(img, lo + double(end + 1) * width, true);
    };
    v.loText = integer ? std::to_wstring(b0) : StatValue(img, full ? 0.0 : lo + double(b0) * width, true);
    v.hiText = integer ? std::to_wstring(b1) : StatValue(img, full ? top : lo + double(b1 + 1) * width, true);
    if (mouse_.x >= 0 && mouse_.x >= left && mouse_.x < left + float(used) * colW && mouse_.y >= v.hist.top && mouse_.y < v.hist.bottom &&
        !InAdjustPanel(mouse_.x, mouse_.y)) {
        const size_t j = std::min(used - 1, size_t((float(mouse_.x) + 0.5f - left) / colW));
        const int64_t first = b0 + int64_t(j) * per, end = std::min(b1, first + per - 1);
        std::wstring text = binText(first, end) + L":";
        for (uint32_t c = 0; c < ch.count; ++c)
            text += std::wstring(L" ") + ChannelName(img, ch.index[c]) + (*ChannelName(img, ch.index[c]) ? L" " : L"") +
                    Grouped(adjusted ? uint64_t(made[c][j] + 0.5) : sums[c][j]);
        v.cursorX = left + (float(j) + 0.5f) * colW;
        v.readout = text;
    }
    hud_.RegionPanel(v);
}

// Ctrl+Z: the last adjustment, or the crop when it was the last thing done (or no adjustment can be undone).
void App::UndoAdjust()
{
    if (!BrowseEditable()) return;
    FileAdjust* fa = AdjustOf(ShownPath());
    const bool hasStep = fa && fa->history.CanUndo();
    if (original_ && (cropWasLast_ || !hasStep)) { UndoCrop(); return; }
    const AdjustSet was = fa ? fa->set : AdjustSet{};
    if (hasStep && fa->history.Undo(fa->set)) {
        cropWasLast_ = false;
        NoteColourEdit(was, fa->set);
        Invalidate();
    }
}

void App::RedoAdjust()
{
    if (!BrowseEditable()) return;
    FileAdjust* fa = AdjustOf(ShownPath());
    const AdjustSet was = fa ? fa->set : AdjustSet{};
    if (fa && fa->history.Redo(fa->set)) {
        cropWasLast_ = false;
        NoteColourEdit(was, fa->set);
        Invalidate();
    }
}

// All Clear: every adjustment of the file, as one undoable step.
void App::ClearAdjust()
{
    if (!BrowseEditable()) return;
    FileAdjust* fa = AdjustOf(ShownPath());
    if (!fa || fa->set.Empty()) return;
    if (ColourStateNow() == ColourState::Current) fa->own = fa->set;
    const AdjustSet before = fa->set;
    fa->set = AdjustSet{};
    fa->history.Record(before, fa->set);
    cropWasLast_ = false;
    const FileXmp* fx = XmpOf(ShownFile());
    Toast(fx && !fx->kept.Empty() ? L"Adjustments cleared (Ctrl+Z to undo; Ctrl+S removes the one kept in the XMP)"
                                  : L"Adjustments cleared (Ctrl+Z to undo)", fx && !fx->kept.Empty() ? 2600 : 1500);
    Invalidate();
}

AdjustSet App::OriginalSet() const
{
    const FileXmp* fx = image_ && !currentPath_.empty() && ShownPage() == 0 ? XmpOf(ShownFile()) : nullptr;
    if (!fx) return {};
    AdjustSet set = fx->original;
    if (!image_->IsCmyk()) set.curves[kCurveK] = Curve{};  // (as TakeXmp puts it on)
    return set;
}

AdjustSet App::MarkedOriginal() const
{
    const FileAdjust* fa = image_ ? AdjustOf(ShownPath()) : nullptr;
    if (hasRoi_ || (fa && (toolDrag_ || spaceEdit_ ? adjustIndex_ : PeekRegion(fa->set)) >= 0)) return {};  // (the original is the image's)
    return OriginalSet();
}

App::ColourState App::ColourStateNow() const
{
    const FileAdjust* fa = image_ ? AdjustOf(ShownPath()) : nullptr;
    if (!fa || XmpForm(fa->set).Empty()) return ColourState::None;
    return SameColour(fa->set, OriginalSet()) ? ColourState::Original : ColourState::Current;
}

std::wstring App::KeyOf(UINT id) const
{
    std::wstring text = keymap_.MenuText(id);
    const size_t tab = text.find(L'\t');
    text = tab == std::wstring::npos ? std::wstring() : text.substr(tab + 1);
    if (const size_t at = text.find(L"Backtick"); at != std::wstring::npos) text.replace(at, 8, L"`");
    return text;
}

// One undo step, and switches that follow one another the same one: Ctrl+Z goes back to what was there before the first.
void App::SwitchColour(ColourState to)
{
    if (toolDrag_ || !image_ || currentPath_.empty() || !BrowseEditable()) return;
    const ColourState at = ColourStateNow();
    const FileAdjust* had = AdjustOf(ShownPath());
    const AdjustSet original = OriginalSet();
    if (to == ColourState::Original && original.Empty()) {
        Toast(L"No original: nothing was kept in the XMP of " + FileNameOf(ShownFile()) + L" when it was opened", 2400);
        return;
    }
    if (to == ColourState::Current && at != to && (!had || had->own.Empty())) {
        Toast(at == ColourState::Original ? L"Nothing changed since the original" : L"No adjustments of your own yet", 1600);
        return;
    }
    const AdjustSet set = to == ColourState::None ? AdjustSet{} : to == ColourState::Original ? original : at == to ? had->set : had->own;
    if (at != to) {
        FileAdjust& fa = adjusts_[AdjustKey(ShownPath())];
        const AdjustSet before = fa.set;
        if (at == ColourState::Current) fa.own = before;
        if (fa.switched && *fa.switched == before && fa.history.Last()) {
            if (*fa.history.Last() == set) {
                fa.history.TakeBack(fa.set);
                fa.switched.reset();
            } else {
                fa.set = set;
                fa.switched = set;
            }
        } else {
            fa.set = set;
            fa.history.Record(before, set);
            fa.switched = set;
        }
        cropWasLast_ = false;
    }
    Toast(to == ColourState::None ? std::wstring(L"No colour adjustments")
                                  : (to == ColourState::Original ? L"The original: " : L"Current: ") + ColourSummary(set), 1600);
    Invalidate();
}

void App::NextColourState()
{
    const FileAdjust* fa = image_ ? AdjustOf(ShownPath()) : nullptr;
    const bool original = !OriginalSet().Empty(), own = fa && !fa->own.Empty();
    switch (ColourStateNow()) {
    case ColourState::Current: SwitchColour(original ? ColourState::Original : ColourState::None); break;
    case ColourState::Original: SwitchColour(ColourState::None); break;
    case ColourState::None:
        if (!own && !original) Toast(L"No colour adjustments here, and no original in the XMP", 1600);
        else SwitchColour(own ? ColourState::Current : ColourState::Original);
        break;
    }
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
    if (!image_ || !fa || fa->set.Empty() || keyNoAdjust_) return image_.get();
    if (gdiAdjustedFor_.lock() != image_ || !(gdiAdjustedSet_ == fa->set)) {
        gdiOriented_.reset();  // made from the copy before
        gdiAdjusted_ = CropForAdjust(*image_, 0, 0, image_->width, image_->height);
        if (gdiAdjusted_) {
            gdiAdjusted_->isPreview = image_->isPreview;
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
float App::StatusRoom() const
{
    if (!showStatus_) return 0.0f;
    return settings_.statusStyle == StatusStyle::Island ? hud_.StatusIslandRoom() : hud_.StatusBarHeight();
}

bool App::MorePixelsComing() const
{
    if (shown_ && shown_->path != CurrentSource()) return true;
    // (a batch job's picture: no more of it is read)
    return image_ && !image_->tiles && image_->IsPreview() && (!batch_ || batch_->cancel);
}

void App::DrawStatus()
{
    const bool island = settings_.statusStyle == StatusStyle::Island;
    if (!showStatus_ || sizing_ || !island) islandSince_ = 0;
    if (!showStatus_ || sizing_) return;
    const int lens = image_ ? image_->lensCorrected : -1;
    if (!island) {
        hud_.StatusBar(StatusLeft(), StatusRight(), StatusChannel(), StatusPages(), lens, StatusTags());
        return;
    }
    // The island lies over the image, which is on screen before it at start-up (the first frame has no Direct2D): it
    // fades in (180 ms), as it does when it is turned on.
    const double now = NowMs();
    if (!islandSince_) islandSince_ = now;
    const float in = shot_.out.empty() ? float(std::min(1.0, (now - islandSince_) / 180.0)) : 1.0f;
    // Short: the file, and what the user did to the view of it. The rest of StatusLeft is in the info panel.
    std::wstring name;
    if (files_.size() > 1) name = L"[" + std::to_wstring(index_ + 1) + L"/" + std::to_wstring(files_.size()) + L"]  ";
    if (!currentPath_.empty()) name += FileNameOf(currentPath_);
    std::wstring tail = PageText();
    if (const FileXmp* fx = currentPath_.empty() ? nullptr : XmpOf(currentPath_); fx && fx->rating) tail += L"  " + Stars(fx->rating);
    if (image_) tail += AnimText();
    if (MorePixelsComing()) tail += L" \u2026";
    // What a selection or an adjustment added to its width goes with it.
    const std::wstring key = currentPath_ + (hasRoi_ ? L"|r" : L"|") + (AdjustSummary().empty() ? L"" : L"a");
    hud_.SetDim(in * (2.0f - in));
    hud_.StatusIsland(key, name, tail, StatusRight(), StatusChannel(), StatusPages(), lens, StatusTags());
    hud_.SetDim(1.0f);
    if (in < 1.0f) InvalidateOverlay();
}

std::wstring App::StatusLeft() const
{
    std::wstring s;
    if (files_.size() > 1) s += L"[" + std::to_wstring(index_ + 1) + L"/" + std::to_wstring(files_.size()) + L"]  ";
    if (!currentPath_.empty()) s += FileNameOf(currentPath_);
    s += PageText();  // right after the name: a narrow window cuts the end of this line
    if (const FileXmp* fx = currentPath_.empty() ? nullptr : XmpOf(currentPath_); fx && fx->rating)
        s += L"  " + Stars(fx->rating);
    if (shown_ && shown_->path != CurrentSource()) s += L"   (loading…)";
    if (image_) {
        s += L"   " + std::to_wstring(image_->FullWidth()) + L"×" + std::to_wstring(image_->FullHeight()) + L"  " + TypeText(*image_);
        if (image_->tiles) {
            s += L"   (read in tiles)";  // (how much of it is in memory: the info panel's details)
        } else if (image_->IsPreview()) {
            if (image_->scale > 1.01) {
                wchar_t pbuf[64];
                const double rounded = std::round(image_->scale);
                if (batch_ && !batch_->cancel) swprintf(pbuf, 64, L"   (preview 1/%.1f)", image_->scale);  // (a batch job's picture: no more of it is read)
                else if (std::fabs(image_->scale - rounded) < 0.05) swprintf(pbuf, 64, L"   (preview 1/%.0f, decoding full resolution…)", rounded);
                else swprintf(pbuf, 64, L"   (preview 1/%.1f, decoding full resolution…)", image_->scale);
                s += pbuf;
            } else if (!batch_ || batch_->cancel) {
                s += L"   (embedded preview, decoding RAW…)";
            }
        }
        s += AnimText();
        if (view_.orientation != 1) s += L"   " + std::wstring(OrientationShort(view_.orientation));
        if (ColorMapped()) s += L"   " + std::wstring(ColorMapLabel(ColorMap(view_.colorMap)));
        if (view_.relief && GrayView()) s += L"   Relief " + ReliefText();
        s += L"   " + W(image_->format);
        if (image_->color.Managed()) {
            s += L"   " + W(ColorShortName(image_->color));
            if (!view_.colorManage) s += L", raw signal";
            else if (renderer_.Output().hdr) s += L", HDR display";
            else s += image_->color.IsHdr() ? L", tone-mapped" : renderer_.Output().wide ? L" → display" : L" → sRGB";
        }
        if (!image_->decoder.empty()) {
            wchar_t buf[96];
            swprintf(buf, 96, L"   %hs %.0f ms", image_->decoder.c_str(), image_->decodeMs + image_->inflateMs);
            s += buf;
        }
    }
    return s;
}

// The channel shown, the status bar's first item: the colour view (of an RGB image; a gray one has none), one
// channel alone, or a Bayer mosaic as its sites (Ctrl+5 in colour, Ctrl+6 in grey).
bool App::CfaShown() const
{
    return image_ && view_.cfa && view_.channelMode == 0 && image_->BayerSites() && view_.zoom >= 0.999;
}

ShownChannel App::StatusChannel() const
{
    if (!image_) return ShownChannel::None;
    // Ctrl+5 / Ctrl+6 at any zoom: the mode is on (below 100% the picture and the readout are the colour view's).
    if (view_.channelMode == 0 && view_.cfa && image_->BayerSites()) return view_.cfa == 2 ? ShownChannel::Sites : ShownChannel::Cfa;
    const int first = int(image_->IsCmyk() ? ShownChannel::C : ShownChannel::R);
    if (view_.channelMode != 0) return ShownChannel(first + int(std::min(view_.channelMode, 4u)) - 1);
    return image_->IsCmyk() ? ShownChannel::Cmyk : image_->srcChannels >= 3 ? ShownChannel::Colour : ShownChannel::None;
}

std::wstring App::StatusRight() const
{
    std::wstring s;
    int ix, iy;
    valueAwaited_ = false;
    // A map: the longitude and latitude under the pointer, whatever pointer-value says (with it on, its map coordinates
    // too), to the digit of about a pixel's size.
    if (image_ && image_->geo && image_->geo->Located() && !Decoding() && mouse_.x >= 0) {
        double px, py;
        WindowToImage(mouse_.x + 0.5, mouse_.y + 0.5, px, py);
        if (px >= 0 && py >= 0 && px < double(image_->FullWidth()) && py < double(image_->FullHeight()))
            if (const std::wstring place = FormatPlace(*image_->geo, px, py, settings_.pointerValue); !place.empty()) s += place + L"   ";
    }
    // The point and value under the pointer: only with pointer-value on (Deneb.ini, deneb_config's View page).
    if (settings_.pointerValue && image_ && ScreenToImage(mouse_.x, mouse_.y, ix, iy)) {
        s += L"(" + std::to_wstring(ix) + L", " + std::to_wstring(iy) + L")  ";
        // Of a picture too large for the memory: from the file's tile there, asked for when it is not at hand.
        ImagePtr tile;
        bool lost = false;
        if (image_->tiles && gpu_ && gpu_->fetch) {
            const uint32_t side = gpu_->fetch->TileSize();
            const TileFetcher::Key key{0, uint32_t(ix) / side, uint32_t(iy) / side};
            tile = gpu_->fetch->Get(key, &lost);
            if (!tile && !lost) {
                gpu_->fetch->Probe(&key);
                valueAwaited_ = true;
            }
            ix %= int(side);
            iy %= int(side);
        }
        const Image& img = tile ? *tile : *image_;
        const uint32_t phase = uint32_t((iy & 1) << 1 | (ix & 1));
        if (image_->tiles && !tile) {
            s += valueAwaited_ ? L"\u2026" : L"-";
        } else if (CfaShown() && img.IsRawBayer()) {
            // A camera RAW shown as its sites (Ctrl+5): that site's own value, as the demosaic gets it (black
            // subtracted, white balanced, 0..65535: the cell digits' number), then the sensor's value in the file.
            // Ctrl+6: before the white balance (raw.hlsl RawUnbalanced, the same float steps).
            const uint16_t sensor = reinterpret_cast<const uint16_t*>(img.Row(uint32_t(iy)))[ix];
            float v = RawNormalize(sensor, img.raw->black[phase], img.raw->scale[phase]);
            if (view_.cfa == 2) v = std::floor(v * img.raw->Unbalance(phase));
            s += std::wstring(1, L"RGB"[img.raw->ColorOf(phase)]) + L" site " + std::to_wstring(int(v)) + L"  (raw " +
                 std::to_wstring(sensor) + L")";
        } else if (CfaShown()) {
            // A debayered frame (FITS BAYERPAT) shown as its sites: the site's own value, its colour's channel there.
            const char f = img.cfa[phase];
            s += std::wstring(1, wchar_t(f)) + L" site " + FormatSample(img, img.Sample(uint32_t(ix), uint32_t(iy), f == 'R' ? 0 : f == 'G' ? 1 : 2));
        } else if (img.srcChannels <= 2) {
            const double v = img.Sample(uint32_t(ix), uint32_t(iy), 0);
            s += FormatSample(img, v);
            // a map's band in its unit (GDAL's scale and offset: "= 293.15 K")
            if (image_->geo) {
                const uint32_t band = image_->BandOf(0);  // (a band picked: its own unit)
                if (const std::wstring u = band == UINT32_MAX ? std::wstring() : FormatBandValue(*image_->geo, band, v); !u.empty())
                    s += L" = " + u;
            }
            if (const BandOp op = BandOpOf(image_->bandPick); op == BandOp::Db) s += L" dB";
            else if (op == BandOp::Phase) {
                wchar_t t[32];
                swprintf(t, 32, L" rad = %.1f\u00B0", v * 57.29577951);
                s += t;
            }
            if (img.srcChannels == 2) s += L"  A " + FormatSample(img, img.Sample(uint32_t(ix), uint32_t(iy), 1));
        } else if (img.IsCmyk()) {  // each ink in percent (the file's own number after it at 16 bits)
            for (uint32_t c = 0; c < 4; ++c) {
                const double v = img.Sample(uint32_t(ix), uint32_t(iy), c);
                wchar_t buf[48];
                swprintf(buf, 48, img.type == PixelType::U8 ? L"%ls%lc %.0f%%" : L"%ls%lc %.1f%%", c ? L"  " : L"", L"CMYK"[c], CmykPercent(img, v));
                s += buf;
            }
        } else {
            s += L"R " + FormatSample(img, img.Sample(uint32_t(ix), uint32_t(iy), 0)) + L"  G " + FormatSample(img, img.Sample(uint32_t(ix), uint32_t(iy), 1)) +
                 L"  B " + FormatSample(img, img.Sample(uint32_t(ix), uint32_t(iy), 2));
            if (img.srcChannels == 4) s += L"  A " + FormatSample(img, img.Sample(uint32_t(ix), uint32_t(iy), 3));
        }
        // A Bayer frame: the colour of the filter at that site (debayered, its sample is that channel's value).
        if (img.cfa.size() == 4 && !CfaShown()) s += std::wstring(L" (") + wchar_t(img.cfa[phase]) + L" site)";
        s += L"   ";
    }
    s += AdjustSummary();
    if (hasRoi_) s += L"ROI " + std::to_wstring(roiX1_ - roiX0_) + L"\u00D7" + std::to_wstring(roiY1_ - roiY0_) + L"   ";
    // The stretch is a badge (StatusTags); a float image as it opens is shown over its range, written here (not an HDR
    // one drawn through its colour transform: its samples are light, not a window of them).
    if (!lockApplied_ && ShownStretch() == Stretching::Full && image_ && image_->type == PixelType::F32 && !image_->UsesFileWindow() &&
        !(image_->color.Managed() && view_.colorManage)) {
        wchar_t buf[64];
        swprintf(buf, 64, L"[%.4g..%.4g] ", std::min(view_.lo[0], view_.hi[0]), std::max(view_.lo[0], view_.hi[0]));
        s += buf;
    }
    if (lock_.on && !lockApplied_ && image_ && StretchView()) s += lock_.byHand ? L"[manual: another kind of image] " : L"[lock: another kind of image] ";
    wchar_t z[32];
    swprintf(z, 32, view_.zoom >= 1 ? L"%.0f%%" : L"%.1f%%", view_.zoom * 100);
    s += z;
    if (const auto parts = const_cast<App*>(this)->UpscaledNow(); parts[kUpscaleFast] || parts[kUpscaleDetailed]) {
        PixelRect r;
        s += UpscaleRect(r) && UpscaledThere(r, kUpscaleDetailed) ? L"  upscaled (Detailed)" : L"  upscaled (Fast)";
    }
    return s;
}

// The display stretch of the image on screen, which only the screen has (the adjustments are the file's): none when
// it is shown at its full bit depth, as stored (a float image over its range); a DICOM file's own window (Window);
// the auto stretch (A), the STF (Stretch) or min..max (Min..max); one set on the colour bar's ends (Manual) or held by
// Lock stretch (Ctrl+Shift+A); drawn inverted (DICOM MONOCHROME1, INVERSE).
std::vector<std::wstring> App::StatusTags() const
{
    std::vector<std::wstring> t;
    if (!image_) return t;
    const Stretching shown = ShownStretch();
    if (lockApplied_) {
        if (lock_.stf) t.push_back(L"Stretch");
        t.push_back(lock_.byHand ? L"Manual" : L"Lock");
    } else if (shown == Stretching::Stf && !stretchFlat_) {
        t.push_back(L"Stretch");
    } else if (shown == Stretching::MinMax) {
        t.push_back(L"Min..max");
    } else if (image_->UsesFileWindow()) {
        t.push_back(L"Window");
    }
    if (view_.lo[0] > view_.hi[0]) t.push_back(L"Inverted");  // (as drawn: the lock's window may be either way)
    return t;
}

// A RAW's details (RawDetails) less the camera and exposure they start with, for the info panel when its EXIF has
// them: "Fujifilm X-T5, ISO 125, f/4, 1/160 s, 18 mm, lens corrected (camera)" -> "lens corrected (camera)".
static std::wstring RawNotes(const std::wstring& details)
{
    std::vector<std::wstring> parts(1);
    int depth = 0;
    for (size_t i = 0; i < details.size(); ++i) {  // split at ", " outside brackets
        const wchar_t c = details[i];
        if (c == L'(') ++depth;
        else if (c == L')') depth = std::max(0, depth - 1);
        if (depth == 0 && c == L',' && i + 1 < details.size() && details[i + 1] == L' ') {
            parts.emplace_back();
            ++i;
            continue;
        }
        parts.back() += c;
    }
    const auto shot = [](const std::wstring& p) {  // "ISO 125", "f/4", "1/160 s", "2.5 s", "18 mm"
        const auto ends = [&](const wchar_t* tail) {
            const size_t n = wcslen(tail);
            return p.size() > n && p.compare(p.size() - n, n, tail) == 0 && iswdigit(p[p.size() - n - 1]);
        };
        return p.rfind(L"ISO ", 0) == 0 || p.rfind(L"f/", 0) == 0 || ends(L" s") || ends(L" mm");
    };
    const size_t first = parts.size() >= 2 && !shot(parts[0]) && shot(parts[1]) ? 1 : 0;  // the camera, then its exposure
    std::wstring out;
    for (size_t i = first; i < parts.size(); ++i)
        if (!shot(parts[i])) out += (out.empty() ? L"" : L", ") + parts[i];
    return out;
}

// The info panel's lines fitted to columns cells of its fixed-width font (CJK and Hangul take two): a longer one goes
// on under its value's column (an icon line's: under its text, bold when it is), broken at a space or after a path's
// backslash (within a word longer than the room: anywhere), in at most four lines, the last ending in "..." when more
// is left.
static std::wstring WrapPanelText(const std::wstring& text, int columns)
{
    constexpr size_t kLabel = 10;  // where values start, after their label
    constexpr size_t kMaxRows = 4;
    const auto cells = [](wchar_t c) {
        if (c >= 0xDC00 && c <= 0xDFFF) return 0;  // a pair's second half: counted with the first
        const bool wide = (c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) ||
                          (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFF60) ||
                          (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0xD800 && c <= 0xDBFF);
        return wide ? 2 : 1;
    };
    const auto width = [&](const std::wstring& s) {
        int w = 0;
        for (wchar_t c : s) w += cells(c);
        return w;
    };
    const int room = std::max(columns, int(kLabel) + 20);
    std::wstring out;
    for (size_t at = 0; at <= text.size();) {
        const size_t end = std::min(text.find(L'\n', at), text.size());
        const std::wstring line = text.substr(at, end - at);
        // An icon line's text starts after the icon's two cells and a space (Hud::kPanelIcon), a value after its label.
        const bool icon = !line.empty() && line[0] == Hud::kPanelIcon;
        const size_t indent = icon ? 3 : kLabel;
        std::wstring lead(indent, L' ');
        if (icon && line.size() > 2 && line[2] == Hud::kPanelBold) lead[2] = Hud::kPanelBold;  // bold on the next lines too
        if (line.size() <= indent || width(line) <= room) {
            out += line;
        } else {
            std::vector<std::wstring> rows;
            size_t pos = 0;
            while (pos < line.size() && rows.size() < kMaxRows) {
                const int avail = rows.empty() ? room : room - int(indent);
                size_t take = pos, brk = std::wstring::npos;  // where to break: at a space, or after a backslash
                for (int used = 0; take < line.size() && used + cells(line[take]) <= avail; ++take) {
                    if (!rows.empty() || take >= indent) {  // not in the label's padding
                        if (line[take] == L' ') brk = take;
                        else if (line[take] == L'\\' || line[take] == L'/') brk = take + 1;
                    }
                    used += cells(line[take]);
                }
                size_t cut = take;
                if (take < line.size() && line[take] != L' ' && brk != std::wstring::npos && brk > pos) cut = brk;
                if (cut < line.size() && cut > pos && line[cut - 1] >= 0xD800 && line[cut - 1] <= 0xDBFF) --cut;  // a pair stays whole
                if (cut == pos) cut = take > pos ? take : pos + 1;
                std::wstring row = line.substr(pos, cut - pos);
                while (!row.empty() && row.back() == L' ') row.pop_back();
                rows.push_back(rows.empty() ? row : lead + row);
                pos = cut;
                while (pos < line.size() && line[pos] == L' ') ++pos;
            }
            if (pos < line.size()) {  // more than the rows hold: the last one ends in an ellipsis
                std::wstring& last = rows.back();
                while (last.size() > indent && width(last) + 1 > room) last.pop_back();
                while (!last.empty() && last.back() == L' ') last.pop_back();
                last += L'…';
            }
            for (size_t i = 0; i < rows.size(); ++i) out += (i ? L"\n" : L"") + rows[i];
        }
        if (end < text.size()) out += L'\n';
        at = end + 1;
    }
    return out;
}

std::wstring App::InfoText(std::vector<std::wstring>* links, int columns) const
{
    // Sections, each after a rule with its icon: the image; its EXIF in groups (the camera, the image, the place) when
    // it has the tags shown, or a FITS or DICOM header's lines; its XMP; and with debug_info=1 in Deneb.ini how Deneb
    // handled it (colour, bytes, range, timing, GPU, display window, cache, startup). links: the web address of each
    // link in the text (Hud::kPanelLink), in order. columns: the lines fitted to that many (WrapPanelText); 0: as they are.
    std::wstring s, debug;
    wchar_t buf[512];
    // The folder, then the name in bold (the panel's title), an icon before each; the size and format below them
    // with no label, in their text's column.
    const std::wstring under{Hud::kPanelIcon, Hud::kIconNone, L' '};
    if (!currentPath_.empty()) {
        std::wstring folder = DirectoryOf(currentPath_);
        if (folder.size() == 2 && folder[1] == L':') folder += L'\\';  // a drive's root keeps its backslash
        s += std::wstring{Hud::kPanelIcon, Hud::kIconFolder, L' '} + folder + L"\n";
        s += std::wstring{Hud::kPanelIcon, Hud::kIconFile, Hud::kPanelBold} + FileNameOf(currentPath_) + L"\n";
        if (IsComicName(currentPath_))  // the picture in the archive
            if (const std::wstring name = ComicPageName(currentPath_, ShownPage()); !name.empty()) s += under + name + L"\n";
    }
    // The GPU in one line: the adapter, and what the image on screen keeps in video memory.
    const auto megabytes = [](double bytes) {
        wchar_t mb[32];
        swprintf(mb, 32, bytes < 10 * 1048576.0 ? L"%.1f MB" : L"%.0f MB", bytes / 1048576.0);
        return std::wstring(mb);
    };
    std::wstring gpuLine = L"GPU       " + W(renderer_.AdapterName());
    if (image_) {
        const Image& img = *image_;
        // The image's own part: its size, type and format (lossless, animated, a page, ...) on a line; its colours and
        // light have a section of their own (below). How Deneb decoded and shows it goes to the debug part: the decoder, a RAW's development (its colour
        // matched, its lens corrected), the mosaic, the colour profiles and conversion.
        std::wstring details = W(img.details), develop;
        if (img.format.rfind("RAW", 0) == 0) {
            if (exifReady_ && std::any_of(exifLines_.begin(), exifLines_.end(),
                                          [](const ExifLine& l) { return l.group == ExifLine::Group::Camera; }))
                details = RawNotes(details);  // the camera and exposure are in the EXIF below
            develop.swap(details);
        }
        // Of the format's details, what a viewer asks about: lossless or not, animated, which page (an OpenEXR file's
        // layer or channel), CMYK, cut short. All of them (a FITS file's BITPIX, a JPH's levels, a TIFF's compression,
        // ...) and a DICOM file's transfer syntax are on the debug part's Format line.
        const auto asked = [](const std::wstring& d) {
            for (const wchar_t* p : {L"lossless", L"lossy", L"near-lossless", L"mixed", L"animated", L"page ", L"plane ",
                                     L"layer ", L"channel ", L"CMYK (", L"truncated"})
                if (d.rfind(p, 0) == 0) return true;
            return d.size() > 7 && d.compare(d.size() - 7, 7, L" frames") == 0;
        };
        std::wstring shown;
        for (size_t at = 0; at < details.size();) {
            size_t end = details.find(L", ", at);
            if (end == std::wstring::npos) end = details.size();
            const std::wstring d = details.substr(at, end - at);
            if (asked(d)) shown += (shown.empty() ? L"" : L", ") + d;
            at = end + 2;
        }
        const std::wstring format = img.format.rfind("DICOM (", 0) == 0 ? L"DICOM" : W(img.format);
        swprintf(buf, 512, L"%u × %u · %s · ", img.FullWidth(), img.FullHeight(), TypeText(img).c_str());
        s += under + buf + format + (shown.empty() ? L"" : L" · " + shown) + L"\n";
        if (shown != details || format != W(img.format))
            debug += L"Format    " + W(img.format) + (details.empty() ? L"" : L"  -  " + details) + L"\n";
        // A FITS frame's mosaic is the file's own: its pattern and whence, debayered or not, or that it looks like one.
        if (!img.bayerInfo.empty()) s += L"Bayer     " + W(img.bayerInfo) + L"\n";
        // The decoder (CPU and GPU give the same pixels), and why the CPU took a file the GPU decodes (Route, below).
        debug += L"Decoder   " + W(img.decoder) + L"\n";
        if (!img.decoderWhy.empty()) debug += L"Route     the CPU, not the GPU: " + W(img.decoderWhy) + L"\n";
        if (!develop.empty()) debug += L"Develop   " + develop + L"\n";
        if (img.raw) {  // the mosaic is demosaiced as it is drawn; levels of its colours (two phases each, averaged)
            const RawBayer& b = *img.raw;
            double black[3] = {}, gain[3] = {};
            for (uint32_t p = 0; p < 4; ++p) {
                const int c = b.ColorOf(p);
                black[c] += b.black[p] * 0.5;
                gain[c] += b.scale[p] * 0.5;
            }
            swprintf(buf, 512, L"Raw       Bayer %hs, demosaiced on the GPU   black R %.4g G %.4g B %.4g   gain R %.4g G %.4g B %.4g\n",
                b.PatternName(), black[0], black[1], black[2], gain[0], gain[1], gain[2]);
            debug += buf;
        }
        debug += ColorText();
        debug += L"Encoding  " + W(ColorDescription(img.color)) + L"\n";  // the image's colour signal (after Colour)
        if (img.color.Managed()) {
            const OutputInfo& out = renderer_.Output();
            const ColorTransform ct = MakeColorTransform(img, out);
            if (!view_.colorManage)
                swprintf(buf, 512, L"Tone map  off: the auto stretch shows the raw signal (L: colour-managed view)\n");
            else if (ct.toneMap == ToneCurve::Eetf)
                swprintf(buf, 512, L"Tone map  content peak %.0f cd/m² -> %.0f cd/m² display peak (BT.2390 EETF on maxRGB)\n", ct.srcPeak,
                    ct.dstPeak);
            else if (ct.toneMap == ToneCurve::Sdr)
                swprintf(buf, 512, L"Tone map  content peak %.0f cd/m² (99.94 %% of the pixels) -> SDR white (SKIV's curve on luminance)\n",
                    ct.srcPeak);
            else
                swprintf(buf, 512, L"Tone map  none: content peak %.0f cd/m² fits %.0f cd/m²\n", ct.srcPeak, ct.dstPeak);
            debug += buf;
            if (out.hdr) {
                swprintf(buf, 512, L"Output    HDR scRGB (FP16), display peak %.0f cd/m², SDR white %.0f cd/m²\n", out.peakNits, out.sdrWhiteNits);
                debug += buf;
            }
        }
        // A file with no EXIF shown has no section for it: that it has none, or none of the tags shown, is for the
        // debug part. A FITS file's are its header's observation cards (DescribeFits).
        if (exifReady_ && exifLines_.empty()) {
            if (img.format.rfind("FITS", 0) == 0) debug += L"Header    no observation cards (object, exposure, camera, ...)\n";
            else debug += exifFound_ ? L"EXIF      no camera, exposure or date tags\n" : L"EXIF      none\n";
        }
        swprintf(buf, 512, L"Bytes     file %.2f MB   pixels %.1f MB   (%u stored ch)\n", img.fileBytes / 1048576.0,
                 img.TotalBytes() / 1048576.0, img.channels);
        debug += buf;
        if (gpu_ && gpu_->streamed)
            gpuLine += L"   " + megabytes(double(gpu_->pinnedBytes + gpu_->residentBytes.load(std::memory_order_relaxed))) +
                       L" in tiles (budget " + megabytes(double(renderer_.StreamBudget())) + L")";
        else if (gpu_)
            gpuLine += L"   " + megabytes(double(gpu_->bytes + gpu_->mipBytes.load(std::memory_order_relaxed)));
        if (img.animated) {
            const ImagePtr still = loader_.ImageOf(shown_);
            const uint32_t count = player_.Active() && player_.FrameCount() ? player_.FrameCount() : still ? still->frameCount : 0;
            const uint32_t loops = player_.Active() ? player_.Loops() : 0;
            std::wstring frames = count ? std::to_wstring(count) : L"?";
            swprintf(buf, 512, L"Animation frame %u/%s   %.0f ms   file loops: %s   %s\n", animIndex_ + 1, frames.c_str(), animDelay_,
                loops ? std::to_wstring(loops).c_str() : L"forever", !player_.Active() ? L"stopped" : animPaused_ ? L"paused" : L"playing");
            debug += buf;  // the frame is on the status bar's strip
            if (player_.Active() && !player_.Error().empty()) s += L"Animation cannot play: " + W(player_.Error()) + L"\n";
        }
        if (img.statsValid) {
            if (img.srcChannels <= 2) swprintf(buf, 512, L"Values    %.6g .. %.6g\n", img.minV[0], img.maxV[0]);
            else swprintf(buf, 512, L"Values    R %.6g..%.6g  G %.6g..%.6g  B %.6g..%.6g\n", img.minV[0], img.maxV[0], img.minV[1], img.maxV[1], img.minV[2], img.maxV[2]);
            debug += buf;
        }
        swprintf(buf, 512, L"Timing    read %.1f  gunzip %.1f  decode %.1f  upload %.1f ms\n", img.readMs, img.inflateMs, img.decodeMs, img.uploadMs);
        debug += buf;
        const AdjustSet original = ColourStateNow() == ColourState::Original ? AdjustSet{} : OriginalSet();
        if (const FileAdjust* fa = AdjustOf(ShownPath()); fa && !fa->set.Empty()) {
            const AdjustSet& set = fa->set;
            const bool cmyk = img.IsCmyk();
            s += L"Adjust    " + (set.base.IsIdentity() ? std::wstring(L"image unchanged") : L"image " + AdjustText(set.base, cmyk)) +
                 L"   (B + mouse, Ctrl+Z undo, Ctrl+R clear)\n";
            if (set.HasCurve()) {
                static const wchar_t* const kName[2][kCurveCount] = {{L"master", L"R", L"G", L"B", L"K"}, {L"master", L"C", L"M", L"Y", L"K"}};
                std::wstring line = L"          " + CurveText(set.curves, cmyk) + L"  ";
                for (uint32_t c = 0; c < kCurveCount; ++c)
                    if (!set.curves[c].Empty()) line += L"  " + std::wstring(kName[cmyk][c]) + L" " + std::to_wstring(set.curves[c].points.size()) + L" points";
                s += line + L"   (C + drag)\n";
            }
            for (size_t i = 0; i < set.rois.size(); ++i) {
                const int x0 = int(std::floor(set.rois[i].x0 * SourceWidth() + 0.5)), y0 = int(std::floor(set.rois[i].y0 * SourceHeight() + 0.5));
                const int x1 = int(std::floor(set.rois[i].x1 * SourceWidth() + 0.5)), y1 = int(std::floor(set.rois[i].y1 * SourceHeight() + 0.5));
                swprintf(buf, 512, L"          ROI %zu  (%d, %d) %d\u00D7%d   %s\n", i + 1, x0, y0, x1 - x0, y1 - y0, RoiAdjustText(set.rois[i], cmyk).c_str());
                s += buf;
            }
        }
        if (!original.Empty()) {  // another than the one on the image, to go back to
            const std::wstring key = KeyOf(IDM_COLOUR_STATE);
            s += L"Original  " + ColourSummary(original) + (key.empty() ? std::wstring() : L"   (" + key + L" switches)") + L"\n";
        }
    }
    // The photo in groups, a section each: the camera and how it shot, the image (when, what wrote it, whose), the
    // place (a click on it opens the map); or a FITS or DICOM header's lines (App::RequestExif).
    const auto line = [](const std::wstring& label, const std::wstring& value, bool link = false) {
        std::wstring pad(label.size() < 10 ? 10 - label.size() : 1, L' ');
        if (link) pad.back() = Hud::kPanelLink;  // in the place of a space: the columns stay
        return label + pad + value + L"\n";
    };
    struct Section {
        wchar_t icon;
        std::wstring text;
    };
    std::vector<Section> sections;
    // Its colours and light: SDR or HDR, the colour space, and of an HDR picture how bright it is, measured and as its file
    // has it, with a graph (App::RequestLight; an ellipsis until that is done). FITS, DICOM and other measured data have none.
    if (image_) {
        std::wstring text;
        for (const LightRow& r : LightRows(*image_, imageProfile_, lightReady_ ? &light_ : nullptr)) text += line(r.label, r.value);
        if (lightReady_ ? lightGraph_ : IsHdrKind(LightKindOf(*image_))) ((text += Hud::kPanelGraph) += std::wstring(Hud::kGraphLines, L'\n'));
        if (!text.empty()) sections.push_back({Hud::kRuleLight, std::move(text)});
    }
    // A caption the XMP has as well (Photoshop writes both; EXIF's is cut at 160 characters) is shown once: the XMP's.
    std::wstring xmpCaption;
    if (image_ && !currentPath_.empty())
        if (const FileXmp* fx = XmpOf(ShownFile()))
            for (const XmpLine& l : fx->lines)
                if (l.label == L"Caption") xmpCaption = l.value;
    const auto sameCaption = [&](const ExifLine& l) {
        if (l.label != L"Caption" || xmpCaption.empty()) return false;
        std::wstring v = l.value;
        if (!v.empty() && v.back() == L'…') v.pop_back();
        return !v.empty() && xmpCaption.compare(0, v.size(), v) == 0;
    };
    // A map's place on the earth (Image::geo): its own section after the photo's place, there before the EXIF is read
    if (image_ && image_->geo != geoLinesOf_) {
        geoLinesOf_ = image_->geo;
        geoLines_ = geoLinesOf_ ? DescribeGeo(*geoLinesOf_) : std::vector<ExifLine>();
    }
    if (image_ && (exifReady_ || !geoLines_.empty())) {
        using G = ExifLine::Group;
        static const struct {
            G group;
            wchar_t icon;
        } kGroups[] = {{G::Camera, Hud::kRuleCamera}, {G::Image, Hud::kRuleImage}, {G::Place, Hud::kRulePlace},
                       {G::Map, Hud::kRuleMap}, {G::Observation, Hud::kRuleObservation}, {G::Medical, Hud::kRuleMedical}};
        for (const auto& g : kGroups) {
            if (g.group != G::Map && !exifReady_) continue;
            std::wstring text;
            for (const ExifLine& l : g.group == G::Map ? geoLines_ : exifLines_) {
                if (l.group != g.group || sameCaption(l)) continue;
                text += line(l.label, l.value, links && !l.link.empty());
                if (links && !l.link.empty()) links->push_back(l.link);
            }
            if (!text.empty()) sections.push_back({g.icon, std::move(text)});
        }
    }
    // Its XMP: the rating first (its stars take a click), then what other programs put there, the point tags and the
    // adjustment kept in it.
    std::wstring xmp;
    const std::wstring af = FocusListed() ? L"AF" : L"";  // (with the tags, as in their list)
    if (image_ && !currentPath_.empty()) {
        const FileXmp* fx = XmpOf(ShownFile());
        if (!fx && !af.empty()) xmp += line(L"Tags", af);
        if (fx) {
            xmp += line(L"Rating", Stars(fx->rating));
            for (const XmpLine& l : fx->lines) {
                const bool colour = l.label == L"Label" && (l.value == L"Red" || l.value == L"Yellow" || l.value == L"Green" ||
                                                             l.value == L"Blue" || l.value == L"Purple");
                xmp += line(l.label, colour ? L"\u25CF " + l.value : l.value);  // the dot in the label's colour
            }
            if (fx->tags.empty() && !af.empty()) xmp += line(L"Tags", af);
            if (!fx->tags.empty()) {
                std::wstring names;  // the first labels, "..." for the others (D lists them all)
                for (const XmpTag& t : fx->tags) {
                    if (t.label.empty()) continue;
                    if (names.size() >= 60) {
                        names += L", \u2026";
                        break;
                    }
                    names += (names.empty() ? L"" : L", ") + t.label;
                }
                const size_t rects = size_t(std::count_if(fx->tags.begin(), fx->tags.end(), [](const XmpTag& t) { return t.IsArea(); }));
                const size_t points = fx->tags.size() - rects;
                std::wstring count = points ? std::to_wstring(points) + (points == 1 ? L" point" : L" points") : std::wstring();
                if (rects) count += (points ? L", " : L"") + std::to_wstring(rects) + (rects == 1 ? L" rectangle" : L" rectangles");
                xmp += line(L"Tags", (af.empty() ? af : af + L" + ") + count +
                                         (names.empty() ? L"" : L"  (" + names + L")"));
            }
            if (!fx->kept.Empty()) {
                const bool cmyk = image_ && image_->IsCmyk();
                std::wstring what = fx->kept.base.IsIdentity() ? std::wstring() : AdjustText(fx->kept.base, cmyk);
                if (fx->kept.HasCurve()) what += (what.empty() ? L"" : L"  ") + CurveText(fx->kept.curves, cmyk);
                xmp += line(L"Kept", what + L"   (in XMP, the pixels unchanged)");
            }
            if (fx->sidecar && !fx->sidecarName.empty()) xmp += line(L"Sidecar", fx->sidecarName);
        }
    }
    if (settings_.debugInfo) {
        debug += gpuLine + L"\n";
        if (!currentPath_.empty() && IsGpuDecodeName(ShownFile())) {  // the GPU decoder: of a JPEG 2000 or JPEG file
            const bool j2k = IsJpeg2000Name(ShownFile());
            const std::wstring gpu = j2k ? L"J2K GPU   " : L"JPEG GPU  ", load = j2k ? L"J2K load  " : L"JPEG load ";
            if (!settings_.gpuDecode) {
                debug += gpu + L"off (Settings > GPU codec)\n";
            } else {
                debug += gpu + W(j2k ? nvj2k::StatusText() : nvjpg::StatusText()) + L"\n";
                if (!j2k) debug += L"JPEG iGPU " + (settings_.igpu ? W(igpu::StatusText()) : std::wstring(L"off (Settings > Integrated GPU)")) + L"\n";
                else debug += L"J2K iGPU  " + (settings_.igpu ? W(j2kgpu::StatusText()) : std::wstring(L"off (Settings > Integrated GPU)")) + L"\n";
                if (const std::string l = gpuload::StatusText(); !l.empty()) debug += load + W(l) + L"\n";
            }
        } else if (!currentPath_.empty() && IsJxlName(ShownFile())) {  // JPEG XL's last steps on the integrated GPU
            debug += L"JXL iGPU  " + (!settings_.gpuDecode ? std::wstring(L"off (Settings > GPU codec)")
                                      : !settings_.igpu    ? std::wstring(L"off (Settings > Integrated GPU)")
                                                           : W(jxlgpu::StatusText())) + L"\n";
        } else if (!currentPath_.empty() && IsAvifName(ShownFile())) {  // AVIF's AV1 on the integrated GPU
            debug += L"AVIF iGPU " + (!settings_.gpuDecode ? std::wstring(L"off (Settings > GPU codec)")
                                      : !settings_.igpu    ? std::wstring(L"off (Settings > Integrated GPU)")
                                                           : W(avifgpu::StatusText())) + L"\n";
        } else if (!currentPath_.empty() && IsHeifName(ShownFile())) {  // HEIC's HEVC on the integrated GPU
            debug += L"HEIC iGPU " + (!settings_.gpuDecode ? std::wstring(L"off (Settings > GPU codec)")
                                      : !settings_.igpu    ? std::wstring(L"off (Settings > Integrated GPU)")
                                                           : W(heifgpu::StatusText())) + L"\n";
        } else if (!currentPath_.empty() && IsExrName(ShownFile())) {  // OpenEXR's floats on the integrated GPU
            debug += L"EXR iGPU  " + (!settings_.gpuDecode ? std::wstring(L"off (Settings > GPU codec)")
                                      : !settings_.igpu    ? std::wstring(L"off (Settings > Integrated GPU)")
                                                           : W(exrgpu::StatusText())) + L"\n";
        }
        if (image_) {
            if (lockApplied_)
                swprintf(buf, 512, L"Stretch   window %.6g .. %.6g, midtones %.5g   locked (View > Colour map > Lock stretch)\n",
                    view_.lo[0], view_.hi[0], view_.mid[0]);
            else if (ShownStretch() == Stretching::Stf && !stretchFlat_)
                swprintf(buf, 512, L"Stretch   window %.6g .. %.6g, midtones %.5g   auto, STF (median %.6g, MADN %.4g, %.1f ms)\n",
                    view_.lo[0], view_.hi[0], view_.mid[0], stretchStats_.median[0], stretchStats_.madn[0], stretchStats_.ms);
            else
                swprintf(buf, 512, L"Stretch   window %.6g .. %.6g   %s\n", view_.lo[0], view_.hi[0], StretchText().c_str());
            debug += buf;
        }
        swprintf(buf, 512, L"Cache     %zu images, %.0f MB\n", const_cast<Loader&>(loader_).CachedCount(), const_cast<Loader&>(loader_).CachedBytes() / 1048576.0);
        debug += buf;
        swprintf(buf, 512, L"Startup   first frame %.0f ms after launch\n", firstPaintMs_);
        debug += buf;
    } else {
        debug.clear();
    }
    sections.push_back({Hud::kRuleTags, std::move(xmp)});
    sections.push_back({Hud::kRuleDebug, std::move(debug)});
    for (const Section& section : sections) {
        if (section.text.empty()) continue;
        ((s += Hud::kPanelRule) += section.icon) += L"\n";
        s += section.text;
    }
    if (!s.empty() && s.back() == L'\n') s.pop_back();
    return columns > 0 ? WrapPanelText(s, columns) : s;
}

// ---------------------------------------------------------------------------------------------- render
bool App::TakeShot()
{
    // Waits for the full-resolution image, applies the requested view once, captures, exits.
    if (!image_ || Decoding() || !shown_ || !shown_->done || shown_->path != CurrentSource()) return false;
    if (image_->gainMap && image_->gainMapHeadroom != GainMapHeadroom()) return false;  // (its decode for this display)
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
    // (what reads every pixel: once they are there)
    if (!applied && image_->tiles && (shot_.profile[0] >= 0 || (!shot_.saveAs.empty() && shot_.roi[0] < 0 && shot_.crop[2] <= 0)) && NeedWhole())
        return false;
    if (!applied) {
        if ((!shot_.saveAs.empty() || shot_.tool == L"c") && !gpu_) return false;  // baked / histogram on the GPU: wait for its copy
        applied = true;
        if (shot_.orient >= 1 && shot_.orient <= 8) SetOrientation(shot_.orient);
        if (shot_.colorMap >= 0 && uint32_t(shot_.colorMap) < kColorMapCount) view_.colorMap = uint32_t(shot_.colorMap);
        if (shot_.mapShape != 0) view_.mapShape[std::min(view_.colorMap, kColorMapCount - 1)] = std::clamp(shot_.mapShape, -1.0f, 1.0f);
        if (shot_.relief >= 0) {
            view_.relief = true;
            view_.reliefFactor = shot_.relief;
        }
        view_.channelMode = shot_.channel >= 5 ? 0 : shot_.channel;  // 5 / 6: Bayer sites (Ctrl+5 / Ctrl+6)
        view_.cfa = shot_.channel == 5 ? 1 : shot_.channel == 6 ? 2 : 0;
        // (for this run: a shot writes nothing to Deneb.ini)
        if (shot_.stretch >= 0) stretchOn_ = astroStretchOn_ = shot_.stretch != int(Stretching::Full);
        if (shot_.stretch > 0) settings_.stretchStf = shot_.stretch == int(Stretching::Stf);
        FitStretch();
        colorBar_ = shot_.colorBar;
        if (shot_.clipHighOn) SetClipMark(1, true, ClipMarkValue(shot_.clipHigh));
        if (shot_.clipLowOn) SetClipMark(0, true, ClipMarkValue(shot_.clipLow));
        showInfo_ = shot_.info;
        helpPage_ = std::clamp(shot_.help, 0, 3);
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
        if (std::any_of(std::begin(shot_.curves), std::end(shot_.curves), [](const std::wstring& c) { return !c.empty(); })) {
            FileAdjust& fa = adjusts_[AdjustKey(ShownPath())];
            for (uint32_t c = 0; c < kCurveCount; ++c)
                if (!shot_.curves[c].empty() && !ParseCurve(shot_.curves[c], fa.set.curves[c]))
                    Log("shot: cannot read curve %u \"%s\" (x,y;x,y;... in 0..1)", c, WideToUtf8(shot_.curves[c]).c_str());
        }
        if (shot_.hasAdjust || !shot_.roiAdjusts.empty()) {
            FileAdjust& fa = adjusts_[AdjustKey(ShownPath())];
            if (shot_.hasAdjust) {
                const Adjust& adj = shot_.adjust;
                if (shot_.roi[0] >= 0)  // --adjust, --light, --rgb, --hue with --roi: the adjustment of that region
                    fa.set.rois.push_back(region(roiX0_, roiY0_, roiX1_, roiY1_, adj));
                else fa.set.base = adj;
            }
            for (const std::wstring& spec : shot_.roiAdjusts) {
                RoiAdjust r;
                if (ParseRoiAdjust(spec, image_->FullWidth(), image_->FullHeight(), r)) {
                    const auto px = [&](float n, uint32_t size) { return int(n * size + 0.5f); };
                    fa.set.rois.push_back(region(px(r.x0, image_->FullWidth()), px(r.y0, image_->FullHeight()),
                                                px(r.x1, image_->FullWidth()), px(r.y1, image_->FullHeight()), r.adj));
                }
            }
        }
        if (!shot_.roiCurves.empty()) {
            FileAdjust& fa = adjusts_[AdjustKey(ShownPath())];
            for (const std::wstring& spec : shot_.roiCurves) {
                RoiAdjust r;
                uint32_t c = 0;
                if (!ParseRoiCurve(spec, image_->FullWidth(), image_->FullHeight(), r, c)) {
                    Log("shot: cannot read region curve \"%s\" (x0,y0,x1,y1:m|r|g|b|k:x,y;...)", WideToUtf8(spec).c_str());
                    continue;
                }
                const auto px = [&](float n, uint32_t size) { return int(n * size + 0.5f); };
                RoiAdjust g = region(px(r.x0, image_->FullWidth()), px(r.y0, image_->FullHeight()), px(r.x1, image_->FullWidth()), px(r.y1, image_->FullHeight()), Adjust{});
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
        if (!shot_.preset.empty()) {
            ColorPresetText text;
            std::wstring left;
            if (LoadColorPreset(shot_.preset, text)) PutColorPreset(ColorPresetOf(text), left);
            else Log("shot: cannot read the colour preset %s", WideToUtf8(shot_.preset).c_str());
            if (!left.empty()) Log("shot: of the preset, not here: %s", WideToUtf8(left).c_str());
        }
        // --tool / --tool-hover: that panel open (of the --roi selection when there is one), the cursor on that icon;
        // another word (--tool none): the bar alone.
        const auto tool = [](const std::wstring& t) {
            static const wchar_t kLetters[] = L"bhjclkndrm";  // the tools, then (--tool-hover) the turn's buttons
            wchar_t c = t.size() == 1 ? wchar_t(towlower(t[0])) : 0;
            if (c == L'u') c = L'j';  // J's other key
            if (c == L'x') c = L'h';  // H's
            const wchar_t* p = c ? wcschr(kLetters, c) : nullptr;
            return p && *p ? int(p - kLetters) : -1;
        };
        for (size_t at = 0; at <= shot_.tool.size();) {  // (N+B: a measure tool and an adjust panel)
            const size_t end = std::min(shot_.tool.find(L'+', at), shot_.tool.size());
            if (const int t = tool(shot_.tool.substr(at, end - at)); t >= 0 && t < kIconCount) (IsMeasure(Tool(t + 1)) ? measure_ : tool_) = Tool(t + 1);
            at = end + 1;
        }
        toolHot_ = tool(shot_.toolHover);
        if (!shot_.curveMask.empty()) {  // r g b, or a CMYK picture's c m y k
            curveMask_ = 0;
            static const wchar_t kRgb[] = L"rgb", kCmyk[] = L"cmyk";
            for (const wchar_t ch : shot_.curveMask) {
                const wchar_t* at = wcschr(kRgb, towlower(ch));
                if (at && *at) curveMask_ |= 1u << (at - kRgb);
                const wchar_t* ink = wcschr(kCmyk, towlower(ch));
                if (ink && *ink) curveMask_ |= 1u << (ink - kCmyk);
            }
            if (!curveMask_) curveMask_ = 15;
        }
        if (!shot_.panelHover.empty()) {
            const std::wstring& h = shot_.panelHover;
            panelHot_ = h == L"reset" ? 3 : h == L"auto" ? 4 : h == L"presets" ? 7 : h == L"none" ? 8 : h == L"original" ? 9 : h == L"current" ? 10 : h == L"r" || h == L"c" ? 0 : h == L"g" || h == L"m" ? 1
                        : h == L"b" || h == L"y" ? 2 : h == L"k" ? 5 : -1;
            levelsHot_ = h == L"black" ? kLvBlack : h == L"mid" ? kLvMid : h == L"white" ? kLvWhite : -1;  // H's handles
            if (h == L"ev") levelsEvUntil_ = 1e300;                                                     // ... the EV
            if (h == L"hint") levelsHintUntil_ = 1e300;                                                 // ... the arrows
            colorHot_ = h == L"hue" ? ColorPart::Hue : h == L"sat" ? ColorPart::Saturation : ColorPart::None;  // J's ring, its circle
        }
        if (shot_.profile[0] >= 0 && IsProfile(measure_)) {  // --profile C,H: the line L or K would put there
            ProfileLine& line = lines_[measure_ == Tool::ProfileV ? 1 : 0];
            line.set = true;
            line.center = shot_.profile[0];
            line.half = std::clamp(shot_.profile[1], 0, kMaxProfileHalf);
        }
        OutputSize size;  // --resize: as Save as makes it of the selection (or the image) as shown
        if (const ImagePtr sel = shot_.resize.empty() ? nullptr : SelectionImage()) {
            uint32_t w = sel->width, h = sel->height;
            if (OrientationSwaps(view_.orientation)) std::swap(w, h);
            const ResizeFit fit = shot_.resizeFit == L"stretch" ? ResizeFit::Stretch : shot_.resizeFit == L"inside" ? ResizeFit::Inside : ResizeFit::Crop;
            SizeResult r;
            std::wstring norm, why;
            if (ParseSize(shot_.resize, w, h, fit, r, norm, why))
                size = {r.width, r.height, r.cropX, r.cropY, r.cropW, r.cropH,
                        shot_.resizeWith == L"detailed" ? EnlargeWith::Detailed : shot_.resizeWith == L"fast" ? EnlargeWith::Fast : EnlargeWith::Filter};
            else Log("shot resize %s: %s", WideToUtf8(shot_.resize).c_str(), WideToUtf8(why).c_str());
        }
        SaveOptions opt;
        opt.adjustInXmp = shot_.saveXmp;
        opt.turnInTag = shot_.saveTag;
        if (!shot_.saveAs.empty() && shot_.saveShotAt >= 0) {
            StartSave(shot_.saveAs, 0, SelectionImage(), size, opt);
        } else if (!shot_.saveAs.empty()) {
            std::string err;
            std::wstring note;
            const bool ok = WriteOutput(shot_.saveAs, 0, SelectionImage(), err, note, size, opt);
            Log("shot save %s: %s%s", WideToUtf8(shot_.saveAs).c_str(), ok ? "saved" : err.c_str(), WideToUtf8(note).c_str());
        }
        if (shot_.zoom > 0) {
            const double cx = shot_.cx >= 0 ? shot_.cx : image_->FullWidth() * 0.5, cy = shot_.cy >= 0 ? shot_.cy : image_->FullHeight() * 0.5;
            view_.zoom = shot_.zoom;
            view_.originX = view_.originY = 0;
            double sx, sy;
            ImageToWindow(cx, cy, sx, sy);
            view_.originX = clientW_ * 0.5 - sx;
            view_.originY = clientH_ * 0.5 - sy;
            autoFit_ = false;
            ClampView();
        } else if (shot_.fitWidth) {
            FitToWidth();
        }
        mouse_ = POINT{clientW_ / 2, clientH_ / 2};
        if (shot_.mouse[0] >= 0) mouse_ = POINT{shot_.mouse[0], shot_.mouse[1]};  // --mouse: there instead
    }
    if (settings_.continuous && !shot_.continuous.empty()) {  // --continuous: once the frames beside it are there (15 s at most)
        static double since = 0;
        static int drawn = 0;  // frames drawn since there was a strip, in this view
        if (!since) since = NowMs();
        if (image_->animated && player_.Active() && !animPaused_) {
            animPaused_ = true;
            clock_.Cancel();
            animWaiting_ = false;
        }
        drawn = StripNow() != StripKind::None ? drawn + 1 : 0;
        if (NowMs() - since < (drawn ? 15000 : 4000) && (drawn < 3 || !StripReady())) {
            Invalidate();
            return false;
        }
    }
    if (shot_.pageRow) {  // --page-row: the row up, still, once the thumbnails shown are made (4 s at most)
        static double since = 0, asked = NowMs();
        if (!since) {
            if (image_->animated && !player_.Active() && NowMs() - asked < 3000) {  // its player first (the frames)
                InvalidateOverlay();
                return false;
            }
            since = NowMs();
            if (player_.Active()) {  // paused on the frame on screen
                animPaused_ = true;
                clock_.Cancel();
                animWaiting_ = false;
            }
            PageRowShow();
            pageRow_.appear = 1;
            pageRow_.view = RowCurrent();
            pageRow_.vel = 0;
        }
        if (NowMs() - since < 4000 && (!PageRowThumbsReady() || pageRow_.view != double(RowCurrent()))) {
            InvalidateOverlay();
            return false;
        }
    }
    return true;
}

// HDR images on an HDR monitor get an FP16 scRGB swap chain, and so do pictures in colours sRGB does not have on one whose
// colours Windows manages (HDR, Auto Colour Management); everything else (and every other monitor) stays on the BGRA8 one.
// The monitor is only queried while such an image is on screen, and again when its state has changed since (its
// peak follows the brightness on a laptop: a curve made for a higher peak clips, for a lower one stays dim).
void App::UpdateOutput()
{
    const bool hdrImage = image_ && image_->color.IsHdr() && view_.colorManage;
    DisplayColorHere();
    // (By its profile, not by what of it the picture uses: a folder of such photos does not switch back and forth.)
    const bool wideImage = WideImage();
    // An image with a gain map: the monitor is read as for HDR images, and the image decoded again as its HDR
    // rendition when the monitor is HDR (as its base again when it no longer is).
    const bool gainMap = image_ && image_->gainMap;
    if ((hdrImage || gainMap || wideImage) && (!displayQueried_ || !renderer_.DisplayCurrent())) {
        renderer_.QueryDisplay();
        displayQueried_ = true;
    }
    if (gainMap) {
        const float headroom = GainMapHeadroom();
        loader_.SetGainMapOutput(headroom, headroom > 0 ? renderer_.DisplaySdrWhiteNits() : 0.0f);
        const std::wstring source = CurrentSource();
        if (image_->gainMapHeadroom != headroom && !currentPath_.empty() && (gainMapAsked_ != source || gainMapAskedFor_ != headroom)) {
            gainMapAsked_ = source;  // (once: until it is back, image_ is still the other decode)
            gainMapAskedFor_ = headroom;
            Log("gain map: %ls decoded again for a headroom of %.2f stops", FileNameOf(source).c_str(), headroom);
            shown_.reset();
            loader_.Request({source});
        }
    }
    const DisplayColor* wide = wideImage && !(hdrImage && renderer_.DisplayIsHdr()) ? WideTarget() : nullptr;
    if (wide && !image_->color.Managed()) {  // (a conversion by lcms2's table gives no linear light to hand over)
        std::string err;
        const auto conv = ConversionFor(imageProfile_, *wide, err);
        if (!conv || !conv->matrix) wide = nullptr;
    }
    renderer_.SetOutput(hdrImage, wide ? wide->toScRgb : nullptr);
    UpdateColorConversion();
    renderer_.SetColorConversion(colorConv_);
    const OutputInfo& out = renderer_.Output();
    hud_.SetWhiteScale(out.ScRgb() ? out.sdrWhiteNits / kScRgbUnit : 0.0f);
}

bool App::WideImage()
{
    if (!image_ || !settings_.colorManagement || !displayColor_.windowsManages || image_->srcChannels <= 2 || image_->IsCmyk()) return false;
    if (image_->color.Managed()) return view_.colorManage;  // HDR, or BT.2020
    if (imageProfile_.IsSrgb()) return false;
    // A profile of tables has been cut to its target's colours by lcms2: that one stays with sRGB.
    std::string err;
    const auto conv = ConversionFor(imageProfile_, displayColor_, err);
    return conv && conv->matrix && conv->most.On();
}

const DisplayColor* App::WideTarget()
{
    WideFrom from{};
    std::memcpy(from.primaries, renderer_.DisplayPrimaries(), sizeof(from.primaries));
    from.colors = settings_.monitorColors;
    if (!wideFrom_ || std::memcmp(&*wideFrom_, &from, sizeof(from)) != 0) {
        const double t0 = NowMs();
        wideFrom_ = from;
        wideDisplay_ = WideDisplayColor(from.primaries, from.colors);
        Log("wide colours: %ls, %.0f%% of sRGB -> %s (%.1f ms)", wideDisplay_.name.c_str(), wideDisplay_.gamut * 100,
            wideDisplay_.key.empty() ? "sRGB" : "scRGB", NowMs() - t0);
    }
    return wideDisplay_.key.empty() ? nullptr : &wideDisplay_;
}

void App::Paint()
{
    framePending_ = false;
    // The size Windows announced (PresizeClient) is the size the window has by now; if it ever is not, the
    // window's own size counts.
    RECT rc;
    if (GetClientRect(hwnd_, &rc) && rc.right > 0 && rc.bottom > 0 && (rc.right != clientW_ || rc.bottom != clientH_) && !IsIconic(hwnd_)) {
        presized_ = false;
        ResizeClient(rc.right, rc.bottom);
    } else {
        Render();
    }
}

void App::Render()
{
    // Whatever asked for a frame gets this one: nothing of it waits for another WM_PAINT.
    framePending_ = false;
    ValidateRect(hwnd_, nullptr);
    ZoomGlideStep();  // a wheel notch's zoom on its way: a step a frame (and the next frame asked for)
    StripFollow();    // continuous frames: the one under the window's middle is the one on screen
    // --log: where a slow frame spent its time, from when it was asked for
    const double frameAsked = !LogEnabled() ? 0 : frameAsked_ ? frameAsked_ : NowMs();
    frameAsked_ = 0;
    renderer_.WaitForFrame();  // (no wait when Run waited already)
    const double frameStart = frameAsked ? NowMs() : 0;
    double frameImage = 0, frameOverlay = 0;
    if (image_ && !gpu_ && shown_ && !original_) {
        const double t0 = NowMs();
        gpu_ = loader_.EnsureGpu(shown_, shownIsPreview_);
        if (NowMs() - t0 > 1) Log("render waited %.1f ms for the image's upload", NowMs() - t0);  // (a page kept off the GPU)
    }
    // (savedOver_: the shot waits until a file saved over itself is back on screen)
    bool shooting = !shot_.out.empty() && !shotTaken_ && swapReady_ && TakeShot() && savedOver_.empty();
    if (shooting && shot_.saveShotAt >= 0) {  // the save in the background: the shot once it is that far
        double at = 1, upTo = 1;
        bool known = true;
        if (save_) save_->progress.Read(at, upTo, known);
        shooting = !save_ || at >= shot_.saveShotAt;  // (none: it is over already, or never began)
    }
    UpdateOutput();
    if (clientW_ > 0 && clientH_ > 0) renderer_.Resize(UINT(clientW_), UINT(clientH_));  // no-op unless a resize was missed or failed
    const uint32_t bg = BackgroundColor(background_);
    renderer_.BeginFrame(float((bg >> 16) & 0xFF) / 255, float((bg >> 8) & 0xFF) / 255, float(bg & 0xFF) / 255);
    const FileAdjust* adjustFile = AdjustOf(ShownPath());  // (also for the adjusted regions' outlines, below)
    AdjustConstants adjustConstants;
    CurveTable* curveTable = nullptr;
    const AdjustConstants* adjust = DrawAdjust(adjustConstants, curveTable);
    // While the browse list is up, its motion asks for frames (InvalidateOverlay) in which nothing of the image
    // changes: the image as drawn is kept aside and put back in them, not drawn again.
    StepEdgeParts();
    StripBegin();
    const bool keepLayer = (browse_.on || browse_.appear > 0 || pageRow_.on || pageRow_.appear > 0 || edgePartsMove_) && !StripDrawn();
    const uint64_t epoch = sceneEpoch_;
    const Renderer::UpscaledParts upscaled = UpscaledNow();
    bool reused = false;
    if (keepLayer) {
        LayerKey key;
        std::memset(&key, 0, sizeof(key));
        key.image = image_.get();
        key.gpu = gpu_.get();
        key.conv = colorConv_.get();
        for (uint32_t i = 0; i < kUpscaleModels; ++i) key.upscaled[i] = upscaled[i] ? upscaled[i]->srv.Get() : nullptr;
        key.view = view_;
        if (adjust) {
            key.hasAdjust = true;
            std::memcpy(&key.adjust, adjust, sizeof(key.adjust));
        }
        if (curveTable && adjust) {
            uint64_t h = 1469598103934665603ull;  // FNV-1a over the blocks in use
            const auto* p = reinterpret_cast<const uint8_t*>(curveTable->v);
            for (size_t i = 0, n = sizeof(CurveBlock) * std::min<size_t>(curveTable->blocks, kCurveBlocks); i < n; ++i)
                h = (h ^ p[i]) * 1099511628211ull;
            key.curves = h | 1;
        }
        key.hdr = renderer_.Output().hdr;
        key.wide = renderer_.Output().wide;
        key.white = renderer_.Output().sdrWhiteNits;
        key.peak = renderer_.Output().peakNits;
        key.bg = bg;
        key.w = clientW_;
        key.h = clientH_;
        reused = layerKept_ && layerEpoch_ == epoch && std::memcmp(&key, &layerKey_, sizeof(key)) == 0 && renderer_.RestoreLayer();
        if (!reused) std::memcpy(&layerKey_, &key, sizeof(key));
    } else if (layerKept_) {
        renderer_.DropLayer();
        layerKept_ = false;
    }
    if (image_ && gpu_ && !reused) {
        renderer_.DrawImage(*gpu_, *image_, view_, adjust, curveTable, upscaled);
        if (StripDrawn()) {
            StripDraw();
            renderer_.SetColorConversion(colorConv_);
        }
        if (renderer_.StreamPending()) Invalidate();  // tiles of a streamed image still to come: the next frame
    }
    if (keepLayer && !reused) {
        layerKept_ = renderer_.SaveLayer();
        layerEpoch_ = epoch;  // (an Invalidate since, above: the next frame draws it again)
    }
    if (frameStart) frameImage = NowMs();
    UpdateCurveHistogram();  // (the GPU's, before Direct2D draws)
    if (LevelsStrip() && ToolsShown()) UpdateLevelsSamples();
    UpdateMeasure();
    UpdateShownStats();
    StepBrowse();  // (before SyncThumbs: what it shows)
    SyncThumbs();
    StepPageRow();
    SyncPageThumbs();
    SyncStripThumbs();
    if (hud_.Begin()) {
        DrawStripOverlay();
        // The info panel (and a toast) clear of what is at the left or top edge: the browse list, the frame slider, the
        // icon bar.
        float insetLeft = browse_.on && settings_.fileSlider == Edge::Left ? LayOutBrowse().box.right : 0.0f, insetTop = 0;
        if (pageRow_.on && settings_.frameSlider == Edge::Left) insetLeft = std::max(insetLeft, LayOutPageRow().box.right);
        if (browse_.on && settings_.fileSlider == Edge::Top) insetTop = LayOutBrowse().box.bottom;
        if (pageRow_.on && settings_.frameSlider == Edge::Top) insetTop = std::max(insetTop, LayOutPageRow().box.bottom);
        if (ToolBarShown() && !BarUnderSlider()) {
            if (settings_.toolBarEdge == Edge::Left) insetLeft = std::max(insetLeft, ToolBarRect().right);
            if (settings_.toolBarEdge == Edge::Top) insetTop = std::max(insetTop, ToolBarRect().bottom);
        }
        hud_.SetLeftInset(insetLeft);
        hud_.SetTopInset(insetTop);
        // While a tool's panel is open, every adjusted region of the file is outlined; the one a press adjusts stands out.
        if (AdjustOpen() && adjustFile && image_) {
            const int current = toolDrag_ || spaceEdit_ ? adjustIndex_ : PeekRegion(adjustFile->set);
            for (size_t i = 0; i < adjustFile->set.rois.size(); ++i) {
                int p[4];
                if (!RoiPixelRect(adjustFile->set.rois[i], *image_, SourceWidth(), SourceHeight(), cropX_, cropY_, p)) continue;
                float r[4];
                ImageRectToWindow(p[0], p[1], p[2], p[3], r);
                hud_.AdjustRegion(r[0], r[1], r[2], r[3], RoiAdjustText(adjustFile->set.rois[i], image_->IsCmyk()), int(i) == current);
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
        DrawTags();
        std::string why;
        // The navigator over them: its picture is the renderer's, between two parts of the overlay.
        const NavigatorLayout navigator = LayOutNavigator();
        if (navigator.on) {
            hud_.End();
            renderer_.DrawOverview(*gpu_, *image_, view_, adjust, curveTable, navigator.map.left, navigator.map.top, navigator.zoom);
            hud_.Begin();
            hud_.Navigator(navigator.map, navigator.seen, navDrag_ || navHot_);
        }
        if (currentPath_.empty()) {
            hud_.CenterMessage(L"Drop an image here or press Ctrl+O\nF1 for help", false);
        } else if (ShownFailed(why)) {
            // (done: a progressive JPEG's preview is shown while its full decode, still under way, has no image yet)
            hud_.CenterMessage(L"Cannot open " + FileNameOf(currentPath_) + L"\n" + W(why), true);
        } else if (!image_) {
            hud_.CenterMessage(L"Loading " + FileNameOf(currentPath_) + L"…", false);
        }
        DrawStatus();
        // The browse list up: the info panel and the colour map's bar stand aside (they come back as it closes).
        const bool infoUp = showInfo_ && !browse_.on;
        if (infoUp) {
            RequestExif();
            RequestLight();
        }
        std::vector<std::wstring> links;
        constexpr int kInfoColumns = 100;  // the panel's widest: a long caption or path goes on below
        const std::wstring info = infoUp ? InfoText(&links, std::min(hud_.PanelColumns(), kInfoColumns)) : std::wstring();
        infoRect_ = info.empty() ? D2D1_RECT_F{} : hud_.Panel(info, 0, true, nullptr, InfoGraph());
        infoBottom_ = infoRect_.bottom;
        if (navigator.on || settings_.navigator) {  // the panel came or grew where the navigator is: that one moves, in the next frame
            const NavigatorLayout now = LayOutNavigator();
            if (now.on != navigator.on || std::memcmp(&now.map, &navigator.map, sizeof(now.map)) != 0) {
                shooting = false;
                Invalidate();
            }
        }
        infoStars_ = info.empty() ? std::vector<D2D1_RECT_F>{} : hud_.Stars();
        infoLinks_.clear();
        if (!info.empty())
            for (size_t i = 0; i < links.size() && i < hud_.Links().size(); ++i) infoLinks_.push_back({hud_.Links()[i], std::move(links[i])});
        DrawColorBar();
        DrawToolPanel();
        DrawToolBar();  // after the panel: an icon's label lies over it
        DrawBrowse();  // the browse list over the image (and a batch job's bar)
        DrawPageRow();
        DrawInfoAtPointer();
        if (helpPage_) DrawHelp();
        else hud_.HelpClosed();
        DrawProgress();
        DrawTitleStrip();
        const double now = NowMs();
        if (!toast_.empty() && now < toastUntil_) hud_.Toast(toast_, float(std::min(1.0, (toastUntil_ - now) / 300.0)), FreeEdge() == Edge::Top ? infoPop_.bottom : 0.0f);
        hud_.End();
    }
    if (frameStart) frameOverlay = NowMs();
    if (shooting && shot_.upscale && gpu_ && !UpscaleForShot()) shooting = false;
    if (shooting && gpu_ && !renderer_.StreamPending() && !renderer_.StreamAwaited() && !valueAwaited_) {
        if (shot_.copy) CopySelection();
        std::vector<uint8_t> rgb;
        UINT w = 0, h = 0;
        if (shot_.gdi) {
            // The CPU (first-frame) renderer instead of the GPU frame: image only, no overlay.
            const double t0 = NowMs();
            RenderViewBGRA(*GdiImage(), view_, clientW_, clientH_, bg, gdiBuffer_, SrgbConversion().get(), image_->color.IsHdr() && renderer_.MonitorIsHdr(hwnd_));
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
        bool partial = false;
        const wchar_t* why = L"";
        if (shot_.gdi || (shot_.view ? ViewPixels(rgb, w, h, partial, why) : renderer_.CaptureBackBuffer(rgb, w, h, &scRgb))) {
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
        if (save_) {  // --save-shot-at: the program ends once the save does (OnSaved)
            shotTaken_ = true;
            closeAfterSave_ = true;
        } else {
            TerminateProcess(GetCurrentProcess(), 0);
        }
    }
    renderer_.Present();
    if (renderer_.DeviceLost() && !deviceLostAsked_) {  // asked outside the frame: a message box runs a message loop
        deviceLostAsked_ = true;
        PostMessageW(hwnd_, WM_APP_DEVICE_LOST, 0, 0);
    }
    if (panning_ && panLog_.start) {
        const double now = NowMs();
        panLog_.maxGap = std::max(panLog_.maxGap, now - panLog_.last);
        panLog_.last = now;
        ++panLog_.frames;
        if (panLog_.moved) panLog_.maxLag = std::max(panLog_.maxLag, now - panLog_.moved);
        panLog_.moved = 0;
    }
    if (frameStart) {
        // The frame waits for the display to take the one before: up to one refresh of that is no delay.
        const double now = NowMs();
        if (now - frameAsked > 50 || frameOverlay - frameStart > 20)
            Log("slow frame: %.1f ms (display %.1f, image %.1f, overlay %.1f, present %.1f)", now - frameAsked, frameStart - frameAsked,
                frameImage - frameStart, frameOverlay - frameImage, now - frameOverlay);
    }
    KeepFramesForIgpu();
    UpscaleAfterFrame();
    AfterFrame();
}

// ---------------------------------------------------------------------------------------------- input
unsigned App::KeyMods()
{
    return (GetKeyState(VK_CONTROL) < 0 ? Keymap::Ctrl : 0) | (GetKeyState(VK_SHIFT) < 0 ? Keymap::Shift : 0) | (GetKeyState(VK_MENU) < 0 ? Keymap::Alt : 0);
}

void App::OnKey(WPARAM vk)
{
    if (browse_.on && vk != VK_SHIFT && vk != VK_CONTROL && vk != VK_MENU) {
        if (browse_.autoConfirm && !keyRepeat_) {  // another key before the auto-open: the list stays up (unless
            browse_.autoConfirm = false;           // the key moves the highlight on: BrowseGo, or picks: BrowseKey)
            browse_.keyDown = 0;
            KillTimer(hwnd_, kTimerBrowseConfirm);
        }
        if (BrowseKey(vk)) return;  // the list's own keys first
    }
    if (BrowseClosedKey(vk)) return;  // images still picked: its Clear the selection lets go of them here too
    // Every key is a command: menu items and the [Instance] list, both with the keys of deneb_keys.ini.
    if (const uint32_t id = keymap_.Find(uint32_t(vk), KeyMods())) RunCommand(id);
}

// A key pressed or repeating, or a controller's button as one (ButtonDown): its command. A repeat of what acts once a
// press is dropped (a panel's key, a label, Delete ...).
void App::PressKey(WPARAM vk, bool repeat)
{
    if (repeat) {
        // A pan key held: its repeats add nothing (nor, Shift let go first, run the letter's own command).
        if (keyMove_.on && std::find(std::begin(keyMove_.vk), std::end(keyMove_.vk), vk) != std::end(keyMove_.vk)) return;
        if (vk == keyNoAdjust_) return;  // (nor this one's, with Ctrl pressed since)
        if (vk == VK_DELETE) return;  // held down: one file per press, never a whole folder
        const uint32_t id = keymap_.Find(uint32_t(vk), KeyMods());
        if (id >= IDM_TOOL && id < IDM_TOOL + 16 * kToolCount) return;  // a panel's key held: one toggle a press
        if (id >= IDM_MEASURE && id < IDM_MEASURE + 16 * kMeasureCount) return;
        if (id == IDM_TAGS || id == IDM_QUICK_COLOR || id == IDM_CLEAR_XMP_COLOR || id == IDM_COLOUR_STATE || id == IDM_PRESETS || id == IDM_PRESET_SAVE) return;
        if (id >= IDM_LABEL && id < IDM_LABEL + 16 * kLabelItems) return;  // a label toggles: once a press
        if (id == IDM_HELP || id == IDM_SETTINGS) return;  // a page, or one window, a press
        if (id == IDM_MOVE_LAST || id == IDM_COPY_LAST || id == IDM_MOVE_TO || id == IDM_COPY_TO || id == IDM_SAVE_TO || id == IDM_COPY_FILE) return;
    }
    keyRepeat_ = repeat;
    keyNow_ = vk;
    OnKey(vk);
    keyNow_ = 0;
    keyRepeat_ = false;
}

// A key let go, or a controller's button: what it held ends (Panning, a smooth zoom, a pan key's way, the image without
// its colour adjustments, a browse run).
void App::ReleaseKey(WPARAM vk)
{
    if (keyPan_ && vk == keyPan_) EndKeyPan();
    if (keyZoom_.vk && vk == keyZoom_.vk) EndKeyZoom();
    if (keyMove_.on) KeyMoveUp(vk);
    if (riffle_.dir && vk == riffle_.vk) RiffleEnd();
    if (vk == keyNoAdjust_) EndNoAdjust();
    if (browse_.held || browse_.keyDown) BrowseKeyUp(vk);
}

void App::RunCommand(uint32_t id)
{
    if (id == IDM_FILTER) SmoothOrPixels();  // their keys go there and back
    else if (id == IDM_UPSCALED) UpscaleKey();
    else if (!OnWindowMenu(id)) DoCommand(id);
}

// Panning (Space) held: the mouse pans the image as a left drag does, from where the pointer is, until the key is let
// go (EndKeyPan). A button pressed meanwhile takes over, as a drag of its own.
void App::StartKeyPan()
{
    if (keyRepeat_ || !keyNow_ || keyPan_ || panning_ || selecting_ || toolDrag_ || measureDrag_ || barDrag_ >= 0 || tagDrag_ >= 0 || navDrag_)
        return;
    POINT p{};
    GetCursorPos(&p);
    ScreenToClient(hwnd_, &p);
    keyPan_ = keyNow_;
    panning_ = true;
    windowDrag_ = false;
    tagClick_ = false;
    dragStart_ = p;
    dragOriginX_ = view_.originX;
    dragOriginY_ = view_.originY;
    if (LogEnabled()) { panLog_ = {}; panLog_.start = panLog_.last = NowMs(); }
    // With no button down the moves come only over the window (the pan stops at its edge); held, the capture ends the
    // pan when another window takes it (WM_CAPTURECHANGED).
    SetCapture(hwnd_);
}

void App::EndKeyPan()
{
    if (!keyPan_) return;
    keyPan_ = 0;
    if (!panning_) return;
    LogPan();
    panning_ = false;
    ReleaseCapture();
    Invalidate();
}

// Without colour adjustments (`) held: the image is drawn as if it had none (DrawAdjust) until the key is let go. Only
// the drawing: the adjustments stay as they are, for a save, a copy of the pixels and the undo steps too.
void App::StartNoAdjust()
{
    if (keyRepeat_ || !keyNow_) return;  // (from the wheel: nothing to let go)
    keyNoAdjust_ = keyNow_;
    Invalidate();
}

void App::EndNoAdjust()
{
    if (!keyNoAdjust_) return;
    keyNoAdjust_ = 0;
    Invalidate();
}

// --log: the frames of the pan that ends, a line (how many, the longest gap, the mouse moves behind them).
void App::LogPan()
{
    if (!panLog_.start) return;
    const double ms = NowMs() - panLog_.start;
    Log("pan: %u frames in %.0f ms (%.1f a second), longest %.1f ms between two, at most %.0f ms from a mouse move to its frame, "
        "%u mouse moves (%.0f a second)",
        panLog_.frames, ms, panLog_.frames * 1000.0 / std::max(ms, 1.0), panLog_.maxGap, panLog_.maxLag, panLog_.moves,
        panLog_.moves * 1000.0 / std::max(ms, 1.0));
    panLog_ = {};
}

// ---------------------------------------------------------------------------------------------- game controllers
namespace {
constexpr double kSpacePanPx = 1600;      // px a second at full deflection (at 100% DPI)
constexpr double kSpaceZoomLog2 = 2.0;    // doublings a second at full deflection
constexpr double kSpaceHandleSec = 0.6;   // a panel's handle from its centre to the edge at full deflection
constexpr double kSpaceHueDeg = 180;      // J: degrees of hue a second at full deflection
constexpr double kSpaceMapRate = 0.75;    // the colour map's variation (-1..1) a second at full deflection
constexpr double kSpaceMapDetentMs = 350; // ... held as it is when it goes through 0
// Browse and Frames step: the action's value (dead zone gone, squared, times the speed) a step takes, and below which
// the axis is at rest again; the steps a second just past it and at full deflection (Browse, Frames).
constexpr double kSpaceStepOn = 0.05, kSpaceStepOff = 0.02;
constexpr double kSpaceStepSlow = 2, kSpaceStepFast[2] = {20, 30};
constexpr WPARAM kSpaceKey = 0x10000;     // the controllers, as a key held down for the folder's list (no key has it)
}  // namespace

void App::RegisterControllers()
{
    controllerAxes_.clear();
    EndSpace();
    if (!shot_.out.empty() || !hwnd_) return;  // a shot never takes input
    if (!controllers_.Register(hwnd_, settings_.input[kInput3dMouse].on, settings_.input[kInputJoystick].on))
        Log("controllers: raw input not registered (%lu)", GetLastError());
}

void App::SetControllerOn(InputKind k, bool on)
{
    settings_.input[k].on = on;
    Remember(InputKey(k, -1).c_str());
    RegisterControllers();
    Toast(std::wstring(k == kInput3dMouse ? L"3D mouse" : L"Joystick / gamepad") + (on ? L": on" : L": off"), 1500);
}

void App::OnControllerInput(const ControllerReport& r)
{
    if (!settings_.input[r.kind].on || batch_) return;  // (a batch job locks them as it does the keys)
    // The buttons are keys (3DButton1 .., PadButton1 .., in deneb_keys.ini): pressed, their command; held, its repeats
    // as a key held down has them; let go, what a key let go ends (a pan, a smooth zoom, a browse run).
    if (r.hasButtons) {
        uint32_t& was = controllerAxes_[r.device].buttons;
        const uint32_t pressed = r.buttons & ~was, released = was & ~r.buttons;
        was = r.buttons;
        const WPARAM base = r.kind == kInput3dMouse ? Keymap::Button3d : Keymap::ButtonPad;
        for (uint32_t i = 0; i < Keymap::kButtons; ++i)
            if ((released >> i) & 1) ButtonUp(base + i);
        for (uint32_t i = 0; i < Keymap::kButtons; ++i)
            if ((pressed >> i) & 1) ButtonDown(base + i);
        if (!r.has || !settings_.input[r.kind].on) return;  // (a command may have turned the kind off)
    }
    ControllerAxes& d = controllerAxes_[r.device];  // (again: a command may have cleared them)
    d.kind = r.kind;
    for (uint32_t i = 0; i < kInputAxes; ++i)
        if (r.has & (1u << i)) d.axis[i] = r.axis[i];
    UpdateControllerActions();
    const bool moving = std::any_of(spaceAction_, spaceAction_ + kActCount, [](float v) { return v != 0; });
    if (!moving) {
        if (spaceMoving_ || spaceEdit_) EndSpace();  // (a gamepad goes on sending reports at rest)
        return;
    }
    if (!spaceMoving_) {
        spaceMoving_ = true;
        spaceStepMs_ = NowMs();  // the first report starts the clock; the motion comes with the next one
        // The reports come as fast as the device sends them; the timer goes on between them (a stick held still sends
        // none), at the timer's own pace.
        SetTimer(hwnd_, TIMER_SPACE, 10, nullptr);
        if (LogEnabled())
            Log("%s: moving (pan %+.2f %+.2f, zoom %+.2f, handle %+.2f %+.2f, hue %+.2f, saturation %+.2f, browse %+.2f, frames %+.2f, "
                "colour map %+.2f)%s",
                r.kind == kInput3dMouse ? "3D mouse" : "joystick", spaceAction_[kActPanX], spaceAction_[kActPanY], spaceAction_[kActZoom],
                spaceAction_[kActHandleX], spaceAction_[kActHandleY], spaceAction_[kActHue], spaceAction_[kActSaturation],
                spaceAction_[kActBrowse], spaceAction_[kActFrames], spaceAction_[kActColorMap],
                SpacePanel() ? ", the panel's handle" : "");
        return;
    }
    SpaceStep();
}

// Each axis past its kind's dead zone from 0 to 1, squared (fine at a light touch, fast at full deflection), reversed
// where its action has it so, times the kind's speed; the devices add up. Every axis acts at once, as a 3D mouse is
// meant to be used (six at a time): none is left out for being weaker than another. With B, H or J open the controls
// are the panel's alone: what moves the view or what is on screen (zoom, browse, frames, the colour map) is left out.
// The pan and handle actions are one move in the plane (the view's pan, B's or J's handle): the curve takes their
// squares for how fast but the axes as they are for which way, so a slanted push goes the way it is pushed (squaring
// each would turn it toward its stronger axis). Not in H, where they are values of their own (the exposure, the
// black point, the tilt's seesaw).
void App::UpdateControllerActions()
{
    std::fill(spaceAction_, spaceAction_ + kActCount, 0.0f);
    const bool panel = SpacePanel(), levels = panel && tool_ == Tool::Levels;
    constexpr uint32_t kPlane[4] = {kActPanX, kActHandleX, kActPanY, kActHandleY};  // across, then up and down
    for (const auto& [device, d] : controllerAxes_) {
        const InputDevice& set = settings_.input[d.kind];
        if (!set.on) continue;
        const double dead = std::min(set.deadZone, 90u) / 100.0;
        const double fine = spaceFine_ ? 0.25 : 1.0;
        double lin[kActCount] = {}, out[kActCount] = {};  // each action's value as the axis is, and squared
        for (uint32_t act = 0; act < kActCount; ++act) {
            const AxisBind& b = set.act[act];
            if (b.axis == InputAxis::None || uint32_t(b.axis) > kInputAxes) continue;
            if (panel && (act == kActZoom || act == kActBrowse || act == kActFrames || act == kActColorMap)) continue;
            const float v = d.axis[uint32_t(b.axis) - 1];
            const double m = std::fabs(v), a = m <= dead ? 0.0 : std::copysign((m - dead) / (1.0 - dead), v);
            lin[act] = (b.invert ? -1.0 : 1.0) * a;
            out[act] = lin[act] * std::fabs(lin[act]);
        }
        if (!levels) {  // the plane's move: as fast as the squares make it, the way the axes go
            const double way = std::hypot(lin[kActPanX] + lin[kActHandleX], lin[kActPanY] + lin[kActHandleY]);
            const double fast = std::hypot(out[kActPanX] + out[kActHandleX], out[kActPanY] + out[kActHandleY]);
            if (way > 0)
                for (const uint32_t act : kPlane) out[act] = lin[act] * fast / way;
        }
        for (uint32_t act = 0; act < kActCount; ++act) spaceAction_[act] += float(out[act] * set.speed / 100.0 * fine);
    }
}

bool App::SpacePanel() const
{
    if (!ToolsShown() || !image_) return false;
    if (ClassicPanel()) return false;  // (the sliders have no handle to push: the controls stay the view's)
    switch (tool_) {
    case Tool::Tone: case Tool::Levels: return true;
    case Tool::Color: return image_->srcChannels >= 3;
    default: return false;
    }
}

bool App::BeginSpaceEdit()
{
    if (spaceEdit_) return true;
    if (spaceRefused_ || !BeginToolEdit()) {
        spaceRefused_ = true;
        return false;
    }
    spaceEdit_ = true;
    spaceEditKey_ = AdjustKey(ShownPath());
    spaceHue_ = adjustStart_.hue;
    spaceSat_ = adjustStart_.saturation;
    const Adjust& a = adjustStart_;
    const double lv[6] = {double(a.black), double(a.shadow), double(a.mid), double(a.midContrast), double(std::max(a.white, 1)), double(a.highlight)};
    std::copy(lv, lv + 6, spaceLv_);
    std::fill(spaceLvHold_, spaceLvHold_ + 6, 0.0);
    if (!HandlePoint(adjustStart_, spaceHx_, spaceHy_)) {
        const RECT sq = ToolControlRect();
        spaceHx_ = (sq.left + sq.right) * 0.5;
        spaceHy_ = (sq.top + sq.bottom) * 0.5;
    }
    return true;
}

void App::EndSpaceEdit()
{
    if (!spaceEdit_) return;
    spaceEdit_ = false;
    if (AdjustKey(ShownPath()) == spaceEditKey_) {
        ToolRelease(false);
        return;
    }
    // Another file came on screen under the cap: the step is recorded on the one it was made on.
    const auto it = adjusts_.find(spaceEditKey_);
    if (it == adjusts_.end() || it->second.set == adjustBefore_) return;
    it->second.history.Record(adjustBefore_, it->second.set);
    NoteColourEdit(adjustBefore_, it->second.set);
}

void App::EndSpace()
{
    if (spaceMoving_ && LogEnabled())
        Log("controllers: at rest, zoom %.4f, the window's centre on (%.1f, %.1f)", view_.zoom, (clientW_ * 0.5 - view_.originX) / view_.zoom,
            (clientH_ * 0.5 - view_.originY) / view_.zoom);
    if (spaceMapMoved_) {
        spaceMapMoved_ = false;
        const ColorMap m = view_.colorMap < kColorMapCount ? ColorMap(view_.colorMap) : ColorMap::Gray;
        Log("colour map %s varied: %.3f (%s)", WideToUtf8(ColorMapLabel(m)).c_str(), view_.MapShapeNow(),
            WideToUtf8(MapShapeText(m, view_.MapShapeNow())).c_str());
    }
    spaceMoving_ = false;
    spaceRefused_ = false;
    std::fill(spaceAction_, spaceAction_ + kActCount, 0.0f);
    if (hwnd_) KillTimer(hwnd_, TIMER_SPACE);
    EndSpaceEdit();
    EndSpaceSteps();
}

// Browse and Frames, as a key held down: a step as soon as the axis is pushed past kSpaceStepOn, then on at a rate
// from kSpaceStepSlow just past it to kSpaceStepFast at full deflection, until it is back under kSpaceStepOff. Not
// while a colour panel is open (its handle, or the hue, has the axes).
void App::SpaceSteps(double dt)
{
    const bool off = SpacePanel();
    for (int k = 0; k < 2; ++k) {
        SpaceStepper& s = spaceStep_[k];
        const double v = off ? 0.0 : spaceAction_[k ? kActFrames : kActBrowse], m = std::fabs(v);
        const int dir = m >= kSpaceStepOn || (s.dir && m > kSpaceStepOff) ? (v > 0 ? 1 : -1) : 0;
        if (dir != s.dir) {  // pushed, let go, or the other way: a step at once
            if (!dir && !k && spaceBrowsing_) {  // a browse run ends: its image opened, as a key let go
                spaceBrowsing_ = false;
                BrowseKeyUp(kSpaceKey);
            }
            s.dir = dir;
            s.owed = dir ? 1.0 : 0.0;
            s.first = dir != 0;
        }
        if (!dir) continue;
        const double t = std::clamp((m - kSpaceStepOn) / (1.0 - kSpaceStepOn), 0.0, 3.0);
        s.owed = std::min(1.0, s.owed + dt * (kSpaceStepSlow + (kSpaceStepFast[k] - kSpaceStepSlow) * t));
        if (s.owed < 1.0) continue;
        bool done = true;
        if (k) done = SpaceFrame(dir, s.first);
        else SpaceBrowse(dir, s.first);
        if (done) {
            s.owed = 0;
            s.first = false;
        }
    }
}

void App::SpaceBrowse(int dir, bool first)
{
    if (files_.empty()) return;
    // As a key held down: what is cached shows on the way and nothing decodes until it pauses; the image is opened
    // once the axis is back at rest (EndSpaceSteps: the key let go).
    const WPARAM key = keyNow_;
    keyNow_ = kSpaceKey;
    BrowseStep(dir, !first, 1, true);
    keyNow_ = key;
    spaceBrowsing_ = browse_.on;
}

bool App::SpaceFrame(int dir, bool first)
{
    if (player_.Active()) {
        if (original_) return true;
        if (animStep_) return false;  // the last step's frame is still decoding
        if (LogEnabled()) Log("controllers: frame %u, a step %+d", animIndex_ + 1, dir);
        PageRowShow();
        StepFrame(dir);
        return true;
    }
    if (!MultiPage()) return true;
    if (!first && (!shown_ || shown_->path != CurrentSource())) return false;  // the last page is still decoding
    const int target = int(page_) + dir;
    if (target < 0 || target >= int(pageCount_)) {
        if (first) Toast(target < 0 ? L"First page" : L"Last page", 900);
        return true;
    }
    PageRowShow();
    SetPagePlay(false);
    ShowPage(uint32_t(target));
    return true;
}

void App::EndSpaceSteps()
{
    for (SpaceStepper& s : spaceStep_) s = {};
    if (!spaceBrowsing_) return;
    spaceBrowsing_ = false;
    BrowseKeyUp(kSpaceKey);
}

double App::ZoomDetent(double cur, double next)
{
    constexpr double kDetentMs = 350;
    const double now = NowMs();
    if (cur == 1.0) return now - zoomDetentMs_ < kDetentMs ? 1.0 : next;
    if ((cur < 1) != (next < 1) || next == 1.0) {
        zoomDetentMs_ = now;
        return 1.0;
    }
    return next;
}

// The OS repeats a held key some 30 times a second: a level a repeat would be 2^12 a second. Held past its first step
// a zoom key zooms smoothly instead, from a doubling a second to three over the first 1.5 s (Fine zoom: a quarter of
// that), the image's point at the anchor kept, until it is let go.
void App::KeyZoomHold(int dir, bool fine)
{
    if (keyZoom_.vk == keyNow_ && keyZoom_.dir == dir) return;  // going: its repeats add nothing
    keyZoom_.vk = keyNow_;
    keyZoom_.dir = dir;
    keyZoom_.fine = fine;
    keyZoom_.startMs = keyZoom_.lastMs = NowMs();
    keyZoom_.at = ZoomAnchor();
    keyZoom_.setX = -1e300;  // the anchor's point taken at the first step
    SetTimer(hwnd_, TIMER_KEYZOOM, 10, nullptr);
    Log("zoom key held: zooming %s smoothly from %.4f", dir > 0 ? "in" : "out", view_.zoom);
}

void App::KeyZoomStep()
{
    if (!keyZoom_.vk) return;
    const double now = NowMs(), dt = std::clamp((now - keyZoom_.lastMs) / 1000.0, 0.0, 0.05);
    keyZoom_.lastMs = now;
    if (!image_ || dt <= 0 || panning_ || navDrag_ || selecting_ || toolDrag_) return;
    const double held = (now - keyZoom_.startMs) / 1000.0;
    const double rate = (keyZoom_.fine ? 0.25 : 1.0) * (1.0 + 2.0 * std::min(1.0, held / 1.5));  // doublings a second
    const double ax = keyZoom_.at.x, ay = keyZoom_.at.y;
    if (view_.originX != keyZoom_.setX || view_.originY != keyZoom_.setY || view_.zoom != keyZoom_.setZoom) {
        keyZoom_.zoom = view_.zoom;
        keyZoom_.ix = (ax - view_.originX) / view_.zoom;
        keyZoom_.iy = (ay - view_.originY) / view_.zoom;
    }
    const double z = ZoomDetent(keyZoom_.zoom, std::clamp(keyZoom_.zoom * std::exp2(keyZoom_.dir * rate * dt), MinZoom(), kMaxZoom));
    view_.zoom = z;
    view_.originX = ax - keyZoom_.ix * z;
    view_.originY = ay - keyZoom_.iy * z;
    autoFit_ = false;
    ClampView();
    const double ix = (ax - view_.originX) / view_.zoom, iy = (ay - view_.originY) / view_.zoom;
    if (std::fabs(ix - keyZoom_.ix) * view_.zoom > 1) keyZoom_.ix = ix;
    if (std::fabs(iy - keyZoom_.iy) * view_.zoom > 1) keyZoom_.iy = iy;
    keyZoom_.zoom = view_.zoom;
    keyZoom_.setX = view_.originX;
    keyZoom_.setY = view_.originY;
    keyZoom_.setZoom = view_.zoom;
    Invalidate();
}

void App::EndKeyZoom()
{
    if (!keyZoom_.vk) return;
    keyZoom_.vk = 0;
    if (hwnd_) KillTimer(hwnd_, TIMER_KEYZOOM);
    Log("zoom key let go: zoom %.4f", view_.zoom);
}

// Shift+W A S D held: the view moves, the ways held at once added up (a diagonal no faster than a straight push),
// from kKeyMoveSlowPx a second to kKeyMoveFastPx over kKeyMoveRampSec, eased in: a tap nudges it, a hold crosses a
// large image. As the 3D mouse's push: Pan right brings in the image's right part, Pan up its top.
constexpr double kKeyMoveSlowPx = 400, kKeyMoveFastPx = 2400, kKeyMoveRampSec = 1.5;  // at 100% DPI

void App::KeyMoveHold(int dir)
{
    if (dir < 0 || dir > 3) return;
    if (!keyNow_) {  // from the wheel or a mouse button: a step, as Scroll up / down
        const int dx = dir == 0 ? -1 : dir == 1 ? 1 : 0, dy = dir == 2 ? -1 : dir == 3 ? 1 : 0;
        view_.originX -= dx * clientW_ * 0.15;
        view_.originY -= dy * clientH_ * 0.15;
        StripPanned();
        ClampView();
        Invalidate();
        return;
    }
    keyMove_.vk[dir] = keyNow_;
    if (keyMove_.on) return;  // another way joins at the speed reached
    keyMove_.on = true;
    keyMove_.startMs = keyMove_.lastMs = NowMs();
    keyMove_.setX = -1e300;  // the centre's point taken at the first step
    SetTimer(hwnd_, TIMER_KEYMOVE, 10, nullptr);
    Log("pan key held: the view moving");
}

void App::KeyMoveStep()
{
    if (!keyMove_.on) return;
    bool held = false;
    for (WPARAM& vk : keyMove_.vk) {
        if (vk && vk <= 0xFF && GetKeyState(int(vk)) >= 0) vk = 0;  // a key let go without its key-up coming here
        held = held || vk != 0;
    }
    if (!held) {
        EndKeyMove();
        return;
    }
    const double now = NowMs(), dt = std::clamp((now - keyMove_.lastMs) / 1000.0, 0.0, 0.05);
    keyMove_.lastMs = now;
    if (!image_ || save_ || dt <= 0 || panning_ || selecting_ || toolDrag_) return;
    const double dx = (keyMove_.vk[1] ? 1 : 0) - (keyMove_.vk[0] ? 1 : 0), dy = (keyMove_.vk[3] ? 1 : 0) - (keyMove_.vk[2] ? 1 : 0);
    if (dx == 0 && dy == 0) return;  // two opposite ways: they cancel
    const double ramp = std::min(1.0, (now - keyMove_.startMs) / 1000.0 / kKeyMoveRampSec);
    const double px = (kKeyMoveSlowPx + (kKeyMoveFastPx - kKeyMoveSlowPx) * ramp * ramp) * DpiScale() * dt / std::hypot(dx, dy);
    // The view's exact place, taken anew when something else moved it since the last step (as SpaceStep).
    const double mx = clientW_ * 0.5, my = clientH_ * 0.5;
    if (view_.originX != keyMove_.setX || view_.originY != keyMove_.setY || view_.zoom != keyMove_.setZoom) {
        keyMove_.ix = (mx - view_.originX) / view_.zoom;
        keyMove_.iy = (my - view_.originY) / view_.zoom;
    }
    keyMove_.ix += dx * px / view_.zoom;
    keyMove_.iy += dy * px / view_.zoom;
    view_.originX = mx - keyMove_.ix * view_.zoom;
    view_.originY = my - keyMove_.iy * view_.zoom;
    StripPanned();
    ClampView();
    // An edge reached: the place follows, so holding on past it does not store up a way back.
    const double ix = (mx - view_.originX) / view_.zoom, iy = (my - view_.originY) / view_.zoom;
    if (std::fabs(ix - keyMove_.ix) * view_.zoom > 1) keyMove_.ix = ix;
    if (std::fabs(iy - keyMove_.iy) * view_.zoom > 1) keyMove_.iy = iy;
    keyMove_.setX = view_.originX;
    keyMove_.setY = view_.originY;
    keyMove_.setZoom = view_.zoom;
    Invalidate();
}

void App::KeyMoveUp(WPARAM vk)
{
    bool held = false;
    for (WPARAM& v : keyMove_.vk) {
        if (v == vk) v = 0;
        held = held || v != 0;
    }
    if (!held) EndKeyMove();
}

void App::EndKeyMove()
{
    for (WPARAM& v : keyMove_.vk) v = 0;
    if (!keyMove_.on) return;
    keyMove_.on = false;
    if (hwnd_) KillTimer(hwnd_, TIMER_KEYMOVE);
    Log("pan keys let go");
}

// A controller's button pressed: its key's command (PressKey), and held past kButtonDelayMs, its repeats as a key
// held down sends them, from TIMER_BUTTON; the last one pressed repeats, as the keyboard has it.
constexpr double kButtonDelayMs = 500;

void App::ButtonDown(WPARAM vk)
{
    if (toolDrag_) return;  // as a key: a drag in a panel has the input
    buttonHeld_ = vk;
    buttonDownMs_ = NowMs();
    SetTimer(hwnd_, TIMER_BUTTON, 33, nullptr);
    PressKey(vk, false);
}

void App::ButtonUp(WPARAM vk)
{
    if (buttonHeld_ == vk) EndButtonRepeat();
    ReleaseKey(vk);
}

void App::ButtonRepeat()
{
    if (!buttonHeld_ || GetForegroundWindow() != hwnd_) return EndButtonRepeat();  // (a dialog it opened has the input)
    if (NowMs() - buttonDownMs_ < kButtonDelayMs || toolDrag_) return;
    PressKey(buttonHeld_, true);
}

void App::EndButtonRepeat()
{
    if (!buttonHeld_) return;
    buttonHeld_ = 0;
    if (hwnd_) KillTimer(hwnd_, TIMER_BUTTON);
}

void App::SpaceStep()
{
    if (!spaceMoving_) return;
    const double now = NowMs();
    const double dt = std::clamp((now - spaceStepMs_) / 1000.0, 0.0, 0.05);  // a stall (a slow frame) is not a jump
    spaceStepMs_ = now;
    // Nothing under a drag of the mouse (it has the view or the panel), nor during a save (as the wheel).
    if (save_ || dt <= 0 || panning_ || selecting_ || toolDrag_ || measureDrag_ || barDrag_ >= 0 || tagDrag_ >= 0) return;
    SpaceSteps(dt);
    if (!image_) return;
    const double x = spaceAction_[kActPanX], y = spaceAction_[kActPanY], z = spaceAction_[kActZoom];
    const double hue = spaceAction_[kActHue], sat = spaceAction_[kActSaturation];
    const bool panel = SpacePanel(), color = panel && tool_ == Tool::Color, levels = panel && tool_ == Tool::Levels;
    if (!panel && spaceAction_[kActColorMap] != 0 && GrayView()) SpaceColorMap(dt);
    // The pan axes and the handle axes added up (a 3D mouse's push and its tilt, each of which brings a little of the
    // other along, both go the same way): they pan the view, or with a panel open move its handle. The levels strip
    // has its own way (SpaceLevels).
    const double hx = x + spaceAction_[kActHandleX], hy = y + spaceAction_[kActHandleY];
    const bool turning = (color || levels) && (hue != 0 || sat != 0);
    const bool editing = panel && (levels ? x != 0 || y != 0 || spaceAction_[kActHandleX] != 0 || spaceAction_[kActHandleY] != 0 || turning
                                          : hx != 0 || hy != 0 || turning);
    if (!editing) EndSpaceEdit();
    if (editing && levels) {
        if (BeginSpaceEdit()) SpaceLevels(dt);
    } else if (editing && BeginSpaceEdit()) {
        if (hx != 0 || hy != 0) {
            // The handle as a drag moves it, kept in its control: the square (B X H), the colour circle (J).
            const RECT sq = ToolControlRect();
            const double half = (sq.right - sq.left) * 0.5, cx = (sq.left + sq.right) * 0.5, cy = (sq.top + sq.bottom) * 0.5;
            const double speed = half / kSpaceHandleSec;
            spaceHx_ += hx * speed * dt;
            spaceHy_ += hy * speed * dt;
            if (color) {
                const double reach = WheelRadius(sq, DpiScale()), d = std::hypot(spaceHx_ - cx, spaceHy_ - cy);
                if (d > reach) {
                    spaceHx_ = cx + (spaceHx_ - cx) * reach / d;
                    spaceHy_ = cy + (spaceHy_ - cy) * reach / d;
                }
            } else {
                spaceHx_ = std::clamp(spaceHx_, cx - half, cx + half);
                spaceHy_ = std::clamp(spaceHy_, cy - half, cy + half);
            }
            SetToolValue(spaceHx_, spaceHy_, false);  // R G B (J), the others as the edit began
        }
        if (color) {
            // J: Hue turns the ring (positive clockwise, as the hue's angle goes; a 3D mouse's twist), Saturation
            // widens the circle in it (a 3D mouse pushed down) or narrows it. Both as far as this edit has taken them,
            // over whatever the handle set.
            spaceHue_ += hue * kSpaceHueDeg * dt;
            if (spaceHue_ > 180) spaceHue_ -= 360;
            if (spaceHue_ < -180) spaceHue_ += 360;
            spaceSat_ = std::clamp(spaceSat_ + sat * 100.0 / kSpaceHandleSec * dt, -100.0, 100.0);
            if (FileAdjust* fa = AdjustOf(ShownPath())) {
                Adjust* a = adjustIndex_ < 0 ? &fa->set.base
                            : size_t(adjustIndex_) < fa->set.rois.size() ? &fa->set.rois[size_t(adjustIndex_)].adj : nullptr;
                if (a) {
                    a->hue = std::clamp(int(std::lround(spaceHue_)), -180, 180);
                    a->saturation = int(std::lround(spaceSat_));
                    Invalidate();
                }
            }
        }
    }
    if (panel || (z == 0 && hx == 0 && hy == 0)) return;  // with B, H or J open the view stays (the cap is the panel's)
    // The view: its exact place taken anew when something else moved it since the last step.
    const double mx = clientW_ * 0.5, my = clientH_ * 0.5;
    if (view_.originX != spaceSetX_ || view_.originY != spaceSetY_ || view_.zoom != spaceSetZoom_) {
        spaceZoom_ = view_.zoom;
        spaceIx_ = (mx - view_.originX) / view_.zoom;
        spaceIy_ = (my - view_.originY) / view_.zoom;
    }
    const double zoom = ZoomDetent(spaceZoom_, std::clamp(spaceZoom_ * std::exp2(z * kSpaceZoomLog2 * dt), MinZoom(), kMaxZoom));
    const double px = kSpacePanPx * DpiScale() * dt;
    spaceIx_ += hx * px / zoom;
    spaceIy_ += hy * px / zoom;
    view_.zoom = zoom;
    view_.originX = mx - spaceIx_ * zoom;
    view_.originY = my - spaceIy_ * zoom;
    autoFit_ = false;
    ClampView();
    // What ClampView did beyond its rounding (an edge reached, a small image centred) the place follows, so pushing
    // on past an edge does not store up a way back.
    const double ix = (mx - view_.originX) / view_.zoom, iy = (my - view_.originY) / view_.zoom;
    if (std::fabs(ix - spaceIx_) * view_.zoom > 1) spaceIx_ = ix;
    if (std::fabs(iy - spaceIy_) * view_.zoom > 1) spaceIy_ = iy;
    spaceZoom_ = view_.zoom;
    spaceSetX_ = view_.originX;
    spaceSetY_ = view_.originY;
    spaceSetZoom_ = view_.zoom;
    Invalidate();
}

// The colour map varied (SetMapShape), as the bar dragged with the right button: positive to the right (Gray and
// Inferno lighter, Viridis's hues further apart, the helix faster), the whole way (-1 to 1) in under three seconds at
// full deflection. Through 0, the map as it is, it holds a moment, so it can be found again.
void App::SpaceColorMap(double dt)
{
    const double now = NowMs();
    if (now < spaceMapHold_) return;
    const float old = view_.MapShapeNow();
    float s = std::clamp(old + float(spaceAction_[kActColorMap] * kSpaceMapRate * dt), -1.0f, 1.0f);
    if (s == old) return;
    if (old * s < 0 || (s == 0 && old != 0)) {
        s = 0;
        spaceMapHold_ = now + kSpaceMapDetentMs;
    }
    spaceMapMoved_ = true;
    SetMapShape(s, true);
}

// H under the cap, its handles as a hand would move them, every axis at once:
// - pushed sideways the end opposite the push comes in: pushed right the black point comes right; pushed back left
//   it goes out again to 0, holds there a moment, and then the white point comes left (and the other way round);
// - pushed down both ends come in about the mid handle (pulled up they go out), so the mid keeps its place;
// - pushed away the shadows and the highlights go up together, the whole curve brighter (pulled back, down);
// - tilted, the mid handle goes the way of the tilt: right darker midtones (the gamma), forward more midtone contrast;
// - twisted clockwise the curve turns clockwise about its middle: the shadows up, the highlights down.
// The rates at full deflection: an end 0.3 of white a second, the ends' span halved or doubled in a second, the mid's
// place half the strip, the heights as a handle goes (centre to edge in kSpaceHandleSec). A value that goes through
// its default holds there kSpaceDetentMs before it goes on.
void App::SpaceLevels(double dt)
{
    constexpr double kEndRate = 0.3, kSpanRate = 1.0, kMidRate = 0.5, kSpaceDetentMs = 250;
    const double now = NowMs();
    const double height = 100.0 / kSpaceHandleSec, unit = kLevelsUnit, gap = kLevelsGap;
    const double x = spaceAction_[kActPanX], y = spaceAction_[kActPanY], press = spaceAction_[kActSaturation];
    const double tiltX = spaceAction_[kActHandleX], tiltY = spaceAction_[kActHandleY], twist = spaceAction_[kActHue];
    const auto move = [&](int i, double delta, double def, double lo, double hi) {
        if (delta == 0 || now < spaceLvHold_[i]) return;
        const double old = spaceLv_[i];
        double v = std::clamp(old + delta, lo, std::max(lo, hi));
        if ((old - def) * (v - def) < 0 || (v == def && old != def)) {
            v = def;
            spaceLvHold_[i] = now + kSpaceDetentMs;
        }
        spaceLv_[i] = v;
    };
    const int top = std::max(LevelsTop(), adjustStart_.white);
    double &black = spaceLv_[0], &white = spaceLv_[4];
    // Sideways: the end the push leaves behind comes in; pushed back, the end that came in goes out first, to its
    // default (black 0, white 1), where it holds before the other end starts (spaceLvHold_[0]: the switch).
    if (x != 0 && now >= spaceLvHold_[0]) {
        const double d = x * kEndRate * unit * dt;
        if (d > 0 && white < unit) {
            white = std::min(unit, white + d);
            if (white == unit) spaceLvHold_[0] = now + kSpaceDetentMs;
        } else if (d > 0) {
            black = std::min(black + d, white - gap);
        } else if (black > 0) {
            black = std::max(0.0, black + d);
            if (black == 0) spaceLvHold_[0] = now + kSpaceDetentMs;
        } else {
            white = std::max(white + d, black + gap);
        }
    }
    // Down: both ends in about the mid handle's place (its share of the span stays, so it does not move).
    if (press != 0) {
        const double r = std::clamp(spaceLv_[2], double(kMidMin), double(kMidMax)) / 1000.0;
        const double m = black + (white - black) * r, f = std::exp2(-press * kSpanRate * dt);
        double b = m - (m - black) * f, w = m + (white - m) * f;
        if (w - b < gap) {
            b = m - gap * r;
            w = m + gap * (1.0 - r);
        }
        black = std::max(0.0, b);
        white = std::min(double(top), w);
    }
    move(1, (-y + twist) * height * dt, 0, -100, 100);                // away (y < 0) or clockwise: the shadows up
    move(5, (-y - twist) * height * dt, 0, -100, 100);                // away: the highlights up; clockwise: down
    move(2, tiltX * kMidRate * 1000.0 * dt, 500, kMidMin, kMidMax);   // tilted right: the mid right, darker
    move(3, -tiltY * height * dt, 0, -100, 100);                      // tilted forward (< 0): more contrast
    black = std::clamp(black, 0.0, std::max(0.0, white - gap));
    Adjust a = adjustStart_;
    a.white = std::clamp(int(std::lround(white)), kLevelsGap, top);
    a.black = std::clamp(int(std::lround(black)), 0, std::max(0, a.white - kLevelsGap));
    a.shadow = int(std::lround(spaceLv_[1]));
    a.mid = int(std::lround(spaceLv_[2]));
    a.midContrast = int(std::lround(spaceLv_[3]));
    a.highlight = int(std::lround(spaceLv_[5]));
    StoreTarget(a);
}

// The wheel is two keys, WheelUp and WheelDown, with the modifiers held, bound in deneb_keys.ini as any key is
// (Zoom in, Fine zoom in, Previous image ... by default). The zooms get the delta as it comes, at the cursor; every
// other command runs once a notch (120 of delta), so a touchpad's two-finger scroll steps through images as a wheel
// does.
void App::OnWheel(int delta, WPARAM keys, POINT p)
{
    if (delta == 0) return;
    const double now = NowMs();
    unsigned mods = ((keys & MK_CONTROL) ? Keymap::Ctrl : 0) | ((keys & MK_SHIFT) ? Keymap::Shift : 0) | (GetKeyState(VK_MENU) < 0 ? Keymap::Alt : 0);
    // A touchpad gesture keeps the modifiers it began with: a pinch is Ctrl+wheel, and its Ctrl can go missing on
    // some messages (which would be the plain wheel's command, the next image say, halfway through the pinch).
    const bool gesture = now - wheelFineMs_ <= kFineGestureMs;
    if (gesture) mods = wheelMods_;
    else wheelMods_ = mods;
    if (gesture || delta % WHEEL_DELTA != 0) wheelFineMs_ = now;
    const uint32_t key = delta > 0 ? Keymap::WheelUp : Keymap::WheelDown, chord = key << 8 | mods, id = keymap_.Find(key, mods);
    if (chord != wheelChord_) {
        wheelChord_ = chord;
        wheelAccum_ = 0;
    }
    if (!id) return;
    if (id == IDC_ZOOM_IN || id == IDC_ZOOM_OUT || id == IDC_FINE_ZOOM_IN || id == IDC_FINE_ZOOM_OUT) {
        wheelAccum_ = 0;
        const bool in = id == IDC_ZOOM_IN || id == IDC_FINE_ZOOM_IN;
        WheelZoom(in ? std::abs(delta) : -std::abs(delta), id == IDC_FINE_ZOOM_IN || id == IDC_FINE_ZOOM_OUT, p, true);
        return;
    }
    // (keyRepeat_ false, keyNow_ 0: a tap, so a step of the browse list opens its image 0.5 s after it is up)
    for (wheelAccum_ += std::abs(delta); wheelAccum_ >= WHEEL_DELTA; wheelAccum_ -= WHEEL_DELTA) RunCommand(id);
}

void App::DoCommand(uint32_t id)
{
    const POINT a = ZoomAnchor();
    if (browse_.on) {  // the list up: the moves are its highlight's
        switch (id) {
        case IDC_NEXT: BrowseStep(+1, keyRepeat_); return;
        case IDC_PREV: BrowseStep(-1, keyRepeat_); return;
        case IDC_FIRST: BrowseGo(0, false); return;
        case IDC_LAST: BrowseGo(int(files_.size()) - 1, false); return;
        }
    }
    switch (id) {
    case IDC_BROWSE_PREV: BrowseStep(-1, keyRepeat_); break;
    case IDC_BROWSE_NEXT: BrowseStep(+1, keyRepeat_); break;
    case IDC_NEXT: Navigate(StepTarget(1, keyRepeat_)); break;
    case IDC_PREV: Navigate(StepTarget(-1, keyRepeat_)); break;
    case IDC_FIRST: Navigate(0); break;
    case IDC_LAST: Navigate(int(files_.size()) - 1); break;
    case IDC_SCROLL_UP: view_.originY += clientH_ * 0.15; StripPanned(); ClampView(); Invalidate(); break;
    case IDC_SCROLL_DOWN: view_.originY -= clientH_ * 0.15; StripPanned(); ClampView(); Invalidate(); break;
    case IDC_PAN_LEFT: case IDC_PAN_RIGHT: case IDC_PAN_UP: case IDC_PAN_DOWN: KeyMoveHold(int(id - IDC_PAN_LEFT)); break;
    case IDC_RESET_PANEL:  // once a press
        if (!keyRepeat_ && int(tool_) >= 1 && int(tool_) <= kToolCount && ToolsShown() && image_ && ToolUsable(tool_, true)) {
            EndSpaceEdit();
            ResetTool();
            Toast(L"The panel's values back", 1200);
        }
        break;
    case IDC_CONTROLLER_FINE:
        if (keyRepeat_) break;
        spaceFine_ = !spaceFine_;
        UpdateControllerActions();
        Toast(spaceFine_ ? L"3D mouse, joystick: fine (a quarter of the speed)" : L"3D mouse, joystick: full speed", 1400);
        break;
    // A zoom key: a step (Fine zoom: a Ctrl+wheel notch's); held, a smooth zoom (KeyZoomHold).
    case IDC_ZOOM_IN: case IDC_ZOOM_OUT: case IDC_FINE_ZOOM_IN: case IDC_FINE_ZOOM_OUT: {
        const bool in = id == IDC_ZOOM_IN || id == IDC_FINE_ZOOM_IN, fine = id == IDC_FINE_ZOOM_IN || id == IDC_FINE_ZOOM_OUT;
        if (keyRepeat_ && keyNow_) KeyZoomHold(in ? 1 : -1, fine);
        else if (fine) WheelZoom(in ? WHEEL_DELTA : -WHEEL_DELTA, true, a);
        else ZoomStep(in ? 1 : -1, a.x, a.y);
        break;
    }
    case IDC_PAN: StartKeyPan(); break;
    case IDC_NO_ADJUST: StartNoAdjust(); break;
    case IDC_POPUP_MENU: {  // at the pointer when it is over the window, else in the middle
        if (keyRepeat_) break;
        POINT p{};
        GetCursorPos(&p);
        ScreenToClient(hwnd_, &p);
        if (p.x < 0 || p.y < 0 || p.x >= clientW_ || p.y >= clientH_) p = POINT{clientW_ / 2, clientH_ / 2};
        ShowPopupMenu(p);
        break;
    }
    case IDC_BAYER_NEXT:
        SetBayer((bayerPattern_ + 1) % int(kBayerItems));
        break;
    case IDC_BAND_NEXT: NextBand(); break;
    case IDC_PAUSE: TogglePlay(); break;
    // (the row of pages first: it comes in from the one on screen, and glides on with the step)
    case IDC_FRAME_NEXT: case IDC_PAGE_NEXT:
    case IDC_FRAME_PREV: case IDC_PAGE_PREV: {
        const int dir = id == IDC_FRAME_NEXT || id == IDC_PAGE_NEXT ? 1 : -1;
        PageRowShow();
        if (!keyRepeat_ || !RiffleHold(dir)) StepPageOrFrame(dir);
        break;
    }
    case IDC_FRAME_FIRST: PageRowShow(); GoToFirstOrLast(false); break;
    case IDC_FRAME_LAST: PageRowShow(); GoToFirstOrLast(true); break;
    case IDC_COPY: CopySelection(); break;
    case IDC_COPY_VIEW: CopyView(); break;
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
    case IDC_CLOSE: PostMessageW(hwnd_, WM_CLOSE, 0, 0); break;
    case IDC_SELECT_ALL:
        if (image_ && !Decoding()) { hasRoi_ = true; roiX0_ = roiY0_ = 0; roiX1_ = int(image_->FullWidth()); roiY1_ = int(image_->FullHeight()); Invalidate(); }
        break;
    case IDC_CH_COMPOSITE: case IDC_CH_RED: case IDC_CH_GREEN: case IDC_CH_BLUE: case IDC_CH_ALPHA: case IDC_CH_CFA:
    case IDC_CH_SITES: {
        // CFA (Ctrl+5, Ctrl+6 in grey): the colour view, with a Bayer mosaic drawn as its sites (renderer, raw.hlsl,
        // image.hlsl FrameSite); kept for the next Bayer frame until another channel is picked. An image that has
        // no mosaic shows its colours.
        const bool sites = id == IDC_CH_CFA || id == IDC_CH_SITES;
        if (sites && image_ && !image_->BayerSites() && !Decoding()) {
            Toast(L"CFA: only a Bayer frame (a camera RAW Deneb demosaics, a FITS frame with a Bayer pattern)", 1800);
            break;
        }
        const bool stretchWas = StretchView(), helixWas = HelixShown();
        view_.channelMode = sites ? 0 : id - IDC_CH_COMPOSITE;
        view_.cfa = id == IDC_CH_CFA ? 1 : id == IDC_CH_SITES ? 2 : 0;
        // The stretch (and a lock) is a gray view's: fitted again as one channel of a colour image comes alone or its
        // colours come back, and as the log helix (full bit depth in place of the STF) comes or goes.
        if (StretchView() != stretchWas || HelixShown() != helixWas) FitStretch();
        if (view_.cfa && view_.zoom < 0.999) Toast(L"CFA: the sites show from 100% up", 1500);
        Invalidate();
        break;
    }
    case IDC_DELETE:
        // D open with a tag selected: that tag (never the file).
        if (measure_ == Tool::Tag && ToolsShown() && tagSel_ >= 0 && ShownTags() && tagSel_ < int(ShownTags()->size())) RemoveTag(tagSel_);
        else if (measure_ == Tool::Tag && ToolsShown() && tagSel_ == kFocusTag && FocusListed()) Toast(kFocusStays, 2200);
        else if (measure_ == Tool::Tag && ToolsShown() && tagSel_ <= kAreaTags && TagRow(tagSel_) >= 0) Toast(kAreaStays, 2200);
        else if (Picked()) DeletePicked();
        else DeleteCurrent();
        break;
    case IDC_TAG_NEXT: StepTag(1); break;
    case IDC_TAG_PREV: StepTag(-1); break;
    case IDC_CANCEL:
        if (tagDrag_ >= 0) TagRelease(true);
        else if (selecting_ && tagRect_) {  // a rectangle being drawn: none
            tagRect_ = false;
            ReleaseCapture();
        } else if (helpPage_) helpPage_ = 0;
        else if (slider_.infoHeld) {
            LetGo(SliderKind::Info);
            slider_.spent = SliderKind::Info;
        } else if (pageRow_.on) PageRowHide();
        else if (measure_ == Tool::Tag && tagSel_ != -1) tagSel_ = -1;
        else if (tool_ != Tool::None) SetTool(Tool::None);
        else if (hasRoi_) hasRoi_ = false;  // (before the statistics: they are of the whole image again)
        else if (measure_ != Tool::None) SetMeasure(Tool::None);
        else if (batch_ && !batch_->cancel) CancelBatch();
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

namespace {
constexpr uint32_t Bit(ZoomIn z) { return 1u << uint32_t(z); }
constexpr uint32_t kPixelSteps = Bit(ZoomIn::Values) | Bit(ZoomIn::Grid) | Bit(ZoomIn::Nearest);
}

void App::ApplyZoomIn()
{
    const ZoomIn z = settings_.zoomIn;
    view_.values = z == ZoomIn::Values;
    view_.grid = z <= ZoomIn::Grid;
    view_.inFilter = (Bit(z) & kPixelSteps) ? ZoomFilter::Nearest : z == ZoomIn::Linear ? ZoomFilter::Linear : settings_.smoothFilter;
}

void App::TakeZoomIn(ZoomIn step)
{
    settings_.zoomIn = step;
    ZoomIn* const at = std::find(std::begin(usedZoomIn_), std::end(usedZoomIn_), step);
    std::rotate(std::begin(usedZoomIn_), at, at + 1);
    ApplyZoomIn();
}

void App::SetZoomIn(ZoomIn step)
{
    TakeZoomIn(step);
    Remember(L"zoom-in");
    std::wstring what = std::wstring(L"Zoomed in: ") + ZoomInLabel(step);
    if (step == ZoomIn::Smooth) what += std::wstring(L", ") + FilterLabel(view_.inFilter);
    if (step == ZoomIn::Upscaled) what += settings_.upscale != UpscaleMode::Off ? L", from 150 % up" : L" (off in Settings > View)";
    Toast(what, 1200);
    UpscaleStep(true);
    Invalidate();
}

// What Smooth is made with, and to that step to see it; Upscaled stays, enlarged with it.
void App::SetSmoothFilter(ZoomFilter f)
{
    settings_.smoothFilter = f;
    Remember(L"smooth-filter");
    if (settings_.zoomIn != ZoomIn::Upscaled) return SetZoomIn(ZoomIn::Smooth);
    ApplyZoomIn();
    Toast(std::wstring(L"Zoomed in: Upscaled, ") + FilterLabel(f), 1200);
    Invalidate();
}

// G and Shift+G: the steps in their order, and round; without Upscaling not that one.
void App::StepZoomIn(int by)
{
    const int n = int(kZoomInCount) - (settings_.upscale != UpscaleMode::Off ? 0 : 1), at = std::min(int(settings_.zoomIn), n - 1);
    SetZoomIn(ZoomIn((at + by + n) % n));
}

ZoomIn App::LastZoomIn(uint32_t of) const
{
    for (const ZoomIn z : usedZoomIn_)
        if (Bit(z) & of) return z;
    return ZoomIn::Smooth;
}

// S: between smooth and hard pixels, of what is on screen: zoomed out the zoom filter, else the step.
void App::SmoothOrPixels()
{
    if (view_.zoom < 1) SetFilter(view_.filter == ZoomFilter::Nearest ? lastSmooth_ : ZoomFilter::Nearest);
    else SetZoomIn(Bit(settings_.zoomIn) & kPixelSteps ? LastZoomIn(~kPixelSteps) : ZoomIn::Nearest);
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

void App::SetGpuDecode(bool on)
{
    settings_.gpuDecode = on;
    loader_.SetGpuDecode(on);
    Remember(L"gpu-decode");
    if (on && swapReady_) WarmUpGpuDecode();
    Toast(on ? L"GPU codec on: JPEG 2000 and JPEG decode on the GPU, .jph saves straight from GPU memory"
             : L"GPU codec off: JPEG 2000 and JPEG decode on the CPU, .jph saves with OpenJPH", 2200);
    Invalidate();
}

void App::SetRawDevelop(bool on)
{
    settings_.rawDevelop = on;
    loader_.SetRawDevelop(on);
    Remember(L"raw-develop");
    // On, a camera RAW on screen as its embedded picture: developed now (the loader dropped that picture), the picture
    // shown while it develops. Off: what is on screen stays, developed or not.
    if (on && ShowsEmbeddedRaw()) {
        shown_.reset();
        loader_.Request({CurrentSource()});
    }
    Toast(on ? L"Develop RAW on: camera RAW files are developed (their embedded picture first)"
             : L"Develop RAW off: camera RAW files show the camera's embedded picture (those developed stay)", 2200);
    Invalidate();
}

void App::SetCameraColor(bool on)
{
    settings_.cameraColor = on;
    Remember(L"camera-color");
    loader_.SetCameraColor(on);
    // A camera RAW developed on screen: developed again (the loader dropped it), shown when it is ready.
    const ImagePtr& shown = original_ ? original_ : image_;
    if (shown && (shown->decoder == "LibRaw (GPU Bayer)" || shown->decoder == "LibRaw (GPU X-Trans)")) {
        shown_.reset();
        loader_.Request({CurrentSource()});
    }
    Toast(on ? L"Camera colour on: developed RAWs take their colour and tone from the camera's own picture"
             : L"Camera colour off: developed RAWs in LibRaw's neutral colour", 2000);
    Invalidate();
}

bool App::ShowsEmbeddedRaw() const
{
    const ImagePtr& shown = original_ ? original_ : image_;
    return shown && shown->decoder == "LibRaw (embedded picture)" && !currentPath_.empty() && IsRawFileName(currentPath_);
}

void App::RedevelopRaw()
{
    if (!ShowsEmbeddedRaw()) {
        const bool raw = image_ && !currentPath_.empty() && IsRawFileName(currentPath_);
        Toast(raw ? L"Redevelop RAW: this RAW is developed already" : L"Redevelop RAW: not a camera RAW", 1500);
        return;
    }
    loader_.DevelopRaw(CurrentSource());
    shown_.reset();
    loader_.Request({CurrentSource()});
    Toast(L"Developing the camera RAW", 1500);
    Invalidate();
}

void App::SetToolBar(ToolBarMode mode)
{
    settings_.toolBar = mode;
    slider_.toolsHeld = false;
    if (!ToolBarShown()) toolHot_ = -1;
    Remember(L"tool-bar");
    static const wchar_t* const kEdgeWords[4] = {L"left", L"right", L"top", L"bottom"};
    if (mode == ToolBarMode::On) Toast(L"Tool icons shown", 900);
    else Toast(std::wstring(L"Tool icons at the pointer: rest it at the window's ") + kEdgeWords[uint32_t(settings_.toolBarEdge)] + L" edge", 2200);
    Invalidate();
}

void App::SetLayoutEdge(int which, Edge e)
{
    if (which < 0 || which > 2 || settings_.PartEdge(which) == e) return;
    // An edge each: the part that had it takes the edge this one leaves.
    const int other = settings_.PutEdge(which, e);
    toolHot_ = barHot_ = -1;
    browse_.hotRow = -1;
    EndSliderDrag();
    Remember(kLayoutKeys[which]);
    if (other >= 0) Remember(kLayoutKeys[other]);
    static const wchar_t* const kEdgeWords[4] = {L"left", L"right", L"top", L"bottom"};
    std::wstring said = std::wstring(kLayoutParts[which]) + L" at the " + kEdgeWords[uint32_t(e)];
    if (other >= 0) {
        std::wstring part = kLayoutParts[other];
        part[0] = wchar_t(std::towlower(part[0]));
        said += L"  \u00B7  the " + part + L" moved to the " + kEdgeWords[uint32_t(settings_.PartEdge(other))];
    }
    if (which == 0 || other == 0)  // the icon bar moved: the colour map's bar too
        said += L"  \u00B7  the colour map's bar at the " + std::wstring(kEdgeWords[uint32_t(Opposite(settings_.toolBarEdge))]);
    Toast(said, 2200);
    Invalidate();
}

void App::SetSliderHover(bool on)
{
    settings_.sliderHover = on;
    Remember(L"slider-hover");
    Toast(on ? L"Sliders at the pointer: rest it at a slider's edge" : L"Sliders at the pointer off: their keys bring them", 1800);
    Invalidate();
}

void App::SetPointTags(bool on)
{
    settings_.pointTags = on;
    Remember(L"point-tags");
    const std::vector<XmpTag>* tags = ShownTags();
    const size_t n = tags ? tags->size() : 0;
    std::wstring what = on ? L"Point tags and focus points shown" : L"Point tags and focus points hidden: D (the tags' tool) still shows them";
    const bool af = FocusListed();
    if (n || af) what += L"  \u00B7  " + (af ? std::wstring(n ? L"AF and " : L"AF") : std::wstring()) + (n ? std::to_wstring(n) + (n == 1 ? L" tag" : L" tags") : L"") + L" on this image";
    if (on && !n && !af) what += L"  \u00B7  none on this image";
    Toast(what, 1600);
    if (!TagsShown()) tagHot_ = -1;
    Invalidate();
}

// The window and midtones on screen become the lock (lockApplied_: this image is drawn with them, as it is).
void App::CaptureStretchLock()
{
    if (!image_) return;
    lock_.on = true;
    std::copy(view_.lo, view_.lo + 4, lock_.lo);
    std::copy(view_.hi, view_.hi + 4, lock_.hi);
    std::copy(view_.mid, view_.mid + 3, lock_.mid);
    lock_.colorManage = view_.colorManage;
    lock_.type = image_->type;
    lock_.nominal = image_->NominalMax();
    lock_.guessed = image_->depthGuessed;
    lock_.gray = image_->isGray;
    lock_.stf = view_.Stretched() || (ShownStretch() == Stretching::Stf && !stretchFlat_);
    lock_.byHand = false;
    lock_.inverted = image_->inverted;
    lockApplied_ = true;
}

void App::NextBand()
{
    const BandOp op = image_ ? BandOpOf(image_->bandPick) : BandOp::Pick;
    if (op == BandOp::Formula) {  // band maths: back from it
        SetBands(0);
        return;
    }
    if (!image_ || image_->bandCount < 2) {
        Toast(L"Bands: not a multi-band TIFF", 1500);
        return;
    }
    // the file's own way, then band 1, 2 ... n, then the file's own way again
    const uint32_t pick = image_->bandPick, n = image_->bandCount;
    if (op != BandOp::Pick) {  // a complex picture's phase, dB ...: of the next band
        const uint32_t b = std::max(1u, pick & 0xFF) + 1;
        SetBands(PackOp(op, b > n ? 1 : b));
        return;
    }
    const bool single = pick && !(pick >> 8 & 0xFF);
    const uint32_t next = single ? (pick & 0xFF) + 1 : 1;
    SetBands(next > n ? 0 : PackBands(next));
}

void App::SetBands(uint32_t bands)
{
    const BandOp op = BandOpOf(bands);
    const bool complexOp = op == BandOp::Db || op == BandOp::Phase || op == BandOp::Intensity;
    if (op != BandOp::Pick && !(image_ && (complexOp ? image_->complexSamples : image_->mathBands > 0))) {
        Toast(complexOp ? L"dB, phase, intensity: a TIFF of complex samples only" : L"Band maths: not a TIFF of bands", 2000);
        return;
    }
    bands_ = bands;
    loader_.SetBands(bands);
    if (op != BandOp::Pick || (image_ && BandOpOf(image_->bandPick) != BandOp::Pick)) {
        Log("bands %s", op == BandOp::Pick ? "the file's own" : BandPickText(bands).c_str());
        bandsAsked_ = op != BandOp::Pick;  // (what became of it: SayBands)
        if (!currentPath_.empty()) {
            shown_.reset();
            loader_.Request({CurrentSource()});
        }
        if (!bandsAsked_) Toast(image_->complexSamples ? L"Complex samples: amplitude" : L"Bands: the file's own", 1500);
        Invalidate();
        return;
    }
    Log("bands %u,%u,%u", bands & 0xFF, bands >> 8 & 0xFF, bands >> 16 & 0xFF);
    std::wstring what = L"Bands: the file's own";
    if (const uint32_t b1 = bands & 0xFF; b1) {
        const uint32_t b2 = bands >> 8 & 0xFF, b3 = bands >> 16 & 0xFF;
        what = b2 ? L"Bands " + std::to_wstring(b1) + L", " + std::to_wstring(b2) + L", " + std::to_wstring(b3) + L" as RGB"
                  : L"Band " + std::to_wstring(b1);
        if (image_ && image_->bandCount) what += L" of " + std::to_wstring(image_->bandCount);
        if (!b2 && image_ && image_->geo && b1 <= image_->geo->bands.size() && !image_->geo->bands[b1 - 1].name.empty())
            what += L"  \u00B7  " + image_->geo->bands[b1 - 1].name;
    }
    // On screen: decoded again (the loader dropped it), shown when it is ready.
    if (image_ && image_->bandCount > 1 && !currentPath_.empty()) {
        shown_.reset();
        loader_.Request({CurrentSource()});
    }
    Toast(what, 1500);
    Invalidate();
}

bool App::BandsLeftOut() const
{
    const Image* i = original_ ? original_.get() : image_.get();
    return i && (BandOpOf(i->bandPick) != BandOp::Pick || i->complexSamples || i->bandCount > i->srcChannels);
}

void App::SayBands(const Image& img)
{
    bandsAsked_ = false;
    const BandOp op = BandOpOf(bands_), got = BandOpOf(img.bandPick);
    if (got != BandOp::Pick) {
        std::wstring t = Utf8ToWide(BandPickText(img.bandPick));
        if (op == BandOp::Index) t += L"  \u00B7  " + Utf8ToWide(IndexInfo(BandIndex((bands_ & 0xFF) - 1)).what);
        if (got == BandOp::Db || got == BandOp::Phase || got == BandOp::Intensity) t = L"Complex samples: " + t;
        Toast(t, 2500);
        return;
    }
    if (op == BandOp::Index) {
        const BandIndexInfo& i = IndexInfo(BandIndex((bands_ & 0xFF) - 1));
        Toast(Utf8ToWide(Format("%s: this file does not say which bands are %s and %s  \xC2\xB7  Band maths (Alt+B) takes a formula", i.name,
                                RoleName(i.a), RoleName(i.b))), 4000);
    } else if (const auto f = BandFormulaOf(bands_)) {
        const uint32_t most = *std::max_element(f->Bands().begin(), f->Bands().end()) + 1;
        Toast(Utf8ToWide(Format("%s: there is no band %u here, the file has %u", f->Text().c_str(), most, img.mathBands)), 3000);
    }
}

// View > Bands > Band maths (Alt+B): a formula of the bands b1, b2 ...
void App::AskBandMaths()
{
    if (!image_ || !image_->mathBands) {
        Toast(L"Band maths: not a TIFF of bands", 1500);
        return;
    }
    std::wstring text;
    if (const auto f = BandFormulaOf(image_->bandPick)) text = Utf8ToWide(f->Text());
    if (!AskFormula(hwnd_, image_->mathBands, text)) return;
    std::string err;
    const uint32_t pick = BandFormulaPick(WideToUtf8(text), err);
    if (!pick) return;  // (the dialog took it: it can be read)
    RememberFormula(Utf8ToWide(BandFormulaOf(pick)->Text()));
    SetBands(pick);
}

void App::SetBayer(int pattern)
{
    bayerOn_ = true;
    bayerPattern_ = pattern;
    loader_.SetBayer(BayerOption());
    std::wstring what = pattern ? L"Bayer pattern " + Utf8ToWide(BayerName(pattern)) + L", in place of the file's"
                                : std::wstring(L"Bayer pattern: the file's");
    // FITS on screen: decoded again (the loader dropped it), shown when it is ready.
    if (image_ && AstroImage(*image_) && !currentPath_.empty()) {
        shown_.reset();
        loader_.Request({CurrentSource()});
        if (image_->cfa.empty() && pattern == 0) what += L"  \u00B7  this image is not a Bayer frame";
        // A grey frame given a pattern is seen as the sites it now has (Ctrl+5), as a camera RAW's would be:
        // Ctrl+0 shows its colours.
        if (pattern != 0 && !image_->debayered && view_.cfa == 0) {
            view_.channelMode = 0;
            view_.cfa = 1;
            what += view_.zoom < 0.999 ? L"  \u00B7  CFA: the sites show from 100% up" : L"  \u00B7  CFA";
        }
    }
    Toast(what, 1500);
    Invalidate();
}

void App::SetLensCorrection(bool on)
{
    settings_.lensCorrection = on;
    Remember(L"lens-correction");
    loader_.SetLens(on);
    // A camera RAW on screen: decoded again (the loader dropped it), shown when it is ready.
    if (image_ && !currentPath_.empty() && IsRawFileName(currentPath_)) {
        shown_.reset();
        loader_.Request({CurrentSource()});
    }
    // Develop RAW off: RAWs show the camera's own picture, which the camera corrected (the option is for developed ones).
    if (!settings_.rawDevelop)
        Toast(on ? L"Lens correction on, for developed RAWs (Develop RAW is off: the camera's own picture is shown)"
                 : L"Lens correction off, for developed RAWs (Develop RAW is off: the camera's own picture is shown)", 2200);
    else
        Toast(on ? L"Lens correction on: camera RAWs straightened as the camera straightens its JPEG"
                 : L"Lens correction off: camera RAWs as the lens drew them", 1800);
    Invalidate();
}

// A: the auto stretch on and off. One set by hand (the colour bar's ends) goes back to auto; one set by hand on
// another kind of image is dropped too. Locked (Ctrl+Shift+A), the new state is fitted to this image and becomes what is
// locked.
void App::ToggleAutoStretch()
{
    if (image_ && !StretchView()) {  // (ShownStretch: a colour picture is not stretched)
        Toast(kStretchGrayOnly, 2200);
        return;
    }
    const bool byHand = lock_.on && lock_.byHand, locked = lock_.on && !lock_.byHand;
    lock_.on = lock_.byHand = false;
    bool& on = StretchOn();
    on = byHand && lockApplied_ ? true : !on;
    FitStretch();
    if (locked) CaptureStretchLock();
    Toast(L"Stretch: " + StretchText() + (locked ? L", locked" : L""), 1100);
    Invalidate();
}

// View > Colour map > Auto: which auto stretch A turns on, kept in Deneb.ini (auto-stretch). An image shown in it is
// fitted again.
void App::SetStretchKind(bool stf)
{
    if (settings_.stretchStf == stf) return;
    settings_.stretchStf = stf;
    Remember(L"auto-stretch");
    if (!lockApplied_) FitStretch();
    else loader_.SetAutoStretch(astroStretchOn_ && stf, stretchOn_ && stf);
    Toast(stf ? L"Auto stretch (A): STF, the screen transfer of astronomy programs" : L"Auto stretch (A): min..max", 1300);
    Invalidate();
}

void App::SetStretchLock(bool on)
{
    if (on) {
        if (!image_) return;
        if (!StretchView()) {
            Toast(kStretchGrayOnly, 2200);
            return;
        }
        CaptureStretchLock();
        Toast(L"Stretch locked: the next images are shown through this one (Ctrl+Shift+A unlocks)", 1800);
    } else {
        lock_.on = lock_.byHand = false;
        FitStretch();
        Toast(L"Stretch unlocked: each image fitted again", 1300);
    }
    Invalidate();
}

// The program Q opens files in: an .exe picked in the Open dialog, kept as [External] editor in Deneb.ini.
bool App::ChooseExternalEditor()
{
    if (!comInit_) comInit_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    const COMDLG_FILTERSPEC types[] = {{L"Programs", L"*.exe"}, {L"All files", L"*.*"}};
    dlg->SetFileTypes(2, types);
    dlg->SetTitle(L"The program Q opens images in (external editor)");
    dlg->SetOkButtonLabel(L"Use");
    IShellItem* folder = nullptr;
    if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_ProgramFiles, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder)))) {
        dlg->SetDefaultFolder(folder);
        folder->Release();
    }
    std::wstring exe, now, nowArgs;
    SplitEditor(ExternalEditor(), now, nowArgs);
    if (!now.empty()) {  // the one set: its folder, its name
        IShellItem* at = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(DirectoryOf(now).c_str(), nullptr, IID_PPV_ARGS(&at)))) {
            dlg->SetFolder(at);
            at->Release();
        }
        dlg->SetFileName(FileNameOf(now).c_str());
    }
    if (SUCCEEDED(dlg->Show(hwnd_))) {
        IShellItem* item = nullptr;
        PWSTR out = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &out))) {
            exe = out;
            CoTaskMemFree(out);
        }
        if (item) item->Release();
    }
    dlg->Release();
    if (exe.empty()) return false;
    SetExternalEditor(exe);
    Toast(L"External editor: " + EditorName(L"\"" + exe + L"\"") + L"  (Deneb.ini [External] editor)", 2500);
    return true;
}

void App::SetColorManagement(bool on)
{
    settings_.colorManagement = on;
    Remember(L"color-management");
    UpdateColorConversion();
    Toast(on ? L"Colour management on: images in the monitor's colours" : L"Colour management off: images drawn as stored", 2000);
    Invalidate();
}

// The monitor as colour management sees it. A shot is a file: sRGB, or the profile --display-profile names,
// whatever the monitor here has.
void App::ReadDisplayColor()
{
    displayColorRead_ = true;
    if (!shot_.out.empty()) displayColor_ = DisplayColorFromFile(shot_.displayProfile, ParseMonitorColors(shot_.displayColors));
    else
        displayColor_ = QueryDisplayColor(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST),
                                          !shot_.displayProfile.empty() ? shot_.displayProfile : DisplayProfileOverride(),
                                          settings_.monitorColors);
    TakeForcedDisplay();
    LogDisplayColor("");
}

void App::TakeForcedDisplay()
{
    if (!shot_.managedDisplay) return;
    displayColor_.windowsManages = true;
    displayColor_.mode = shot_.hdrPeak > 0 ? L"HDR" : L"Auto colour management";
    displayColor_.icc.Clear();
    displayColor_.key = "srgb";
}

void App::DisplayColorHere()
{
    if (!displayColorRead_ && colorPrep_.valid()) TakeColorPrep();
    if (!displayColorRead_) ReadDisplayColor();
}

void App::LogDisplayColor(const char* how) const
{
    if (LogEnabled())
        Log("display colour %ls %ls: profile %ls (%ls)%s%ls -> %s%s", displayColor_.device.c_str(), displayColor_.mode.c_str(),
            displayColor_.path.empty() ? L"none" : displayColor_.path.c_str(), displayColor_.name.c_str(),
            displayColor_.note.empty() ? "" : ", ", displayColor_.note.c_str(), displayColor_.icc.empty() ? "sRGB" : "that profile", how);
}

namespace {
ColorProfile CopyProfile(const ColorProfile& p)
{
    ColorProfile c;
    if (!p.icc.empty()) {
        c.icc.Resize(p.icc.size());
        std::memcpy(c.icc.data(), p.icc.data(), p.icc.size());
    }
    c.primaries = p.primaries;
    c.transfer = p.transfer;
    c.name = p.name;
    c.from = p.from;
    c.key = p.key;
    return c;
}
} // namespace

void App::StartColorPrep()
{
    if (colorPrep_.valid() || displayColorRead_) return;
    const HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    std::wstring overridePath = DisplayProfileOverride();
    const bool convert = settings_.colorManagement && image_;
    ColorProfile src = convert ? CopyProfile(imageProfile_) : ColorProfile{};
    colorPrep_ = std::async(std::launch::async, [mon, overridePath = std::move(overridePath), colors = settings_.monitorColors, convert,
                                                 src = std::move(src)] {
        ColorPrep p;
        const double t0 = NowMs();
        p.monitor = mon;
        p.display = QueryDisplayColor(mon, overridePath, colors);
        p.displayMs = NowMs() - t0;
        if (convert && src.key != p.display.key) {
            p.key = src.key + "|" + p.display.key;
            p.conv = ColorConversion::Make(src, p.display, p.error);
            p.convMs = NowMs() - t0 - p.displayMs;
        }
        return p;
    });
}

bool App::ColorReady() const
{
    return displayColorRead_ || (colorPrep_.valid() && colorPrep_.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
}

void App::TakeColorPrep()
{
    ColorPrep p = colorPrep_.get();  // done long since, as a rule: the GPU takes some 200 ms to start
    if (p.monitor != MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST)) return;  // the window has moved on: read again
    displayColor_ = std::move(p.display);
    displayColorRead_ = true;
    TakeForcedDisplay();
    LogDisplayColor(Format(" (read beside the first frame, %.1f ms)", p.displayMs).c_str());
    if (p.key.empty()) return;
    for (const ColorConversionMade& m : colorConvs_)
        if (m.key == p.key) return;
    if (LogEnabled())
        Log("colour %s: %s in %.1f ms (beside the first frame)", p.key.c_str(),
            p.conv ? (p.conv->matrix ? "matrix" : "table") : p.error.empty() ? "the same, drawn as stored" : p.error.c_str(), p.convMs);
    colorConvs_.push_back({p.key, p.conv, p.error});
    if (colorConvs_.size() > 8) colorConvs_.erase(colorConvs_.begin());
}

// The conversion of the image on screen to the monitor, made when the image's profile or the monitor's changes (a
// few kept: going back and forth between files makes none twice).
void App::UpdateColorConversion()
{
    DisplayColorHere();
    const DisplayColor& target = renderer_.Output().wide ? wideDisplay_ : displayColor_;
    // An HDR / BT.2020 image on a monitor whose colours are not sRGB's: the shader's transform keeps BT.2020 (sRGB
    // would clip the colours the monitor has beyond it) and the table takes it to the monitor. On an sRGB one, and
    // with colour management off, as before: to sRGB, drawn as such.
    if (image_ && image_->color.Managed()) {
        const bool wide = ManagedWide(target);
        if (wide != imageProfileWide_) {
            imageProfile_ = ImageProfile(*image_, wide);
            imageProfileWide_ = wide;
        }
    }
    std::string key;
    if (settings_.colorManagement && image_) key = imageProfile_.key + "|" + target.key;
    if (key == colorConvKey_) return;
    colorConvKey_ = key;
    colorConv_.reset();
    colorConvError_.clear();
    if (key.empty() || imageProfile_.key == target.key) return;
    colorConv_ = ConversionFor(imageProfile_, target, colorConvError_);
}

bool App::ManagedWide(const DisplayColor& target)
{
    if (!settings_.colorManagement || renderer_.Output().hdr || target.key == "srgb") return false;
    ColorProfile srgb;
    srgb.key = "srgb";
    std::string err;
    return target.scRgb || ConversionFor(srgb, target, err) != nullptr;
}

std::shared_ptr<const ColorConversion> App::SrgbConversion()
{
    if (!renderer_.Output().wide) return colorConv_;
    std::string err;
    return image_->color.Managed() ? nullptr : ConversionFor(imageProfile_, displayColor_, err);
}

std::shared_ptr<const ColorConversion> App::ConversionFor(const ColorProfile& src, const DisplayColor& dst, std::string& err)
{
    const std::string key = src.key + "|" + dst.key;
    for (const ColorConversionMade& m : colorConvs_)
        if (m.key == key) {
            err = m.error;
            return m.conv;
        }
    const double t0 = NowMs();
    std::shared_ptr<const ColorConversion> conv = ColorConversion::Make(src, dst, err);
    Log("colour %ls -> %ls: %s in %.1f ms", src.name.c_str(), dst.icc.empty() ? L"sRGB" : dst.name.c_str(),
        conv ? (conv->matrix ? "matrix" : "table") : err.empty() ? "the same, drawn as stored" : err.c_str(), NowMs() - t0);
    colorConvs_.push_back({key, conv, err});
    if (colorConvs_.size() > 8) colorConvs_.erase(colorConvs_.begin());
    return conv;
}

// The info panel's colour lines: the image's profile, the monitor, the profile converted to, and what is done, with
// what the image's red, green and blue are sent to the monitor as.
//   Profile   sRGB IEC61966-2.1  (ICC profile)
//   Monitor   PA32UCR  (\\.\DISPLAY2)   10-bit   ACM off   HDR off
//   Display   Display P3  (DisplayP3.icc), 132% of sRGB
//   Colour    GPU, lcms2 relative colorimetric + BPC (matrix)
//             red -> 234 51 35   green -> 117 251 76   blue -> 0 0 245
std::wstring App::ColorText() const
{
    std::wstring s = L"Profile   " + imageProfile_.name + L"  (" + imageProfile_.from + L")\n";
    if (!settings_.colorManagement) return s + L"Colour    off (Config), as stored\n";
    const DisplayColor& d = displayColor_;
    const bool wide = renderer_.Output().wide;  // in the monitor's own colours, handed to Windows in scRGB
    if (shot_.out.empty() && !d.device.empty())
        s += L"Monitor   " + (d.monitor.empty() ? d.device : d.monitor + L"  (" + d.device + L")") + L"   " +
             (d.support.empty() ? d.mode : d.support) + L"\n";
    const std::wstring file = FileNameOf(d.path);
    std::wstring target;
    if (wide) target = wideDisplay_.name;
    else if (!shot_.out.empty() && d.icc.empty()) target = L"sRGB (shot)";
    else if (d.windowsManages) target = L"sRGB (Windows converts)";
    else if (d.path.empty() && !d.name.empty())  // (Settings > Colour > Monitor colours)
        target = (d.note.empty() ? d.name : L"sRGB (" + d.name + L": " + d.note + L")") + L"  (Config)";
    else if (!d.icc.empty()) target = d.name.empty() || d.name == file ? file : d.name + L"  (" + file + L")";
    else if (!d.note.empty()) target = L"sRGB (" + file + L": " + d.note + L")";
    else target = L"sRGB (no monitor profile)";
    wchar_t buf[160];
    const DisplayColor& shown = wide ? wideDisplay_ : d;
    if (!shown.icc.empty() && shown.gamut > 0 && std::fabs(shown.gamut - 1) >= 0.03) {  // its gamut's area in CIE xy
        swprintf(buf, std::size(buf), L", %.0f%% of sRGB", shown.gamut * 100);
        target += buf;
    }
    s += L"Display   " + target + L"\n";
    // What is done, as the shader does it (Renderer::DrawTiles).
    const Image& img = *image_;
    const bool falseColor = (view_.colorMap != 0 || view_.relief) && (img.srcChannels <= 2 || view_.channelMode != 0);
    const std::wstring windows = L"Windows (" + d.mode + L")";
    std::wstring what;
    if (renderer_.Output().hdr) what = L"Windows (HDR output)";
    else if (view_.channelMode != 0 || falseColor) what = L"none (channel or colour map shown)";
    else if (img.color.Managed() && !view_.colorManage) what = L"none (raw signal, L)";
    else if (!colorConvError_.empty()) what = L"none (" + W(colorConvError_) + L")";
    else if (!colorConv_) what = d.windowsManages ? windows : imageProfile_.key == d.key ? L"none, as stored (same profile)" : L"none, as stored (same colours)";
    else {
        what = std::wstring(L"GPU, lcms2 relative colorimetric + BPC (") + (colorConv_->matrix ? L"matrix)" : L"table)") +
               (wide ? L", scRGB, then " + windows : d.windowsManages ? L", then " + windows : L"");
        // What the image's primaries (or grays) are sent as. Not for an HDR image, converted after tone mapping.
        if (!img.color.Managed()) {
            const bool gray = img.srcChannels <= 2;
            static const int kGray[3] = {64, 128, 192};
            static const wchar_t* const kNames[3] = {L"red", L"green", L"blue"};
            const auto q = [](float v) { return int(std::lround(v * 255)); };
            std::wstring line;
            for (int i = 0; i < 3; ++i) {
                const float* out = colorConv_->sample[i];
                if (gray) swprintf(buf, std::size(buf), L"%sgray %d -> %d %d %d", i ? L"   " : L"", kGray[i], q(out[0]), q(out[1]), q(out[2]));
                else swprintf(buf, std::size(buf), L"%s%s -> %d %d %d", i ? L"   " : L"", kNames[i], q(out[0]), q(out[1]), q(out[2]));
                line += buf;
            }
            what += L"\n          " + line;
        }
    }
    s += L"Colour    " + what + L"\n";
    // Colours beyond the monitor's: of an HDR / BT.2020 image the brightness by its transform, the rest by the conversion.
    const bool managed = img.color.Managed() && view_.colorManage;
    if (renderer_.Output().hdr || img.srcChannels <= 2 || view_.channelMode != 0 || falseColor || !(managed || (colorConv_ && (colorConv_->clipped || colorConv_->most.On()))))
        return s;
    if (!settings_.fitGamut) return s + L"Gamut     colours beyond the display's clipped (Config)\n";
    GamutFit fit = renderer_.DrawnFit();
    if (managed) {
        const GamutFit own = MakeColorTransform(img, renderer_.Output(), imageProfileWide_).fit;
        fit.low = std::max(fit.low, own.low);
        fit.high = std::max(fit.high, own.high);
    }
    if (colorConv_ && !colorConv_->matrix) return s + L"Gamut     colours beyond the display's as the profile's tables have them\n";
    if (!fit.On()) return s + L"Gamut     every colour within the display's\n";
    std::wstring beyond;
    if (fit.low > 1) {
        swprintf(buf, std::size(buf), L"%.0f%% more saturated", (fit.low - 1) * 100);
        beyond = buf;
    }
    if (fit.high > 1) {
        swprintf(buf, std::size(buf), L"%s%.0f%% brighter", beyond.empty() ? L"" : L" and ", (fit.high - 1) * 100);
        beyond += buf;
    }
    return s + L"Gamut     colours up to " + beyond + L" than the display's, fitted in\n";
}

void App::SetConfirmDelete(bool on)
{
    settings_.confirmDelete = on;
    Remember(L"confirm-delete");
    Toast(on ? L"Delete asks before moving a file to the Recycle Bin" : L"Delete moves files to the Recycle Bin without asking", 1500);
}

void App::SetRememberPosition(bool on)
{
    settings_.rememberPosition = on;
    Remember(L"remember-position");
    Toast(on ? L"The window opens where the last one was closed" : L"The window opens in the middle of the screen", 1500);
}

void App::SetResizeOnNext(bool on)
{
    settings_.resizeOnNext = on;
    Remember(L"resize-window-on-next");
    Toast(on ? L"Next / Previous size the window to the image" : L"Next / Previous leave the window's size", 1500);
}

// Preferences stick as soon as they change, from a key or the menu; only the changed key is written.
void App::Remember(const wchar_t* key)
{
    settings_.filter = view_.filter;
    settings_.info = showInfo_;
    settings_.statusPanel = showStatus_;
    settings_.background = background_;
    settings_.wheelStep = wheelStep_;
    if (shot_.out.empty()) settings_.Save(key);
}

std::vector<KeyCommand> App::WindowKeyCommands()
{
    // Every item is a command whose keys deneb_keys.ini names ([section] item=keys); the menu shows the first one.
    // [Config] and its parts are the settings a key can be given; they are changed in deneb_config, no menu has them.
    static const wchar_t kFilterSec[] = L"Config/Zoom filter", kBackgroundSec[] = L"Config/Background", kColorMapSec[] = L"View/Colour map";
    std::vector<KeyCommand> cmds;
    // Open, Reload and Save were keys of [Instance] before the File menu: their keys move here.
    cmds.push_back({IDM_OPEN, L"File", L"&Load ...", L"^O", L"Instance", L"Open"});
    cmds.push_back({IDM_RELOAD, L"File", L"&Reload", L"F5", L"Instance", L"Reload"});
    cmds.push_back({IDM_RENAME, L"File", L"Re&name ...", L"F2"});
    cmds.push_back({IDM_MOVE_TO, L"File", L"&Move to ...", L"F7"});
    cmds.push_back({IDM_COPY_TO, L"File", L"&Copy to ...", L"F8"});
    cmds.push_back({IDM_MOVE_LAST, L"File", L"Move to the las&t folder", L"+F7"});
    cmds.push_back({IDM_COPY_LAST, L"File", L"Copy to the last f&older", L"+F8"});
    // The file itself, as Explorer's Ctrl+C puts it: pasted into a folder, a mail or a chat. (Ctrl+C: the pixels.)
    cmds.push_back({IDM_COPY_FILE, L"File", L"Copy &file to the clipboard", L"!C"});
    cmds.push_back({IDM_SHOW_IN_EXPLORER, L"File", L"Show in &Explorer", L"^E"});
    // Q was a key of [Instance] before the File menu had it: its keys move here.
    cmds.push_back({IDM_OPEN_EXTERNAL, L"File", L"Open in e&xternal editor", L"Q", L"Instance", L"Open in external editor"});
    cmds.push_back({IDM_SAVE, L"File", L"&Save", L"^S", L"Instance", L"Save"});
    // Save resized as (Ctrl+Shift+R) was an item of its own until 1.8.6: the size is asked in Save as now, which has the
    // keys of both (LoadKeys moves the second's to it).
    cmds.push_back({IDM_SAVE_AS, L"File", L"Save &as ...", L"^+S, ^+R"});
    // F9 was Batch > Convert's until 1.7.15, free since: what it did to the images picked in the browse list is Save
    // to's now, with more done to them.
    cmds.push_back({IDM_SAVE_TO, L"File", L"Sa&ve to ...", L"F9"});
    static const wchar_t* const kRatingLabels[kRatingItems] = {L"&No rating", L"&1 star", L"&2 stars", L"&3 stars", L"&4 stars",
                                                               L"&5 stars", L"&Rejected"};
    // Alt+0..5: Ctrl+0..5 were theirs a while (as XnView has them), and are the channels' again.
    static const wchar_t* const kRatingKeys[kRatingItems] = {L"!0", L"!1", L"!2", L"!3", L"!4", L"!5", L""};
    static const wchar_t* const kRatingWas[kRatingItems] = {L"^0", L"^1", L"^2", L"^3", L"^4", L"^5", L""};
    for (uint32_t i = 0; i < kRatingItems; ++i)
        cmds.push_back({IDM_RATING + 16 * i, L"File/Rating", kRatingLabels[i], kRatingKeys[i], {}, {}, kRatingWas[i]});
    // Alt+6..9: Lightroom's 6..9 for red, yellow, green, blue, beside the rating's Alt+0..5.
    static const wchar_t* const kLabelLabels[kLabelItems] = {L"&No label", L"&Red", L"&Yellow", L"&Green", L"&Blue", L"&Purple"};
    static const wchar_t* const kLabelKeys[kLabelItems] = {L"", L"!6", L"!7", L"!8", L"!9", L""};
    for (uint32_t i = 0; i < kLabelItems; ++i) cmds.push_back({IDM_LABEL + 16 * i, L"File/Label", kLabelLabels[i], kLabelKeys[i]});
    cmds.push_back({IDM_FIT, L"View", L"Fi&t to window", L"F"});
    cmds.push_back({IDM_FIT_WIDTH, L"View", L"Fit to wi&dth", L"W"});
    cmds.push_back({IDM_FIT_WINDOW, L"View", L"Fit &window to image", L"+F"});
    cmds.push_back({IDM_RESET_ZOOM, L"View", L"Reset &zoom", L"0, Numpad0"});
    cmds.push_back({IDM_ACTUAL, L"View", L"&100%", L"1"});
    cmds.push_back({IDM_FULLSCREEN, L"View", L"F&ull screen", L"F11, Enter"});
    cmds.push_back({IDM_ROTATE_CW, L"View", L"&Rotate clockwise", L"R"});
    cmds.push_back({IDM_ROTATE_CCW, L"View", L"Rotate &counter-clockwise", L"+R"});
    cmds.push_back({IDM_FLIP_H, L"View", L"Flip &horizontal", L"M"});
    cmds.push_back({IDM_FLIP_V, L"View", L"Flip &vertical", L"+M"});
    static const wchar_t* const kZoomInItems[kZoomInCount] = {L"Grid and &values", L"&Grid", L"&Nearest neighbour", L"&Linear", L"&Smooth", L"&Upscaled"};
    for (uint32_t i = 0; i < kZoomInCount; ++i)
        if (ZoomIn(i) != ZoomIn::Upscaled || UpscalerInstalled())
            cmds.push_back({IDM_ZOOMED_IN + 16 * i, L"View/Zoomed in", kZoomInItems[i], ZoomIn(i) == ZoomIn::Upscaled ? L"U" : L""});
    for (uint32_t i = 0; i < kSmoothCount; ++i)
        cmds.push_back({IDM_SMOOTH_FILTER + 16 * i, L"View/Zoomed in", std::wstring(L"Smooth: ") + FilterLabel(kSmoothFilters[i]), L""});
    // The grid (G) and the pixel values (V) were on or off each until they were steps of this: the grid's keys move here.
    cmds.push_back({IDM_ZOOMED_NEXT, L"View/Zoomed in", L"Ne&xt step", L"G", L"View", L"Pixel grid"});
    cmds.push_back({IDM_ZOOMED_PREV, L"View/Zoomed in", L"&Previous step", L"+G"});
    // The two panels were items of Config until the right-click menu (which has no Config): keys written there move here.
    cmds.push_back({IDM_INFO, L"View", L"&Info panel", L"I", L"Config", L"Info panel"});
    cmds.push_back({IDM_STATUS, L"View", L"&Status panel", L"Tab", L"Config", L"Status panel"});
    cmds.push_back({IDM_NAVIGATOR, L"View", L"&Navigator", L"Z"});
    cmds.push_back({IDM_CONTINUOUS, L"View", L"Continuous &frames", L"V"});
    static const wchar_t* const kNextFrameItems[] = {L"&Left", L"&Right", L"&Above", L"&Below"};  // as Edge has them
    for (const Edge e : {Edge::Bottom, Edge::Right, Edge::Top, Edge::Left})
        cmds.push_back({IDM_NEXT_FRAME + 16 * uint32_t(e), L"View/Next frame", kNextFrameItems[uint32_t(e)], L""});
    cmds.push_back({kTitleBarCommand, L"View", L"Title ba&r", L"+Tab"});
    cmds.push_back({IDM_SHOW_TAGS, L"View", L"Show point &tags and focus points", L"^+D", {}, {}, L"+D"});  // Shift+D: Pan right's now
    cmds.push_back({IDM_LENS, L"View", L"L&ens correction (camera RAW)", L"+L"});
    cmds.push_back({IDM_REDEVELOP, L"View", L"Re&develop RAW", L""});
    // The colour maps and their bar were items of View itself: keys written there move to the submenu.
    static const wchar_t* const kColorMapItems[kColorMapCount] = {L"&Gray", L"&Viridis", L"&Inferno", L"&Log helix", L"&Terrain"};
    static const wchar_t* const kColorMapWas[3] = {L"Colour map: Gray", L"Colour map: Viridis", L"Colour map: Inferno"};
    for (uint32_t i = 0; i < kColorMapCount; ++i)
        if (i < 3) cmds.push_back({ColorMapId(i), kColorMapSec, kColorMapItems[i], L"", L"View", kColorMapWas[i]});
        else cmds.push_back({ColorMapId(i), kColorMapSec, kColorMapItems[i], L""});
    cmds.push_back({IDM_RELIEF, kColorMapSec, L"Shaded &relief", L"!R"});
    static const wchar_t* const kReliefItems[kReliefHeights] = {L"&Auto", L"&1\u00D7 (as they are)", L"&2\u00D7", L"&5\u00D7", L"1&0\u00D7"};
    for (uint32_t i = 0; i < kReliefHeights; ++i) cmds.push_back({IDM_RELIEF_HEIGHT + 16 * i, L"View/Relief height", kReliefItems[i], L""});
    cmds.push_back({IDM_BANDS_OWN, L"View/Bands", L"The file's &own bands", L""});
    for (uint32_t i = 0; i < kBandIndexCount; ++i) {
        static const wchar_t* const kKeys[kBandIndexCount] = {L"&NDVI", L"ND&WI", L"ND&MI", L"MNDW&I", L"N&BR"};
        cmds.push_back({IDM_BAND_INDEX + 16 * i, L"View/Bands", std::wstring(kKeys[i]) + L" (" + Utf8ToWide(IndexInfo(BandIndex(i)).what) + L")", L""});
    }
    cmds.push_back({IDM_BAND_MATHS, L"View/Bands", L"Band ma&ths ...", L"!B"});
    static const wchar_t* const kComplexItems[kComplexCount] = {L"Complex: &amplitude", L"Complex: &dB", L"Complex: &phase", L"Complex: int&ensity"};
    for (uint32_t i = 0; i < kComplexCount; ++i) cmds.push_back({IDM_COMPLEX + 16 * i, L"View/Bands", kComplexItems[i], L""});
    // The display stretch, how the values meet the colour map, was View > Auto levels and Lock levels, and A
    // [Instance] Levels (until 1.7.2): their keys move here. (L was A's own before the horizontal profile took it.)
    cmds.push_back({IDM_AUTO_STRETCH, kColorMapSec, L"&Auto stretch", L"A", L"Instance", L"Levels", L"L"});
    cmds.push_back({IDM_STRETCH_STF, kColorMapSec, L"Auto: &STF (astronomy)", L"", L"View/Auto levels", L"Stretch"});
    cmds.push_back({IDM_STRETCH_MINMAX, kColorMapSec, L"Auto: m&in..max", L"", L"View/Auto levels", L"Min..max"});
    cmds.push_back({IDM_LOCK_STRETCH, kColorMapSec, L"&Lock stretch", L"^+A", L"View", L"Lock levels", L"+A"});  // Shift+A: Pan left's
    cmds.push_back({IDM_COLOR_BAR, kColorMapSec, L"&Display colour map", L"", L"View", L"Display colour map"});
    static const wchar_t* const kToolItems[kToolCount] = {L"&Brightness / Contrast", L"&Tone levels", L"&RGB / Hue / Saturation", L"&Curves"};
    const wchar_t* const kToolKeys[kToolCount] = {L"B", L"H, X", UpscalerInstalled() ? L"J" : L"J, U", L"C"};
    // RGB balance (J) and Hue / Saturation (U) were two panels until 1.7.2: one now, with the keys of both (LoadKeys
    // moves the second's to the first); where upscaling is installed, U is the upscaled view's. Highlights / Shadows (H) and Exposure / Gamma (X)
    // the same, as the tone levels.
    const wchar_t* const kToolKeysWas[kToolCount] = {L"", L"", UpscalerInstalled() ? L"J, U" : L"", L""};
    static const wchar_t* const kToolWas[kToolCount] = {L"", L"Highlights / Shadows", L"RGB balance", L""};
    for (uint32_t i = 0; i < kToolCount; ++i)
        cmds.push_back({IDM_TOOL + 16 * i, L"Adjust", kToolItems[i], kToolKeys[i], *kToolWas[i] ? L"Adjust" : L"", kToolWas[i], kToolKeysWas[i]});
    // Auto colour and Clear were keys of [Instance] before the Adjust menu: their keys move here.
    cmds.push_back({IDM_AUTO_COLOR, L"Adjust", L"&Auto colour", L"T", L"Instance", L"Auto colour"});
    cmds.push_back({IDM_FITS_AUTO_COLOR, L"Adjust", L"Auto colour on &open (colour FITS)", L""});
    cmds.push_back({IDM_CLEAR_ADJUST, L"Adjust", L"C&lear all colour adjustments", L"^R", L"Instance", L"Clear adjustments"});
    cmds.push_back({IDM_COLOUR_STATE, L"Adjust", L"&Original / none / current", L"+Backtick"});
    cmds.push_back({IDM_QUICK_COLOR, L"Adjust", L"&Quick colour apply", L"E"});
    cmds.push_back({IDM_PRESETS, L"Adjust", L"Colour &presets", L"+E"});  // the submenu's title; its key, that menu alone
    cmds.push_back({IDM_PRESET_SAVE, L"Adjust", L"&Save as colour preset ...", L"^+E"});  // (a key of its own: +E loads)
    cmds.push_back({IDM_CLEAR_XMP_COLOR, L"Adjust", L"Clear colour &edit in the XMP", L""});
    static const wchar_t* const kMeasureItems[kMeasureCount] = {L"&Horizontal profile", L"&Vertical profile", L"&Region statistics"};
    static const wchar_t* const kMeasureKeys[kMeasureCount] = {L"L", L"K", L"N"};
    for (uint32_t i = 0; i < kMeasureCount; ++i) cmds.push_back({IDM_MEASURE + 16 * i, L"Measure", kMeasureItems[i], kMeasureKeys[i]});
    cmds.push_back({IDM_TAGS, L"Measure", L"Point &tags", L"D"});
    // Choose external editor (File), View adjust tools (Adjust) and the Bayer pattern (View) went to [Config], their keys
    // with them, while a menu of that name had them. The Bayer pattern is in View again; its lines stay there.
    cmds.push_back({IDM_CHOOSE_EDITOR, L"Config", L"C&hoose external editor ...", L"", L"File", L"Choose external editor ..."});
    cmds.push_back({IDM_TOOL_BAR, L"Config", L"&View adjust tools", L"", L"Adjust", L"View adjust tools"});
    static const wchar_t* const kEdgeItems[4] = {L"&Left", L"&Right", L"&Top", L"&Bottom"};
    for (uint32_t p = 0; p < 3; ++p)
        for (uint32_t e = 0; e < 4; ++e)
            cmds.push_back({IDM_LAYOUT_EDGE[p] + 16 * e, L"Config/Layout/" + std::wstring(kLayoutParts[p]), kEdgeItems[e], L""});
    cmds.push_back({IDM_SLIDER_HOVER, L"Config/Layout", L"Sliders at the &pointer (rest it at their edge)", L""});
    static const wchar_t* const kBayerItems_[kBayerItems] = {L"&From the file", L"RGGB", L"GRBG", L"GBRG", L"BGGR"};
    for (uint32_t i = 0; i < kBayerItems; ++i)
        cmds.push_back({IDM_BAYER + 16 * i, L"Config/Bayer pattern", kBayerItems_[i], L"", L"View/Bayer pattern", i ? kBayerItems_[i] : L"From the file"});
    cmds.push_back({IDM_GPU_DECODE, L"Config", L"GPU &codec (JPEG 2000 decode + save)", L""});
    cmds.push_back({IDM_RAW_DEVELOP, L"Config", L"Develop &RAW (off: the camera's embedded picture)", L""});
    cmds.push_back({IDM_CAMERA_COLOR, L"Config", L"Camera co&lour for RAW (matched to its own picture)", L""});
    cmds.push_back({IDM_CONFIRM_DELETE, L"Config", L"&Ask before deleting", L""});
    cmds.push_back({IDM_COLOR_MANAGEMENT, L"Config", L"Colour &management (the monitor's profile)", L""});
    cmds.push_back({IDM_EXPLORER_BADGE, L"Config", L"&Explorer badge (EXIF, point tags)", L""});
    cmds.push_back({IDM_REMEMBER_POS, L"Config", L"Remember window posi&tion", L""});
    cmds.push_back({IDM_FIT_UPSCALE, L"Config", L"Enlarge s&mall images to the window", L""});
    cmds.push_back({IDM_RESIZE_ON_NEXT, L"Config", L"Resize window to image on &Next / Previous", L""});
    cmds.push_back({IDM_INPUT_3D, L"Config", L"&3D mouse", L""});
    cmds.push_back({IDM_INPUT_JOY, L"Config", L"&Joystick / gamepad", L""});
    cmds.push_back({IDM_SETTINGS, L"Config", L"Se&ttings ...", L""});
    cmds.push_back({IDM_RELOAD_CONFIG, L"Config", L"Rel&oad config", L""});
    for (uint32_t i = 0; i < kFilterCount; ++i)
        cmds.push_back({IDM_FILTER + 16 * i, kFilterSec, L"&" + std::wstring(FilterLabel(ZoomFilter(i))), i == 0 ? L"S" : L""});
    for (uint32_t i = 0; i < kBackgroundCount; ++i)
        cmds.push_back({IDM_BACKGROUND + 16 * i, kBackgroundSec, L"&" + std::wstring(BackgroundLabel(Background(i))), L""});
    // H no longer opens the help (F1 does), nor / (play / pause, 1.6.1): a file still holding the old defaults gives
    // them up.
    cmds.push_back({IDM_HELP, L"Menu", L"&Help", L"F1", L"Menu", L"Help: all keys", L"F1, H, Slash|F1, Slash"});
    cmds.push_back({IDM_ABOUT, L"Menu", L"&About Deneb", L""});
    for (const InstanceKey& k : kInstanceKeys)
        cmds.push_back({k.id, L"Instance", k.name, k.keys, *k.wasName ? L"Instance" : L"", k.wasName, k.was});
    return cmds;
}

int App::ListKeys()
{
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) return 1;
    std::wstring text;
    for (const std::vector<KeyCommand>& list : {WindowKeyCommands(), BrowseKeyCommands()})
        for (const KeyCommand& c : list) text += c.section + L'\t' + Keymap::ItemName(c.label) + L'\t' + c.defaults + L"\r\n";
    const std::string utf8 = WideToUtf8(text);
    DWORD wrote = 0;
    return WriteFile(out, utf8.data(), DWORD(utf8.size()), &wrote, nullptr) && wrote == utf8.size() ? 0 : 1;
}

void App::LoadKeys()
{
    // 1.6.2: the wheel became keys, on the items it does. A file from before (no Fine zoom in yet) gets them added to
    // those items once, whatever the items hold, so its wheel goes on as it was; after that the lines are the user's.
    if (!Keymap::Has(L"Instance", L"Fine zoom in")) {
        Keymap::AddKeys(L"Instance", L"Zoom in", L"WheelUp");
        Keymap::AddKeys(L"Instance", L"Zoom out", L"WheelDown");
        Keymap::AddKeys(L"Instance", L"Previous image", L"+WheelUp");
        Keymap::AddKeys(L"Instance", L"Next image", L"+WheelDown");
    }
    Keymap::Drop(L"View", L"Debayer");  // View > Debayer (Shift+B) until 1.6.1: Ctrl+6 shows a Bayer frame raw now
    // C cycled the channels before it became the curve (held): Ctrl+0..4 pick them.
    Keymap::Drop(L"Instance", L"Next channel");
    Keymap::Drop(L"Instance", L"Previous channel");
    // 1.7.2: RGB balance and Hue / Saturation one panel, its item what RGB balance's was (WindowKeyCommands): the keys
    // of Hue / Saturation go with them.
    Keymap::Merge(L"Adjust", L"Hue / Saturation", L"RGB balance");
    // Highlights / Shadows (H) and Exposure / Gamma (X) were two squares until 1.7.2: one strip now, the tone levels,
    // with the keys of both (its item was the first's).
    Keymap::Merge(L"Adjust", L"Exposure / Gamma", L"Highlights / Shadows");
    // Save resized as until 1.8.6: Save as asks the size now.
    Keymap::Merge(L"File", L"Save resized as ...", L"Save as ...");
    Keymap::Rename(L"View", L"Show point tags", L"Show point tags and focus points");  // one switch for both since 1.8.7
    // Batch > Convert (F9) until 1.7.15, the rest of the Batch menu until 1.7.17, when Copy to and Move to lost their
    // Format box too: they take the files as they are, and Save to (F9) makes new ones of the images picked in the
    // browse list, converted, the colour edit their XMP kept in the pixels, in a size. Esc still stops a job. The
    // section goes from the file, its keys with it.
    Keymap::DropSection(L"Batch");
    Keymap::Drop(L"View", L"Pixel values");  // V: a step of View > Zoomed in now, on G as the grid is
    // Upscaling was installed and is not any more: its item goes, and U is the colour circle's again.
    if (!UpscalerInstalled() && Keymap::Has(L"View/Zoomed in", L"Upscaled")) {
        Keymap::Drop(L"View/Zoomed in", L"Upscaled");
        Keymap::AddKeys(L"Adjust", L"RGB / Hue / Saturation", L"U");
    }
    keymap_.Load(WindowKeyCommands());
    LoadBrowseKeys();
    // [Mouse] RButton: ROI (a right drag selects, the default) or Menu (a right click on the image opens the menu).
    rButtonMenu_ = _wcsnicmp(Keymap::Value(L"Mouse", L"RButton", L"ROI").c_str(), L"Menu", 4) == 0;
}

void App::BuildWindowMenu()
{
    HMENU sys = GetSystemMenu(hwnd_, FALSE);
    if (!sys || fileMenu_) return;
    LoadKeys();
    auto item = [&](HMENU menu, UINT id) { AppendMenuW(menu, MF_STRING, id, keymap_.MenuText(id).c_str()); };

    fileMenu_ = CreatePopupMenu();
    item(fileMenu_, IDM_OPEN);
    item(fileMenu_, IDM_RELOAD);
    item(fileMenu_, IDM_RENAME);
    item(fileMenu_, IDM_MOVE_TO);
    item(fileMenu_, IDM_COPY_TO);
    item(fileMenu_, IDM_MOVE_LAST);
    item(fileMenu_, IDM_COPY_LAST);
    item(fileMenu_, IDM_COPY_FILE);
    item(fileMenu_, IDM_SHOW_IN_EXPLORER);
    item(fileMenu_, IDM_OPEN_EXTERNAL);
    ratingMenu_ = CreatePopupMenu();
    for (uint32_t i = 0; i < kRatingItems; ++i) {
        if (i == kRatingItems - 1) AppendMenuW(ratingMenu_, MF_SEPARATOR, 0, nullptr);
        item(ratingMenu_, IDM_RATING + 16 * i);
    }
    AppendMenuW(fileMenu_, MF_POPUP, UINT_PTR(ratingMenu_), L"Ra&ting");
    labelMenu_ = CreatePopupMenu();
    for (uint32_t i = 0; i < kLabelItems; ++i) {
        if (i == 1) AppendMenuW(labelMenu_, MF_SEPARATOR, 0, nullptr);
        item(labelMenu_, IDM_LABEL + 16 * i);
    }
    AppendMenuW(fileMenu_, MF_POPUP, UINT_PTR(labelMenu_), L"&Label");
    AppendMenuW(fileMenu_, MF_SEPARATOR, 0, nullptr);
    item(fileMenu_, IDM_SAVE);
    item(fileMenu_, IDM_SAVE_AS);
    item(fileMenu_, IDM_SAVE_TO);
    viewMenu_ = CreatePopupMenu();
    item(viewMenu_, IDM_FIT);
    item(viewMenu_, IDM_FIT_WIDTH);
    item(viewMenu_, IDM_FIT_WINDOW);
    item(viewMenu_, IDM_RESET_ZOOM);
    item(viewMenu_, IDM_ACTUAL);
    item(viewMenu_, IDM_FULLSCREEN);
    AppendMenuW(viewMenu_, MF_SEPARATOR, 0, nullptr);
    item(viewMenu_, IDM_ROTATE_CW);
    item(viewMenu_, IDM_ROTATE_CCW);
    item(viewMenu_, IDM_FLIP_H);
    item(viewMenu_, IDM_FLIP_V);
    AppendMenuW(viewMenu_, MF_SEPARATOR, 0, nullptr);
    zoomInMenu_ = CreatePopupMenu();
    for (uint32_t i = 0; i < kZoomInCount; ++i)
        if (ZoomIn(i) != ZoomIn::Upscaled || UpscalerInstalled()) item(zoomInMenu_, IDM_ZOOMED_IN + 16 * i);
    AppendMenuW(zoomInMenu_, MF_SEPARATOR, 0, nullptr);
    for (uint32_t i = 0; i < kSmoothCount; ++i) item(zoomInMenu_, IDM_SMOOTH_FILTER + 16 * i);
    AppendMenuW(zoomInMenu_, MF_SEPARATOR, 0, nullptr);
    item(zoomInMenu_, IDM_ZOOMED_NEXT);
    item(zoomInMenu_, IDM_ZOOMED_PREV);
    AppendMenuW(viewMenu_, MF_POPUP, UINT_PTR(zoomInMenu_), L"Z&oomed in");
    item(viewMenu_, IDM_INFO);
    item(viewMenu_, IDM_STATUS);
    item(viewMenu_, IDM_NAVIGATOR);
    item(viewMenu_, IDM_CONTINUOUS);
    nextFrameMenu_ = CreatePopupMenu();
    for (const Edge e : {Edge::Bottom, Edge::Right, Edge::Top, Edge::Left}) item(nextFrameMenu_, IDM_NEXT_FRAME + 16 * uint32_t(e));
    AppendMenuW(viewMenu_, MF_POPUP, UINT_PTR(nextFrameMenu_), L"Next frame &joined at");
    item(viewMenu_, kTitleBarCommand);
    colorMapMenu_ = CreatePopupMenu();
    // The colour maps, the stretch that takes the values over them and their bar (where the stretch is set by hand).
    for (uint32_t i = 0; i < kColorMapCount; ++i) item(colorMapMenu_, ColorMapId(i));
    AppendMenuW(colorMapMenu_, MF_SEPARATOR, 0, nullptr);
    reliefMenu_ = CreatePopupMenu();
    for (uint32_t i = 0; i < kReliefHeights; ++i) item(reliefMenu_, IDM_RELIEF_HEIGHT + 16 * i);
    item(colorMapMenu_, IDM_RELIEF);
    AppendMenuW(colorMapMenu_, MF_POPUP, UINT_PTR(reliefMenu_), L"Relief &height");
    AppendMenuW(colorMapMenu_, MF_SEPARATOR, 0, nullptr);
    item(colorMapMenu_, IDM_AUTO_STRETCH);
    item(colorMapMenu_, IDM_STRETCH_STF);
    item(colorMapMenu_, IDM_STRETCH_MINMAX);
    item(colorMapMenu_, IDM_LOCK_STRETCH);
    AppendMenuW(colorMapMenu_, MF_SEPARATOR, 0, nullptr);
    item(colorMapMenu_, IDM_COLOR_BAR);
    AppendMenuW(viewMenu_, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(viewMenu_, MF_POPUP, UINT_PTR(colorMapMenu_), L"Colour &map");
    bandsMenu_ = CreatePopupMenu();
    item(bandsMenu_, IDM_BANDS_OWN);
    AppendMenuW(bandsMenu_, MF_SEPARATOR, 0, nullptr);
    for (uint32_t i = 0; i < kBandIndexCount; ++i) item(bandsMenu_, IDM_BAND_INDEX + 16 * i);
    item(bandsMenu_, IDM_BAND_MATHS);
    AppendMenuW(bandsMenu_, MF_SEPARATOR, 0, nullptr);
    for (uint32_t i = 0; i < kComplexCount; ++i) item(bandsMenu_, IDM_COMPLEX + 16 * i);
    AppendMenuW(viewMenu_, MF_POPUP, UINT_PTR(bandsMenu_), L"&Bands (GeoTIFF)");
    bayerMenu_ = CreatePopupMenu();
    for (uint32_t i = 0; i < kBayerItems; ++i) {
        if (i == 1) AppendMenuW(bayerMenu_, MF_SEPARATOR, 0, nullptr);
        item(bayerMenu_, IDM_BAYER + 16 * i);
    }
    AppendMenuW(viewMenu_, MF_POPUP, UINT_PTR(bayerMenu_), L"Bayer &pattern (FITS)");
    item(viewMenu_, IDM_SHOW_TAGS);
    AppendMenuW(viewMenu_, MF_SEPARATOR, 0, nullptr);
    item(viewMenu_, IDM_LENS);
    item(viewMenu_, IDM_REDEVELOP);
    adjustMenu_ = CreatePopupMenu();
    for (uint32_t i = 0; i < kToolCount; ++i) item(adjustMenu_, IDM_TOOL + 16 * i);
    AppendMenuW(adjustMenu_, MF_SEPARATOR, 0, nullptr);
    item(adjustMenu_, IDM_AUTO_COLOR);
    item(adjustMenu_, IDM_CLEAR_ADJUST);
    item(adjustMenu_, IDM_COLOUR_STATE);
    AppendMenuW(adjustMenu_, MF_SEPARATOR, 0, nullptr);
    item(adjustMenu_, IDM_QUICK_COLOR);
    presetMenu_ = CreatePopupMenu();  // filled as a menu opens (SyncPresetMenu)
    AppendMenuW(adjustMenu_, MF_POPUP, UINT_PTR(presetMenu_), keymap_.MenuText(IDM_PRESETS).c_str());
    item(adjustMenu_, IDM_CLEAR_XMP_COLOR);
    measureMenu_ = CreatePopupMenu();
    for (uint32_t i = 0; i < kMeasureCount; ++i) item(measureMenu_, IDM_MEASURE + 16 * i);
    AppendMenuW(measureMenu_, MF_SEPARATOR, 0, nullptr);
    item(measureMenu_, IDM_TAGS);
    AppendMenuW(sys, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(sys, MF_POPUP, UINT_PTR(fileMenu_), L"&File");
    AppendMenuW(sys, MF_POPUP, UINT_PTR(viewMenu_), L"&View");
    AppendMenuW(sys, MF_POPUP, UINT_PTR(adjustMenu_), L"A&djust");  // A is About's
    AppendMenuW(sys, MF_POPUP, UINT_PTR(measureMenu_), L"M&easure");  // M is Move's
    AppendMenuW(sys, MF_SEPARATOR, 0, nullptr);
    item(sys, IDM_SETTINGS);  // T: S is Size's. What is set once and left is there, not in a menu
    item(sys, IDM_HELP);
    item(sys, IDM_ABOUT);
    // The Menu key's menu, and a right click's (RButton=Menu): the same submenus as the window menu's, all but
    // Settings, help and About. Its items run as the window menu's do.
    popupMenu_ = CreatePopupMenu();
    AppendMenuW(popupMenu_, MF_POPUP, UINT_PTR(fileMenu_), L"&File");
    AppendMenuW(popupMenu_, MF_POPUP, UINT_PTR(viewMenu_), L"&View");
    AppendMenuW(popupMenu_, MF_POPUP, UINT_PTR(adjustMenu_), L"A&djust");
    AppendMenuW(popupMenu_, MF_POPUP, UINT_PTR(measureMenu_), L"&Measure");
}

// The Menu key's menu, or a right click's, at p (client coordinates). Its items run as the window menu's do.
void App::ShowPopupMenu(POINT p)
{
    if (!popupMenu_) return;
    EndNoAdjust();  // the menu takes its key-up
    SyncWindowMenu();
    ClientToScreen(hwnd_, &p);
    const UINT id = UINT(TrackPopupMenuEx(popupMenu_, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, p.x, p.y, hwnd_, nullptr));
    if (id) OnWindowMenu(id);
    Invalidate();  // the hover state the menu took away
}

// Adjust > Colour presets alone, at p or (above) over it: Shift+E, the classic panel's Presets.
void App::ShowPresetMenu(POINT p, bool above)
{
    if (!presetMenu_) return;
    EndNoAdjust();  // the menu takes its key-up
    SyncWindowMenu();
    ClientToScreen(hwnd_, &p);
    const UINT id = UINT(TrackPopupMenuEx(presetMenu_, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | (above ? TPM_BOTTOMALIGN : 0), p.x, p.y,
                                          hwnd_, nullptr));
    if (id) OnWindowMenu(id);
    Invalidate();
}

void App::SyncWindowMenu()
{
    if (!fileMenu_) return;
    EnableMenuItem(adjustMenu_, IDM_QUICK_COLOR, MF_BYCOMMAND | (QuickColor().Empty() ? MF_GRAYED : MF_ENABLED));
    SyncPresetMenu(presetMenu_, {IDM_PRESET, IDM_PRESET_DELETE, IDM_PRESET_SAVE, IDM_PRESET_FOLDER});
    CheckMenuRadioItem(zoomInMenu_, IDM_ZOOMED_IN, IDM_ZOOMED_IN + 16 * (kZoomInCount - 1), IDM_ZOOMED_IN + 16 * uint32_t(settings_.zoomIn), MF_BYCOMMAND);
    for (uint32_t i = 0; i < kSmoothCount; ++i)
        if (kSmoothFilters[i] == settings_.smoothFilter)
            CheckMenuRadioItem(zoomInMenu_, IDM_SMOOTH_FILTER, IDM_SMOOTH_FILTER + 16 * (kSmoothCount - 1), IDM_SMOOTH_FILTER + 16 * i, MF_BYCOMMAND);
    EnableMenuItem(zoomInMenu_, IDM_UPSCALED, MF_BYCOMMAND | (settings_.upscale != UpscaleMode::Off ? MF_ENABLED : MF_GRAYED));
    CheckMenuItem(viewMenu_, IDM_INFO, MF_BYCOMMAND | (showInfo_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(viewMenu_, IDM_STATUS, MF_BYCOMMAND | (showStatus_ ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(viewMenu_, IDM_NAVIGATOR, MF_BYCOMMAND | (settings_.navigator ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(viewMenu_, IDM_CONTINUOUS, MF_BYCOMMAND | (settings_.continuous ? MF_CHECKED : MF_UNCHECKED));
    {  // Fit to width: what it fits to now
        std::wstring text = keymap_.MenuText(IDM_FIT_WIDTH);
        if (const size_t at = text.find(L"wi&dth"); FitsHeight() && at != std::wstring::npos) text.replace(at, 6, L"hei&ght");
        ModifyMenuW(viewMenu_, IDM_FIT_WIDTH, MF_BYCOMMAND | MF_STRING, IDM_FIT_WIDTH, text.c_str());
    }
    CheckMenuRadioItem(nextFrameMenu_, IDM_NEXT_FRAME, IDM_NEXT_FRAME + 16 * 3, IDM_NEXT_FRAME + 16 * uint32_t(settings_.nextFrame), MF_BYCOMMAND);
    CheckMenuItem(viewMenu_, kTitleBarCommand, MF_BYCOMMAND | (settings_.titleBar ? MF_CHECKED : MF_UNCHECKED));
    EnableMenuItem(viewMenu_, IDM_FIT_WINDOW, MF_BYCOMMAND | (image_ && !fullscreen_ ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(viewMenu_, IDM_REDEVELOP, MF_BYCOMMAND | (ShowsEmbeddedRaw() ? MF_ENABLED : MF_GRAYED));
    {  // Open in external editor: the program's name in the item, "..." while none is set (it is asked for then)
        std::wstring name = EditorName(ExternalEditor()), text = keymap_.MenuText(IDM_OPEN_EXTERNAL);
        for (size_t at = 0; (at = name.find(L'&', at)) != std::wstring::npos; at += 2) name.insert(at, 1, L'&');
        const size_t tab = text.find(L'\t');
        text.insert(tab == std::wstring::npos ? text.size() : tab, name.empty() ? L" ..." : L": " + name);
        ModifyMenuW(fileMenu_, IDM_OPEN_EXTERNAL, MF_BYCOMMAND | MF_STRING | (currentPath_.empty() ? MF_GRAYED : MF_ENABLED),
                    IDM_OPEN_EXTERNAL, text.c_str());
    }
    for (uint32_t i = 0; i < kColorMapCount; ++i)  // their ids are not one run: one at a time
        if (i == view_.colorMap) CheckMenuRadioItem(colorMapMenu_, ColorMapId(i), ColorMapId(i), ColorMapId(i), MF_BYCOMMAND);
        else CheckMenuItem(colorMapMenu_, ColorMapId(i), MF_BYCOMMAND | MF_UNCHECKED);
    CheckMenuItem(colorMapMenu_, IDM_RELIEF, MF_BYCOMMAND | (view_.relief ? MF_CHECKED : MF_UNCHECKED));
    EnableMenuItem(colorMapMenu_, IDM_RELIEF, MF_BYCOMMAND | (image_ && !GrayView() && !view_.relief ? MF_GRAYED : MF_ENABLED));
    for (uint32_t i = 0; i < kReliefHeights; ++i)
        if (view_.reliefFactor == kReliefFactors[i])
            CheckMenuRadioItem(reliefMenu_, IDM_RELIEF_HEIGHT, IDM_RELIEF_HEIGHT + 16 * (kReliefHeights - 1), IDM_RELIEF_HEIGHT + 16 * i, MF_BYCOMMAND);
    {
        const uint32_t pick = image_ ? image_->bandPick : 0;
        const auto f = BandFormulaOf(pick);
        const bool math = image_ && image_->mathBands > 0, cplx = image_ && image_->complexSamples;
        const auto say = [&](UINT id, bool on, bool can) {
            CheckMenuItem(bandsMenu_, id, MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED));
            EnableMenuItem(bandsMenu_, id, MF_BYCOMMAND | (can ? MF_ENABLED : MF_GRAYED));
        };
        say(IDM_BANDS_OWN, math && !pick, math);
        for (uint32_t i = 0; i < kBandIndexCount; ++i)
            say(IDM_BAND_INDEX + 16 * i, f && f->Name() == IndexInfo(BandIndex(i)).name, image_ && image_->bandCount > 1 && !cplx);
        say(IDM_BAND_MATHS, f && f->Name().empty(), math);
        for (uint32_t i = 0; i < kComplexCount; ++i) say(IDM_COMPLEX + 16 * i, cplx && !f && BandOpOf(pick) == kComplexOps[i], cplx);
    }
    CheckMenuItem(colorMapMenu_, IDM_COLOR_BAR, MF_BYCOMMAND | (colorBar_ ? MF_CHECKED : MF_UNCHECKED));
    for (uint32_t i = 0; i < kToolCount; ++i) {
        const UINT id = IDM_TOOL + 16 * i;
        CheckMenuItem(adjustMenu_, id, MF_BYCOMMAND | (int(tool_) == int(i) + 1 ? MF_CHECKED : MF_UNCHECKED));
        EnableMenuItem(adjustMenu_, id, MF_BYCOMMAND | (ToolUsable(Tool(i + 1), false) ? MF_ENABLED : MF_GRAYED));
    }
    CheckMenuItem(viewMenu_, IDM_SHOW_TAGS, MF_BYCOMMAND | (settings_.pointTags ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(colorMapMenu_, IDM_AUTO_STRETCH, MF_BYCOMMAND | (StretchMode() != Stretching::Full ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuRadioItem(colorMapMenu_, IDM_STRETCH_STF, IDM_STRETCH_MINMAX, settings_.stretchStf ? IDM_STRETCH_STF : IDM_STRETCH_MINMAX, MF_BYCOMMAND);
    CheckMenuItem(colorMapMenu_, IDM_LOCK_STRETCH, MF_BYCOMMAND | (lock_.on ? MF_CHECKED : MF_UNCHECKED));
    {
        // A colour picture is not stretched (ShownStretch): A dimmed, Ctrl+Shift+A too but to unlock.
        const bool colour = image_ && !StretchView();
        EnableMenuItem(colorMapMenu_, IDM_AUTO_STRETCH, MF_BYCOMMAND | (colour ? MF_GRAYED : MF_ENABLED));
        EnableMenuItem(colorMapMenu_, IDM_LOCK_STRETCH, MF_BYCOMMAND | (colour && !lock_.on ? MF_GRAYED : MF_ENABLED));
    }
    CheckMenuItem(viewMenu_, IDM_LENS, MF_BYCOMMAND | (settings_.lensCorrection ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuRadioItem(bayerMenu_, IDM_BAYER, IDM_BAYER + 16 * (kBayerItems - 1), IDM_BAYER + 16 * uint32_t(bayerPattern_), MF_BYCOMMAND);
    for (uint32_t i = 0; i < kMeasureCount; ++i)
        CheckMenuItem(measureMenu_, IDM_MEASURE + 16 * i, MF_BYCOMMAND | (int(measure_) == int(Tool::ProfileH) + int(i) ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(measureMenu_, IDM_TAGS, MF_BYCOMMAND | (measure_ == Tool::Tag ? MF_CHECKED : MF_UNCHECKED));
    // Nothing on screen yet (or only its preview while it decodes): nothing to save or read again.
    const bool saveable = image_ && !Decoding();
    EnableMenuItem(fileMenu_, IDM_RELOAD, MF_BYCOMMAND | (currentPath_.empty() ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(fileMenu_, IDM_RENAME, MF_BYCOMMAND | (currentPath_.empty() ? MF_GRAYED : MF_ENABLED));
    // Move / Copy to the last folder: its name in the item ("Move to the last folder: _reject").
    const RecentFolders recent = LoadRecentFolders();
    for (const bool move : {true, false}) {
        const UINT id = move ? IDM_MOVE_LAST : IDM_COPY_LAST;
        std::wstring folder = move ? recent.move : recent.copy, text = keymap_.MenuText(id);
        if (folder.empty() && !recent.folders.empty()) folder = recent.folders.front();
        if (!folder.empty()) {
            std::wstring shown = FileNameOf(folder).empty() ? folder : FileNameOf(folder);
            for (size_t at = 0; (at = shown.find(L'&', at)) != std::wstring::npos; at += 2) shown.insert(at, 1, L'&');
            const size_t tab = text.find(L'\t');
            text.insert(tab == std::wstring::npos ? text.size() : tab, L": " + shown);
        }
        ModifyMenuW(fileMenu_, id, MF_BYCOMMAND | MF_STRING | (currentPath_.empty() ? MF_GRAYED : MF_ENABLED), id, text.c_str());
    }
    EnableMenuItem(fileMenu_, IDM_MOVE_TO, MF_BYCOMMAND | (currentPath_.empty() ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(fileMenu_, IDM_COPY_TO, MF_BYCOMMAND | (currentPath_.empty() ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(fileMenu_, IDM_SAVE, MF_BYCOMMAND | (saveable ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(fileMenu_, IDM_SAVE_AS, MF_BYCOMMAND | (saveable ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(fileMenu_, IDM_SAVE_TO, MF_BYCOMMAND | (currentPath_.empty() ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(fileMenu_, IDM_SHOW_IN_EXPLORER, MF_BYCOMMAND | (currentPath_.empty() ? MF_GRAYED : MF_ENABLED));
    EnableMenuItem(fileMenu_, IDM_COPY_FILE, MF_BYCOMMAND | (currentPath_.empty() ? MF_GRAYED : MF_ENABLED));
    const FileXmp* fx = image_ && !currentPath_.empty() ? XmpOf(ShownFile()) : nullptr;
    const int rating = fx ? fx->rating : 0;
    CheckMenuRadioItem(ratingMenu_, IDM_RATING, IDM_RATING + 16 * (kRatingItems - 1), IDM_RATING + 16 * uint32_t(rating < 0 ? 6 : rating), MF_BYCOMMAND);
    for (uint32_t i = 0; i < kRatingItems; ++i)
        EnableMenuItem(ratingMenu_, IDM_RATING + 16 * i, MF_BYCOMMAND | (image_ && !currentPath_.empty() ? MF_ENABLED : MF_GRAYED));
    uint32_t label = 0;
    for (uint32_t i = 1; i < kLabelItems && fx; ++i)
        if (!_wcsicmp(fx->label.c_str(), kLabelNames[i])) label = i;
    CheckMenuRadioItem(labelMenu_, IDM_LABEL, IDM_LABEL + 16 * (kLabelItems - 1), IDM_LABEL + 16 * label, MF_BYCOMMAND);
    for (uint32_t i = 0; i < kLabelItems; ++i)
        EnableMenuItem(labelMenu_, IDM_LABEL + 16 * i, MF_BYCOMMAND | (image_ && !currentPath_.empty() ? MF_ENABLED : MF_GRAYED));
}

bool App::OnWindowMenu(UINT id)
{
    if (id >= IDM_FILTER && id < IDM_FILTER + 16 * kFilterCount) SetFilter(ZoomFilter((id - IDM_FILTER) / 16));
    else if (id >= IDM_ZOOMED_IN && id < IDM_ZOOMED_IN + 16 * kZoomInCount) SetZoomIn(ZoomIn((id - IDM_ZOOMED_IN) / 16));
    else if (id >= IDM_SMOOTH_FILTER && id < IDM_SMOOTH_FILTER + 16 * kSmoothCount) SetSmoothFilter(kSmoothFilters[(id - IDM_SMOOTH_FILTER) / 16]);
    else if (id == IDM_ZOOMED_NEXT) StepZoomIn(1);
    else if (id == IDM_ZOOMED_PREV) StepZoomIn(-1);
    else if (id == IDM_INFO) SetInfo(!showInfo_);
    else if (id == IDM_STATUS) SetStatusPanel(!showStatus_);
    else if (id == IDM_NAVIGATOR) SetNavigator(!settings_.navigator);
    else if (id == IDM_CONTINUOUS) SetContinuous(!settings_.continuous);
    else if (id >= IDM_NEXT_FRAME && id < IDM_NEXT_FRAME + 16 * 4) SetNextFrame(Edge((id - IDM_NEXT_FRAME) / 16));
    else if (id == kTitleBarCommand) SetTitleBar(!settings_.titleBar);
    else if (id == IDM_FIT_UPSCALE) SetFitUpscale(!settings_.fitUpscale);
    else if (id == IDM_GPU_DECODE) SetGpuDecode(!settings_.gpuDecode);
    else if (id == IDM_RAW_DEVELOP) SetRawDevelop(!settings_.rawDevelop);
    else if (id == IDM_CAMERA_COLOR) SetCameraColor(!settings_.cameraColor);
    else if (id == IDM_CONFIRM_DELETE) SetConfirmDelete(!settings_.confirmDelete);
    else if (id == IDM_COLOR_MANAGEMENT) SetColorManagement(!settings_.colorManagement);
    else if (id == IDM_OPEN_EXTERNAL) OpenExternal();
    else if (id == IDM_CHOOSE_EDITOR) ChooseExternalEditor();
    else if (id == IDM_EXPLORER_BADGE) {
        // Deneb.exe --explorer-badge on|off: it asks for administrator rights (Windows' UAC) and says what it did.
        wchar_t buf[MAX_PATH * 4];
        const std::wstring exe(buf, GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf))));
        ShellExecuteW(hwnd_, L"open", exe.c_str(), ExplorerBadgeOn() ? L"--explorer-badge off" : L"--explorer-badge on", nullptr, SW_SHOWNORMAL);
    }
    else if (id >= IDM_BACKGROUND && id < IDM_BACKGROUND + 16 * kBackgroundCount) SetBackground(Background((id - IDM_BACKGROUND) / 16));
    else if (id == IDM_OPEN) OpenDialog();
    else if (id == IDM_RELOAD) Reload();
    else if (id == IDM_RENAME) RenameCurrent();
    else if (id == IDM_MOVE_TO || id == IDM_COPY_TO) SendCurrent(id == IDM_MOVE_TO, true);
    else if (id == IDM_MOVE_LAST || id == IDM_COPY_LAST) SendCurrent(id == IDM_MOVE_LAST, false);
    else if (id == IDM_SAVE) Save();
    else if (id == IDM_SAVE_AS) SaveAs();
    else if (id == IDM_SAVE_TO) SaveTo();
    else if (id == IDM_SHOW_IN_EXPLORER) ShowInExplorer();
    else if (id == IDM_COPY_FILE) CopyShownFile();
    else if (id >= IDM_RATING && id < IDM_RATING + 16 * kRatingItems) SetRating((id - IDM_RATING) / 16 == 6 ? -1 : int(id - IDM_RATING) / 16);
    else if (id >= IDM_LABEL && id < IDM_LABEL + 16 * kLabelItems) SetLabel(kLabelNames[(id - IDM_LABEL) / 16]);
    else if (id == IDM_FIT || id == IDM_RESET_ZOOM) { FitWhole(id == IDM_FIT); Invalidate(); }
    else if (id == IDM_FIT_WIDTH) FitToWidth();
    else if (id == IDM_FIT_WINDOW) FitWindowToImage();
    else if (id == IDM_REMEMBER_POS) SetRememberPosition(!settings_.rememberPosition);
    else if (id == IDM_RESIZE_ON_NEXT) SetResizeOnNext(!settings_.resizeOnNext);
    else if (id == IDM_INPUT_3D) SetControllerOn(kInput3dMouse, !settings_.input[kInput3dMouse].on);
    else if (id == IDM_INPUT_JOY) SetControllerOn(kInputJoystick, !settings_.input[kInputJoystick].on);
    else if (id == IDM_ACTUAL) { const POINT a = ZoomAnchor(); ZoomAt(1.0, a.x, a.y); }
    else if (id == IDM_FULLSCREEN) ToggleFullscreen();
    else if (id == IDM_ROTATE_CW) Orient(6);  // EXIF orientations: a quarter clockwise, counter-clockwise, mirrored
    else if (id == IDM_ROTATE_CCW) Orient(8);
    else if (id == IDM_FLIP_H) Orient(2);
    else if (id == IDM_FLIP_V) Orient(4);
    else if (ColorMapOfId(id) >= 0) SetColorMap(uint32_t(ColorMapOfId(id)));
    else if (id == IDM_COLOR_BAR) SetColorBar(!colorBar_);
    else if (id == IDM_RELIEF) SetRelief(!view_.relief, view_.reliefFactor);
    else if (id >= IDM_RELIEF_HEIGHT && id < IDM_RELIEF_HEIGHT + 16 * kReliefHeights) SetRelief(true, kReliefFactors[(id - IDM_RELIEF_HEIGHT) / 16]);
    else if (id == IDM_BANDS_OWN) SetBands(0);
    else if (id >= IDM_BAND_INDEX && id < IDM_BAND_INDEX + 16 * kBandIndexCount) SetBands(PackOp(BandOp::Index, (id - IDM_BAND_INDEX) / 16 + 1));
    else if (id == IDM_BAND_MATHS) AskBandMaths();
    else if (id >= IDM_COMPLEX && id < IDM_COMPLEX + 16 * kComplexCount) SetBands(PackOp(kComplexOps[(id - IDM_COMPLEX) / 16]));
    else if (id >= IDM_TOOL && id < IDM_TOOL + 16 * kToolCount) SetTool(Tool((id - IDM_TOOL) / 16 + 1));
    else if (id >= IDM_MEASURE && id < IDM_MEASURE + 16 * kMeasureCount) SetTool(Tool(int(Tool::ProfileH) + int(id - IDM_MEASURE) / 16));
    else if (id == IDM_TAGS) SetTool(Tool::Tag);
    else if (id == IDM_AUTO_COLOR) AutoColor();
    else if (id == IDM_CLEAR_ADJUST) ClearAdjust();
    else if (id == IDM_COLOUR_STATE) NextColourState();
    else if (id == IDM_QUICK_COLOR) QuickColorApply();
    else if (id == IDM_PRESETS) {  // at the pointer when it is over the window, else in the middle
        POINT p{};
        GetCursorPos(&p);
        ScreenToClient(hwnd_, &p);
        if (p.x < 0 || p.y < 0 || p.x >= clientW_ || p.y >= clientH_) p = POINT{clientW_ / 2, clientH_ / 2};
        ShowPresetMenu(p);
    }
    else if (id == IDM_PRESET_SAVE) SavePreset();
    else if (id == IDM_PRESET_FOLDER) OpenPresetFolder();
    else if (id >= IDM_PRESET && id < IDM_PRESET + 16 * kPresetItems) {
        if (const size_t i = (id - IDM_PRESET) / 16; i < presetNames_.size()) LoadPreset(std::wstring(presetNames_[i]));
    }
    else if (id >= IDM_PRESET_DELETE && id < IDM_PRESET_DELETE + 16 * kPresetItems) {
        if (const size_t i = (id - IDM_PRESET_DELETE) / 16; i < presetNames_.size()) DeletePreset(std::wstring(presetNames_[i]));
    }
    else if (id == IDM_CLEAR_XMP_COLOR) ClearXmpColor();
    else if (id == IDM_TOOL_BAR) SetToolBar(settings_.toolBar == ToolBarMode::On ? ToolBarMode::Pointer : ToolBarMode::On);
    else if (id >= IDM_LAYOUT_EDGE[0] && id < IDM_LAYOUT_EDGE[2] + 16 * 4) SetLayoutEdge(int(id - IDM_LAYOUT_EDGE[0]) / 64, Edge((id - IDM_LAYOUT_EDGE[0]) / 16 % 4));
    else if (id == IDM_SLIDER_HOVER) SetSliderHover(!settings_.sliderHover);
    else if (id == IDM_SHOW_TAGS) SetPointTags(!settings_.pointTags);
    else if (id == IDM_AUTO_STRETCH) ToggleAutoStretch();
    else if (id == IDM_LOCK_STRETCH) SetStretchLock(!lock_.on);
    else if (id == IDM_FITS_AUTO_COLOR) SetFitsAutoColor(!settings_.fitsAutoColor);
    else if (id == IDM_STRETCH_STF || id == IDM_STRETCH_MINMAX) SetStretchKind(id == IDM_STRETCH_STF);
    else if (id >= IDM_BAYER && id < IDM_BAYER + 16 * kBayerItems) SetBayer(int(id - IDM_BAYER) / 16);
    else if (id == IDM_LENS) SetLensCorrection(!settings_.lensCorrection);
    else if (id == IDM_REDEVELOP) RedevelopRaw();
    else if (id == IDM_HELP) {  // the next page, and after the last none
        if (displayReady_ && !swapReady_) OpenSettings(L"--page keys");  // no Direct3D, no overlay: that page has it all
        else helpPage_ = (helpPage_ + 1) % 4;
        Invalidate();
    }
    else if (id == IDM_ABOUT) ShowAbout();
    else if (id == IDM_SETTINGS) OpenSettings();
    else if (id == IDM_RELOAD_CONFIG) ReloadConfig();
    else return false;
    return true;
}

void App::RefreshMenuText()
{
    // An item's text changed where it is (its check and grey state stay); the menu key's and a right click's menus
    // share these submenus.
    const HMENU menus[] = {bayerMenu_, ratingMenu_, labelMenu_, zoomInMenu_, colorMapMenu_, reliefMenu_, bandsMenu_, fileMenu_, viewMenu_,
                           adjustMenu_, measureMenu_, GetSystemMenu(hwnd_, FALSE)};
    for (const KeyCommand& c : WindowKeyCommands()) {
        std::wstring text = keymap_.MenuText(c.id);
        MENUITEMINFOW mi{sizeof(mi)};
        mi.fMask = MIIM_STRING;
        mi.dwTypeData = text.data();
        if (c.id == IDM_PRESETS) {  // a submenu's title: by its place
            for (int i = 0, n = GetMenuItemCount(adjustMenu_); i < n; ++i)
                if (GetSubMenu(adjustMenu_, i) == presetMenu_) SetMenuItemInfoW(adjustMenu_, UINT(i), TRUE, &mi);
            continue;
        }
        for (HMENU m : menus)
            if (m && SetMenuItemInfoW(m, c.id, FALSE, &mi)) break;
    }
}

void App::ReloadConfig(const std::vector<std::wstring>* only)
{
    if (!shot_.out.empty() || !fileMenu_) return;  // a shot never reads Deneb.ini
    const Settings was = settings_;
    Settings file;  // from the defaults: a key taken out of the file is its default again
    file.Load();
    const auto changed = [&](const wchar_t* key) {
        if (!only) return true;
        for (const std::wstring& k : *only)
            if (!_wcsicmp(k.c_str(), key)) return true;
        return false;
    };
    Settings s = only ? was : file;
    if (only)
        for (const std::wstring& k : *only) s.Take(file, k.c_str());
    if (toolDrag_ && s.adjustStyle != was.adjustStyle) ToolRelease(false);  // (a drag is of the panel it began in)
    settings_ = s;
    // What Run takes from the settings, as it is now.
    if (changed(L"max-threads")) SetMaxThreads(s.maxThreads);
    if (changed(L"gpu-busy")) gpuload::SetBusyPercent(int(s.gpuBusyPercent));
    if (changed(L"filter")) {
        view_.filter = s.filter;
        if (s.filter != ZoomFilter::Nearest) lastSmooth_ = s.filter;
    }
    TakeZoomIn(s.zoomIn);
    if (s.upscaleKey != was.upscaleKey || s.upscaleAuto != was.upscaleAuto) {  // the view anew, with the network it says now
        if (up_.stop) *up_.stop = true;
        for (auto& p : up_.part) p = {};
        UpscaleStep(false);
    }
    if (s.zoomIn != was.zoomIn || s.upscale != was.upscale) UpscaleStep(false);
    if (changed(L"info")) showInfo_ = s.info;
    if (changed(L"status-panel")) showStatus_ = s.statusPanel;
    if (s.adjustStyle != was.adjustStyle) {  // the panel open, in the other style (a square, a strip or a circle: the sliders)
        toolHot_ = panelHot_ = levelsHot_ = -1;
        colorHot_ = ColorPart::None;
        classicHot_ = {};
    }
    if (changed(L"background")) background_ = s.background;
    if (changed(L"wheel-zoom")) wheelStep_ = s.wheelStep;
    if (!std::equal(s.input, s.input + kInputKinds, was.input)) RegisterControllers();  // on / off, the axes: from rest
    if (s.browseSort != uint32_t(browse_.sort) && changed(L"browse-sort")) {  // put in another order (another window's browse list): the folder too
        SortFiles(int(std::min(s.browseSort, 2u)));
        if (browse_.on) browse_.pos = browse_.view = index_;
        RequestAround();
        SyncThumbs();
    }
    if (changed(L"vram-budget")) renderer_.SetStreamBudget(uint64_t(s.vramBudgetMB) << 20);
    if (s.ramBudgetMB != was.ramBudgetMB) {
        ramBudget_ = RamBudgetBytes(s.ramBudgetMB, PhysicalMemoryBytes());
        loader_.SetBudget(ramBudget_);
        RequestAround();
    }
    if (s.stretchStf != was.stretchStf) {  // as View > Colour map > Auto does
        if (!lockApplied_) FitStretch();
        else loader_.SetAutoStretch(astroStretchOn_ && s.stretchStf, stretchOn_ && s.stretchStf);
    }
    if (s.fitsAutoColor != was.fitsAutoColor) {  // as SetFitsAutoColor
        loader_.SetFitsAutoColor(s.fitsAutoColor);
        if (s.fitsAutoColor && !Decoding()) AutoColorOnOpen(false);
    }
    loader_.SetGpuDecode(s.gpuDecode);
    loader_.SetIgpu(s.igpu);
    if (s.gpuDecode && (!was.gpuDecode || (s.igpu && !was.igpu)) && swapReady_) WarmUpGpuDecode();
    loader_.SetRawDevelop(s.rawDevelop);
    loader_.SetLens(s.lensCorrection);
    loader_.SetCameraColor(s.cameraColor);
    // A camera RAW on screen decoded again when an option of RAWs changed, as its menu item does (the loader dropped it).
    const bool raw = image_ && !currentPath_.empty() && IsRawFileName(currentPath_);
    if ((s.rawDevelop && !was.rawDevelop && ShowsEmbeddedRaw()) ||
        (raw && (s.lensCorrection != was.lensCorrection || s.cameraColor != was.cameraColor))) {
        shown_.reset();
        loader_.Request({CurrentSource()});
    }
    // display-profile may name another file (colour management: as drawn).
    const bool monitor = changed(L"display-profile") || s.monitorColors != was.monitorColors;
    if (displayColorRead_ && monitor) ReadDisplayColor();
    if (s.colorManagement != was.colorManagement || monitor) UpdateColorConversion();
    SetGamutFit(s.fitGamut);
    if (s.fitUpscale != was.fitUpscale && autoFit_ && !fitWidth_) AutoFit(s.fitUpscale);
    if (!s.navigator) NavigatorRelease();
    if (s.continuous != was.continuous || s.nextFrame != was.nextFrame) StripChanged();
    if (s.titleBar != was.titleBar) ApplyTitleBar();
    if (!ToolBarShown()) toolHot_ = -1;
    if (!TagsShown()) tagHot_ = -1;
    if (changed(L"keys")) {
        LoadKeys();
        RefreshMenuText();
    }
    Toast(only ? L"Settings updated" : L"Config reloaded: Deneb.ini, deneb_keys.ini", 1500);
    Invalidate();
}

void App::TakeConfigChanges()
{
    // Not under an open menu or a dialog (Save as, a question): the menu's items and what the dialog shows stay as
    // they are until it closes (WM_EXITMENULOOP, WM_ENABLE).
    if (configChanged_.empty() || menuLoop_ || !IsWindowEnabled(hwnd_)) return;
    std::vector<std::wstring> keys;
    keys.swap(configChanged_);
    ReloadConfig(&keys);
}

void App::OpenSettings(const wchar_t* args)
{
    wchar_t buf[MAX_PATH * 4];
    const std::wstring dir = DirectoryOf(std::wstring(buf, GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)))));
    const std::wstring exe = dir + L"\\deneb_config.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        Toast(L"Settings: deneb_config.exe is not next to Deneb.exe", 2000);
        return;
    }
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd_, L"open", exe.c_str(), args, dir.c_str(), SW_SHOWNORMAL)) <= 32)
        Toast(L"Settings: deneb_config.exe could not be started", 2000);
}

void App::ShowAbout()
{
    MessageBoxW(hwnd_, (
        L"D E N E B\n"
        L"" DENEB_VERSION L"\n"
        L"\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\u2500\n"
        L"Luciora Vision Research\n"
        L"embistel@luciora.kr" +
            std::wstring(UpscalerInstalled() ? L"\n\nUpscaling: WinkyUpscaler 2, Fast and Detailed\n"
                                               L"Copyright 2026 Luca Castelli (zyromay / Winky)\n"
                                               L"Apache License 2.0: DenebUpscale-LICENSE.txt" : L"")).c_str(),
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
    if (SaveBlocks(msg, wp, lp) || BatchBlocks(msg, wp, lp)) return msg == WM_XBUTTONDOWN || msg == WM_XBUTTONDBLCLK ? TRUE : 0;
    if (spaceEdit_) {  // the 3D mouse moving a panel's handle: anything else the user does ends that step first
        switch (msg) {
        case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
        case WM_XBUTTONDOWN: case WM_MOUSEWHEEL: case WM_COMMAND: case WM_SYSCOMMAND: case WM_INITMENU: case WM_DROPFILES:
            EndSpaceEdit();
            break;
        }
    }
    switch (msg) {
    case WM_INPUT: {  // a game controller's report (the only raw input registered)
        ControllerReport r;
        if (controllers_.Parse(reinterpret_cast<HRAWINPUT>(lp), r)) OnControllerInput(r);
        break;  // DefWindowProc frees the input
    }
    case WM_INPUT_DEVICE_CHANGE:
        if (wp == GIDC_REMOVAL) {  // pulled out (perhaps held off its rest): it moves nothing any more
            const HANDLE device = reinterpret_cast<HANDLE>(lp);
            controllers_.Forget(device);
            if (controllerAxes_.erase(device)) {  // the actions again from the devices left
                UpdateControllerActions();
                if (std::all_of(spaceAction_, spaceAction_ + kActCount, [](float v) { return v == 0; })) EndSpace();
            }
        }
        return 0;
    case WM_APP_SPACE: {
        ControllerReport r;
        r.kind = (uint64_t(wp) >> 48) & 1 ? kInputJoystick : kInput3dMouse;
        r.device = reinterpret_cast<HANDLE>(uintptr_t(0xDE7E0) + r.kind);  // no real device has it
        for (int i = 0; i < 3; ++i) {
            r.axis[i] = std::clamp(int16_t(uint16_t(uint64_t(wp) >> (16 * i))) / Controllers::kFullScale, -1.0f, 1.0f);
            r.axis[3 + i] = std::clamp(int16_t(uint16_t(uint64_t(lp) >> (16 * i))) / Controllers::kFullScale, -1.0f, 1.0f);
        }
        r.has = 0x3F;
        if ((uint64_t(lp) >> 56) & 1) {  // the buttons, and no axes
            r.has = 0;
            r.hasButtons = true;
            r.buttons = uint32_t(uint64_t(lp) >> 48) & 0xFFu;
        }
        OnControllerInput(r);
        return 0;
    }
    case WM_PAINT:
        if (!swapReady_) {
            GdiPaint();
        } else if (loopPaint_ && renderer_.FrameWaitHandle()) {
            loopPaint_ = false;
            framePending_ = true;  // Run draws it when the display takes the frame; not validated until then (see there)
            frameAsked_ = NowMs();
        } else {
            PAINTSTRUCT ps;
            BeginPaint(hwnd_, &ps);
            EndPaint(hwnd_, &ps);
            Paint();
        }
        return 0;
    case kMsgUpscaled:
        OnUpscaled(wp, lp);
        return 0;
    case WM_APP_TILES:
        Invalidate();
        return 0;
    case WM_APP_DEVICE:
        OnDeviceReady(wp != 0);
        return 0;
    case WM_APP_DEVICE_LOST:
        OnDeviceLost();
        return 0;
    case WM_COPYDATA: {  // deneb_config wrote settings (settings.h, kConfigChanged): noted here, taken as posted
        const auto* cd = reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if (!cd || cd->dwData != kConfigChanged || !cd->lpData) break;
        const auto* data = static_cast<const wchar_t*>(cd->lpData);
        const std::wstring text(data, wcsnlen(data, cd->cbData / sizeof(wchar_t)));
        std::vector<std::wstring> lines;
        for (size_t at = 0; at <= text.size();) {
            const size_t end = std::min(text.find(L'\n', at), text.size());
            if (end > at) lines.push_back(text.substr(at, end - at));
            at = end + 1;
        }
        // Another Deneb.ini (a portable Deneb elsewhere, or this one portable): not this window's settings.
        if (lines.empty() || _wcsicmp(lines[0].c_str(), SettingsPath().c_str()) != 0 || !shot_.out.empty()) return FALSE;
        for (size_t i = 1; i < lines.size(); ++i)
            if (std::find(configChanged_.begin(), configChanged_.end(), lines[i]) == configChanged_.end())
                configChanged_.push_back(lines[i]);
        PostMessageW(hwnd_, WM_APP_CONFIG, 0, 0);
        return TRUE;
    }
    case WM_APP_CONFIG:
        TakeConfigChanges();
        return 0;
    case WM_ENTERMENULOOP:
        menuLoop_ = true;
        EndNoAdjust();  // the menu takes its key-up
        break;
    case WM_EXITMENULOOP:
        menuLoop_ = false;
        if (!configChanged_.empty()) PostMessageW(hwnd_, WM_APP_CONFIG, 0, 0);
        break;
    case WM_ENABLE:  // a dialog over this window closed
        if (wp && !configChanged_.empty()) PostMessageW(hwnd_, WM_APP_CONFIG, 0, 0);
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_NCCALCSIZE: {
        // The client area Windows is about to apply: the last moment before it does (PresizeClient).
        RECT& c = *reinterpret_cast<RECT*>(lp);  // the window's rectangle, then its client area's (the first of a NCCALCSIZE_PARAMS too)
        const RECT window = c;
        const LRESULT r = DefWindowProcW(hwnd_, msg, wp, lp);
        TakeTitleBarRoom(window, c);
        if (wp && swapReady_ && !IsIconic(hwnd_)) {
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
    case WM_NCHITTEST:
        if (BarHidden()) {
            const LRESULT r = DefWindowProcW(hwnd_, msg, wp, lp);
            if (r != HTCLIENT) return r;
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd_, &p);
            return TitleHit(p.x, p.y);
        }
        break;
    case WM_NCMOUSEMOVE:
    case WM_NCMOUSELEAVE:
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
    case WM_NCLBUTTONUP:
        if (OnTitleMouse(msg, wp, lp)) return 0;
        if (shot_.noActivate && msg == WM_NCMOUSEMOVE) return 0;  // (the checks: Windows finds the real pointer elsewhere, and says it has left)
        break;
    case WM_SIZING:
        sizing_ = true;
        break;
    case WM_EXITSIZEMOVE:
        if (sizing_) {
            sizing_ = false;
            Invalidate();
        }
        break;
    case WM_ACTIVATEAPP:  // back at the front: the monitor's profile may have been changed meanwhile (Settings > Display)
        if (wp && displayColorRead_) {
            const std::string was = displayColor_.key;
            const std::wstring wasPath = displayColor_.path, wasMode = displayColor_.mode;
            ReadDisplayColor();
            if (displayColor_.key != was || displayColor_.path != wasPath || displayColor_.mode != wasMode) Invalidate();
        }
        // The SDR white of an HDR display is a slider there too, which DXGI does not tell of: read again for an HDR image.
        if (wp && displayQueried_) {
            displayQueried_ = false;
            if (image_ && (image_->color.IsHdr() || image_->gainMap || renderer_.Output().wide)) Invalidate();
        }
        break;
    case WM_DISPLAYCHANGE:  // also sent when Windows HDR is switched on or off
        displayQueried_ = false;
        displayColorRead_ = false;
        Invalidate();
        return 0;
    case WM_WINDOWPOSCHANGED: {
        const HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
        if (mon != monitor_) {
            monitor_ = mon;
            displayQueried_ = false;
            displayColorRead_ = false;  // its profile may be another
            Invalidate();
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
    case WM_APP_SAVED:
        OnSaved();
        return 0;
    case kMsgThumbs:
        OnThumbs();
        return 0;
    case kMsgStripThumbs:
        OnStripThumbs();
        return 0;
    case kMsgRegion:
        OnRegionCounted();
        return 0;
    case kMsgPageThumbs:
        OnPageThumbs();
        return 0;
    case kMsgBatch:
        OnBatch();
        return 0;
    case WM_APP_XMP: {
        std::unique_ptr<XmpFailed> f(reinterpret_cast<XmpFailed*>(lp));
        Toast(L"Not written to " + FileNameOf(f->path) + L": " + W(f->err), 4000);
        return 0;
    }
    case WM_APP_XMP_SIDECAR: {
        std::unique_ptr<SidecarRead> r(reinterpret_cast<SidecarRead*>(lp));
        const auto it = xmps_.find(ToLower(r->file));
        if (it == xmps_.end() || !it->second.sidecarLater) return 0;  // looked at already (its XMP changed since)
        it->second.sidecarLater = false;
        if (r->from.empty()) return 0;
        TakeSidecarFields(it->second, r->merged, r->from);
        Log("  XMP rating and label of %s taken at %.1f ms", WideToUtf8(FileNameOf(r->from)).c_str(), MsSinceProcessStart());
        Invalidate();
        return 0;
    }
    case WM_APP_EXIF: {
        std::unique_ptr<ExifRead> r(reinterpret_cast<ExifRead*>(lp));
        if (r->key == exifKey_) {  // still the file on screen
            exifLines_ = std::move(r->lines);
            exifFound_ = r->found;
            exifReady_ = true;
            if (showInfo_ || slider_.infoHeld) Invalidate();
        }
        return 0;
    }
    case WM_APP_AS_SHOT: {
        std::unique_ptr<AsShotRead> r(reinterpret_cast<AsShotRead*>(lp));
        if (r->key == asShotKey_) {  // still the file on screen
            asShot_ = r->kelvin;
            asShotReady_ = true;
            if (tool_ == Tool::Color) Invalidate();
        }
        return 0;
    }
    case WM_APP_LIGHT:
        OnLight(std::unique_ptr<LightOf>(reinterpret_cast<LightOf*>(lp)));
        return 0;
    case WM_CLOSE:
        if (save_) {  // closed once the file is written (or the save has stopped, after Esc)
            closeAfterSave_ = true;
            Toast(L"Closing once " + save_->name + L" is saved  \u00B7  Esc cancels the save", 4000);
            return 0;
        }
        if (browse_.on) BrowseCommit();  // the highlighted file's colour edit, as moving on would keep it
        if (batch_) {  // stopped after the file it is on, then closed
            closeAfterBatch_ = true;
            CancelBatch();
            return 0;
        }
        SaveWindowPosition();  // Settings > Remember window position
        KeepJpegStripTuning();
        break;
    case WM_ENDSESSION:
        // Signing out or shutting down: Windows ends the process once this returns, and the message loop never
        // gets to its own wait for the XMP writer (Run). What is still to go into XMP is written first. A save on
        // its way is not waited for: at worst its temporary file stays, the file it was to replace as it was.
        if (wp) {
            if (browse_.on) BrowseCommit();
            if (xmpWriter_) xmpWriter_->Wait();
            KeepJpegStripTuning();
        }
        return 0;
    case WM_APP_ANIM_TICK:
        OnAnimTick(wp);
        return 0;
    case WM_APP_ANIM_FRAME:
        OnAnimNotify(wp);
        return 0;
    case WM_APP_DIRLIST: {
        std::unique_ptr<DirResult> r(reinterpret_cast<DirResult*>(lp));
        listSeq_ = std::max(listSeq_, r->seq);
        if (batch_) {  // the list stays as it is for the job: read again when it is over
            batchRescan_ = true;
            return 0;
        }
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
            const int was = index_;
            files_ = std::move(list);
            ++filesGen_;
            index_ = idx;
            if (browse_.sort) SortFiles(browse_.sort);  // the order the list was put in
            browse_.pos += index_ - was;  // the browse list stays on the image it is on (files came before it, or went)
            browse_.view += index_ - was;
            PrunePicked();
            if (pickAll_) PickAllListed();  // (Ctrl+A before the list was here; the list down meanwhile: kept too)
            // The folder's thumbnails, made in the background from now on (the browse list shows them).
            if (!thumbsStarted_ && shot_.out.empty()) {
                thumbs_.Start(hwnd_, kMsgThumbs);
                thumbsStarted_ = true;
            }
            SyncThumbs();
            // Warm up the GPU decoders when the folder holds JPEG 2000 or JPEG files (prefetch will use them),
            // but never while Direct3D is still starting (both stall on the driver's loader lock).
            if (swapReady_) WarmUpGpuDecode();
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
        } else if (wp == kTimerRegion) {
            CountRegion();
        } else if (wp == kTimerStrip) {
            KillTimer(hwnd_, kTimerStrip);
            if (StripDrawn()) Invalidate();
        } else if (wp == kTimerBrowseLoad || wp == kTimerBrowseConfirm) {
            OnBrowseTimer(wp);
        } else if (wp == kTimerPageRow) {
            // Not while the pointer holds it (it goes as the pointer leaves it) or the strip is moving.
            if (slider_.framesHeld || pageRow_.fling || riffle_.dir || (slider_.drag != SliderDrag::None && slider_.kind == SliderKind::Frames)) KillTimer(hwnd_, kTimerPageRow);
            else PageRowHide();
        } else if (wp == kTimerEdgeHover || wp == kTimerEdgeLeave || wp == kTimerEdgeOutside || wp == kTimerPageThumbs) {
            OnSliderTimer(wp);
        } else if (wp == kTimerUpscale || wp == kTimerUpscaleTrim) {
            OnUpscaleTimer(wp);
        } else if (wp == TIMER_SPACE) {
            SpaceStep();
        } else if (wp == TIMER_KEYZOOM) {
            KeyZoomStep();
        } else if (wp == TIMER_KEYMOVE) {
            KeyMoveStep();
        } else if (wp == TIMER_BUTTON) {
            ButtonRepeat();
        } else if (wp == TIMER_LEVELS) {
            LevelsTick();

        } else if (wp == TIMER_PROGRESS) {
            std::wstring text;
            double at = 0, upTo = 0;
            bool known = false;
            if (!ProgressNow(text, at, upTo, known)) {
                KillTimer(hwnd_, TIMER_PROGRESS);
                progressTimer_ = false;
                TaskbarProgress(TBPF_NOPROGRESS, 0);
            }
            InvalidateOverlay();  // the bar alone (what the load or save brings on screen asks for its own frame)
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
        if (helpPage_ == 1 && IsModifier(wp) && !(lp & 0x40000000)) InvalidateOverlay();  // its keyboard: the keys with it
        if (msg == WM_SYSKEYDOWN) sysKeyRan_ = keymap_.Find(uint32_t(wp), KeyMods()) != 0;
        if (msg == WM_SYSKEYDOWN && wp != VK_F10 && wp != VK_RETURN && !sysKeyRan_) break;
        if (toolDrag_) {  // a drag in a panel: Esc puts the image back as it was before the press
            if (wp == VK_ESCAPE && !(lp & 0x40000000)) ToolRelease(true);
            else if (wp == VK_SHIFT && mouse_.x >= 0) ToolMove(mouse_.x, mouse_.y, true);  // the axis lock, at once
            else if (keymap_.Find(uint32_t(wp), KeyMods()) == IDC_NO_ADJUST) PressKey(wp, (lp & 0x40000000) != 0);
            return 0;
        }
        PressKey(wp, (lp & 0x40000000) != 0);
        return 0;
    case WM_SYSCHAR:  // the character of an Alt key Deneb ran (Alt+C, Alt+1): not a menu's letter, so no beep
        if (sysKeyRan_) return 0;
        break;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (wp == VK_SHIFT && toolDrag_ && mouse_.x >= 0) ToolMove(mouse_.x, mouse_.y, false);  // the axis lock let go
        ReleaseKey(wp);
        if (helpPage_ == 1 && IsModifier(wp)) {
            InvalidateOverlay();
            if (wp == VK_MENU) return 0;  // Alt was held to look: Windows would turn to the window's menu
        }
        if (msg == WM_SYSKEYUP) break;
        return 0;
    case WM_KILLFOCUS:
        controllerAxes_.clear();  // the controllers' reports go to the window in front now: what they did is unknown
        EndSpace();
        if (browse_.keyDown) BrowseKeyUp(browse_.keyDown);  // its key-up goes elsewhere
        EndKeyPan();  // so does Panning's
        EndKeyZoom();  // and a zoom key's
        EndKeyMove();  // and the pan keys'
        RiffleEnd();   // and a comic book's page key's
        EndNoAdjust();
        EndButtonRepeat();  // and a controller's button's
        if (toolDrag_) ToolRelease(false);
        if (measureDrag_) MeasureRelease();
        EndSliderDrag();
        if (helpPage_ == 1) InvalidateOverlay();  // (a key held goes up elsewhere)
        break;
    case WM_MOUSEWHEEL: {
        if (toolDrag_ || measureDrag_) return 0;
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_, &p);
        if (NavigatorAt(p.x, p.y)) p = POINT{clientW_ / 2, clientH_ / 2};  // over the navigator: about the window's centre
        if (LevelsWheel(GET_WHEEL_DELTA_WPARAM(wp), p)) return 0;  // over the levels strip: the exposure
        if (ClassicWheel(GET_WHEEL_DELTA_WPARAM(wp), (LOWORD(wp) & MK_CONTROL) != 0, p)) return 0;  // over a slider: its value
        if (ToolIconAt(p.x, p.y) >= 0 || InToolPanel(p.x, p.y)) return 0;  // over the bar or a panel: not the view's
        if (browse_.on && InBrowseList(p.x, p.y)) {  // over the list: a notch a file, whatever the wheel's keys
            if (wheelChord_) {  // OnWheel's count is another one
                wheelChord_ = 0;
                wheelAccum_ = 0;
            }
            wheelAccum_ += GET_WHEEL_DELTA_WPARAM(wp);
            while (std::abs(wheelAccum_) >= WHEEL_DELTA) {
                const int dir = wheelAccum_ > 0 ? 1 : -1;
                wheelAccum_ -= dir * WHEEL_DELTA;
                BrowseStep(-dir, false);
            }
            return 0;
        }
        if (InSliderRoom(SliderKind::Frames, p.x, p.y, 0)) {  // over the frame slider: a notch a page or frame
            if (wheelChord_) {
                wheelChord_ = 0;
                wheelAccum_ = 0;
            }
            wheelAccum_ += GET_WHEEL_DELTA_WPARAM(wp);
            while (std::abs(wheelAccum_) >= WHEEL_DELTA) {
                const int dir = wheelAccum_ > 0 ? 1 : -1;
                wheelAccum_ -= dir * WHEEL_DELTA;
                pageRow_.fling = false;
                const int from = pageRow_.want >= 0 ? pageRow_.want : int(RowCurrent());
                SliderGo(SliderKind::Frames, from - dir, false);
            }
            return 0;
        }
        OnWheel(GET_WHEEL_DELTA_WPARAM(wp), GET_KEYSTATE_WPARAM(wp), p);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        if (msg == WM_RBUTTONDOWN) rMenuPress_ = false;
        if (toolDrag_ || measureDrag_) return 0;  // the other button during a drag
        if (!shot_.noActivate) SetFocus(hwnd_);
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (InfoAtPointer(x, y)) {  // the info panel the pointer brought up, over all the rest
            if (msg == WM_LBUTTONDOWN) InfoPress(x, y);
            return 0;
        }
        // A slider: its scroll bar, or its strip (a click on a thumbnail shows it, a drag moves the strip).
        if (msg == WM_LBUTTONDOWN && SliderPress(x, y, false, wp)) return 0;
        if (browse_.on && InBrowseList(x, y)) return 0;  // (the right button: nothing there)
        if (PageRowAt(x, y) >= 0) return 0;
        if (const int icon = ToolIconAt(x, y); icon >= 0) {  // an icon: its panel opens, or closes when it is open
            if (icon >= kIconCount) ToolButton(icon - kIconCount, msg == WM_RBUTTONDOWN);  // a button: it turns the image
            else if (msg == WM_LBUTTONDOWN) SetTool(Tool(icon + 1));
            return 0;
        }
        if (ToolPress(x, y, msg == WM_RBUTTONDOWN, (wp & MK_SHIFT) != 0)) return 0;  // in the open panel
        if (msg == WM_LBUTTONDOWN && InfoPress(x, y)) return 0;  // the info panel's rating, or its GPS place
        if (navDrag_) return 0;
        if (msg == WM_LBUTTONDOWN ? NavigatorPress(x, y) : NavigatorAt(x, y)) return 0;
        // Ctrl+drag (the left button) draws what the open measure tool takes: L, K its line, D a rectangle tag (as Shift+drag
        // does, whatever is under it), N and else the selection. Without Ctrl the button pans, whatever is open.
        const bool draw = msg == WM_LBUTTONDOWN && (wp & MK_CONTROL);
        const bool tagRect = msg == WM_LBUTTONDOWN && (wp & (MK_SHIFT | MK_CONTROL)) && measure_ == Tool::Tag && ToolsShown() && !currentPath_.empty();
        if (!tagRect && TagPress(x, y, msg == WM_RBUTTONDOWN)) return 0;
        if (ColorBarPress(x, y, msg == WM_RBUTTONDOWN)) return 0;  // View > Colour map > Display colour map's bar
        if (draw && !(wp & MK_SHIFT) && MeasurePress(x, y)) return 0;  // L, K: the line
        // [Mouse] RButton=Menu: a right click on the image opens the menu as it is let go, instead of a selection.
        if (msg == WM_RBUTTONDOWN && rButtonMenu_) {
            rMenuPress_ = true;
            SetCapture(hwnd_);  // its release comes here wherever it is
            return 0;
        }
        const bool select = msg == WM_RBUTTONDOWN || draw || (wp & MK_SHIFT);
        dragStart_ = POINT{x, y};
        SetCapture(hwnd_);
        if (select && StripPans())  // on a frame beside the one on screen: that one's pixels are selected
            if (const int on = StripFrameAt(x, y); on >= 0 && on != StripAt(StripNow())) StripGo(on);
        if (select && image_ && !Decoding()) {
            int ix, iy;
            ScreenToImage(x, y, ix, iy);
            roiAx_ = std::clamp(ix, 0, int(image_->FullWidth()) - 1);
            roiAy_ = std::clamp(iy, 0, int(image_->FullHeight()) - 1);
            selecting_ = true;
            tagRect_ = tagRect;
            tagNew_[2] = 0;
            if (!tagRect) hasRoi_ = false;
        } else {
            panning_ = true;
            // D: a click on the image (no drag) puts a tag there; a drag pans, as ever.
            tagClick_ = msg == WM_LBUTTONDOWN && measure_ == Tool::Tag && ToolsShown() && !Decoding() &&
                        WindowToTag(x + 0.5, y + 0.5, tagClickX_, tagClickY_);
            // No title bar, and all of the image in the window (nothing to pan): the drag moves the window.
            windowDrag_ = msg == WM_LBUTTONDOWN && BarHidden() && !IsZoomed(hwnd_) && !BeyondWindow() && !StripPans();
            if (LogEnabled()) { panLog_ = {}; panLog_.start = panLog_.last = NowMs(); }
            dragOriginX_ = view_.originX;
            dragOriginY_ = view_.originY;
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (!shot_.out.empty() && shot_.mouse[0] >= 0) return 0;  // --mouse: the shot's pointer stays where it was put
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        mouse_ = POINT{x, y};
        if (shot_.noActivate && GetCapture() != hwnd_ && (x < 0 || y < 0 || x >= clientW_ || y >= clientH_)) {  // (the checks: the pointer left)
            SliderLeft();
            return 0;
        }
        if (captionHot_ >= 0) {
            captionHot_ = captionDown_ = -1;
            InvalidateOverlay();
        }
        if (panning_ && MoveWindowByPicture(x, y)) return 0;
        if (navDrag_) {
            NavigatorMove(x, y);
        } else if (slider_.drag != SliderDrag::None) {
            SliderMove(x, y);
        } else if (tagDrag_ >= 0) {
            TagMove(x, y);
        } else if (toolDrag_) {
            ToolMove(x, y, (wp & MK_SHIFT) != 0);
        } else if (measureDrag_) {
            MeasureMove(x, y);
        } else if (barDrag_ >= 0) {
            ColorBarDrag(x, y);
        } else if (panning_) {
            if (tagClick_ && (std::abs(x - dragStart_.x) > 3 || std::abs(y - dragStart_.y) > 3)) tagClick_ = false;  // a pan
            ++panLog_.moves;
            if (panLog_.start && !panLog_.moved) {
                // When the mouse moved, not when the message got its turn: a thread held up elsewhere reads it late.
                // (The two tick counts go in steps of up to 16 ms: under two of them is no wait.)
                const LONG waited = LONG(GetTickCount() - DWORD(GetMessageTime()));
                panLog_.moved = NowMs() - (waited >= 32 ? waited : 0);
            }
            view_.originX = dragOriginX_ + (x - dragStart_.x);
            view_.originY = dragOriginY_ + (y - dragStart_.y);
            if (std::abs(x - dragStart_.x) > 3 || std::abs(y - dragStart_.y) > 3) StripPanned();
            ClampView();
        } else if (selecting_ && image_) {
            int ix, iy;
            ScreenToImage(x, y, ix, iy);
            ix = std::clamp(ix, 0, int(image_->FullWidth()) - 1);
            iy = std::clamp(iy, 0, int(image_->FullHeight()) - 1);
            const int drawn[4] = {std::min(roiAx_, ix), std::min(roiAy_, iy), std::max(roiAx_, ix) + 1, std::max(roiAy_, iy) + 1};
            if (std::abs(x - dragStart_.x) <= 2 && std::abs(y - dragStart_.y) <= 2) {
            } else if (tagRect_) {
                std::copy(drawn, drawn + 4, tagNew_);
            } else {
                hasRoi_ = true;
                roiX0_ = std::min(roiAx_, ix);
                roiY0_ = std::min(roiAy_, iy);
                roiX1_ = std::max(roiAx_, ix) + 1;
                roiY1_ = std::max(roiAy_, iy) + 1;
            }
        }
        if (browse_.on) browse_.hotRow = !panning_ && !selecting_ && slider_.drag == SliderDrag::None ? BrowseRowAt(x, y) : -1;
        if (!toolDrag_ && !measureDrag_ && !panning_ && !selecting_ && barDrag_ < 0 && tagDrag_ < 0 && !navDrag_ && slider_.drag == SliderDrag::None) {
            SliderHover(x, y);  // an edge's slider brought up, a slider the pointer holds kept
            toolHot_ = ToolIconAt(x, y);
            navHot_ = toolHot_ < 0 && NavigatorAt(x, y);
            tagHot_ = toolHot_ < 0 && !navHot_ ? TagAt(x, y) : -1;
            barHot_ = toolHot_ < 0 && tagHot_ == -1 ? ColorBarHit(x, y) : -1;
            panelHot_ = InAdjustPanel(x, y) ? PanelButtonAt(x, y) : -1;
            if (tool_ == Tool::Curve && panelHot_ < 0 && InAdjustPanel(x, y)) UpdateCurveHot(x, y);
            else curveHot_ = -1;
            colorHot_ = panelHot_ < 0 ? ColorPartAt(x, y) : ColorPart::None;
            levelsHot_ = panelHot_ < 0 ? LevelsHandleAt(x, y) : -1;
            classicHot_ = panelHot_ < 0 ? ClassicAt(x, y) : ClassicSpot{};
        }
        // Leave tracking is only for the hover state: under capture (a pan or a selection drag) no leave is
        // delivered anyway, and at a gaming mouse's poll rate this call per move is the handler's expensive part.
        if (!panning_ && !selecting_ && slider_.drag == SliderDrag::None && !shot_.noActivate) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            TrackMouseEvent(&tme);
        }
        Invalidate();
        return 0;
    }
    case WM_MOUSELEAVE:
        if (!shot_.out.empty() && shot_.mouse[0] >= 0) return 0;
        mouse_ = POINT{-1, -1};
        toolHot_ = -1;
        navHot_ = false;
        panelHot_ = -1;
        browse_.hotRow = -1;
        SliderLeft();
        if (tagDrag_ < 0) tagHot_ = -1;
        barHot_ = -1;
        if (!toolDrag_) curveHot_ = -1;
        if (!toolDrag_) colorHot_ = ColorPart::None;
        if (!toolDrag_) levelsHot_ = -1;
        classicHot_ = {};
        Invalidate();
        return 0;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
        if (msg == WM_RBUTTONUP && rMenuPress_) {  // [Mouse] RButton=Menu: let go over the window, the menu there
            rMenuPress_ = false;
            ReleaseCapture();
            const POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (p.x >= 0 && p.y >= 0 && p.x < clientW_ && p.y < clientH_) ShowPopupMenu(p);
            return 0;
        }
        if (navDrag_) {
            if (msg == WM_LBUTTONUP) NavigatorRelease();
            return 0;
        }
        if (slider_.drag != SliderDrag::None) {
            if (msg == WM_LBUTTONUP) SliderRelease(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            return 0;
        }
        if (tagDrag_ >= 0) {
            if (msg == WM_LBUTTONUP) TagRelease(false);
            return 0;
        }
        if (toolDrag_) {
            if (msg == WM_LBUTTONUP) ToolRelease(false);
            return 0;
        }
        if (measureDrag_) {
            if (msg == WM_LBUTTONUP) MeasureRelease();
            return 0;
        }
        if (barDrag_ >= 0) {
            ColorBarRelease();
            return 0;
        }
        if (panning_ || selecting_) {
            const bool tagClick = tagClick_ && panning_ && msg == WM_LBUTTONUP;  // D: a click, not a pan
            const bool click = panning_ && !keyPan_ && msg == WM_LBUTTONUP && std::abs(GET_X_LPARAM(lp) - dragStart_.x) <= 3 &&
                               std::abs(GET_Y_LPARAM(lp) - dragStart_.y) <= 3;
            tagClick_ = false;
            const bool rect = selecting_ && tagRect_ && tagNew_[2] && image_;  // D: a rectangle drawn
            const double rx = (tagNew_[0] + tagNew_[2]) / 2.0 + cropX_, ry = (tagNew_[1] + tagNew_[3]) / 2.0 + cropY_;
            tagRect_ = false;
            if (panning_) LogPan();
            panning_ = selecting_ = false;
            const POINT end = NearEdge(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, false);
            slider_.spent = end.x < 0 ? SliderKind::None : SliderAtEdge(end.x, end.y);  // (a drag that ended there asks for nothing)
            ReleaseCapture();
            Invalidate();
            if (rect) AddTag(XmpTag{rx / SourceWidth(), ry / SourceHeight(), L"", double(tagNew_[2] - tagNew_[0]) / SourceWidth(),
                                    double(tagNew_[3] - tagNew_[1]) / SourceHeight()});
            else if (tagClick) AddTag(tagClickX_, tagClickY_);
            else if (click && StripPans())  // a frame beside the one on screen: it is that from now on
                if (const int on = StripFrameAt(int(dragStart_.x), int(dragStart_.y)); on >= 0) StripGo(on);
        }
        return 0;
    case WM_CAPTURECHANGED:
        EndSliderDrag();
        if (tagDrag_ >= 0) TagRelease(false);
        panning_ = selecting_ = navDrag_ = windowDrag_ = false;
        keyPan_ = 0;
        rMenuPress_ = false;
        barDrag_ = -1;
        if (toolDrag_) ToolRelease(false);
        measureDrag_ = false;
        return 0;
    case WM_RBUTTONDBLCLK:  // a quick second right click on a turn button: counter-clockwise (flipped vertically) once more
        if (const int icon = ToolIconAt(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); icon >= kIconCount && !toolDrag_ && !measureDrag_) {
            ToolButton(icon - kIconCount, true);
            return 0;
        }
        if (barDrag_ < 0 && ColorBarHit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)) >= 0) {  // on the colour bar: the map as it is
            if (view_.MapShapeNow() != 0) Log("colour map variation reset");
            SetMapShape(0, true);
            return 0;
        }
        if (rButtonMenu_) return Handle(WM_RBUTTONDOWN, wp, lp);  // RButton=Menu: a quick second right click is a click
        break;
    case WM_LBUTTONDBLCLK: {
        if (toolDrag_ || measureDrag_) return 0;
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (InfoAtPointer(x, y) || InfoLinkAt(x, y) >= 0 || StarAt(x, y) > 0) {  // on an info panel a quick second click is a click
            if (InfoLinkAt(x, y) < 0) InfoPress(x, y);
            return 0;
        }
        if (SliderPress(x, y, true, wp)) return 0;  // two quick clicks on a file: opened (as Enter); on the bar: a press
        if (const int icon = ToolIconAt(x, y); icon >= 0) {  // a quick second click on an icon: the first one did it,
            if (icon >= kIconCount) ToolButton(icon - kIconCount, false);  // but a button's turns once more
            return 0;
        }
        if (ClassicDoubleClick(x, y)) return 0;  // on a slider: its value back
        if (LevelsDoubleClick(x, y)) return 0;  // on the levels strip: a handle's values back, elsewhere all of them
        if (const int row = ToolsShown() ? TagRowAt(x, y) : -1; row >= 0) {  // D: on a tag's row, its label as on the tag
            EditTagLabel(TagOfRow(row));
            return 0;
        }
        if (ToolPress(x, y, false, (wp & MK_SHIFT) != 0)) return 0;    // in a panel, a quick second click is a click
        if (NavigatorPress(x, y)) return 0;        // on the navigator too
        if (ColorBarPress(x, y, false)) return 0;  // two quick clicks on the bar: a click
        if (wp & MK_CONTROL) return Handle(WM_LBUTTONDOWN, wp, lp);  // a quick second press with Ctrl draws too
        if (measure_ == Tool::Tag && ToolsShown()) {         // D: two quick clicks on a tag: its label
            if (const int t = TagAt(x, y); t != -1) EditTagLabel(t);
            return 0;
        }
        ToggleFullscreen();
        return 0;
    }
    case WM_MBUTTONDOWN: {
        if (toolDrag_ || measureDrag_) return 0;
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (LevelsAsk(x, y)) return 0;  // a handle of the levels strip: its values typed
        const bool whole = NavigatorAt(x, y);  // (there: about the window's centre)
        if (autoFit_ || view_.zoom < 0.999) {
            midFitWidth_ = autoFit_ && fitWidth_;
            ZoomAt(1.0, whole ? clientW_ * 0.5 : x, whole ? clientH_ * 0.5 : y);
        } else if (midFitWidth_) {
            FitToWidth();
        } else {
            FitWhole(settings_.fitUpscale);
            Invalidate();
        }
        return 0;
    }
    case WM_XBUTTONDOWN:
        if (toolDrag_ || measureDrag_) return 0;
        if (browse_.on) BrowseStep(GET_XBUTTON_WPARAM(wp) == XBUTTON2 ? 1 : -1, false);
        else Navigate(StepTarget(GET_XBUTTON_WPARAM(wp) == XBUTTON2 ? 1 : -1, false));
        return TRUE;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT p{};
            GetCursorPos(&p);
            ScreenToClient(hwnd_, &p);
            const bool idle = !toolDrag_ && !measureDrag_ && !panning_ && !selecting_ && barDrag_ < 0 && tagDrag_ < 0 && !navDrag_ &&
                              slider_.drag == SliderDrag::None;
            if (navDrag_) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                return TRUE;
            }
            if (idle && InfoAtPointer(p.x, p.y)) {
                SetCursor(LoadCursorW(nullptr, StarAt(p.x, p.y) > 0 || InfoLinkAt(p.x, p.y) >= 0 ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            if (slider_.drag == SliderDrag::Strip) {  // the strip held: it goes along its edge
                const Edge e = slider_.kind == SliderKind::Files ? settings_.fileSlider : settings_.frameSlider;
                SetCursor(LoadCursorW(nullptr, Across(e) ? IDC_SIZEWE : IDC_SIZENS));
                return TRUE;
            }
            if (slider_.drag != SliderDrag::None || (idle && slider_.hotBar != SliderKind::None)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            if (idle && browse_.on && InBrowseList(p.x, p.y)) {
                SetCursor(LoadCursorW(nullptr, BrowseRowAt(p.x, p.y) >= 0 ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            if (idle && PageRowAt(p.x, p.y) >= 0) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            if (idle && (ToolIconAt(p.x, p.y) >= 0 || StarAt(p.x, p.y) > 0 || InfoLinkAt(p.x, p.y) >= 0 ||
                         TagRowAt(p.x, p.y) >= 0 || (measure_ == Tool::Stats && InRegionHistogram(p.x, p.y)))) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            if (idle && NavigatorAt(p.x, p.y) && !InToolPanel(p.x, p.y)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            // D: a tag moves, a rectangle's sides too (with Shift a new one is drawn).
            if (const LPCWSTR c = tagDrag_ >= 0 ? (tagCursor_ ? tagCursor_ : IDC_SIZEALL)
                                  : idle && measure_ == Tool::Tag && ToolsShown() && GetKeyState(VK_SHIFT) >= 0 && GetKeyState(VK_CONTROL) >= 0 ? TagCursor(p.x, p.y) : nullptr) {
                SetCursor(LoadCursorW(nullptr, c));
                return TRUE;
            }
            if (measureDrag_ || (idle && measure_ == Tool::Tag && ToolsShown() && !InToolPanel(p.x, p.y) && ColorBarHit(p.x, p.y) < 0)) {
                // L, K: the line held; D: a tag goes where the cross is.
                SetCursor(LoadCursorW(nullptr, measureDrag_ ? (measure_ == Tool::ProfileV ? IDC_SIZEWE : IDC_SIZENS) : IDC_CROSS));
                return TRUE;
            }
            if (idle && InMeasurePanel(p.x, p.y) && !InAdjustPanel(p.x, p.y)) {
                SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                return TRUE;
            }
            if (toolDrag_ || (idle && InAdjustPanel(p.x, p.y))) {
                // A curve: on a point (or dragging one) it moves, elsewhere a new one; the other controls: a cross.
                const RECT sq = ToolControlRect();
                const bool inSquare = p.x >= sq.left && p.x < sq.right && p.y >= sq.top && p.y < sq.bottom;
                LPCWSTR c = IDC_ARROW;
                if (!toolDrag_ && PanelButtonAt(p.x, p.y) >= 0) c = IDC_HAND;
                else if (ClassicPanel()) {
                    const ClassicSpot at = ClassicAt(p.x, p.y);
                    if (toolDrag_ || (at.row >= 0 && ToolUsable(tool_, false) && at.part != ClassicPart::Label)) c = IDC_HAND;
                }
                else if (tool_ == Tool::Curve) c = curveDrag_ >= 0 || CurvePointAt(p.x, p.y) >= 0 ? IDC_SIZEALL : inSquare ? IDC_CROSS : IDC_ARROW;
                else if (tool_ == Tool::Color && (toolDrag_ ? colorPart_ : ColorPartAt(p.x, p.y)) >= ColorPart::Hue) c = IDC_HAND;  // the ring, the circle
                else if (tool_ == Tool::Levels)  // a handle moves every way, the strip elsewhere the exposure across
                    c = (toolDrag_ ? levelsPart_ != kLvExposure : LevelsHandleAt(p.x, p.y) >= 0) ? IDC_SIZEALL
                        : toolDrag_ || inSquare                                                  ? IDC_SIZEWE
                                                                                                  : IDC_ARROW;
                else if (toolDrag_ || inSquare) c = IDC_CROSS;
                SetCursor(LoadCursorW(nullptr, c));
                return TRUE;
            }
            const bool bar = barDrag_ >= 0 || (idle && ColorBarHit(p.x, p.y) >= 0);
            SetCursor(LoadCursorW(nullptr, bar ? IDC_SIZENS : panning_ ? IDC_SIZEALL :
                                                   (selecting_ || GetKeyState(VK_SHIFT) < 0 || GetKeyState(VK_CONTROL) < 0) ? IDC_CROSS : IDC_ARROW));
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

// ---------------------------------------------------------------------------------------------- shared with browse.cpp
AdjustSet XmpAdjustForm(const AdjustSet& set) { return XmpForm(set); }
std::wstring RatingStars(int rating) { return Stars(rating); }
std::wstring FreeFileName(const std::wstring& folder, const std::wstring& name, const std::function<bool(const std::wstring&)>& taken)
{
    return FreeTarget(folder, name, taken);
}

bool BatchSizeOf(const std::wstring& typed, uint32_t w, uint32_t h, ResizeFit fit, BatchSize& out, std::wstring& norm, std::wstring& why)
{
    SizeResult r;
    if (!ParseSize(typed, w, h, fit, r, norm, why)) return false;
    out.width = r.width;
    out.height = r.height;
    out.cropX = r.cropX;
    out.cropY = r.cropY;
    out.cropW = r.cropW;
    out.cropH = r.cropH;
    out.box = r.box;
    return true;
}

namespace {

struct TextAsk {
    std::wstring title, label, ok;
    std::vector<std::wstring> list;   // the drop-down list, newest first
    std::wstring text;                // in: the box's text; out: what was in it at OK
    std::function<std::wstring(const std::wstring&)> wrong;  // why the text will not do (said in place of the label), or empty
    HICON icons[2] = {};
    wchar_t glyph = L'\uE740';  // arrows out to the corners
};

// Move to's dialog (res/deneb.rc) without its folder button: the text in an editable box, the recent ones listed.
INT_PTR CALLBACK TextAskProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        TextAsk& ask = *reinterpret_cast<TextAsk*>(lp);
        SetWindowTextW(dlg, ask.title.c_str());
        SetDlgItemTextW(dlg, kFolderLabel, ask.label.c_str());
        SetDlgItemTextW(dlg, IDOK, ask.ok.c_str());
        if (const HWND browse = GetDlgItem(dlg, kFolderBrowse)) DestroyWindow(browse);
        const HWND combo = GetDlgItem(dlg, kFolderCombo);
        for (const std::wstring& t : ask.list) SendMessageW(combo, CB_ADDSTRING, 0, LPARAM(t.c_str()));
        LayOutAskDialog(dlg, ask.glyph, ask.icons);
        SetWindowTextW(combo, ask.text.c_str());  // (after its size, as in FolderProc)
        SendMessageW(combo, CB_SETEDITSEL, 0, MAKELPARAM(0, -1));
        RECT owner{}, me{};
        GetWindowRect(GetWindow(dlg, GW_OWNER), &owner);
        GetWindowRect(dlg, &me);
        SetWindowPos(dlg, nullptr, (owner.left + owner.right - (me.right - me.left)) / 2,
                     (owner.top + owner.bottom - (me.bottom - me.top)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetFocus(combo);
        return FALSE;
    }
    case WM_COMMAND: {
        TextAsk& ask = *reinterpret_cast<TextAsk*>(GetWindowLongPtrW(dlg, DWLP_USER));
        if (LOWORD(wp) == IDOK) {
            ask.text = ComboText(GetDlgItem(dlg, kFolderCombo));
            if (const std::wstring why = ask.wrong ? ask.wrong(ask.text) : std::wstring(); !why.empty()) {
                SetDlgItemTextW(dlg, kFolderLabel, why.c_str());
                SetFocus(GetDlgItem(dlg, kFolderCombo));
                return TRUE;
            }
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    }
    return FALSE;
}

bool AskText(HWND owner, TextAsk& ask, std::wstring& text)
{
    const INT_PTR answer = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(kFolderDialog), owner, TextAskProc, LPARAM(&ask));
    for (HICON i : ask.icons)
        if (i) DestroyIcon(i);
    if (answer != IDOK) return false;
    text = ask.text;
    return true;
}

}  // namespace

bool AskPresetName(HWND owner, const std::wstring& what, const std::vector<std::wstring>& names, std::wstring& name)
{
    TextAsk ask;
    ask.title = L"Save as colour preset";
    ask.label = L"Save  " + what + L"  under the name:";
    ask.ok = L"&Save";
    ask.list = names;
    ask.text = name;
    ask.wrong = ColorPresetNameWrong;
    ask.glyph = L'\uE74E';  // a floppy disk
    if (!AskText(owner, ask, name)) return false;
    name = ColorPresetName(name);
    return true;
}

bool AskFormula(HWND owner, uint32_t bands, std::wstring& text)
{
    TextAsk ask;
    ask.title = L"Band maths";
    ask.label = L"Of the bands " + std::wstring(bands > 1 ? L"b1 to b" + std::to_wstring(bands) : L"b1 (the only one)") +
                L", with + \u2212 * / ^ ( ), sqrt, abs, ln, log10, exp, min(a, b), max(a, b):";
    ask.ok = L"&Show";
    ask.list = LoadFormulas();
    ask.text = text.empty() ? ask.list.front() : text;
    ask.wrong = [bands](const std::wstring& t) {
        std::string err;
        const auto f = BandFormula::Parse(WideToUtf8(t), err);
        if (f)
            for (const uint32_t b : f->Bands())
                if (b >= bands) err = Format("there is no band %u: the file has %u", b + 1, bands);
        return Utf8ToWide(err);
    };
    return AskText(owner, ask, text);
}

} // namespace deneb
