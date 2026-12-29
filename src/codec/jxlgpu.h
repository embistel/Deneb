#pragma once
// JPEG XL's last steps on the integrated GPU, band by band while libjxl still decodes the rest (codec/jxlgpu.cpp): a
// losslessly recompressed JPEG made into pixels as libjpeg-turbo makes the original JPEG's, a lossy (XYB) image made
// into 8-bit sRGB. The pixels are a buffer the image keeps mapped (an integrated GPU shares the computer's memory).
#include "image.h"

#include <cstdint>
#include <memory>
#include <string>

namespace deneb::jxlgpu {

enum class State { NotStarted, Starting, Ready, Unavailable };

// Idempotent: finds an integrated GPU with unified memory (igpu_device.h) and makes its shaders, on a thread of its
// own. Started with the viewer's GPU decoders, when the folder holds JPEG XL files.
void StartInit();
State GetState();
// True once ready; false when unavailable or still starting after ms.
bool WaitReady(int ms);
// "Intel(R) UHD Graphics: ready in 41 ms; 12 decoded (8 JPEG, 4 lossy), 0 failed, ..." or why not.
std::string StatusText();

inline constexpr const char* kDecoderName = "libjxl + iGPU";
// Smaller images are left to libjxl alone.
inline constexpr uint64_t kMinPixels = 8'000'000;
// Larger ones too: the pixels are one buffer, and a D3D11 buffer ends below 4 GB.
inline constexpr uint64_t kMaxPixels = 1'000'000'000;
// kMaxPixels, or 134 MP (2^27) once a driver has refused the views of a larger buffer (Uav in jxlgpu.cpp).
uint64_t MaxPixels();
// A lossy image is shared with the GPU on this many CPU threads at most: on more, libjxl alone is as fast or faster
// since it is compiled by clang-cl (i5-10400 with UHD 630, 24 MP: 192 -> 159 ms on 4 threads, 124 -> 137 on 6,
// 97 -> 116 on 12). A recompressed JPEG gains on any number.
inline constexpr unsigned kLossyThreads = 4;

// One JPEG XL decode that the GPU may take part in: an 8-bit colour image of width x height with no orientation to
// apply, kMinPixels to MaxPixels(). Made on the thread that calls libjxl, before the decoder's first
// JxlDecoderProcessInput, and destroyed after the decoder (the hooks are this thread's while it lives). Active() when
// the GPU is ready. A frame goes to the GPU only when it is one of the two kinds and the GPU is free within waitMs
// (another decode has it: -1 waits as long as it takes, 0 not at all); otherwise libjxl decodes it to pixels itself,
// as without this.
class Hybrid {
public:
    Hybrid(uint32_t width, uint32_t height, int waitMs);
    ~Hybrid();
    Hybrid(const Hybrid&) = delete;
    Hybrid& operator=(const Hybrid&) = delete;
    bool Active() const { return run_ != nullptr; }
    // At libjxl's JPEG reconstruction event: the buffer to give JxlDecoderSetJPEGBuffer when the JPEG's coefficients
    // go to the GPU (libjxl then writes no JPEG), else null (no buffer: libjxl decodes the pixels).
    uint8_t* JpegSink(size_t& size);
    // After libjxl's JXL_DEC_FULL_IMAGE: when the GPU took the frame, its pixels into out (Shape and the size given
    // already, by Allocate); otherwise libjxl wrote them into out and nothing changes. False with err when the GPU's
    // part failed.
    bool Finish(Image& out, std::string& err);
    // A frame went to the GPU or was turned away at libjxl's frame set-up: a failed decode is to be done again
    // without the GPU (else the failure is libjxl's, the file's).
    bool Engaged() const;
    // "JPEG" or "lossy": what the GPU made (after Finish), "" when nothing.
    const char* Kind() const;
    // Why the GPU's part failed or was turned away ("" when it did not).
    std::string Why() const;
private:
    struct Run;
    std::unique_ptr<Run> run_;
};

} // namespace deneb::jxlgpu
