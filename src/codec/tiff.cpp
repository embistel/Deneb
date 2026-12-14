// TIFF / BigTIFF via libtiff from memory. 8/16/32-bit integer and float samples, gray/RGB(A), strips or
// tiles, contiguous or planar. Compressed strips/tiles decode in parallel (one TIFF handle per thread).
// Anything else (CMYK, YCbCr subsampling, 1-bit, palette) falls back to libtiff's RGBA path.
#include "codec/codec.h"
#include "util.h"

#include <windows.h>
#include <tiffio.h>

#include <algorithm>
#include <atomic>
#include <vector>

namespace deneb {

namespace {
struct Mem {
    const uint8_t* d;
    size_t n;
    toff_t pos;
};
tmsize_t MemRead(thandle_t h, void* buf, tmsize_t size)
{
    auto* m = static_cast<Mem*>(h);
    if (m->pos >= m->n) return 0;
    tmsize_t k = std::min<tmsize_t>(size, tmsize_t(m->n - m->pos));
    std::memcpy(buf, m->d + m->pos, size_t(k));
    m->pos += toff_t(k);
    return k;
}
tmsize_t MemWrite(thandle_t, void*, tmsize_t) { return 0; }
toff_t MemSeek(thandle_t h, toff_t off, int whence)
{
    auto* m = static_cast<Mem*>(h);
    toff_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? m->pos : toff_t(m->n);
    m->pos = base + off;
    return m->pos;
}
int MemClose(thandle_t) { return 0; }
toff_t MemSize(thandle_t h) { return toff_t(static_cast<Mem*>(h)->n); }
int MemMap(thandle_t h, void** base, toff_t* size)
{
    auto* m = static_cast<Mem*>(h);
    *base = const_cast<uint8_t*>(m->d);
    *size = toff_t(m->n);
    return 1;
}
void MemUnmap(thandle_t, void*, toff_t) {}

struct Handle {
    Mem mem;
    TIFF* tif = nullptr;
    Handle(const uint8_t* d, size_t n) : mem{d, n, 0}
    {
        tif = TIFFClientOpen("memory", "rm", &mem, MemRead, MemWrite, MemSeek, MemClose, MemSize, MemMap, MemUnmap);
    }
    ~Handle() { if (tif) TIFFClose(tif); }
    Handle(const Handle&) = delete;
};

thread_local std::string t_tiffError;
void TiffErrorHandler(const char* module, const char* fmt, va_list ap)
{
    char buf[512];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    if (t_tiffError.empty()) t_tiffError = std::string(module ? module : "TIFF") + ": " + buf;
}
void TiffWarningHandler(const char*, const char*, va_list) {}

float HalfToFloat(uint16_t h)
{
    const uint32_t sign = (h & 0x8000u) << 16, ex = (h >> 10) & 0x1Fu, man = h & 0x3FFu;
    if (ex == 0) {  // zero / subnormal
        float m = std::ldexp(float(man), -24);
        return sign ? -m : m;
    }
    uint32_t f = ex == 31 ? sign | 0x7F800000u | (man << 13) : sign | ((ex + 112u) << 23) | (man << 13);
    float v;
    std::memcpy(&v, &f, 4);
    return v;
}

void SetTiffHandlers()
{
    static const bool s_init = [] {
        TIFFSetErrorHandler(TiffErrorHandler);
        TIFFSetWarningHandler(TiffWarningHandler);
        return true;
    }();
    (void)s_init;
}
}

void TiffSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta, uint32_t page)
{
    // The ICC profile of the page on screen. libtiff reads the directory, not the strips.
    SetTiffHandlers();
    t_tiffError.clear();
    Handle h(data, size);
    if (!h.tif) return;
    if (page > 0 && !TIFFSetDirectory(h.tif, tdir_t(page))) return;
    uint32_t count = 0;
    void* icc = nullptr;
    if (TIFFGetField(h.tif, TIFFTAG_ICCPROFILE, &count, &icc) && icc && count) {
        meta.icc.Resize(count);
        std::memcpy(meta.icc.data(), icc, count);
    }
}

bool TiffWriteXmp(const std::wstring& path, const std::string& packet, std::string& err)
{
    // On a copy, put in place of the file once it is whole: a failure leaves the file as it was.
    return WriteFileSafely(path, err, [&](const std::wstring& tmp) {
        if (!CopyFileW(path.c_str(), tmp.c_str(), FALSE)) {
            err = "cannot copy the file";
            return false;
        }
        SetFileAttributesW(tmp.c_str(), FILE_ATTRIBUTE_NORMAL);
        SetTiffHandlers();
        t_tiffError.clear();
        TIFF* tif = TIFFOpenW(tmp.c_str(), "r+");
        if (!tif) {
            err = t_tiffError.empty() ? "TIFF: cannot open the file for writing" : t_tiffError;
            return false;
        }
        bool ok = TIFFSetField(tif, TIFFTAG_XMLPACKET, uint32_t(packet.size()), packet.data()) == 1;
        ok = ok && TIFFRewriteDirectory(tif) == 1;
        TIFFClose(tif);
        if (!ok) err = t_tiffError.empty() ? "TIFF: cannot write the directory" : t_tiffError;
        return ok;
    });
}

bool TiffSetOrientation(const std::wstring& path, int o, std::string& err)
{
    SetTiffHandlers();
    t_tiffError.clear();
    TIFF* tif = TIFFOpenW(path.c_str(), "r+");
    if (!tif) {
        err = t_tiffError.empty() ? "TIFF: cannot open the file for writing" : t_tiffError;
        return false;
    }
    bool ok = TIFFSetField(tif, TIFFTAG_ORIENTATION, uint16_t(o)) == 1;
    ok = ok && TIFFRewriteDirectory(tif) == 1;
    TIFFClose(tif);
    if (!ok) err = t_tiffError.empty() ? "TIFF: cannot write the directory" : t_tiffError;
    return ok;
}

bool DecodeTiff(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    return DecodeTiffPage(data, size, 0, out, err);
}

bool DecodeTiffPage(const uint8_t* data, size_t size, uint32_t page, Image& out, std::string& err, uint64_t maxPixels)
{
    SetTiffHandlers();
    t_tiffError.clear();
    Handle h(data, size);
    if (!h.tif) { err = t_tiffError.empty() ? "TIFF: cannot open" : t_tiffError; return false; }
    TIFF* tif = h.tif;
    // Every IFD in the chain is a page (reduced-resolution images too, as other viewers list them). The first page
    // is read exactly as a single-page file; a later one is switched to before any of its fields is read.
    const int pages = TIFFNumberOfDirectories(tif);
    if (page > 0 && (int64_t(page) >= pages || !TIFFSetDirectory(tif, tdir_t(page)))) {
        err = t_tiffError.empty() ? Format("TIFF: no page %u (the file has %d)", page + 1, pages) : t_tiffError;
        return false;
    }
    uint32_t w = 0, ht = 0;
    uint16_t spp = 1, bps = 1, sf = SAMPLEFORMAT_UINT, photo = PHOTOMETRIC_MINISBLACK, planar = PLANARCONFIG_CONTIG, comp = COMPRESSION_NONE;
    TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &ht);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLEFORMAT, &sf);
    TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &planar);
    TIFFGetFieldDefaulted(tif, TIFFTAG_COMPRESSION, &comp);
    if (!TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photo)) photo = spp >= 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK;
    if (!w || !ht) { err = "TIFF: no image size"; return false; }
    if (maxPixels && uint64_t(w) * ht > maxPixels) { err = Format("TIFF: page %u is %ux%u, too large here", page + 1, w, ht); return false; }
    // The orientation tag (as EXIF's, which copies it): the pixels are read as stored, then turned (libtiff's RGBA
    // reader would flip them, but not turn them a quarter).
    uint16_t orient = ORIENTATION_TOPLEFT;
    TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &orient);
    if (orient < 1 || orient > 8) orient = ORIENTATION_TOPLEFT;

    if (photo == PHOTOMETRIC_YCBCR && comp == COMPRESSION_JPEG) {
        TIFFSetField(tif, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB);
        photo = PHOTOMETRIC_RGB;
    }
    const bool direct = (bps == 8 || bps == 16 || bps == 32) &&
                        (photo == PHOTOMETRIC_MINISBLACK || photo == PHOTOMETRIC_MINISWHITE || photo == PHOTOMETRIC_RGB) &&
                        spp >= 1 && spp <= 8 && (sf == SAMPLEFORMAT_UINT || sf == SAMPLEFORMAT_INT || sf == SAMPLEFORMAT_IEEEFP) &&
                        !(bps == 8 && sf == SAMPLEFORMAT_IEEEFP);
    if (direct) {
        const bool rgb = photo == PHOTOMETRIC_RGB && spp >= 3;
        const uint32_t colorCh = rgb ? 3 : 1;
        const uint32_t useCh = std::min<uint32_t>(spp, colorCh + 1);  // color + optional alpha (extra sample)
        const bool toFloat = sf == SAMPLEFORMAT_IEEEFP || sf == SAMPLEFORMAT_INT || bps == 32;
        const PixelType type = toFloat ? PixelType::F32 : bps == 16 ? PixelType::U16 : PixelType::U8;
        out.Allocate(w, ht, useCh, type, toFloat ? 32 : bps);
        const size_t sb = bps / 8;
        const bool tiled = TIFFIsTiled(tif) != 0;
        uint32_t tw = w, th = 0;
        if (tiled) {
            TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tw);
            TIFFGetField(tif, TIFFTAG_TILELENGTH, &th);
        } else {
            TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &th);
            th = std::min(th, ht);
        }
        if (!tw || !th) { err = "TIFF: bad strip/tile size"; return false; }
        const uint32_t nChunks = tiled ? TIFFNumberOfTiles(tif) : TIFFNumberOfStrips(tif);
        const uint32_t tilesAcross = tiled ? (w + tw - 1) / tw : 1;
        const uint32_t chunksPerPlane = planar == PLANARCONFIG_SEPARATE ? nChunks / spp : nChunks;
        const uint32_t samplesPerChunkPixel = planar == PLANARCONFIG_SEPARATE ? 1 : spp;
        const tmsize_t chunkBytes = tiled ? TIFFTileSize(tif) : TIFFStripSize(tif);
        const bool invert = photo == PHOTOMETRIC_MINISWHITE;
        const uint32_t oc = out.channels;
        std::atomic<bool> failed{false};

        auto storeChunk = [&](uint32_t chunk, const uint8_t* buf) {
            const uint32_t plane = planar == PLANARCONFIG_SEPARATE ? chunk / chunksPerPlane : 0;
            const uint32_t idx = chunk % chunksPerPlane;
            const uint32_t x0 = tiled ? (idx % tilesAcross) * tw : 0;
            const uint32_t y0 = tiled ? (idx / tilesAcross) * th : idx * th;
            const uint32_t cw = std::min(tw, w > x0 ? w - x0 : 0), chh = std::min(th, ht > y0 ? ht - y0 : 0);
            for (uint32_t yy = 0; yy < chh; ++yy) {
                const uint8_t* src = buf + size_t(yy) * tw * samplesPerChunkPixel * sb;
                uint8_t* row = out.Row(y0 + yy);
                for (uint32_t xx = 0; xx < cw; ++xx) {
                    for (uint32_t s = 0; s < samplesPerChunkPixel; ++s) {
                        const uint32_t c = planar == PLANARCONFIG_SEPARATE ? plane : s;
                        if (c >= useCh) continue;
                        const uint8_t* sp = src + (size_t(xx) * samplesPerChunkPixel + s) * sb;
                        const size_t di = size_t(x0 + xx) * oc + c;
                        if (type == PixelType::U8) {
                            uint8_t v = *sp;
                            row[di] = invert && c < colorCh ? uint8_t(255 - v) : v;
                        } else if (type == PixelType::U16) {
                            uint16_t v;
                            std::memcpy(&v, sp, 2);
                            reinterpret_cast<uint16_t*>(row)[di] = invert && c < colorCh ? uint16_t(65535 - v) : v;
                        } else {
                            float v = 0;
                            if (sf == SAMPLEFORMAT_IEEEFP) {
                                if (bps == 32) std::memcpy(&v, sp, 4);
                                else if (bps == 16) {
                                    uint16_t hv;
                                    std::memcpy(&hv, sp, 2);
                                    v = HalfToFloat(hv);
                                }
                            } else if (sf == SAMPLEFORMAT_INT) {
                                if (bps == 8) v = float(*reinterpret_cast<const int8_t*>(sp));
                                else if (bps == 16) { int16_t iv; std::memcpy(&iv, sp, 2); v = float(iv); }
                                else { int32_t iv; std::memcpy(&iv, sp, 4); v = float(iv); }
                            } else {
                                uint32_t uv; std::memcpy(&uv, sp, 4); v = float(uv);
                            }
                            reinterpret_cast<float*>(row)[di] = v;
                        }
                    }
                }
            }
        };

        const bool parallel = comp != COMPRESSION_NONE && nChunks >= 8 && size_t(w) * ht >= (size_t(1) << 20);
        if (parallel) {
            const size_t workers = std::min<size_t>(MaxThreads(), nChunks);
            std::atomic<uint32_t> next{0};
            ParallelFor(workers, [&](size_t) {
                Handle local(data, size);
                if (!local.tif || (page > 0 && !TIFFSetDirectory(local.tif, tdir_t(page)))) { failed = true; return; }
                if (photo == PHOTOMETRIC_RGB && comp == COMPRESSION_JPEG) TIFFSetField(local.tif, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB);
                Buffer buf{size_t(chunkBytes)};
                uint32_t c;
                while ((c = next.fetch_add(1)) < nChunks && !failed) {
                    tmsize_t r = tiled ? TIFFReadEncodedTile(local.tif, c, buf.data(), chunkBytes)
                                       : TIFFReadEncodedStrip(local.tif, c, buf.data(), chunkBytes);
                    if (r < 0) { failed = true; return; }
                    storeChunk(c, buf.data());
                }
            });
        } else {
            Buffer buf{size_t(chunkBytes)};
            for (uint32_t c = 0; c < nChunks && !failed; ++c) {
                tmsize_t r = tiled ? TIFFReadEncodedTile(tif, c, buf.data(), chunkBytes) : TIFFReadEncodedStrip(tif, c, buf.data(), chunkBytes);
                if (r < 0) failed = true;
                else storeChunk(c, buf.data());
            }
        }
        if (failed) { err = t_tiffError.empty() ? "TIFF: read error" : t_tiffError; return false; }
        // Pad RGB to opaque RGBA.
        if (useCh == 3) {
            for (uint32_t y = 0; y < ht; ++y) {
                uint8_t* row = out.Row(y);
                for (uint32_t x = 0; x < w; ++x) {
                    if (type == PixelType::U8) row[size_t(x) * 4 + 3] = 255;
                    else if (type == PixelType::U16) reinterpret_cast<uint16_t*>(row)[size_t(x) * 4 + 3] = 65535;
                    else reinterpret_cast<float*>(row)[size_t(x) * 4 + 3] = 1.0f;
                }
            }
        }
        out.decoder = parallel ? "libtiff (parallel)" : "libtiff";
    } else {
        // Generic path: libtiff converts to 8-bit RGBA (handles palette, CMYK, YCbCr, 1/2/4-bit, ...).
        out.Allocate(w, ht, 4, PixelType::U8, 8);
        if (!TIFFReadRGBAImageOriented(tif, w, ht, reinterpret_cast<uint32_t*>(out.pixels.data()), orient, 0)) {
            err = t_tiffError.empty() ? "TIFF: unsupported layout" : t_tiffError;
            return false;
        }
        uint16_t extra = 0;
        uint16_t* extraTypes = nullptr;
        TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &extra, &extraTypes);
        out.srcChannels = extra ? 4 : 3;
        if (photo == PHOTOMETRIC_PALETTE || photo == PHOTOMETRIC_MINISBLACK || photo == PHOTOMETRIC_MINISWHITE) CollapseGrayRGB(out);
        out.decoder = "libtiff (RGBA)";
    }
    if (orient != ORIENTATION_TOPLEFT) {
        ApplyOrientation(out, orient);
        out.orientation = orient;
    }
    static const char* kComp[] = {"", "none", "CCITT RLE", "CCITT G3", "CCITT G4", "LZW", "OJPEG", "JPEG"};
    std::string cname = comp < 8 ? kComp[comp] : comp == COMPRESSION_ADOBE_DEFLATE || comp == COMPRESSION_DEFLATE ? "deflate"
                                               : comp == COMPRESSION_ZSTD ? "zstd" : comp == COMPRESSION_LZMA ? "lzma"
                                               : comp == COMPRESSION_WEBP ? "webp" : comp == COMPRESSION_PACKBITS ? "packbits" : Format("compression %u", comp);
    out.page = page;
    out.pageCount = pages > 1 ? uint32_t(pages) : 0;
    out.details = cname + (pages > 1 ? Format(", page %u/%d", page + 1, pages) : std::string()) +
                  (photo == PHOTOMETRIC_MINISWHITE ? ", min-is-white" : "") + (spp > 1 && photo != PHOTOMETRIC_RGB ? ", extra samples" : "");
    out.format = "TIFF";
    return true;
}

} // namespace deneb
