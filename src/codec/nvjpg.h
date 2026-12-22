#pragma once
// Optional GPU JPEG decoder (NVIDIA nvJPEG, delay-loaded nvjpeg64_13.dll) on the CUDA session nvj2k starts.
// GPU-assisted Huffman decoding (no hardware JPEG engine needed), chroma upsampled with interpolation: within a
// few levels of libjpeg-turbo's output. For a JPEG whose decode fits the GPU's free memory in one pass; a larger
// one stays with the CPU's strips (in bands, the GPU's Huffman preparation would be done again for each band).
#include "image.h"

#include <string>

namespace deneb::nvjpg {

bool Compiled();  // built with nvJPEG
// Decodes an 8-bit lossy JPEG of 1 (gray) or 3 (YCbCr) components into out: gray, or RGB stored as RGBA, as
// DecodeJpeg does (no orientation applied). False when the GPU does not take it now: CUDA not up, the decoder busy
// with another file (wait: for more than 40 ms; the CPU is then sooner), too large for the GPU's free memory, a
// kind nvJPEG refuses, or a failure. The caller then decodes on the CPU; err says why (empty when there is no GPU).
bool Decode(const uint8_t* data, size_t size, Image& out, std::string& err, bool wait);
// Why a decode of that size would not fit the GPU's free memory now ("it needs 8.2 GB of GPU memory, 7.4 GB free"),
// from the headers alone (samples: of all components); empty when it fits, or before CUDA is up. Decode checks it
// again once it has the file parsed: this spares a file that cannot fit the parse, and the decoder's lock.
std::string MemoryWhyNot(uint64_t width, uint64_t height, uint64_t samples, unsigned components);
std::string StatusText();

// Many small JPEGs of one size, a TIFF's tiles, a batch at a time: a lane has a decode state, a CUDA stream and buffers of
// its own, so that one's pixels cross the bus while the other's batch decodes. Used by the thread that made it.
inline constexpr int kTileLanes = 1;
class TileLane {
public:
    // Lane index for batches of count JPEGs of w x h (gray, or YCbCr to RGB). Ok() false, Why() why: CUDA not up, the
    // lane in use for another file, or no room in the GPU's memory.
    TileLane(int index, uint32_t w, uint32_t h, bool gray, uint32_t count);
    ~TileLane();
    TileLane(const TileLane&) = delete;
    TileLane& operator=(const TileLane&) = delete;
    bool Ok() const { return ok_; }
    const std::string& Why() const { return why_; }
    // count whole JPEGs: their pixels one after another, rows packed (1 or 3 bytes a pixel), there until the next call.
    // Null: not decoded (err).
    const uint8_t* Decode(const uint8_t* const* data, const size_t* sizes, std::string& err);
private:
    int index_;
    uint32_t w_, h_, count_;
    bool gray_, ok_ = false;
    std::string why_;
};
// WarmUpJpegGpu's first decode done (made or not): read-aheads held for the GPU wait for it too, or they would find
// the decoder busy with it and go to the CPU. WaitWarm: true once warm, false after ms.
void MarkWarm();
bool WaitWarm(int ms);  // "ready" / why it is unavailable (the CUDA session's own: nvj2k::StatusText)

} // namespace deneb::nvjpg
