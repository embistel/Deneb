// WebP via libwebp (still or first frame of an animation).
#include "codec/codec.h"

#include <webp/decode.h>
#include <webp/demux.h>

namespace deneb {

bool DecodeWebp(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    WebPBitstreamFeatures f{};
    if (WebPGetFeatures(data, size, &f) != VP8_STATUS_OK) { err = "WebP: bad header"; return false; }
    const uint8_t* frame = data;
    size_t frameSize = size;
    WebPDemuxer* demux = nullptr;
    WebPIterator it{};
    if (f.has_animation) {
        WebPData wd{data, size};
        demux = WebPDemux(&wd);
        if (!demux || !WebPDemuxGetFrame(demux, 1, &it)) {
            if (demux) WebPDemuxDelete(demux);
            err = "WebP: cannot read animation";
            return false;
        }
        frame = it.fragment.bytes;
        frameSize = it.fragment.size;
        WebPGetFeatures(frame, frameSize, &f);
    }
    out.Allocate(uint32_t(f.width), uint32_t(f.height), f.has_alpha ? 4 : 3, PixelType::U8, 8);
    const bool ok = WebPDecodeRGBAInto(frame, frameSize, out.pixels.data(), out.TotalBytes(), int(out.RowBytes())) != nullptr;
    if (demux) { WebPDemuxReleaseIterator(&it); WebPDemuxDelete(demux); }
    if (!ok) { err = "WebP: decode failed"; return false; }
    out.format = "WebP";
    out.decoder = "libwebp";
    out.details = f.format == 2 ? "lossless" : f.format == 1 ? "lossy" : "mixed";
    if (f.has_animation) out.details += ", animated (frame 1)";
    return true;
}

} // namespace deneb
