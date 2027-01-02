#pragma once
// Direct2D / DirectWrite overlay drawn on the swap chain back buffer (status bar, info, ROI, help, toasts).
// Created after the first frame is presented so it never delays the first image.
#include "renderer.h"
#include "browsethumbs.h"

#include <d2d1_1.h>
#include <dwrite.h>

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace deneb {

struct LightCurve;  // light.h

// The radius of the colour circle's hue ring (J) in a control square: room around it for its letters.
inline float WheelRadius(const RECT& square, float scale) { return float(square.right - square.left) * 0.5f - 18.0f * scale; }
// The radius of the saturation circle inside it: a tenth of the ring's at -100 (gray), half at 0, nine tenths at +100, so
// it never meets the ring nor closes on the centre (each is a place a press takes something else).
inline float SaturationRadius(float wheel, int sat) { return wheel * (0.5f + 0.4f * float(sat < -100 ? -100 : sat > 100 ? 100 : sat) / 100.0f); }

// The channel the view shows, as the status bar's first item (Hud::StatusBar): none (a gray image in colour), the
// colour view, one channel alone, a camera RAW's mosaic as its sites (CFA).
// Cfa: Ctrl+5, Sites: Ctrl+6 (grey); Cmyk .. K: a CMYK image's colour view and its inks alone (Ctrl+1 .. Ctrl+4)
enum class ShownChannel { None, Colour, R, G, B, A, Cfa, Sites, Cmyk, C, M, Y, K };

// Where the view is in a file of several pages or frames (a multi-page TIFF, a RAW and the camera's picture, an
// animation; a stack of slices later), as a bar after the channel icon (Hud::StatusBar). count 0: not counted yet
// (an animation before its end has been decoded).
struct StatusStrip {
    bool show = false;
    uint32_t index = 0, count = 0;
};

class Hud {
public:
    bool Init(Renderer& r, float dpiScale);
    bool Ready() const { return ready_; }
    void SetDpiScale(float s);
    bool Begin();
    void End();

    // channel: drawn first, a small icon in white: a tile with a dark "RGB" (colour) or "R" "G" "B" "A" (one channel
    // alone), or a 2x2 quad of sites (CFA); the left text follows it.
    // strip: after the icon, a bar the length of eight blocks: two to four pages a numbered block each, five to eight
    // a block each with only the current one numbered, more a tick each (as many as fit) either side of the current
    // one's numbered block, placed where it lies in the file, and the count after the bar. The current one is lit.
    // lens: after the strip, for a developed camera RAW (Image::lensCorrected), a lens drawn dark on a lit tile when
    // its distortion was corrected, light on a faint one when not; -1: none.
    // tags: at the right end, after the right text, a word each on a tile of that text's gold ("Stretch", "Lock").
    void StatusBar(const std::wstring& left, const std::wstring& right, ShownChannel channel = ShownChannel::None,
        const StatusStrip& strip = {}, int lens = -1, const std::vector<std::wstring>& tags = {});
    float StatusBarHeight() const { return 26.0f * scale_; }
    // The status panel as an island (status-style=island): a pill over the image at the middle of the window's bottom,
    // as wide as what it says, with the bar's icons and tags. name: cut short ("...") when it is long, so that tail (what
    // follows it: the rating) and right stay whole. key: what it is about (the file); while that stays the same the pill
    // only grows, so that it does not move back and forth with each digit of the zoom or of the pixel under the pointer.
    void StatusIsland(const std::wstring& key, const std::wstring& name, const std::wstring& tail, const std::wstring& right,
        ShownChannel channel = ShownChannel::None, const StatusStrip& strip = {}, int lens = -1,
        const std::vector<std::wstring>& tags = {});
    float StatusIslandRoom() const { return IslandMargin() + std::round(StatusBarHeight()); }  // from the window's bottom to its top
    // Multi-line text box; anchor: 0 top-left, 1 top-right, 2 centre. Returns the box drawn. A line holding only
    // kPanelRule is drawn as a thin rule across the box (a section break); kPanelRule and one of the kRule letters
    // after it, as that rule with the section's icon at its left end.
    static constexpr wchar_t kPanelRule = L'\x1E';
    static constexpr wchar_t kRuleCamera = L'c', kRuleImage = L'i', kRulePlace = L'p', kRuleObservation = L'o',
                             kRuleMedical = L'm', kRuleTags = L't', kRuleDebug = L'g', kRuleMap = L'e', kRuleLight = L'l';
    // kPanelLink in a line (in the place of a space): the rest of the line is a link, drawn in a link's blue and
    // underlined; Links() are where those of the last panel were drawn, in order.
    static constexpr wchar_t kPanelLink = L'\x1D';
    // kPanelIcon and one of the kIcon letters at a line's start: that icon, drawn in those two cells (the text after a
    // space); kIconNone: none, the text in the column of those lines' text. kPanelBold in a line (in the place of a
    // space): the rest of the line in bold.
    static constexpr wchar_t kPanelIcon = L'\x1C', kPanelBold = L'\x1F';
    static constexpr wchar_t kIconFile = L'f', kIconFolder = L'd', kIconNone = L' ';
    // kPanelGraph at a line's start: that line and the kGraphLines - 1 empty ones after it are graph's place (Panel's; null:
    // it stays empty).
    static constexpr wchar_t kPanelGraph = L'\x1B';
    static constexpr int kGraphLines = 6;
    // Stars (\u2605 \u2606, a rating) are drawn gold; Stars() are where those of the last panel were drawn, in order.
    // A dot (\u25CF) before a colour label's name (Red, Yellow, Green, Blue, Purple) is drawn in that colour.
    struct PanelPlace;  // below
    D2D1_RECT_F Panel(const std::wstring& text, int anchor, bool mono, const PanelPlace* place = nullptr, const LightCurve* graph = nullptr);
    const std::vector<D2D1_RECT_F>& Stars() const { return stars_; }
    const std::vector<D2D1_RECT_F>& Links() const { return links_; }
    // How many cells of the fixed-width font a top-left Panel's line has room for across the window.
    int PanelColumns();
    static constexpr wchar_t kStarOn = L'\u2605', kStarOff = L'\u2606';
    void CenterMessage(const std::wstring& text, bool error);
    void Toast(const std::wstring& text, float alpha, float below = 0);  // below: clear of a panel that ends there
    // Work that takes a while (a save, a large file being read): its text over a bar, in a box centred above bottom.
    // The bar is filled to at; known false: the work is somewhere in [at, upTo), which a short segment sweeps to and
    // fro (seconds: any clock, in seconds).
    void ProgressBar(const std::wstring& text, double at, double upTo, bool known, double seconds, float bottom);
    void Selection(float x0, float y0, float x1, float y1, const std::wstring& label);
    // The navigator's frame over the whole image drawn small in map (Renderer::DrawOverview): what is not on screen a little
    // darker, what is (seen, inside map) outlined; hot: the pointer is on it or drags it.
    void Navigator(const D2D1_RECT_F& map, const D2D1_RECT_F& seen, bool hot);
    // Continuous frames (strip.cpp): a frame drawn from its thumbnail in box, turned as orientation has it, darker by dim (0..1);
    // without one yet a plain box, with a ? when none can be made of it.
    void StripPicture(const D2D1_RECT_F& box, const Thumb* thumb, int orientation, bool failed, float dim);
    // Where a frame of them begins: a short line along its edge from the left (across: the strip runs from side to side, and the
    // line goes down from the top) and its name small under it, in a dark glow. current: the one on screen, a little brighter.
    void StripMark(const D2D1_RECT_F& box, const std::wstring& name, bool across, bool current);
    // With the title bar hidden, what it had, over the picture's top while the pointer is there: the title, and the buttons
    // for minimize, maximize (restore when maximized) and close. hot: the one under the pointer (0..2, -1 none); down: held.
    struct TitleStripView {
        D2D1_RECT_F bar{}, buttons[3]{};
        std::wstring title;
        bool maximized = false;
        int hot = -1;
        bool down = false;
    };
    void TitleStrip(const TitleStripView& v);
    // The square of B (brightness / contrast): a thin white square (App::ToolControlRect). Its bottom edge is the X
    // ruler (xTag: C), its left edge the Y ruler (yTag: B), 0 at the centre and 100 at an edge: white hairlines and
    // ticks in the HUD's font, the values at the point they make. xText / yText, when given, write an axis' values
    // (its ruler's numbers and the value) in its own units. was: where the original has the two, a cross (Faded) through
    // the square; null: none, or the same.
    void AdjustOverlay(const RECT& square, int xValue, int yValue, const wchar_t* xTag, const wchar_t* yTag,
                       std::wstring (*xText)(int) = nullptr, std::wstring (*yText)(int) = nullptr, const POINT* was = nullptr);
    // The adjust UI (the icon bar, the panels, the regions) has no backdrop: white lines and text straight on the
    // image, each with a faint dark glow round it (Glowing below).
    // The icon bar (App::ToolBarRect): an icon a tool, the open one framed, the one under the cursor framed fainter
    // with its label (tip) to its left; dim: a tool the image cannot take (a gray image: J). Icons 0..3 are the
    // adjust tools (B H J C), 4..6 the measure tools (L K N), 7 the point tags (D), 8 and 9 the turn buttons (rotate,
    // flip).
    static constexpr int kIcons = 10;
    struct ToolBarView {
        D2D1_RECT_F bar{}, icons[kIcons]{};
        bool dim[kIcons] = {};
        bool open[kIcons] = {};  // the tools open: a measure tool, an adjust panel
        int hot = -1;
        int edge = 1;  // the bar's edge (as Edge has it): its labels on the window's side of it
        // The turn buttons' state, the image as shown (its file's tag, then the view): turned by quarter quarters
        // clockwise, then flipped across one of the screen's axes (never both: that is a half turn).
        int quarter = 0;
        bool flipH = false, flipV = false;
        std::wstring tip;
    };
    void ToolBar(const ToolBarView& v);
    // The open tool's panel: its title in the top row (the control is drawn by the calls below).
    float ToolPanel(const D2D1_RECT_F& box, const std::wstring& title);  // where the title ends (client px)
    // A point tag at (x, y) (client px): a small solid triangle pointing down at the spot and its number and label
    // above it, nothing round them but a faint dark halo (at the window's top: the text below, the triangle pointing
    // up). The text stays in the window and out of avoid (the tag panel); the triangle stays on the spot.
    // state: 0, 1 under the pointer, 2 selected; faint: the tool closed. Returns the text and triangle's bounds,
    // where a press takes the tag.
    D2D1_RECT_F TagMarker(float x, float y, const std::wstring& name, const std::wstring& label, int state, bool faint,
                          const D2D1_RECT_F* avoid = nullptr, bool ofCamera = false);
    // A rectangle tag (client px): its frame, and its number and label above its top left corner (below the edge at the
    // window's top), in the colours of TagMarker; handles: its corners marked to be dragged; ofOthers: another
    // program's area. Returns the text's bounds, where a press takes the tag.
    D2D1_RECT_F TagFrame(const float r[4], const std::wstring& name, const std::wstring& label, int state, bool faint,
                         const D2D1_RECT_F* avoid, bool handles, bool ofOthers = false);
    // Where the camera focused (client px): the corners of a frame, green; faint and white when it was not said to be sharp there.
    void FocusFrame(float x0, float y0, float x1, float y1, bool sharp, int state);
    // The point tags' panel (D): the title, a row a tag from first (its number, label and where it is), the selected
    // one and the one under the pointer lit, the hint at the bottom.
    struct TagListView {
        D2D1_RECT_F box{};
        std::wstring title, hint;
        std::vector<std::wstring> names, labels, where;  // (a name: a tag's number, or AF)
        int first = 0, selected = -1, hot = -1;
        float listTop = 0, rowH = 0, hintTop = 0;
    };
    void TagList(const TagListView& v);
    // J: R G B, hue and saturation in one circle (radius WheelRadius). The ring of the hues, red at the top, then Y G C B M
    // clockwise (their letters outside it), the hue's mark across it; the saturation circle (SaturationRadius, and
    // dashed where 0 is while it is not 0); each channel's amount as a line from the centre in its colour (+100 the
    // whole way to its own colour on the ring, -100 to the opposite one); the handle at (hx, hy); the values in the
    // corners. hot: the part under the pointer or dragged, drawn lit (ColorPart: 1 the R G B point, 2 the ring, 3
    // the saturation circle, 0 none).
    struct ColorWheelView {
        int r = 0, g = 0, b = 0, hue = 0, sat = 0;
        float hx = 0, hy = 0;
        int hot = 0;
        bool cmyk = false;  // a CMYK picture: the amounts read as inks, "C-10 M+5 Y+5" (red up is cyan down)
        // The white balance the amounts make ("5400K  Tint+6"), in the title's row right of it, lit while it is set; and
        // where the temperatures without a tint lie in the circle, from the warm light's end (blue) to the cold one's (orange).
        D2D1_RECT_F readout{};
        std::wstring balance;
        bool balanceLit = false;
        std::wstring asShot;  // under it: the light the camera balanced the picture for
        std::vector<D2D1_POINT_2F> daylight;
        // The original's, where it has others (Faded): the handle's place, the hue's mark, the saturation circle.
        bool wasPoint = false, wasHue = false, wasSat = false;
        float wasX = 0, wasY = 0;
        int hueWas = 0, satWas = 0;
    };
    void ColorWheel(const RECT& square, const ColorWheelView& v);
    struct PanelFootView;  // below
    // H: the levels strip, in the square of B and as B's is (App::DrawLevels works out where everything is, in
    // client px). Its frame; the values across from left (0, the frame's left edge) to one (1.0), and past it to right
    // the image's headroom (a shaded zone, its EV ticks); the three handles' heights up from bottom (-100, the frame's
    // bottom) to top (+100), 0 the dashed line at mid. Rulers as B's: 0..1 along the bottom, the heights up the left
    // side. Under it all, edge to edge, the histograms: the samples as the handles take them (input, a faint line) and
    // as the image comes out (output, filled). Over them curve, the tone curve the handles make: each value across to
    // what the levels make of it, up from bottom (0) to top (1.0), as the curves' square (C) draws its curve. The
    // handles: 0 the black point, a [; 1 the mid, a gray disc; 2 the
    // white point, a ]. Each with its mark on the bottom ruler (from markerTop down, as B's cursor's), a dashed guide
    // down towards it and its values: xText in a row over the bottom ruler's numbers, yText (its height) inside the
    // bracket (the mid's: over it); hot: the one under the pointer, active: the one dragged (3: the exposure, all
    // three). The clipped part at each end, a bar up from the bottom as tall as it is (0..1 of the plot; red the
    // whites, blue the blacks), its text at the top; hint: the arrows round the handles (their alpha, 0 none). In
    // readout (the title's row, right of the title) what the levels apply: gammaText and evText (the exposure), each
    // lit while it is set.
    struct LevelsView {
        D2D1_RECT_F frame{};
        float left = 0, one = 0, right = 0, top = 0, mid = 0, bottom = 0, markerTop = 0;
        std::vector<std::pair<float, std::wstring>> ticks;  // the headroom's: x, its label (empty: a tick alone)
        std::vector<D2D1_POINT_2F> input, output, curve;
        std::vector<D2D1_POINT_2F> was;  // the original's tone curve (Faded; empty: none, or the same)
        D2D1_POINT_2F handle[3]{};
        int hot = -1, active = -1;
        float clipLow = 0, clipHigh = 0;
        std::wstring clipLowText, clipHighText;
        std::wstring xText[3], yText[3];
        D2D1_RECT_F readout{};
        std::wstring gammaText, evText;
        bool gammaLit = false, evLit = false;
        float hint = 0;
        const PanelFootView* foot = nullptr;  // drawn with the frame, as CurveView's
    };
    void LevelsStrip(const LevelsView& v);
    // Everything drawn after this at alpha x dim (1: as it is).
    void SetDim(float dim) { dim_ = dim; }
    // Where Panel goes instead of the top left: from an edge (as Edge has it; its side there at `from`), its middle at `along`,
    // kept between lo and hi.
    struct PanelPlace {
        int edge = 2;
        float along = 0, lo = 0, hi = 0, from = 0;
    };
    // An adjusted region: thin outline and a tag with its values. current: the one being adjusted.
    void AdjustRegion(float x0, float y0, float x1, float y1, const std::wstring& label, bool current);
    // C: the curve being edited, in the square of B and H, straight on the image.
    // Under it the histogram of the image as line graphs (bins: 256 gray or R, then G, then B; planes: which to
    // draw, bit 0 gray / R, bit 1 G, bit 2 B), all scaled to the tallest bin between the ends: a feel for
    // where the values lie. Then the diagonal, the curve in rgb through its points (hot: the one under the cursor
    // or dragged, filled), the title at the top left and value at the bottom right.
    struct CurveView {
        const uint32_t* bins = nullptr;
        uint32_t planes = 1;
        const Curve* curve = nullptr;  // null or empty: the diagonal
        const Curve* channels[4] = {};  // the composite view: the R, G and B (C, M, Y, K) curves under it, thin (null or empty: none)
        const Curve* was = nullptr;     // the original's (Faded; null: none, or the same), the channels' too
        const Curve* wasChannels[4] = {};
        float rgb[3] = {1, 1, 1};
        int hot = -1;
        std::wstring title, value;
        // The channels picked under the square (bit 0 R, 1 G, 2 B). sub: the picked channels' own curves are edited
        // (their points, a colour mixed of their channels'); not sub: the master curve (all three). The channels
        // not picked are drawn pale, the picked ones strong; hover: the one the cursor is over at the buttons
        // (bit mask, 0 none) is drawn lit, its histogram filled.
        uint32_t mask = 7, hover = 0;
        bool sub = false;
        bool cmyk = false;  // the channels are C M Y (the light of each ink), drawn in their inks' colours
        float hotX = -1, hotY = -1;  // the point under the cursor or dragged (curve units), x < 0: none
        // The panel's foot, drawn with the square (its frame, then the foot, then the points on top: the point at
        // 0,0 sits on the corner the reset tab hangs from). Null: none.
        const PanelFootView* foot = nullptr;
    };
    void CurveOverlay(const RECT& square, const CurveView& v);
    // The foot of an adjust tool's panel, tabs hanging from its square's frame: at the left the reset tab (every
    // value of the tool back to 0; white, as the frame), and for the curves the R G B tabs joined in a row after it
    // (their sides the frame's white line; on: picked, filled with its colour), for the levels the Auto tab. framed
    // false: the square has no frame (the colour circle), so the reset tab is not joined to one.
    struct PanelFootView {
        D2D1_RECT_F reset{};
        bool resetHot = false, resetActive = false;  // active: there is something to reset
        bool framed = true;
        bool channels = false;
        bool cmyk = false;  // the tabs C M Y K (each the light its ink leaves), not R G B
        int count = 3;      // tabs: 3, a CMYK picture's 4
        D2D1_RECT_F cell[4]{};
        uint32_t mask = 7;  // bit c: tab c is on
        int hot = -1;  // the cell under the cursor
        bool autoTab = false, autoHot = false;
        const wchar_t* autoName = L"Auto";
        D2D1_RECT_F autoCell{};
        D2D1_RECT_F presets{};  // the classic panels' tab for the colour presets, as Auto's
        bool presetsHot = false;
        D2D1_RECT_F state[3]{};  // None, Original, Current: tabs joined in a row (or one alone, the others empty), the one the image has white
        int stateOn = 0, stateHot = -1;
        uint32_t stateCan = 7;  // bit i: there is such a one
    };
    void PanelFoot(const PanelFootView& v);
    // A classic panel's sliders (App::DrawClassic): a row each, its name, a thin line you see the image through with a
    // wide, soft dark glow round it, a ring on it at the value, and the number.
    enum class SliderInk { Plain, Red, Green, Blue, Cyan, Magenta, Yellow, Hue, Saturation, Temperature };  // the line's colours
    struct SliderRow {
        std::wstring label, value;
        float y = 0;   // its middle
        float at = 0, zero = 0;  // the value's place on the line, -1 .. 1, and its neutral one's
        float was = 0;           // the original's (marked: a pointer over the line there)
        bool marked = false;
        SliderInk ink = SliderInk::Plain;
        bool set = false;  // not at its neutral value
        bool hot = false, held = false, valueHot = false;
    };
    struct SlidersView {
        std::wstring note;  // at the right of noteBox, in the title's row (the light the picture was balanced for); empty: none
        D2D1_RECT_F noteBox{};
        float labelLeft = 0, trackLeft = 0, trackRight = 0, valueLeft = 0, valueRight = 0, rowH = 0;
        std::vector<SliderRow> rows;
    };
    void Sliders(const SlidersView& v);
    // L, K: the profile's graph in its band (straight on the image, as the adjust UI), the line it is of on the image,
    // and the title and statistics beside the graph, on the side toward the window's middle.
    struct ProfileView {
        bool vertical = false;
        D2D1_RECT_F band{};
        std::wstring title, table;          // the title alone: no line yet
        bool line = false;                  // the line on the image: its centre and its band's edges across, its
        float lineAt = 0, edge0 = 0, edge1 = 0, from = 0, to = 0;  // ends along (client px)
        uint32_t planes = 0;
        D2D1_COLOR_F ink[4]{};
        std::vector<D2D1_POINT_2F> mean[4];    // a plane each: the band's mean along the line
        std::vector<D2D1_POINT_2F> spread[4];  // pairs: the smallest and the largest sample there
        std::wstring hiText, loText;        // the values at the graph's top and bottom (vertical: right and left)
        bool cursor = false;                // the pointer's place along the line, the values there
        float cursorAt = 0;
        D2D1_POINT_2F dots[4]{};
        std::wstring readout;               // one line: the pixel, then the values
        std::wstring readoutStacked;        // the same, the pixel and each value on a line of its own (no room for one)
        // The spectrum of the mean along the line in a box of its own: frequency along (0 .. 0.5 a pixel), amplitude
        // across on a log scale; the bin under the pointer read as the profile's position is.
        bool fft = false;
        D2D1_RECT_F fftBox{};
        std::vector<D2D1_POINT_2F> fftLine[4];
        std::wstring fftTitle, fftHiText, fftLoText, fftEndText;  // the amplitudes of its ends across, the frequency at its end
        bool fftCursor = false;
        float fftCursorAt = 0;
        D2D1_POINT_2F fftDots[4]{};
        std::wstring fftReadout, fftReadoutStacked;
    };
    void Profile(const ProfileView& v);
    D2D1_SIZE_F MonoTextSize(const std::wstring& text) { return mono_ ? TextSize(text, mono_.Get()) : D2D1::SizeF(0, 0); }  // as Profile's text
    // N: the histogram in its box (a line a plane; one plane alone filled under; was: faint behind, the file's own where the
    // picture is adjusted), the values of its ends under it with a word between them (note), the column under the pointer
    // with what it holds, and the statistics below.
    struct RegionView {
        D2D1_RECT_F hist{}, text{};
        uint32_t planes = 0;
        D2D1_COLOR_F ink[4]{};
        std::vector<D2D1_POINT_2F> tops[4], was[4];
        std::wstring loText, hiText, note;
        float cursorX = -1;
        std::wstring readout, table;
    };
    void RegionPanel(const RegionView& v);
    // View > Colour map > Display colour map: map (ColorMap, colormap.h) as a vertical bar, its low end at the bottom.
    // ends: the values of its low (0) and high (1) ends, written below and above it; on a tab (a dark box) when it can
    // be dragged, lit while the mouse is over it or holds it. span: a faint bracket at the bar's left, top..bottom (a
    // DICOM file's own window), with a tick at an end that is on the bar. A mark (clipping warning) is a white arrow
    // at arrowY pointing at the bar from its right, then a chip of its colour and its label, centred on labelY.
    struct BarEnd { std::wstring text; bool tab = false, lit = false; D2D1_RECT_F rect{}; };
    struct BarSpan { bool on = false; float top = 0, bottom = 0; bool topTick = false, bottomTick = false; };
    struct BarMark { bool on = false; float arrowY = 0, labelY = 0; float rgb[3] = {}; std::wstring label; };
    // shape: the map's variation (colormap.h MapShape), drawn as the image has it.
    void ColorBar(const D2D1_RECT_F& bar, uint32_t map, const BarEnd ends[2], const BarSpan& span, const BarMark marks[2], int edge = 0,
                  float shape = 0);
    // The browse list (App's quick browsing): a panel at the window's left, a row an image (its thumbnail, its name
    // and marks), the highlighted row taller with what is known of the file beside its thumbnail. The header (the
    // sort, the place in the list) above, the keys below, a batch job's progress over them. App lays it out (the
    // same boxes take the mouse); this draws it.
    // The browse list (App's quick browsing): the folder's thumbnails straight over the image, no pane. Each in a
    // white box with a dark glow round it, its name, rating and colour edit beside it; the current file's larger, in
    // the middle of the window, the sort order in a tag just above it.
    struct BrowseItem {
        D2D1_RECT_F cell{};                  // the square the thumbnail is fitted in (its box hugs the picture)
        float textLeft = 0, textRight = 0;   // the name and the lines under it, centred on the cell's height
        float textAt = 0;                    // at the top edge: the text's top; at the bottom: its bottom (centred)
        std::shared_ptr<const Thumb> thumb;  // null: not made yet
        bool failed = false, origin = false; // failed: none can be made; origin: the file the list opened on
        enum class Mark : uint8_t { None, Picked, Done, Skipped, Failed } mark = Mark::None;  // its frame's colour and its corner
        std::wstring name, marks;            // marks: the rating's stars and the colour edit, under the name
        std::vector<std::wstring> lines;     // the current file's more, under its marks
        float alpha = 1, focus = 0;          // focus 1: the current file (a wider box, its name larger)
        int sign = 0;                        // on the picture: 1 a click plays it, 2 a click stops it (an animation's frame)
    };
    struct BrowseView {
        std::vector<BrowseItem> items;       // drawn in order: the current file last, over its neighbours
        std::wstring sort, place;            // the tag: the order ("Name"), and the place in the folder ("3 / 5")
        D2D1_POINT_2F tag{};                 // the middle of its bottom edge (tagBelow: of its top edge)
        float tagAlpha = 1, tagFlash = 0;    // tagFlash 1..0: the order just changed
        int edge = 0;                        // the slider's edge (as Edge has it): the text's side, the origin's dot
        bool tagBelow = false;               // the tag under the middle thumbnail (the top edge's)
        D2D1_RECT_F clip{};                  // where the thumbnails are drawn: towards its ends along the edge they fade away
    };
    void BrowseList(const BrowseView& v);
    // A slider's round scroll bar (App::DrawSliderBar): a dark pill along the edge and in it a light one, the knob,
    // for the share of the items the slider shows; while held, the place it stands for on a dark box beside it, on
    // the window's side of labelAt (labelSide: the slider's edge, as Edge has it).
    struct SliderBarView {
        D2D1_RECT_F track{}, knob{};
        float alpha = 1;
        bool hot = false, held = false;
        std::wstring label;
        D2D1_POINT_2F labelAt{};
        int labelSide = 0;
    };
    void SliderBar(const SliderBarView& v);
    // The quick help (F1): a black box in the middle of the window, white and gray alone, the same size on each of its
    // three pages: 1 the keyboard and the mouse with what their keys do now, 2 going through a folder and its files, 3
    // brightness and colour. App gives the text and the keys (App::DrawHelp); this lays it out and draws it
    // (hudhelp.cpp). In a window too small for the drawings (some 1000 px at 100%) the same is listed in columns.
    struct HelpKey {               // a key of page 1's keyboard
        float x = 0, y = 0, w = 1, h = 1;  // in key widths, from the keyboard's top left
        std::wstring name, label;  // on the cap; what it does (empty: nothing, the key drawn faint)
        bool modifier = false, held = false;  // Ctrl, Shift, Alt: held, drawn white
        bool operator==(const HelpKey&) const = default;
    };
    struct HelpRow {
        std::vector<std::wstring> keys;  // a cap each
        std::wstring text;
        bool operator==(const HelpRow&) const = default;
    };
    struct HelpGroup {
        std::wstring title;
        std::vector<HelpRow> rows;
        int column = 0;            // page 2: under the drawing, in the middle, at the right
        bool operator==(const HelpGroup&) const = default;
    };
    struct HelpTool {              // page 3: a panel's key, its name, how it works
        std::wstring key, title, text;
        bool operator==(const HelpTool&) const = default;
    };
    enum HelpMouse : int { kMouseLeft, kMouseDouble, kMouseSide, kMouseWheel, kMouseMiddle, kMouseRight, kHelpMouse };
    struct HelpView {
        int page = 1;
        std::wstring nextKey, closeKey;       // F1, Esc
        std::vector<HelpKey> keys;            // page 1
        HelpRow mouse[kHelpMouse];            // page 1: the gesture as its one key, what it does
        std::wstring intro;                   // page 2: under its drawing
        HelpTool tools[4];                    // page 3: B H J C
        bool classic = false;                 // ... B, H and J as sliders
        std::vector<HelpGroup> groups;        // page 1: the often used; 3: a column each
        int edge = 0;                         // page 2's drawing: the browse list's edge (as Edge has it)
        float bottom = 0;                     // the status bar's height
        bool operator==(const HelpView&) const = default;
    };
    void Help(const HelpView& v);
    void HelpClosed() { helpBitmap_.Reset(); }  // (its picture let go)
    // Panels anchored top left (the info panel) start this far right: the browse list's room.
    void SetLeftInset(float x) { leftInset_ = x; }
    void SetTopInset(float y) { topInset_ = y; }  // the info panel and a toast below this (an icon bar or slider at the top)
    // HDR (FP16 scRGB) swap chain: colours are sRGB values meant for SDR white, so they are linearised and
    // scaled to the Windows SDR white level (whiteScale = SDR white / 80 cd/m2). 0 = SDR swap chain.
    void SetWhiteScale(float whiteScale) { whiteScale_ = whiteScale; }

private:
    void BindTarget();
    void ReleaseTarget();
    void SetBrush(const D2D1_COLOR_F& c);
    // A line of text straight over the image, without a box: a dark edge under it keeps it readable on anything.
    void Ink(const std::wstring& text, IDWriteTextFormat* fmt, const D2D1_RECT_F& box, DWRITE_TEXT_ALIGNMENT align,
             DWRITE_PARAGRAPH_ALIGNMENT paragraph, const D2D1_COLOR_F& colour);
    // The glow of the adjust UI: draw runs twice, first with glow_ set (every stroke dark, faint and wider by about
    // 1.5 px each side, text in a dark halo), then as it is, so no glow ever covers a line. What draw strokes goes
    // through Pen (the colour), W (the width) and the helpers below.
    void Glowing(const std::function<void()>& draw);
    void Pen(const D2D1_COLOR_F& c, float glow = 1.0f);  // c, or in the glow pass black at glow x c's alpha
    float W(float width) const;
    void Line(D2D1_POINT_2F a, D2D1_POINT_2F b, float width, ID2D1StrokeStyle* style = nullptr);
    void Ring(const D2D1_ELLIPSE& e, float width, ID2D1StrokeStyle* style = nullptr);
    void Disc(D2D1_POINT_2F c, float rx, float ry);  // filled
    // The sliders' glow: draw strokes a line of the width it is given, dark, a few times, each wider and fainter.
    void SoftGlow(float width, float alpha, const std::function<void(float)>& draw);
    // A line of the original's in a pad, under the pad's own: thin and faint on a soft dark glow (within Glowing, once).
    void Faded(const D2D1_COLOR_F& c, float width, const std::function<void(float)>& draw);
    ComPtr<ID2D1LinearGradientBrush> SliderBrush(SliderInk ink, float left, float right, float alpha);
    void Fill(ID2D1Geometry* g);
    ComPtr<ID2D1PathGeometry> Triangle(D2D1_POINT_2F a, D2D1_POINT_2F b, D2D1_POINT_2F c);
    void Polyline(const std::vector<D2D1_POINT_2F>& pts, float width, ID2D1StrokeStyle* style = nullptr);  // null: mitred
    D2D1_SIZE_F TextSize(const std::wstring& text, IDWriteTextFormat* fmt);
    void Text(const std::wstring& text, IDWriteTextFormat* fmt, const D2D1_RECT_F& box, DWRITE_TEXT_ALIGNMENT align,
              DWRITE_PARAGRAPH_ALIGNMENT paragraph, const D2D1_COLOR_F& colour);
    void Handle(float x, float y);       // the handle of a control: a white ring
    void FootShapes(const PanelFootView& v);  // PanelFoot's drawing, for the pass Glowing is in
    // The icon of tool i (0 B, 1 H, 2 J, 3 C, 4 .. 7 the measure tools and the tags) or button (8 rotate, 9 and 10
    // flip) in its square; state: the rotate button's quarters, a flip button's flip.
    void Icon(int i, const D2D1_RECT_F& box, float alpha, int state = 0);
    // The small icon of a panel section's rule (one of the kRule letters) in its square: a camera, a picture, a map
    // pin, a sparkle (FITS), a heartbeat (DICOM), a tag (XMP), a half-filled disc (colours and light), a gear (debug); or a
    // line's (kIcon): a page (the file),
    // a folder.
    void PanelIcon(wchar_t icon, const D2D1_RECT_F& box);  // a kRule or kIcon letter's, in that square
    // How an HDR picture's light is spread, in box: the pixels at each brightness, in stops from SDR white, what is over it in
    // gold; its measured peak (white) and the peak its file declares (blue) as upright lines, named above them.
    void LightGraph(const LightCurve& g, const D2D1_RECT_F& box);

    Renderer* renderer_ = nullptr;
    bool ready_ = false;
    float scale_ = 1.0f;
    float whiteScale_ = 0.0f;
    float dim_ = 1.0f;
    float leftInset_ = 0.0f, topInset_ = 0.0f;
    bool glow_ = false;
    // The browse list's thumbnails as bitmaps, under their Thumb's serial (made again for another white level).
    std::unordered_map<uint64_t, ComPtr<ID2D1Bitmap1>> thumbBitmaps_;
    struct LineLayouts { ComPtr<IDWriteTextLayout> halo, ink; uint64_t used = 0; };
    std::unordered_map<std::wstring, LineLayouts> lines_;  // BrowseList's lines, kept while they are drawn
    uint64_t lineFrame_ = 0;
    float thumbWhite_ = -1.0f;
    ID2D1Bitmap1* ThumbBitmap(const Thumb& t);
    ComPtr<ID2D1Factory1> factory_;
    ComPtr<ID2D1Device> device_;
    ComPtr<ID2D1DeviceContext> dc_;
    ComPtr<ID2D1Bitmap1> target_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<IDWriteTextFormat> ui_, mono_, big_;
    ComPtr<IDWriteTextFormat> uiTrim_;  // ui_, a line too long for its box ending in "..."
    ComPtr<IDWriteTextFormat> badge_;   // the status bar's channel icon: small, bold
    ComPtr<IDWriteTextFormat> small_;   // StripMark's name, too long for its frame ending in "..."
    ComPtr<IDWriteInlineObject> smallEllipsis_;
    struct MarkText {
        ComPtr<IDWriteTextLayout> layout;
        float width = 0.0f;  // whole, px
    };
    std::unordered_map<std::wstring, MarkText> markTexts_;  // the names laid out at this scale
    enum HelpFont : int { kHfHead, kHfCap, kHfLabel, kHfText, kHfSmall, kHelpFonts };
    ComPtr<IDWriteTextFormat> helpFonts_[kHelpFonts];  // Help's, made at its first page for its size there
    float helpSize_ = 0.0f;
    // The page as it was drawn last: drawn again only when something in it, the window's size or the white level changes.
    ComPtr<ID2D1Bitmap1> helpBitmap_;
    HelpView helpShown_;
    D2D1_POINT_2F helpAt_{};
    float helpFor_[4] = {};  // the window's width and height, scale_, whiteScale_
    void DrawHelpPage(const HelpView& v);  // into helpBitmap_, its place helpAt_
    struct HelpCanvas;  // hudhelp.cpp
    float monoCell_ = 0.0f;             // the width of one of mono_'s cells (0: not measured at this scale yet)
    float ChannelIcon(ShownChannel c, float x, float midY);  // drawn at x, centred on midY; its width
    float PageStrip(const StatusStrip& s, float x, float midY, float maxWidth);  // the same, for the pages or frames
    float LensIcon(bool corrected, float x, float midY);  // the same, for a developed camera RAW's lens correction
    // The three one after the other, as the status panel starts: where what follows them goes.
    float StatusIcons(ShownChannel c, const StatusStrip& strip, int lens, float x, float midY, float maxStrip);
    float TagsWidth(const std::vector<std::wstring>& tags, std::vector<float>& each);  // the status panel's tags; 0: none
    void DrawTags(const std::vector<std::wstring>& tags, const std::vector<float>& each, float x, float midY);
    float IslandMargin() const { return std::round(8.0f * scale_); }  // StatusIsland's, from the window's edge
    std::wstring islandKey_;    // StatusIsland's, and the width it had for that
    float islandWidth_ = 0.0f;
    ComPtr<IDWriteInlineObject> ellipsis_;
    ComPtr<ID2D1SolidColorBrush> brush_, starOn_, starOff_, label_;
    ComPtr<ID2D1SolidColorBrush> link_;  // made with the first link drawn
    ComPtr<ID2D1LinearGradientBrush> ends_;  // BrowseList's: clear at a strip's two ends (made for a strip endsLen_ long)
    float endsLen_ = 0, endsFade_ = 0;
    ComPtr<ID2D1StrokeStyle> dash_;
    ComPtr<ID2D1StrokeStyle> round_;  // round caps and joins: an outline drawn as with a pen
    std::vector<D2D1_RECT_F> stars_, links_;
    D2D1_COLOR_F Shade(const D2D1_COLOR_F& c) const;  // c as SetBrush draws it (dimmed; on an HDR swap chain, linear)
    // The stars of layout (text: what it lays out) in gold and gray, a little larger than the text, and a label's
    // dot in its colour. Before the layout is measured: the stars widen the line.
    void PaintStars(IDWriteTextLayout* layout, const std::wstring& text, float alpha = 1.0f);
    void TintStars(const std::wstring& text, float alpha);
    // Where each star of a layout PaintStars did is, laid out at origin.
    void StarRects(IDWriteTextLayout* layout, const std::wstring& text, D2D1_POINT_2F origin, std::vector<D2D1_RECT_F>& out);
};

} // namespace deneb
