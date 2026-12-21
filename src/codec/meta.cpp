// Metadata carried into Save / Copy: the ICC profile and EXIF of the file an image came from, read from the file's
// headers at the moment it is saved. The file is mapped, so only the pages the headers are on are read: a 1.3 GB
// JPEG costs its first few kilobytes. Decoding never reads any of this (the first frame gets no extra work).
#include "codec/codec.h"
#include "util.h"

#include <windows.h>

#include <cstring>

namespace deneb {

namespace {
bool IsTiffHeader(const uint8_t* p, size_t n)
{
    return n >= 8 && ((p[0] == 'I' && p[1] == 'I' && p[2] == 42 && p[3] == 0) || (p[0] == 'M' && p[1] == 'M' && p[2] == 0 && p[3] == 42));
}

// WebP (RIFF): the ICCP and EXIF chunks, which come before the image data.
void WebpSourceMeta(const uint8_t* d, size_t n, SourceMeta& meta)
{
    if (n < 12 || std::memcmp(d, "RIFF", 4) || std::memcmp(d + 8, "WEBP", 4)) return;
    for (size_t p = 12; p + 8 <= n;) {
        const uint32_t len = ReadLE32(d + p + 4);
        if (len > n - p - 8) break;
        const uint8_t* body = d + p + 8;
        if (!std::memcmp(d + p, "ICCP", 4) && meta.icc.empty()) {
            meta.icc.Resize(len);
            std::memcpy(meta.icc.data(), body, len);
        } else if (!std::memcmp(d + p, "EXIF", 4) && meta.exif.empty()) {
            TakeExif(body, len, meta.exif);
        }
        p += 8 + size_t(len) + (len & 1);
    }
}

// JPEG 2000 (JP2 / JPH boxes): a Colour Specification box with an ICC profile (METH 2 restricted, 3 any) in jp2h.
void Jp2SourceMeta(const uint8_t* d, size_t n, SourceMeta& meta)
{
    auto walk = [&](auto&& self, size_t q, size_t end, int depth) -> void {
        while (q + 8 <= end) {
            uint64_t len = ReadBE32(d + q);
            size_t hdr = 8;
            if (len == 1) {
                if (q + 16 > end) return;
                len = (uint64_t(ReadBE32(d + q + 8)) << 32) | ReadBE32(d + q + 12);
                hdr = 16;
            } else if (len == 0) {
                len = end - q;
            }
            if (len < hdr || len > end - q) return;
            const uint8_t* type = d + q + 4;
            if (!std::memcmp(type, "jp2h", 4) && depth == 0) {
                self(self, q + hdr, q + size_t(len), 1);
                return;
            }
            if (!std::memcmp(type, "jp2c", 4)) return;  // the codestream: the header boxes are all before it
            if (!std::memcmp(type, "colr", 4) && depth == 1 && len - hdr > 3 && (d[q + hdr] == 2 || d[q + hdr] == 3)) {
                const size_t bytes = size_t(len - hdr - 3);
                meta.icc.Resize(bytes);
                std::memcpy(meta.icc.data(), d + q + hdr + 3, bytes);
                return;
            }
            q += size_t(len);
        }
    };
    walk(walk, 0, n, 0);
}
}

bool TakeExif(const uint8_t* p, size_t n, Buffer& exif)
{
    // As containers hold it: the TIFF structure itself (PNG, WebP), after "Exif\0\0" (JPEG APP1, some WebP), or
    // after a 4-byte offset to it (HEIF / AVIF Exif items, ISO/IEC 23008-12 A.2.1).
    size_t skip = SIZE_MAX;
    if (IsTiffHeader(p, n)) skip = 0;
    else if (n >= 6 && !std::memcmp(p, "Exif\0\0", 6)) skip = 6;
    else if (n >= 4 && ReadBE32(p) <= n - 4) {
        skip = 4 + size_t(ReadBE32(p));
        if (n - skip >= 6 && !std::memcmp(p + skip, "Exif\0\0", 6)) skip += 6;
    }
    if (skip == SIZE_MAX || !IsTiffHeader(p + skip, n - skip)) return false;
    exif.Resize(n - skip);
    std::memcpy(exif.data(), p + skip, n - skip);
    return true;
}

void ReadSourceMeta(const uint8_t* data, size_t size, const std::wstring& name, SourceMeta& meta, uint32_t page)
{
    meta.icc.Clear();
    meta.exif.Clear();
    switch (DetectFormat(data, size, ExtensionOf(name))) {
    case FileFormat::JPEG: JpegSourceMeta(data, size, meta); break;
    case FileFormat::PNG: PngSourceMeta(data, size, meta); break;
    case FileFormat::TIFF: TiffSourceMeta(data, size, meta, page); break;
    case FileFormat::WEBP: WebpSourceMeta(data, size, meta); break;
    case FileFormat::AVIF: AvifSourceMeta(data, size, meta); break;
    case FileFormat::HEIF: HeifSourceMeta(data, size, meta); break;
    case FileFormat::JXL: JxlSourceMeta(data, size, meta); break;
    case FileFormat::J2KBox: Jp2SourceMeta(data, size, meta); break;
    case FileFormat::RAW: RawSourceMeta(data, size, meta); break;
    default: break;  // .gz / .zst (never inflated for this) and formats without these
    }
}

void ReadSourceMeta(const std::wstring& path, SourceMeta& meta, uint32_t page)
{
    meta.icc.Clear();
    meta.exif.Clear();
    // Mapped, and closed before this returns, so the file can be written over right after.
    MappedFile f(path);
    if (!f.data) return;
    ReadSourceMeta(f.data, f.size, path, meta, page);
}

bool IccFits(const Buffer& icc, const Image& img)
{
    const uint8_t* p = icc.data();
    const size_t n = icc.size();
    if (n < 132 || ReadBE32(p) < 132 || ReadBE32(p) > n || std::memcmp(p + 36, "acsp", 4)) return false;
    if (!std::memcmp(p + 12, "link", 4) || !std::memcmp(p + 12, "abst", 4) || !std::memcmp(p + 12, "nmcl", 4)) return false;
    const bool gray = img.srcChannels <= 2;
    return !std::memcmp(p + 16, img.IsCmyk() ? "CMYK" : gray ? "GRAY" : "RGB ", 4);
}

} // namespace deneb
