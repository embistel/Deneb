// The row of pages: a multi-page file's pages, or an animation's frames, as thumbnails along the bottom of the
// window while . / , step through them (App::PageRowShow). The browse list's look (Hud::BrowseList), laid out
// across: the one on screen in the middle, larger, the others left and right of it in order.
#include "app.h"

#include "loader.h"

#include <algorithm>
#include <cmath>

namespace deneb {

namespace {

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
    if (!image_ || Decoding()) return 0;
    if (RowFrames()) {
        uint32_t count = player_.FrameCount();
        if (!count)
            if (const ImagePtr still = loader_.ImageOf(shown_)) count = still->frameCount;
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
    if (slider_.kind == SliderKind::Frames) EndSliderDrag();
    pageRow_.on = false;
    pageRow_.fling = false;
    pageRow_.want = -1;
    slider_.framesHeld = false;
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
    const Edge edge = settings_.frameSlider;
    const bool across = Across(edge);
    l.cellMid = std::round(std::clamp(std::min(w, h) * 0.17f, 72 * s, 150 * s));
    l.cell = std::round(l.cellMid * 0.62f);
    l.gap = std::round(12 * s);
    l.gapMid = std::round((across ? 20 : 34) * s);  // at the left or right the tag sits in it, over the middle one
    l.cellAlong = SpaceStrip(l.cell, across, l.gap, l.gapMid);
    // The thumbnails' axis 30 px in from the edge (the scroll bar between) and the middle one's half.
    l.axis = SliderAxis(edge, std::round(30 * s + l.cellMid * 0.5f));
    const EdgeAxis& a = l.axis;
    const D2D1_POINT_2F c = a.Point(a.mid, a.cross);
    l.cx = c.x;
    l.cy = c.y;
    l.count = int(RowCount());
    l.pos = pageRow_.view;
    const float stepMid = l.cellMid * 0.5f + l.gapMid + l.cellAlong * 0.5f, step = l.cell + l.gap;
    const int span = int(std::ceil(std::max(0.0f, (a.hi - a.lo) * 0.5f - stepMid) / step)) + 2;
    l.first = std::max(0, int(std::floor(l.pos)) - span);
    l.last = std::min(l.count - 1, int(std::ceil(l.pos)) + span);
    // The room: from the edge past the middle one (and its tag at the top or bottom).
    l.box = a.Rect(a.lo, a.hi, a.edgeAt, a.cross + a.in * (l.cellMid * 0.5f + std::round((across ? 30 : 10) * s)));
    return l;
}

D2D1_RECT_F App::PageRowCell(const PageRowLayout& l, int i, float* focus) const
{
    const double d = double(i) - l.pos, ad = std::fabs(d);
    const float stepMid = l.cellMid * 0.5f + l.gapMid + l.cellAlong * 0.5f, step = l.cell + l.gap;
    const float off = float(ad <= 1 ? ad * stepMid : stepMid + (ad - 1) * step) * (d < 0 ? -1.0f : 1.0f);
    const float f = float(std::max(0.0, 1 - ad));
    const float size = l.cell + (l.cellMid - l.cell) * f, len = l.cellAlong + (l.cellMid - l.cellAlong) * f;
    if (focus) *focus = f;
    const float along = l.axis.mid + off;
    return l.axis.Rect(along - len * 0.5f, along + len * 0.5f, l.axis.cross - size * 0.5f, l.axis.cross + size * 0.5f);
}

int App::PageRowAt(int x, int y) const
{
    if (!pageRow_.on || pageRow_.appear < 0.5f) return -1;
    const PageRowLayout l = LayOutPageRow();
    // The one nearest the middle first: its square reaches over its neighbours'.
    std::vector<std::pair<double, int>> order;
    for (int i = l.first; i <= l.last; ++i) order.emplace_back(std::fabs(double(i) - l.pos), i);
    std::sort(order.begin(), order.end());
    for (const auto& [dist, i] : order) {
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
    pageRow_.frameDt = dt;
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
        const int count = int(RowCount());
        double& p = pageRow_.view;
        double& v = pageRow_.vel;
        // The frame or page the slider asked for, until it is on screen (a frame comes from the player a moment later;
        // the strip waits there, not back at the one before).
        if (pageRow_.want >= 0 && (uint32_t(pageRow_.want) == RowCurrent() || now - pageRow_.wantAt > 2500)) pageRow_.want = -1;
        if (slider_.drag >= SliderDrag::Strip && slider_.kind == SliderKind::Frames) {
            // Held by the mouse (the strip, or the scroll bar's knob): where the pointer put it (SliderMove).
        } else if (pageRow_.fling && count >= 2) {
            // Let go moving: on, slowing down, as the browse list's (StepBrowse); each frame passed is asked for.
            p += v * dt;
            v *= std::exp(-dt / 330.0);
            const bool end = p <= 0 || p >= count - 1;
            p = std::clamp(p, 0.0, double(count - 1));
            const int at = int(std::lround(p));
            if (end || std::fabs(v) < 0.0025) {
                pageRow_.fling = false;
                v = 0;
                SliderGo(SliderKind::Frames, at, false);
            } else if (at != slider_.target) {
                SliderGo(SliderKind::Frames, at, true);
            }
            moving = true;
        } else {
            // To the one on screen on a critically damped spring, as the browse list goes (StepBrowse).
            const double goal = pageRow_.want >= 0 ? pageRow_.want : RowCurrent();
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
        }
        // An animation's thumbnails come with no message: looked for again ten times a second until those shown are
        // there (not every refresh: that drew the whole overlay for nothing, and took time from the decoder making them).
        if (RowFrames() && hwnd_ && now >= pageRow_.thumbPoll && !PageRowThumbsReady()) {
            pageRow_.thumbPoll = now + 100;
            SetTimer(hwnd_, kTimerPageThumbs, 100, nullptr);  // (OnSliderTimer: the overlay drawn again)
        }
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
    const EdgeAxis& ax = l.axis;
    const bool across = ax.Across();
    const float rise = -ax.in * (1 - appear) * 24 * s;  // coming in from the edge
    const float riseX = across ? 0.0f : rise, riseY = across ? rise : 0.0f;
    const float half = std::max(1.0f, (ax.hi - ax.lo) * 0.5f);
    const bool frames = RowFrames();
    std::vector<std::pair<double, int>> order;  // farthest from the middle first: the current one over its neighbours
    for (int i = l.first; i <= l.last; ++i) order.emplace_back(std::fabs(double(i) - l.pos), i);
    std::sort(order.begin(), order.end(), std::greater<>());
    Hud::BrowseView v;
    for (const auto& [dist, i] : order) {
        float focus = 0;
        D2D1_RECT_F cell = PageRowCell(l, i, &focus);
        // To the strip's ends, the last ones cut there (v.clip); those past them, their glow too, left out.
        if (std::fabs(ax.Along((cell.left + cell.right) * 0.5f, (cell.top + cell.bottom) * 0.5f) - ax.mid) > half + l.cellMid * 0.5f) continue;
        cell = D2D1::RectF(cell.left + riseX, cell.top + riseY, cell.right + riseX, cell.bottom + riseY);
        Hud::BrowseItem it;
        it.cell = cell;
        it.alpha = appear;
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
    const uint32_t current = pageRow_.want >= 0 ? uint32_t(pageRow_.want) : RowCurrent();
    const ImagePtr still = loader_.ImageOf(shown_);
    const bool counted = !frames || player_.FrameCount() || (still && still->frameCount);
    v.sort = frames ? L"Frame" : L"Page";
    v.place = std::to_wstring(current + 1) + (counted ? L" / " + std::to_wstring(l.count) : std::wstring());
    // Over the middle one (under it at the top edge). While the mouse holds or flings the strip it can stop between
    // two: the tag rides on the current one then (eased along, so letting go does not make it jump).
    const bool mouse = pageRow_.fling || (slider_.drag >= SliderDrag::Strip && slider_.kind == SliderKind::Frames);
    float wide = l.cellMid, high = l.cellMid, along = 0;
    if (mouse && int(current) < l.count) {
        const D2D1_RECT_F c = PageRowCell(l, int(current), nullptr);
        along = ax.Along((c.left + c.right) * 0.5f, (c.top + c.bottom) * 0.5f) - ax.mid;
        wide = c.right - c.left;
        high = c.bottom - c.top;
    }
    pageRow_.tagAlong += (along - pageRow_.tagAlong) * float(1 - std::exp(-pageRow_.frameDt / 35.0));
    if (std::fabs(along - pageRow_.tagAlong) < 0.5f) pageRow_.tagAlong = along;
    else InvalidateOverlay();
    float tagHalf = high / 3;  // a 3:2 box while its thumbnail is not made
    const std::shared_ptr<const Thumb> mid = frames ? player_.FrameThumb(current) : pageThumbs_.Get(PageSource(currentPath_, current));
    if (mid && mid->width && mid->height)
        tagHalf = float(mid->height) * std::min(wide / float(mid->width), high / float(mid->height)) * 0.5f;
    tagHalf += 3 * s;  // its white box
    v.edge = int(ax.edge);
    v.tagBelow = ax.edge == Edge::Top;
    v.clip = SliderClip(ax);
    const D2D1_POINT_2F at = ax.Point(ax.mid + pageRow_.tagAlong, ax.cross);
    v.tag = v.tagBelow ? D2D1::Point2F(std::round(at.x + riseX), std::round(at.y + tagHalf - 1 * s + riseY))
                       : D2D1::Point2F(std::round(at.x + riseX), std::round(at.y - tagHalf + 1 * s + riseY));
    v.tagAlpha = appear;
    hud_.BrowseList(v);
    DrawSliderBar(SliderKind::Frames, ax, l.count, l.pos, (ax.hi - ax.lo) / double(l.cell + l.gap), appear);
}

} // namespace deneb
