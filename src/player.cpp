#include "player.h"

#include "browsethumbs.h"
#include "thumbnail.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace deneb {

namespace {
// Decoded frames waiting to be shown: up to 6 ahead (Firefox decodes animations 6 frames at a time), fewer for
// big canvases (3 at 4K).
constexpr size_t kQueueBytes = size_t(128) << 20;
constexpr size_t kMaxQueue = 6;
constexpr size_t kMaxSpare = 2;

// Memory for keeping every frame of the first loop, so that later loops are not decoded again: by default a quarter of
// the free physical memory, at most 1.5 GB (1080p: about 180 frames); with Settings > Memory for decoded images set, what it leaves
// (`set`), as long as 1 GB of physical memory stays free. Bigger animations are decoded on every loop.
size_t CacheBudget(uint64_t set)
{
    MEMORYSTATUSEX ms{sizeof(ms)};
    if (!GlobalMemoryStatusEx(&ms)) return 0;
    if (set) return size_t(std::min<uint64_t>(set, ms.ullAvailPhys - std::min<uint64_t>(ms.ullAvailPhys, uint64_t(1) << 30)));
    return size_t(std::min<uint64_t>(ms.ullAvailPhys / 4, uint64_t(1536) << 20));
}

// While the first loop is cached every frame needs a buffer of its own, and the first write to new memory costs a
// page fault per 4 KB page: about 8 ms for a 4K frame, on the decoding thread. This thread allocates and touches
// the next buffer while the current frame is being decoded.
class FreshBuffers {
public:
    explicit FreshBuffers(size_t bytes) : bytes_(bytes), thread_([this] { Loop(); }) {}
    ~FreshBuffers()
    {
        {
            std::lock_guard lk(m_);
            stop_ = true;
        }
        cv_.notify_all();
        thread_.join();
    }
    ImagePtr Take()
    {
        std::unique_lock lk(m_);
        cv_.wait(lk, [&] { return ready_ != nullptr; });
        ImagePtr img = std::move(ready_);
        cv_.notify_all();
        return img;
    }

private:
    void Loop()
    {
        for (;;) {
            {
                std::unique_lock lk(m_);
                cv_.wait(lk, [&] { return stop_ || !ready_; });
                if (stop_) return;
            }
            auto img = std::make_shared<Image>();
            img->pixels.Resize(bytes_);
            volatile uint8_t* p = img->pixels.data();
            for (size_t i = 0; i < bytes_; i += 4096) p[i] = 0;
            std::lock_guard lk(m_);
            ready_ = std::move(img);
            cv_.notify_all();
        }
    }

    const size_t bytes_;
    std::mutex m_;
    std::condition_variable cv_;
    bool stop_ = false;
    ImagePtr ready_;
    std::thread thread_;  // last: starts once the members above exist
};
}

struct Player::State {
    std::mutex m;
    std::condition_variable cv;
    bool stop = false;
    std::deque<AnimFrame> ready;
    std::vector<ImagePtr> spare;       // buffers to decode into again
    std::vector<ImagePtr> kept;        // the frame cache's images, for FrameImage (Run has the cache itself)
    std::deque<AnimFrame> window;      // Run's: the frames decoded last of a file the cache does not hold (changed under m)
    size_t capacity = 2;
    uint32_t generation = 0;           // bumped by Seek: frames decoded before it are dropped
    int64_t seekTo = -1;
    bool scrub = false;                // stepped through since it was played last: more frames are kept (Run: window)
    bool wantNotify = false;
    double firstDelay = -1;
    uint32_t frameCount = 0, loops = 0;
    bool ended = false;
    std::string error;
    HWND hwnd = nullptr;
    UINT message = 0;
    WPARAM token = 0;
    // Copied into every frame (HUD and info panel show the file's numbers, not per-frame ones).
    std::string format, decoder, details;
    ColorInfo color;  // the same for every frame of a file (HDR frames stay HDR)
    uint64_t fileBytes = 0;
    double readMs = 0, inflateMs = 0, decodeMs = 0, uploadMs = 0;
    PixelType stillType = PixelType::U8;
    uint32_t stillBits = 8;
    uint64_t stillPixels = 0;  // canvas size: sizes the decoder's thread pool
    uint32_t thumbPx = 0, thumbFocus = 0;              // WantThumbs: the size made (0: none asked yet), the frame on screen
    bool thumbRow = false;                             // the row is up: played and cached frames get thumbnails
    uint32_t thumbEpoch = 0;                           // bumped when the thumbnails are dropped (px changed)
    size_t thumbBytes = 0;                             // the thumbnails' pixels
    std::vector<std::shared_ptr<const Thumb>> thumbs;  // by frame
    std::vector<uint8_t> thumbFailed;                  // by frame: no thumbnail came of it (not tried again)

    void Post() const
    {
        if (hwnd) PostMessageW(hwnd, message, token, 0);
    }
    // A decoded frame takes the file's numbers (the HUD and info panel show those, not per-frame ones).
    void Stamp(Image& f) const
    {
        f.format = format;
        f.decoder = decoder;
        f.details = details;
        f.color = color;
        f.fileBytes = fileBytes;
        f.readMs = readMs;
        f.inflateMs = inflateMs;
        f.decodeMs = decodeMs;
        f.uploadMs = uploadMs;
        f.animated = true;
        // Frame 1 may have had its bit depth narrowed (12-bit data in 16 bits): keep the same display range.
        if (f.type == stillType && stillBits < f.bitDepth) f.bitDepth = stillBits;
    }
    // Under m: frame i has a thumbnail, or none can be made of it.
    bool HasThumb(size_t i) const
    {
        return (i < thumbs.size() && thumbs[i]) || (i < thumbFailed.size() && thumbFailed[i]);
    }
    // Under m: keeps frame i's thumbnail made at px (t without a size: none could be), unless px changed meanwhile.
    void PutThumb(size_t i, uint32_t px, std::shared_ptr<Thumb>&& t)
    {
        if (px != thumbPx) return;
        if (!t->width || !t->height) {
            if (thumbFailed.size() <= i) thumbFailed.resize(i + 1);
            thumbFailed[i] = 1;
            return;
        }
        if (thumbs.size() <= i) thumbs.resize(i + 1);
        thumbBytes += t->bgra.size() * sizeof(uint32_t);
        thumbs[i] = std::move(t);
    }
    // Only a buffer nobody else holds is decoded into again: a frame in the cache (or on screen) is shared.
    void Spare(ImagePtr&& img)
    {
        if (img && img.use_count() == 1 && spare.size() < kMaxSpare) spare.push_back(std::move(img));
    }
};

void Player::Start(const std::wstring& path, const Image& still, HWND notify, UINT message, WPARAM token, uint64_t cacheBudget)
{
    Stop();
    s_ = std::make_shared<State>();
    s_->hwnd = notify;
    s_->message = message;
    s_->token = token;
    s_->format = still.format;
    s_->decoder = still.decoder;
    s_->details = still.details;
    s_->color = still.color;
    s_->fileBytes = still.fileBytes;
    s_->readMs = still.readMs;
    s_->inflateMs = still.inflateMs;
    s_->decodeMs = still.decodeMs;
    s_->uploadMs = still.uploadMs;
    s_->stillType = still.type;
    s_->stillBits = still.bitDepth;
    s_->stillPixels = uint64_t(still.width) * still.height;
    s_->frameCount = still.frameCount;
    std::thread(Run, s_, path, cacheBudget).detach();
}

void Player::Stop()
{
    if (!s_) return;
    {
        std::lock_guard lk(s_->m);
        s_->stop = true;
        s_->ready.clear();
        s_->spare.clear();
    }
    s_->cv.notify_all();
    s_.reset();
}

bool Player::Pop(AnimFrame& f)
{
    if (!s_) return false;
    {
        std::lock_guard lk(s_->m);
        if (s_->ready.empty()) return false;
        f = std::move(s_->ready.front());
        s_->ready.pop_front();
    }
    s_->cv.notify_all();
    return true;
}

void Player::Recycle(ImagePtr&& img)
{
    if (!s_ || !img || img.use_count() != 1) return;
    std::lock_guard lk(s_->m);
    s_->Spare(std::move(img));
}

void Player::Seek(uint32_t frame)
{
    if (!s_) return;
    {
        std::lock_guard lk(s_->m);
        s_->scrub = true;
        size_t at = 0;
        while (at < s_->ready.size() && s_->ready[at].index != frame) ++at;
        if (s_->seekTo < 0 && at < s_->ready.size()) {  // in the queue already: those before it go
            for (; at; --at) {
                s_->Spare(std::move(s_->ready.front().image));
                s_->ready.pop_front();
            }
            s_->Post();
        } else {
            ++s_->generation;
            s_->seekTo = frame;
            for (AnimFrame& f : s_->ready) s_->Spare(std::move(f.image));
            s_->ready.clear();
            s_->wantNotify = true;
        }
    }
    s_->cv.notify_all();
}

void Player::PlayOn()
{
    if (!s_) return;
    std::lock_guard lk(s_->m);
    s_->scrub = false;
}

void Player::WantNotify()
{
    if (!s_) return;
    std::lock_guard lk(s_->m);
    if (!s_->ready.empty()) s_->Post();
    else s_->wantNotify = true;
}

bool Player::FirstDelay(double& ms) const
{
    if (!s_) return false;
    std::lock_guard lk(s_->m);
    ms = s_->firstDelay;
    return ms >= 0;
}

void Player::WantThumbs(uint32_t px, uint32_t focus)
{
    if (!s_) return;
    {
        std::lock_guard lk(s_->m);
        // The row hidden (px 0) keeps those made: they are there when it comes back (the pass goes on making them).
        if (px && px != s_->thumbPx) {
            s_->thumbs.clear();
            s_->thumbFailed.clear();
            s_->thumbBytes = 0;
            ++s_->thumbEpoch;
            s_->thumbPx = px;
        }
        s_->thumbRow = px != 0;
        s_->thumbFocus = focus;
    }
    s_->cv.notify_all();
}

std::shared_ptr<const Thumb> Player::FrameThumb(uint32_t frame) const
{
    if (!s_) return nullptr;
    std::lock_guard lk(s_->m);
    return frame < s_->thumbs.size() ? s_->thumbs[frame] : nullptr;
}

ImagePtr Player::FrameImage(uint32_t frame) const
{
    if (!s_) return nullptr;
    std::lock_guard lk(s_->m);
    if (frame < s_->kept.size()) return s_->kept[frame];
    for (const std::deque<AnimFrame>* q : {&s_->window, &s_->ready})
        for (const AnimFrame& f : *q)
            if (f.index == frame) return f.image;
    return nullptr;
}

uint32_t Player::FrameCount() const
{
    if (!s_) return 0;
    std::lock_guard lk(s_->m);
    return s_->frameCount;
}

uint32_t Player::Loops() const
{
    if (!s_) return 0;
    std::lock_guard lk(s_->m);
    return s_->loops;
}

bool Player::Ended() const
{
    if (!s_) return true;
    std::lock_guard lk(s_->m);
    return s_->ended;
}

std::string Player::Error() const
{
    if (!s_) return {};
    std::lock_guard lk(s_->m);
    return s_->error;
}

// The frames' thumbnails when the frame cache is off (the playback decoder delivers a frame only when it is due):
// once the row has asked for them, a decoder of its own goes through the file once, one frame in memory, and makes
// the ones still missing, the row up or not. Below normal priority, on half the playback's threads and a quarter
// of max-threads at most (on four cores one, at that priority): the frames played come first. Again when the row's
// size changes; not past 256 MB of thumbnails (a very long animation).
void Player::ThumbPass(std::shared_ptr<State> s, std::wstring path, unsigned threads)
{
    constexpr size_t kMaxThumbBytes = size_t(256) << 20;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const unsigned limit = std::max(1u, MaxThreads() / 4);
    SetThreadLimit(limit);
    const std::string name = WideToUtf8(FileNameOf(path));
    uint32_t doneEpoch = ~0u;
    for (;;) {
        uint32_t px = 0, epoch = 0;
        {
            std::unique_lock lk(s->m);
            s->cv.wait(lk, [&] { return s->stop || (s->thumbRow && s->thumbPx && s->thumbEpoch != doneEpoch); });
            if (s->stop) return;
            px = s->thumbPx;
            epoch = s->thumbEpoch;
        }
        const double t0 = NowMs();
        Buffer file;
        std::string err;
        std::unique_ptr<AnimDecoder> dec;
        if (ReadWholeFile(path, file, err)) dec = OpenAnimation(std::move(file), FileNameOf(path), threads, err);
        if (!dec) {
            Log("animation %s: no frame thumbnails ahead (%s)", name.c_str(), err.c_str());
            return;
        }
        // A frame's thumbnail is made while the next one is decoded (two frames in memory, by turns).
        Image frames[2];
        double delay = 0, thumbMs = 0, lastMs = 0;
        uint32_t made = 0, n = 0, pendingAt = 0;
        bool changed = false, full = false;
        std::shared_ptr<Thumb> pendingThumb;
        struct Helper {  // the thumbnail being made: joined before frames go (declared after them)
            std::thread t;
            ~Helper() { if (t.joinable()) t.join(); }
        } pending;
        auto keepPending = [&] {  // false: the size changed meanwhile
            if (!pending.t.joinable()) return true;
            pending.t.join();
            thumbMs += lastMs;
            std::lock_guard lk(s->m);
            if (s->thumbEpoch != epoch) return false;
            s->PutThumb(pendingAt, px, std::move(pendingThumb));
            ++made;
            return true;
        };
        for (;; ++n) {
            {
                std::lock_guard lk(s->m);
                if (s->stop) return;
                if (s->thumbEpoch != epoch) { changed = true; break; }
                if (s->thumbBytes > kMaxThumbBytes) { full = true; break; }
            }
            Image& frame = frames[n & 1];
            if (!dec->Next(frame, delay, err)) break;
            if (!keepPending()) { changed = true; break; }
            {
                std::lock_guard lk(s->m);
                if (s->HasThumb(n)) continue;
            }
            s->Stamp(frame);
            pendingAt = n;
            pending.t = std::thread([&frame, px, &lastMs, &pendingThumb, limit] {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                SetThreadLimit(limit);
                const double t1 = NowMs();
                auto t = std::make_shared<Thumb>();
                bool alpha = false;
                try {
                    MakeThumbnailBGRA(frame, px, t->bgra, t->width, t->height, alpha);
                } catch (...) {
                    t->width = 0;
                }
                if (t->width && t->height) t->serial = NewThumbSerial();
                lastMs = NowMs() - t1;
                pendingThumb = std::move(t);
            });
        }
        if (!changed && !keepPending()) changed = true;
        if (pending.t.joinable()) pending.t.join();
        if (changed) continue;
        doneEpoch = epoch;
        if (full) Log("animation %s: frame thumbnails ahead stopped at %u frames (%.0f MB of them)", name.c_str(), n,
                      double(kMaxThumbBytes) / 1048576.0);
        else Log("animation %s: all %u frame thumbnails in %.0f ms (%u made here, %u threads; %.0f ms of it thumbnails)", name.c_str(),
                 n, NowMs() - t0, made, threads, thumbMs);
    }
}

void Player::Run(std::shared_ptr<State> s, std::wstring path, uint64_t cacheBudget)
{
    const std::string name = WideToUtf8(FileNameOf(path));
    auto finish = [&](const std::string& err) {
        std::lock_guard lk(s->m);
        s->ended = true;
        s->error = err;
        if (!err.empty()) Log("animation %s: %s", name.c_str(), err.c_str());
    };
    // Frame 1 is on screen already; this thread re-reads the file (from the OS cache) and owns its decoder.
    const double t0 = NowMs();
    Buffer file;
    std::string err;
    std::unique_ptr<AnimDecoder> dec;
    // libjxl/libavif workers (and WebP frames decoded side by side): one per 128K pixels, up to half the cores (and
    // MaxThreads). A small animation gets one or two (each dav1d/libjxl worker has its own buffers), 1080p and up get
    // enough to keep up with 30 fps.
    const unsigned maxThreads = std::min(MaxThreads(), std::max(2u, HardwareThreads() / 2));
    const unsigned threads = unsigned(std::clamp<uint64_t>((s->stillPixels + (1u << 17) - 1) >> 17, 1, maxThreads));
    if (ReadWholeFile(path, file, err)) dec = OpenAnimation(std::move(file), FileNameOf(path), threads, err);
    if (!dec) { finish(err.empty() ? "cannot open the animation" : err); return; }
    const size_t frameBytes = std::max<size_t>(1, size_t(dec->width) * dec->height * (dec->srcChannels == 3 ? 4 : dec->srcChannels) *
                                                      BytesPerSample(dec->type));
    // The first loop keeps every frame while they fit the budget (the frame count is known up front except for
    // JPEG XL). Afterwards frames come from the cache and the decoder is closed.
    const size_t budget = CacheBudget(cacheBudget);
    bool caching = budget >= 2 * frameBytes && uint64_t(dec->frameCount) * frameBytes <= budget;
    auto thumbsAhead = [&] { std::thread(ThumbPass, s, path, std::max(1u, std::min(threads / 2, MaxThreads() / 4))).detach(); };  // (the cache does not hold them all)
    if (!caching) thumbsAhead();
    // While the first loop is being cached the decoder runs ahead as far as it can: the queued frames are the
    // cached ones and cost no memory of their own. Otherwise it stops a few frames ahead.
    const size_t queueFrames = std::clamp<size_t>(kQueueBytes / frameBytes, 1, kMaxQueue);
    auto setCapacity = [&](size_t frames) {
        std::lock_guard lk(s->m);
        s->capacity = frames;
    };
    {
        std::lock_guard lk(s->m);
        s->capacity = caching ? budget / frameBytes : queueFrames;
        if (dec->frameCount) s->frameCount = dec->frameCount;
        s->loops = dec->loops;
    }
    bool cacheComplete = false;
    std::vector<AnimFrame> cache;
    size_t cacheBytes = 0;
    std::unique_ptr<FreshBuffers> fresh;
    if (caching) fresh = std::make_unique<FreshBuffers>(frameBytes);
    Log("animation %s: %ux%u, %u frames, %u threads, opened in %.1f ms; frame cache %s (budget %.0f MB)", name.c_str(), dec->width,
        dec->height, dec->frameCount, threads, NowMs() - t0, caching ? "on" : "off: too big", budget / 1048576.0);

    auto keep = [&](const ImagePtr& img, double delay) {
        if (!caching) return;
        cacheBytes += img->TotalBytes();
        if (cacheBytes > budget) {
            caching = false;
            fresh.reset();
            cache.clear();
            cache.shrink_to_fit();
            {
                std::lock_guard lk(s->m);
                s->kept.clear();
                s->kept.shrink_to_fit();
            }
            setCapacity(queueFrames);
            Log("animation %s: frame cache off: more than %.0f MB", name.c_str(), budget / 1048576.0);
            thumbsAhead();
            return;
        }
        cache.push_back(AnimFrame{img, delay, uint32_t(cache.size())});
        std::lock_guard lk(s->m);
        s->kept.push_back(img);
    };
    auto buffer = [&]() -> ImagePtr {
        {
            std::lock_guard lk(s->m);
            if (!s->spare.empty()) {
                ImagePtr img = std::move(s->spare.back());
                s->spare.pop_back();
                return img;
            }
        }
        return fresh ? fresh->Take() : std::make_shared<Image>();
    };

    // A frame's thumbnail (WantThumbs), when it has none yet. Only read: the frame may be on screen already.
    auto thumbFor = [&](const ImagePtr& img, uint32_t index) {
        uint32_t px = 0;
        {
            std::lock_guard lk(s->m);
            px = s->thumbPx;
            if (!s->thumbRow || !px || !img || s->HasThumb(index)) return;
        }
        auto t = std::make_shared<Thumb>();
        bool alpha = false;
        try {
            MakeThumbnailBGRA(*img, px, t->bgra, t->width, t->height, alpha);
        } catch (...) {
            t->width = 0;
        }
        if (t->width && t->height) t->serial = NewThumbSerial();
        std::lock_guard lk(s->m);
        s->PutThumb(index, px, std::move(t));
    };
    // Under s->m: the cached frame nearest the focus with no thumbnail yet, -1 none.
    auto idleThumb = [&]() -> int64_t {
        if (!s->thumbRow || !s->thumbPx || cache.empty()) return -1;
        const int64_t n = int64_t(cache.size()), f = std::min<int64_t>(s->thumbFocus, n - 1);
        for (int64_t d = 0; d < n; ++d)
            for (const int64_t j : {f + d, f - d})
                if (j >= 0 && j < n && !s->HasThumb(size_t(j))) return j;
        return -1;
    };

    // A file that is not cached whole: the frames decoded last, one after the other up to the decoder's place, so that a
    // step among them (the wheel over the row of frames, a step back) is there at once. While it plays, those queued and
    // a few before them; once it is stepped through, as many as half the cache's budget holds.
    std::deque<AnimFrame>& window = s->window;  // (only this thread changes it)
    const size_t playWindow = frameBytes <= kQueueBytes / 2 ? queueFrames + 3 : 1;
    auto windowFrames = [&] {
        std::lock_guard lk(s->m);
        return s->scrub ? std::max(playWindow, budget / 2 / frameBytes) : playWindow;
    };
    auto trimWindow = [&](size_t most) {
        if (window.size() <= most) return;
        std::lock_guard lk(s->m);
        while (window.size() > most) {
            s->Spare(std::move(window.front().image));
            window.pop_front();
        }
    };

    bool firstPass = true;  // frame 0 is the still image already on screen: not queued the first time
    uint32_t next = 0;      // frame to deliver next
    uint32_t pos = 0;       // frames the decoder has produced since it was opened or rewound
    for (;;) {
        uint32_t gen = 0;
        int64_t seek = -1, thumbAt = -1;
        {
            std::unique_lock lk(s->m);
            s->cv.wait(lk, [&] {
                if (s->stop || s->seekTo >= 0 || s->ready.size() < s->capacity) return true;
                thumbAt = idleThumb();  // nothing to decode: a cached frame's thumbnail
                return thumbAt >= 0;
            });
            if (s->stop) return;
            if (s->seekTo >= 0 || s->ready.size() < s->capacity) {
                thumbAt = -1;
                gen = s->generation;
                seek = s->seekTo;
                s->seekTo = -1;
            }
        }
        if (thumbAt >= 0) {
            const ImagePtr img = cache[size_t(thumbAt)].image;
            thumbFor(img, uint32_t(thumbAt));
            continue;
        }
        if (seek >= 0) {
            firstPass = false;
            next = cacheComplete && uint64_t(seek) >= cache.size() ? 0 : uint32_t(seek);
        }
        AnimFrame out;
        if (next < cache.size()) {  // in the cache: nothing to decode
            out = cache[next];
        } else if (!window.empty() && next >= window.front().index && next <= window.back().index) {  // decoded a moment ago
            out = window[next - window.front().index];
        } else {
            // No random access in these formats: rewind to go back, decode and skip to go forward.
            std::string e;
            if (pos > next) {
                if (!dec->Rewind(e)) { finish(e); return; }
                pos = 0;
            }
            ImagePtr img = buffer();
            double delay = 0;
            bool end = false, restart = false;
            const size_t most = windowFrames();
            for (;;) {
                if (!dec->Next(*img, delay, e)) { end = true; break; }
                s->Stamp(*img);
                const uint32_t i = pos++;
                keep(img, delay);
                const bool stays = !caching && next - i < most;  // (the others on the way to next would be gone by then)
                if (stays) {
                    if (!window.empty() && window.back().index + 1 != i) trimWindow(0);  // (decoded again from the start)
                    {
                        std::lock_guard lk(s->m);
                        window.push_back(AnimFrame{img, delay, i});
                    }
                    trimWindow(most);
                }
                if (i == next) break;
                if (caching || stays) img = buffer();  // the skipped frame stays in the cache, or the window
                std::lock_guard lk(s->m);
                if (s->stop) return;
                if (s->seekTo >= 0) { restart = true; break; }  // a newer seek: start over
            }
            if (restart) {
                std::lock_guard lk(s->m);
                s->Spare(std::move(img));
                continue;
            }
            if (end) {
                if (pos == 0) { finish(e.empty() ? "no frames" : e); return; }
                if (!e.empty()) Log("animation %s: %s at frame %u; looping the frames before it", name.c_str(), e.c_str(), pos + 1);
                {
                    std::lock_guard lk(s->m);
                    s->frameCount = pos;
                    s->Spare(std::move(img));
                }
                if (pos == 1) { finish({}); return; }  // a single frame: nothing to play
                if (caching) {
                    cacheComplete = true;
                    fresh.reset();
                    dec.reset();  // frees the decoder's buffers and the file
                    setCapacity(queueFrames);
                    Log("animation %s: all %u frames cached (%.0f MB), later loops are not decoded", name.c_str(), pos, cacheBytes / 1048576.0);
                } else {
                    if (!dec->Rewind(e)) { finish(e); return; }
                    pos = 0;
                }
                next = 0;  // the end of a loop, or a seek beyond the last frame: frame 1
                firstPass = false;
                continue;
            }
            out = AnimFrame{std::move(img), delay, next};
        }
        const uint32_t i = next;
        next = cacheComplete && next + 1 == cache.size() ? 0 : next + 1;
        thumbFor(out.image, i);
        if (firstPass && i == 0) {
            const bool still = dec && dec->firstIsStill;
            {
                std::lock_guard lk(s->m);
                s->firstDelay = still ? out.delayMs : 0;
                if (still) s->Spare(std::move(out.image));  // kept only if not cached
            }
            s->Post();
            if (still) continue;
        }
        std::lock_guard lk(s->m);
        if (s->stop) return;
        if (gen != s->generation) {
            s->Spare(std::move(out.image));
            continue;
        }
        s->ready.push_back(std::move(out));
        if (s->wantNotify) {
            s->wantNotify = false;
            s->Post();
        }
    }
}

void FrameClock::Arm(double dueMs, WPARAM token)
{
    if (!timer_) {
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer_) timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        if (!timer_) return;
        std::thread([t = timer_, h = hwnd_, m = message_, tok = &token_] {
            while (WaitForSingleObject(t, INFINITE) == WAIT_OBJECT_0) PostMessageW(h, m, tok->load(), 0);
        }).detach();
    }
    token_ = token;
    LARGE_INTEGER due;
    due.QuadPart = -std::max<int64_t>(1, int64_t((dueMs - NowMs()) * 10000.0));  // relative, 100 ns units
    SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE);
}

void FrameClock::Cancel()
{
    if (timer_) CancelWaitableTimer(timer_);
}

} // namespace deneb
