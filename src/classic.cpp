// The classic colour panel (Settings > View > Adjust panel style > Classic): a slider for each value of the pads of B, H
// and J, one under the other, in the pads' place beside the icon bar. It is the panel of Tool::Tone while that style is
// on (SetTool makes H and J open it too). The values, the press that is one undo step, the region a selection makes and
// what is saved are the pads'; here is only which value a slider is of and what the mouse does with it.
#include "app.h"
#include "appshared.h"
#include "util.h"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <iterator>

namespace deneb {

namespace {

enum Row : int { kBrightness, kContrast, kGamma, kShadows, kHighlights, kRed, kGreen, kBlue, kHue, kSaturation };

constexpr double kGammaEnd = 3.5;      // the gamma at the slider's right end; 1 / it at the left (the middle: 1)
constexpr double kFine = 0.25;         // Shift held: the knob goes this much of the pointer's way
constexpr double kDetent = 2.5;        // px (at 100%) about 0 that are 0 while a knob is dragged (not with Shift)
constexpr double kReach = 8.0;         // px from a knob where a press takes it as it is
constexpr double kWheelStepMs = 800;   // notches on one slider this close together are one undo step

double End(int row) { return row == kHue ? 180.0 : 100.0; }  // the value at the right end, less it at the left

// The place of a row's value, -End .. End: the value itself, but for the gamma (its logarithm). A CMYK picture's balance
// is written as the inks it gives (red up is cyan down), as the circle does.
double PlaceOf(const Adjust& a, int row, bool cmyk)
{
    const double ink = cmyk ? -1.0 : 1.0;
    switch (row) {
    case kBrightness: return a.brightness;
    case kContrast: return a.contrast;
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

bool IsSet(const Adjust& a, int row) { return row == kGamma ? a.mid != 500 : PlaceOf(a, row, false) != 0; }

const wchar_t* LabelOf(int row, bool cmyk)
{
    static const wchar_t* const kLabels[] = {L"Brightness", L"Contrast", L"Gamma", L"Shadows", L"Highlights",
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
    return SignedText(int(std::lround(PlaceOf(a, row, cmyk)))) + (row == kHue ? L"\u00B0" : L"");
}

bool Inside(const D2D1_RECT_F& r, int x, int y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

} // namespace

App::ClassicLayout App::ClassicGeometry() const
{
    static_assert(kSaturation + 1 == kClassicRows);
    const float s = DpiScale();
    ClassicLayout l;
    l.panel = ToolPanelRect();
    // A window too low for all of it has no title and the rows closer together.
    const float high = l.panel.bottom - l.panel.top;
    l.low = high < std::round((28 + 2 * 8 + 32 + 15 * float(kClassicRows)) * s);
    const float pad = std::round(10 * s), gap = std::round((l.low ? 2 : 8) * s), title = l.low ? 0.0f : std::round(28 * s);
    const float foot = std::round((l.low ? 24 : 32) * s);
    l.labelLeft = l.panel.left + pad;
    l.valueRight = l.panel.right - pad;
    l.valueLeft = l.valueRight - std::round(42 * s);
    l.trackRight = l.valueLeft - std::round(8 * s);
    l.trackLeft = std::min(l.labelLeft + std::round(78 * s), l.trackRight - std::round(40 * s));
    // Three groups, a gap between them: the light, the balance, hue and saturation.
    l.rowH = std::max(1.0f, std::floor((high - title - foot - 2 * gap) / float(kClassicRows)));
    float y = l.panel.top + title;
    for (int i = 0; i < kClassicRows; ++i) {
        if (i == kRed || i == kHue) y += gap;
        l.rowTop[i] = y;
        y += l.rowH;
    }
    const float h = std::round(24 * s), top = l.panel.bottom - h;
    l.reset = D2D1::RectF(l.labelLeft - std::round(4 * s), top, l.labelLeft + std::round(62 * s), top + h);
    l.original = D2D1::RectF(l.valueRight - std::round(72 * s), top, l.valueRight + std::round(4 * s), top + h);
    const float middle = std::round((l.reset.right + l.original.left) * 0.5f), half = std::min(std::round(32 * s), (l.original.left - l.reset.right) * 0.5f);
    l.presets = D2D1::RectF(middle - half, top, middle + half, top + h);
    return l;
}

bool App::ClassicUsable(int row) const { return image_ && (row < kRed || image_->srcChannels >= 3); }

App::ClassicSpot App::ClassicAt(int x, int y) const
{
    ClassicSpot at;
    if (!ClassicPanel() || !InToolPanel(x, y)) return at;
    const ClassicLayout l = ClassicGeometry();
    for (int i = 0; i < kClassicRows; ++i) {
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
    switch (row) {
    case kBrightness: a.brightness = v; break;
    case kContrast:  // it turns about the image's median, taken as it starts from 0 (as B's pad: SetToolValue)
        a.contrast = v;
        if (v == 0) a.pivot = 0;
        else if (a.pivot == 0) a.pivot = ContrastPivot();
        break;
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
    if (!ClassicUsable(at.row)) {
        Toast(L"R G B, hue and saturation: of RGB images only", 1500);
        return true;
    }
    if (right) {  // as in the pads: back to 0
        ClassicPut(at.row, 0);
        return true;
    }
    if (at.part == ClassicPart::Value) {
        ClassicAsk(at.row);
        return true;
    }
    if (at.part != ClassicPart::Track || !BeginToolEdit()) return true;
    const ClassicLayout l = ClassicGeometry();
    const double mid = (l.trackLeft + l.trackRight) * 0.5, half = (l.trackRight - l.trackLeft) * 0.5;
    const double knob = mid + PlaceOf(adjustStart_, at.row, image_->IsCmyk()) / End(at.row) * half;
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
    const double off = !fine && std::fabs(classicX_ - mid) <= kDetent * DpiScale() ? 0.0 : classicX_ - mid;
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
    if (at.row < 0 || at.part == ClassicPart::Value || !ClassicUsable(at.row)) return false;
    if (classicJump_ == at.row && NowMs() - classicJumpMs_ < GetDoubleClickTime() + 200.0)
        if (FileAdjust* fa = AdjustOf(ShownPath())) fa->history.TakeBack(fa->set);
    classicJump_ = -1;
    ClassicPut(at.row, 0);
    return true;
}

// A notch over a slider: 1 (the gamma 0.05), ten times that with Ctrl.
bool App::ClassicWheel(int delta, bool ctrl, POINT p)
{
    const ClassicSpot at = ClassicAt(p.x, p.y);
    if (at.row < 0) return false;
    if (!ClassicUsable(at.row)) return true;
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
    else ClassicSet(a, at.row, PlaceOf(a, at.row, image_->IsCmyk()) + by);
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
    } else {
        caption += row == kHue ? L" (-180..179)" : L" (-100..100)";
    }
    const ClassicLayout l = ClassicGeometry();
    if (!AskText(POINT{LONG(l.valueLeft), LONG(l.rowTop[row] + l.rowH * 0.5f)}, caption, text)) return;
    if (!ClassicPanel() || !image_ || !ClassicUsable(row)) return;  // (the box's loop ran the window's messages)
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
        ClassicPut(row, v);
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
    Hud::SlidersView v;
    if (!l.low) v.title = hasRoi_ ? L"Adjust colours \u00B7 ROI" : L"Adjust colours";
    v.titleBox = D2D1::RectF(l.labelLeft, l.panel.top, l.valueRight, l.panel.top + 24 * DpiScale());
    v.labelLeft = l.labelLeft;
    v.trackLeft = l.trackLeft;
    v.trackRight = l.trackRight;
    v.valueLeft = l.valueLeft;
    v.valueRight = l.valueRight;
    v.rowH = l.rowH;
    for (int i = 0; i < kClassicRows; ++i) {
        Hud::SliderRow r;
        r.label = LabelOf(i, cmyk);
        r.value = ValueOf(a, i, cmyk);
        r.y = l.rowTop[i] + l.rowH * 0.5f;
        r.at = float(PlaceOf(a, i, cmyk) / End(i));
        // The balance's lines go from the colour a slider takes away (or its ink's light) to the one it adds.
        r.ink = i >= kRed && i <= kBlue ? (cmyk ? Hud::SliderInk::Cyan : Hud::SliderInk::Red) : i == kHue ? Hud::SliderInk::Hue
                : i == kSaturation ? Hud::SliderInk::Saturation : Hud::SliderInk::Plain;
        if (i > kRed && i <= kBlue) r.ink = Hud::SliderInk(int(r.ink) + i - kRed);  // (Green, Blue; Magenta, Yellow)
        r.usable = ClassicUsable(i);
        r.set = IsSet(a, i);
        r.held = toolDrag_ && classicRow_ == i;
        r.hot = r.usable && (toolDrag_ ? r.held : classicHot_.row == i);
        r.valueHot = r.hot && !toolDrag_ && classicHot_.part == ClassicPart::Value;
        v.rows.push_back(std::move(r));
    }
    v.reset = l.reset;
    v.resetHot = panelHot_ == 3;
    v.resetActive = a.HasTone() || a.HasLevels() || a.HasColor();
    v.presets = l.presets;
    v.presetsHot = panelHot_ == 7;
    const FileAdjust* fa = AdjustOf(ShownPath());
    v.original = l.original;
    v.originalHot = panelHot_ == 6 || keyNoAdjust_;
    v.originalActive = fa && !fa->set.Empty();
    hud_.Sliders(v);
}

} // namespace deneb
