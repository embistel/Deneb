// HEIC/HEIF via libheif + libde265 (LGPL, shipped as delay-loaded DLLs next to Deneb.exe).
#include "codec/codec.h"
#include "util.h"

#include <windows.h>
#include <libheif/heif.h>

#include <algorithm>

namespace deneb {

namespace {
bool HeifDllPresent()
{
    static const bool s_ok = [] {
        HMODULE m = LoadLibraryExW(L"heif.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (m) heif_init(nullptr);
        return m != nullptr;
    }();
    return s_ok;
}
}

void HeifSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta)
{
    // The primary image's ICC profile (colr prof / rICC) and its Exif item; libheif reads the boxes and decodes nothing.
    if (!HeifDllPresent()) return;
    heif_context* ctx = heif_context_alloc();
    if (!ctx) return;
    struct Guard {
        heif_context* c;
        heif_image_handle* h = nullptr;
        ~Guard()
        {
            if (h) heif_image_handle_release(h);
            heif_context_free(c);
        }
    } g{ctx};
    if (heif_context_read_from_memory_without_copy(ctx, data, size, nullptr).code != heif_error_Ok ||
        heif_context_get_primary_image_handle(ctx, &g.h).code != heif_error_Ok)
        return;
    const heif_color_profile_type t = heif_image_handle_get_color_profile_type(g.h);
    if (t == heif_color_profile_type_prof || t == heif_color_profile_type_rICC) {
        const size_t n = heif_image_handle_get_raw_color_profile_size(g.h);
        if (n) {
            meta.icc.Resize(n);
            if (heif_image_handle_get_raw_color_profile(g.h, meta.icc.data()).code != heif_error_Ok) meta.icc.Clear();
        }
    }
    heif_item_id id = 0;
    if (heif_image_handle_get_list_of_metadata_block_IDs(g.h, "Exif", &id, 1) == 1) {
        const size_t n = heif_image_handle_get_metadata_size(g.h, id);
        Buffer raw(n);
        if (n && heif_image_handle_get_metadata(g.h, id, raw.data()).code == heif_error_Ok) TakeExif(raw.data(), n, meta.exif);
    }
}

bool HeifXmp(const uint8_t* data, size_t size, std::string& xmp)
{
    // XMP is a metadata block of type "mime" with the content type application/rdf+xml.
    if (!HeifDllPresent()) return false;
    heif_context* ctx = heif_context_alloc();
    if (!ctx) return false;
    struct Guard {
        heif_context* c;
        heif_image_handle* h = nullptr;
        ~Guard()
        {
            if (h) heif_image_handle_release(h);
            heif_context_free(c);
        }
    } g{ctx};
    if (heif_context_read_from_memory_without_copy(ctx, data, size, nullptr).code != heif_error_Ok ||
        heif_context_get_primary_image_handle(ctx, &g.h).code != heif_error_Ok)
        return false;
    heif_item_id ids[16];
    const int n = heif_image_handle_get_list_of_metadata_block_IDs(g.h, "mime", ids, 16);
    for (int i = 0; i < n; ++i) {
        const char* type = heif_image_handle_get_metadata_content_type(g.h, ids[i]);
        if (!type || std::string_view(type) != "application/rdf+xml") continue;
        const size_t bytes = heif_image_handle_get_metadata_size(g.h, ids[i]);
        xmp.resize(bytes);
        if (bytes && heif_image_handle_get_metadata(g.h, ids[i], xmp.data()).code == heif_error_Ok) return true;
        xmp.clear();
    }
    return false;
}

bool DecodeHeif(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    if (!HeifDllPresent()) { err = "HEIF: heif.dll not found next to Deneb.exe"; return false; }
    heif_context* ctx = heif_context_alloc();
    if (ctx) heif_context_set_max_decoding_threads(ctx, int(MaxThreads()));  // its own tile threads
    struct Guard {
        heif_context* c;
        heif_image_handle* h = nullptr;
        heif_image* i = nullptr;
        ~Guard()
        {
            if (i) heif_image_release(i);
            if (h) heif_image_handle_release(h);
            heif_context_free(c);
        }
    } g{ctx};
    heif_error e = heif_context_read_from_memory_without_copy(ctx, data, size, nullptr);
    if (e.code == heif_error_Ok) e = heif_context_get_primary_image_handle(ctx, &g.h);
    if (e.code != heif_error_Ok) { err = std::string("HEIF: ") + e.message; return false; }
    const bool alpha = heif_image_handle_has_alpha_channel(g.h) != 0;
    const int bpp = heif_image_handle_get_luma_bits_per_pixel(g.h);
    const bool wide = bpp > 8;
    heif_chroma chroma = wide ? (alpha ? heif_chroma_interleaved_RRGGBBAA_LE : heif_chroma_interleaved_RRGGBB_LE)
                              : (alpha ? heif_chroma_interleaved_RGBA : heif_chroma_interleaved_RGB);
    e = heif_decode_image(g.h, &g.i, heif_colorspace_RGB, chroma, nullptr);
    if (e.code != heif_error_Ok) { err = std::string("HEIF: ") + e.message; return false; }
    int stride = 0;
    const uint8_t* p = heif_image_get_plane_readonly(g.i, heif_channel_interleaved, &stride);
    const int w = heif_image_get_width(g.i, heif_channel_interleaved), h = heif_image_get_height(g.i, heif_channel_interleaved);
    if (!p || w <= 0 || h <= 0) { err = "HEIF: no pixels"; return false; }
    const PixelType type = wide ? PixelType::U16 : PixelType::U8;
    out.Allocate(uint32_t(w), uint32_t(h), alpha ? 4 : 3, type, wide ? uint32_t(bpp) : 8);
    const size_t bps = wide ? 2 : 1, srcCh = alpha ? 4 : 3;
    for (int y = 0; y < h; ++y) {
        const uint8_t* s = p + size_t(y) * stride;
        uint8_t* d = out.Row(uint32_t(y));
        if (alpha) { std::memcpy(d, s, size_t(w) * 4 * bps); continue; }
        for (int x = 0; x < w; ++x) {
            std::memcpy(d + size_t(x) * 4 * bps, s + size_t(x) * srcCh * bps, 3 * bps);
            if (wide) reinterpret_cast<uint16_t*>(d)[size_t(x) * 4 + 3] = uint16_t((1u << bpp) - 1);
            else d[size_t(x) * 4 + 3] = 255;
        }
    }
    CollapseGrayRGB(out);
    // nclx colour, when the file carries one (ICC-only files stay unspecified and are shown as stored).
    heif_color_profile_nclx* nclx = nullptr;
    if (heif_image_handle_get_nclx_color_profile(g.h, &nclx).code == heif_error_Ok && nclx) {
        out.color.primaries = uint8_t(std::min<uint32_t>(nclx->color_primaries, 255));
        out.color.transfer = uint8_t(std::min<uint32_t>(nclx->transfer_characteristics, 255));
        out.color.matrix = uint8_t(std::min<uint32_t>(nclx->matrix_coefficients, 255));
        out.color.fullRange = nclx->full_range_flag != 0;
        heif_nclx_color_profile_free(nclx);
    }
    heif_content_light_level cll{};
    if (heif_image_handle_get_content_light_level(g.h, &cll) && cll.max_content_light_level)
        out.color.peakNits = float(cll.max_content_light_level);
    out.format = "HEIF";
    out.decoder = "libheif";
    out.details = Format("%d-bit", bpp);
    return true;
}

} // namespace deneb
