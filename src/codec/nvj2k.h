#pragma once
// Optional GPU JPEG 2000 / HTJ2K codec (NVIDIA nvJPEG2000, delay-loaded). One CUDA session: the decoder, serialised, and
// the encoder Save uses for .jph (it can read the pixels Deneb's compute shader left in GPU memory), a few images at once.
#include "image.h"

#include <atomic>
#include <string>

struct ID3D11Buffer;
struct ID3D11DeviceContext;

namespace deneb::nvj2k {

enum class State { NotStarted, Initializing, Ready, Unavailable };

bool Compiled();                 // built with nvJPEG2000 support
void StartInit();                // idempotent; initialises CUDA + nvJPEG2000 on a background thread
State GetState();
bool WaitReady(double timeoutMs); // true when Ready
State WaitSettled(double timeoutMs); // until Ready or Unavailable, started yet or not (the app starts it)
// Whether a start can be expected to succeed, from files only (CUDA is not started): built with nvJPEG2000,
// nvjpeg2k_0.dll found, and NVIDIA's CUDA driver (nvcuda.dll) in System32.
bool Expected();
double InitMs();
std::string StatusText();        // "RTX 3090 (init 180 ms)" or why it is unavailable

struct StreamInfo {
    uint32_t width = 0, height = 0, components = 0, precision = 0;
    bool sameSize = true, anySigned = false;
};

// Decodes a JP2/JPH file or a raw codestream. `abandon` (optional) is checked between stages: when it
// turns true the decode stops early and returns false with err empty. wait false: while the GPU decodes another image,
// returns false at once with err kBusy (a page read in the background: the CPU takes it).
bool Decode(const uint8_t* data, size_t size, Image& out, std::string& err, const std::atomic<bool>* abandon = nullptr,
            bool wait = true);
// A TIFF's JPEG 2000 tiles, one at a time on each of several lanes (a decode state, a CUDA stream and buffers each), side
// by side on the GPU. One file at a time has them: TileLanes locks them all (Ok() false when they are in use). Decode is
// called by one thread a lane.
inline constexpr int kTileLanes = 12;
class TileLanes {
public:
    TileLanes();
    ~TileLanes();
    TileLanes(const TileLanes&) = delete;
    TileLanes& operator=(const TileLanes&) = delete;
    bool Ok() const { return ok_; }
    // A codestream (or JP2 file) of w x h, channels unsigned components of 8 or 9 to 16 bits (bytes a sample 1 or 2):
    // its pixels interleaved, rows packed, there until the lane's next. Null: not one it decodes, or a failure (err).
    const uint8_t* Decode(int lane, const uint8_t* data, size_t size, uint32_t w, uint32_t h, uint32_t channels, uint32_t bytes,
                          std::string& err);
private:
    bool ok_ = false;
};
inline constexpr const char* kBusy = "the GPU was decoding another image";

// ---- encoder: lossless HTJ2K .jph with Luciora's settings (reversible 5/3, 64x64 code blocks, RPCL, up to
// 5 levels, 4096x4096 tiles). Only a session that is Ready ever encodes: this never starts CUDA itself.
struct JphEncodeOptions {
    uint32_t tileSize = 4096;
    int repeat = 1;                     // benchmark: encode this many times, keep the last bitstream
    double uploadMs = 0;                // out: host pixels -> GPU
    double gpuMs = 0;                   // out: the last encode without its download
    double firstMs = 0, bestMs = 0;     // out: one encode, the bitstream download included
};
bool EncodeReady();                     // a Ready session: encoding is possible
void StartEncoder();                    // StartInit, then the encoder made ready too, for a job about to come
void TrimEncoder();                     // after a job: the memory EncodeJph keeps for its next image is given back
// opt comes back with the timings of the last encode.
bool EncodeJph(const Image& img, Buffer& out, std::string& err, JphEncodeOptions& opt);
inline bool EncodeJph(const Image& img, Buffer& out, std::string& err)
{
    JphEncodeOptions opt;
    return EncodeJph(img, out, err, opt);
}

// Planar samples already in GPU memory, in Direct3D 11 buffers (Deneb's compute shader output). CUDA maps them
// where they are: no pixel crosses the PCIe bus. `registration` belongs to the caller: zero it with the buffer
// and keep it for the buffer's lifetime (each buffer is registered once; UnregisterGpu before the buffer is
// destroyed or made anew). The context is flushed first; mapping itself guarantees that D3D has finished writing.
// The call fills registration in.
struct GpuPlaneSet {
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11Buffer* buffer[4] = {};
    void* registration[4] = {};
    uint32_t planes = 0, width = 0, height = 0;
    uint32_t pitch = 0;        // bytes per row of every plane (a multiple of 4)
    uint32_t precision = 8;    // significant bits
    bool wide = false;         // 16-bit samples (else 8-bit)
};
bool EncodeJphFromGpu(GpuPlaneSet& planes, Buffer& out, std::string& err, JphEncodeOptions& opt);
inline bool EncodeJphFromGpu(GpuPlaneSet& planes, Buffer& out, std::string& err)
{
    JphEncodeOptions opt;
    return EncodeJphFromGpu(planes, out, err, opt);
}
void UnregisterGpu(void*& registration);

} // namespace deneb::nvj2k
