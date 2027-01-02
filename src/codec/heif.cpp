// HEIC/HEIF via libheif + libde265 (LGPL, shipped as delay-loaded DLLs next to Deneb.exe).
//
// An 8-bit 4:2:0 picture without alpha or crop (nearly every HEIC: a phone's, a camera's 8-bit one) is decoded by
// libheif to its YCbCr planes, its grid's tiles side by side, and made into RGBA here as libavif makes AVIF's
// (codec/yuv420.h: libyuv, bilinear chroma, in bands side by side), its rotation and mirror (irot, imir) applied after
// in one pass. libheif's own conversion, on one thread, took longer than the decode (100 MP: about 300 ms against
// 200). Other pictures are libheif's RGB.
//
// Such a picture made of HEVC pictures (a grid's tiles, or one) may be decoded on the integrated GPU instead
// (codec/heifgpu.h): its video block decodes them, a compute pass makes the same pixels from them.
#include "codec/codec.h"
#include "codec/heifgpu.h"
#include "codec/yuv420.h"
#include "light.h"
#include "util.h"

#include <windows.h>
#include <libheif/heif.h>
#include <libheif/heif_items.h>
#include <libheif/heif_properties.h>
#include <libheif/heif_tiling.h>

#include <algorithm>
#include <cstring>

namespace deneb {

namespace {
bool HeifDllPresent()
{
    static const bool s_ok = [] {
        // Next to our own binary first, as RawDllPresent does: DenebThumb.dll runs inside dllhost.exe, whose own folder
        // (System32) has no heif.dll. Loaded by its path, its libde265.dll is found beside it too.
        HMODULE m = nullptr, self = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&HeifDllPresent), &self) && self) {
            wchar_t path[MAX_PATH * 4];
            const DWORD n = GetModuleFileNameW(self, path, DWORD(std::size(path)));
            std::wstring dll(path, n > 0 && n < std::size(path) ? n : 0);
            const size_t sep = dll.find_last_of(L"\\/");
            if (sep != std::wstring::npos) {
                dll.resize(sep + 1);
                dll += L"heif.dll";
                m = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            }
        }
        if (!m) m = LoadLibraryExW(L"heif.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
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

void HeifLightTags(const uint8_t* data, size_t size, LightTags& tags)
{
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
    heif_content_light_level cll{};
    if (heif_image_handle_get_content_light_level(g.h, &cll)) {
        tags.maxCll = float(cll.max_content_light_level);
        tags.maxFall = float(cll.max_pic_average_light_level);
    }
    heif_mastering_display_colour_volume m{};
    if (heif_image_handle_get_mastering_display_colour_volume(g.h, &m)) {
        const uint16_t xy[6] = {m.display_primaries_x[0], m.display_primaries_y[0], m.display_primaries_x[1],
                                m.display_primaries_y[1], m.display_primaries_x[2], m.display_primaries_y[2]};
        const uint16_t white[2] = {m.white_point_x, m.white_point_y};
        SetMastering(tags, xy, white, m.max_display_mastering_luminance, m.min_display_mastering_luminance);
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

namespace {
// The primary item's irot and imir in their order, as one EXIF orientation (ApplyOrientation's); crop: it has a clap.
int Orientation(heif_context* ctx, heif_item_id id, bool& crop)
{
    crop = false;
    heif_property_id props[8];
    const int n = std::min(heif_item_get_transformation_properties(ctx, id, props, 8), 8);
    int o = 1;
    for (int i = 0; i < n; ++i) {
        switch (heif_item_get_property_type(ctx, id, props[i])) {
        case heif_item_property_type_transform_rotation: {
            const int ccw = heif_item_get_property_transform_rotation_ccw(ctx, id, props[i]);
            o = ComposeOrientation(o, ccw == 90 ? 8 : ccw == 180 ? 3 : ccw == 270 ? 6 : 1);
            break;
        }
        case heif_item_property_type_transform_mirror: {
            const heif_transform_mirror_direction d = heif_item_get_property_transform_mirror(ctx, id, props[i]);
            o = ComposeOrientation(o, d == heif_transform_mirror_direction_vertical ? 4 : d == heif_transform_mirror_direction_horizontal ? 2 : 1);
            break;
        }
        case heif_item_property_type_transform_crop: crop = true; break;
        default: break;
        }
    }
    return o;
}

// Whether the primary image is an 8-bit 4:2:0 one without alpha or crop; orientation: its irot and imir.
bool IsYuv420(heif_context* ctx, const heif_image_handle* h, int& orientation)
{
    heif_colorspace cs = heif_colorspace_undefined;
    heif_chroma chroma = heif_chroma_undefined;
    bool crop = false;
    orientation = Orientation(ctx, heif_image_handle_get_item_id(h), crop);
    return !heif_image_handle_has_alpha_channel(h) && heif_image_handle_get_luma_bits_per_pixel(h) == 8 &&
           heif_image_handle_get_chroma_bits_per_pixel(h) == 8 && !crop &&
           heif_image_handle_get_preferred_decoding_colorspace(h, &cs, &chroma).code == heif_error_Ok && cs == heif_colorspace_YCbCr &&
           chroma == heif_chroma_420;
}

// Why the integrated GPU does not decode the primary image, one IsYuv420 takes ("": it does), with p its pictures:
// HEVC (one picture, or a grid of them), of 2 MP or more, up to 16384 pixels a side, its colr box's matrix (when it
// has one) one libyuv has constants for.
std::string GpuWhyNot(heif_context* ctx, const heif_image_handle* h, int orientation, heifgpu::Picture& p)
{
    const heif_item_id id = heif_image_handle_get_item_id(h);
    const uint32_t type = heif_item_get_item_type(ctx, id);
    const uint32_t hvc1 = heif_fourcc('h', 'v', 'c', '1');
    p = {};
    p.orientation = orientation;
    if (type == hvc1) {
        p.width = p.tileW = uint32_t(std::max(0, heif_image_handle_get_ispe_width(h)));
        p.height = p.tileH = uint32_t(std::max(0, heif_image_handle_get_ispe_height(h)));
        p.items = {id};
    } else if (type == heif_fourcc('g', 'r', 'i', 'd')) {
        heif_image_tiling t{};
        if (heif_image_handle_get_image_tiling(h, 0, &t).code != heif_error_Ok || !t.num_columns || !t.num_rows) return "a grid not read";
        if (uint64_t(t.num_columns) * t.num_rows > 65536) return "a grid of over 65536 pictures";
        p.width = t.image_width;
        p.height = t.image_height;
        p.cols = t.num_columns;
        p.rows = t.num_rows;
        p.tileW = t.tile_width;
        p.tileH = t.tile_height;
        for (uint32_t r = 0; r < p.rows; ++r)
            for (uint32_t c = 0; c < p.cols; ++c) {
                heif_item_id tile = 0;
                if (heif_image_handle_get_grid_image_tile_id(h, 0, c, r, &tile).code != heif_error_Ok) return "a grid's picture not found";
                if (heif_item_get_item_type(ctx, tile) != hvc1) return "a grid of pictures other than HEVC";
                p.items.push_back(tile);
            }
    } else {
        return "not HEVC";
    }
    if (p.width > heifgpu::kMaxSide || p.height > heifgpu::kMaxSide) return "over 16384 pixels across or high";
    if (uint64_t(p.width) * p.height < heifgpu::kMinPixels) return "under 2 MP, as fast on the CPU";
    if ((p.tileW | p.tileH) & 1) return "pictures of an odd size";
    heif_color_profile_nclx* nclx = nullptr;
    if (heif_image_handle_get_nclx_color_profile(h, &nclx).code == heif_error_Ok && nclx) {
        p.matrix = int(nclx->matrix_coefficients);
        p.fullRange = nclx->full_range_flag != 0;
        heif_nclx_color_profile_free(nclx);
        if (!LibyuvConstants(uint32_t(p.matrix), p.fullRange)) return "a matrix libyuv has no constants for";
    }
    return {};
}

// The primary image, one IsYuv420 takes, into out as codec/yuv420.h makes it: false with tried false, out untouched,
// when its matrix is not one libyuv has (then libheif's RGB).
bool DecodeYuv420(const heif_image_handle* h, int orientation, Image& out, std::string& err, bool& tried)
{
    tried = true;
    heif_decoding_options* o = heif_decoding_options_alloc();
    if (o) {
        o->ignore_transformations = 1;  // (applied here, after the pixels are made)
        // The planes as decoded, with their matrix (the colr box's, else the stream's): by default libheif makes them
        // into sRGB's YCbCr first (BT.601, full range) whenever the file says otherwise, through RGB and back.
        o->output_image_nclx_profile_passthrough = 1;
    }
    heif_image* img = nullptr;
    const heif_error e = heif_decode_image(h, &img, heif_colorspace_YCbCr, heif_chroma_420, o);
    if (o) heif_decoding_options_free(o);
    struct Release { heif_image* i; ~Release() { if (i) heif_image_release(i); } } release{img};
    if (e.code != heif_error_Ok) { err = std::string("HEIF: ") + e.message; return false; }
    // The matrix: the colr box's, else the stream's own (its VUI; unspecified and limited range when it says nothing).
    heif_color_profile_nclx* nclx = nullptr;
    uint32_t matrix = 2;
    bool full = false;
    if (heif_image_get_nclx_color_profile(img, &nclx).code == heif_error_Ok && nclx) {
        matrix = uint32_t(nclx->matrix_coefficients);
        full = nclx->full_range_flag != 0;
        heif_nclx_color_profile_free(nclx);
    }
    const libyuv::YuvConstants* k = LibyuvConstants(matrix, full);
    if (!k) { tried = false; return false; }
    int ys = 0, us = 0, vs = 0;
    const uint8_t* y = heif_image_get_plane_readonly(img, heif_channel_Y, &ys);
    const uint8_t* u = heif_image_get_plane_readonly(img, heif_channel_Cb, &us);
    const uint8_t* v = heif_image_get_plane_readonly(img, heif_channel_Cr, &vs);
    const int w = heif_image_get_width(img, heif_channel_Y), hh = heif_image_get_height(img, heif_channel_Y);
    if (!y || !u || !v || w <= 0 || hh <= 0) { err = "HEIF: no pixels"; return false; }
    out.Allocate(uint32_t(w), uint32_t(hh), 3, PixelType::U8, 8);
    if (!I420ToRgbaBands(y, ys, u, us, v, vs, uint32_t(w), uint32_t(hh), k, out)) { err = "HEIF: libyuv failed"; return false; }
    if (orientation != 1) ApplyOrientation(out, orientation);
    return true;
}

// What the file says of the image, its pixels in out (the GPU's or libheif's): colour, format, details.
void Describe(const heif_image_handle* h, int bpp, int orientation, Image& out)
{
    out.storedTurn = orientation;
    CollapseGrayRGB(out);
    // nclx colour, when the file carries one (ICC-only files stay unspecified and are shown as stored).
    heif_color_profile_nclx* nclx = nullptr;
    if (heif_image_handle_get_nclx_color_profile(h, &nclx).code == heif_error_Ok && nclx) {
        out.color.primaries = uint8_t(std::min<uint32_t>(nclx->color_primaries, 255));
        out.color.transfer = uint8_t(std::min<uint32_t>(nclx->transfer_characteristics, 255));
        out.color.matrix = uint8_t(std::min<uint32_t>(nclx->matrix_coefficients, 255));
        out.color.fullRange = nclx->full_range_flag != 0;
        heif_nclx_color_profile_free(nclx);
    }
    heif_content_light_level cll{};
    if (heif_image_handle_get_content_light_level(h, &cll) && cll.max_content_light_level)
        out.color.peakNits = float(cll.max_content_light_level);
    out.format = "HEIF";
    out.details = Format("%d-bit", bpp);
}
} // namespace

bool DecodeHeif(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    DecodeOptions opt;
    opt.heifPath = CpuGpu::ForceCpu;
    return DecodeHeif(data, size, out, err, opt);
}

bool DecodeHeif(const uint8_t* data, size_t size, Image& out, std::string& err, const DecodeOptions& opt)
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
    const int bpp = heif_image_handle_get_luma_bits_per_pixel(g.h);
    int orientation = 1;
    const bool yuv420 = IsYuv420(ctx, g.h, orientation);
    const double mpix = double(heif_image_handle_get_ispe_width(g.h)) * heif_image_handle_get_ispe_height(g.h) / 1e6;

    // The integrated GPU. The image on screen to the faster of it and the CPU (heifgpu::ForScreen, its time noted for
    // that); a neighbour read ahead to the GPU whenever it is free, the CPU then the image on screen's alone.
    std::string why;      // why the GPU did not decode it (the info panel)
    bool screen = false;  // the image on screen, one the GPU takes: its time noted
    const bool forced = opt.heifPath == CpuGpu::ForceIgpu;
    if (opt.igpu && opt.heifPath != CpuGpu::ForceCpu) {
        if (forced && heifgpu::GetState() != heifgpu::State::Ready) {
            heifgpu::StartInit();
            heifgpu::WaitReady(30000);
        }
        if (heifgpu::GetState() == heifgpu::State::Ready) {
            heifgpu::Picture p;
            why = yuv420 ? GpuWhyNot(ctx, g.h, orientation, p) : "not 8-bit 4:2:0, or alpha or a crop";
            if (why.empty() && opt.heifPath == CpuGpu::Auto && opt.gpuWait) {
                screen = true;
                std::string reason;
                if (heifgpu::ForScreen(&reason) == heifgpu::Decoder::Cpu) why = "the image on screen to the CPU, " + reason;
            }
            if (!why.empty()) heifgpu::Unclaim();  // (not one for the GPU: neighbours may have it)
            const double t0 = NowMs();
            if (why.empty() && heifgpu::Decode(data, size, p, out, why, forced ? -1 : opt.gpuWait ? 40 : 0)) {
                if (screen) heifgpu::ScreenDecodeDone(heifgpu::Decoder::Gpu, NowMs() - t0, mpix);
                Describe(g.h, bpp, orientation, out);
                return true;
            }
            heifgpu::Unclaim();
        } else if (forced) {
            why = "the integrated GPU's HEVC decoder is unavailable (" + heifgpu::StatusText() + ")";
        }
        if (forced) {
            err = "HEIF: " + why;
            return false;
        }
    }

    const double tCpu = NowMs();
    bool yuv = false;
    if (!yuv420 || !DecodeYuv420(g.h, orientation, out, err, yuv)) {
        if (yuv) return false;  // (decoded and failed: not again)
        const bool alpha = heif_image_handle_has_alpha_channel(g.h) != 0;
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
        ParallelRange(size_t(h), 64, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1; ++y) {
                const uint8_t* s = p + y * size_t(stride);
                uint8_t* d = out.Row(uint32_t(y));
                if (alpha) { std::memcpy(d, s, size_t(w) * 4 * bps); continue; }
                for (int x = 0; x < w; ++x) {
                    std::memcpy(d + size_t(x) * 4 * bps, s + size_t(x) * srcCh * bps, 3 * bps);
                    if (wide) reinterpret_cast<uint16_t*>(d)[size_t(x) * 4 + 3] = uint16_t((1u << bpp) - 1);
                    else d[size_t(x) * 4 + 3] = 255;
                }
            }
        });
    }
    if (screen) heifgpu::ScreenDecodeDone(heifgpu::Decoder::Cpu, NowMs() - tCpu, mpix);
    Describe(g.h, bpp, orientation, out);
    out.decoder = "libheif";
    out.decoderWhy = why;
    return true;
}

} // namespace deneb
