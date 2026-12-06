#pragma once
// Animation decoders for playback: whole composited frames (disposal and blending applied), one at a time,
// so a player only ever holds a few frames in memory. The still path (DecodeMemory) shows frame 1 and sets
// Image::animated; these decoders take over from there.
#include "image.h"

#include <memory>
#include <string>

namespace deneb {

class AnimDecoder {
public:
    virtual ~AnimDecoder() = default;
    // Decodes the next frame into out (re-allocated to the frame layout when it does not match). Returns false
    // at the end of the animation (err empty) or on an error (err set). delayMs: how long the frame is shown.
    virtual bool Next(Image& out, double& delayMs, std::string& err) = 0;
    // Back to the first frame.
    virtual bool Rewind(std::string& err) = 0;

    // Layout of every frame (fixed for the whole animation).
    uint32_t width = 0, height = 0;
    uint32_t srcChannels = 4;     // 1 gray, 2 gray+alpha, 3 RGB, 4 RGBA (RGB stored as RGBA)
    PixelType type = PixelType::U8;
    uint32_t bitDepth = 8;
    uint32_t frameCount = 0;      // 0 = not known until the end is reached
    uint32_t loops = 0;           // plays the file asks for (0 = forever); informational, playback always loops
    // Frame 0 is the image the still decoder showed. False for an APNG whose default image is not part of the
    // animation: then frame 0 has not been on screen yet.
    bool firstIsStill = true;

    // Allocates out to the frame layout (keeps the buffer when it already matches).
    void Prepare(Image& out) const
    {
        if (out.width != width || out.height != height || out.srcChannels != srcChannels || out.type != type || out.pixels.empty())
            out.Allocate(width, height, srcChannels, type, bitDepth);
        out.bitDepth = bitDepth;
        out.statsValid = false;
    }
};

// Opens the animation in a file already read into memory (gzip/zstd wrappers are unwrapped). The decoder owns
// the data. nameHint: file name, for formats recognised by extension. threads: worker threads for libjxl/libavif,
// and WebP frames decoded side by side.
std::unique_ptr<AnimDecoder> OpenAnimation(Buffer&& file, const std::wstring& nameHint, unsigned threads, std::string& err);

// Per format (codec/*.cpp). data must outlive the decoder.
std::unique_ptr<AnimDecoder> OpenGifAnimation(const uint8_t* data, size_t size, std::string& err);
std::unique_ptr<AnimDecoder> OpenApngAnimation(const uint8_t* data, size_t size, std::string& err);
std::unique_ptr<AnimDecoder> OpenWebpAnimation(const uint8_t* data, size_t size, unsigned threads, std::string& err);
std::unique_ptr<AnimDecoder> OpenJxlAnimation(const uint8_t* data, size_t size, unsigned threads, std::string& err);
std::unique_ptr<AnimDecoder> OpenAvifAnimation(const uint8_t* data, size_t size, unsigned threads, std::string& err);

// Browsers show GIF/APNG/WebP frames of 10 ms or less for 100 ms (ads used 0 to flash as fast as possible).
inline double ClampLegacyDelay(double ms) { return ms <= 10.0 ? 100.0 : ms; }

} // namespace deneb
