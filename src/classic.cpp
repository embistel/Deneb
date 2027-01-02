// The classic adjust panels (Settings > View > Adjust panel style > Classic): in the place of the brightness / contrast square
// (B), of the levels strip (H) and of the colour circle (J) a slider for each of their values, one under the other. The curves
// keep their square. The values, the press that is one undo step, the region a selection makes, the foot's tabs and what is saved
// are the pads'; here is only which value a slider is of and what the mouse does with it.
#include "app.h"
#include "appshared.h"
#include "util.h"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <iterator>

namespace deneb {

namespace {

// Brightness and contrast, the tone levels (the three handles across, then their heights), and the colour's.
enum Row : int { kBrightness, kContrast, kBlack, kGamma, kWhite, kShadows, kMidtones, kHighlights, kRed, kGreen, kBlue, kHue, kSaturation };

constexpr float kRowH = 31, kGroupGap = 12;  // px (at 100%): a row, and between two groups and under the last
constexpr double kGammaEnd = 3.5;      // the gamma at the slider's right end; 1 / it at the left (the middle: 1)
constexpr double kFine = 0.25;         // Shift held: the knob goes this much of the pointer's way
constexpr double kDetent = 2.5;        // px (at 100%) about 0 that are 0 while a knob is dragged (not with Shift)
constexpr double kReach = 8.0;         // px from a knob where a press takes it as it is
constexpr double kWheelStepMs = 800;   // notches on one slider this close together are one undo step

double End(int row) { return row == kHue ? 180.0 : 100.0; }  // the value at the right end, less it at the left

// Black and white points go from 0 at the left to `top` (1/10000 of white: the image's headroom) at the right.
bool IsPoint(int row) { return row == kBlack || row == kWhite; }
double PlaceOfPoint(int v, int top) { return 200.0 * v / top - 100.0; }

// The place of a row's value, -End .. End: the value itself, but for the gamma (its logarithm). A CMYK picture's balance
// is written as the inks it gives (red up is cyan down), as the circle does.
double PlaceOf(const Adjust& a, int row, bool cmyk, int top)
{
    const double ink = cmyk ? -1.0 : 1.0;
    switch (row) {
    case kBrightness: return a.brightness;
    case kContrast: return a.contrast;
    case kBlack: return PlaceOfPoint(a.black, top);
    case kWhite: return PlaceOfPoint(a.white, top);
    case kMidtones: return a.midContrast;
    case kGamma: return std::clamp(100.0 * std::log(LevelsGamma(a.mid)) / std::log(kGammaEnd), -100.0, 100.0);
    case kShadows: return a.shadow;
    case kHighlights: return a.highlight;
    case kRed: return ink * a.red;
    case kGreen: return ink * a.green;
    case kBlue: return ink * a.blue;
    case kHue: return a.hue;
    default: return a.saturation;
    }
}

// Where the row's neutral value is: the middle, but for the points.
double ZeroOf(int row, int top) { return IsPoint(row) ? PlaceOfPoint(row == kWhite ? kLevelsUnit : 0, top) : 0.0; }

bool IsSet(const Adjust& a, int row)
{
    return row == kGamma ? a.mid != 500 : row == kBlack ? a.black != 0 : row == kWhite ? a.white != kLevelsUnit : PlaceOf(a, row, false, kLevelsUnit) != 0;
}

const wchar_t* LabelOf(int row, bool cmyk)
{
    static const wchar_t* const kLabels[] = {L"Brightness", L"Contrast", L"Black", L"Gamma", L"White", L"Shadows", L"Midtones", L"Highlights",
                                             L"Red", L"Green", L"Blue", L"Hue", L"Saturation"};
    static const wchar_t* const kInks[] = {L"Cyan", L"Magenta", L"Yellow"};
    return cmyk && row >= kRed && row <= kBlue ? kInks[row - kRed] : kLabels[row];
}

std::wstring ValueOf(const Adjust& a, int row, bool cmyk)
{
    if (row == kGamma) {
        wchar_t t[16];
        swprintf(t, std::size(t), L"%.2f", LevelsGamma(a.mid));
        return t;
    }
    if (IsPoint(row)) return PointText(row == kBlack ? a.black : a.white);
    return SignedText(int(std::lround(PlaceOf(a, row, cmyk, kLevelsUnit)))) + (row == kHue ? L"\u00B0" : L"");
}

bool Inside(const D2D1_RECT_F& r, int x, int y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

} // namespace

void App::ClassicRange(int& first, int& last) const
{
    static_assert(kSaturation + 1 == kClassicRows);
    first = tool_ == Tool::Tone ? kBrightness : tool_ == Tool::Levels ? kBlack : kRed;
    last = tool_ == Tool::Tone ? kBlack : tool_ == Tool::Levels ? kRed : kClassicRows;
}

float App::ClassicHeight() const
{
    int first = 0, last = 0;
    ClassicRange(first, last);
    return std::round(kRowH * DpiScale()) * float(last - first) + std::round(kGroupGap * DpiScale()) * (tool_ == Tool::Tone ? 1.0f : 2.0f);
}

App::ClassicLayout App::ClassicGeometry() const
{
    const float s = DpiScale();
    ClassicLayout l;
    l.panel = ToolPanelRect();
    ClassicRange(l.first, l.last);
    const float pad = std::round(10 * s), gap = std::round(kGroupGap * s);
    const RECT area = ToolControlRect();  // under the title, over the foot
    l.labelLeft = l.panel.left + pad;
    l.valueRight = l.panel.right - pad;
    l.valueLeft = l.valueRight - std::round(42 * s);
    l.trackRight = l.valueLeft - std::round(8 * s);
    l.trackLeft = std::min(l.labelLeft + std::round(78 * s), l.trackRight - std::round(40 * s));
    // Two groups, a gap between them: the points across and the heights, the balance and the hue with the saturation.
    // Brightness and contrast are one.
    l.rowH = std::max(1.0f, std::floor((float(area.bottom - area.top) - (tool_ == Tool::Tone ? 1 : 2) * gap) / float(l.last - l.first)));
    float y = float(area.top);
    for (int i = l.first; i < l.last; ++i) {
        if (i == kShadows || i == kHue) y += gap;
        l.rowTop[i] = y;
        y += l.rowH;
    }
    return l;
}

App::ClassicSpot App::ClassicAt(int x, int y) const
{
    ClassicSpot at;
    if (!ClassicPanel() || !InToolPanel(x, y)) return at;
    const ClassicLayout l = ClassicGeometry();
    for (int i = l.first; i < l.last; ++i) {
        if (y < l.rowTop[i] || y >= l.rowTop[i] + l.rowH) continue;
        const float reach = std::round(7 * DpiScale());  // a knob at an end reaches past the line
        at.row = i;
        at.part = x >= l.valueLeft ? ClassicPart::Value : x >= l.trackLeft - reach && x < l.trackRight + reach ? ClassicPart::Track : ClassicPart::Label;
    }
    return at;
}

void App::ClassicSet(Adjust& a, int row, double place)
{
    const int v = int(std::lround(std::clamp(place, -End(row), End(row)))), ink = image_ && image_->IsCmyk() ? -v : v;
    const int top = LevelsTop(), point = int(std::lround((std::clamp(place, -100.0, 100.0) + 100.0) / 200.0 * top));
    switch (row) {  // (black and white keep apart, as the strip's handles do)
    case kBrightness: a.brightness = v; break;
    case kContrast:  // it turns about the image's median, as in the square (SetToolValue)
        a.contrast = v;
        if (!v) a.pivot = 0;
        else if (!a.pivot) a.pivot = ContrastPivot();
        break;
    case kBlack: a.black = std::clamp(point, 0, std::max(0, a.white - kLevelsGap)); break;
    case kWhite: a.white = std::clamp(point, a.black + kLevelsGap, std::max(top, a.black + kLevelsGap)); break;
    case kMidtones: a.midContrast = v; break;
    case kGamma: a.mid = MidOfGamma(std::pow(kGammaEnd, std::clamp(place, -100.0, 100.0) / 100.0)); break;
    case kShadows: a.shadow = v; break;
    case kHighlights: a.highlight = v; break;
    case kRed: a.red = ink; break;
    case kGreen: a.green = ink; break;
    case kBlue: a.blue = ink; break;
    case kHue: a.hue = std::min(v, 179); break;  // (180 is -180, as the ring has it: WrapHue)
    case kSaturation: a.saturation = v; break;
    default: break;
    }
}

// One undo step: the row's value put to place.
void App::ClassicPut(int row, double place)
{
    if (!BeginToolEdit()) return;
    Adjust a = adjustStart_;
    ClassicSet(a, row, place);
    StoreTarget(a);
    ToolRelease(false);
}

bool App::ClassicPress(int x, int y, bool right)
{
    const ClassicSpot at = ClassicAt(x, y);
    if (at.row < 0) return true;
    if (right) {  // as in the pads: back to 0
        ClassicPut(at.row, ZeroOf(at.row, LevelsTop()));
        return true;
    }
    if (at.part == ClassicPart::Value) {
        ClassicAsk(at.row);
        return true;
    }
    if (at.part != ClassicPart::Track || !BeginToolEdit()) return true;
    const ClassicLayout l = ClassicGeometry();
    const double mid = (l.trackLeft + l.trackRight) * 0.5, half = (l.trackRight - l.trackLeft) * 0.5;
    const double knob = mid + PlaceOf(adjustStart_, at.row, image_->IsCmyk(), LevelsTop()) / End(at.row) * half;
    classicRow_ = at.row;
    classicLast_ = x;
    toolDrag_ = true;
    SetCapture(hwnd_);
    // On the knob it is taken where it is (a press alone moves nothing); elsewhere it comes to the pointer.
    const bool held = std::fabs(knob - x) <= kReach * DpiScale();
    classicX_ = held ? knob : x;
    classicJump_ = held ? -1 : at.row;
    classicJumpMs_ = NowMs();
    if (!held) ClassicApply(false);
    else Invalidate();
    return true;
}

// The knob to classicX_: not clamped there, so a pointer past an end takes the knob back only as it returns to it.
void App::ClassicApply(bool fine)
{
    const ClassicLayout l = ClassicGeometry();
    const double mid = (l.trackLeft + l.trackRight) * 0.5, half = (l.trackRight - l.trackLeft) * 0.5;
    const double zero = ZeroOf(classicRow_, LevelsTop()) / End(classicRow_) * half;  // the neutral value's place
    const double off = !fine && std::fabs(classicX_ - mid - zero) <= kDetent * DpiScale() ? zero : classicX_ - mid;
    Adjust a = adjustStart_;
    ClassicSet(a, classicRow_, off / half * End(classicRow_));
    StoreTarget(a);
}

void App::ClassicMove(int x, bool fine)
{
    if (classicRow_ < 0 || x == classicLast_) return;
    classicX_ += (x - classicLast_) * (fine ? kFine : 1.0);
    classicLast_ = x;
    classicJump_ = -1;
    ClassicApply(fine);
}

// Two quick clicks on a slider (not on its number): back to 0. The first of them, when it brought the knob there, is
// taken back: one undo step leads to the value before both.
bool App::ClassicDoubleClick(int x, int y)
{
    const ClassicSpot at = ClassicAt(x, y);
    if (at.row < 0 || at.part == ClassicPart::Value || !ToolUsable(tool_, false)) return false;
    if (classicJump_ == at.row && NowMs() - classicJumpMs_ < GetDoubleClickTime() + 200.0)
        if (FileAdjust* fa = AdjustOf(ShownPath())) fa->history.TakeBack(fa->set);
    classicJump_ = -1;
    ClassicPut(at.row, ZeroOf(at.row, LevelsTop()));
    return true;
}

// A notch over a slider: 1 (the gamma 0.05, the black and white points 0.005), ten times that with Ctrl.
bool App::ClassicWheel(int delta, bool ctrl, POINT p)
{
    const ClassicSpot at = ClassicAt(p.x, p.y);
    if (at.row < 0) return false;
    if (!ToolUsable(tool_, false)) return true;
    const std::wstring key = AdjustKey(ShownPath());
    const FileAdjust* had = AdjustOf(ShownPath());
    const bool on = classicWheelRow_ == at.row && classicWheelKey_ == key && NowMs() - classicWheelMs_ < kWheelStepMs;
    if (!on) classicWheel_ = 0;
    classicWheel_ += delta;
    const int notches = classicWheel_ / WHEEL_DELTA;
    const bool more = on && had && had->history.CanUndo() && had->set == classicWheelSet_;  // the step before goes on
    classicWheelRow_ = at.row;
    classicWheelKey_ = key;
    classicWheelMs_ = NowMs();
    if (!notches) return true;
    classicWheel_ -= notches * WHEEL_DELTA;
    if (!BeginToolEdit()) return true;
    const double by = notches * (ctrl ? 10.0 : 1.0);
    Adjust a = adjustStart_;
    if (at.row == kGamma) a.mid = MidOfGamma(std::max(0.05, (std::round(LevelsGamma(a.mid) * 20.0) + by) / 20.0));
    else if (IsPoint(at.row)) ClassicSet(a, at.row, PlaceOfPoint((at.row == kBlack ? a.black : a.white) + int(by * kLevelsUnit / 200), LevelsTop()));
    else ClassicSet(a, at.row, PlaceOf(a, at.row, image_->IsCmyk(), kLevelsUnit) + by);
    StoreTarget(a);
    if (FileAdjust* fa = more ? AdjustOf(ShownPath()) : nullptr) {
        fa->history.TakeBack(adjustBefore_);
        adjustStart_ = classicWheelStart_;
    } else {
        classicWheelStart_ = adjustStart_;
    }
    ToolRelease(false);
    const FileAdjust* now = AdjustOf(ShownPath());
    classicWheelSet_ = now ? now->set : AdjustSet{};
    return true;
}

// A click on a number: it is asked for in a box by it.
void App::ClassicAsk(int row)
{
    const bool cmyk = image_->IsCmyk();
    const Adjust a = ShownAdjust();
    std::wstring text = ValueOf(a, row, cmyk), caption = LabelOf(row, cmyk);
    if (!text.empty() && text.back() == L'\u00B0') text.pop_back();
    if (row == kGamma) {
        wchar_t range[48];
        swprintf(range, std::size(range), L" (%.2f..%.2f)", LevelsGamma(kMidMax), LevelsGamma(kMidMin));
        caption += range;
    } else if (IsPoint(row)) {
        wchar_t range[48];
        swprintf(range, std::size(range), L" (0..%g)", double(LevelsTop()) / kLevelsUnit);
        caption += range;
    } else {
        caption += row == kHue ? L" (-180..179)" : L" (-100..100)";
    }
    const ClassicLayout l = ClassicGeometry();
    if (!AskText(POINT{LONG(l.valueLeft), LONG(l.rowTop[row] + l.rowH * 0.5f)}, caption, text)) return;
    if (!ClassicPanel() || !image_ || row < ClassicGeometry().first || row >= ClassicGeometry().last || !ToolUsable(tool_, false)) return;  // (the box's loop ran the window's messages)
    std::replace(text.begin(), text.end(), L',', L'.');
    const wchar_t* from = text.c_str();
    wchar_t* end = nullptr;
    const double v = std::wcstod(from, &end);
    while (*end == L' ' || *end == L'\u00B0' || *end == L'%') ++end;
    if (end == from || *end || !std::isfinite(v) || (row == kGamma && v <= 0)) {
        Toast(L"A number, as " + ValueOf(a, row, cmyk), 1800);
        return;
    }
    if (row != kGamma) {
        ClassicPut(row, IsPoint(row) ? 200.0 * v * kLevelsUnit / LevelsTop() - 100.0 : v);
        return;
    }
    if (!BeginToolEdit()) return;
    Adjust n = adjustStart_;
    n.mid = MidOfGamma(v);  // (past the slider's ends too, as far as the levels take it)
    StoreTarget(n);
    ToolRelease(false);
}

void App::DrawClassic()
{
    const ClassicLayout l = ClassicGeometry();
    const Adjust a = ShownAdjust();
    const bool cmyk = image_->IsCmyk();
    const int top = LevelsTop();
    const bool usable = ToolUsable(tool_, false);
    const AdjustSet was = MarkedOriginal();
    Hud::SlidersView v;
    v.labelLeft = l.labelLeft;
    v.trackLeft = l.trackLeft;
    v.trackRight = l.trackRight;
    v.valueLeft = l.valueLeft;
    v.valueRight = l.valueRight;
    v.rowH = l.rowH;
    for (int i = l.first; i < l.last; ++i) {
        Hud::SliderRow r;
        r.label = LabelOf(i, cmyk);
        r.value = ValueOf(a, i, cmyk);
        r.y = l.rowTop[i] + l.rowH * 0.5f;
        r.at = float(PlaceOf(a, i, cmyk, top) / End(i));
        r.zero = float(ZeroOf(i, top) / End(i));
        r.marked = !was.Empty() && ValueOf(was.base, i, cmyk) != r.value;  // where the original has another
        r.was = float(PlaceOf(was.base, i, cmyk, top) / End(i));
        // The balance's lines go from the colour a slider takes away (or its ink's light) to the one it adds.
        r.ink = i >= kRed && i <= kBlue ? (cmyk ? Hud::SliderInk::Cyan : Hud::SliderInk::Red) : i == kHue ? Hud::SliderInk::Hue
                : i == kSaturation ? Hud::SliderInk::Saturation : Hud::SliderInk::Plain;
        if (i > kRed && i <= kBlue) r.ink = Hud::SliderInk(int(r.ink) + i - kRed);  // (Green, Blue; Magenta, Yellow)
        r.set = IsSet(a, i);
        r.held = toolDrag_ && classicRow_ == i;
        r.hot = usable && (toolDrag_ ? r.held : classicHot_.row == i);
        r.valueHot = r.hot && !toolDrag_ && classicHot_.part == ClassicPart::Value;
        v.rows.push_back(std::move(r));
    }
    hud_.Sliders(v);
}

} // namespace deneb
