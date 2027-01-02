// The window without its title bar (View > Title bar; title-bar=off in Deneb.ini). It stays an ordinary window for Windows, with
// its borders, shadow, snapping and window menu: only the title bar's room goes to the picture (WM_NCCALCSIZE). The picture's
// top still moves the window and sizes it, and shows the title and the three buttons while the pointer is there.
#include "app.h"

#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>

namespace deneb {

namespace {

constexpr float kStripHigh = 32, kButtonWide = 46;  // as Windows 11 has them, px at 100%
constexpr float kSizeEdge = 6;                      // the window's top edge, to size it by

// The resize border round a window, which a maximized one has off the screen.
int BorderOf(HWND h)
{
    const UINT dpi = GetDpiForWindow(h);
    return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

bool Inside(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

}  // namespace

bool App::BarHidden() const
{
    return !settings_.titleBar && (GetWindowLongW(hwnd_, GWL_STYLE) & WS_CAPTION) == WS_CAPTION;
}

float App::TopRoom() const { return BarHidden() ? std::round(kStripHigh * DpiScale()) : 0.0f; }

void App::AddFrame(RECT& r) const
{
    const LONG top = r.top;
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_ACCEPTFILES, GetDpiForWindow(hwnd_));
    if (!settings_.titleBar) r.top = top;
}

void App::TakeTitleBarRoom(const RECT& window, RECT& client) const
{
    if (!BarHidden() || IsIconic(hwnd_)) return;
    const bool zoomed = IsZoomed(hwnd_) != 0;
    client.top = std::min<LONG>(window.top + (zoomed ? BorderOf(hwnd_) : 0), client.bottom);
    if (!zoomed) return;
    // Maximized over a taskbar that hides itself: a line of the screen's edge is left free, or it would not come up any more.
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromRect(&window, MONITOR_DEFAULTTONEAREST), &mi)) return;
    const auto hides = [&](UINT edge) {
        APPBARDATA bar{sizeof(bar)};
        bar.uEdge = edge;
        bar.rc = mi.rcMonitor;
        return SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar) != 0;
    };
    if (client.bottom >= mi.rcMonitor.bottom && hides(ABE_BOTTOM)) client.bottom -= 1;
    else if (client.top <= mi.rcMonitor.top && hides(ABE_TOP)) client.top += 1;
    else if (client.left <= mi.rcMonitor.left && hides(ABE_LEFT)) client.left += 1;
    else if (client.right >= mi.rcMonitor.right && hides(ABE_RIGHT)) client.right -= 1;
}

// The picture stays where it is on screen: the title bar goes from above it, or comes there (the window moves down for it at the
// screen's top). Maximized, the picture takes its room.
void App::ApplyTitleBar()
{
    captionHot_ = captionDown_ = -1;
    if (fullscreen_) return;  // (as it leaves full screen)
    UINT how = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED;
    RECT r{};
    if (IsZoomed(hwnd_) || IsIconic(hwnd_)) {
        how |= SWP_NOMOVE | SWP_NOSIZE;
    } else {
        GetClientRect(hwnd_, &r);
        MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&r), 2);
        AddFrame(r);
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi) && r.top < mi.rcWork.top)
            OffsetRect(&r, 0, mi.rcWork.top - r.top);
    }
    SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, how);
    Invalidate();
}

void App::SetTitleBar(bool on)
{
    if (on == settings_.titleBar) return;
    settings_.titleBar = on;
    Remember(L"title-bar");
    ApplyTitleBar();
    Log("title bar %s", on ? "shown" : "hidden");
    if (on) {
        Toast(L"Title bar shown", 900);
        return;
    }
    const std::wstring text = keymap_.MenuText(kTitleBarCommand);
    const size_t tab = text.find(L'\t');
    Toast(L"Title bar hidden: drag the picture's top to move the window" +
              (tab == std::wstring::npos ? std::wstring() : L"  \u00B7  " + text.substr(tab + 1) + L" brings it back"), 3500);
}

App::TitleStripLayout App::LayOutTitleStrip() const
{
    TitleStripLayout l;
    const float s = DpiScale(), w = float(clientW_), high = TopRoom(), wide = std::round(kButtonWide * s);
    l.bar = D2D1::RectF(0, 0, w, high);
    for (int i = 0; i < 3; ++i) l.buttons[i] = D2D1::RectF(w - float(3 - i) * wide, 0, w - float(2 - i) * wide, high);
    return l;
}

// The places of the picture's top that stay the picture's: what Deneb has there takes the mouse.
bool App::TitleTaken(int x, int y) const
{
    return ToolIconAt(x, y) >= 0 || InToolPanel(x, y) || InSliderRoom(SliderKind::Files, x, y, 0) || InSliderRoom(SliderKind::Frames, x, y, 0) ||
           ColorBarHit(x, y) >= 0 || InfoAtPointer(x, y) || StarAt(x, y) > 0 || InfoLinkAt(x, y) >= 0 || NavigatorAt(x, y) ||
           (measure_ == Tool::Tag && TagAt(x, y) >= 0);
}

LRESULT App::TitleHit(int x, int y) const
{
    if (x < 0 || y < 0 || x >= clientW_ || y >= int(TopRoom())) return HTCLIENT;
    const int edge = int(std::round(kSizeEdge * DpiScale()));
    if (!IsZoomed(hwnd_) && y < edge) return x < 2 * edge ? HTTOPLEFT : x >= clientW_ - 2 * edge ? HTTOPRIGHT : HTTOP;
    if (TitleTaken(x, y)) return HTCLIENT;
    if (hud_.Ready()) {  // (drawn by it alone)
        const TitleStripLayout l = LayOutTitleStrip();
        for (int i = 0; i < 3; ++i)
            if (Inside(l.buttons[i], float(x), float(y))) return i == 0 ? HTMINBUTTON : i == 1 ? HTMAXBUTTON : HTCLOSE;
    }
    return HTCAPTION;
}

namespace {
// The strip's part a hit of WM_NCHITTEST is: a button 0..2, the rest of it 3, -1 not of it.
int StripPart(WPARAM hit)
{
    switch (hit) {
    case HTMINBUTTON: return 0;
    case HTMAXBUTTON: return 1;
    case HTCLOSE: return 2;
    case HTCAPTION: case HTTOP: case HTTOPLEFT: case HTTOPRIGHT: return 3;
    default: return -1;
    }
}
}  // namespace

bool App::OnTitleMouse(UINT msg, WPARAM hit, LPARAM lp)
{
    if (msg == WM_NCMOUSELEAVE) {
        if (captionHot_ >= 0) InvalidateOverlay();
        captionHot_ = captionDown_ = -1;
        SliderLeft();
        return false;
    }
    if (shot_.noActivate && msg == WM_NCMOUSEMOVE) {  // (the checks: where the messages put it, see PointerNow)
        mouse_ = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        const bool top = OnCaptionEdge(mouse_);
        ScreenToClient(hwnd_, &mouse_);
        if (top) mouse_.y = 0;
    }
    if (!BarHidden()) {  // maximized, its very top is the picture's top edge as far as the pointer goes
        if (msg != WM_NCMOUSEMOVE) return false;
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (!OnCaptionEdge(p)) {
            SliderLeft();
            return false;
        }
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE | TME_NONCLIENT, hwnd_, 0};
        if (!shot_.noActivate) TrackMouseEvent(&tme);
        ScreenToClient(hwnd_, &p);
        SliderHover(p.x, 0);
        return false;
    }
    const int part = StripPart(hit);
    switch (msg) {
    case WM_NCMOUSEMOVE: {
        if (captionDown_ >= 0 && GetKeyState(VK_LBUTTON) >= 0) captionDown_ = -1;  // (let go elsewhere)
        if (part != captionHot_) {
            captionHot_ = part;
            InvalidateOverlay();
        }
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE | TME_NONCLIENT, hwnd_, 0};
        if (!shot_.noActivate) TrackMouseEvent(&tme);
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_, &p);
        if (part == 3) SliderHover(p.x, p.y);  // (the edge under the pointer may have one)
        else SliderLeft();
        return false;
    }
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
        if (part < 0 || part > 2) return false;
        captionHot_ = captionDown_ = part;
        InvalidateOverlay();
        return true;
    case WM_NCLBUTTONUP: {
        if (part < 0 || part > 2) return false;
        const bool run = captionDown_ == part;
        captionDown_ = -1;
        InvalidateOverlay();
        if (run) PostMessageW(hwnd_, WM_SYSCOMMAND, part == 0 ? SC_MINIMIZE : part == 2 ? SC_CLOSE : IsZoomed(hwnd_) ? SC_RESTORE : SC_MAXIMIZE, lp);
        return true;
    }
    }
    return false;
}

// Dragged by the picture where a drag has nothing else to do: the whole of it is in the window.
bool App::MoveWindowByPicture(int x, int y)
{
    if (!windowDrag_ || (std::abs(x - dragStart_.x) <= GetSystemMetrics(SM_CXDRAG) && std::abs(y - dragStart_.y) <= GetSystemMetrics(SM_CYDRAG)))
        return false;
    windowDrag_ = panning_ = tagClick_ = false;
    ReleaseCapture();
    POINT at = dragStart_;
    ClientToScreen(hwnd_, &at);
    SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(at.x, at.y));  // Windows moves it until the button is let go
    return true;
}

void App::DrawTitleStrip()
{
    if (!shot_.out.empty() && shot_.mouse[0] >= 0) captionHot_ = StripPart(WPARAM(TitleHit(mouse_.x, mouse_.y)));  // (--mouse: as if it were there)
    if (captionHot_ < 0 || !BarHidden()) return;
    const TitleStripLayout l = LayOutTitleStrip();
    Hud::TitleStripView v;
    v.bar = l.bar;
    std::copy(l.buttons, l.buttons + 3, v.buttons);
    v.title = title_;
    v.maximized = IsZoomed(hwnd_) != 0;
    v.hot = captionHot_ < 3 ? captionHot_ : -1;
    v.down = captionDown_ >= 0;
    hud_.TitleStrip(v);
}

}  // namespace deneb
