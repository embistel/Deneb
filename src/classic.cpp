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

// Brightness and contrast, the tone levels (the exposure, the three handles across, then their heights), and the colour's.
// The exposure and the temperature with its tint are no values of their own: the first is the black and the white point
// scaled together, the others are R, G and B together (adjust.h, WhiteBalance). Each moves the sliders it is made of, and
// those move it.
enum Row : int { kBrightness, kContrast, kExposure, kBlack, kGamma, kWhite, kShadows, kMidtones, kHighlights,
                 kTemperature, kTint, kRed, kGreen, kBlue, kHue, kSaturation };

constexpr float kRowH = 31, kGroupGap = 12;  // px (at 100%): a row, and between two groups and under the last
constexpr double kGammaEnd = 3.5;      // the gamma at the slider's right end; 1 / it at the left (the middle: 1)
constexpr double kEvEnd = 4.0;         // EV at the exposure's ends (half of it for an image in linear light: the white point's reach)
constexpr double kFine = 0.25;         // Shift held: the knob goes this much of the pointer's way
constexpr double kDetent = 2.5;        // px (at 100%) about 0 that are 0 while a knob is dragged (not with Shift)
constexpr double kReach = 8.0;         // px from a knob where a press takes it as it is
constexpr double kWheelStepMs = 800;   // notches on one slider this close together are one undo step

double End(int row) { return row == kHue ? 180.0 : 100.0; }  // the value at the right end, less it at the left
bool IsBalance(int row) { return row >= kRed && row <= kBlue; }
bool GroupStart(int row) { return row == kBlack || row == kShadows || row == kRed || row == kHue; }  // a gap before it

// What the image has to do with the rows: inks for light, its values in linear light, its headroom (1/10000 of white),
// what its temperatures read as.
struct Of {
    bool cmyk = false, linear = false;
    int top = kLevelsUnit;
    KelvinScale kelvins;
};

// The temperature's place: even steps of its mired as the eye sees them, closer together toward the blue sky's end, so
// that 2500 K is the left end, 6500 K the middle and 50000 K the right. Of a picture that says what light it was balanced
// for, that one is the middle and the ends are as strong, but that the numbers stop at 50000 K: from a light over 6500 K
// the right end is that (from one over 9000 K the knob stops short of it).
struct KelvinTrack {
    double step = 0, bend = 0;
    explicit KelvinTrack(const KelvinScale& k)
    {
        const double left = 246.0, right = k.asShot ? std::clamp(1e6 / k.asShot - 1e6 / kKelvinMax, 90.0, 134.0) : 134.0;  // mireds to the ends
        step = (left + right) / 200.0;
        bend = (left - right) / 20000.0;
    }
};
int KelvinAt(double place, const Of& of)
{
    const KelvinTrack t(of.kelvins);
    const double p = std::clamp(place, -100.0, 100.0);
    return of.kelvins.Shown(MiredOf(kNeutralKelvin) - t.step * p + t.bend * p * p);
}
double PlaceOfKelvin(int kelvin, const Of& of)
{
    const KelvinTrack t(of.kelvins);
    const double in = t.step * t.step - 4.0 * t.bend * (MiredOf(kNeutralKelvin) - of.kelvins.Mired(kelvin));
    return std::clamp((t.step - std::sqrt(std::max(in, 0.0))) / (2.0 * t.bend), -100.0, 100.0);
}
int KelvinOf(const Adjust& a, const Of& of) { return of.kelvins.Shown(WhiteBalanceOf(a, of.linear).mired); }
int TintOf(const Adjust& a, const Of& of) { return int(std::lround(WhiteBalanceOf(a, of.linear).tint)); }

// Each keeps the other as it is shown, so that steps there and back come out where they began.
void PutKelvin(Adjust& a, int kelvin, const Of& of) { SetWhiteBalance(a, {of.kelvins.Mired(kelvin), double(TintOf(a, of))}, of.linear); }
void PutTint(Adjust& a, int tint, const Of& of)
{
    double mired = WhiteBalanceOf(a, of.linear).mired;
    if (mired >= of.kelvins.Mired(of.kelvins.Max()) && mired <= of.kelvins.Mired(of.kelvins.Min())) mired = of.kelvins.Mired(of.kelvins.Shown(mired));
    SetWhiteBalance(a, {mired, double(tint)}, of.linear);
}

// R, G or B as the row shows it. By hand they go to 100; where a temperature took one past that, it is moved from there.
void PutBalance(Adjust& a, int row, double shown, const Of& of)
{
    const int v = int(std::lround(std::clamp(shown, -1000.0, 1000.0))) * (of.cmyk ? -1 : 1);
    (row == kRed ? a.red : row == kGreen ? a.green : a.blue) = std::clamp(v, kBalanceMin, kBalanceMax);
}
// n steps of 1 on from v, which end at 100 unless v is past it already.
int Further(int v, int n) { return std::clamp(v + n, v < -100 ? -1000 : -100, v > 100 ? 1000 : 100); }

double EvEnd(const Of& of) { return of.linear ? kEvEnd * 0.5 : kEvEnd; }
void PutEv(Adjust& a, double ev, const Of& of)
{
    Expose(a, Adjust(a), std::exp2(-std::clamp(ev, -EvEnd(of), EvEnd(of)) / (of.linear ? 1.0 : 2.2)), kLevelsMaxWhite);
}

// Black and white points go from 0 at the left to `top` (1/10000 of white: the image's headroom) at the right.
bool IsPoint(int row) { return row == kBlack || row == kWhite; }
double PlaceOfPoint(int v, int top) { return 200.0 * v / top - 100.0; }

// The place of a row's value, -End .. End: the value itself, but for the gamma (its logarithm). A CMYK picture's balance
// is written as the inks it gives (red up is cyan down), as the circle does.
double PlaceOf(const Adjust& a, int row, const Of& of)
{
    const double ink = of.cmyk ? -1.0 : 1.0;
    switch (row) {
    case kBrightness: return a.brightness;
    case kContrast: return a.contrast;
    case kExposure: return std::clamp(100.0 * LevelsEv(a.white, of.linear) / EvEnd(of), -100.0, 100.0);
    case kBlack: return PlaceOfPoint(a.black, of.top);
    case kWhite: return PlaceOfPoint(a.white, of.top);
    case kMidtones: return a.midContrast;
    case kGamma: return std::clamp(100.0 * std::log(LevelsGamma(a.mid)) / std::log(kGammaEnd), -100.0, 100.0);
    case kShadows: return a.shadow;
    case kHighlights: return a.highlight;
    case kTemperature: return PlaceOfKelvin(KelvinOf(a, of), of);
    case kTint: return TintOf(a, of);
    case kRed: return ink * a.red;
    case kGreen: return ink * a.green;
    case kBlue: return ink * a.blue;
    case kHue: return a.hue;
    default: return a.saturation;
    }
}

// Where the row's neutral value is: the middle, but for the points.
double ZeroOf(int row, int top) { return IsPoint(row) ? PlaceOfPoint(row == kWhite ? kLevelsUnit : 0, top) : 0.0; }

bool IsSet(const Adjust& a, int row, const Of& of)
{
    return row == kGamma ? a.mid != 500 : row == kBlack ? a.black != 0 : row == kWhite || row == kExposure ? a.white != kLevelsUnit
           : row == kTemperature ? KelvinOf(a, of) != of.kelvins.Neutral() : PlaceOf(a, row, of) != 0;
}

const wchar_t* LabelOf(int row, bool cmyk)
{
    static const wchar_t* const kLabels[] = {L"Brightness", L"Contrast", L"Exposure", L"Black", L"Gamma", L"White", L"Shadows", L"Midtones",
                                             L"Highlights", L"Temperature", L"Tint", L"Red", L"Green", L"Blue", L"Hue", L"Saturation"};
    static const wchar_t* const kInks[] = {L"Cyan", L"Magenta", L"Yellow"};
    return cmyk && row >= kRed && row <= kBlue ? kInks[row - kRed] : kLabels[row];
}

std::wstring ValueOf(const Adjust& a, int row, const Of& of)
{
    wchar_t t[32];
    if (row == kGamma || row == kExposure) {
        const double ev = LevelsEv(a.white, of.linear);
        if (row == kGamma) swprintf(t, std::size(t), L"%.2f", LevelsGamma(a.mid));
        else swprintf(t, std::size(t), L"%+.2f", std::fabs(ev) < 0.005 ? 0.0 : ev);
        return t;
    }
    if (row == kTemperature) return std::to_wstring(KelvinOf(a, of)) + L"K";
    if (IsPoint(row)) return PointText(row == kBlack ? a.black : a.white);
    return SignedText(int(std::lround(PlaceOf(a, row, of)))) + (row == kHue ? L"\u00B0" : L"");
}

} // namespace

void App::ClassicRange(int& first, int& last) const
{
    static_assert(kSaturation + 1 == kClassicRows);
    first = tool_ == Tool::Tone ? kBrightness : tool_ == Tool::Levels ? kExposure : kTemperature;
    last = tool_ == Tool::Tone ? kExposure : tool_ == Tool::Levels ? kTemperature : kClassicRows;
}

float App::ClassicHeight() const
{
    int first = 0, last = 0;
    ClassicRange(first, last);
    return std::round(kRowH * DpiScale()) * float(last - first) + std::round(kGroupGap * DpiScale()) * (tool_ == Tool::Tone ? 1.0f : 3.0f);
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
    l.valueLeft = l.valueRight - std::round(46 * s);
    l.trackRight = l.valueLeft - std::round(8 * s);
    l.trackLeft = std::min(l.labelLeft + std::round(86 * s), l.trackRight - std::round(40 * s));
    // Three groups, a gap between them: the exposure, the points across and the heights; the white balance, R G B and the
    // hue with the saturation. Brightness and contrast are one.
    l.rowH = std::max(1.0f, std::floor((float(area.bottom - area.top) - (tool_ == Tool::Tone ? 1 : 3) * gap) / float(l.last - l.first)));
    float y = float(area.top);
    for (int i = l.first; i < l.last; ++i) {
        if (GroupStart(i)) y += gap;
        l.rowTop[i] = y;
        y += l.rowH;
    }
    return l;
}

App::ClassicSpot App::ClassicAt(int x, int y) const
{
    ClassicSpot at;
    if (!ClassicPanel() || !InAdjustPanel(x, y)) return at;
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
    const Of of{image_ && image_->IsCmyk(), image_ && image_->color.IsLinear(), top, Kelvins()};
    switch (row) {  // (black and white keep apart, as the strip's handles do)
    case kBrightness: a.brightness = v; break;
    case kContrast:  // it turns about the image's median, as in the square (SetToolValue)
        a.contrast = v;
        if (!v) a.pivot = 0;
        else if (!a.pivot) a.pivot = ContrastPivot();
        break;
    case kExposure: PutEv(a, std::round(std::clamp(place, -100.0, 100.0) * EvEnd(of)) / 100.0, of); break;
    case kBlack: a.black = std::clamp(point, 0, std::max(0, a.white - kLevelsGap)); break;
    case kWhite: a.white = std::clamp(point, a.black + kLevelsGap, std::max(top, a.black + kLevelsGap)); break;
    case kMidtones: a.midContrast = v; break;
    case kGamma: a.mid = MidOfGamma(std::pow(kGammaEnd, std::clamp(place, -100.0, 100.0) / 100.0)); break;
    case kShadows: a.shadow = v; break;
    case kHighlights: a.highlight = v; break;
    case kTemperature: PutKelvin(a, KelvinAt(place, of), of); break;
    case kTint: PutTint(a, v, of); break;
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
    const double value = PlaceOf(adjustStart_, at.row, Of{image_->IsCmyk(), image_->color.IsLinear(), LevelsTop(), Kelvins()}) / End(at.row);
    const double knob = mid + std::clamp(value, -1.0, 1.0) * half;  // (at the end when the value lies past it)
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

// A notch over a slider: 1 (the exposure 0.1 EV, the gamma 0.05, the black and white points 0.005, the temperature the
// next of its steps), ten times that with Ctrl. Over the colour circle (J as a pad) it is the temperature's too.
bool App::ClassicWheel(int delta, bool ctrl, POINT p)
{
    ClassicSpot at = ClassicAt(p.x, p.y);
    if (at.row < 0 && ColorPartAt(p.x, p.y) != ColorPart::None) at.row = kTemperature;
    if (at.row < 0) return false;
    if (!ToolUsable(tool_, false)) return true;
    const Of of{image_->IsCmyk(), image_->color.IsLinear(), LevelsTop(), Kelvins()};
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
    else if (at.row == kExposure) PutEv(a, (std::round(LevelsEv(a.white, of.linear) * 10.0) + by) / 10.0, of);
    else if (at.row == kTemperature || at.row == kTint) {  // (close to 0 two steps can be the same R G B: then one more)
        const auto value = [&](const Adjust& v) { return at.row == kTint ? TintOf(v, of) : KelvinOf(v, of); };
        for (int more = 0; more < 3 && value(a) == value(adjustStart_); ++more) {
            const int n = int(by) + (by < 0 ? -more : more);
            a = adjustStart_;
            if (at.row == kTint) PutTint(a, Further(TintOf(a, of), n), of);
            else PutKelvin(a, of.kelvins.Step(KelvinOf(a, of), n), of);
        }
    }
    else if (at.row == kWhite) a.white = std::clamp(a.white + int(by * kLevelsUnit / 200), a.black + kLevelsGap, std::max({of.top, a.white, a.black + kLevelsGap}));
    else if (at.row == kBlack) ClassicSet(a, at.row, PlaceOfPoint(a.black + int(by * kLevelsUnit / 200), of.top));
    else if (IsBalance(at.row)) PutBalance(a, at.row, Further(int(PlaceOf(a, at.row, of)), int(by)), of);
    else ClassicSet(a, at.row, PlaceOf(a, at.row, of) + by);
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
    const Of of{image_->IsCmyk(), image_->color.IsLinear(), LevelsTop(), Kelvins()};
    const Adjust a = ShownAdjust();
    std::wstring text = ValueOf(a, row, of), caption = LabelOf(row, of.cmyk);
    if (!text.empty() && (text.back() == L'\u00B0' || text.back() == L'K')) text.pop_back();
    if (row == kTemperature) {
        caption += L" (" + std::to_wstring(of.kelvins.Min()) + L".." + std::to_wstring(of.kelvins.Max()) + L" K)";
    } else if (row == kExposure) {
        wchar_t range[48];
        swprintf(range, std::size(range), L" (%+g..%+g EV)", -EvEnd(of), EvEnd(of));
        caption += range;
    } else if (row == kGamma) {
        wchar_t range[48];
        swprintf(range, std::size(range), L" (%.2f..%.2f)", LevelsGamma(kMidMax), LevelsGamma(kMidMin));
        caption += range;
    } else if (IsPoint(row)) {
        wchar_t range[48];
        swprintf(range, std::size(range), L" (0..%g)", double(LevelsTop()) / kLevelsUnit);
        caption += range;
    } else if (IsBalance(row)) {
        caption += of.cmyk ? L" (-300..200)" : L" (-200..300)";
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
    if (row == kTemperature && (*end == L'K' || *end == L'k')) ++end;
    if (row == kExposure && _wcsnicmp(end, L"ev", 2) == 0) end += 2;
    if (end == from || *end || !std::isfinite(v) || ((row == kGamma || row == kTemperature) && v <= 0)) {
        Toast(L"A number, as " + ValueOf(a, row, of), 1800);
        return;
    }
    if (row != kGamma && row != kTemperature && !IsBalance(row)) {
        ClassicPut(row, IsPoint(row) ? 200.0 * v * kLevelsUnit / LevelsTop() - 100.0 : row == kExposure ? 100.0 * v / EvEnd(of) : v);
        return;
    }
    if (!BeginToolEdit()) return;
    Adjust n = adjustStart_;
    if (row == kTemperature) PutKelvin(n, int(std::lround(std::clamp(v, double(of.kelvins.Min()), double(of.kelvins.Max())))), of);  // (not only the slider's steps)
    else if (IsBalance(row)) PutBalance(n, row, v, of);
    else n.mid = MidOfGamma(v);  // (past the slider's ends too, as far as the levels take it)
    StoreTarget(n);
    ToolRelease(false);
}

void App::DrawClassic(float titleEnd)
{
    const ClassicLayout l = ClassicGeometry();
    const Adjust a = ShownAdjust();
    const Of of{image_->IsCmyk(), image_->color.IsLinear(), LevelsTop(), Kelvins()};
    const bool usable = ToolUsable(tool_, false);
    const AdjustSet was = MarkedOriginal();
    Hud::SlidersView v;
    v.labelLeft = l.labelLeft;
    v.trackLeft = l.trackLeft;
    v.trackRight = l.trackRight;
    v.valueLeft = l.valueLeft;
    v.valueRight = l.valueRight;
    v.rowH = l.rowH;
    if (tool_ == Tool::Color) {  // between the title and the Auto WB tab
        const float s = DpiScale();
        v.note = AsShotText(KelvinOf(a, of));
        v.noteBox = D2D1::RectF(titleEnd + std::round(8 * s), l.panel.top, PanelHasAuto() ? PanelAutoRect().left - std::round(10 * s) : l.valueRight,
                                l.panel.top + std::round(24 * s));
    }
    for (int i = l.first; i < l.last; ++i) {
        Hud::SliderRow r;
        r.label = LabelOf(i, of.cmyk);
        r.value = i == kTemperature && !asShotReady_ ? std::wstring() : ValueOf(a, i, of);  // (a few ms after the picture)
        r.y = l.rowTop[i] + l.rowH * 0.5f;
        r.at = float(PlaceOf(a, i, of) / End(i));
        r.zero = float(ZeroOf(i, of.top) / End(i));
        r.marked = !was.Empty() && ValueOf(was.base, i, of) != ValueOf(a, i, of);  // where the original has another
        r.was = float(PlaceOf(was.base, i, of) / End(i));
        // The balance's lines go from the colour a slider takes away (or its ink's light) to the one it adds.
        r.ink = i == kTemperature ? Hud::SliderInk::Temperature : i == kTint ? Hud::SliderInk::Magenta
                : IsBalance(i) ? (of.cmyk ? Hud::SliderInk::Cyan : Hud::SliderInk::Red) : i == kHue ? Hud::SliderInk::Hue
                : i == kSaturation ? Hud::SliderInk::Saturation : Hud::SliderInk::Plain;
        if (i > kRed && i <= kBlue) r.ink = Hud::SliderInk(int(r.ink) + i - kRed);  // (Green, Blue; Magenta, Yellow)
        r.set = IsSet(a, i, of);
        r.held = toolDrag_ && classicRow_ == i;
        r.hot = usable && (toolDrag_ ? r.held : classicHot_.row == i);
        r.valueHot = r.hot && !toolDrag_ && classicHot_.part == ClassicPart::Value;
        v.rows.push_back(std::move(r));
    }
    hud_.Sliders(v);
}

} // namespace deneb
