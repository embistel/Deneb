#pragma once
// HEIC stills decoded on the integrated GPU (codec/heifgpu.cpp): each HEVC picture of the image (a grid's tiles, or the
// one picture) by the GPU's video block, through Windows' HEVC decoder (the HEVC Video Extension's Media Foundation
// transform, on a Direct3D 11 device of the GPU), its planes put together on the GPU, then made into RGBA by a compute
// pass as codec/yuv420.h makes them on the CPU (libyuv, bilinear chroma: the same pixels), turned as irot / imir say,
// into a buffer the image keeps mapped (an integrated GPU shares the computer's memory: no pixel is copied). The CPU
// only hands the file over: it is free for another file meanwhile.
#include "codec/yuv420.h"
#include "image.h"

#include <cstdint>
#include <string>
#include <vector>

namespace deneb::heifgpu {

enum class State { NotStarted, Starting, Ready, Unavailable };

// Idempotent: finds an integrated GPU with unified memory whose video block decodes HEVC Main, and Windows' HEVC
// decoder for it, on a thread of its own. Started after the viewer's first frame, when the folder holds HEIC files.
void StartInit();
State GetState();
// True once ready; false when unavailable or still starting after ms.
bool WaitReady(int ms);
// "Intel(R) UHD Graphics, HEVC decoder (HEVCVideoExtension): ready in 80 ms; 12 decoded, ..." or why not.
std::string StatusText();

inline constexpr const char* kDecoderName = "HEVC decoder (iGPU)";
// Smaller images are left to the CPU: as fast there.
inline constexpr uint64_t kMinPixels = 2'000'000;
// The largest image across or high: its planes are put together in textures (Direct3D 11's limit).
inline constexpr uint32_t kMaxSide = 16384;

// The primary image of an 8-bit 4:2:0 HEIC without alpha or crop, as libheif parsed it (codec/heif.cpp).
struct Picture {
    uint32_t width = 0, height = 0;                    // the image (a grid's output size), before it is turned
    uint32_t cols = 1, rows = 1, tileW = 0, tileH = 0;  // its pictures: a grid of cols x rows, or 1 x 1
    std::vector<uint32_t> items;                       // their items, row by row
    int orientation = 1;                               // irot and imir as one EXIF orientation, applied in the pass
    int matrix = -1;                                   // the colr box's matrix (H.273), -1: none (then the stream's)
    bool fullRange = false;                            // and its range
};

// Decodes p from the file (data, size) into out as RGBA, turned (out.decoder kDecoderName). waitMs: how long to wait
// while the GPU decodes another file (-1: as long as it takes, 0: not at all). False, with err, when it does not decode
// it now: not ready, busy, out of the GPU's memory budget, a stream its decoder does not take or whose matrix libyuv
// has no constants for, or a failure (the decoder is then made again).
bool Decode(const uint8_t* data, size_t size, const Picture& p, Image& out, std::string& err, int waitMs);

// The image on screen, a HEIC, from the moment its decode is asked for (its file still being read) until it is done:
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

// Which takes the image on screen, a HEIC the GPU takes: the faster in this power state, learned from the images on
// screen each one decoded (the median time a million pixels of its last 8, once it has 3; the CPU, then the GPU, tried
// until then). Now and then the other one, so that its time stays up to date. A neighbour read ahead goes to the GPU
// whenever it is free, whichever this is: the two then decode side by side.
enum class Decoder { Gpu, Cpu };
Decoder ForScreen(std::string* why = nullptr);  // why: "the faster in ac.balanced" ...
// The image on screen, decoded by d in ms (ms 0: none, forgotten). Noted only after ForScreen on this thread.
void ScreenDecodeDone(Decoder d, double ms, double mpix);

} // namespace deneb::heifgpu
