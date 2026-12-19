// OpenEXR via tinyexr (RGBA float), as tinyexr's LoadEXRFromMemory makes it: R, G, B and A by name (alpha 1 without
// A), a single-channel image's channel in all four. A file's layers (ViewLayer.Combined.R, diffuse.R, ...) and the
// channels of none are its pages (ExrPages): the image itself first, or the render's; a page of one channel is made
// gray straight away. Deneb's tinyexr (ports/tinyexr) decodes an image's scanline blocks or tiles on every thread,
// through tinyexr_run_workers, pointed here at the shared pool. A scanline image's rows come straight here block by
// block (tinyexr_set_scanline_sink) and go into the picture as they come; a tiled image's tiles are put together into
// it afterwards, the image's rows side by side. A scanline image of half R, G and B goes through the integrated GPU
// when it is up (codec/exrgpu.h): its rows' halves straight to the GPU, which makes the RGBA floats.
#include "codec/codec.h"
#include "codec/exrgpu.h"

#include <tinyexr.h>

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <new>
#include <sstream>
#include <vector>

namespace deneb {

namespace {

// tinyexr's workers (a decode's, and deneb-cli's EXR encode's): on the pool, within the calling thread's share of it.
void RunExrWorkers(int n, void (*worker)(void*), void* ctx)
{
    const size_t workers = std::min<size_t>(size_t(std::max(n, 1)), MaxThreads());
    ParallelFor(workers, [&](size_t) { worker(ctx); });
}
const bool kExrHooked = (tinyexr_run_workers = RunExrWorkers, true);

constexpr uint32_t kOne = 0x3F800000u;  // 1.0f: the alpha of an image without A

struct ExrParts {
    EXRHeader header;
    EXRImage image;
    bool headerSet = false, imageSet = false;
    ~ExrParts()
    {
        if (imageSet) FreeEXRImage(&image);
        if (headerSet) FreeEXRHeader(&header);
    }
};

// n pixels of oc samples at o from samples from.. of the channels src[] (R G B A; A -1: 1.0), each sample's 32 bits
// (a float; a UINT channel's bits, as tinyexr copies them). oc 4: RGBA; a gray page's (R, G and B one channel): 1, its
// channel, or 2, with its alpha.
inline void PutPixels(uint32_t* o, unsigned char* const* images, const int src[4], uint32_t oc, size_t from, size_t n)
{
    const uint32_t* r = reinterpret_cast<const uint32_t*>(images[src[0]]) + from;
    if (oc == 1) {
        std::memcpy(o, r, n * 4);
        return;
    }
    if (oc == 2) {
        const uint32_t* a = reinterpret_cast<const uint32_t*>(images[src[3]]) + from;
        for (size_t i = 0; i < n; ++i) {
            o[2 * i] = r[i];
            o[2 * i + 1] = a[i];
        }
        return;
    }
    const uint32_t* g = reinterpret_cast<const uint32_t*>(images[src[1]]) + from;
    const uint32_t* b = reinterpret_cast<const uint32_t*>(images[src[2]]) + from;
    if (src[3] >= 0) {
        const uint32_t* a = reinterpret_cast<const uint32_t*>(images[src[3]]) + from;
        for (size_t i = 0; i < n; ++i) {
            o[4 * i] = r[i];
            o[4 * i + 1] = g[i];
            o[4 * i + 2] = b[i];
            o[4 * i + 3] = a[i];
        }
    } else {
        for (size_t i = 0; i < n; ++i) {
            o[4 * i] = r[i];
            o[4 * i + 1] = g[i];
            o[4 * i + 2] = b[i];
            o[4 * i + 3] = kOne;
        }
    }
}

// A scanline image's rows as tinyexr hands them over, into the picture.
struct RowSink {
    Image* out = nullptr;
    int src[4] = {-1, -1, -1, -1};
    uint32_t oc = 4;  // samples a pixel (PutPixels)
    size_t width = 0, height = 0;
    std::vector<uint8_t> done;  // rows written
};

int SinkBegin(void* ctx, int w, int h)
{
    RowSink& s = *static_cast<RowSink*>(ctx);
    try {
        s.out->Allocate(uint32_t(w), uint32_t(h), s.oc, PixelType::F32, 32);
        s.done.assign(size_t(h), 0);
    } catch (const std::bad_alloc&) {
        return 0;
    }
    s.width = size_t(w);
    s.height = size_t(h);
    return 1;
}

void SinkRows(void* ctx, unsigned char** images, int first, int rows)
{
    RowSink& s = *static_cast<RowSink*>(ctx);
    uint32_t* o = reinterpret_cast<uint32_t*>(s.out->pixels.data());
    for (int r = 0; r < rows; ++r) {
        const size_t y = size_t(first) + size_t(r);
        if (first < 0 || y >= s.height) continue;
        PutPixels(o + y * s.width * s.oc, images, s.src, s.oc, size_t(r) * s.width, s.width);
        s.done[y] = 1;
    }
}

// The same rows, their halves, through the integrated GPU (exrgpu::Rows), which is claimed as the rows begin.
struct GpuSink {
    exrgpu::Rows rows;
    int src[4] = {-1, -1, -1, -1};
    int channels = 0;
    uint32_t blockLines = 1;
    int waitMs = 0;
    bool begun = false;
    std::string why;  // why it was not
};

int GpuBegin(void* ctx, int w, int h)
{
    GpuSink& s = *static_cast<GpuSink*>(ctx);
    if (w <= 0 || h <= 0) return 0;
    std::string why;
    const exrgpu::Result r = s.rows.Begin(uint32_t(w), uint32_t(h), s.channels, s.blockLines, s.waitMs, why);
    if (r != exrgpu::Result::Done) {
        s.why = r == exrgpu::Result::Failed ? "the iGPU's part failed: " + why : "the iGPU did not take it: " + why;
        return 0;
    }
    s.begun = true;
    return 1;
}

void GpuRows(void* ctx, unsigned char** images, int first, int rows)
{
    GpuSink& s = *static_cast<GpuSink*>(ctx);
    const uint8_t* ch[4] = {};
    for (int k = 0; k < s.channels; ++k) ch[k] = images[s.src[k]];
    s.rows.Put(ch, first, rows);
}

struct SinkSet {
    explicit SinkSet(const EXRScanlineSink* sink) { tinyexr_set_scanline_sink(sink); }
    ~SinkSet() { tinyexr_set_scanline_sink(nullptr); }
};

// Rows a scanline block of this compression holds (tinyexr's num_scanline_blocks).
uint32_t BlockLines(int compression)
{
    switch (compression) {
    case TINYEXR_COMPRESSIONTYPE_ZIP: case TINYEXR_COMPRESSIONTYPE_PXR24: case TINYEXR_COMPRESSIONTYPE_ZFP: return 16;
    case TINYEXR_COMPRESSIONTYPE_PIZ: case TINYEXR_COMPRESSIONTYPE_B44: case TINYEXR_COMPRESSIONTYPE_B44A: return 32;
    default: return 1;
    }
}

// A page of an OpenEXR file: the channels shown as R, G, B and A (A -1: alpha 1).
struct ExrPage {
    int src[4] = {-1, -1, -1, -1};
    int rank = 0;      // which is shown first: the highest, the first of those
    std::string name;  // for the info panel ("layer ViewLayer.Combined", "channel Depth.Z")
};

// The file's pages, the one shown first at the front. A channel's layer is its name up to the last dot (Blender's
// ViewLayer.Combined.R, an AOV's diffuse.R; none for R), its part the rest. Each layer with R, G and B is a page in
// colour (its A the alpha), one with X, Y and Z (a normal, a vector) shows them as R, G and B, one with Y (luminance)
// in gray, and every channel left over is a page of its own, in gray: each channel is on a page. A part that comes
// twice in a layer is its last channel, as tinyexr has it. The first page: the R, G, B without a layer (the image
// itself, as before; the default view of a multi-view file), then Blender's composite (Composite.Combined), then a
// layer named Combined (its view layer's render), then the first in colour, else the first. A file of one channel
// is one page, that channel in all four as tinyexr's LoadEXRFromMemory makes it.
std::vector<ExrPage> ExrPages(const EXRHeader& hd)
{
    std::vector<ExrPage> pages;
    if (hd.num_channels == 1) {
        pages.push_back({{0, 0, 0, 0}, 0, {}});
        return pages;
    }
    struct Layer {
        std::string key;   // the name up to and with the last dot: none for R, "." for .R (not R's layer)
        std::string name;  // without that dot (the key, a lone ".", as it is)
        std::vector<std::pair<std::string, int>> parts;  // part, channel
        int Find(const char* part) const
        {
            int c = -1;
            for (const auto& p : parts)
                if (p.first == part) c = p.second;
            return c;
        }
    };
    std::vector<Layer> layers;
    for (int c = 0; c < hd.num_channels; ++c) {
        const std::string name = hd.channels[c].name;
        const size_t dot = name.rfind('.');
        const std::string key = dot == std::string::npos ? std::string() : name.substr(0, dot + 1);
        const std::string part = dot == std::string::npos ? name : name.substr(dot + 1);
        auto it = std::find_if(layers.begin(), layers.end(), [&](const Layer& l) { return l.key == key; });
        if (it == layers.end())
            it = layers.insert(layers.end(), Layer{key, key.size() > 1 ? key.substr(0, key.size() - 1) : key, {}});
        it->parts.emplace_back(part, c);
    }
    const auto hasPart = [](const std::string& layer, const char* part) {
        for (size_t at = 0; at <= layer.size();) {
            size_t end = layer.find('.', at);
            if (end == std::string::npos) end = layer.size();
            if (layer.compare(at, end - at, part) == 0) return true;
            at = end + 1;
        }
        return false;
    };
    for (const Layer& l : layers) {
        std::vector<int> used;
        const auto add = [&](int r, int g, int b, int a, int rank, const std::string& what) {
            ExrPage p;
            p.src[0] = r, p.src[1] = g, p.src[2] = b, p.src[3] = a;
            p.rank = rank;
            p.name = what;
            pages.push_back(p);
            for (int c : {r, g, b, a})
                if (c >= 0) used.push_back(c);
        };
        const int a = l.Find("A");
        const std::string layerName = "layer " + l.name;
        if (l.Find("R") >= 0 && l.Find("G") >= 0 && l.Find("B") >= 0) {
            const int rank = l.name.empty()                                                    ? 5
                             : l.name.rfind("Composite.", 0) == 0 && hasPart(l.name, "Combined") ? 3
                             : hasPart(l.name, "Combined")                                     ? 2
                                                                                               : 1;
            add(l.Find("R"), l.Find("G"), l.Find("B"), a, rank,
                l.name.empty() ? (a >= 0 ? "layer RGBA" : "layer RGB") : layerName);
        } else if (l.Find("X") >= 0 && l.Find("Y") >= 0 && l.Find("Z") >= 0) {
            add(l.Find("X"), l.Find("Y"), l.Find("Z"), a, 0, l.name.empty() ? "layer XYZ" : layerName);
        } else if (l.Find("Y") >= 0) {
            const int y = l.Find("Y");
            add(y, y, y, a, l.name.empty() ? 4 : 0, l.name.empty() ? "layer Y" : layerName);
        }
        for (const auto& p : l.parts)
            if (std::find(used.begin(), used.end(), p.second) == used.end()) {
                const int c = p.second;
                add(c, c, c, -1, 0, std::string("channel ") + hd.channels[c].name);
            }
    }
    const auto first = std::max_element(pages.begin(), pages.end(),
                                        [](const ExrPage& x, const ExrPage& y) { return x.rank < y.rank; });
    if (first != pages.end()) std::rotate(pages.begin(), first, first + 1);
    return pages;
}

constexpr int kNoGpu = INT_MIN;

// 1 decoded, 0 not (err), -1 not through the integrated GPU (why, when it was asked to and turned it down or failed):
// to be decoded again without it. gpuWait: kNoGpu, or how long to wait for the GPU (exrgpu::Rows::Begin).
int DecodeExrOnce(const uint8_t* data, size_t size, uint32_t page, Image& out, std::string& err, int gpuWait,
                  std::string& why)
{
    // As LoadEXRFromMemory: the version, the header, HALF channels read as FLOAT (but for the GPU), the image.
    ExrParts x;
    EXRVersion version;
    InitEXRHeader(&x.header);
    x.headerSet = true;
    int ret = ParseEXRVersionFromMemory(&version, data, size);
    if (ret != TINYEXR_SUCCESS) {
        std::stringstream ss;
        ss << "Failed to parse EXR version. code(" << ret << ")";
        err = "EXR: " + ss.str();
        return 0;
    }
    const char* e = nullptr;
    auto fail = [&] {
        err = std::string("EXR: ") + (e ? e : "decode failed");
        if (e) FreeEXRErrorMessage(e);
        return 0;
    };
    if (ParseEXRHeaderFromMemory(&x.header, &version, data, size, &e) != TINYEXR_SUCCESS) return fail();
    EXRHeader& hd = x.header;

    bool sampled = true;  // every channel at every pixel
    for (int c = 0; c < hd.num_channels; ++c)
        sampled &= hd.channels[c].x_sampling == 1 && hd.channels[c].y_sampling == 1;
    const std::vector<ExrPage> pages = ExrPages(hd);
    if (pages.empty()) {  // (a header without channels)
        err = "EXR: R channel not found";
        return 0;
    }
    if (page >= pages.size()) {
        err = "EXR: no such page";
        return 0;
    }
    const ExrPage& pg = pages[page];
    const int* const src = pg.src;
    const bool single = hd.num_channels == 1;  // (the file's one channel in all four)
    // A page in gray (one channel in R, G and B; a file of one channel, alpha that channel) is made gray straight away:
    // its channel, with its alpha when it has one, as CollapseGrayRGB and DropOpaqueAlpha would leave the RGBA, without
    // writing four samples a pixel and copying them twice. 46 MP on 32 threads: a file of one half channel 110 ms on the
    // CPU and 96 through the iGPU (RGBA) before, 40 now; a depth page of a layered file 267 -> 161.
    const bool grayPage = src[0] == src[1] && src[1] == src[2];
    const uint32_t oc = grayPage ? (src[3] >= 0 ? 2 : 1) : 4;
    // The page and what it shows, for the info panel: nothing to say of a file of one page of R, G, B (and A) or of
    // one channel, as before.
    const auto label = [&] {
        out.page = page;
        out.pageCount = pages.size() > 1 ? uint32_t(pages.size()) : 0;
        if (pages.size() > 1 || (!single && pg.rank != 5))
            out.details = pg.name;
    };

    // A scanline image goes row by row into the picture (otherwise the image is loaded whole and then put together).
    RowSink rows;
    rows.out = &out;
    std::copy(src, src + 4, rows.src);
    rows.oc = oc;
    const EXRScanlineSink sink = {&rows, SinkBegin, SinkRows};
    const bool sunk = !hd.tiled && sampled;

    // Through the integrated GPU: such an image of half R, G and B (and A), its rows' halves. Not a gray page: the GPU
    // writes RGBA, and the CPU writes the gray picture faster (above).
    GpuSink gs;
    const EXRScanlineSink gpuSink = {&gs, GpuBegin, GpuRows};
    bool viaGpu = false;
    if (gpuWait != kNoGpu) {
        gs.channels = src[3] >= 0 ? 4 : 3;
        bool half = sunk && !grayPage;
        for (int k = 0; k < gs.channels && half; ++k) {
            gs.src[k] = src[k];
            half = hd.pixel_types[src[k]] == TINYEXR_PIXELTYPE_HALF;
        }
        const int64_t w = int64_t(hd.data_window.max_x) - hd.data_window.min_x + 1;
        const int64_t h = int64_t(hd.data_window.max_y) - hd.data_window.min_y + 1;
        viaGpu = half && w > 0 && h > 0 && uint64_t(w) * uint64_t(h) >= exrgpu::kMinPixels &&
                 uint64_t(w) * uint64_t(h) * 16 <= exrgpu::kMaxBytes;
        gs.blockLines = BlockLines(hd.compression_type);
        // A compressed image's blocks keep the CPU threads busy, and a new buffer for the pixels costs tens of ms
        // before the GPU can write it (its memory cleared, 46 MP), where tinyexr alone has its threads clear theirs as
        // they write: with many threads tinyexr alone is as fast or faster, unless a buffer is kept. 46 MP with a new
        // buffer, the decode in the log: ZIP 98 ms against 116-119 on 16 threads, 98-102 against 92-94 on 24; PIZ 125
        // against 139-149 on 24, 126-134 against 125-128 on 32 (i9-14900HX, Intel UHD, 2026-12-19). Forced (deneb-cli
        // --igpu): the GPU all the same.
        const unsigned busyFrom = gs.blockLines >= 32 ? 28 : gs.blockLines >= 16 ? 20 : 0;
        if (viaGpu && busyFrom && gpuWait >= 0 && MaxThreads() >= busyFrom &&
            !exrgpu::PixelsKept(uint64_t(w) * uint64_t(h) * 16)) {
            if (LogEnabled()) Log("EXR: compression %d on %u threads, no buffer kept: tinyexr alone", hd.compression_type, MaxThreads());
            viaGpu = false;
        }
        if (!viaGpu) return -1;  // (not one it takes: nothing to say)
        gs.waitMs = gpuWait;
    } else {
        // The page's half channels read as floats; the others' halves are left as they are (not shown: a layered
        // file's other passes are not made floats for nothing).
        for (int k = 0; k < 4; ++k)
            if (src[k] >= 0 && hd.pixel_types[src[k]] == TINYEXR_PIXELTYPE_HALF)
                hd.requested_pixel_types[src[k]] = TINYEXR_PIXELTYPE_FLOAT;
    }

    InitEXRImage(&x.image);
    x.imageSet = true;
    const double t0 = NowMs();
    {
        SinkSet set(viaGpu ? &gpuSink : sunk ? &sink : nullptr);
        if (LoadEXRImageFromMemory(&x.image, &hd, data, size, &e) != TINYEXR_SUCCESS) {
            if (viaGpu && !gs.begun) {  // the GPU did not take it, or its buffers failed (or the file failed before
                if (e) FreeEXRErrorMessage(e);  // its rows began: tinyexr alone says so again): nothing decoded yet
                why = gs.why;
                if (!why.empty()) Log("EXR: %s, decoding with tinyexr alone", why.c_str());
                return -1;
            }
            return fail();  // (the file's: as tinyexr alone)
        }
    }
    const double t1 = NowMs();
    if (viaGpu) {
        std::string w;
        if (gs.rows.Finish(out, w) != exrgpu::Result::Done) {
            why = "the iGPU's part failed: " + w;
            Log("EXR: %s, decoding again with tinyexr alone", why.c_str());
            return -1;
        }
        FreeEXRImage(&x.image);
        x.imageSet = false;
        const double t2 = NowMs();
        CollapseGrayRGB(out);
        if (LogEnabled())
            Log("exr: %dx%d, %d channels, compression %d, page %u/%zu (%s): decoded through the iGPU in %.1f ms, gray "
                "check %.1f", out.width, out.height, hd.num_channels, hd.compression_type, page + 1, pages.size(),
                pg.name.c_str(), t2 - t0, NowMs() - t2);
        out.color.primaries = ColorInfo::kBT709;
        out.color.transfer = ColorInfo::kLinear;
        out.format = "OpenEXR";
        label();
        return 1;
    }
    const EXRImage& im = x.image;

    const size_t width = size_t(im.width), height = size_t(im.height);
    if (!sunk) out.Allocate(uint32_t(im.width), uint32_t(im.height), oc, PixelType::F32, 32);
    uint32_t* o = reinterpret_cast<uint32_t*>(out.pixels.data());
    if (sunk) {
        // Rows no block gave (a damaged file): as tinyexr's new planes left them, zeros (alpha 1 without A).
        for (size_t y = 0; y < height; ++y)
            if (!rows.done[y])
                for (size_t i = 0; i < width; ++i) {
                    uint32_t* p = o + (y * width + i) * oc;
                    std::fill(p, p + oc, 0u);
                    if (oc == 4 && src[3] < 0) p[3] = kOne;
                }
    } else if (hd.tiled) {
        // Each tile into its place (the image's edge cuts the last ones). The image's rows are put together side by
        // side, each from the tiles across it, when every tile has a place of its own within the image; otherwise (a
        // damaged file) tile by tile in the file's order, the last tile at a place kept, as tinyexr has it.
        const size_t tw = size_t(hd.tile_size_x), th = size_t(hd.tile_size_y);
        const size_t nx = (width + tw - 1) / tw, ny = (height + th - 1) / th;
        std::vector<int> grid(nx * ny, -1);
        bool apart = true;
        for (int it = 0; it < im.num_tiles && apart; ++it) {
            const EXRTile& t = im.tiles[it];
            const size_t tx = size_t(t.offset_x), ty = size_t(t.offset_y);
            apart = tx < nx && ty < ny && grid[ty * nx + tx] < 0;
            if (apart) grid[ty * nx + tx] = it;
        }
        if (apart) {
            ParallelRange(height, 16, [&](size_t y0, size_t y1) {
                for (size_t y = y0; y < y1; ++y) {
                    const size_t ty = y / th, j = y % th;
                    for (size_t tx = 0; tx < nx; ++tx) {
                        const int it = grid[ty * nx + tx];
                        if (it < 0) continue;  // no tile there: left as it is, as tinyexr leaves it
                        const size_t x0 = tx * tw;
                        PutPixels(o + (y * width + x0) * oc, im.tiles[it].images, src, oc, j * tw,
                                  std::min(tw, width - x0));
                    }
                }
            });
        } else {
            for (int it = 0; it < im.num_tiles; ++it) {
                const EXRTile& t = im.tiles[it];
                for (size_t j = 0; j < th; ++j) {
                    const size_t jj = size_t(t.offset_y) * th + j;
                    if (jj >= height) continue;
                    for (size_t i = 0; i < tw; ++i) {
                        const size_t ii = size_t(t.offset_x) * tw + i;
                        if (ii < width) PutPixels(o + (ii + jj * width) * oc, t.images, src, oc, i + j * tw, 1);
                    }
                }
            }
        }
    } else {
        ParallelRange(height, 16, [&](size_t y0, size_t y1) {
            PutPixels(o + y0 * width * oc, im.images, src, oc, y0 * width, (y1 - y0) * width);
        });
    }
    const double t2 = NowMs();
    FreeEXRImage(&x.image);
    x.imageSet = false;
    const double t3 = NowMs();
    CollapseGrayRGB(out);
    if (LogEnabled())
        Log("exr: %dx%d, %d channels, compression %d%s, page %u/%zu (%s): decoded in %.1f ms%s, RGBA in %.1f ms, freed "
            "in %.1f, gray check %.1f", im.width, im.height, hd.num_channels, hd.compression_type,
            hd.tiled ? ", tiled" : "", page + 1, pages.size(), pg.name.c_str(), t1 - t0,
            sunk ? " (rows straight to RGBA)" : "", t2 - t1, t3 - t2, NowMs() - t3);
    // Scene-linear, BT.709 primaries (the chromaticities attribute is not read). Not Managed(): EXR files here are
    // often data (depth, sensor values), so the display stays the min..max / 0..1 window as before.
    out.color.primaries = ColorInfo::kBT709;
    out.color.transfer = ColorInfo::kLinear;
    out.format = "OpenEXR";
    out.decoder = "tinyexr";
    label();
    return 1;
}

} // namespace

bool DecodeExr(const uint8_t* data, size_t size, Image& out, std::string& err, const DecodeOptions& opt)
{
    (void)kExrHooked;
    std::string why;
    if (opt.igpu && opt.exrPath != CpuGpu::ForceCpu) {
        if (opt.exrPath == CpuGpu::ForceIgpu) {
            exrgpu::StartInit();
            exrgpu::WaitReady(30000);
        } else if (opt.gpuWait && exrgpu::GetState() == exrgpu::State::Starting) {
            exrgpu::WaitReady(300);  // the image on screen as the iGPU starts (after Deneb's first frame)
        }
        if (exrgpu::GetState() == exrgpu::State::Ready) {
            // the image on screen waits a moment for a neighbour's decode, a neighbour read ahead not at all
            const int waitMs = opt.exrPath == CpuGpu::ForceIgpu ? -1 : opt.gpuWait ? 100 : 0;
            const int r = DecodeExrOnce(data, size, opt.page, out, err, waitMs, why);
            if (r >= 0) return r == 1;
        }
    }
    const bool ok = DecodeExrOnce(data, size, opt.page, out, err, kNoGpu, why) == 1;
    if (ok && !why.empty()) out.decoderWhy = why;
    return ok;
}

} // namespace deneb
