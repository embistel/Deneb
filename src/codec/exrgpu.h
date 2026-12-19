#pragma once
// OpenEXR with the integrated GPU (codec/exrgpu.cpp), for a scanline image of half samples: tinyexr decodes its blocks
// on the CPU's threads (codec/exr.cpp) and their rows' halves go straight into buffers the GPU reads where they are
// (an integrated GPU shares the computer's memory); the GPU turns each stripe of rows into RGBA floats as soon as its
// blocks are in, while the CPU decodes those below, and writes them into a buffer the image keeps mapped. Bit for bit
// tinyexr's floats. A decode's buffers are kept 15 s for the next.
#include "image.h"

#include <cstdint>
#include <memory>
#include <string>

namespace deneb::exrgpu {

enum class State { NotStarted, Starting, Ready, Unavailable };

// Idempotent: finds an integrated GPU with unified memory (igpu_device.h) and makes its shader, on a thread of its
// own. Started with the viewer's GPU decoders, when the folder holds OpenEXR files.
void StartInit();
State GetState();
// True once ready; false when unavailable or still starting after ms.
bool WaitReady(int ms);
// "Intel(R) UHD Graphics: ready in 40 ms; 12 decoded, 0 failed, ..." or why not.
std::string StatusText();

inline constexpr const char* kDecoderName = "tinyexr + iGPU";
// Smaller images are left to tinyexr alone.
inline constexpr uint64_t kMinPixels = 2'000'000;
// The pixels, RGBA floats (16 bytes a pixel), in one buffer: up to 2 GB (134 MP).
inline constexpr uint64_t kMaxBytes = uint64_t(1) << 31;

enum class Result {
    Done,      // what was asked is done
    Declined,  // not now (not ready, busy past waitMs, no room in the GPU's memory budget): why; nothing held
    Failed,    // the GPU's part failed: why; nothing held (the file is to be decoded again without it)
};

// Whether a buffer for a pixels' bytes is kept from an earlier decode (a new one costs tens of ms, its memory cleared).
bool PixelsKept(uint64_t bytes);

// One image's rows on their way through the GPU.
class Rows {
public:
    Rows();
    ~Rows();
    Rows(const Rows&) = delete;
    Rows& operator=(const Rows&) = delete;

    // Claims the GPU (waitMs: how long to wait while it decodes another file; -1 as long as it takes, 0 not at all)
    // and buffers for a width x height image whose blocks hold blockLines rows, of channels 1 (gray: its channel in all
    // four, as tinyexr's LoadEXR has it), 3 (R, G, B: alpha 1) or 4 (R, G, B, A).
    Result Begin(uint32_t width, uint32_t height, int channels, uint32_t blockLines, int waitMs, std::string& why);
    // n rows from the image's row first: channel k's halves of row first + r at ch[k] + r * width * 2. Rows outside the
    // image are left. From any thread, once Begin is Done.
    void Put(const uint8_t* const* ch, int first, int n);
    // After the last Put: rows none gave are zeros (alpha 1 for RGB, as tinyexr's new planes and LoadEXR leave them),
    // and out the image (RGBA floats in a buffer it keeps mapped). Failed (a row came again after its stripe went to
    // the GPU, or the GPU's part failed): why, out untouched.
    Result Finish(Image& out, std::string& why);
    // Lets go of everything (the decode failed).
    void Abort();

private:
    struct Job;
    std::unique_ptr<Job> j_;
};

} // namespace deneb::exrgpu
