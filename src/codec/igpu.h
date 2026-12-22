#pragma once
// JPEG decoding on the integrated GPU's hardware JPEG engine (the MJPEG decoder of its video block, through Media
// Foundation), into a buffer the CPU reads in place: an integrated GPU shares the computer's memory, so its pixels
// are the image's pixels, never copied (codec/igpu.cpp). Started after the viewer's first frame, as CUDA is.
#include "image.h"

#include <string>

namespace deneb::igpu {

enum class State { NotStarted, Starting, Ready, Unavailable };

// Idempotent: finds an integrated GPU with unified memory and a hardware MJPEG decoder, on a thread of its own, and
// decodes warmFile on it (the photo on screen: the decoder set up for the size of its neighbours; else a small JPEG
// made for it), as the engine's first decode is slow.
void StartInit(const std::wstring& warmFile = {});
State GetState();
// True once ready; false when unavailable or still starting after ms.
bool WaitReady(int ms);
// "Intel(R) UHD Graphics, its JPEG engine (Intel(R) Hardware M-JPEG Decoder MFT): ready in 236 ms, ..." or why not.
std::string StatusText();

// Decodes a JPEG the engine takes (jpeg.cpp's JpegIgpuWhyNot empty) into out: gray, or RGB as RGBA, as DecodeJpeg
// does (no orientation applied, out.decoder kDecoderName). waitMs: how long to wait while the engine decodes another
// file (-1: as long as it takes). False, with err, when it does not decode it now: not ready, busy, out of the GPU's
// memory budget, or a failure (the engine is then made again, on another thread).
bool Decode(const uint8_t* data, size_t size, Image& out, std::string& err, int waitMs);
// Many small JPEGs of one size and kind, a TIFF's tiles, one after another through the engine without waiting for each. Has
// the engine from its making to its end (Ok() false when it is in use or not ready), on the thread that made it.
class Tiles {
public:
    Tiles(uint32_t w, uint32_t h, bool gray, bool v2);  // v2: 4:2:0 (else 4:2:2)
    ~Tiles();
    Tiles(const Tiles&) = delete;
    Tiles& operator=(const Tiles&) = delete;
    bool Ok() const { return ok_; }
    // count whole JPEGs: their pixels one after another, rows packed (gray, or RGBA), there until the next call. Null:
    // not decoded (err).
    const uint8_t* Decode(const uint8_t* const* data, const size_t* sizes, uint32_t count, std::string& err);
private:
    uint32_t w_, h_;
    bool gray_, v2_, ok_ = false;
};
inline constexpr const char* kDecoderName = "JPEG engine (iGPU)";

// The image on screen, a JPEG, from the moment its decode is asked for (its file still being read) until it is done:
// meanwhile a neighbour read ahead (Decode with waitMs 0) leaves the engine to it. Its file is often read later than
// a smaller neighbour's, which would otherwise take the engine first. Unclaim: this thread's claim given up early
// (the image is not one for the engine).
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

// Which decoder takes the image on screen, a JPEG the engine takes (nvjpeg: nvJPEG would take it too): the fastest in
// this power state, learned from the images on screen each one decoded (the median time a million pixels of its last
// 8, once it has 3; each one is tried until then, the engine first where nvJPEG would decode it, else the CPU). Now
// and then another, the one tried longest ago, so that its time stays up to date.
enum class Decoder { Engine, Nvjpeg, Cpu };
Decoder ForScreen(bool nvjpeg, std::string* why = nullptr);  // why: "the fastest in ac.balanced" ...
// The image on screen being decoded on this thread (ScreenDecodeBegins, before ForScreen), and by which decoder in the
// end, in ms (ScreenDecodeDone: the one that decoded it, ForScreen's or another when that one was busy; ms 0: none,
// forgotten). Only a decode begun so is noted.
void ScreenDecodeBegins();
void ScreenDecodeDone(Decoder d, double ms, double mpix);

} // namespace deneb::igpu
