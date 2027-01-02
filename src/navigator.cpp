// The navigator (View > Navigator; navigator, navigator-corner in Deneb.ini): zoomed in past the window, the whole image small
// in a corner with the part on screen outlined. A press there brings that part to the pointer, and a drag moves it.
#include "app.h"

#include <algorithm>
#include <cmath>

namespace deneb {

namespace {

bool Inside(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

D2D1_RECT_F Grown(const D2D1_RECT_F& r, float d) { return D2D1::RectF(r.left - d, r.top - d, r.right + d, r.bottom + d); }

bool Meet(const D2D1_RECT_F& a, const D2D1_RECT_F& b) { return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom; }

}  // namespace

bool App::BeyondWindow() const
{
    return image_ && (DisplayWidth() * view_.zoom > clientW_ + 0.5 || DisplayHeight() * view_.zoom > clientH_ + 0.5);
}

App::NavigatorLayout App::LayOutNavigator() const
{
    NavigatorLayout n;
    if (!settings_.navigator || !swapReady_ || !gpu_ || browse_.on || helpPage_ || !BeyondWindow()) return n;
    const float s = DpiScale(), m = std::round(12 * s), gap = std::round(10 * s);
    const float top = TopRoom() + m, bottom = float(clientH_) - StatusRoom() - m, w = float(clientW_);
    const double iw = DisplayWidth(), ih = DisplayHeight();
    // Its longer side 200 px at 100%, and no more than two fifths of the window either way.
    const double most = std::round(200 * s);
    n.zoom = std::min(std::min(most, double(w) * 0.4) / iw, std::min(most, double(bottom - top) * 0.4) / ih);
    if (std::max(iw, ih) * n.zoom < 40 * s) return n;
    n.zoom = iw >= ih ? std::max(1.0, std::round(iw * n.zoom)) / iw : std::max(1.0, std::round(ih * n.zoom)) / ih;  // (on whole pixels)
    const float mw = float(std::max(1.0, std::round(iw * n.zoom))), mh = float(std::max(1.0, std::round(ih * n.zoom)));
    if (navDrag_) {  // where it was as it was taken, whatever comes or goes beside it meanwhile
        n.map = navMap_;
        n.on = true;
    } else {
        // What it stays clear of.
        D2D1_RECT_F others[8];
        int count = 0;
        const auto add = [&](const D2D1_RECT_F& r) {
            if (r.right > r.left && r.bottom > r.top) others[count++] = r;
        };
        if (ToolBarShown() && !BarUnderSlider()) add(ToolBarRect());
        if (AdjustOpen()) add(ToolPanelRect());
        if (measure_ != Tool::None && ToolsShown()) add(IsProfile(measure_) ? ProfileBand(measure_ == Tool::ProfileV) : MeasurePanelRect());
        if (pageRow_.on) add(LayOutPageRow().box);
        if (D2D1_RECT_F bar; ColorBarRect(bar)) {  // with its ends' values, and its marks' beside it
            const float marks = view_.clipHiOn || view_.clipLoOn ? 90 * s : 8 * s;
            const bool across = bar.right - bar.left > bar.bottom - bar.top;
            add(across ? D2D1::RectF(bar.left - 96 * s, bar.top - marks, bar.right + 96 * s, bar.bottom + marks)
                       : D2D1::RectF(bar.left - marks, bar.top - 24 * s, bar.right + marks, bar.bottom + 24 * s));
        }
        add(infoRect_);
        // The corner chosen, else the one over or under it, else those at the other side: beside what is in the corner where it
        // is not much. None free: no navigator.
        const uint32_t chosen = uint32_t(settings_.navigatorCorner);
        for (const uint32_t c : {chosen, chosen ^ 2u, chosen ^ 1u, chosen ^ 3u}) {
            const bool right = (c & 1) != 0, low = (c & 2) != 0;
            D2D1_RECT_F r;
            r.left = right ? w - m - mw : m;
            r.top = low ? bottom - mh : top;
            r.right = r.left + mw;
            r.bottom = r.top + mh;
            const float at = r.left;
            bool blocked = true;
            for (int i = 0; i <= count && blocked; ++i) {
                blocked = false;
                for (int k = 0; k < count && !blocked; ++k) {
                    if (!Meet(Grown(r, gap), others[k])) continue;
                    blocked = true;
                    r.left = std::round(right ? others[k].left - gap - mw : others[k].right + gap);
                    r.right = r.left + mw;
                }
            }
            if (blocked || std::abs(r.left - at) > w * 0.25f || r.left < m || r.right > w - m) continue;
            n.map = r;
            n.on = true;
            break;
        }
    }
    if (!n.on) return n;
    // The part on screen, at least a few pixels of it to be seen (and taken) on a gigapixel image.
    const auto part = [&](double origin, double window, double size, float lo, float hi, float& a, float& b) {
        const double k = n.zoom / view_.zoom, least = std::round(7 * s);
        double from = std::clamp(-origin, 0.0, size) * k, to = std::clamp(window - origin, 0.0, size) * k;
        if (to - from < least) {
            const double mid = (from + to) * 0.5, most_ = double(hi - lo);
            from = std::clamp(mid - least * 0.5, 0.0, std::max(0.0, most_ - least));
            to = std::min(from + least, most_);
        }
        a = std::clamp(std::round(lo + float(from)), lo, hi);
        b = std::clamp(std::round(lo + float(to)), a, hi);
    };
    part(view_.originX, clientW_, iw * view_.zoom, n.map.left, n.map.right, n.seen.left, n.seen.right);
    part(view_.originY, clientH_, ih * view_.zoom, n.map.top, n.map.bottom, n.seen.top, n.seen.bottom);
    return n;
}

bool App::NavigatorAt(int x, int y) const
{
    const NavigatorLayout n = LayOutNavigator();
    return n.on && Inside(Grown(n.map, std::round(4 * DpiScale())), float(x), float(y));
}

bool App::NavigatorPress(int x, int y)
{
    const NavigatorLayout n = LayOutNavigator();
    if (!n.on || !Inside(Grown(n.map, std::round(4 * DpiScale())), float(x), float(y))) return false;
    EndZoomGlide();
    // On the outlined part: held where it is taken. Elsewhere: the part comes to the pointer.
    navGrabX_ = navGrabY_ = 0;
    if (Inside(Grown(n.seen, std::round(2 * DpiScale())), float(x), float(y))) {
        navGrabX_ = x - (n.map.left + (clientW_ * 0.5 - view_.originX) / view_.zoom * n.zoom);
        navGrabY_ = y - (n.map.top + (clientH_ * 0.5 - view_.originY) / view_.zoom * n.zoom);
    }
    navMap_ = n.map;
    navDrag_ = true;
    SetCapture(hwnd_);
    NavigatorMove(x, y);
    return true;
}

void App::NavigatorMove(int x, int y)
{
    const NavigatorLayout n = LayOutNavigator();
    if (!n.on) return;
    view_.originX = clientW_ * 0.5 - (x - navGrabX_ - n.map.left) / n.zoom * view_.zoom;
    view_.originY = clientH_ * 0.5 - (y - navGrabY_ - n.map.top) / n.zoom * view_.zoom;
    ClampView();
    Invalidate();
}

void App::NavigatorRelease()
{
    if (!navDrag_) return;
    navDrag_ = false;
    if (GetCapture() == hwnd_) ReleaseCapture();
    Invalidate();
}

void App::SetNavigator(bool on)
{
    if (!on) NavigatorRelease();
    settings_.navigator = on;
    Remember(L"navigator");
    Log("navigator %s", on ? "on" : "off");
    Toast(!on ? L"Navigator off" : image_ && !BeyondWindow() ? L"Navigator: there once the image is larger than the window" : L"Navigator on", on ? 1500 : 900);
    Invalidate();
}

}  // namespace deneb
