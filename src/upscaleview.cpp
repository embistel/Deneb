// App: what is on screen upscaled, from 150% up. The frame is drawn from the image's own pixels as ever and never waits: the
// part in view is copied on the GPU, a thread of its own has the network make it 4 times larger, piece by piece, and a later
// frame draws that over the image (Renderer::DrawImage). Nothing else reads it: what is saved, copied, measured or written
// on the pixels is the image's. (A file enlarged with the network is another matter: upscaleimage.h.)
//
// The network and all that runs it are DenebUpscale.dll's (upscale/api.h), and nothing of it is Deneb's start's: until that
// is over (App::StartIsOver) nothing here is done; then the settings decide, and the first view to be upscaled has the DLL
// loaded, on that view's own thread. Upscaling off: never loaded.
//
// Two steps: the network Fast first, which is there in a few ms on a good GPU, then Detailed over it, 5 times the work
// (UpscaleNext). How far it goes is a setting each for a view asked for (U) and for one that is upscaled by itself.
//
// 4 times is all the networks make. At another zoom that is drawn smaller, or larger, with the zoom filter; zooming in on
// a part of it needs no new one.
#include "app.h"
#include "upscaleimage.h"

#include "util.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

namespace deneb {

namespace {
constexpr double kLeastZoom = 1.495;
constexpr double kDetailedZoom = 2.995;  // automatic: Detailed from here on, Fast below
constexpr UINT kRestMs = 50;         // automatic: the view still for that long
constexpr double kAutoMostMs = 400;  // automatic: only what takes at most that
constexpr double kDetailedMostMs = 1000;  // the same of Detailed, after Fast
constexpr double kAtOnceMs = 90;     // Detailed at once, without Fast before it: what takes that long at most
constexpr double kHoldMs = 120;      // a run waits that long after each frame that moved the view
constexpr UINT kTrimMs = 4000;       // the working textures go that long after the last run
constexpr wchar_t kUnderWay[] = L"Upscaling \u2026";
constexpr double kUnderWayMs = 30000;  // its message, until the result's takes its place
}

struct App::UpscaleJob {
    ComPtr<ID3D11Texture2D> image;  // the pixels `part` of the image
    PixelRect part, view;           // view: those on screen
    UpscaleModel model = kUpscaleFast;
    bool gray = false, automatic = false;
    std::shared_ptr<std::atomic<bool>> stop;
    const std::atomic<double>* holdUntil = nullptr;
    // out
    std::shared_ptr<UpscaleEngine> engine;  // made for it
    ComPtr<ID3D11Texture2D> result;         // on the engine's device
    UpscaleAnswer answer;
    double openMs = 0, totalMs = 0;
    std::string err;

    static bool __cdecl Stop(void* job)
    {
        const UpscaleJob& j = *static_cast<const UpscaleJob*>(job);
        while (!*j.stop && NowMs() < *j.holdUntil) Sleep(5);
        return *j.stop;
    }
};

// Why the view cannot be upscaled, for a toast; null when it can.
const wchar_t* App::UpscaleNot(bool automatic) const
{
    if (!image_ || !gpu_ || Decoding()) return L"Upscaling: once the image is there at full resolution";
    const Image& img = *image_;
    if (MeasuredImage(img)) return L"No upscaling of DICOM and FITS images: it would draw details that were not measured";
    if (!UpscalerTakes(img) || gpu_->type != PixelType::U8) return L"Upscaling is for 8-bit RGB and gray images";
    if (img.srcChannels == 2 || (img.srcChannels == 4 && !(img.statsValid && img.minV[3] >= 255))) return L"No upscaling of images with transparent parts";
    if (player_.Active()) return L"No upscaling of animations";
    if (view_.channelMode != 0 || view_.MapDrawn() || view_.clipHiOn || view_.clipLoOn) return L"Upscaling is for the image in its own colours";
    if (view_.zoom < kLeastZoom) return L"Upscaling is from 150 % up";
    // A gray one of one channel may be a measurement: by the key. Not a JPEG, which is a picture to look at (a comic's page).
    if (automatic && img.srcChannels == 1 && img.format != "JPEG") return L"";
    if (automatic && img.geo) return L"";
    return nullptr;
}

// The image's pixels in the window.
bool App::UpscaleRect(PixelRect& r) const
{
    double ax, ay, bx, by;
    WindowToImage(0, 0, ax, ay);
    WindowToImage(clientW_, clientH_, bx, by);
    const double w = image_->FullWidth(), h = image_->FullHeight();
    const double x0 = std::clamp(std::floor(std::min(ax, bx)), 0.0, w), x1 = std::clamp(std::ceil(std::max(ax, bx)), 0.0, w);
    const double y0 = std::clamp(std::floor(std::min(ay, by)), 0.0, h), y1 = std::clamp(std::ceil(std::max(ay, by)), 0.0, h);
    if (x1 - x0 < 1 || y1 - y0 < 1) return false;
    r = {uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0), uint32_t(y1 - y0)};
    return r.w <= 4096 && r.h <= 4096;  // (4 times that is the largest texture)
}

// The view with what the network looks at around it.
PixelRect App::UpscaleAround(const PixelRect& view) const
{
    constexpr uint32_t m = kUpscaleMargin;
    PixelRect p;
    p.x = view.x > m ? view.x - m : 0;
    p.y = view.y > m ? view.y - m : 0;
    p.w = std::min(gpu_->width, view.x + view.w + m) - p.x;
    p.h = std::min(gpu_->height, view.y + view.h + m) - p.y;
    return p;
}

// What the next frame draws over the image: nothing when there is nothing of it, or not for this view.
Renderer::UpscaledParts App::UpscaledNow()
{
    Renderer::UpscaledParts parts{};
    if (!Upscaling() || (!up_.part[kUpscaleFast].tile.srv && !up_.part[kUpscaleDetailed].tile.srv) || up_.of.lock() != image_ || UpscaleNot(false)) return parts;
    for (uint32_t i = 0; i < kUpscaleModels; ++i)
        if (up_.part[i].tile.srv) parts[i] = &up_.part[i].tile;
    // Zoomed out of a Detailed view, or moved away from one asked for: once Fast has all of this one, and it stays with that,
    // the piece of Detailed's in it goes, or its edges would show.
    PixelRect view;
    if (parts[kUpscaleFast] && parts[kUpscaleDetailed] && !up_.stop && UpscaleByItself() == kUpscaleFast && UpscaleRect(view) &&
        UpscaledThere(view, kUpscaleFast) && !UpscaledThere(view, kUpscaleDetailed))
        parts[kUpscaleDetailed] = nullptr;
    return parts;
}

bool App::UpscaledThere(const PixelRect& view, UpscaleModel model) const
{
    return up_.part[model].tile.srv && up_.of.lock() == image_ && up_.part[model].rect.Holds(view);
}

// The most this view gets by itself. The networks draw 4 times finer: at 400 % the screen shows all of that, at 300 % most of
// it. Below, it shows only a part, of more of the image: there Detailed's 5 times the work is hardly to be seen, and Fast is
// enough. From 150 % on, where one is who zooms in to read the small lettering of a page.
UpscaleModel App::UpscaleByItself() const
{
    return view_.zoom >= kDetailedZoom ? settings_.upscaleAuto : kUpscaleFast;
}

// The network the view is to be upscaled with next, kUpscaleModels: with none, it has what it gets. Fast, then Detailed if
// the settings and the zoom say so, by itself only where the GPU does that soon enough; Detailed at once where it is known to
// be there within a few frames.
UpscaleModel App::UpscaleNext(const PixelRect& view, bool asked) const
{
    if (UpscaledThere(view, kUpscaleDetailed)) return kUpscaleModels;
    const bool fast = UpscaledThere(view, kUpscaleFast);
    if ((asked ? settings_.upscaleKey : UpscaleByItself()) == kUpscaleDetailed && !up_.noDetailed && up_.engine) {
        const PixelRect p = UpscaleAround(view);
        const double ms = up_.engine->Estimate(kUpscaleDetailed, p.w, p.h, {view.x - p.x, view.y - p.y, view.w, view.h}, !fast);
        if (fast ? asked || ms <= kDetailedMostMs : ms > 0 && ms <= kAtOnceMs) return kUpscaleDetailed;
    }
    return fast ? kUpscaleModels : kUpscaleFast;
}

// U: to the step Upscaled, and back to the one before; there already and this view not upscaled as far as the key takes it
// (Manual, too slow to be done by itself, or Automatic goes less far), that first.
void App::UpscaleKey()
{
    if (settings_.upscale == UpscaleMode::Off) { Toast(L"Upscaling is off (Settings > View)"); return; }
    PixelRect view;
    if (settings_.zoomIn != ZoomIn::Upscaled) SetZoomIn(ZoomIn::Upscaled);
    else if (!up_.stop && up_.wanted.expired() && !UpscaleNot(false) && UpscaleRect(view) && UpscaleNext(view, true) != kUpscaleModels) AskUpscale();
    else SetZoomIn(LastZoomIn(~(1u << uint32_t(ZoomIn::Upscaled))));
}

// What is on screen upscaled now, however long it takes.
void App::AskUpscale()
{
    if (up_.stop && !*up_.stop) { up_.automatic = false; return; }  // on its way already: now it is asked for
    if (const wchar_t* why = UpscaleNot(false)) { Toast(why, 2500); return; }
    PixelRect view;
    if (!UpscaleRect(view)) return;
    const UpscaleModel model = UpscaleNext(view, true);
    if (model == kUpscaleModels) return;
    if (up_.stop || !StartIsOver()) {  // as soon as that is, or the run before has ended (OnUpscaleTimer)
        up_.wanted = image_;
        Toast(kUnderWay, kUnderWayMs);
        SetTimer(hwnd_, kTimerUpscale, kRestMs, nullptr);
        return;
    }
    StartUpscale(false, model);
}

// The step of ZoomIn is another one (TakeZoomIn): what is under way for Upscaled ends; or it is that one now, asked for by a
// key or the menu.
void App::UpscaleStep(bool asked)
{
    up_.seen = {};
    if (Upscaling()) {
        if (asked && image_ && view_.zoom >= kLeastZoom) AskUpscale();
        return;
    }
    up_.wanted.reset();
    if (up_.stop) *up_.stop = true;
    EndUpscaleToast();
}

void App::StartUpscale(bool automatic, UpscaleModel model)
{
    PixelRect view;
    if (up_.stop || (automatic && up_.failed) || !UpscaleRect(view)) return;
    if (up_.savedSpeed < 0) up_.savedSpeed = shot_.out.empty() ? LoadUpscaleSpeed(renderer_.AdapterName()) : 0;
    const bool fast = model == kUpscaleFast;
    auto job = std::make_unique<UpscaleJob>();
    PixelRect& p = job->part;
    p = UpscaleAround(view);
    // (no engine yet: its thread says)
    const auto estimate = [&] { return up_.engine ? up_.engine->Estimate(model, p.w, p.h, {view.x - p.x, view.y - p.y, view.w, view.h}) : 0; };
    if (const double ms = estimate(); automatic && fast && up_.timed && ms > kAutoMostMs) {  // known to be too slow: not even asked
        Log("upscale: %ux%u would take %.0f ms: not by itself", view.w, view.h, ms);
        return;
    }
    std::string err;
    if (!renderer_.CopyPart(*gpu_, view, p, job->image, err)) {
        Log("upscale: %s", err.c_str());
        if (!automatic && fast) Toast(L"Upscaling: not all of the view is there yet");
        return;
    }
    job->view = view;
    job->model = model;
    job->gray = image_->srcChannels == 1;
    job->automatic = automatic;
    job->stop = std::make_shared<std::atomic<bool>>(false);
    job->holdUntil = &up_.holdUntil;
    up_.stop = job->stop;
    up_.automatic = automatic;
    up_.jobOf = image_;
    up_.jobView = up_.drawn = UpscaleViewNow();
    up_.jobRect = view;
    if (automatic) up_.holdUntil = 0;  // (at rest already)
    if (const double ms = estimate(); !automatic && shot_.out.empty() && (ms > 400 || !up_.engine)) UpscaleToast(ms);
    std::thread([hwnd = hwnd_, renderer = renderer_.Device(), engine = up_.engine, speed = up_.savedSpeed, j = job.release()]() mutable {
        const double t0 = NowMs();
        UpscaleAsk ask;
        ask.model = j->model;
        ask.image = j->image.Get();
        ask.w = j->part.w;
        ask.h = j->part.h;
        ask.inner = {j->view.x - j->part.x, j->view.y - j->part.y, j->view.w, j->view.h};
        ask.gray = j->gray;
        ask.mostMs = !j->automatic ? 0 : j->model == kUpscaleDetailed ? kDetailedMostMs : kAutoMostMs;
        ask.stop = &UpscaleJob::Stop;
        ask.of = j;
        if (!engine) {
            j->engine = engine = OpenUpscaleEngine(renderer, speed, j->err);
            j->openMs = NowMs() - t0;
            if (engine) PostMessageW(hwnd, kMsgUpscaled, 1, LPARAM(engine->Estimate(ask.model, ask.w, ask.h, ask.inner)));
        }
        if (engine) {
            engine->Run(ask, j->answer);
            j->result.Attach(j->answer.result);
            j->err = j->answer.err;
        }
        j->image.Reset();
        j->totalMs = NowMs() - t0;
        if (!PostMessageW(hwnd, kMsgUpscaled, 0, reinterpret_cast<LPARAM>(j))) delete j;
    }).detach();
}

// That it is under way, and how long it takes when that is long (ms, 0: not known); the result's message follows it.
void App::UpscaleToast(double ms)
{
    wchar_t text[64];
    swprintf(text, 64, ms > 400 ? L"%ls  about %.1f s" : L"%ls", kUnderWay, ms / 1000);
    Toast(text, kUnderWayMs);
}

void App::EndUpscaleToast()
{
    if (toast_.rfind(kUnderWay, 0) != 0) return;
    toast_.clear();
    InvalidateOverlay();
}

void App::OnUpscaled(WPARAM wp, LPARAM lp)
{
    if (wp) {  // the engine is there
        if (up_.stop && !*up_.stop && !up_.automatic && shot_.out.empty() && lp > 400) UpscaleToast(double(lp));
        return;
    }
    const std::unique_ptr<UpscaleJob> j(reinterpret_cast<UpscaleJob*>(lp));
    const UpscaleAnswer& a = j->answer;
    const bool asked = !up_.automatic, stopped = *j->stop;
    up_.stop.reset();
    EndUpscaleToast();
    if (j->engine) up_.engine = std::move(j->engine);
    if (a.timed) up_.timed = true;
    SetTimer(hwnd_, kTimerUpscaleTrim, kTrimMs, nullptr);
    if (a.note[0]) Log("upscale: %s", a.note);
    GpuTile tile;
    if (j->err.empty() && j->result && up_.jobOf.lock() == image_) renderer_.OpenShared(j->result.Get(), tile, j->err);
    if (!j->err.empty() && j->model == kUpscaleDetailed) {  // Fast's stays, and is all there is from now on
        Log("upscale: no Detailed: %s", j->err.c_str());
        up_.noDetailed = true;
    } else if (!j->err.empty()) {
        Log("upscale failed: %s", j->err.c_str());
        up_.failed = true;  // (once is enough: a GPU that cannot, or one that was reset)
        up_.shotDone = true;
        DropUpscaler();
        if (asked) Toast(L"Upscaling failed: " + Utf8ToWide(j->err), 3000);
        return;
    }
    Log("upscale %ux%u at %u,%u%s: %s, %s, %s, %.1f ms (%u pieces, longest %.1f, %.0f MB), made ready %.1f, probe %.1f, in all %.1f; expected %.0f",
        j->view.w, j->view.h, j->view.x, j->view.y, j->automatic ? " by itself" : "", stopped && !j->result ? "stopped" : !j->err.empty() ? "failed" : a.slow ? "too slow" : "done", up_.engine->Backend(),
        j->model == kUpscaleDetailed ? "Detailed" : "Fast",
        a.stats.ms, a.stats.pieces, a.stats.longest, double(a.stats.videoBytes) / 1048576, j->openMs, a.probeMs, j->totalMs, a.estimate);
    if (const double speed = up_.engine->Speed(); shot_.out.empty() && speed > 0 && (speed > up_.savedSpeed * 1.3 || speed < up_.savedSpeed / 1.3))
        SaveUpscaleSpeed(renderer_.AdapterName(), up_.savedSpeed = speed);
    if (tile.srv) {
        tile.x = j->view.x * 4;
        tile.y = j->view.y * 4;
        tile.w = j->view.w * 4;
        tile.h = j->view.h * 4;
        if (up_.of.lock() != image_) for (auto& p : up_.part) p = {};
        up_.of = image_;
        // Of the other network's what still counts: Detailed's as far as it reaches into the view, Fast's where Detailed's does not.
        auto &detailed = up_.part[kUpscaleDetailed], &fast = up_.part[kUpscaleFast];
        up_.part[j->model] = {std::move(tile), j->view};
        if (j->model == kUpscaleFast ? !detailed.rect.Meets(j->view) : j->view.Holds(fast.rect)) (j->model == kUpscaleFast ? detailed : fast) = {};
        if (asked && !stopped && shot_.out.empty()) {
            wchar_t text[64];
            swprintf(text, 64, L"Upscaled 4\u00D7%ls  (%.0f ms)", j->model == kUpscaleDetailed ? L", Detailed" : L"", a.stats.ms);
            Toast(text, 1200);
        }
        Invalidate();
    }
    // The next step at once while the view is that one still; else it waits for the view to rest again, or for the key.
    PixelRect view;
    if (asked && a.slow && j->model == kUpscaleFast) StartUpscale(false, kUpscaleFast);  // (its key came while it was still to be seen how long it takes)
    else if (!stopped && (j->result || !j->err.empty()) && up_.jobOf.lock() == image_ && Upscaling() && !UpscaleNot(!asked) && UpscaleRect(view) &&
             (asked ? j->view.Holds(view) : UpscaleViewNow() == up_.jobView))
        if (const UpscaleModel next = UpscaleNext(view, asked); next != kUpscaleModels) StartUpscale(!asked, next);
    up_.shotDone = !up_.stop;
    up_.seen = {};  // automatic: the view may be another one by now
    UpscaleAfterFrame();
}

// The engine goes, with its device, its video memory and what CUDA has of it: some ms, and it waits for a Trim, so on a thread.
void App::DropUpscaler()
{
    KillTimer(hwnd_, kTimerUpscaleTrim);
    up_.timed = false;
    if (up_.engine) std::thread([engine = std::move(up_.engine)]() mutable { engine.reset(); }).detach();
}

App::UpscaleViewKey App::UpscaleViewNow() const
{
    return {image_.get(), gpu_.get(), view_.zoom, view_.originX, view_.originY, clientW_, clientH_, view_.orientation, view_.channelMode};
}

// After each frame: lets go of what is another image's, stops a run nobody waits for, and, automatic, waits for the view
// to rest.
void App::UpscaleAfterFrame()
{
    // Nothing of it there and nothing to begin: every frame of a start, and every one with it off.
    if (!up_.engine && !up_.stop && !up_.part[kUpscaleFast].tile.srv && !up_.part[kUpscaleDetailed].tile.srv && (!AutoUpscale() || view_.zoom < kLeastZoom)) return;
    const UpscaleViewKey now = UpscaleViewNow();
    if (!(now == up_.drawn)) {
        up_.drawn = now;
        up_.holdUntil = NowMs() + kHoldMs;
    }
    if (up_.stop && !*up_.stop) {
        PixelRect view;
        *up_.stop = !image_ || up_.jobOf.lock() != image_ || !Upscaling() || (up_.automatic && !(now == up_.jobView)) ||
                    view_.zoom < kLeastZoom || !UpscaleRect(view) || !view.Meets(up_.jobRect);
        if (*up_.stop) EndUpscaleToast();
    }
    if (up_.of.lock() != image_ || settings_.upscale == UpscaleMode::Off) {
        for (auto& p : up_.part) p = {};
        up_.of.reset();
    }
    if (settings_.upscale == UpscaleMode::Off && !up_.stop) DropUpscaler();
    if (!AutoUpscale() || !shot_.out.empty() || up_.failed || now == up_.seen) return;
    up_.seen = now;
    if (image_ && view_.zoom >= kLeastZoom) SetTimer(hwnd_, kTimerUpscale, kRestMs, nullptr);
    else if (up_.wanted.expired()) KillTimer(hwnd_, kTimerUpscale);
}

void App::OnUpscaleTimer(UINT_PTR id)
{
    if (id == kTimerUpscaleTrim) {
        KillTimer(hwnd_, id);
        if (!up_.stop && up_.engine) std::thread([engine = up_.engine] { engine->Trim(); }).detach();
        return;
    }
    // Deneb still starts, something still holds the view, or a run is ending: this timer again.
    if (!StartIsOver() || panning_ || navDrag_ || selecting_ || zoomGlide_.on || up_.stop || browse_.on || pageRow_.on) return;
    KillTimer(hwnd_, id);
    EndUpscaleToast();  // (no run: one that waited for the start)
    const bool wanted = image_ && up_.wanted.lock() == image_;
    up_.wanted.reset();
    if (wanted) { AskUpscale(); return; }
    PixelRect view;
    if (!AutoUpscale() || UpscaleNot(true) || !UpscaleRect(view)) return;
    if (const UpscaleModel model = UpscaleNext(view, false); model != kUpscaleModels) StartUpscale(true, model);
}

// --shot with --upscale: true once the frame has it (or it cannot be had).
bool App::UpscaleForShot()
{
    if (up_.shotDone) return true;
    if (up_.stop) return false;
    if (const wchar_t* why = UpscaleNot(false)) {
        Log("shot: not upscaled: %s", WideToUtf8(why).c_str());
        return up_.shotDone = true;
    }
    if (renderer_.StreamPending() || renderer_.StreamAwaited()) return false;
    StartUpscale(false, kUpscaleFast);
    return !up_.stop;
}

} // namespace deneb
