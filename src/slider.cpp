// The sliders at the window's edges: the file slider (the browse list, browse.cpp) and the frame slider (the row of
// pages or frames, pagerow.cpp), each along the edge Settings > Layout gives it. What they share is here: their axis on
// the edge, the pointer resting at an edge to bring one up (and leaving it to send it away), the strip of thumbnails
// dragged and flung, and the round scroll bar that floats between the thumbnails and the edge.
#include "app.h"

#include <algorithm>
#include <cmath>

namespace deneb {

namespace {

constexpr UINT kHoverMs = 180;   // the pointer rests at an edge this long: its slider comes up
constexpr UINT kInfoMs = 300;    // ... the info panel, over the picture, and any of them from outside the window, after this long
constexpr UINT kLookMs = 50;     // the pointer outside the window is looked at this often ...
constexpr UINT kLooksMs = 800;   // ... for this long, if it does not rest at an edge
constexpr UINT kStayMs = 200;    // a slider held by a pointer just outside the window: looked at again this often
constexpr UINT kLeaveMs = 450;   // ... and away from a slider it holds this long: the slider goes

bool Inside(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

D2D1_RECT_F Grown(const D2D1_RECT_F& r, float d) { return D2D1::RectF(r.left - d, r.top - d, r.right + d, r.bottom + d); }

} // namespace

// Where the pointer is now, in client px. Under --no-activate (the checks) it is where the messages put it: they bring the
// edges' parts up without taking the mouse from whoever works beside them.
POINT App::PointerNow() const
{
    if (shot_.noActivate) return mouse_;
    POINT p{};
    GetCursorPos(&p);
    const bool top = OnCaptionEdge(p);
    ScreenToClient(hwnd_, &p);
    if (top) p.y = 0;
    return p;
}

// Maximized, the title bar is between the picture and the screen's edge: a pointer pushed up ends on it. Its first rows count
// as the picture's top edge then, but for its buttons.
bool App::OnCaptionEdge(POINT screen) const
{
    if (!IsZoomed(hwnd_) || fullscreen_ || BarHidden()) return false;
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi) || screen.y >= mi.rcWork.top + LONG(std::round(10 * DpiScale())) ||
        screen.y < mi.rcWork.top)
        return false;
    const LRESULT hit = SendMessageW(hwnd_, WM_NCHITTEST, 0, MAKELPARAM(screen.x, screen.y));
    return hit == HTCAPTION || hit == HTTOP;
}

D2D1_RECT_F App::EdgeAxis::Rect(float a0, float a1, float o0, float o1) const
{
    const float al = std::min(a0, a1), ah = std::max(a0, a1), ol = std::min(o0, o1), oh = std::max(o0, o1);
    return Across() ? D2D1::RectF(al, ol, ah, oh) : D2D1::RectF(ol, al, oh, ah);
}

float App::SliderBottom() const
{
    return float(clientH_) - (sizing_ ? 0.0f : StatusRoom());
}

App::EdgeAxis App::SliderAxis(Edge e, float inset) const
{
    EdgeAxis a;
    a.edge = e;
    const float w = float(std::max(clientW_, 1)), bottom = std::max(1.0f, SliderBottom());
    a.in = e == Edge::Right || e == Edge::Bottom ? -1.0f : 1.0f;
    a.edgeAt = e == Edge::Right ? w : e == Edge::Bottom ? bottom : 0.0f;
    a.lo = 0;
    a.hi = a.Across() ? w : bottom;
    // The icon bar along an edge across this one: the slider stops short of it (not of one the pointer brings for a moment).
    if (ToolBarFixed() && Across(settings_.toolBarEdge) != a.Across()) {
        const D2D1_RECT_F bar = ToolBarRect();
        const float gap = std::round(4 * DpiScale());
        switch (settings_.toolBarEdge) {
        case Edge::Left: a.lo = std::max(a.lo, bar.right + gap); break;
        case Edge::Top: a.lo = std::max(a.lo, bar.bottom + gap); break;
        case Edge::Right: a.hi = std::min(a.hi, bar.left - gap); break;
        case Edge::Bottom: a.hi = std::min(a.hi, bar.top - gap); break;
        }
        if (a.hi - a.lo < 200 * DpiScale()) {  // (too small a window: over it after all)
            a.lo = 0;
            a.hi = a.Across() ? w : bottom;
        }
    }
    a.mid = std::round((a.lo + a.hi) * 0.5f);
    a.cross = std::round(a.edgeAt + a.in * inset);
    return a;
}

float App::SpaceStrip(float cell, bool across, float& gap, float& gapMid) const
{
    const float s = DpiScale(), was = gap;
    gap = std::round((cell + gap) * float(settings_.thumbSpacing) / 100.0f) - cell;
    // The gap round the middle one goes with it, down to the tag's room at the left or right (it sits in that gap).
    gapMid = std::max(gapMid + gap - was, std::round((across ? 8 : 28) * s));
    return std::min(cell, cell + gap - std::round(4 * s));  // (their white boxes, and a line of the image between)
}

D2D1_RECT_F App::SliderClip(const EdgeAxis& a) const
{
    return a.Rect(a.lo, a.hi, 0, a.Across() ? float(clientH_) : float(clientW_));
}

App::SliderBarRects App::SliderBar(const EdgeAxis& a, int count, double view, double shown) const
{
    SliderBarRects b;
    if (count < 2) return b;
    const float s = DpiScale(), margin = std::round(28 * s);
    b.lo = a.lo + margin;
    b.span = std::max(0.0f, a.hi - margin - b.lo);
    if (b.span < 60 * s) return b;
    // The track: 8 px thick, 7 px in from the edge; the knob as long as the share of the items the strip shows (at
    // least 36 px, at most half the track), at the strip's place.
    const float thick = std::round(8 * s), off = std::round(7 * s);
    const float o0 = a.edgeAt + a.in * off, o1 = a.edgeAt + a.in * (off + thick);
    b.track = a.Rect(b.lo, b.lo + b.span, o0, o1);
    b.knobLen = std::min(std::max(float(b.span * shown / double(count)), std::round(36 * s)), b.span * 0.5f);
    const double f = std::clamp(view / double(count - 1), 0.0, 1.0);
    const float k0 = b.lo + float(f) * (b.span - b.knobLen);
    b.knob = a.Rect(k0, k0 + b.knobLen, o0, o1);
    b.on = true;
    return b;
}

// A slider up along the icon bar's edge: the bar makes way for it.
bool App::BarUnderSlider() const
{
    return (browse_.on && settings_.fileSlider == settings_.toolBarEdge) || (pageRow_.on && settings_.frameSlider == settings_.toolBarEdge);
}

bool App::SliderUp(SliderKind k) const
{
    if (k == SliderKind::Files) return browse_.on && !files_.empty();
    if (k == SliderKind::Frames) return pageRow_.on && RowCount() >= 2;
    if (k == SliderKind::Tools) return settings_.toolBar == ToolBarMode::Pointer && ToolBarShown() && !BarUnderSlider();
    return k == SliderKind::Info && slider_.infoHeld;
}

bool& App::SliderHeld(SliderKind k)
{
    return k == SliderKind::Files ? slider_.filesHeld : k == SliderKind::Frames ? slider_.framesHeld : k == SliderKind::Tools ? slider_.toolsHeld : slider_.infoHeld;
}

Edge App::FreeEdge() const
{
    for (const Edge e : {Edge::Top, Edge::Bottom, Edge::Left, Edge::Right})
        if (e != settings_.toolBarEdge && e != settings_.fileSlider && e != settings_.frameSlider) return e;
    return Edge::Top;
}

int App::SliderCount(SliderKind k) const
{
    return k == SliderKind::Files ? int(files_.size()) : k == SliderKind::Frames ? int(RowCount()) : 0;
}

double App::SliderView(SliderKind k) const
{
    return k == SliderKind::Files ? browse_.view : k == SliderKind::Frames ? pageRow_.view : 0.0;
}

Edge App::EdgeOf(SliderKind k) const
{
    return k == SliderKind::Files ? settings_.fileSlider : k == SliderKind::Frames ? settings_.frameSlider : k == SliderKind::Tools ? settings_.toolBarEdge : FreeEdge();
}

float App::EdgeZone() const { return std::round(16 * DpiScale()); }

App::SliderKind App::SliderAtEdge(int x, int y) const
{
    if (!shot_.out.empty() || x < 0 || y < 0 || x >= clientW_ || y >= clientH_) return SliderKind::None;
    // Each part has an edge of its own. In a corner the nearer edge counts; right in it, the info panel's. Only the last few px
    // count where there is something else to point at: a colour bar, the navigator, the picture itself with the tags' panel open.
    const float least6 = std::max(3.0f, std::round(6 * DpiScale()));
    const float zone = measure_ == Tool::Tag || TitleTaken(x, y) ? least6 : EdgeZone();
    SliderKind nearest = SliderKind::None;
    float least = zone;
    const auto look = [&](SliderKind k) {
        const Edge e = EdgeOf(k);
        const float d = float(e == Edge::Left ? x : e == Edge::Right ? clientW_ - 1 - x : e == Edge::Top ? y : clientH_ - 1 - y);
        if (d >= least) return;
        nearest = k;
        least = d;
    };
    if (settings_.infoHover && !showInfo_ && image_ && !helpPage_) look(SliderKind::Info);
    if (settings_.sliderHover) {
        // A file with frames or pages: the frame slider, on its edge (as PageRowShow takes it); else the file slider.
        if (RowCount() >= 2 && !(RowFrames() && original_)) look(SliderKind::Frames);
        if (!files_.empty() && !currentPath_.empty()) look(SliderKind::Files);
    }
    if (settings_.toolBar == ToolBarMode::Pointer && ToolsShown() && !helpPage_) look(SliderKind::Tools);
    return nearest;
}

// A pointer pushed to an edge seldom stops on it: past it is another window, the taskbar or the next monitor. It is at the edge
// still a little way out. So it is on the far side of a taskbar that touches the window, where the screen stops it; what is up
// then (held) stays on its way back over the taskbar.
POINT App::NearEdge(POINT p, bool held) const
{
    constexpr POINT kNone{-1, -1};
    if (clientW_ < 1 || clientH_ < 1) return kNone;
    const POINT in{std::clamp<LONG>(p.x, 0, clientW_ - 1), std::clamp<LONG>(p.y, 0, clientH_ - 1)};
    const LONG dx = p.x - in.x, dy = p.y - in.y;
    if (!dx && !dy) return p;
    if (dy < 0 && !fullscreen_ && !BarHidden()) return kNone;  // (on the title bar)
    const LONG out = LONG(EdgeZone()) * (fullscreen_ ? 2 : 1);
    if (std::max(std::abs(dx), std::abs(dy)) <= out) return in;
    MONITORINFO mi{sizeof(mi)};
    if (fullscreen_ || (dx && dy) || !GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) return kNone;
    RECT c{0, 0, clientW_, clientH_};
    MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&c), 2);
    ClientToScreen(hwnd_, &p);
    const LONG most = LONG(std::round(100 * DpiScale()));
    const auto past = [&](LONG window, LONG work, LONG screen, LONG at) {  // (each larger the farther out)
        return screen > work && screen - work <= most && std::abs(work - window) <= out && at < screen + out && (held || at >= screen - 3);
    };
    const RECT &w = mi.rcWork, &m = mi.rcMonitor;
    return (dy > 0 ? past(c.bottom, w.bottom, m.bottom, p.y) : dy < 0 ? past(-c.top, -w.top, -m.top, -p.y)
            : dx > 0 ? past(c.right, w.right, m.right, p.x) : past(-c.left, -w.left, -m.left, -p.x)) ? in : kNone;
}

bool App::InSliderRoom(SliderKind k, int x, int y, float margin) const
{
    if (!SliderUp(k)) return false;
    if (k >= SliderKind::Tools && SliderAtEdge(x, y) == k) return true;  // (anywhere along its edge)
    D2D1_RECT_F box = Grown(k == SliderKind::Files ? LayOutBrowse().box : k == SliderKind::Frames ? LayOutPageRow().box
                            : k == SliderKind::Tools ? ToolBarRect() : infoPop_, margin);
    // Out to the window's edge, where the pointer brought it up (at the bottom over the status bar too).
    switch (EdgeOf(k)) {
    case Edge::Left: box.left = -1; break;
    case Edge::Right: box.right = float(clientW_) + 1; break;
    case Edge::Top: box.top = -1; break;
    case Edge::Bottom: box.bottom = float(clientH_) + 1; break;
    }
    return Inside(box, float(x), float(y));
}

void App::SliderHover(int x, int y)
{
    if (batch_) return;  // (the list goes with the job)
    if (slider_.looking) {  // back in the window
        slider_.looking = false;
        KillTimer(hwnd_, kTimerEdgeOutside);
    }
    // The pointer at an edge: its slider (or the icon bar, or the info panel) comes up once it has rested there a moment. Not
    // another one while the pointer is over the one it holds.
    SliderKind at = SliderAtEdge(x, y);
    if (at != slider_.spent) slider_.spent = SliderKind::None;
    else at = SliderKind::None;
    for (const SliderKind k : kParts)
        if (at != SliderKind::None && at != k && SliderHeld(k) && InSliderRoom(k, x, y, 0)) at = SliderKind::None;
    if (at != SliderKind::None && !SliderUp(at)) {
        if (slider_.waiting != at) {
            slider_.waiting = at;
            const bool front = GetForegroundWindow() == hwnd_ || shot_.noActivate;  // (behind another window it may be passing by)
            SetTimer(hwnd_, kTimerEdgeHover, at == SliderKind::Info || !front ? kInfoMs : kHoverMs, nullptr);
        }
    } else if (slider_.waiting != SliderKind::None) {
        slider_.waiting = SliderKind::None;
        KillTimer(hwnd_, kTimerEdgeHover);
    }
    // A slider up with the pointer over it is the pointer's (a key's too, from then on): it stays while the pointer
    // is there, and goes a moment after it leaves.
    const float margin = std::round(16 * DpiScale());
    bool away = false;
    for (const SliderKind k : kParts) {
        bool& held = SliderHeld(k);
        if (!SliderUp(k)) {
            held = false;
            continue;
        }
        if (InSliderRoom(k, x, y, margin)) held = true;
        else if (held) away = true;
    }
    if (away != slider_.leaving) {  // (started once: each move would start it again)
        slider_.leaving = away;
        if (away) SetTimer(hwnd_, kTimerEdgeLeave, kLeaveMs, nullptr);
        else KillTimer(hwnd_, kTimerEdgeLeave);
    }
    HoldFrames(OverFrames(x, y));
    // The scroll bar under the pointer: it widens.
    SliderKind hotBar = SliderKind::None;
    bool hotKnob = false;
    for (const SliderKind k : {SliderKind::Files, SliderKind::Frames}) {
        if (!SliderUp(k)) continue;
        const EdgeAxis a = k == SliderKind::Files ? LayOutBrowse().axis : LayOutPageRow().axis;
        const double shown = k == SliderKind::Files ? 2 * LayOutBrowse().half / double(LayOutBrowse().cell + LayOutBrowse().gap)
                                                    : (a.hi - a.lo) / double(LayOutPageRow().cell + LayOutPageRow().gap);
        const SliderBarRects b = SliderBar(a, SliderCount(k), SliderView(k), shown);
        if (b.on && Inside(Grown(b.track, std::round(6 * DpiScale())), float(x), float(y))) {
            hotBar = k;
            hotKnob = Inside(Grown(b.knob, std::round(6 * DpiScale())), float(x), float(y));
        }
    }
    if (hotBar != slider_.hotBar || hotKnob != slider_.hotKnob) {
        slider_.hotBar = hotBar;
        slider_.hotKnob = hotKnob;
        InvalidateOverlay();
    }
}

void App::SliderLeft()
{
    if (slider_.waiting != SliderKind::None) {
        slider_.waiting = SliderKind::None;
        KillTimer(hwnd_, kTimerEdgeHover);
    }
    if (slider_.hotBar != SliderKind::None) {
        slider_.hotBar = SliderKind::None;
        InvalidateOverlay();
    }
    HoldFrames(false);
    // Just past an edge, or on its way to the end of the screen? Looked at for a moment.
    const POINT p = NearEdge(PointerNow(), false);
    if (slider_.spent == SliderKind::None || p.x < 0 || SliderAtEdge(p.x, p.y) != slider_.spent) {
        slider_.spent = SliderKind::None;
        slider_.leftAt = NowMs();
        if (!slider_.looking) {
            slider_.looking = true;
            slider_.outside = SliderKind::None;
            SetTimer(hwnd_, kTimerEdgeOutside, kLookMs, nullptr);
        }
    }
    if ((slider_.filesHeld || slider_.framesHeld || slider_.toolsHeld || slider_.infoHeld) && slider_.drag == SliderDrag::None && !slider_.leaving) {
        slider_.leaving = true;
        SetTimer(hwnd_, kTimerEdgeLeave, kLeaveMs, nullptr);
    }
}

void App::OnSliderTimer(UINT_PTR id)
{
    KillTimer(hwnd_, id);
    if (id == kTimerPageThumbs) {  // the frame slider's thumbnails looked for again (StepPageRow)
        if (pageRow_.appear > 0) InvalidateOverlay();
        return;
    }
    if (batch_) return;
    const POINT p = PointerNow();
    const bool buttons = GetKeyState(VK_LBUTTON) < 0 || GetKeyState(VK_RBUTTON) < 0 || GetKeyState(VK_MBUTTON) < 0;
    const bool active = GetForegroundWindow() == hwnd_ || shot_.noActivate;
    // With another window in front (the settings, say) the edges go on working, where the pointer is on this one and not on
    // what covers it.
    bool inWindow = p.x >= 0 && p.y >= 0 && p.x < clientW_ && p.y < clientH_;
    if (inWindow && !active) {
        POINT screen = p;
        ClientToScreen(hwnd_, &screen);
        inWindow = WindowFromPoint(screen) == hwnd_;
    }
    const bool dragging = buttons || panning_ || navDrag_ || selecting_ || toolDrag_ || measureDrag_ || tagDrag_ >= 0 || barDrag_ >= 0;
    if (id == kTimerEdgeHover) {
        const SliderKind k = slider_.waiting;
        slider_.waiting = SliderKind::None;
        if (k != SliderKind::None && !dragging && inWindow && SliderAtEdge(p.x, p.y) == k) BringUp(k, p);
        return;
    }
    if (id == kTimerEdgeOutside) {
        const double now = NowMs();
        const POINT at = NearEdge(p, false);
        const SliderKind k = at.x < 0 ? SliderKind::None : SliderAtEdge(at.x, at.y);
        slider_.looking = false;
        if (inWindow || dragging || !active || (k == SliderKind::None && now - slider_.leftAt > kLooksMs)) return;
        if (k != slider_.outside) {
            slider_.outside = k;
            slider_.outsideAt = now;
        } else if (k != SliderKind::None && now - slider_.outsideAt >= kInfoMs) {
            if (!SliderUp(k)) BringUp(k, at);
            if (SliderHeld(k) && !slider_.leaving) {  // no message says when the pointer goes on from there
                slider_.leaving = true;
                SetTimer(hwnd_, kTimerEdgeLeave, kStayMs, nullptr);
            }
            return;
        }
        slider_.looking = true;
        SetTimer(hwnd_, kTimerEdgeOutside, kLookMs, nullptr);
        return;
    }
    // kTimerEdgeLeave: the sliders the pointer held and has left go (not while the mouse holds one: looked at again
    // a moment later, so one let go of outside them still goes).
    if (slider_.drag != SliderDrag::None) {
        SetTimer(hwnd_, kTimerEdgeLeave, kLeaveMs, nullptr);
        return;
    }
    slider_.leaving = false;
    const float margin = std::round(16 * DpiScale());
    const POINT at = inWindow || active ? NearEdge(p, true) : POINT{-1, -1};
    for (const SliderKind k : kParts) {
        if (!SliderHeld(k)) continue;
        const Edge e = EdgeOf(k);
        const bool past = e == Edge::Left ? p.x < 0 : e == Edge::Right ? p.x >= clientW_ : e == Edge::Top ? p.y < 0 : p.y >= clientH_;
        if (at.x < 0 || !(inWindow || past) || !InSliderRoom(k, at.x, at.y, margin)) {
            LetGo(k);
        } else if (!inWindow) {
            slider_.leaving = true;
            SetTimer(hwnd_, kTimerEdgeLeave, kStayMs, nullptr);
        }
    }
}

void App::BringUp(SliderKind k, POINT p)
{
    for (const SliderKind other : kParts)  // one of them at a time (one that a key brought stays)
        if (other != k && SliderHeld(other)) LetGo(other);
    if (k == SliderKind::Files) {
        BrowseOpen();
        slider_.filesHeld = browse_.on;
    } else if (k == SliderKind::Frames) {
        PageRowShow();
        slider_.framesHeld = pageRow_.on;
    } else {
        SliderHeld(k) = true;
        infoPop_ = {};
        infoAlong_ = float(Across(FreeEdge()) ? p.x : p.y);
        InvalidateOverlay();
    }
    static const char* const kNames[] = {"", "files", "frames", "tools", "info"};
    Log("slider: %s up at the pointer", kNames[int(k)]);
}

void App::LetGo(SliderKind k)
{
    SliderHeld(k) = false;
    if (k == SliderKind::Files) {
        browse_.fling = false;
        // (The file on screen stays, as Enter leaves it, and the images picked stay picked: it is the pointer's list
        // that goes, not the folder's selection.)
        if (browse_.on) BrowseClose(true);
    } else if (k == SliderKind::Frames) {
        pageRow_.fling = false;
        PageRowHide();
    } else {
        if (k == SliderKind::Tools && !ToolBarFixed()) toolHot_ = -1;
        InvalidateOverlay();
    }
}

void App::StepEdgeParts()
{
    const double now = NowMs();
    const float dt = float(std::clamp(now - edgePartsAt_, 4.0, edgePartsMove_ ? 40.0 : 8.0));
    edgePartsAt_ = now;
    edgePartsMove_ = false;
    const auto step = [&](float& a, bool up, bool atOnce) {
        const float goal = up ? 1.0f : 0.0f;
        a = atOnce ? goal : up ? std::min(1.0f, a + dt / 120) : std::max(0.0f, a - dt / 160);
        if (a != goal) edgePartsMove_ = true;
    };
    const bool still = !shot_.out.empty();
    step(barAppear_, ToolBarShown(), still || settings_.toolBar != ToolBarMode::Pointer || (ToolBarFixed() && !slider_.toolsHeld));
    step(infoAppear_, slider_.infoHeld, still || !image_);
    if (edgePartsMove_) InvalidateOverlay();
}

bool App::InfoAtPointer(int x, int y) const
{
    return slider_.infoHeld && Inside(infoPop_, float(x), float(y));
}

// The info panel by the edge the icon bar and the sliders leave free, near where the pointer came to it.
void App::DrawInfoAtPointer()
{
    if (infoAppear_ <= 0 || !image_ || showInfo_) {
        infoPop_ = {};
        return;
    }
    RequestExif();
    RequestLight();
    const float s = DpiScale(), appear = 1 - (1 - infoAppear_) * (1 - infoAppear_);
    const EdgeAxis a = SliderAxis(FreeEdge(), std::round(8 * s) + (FreeEdge() == Edge::Top ? TopRoom() : 0.0f));
    std::vector<std::wstring> links;
    Hud::PanelPlace at;
    at.edge = int(a.edge);
    at.along = infoAlong_;
    at.lo = a.lo + std::round(8 * s);
    at.hi = a.hi - std::round(8 * s);
    at.from = a.cross - a.in * std::round((1 - appear) * 14 * s);
    const std::wstring info = InfoText(&links, std::min(hud_.PanelColumns(), 100));
    hud_.SetDim(appear);
    infoPop_ = hud_.Panel(info, 0, true, &at, InfoGraph());
    hud_.SetDim(1.0f);
    infoStars_ = hud_.Stars();
    infoLinks_.clear();
    for (size_t i = 0; i < links.size() && i < hud_.Links().size(); ++i) infoLinks_.push_back({hud_.Links()[i], std::move(links[i])});
}

// Over the row's thumbnails, clear of the scroll bar and the window's edge.
bool App::OverFrames(int x, int y) const
{
    if (!slider_.framesHeld || !SliderUp(SliderKind::Frames) || !RowFrames()) return false;
    const PageRowLayout l = LayOutPageRow();
    return std::fabs(l.axis.Over(float(x), float(y)) - l.axis.cross) <= l.cellMid * 0.5f + 4 * DpiScale();
}

void App::HoldFrames(bool over)
{
    if (!over) animHoldOff_ = false;
    const bool hold = over && !animHoldOff_ && player_.Active() && !original_;
    if (hold == animHeld_) return;
    animHeld_ = hold;
    InvalidateOverlay();  // (the sign on the middle one)
    if (!player_.Active() || animPaused_) return;
    if (!hold) {
        PlayAnimation();
        return;
    }
    clock_.Cancel();
    animWaiting_ = false;
}

bool App::SliderPress(int x, int y, bool dbl, WPARAM keys)
{
    const float s = DpiScale();
    for (const SliderKind k : {SliderKind::Files, SliderKind::Frames}) {
        if (!SliderUp(k)) continue;
        const bool files = k == SliderKind::Files;
        const BrowseLayout bl = files ? LayOutBrowse() : BrowseLayout{};
        const PageRowLayout pl = files ? PageRowLayout{} : LayOutPageRow();
        const EdgeAxis& a = files ? bl.axis : pl.axis;
        const int count = SliderCount(k);
        const double view = SliderView(k);
        const double shown = files ? 2 * bl.half / double(bl.cell + bl.gap) : (a.hi - a.lo) / double(pl.cell + pl.gap);
        const SliderBarRects b = SliderBar(a, count, view, shown);
        const float along = a.Along(float(x), float(y));
        // The scroll bar: the knob held where it was taken (elsewhere on the track it comes to the pointer).
        if (b.on && Inside(Grown(b.track, std::round(6 * s)), float(x), float(y))) {
            const float k0 = a.Along(b.knob.left, b.knob.top);
            slider_.kind = k;
            slider_.drag = SliderDrag::Bar;
            slider_.grab = along >= k0 && along <= k0 + b.knobLen ? along - k0 : b.knobLen * 0.5f;
            slider_.target = -1;
            browse_.fling = pageRow_.fling = false;
            SetCapture(hwnd_);
            SliderMove(x, y);
            return true;
        }
        if (!Inside(files ? bl.box : pl.box, float(x), float(y))) continue;
        // The strip: held, it follows the pointer; let go where it was, the thumbnail there is shown.
        const int item = files ? BrowseRowAt(x, y) : PageRowAt(x, y);
        const bool picks = files && (keys & (MK_CONTROL | MK_SHIFT));  // (each click counts)
        // Two quick clicks on a file: opened (as Enter), the one under the first of them (the strip has moved on since). On a
        // frame: as one, but on the middle one, where each stops or plays it.
        if (dbl && !picks) {
            const int first = slider_.pressItem;
            if (files && first >= 0) {
                BrowseGo(first, false);
                BrowseClose(true);
            }
            if (files || !slider_.toggled) return true;
        }
        slider_.kind = k;
        slider_.drag = SliderDrag::Press;
        slider_.pressAlong = along;
        slider_.pressView = view;
        slider_.pressItem = dbl && !picks ? int(RowCurrent()) : item;
        slider_.pressAt = NowMs();
        slider_.toggled = false;
        slider_.pressKeys = keys & (MK_CONTROL | MK_SHIFT);
        slider_.nMoves = 0;
        slider_.target = -1;
        (files ? browse_.fling : pageRow_.fling) = false;
        SetCapture(hwnd_);
        return true;
    }
    return false;
}

void App::SliderMove(int x, int y)
{
    if (slider_.drag == SliderDrag::None) return;
    const SliderKind k = slider_.kind;
    if (!SliderUp(k)) {
        EndSliderDrag();
        return;
    }
    const bool files = k == SliderKind::Files;
    const BrowseLayout bl = files ? LayOutBrowse() : BrowseLayout{};
    const PageRowLayout pl = files ? PageRowLayout{} : LayOutPageRow();
    const EdgeAxis& a = files ? bl.axis : pl.axis;
    const int count = SliderCount(k);
    if (count < 1) return;
    const float along = a.Along(float(x), float(y)), s = DpiScale();
    if (slider_.drag == SliderDrag::Press) {
        // (A click moves the mouse a little: within its first quarter of a second a drag begins farther off.)
        if (std::fabs(along - slider_.pressAlong) < (NowMs() - slider_.pressAt < 250 ? 14 : 4) * s) return;
        slider_.drag = SliderDrag::Strip;
        slider_.pressAlong = along;  // (no jump as it starts)
        slider_.pressView = SliderView(k);
    }
    if (slider_.drag == SliderDrag::Strip) {
        // A thumbnail's step under the pointer: the strip goes as far as the pointer, a little past either end.
        const double step = files ? double(bl.cell + bl.gap) : double(pl.cell + pl.gap);
        const double v = std::clamp(slider_.pressView - double(along - slider_.pressAlong) / step, -0.45, double(count - 1) + 0.45);
        if (files) {
            browse_.pos = browse_.view = v;
            browse_.vel = 0;
        } else {
            pageRow_.view = v;
            pageRow_.vel = 0;
        }
        const double now = NowMs();
        if (slider_.nMoves == int(std::size(slider_.moves))) {
            std::copy(&slider_.moves[1][0], &slider_.moves[0][0] + 2 * std::size(slider_.moves), &slider_.moves[0][0]);
            --slider_.nMoves;
        }
        slider_.moves[slider_.nMoves][0] = now;
        slider_.moves[slider_.nMoves][1] = v;
        ++slider_.nMoves;
        SliderGo(k, int(std::lround(std::clamp(v, 0.0, double(count - 1)))), true);
    } else {  // the bar: the knob under the pointer, the strip with it, the item in the middle shown
        const double shown = files ? 2 * bl.half / double(bl.cell + bl.gap) : (a.hi - a.lo) / double(pl.cell + pl.gap);
        const SliderBarRects b = SliderBar(a, count, SliderView(k), shown);
        if (!b.on) return;
        const double f = std::clamp(double(along - slider_.grab - b.lo) / std::max(1.0, double(b.span - b.knobLen)), 0.0, 1.0);
        const double v = f * double(count - 1);
        if (files) {
            browse_.pos = browse_.view = v;
            browse_.vel = 0;
        } else {
            pageRow_.view = v;
            pageRow_.vel = 0;
        }
        SliderGo(k, int(std::lround(v)), true);
    }
    InvalidateOverlay();
}

void App::SliderRelease(int x, int y)
{
    (void)x;
    (void)y;
    const SliderKind k = slider_.kind;
    const SliderDrag d = slider_.drag;
    slider_.drag = SliderDrag::None;
    slider_.kind = SliderKind::None;
    if (GetCapture() == hwnd_) ReleaseCapture();
    if (d == SliderDrag::None || !SliderUp(k)) return;
    const bool files = k == SliderKind::Files;
    const int count = SliderCount(k);
    if (d == SliderDrag::Press && files && slider_.pressItem >= 0 && slider_.pressKeys) {
        if (slider_.pressKeys & MK_SHIFT) PickUpTo(slider_.pressItem);  // Shift+click: all up to it, Ctrl+click: it alone
        else PickToggle(slider_.pressItem);
        return;
    }
    if (d == SliderDrag::Press) {  // a click: the thumbnail under it shown
        if (!files && RowFrames() && slider_.pressItem == int(RowCurrent()) && pageRow_.want < 0) {  // the one on screen
            slider_.toggled = true;
            ToggleAnimPause();
        } else if (slider_.pressItem >= 0) {
            SliderGo(k, slider_.pressItem, false);
        }
        return;
    }
    if (d == SliderDrag::Strip) {
        // Let go moving: the strip runs on at the speed of the last 80 ms, slowing down (StepBrowse, StepPageRow).
        const double now = NowMs();
        double vel = 0;
        if (slider_.nMoves >= 2 && now - slider_.moves[slider_.nMoves - 1][0] < 60) {
            int i = slider_.nMoves - 1;
            while (i > 0 && now - slider_.moves[i - 1][0] <= 80) --i;
            const double dt = slider_.moves[slider_.nMoves - 1][0] - slider_.moves[i][0];
            if (dt > 5) vel = (slider_.moves[slider_.nMoves - 1][1] - slider_.moves[i][1]) / dt;
        }
        vel = std::clamp(vel, -0.12, 0.12);  // (120 items a second at most)
        if (std::fabs(vel) > 0.003) {
            if (files) {
                browse_.vel = vel;
                browse_.fling = true;
                browse_.frameAt = now;
            } else {
                pageRow_.vel = vel;
                pageRow_.fling = true;
                pageRow_.frameAt = now;
            }
            InvalidateOverlay();
            return;
        }
        SliderGo(k, int(std::lround(std::clamp(SliderView(k), 0.0, double(count - 1)))), false);
        return;
    }
    // The bar let go: what it stopped at, decoded.
    if (slider_.target >= 0) SliderGo(k, slider_.target, false);
}

void App::EndSliderDrag()
{
    if (slider_.drag == SliderDrag::None) return;
    const SliderKind k = slider_.kind;
    const SliderDrag d = slider_.drag;
    slider_.drag = SliderDrag::None;
    slider_.kind = SliderKind::None;
    if (GetCapture() == hwnd_) ReleaseCapture();
    // Where the strip stopped, shown as a key let go leaves it.
    if (d != SliderDrag::Press && SliderUp(k)) {
        const int count = SliderCount(k);
        const int at = slider_.target >= 0 ? slider_.target : int(std::lround(std::clamp(SliderView(k), 0.0, double(count - 1))));
        SliderGo(k, at, false);
    }
}

void App::SliderGo(SliderKind k, int item, bool held)
{
    const int count = SliderCount(k);
    if (count < 1) return;
    item = std::clamp(item, 0, k == SliderKind::Frames && !RowKnown() ? count : count - 1);  // (the next frame, past those counted so far)
    const bool again = item == slider_.target;
    slider_.target = item;
    slider_.askedAt = NowMs();
    if (k == SliderKind::Files) {
        if (held && again && item == index_) return;
        const WPARAM key = keyNow_;
        keyNow_ = 0;  // the mouse's (no key to let go before it is opened)
        BrowseGo(item, held);
        keyNow_ = key;
        if (!held) slider_.target = -1;
        return;
    }
    // A frame or a page: asked for once (the player or the loader takes the newest); the strip waits at it until it
    // is on screen.
    pageRow_.want = item;
    pageRow_.wantAt = slider_.askedAt;
    if (!again || !held) PageRowGo(item);
    if (!held) slider_.target = -1;
}

void App::DrawSliderBar(SliderKind k, const EdgeAxis& a, int count, double view, double shown, float alpha)
{
    const SliderBarRects b = SliderBar(a, count, view, shown);
    if (!b.on || alpha <= 0.01f) return;
    const bool held = slider_.drag == SliderDrag::Bar && slider_.kind == k;
    const bool hot = held || slider_.hotBar == k;
    // Thin until the pointer comes to it, then as wide as the track (the knob a little wider still while held).
    const float s = DpiScale(), full = a.Over(b.track.right, b.track.bottom) - a.Over(b.track.left, b.track.top);
    const float thick = hot ? full : std::round(5 * s), knobThick = held ? full + std::round(2 * s) : thick;
    const float mid = (a.Over(b.track.left, b.track.top) + a.Over(b.track.right, b.track.bottom)) * 0.5f;
    const float t0 = a.Along(b.track.left, b.track.top), t1 = a.Along(b.track.right, b.track.bottom);
    const float k0 = a.Along(b.knob.left, b.knob.top), k1 = a.Along(b.knob.right, b.knob.bottom);
    Hud::SliderBarView v;
    v.track = a.Rect(t0, t1, mid - thick * 0.5f, mid + thick * 0.5f);
    v.knob = a.Rect(k0, k1, mid - knobThick * 0.5f, mid + knobThick * 0.5f);
    v.alpha = alpha;
    v.hot = hot;
    v.held = held;
    if (held && count > 0) {  // the place it stands for, beside the knob on the window's side
        const int at = slider_.target >= 0 ? slider_.target : int(std::lround(std::clamp(view, 0.0, double(count - 1))));
        v.label = std::to_wstring(at + 1) + L" / " + std::to_wstring(count);
        const float o = mid + a.in * (full * 0.5f + std::round(10 * s));
        v.labelAt = a.Point((k0 + k1) * 0.5f, o);
        v.labelSide = int(a.edge);
    }
    hud_.SliderBar(v);
}

} // namespace deneb
