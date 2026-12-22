#include "adjustgpu.h"

#include "codec/codec.h"
#include "codec/nvj2k.h"
#include "geo.h"
#include "util.h"

namespace deneb {

bool BakeAdjust(Renderer* renderer, GpuImage* gpu, const Image& src, const AdjustSet& set, int cropX, int cropY,
                uint32_t uncroppedWidth, uint32_t uncroppedHeight, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                BakedImage& out, std::string& err)
{
    err.clear();
    out.image.reset();
    out.onGpu = false;
    out.planes.count = 0;
    const double t0 = NowMs();
    AdjustConstants c;
    const auto curve = std::make_unique<CurveTable>();
    if (!FillAdjustConstants(c, set, src, uncroppedWidth ? uncroppedWidth : src.width, uncroppedHeight ? uncroppedHeight : src.height,
                             cropX, cropY, curve.get())) {
        err = "nothing to adjust";
        return false;
    }
    if (renderer && gpu && renderer->ApplyAdjust(*gpu, src, c, curve.get(), x, y, w, h, out.planes, err)) {
        out.onGpu = true;
    } else {  // no GPU copy of the image (software display), no compute shader, buffers too large, ...
        Log("adjustments baked in on the CPU (%s)", err.c_str());
        out.image = CropForAdjust(src, x, y, w, h);
        ApplyAdjust(*out.image, set, cropX + int(x), cropY + int(y), uncroppedWidth, uncroppedHeight);
    }
    // (its samples are no longer the bands' values: no units)
    out.geo = src.geo && !src.IsPreview() ? std::make_shared<const GeoRef>(src.geo->Cropped(x, y, w, h).WithoutUnits()) : nullptr;
    if (out.image) out.image->geo = out.geo;
    out.ms = NowMs() - t0;
    return true;
}

ImagePtr BakedHostImage(Renderer* renderer, BakedImage& baked, const Image& like, std::string& err)
{
    if (baked.image) return baked.image;
    if (!baked.onGpu || !renderer) { err = "not baked"; return nullptr; }
    auto img = std::make_shared<Image>();
    if (!renderer->ReadPlanes(baked.planes, *img, err)) return nullptr;
    img->color = like.color;
    img->alphaOnBackground = like.alphaOnBackground;
    img->format = like.format;
    img->details = like.details;
    img->bayerInfo = like.bayerInfo;
    img->decoder = like.decoder;
    img->geo = baked.geo;
    img->bandPick = like.bandPick;
    baked.image = std::move(img);
    return baked.image;
}

bool EncodeBakedJphOnGpu(Renderer* renderer, BakedImage& baked, const Image& like, Buffer& out, ImagePtr& host, std::string& err,
                         std::string& via)
{
    via.clear();
    host.reset();
    const uint32_t nc = like.srcChannels == 3 ? 3 : like.srcChannels == 1 ? 1 : like.channels;
    if (baked.onGpu && like.type != PixelType::F32 && baked.planes.count == nc && nvj2k::EncodeReady()) {
        nvj2k::GpuPlaneSet p;
        p.ctx = renderer->Context();
        p.planes = baked.planes.count;
        p.width = baked.planes.width;
        p.height = baked.planes.height;
        p.pitch = baked.planes.pitch;
        p.precision = baked.planes.type == PixelType::U8 ? 8 : baked.planes.bitDepth;
        p.wide = baked.planes.type == PixelType::U16;
        for (uint32_t c = 0; c < p.planes; ++c) {
            p.buffer[c] = baked.planes.plane[c].Get();
            p.registration[c] = baked.planes.cudaRegistration[c];
        }
        const bool encoded = nvj2k::EncodeJphFromGpu(p, out, err);
        // The registrations it made belong to the buffers' owner (released with them), failed or not: a buffer it
        // registered before another one failed is registered all the same, and would not be again.
        for (uint32_t c = 0; c < p.planes; ++c) baked.planes.cudaRegistration[c] = p.registration[c];
        if (encoded) {
            via = "nvJPEG2000, straight from the GPU";
            Log(".jph encoded by %s", via.c_str());
            return true;
        }
        Log(".jph from the GPU buffers did not work (%s): encoding host pixels", err.c_str());
    }
    out.Resize(0);
    host = BakedHostImage(renderer, baked, like, err);
    return host != nullptr;
}

bool EncodeHostJph(const Image& img, Buffer& out, std::string& err, std::string& via, Progress* progress)
{
    if (nvj2k::EncodeReady()) {
        if (nvj2k::EncodeJph(img, out, err)) {
            via = "nvJPEG2000";
            Log(".jph encoded by %s", via.c_str());
            return true;
        }
        Log("nvJPEG2000 encode failed (%s): OpenJPH encodes instead", err.c_str());
    }
    via = "OpenJPH";
    Log(".jph encoded by %s", via.c_str());
    return EncodeJph(img, out, err, progress);
}

bool EncodeBakedJph(Renderer* renderer, BakedImage& baked, const Image& like, Buffer& out, std::string& err, std::string& via)
{
    ImagePtr host;
    if (!EncodeBakedJphOnGpu(renderer, baked, like, out, host, err, via)) return false;
    return !host || EncodeHostJph(*host, out, err, via);
}

} // namespace deneb
