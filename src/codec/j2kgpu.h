#pragma once
// HTJ2K with the integrated GPU (codec/j2kgpu.cpp), for a PC without nvJPEG2000 (codec/nvj2k.h): OpenJPH reads the
// codestream and its code blocks are decoded on the CPU's threads into buffers the GPU reads where they are (an
// integrated GPU shares the computer's memory), while the GPU inverts the wavelet and colour transforms of each part
// as soon as its blocks are in and writes the pixels into a buffer the image keeps mapped. Bit for bit OpenJPH's
// pixels. Reversible (5/3, lossless) codestreams of 1 or 3 components; others are OpenJPH's alone. A decode's buffers
// are kept 15 s for the next (new ones cost the GPU about as much as the decode).
#include "image.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace deneb::j2kgpu {

enum class State { NotStarted, Starting, Ready, Unavailable };

// Idempotent: finds an integrated GPU with unified memory (igpu_device.h) and makes its shaders, on a thread of its
// own. Started with the viewer's GPU decoders, when the folder holds JPEG 2000 or DICOM files.
void StartInit();
State GetState();
// True once ready; false when unavailable or still starting after ms.
bool WaitReady(int ms);
// "Intel(R) UHD Graphics: ready in 52 ms; 12 decoded, 0 failed, ..." or why not.
std::string StatusText();

inline constexpr const char* kDecoderName = "OpenJPH + iGPU";
// Smaller images are left to OpenJPH alone.
inline constexpr uint64_t kMinPixels = 2'000'000;
// The pixels: one view of a buffer reaches 2^27 elements of 4 bytes.
inline constexpr uint64_t kMaxBytes = uint64_t(1) << 29;
// More tiles than this are left to OpenJPH alone (tile-parallel there; here each tile costs passes of its own).
inline constexpr uint32_t kMaxTiles = 64;

enum class Result {
    Done,       // out made
    Declined,   // not one this takes (or the GPU busy past waitMs, or the file's own fault): why; out untouched
    Failed,     // the GPU's part failed: why; out undefined
    Cancelled,  // cancel was set
};
// Decodes the HTJ2K codestream cs (n bytes: the codestream itself, its boxes taken off) into out as OpenJPH alone
// would (the same pixels, type and layout). waitMs: how long to wait for the GPU when another decode has it (-1 as
// long as it takes, 0 not at all). cs stays where it is until this returns (OpenJPH reads its code blocks in place).
Result Decode(const uint8_t* cs, size_t n, Image& out, int waitMs, const std::atomic<bool>* cancel, std::string& why);

} // namespace deneb::j2kgpu
