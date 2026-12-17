// The row of pages: a multi-page file's pages, or an animation's frames, as thumbnails along the bottom of the
// window while . / , step through them (App::PageRowShow). The browse list's look (Hud::BrowseList), laid out
// across: the one on screen in the middle, larger, the others left and right of it in order.
#include "app.h"

#include "loader.h"

#include <algorithm>
#include <cmath>

namespace deneb {

namespace {

float Smooth(float t)  // 0..1, gently at both ends
{
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

float EaseOut(float t)  // 0..1, quickly first
{
    t = std::clamp(t, 0.0f, 1.0f);
    return 1 - (1 - t) * (1 - t);
}

constexpr UINT kRowMs = 1500;  // the row goes this long after the last step

} // namespace

bool App::RowFrames() const
{
    return player_.Active() && !player_.Ended();
}

uint32_t App::RowCount() const
{
    if (!image_ || image_->IsPreview()) return 0;
    if (RowFrames()) {
        uint32_t count = player_.FrameCount();
        if (!count && shown_ && shown_->image) count = shown_->image->frameCount;
        return count ? count : animIndex_ + 1;  // not counted yet: the frames up to the one on screen
    }
    return MultiPage() ? pageCount_ : 0;
}

uint32_t App::RowCurrent() const
{
    return RowFrames() ? animIndex_ : page_;
}

uint32_t App::RowThumbPx() const
{
    return uint32_t(std::lround(144 * DpiScale()));
}

void App::PageRowShow()
{
    if (browse_.on || RowCount() < 2 || (RowFrames() && original_)) return;
    if (pageRow_.appear <= 0) {  // coming in: from the one on screen (the step glides it on)
        pageRow_.view = RowCurrent();
        pageRow_.vel = 0;
    }
    pageRow_.on = true;
    if (!pageThumbsStarted_) {
        // The pages near the one on screen only: a stack is never decoded whole for them (all of a file the loader reads
        // whole: SyncPageThumbs). Those the loader has are made from its pixels, those it is reading when it has them.
        pageThumbs_.SetReach(12, false);
        pageThumbs_.SetSource([this](const std::wstring& path, ImagePtr& img) { return loader_.ImageFor(path, img); });
        pageThumbs_.Start(hwnd_, kMsgPageThumbs);
        pageThumbsStarted_ = true;
    }
    if (shot_.out.empty()) SetTimer(hwnd_, kTimerPageRow, kRowMs, nullptr);
    InvalidateOverlay();
}

void App::PageRowHide()
{
    if (!pageRow_.on) return;
    pageRow_.on = false;
    if (hwnd_) KillTimer(hwnd_, kTimerPageRow);
    InvalidateOverlay();
}

void App::OnPageThumbs()
{
    pageThumbs_.Ack();
    if (pageRow_.appear > 0) InvalidateOverlay();
}

App::PageRowLayout App::LayOutPageRow() const
{
    PageRowLayout l;
    const float s = DpiScale(), w = float(clientW_), h = float(clientH_);
    const float bottom = h - (showStatus_ && !sizing_ ? hud_.StatusBarHeight() : 0.0f);
    l.cellMid = std::round(std::clamp(std::min(w, h) * 0.17f, 72 * s, 150 * s));
    l.cell = std::round(l.cellMid * 0.62f);
    l.gap = std::round(12 * s);
    l.gapMid = std::round(20 * s);
    l.cx = std::round(w * 0.5f);
    l.cy = std::round(bottom - 18 * s - l.cellMid * 0.5f);
    l.count = int(RowCount());
    l.pos = pageRow_.view;
    const float stepMid = l.cellMid * 0.5f + l.gapMid + l.cell * 0.5f, step = l.cell + l.gap;
    const int span = int(std::ceil(std::max(0.0f, l.cx - stepMid) / step)) + 2;
    l.first = std::max(0, int(std::floor(l.pos)) - span);
    l.last = std::min(l.count - 1, int(std::ceil(l.pos)) + span);
    return l;
}

D2D1_RECT_F App::PageRowCell(const PageRowLayout& l, int i, float* focus) const
{
    const double d = double(i) - l.pos, ad = std::fabs(d);
    const float stepMid = l.cellMid * 0.5f + l.gapMid + l.cell * 0.5f, step = l.cell + l.gap;
    const float off = float(ad <= 1 ? ad * stepMid : stepMid + (ad - 1) * step) * (d < 0 ? -1.0f : 1.0f);
    const float f = float(std::max(0.0, 1 - ad));
    const float size = l.cell + (l.cellMid - l.cell) * f;
    if (focus) *focus = f;
    const float x = l.cx + off;
    return D2D1::RectF(x - size * 0.5f, l.cy - size * 0.5f, x + size * 0.5f, l.cy + size * 0.5f);
}

int App::PageRowAt(int x, int y) const
{
    if (!pageRow_.on || pageRow_.appear < 0.5f) return -1;
    const PageRowLayout l = LayOutPageRow();
    for (int i = l.first; i <= l.last; ++i) {
        const D2D1_RECT_F c = PageRowCell(l, i, nullptr);
        if (float(x) >= c.left && float(x) < c.right && float(y) >= c.top && float(y) < c.bottom) return i;
    }
    return -1;
}

void App::PageRowGo(int i)
{
    if (i < 0 || uint32_t(i) == RowCurrent()) return;
    if (RowFrames()) {  // paused there, as a step leaves it
        if (!animPaused_) {
            animPaused_ = true;
            clock_.Cancel();
            animWaiting_ = false;
        }
        player_.Seek(uint32_t(i));
        animStep_ = true;
    } else {
        SetPagePlay(false);
        ShowPage(uint32_t(i));
    }
    PageRowShow();  // its time again
    Invalidate();
}

void App::SyncPageThumbs()
{
    if (pageRow_.appear <= 0) return;
    if (RowFrames()) {
        const uint32_t px = RowThumbPx(), focus = animIndex_;
        if (px != pageRow_.framePx || focus != pageRow_.frameFocus) {
            player_.WantThumbs(px, focus);
            pageRow_.framePx = px;
            pageRow_.frameFocus = focus;
        }
        return;
    }
    if (!pageThumbsStarted_ || !MultiPage()) return;
    const uint32_t px = RowThumbPx();
    if (px != pageThumbPx_ || pageThumbList_.size() != pageCount_ || pageThumbList_.empty() || pageThumbList_[0] != currentPath_) {
        pageThumbList_.clear();
        for (uint32_t p = 0; p < pageCount_; ++p) pageThumbList_.push_back(PageSource(currentPath_, p));
        pageThumbPx_ = px;
        pageThumbs_.SetList(pageThumbList_, px);
    }
    // A file the loader reads whole: the row has all its pages (from the loader's pixels).
    pageThumbs_.ChangeReach(readAheadAll_ ? int(pageCount_) : 12);
    const PageRowLayout l = LayOutPageRow();
    pageThumbs_.SetFocus(int(page_), l.first, l.last);
}

bool App::PageRowThumbsReady()
{
    const PageRowLayout l = LayOutPageRow();
    for (int i = l.first; i <= l.last; ++i) {
        const D2D1_RECT_F c = PageRowCell(l, i, nullptr);
        if (c.right < 0 || c.left > float(clientW_)) continue;
        if (RowFrames() ? !player_.FrameThumb(uint32_t(i)) : !pageThumbs_.Get(PageSource(currentPath_, uint32_t(i))) &&
                                                               !pageThumbs_.Failed(PageSource(currentPath_, uint32_t(i))))
            return false;
    }
    return true;
}

void App::StepPageRow()
{
    const double now = NowMs();
    const double gap = now - pageRow_.frameAt;
    pageRow_.frameAt = now;
    if (pageRow_.moving && gap > 2 && gap < 40) pageRow_.period += (gap - pageRow_.period) * 0.1;
    const double dt = pageRow_.moving ? std::clamp(gap, 0.0, 3 * pageRow_.period) : pageRow_.period;
    bool moving = false;
    if (pageRow_.on && RowCount() < 2) pageRow_.on = false;  // another file, or its pages not known now
    // Coming in (120 ms) or going out (160 ms).
    if (pageRow_.on && pageRow_.appear < 1) {
        pageRow_.appear = std::min(1.0f, pageRow_.appear + float(dt / 120.0));
        moving = true;
    } else if (!pageRow_.on && pageRow_.appear > 0) {
        pageRow_.appear = std::max(0.0f, pageRow_.appear - float(dt / 160.0));
        moving = true;
        if (pageRow_.appear <= 0) {  // gone: an animation's frames played get no thumbnails from now on (those made stay)
            player_.WantThumbs(0, 0);
            pageRow_.framePx = pageRow_.frameFocus = 0;
        }
    }
    if (pageRow_.appear > 0) {
        // To the one on screen on a critically damped spring, as the browse list goes (StepBrowse).
        const double goal = RowCurrent();
        double& p = pageRow_.view;
        double& v = pageRow_.vel;
        if (std::fabs(goal - p) > 8) p = goal - std::copysign(8.0, goal - p);
        constexpr double w = 0.042;
        const double d0 = p - goal, c = v + w * d0, e = std::exp(-w * dt);
        p = goal + (d0 + c * dt) * e;
        v = (v - w * c * dt) * e;
        if (std::fabs(goal - p) < 0.002 && std::fabs(v) < 0.0004) {
            p = goal;
            v = 0;
        } else {
            moving = true;
        }
        // An animation's thumbnails come with no message: looked for again each frame until those shown are there.
        if (RowFrames() && !PageRowThumbsReady()) moving = true;
    }
    pageRow_.moving = moving;
    if (moving) InvalidateOverlay();
}

void App::DrawPageRow()
{
    if (pageRow_.appear <= 0) return;
    const PageRowLayout l = LayOutPageRow();
    if (l.count < 2) return;
    const float s = DpiScale(), appear = EaseOut(pageRow_.appear);
    const float rise = (1 - appear) * 24 * s;  // coming up from below
    const bool frames = RowFrames();
    std::vector<std::pair<double, int>> order;  // farthest from the middle first: the current one over its neighbours
    for (int i = l.first; i <= l.last; ++i) order.emplace_back(std::fabs(double(i) - l.pos), i);
    std::sort(order.begin(), order.end(), std::greater<>());
    Hud::BrowseView v;
    for (const auto& [dist, i] : order) {
        float focus = 0;
        D2D1_RECT_F cell = PageRowCell(l, i, &focus);
        // Fading out towards the window's sides.
        const float off = std::fabs((cell.left + cell.right) * 0.5f - l.cx);
        const float edge = 1 - Smooth((off / std::max(1.0f, l.cx) - 0.72f) / 0.28f);
        if (edge <= 0.01f) continue;
        cell.top += rise;
        cell.bottom += rise;
        Hud::BrowseItem it;
        it.cell = cell;
        it.alpha = appear * edge;
        it.focus = focus;
        if (frames) {
            it.thumb = player_.FrameThumb(uint32_t(i));
        } else {
            const std::wstring source = PageSource(currentPath_, uint32_t(i));
            it.thumb = pageThumbs_.Get(source);
            it.failed = !it.thumb && pageThumbs_.Failed(source);
        }
        v.items.push_back(std::move(it));
    }
    // The tag over the middle picture: what they are, and the place among them.
    const uint32_t current = RowCurrent();
    const bool counted = !frames || player_.FrameCount() || (shown_ && shown_->image && shown_->image->frameCount);
    v.sort = frames ? L"Frame" : L"Page";
    v.place = std::to_wstring(current + 1) + (counted ? L" / " + std::to_wstring(l.count) : std::wstring());
    float half = l.cellMid / 3;  // a 3:2 box while its thumbnail is not made
    const std::shared_ptr<const Thumb> mid = frames ? player_.FrameThumb(current) : pageThumbs_.Get(PageSource(currentPath_, current));
    if (mid && mid->width && mid->height)
        half = float(mid->height) * std::min(l.cellMid / float(mid->width), l.cellMid / float(mid->height)) * 0.5f;
    half += 3 * s;  // its white box
    v.tag = D2D1::Point2F(l.cx, std::round(l.cy - half + 1 * s + rise));
    v.tagAlpha = appear;
    hud_.BrowseList(v);
}

} // namespace deneb
