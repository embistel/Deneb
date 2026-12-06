// OpenEXR via tinyexr (RGBA float).
#include "codec/codec.h"

#include <tinyexr.h>

#include <cstdlib>

namespace deneb {

bool DecodeExr(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    float* rgba = nullptr;
    int w = 0, h = 0;
    const char* e = nullptr;
    if (LoadEXRFromMemory(&rgba, &w, &h, data, size, &e) != TINYEXR_SUCCESS) {
        err = std::string("EXR: ") + (e ? e : "decode failed");
        if (e) FreeEXRErrorMessage(e);
        return false;
    }
    out.Allocate(uint32_t(w), uint32_t(h), 4, PixelType::F32, 32);
    std::memcpy(out.pixels.data(), rgba, out.TotalBytes());
    std::free(rgba);
    CollapseGrayRGB(out);
    // Scene-linear, BT.709 primaries (the chromaticities attribute is not read). Not Managed(): EXR files here are
    // often data (depth, sensor values), so the display stays the min..max / 0..1 window as before.
    out.color.primaries = ColorInfo::kBT709;
    out.color.transfer = ColorInfo::kLinear;
    out.format = "OpenEXR";
    out.decoder = "tinyexr";
    return true;
}

} // namespace deneb
