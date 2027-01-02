#pragma once
// Display preferences kept between runs (window menu > Config, and the matching keys) in Deneb.ini: the one next
// to Deneb.exe when it exists (portable use), otherwise %APPDATA%\Deneb\Deneb.ini.
// Per-image state (zoom, pan, channel, levels, ROI, crop) is never saved.
#include "renderer.h"

#include <cstdint>
#include <string>
#include <vector>

namespace deneb {

enum class Background : uint32_t { Dark, Black, Gray, White };

// The window's edges, where the file slider (the browse list), the frame slider (the row of pages or frames) and the
// icon bar go (Settings > Layout). The colour map's bar takes the edge opposite the icon bar's.
enum class Edge : uint32_t { Left, Right, Top, Bottom };
constexpr Edge Opposite(Edge e) { return Edge(uint32_t(e) ^ 1u); }
constexpr bool Across(Edge e) { return e == Edge::Top || e == Edge::Bottom; }  // along it runs across the window
const wchar_t* EdgeName(Edge e);  // "left" .. as Deneb.ini has it

// The status panel (Settings > View > Status panel style): a bar across the window's bottom, or an island, a pill over the
// image there no wider than what it says.
enum class StatusStyle : uint32_t { Bar, Island };

// The panels of B, H and J (Settings > View > Adjust panel style): a pad, a strip and a circle, one each, or one panel of
// sliders for all three.
enum class AdjustStyle : uint32_t { Pads, Classic };
enum class ToolBarMode : uint32_t { Off, On, Pointer };

// Game controllers that move the view (App::OnControllerInput): a 3D mouse (3Dconnexion SpaceMouse and its kin) and
// any joystick or gamepad, each with its own settings. An action takes one of the device's HID axes, reversed or not:
// its value, from -1 to 1 about the axis' centre, is how fast it goes. Positive: Pan X the view to the right (the
// image's right part comes in), Pan Y down, Zoom in, Hue clockwise round J's ring, Saturation up. Handle X and
// Handle Y are second pan axes, added to Pan X and Pan Y (a 3D mouse's tilt, which pushing the cap always brings with
// it; Settings' Keys & help page gives them on the Pan rows, after the push): they pan the view with them, or with B, H or J open move the panel's handle as the pan axes then do (the
// Deneb.ini keys keep the name they had when only the handle took them); Hue and Saturation act while J is open. With
// B, H or J open the controls are the panel's alone: Zoom, Browse, Frames and Colour map rest. Browse and Frames step, as a key held down does: to the next
// image (the folder's list up, as Down has it) and the next frame of an animation or page of a multi-page file, once
// as the axis is pushed and on as it is held, the faster the further; not while a colour panel is open. Colour map
// varies the map a gray view (or a channel alone) is drawn with, as the colour bar dragged with the right button
// (positive: to the right), the faster the further; not while a colour panel is open.
enum class InputAxis : uint8_t { None, X, Y, Z, Rx, Ry, Rz, Slider, Dial, Wheel };
constexpr uint32_t kInputAxes = 9;  // X .. Wheel (HID usages 0x30 .. 0x38)
struct AxisBind {
    InputAxis axis = InputAxis::None;
    bool invert = false;
    bool operator==(const AxisBind&) const = default;
};
enum InputAction : uint32_t {
    kActPanX, kActPanY, kActZoom, kActHandleX, kActHandleY, kActHue, kActSaturation, kActBrowse, kActFrames, kActColorMap,
    kActCount
};
enum InputKind : uint32_t { kInput3dMouse, kInputJoystick, kInputKinds };
struct InputDevice {
    bool on = true;
    AxisBind act[kActCount];
    uint32_t speed = 100;    // percent of the rates at full deflection, 10..400
    uint32_t deadZone = 6;   // percent of full deflection that is still rest (a stick's or a cap's drift), 0..50
    bool operator==(const InputDevice&) const = default;
};
// The 3D mouse pans and zooms: pushed or tilted right, away (toward the top), pan that way (the push and its tilt added
// up, as each brings a little of the other); pushed down, zoom in. With J open (the view stays) the same pushes and
// tilts move its handle, pushed down raises the saturation and twisted clockwise turns the hue (in H the midtones and
// their contrast). Browse, frames and the colour map are left off (Config gives them an axis), so nothing steps or
// changes under a cap moved over the view. A joystick or gamepad (off until turned on): the left stick pans, the triggers zoom
// (the right one in), the right stick turns the hue and, pushed up, raises the saturation; with no colour panel open,
// across it browses, up the next frame.
constexpr InputDevice DefaultInput(InputKind k)
{
    InputDevice d;
    if (k == kInput3dMouse) {
        d.act[kActPanX] = {InputAxis::X, false};
        d.act[kActPanY] = {InputAxis::Y, false};
        d.act[kActZoom] = {InputAxis::Z, false};
        d.act[kActHandleX] = {InputAxis::Ry, true};  // Ry is positive tilted left: reversed, the tilt right pans right
        d.act[kActHandleY] = {InputAxis::Rx, false};
        d.act[kActHue] = {InputAxis::Rz, true};          // Rz is positive counter-clockwise: reversed, clockwise turns it on
        d.act[kActSaturation] = {InputAxis::Z, false};   // pushed down, more saturated (Zoom rests while J is open)
    } else {
        d.on = false;
        d.deadZone = 15;
        d.act[kActPanX] = {InputAxis::X, false};
        d.act[kActPanY] = {InputAxis::Y, false};
        d.act[kActZoom] = {InputAxis::Z, true};
        d.act[kActHue] = {InputAxis::Rx, false};
        d.act[kActSaturation] = {InputAxis::Ry, true};
        d.act[kActBrowse] = {InputAxis::Rx, false};
        d.act[kActFrames] = {InputAxis::Ry, true};
    }
    return d;
}
// The names in Deneb.ini: "x", "-rz" (reversed), "none"; and for people: "X", "Rz reversed", "None".
std::wstring AxisBindIni(const AxisBind& b);
bool ParseAxisBind(const std::wstring& text, AxisBind& out);
const wchar_t* InputAxisName(InputAxis a);
// The Deneb.ini key of a device's setting: "3d-mouse", "joystick" (on / off), or with the action's or the setting's
// name after it ("3d-mouse-pan-x" .. "-handle-x", "-handle-y" .. "-frames", "-colormap", "-speed", "-dead-zone"). field: an action,
// kActCount + 0 speed, + 1 dead zone, -1 on / off.
std::wstring InputKey(InputKind k, int field);

// The network's upscaling (upscaleview.cpp), which ZoomIn::Upscaled shows. Auto: each view once it rests, where the GPU is
// quick enough; Manual: a view when its key (U) or the step asks for it; Off: there is no such step, and its DLL is never loaded.
enum class UpscaleMode : uint32_t { Off, Manual, Auto };
// Upscaling is a part of Deneb the user chooses in the setup, and leaves out by default: whether DenebUpscale.dll is beside
// this program, looked up once. Without it there is no trace of upscaling: not in the menus, the keys, the settings nor the help.
bool UpscalerInstalled();

// What the monitor's colours are taken to be, without an ICC file set (display-colors): as Windows has it, what the monitor
// says of itself (its EDID), or one of the standard ones, which a monitor's menu often has as a mode.
enum class MonitorColors : uint32_t { Windows, Edid, Srgb, DisplayP3, AdobeRgb };
inline constexpr const wchar_t* kMonitorColorNames[] = {L"windows", L"edid", L"srgb", L"display-p3", L"adobe-rgb"};
inline MonitorColors ParseMonitorColors(const std::wstring& name)  // (another word: Windows)
{
    for (uint32_t i = 0; i < std::size(kMonitorColorNames); ++i)
        if (!_wcsicmp(name.c_str(), kMonitorColorNames[i])) return MonitorColors(i);
    return MonitorColors::Windows;
}

// How large a new window opens (Settings::windowSize).
enum class WindowSize : uint8_t { Image, Last, Fixed };
// A corner of the picture area.
enum class Corner : uint8_t { TopLeft, TopRight, BottomLeft, BottomRight };

struct Settings {
    ZoomFilter filter = ZoomFilter::CatmullRom;  // below 100%
    ZoomIn zoomIn = ZoomIn::Values;       // how the image looks zoomed in, a step from its pixels to the finest picture
    ZoomFilter smoothFilter = ZoomFilter::CatmullRom;  // one of kSmoothFilters: ZoomIn::Smooth's, and what enlarges an upscaled view
    UpscaleMode upscale = UpscaleMode::Auto;
    UpscaleModel upscaleKey = kUpscaleDetailed;   // the network a view asked for (U, the step) is made with in the end
    UpscaleModel upscaleAuto = kUpscaleDetailed;  // the most one gets by itself, from 300 % up and where the GPU is quick enough for it
    bool info = false;
    bool statusPanel = true;              // the bottom status panel (Tab)
    StatusStyle statusStyle = StatusStyle::Bar;  // how it looks (status-style)
    AdjustStyle adjustStyle = AdjustStyle::Pads;  // the colour adjustments' panels (adjust-style)
    bool pointerValue = false;            // the status panel's right end: the image point and pixel value under the pointer
    Background background = Background::Dark;
    double wheelStep = 0;                 // wheel zoom per notch: 0 = the zoom levels (100, 150, 200, 300% ...), else x factor
    bool gpuDecode = true;                // JPEG 2000 on the GPU (nvJPEG2000) unless other programs keep it busy; off: CPU only
    bool igpu = true;                     // with gpuDecode: the integrated GPU too (its JPEG engine, JPEG XL's last steps)
    bool rawDevelop = false;              // camera RAW: off shows the camera's embedded picture only; on develops the RAW (slower)
    bool confirmDelete = true;            // Delete asks before moving the file to the Recycle Bin
    bool colorManagement = true;          // images converted from their colour profile to the monitor's (colorprofile.h)
    MonitorColors monitorColors = MonitorColors::Windows;  // that monitor's colours, where display-profile names no file
    bool fitGamut = true;                 // colours the monitor cannot show brought in (GamutFit, color.h); off: clipped
    bool lensCorrection = true;           // camera RAWs: the lens distortion corrected as the camera does (View > Lens correction)
    bool cameraColor = true;              // developed camera RAWs: colour and tone fitted to the camera's own picture (Config)
    ToolBarMode toolBar = ToolBarMode::Pointer;  // the tools' icons: never, always, or with the pointer at their edge (tool-bar)
    // Settings > Layout: the edge of the window each of them goes to (tool-bar-edge, file-slider, frame-slider), an edge
    // each (PutEdge, SpreadEdges). The colour map's bar goes to the edge opposite the icon bar's; it may share a
    // slider's, and steps aside while that slider is up.
    Edge toolBarEdge = Edge::Right;
    Edge fileSlider = Edge::Left;
    Edge frameSlider = Edge::Bottom;
    uint32_t thumbSpacing = 100;          // how far apart both sliders' thumbnails stand, percent of Deneb's own distance, 60..200
                                          // (thumbnail-spacing)
    bool sliderHover = true;              // the pointer held at a slider's edge brings it up (slider-hover)
    bool infoHover = true;                // ... and at the edge none of the three has, the info panel (info-hover)
    bool pointTags = true;                // point tags with their tool (D) closed, and where the camera focused (View > Show point tags and focus points)
    bool stretchStf = true;               // what A's auto stretch is: the STF (stretch.h), else min..max (View > Colour map)
    bool fitsAutoColor = true;            // a colour FITS picture opens with its auto colour (T: StfCurves), as a gray one
                                          // opens in the STF (fits-auto-color)
    double levelsAutoClip = 0.1;          // the levels strip's Auto (H): percent of the samples beyond black and beyond
                                          // white, 0.01..5 (a right-click on Auto: 0.1, 0.2, 0.5)
    bool levelsHint = true;               // the levels strip shows which way its handles go the next time it opens (once)
    uint32_t saveQuality = 90;            // JPEG / WebP quality of Save and Save as, 1..100 (the box in Save as)
    bool saveAsXmp = true;                // Save as keeps a colour adjustment in the new file's XMP, not in its pixels
    bool rememberPosition = false;        // the window opens where the last one was closed (Settings > Remember window position)
    bool windowPosSet = false;            // windowX, windowY: that window's top-left corner (screen px), written as it closes
    int windowX = 0, windowY = 0;
    bool resizeOnNext = false;            // Next / Previous size the window to the image (Settings > Fit the window on Next / Previous)
    // How large a new window opens: around the image (or 60 % of the screen without one), as the last window was when it
    // was closed, or always one size (Settings > Window size; window-size=image | last | 1280x800).
    WindowSize windowSize = WindowSize::Image;
    int windowW = 1280, windowH = 800;    // that one size: the picture area, screen px
    int lastW = 0, lastH = 0;             // the last window's (window-last-size), written as it closes; 0: none yet
    bool lastMaximized = false;           // and whether it was maximized
    bool titleBar = true;                 // the window has its title bar; off: the picture goes up to the window's top edge
                                          // (title-bar)
    bool fitUpscale = false;              // an image smaller than the window opens enlarged to it, as F does (Settings >
                                          // Enlarge small images)
    bool histogramFull = true;            // the region statistics' histogram: from 0 to white, as the curves' (else from the smallest
                                          // value to the largest: a click on it changes it; histogram-range)
    bool navigator = false;               // zoomed in: the whole image small in a corner, with what is on screen (View > Navigator)
    Corner navigatorCorner = Corner::BottomLeft;  // (navigator-corner)
    bool continuous = false;              // the frames before and after the one on screen joined to it (View > Continuous frames)
    Edge nextFrame = Edge::Bottom;        // ... and the side of it the next one is at (continuous-next)
    bool openFullScreen = false;          // a new window opens full screen, as F11 makes it (Settings > Open in full screen)
    bool loopFolder = false;              // Next / Previous go round at the folder's ends, last to first (Settings > Loop through the folder)
    uint32_t vramBudgetMB = 128;          // video memory one image may keep: larger ones are streamed in tiles (not in the menu)
    uint32_t ramBudgetMB = 0;             // memory decoded images may keep (Settings > Memory for decoded images): the images read ahead,
                                          // an animation's frames, a multi-page file's pages; 0 auto (RamBudgetBytes)
    uint32_t saveAtOnce = 4;              // images a Save to a folder makes at once, 1..4 (fewer where memory is short)
    int32_t maxThreads = -1;              // CPU threads Deneb computes on at once (not in the menu): N > 0 that many ("N"),
                                          // N <= 0 every hardware thread but -N ("max", "max-N"); the default max-1
    bool debugInfo = false;               // the info panel (I) also shows colour, bytes, range, timing, GPU, cache... (not in the menu)
    // GPU decoding goes to the CPU while other programs keep the GPU at this percent or more (and the CPU is less
    // loaded), 10..100; 0 never ("off"). gpu-busy in Deneb.ini, deneb_config's Performance page.
    uint32_t gpuBusyPercent = 70;
    // The folder's order, as the browse list was last put in it (Left / Right there): 0 name, 1 date (oldest first),
    // 2 size (largest first). Next / Previous go in it too.
    uint32_t browseSort = 0;
    // The game controllers (Settings > 3D mouse, Settings > Joystick / gamepad, and their page in deneb_config).
    InputDevice input[kInputKinds] = {DefaultInput(kInput3dMouse), DefaultInput(kInputJoystick)};

    void Load();                         // a missing file or key keeps the default
    // The parts of Settings > Layout: 0 the icon bar, 1 the file slider, 2 the frame slider.
    Edge& PartEdge(int part) { return part == 0 ? toolBarEdge : part == 1 ? fileSlider : frameSlider; }
    // `part` to edge e; the part that had it takes the edge `part` leaves, so each keeps an edge of its own. Returns
    // that part, or -1.
    int PutEdge(int part, Edge e);
    // Parts that share an edge (a file edited by hand): the later one goes to its default edge, else the first free
    // one. Returns a bit (1 << part) for each part moved.
    unsigned SpreadEdges();
    void Save(const wchar_t* key) const;  // one key only: another Deneb window may have changed the others since
    // One key's value taken from another Settings: an open window takes what deneb_config wrote and keeps its own
    // state for the rest. False: no value here by that name (display-profile is read from the file when used).
    bool Take(const Settings& from, const wchar_t* key);
};

// Deneb.ini as Deneb finds it: next to Deneb.exe when it is there (portable use), otherwise %APPDATA%\Deneb\Deneb.ini.
// deneb_config.exe, beside Deneb.exe, finds the same one.
const std::wstring& SettingsPath();

// deneb_config.exe, as Apply or OK writes the files, tells the Deneb windows that are open (the top-level windows of
// this class) with WM_COPYDATA: dwData kConfigChanged, the data UTF-16 lines, Deneb.ini's path first (a window that
// uses another Deneb.ini leaves it), then each key written: a [View] key of Deneb.ini, "editor" ([External]), or
// "keys" for deneb_keys.ini (its keys or [Mouse] RButton). Each window takes those at once (App::ReloadConfig).
inline constexpr wchar_t kViewerWindowClass[] = L"DenebViewer";
inline constexpr uintptr_t kConfigChanged = 0x434E4244;  // "DBNC": Deneb, config
// A value of Deneb.ini as written there (the file may be ANSI, UTF-8 or UTF-16), and one written: the file becomes
// UTF-16 first when it has letters the ANSI code page has not. For deneb_config's paths ([External] editor,
// [View] display-profile).
std::wstring IniValue(const wchar_t* section, const wchar_t* key);
void SetIniValue(const wchar_t* section, const wchar_t* key, const std::wstring& value);

// [External] editor in Deneb.ini: the program Q opens the image in, as written there (empty: none). Read from the
// file each time, not at start-up, so an edit of it takes effect at once; the file may be ANSI, UTF-8 or UTF-16, so a
// path with non-ASCII letters (a user name) works however it was saved. A file without the key gets it, empty, so
// it can be found there.
std::wstring ExternalEditor();
// Sets it (Q with none set asks for the program): the path, quoted.
void SetExternalEditor(const std::wstring& exe);

// [View] display-profile in Deneb.ini: an ICC file Deneb converts images to instead of the profile Windows gives the
// monitor (empty: that one). Read as the editor is, each time the monitor is looked at.
std::wstring DisplayProfileOverride();

// [Recent folders] in Deneb.ini: the folders files were moved (F7), copied (F8) or saved (F9) to, newest first, at
// most `history` of them (1..100, default 10), and the last one of each, where Shift+F7 and Shift+F8 send a file
// without asking. Read from the file each time, as the editor, so the folders another Deneb window used are there too.
struct RecentFolders {
    std::vector<std::wstring> folders;  // newest first
    std::wstring move, copy, save;      // the folder a file was last moved / copied / saved to (empty: none yet)
    uint32_t history = 10;
};
RecentFolders LoadRecentFolders();
// What a folder was to a file.
enum class FolderUse : uint8_t { Copy, Move, Save };
// The folder to the front of the list (the oldest one goes when it is full), and the last one used so.
// It goes into a folder slot too, when it has none (below).
void RememberFolder(const std::wstring& folder, FolderUse use);

// [Folder slots] in Deneb.ini: the folders the keys 1 to 9 send a file to in the dialogs of F7, F8 and F9 (1=..., 9=...).
// A folder a file is moved or copied to takes the first empty slot, else the slot not pinned whose folder was used
// longest ago, and then keeps its number for as long as it is there: a key does not change its folder from one file
// to the next. A pinned slot (pinned=, their numbers) is never taken so; a folder put in a slot by hand is pinned.
// With no section yet the recent folders fill the slots, newest first. Read from the file each time, as the folders.
constexpr int kSlotCount = 9;
struct FolderSlots {
    std::wstring folder[kSlotCount];  // empty: none
    bool pinned[kSlotCount] = {};
};
FolderSlots LoadFolderSlots();
void SaveFolderSlots(const FolderSlots& slots);
// folder into slot i (0..8), pinned or not; out of any other slot it was in.
void PutInSlot(FolderSlots& slots, int i, const std::wstring& folder, bool pinned);

// How Save as makes a width and a height of another aspect ratio than the image's (800,600 of a 3:2 photo):
// that size, of the image's middle part cut to its ratio (Crop) or of the whole image squashed (Stretch); or the
// image inside the box, its ratio kept, one side smaller (Inside).
enum class ResizeFit : uint32_t { Crop, Stretch, Inside };
// What an image is enlarged with there and in Save to, from 150% up: the filter, as below that, or one of the two networks
// (with upscaling installed only).
enum class EnlargeWith : uint32_t { Filter, Fast, Detailed };

// [Resize] in Deneb.ini: the sizes in the box of Save as, as typed there ("800,600", "50%"),
// newest first, at most `history` of them (1..100, default 10). With none there yet, the presets (800,600 ...). `fit`
// is the option last chosen (crop, stretch or inside), and `enlarge` that (filter, fast or detailed; no such line without
// upscaling installed). Read from the file each time, as the folders.
struct RecentSizes {
    std::vector<std::wstring> sizes;  // newest first
    uint32_t history = 10;
    ResizeFit fit = ResizeFit::Crop;
    EnlargeWith enlarge = EnlargeWith::Filter;
};
RecentSizes LoadRecentSizes();
// The size to the front of the list (when it is full the oldest one goes, a preset too; empty: the list as it is), and
// the options chosen.
void RememberSize(const std::wstring& size, ResizeFit fit, EnlargeWith enlarge);
// [Save as] in Deneb.ini: the type last saved with Save as, which its dialog opens with. type: its extension (jpg, png, tif,
// jph, webp, jxl, bmp; empty: none yet, the file's own), lossless: of a WebP or JPEG XL. Read from the file each time, as the
// sizes.
struct LastSaveType {
    std::wstring ext;
    bool lossless = false;
};
LastSaveType LoadSaveType();
void RememberSaveType(const LastSaveType& type);
// [Band maths] in Deneb.ini: the formulas typed (View > Bands > Band maths), newest first; with none yet, some to start from.
std::vector<std::wstring> LoadFormulas();
void RememberFormula(const std::wstring& formula);

// [Quick colour] in Deneb.ini: the colour adjustment of the whole image last saved (kept in a file's XMP, or put into
// its pixels), which Quick colour apply (E) puts on other files. adjust: the tools' values as
// ParseAdjust takes them ("B,C,HI,SH,R,G,B,HUE,SAT"); curve, curve-r, curve-g, curve-b, curve-k (a CMYK picture's K):
// the curves as ParseCurve takes them ("x,y;x,y;..."), in the order of kCurveCount. Empty: none.
struct QuickColorText {
    std::wstring adjust;
    std::wstring curves[5];
    bool Empty() const
    {
        for (const std::wstring& c : curves)
            if (!c.empty()) return false;
        return adjust.empty();
    }
};
QuickColorText LoadQuickColor();
void SaveQuickColor(const QuickColorText& q);

// A colour preset (Adjust > Colour presets), as its file has it: "<name>.ini" in the folder "Colour presets" beside
// Deneb.ini, one file each, so a preset is renamed, copied and passed on as a file is. A value that is empty says nothing
// of its part: a colour image's preset has no [Stretch] and no [Colour map].
struct ColorPresetText {
    QuickColorText colour;                            // [Colour]: as [Quick colour]
    std::wstring stretch, window, midtones, of, transform;  // [Stretch]: full, min-max, stf, or window and its values
    std::wstring map, shape, relief;                  // [Colour map]
};
std::wstring ColorPresetFolder();
std::wstring ColorPresetPath(const std::wstring& name);
std::vector<std::wstring> ColorPresetNames();         // sorted as Explorer sorts them
// Why a preset cannot have this name (it is its file's), or empty. The name without the blanks about it.
std::wstring ColorPresetNameWrong(const std::wstring& name);
std::wstring ColorPresetName(const std::wstring& typed);
bool LoadColorPreset(const std::wstring& path, ColorPresetText& p);  // false: no such file, or no preset
bool SaveColorPreset(const std::wstring& path, const ColorPresetText& p, std::string& err);

// [Tuning] jpeg-strips in Deneb.ini: the JPEG strip counts learned on this computer for each power state
// (EnableJpegStripTuning, JpegStripTuning), "cpu:1a2b3c4d ac.performance:8 battery.balanced:4". Not a setting: written
// as the viewer closes, read as it starts.
std::string LoadJpegStripTuning();
void SaveJpegStripTuning(const std::string& text);
// [Tuning] upscale-speed: how fast this computer's GPU upscaled the last time (UpscaleEngine::Speed), and which GPU it was,
// "speed gpu name"; 0 for another one, or none yet.
double LoadUpscaleSpeed(const std::string& gpu);
void SaveUpscaleSpeed(const std::string& gpu, double speed);

// The memory budget in bytes (Settings::ramBudgetMB): auto is two fifths of the computer's memory, 1 to 12 GB; a size
// set is that, at most four fifths of it. physical: the computer's memory (0: unknown, then auto is 3 GB).
uint64_t RamBudgetBytes(uint32_t ramBudgetMB, uint64_t physical);
uint64_t PhysicalMemoryBytes();  // GlobalMemoryStatusEx's total (0 if it fails)
// The sizes offered for it (Settings > Memory for decoded images, deneb_config's Performance page): those up to four fifths of the
// computer's memory.
inline constexpr uint32_t kRamSizesGB[] = {2, 4, 8, 16, 32, 64, 128};
std::wstring MemorySizeText(uint64_t bytes);  // "16 GB", "1.5 GB", "800 MB"

bool ParseFilter(const std::wstring& name, ZoomFilter& out);  // the .ini names: nearest, linear, catmull-rom, mitchell, lanczos, bicubic
bool ParseBackground(const std::wstring& name, Background& out);  // dark, black, gray, white
const wchar_t* FilterLabel(ZoomFilter f);                     // menus and toasts
bool ParseZoomIn(const std::wstring& name, ZoomIn& out);      // values, grid, nearest, linear, smooth, upscaled
const wchar_t* ZoomInLabel(ZoomIn z);
bool SmoothFilter(ZoomFilter f);                              // one of kSmoothFilters
const wchar_t* BackgroundLabel(Background b);
uint32_t BackgroundColor(Background b);                       // 0xFFRRGGBB

} // namespace deneb
