// OpenEXR via tinyexr (RGBA float), as tinyexr's LoadEXRFromMemory makes it: R, G, B and A by name (alpha 1 without
// A), a single-channel image's channel in all four. Deneb's tinyexr (ports/tinyexr) decodes an image's scanline blocks
// or tiles on every thread, through tinyexr_run_workers, pointed here at the shared pool. A scanline image's rows come
// straight here block by block (tinyexr_set_scanline_sink) and go into the RGBA picture as they come; a tiled image's
// tiles are put together into it afterwards, the image's rows side by side. A scanline image of half samples goes
// through the integrated GPU when it is up (codec/exrgpu.h): its rows' halves straight to the GPU, which makes the
// RGBA floats.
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

// n RGBA pixels at o from samples from.. of the channels src[] (R G B A; A -1: 1.0), each sample's 32 bits (a float;
// a UINT channel's bits, as tinyexr copies them).
inline void PutPixels(uint32_t* o, unsigned char* const* images, const int src[4], size_t from, size_t n)
{
    const uint32_t* r = reinterpret_cast<const uint32_t*>(images[src[0]]) + from;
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
    size_t width = 0, height = 0;
    std::vector<uint8_t> done;  // rows written
};

int SinkBegin(void* ctx, int w, int h)
{
    RowSink& s = *static_cast<RowSink*>(ctx);
    try {
        s.out->Allocate(uint32_t(w), uint32_t(h), 4, PixelType::F32, 32);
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
        PutPixels(o + y * s.width * 4, images, s.src, size_t(r) * s.width, s.width);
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

constexpr int kNoGpu = INT_MIN;

// 1 decoded, 0 not (err), -1 not through the integrated GPU (why, when it was asked to and turned it down or failed):
// to be decoded again without it. gpuWait: kNoGpu, or how long to wait for the GPU (exrgpu::Rows::Begin).
int DecodeExrOnce(const uint8_t* data, size_t size, Image& out, std::string& err, int gpuWait, std::string& why)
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

    int idx[4] = {-1, -1, -1, -1};  // R G B A (the last channel of a name, as tinyexr has it)
    bool sampled = true;            // every channel at every pixel
    for (int c = 0; c < hd.num_channels; ++c) {
        const char* name = hd.channels[c].name;
        if (!std::strcmp(name, "R")) idx[0] = c;
        else if (!std::strcmp(name, "G")) idx[1] = c;
        else if (!std::strcmp(name, "B")) idx[2] = c;
        else if (!std::strcmp(name, "A")) idx[3] = c;
        sampled &= hd.channels[c].x_sampling == 1 && hd.channels[c].y_sampling == 1;
    }
    const bool gray = hd.num_channels == 1;
    const bool rgb = idx[0] >= 0 && idx[1] >= 0 && idx[2] >= 0;
    const int src[4] = {gray ? 0 : idx[0], gray ? 0 : idx[1], gray ? 0 : idx[2], gray ? 0 : idx[3]};

    // A scanline image whose picture can be made goes row by row into it (otherwise the image is loaded whole as
    // before, and a decode error comes before a missing channel's, as in LoadEXRFromMemory).
    RowSink rows;
    rows.out = &out;
    std::copy(src, src + 4, rows.src);
    const EXRScanlineSink sink = {&rows, SinkBegin, SinkRows};
    const bool sunk = !hd.tiled && sampled && (gray || rgb);

    // Through the integrated GPU: such an image of half R, G, B (and A) or one half channel, its rows' halves.
    GpuSink gs;
    const EXRScanlineSink gpuSink = {&gs, GpuBegin, GpuRows};
    bool viaGpu = false;
    if (gpuWait != kNoGpu) {
        gs.channels = gray ? 1 : idx[3] >= 0 ? 4 : 3;
        bool half = sunk;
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
        for (int i = 0; i < hd.num_channels; ++i)
            if (hd.pixel_types[i] == TINYEXR_PIXELTYPE_HALF) hd.requested_pixel_types[i] = TINYEXR_PIXELTYPE_FLOAT;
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
            Log("exr: %dx%d, %d channels, compression %d: decoded through the iGPU in %.1f ms, gray check %.1f", out.width,
                out.height, hd.num_channels, hd.compression_type, t2 - t0, NowMs() - t2);
        out.color.primaries = ColorInfo::kBT709;
        out.color.transfer = ColorInfo::kLinear;
        out.format = "OpenEXR";
        return 1;
    }
    const EXRImage& im = x.image;

    if (!gray) {
        static const char* const kMissing[3] = {"R channel not found", "G channel not found", "B channel not found"};
        for (int k = 0; k < 3; ++k)
            if (idx[k] < 0) { err = std::string("EXR: ") + kMissing[k]; return 0; }
    }
    const size_t width = size_t(im.width), height = size_t(im.height);
    if (!sunk) out.Allocate(uint32_t(im.width), uint32_t(im.height), 4, PixelType::F32, 32);
    uint32_t* o = reinterpret_cast<uint32_t*>(out.pixels.data());
    if (sunk) {
        // Rows no block gave (a damaged file): as tinyexr's new planes left them, zeros (alpha 1 without A).
        for (size_t y = 0; y < height; ++y)
            if (!rows.done[y])
                for (size_t i = 0; i < width; ++i) {
                    uint32_t* p = o + (y * width + i) * 4;
                    p[0] = p[1] = p[2] = 0;
                    p[3] = src[3] >= 0 ? 0 : kOne;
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
                        PutPixels(o + (y * width + x0) * 4, im.tiles[it].images, src, j * tw, std::min(tw, width - x0));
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
                        if (ii < width) PutPixels(o + (ii + jj * width) * 4, t.images, src, i + j * tw, 1);
                    }
                }
            }
        }
    } else {
        ParallelRange(height, 16, [&](size_t y0, size_t y1) {
            PutPixels(o + y0 * width * 4, im.images, src, y0 * width, (y1 - y0) * width);
        });
    }
    const double t2 = NowMs();
    FreeEXRImage(&x.image);
    x.imageSet = false;
    const double t3 = NowMs();
    CollapseGrayRGB(out);
    if (LogEnabled())
        Log("exr: %dx%d, %d channels, compression %d%s: decoded in %.1f ms%s, RGBA in %.1f ms, freed in %.1f, gray check %.1f",
            im.width, im.height, hd.num_channels, hd.compression_type, hd.tiled ? ", tiled" : "", t1 - t0,
            sunk ? " (rows straight to RGBA)" : "", t2 - t1, t3 - t2, NowMs() - t3);
    // Scene-linear, BT.709 primaries (the chromaticities attribute is not read). Not Managed(): EXR files here are
    // often data (depth, sensor values), so the display stays the min..max / 0..1 window as before.
    out.color.primaries = ColorInfo::kBT709;
    out.color.transfer = ColorInfo::kLinear;
    out.format = "OpenEXR";
    out.decoder = "tinyexr";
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
            const int r = DecodeExrOnce(data, size, out, err, waitMs, why);
            if (r >= 0) return r == 1;
        }
    }
    const bool ok = DecodeExrOnce(data, size, out, err, kNoGpu, why) == 1;
    if (ok && !why.empty()) out.decoderWhy = why;
    return ok;
}

} // namespace deneb
