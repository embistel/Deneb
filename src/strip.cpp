// Continuous frames (View > Continuous frames; continuous-frames, continuous-next in Deneb.ini): the frames before and after
// the one on screen joined to it, as a line-scan camera took them: one long picture cut into files. The files of a folder, the
// pages of a file and the frames of a paused animation alike. Up to kFull on either side are drawn from their own pixels; those
// beyond from thumbnails, darker the farther they are.
//
// One of them is the frame on screen as ever (image_, view_, shown_: what a tool, the status panel and a save work on); the
// others are laid out from it, at its zoom, centred on it across the strip. Whichever comes under the window's middle as the
// view moves becomes it (StripFollow), and nothing on screen moves as it does (StripPlace, StripRebase).
#include "app.h"

#include "codec/comic.h"
#include "color.h"

#include <algorithm>
#include <cmath>

namespace deneb {

namespace {

constexpr int kFull = 2;             // frames either side drawn from their own pixels
constexpr int kMostDrawn = 160;      // frames drawn in all, however small they are
constexpr int kMostWalked = 20000;   // ... and gone over to reach the window, when the one on screen is far from it
constexpr float kDimStep = 0.11f, kDimMost = 0.62f;  // a thumbnail a frame farther out: darker by that, and at most
constexpr uint32_t kThumbPx = 512;   // a frame four times as wide as it is high fills the window's width while six of them show
constexpr UINT kAwaitMs = 60;        // what comes without a message (a neighbour's upload, an animation's frame): looked for again

// The first whole pixel a picture from v on covers (its centre at or past v), as Direct3D has it.
float Covered(double v) { return float(std::ceil(v - 0.5)); }

}  // namespace

bool App::StripAcross() const { return settings_.nextFrame == Edge::Left || settings_.nextFrame == Edge::Right; }

int App::StripSign() const { return settings_.nextFrame == Edge::Left || settings_.nextFrame == Edge::Top ? -1 : 1; }

App::StripKind App::StripNow() const
{
    if (!settings_.continuous || !image_ || !shown_ || original_ || !swapReady_ || pagePlaying_) return StripKind::None;
    if (image_->animated && !player_.Ended())  // (none to draw beside a frame that is gone again in a moment)
        return player_.Active() && animPaused_ && player_.FrameCount() > 1 ? StripKind::Frames : StripKind::None;
    if (StripPages() > 1 && !IsRawFileName(ShownFile())) return StripKind::Pages;  // (a camera RAW's second is its preview)
    return files_.size() > 1 && StripAt(StripKind::Files) >= 0 ? StripKind::Files : StripKind::None;
}

int App::StripPages() const
{
    if (ShownFile() == currentPath_) return int(pageCount_);
    const ImagePtr still = loader_.ImageOf(shown_);
    return still ? int(still->pageCount) : 0;  // (the next file is being read)
}

int App::StripCount(StripKind kind) const
{
    return kind == StripKind::Files ? int(files_.size()) : kind == StripKind::Pages ? StripPages() : kind == StripKind::Frames ? int(player_.FrameCount()) : 0;
}

int App::StripAt(StripKind kind) const
{
    if (kind == StripKind::Pages) return int(ShownPage());
    if (kind == StripKind::Frames) return int(animIndex_);
    // The file on screen, which index_ is not while another is being read.
    const std::wstring path = ShownFile();
    const auto is = [&](int i) { return i >= 0 && size_t(i) < files_.size() && files_[size_t(i)] == path; };
    if (is(index_)) return index_;
    if (is(stripFile_)) return stripFile_;
    if (stripFileOf_ != path || stripFileGen_ != filesGen_) {
        stripFileOf_ = path;
        stripFileGen_ = filesGen_;
        stripFile_ = -1;
        for (size_t i = 0; i < files_.size() && stripFile_ < 0; ++i)
            if (!_wcsicmp(files_[i].c_str(), path.c_str())) stripFile_ = int(i);
    }
    return stripFile_;
}

std::wstring App::StripSource(StripKind kind, int i) const
{
    return kind == StripKind::Files ? files_[size_t(i)] : PageSource(ShownFile(), uint32_t(i));
}

const std::wstring& App::StripName(StripKind kind, int i)
{
    static const std::wstring none;
    if (kind == StripKind::None) return none;
    if (stripNames_.size() > 4096) stripNames_.clear();
    std::wstring& name = stripNames_[kind == StripKind::Frames ? L"|" + std::to_wstring(i) : StripSource(kind, i)];
    if (!name.empty()) return name;
    if (kind == StripKind::Files) name = FileNameOf(files_[size_t(i)]);
    else if (kind == StripKind::Frames) name = L"Frame " + std::to_wstring(i + 1);
    else {
        if (const std::wstring file = ShownFile(); IsComicName(file)) name = FileNameOf(ComicPageName(file, uint32_t(i)));
        if (name.empty()) name = L"Page " + std::to_wstring(i + 1);
    }
    return name;
}

// The size frame i is shown at, in pixels of the one on screen (view_.zoom of the window's each), turned as it is shown.
// scale: those to a pixel of its own, 1 but in a comic book, whose pages are made as wide as the one on screen (as high, side
// by side): they are seldom all of one size.
void App::StripSize(StripKind kind, int i, double& w, double& h, double& scale) const
{
    const double cw = DisplayWidth(), ch = DisplayHeight();
    w = cw;
    h = ch;
    scale = 1;
    if (kind == StripKind::Frames || i == StripAt(kind)) return;
    const std::wstring source = StripSource(kind, i);
    const bool across = StripAcross(), turned = OrientationSwaps(OrientationOf(source));
    if (const auto it = stripSizes_.find(source); it != stripSizes_.end()) {
        w = it->second.first;
        h = it->second.second;
        if (turned) std::swap(w, h);
        if (kind == StripKind::Pages && IsComicName(ShownFile())) {
            scale = across ? ch / h : cw / w;
            w *= scale;
            h *= scale;
        }
        return;
    }
    // Not read yet: as wide as the one on screen, in the thumbnail's shape; as large as it is where that fits the thumbnail.
    const auto it = stripShapes_.find(source);
    if (it == stripShapes_.end()) return;
    double tw = it->second.first, th = it->second.second;
    if (turned) std::swap(tw, th);
    if (tw <= 0 || th <= 0) return;
    const double by = tw >= th ? tw / cw : th / ch;
    if (std::abs(cw * by - tw) <= 1 && std::abs(ch * by - th) <= 1) return;
    if (across) w = ch * tw / th;
    else h = cw * th / tw;
}

void App::StripRemember(const std::wstring& source, const Image& img)
{
    if (stripSizes_.size() > 200000) stripSizes_.clear();
    stripSizes_[source] = {img.FullWidth(), img.FullHeight()};
}

// Frame i's place from the one on screen's: along the strip only (at, size), in client px. i is next to `from`, or is it.
std::vector<App::StripFrame> App::StripLayout(StripKind kind) const
{
    std::vector<StripFrame> out;
    if (kind == StripKind::None) return out;
    const bool across = StripAcross();
    const int cur = StripAt(kind), count = StripCount(kind), sign = StripSign();
    const double window = across ? clientW_ : clientH_;
    const double start = across ? view_.originX : view_.originY, length = (across ? DisplayWidth() : DisplayHeight()) * view_.zoom;
    const double middle = across ? view_.originY + DisplayHeight() * view_.zoom * 0.5 : view_.originX + DisplayWidth() * view_.zoom * 0.5;
    const auto put = [&](int i, double at, double w, double h, double scale, int side) {
        StripFrame f;
        f.index = i;
        f.w = w * view_.zoom;
        f.h = h * view_.zoom;
        f.zoom = view_.zoom * scale;
        double cross = middle - (across ? f.h : f.w) * 0.5;
        f.at = at;
        if (side && view_.zoom >= 1) {  // on whole pixels, as ClampView has the one on screen; never a line between two left open
            at = side > 0 ? std::ceil(at - 0.5) : std::floor(at + 0.5);
            cross = std::round(cross);
        }
        f.x = across ? at : cross;
        f.y = across ? cross : at;
        f.side = side;
        out.push_back(f);
    };
    if (start < window && start + length > 0) put(cur, start, DisplayWidth(), DisplayHeight(), 1, 0);
    for (const int side : {1, -1}) {  // towards the window's far end, then its near one
        double edge = side > 0 ? start + length : start;
        for (int k = 1; k < kMostWalked && int(out.size()) < kMostDrawn; ++k) {
            const int i = cur + k * side * sign;
            if (i < 0 || i >= count) break;
            double w, h, scale;
            StripSize(kind, i, w, h, scale);
            const double size = (across ? w : h) * view_.zoom, at = side > 0 ? edge : edge - size;
            edge = side > 0 ? at + size : at;
            if (side > 0 ? at >= window : at + size <= 0) break;
            if (side > 0 ? at + size > 0 : at < window) put(i, at, w, h, scale, side);
        }
    }
    return out;
}

// The frame under the window's middle (the last one that way, past the strip's end), and its place along the strip.
int App::StripMiddle(StripKind kind, double& at, double& size) const
{
    const bool across = StripAcross();
    const int count = StripCount(kind), sign = StripSign();
    const double middle = (across ? clientW_ : clientH_) * 0.5;
    int i = StripAt(kind);
    at = across ? view_.originX : view_.originY;
    size = (across ? DisplayWidth() : DisplayHeight()) * view_.zoom;
    for (int k = 0; k < kMostWalked; ++k) {
        const int side = middle >= at + size ? 1 : middle < at ? -1 : 0, next = i + side * sign;
        if (!side || next < 0 || next >= count) break;
        double w, h, scale;
        StripSize(kind, next, w, h, scale);
        const double s = (across ? w : h) * view_.zoom;
        at = side > 0 ? at + size : at - s;
        size = s;
        i = next;
    }
    return i;
}

// ClampView's, with frames beside the image: along the strip the window's middle stays on them, and the first and the last end
// where an image alone does; across it the widest on screen is what there is to pan.
void App::ClampStrip(StripKind kind)
{
    const bool across = StripAcross();
    double& along = across ? view_.originX : view_.originY;
    double& cross = across ? view_.originY : view_.originX;
    const double window = across ? clientW_ : clientH_, other = across ? clientH_ : clientW_;
    double at, size;
    const int i = StripMiddle(kind, at, size), count = StripCount(kind), sign = StripSign();
    const auto there = [&](int k) { return k >= 0 && k < count; };
    double move = 0;
    if (!there(i - sign)) move = std::min(0.0, (size >= window ? 0 : (window - size) * 0.5) - at);
    if (!there(i + sign)) move = std::max(move, (size >= window ? window - size : (window - size) * 0.5) - at);
    along += move;
    const double own = (across ? DisplayHeight() : DisplayWidth()) * view_.zoom;
    double widest = 0;
    for (const StripFrame& f : StripLayout(kind)) widest = std::max(widest, across ? f.h : f.w);
    const double middle = widest <= other ? other * 0.5 : std::clamp(cross + own * 0.5, other - widest * 0.5, widest * 0.5);
    cross = middle - own * 0.5;
}

bool App::StripPans() const { return StripNow() != StripKind::None; }

void App::StripPanned()
{
    if (autoFit_ && !fitWidth_ && StripPans()) autoFit_ = false;  // (a fitted image alone has nowhere to go)
}

int App::StripFrameAt(int x, int y) const
{
    for (const StripFrame& f : StripLayout(StripNow()))
        if (x >= f.x && x < f.x + f.w && y >= f.y && y < f.y + f.h) return f.index;
    return -1;
}

// Frame i becomes the one on screen, where it is: at once when it is decoded, else as it is (ShowEntry, ShowAnimFrame). One
// that cannot be read is passed over.
bool App::StripGo(int i)
{
    const StripKind kind = StripNow();
    if (kind == StripKind::None || i < 0 || i >= StripCount(kind)) return false;
    const int cur = StripAt(kind);
    if (kind == StripKind::Frames) {
        if (i == cur) return false;
        stripToFrame_ = i;
        player_.Seek(uint32_t(i));
        animStep_ = true;
        return true;
    }
    const int asked = kind == StripKind::Files ? index_ : int(page_);
    if (i == asked) return false;
    const std::wstring source = StripSource(kind, i);
    if (const EntryPtr e = loader_.Get(source); e && !e->image) return false;
    stripTo_ = source;
    stripGoing_ = true;
    if (kind == StripKind::Files) Navigate(i);
    else ShowPage(uint32_t(i));
    stripGoing_ = false;
    return true;
}

// The frame under the window's middle becomes the one on screen, as it comes there (not when it is there already: a frame
// clicked beside it stays the one on screen until the next comes under the middle).
void App::StripFollow()
{
    const StripKind kind = StripNow();
    if (kind == StripKind::None) {
        stripMiddle_ = -1;
        return;
    }
    if (toolDrag_ || selecting_ || measureDrag_ || tagDrag_ >= 0 || navDrag_ || barDrag_ >= 0 || save_ || browse_.on) return;
    double at, size;
    const int i = StripMiddle(kind, at, size);
    const bool was = stripMiddle_ >= 0 && kind == stripKind_ && stripMiddleGen_ == filesGen_;
    if (was && i == stripMiddle_) return;
    stripMiddle_ = i;
    stripKind_ = kind;
    stripMiddleGen_ = filesGen_;
    if (was) StripGo(i);  // (else a key went there, or the strip is new: the view was not moved onto it)
}

// The place on screen of the frame StripGo went to, before it takes the image's place: false when it is not that one.
bool App::StripPlace(const std::wstring& source, const Image& img, StripFrame& place)
{
    const StripKind kind = StripNow();
    if (kind != StripKind::Files && kind != StripKind::Pages) return false;
    int i = -1;
    if (kind == StripKind::Files) i = index_ >= 0 && size_t(index_) < files_.size() && files_[size_t(index_)] == source ? index_ : -1;
    else if (uint32_t page = 0; SourceFile(source, &page) == ShownFile()) i = int(page);
    if (i < 0 || i >= StripCount(kind)) return false;
    StripRemember(source, img);
    return StripPlaceOf(kind, i, place);
}

bool App::StripPlaceOf(StripKind kind, int i, StripFrame& place) const
{
    const bool across = StripAcross();
    const int cur = StripAt(kind), sign = StripSign(), side = i == cur ? 0 : (i - cur) * sign > 0 ? 1 : -1;
    if (std::abs(i - cur) > kMostWalked) return false;
    double at = across ? view_.originX : view_.originY, w = DisplayWidth(), h = DisplayHeight(), scale = 1;
    double size = (across ? w : h) * view_.zoom;
    const double middle = across ? view_.originY + h * view_.zoom * 0.5 : view_.originX + w * view_.zoom * 0.5;
    for (int k = cur; k != i;) {
        k += side * sign;
        StripSize(kind, k, w, h, scale);
        const double s = (across ? w : h) * view_.zoom;
        at = side > 0 ? at + size : at - s;
        size = s;
    }
    if (side && view_.zoom >= 1) at = side > 0 ? std::ceil(at - 0.5) : std::floor(at + 0.5);  // (as StripLayout draws it)
    place.index = i;
    place.at = at;
    place.w = w * view_.zoom;
    place.h = h * view_.zoom;
    place.zoom = view_.zoom * scale;
    place.x = across ? at : middle - place.w * 0.5;
    place.y = across ? middle - place.h * 0.5 : at;
    place.side = side;
    return true;
}

// image_ is another frame now: the view put on its place, and what was moving the view goes on from there.
void App::StripRebase(const StripFrame& place, const Image* was)
{
    const double x = view_.originX, y = view_.originY, zoom = view_.zoom;
    view_.zoom = place.zoom;
    view_.originX = place.x;
    view_.originY = place.y;
    autoFit_ = autoFit_ && fitWidth_;  // (along a strip fitted to the width, or the height: the next pages are as wide, as high)
    ClampView();
    dragOriginX_ += view_.originX - x;
    dragOriginY_ += view_.originY - y;
    ZoomGlide& g = zoomGlide_;
    if (g.on && g.image == was && g.setX == x && g.setY == y && g.setZoom == zoom) {
        g.image = image_.get();
        g.from *= view_.zoom / zoom;
        g.to *= view_.zoom / zoom;
        g.ix = (g.at.x - view_.originX) / view_.zoom;
        g.iy = (g.at.y - view_.originY) / view_.zoom;
        g.setX = view_.originX;
        g.setY = view_.originY;
        g.setZoom = view_.zoom;
    }
}

// The frame StripGo went to cannot be read: the one on screen stays, and the strip goes on past it.
void App::StripStay()
{
    const std::wstring source = ShownPath();
    Log("continuous frames: %s cannot be read, passed over", WideToUtf8(FileNameOf(stripTo_)).c_str());
    stripTo_.clear();
    uint32_t page = 0;
    const std::wstring file = SourceFile(source, &page);
    if (file != currentPath_) {
        const int i = StripAt(StripKind::Files);
        if (i < 0) return;
        index_ = i;
        currentPath_ = files_[size_t(i)];
        if (const ImagePtr still = loader_.ImageOf(shown_)) pageCount_ = still->pageCount;
    }
    page_ = page;
    UpdateTitle();
}

// The selection is of the frame it was made on: kept aside while another is the one on screen.
void App::StripParkRoi(const std::wstring& from)
{
    if (!hasRoi_) return;
    stripRoiOf_ = from;
    stripRoi_[0] = roiX0_; stripRoi_[1] = roiY0_; stripRoi_[2] = roiX1_; stripRoi_[3] = roiY1_;
    hasRoi_ = false;
}

void App::StripTakeRoi(const std::wstring& source)
{
    if (stripRoiOf_ != source || stripRoiOf_.empty()) return;
    stripRoiOf_.clear();
    hasRoi_ = true;
    roiX0_ = stripRoi_[0]; roiY0_ = stripRoi_[1]; roiX1_ = stripRoi_[2]; roiY1_ = stripRoi_[3];
}

// The values' window of a frame beside the one on screen. Under an auto stretch or a lock that one's: the strip is one
// picture, and its frames are not each stretched to themselves. Else the frame's own full depth, as it would open.
bool App::StripSharesWindow(const Image& a, const Image& b) const
{
    const bool kind = a.type == b.type && (a.NominalMax() == b.NominalMax() || (a.depthGuessed && b.depthGuessed)) && a.isGray == b.isGray && a.inverted == b.inverted &&
                      a.IsCmyk() == b.IsCmyk() && a.color.Managed() == b.color.Managed();
    return kind && (lockApplied_ || ShownStretch() != Stretching::Full || (a.type == PixelType::F32 && !a.color.Managed()));
}

void App::StripWindow(Image& img, ViewState& v) const
{
    if (StripSharesWindow(*image_, img)) return;
    const float nominal = float(img.NominalMax());
    float lo = 0, hi = float(StripNominal(img));
    v.colorManage = true;
    for (float& m : v.mid) m = 0.5f;
    if (img.UsesFileWindow()) {
        lo = img.windowLo;
        hi = img.windowHi;
    } else if (img.type == PixelType::F32 && !img.color.Managed() && !img.IsCmyk()) {
        ComputeStats(img);
        float least = img.minV[0], most = img.maxV[0];
        for (uint32_t c = 1; c < (img.isGray ? 1u : std::min(img.channels, 3u)); ++c) {
            least = std::min(least, img.minV[c]);
            most = std::max(most, img.maxV[c]);
        }
        if (least < 0 || most > 1) {
            lo = least;
            hi = most > least ? most : least + 1e-6f;
        }
    }
    if (img.inverted) std::swap(lo, hi);
    for (int c = 0; c < 3; ++c) { v.lo[c] = lo; v.hi[c] = hi; }
    v.lo[3] = 0;
    v.hi[3] = nominal;
    if (img.NominalMax() != image_->NominalMax()) v.clipHiOn = v.clipLoOn = false;
}

std::shared_ptr<const ColorConversion> App::StripConversion(const ImagePtr& img)
{
    if (!settings_.colorManagement) return nullptr;
    const DisplayColor& target = renderer_.Output().wide ? wideDisplay_ : displayColor_;
    StripProfile* p = nullptr;
    for (StripProfile& k : stripProfiles_)
        if (k.of.lock() == img && k.target == target.key) p = &k;
    if (!p) {
        if (stripProfiles_.size() > 8) stripProfiles_.erase(stripProfiles_.begin());
        bool wide = false;
        if (img->color.Managed()) wide = ManagedWide(target);
        stripProfiles_.push_back({img, target.key, ImageProfile(*img, wide)});
        p = &stripProfiles_.back();
    }
    if (p->profile.key == target.key) return nullptr;
    std::string err;
    return ConversionFor(p->profile, target, err);
}

// Frame i's pixels on the GPU, when it is near enough and they are: false with `coming` when they are on their way.
bool App::StripPixels(StripKind kind, int i, ImagePtr& img, GpuImagePtr& gpu, bool& coming)
{
    coming = false;
    if (std::abs(i - StripAt(kind)) > kFull) return false;
    if (kind == StripKind::Frames) {
        img = player_.FrameImage(uint32_t(i));
        coming = !img;
        if (!img) return false;
        for (const StripTexture& t : stripTextures_)
            if (t.image == img) gpu = t.gpu;
        if (!gpu) {
            std::string err;
            gpu = renderer_.Upload(*img, err);
            if (!gpu) return false;
            stripTextures_.push_back({img, gpu});
            if (stripTextures_.size() > size_t(2 * kFull + 2)) stripTextures_.erase(stripTextures_.begin());
        }
        return true;
    }
    const std::wstring source = StripSource(kind, i);
    const EntryPtr e = loader_.Get(source);
    coming = !e;
    if (!e) return false;
    if (!e->image) {  // it cannot be read: the room of the one it was met beside is its, whichever comes on screen after
        stripSizes_.try_emplace(source, image_->FullWidth(), image_->FullHeight());
        return false;
    }
    img = e->image;
    StripRemember(source, *img);
    TakeXmp(source, *img);
    if (gpu = loader_.GpuOf(e, coming); gpu || coming) return gpu != nullptr;
    if (stripNoGpu_.lock() == e) return false;
    gpu = loader_.EnsureGpu(e, false);
    if (!gpu) stripNoGpu_ = e;
    return gpu != nullptr;
}

const AdjustConstants* App::StripAdjust(const std::wstring& source, const Image& img, AdjustConstants& c, CurveTable*& curve)
{
    curve = nullptr;
    const FileAdjust* fa = keyNoAdjust_ ? nullptr : AdjustOf(source);
    if (!fa) return nullptr;
    if (fa->set.NeedsCurveTable()) {
        if (!stripCurve_) stripCurve_ = std::make_unique<CurveTable>();
        curve = stripCurve_.get();
    }
    return FillAdjustConstants(c, fa->set, img, img.FullWidth(), img.FullHeight(), 0, 0, curve) ? &c : nullptr;
}

std::wstring App::StripOf(StripKind kind) const { return kind == StripKind::Files ? DirectoryOf(ShownFile()) : ShownFile(); }

double App::StripNominal(const Image& img) const
{
    const double own = img.NominalMax();
    if (!img.depthGuessed || stripDepth_ <= own) return own;
    const StripKind kind = StripNow();
    return kind != StripKind::None && StripOf(kind) == stripDepthOf_ ? stripDepth_ : own;
}

// The largest depth guessed among the frames that are there: when one of them raises it, the one on screen is fitted to it.
void App::StripDepths(StripKind kind)
{
    if (std::wstring of = StripOf(kind); of != stripDepthOf_) {
        stripDepthOf_ = std::move(of);
        stripDepth_ = 0;
    }
    const double was = stripDepth_;
    if (image_->depthGuessed) stripDepth_ = std::max(stripDepth_, image_->NominalMax());
    for (const StripPicture& p : stripShown_)
        if (p.image && p.image->depthGuessed) stripDepth_ = std::max(stripDepth_, p.image->NominalMax());
    if (stripDepth_ > was && stripDepth_ > image_->NominalMax() && image_->depthGuessed && !lockApplied_ && ShownStretch() != Stretching::MinMax) FitStretch();
}

// Before DrawImage: which frames are on screen, and which of them have their pixels.
void App::StripBegin()
{
    stripShown_.clear();
    stripCount_ = 0;
    const StripKind kind = StripNow();
    std::vector<GpuImagePtr> images;
    bool await = false;
    if (kind != StripKind::None && gpu_) {
        if (kind != StripKind::Frames) StripRemember(ShownPath(), *image_);
        for (StripFrame f : StripLayout(kind)) {
            StripPicture p;
            p.current = f.side == 0;
            bool coming = false;
            if (!p.current && StripPixels(kind, f.index, p.image, p.gpu, coming)) images.push_back(p.gpu);
            await |= coming;
            p.coming = coming;
            p.frame = f;
            stripShown_.push_back(std::move(p));
        }
        // A size learned just now moves the ones beyond it: laid out again with it.
        const std::vector<StripFrame> again = StripLayout(kind);
        for (StripPicture& p : stripShown_)
            for (const StripFrame& f : again)
                if (f.index == p.frame.index) p.frame = f;
        stripCount_ = StripCount(kind);
        if (kind != StripKind::Frames) StripDepths(kind);
    } else if (!stripTextures_.empty()) {
        stripTextures_.clear();
    }
    if (kind != StripKind::Frames) stripTextures_.clear();
    stripOf_ = kind;
    renderer_.KeepBeside(gpu_.get(), images);
    if (await) SetTimer(hwnd_, kTimerStrip, kAwaitMs, nullptr);
}

bool App::StripDrawn() const { return stripShown_.size() > 1 || (stripShown_.size() == 1 && !stripShown_[0].current); }

// After DrawImage: those with their pixels, each with its own turn, adjustment and colours. into: what the conversion is made
// for (null: the window's monitor).
void App::StripDraw(const std::function<std::shared_ptr<const ColorConversion>(const ImagePtr&)>& conversion)
{
    for (StripPicture& p : stripShown_) {
        if (!p.gpu) continue;
        const std::wstring source = stripOf_ == StripKind::Frames ? ShownPath() : StripSource(stripOf_, p.frame.index);
        ViewState v = view_;
        v.zoom = p.frame.zoom;
        v.orientation = OrientationOf(source);
        // (Below 100 % a hair over its neighbour's edge, so that rounding leaves no line of the background between them.)
        const double over = view_.zoom < 1 ? 0.01 * -p.frame.side : 0;
        v.originX = p.frame.x + (StripAcross() ? over : 0);
        v.originY = p.frame.y + (StripAcross() ? 0 : over);
        if (v.channelMode > p.image->srcChannels &&
            !(v.channelMode == 4 && (p.image->srcChannels == 2 || p.image->srcChannels == 4 || p.image->IsCmyk())))
            v.channelMode = 0;
        ComputeLightPeak(*p.image);
        StripWindow(*p.image, v);
        AdjustConstants constants;
        CurveTable* curve = nullptr;
        const AdjustConstants* adjust = StripAdjust(source, *p.image, constants, curve);
        renderer_.SetColorConversion(conversion ? conversion(p.image) : stripOf_ == StripKind::Frames ? colorConv_ : StripConversion(p.image));
        renderer_.DrawBeside(*p.gpu, *p.image, v, adjust, curve);
    }
}

std::shared_ptr<const Thumb> App::StripThumb(StripKind kind, int i)
{
    if (kind == StripKind::Frames) return player_.FrameThumb(uint32_t(i));
    const std::wstring source = StripSource(kind, i);
    std::shared_ptr<const Thumb> t = stripThumbsStarted_ ? stripThumbs_.Get(source) : nullptr;
    if (!t && kind == StripKind::Files && thumbsStarted_) t = thumbs_.Get(source);  // the lists', until its own is there
    if (!t && kind == StripKind::Pages && pageThumbsStarted_) t = pageThumbs_.Get(source);
    if (t && t->width && t->height) {
        if (stripShapes_.size() > 200000) stripShapes_.clear();
        stripShapes_[source] = {float(t->width), float(t->height)};
    }
    return t;
}

// The thumbnails of the frames on screen that are not drawn from their pixels, and of a few more either way.
void App::SyncStripThumbs()
{
    if (stripOf_ != StripKind::Files && stripOf_ != StripKind::Pages) return;
    int first = -1, last = -1;
    for (const StripPicture& p : stripShown_) {
        if (p.current || p.gpu) continue;
        first = first < 0 ? p.frame.index : std::min(first, p.frame.index);
        last = std::max(last, p.frame.index);
    }
    if (first < 0) {
        if (stripThumbsStarted_) stripThumbs_.ChangeReach(0);
        return;
    }
    if (!stripThumbsStarted_) {
        stripThumbs_.SetReach(0, false);
        // From what the loader has decoded already; what it is decoding is not waited for.
        stripThumbs_.SetSource([this](const std::wstring& path, ImagePtr& img) { return std::max(0, loader_.ImageFor(path, img)); });
        stripThumbs_.SetMakers(std::clamp(int(std::thread::hardware_concurrency()) / 4, 1, 4));
        stripThumbs_.Start(hwnd_, kMsgStripThumbs);
        stripThumbsStarted_ = true;
    }
    const std::wstring file = ShownFile();
    if (stripListOf_ != stripOf_ || (stripOf_ == StripKind::Files ? stripListGen_ != filesGen_ : stripListFile_ != file || stripListCount_ != stripCount_)) {
        stripListOf_ = stripOf_;
        stripListGen_ = filesGen_;
        stripListFile_ = file;
        stripListCount_ = stripCount_;
        std::vector<std::wstring> list;
        list.reserve(size_t(stripCount_));
        for (int i = 0; i < stripCount_; ++i) list.push_back(StripSource(stripOf_, i));
        stripThumbs_.SetList(list, kThumbPx);
    }
    const int cur = StripAt(stripOf_);
    stripThumbs_.ChangeReach(std::max(std::abs(first - cur), std::abs(last - cur)) + 3);
    stripThumbs_.SetFocus(cur, first, last);
}

// In the overlay: the thumbnails, then the line each frame begins at, and its name.
void App::DrawStripOverlay()
{
    if (!StripDrawn()) return;
    const bool across = StripAcross();
    // How far a frame is from the window's middle, in frames: what it is darkened by, so that nothing changes at once as the
    // next becomes the one on screen.
    double at, size;
    const int middle = StripMiddle(stripOf_, at, size);
    const double into = size > 0 ? std::clamp(((across ? clientW_ : clientH_) * 0.5 - at) / size, 0.0, 1.0) : 0.5;
    const double place = StripSign() > 0 ? middle + into : middle + 1 - into;
    const int cur = StripAt(stripOf_);
    for (const StripPicture& p : stripShown_) {
        if (p.current || p.gpu) continue;
        const StripFrame& f = p.frame;
        const D2D1_RECT_F box = D2D1::RectF(Covered(f.x), Covered(f.y), Covered(f.x + f.w), Covered(f.y + f.h));
        const double away = std::abs(f.index - cur) <= kFull ? 0 : std::max(0.0, std::abs(f.index + 0.5 - place) - (kFull + 0.5));
        const std::shared_ptr<const Thumb> thumb = StripThumb(stripOf_, f.index);
        if (!thumb && stripOf_ == StripKind::Frames) SetTimer(hwnd_, kTimerStrip, kAwaitMs, nullptr);
        const bool failed = !thumb && stripThumbsStarted_ && stripOf_ != StripKind::Frames && stripThumbs_.Failed(StripSource(stripOf_, f.index));
        hud_.StripPicture(box, thumb.get(), stripOf_ == StripKind::Frames ? view_.orientation : OrientationOf(StripSource(stripOf_, f.index)), failed,
                          std::min(kDimMost, float(away) * kDimStep));
    }
    for (const StripPicture& p : stripShown_) {
        const StripFrame& f = p.frame;
        const D2D1_RECT_F box = D2D1::RectF(Covered(f.x), Covered(f.y), Covered(f.x + f.w), Covered(f.y + f.h));
        hud_.StripMark(box, StripName(stripOf_, f.index), across, p.current);
    }
}

// (A shot: all of it there?)
bool App::StripReady()
{
    for (const StripPicture& p : stripShown_) {
        if (p.current || p.gpu) continue;
        if (p.coming) return false;
        if (stripOf_ == StripKind::Frames ? !player_.FrameThumb(uint32_t(p.frame.index))
                                          : !stripThumbsStarted_ || (!stripThumbs_.Get(StripSource(stripOf_, p.frame.index)) &&
                                                                     !stripThumbs_.Failed(StripSource(stripOf_, p.frame.index))))
            return false;
    }
    return true;
}

void App::OnStripThumbs()
{
    stripThumbs_.Ack();
    if (StripDrawn()) Invalidate();
}

void App::SetContinuous(bool on)
{
    settings_.continuous = on;
    Remember(L"continuous-frames");
    StripChanged();
    Toast(!on ? L"Continuous frames off" : image_ && image_->animated && !animPaused_ && player_.Active() && !player_.Ended()
                    ? L"Continuous frames on: with the animation paused (P)" : L"Continuous frames on", on ? 1500 : 900);
}

void App::SetNextFrame(Edge next)
{
    settings_.nextFrame = next;
    settings_.continuous = true;  // (chosen: to see it so)
    Remember(L"continuous-next");
    Remember(L"continuous-frames");
    StripChanged();
    Toast(next == Edge::Bottom ? L"The next frame below" : next == Edge::Top ? L"The next frame above" : next == Edge::Right ? L"The next frame at the right"
                                                                                                                         : L"The next frame at the left", 1500);
}

// On, off, or another way: the image on screen stays where it is, as far as it can (fitted to the width, it is fitted to the
// height once the frames are joined side by side, and back).
void App::StripChanged()
{
    Log("continuous frames %s, the next at %d", settings_.continuous ? "on" : "off", int(settings_.nextFrame));
    stripMiddle_ = -1;
    stripTo_.clear();
    if (image_) {
        if (autoFit_) Refit();
        else ClampView();
        if (image_->depthGuessed) FitStretch();  // (StripNominal: its own depth, or the strip's)
    }
    if (!currentPath_.empty() && image_) RequestAround();
    Invalidate();
}

}  // namespace deneb
