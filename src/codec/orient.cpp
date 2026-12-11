// Orientation tags of PNG and WebP files (and the dispatch for JPEG's, which jpegcrop.cpp sets): read for the
// decoders, which turn the pixels as the tag says, and set by Save, which can keep a turn of the view there without
// touching the image data, as the XMP keeps a colour adjustment.
//
// PNG: the eXIf chunk (an EXIF TIFF structure), before the first IDAT as readers look for it; one is moved there.
// WebP: the EXIF chunk of an extended file, after the image (VP8X's EXIF flag set; a simple file gets a VP8X).
#include "codec/codec.h"
#include "util.h"

#include <zlib.h>

#include <cstring>
#include <string>
#include <vector>

namespace deneb {

namespace {

std::string BE32(uint32_t v) { return {char(v >> 24), char(v >> 16), char(v >> 8), char(v)}; }
std::string LE32(uint32_t v) { return {char(v), char(v >> 8), char(v >> 16), char(v >> 24)}; }

bool IsPng(const uint8_t* d, size_t n) { return n >= 8 && !std::memcmp(d, "\x89PNG\r\n\x1a\n", 8); }
bool IsWebp(const uint8_t* d, size_t n) { return n >= 12 && !std::memcmp(d, "RIFF", 4) && !std::memcmp(d + 8, "WEBP", 4); }

// A WebP's chunks: where each starts and its whole size (header, data, pad byte).
struct Chunk {
    size_t at, total;
    bool Is(const uint8_t* d, const char* type) const { return !std::memcmp(d + at, type, 4); }
};
std::vector<Chunk> WebpChunks(const uint8_t* d, size_t n)
{
    std::vector<Chunk> chunks;
    for (size_t p = 12; p + 8 <= n;) {
        const size_t len = ReadLE32(d + p + 4);
        if (len > n - p - 8) break;
        const size_t total = 8 + len + (len & 1);
        chunks.push_back({p, std::min(total, n - p)});
        p += total;
    }
    return chunks;
}

bool SetPngOrientation(Buffer& png, int o, std::string& err)
{
    const uint8_t* d = png.data();
    const size_t n = png.size();
    if (!IsPng(d, n)) {
        err = "not a PNG file";
        return false;
    }
    // Its chunks up to IEND; the first IDAT, and the eXIf wherever it is.
    size_t idat = 0, exifAt = 0, exifLen = 0, end = 0;
    bool found = false;
    for (size_t p = 8; p + 12 <= n;) {
        const size_t len = ReadBE32(d + p);
        if (len > n - p - 12) break;
        if (!idat && !std::memcmp(d + p + 4, "IDAT", 4)) idat = p;
        if (!found && !std::memcmp(d + p + 4, "eXIf", 4)) {
            found = true;
            exifAt = p;
            exifLen = len;
        }
        p += 12 + len;
        end = p;
        if (!std::memcmp(d + p - 12 - len + 4, "IEND", 4)) break;
    }
    if (!idat) {
        err = "not a PNG file Deneb can write into";
        return false;
    }
    Buffer exif;
    if (found && !TakeExif(d + exifAt + 8, exifLen, exif)) {
        err = "the PNG's EXIF is not readable: its orientation tag cannot be set";
        return false;
    }
    if (!found && o == 1) return true;
    if (found && ExifTiffOrientation(exif.data(), exif.size()) == o && exifAt < idat) return true;
    if (!SetExifTiffOrientation(exif, o)) {
        err = "the PNG's EXIF is not readable: its orientation tag cannot be set";
        return false;
    }
    std::string chunk = BE32(uint32_t(exif.size())) + "eXIf";
    chunk.append(reinterpret_cast<const char*>(exif.data()), exif.size());
    chunk += BE32(uint32_t(crc32(0, reinterpret_cast<const Bytef*>(chunk.data() + 4), uInt(chunk.size() - 4))));
    // The chunks as they were, but the old eXIf; the new one just before the first IDAT; anything after IEND kept.
    Buffer out(n + chunk.size());
    size_t w = 0;
    const auto put = [&](const void* src, size_t k) {
        std::memcpy(out.data() + w, src, k);
        w += k;
    };
    put(d, 8);
    for (size_t p = 8; p < end;) {
        const size_t len = ReadBE32(d + p);
        if (p == idat) put(chunk.data(), chunk.size());
        if (!(found && p == exifAt)) put(d + p, 12 + len);
        p += 12 + len;
    }
    put(d + end, n - end);
    out.Resize(w);
    png = std::move(out);
    return true;
}

bool SetWebpOrientation(Buffer& webp, int o, std::string& err)
{
    const uint8_t* d = webp.data();
    const size_t n = webp.size();
    if (!IsWebp(d, n)) {
        err = "not a WebP file";
        return false;
    }
    const std::vector<Chunk> chunks = WebpChunks(d, n);
    size_t vp8x = SIZE_MAX, image = SIZE_MAX, exifChunk = SIZE_MAX, xmpChunk = SIZE_MAX;
    for (size_t i = 0; i < chunks.size(); ++i) {
        if (chunks[i].Is(d, "VP8X")) vp8x = i;
        if ((chunks[i].Is(d, "VP8 ") || chunks[i].Is(d, "VP8L")) && image == SIZE_MAX) image = i;
        if (chunks[i].Is(d, "EXIF") && exifChunk == SIZE_MAX) exifChunk = i;
        if (chunks[i].Is(d, "XMP ") && xmpChunk == SIZE_MAX) xmpChunk = i;
    }
    Buffer exif;
    if (exifChunk != SIZE_MAX && !TakeExif(d + chunks[exifChunk].at + 8, ReadLE32(d + chunks[exifChunk].at + 4), exif)) {
        err = "the WebP's EXIF is not readable: its orientation tag cannot be set";
        return false;
    }
    if (exifChunk == SIZE_MAX && o == 1) return true;
    if (exifChunk != SIZE_MAX && ExifTiffOrientation(exif.data(), exif.size()) == o) return true;
    if (!SetExifTiffOrientation(exif, o)) {
        err = "the WebP's EXIF is not readable: its orientation tag cannot be set";
        return false;
    }
    std::string chunk = "EXIF" + LE32(uint32_t(exif.size()));
    chunk.append(reinterpret_cast<const char*>(exif.data()), exif.size());
    if (exif.size() & 1) chunk += '\0';
    std::string out = "RIFF" + LE32(0) + "WEBP";  // its size once it is known
    if (vp8x == SIZE_MAX) {
        // A simple file: VP8X first, with the canvas the bitstream gives (and the alpha a lossless one says it has).
        if (image == SIZE_MAX) {
            err = "not a WebP file Deneb can write into";
            return false;
        }
        const uint8_t* b = d + chunks[image].at + 8;
        const size_t blen = chunks[image].total - 8;
        uint32_t w = 0, h = 0, flags = 0x08;
        if (chunks[image].Is(d, "VP8 ") && blen >= 10 && b[3] == 0x9D && b[4] == 0x01 && b[5] == 0x2A) {
            w = ReadLE16(b + 6) & 0x3FFF;
            h = ReadLE16(b + 8) & 0x3FFF;
        } else if (blen >= 5 && b[0] == 0x2F) {
            const uint32_t bits = ReadLE32(b + 1);
            w = (bits & 0x3FFF) + 1;
            h = ((bits >> 14) & 0x3FFF) + 1;
            if ((bits >> 28) & 1) flags |= 0x10;
        }
        if (!w || !h) {
            err = "not a WebP file Deneb can write into";
            return false;
        }
        out += "VP8X" + LE32(10) + std::string(1, char(flags)) + std::string(3, '\0');
        out += {char((w - 1) & 0xFF), char(((w - 1) >> 8) & 0xFF), char(((w - 1) >> 16) & 0xFF)};
        out += {char((h - 1) & 0xFF), char(((h - 1) >> 8) & 0xFF), char(((h - 1) >> 16) & 0xFF)};
    }
    // The chunks as they were but the old EXIF; the new one before the XMP (the order the format gives), else last.
    for (size_t i = 0; i < chunks.size(); ++i) {
        if (i == exifChunk) continue;
        if (i == xmpChunk) out += chunk;
        std::string part(reinterpret_cast<const char*>(d + chunks[i].at), chunks[i].total);
        if (i == vp8x && part.size() > 8) part[8] = char(uint8_t(part[8]) | 0x08);  // the EXIF flag
        out += part;
    }
    if (xmpChunk == SIZE_MAX) out += chunk;
    const std::string size = LE32(uint32_t(out.size() - 8));
    std::memcpy(out.data() + 4, size.data(), 4);
    webp.Resize(out.size());
    std::memcpy(webp.data(), out.data(), out.size());
    return true;
}

}  // namespace

int PngOrientation(const uint8_t* d, size_t n)
{
    if (!IsPng(d, n)) return 1;
    for (size_t p = 8; p + 12 <= n;) {
        const size_t len = ReadBE32(d + p);
        if (len > n - p - 12 || !std::memcmp(d + p + 4, "IDAT", 4)) break;
        if (!std::memcmp(d + p + 4, "eXIf", 4)) {
            Buffer exif;
            return TakeExif(d + p + 8, len, exif) ? ExifTiffOrientation(exif.data(), exif.size()) : 1;
        }
        p += 12 + len;
    }
    return 1;
}

int WebpOrientation(const uint8_t* d, size_t n)
{
    if (!IsWebp(d, n)) return 1;
    for (const Chunk& c : WebpChunks(d, n)) {
        if (!c.Is(d, "EXIF")) continue;
        Buffer exif;
        return TakeExif(d + c.at + 8, ReadLE32(d + c.at + 4), exif) ? ExifTiffOrientation(exif.data(), exif.size()) : 1;
    }
    return 1;
}

bool SetFileOrientation(Buffer& file, int o, std::string& err)
{
    if (o < 1 || o > 8) o = 1;
    switch (DetectFormat(file.data(), file.size(), L"")) {
    case FileFormat::JPEG: return SetJpegOrientationTag(file, o, err);
    case FileFormat::PNG: return SetPngOrientation(file, o, err);
    case FileFormat::WEBP: return SetWebpOrientation(file, o, err);
    default: err = "not a JPEG, PNG or WebP file"; return false;
    }
}

} // namespace deneb
