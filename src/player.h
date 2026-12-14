#pragma once
// Animation playback. Frame 1 comes from the normal (cached, prefetched) decode; a Player re-reads the file and
// decodes the following frames on its own thread into a small ring of buffers. A FrameClock posts a message
// when the next frame is due, and the window uploads it into one reusable texture.
#include "codec/anim.h"

#include <windows.h>

#include <atomic>
#include <memory>
#include <string>
#include <thread>

namespace deneb {

struct Thumb;

struct AnimFrame {
    ImagePtr image;
    double delayMs = 0;
    uint32_t index = 0;       // 0-based frame number
};

class Player {
public:
    Player() = default;
    ~Player() { Stop(); }
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    // Starts decoding path's animation. `still` is frame 1 as shown (its metadata and bit depth are copied to every
    // frame). message is posted to notify (wParam = token) when the first frame's display time becomes known and
    // when a frame arrives while the window waits for one (WantNotify).
    void Start(const std::wstring& path, const Image& still, HWND notify, UINT message, WPARAM token);
    // Never blocks: the thread finishes the frame it is decoding and exits on its own.
    void Stop();
    bool Active() const { return s_ != nullptr; }

    bool Pop(AnimFrame& f);              // next decoded frame, if one is ready
    void Recycle(ImagePtr&& img);        // a frame the window no longer shows (reused when nobody else holds it)
    void Seek(uint32_t frame);           // drop queued frames; the next one popped is `frame`
    void WantNotify();                   // post the message as soon as a frame is ready
    bool FirstDelay(double& ms) const;   // display time of the still frame, once the thread knows it
    uint32_t FrameCount() const;         // 0 until known
    // Thumbnails of the frames, for the window's row of frames: px 0 none; else each frame decoded (or taken from the
    // frame cache) gets one of px, and while the thread has nothing else to do the cached frames nearest focus. The
    // file is never decoded again for them: a frame not decoded yet has none.
    void WantThumbs(uint32_t px, uint32_t focus);
    std::shared_ptr<const Thumb> FrameThumb(uint32_t frame) const;
    uint32_t Loops() const;
    bool Ended() const;                  // the thread stopped (single frame or an error)
    std::string Error() const;

private:
    struct State;
    static void Run(std::shared_ptr<State> s, std::wstring path);
    std::shared_ptr<State> s_;
};

// One-shot high-resolution timer that posts a message to a window when it fires. The waiter thread and the
// timer are created on first use (never at start-up).
class FrameClock {
public:
    void Init(HWND hwnd, UINT message) { hwnd_ = hwnd; message_ = message; }
    void Arm(double dueMs, WPARAM token);  // dueMs on the NowMs() clock
    void Cancel();

private:
    HWND hwnd_ = nullptr;
    UINT message_ = 0;
    HANDLE timer_ = nullptr;
    std::atomic<WPARAM> token_{0};
};

} // namespace deneb
