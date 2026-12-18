#pragma once
// AVIF stills decoded on the integrated GPU (codec/avifgpu.cpp): the AV1 picture by the GPU's video block, through
// Windows' AV1 decoder (the AV1 Video Extension's Media Foundation transform, on a Direct3D 11 device of the GPU), then
// made into RGBA by a compute pass as libavif makes it through libyuv, the same pixels, into a buffer the image keeps
// mapped (an integrated GPU shares the computer's memory: no pixel is copied). The CPU only hands the file over: it is
// free for another file meanwhile.
#include "image.h"

#include <cstdint>
#include <string>

namespace deneb::avifgpu {

enum class State { NotStarted, Starting, Ready, Unavailable };

// Idempotent: finds an integrated GPU with unified memory whose video block decodes AV1, and Windows' AV1 decoder for
// it, on a thread of its own. Started after the viewer's first frame, when the folder holds AVIF files.
void StartInit();
State GetState();
// True once ready; false when unavailable or still starting after ms.
bool WaitReady(int ms);
// "Intel(R) UHD Graphics, AV1 decoder (AV1VideoExtension): ready in 80 ms; 12 decoded, ..." or why not.
std::string StatusText();

inline constexpr const char* kDecoderName = "AV1 decoder (iGPU)";
// Smaller images are left to the CPU: as fast there.
inline constexpr uint64_t kMinPixels = 2'000'000;
// The largest picture its decoder is asked for (Intel's AV1 decoder: 16384 x 16384).
inline constexpr uint32_t kMaxSide = 16384;

// libyuv's fixed-point constants for the picture's matrix and range (YuvPixel's), as libavif picks them: the pixels
// are made with these.
struct Yuv {
    int yg, yb, ub, ug, vg, vr;
};

// Decodes the primary item of an AVIF that libavif parsed as one the GPU takes (avif.cpp: one 8-bit 4:2:0 AV1 picture
// of width x height, without alpha, crop or a grid), its pixels made with k, into out as RGBA (orientation not applied,
// out.decoder kDecoderName). waitMs: how long to wait while the GPU decodes another file (-1: as long as it takes, 0:
// not at all). False, with err, when it does not decode it now: not ready, busy, out of the GPU's memory budget, a
// stream its decoder does not take, or a failure (the decoder is then made again).
bool Decode(const uint8_t* data, size_t size, uint32_t width, uint32_t height, const Yuv& k, Image& out, std::string& err,
            int waitMs);

// The image on screen, an AVIF, from the moment its decode is asked for (its file still being read) until it is done:
// meanwhile a neighbour read ahead (Decode with waitMs 0) leaves the GPU to it. Unclaim: this thread's claim given up
// early (the image is not one for the GPU, or goes to the CPU).
class ScreenClaim {
public:
    explicit ScreenClaim(bool on);
    ~ScreenClaim();
    ScreenClaim(const ScreenClaim&) = delete;
    ScreenClaim& operator=(const ScreenClaim&) = delete;
    void Release();
private:
    bool on_;
};
void Unclaim();

// Which takes the image on screen, an AVIF the GPU takes: the faster in this power state, learned from the images on
// screen each one decoded (the median time a million pixels of its last 8, once it has 3; the CPU, then the GPU, tried
// until then). Now and then the other one, so that its time stays up to date. A neighbour read ahead goes to the GPU
// whenever it is free, whichever this is: the two then decode side by side.
enum class Decoder { Gpu, Cpu };
Decoder ForScreen(std::string* why = nullptr);  // why: "the faster in ac.balanced" ...
// The image on screen, decoded by d in ms (ms 0: none, forgotten). Noted only after ForScreen on this thread.
void ScreenDecodeDone(Decoder d, double ms, double mpix);

} // namespace deneb::avifgpu
