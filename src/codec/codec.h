#pragma once
// Format detection + decoder dispatch. Every decoder works on an in-memory buffer (Unicode paths are
// opened by us, never by the libraries).
#include "image.h"

#include <atomic>
#include <string>

namespace deneb {

enum class CpuGpu : uint8_t { Auto, ForceCpu, ForceGpu };

struct DecodeOptions {
    CpuGpu j2kPath = CpuGpu::Auto;           // JPEG 2000: nvJPEG2000 vs OpenJPH/OpenJPEG
    const std::atomic<bool>* cancel = nullptr; // cooperative cancel (checked by long-running decoders)
    bool computeStats = true;
};

enum class FileFormat : uint8_t {
    Unknown, J2KBox, J2KStream, JXL, PNG, JPEG, JPEGLS, GIF, BMP, TIFF, WEBP, AVIF, HEIF, EXR, QOI,
    PNM, PSD, HDR, DDS, JXR, ICO, TGA, GZIP, ZSTD,
};

FileFormat DetectFormat(const uint8_t* data, size_t size, const std::wstring& ext);
const char* FormatName(FileFormat f);

// Decodes a file from disk (handles .gz/.zst wrappers). Fills timing fields of the image.
ImagePtr DecodeFile(const std::wstring& path, std::string& err, const DecodeOptions& opt = {});
// Decodes an in-memory file. nameHint is the (inner) file name used for extension fallbacks.
ImagePtr DecodeMemory(const uint8_t* data, size_t size, const std::wstring& nameHint, std::string& err,
    const DecodeOptions& opt = {});

// Fast reduced-resolution decode (largest side <= maxDim) for formats that support it cheaply
// (JPEG 2000 family, progressive JPEG). Returns nullptr when not applicable (small image, other format).
ImagePtr DecodePreview(const uint8_t* data, size_t size, const std::wstring& nameHint, uint32_t maxDim, std::string& err);
bool IsJpeg2000Data(const uint8_t* data, size_t size);

// True when the file name has an extension Deneb opens (including name.ext.gz / name.ext.zst).
bool IsSupportedFileName(const std::wstring& name);
// Extensions Deneb offers in shell registration / file dialogs.
const wchar_t* const* SupportedExtensions();
// True for JPEG 2000 family extensions (used to warm up the GPU decoder early).
bool IsJpeg2000Name(const std::wstring& name);

// ---- per-format decoders (codec/*.cpp). Return false + err on failure.
bool DecodeJpeg2000(const uint8_t* data, size_t size, Image& out, std::string& err, const DecodeOptions& opt);
bool DecodeJpeg2000Preview(const uint8_t* data, size_t size, uint32_t maxDim, Image& out, std::string& err);
bool DecodeJpeg(const uint8_t* data, size_t size, Image& out, std::string& err);
// Progressive JPEGs of 4 MP and more: a 1/8-scale preview from the DC scans (a small part of the file).
bool WantsJpegPreview(const uint8_t* data, size_t size);
bool DecodeJpegPreview(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeJpegLS(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodePng(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeTiff(const uint8_t* data, size_t size, Image& out, std::string& err);
// libjxl's working memory is recycled between JPEG XL decodes and thumbnails (BlockCache in jxl.cpp).
bool DecodeJxl(const uint8_t* data, size_t size, Image& out, std::string& err);
// Thumbnail-sized decode (longest side thumbSize, sampled like MakeThumbnailBGRA) without a full-size
// buffer; lossy images stop after the 1/8-resolution DC when that is at least the thumbnail size.
// False for float images.
bool DecodeJxlThumbnail(const uint8_t* data, size_t size, uint32_t thumbSize, Image& out, std::string& err);
bool DecodeAvif(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeHeif(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeWebp(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeExr(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeQoi(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodePnm(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeBmp(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeStb(const uint8_t* data, size_t size, Image& out, std::string& err);
// GIF frame 1 (composited like the following frames will be); sets animated/frameCount.
bool DecodeGif(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeWic(const uint8_t* data, size_t size, Image& out, std::string& err);

// ---- decompression (codec/decompress.cpp)
// Multi-member gzip is decoded member-parallel when member boundaries can be found.
bool Gunzip(const uint8_t* data, size_t size, Buffer& out, std::string& err, int* members = nullptr);
bool Unzstd(const uint8_t* data, size_t size, Buffer& out, std::string& err);

// ---- encoders (codec/encode.cpp)
bool EncodePng(const Image& img, Buffer& out, std::string& err);
bool EncodeTiff(const Image& img, const std::wstring& path, std::string& err);
bool EncodeJph(const Image& img, Buffer& out, std::string& err);  // lossless HTJ2K (OpenJPH)
// A .jph file around a raw J2K codestream: signature, ftyp 'jph ', jp2h (ihdr + colr), jp2c. Every Deneb .jph
// writer (OpenJPH and nvJPEG2000 alike) wraps its codestream here.
void WrapJphBoxes(Buffer& out, uint32_t width, uint32_t height, uint32_t components, uint32_t precision,
                  const uint8_t* codestream, size_t bytes);

// ---- lossless JPEG crop (codec/jpegcrop.cpp)
// The region kept by CropJpegLossless, in pixels of the image as shown (EXIF orientation applied).
struct JpegCropInfo {
    uint32_t x = 0, y = 0, w = 0, h = 0;
    uint32_t mcuW = 8, mcuH = 8;  // the block grid its edges were moved out to (as shown)
    bool grown = false;           // larger than the region asked for
    bool whole = false;           // the whole image: the file was copied as it is
};
// The JPEG of a file as Deneb opens it: the file itself, or what a .gz / .zst holds.
bool ReadJpegFile(const std::wstring& path, Buffer& jpeg, std::string& err);
// A crop of a lossy JPEG made from its DCT coefficients, with no decoding or re-encoding (as jpegtran -crop); every
// marker kept. x, y, w, h are pixels of the image as DecodeJpeg returns it (EXIF orientation applied); the crop
// keeps the orientation tag. Its edges move out to the 8/16-px block grid where they must: see kept.
bool CropJpegLossless(const uint8_t* data, size_t size, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Buffer& out,
                      JpegCropInfo& kept, std::string& err);

} // namespace deneb
