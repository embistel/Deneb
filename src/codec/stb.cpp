// stb_image fallback: TGA, RGB PSD (gray and CMYK: psd.cpp), HDR, PIC, RLE BMP, and a safety net for PNG/JPEG/GIF.
#include "codec/codec.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_FAILURE_STRINGS_OFF
#include <stb_image.h>

namespace deneb {

bool DecodeStb(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    if (size > size_t(INT32_MAX)) { err = "stb: file too large"; return false; }
    int w = 0, h = 0, comp = 0;
    if (!stbi_info_from_memory(data, int(size), &w, &h, &comp)) { err = std::string("stb: ") + stbi_failure_reason(); return false; }
    const int want = comp == 1 ? 1 : comp == 2 ? 2 : 4;
    const int srcCh = comp == 3 ? 3 : comp;
    if (stbi_is_hdr_from_memory(data, int(size))) {
        float* p = stbi_loadf_from_memory(data, int(size), &w, &h, &comp, want);
        if (!p) { err = std::string("stb: ") + stbi_failure_reason(); return false; }
        out.Allocate(uint32_t(w), uint32_t(h), uint32_t(srcCh), PixelType::F32, 32);
        std::memcpy(out.pixels.data(), p, out.TotalBytes());
        stbi_image_free(p);
    } else if (stbi_is_16_bit_from_memory(data, int(size))) {
        stbi_us* p = stbi_load_16_from_memory(data, int(size), &w, &h, &comp, want);
        if (!p) { err = std::string("stb: ") + stbi_failure_reason(); return false; }
        out.Allocate(uint32_t(w), uint32_t(h), uint32_t(srcCh), PixelType::U16, 16);
        std::memcpy(out.pixels.data(), p, out.TotalBytes());
        stbi_image_free(p);
    } else {
        stbi_uc* p = stbi_load_from_memory(data, int(size), &w, &h, &comp, want);
        if (!p) { err = std::string("stb: ") + stbi_failure_reason(); return false; }
        out.Allocate(uint32_t(w), uint32_t(h), uint32_t(srcCh), PixelType::U8, 8);
        std::memcpy(out.pixels.data(), p, out.TotalBytes());
        stbi_image_free(p);
    }
    if (srcCh >= 3) CollapseGrayRGB(out);
    out.decoder = "stb_image";
    return true;
}

} // namespace deneb
