// WebP via libwebp: stills, frame 1 of an animation (still path), and playback through WebPAnimDecoder.
#include "codec/anim.h"
#include "codec/codec.h"

#include <webp/decode.h>
#include <webp/demux.h>

namespace deneb {

bool DecodeWebp(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    WebPBitstreamFeatures f{};
    if (WebPGetFeatures(data, size, &f) != VP8_STATUS_OK) { err = "WebP: bad header"; return false; }
    if (!f.has_animation) {
        out.Allocate(uint32_t(f.width), uint32_t(f.height), f.has_alpha ? 4 : 3, PixelType::U8, 8);
        if (!WebPDecodeRGBAInto(data, size, out.pixels.data(), out.TotalBytes(), int(out.RowBytes()))) { err = "WebP: decode failed"; return false; }
        out.details = f.format == 2 ? "lossless" : f.format == 1 ? "lossy" : "mixed";
    } else {
        // Frame 1 on the canvas (it may cover only part of it): what WebPAnimDecoder shows first, decoded directly.
        WebPData wd{data, size};
        WebPDemuxer* demux = WebPDemux(&wd);
        WebPIterator it{};
        if (!demux || !WebPDemuxGetFrame(demux, 1, &it)) {
            if (demux) WebPDemuxDelete(demux);
            err = "WebP: cannot read animation";
            return false;
        }
        struct Guard {
            WebPDemuxer* d;
            WebPIterator* i;
            ~Guard() { WebPDemuxReleaseIterator(i); WebPDemuxDelete(d); }
        } guard{demux, &it};
        const uint32_t cw = WebPDemuxGetI(demux, WEBP_FF_CANVAS_WIDTH), ch = WebPDemuxGetI(demux, WEBP_FF_CANVAS_HEIGHT);
        const uint32_t frames = WebPDemuxGetI(demux, WEBP_FF_FRAME_COUNT);
        WebPBitstreamFeatures ff{};
        if (WebPGetFeatures(it.fragment.bytes, it.fragment.size, &ff) != VP8_STATUS_OK || !cw || !ch ||
            uint64_t(it.x_offset) + uint32_t(it.width) > cw || uint64_t(it.y_offset) + uint32_t(it.height) > ch) {
            err = "WebP: bad animation frame";
            return false;
        }
        const bool covers = it.x_offset == 0 && it.y_offset == 0 && uint32_t(it.width) == cw && uint32_t(it.height) == ch;
        out.Allocate(cw, ch, 4, PixelType::U8, 8);
        if (!covers) std::memset(out.pixels.data(), 0, out.TotalBytes());  // the canvas starts transparent
        uint8_t* dst = out.Row(uint32_t(it.y_offset)) + size_t(it.x_offset) * 4;
        const size_t avail = out.TotalBytes() - size_t(dst - out.pixels.data());
        if (!WebPDecodeRGBAInto(it.fragment.bytes, it.fragment.size, dst, avail, int(out.RowBytes()))) { err = "WebP: decode failed"; return false; }
        if (covers && !ff.has_alpha) out.srcChannels = 3;
        out.details = ff.format == 2 ? "lossless" : ff.format == 1 ? "lossy" : "mixed";
        out.details += Format(", animated, %u frames", frames);
        out.animated = frames > 1;
        out.frameCount = frames;
    }
    out.format = "WebP";
    out.decoder = "libwebp";
    return true;
}

namespace {
class WebpAnimation final : public AnimDecoder {
public:
    ~WebpAnimation() override
    {
        if (dec_) WebPAnimDecoderDelete(dec_);
    }

    bool Open(const uint8_t* data, size_t size, std::string& err)
    {
        WebPAnimDecoderOptions opt;
        if (!WebPAnimDecoderOptionsInit(&opt)) { err = "WebP: library version mismatch"; return false; }
        opt.color_mode = MODE_RGBA;  // straight (not premultiplied) alpha, as the still path
        opt.use_threads = 1;
        const WebPData wd{data, size};
        dec_ = WebPAnimDecoderNew(&wd, &opt);
        WebPAnimInfo info{};
        if (!dec_ || !WebPAnimDecoderGetInfo(dec_, &info) || !info.canvas_width || !info.canvas_height) {
            err = "WebP: cannot read animation";
            return false;
        }
        width = info.canvas_width;
        height = info.canvas_height;
        frameCount = info.frame_count;
        loops = info.loop_count;
        srcChannels = 4;
        type = PixelType::U8;
        bitDepth = 8;
        return true;
    }

    bool Next(Image& out, double& delayMs, std::string& err) override
    {
        if (!WebPAnimDecoderHasMoreFrames(dec_)) return false;
        uint8_t* buf = nullptr;
        int timestamp = 0;
        if (!WebPAnimDecoderGetNext(dec_, &buf, &timestamp)) { err = "WebP: frame decode failed"; return false; }
        Prepare(out);
        std::memcpy(out.pixels.data(), buf, out.TotalBytes());
        delayMs = ClampLegacyDelay(double(timestamp - lastTimestamp_));  // timestamps are frame end times
        lastTimestamp_ = timestamp;
        return true;
    }

    bool Rewind(std::string&) override
    {
        WebPAnimDecoderReset(dec_);
        lastTimestamp_ = 0;
        return true;
    }

private:
    WebPAnimDecoder* dec_ = nullptr;
    int lastTimestamp_ = 0;
};
}

std::unique_ptr<AnimDecoder> OpenWebpAnimation(const uint8_t* data, size_t size, std::string& err)
{
    auto dec = std::make_unique<WebpAnimation>();
    if (!dec->Open(data, size, err)) return nullptr;
    return dec;
}

} // namespace deneb
