#pragma once
// Format detection + decoder dispatch. Every decoder works on an in-memory buffer (Unicode paths are
// opened by us, never by the libraries).
#include "image.h"
#include "util.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace deneb {

// ForceIgpu: JPEG only, on the integrated GPU's JPEG engine (codec/igpu.h); ForceGpu there: nvJPEG only.
enum class CpuGpu : uint8_t { Auto, ForceCpu, ForceGpu, ForceIgpu };

struct DecodeOptions {
    CpuGpu j2kPath = CpuGpu::Auto;           // JPEG 2000: nvJPEG2000 vs OpenJPH/OpenJPEG
    const std::atomic<bool>* cancel = nullptr; // cooperative cancel (checked by long-running decoders)
    bool computeStats = true;
    uint32_t page = 0;                         // multi-page TIFF, FITS, an OpenEXR's layers ...: the page to decode
                                               // (0-based); others: 0
    // A Bayer CFA frame (FITS): 0 debayered in the file's pattern, -1 kept raw (one channel), 1..4 debayered in
    // that pattern (BayerName) in place of the file's.
    int bayer = 0;
    // (Last: the fields above are given in order in places.)
    CpuGpu jpegPath = CpuGpu::Auto;          // JPEG: the iGPU's JPEG engine or nvJPEG (when up) vs libjpeg-turbo's strips
    bool gpuWait = true;                     // a GPU decoder busy with another file is waited for a moment (false: not)
    bool wantWhy = false;                    // a JPEG sent to the CPU: Image::decoderWhy from its headers all the same
    uint64_t maxPixels = 0;                  // > 0: a TIFF page of more pixels is not decoded (page thumbnails)
    CpuGpu rawPath = CpuGpu::Auto;           // X-Trans RAW: demosaiced on the GPU (Direct3D 11) vs by LibRaw
    // Camera RAW: the lens distortion corrected as the camera corrects its JPEG, from the correction in the file
    // (codec/lens.h; on the GPU unless rawPath is ForceCpu).
    bool lensCorrection = true;
    // Camera RAW developed on the GPU (a Bayer or X-Trans sensor's): its colour and tone fitted to the camera's own
    // picture (the embedded JPEG; codec/rawcolor.h) in place of LibRaw's neutral develop.
    bool cameraColor = true;
    // The integrated GPU may decode (its JPEG engine, JPEG XL's last steps, AVIF's AV1, HEIC's HEVC, HTJ2K's wavelet,
    // OpenEXR's halves to floats: codec/igpu.h, codec/jxlgpu.h, codec/avifgpu.h, codec/heifgpu.h, codec/j2kgpu.h,
    // codec/exrgpu.h); off (Settings > Integrated GPU): JPEG to nvJPEG or the CPU, JPEG XL to libjxl alone, AVIF to
    // libavif + dav1d, HEIC to libheif + libde265, HTJ2K to nvJPEG2000 or OpenJPH alone, OpenEXR to tinyexr alone.
    bool igpu = true;
    CpuGpu jxlPath = CpuGpu::Auto;  // JPEG XL: libjxl with the iGPU's last steps (when up) vs libjxl alone (ForceCpu)
    CpuGpu avifPath = CpuGpu::Auto;  // AVIF: the iGPU's AV1 decoder (when up; ForceIgpu: only it) vs libavif + dav1d (ForceCpu)
    CpuGpu heifPath = CpuGpu::Auto;  // HEIC: the iGPU's HEVC decoder (when up; ForceIgpu: only it) vs libheif + libde265 (ForceCpu)
    // A page of a multi-page file read in the background: a GPU decoder only when it is free now, else the next one or
    // the CPU, so the GPUs and the CPU take the pages side by side. JPEG's decoders do so for any read-ahead (gpuWait
    // false); this makes nvJPEG2000 do so too (else a read-ahead waits for it, as a large JPEG 2000 is slow on the CPU).
    bool gpuIfFree = false;
    CpuGpu exrPath = CpuGpu::Auto;  // OpenEXR: tinyexr with the iGPU's floats (when up; ForceIgpu: waits for it) vs alone (ForceCpu)
    // The file's path, for what lies next to it: a map's .aux.xml, world file (.tfw, .jgw ...) and .prj (Image::geo).
    // Empty (thumbnails): a TIFF's own GeoTIFF keys alone.
    std::wstring sourcePath;
    // A multi-band TIFF page's bands shown (PackBands): 0 the file's own way (its RGB, else band 1 grey, else the bands
    // GDAL's metadata names red, green and blue as a natural colour picture); one band, grey; three, as R, G, B. Or
    // band maths, an index (NDVI ...), a complex page's phase, dB or intensity (bandmath.h: ParseBandPick).
    uint32_t bands = 0;
    // An HDR display's headroom (log2 of its peak over its SDR white) and that white in cd/m²: above 0, a file with a
    // gain map (codec/gainmap.h) is decoded as its HDR rendition for that display, linear light with 1.0 at that white.
    // 0 (an SDR display, thumbnails, Save, Batch): the file's own SDR picture.
    float hdrHeadroom = 0;
    float hdrWhiteNits = 0;
    // > 0: a TIFF page made smaller is enough: its smallest overview whose long side is at least this is decoded in its
    // place (Image::scale then says how much smaller), the page itself when it has none (thumbnails, the first picture of
    // a large one).
    uint32_t fitSide = 0;
    // Most bytes a TIFF page's pixels may take in memory (0: a quarter of the computer's). A larger one is read in tiles as
    // they are shown (Image::tiles: sourcePath must be its file), else from an overview.
    uint64_t memoryBudget = 0;
    // A TIFF page of more than 2 GB with an overview read in tiles even where it would fit in the memory (the viewer: what
    // is looked at of so large a picture is a small part of it; sourcePath as above).
    bool tilesWhenLarge = false;
    // A JPEG or an HTJ2K file that would take most of the memory that is free now read in tiles (codec/jpegtiles.cpp,
    // j2ktiles.cpp; the viewer; sourcePath as above). With tilesWhenLarge off (all of it is wanted) only one that turns out not
    // to fit.
    bool tilesFromFile = false;
    // With tilesWhenLarge: the memory budget (Settings > Memory for decoded images, in bytes; null: none). A picture of more is read in tiles
    // too, where its format and its file allow it, however much memory is free. (BudgetFor)
    const std::atomic<uint64_t>* viewBudget = nullptr;
    Progress* progress = nullptr;  // a TIFF's strips / tiles counted in it, as done of the stage the caller started
    // A TIFF that is a part of a larger one (codec/tifftiles.cpp): decoded to the channels its tags call for whatever its
    // pixels are (a mask with nothing hidden still an alpha, a picture without colours still RGB), the same for every part.
    bool part = false;
    // JPEG XL: given the picture at 1/8 (Image::scale 8, its statistics computed), at most once and from the thread that
    // decodes, while the rest of a large lossy or recompressed file is still to be decoded. That goes on when it returns.
    const std::function<void(const ImagePtr&)>* preview = nullptr;
};
// Bands (1-based) packed for DecodeOptions::bands and Image::bandPick: b1 | b2 << 8 | b3 << 16 (b2, b3 0: one band).
inline uint32_t PackBands(uint32_t b1, uint32_t b2 = 0, uint32_t b3 = 0) { return (b1 & 0xFF) | (b2 & 0xFF) << 8 | (b3 & 0xFF) << 16; }
// The JPEG path opt asks for, Settings > Integrated GPU off counted in (nvJPEG or the CPU).
inline CpuGpu JpegPathOf(const DecodeOptions& opt)
{
    return !opt.igpu && opt.jpegPath == CpuGpu::Auto ? CpuGpu::ForceGpu : opt.jpegPath;
}

enum class FileFormat : uint8_t {
    Unknown, J2KBox, J2KStream, JXL, PNG, JPEG, JPEGLS, GIF, BMP, TIFF, WEBP, AVIF, HEIF, EXR, QOI,
    PNM, PSD, HDR, DDS, JXR, ICO, TGA, SVG, FITS, RAW, GZIP, ZSTD, DICOM,
    COMIC, ORA,  // archives of pictures (codec/comic.h), told by their extensions too: any other .zip is none of them
};

FileFormat DetectFormat(const uint8_t* data, size_t size, const std::wstring& ext);
const char* FormatName(FileFormat f);

// Decodes a file from disk (handles .gz/.zst wrappers). Fills timing fields of the image.
ImagePtr DecodeFile(const std::wstring& path, std::string& err, const DecodeOptions& opt = {});
// Decodes an in-memory file. nameHint is the (inner) file name used for extension fallbacks.
ImagePtr DecodeMemory(const uint8_t* data, size_t size, const std::wstring& nameHint, std::string& err,
    const DecodeOptions& opt = {});

// Fast reduced-resolution or embedded preview for formats that support it cheaply
// (JPEG 2000 family, progressive JPEG, camera RAW). Returns nullptr when not applicable.
// opt: what the whole image is decoded with (a TIFF's page, bands and sidecars).
ImagePtr DecodePreview(const uint8_t* data, size_t size, const std::wstring& nameHint, uint32_t maxDim, std::string& err,
                       const DecodeOptions& opt = {});
bool IsJpeg2000Data(const uint8_t* data, size_t size);
bool IsRawData(const uint8_t* data, size_t size, const std::wstring& nameHint);

// True when the file name has an extension Deneb opens (including name.ext.gz / name.ext.zst).
bool IsSupportedFileName(const std::wstring& name);
// A camera RAW's extension (.cr2, .nef, .arw, .dng, ...).
bool IsRawFileName(const std::wstring& name);
// Extensions Deneb offers in shell registration / file dialogs.
const wchar_t* const* SupportedExtensions();
// True for JPEG 2000 family extensions (used to warm up the GPU decoder early).
bool IsJpeg2000Name(const std::wstring& name);
// .jxl (the integrated GPU's JPEG XL compute is started for a folder that holds them).
bool IsJxlName(const std::wstring& name);
// .avif (the integrated GPU's AV1 decoder is started for a folder that holds them).
bool IsAvifName(const std::wstring& name);
// .heic, .heif, .hif (the integrated GPU's HEVC decoder is started for a folder that holds them).
bool IsHeifName(const std::wstring& name);
// .exr (the integrated GPU's OpenEXR compute is started for a folder that holds them).
bool IsExrName(const std::wstring& name);
// True for the files a GPU decoder takes: JPEG 2000 and JPEG (CUDA is started for a folder that holds them).
bool IsGpuDecodeName(const std::wstring& name);

// ---- per-format decoders (codec/*.cpp). Return false + err on failure.
bool DecodeJpeg2000(const uint8_t* data, size_t size, Image& out, std::string& err, const DecodeOptions& opt);
bool DecodeJpeg2000Preview(const uint8_t* data, size_t size, uint32_t maxDim, Image& out, std::string& err);
// An HTJ2K file the integrated GPU's hybrid would take now (codec/j2kgpu.h: its engine up, the headers within what it
// decodes): whole as soon as a reduced-resolution preview would be.
bool Jpeg2000ForIgpu(const uint8_t* data, size_t size);
// cancel (here and below, may be null): set by another thread, an 8-bit lossy one of 2 MP and more gives up within some
// ms (false, err "cancelled"), its strips all of them, even when the flag is taken back at once.
bool DecodeJpeg(const uint8_t* data, size_t size, Image& out, std::string& err, const std::atomic<bool>* cancel = nullptr);
// An 8-bit lossy JPEG of three components whose markers do not say how they are coded (no JFIF, no Adobe marker,
// component IDs neither 1,2,3 nor 'R','G','B'), decoded as RGB where libjpeg would take it for YCbCr: for a DICOM
// frame whose photometric interpretation says RGB (pydicom's SC_jpeg_no_color_transform). False with err empty
// for any other JPEG (DecodeJpeg's then), with err set when the decode fails.
bool DecodeJpegUnmarkedRgb(const uint8_t* data, size_t size, Image& out, std::string& err);
// How many strips a JPEG without restart markers is decoded in is learned from its decodes, for each power state
// (on battery or not, and the Windows power mode), when this is called (codec/jpegtune.cpp); otherwise a fixed rule
// gives it. stored: what an earlier run learned on this computer (JpegStripTuning's text, "" none). The viewer and
// deneb-cli tune turn it on, never the Explorer thumbnail DLL (CurrentPowerState).
void EnableJpegStripTuning(const std::string& stored);
// stored with what this run has learned put in: the text to keep for the next run (stored itself when nothing new).
std::string JpegStripTuning(const std::string& stored);
// The calling thread's last decode in strips (for deneb-cli tune).
struct JpegStripDecode {
    int strips = 0;      // 0: none on this thread yet
    bool trial = false;  // a neighbour of the best count, tried
    bool counted = false;  // the decode ran alone and its time was learned from
    int best = 0;        // the best count for the state now
    std::string state;   // "ac.balanced" ...
};
JpegStripDecode LastJpegStripDecode();
// The same decode on a GPU: the integrated GPU's JPEG engine (codec/igpu.h) for a baseline JPEG it takes
// (JpegIgpuWhyNot), a neighbour read ahead whenever the engine is free (wait false: the CPU stays with the image on
// screen), the image on screen when the engine has been as fast as the CPU in this power state or nvJPEG would take
// it; else nvJPEG for an 8-bit lossy gray or YCbCr JPEG where the GPU is faster (baseline from 8 MP without restart
// markers, progressive from 1 MP), when CUDA is up and the decode fits the GPU's free memory. False leaves it to
// DecodeJpeg, with err saying why (empty when there is no GPU to decode on). wait: as DecodeOptions::gpuWait; path:
// DecodeOptions::jpegPath (ForceGpu nvJPEG only, ForceIgpu the engine only).
bool DecodeJpegGpu(const uint8_t* data, size_t size, Image& out, std::string& err, bool wait, CpuGpu path = CpuGpu::Auto);
// Why a JPEG is not one for the GPU, from its headers ("under 8 MP, as fast on the CPU"; memory: also when its decode
// would not fit the GPU's free memory now); empty when it is.
std::string JpegGpuWhyNot(const uint8_t* data, size_t size, bool memory = false);
// Why a JPEG is not one for the integrated GPU's JPEG engine, from its headers; empty when it is.
std::string JpegIgpuWhyNot(const uint8_t* data, size_t size);
// For measuring (deneb-cli pages --no-gates): off, the GPUs take a JPEG of any size and with restart markers, where
// the CPU is as fast; the kinds they cannot decode stay with the CPU. On by default.
void SetJpegGpuGates(bool on);
// A decoder name of a GPU JPEG decoder (nvJPEG, the iGPU's engine): pixels a level or so off libjpeg-turbo's.
bool IsGpuJpegDecoder(const std::string& decoder);
// Once CUDA is up: a small JPEG decoded on the GPU, so the first photo does not wait for nvJPEG's start.
void WarmUpJpegGpu();
// Progressive JPEGs of 4 MP and more: a 1/8-scale preview from the DC scans (a small part of the file).
bool WantsJpegPreview(const uint8_t* data, size_t size);
bool DecodeJpegPreview(const uint8_t* data, size_t size, Image& out, std::string& err, const std::atomic<bool>* cancel = nullptr);
// An 8-bit JPEG reduced by 2, 4 or 8 in the decoder, as far as its long side stays at least thumbSize, its EXIF
// orientation applied: a thumbnail's worth (false for 12-bit and lossless JPEGs: the full decode takes those).
bool DecodeJpegThumbnail(const uint8_t* data, size_t size, uint32_t thumbSize, Image& out, std::string& err);
int JpegOrientation(const uint8_t* data, size_t size);  // the EXIF orientation (1 when absent)
// The memory the whole decode of a JPEG takes, from its header: its pixels, and a progressive one's coefficients (0: no JPEG).
uint64_t JpegWholeBytes(const uint8_t* data, size_t size);
// The picture at 1/8 of a progressive JPEG from the scans that give its DC (codec/jpegtiles.cpp): no memory for all of its
// coefficients, as libjpeg takes. False for others.
bool DecodeJpegDc(const uint8_t* data, size_t size, Image& out, std::string& why, const std::atomic<bool>* cancel = nullptr);
// Whether a JPEG or an HTJ2K file whose pixels take need bytes is one to be read in tiles as opt has it: more than its budget, or
// than half of the memory that is free now.
bool WantsTiles(uint64_t need, const DecodeOptions& opt);
// The budget a picture of need bytes is held to (~0: none). The viewer asks for its first image before it has read its settings,
// and budget is 0 until then: a picture that is more than the smallest budget there is waits for them.
uint64_t BudgetFor(uint64_t need, const std::atomic<uint64_t>* budget);
// A JPEG at opt.sourcePath (data: all of it) of which only a picture at 1/8 is put in memory, its parts read from the file as
// they are asked for (Image::tiles). False, with why, for one that cannot be read so (12-bit, lossless, arithmetic coding,
// several scans that are not progressive, broken data ...).
bool DecodeJpegInTiles(const uint8_t* data, size_t size, const DecodeOptions& opt, Image& out, std::string& why);  // codec/jpegtiles.cpp
std::shared_ptr<TileReader> OpenJpegTiles(const std::wstring& path, const uint8_t* data, size_t size, std::string& why,
                                          const std::atomic<bool>* cancel = nullptr, Progress* progress = nullptr);
// The same for an HTJ2K file (codec/j2ktiles.cpp), with one of the codestream's own resolutions in memory: 1/8, or a smaller one
// where that would be more than the memory allows. Jpeg2000WholeBytes: the memory its pixels take, from the first few KB of the
// file (0: no JPEG 2000). Jpeg2000HasParts: whether its headers allow it (not a JPEG 2000 without HT, a palette, subsampled or
// signed components ...).
uint64_t Jpeg2000WholeBytes(const uint8_t* data, size_t size);
bool Jpeg2000HasParts(const uint8_t* data, size_t size, std::string& why);
bool DecodeJpeg2000InTiles(const uint8_t* data, size_t size, const DecodeOptions& opt, Image& out, std::string& why);
std::shared_ptr<TileReader> OpenJpeg2000Tiles(const std::wstring& path, const uint8_t* data, size_t size, std::string& why,
                                              const std::atomic<bool>* cancel = nullptr);
// An 8-bit colour JPEG reduced by scale (1, 2, 4 or 8) in the decoder (each pixel a scale x scale block's mean), RGB,
// as stored (no orientation); width and height: its full size.
bool DecodeJpegScaled(const uint8_t* data, size_t size, int scale, Image& out, uint32_t& width, uint32_t& height,
                      std::string& err);
// The size of an 8-bit lossy colour JPEG, from its headers (false: not one, or no JPEG).
bool JpegColorSize(const uint8_t* data, size_t size, uint32_t& width, uint32_t& height);
bool DecodeJpegLS(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodePng(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeTiff(const uint8_t* data, size_t size, Image& out, std::string& err);
// A TIFF page too large for the memory, its parts read from the file at path as they are asked for (Image::tiles): null,
// with why, when that cannot be done (another file by now, old-style JPEG, compressed strips as large as the picture ...).
// bands: as DecodeOptions::bands. Reads nothing but the directories yet.
std::shared_ptr<TileReader> OpenTiffTiles(const std::wstring& path, const uint8_t* data, size_t size, uint32_t page, uint32_t bands,
                                          std::string& why);  // codec/tifftiles.cpp
// One page of a multi-page TIFF, 0-based; sets out.page and out.pageCount. A page is an IFD that is neither a
// reduced-resolution image nor a transparency mask (NewSubfileType bits 0 and 2): those belong to the page before
// them, as GDAL and Cloud Optimized GeoTIFFs write them (an overview of it, its mask: drawn as its alpha). A page of
// more pixels than maxPixels (> 0), or of more memory than a quarter of the computer's, is read from its largest
// overview that fits, if it has one (out.details says so); with none, maxPixels refuses it (err says so).
// opt: which GPU decoders may share its JPEG or JPEG 2000 tiles with the CPU (jpegPath, j2kPath, igpu; null: none).
bool DecodeTiffPage(const uint8_t* data, size_t size, uint32_t page, Image& out, std::string& err, uint64_t maxPixels = 0,
                    uint32_t bands = 0, const DecodeOptions* opt = nullptr);  // bands: DecodeOptions::bands
// Whether an overview of a TIFF page is worth showing first: the page is large and one of at least side pixels far smaller.
bool WantsTiffPreview(const uint8_t* data, size_t size, uint32_t page, uint32_t side);
// Whether a thumbnail of side pixels needs only a small part of the file: an overview of the page that large, or a page of
// few pixels itself.
bool TiffThumbIsCheap(const uint8_t* data, size_t size, uint32_t page, uint32_t side);
// The most memory a page's pixels are decoded into (a quarter of the computer's, at least 2 GB).
uint64_t TiffMemoryBudget();
// The bytes the first page's pixels take in the viewer, from its directory (read through read, a file of size bytes); 0: not a TIFF.
uint64_t TiffDecodedBytes(const std::function<bool(uint64_t at, void* dst, size_t n)>& read, uint64_t size);
// Whether a file is one DecodeFile and the viewer map rather than read: a TIFF, of which an overview or a page is often all
// that is wanted, or a JPEG 2000 too large to be decoded whole (DecodeOptions::tilesFromFile; budget: its viewBudget), on a drive
// of this computer (a page that cannot be read from a network's or a stick is a fault, not an error).
bool MapsToDecode(const std::wstring& path, const std::atomic<uint64_t>* budget = nullptr);
void SetMapToDecode(bool on);  // (deneb-cli bench --read: off, to compare)
// The bytes of a file to be decoded: mapped (MapsToDecode), else read whole.
class FileBytes {
public:
    // cancel: set by another thread, the reading stops (false, err "cancelled").
    bool Open(const std::wstring& path, std::string& err, Progress* progress = nullptr, const std::atomic<uint64_t>* budget = nullptr,
              const std::atomic<bool>* cancel = nullptr);
    const uint8_t* data() const { return map_ ? map_->data : read_.data(); }
    size_t size() const { return map_ ? map_->size : read_.size(); }
    bool Mapped() const { return map_ != nullptr; }
    void Clear() { map_.reset(); read_.Clear(); }
private:
    std::unique_ptr<MappedFile> map_;
    Buffer read_;
};
// The IFD (libtiff's directory number) of a page, as DecodeTiffPage counts pages.
uint32_t TiffPageDirectory(const uint8_t* data, size_t size, uint32_t page);
// Whether WIC may read a TIFF libtiff could not: false when its compression, sample format or depth is one WIC does
// not know either (LERC, ZSTD, WebP, JPEG XL, complex or 64-bit samples ...), where WIC returns wrong pixels with no
// error instead of failing.
bool TiffWicMayHelp(const uint8_t* data, size_t size);
// libjxl's working memory is recycled between JPEG XL decodes and thumbnails (BlockCache in jxl.cpp).
bool DecodeJxl(const uint8_t* data, size_t size, Image& out, std::string& err);  // libjxl alone
// A TIFF strip or tile compressed as JPEG XL (GDAL's 50002, DNG 1.7's 52546), w x h at most: its samples as stored
// (no colour conversion), channels per pixel interleaved (colour channels, then the extra ones), bytesPerSample each
// (1, 2: integer or half, 4: float) in native order, into out, rows rowBytes apart. threads: libjxl's own threads
// (for a file of few strips; else one thread, the strips decoded side by side).
bool DecodeJxlSamples(const uint8_t* data, size_t size, uint32_t w, uint32_t h, uint32_t channels, uint32_t bytesPerSample,
                      bool isFloat, uint8_t* out, size_t rowBytes, bool threads, std::string& err);
// With the integrated GPU's last steps when opt allows them (igpu, jxlPath) and the image is one it takes.
bool DecodeJxl(const uint8_t* data, size_t size, Image& out, std::string& err, const DecodeOptions& opt);
uint64_t JxlWholeBytes(const uint8_t* head, size_t size);  // the memory its pixels take, from the start of the file (0: no JPEG XL)
// Thumbnail-sized decode (longest side thumbSize, sampled like MakeThumbnailBGRA) without a full-size
// buffer; lossy images stop after the 1/8-resolution DC when that is at least the thumbnail size.
// False for float images.
bool DecodeJxlThumbnail(const uint8_t* data, size_t size, uint32_t thumbSize, Image& out, std::string& err);
bool DecodeAvif(const uint8_t* data, size_t size, Image& out, std::string& err, const DecodeOptions& opt);
bool DecodeHeif(const uint8_t* data, size_t size, Image& out, std::string& err, const DecodeOptions& opt);
bool DecodeHeif(const uint8_t* data, size_t size, Image& out, std::string& err);  // (on the CPU)
bool DecodeRaw(const uint8_t* data, size_t size, const std::wstring& ext, Image& out, std::string& err,
               const DecodeOptions& opt);
bool DecodeRawPreview(const uint8_t* data, size_t size, const std::wstring& ext, Image& out, std::string& err);
bool DecodeRawThumbnail(const uint8_t* data, size_t size, const std::wstring& ext, Image& out, std::string& err);
bool DecodeWebp(const uint8_t* data, size_t size, Image& out, std::string& err);
// OpenEXR (codec/exr.cpp): page opt.page of the file, its layers and other channels as pages (sets out.page and
// out.pageCount, and the layer in out.details).
bool DecodeExr(const uint8_t* data, size_t size, Image& out, std::string& err, const DecodeOptions& opt);
bool DecodeQoi(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodePnm(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeBmp(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeStb(const uint8_t* data, size_t size, Image& out, std::string& err);
// PSD in gray (a duotone as its gray) or CMYK, 8 or 16 bits (codec/psd.cpp). RGB is stb_image's: false, with no error.
bool DecodePsd(const uint8_t* data, size_t size, Image& out, std::string& err);
// DDS through DirectXTex (codec/dds.cpp): every format it reads, BC1 to BC7, legacy masks, float (scRGB).
bool DecodeDds(const uint8_t* data, size_t size, Image& out, std::string& err);
// GIF frame 1 (composited like the following frames will be); sets animated/frameCount.
bool DecodeGif(const uint8_t* data, size_t size, Image& out, std::string& err);
bool DecodeWic(const uint8_t* data, size_t size, Image& out, std::string& err);
// Whether a file is HDR by its header alone (head: its first bytes), for the thumbnails Deneb makes instead of
// Windows: a PNG whose cICP (else its iCCP profile's cicp tag) says PQ or HLG; a JPEG XR in a float, half or
// fixed-point format (scRGB). need: the bytes the answer wants when they go past head (a large chunk before a PNG's
// image data), else 0. Other formats: false.
bool HdrHeader(const uint8_t* head, size_t size, size_t& need);
bool PngHdrHeader(const uint8_t* head, size_t size, size_t& need);
bool JxrScRgbHeader(const uint8_t* head, size_t size, size_t& need);
// An SVG, drawn once on the CPU (lunasvg) at a size picked here, since it has no pixels of its own:
//   fit == 0 (the viewer)   scaled up to fill a 3840 x 2160 box; a larger document keeps its own size, up to
//                           8192 pixels a side
//   fit > 0 (a thumbnail)   scaled to fill a fit x fit box
// Text is drawn in the installed fonts the document names (found through DirectWrite), else in the font of Windows'
// own text; one font per run of text. An <image> draws embedded data only: no file is opened. No filters, no
// animation. cancel is looked at between parsing, layout and drawing, not inside them.
bool DecodeSvg(const uint8_t* data, size_t size, uint32_t fit, Image& out, std::string& err,
    const std::atomic<bool>* cancel = nullptr);
// SVG has no signature: true for XML whose root element is <svg> (only the prolog before the root is read).
bool LooksLikeSvg(const uint8_t* data, size_t size);
// FITS (codec/fits.cpp): page `page` of the file's images. Each 2-D plane of an image HDU (the primary one or an
// IMAGE extension) is a page, three planes in a row (NAXIS3 = 3) one RGB page; sets out.page and out.pageCount.
// Physical values (BZERO + BSCALE x stored): 8- / 16-bit when they are whole numbers from 0 to 65535 with no BLANK
// pixel, float otherwise (BLANK: NaN). Rows drawn bottom-up, as the FITS convention has it, unless ROWORDER is
// TOP-DOWN. Tile-compressed images (fpack, .fz) are read like the others when their tiles are RICE_1, GZIP_1, GZIP_2
// or NOCOMPRESS (floats quantized or not); tables, random groups, HCOMPRESS_1 and PLIO_1 are not.
bool DecodeFits(const uint8_t* data, size_t size, uint32_t page, int bayer, Image& out, std::string& err);
// The decoded size of a FITS file's first page from its headers in data (the first part of the file); 0 when that
// is not FITS or its first image header is not in it.
uint64_t FitsDecodedBytes(const uint8_t* data, size_t size);
// DICOM (codec/dicom.cpp, which says what is read and how): frame `page` of the file's pixel data (a multi-frame
// file's frames are its pages; sets out.page and out.pageCount), the modality's values (Rescale applied: 8- / 16-bit
// when they are whole numbers from 0 to 65535 for every stored value, float otherwise), colour as RGB; the file's
// window and MONOCHROME1's inversion on out (Image::windowLo / windowHi, inverted). opt: the codecs' GPU options.
bool DecodeDicom(const uint8_t* data, size_t size, uint32_t page, Image& out, std::string& err, const DecodeOptions& opt);
// "DICM" after the 128-byte preamble; or, for a .dcm / .dicom (ext) without one, a dataset's first group there.
bool LooksLikeDicom(const uint8_t* data, size_t size, const std::wstring& ext);
// A .dcm or .dicom file name.
bool IsDicomName(const std::wstring& name);
// The decoded size of a DICOM file's frame from its header in data (the first part of the file; 0: not DICOM with
// the preamble, or no size in it).
uint64_t DicomDecodedBytes(const uint8_t* data, size_t size);

// ---- decompression (codec/decompress.cpp)
// Multi-member gzip is decoded member-parallel when member boundaries can be found.
bool Gunzip(const uint8_t* data, size_t size, Buffer& out, std::string& err, int* members = nullptr);
// The first `want` bytes (or fewer: all there are) of what a gzip stream holds, for reading a header; false when
// nothing could be inflated.
bool GunzipPrefix(const uint8_t* data, size_t size, size_t want, std::vector<uint8_t>& out);
// The same for a zlib stream (PNG's iCCP).
bool ZlibPrefix(const uint8_t* data, size_t size, size_t want, std::vector<uint8_t>& out);
// One gzip, zlib or raw deflate stream (told apart by its first bytes) into out, at most cap bytes; n: the bytes it
// held. False when it is damaged or holds more than cap. Small pieces (a FITS tile): no threads of its own.
bool InflateInto(const uint8_t* data, size_t size, uint8_t* out, size_t cap, size_t& n);
bool Unzstd(const uint8_t* data, size_t size, Buffer& out, std::string& err);

// ---- metadata carried into Save / Copy (codec/meta.cpp)
// What the file an image came from says about its pixels. It is read from the file's headers when the image is
// saved or copied, never while decoding (nothing is added to the time to the first frame).
struct SourceMeta {
    Buffer icc;   // ICC profile, as stored (empty: none)
    Buffer exif;  // EXIF as a TIFF structure ("II*\0" / "MM\0*"), as PNG eXIf holds it (empty: none)
    std::string xmp;  // an XMP packet EncodeTiff writes (tag 700); the other encoders' output gets it after (EmbedXmp)
    // The orientation tag written (EXIF-style 1..8): the pixels are to be shown turned so. ReadSourceMeta leaves it;
    // the EXIF carried gets it (PatchExifForSave set it to 1), or an EXIF of it alone; a TIFF its own tag.
    int orientation = 1;
    // Set by who writes: the pixels are a part of the file's picture, or turned by half or mirrored: what the EXIF says of
    // where the camera focused is not carried (FitFocusPoints).
    bool reframed = false;
    bool wantExif = true;  // in: false when only the profile is asked for (opening an image), where the EXIF takes a look of its own
};
// ICC and EXIF of a JPEG, PNG, TIFF, WebP, AVIF, HEIF, JPEG XL, JPEG 2000, PSD or camera RAW file (a RAW's EXIF only: it
// is developed in sRGB), reading no more of the file than its headers. Nothing for .gz / .zst and other formats.
// page: the page of a multi-page TIFF whose profile is read.
void ReadSourceMeta(const std::wstring& path, SourceMeta& meta, uint32_t page = 0);
// The same of a file in memory (name: its name, for the formats told by their extension).
void ReadSourceMeta(const uint8_t* data, size_t size, const std::wstring& name, SourceMeta& meta, uint32_t page = 0);
// True when icc is an ICC profile the pixels of img can carry: a device profile (not a link, abstract or named
// colour profile) of their colour space, GRAY for a gray image and RGB for a colour one. A CMYK JPEG (shown as
// RGB) or an RGB file whose pixels Deneb found gray fails it, and is saved without its profile.
bool IccFits(const Buffer& icc, const Image& img);
// The EXIF of a re-encoded image of w x h pixels: orientation 1 (the pixels are written as Deneb shows them), the
// thumbnail of the whole image unlinked, PixelXDimension / PixelYDimension set to w x h, where the camera focused fitted
// to them (reframed: SourceMeta's). Cleared when not EXIF.
void PatchExifForSave(Buffer& exif, uint32_t w, uint32_t h, bool reframed);
// ---- EXIF made or placed anew (codec/exif.cpp): the makernote goes along where its offsets can be made right (Nikon,
// Fujifilm, Olympus, Pentax, Apple, Canon, Sony, Panasonic), else it is left out rather than broken.
// A camera RAW's own EXIF as a block (sRGB as its colour space, which it is developed in); false: it has none (RAF, RW2).
bool RawOwnExif(const uint8_t* data, size_t size, Buffer& exif);
// The EXIF of a RAW's preview made that of the developed RAW: sRGB, and not said to be dcraw's.
void RawDevelopedExif(Buffer& exif);
// The EXIF of a TIFF or BigTIFF file's directory as a block; false: none of a photo's (or a scanner's) tags.
bool TiffOwnExif(const uint8_t* data, size_t size, uint32_t directory, Buffer& exif);
// exif made to take at most `most` bytes (a JPEG segment's 64 KB): the thumbnail goes, then the makernote, then the
// longest values. False when it cannot.
bool FitExif(Buffer& exif, size_t most);
// exif into the TIFF or BigTIFF file just written at path: its directory again at the end, with the tags.
bool AddTiffExif(const std::wstring& path, const Buffer& exif, std::string& err);
// The TIFF structure of an EXIF block as a container holds it (bare, after "Exif\0\0", or after a 4-byte offset as
// in HEIF / AVIF) into exif; false when it is not one.
bool TakeExif(const uint8_t* p, size_t n, Buffer& exif);
// The colour space an EXIF block (a TIFF structure) names: ColorSpace 1 sRGB; Adobe RGB when it is "uncalibrated"
// and the interoperability index is DCF's option file ("R03"), or 2 as some cameras write it; else none.
Image::ExifSpace ExifColorSpace(const uint8_t* tiff, size_t n);
// ---- EXIF for the info panel (codec/exif.cpp)
struct ExifLine {
    // The info panel's groups, each under a rule with its icon: the camera and how it shot (camera, lens, exposure,
    // mode), the image (when, orientation, what wrote it, whose), the place (GPS), a FITS file's observation, a DICOM
    // file's picture, a map's place on the earth.
    enum class Group : uint8_t { Camera, Image, Place, Observation, Medical, Map };
    std::wstring label, value;  // "Camera", "Canon EOS R5"
    Group group = Group::Image;
    std::wstring link;  // a web address a click on the value opens (GPS: the place on Google Maps); empty: none
};
// What a photo's viewer shows of an EXIF block (a TIFF structure): camera, lens, exposure, mode, date taken, GPS
// position, orientation, software, artist, copyright, caption, a line each (only those it has). page: the directory
// read, for a TIFF file's own pages.
std::vector<ExifLine> DescribeExif(const uint8_t* tiff, size_t n, uint32_t page = 0);
// Those lines for a file: the EXIF of a JPEG, PNG, WebP, AVIF, HEIF or JPEG XL file, the tags of a TIFF file's page,
// a camera RAW's own (the TIFF structure most RAWs are, a CR3's CMT boxes; else what LibRaw gives of its preview).
// found: the file has EXIF at all (lines may still be empty). Reads only the file's headers, as ReadSourceMeta.
std::vector<ExifLine> ReadExifLines(const std::wstring& path, uint32_t page, bool& found);
std::vector<ExifLine> ReadExifLines(const uint8_t* data, size_t size, const std::wstring& name, uint32_t page, bool& found);
// Where the camera focused, as its file says: what the makernote of a Canon, Nikon, Sony, Fujifilm, Panasonic or Olympus /
// OM camera records, else EXIF's own subject area (phones). Null: nothing of it, focused by hand, or a point that is only
// named (most of Nikon's DSLRs: which of the viewfinder's points, not where it is). exif: the file's EXIF block as
// ReadSourceMeta found it (a TIFF file and a camera RAW are read themselves, a JPEG XL file's is looked for here).
std::shared_ptr<const FocusPoints> ReadFocusPoints(const uint8_t* data, size_t size, const std::wstring& name, uint32_t page, const Buffer& exif);
// The light the camera balanced its picture for. Its own number where its makernote has one (Canon, Nikon's automatic
// balance, Panasonic, an iPhone; Sony, Fujifilm and Olympus where it was set by hand in K); else, of a RAW, what its
// multipliers come to (RawAsShotLight), to 50 K. 0: nothing says it, which most cameras' JPEGs do not.
struct AsShotLight {
    int kelvin = 0;
    const char* from = nullptr;  // what said it, for deneb-cli
};
AsShotLight ReadAsShotLight(const std::wstring& path, uint32_t page);
AsShotLight ReadAsShotLight(const uint8_t* data, size_t size, const std::wstring& name, uint32_t page);
// That record in the EXIF block tiff[0, n) of a picture written anew, in place: the pixels it names scaled by sx and sy, or
// (reframed: the picture is no longer framed as the camera took it) all of it set to zero, as other programs read it too.
void FitFocusPoints(uint8_t* tiff, size_t n, bool reframed, double sx, double sy);
// Where a map is on the earth (Image::geo, geo.h), for the same section: its CRS, projection and datum, the size of a
// pixel, its corners' and centre's longitude and latitude (a click on the centre opens the map), the area it covers,
// its bands' names and units, where it was read from. codec/georef.cpp.
std::vector<ExifLine> DescribeGeo(const GeoRef& g);
// Image::geo of a decoded picture: ReadGeoRef on its file (a TIFF page's keys, the sidecars next to path), on the
// picture as decoded (its orientation and a TIFF overview's scale counted in); a map stored south up (or east to west)
// turned north up in its pixels, as GDAL-based viewers show it (GeoRef::turned says so). codec/georef.cpp.
void AttachGeoRef(const uint8_t* data, size_t size, bool tiff, uint32_t page, const std::wstring& path, Image& img);
// A TIFF page whose GDAL metadata (its own, or the .aux.xml beside path) makes three of its bands red, green and blue,
// by their colour interpretation or else their names: those bands (PackBands), the natural colour picture it opens
// as; else 0 (the decoder ignores it for a page stored as RGB in that order). codec/georef.cpp.
uint32_t NaturalColorBands(const uint8_t* data, size_t size, uint32_t page, const std::wstring& path);
// DecodeOptions::bands made one for this page: 0 the natural colour picture, an index (bandmath.h) the formula of the
// bands that the metadata, their names (Sentinel-2's) or a Landsat file's name say are its two; one they do not tell
// is left as it is where no band is named (the decoder takes a fourth band beside RGB for the near infrared).
uint32_t TiffBandsFor(const uint8_t* data, size_t size, uint32_t page, const std::wstring& path, uint32_t bands);
// What a FITS header says of the observation, for the same section: object, frame type, exposure (gain, offset or
// ISO), filter, camera, sensor (temperature, pixel size, binning), telescope (focal length, f-ratio), pointing, plate
// solution (WCS: projection, sky per pixel), date taken, site, stack, focuser, observer, software; a line each (only
// those it has). The page's HDU first, then the primary header. codec/fits.cpp; ReadExifLines calls it for FITS
// files (a .fits.gz: the start of it, inflated).
std::vector<ExifLine> DescribeFits(const uint8_t* data, size_t size, uint32_t page);
// What a DICOM header says of the picture, for the same section: modality, equipment, body part, study, series,
// date, exposure, pixel size, windows, rescale, pixels, encoding, frames (only those it has). Never the patient's
// name, ID or birth date. Text in the file's character set (UTF-8, ISO 8859, Korean, Chinese). codec/dicom.cpp.
std::vector<ExifLine> DescribeDicom(const uint8_t* data, size_t size, uint32_t page);
// Tags kept in a FITS file: its REGION binary table (codec/fits.cpp says which and how), normalised (0..1) to
// the first page as shown (rows turned over as Deneb shows them), as XmpTag is.
struct FitsTag {
    double x = 0, y = 0;  // a point, or a rectangle's centre
    std::wstring label;
    double w = 0, h = 0;  // both 0: a point
    bool operator==(const FitsTag&) const = default;
};
// The file's tags (data: the whole file); w x h: that page. false: not a FITS file whose REGION table Deneb takes (none,
// or not one of points and upright boxes only at the end).
bool ReadFitsTags(const uint8_t* data, size_t size, std::vector<FitsTag>& tags, uint32_t& w, uint32_t& h);
enum class FitsTagsWrite {
    Written,  // in the file (none: its REGION table taken away), or already so
    Sidecar,  // not this file's to hold (a .fits.gz, someone else's regions, read-only, ...): the XMP sidecar's
    Failed,   // err says why
};
// Puts tags in the file's REGION table: the old one cut off the end and the new one appended (when the file is mapped
// elsewhere, the file is written again through a copy); EXTEND = F becomes T. w x h: the first page.
FitsTagsWrite WriteFitsTags(const std::wstring& path, const std::vector<FitsTag>& tags, uint32_t& w, uint32_t& h, std::string& err);
// The EXIF of a JPEG XL file (its Exif box, Brotli-compressed or not) as the TIFF structure; false when it has none.
bool JxlExif(const uint8_t* data, size_t size, Buffer& exif);  // codec/jxl.cpp
// Per-format parts of ReadSourceMeta, on the file in memory (each file maps only what it reads).
void JpegSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta);  // codec/jpegcrop.cpp
void PngSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta);   // codec/png.cpp
void TiffSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta, uint32_t page = 0);  // codec/tiff.cpp
void AvifSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta);  // codec/avif.cpp
void HeifSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta);  // codec/heif.cpp
void JxlSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta);   // codec/jxl.cpp
// The XMP packet of the formats whose boxes need their library (xmp.cpp reads the rest itself); false: none.
bool AvifXmp(const uint8_t* data, size_t size, std::string& xmp);  // codec/avif.cpp
bool HeifXmp(const uint8_t* data, size_t size, std::string& xmp);  // codec/heif.cpp
bool JxlXmp(const uint8_t* data, size_t size, std::string& xmp);   // codec/jxl.cpp
// Sets the first directory's XMP (tag 700) of the TIFF file at path, in the file: libtiff writes the directory
// again at the end of the file (the pixels stay where they are).
bool TiffWriteXmp(const std::wstring& path, const std::string& packet, std::string& err);  // codec/tiff.cpp
void RawSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta);   // codec/raw.cpp
AsShotLight RawAsShotLight(const uint8_t* data, size_t size);             // codec/raw.cpp
// An ICC profile (lcms) for colours a file describes without one: RGB from its white point and primaries (CIE xy:
// white x, y, then red, green and blue x, y) or gray (prim null) from the white, with a power curve of gamma
// (signal = linear^(1/gamma)). A PNG's gAMA / cHRM, a QOI's linear flag. Empty when lcms makes none.
Buffer MakeGammaIcc(const double white[2], const double* prim, double gamma, const char* description);  // codec/meta.cpp

// ---- encoders (codec/encode.cpp)
// PNG with cICP when the image has CICP colour (primaries and transfer given; HDR and other tagged images with
// fewer than 16 bits are then scaled to the full 16-bit range, as the PNG and CICP specifications read samples,
// and get no sBIT, unless a sample is already above those bits), and with meta's ICC profile (iCCP) and EXIF (eXIf) when given and they fit the image.
// progress (Png, Tiff, Jph): the rows encoded, as done of the stage the caller started; a cancel stops it (false,
// err "cancelled").
bool EncodePng(const Image& img, Buffer& out, std::string& err, const SourceMeta* meta = nullptr, Progress* progress = nullptr);
// TIFF with meta's ICC profile when given and it fits the image (TIFF has no CICP tag).
bool EncodeTiff(const Image& img, const std::wstring& path, std::string& err, const SourceMeta* meta = nullptr,
                Progress* progress = nullptr);
bool EncodeJph(const Image& img, Buffer& out, std::string& err, Progress* progress = nullptr);  // lossless HTJ2K (OpenJPH)
// meta's EXIF for an image of w x h into the JPH file in jph, behind the codestream: a uuid box, as ExifTool and Exiv2
// read and write EXIF in JPEG 2000 files.
void AddJphExif(Buffer& jph, const SourceMeta& meta, uint32_t w, uint32_t h);
// Lossy JPEG (libjpeg-turbo) at quality 1..100: 8-bit gray or YCbCr, its colour at full resolution (4:4:4) from
// quality 90 up and halved both ways (4:2:0) below, Huffman tables optimised. 10..16-bit samples are scaled to 8
// bits; transparency is laid over white (JPEG has none). With meta's ICC profile and EXIF, as PNG. Float and HDR
// (PQ / HLG) images are refused: 8-bit JPEG cannot hold them.
bool EncodeJpeg(const Image& img, int quality, Buffer& out, std::string& err, const SourceMeta* meta = nullptr,
                Progress* progress = nullptr);
// WebP (libwebp): lossy at quality 1..100, or lossless; transparency kept. 8-bit as JPEG; with meta's ICC profile
// and EXIF (ICCP and EXIF chunks). At most 16383 px a side, as the format allows.
bool EncodeWebp(const Image& img, int quality, bool lossless, Buffer& out, std::string& err, const SourceMeta* meta = nullptr,
                Progress* progress = nullptr);
// JPEG XL (libjxl): lossy at quality 1..100 (the distance libjxl maps it to: 90 is 1.0), or lossless; 8/16-bit gray,
// gray + alpha, RGB and RGBA as such. Its colour: meta's ICC profile when given and it fits the image, else the image's
// CICP colour, else sRGB; meta's EXIF and XMP as boxes, and the orientation tag. Float images are refused (TIFF keeps
// them). The bar does not move within the encoding; a cancel stops it at libjxl's next step.
bool EncodeJxl(const Image& img, int quality, bool lossless, Buffer& out, std::string& err, const SourceMeta* meta = nullptr,
               Progress* progress = nullptr);
// BMP, uncompressed: gray alone as 8 bits with a palette of greys, RGB as 24-bit BGR, with an alpha 32-bit BGRA (a V5
// header with the channel masks: Windows reads the alpha, other programs show it without). 8-bit as JPEG, which
// 10..16-bit samples are scaled to; float and HDR images are refused. No ICC profile, EXIF or XMP.
bool EncodeBmp(const Image& img, Buffer& out, std::string& err, Progress* progress = nullptr);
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
// The JPEG of a file as Deneb opens it: the file itself, or what a .gz / .zst holds. progress: the bytes read.
bool ReadJpegFile(const std::wstring& path, Buffer& jpeg, std::string& err, Progress* progress = nullptr, uint32_t page = 0);
// A crop of a lossy JPEG made from its DCT coefficients, with no decoding or re-encoding (as jpegtran -crop); every
// marker kept. x, y, w, h are pixels of the image as DecodeJpeg returns it (EXIF orientation applied); the crop
// keeps the orientation tag. Its edges move out to the 8/16-px block grid where they must: see kept.
// orient: an orientation (EXIF-style 1..8) to show the crop in on top of the file's own, written into its EXIF
// orientation tag (an APP1 "Exif" segment is added when the file has none): the blocks themselves stay as they are.
// A single Huffman-coded scan (baseline) is cut on every thread (jpegcrop.cpp says how), anything else by TurboJPEG
// on one. progress: the stage the caller started is the crop's (rows done, when that is known); cancelled: false
// with err "cancelled".
bool CropJpegLossless(const uint8_t* data, size_t size, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Buffer& out,
                      JpegCropInfo& kept, std::string& err, int orient = 1, Progress* progress = nullptr);

// ---- orientation tags (codec/jpegcrop.cpp, codec/orient.cpp, codec/tiff.cpp)
// Save keeps a turn of the view in the file's orientation tag when it is asked to: the image data is not touched, as
// the XMP keeps a colour adjustment. The tag of an EXIF TIFF structure (as PNG eXIf holds it; 1 when it has none),
// and that tag set to o: in place, or the first directory written again at its end with the tag added (an empty
// structure: one of the tag alone). False when it is not a TIFF structure.
int ExifTiffOrientation(const uint8_t* tiff, size_t n);
bool SetExifTiffOrientation(Buffer& tiff, int o);
// The orientation tag of a PNG (its eXIf before the image data) and of a WebP (its EXIF chunk); 1 when none.
int PngOrientation(const uint8_t* data, size_t size);
int WebpOrientation(const uint8_t* data, size_t size);
// The orientation tag of a JPEG, PNG or WebP file in memory set to o, nothing else changed: the JPEG's APP1 Exif, the
// PNG's eXIf (moved before the image data), the WebP's EXIF chunk (VP8X's flag set, a VP8X added to a simple file).
// An EXIF of the tag alone where there is none (and nothing added for 1). False (err) when it cannot be.
bool SetFileOrientation(Buffer& file, int o, std::string& err);
// A TIFF file's first directory written again with orientation tag o (libtiff, on the file itself: a copy being
// written, as WriteFileSafely gives).
bool TiffSetOrientation(const std::wstring& path, int o, std::string& err);
bool SetJpegOrientationTag(Buffer& jpeg, int o, std::string& err);  // SetFileOrientation's JPEG part

} // namespace deneb
