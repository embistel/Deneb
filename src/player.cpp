#include "player.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <vector>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace deneb {

namespace {
// Decoded frames waiting to be shown: at most 3, fewer for big canvases (memory stays a few frames).
constexpr size_t kQueueBytes = size_t(64) << 20;
constexpr size_t kMaxQueue = 3;
constexpr size_t kMaxSpare = 2;
}

struct Player::State {
    std::mutex m;
    std::condition_variable cv;
    bool stop = false;
    std::deque<AnimFrame> ready;
    std::vector<ImagePtr> spare;       // buffers to decode into again
    size_t capacity = 2;
    uint32_t generation = 0;           // bumped by Seek: frames decoded before it are dropped
    int64_t seekTo = -1;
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

    void Post() const
    {
        if (hwnd) PostMessageW(hwnd, message, token, 0);
    }
    void Spare(ImagePtr&& img)
    {
        if (img && spare.size() < kMaxSpare) spare.push_back(std::move(img));
    }
};

void Player::Start(const std::wstring& path, const Image& still, HWND notify, UINT message, WPARAM token)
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
    std::thread(Run, s_, path).detach();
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
        ++s_->generation;
        s_->seekTo = frame;
        for (AnimFrame& f : s_->ready) s_->Spare(std::move(f.image));
        s_->ready.clear();
        s_->wantNotify = true;
    }
    s_->cv.notify_all();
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

void Player::Run(std::shared_ptr<State> s, std::wstring path)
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
    // libjxl/libavif workers: one per 128K pixels, up to half the cores. A small animation gets one or two
    // (each dav1d/libjxl worker has its own buffers), 1080p and up get enough to keep up with 30 fps.
    const unsigned maxThreads = std::max(2u, HardwareThreads() / 2);
    const unsigned threads = unsigned(std::clamp<uint64_t>((s->stillPixels + (1u << 17) - 1) >> 17, 1, maxThreads));
    if (ReadWholeFile(path, file, err)) dec = OpenAnimation(std::move(file), FileNameOf(path), threads, err);
    if (!dec) { finish(err.empty() ? "cannot open the animation" : err); return; }
    {
        const size_t frameBytes = std::max<size_t>(1, size_t(dec->width) * dec->height * (dec->srcChannels == 3 ? 4 : dec->srcChannels) *
                                                          BytesPerSample(dec->type));
        std::lock_guard lk(s->m);
        s->capacity = std::clamp<size_t>(kQueueBytes / frameBytes, 1, kMaxQueue);
        if (dec->frameCount) s->frameCount = dec->frameCount;
        s->loops = dec->loops;
    }
    Log("animation %s: %ux%u, %u frames, %u threads, opened in %.1f ms", name.c_str(), dec->width, dec->height, dec->frameCount, threads,
        NowMs() - t0);

    bool firstPass = true;  // frame 0 is the still image already on screen: not queued on the first pass
    uint32_t index = 0;
    for (;;) {
        uint32_t gen = 0;
        int64_t seek = -1;
        ImagePtr img;
        {
            std::unique_lock lk(s->m);
            s->cv.wait(lk, [&] { return s->stop || s->seekTo >= 0 || s->ready.size() < s->capacity; });
            if (s->stop) return;
            gen = s->generation;
            seek = s->seekTo;
            s->seekTo = -1;
            if (!s->spare.empty()) {
                img = std::move(s->spare.back());
                s->spare.pop_back();
            }
        }
        if (!img) img = std::make_shared<Image>();
        std::string e;
        double delay = 0;
        if (seek >= 0) {
            // No random access in these formats: decode from the start up to the frame before the target, into
            // the target's own buffer (decoders keep their canvas internally, so no extra frame is held).
            firstPass = false;
            if (!dec->Rewind(e)) { finish(e); return; }
            index = 0;
            while (index < uint32_t(seek) && dec->Next(*img, delay, e)) {
                ++index;
                std::lock_guard lk(s->m);
                if (s->stop || s->seekTo >= 0) break;
            }
            if (index < uint32_t(seek)) {
                std::lock_guard lk(s->m);
                if (s->stop) return;
                if (s->seekTo >= 0) { s->Spare(std::move(img)); continue; }  // a newer seek: start over
                if (!dec->Rewind(e)) { finish(e); return; }
                index = 0;  // target beyond the end: show frame 1
            }
        }
        if (!dec->Next(*img, delay, e)) {
            if (index == 0) { finish(e.empty() ? "no frames" : e); return; }
            if (!e.empty()) Log("animation %s: %s at frame %u; looping the frames before it", name.c_str(), e.c_str(), index + 1);
            {
                std::lock_guard lk(s->m);
                s->frameCount = index;
                s->Spare(std::move(img));
            }
            if (index == 1) { finish({}); return; }  // a single frame: nothing to play
            if (!dec->Rewind(e)) { finish(e); return; }
            index = 0;
            firstPass = false;
            continue;
        }
        Image& f = *img;
        f.format = s->format;
        f.decoder = s->decoder;
        f.details = s->details;
        f.color = s->color;
        f.fileBytes = s->fileBytes;
        f.readMs = s->readMs;
        f.inflateMs = s->inflateMs;
        f.decodeMs = s->decodeMs;
        f.uploadMs = s->uploadMs;
        f.animated = true;
        // Frame 1 may have had its bit depth narrowed (12-bit data in 16 bits): keep the same display range.
        if (f.type == s->stillType && s->stillBits < f.bitDepth) f.bitDepth = s->stillBits;
        const uint32_t i = index++;
        if (firstPass && i == 0) {
            const bool still = dec->firstIsStill;
            {
                std::lock_guard lk(s->m);
                s->firstDelay = still ? delay : 0;
                if (still) s->Spare(std::move(img));
            }
            s->Post();
            if (still) continue;
        }
        std::lock_guard lk(s->m);
        if (s->stop) return;
        if (gen != s->generation) {
            s->Spare(std::move(img));
            continue;
        }
        s->ready.push_back(AnimFrame{std::move(img), delay, i});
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
