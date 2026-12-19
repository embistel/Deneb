// OpenEXR via tinyexr (RGBA float), as tinyexr's LoadEXRFromMemory makes it: R, G, B and A by name (alpha 1 without
// A), a single-channel image's channel in all four. Deneb's tinyexr (ports/tinyexr) decodes an image's scanline blocks
// or tiles on every thread, through tinyexr_run_workers, pointed here at the shared pool. A scanline image's rows come
// straight here block by block (tinyexr_set_scanline_sink) and go into the RGBA picture as they come; a tiled image's
// tiles are put together into it afterwards, the image's rows side by side.
#include "codec/codec.h"

#include <tinyexr.h>

#include <algorithm>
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

struct SinkSet {
    explicit SinkSet(const EXRScanlineSink* sink) { tinyexr_set_scanline_sink(sink); }
    ~SinkSet() { tinyexr_set_scanline_sink(nullptr); }
};

} // namespace

bool DecodeExr(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    (void)kExrHooked;
    // As LoadEXRFromMemory: the version, the header, HALF channels read as FLOAT, the image.
    ExrParts x;
    EXRVersion version;
    InitEXRHeader(&x.header);
    x.headerSet = true;
    int ret = ParseEXRVersionFromMemory(&version, data, size);
    if (ret != TINYEXR_SUCCESS) {
        std::stringstream ss;
        ss << "Failed to parse EXR version. code(" << ret << ")";
        err = "EXR: " + ss.str();
        return false;
    }
    const char* e = nullptr;
    auto fail = [&] {
        err = std::string("EXR: ") + (e ? e : "decode failed");
        if (e) FreeEXRErrorMessage(e);
        return false;
    };
    if (ParseEXRHeaderFromMemory(&x.header, &version, data, size, &e) != TINYEXR_SUCCESS) return fail();
    EXRHeader& hd = x.header;
    for (int i = 0; i < hd.num_channels; ++i)
        if (hd.pixel_types[i] == TINYEXR_PIXELTYPE_HALF) hd.requested_pixel_types[i] = TINYEXR_PIXELTYPE_FLOAT;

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

    InitEXRImage(&x.image);
    x.imageSet = true;
    const double t0 = NowMs();
    {
        SinkSet set(sunk ? &sink : nullptr);
        if (LoadEXRImageFromMemory(&x.image, &hd, data, size, &e) != TINYEXR_SUCCESS) return fail();
    }
    const double t1 = NowMs();
    const EXRImage& im = x.image;

    if (!gray) {
        static const char* const kMissing[3] = {"R channel not found", "G channel not found", "B channel not found"};
        for (int k = 0; k < 3; ++k)
            if (idx[k] < 0) { err = std::string("EXR: ") + kMissing[k]; return false; }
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
    return true;
}

} // namespace deneb
