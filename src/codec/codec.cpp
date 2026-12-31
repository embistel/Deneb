#include "codec/codec.h"
#include "codec/archive.h"
#include "codec/comic.h"
#include "codec/gainmap.h"
#include "codec/extensions.h"
#include "codec/igpu.h"
#include "color.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <exception>
#include <new>

namespace deneb {

namespace {
bool IsRawExtension(const std::wstring& ext)
{
    static const wchar_t* const kRawExts[] = {
        L"dng", L"cr2", L"cr3", L"crw", L"nef", L"nrw", L"arw", L"srf", L"sr2",
        L"orf", L"ori", L"rw2", L"rwl", L"raf", L"pef", L"ptx", L"srw",
        L"iiq", L"cap", L"3fr", L"fff", L"mrw", L"mdc", L"x3f",
        L"mef", L"mos", L"erf", L"dcr", L"kdc", L"k25", L"sti", L"bay", L"ari",
    };
    for (const wchar_t* e : kRawExts)
        if (ext == e) return true;
    return false;
}

bool HasExtension(const std::wstring& ext)
{
    for (const wchar_t* const* e = kExtensions; *e; ++e)
        if (ext == *e) return true;
    return false;
}

bool StartsWith(const uint8_t* d, size_t n, const char* sig, size_t len)
{
    return n >= len && std::memcmp(d, sig, len) == 0;
}

// ISOBMFF 'ftyp' brands: AVIF, HEIF, Canon CR3.
FileFormat DetectIsoBmff(const uint8_t* d, size_t n)
{
    if (n < 16 || std::memcmp(d + 4, "ftyp", 4) != 0) return FileFormat::Unknown;
    uint32_t boxSize = ReadBE32(d);
    if (boxSize < 16 || boxSize > n) boxSize = uint32_t(std::min<size_t>(n, 64));
    bool avif = false, heif = false, cr3 = false;
    for (uint32_t off = 8; off + 4 <= boxSize; off += 4) {
        if (off == 12) continue;  // minor version
        const uint8_t* b = d + off;
        if (!std::memcmp(b, "crx ", 4)) cr3 = true;
        if (!std::memcmp(b, "avif", 4) || !std::memcmp(b, "avis", 4)) avif = true;
        if (!std::memcmp(b, "heic", 4) || !std::memcmp(b, "heix", 4) || !std::memcmp(b, "hevc", 4) ||
            !std::memcmp(b, "hevx", 4) || !std::memcmp(b, "heim", 4) || !std::memcmp(b, "heis", 4) ||
            !std::memcmp(b, "mif1", 4) || !std::memcmp(b, "msf1", 4) || !std::memcmp(b, "mif2", 4))
            heif = true;
    }
    if (cr3) return FileFormat::RAW;
    if (avif) return FileFormat::AVIF;
    if (heif) return FileFormat::HEIF;
    return FileFormat::Unknown;
}

// JPEG vs JPEG-LS: walk markers to the first SOF.
FileFormat DetectJpegFlavor(const uint8_t* d, size_t n)
{
    size_t p = 2;
    while (p + 4 <= n) {
        if (d[p] != 0xFF) return FileFormat::JPEG;
        uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }
        if (m == 0xF7 || m == 0xF8) return FileFormat::JPEGLS;   // SOF55 / LSE
        if ((m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) || m == 0xDA) return FileFormat::JPEG;
        if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7) || m == 0x01) { p += 2; continue; }
        p += 2 + ReadBE16(d + p + 2);
    }
    return FileFormat::JPEG;
}
}

const wchar_t* const* SupportedExtensions() { return kExtensions; }

bool IsJpeg2000Name(const std::wstring& name)
{
    std::wstring n = ToLower(name);
    if (n.size() > 3 && n.ends_with(L".gz")) n.resize(n.size() - 3);
    std::wstring ext = ExtensionOf(n);
    return ext == L"jph" || ext == L"jhc" || ext == L"j2c" || ext == L"j2k" || ext == L"jpc" || ext == L"jp2" ||
           ext == L"jpx" || ext == L"jpf";
}

bool IsJxlName(const std::wstring& name) { return ExtensionOf(ToLower(name)) == L"jxl"; }

bool IsAvifName(const std::wstring& name) { return ExtensionOf(ToLower(name)) == L"avif"; }

bool IsExrName(const std::wstring& name) { return ExtensionOf(ToLower(name)) == L"exr"; }

bool IsHeifName(const std::wstring& name)
{
    const std::wstring ext = ExtensionOf(ToLower(name));
    return ext == L"heic" || ext == L"heif" || ext == L"hif";
}

bool IsGpuDecodeName(const std::wstring& name)
{
    if (IsJpeg2000Name(name)) return true;
    const std::wstring ext = ExtensionOf(ToLower(name));
    // (DICOM: the large ones mostly hold JPEG 2000 or JPEG)
    return ext == L"jpg" || ext == L"jpeg" || ext == L"jpe" || ext == L"jfif" || ext == L"dcm" || ext == L"dicom";
}

bool IsRawFileName(const std::wstring& name)
{
    return IsRawExtension(ExtensionOf(name));
}

bool IsSupportedFileName(const std::wstring& name)
{
    std::wstring ext = ExtensionOf(name);
    if (ext == L"gz" || ext == L"zst") {
        std::wstring inner = name.substr(0, name.size() - ext.size() - 1);
        return HasExtension(ExtensionOf(inner));
    }
    return HasExtension(ext);
}

FileFormat DetectFormat(const uint8_t* d, size_t n, const std::wstring& ext)
{
    // First: a DICOM file's preamble may hold a TIFF header (a file both formats read).
    if (LooksLikeDicom(d, n, ext)) return FileFormat::DICOM;
    // An archive is one of pictures only by its name (a .docx is a Zip file too), whichever kind it then is (a .cbr that is
    // a Zip file is common).
    if (Archive::Is(d, n)) {
        if (IsComicName(L"." + ext)) return FileFormat::COMIC;
        if (ext == L"ora") return FileFormat::ORA;
    }
    if (n >= 2 && d[0] == 0x1F && d[1] == 0x8B) return FileFormat::GZIP;
    if (n >= 4 && ReadLE32(d) == 0xFD2FB528u) return FileFormat::ZSTD;
    if (n >= 12 && ReadBE32(d) == 12 && !std::memcmp(d + 4, "jP  ", 4) && ReadBE32(d + 8) == 0x0D0A870A)
        return FileFormat::J2KBox;
    if (n >= 12 && ReadBE32(d) == 12 && !std::memcmp(d + 4, "JXL ", 4)) return FileFormat::JXL;
    if (n >= 4 && d[0] == 0xFF && d[1] == 0x4F && d[2] == 0xFF && d[3] == 0x51) return FileFormat::J2KStream;
    if (n >= 2 && d[0] == 0xFF && d[1] == 0x0A) return FileFormat::JXL;
    if (StartsWith(d, n, "\x89PNG\r\n\x1a\n", 8)) return FileFormat::PNG;
    if (n >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return DetectJpegFlavor(d, n);
    if (StartsWith(d, n, "GIF8", 4)) return FileFormat::GIF;
    if (StartsWith(d, n, "BM", 2) && n >= 26) return FileFormat::BMP;
    if (StartsWith(d, n, "II*\0", 4) || StartsWith(d, n, "MM\0*", 4) || StartsWith(d, n, "II+\0", 4) ||
        StartsWith(d, n, "MM\0+", 4)) {
        // Camera RAW formats built on TIFF containers (CR2 has a unique marker; others by extension).
        if ((n >= 11 && d[0] == 'I' && d[1] == 'I' && d[8] == 'C' && d[9] == 'R' && d[10] == 2) || IsRawExtension(ext))
            return FileFormat::RAW;
        return FileFormat::TIFF;
    }
    // Non-TIFF camera RAW signatures (Olympus ORF/ORI, Panasonic RW2, Fujifilm RAF, Canon CRW, Minolta MRW, Sigma X3F, ARRI).
    if (StartsWith(d, n, "IIRO", 4) || StartsWith(d, n, "IIRS", 4) || StartsWith(d, n, "IIU\0", 4) ||
        StartsWith(d, n, "FUJIFILMCCD-RAW ", 16) || StartsWith(d, n, "\0MRM", 4) || StartsWith(d, n, "FOVb", 4) ||
        StartsWith(d, n, "ARRI", 4) ||
        (n >= 14 && (StartsWith(d, n, "II", 2) || StartsWith(d, n, "MM", 2)) && !std::memcmp(d + 6, "HEAPCCDR", 8)))
        return FileFormat::RAW;
    if (n >= 4 && d[0] == 'I' && d[1] == 'I' && d[2] == 0xBC) return FileFormat::JXR;
    if (n >= 12 && StartsWith(d, n, "RIFF", 4) && !std::memcmp(d + 8, "WEBP", 4)) return FileFormat::WEBP;
    if (FileFormat f = DetectIsoBmff(d, n); f != FileFormat::Unknown) return f;
    if (n >= 4 && ReadLE32(d) == 0x01312F76u) return FileFormat::EXR;
    if (StartsWith(d, n, "qoif", 4)) return FileFormat::QOI;
    if (StartsWith(d, n, "8BPS", 4)) return FileFormat::PSD;
    if (StartsWith(d, n, "#?RADIANCE", 10) || StartsWith(d, n, "#?RGBE", 6)) return FileFormat::HDR;
    if (StartsWith(d, n, "DDS ", 4)) return FileFormat::DDS;
    if (StartsWith(d, n, "SIMPLE  =", 9)) return FileFormat::FITS;
    if (n >= 3 && d[0] == 'P' && ((d[1] >= '1' && d[1] <= '7') || d[1] == 'f' || d[1] == 'F') &&
        (d[2] == '\n' || d[2] == '\r' || d[2] == ' ' || d[2] == '\t'))
        return FileFormat::PNM;
    if (n >= 4 && d[0] == 0 && d[1] == 0 && (d[2] == 1 || d[2] == 2) && d[3] == 0 && (ext == L"ico" || ext == L"cur"))
        return FileFormat::ICO;
    // No signature: the root element, after every signature above has had its say.
    if (LooksLikeSvg(d, n) || ext == L"svg") return FileFormat::SVG;
    if (IsRawExtension(ext)) return FileFormat::RAW;
    if (ext == L"tga") return FileFormat::TGA;
    if (ext == L"j2c" || ext == L"j2k" || ext == L"jpc" || ext == L"jhc") return FileFormat::J2KStream;
    return FileFormat::Unknown;
}

const char* FormatName(FileFormat f)
{
    switch (f) {
    case FileFormat::J2KBox: return "JPEG 2000 (file)";
    case FileFormat::J2KStream: return "JPEG 2000 (codestream)";
    case FileFormat::JXL: return "JPEG XL";
    case FileFormat::PNG: return "PNG";
    case FileFormat::JPEG: return "JPEG";
    case FileFormat::JPEGLS: return "JPEG-LS";
    case FileFormat::GIF: return "GIF";
    case FileFormat::BMP: return "BMP";
    case FileFormat::TIFF: return "TIFF";
    case FileFormat::WEBP: return "WebP";
    case FileFormat::AVIF: return "AVIF";
    case FileFormat::HEIF: return "HEIF";
    case FileFormat::EXR: return "OpenEXR";
    case FileFormat::QOI: return "QOI";
    case FileFormat::PNM: return "PNM";
    case FileFormat::PSD: return "PSD";
    case FileFormat::HDR: return "Radiance HDR";
    case FileFormat::DDS: return "DDS";
    case FileFormat::JXR: return "JPEG XR";
    case FileFormat::ICO: return "ICO";
    case FileFormat::TGA: return "TGA";
    case FileFormat::SVG: return "SVG";
    case FileFormat::FITS: return "FITS";
    case FileFormat::RAW: return "Camera RAW";
    case FileFormat::GZIP: return "gzip";
    case FileFormat::ZSTD: return "zstd";
    case FileFormat::DICOM: return "DICOM";
    case FileFormat::COMIC: return "comic book";
    case FileFormat::ORA: return "OpenRaster";
    default: return "unknown";
    }
}

namespace {
// Whether a picture of need bytes is too large to be decoded whole just to be looked at.
bool TooLargeWhole(uint64_t need, const std::atomic<uint64_t>* budget)
{
    return need > std::max(FreeMemory() / 2, uint64_t(64) << 20) || need > BudgetFor(need, budget);
}
}  // namespace

uint64_t BudgetFor(uint64_t need, const std::atomic<uint64_t>* budget)
{
    if (!budget || need <= (uint64_t(512) << 20)) return ~uint64_t(0);  // (512 MB: ParseRamBudget's least)
    budget->wait(0);
    return *budget;
}

bool WantsTiles(uint64_t need, const DecodeOptions& opt)
{
    return opt.tilesFromFile && opt.tilesWhenLarge && !opt.sourcePath.empty() && TooLargeWhole(need, opt.viewBudget);
}

namespace {
ImagePtr DecodeMemoryUnguarded(const uint8_t* data, size_t size, const std::wstring& nameHint, std::string& err,
    const DecodeOptions& opt)
{
    std::wstring ext = ExtensionOf(nameHint);
    FileFormat f = DetectFormat(data, size, ext);
    auto img = std::make_shared<Image>();
    const double t0 = NowMs();
    bool ok = false;
    std::string e;
    auto tryDecoder = [&](bool (*fn)(const uint8_t*, size_t, Image&, std::string&)) {
        if (ok) return;
        std::string e2;
        ok = fn(data, size, *img, e2);
        if (!ok && e.empty()) e = e2;
    };
    // A picture of need bytes (0: not known) whose parts can be read from its file: one that would take most of the memory
    // free now, or more than the budget, as a small picture of it and tiles from the file (parts); else whole, and in tiles
    // when it turns out not to fit. True when nothing is left to do: it is in tiles, or cancelled.
    const auto wholeOrTiles = [&](uint64_t need, bool (*parts)(const uint8_t*, size_t, const DecodeOptions&, Image&, std::string&), const auto& whole) {
        const auto cancelled = [&] { return opt.cancel && *opt.cancel; };
        const auto inTiles = [&] {
            std::string no;
            ok = parts(data, size, opt, *img, no);
            if (!ok) Log("%s not in tiles: %s", FormatName(f), no.c_str());
            return ok;
        };
        const bool tiles = WantsTiles(need, opt);
        if (tiles && inTiles()) return true;
        if (tiles && cancelled()) { e = "cancelled"; return true; }
        const bool large = !tiles && opt.tilesFromFile && !opt.sourcePath.empty() && need >= (uint64_t(256) << 20);
        try {
            if (large) Buffer(size_t(need));  // asked for before anything is done: there may not be that much
            whole();
        } catch (const std::bad_alloc&) {
            if (!large) throw;
            *img = Image();
            e = "not enough memory for its pixels";
        }
        return !ok && large && !cancelled() && e != "cancelled" && inTiles();
    };
    switch (f) {
    case FileFormat::J2KBox:
    case FileFormat::J2KStream:
        wholeOrTiles(opt.tilesFromFile ? Jpeg2000WholeBytes(data, size) : 0, DecodeJpeg2000InTiles,
                     [&] { ok = DecodeJpeg2000(data, size, *img, e, opt); });
        break;
    case FileFormat::JXL: ok = DecodeJxl(data, size, *img, e, opt); break;
    case FileFormat::PNG: tryDecoder(DecodePng); tryDecoder(DecodeStb); tryDecoder(DecodeWic); break;
    case FileFormat::JPEG: {
        // Why the GPU did not decode it, for the info panel (not an error: the CPU's, if any, is the one to tell).
        // Sent to the CPU by the caller: only what the file itself says (the caller adds its own reason).
        std::string why;
        igpu::ScreenDecodeDone(igpu::Decoder::Cpu, 0, 0);  // (none from before on this thread)
        double tCpu = NowMs();
        if (wholeOrTiles(opt.tilesFromFile ? JpegWholeBytes(data, size) : 0, DecodeJpegInTiles, [&] {
                if (opt.jpegPath != CpuGpu::ForceCpu) ok = DecodeJpegGpu(data, size, *img, why, opt.gpuWait, JpegPathOf(opt));
                else if (opt.wantWhy) why = JpegGpuWhyNot(data, size);
                tCpu = NowMs();
                if (!ok) ok = DecodeJpeg(data, size, *img, e, opt.cancel);
            })) break;
        // The image on screen decoded by the CPU, when it is one the iGPU's engine takes: its time weighed against the GPUs'.
        const bool cpu = ok && img->decoder.rfind("libjpeg-turbo", 0) == 0;
        igpu::ScreenDecodeDone(igpu::Decoder::Cpu, cpu ? NowMs() - tCpu : 0, double(img->width) * img->height / 1e6);
        // (given up: not to be tried in another way. What the decoder said counts: the flag may be taken back by now)
        if (e != "cancelled") { tryDecoder(DecodeStb); tryDecoder(DecodeWic); }
        if (ok && !IsGpuJpegDecoder(img->decoder)) img->decoderWhy = why;
        break;
    }
    case FileFormat::JPEGLS: tryDecoder(DecodeJpegLS); break;
    case FileFormat::BMP: tryDecoder(DecodeBmp); tryDecoder(DecodeStb); tryDecoder(DecodeWic); break;
    case FileFormat::TIFF:
        ok = DecodeTiffPage(data, size, opt.page, *img, e, opt.maxPixels, TiffBandsFor(data, size, opt.page, opt.sourcePath, opt.bands), &opt);
        // (not for a later page: WIC would show the first; nor where WIC knows no more than libtiff: it would
        // return wrong pixels for a LERC or JPEG XL tile, complex samples ..., and no error)
        if (!ok && !opt.page && !(opt.cancel && *opt.cancel) && TiffWicMayHelp(data, size)) tryDecoder(DecodeWic);
        break;
    case FileFormat::WEBP: tryDecoder(DecodeWebp); tryDecoder(DecodeWic); break;
    case FileFormat::AVIF: ok = DecodeAvif(data, size, *img, e, opt); tryDecoder(DecodeHeif); tryDecoder(DecodeWic); break;
    case FileFormat::HEIF: ok = DecodeHeif(data, size, *img, e, opt); tryDecoder(DecodeWic); break;
    case FileFormat::EXR: ok = DecodeExr(data, size, *img, e, opt); break;
    case FileFormat::QOI: tryDecoder(DecodeQoi); break;
    case FileFormat::PNM: tryDecoder(DecodePnm); tryDecoder(DecodeStb); break;
    case FileFormat::GIF: tryDecoder(DecodeGif); tryDecoder(DecodeStb); tryDecoder(DecodeWic); break;
    case FileFormat::PSD: tryDecoder(DecodePsd); tryDecoder(DecodeStb); tryDecoder(DecodeWic); break;
    case FileFormat::HDR: case FileFormat::TGA:
        tryDecoder(DecodeStb); tryDecoder(DecodeWic); break;
    case FileFormat::DDS: tryDecoder(DecodeDds); tryDecoder(DecodeWic); break;
    case FileFormat::SVG: ok = DecodeSvg(data, size, 0, *img, e, opt.cancel); break;
    case FileFormat::FITS: ok = DecodeFits(data, size, opt.page, opt.bayer, *img, e); break;
    case FileFormat::DICOM: ok = DecodeDicom(data, size, opt.page, *img, e, opt); break;
    case FileFormat::COMIC: return DecodeComic(data, size, err, opt);  // (a page: whole as it comes from here again)
    case FileFormat::ORA: return DecodeOpenRaster(data, size, err, opt);
    case FileFormat::RAW:
        ok = DecodeRaw(data, size, ext, *img, e, opt);
        // (not for the camera's picture, page 2: WIC would give the RAW again)
        if (!ok && !opt.page && !(opt.cancel && opt.cancel->load(std::memory_order_relaxed))) tryDecoder(DecodeWic);
        break;
    case FileFormat::GZIP: case FileFormat::ZSTD: {
        Buffer inner;
        const double ti = NowMs();
        int members = 0;
        bool dok = f == FileFormat::GZIP ? Gunzip(data, size, inner, e, &members) : Unzstd(data, size, inner, e);
        if (!dok) break;
        const double inflateMs = NowMs() - ti;
        std::wstring innerName = nameHint;
        if (!ext.empty()) innerName.resize(innerName.size() - ext.size() - 1);
        // One level only: gzip in zstd in gzip ... would recurse once a level, as deep as a small file asks.
        const FileFormat innerFormat = DetectFormat(inner.data(), inner.size(), ExtensionOf(innerName));
        if (innerFormat == FileFormat::GZIP || innerFormat == FileFormat::ZSTD) {
            e = "nested compressed stream";
            break;
        }
        if (innerFormat == FileFormat::COMIC) {  // (unpacked whole again for every page)
            e = "an archive compressed once more: unpack it first";
            break;
        }
        ImagePtr r = DecodeMemory(inner.data(), inner.size(), innerName, err, opt);
        if (r) {
            r->inflateMs = inflateMs;
            r->format += f == FileFormat::GZIP ? " + gzip" : " + zstd";
            if (members > 1) r->details += (r->details.empty() ? "" : ", ") + Format("%d gzip members", members);
        }
        return r;
    }
    default:
        tryDecoder(DecodeWic);
        break;
    }
    if (!ok || img->pixels.empty() || !img->width || !img->height) {
        err = e.empty() ? std::string("unsupported or corrupt image (") + FormatName(f) + ")" : e;
        return nullptr;
    }
    // A gain map (UltraHDR / Adobe JPEG, AVIF): noted, and on an HDR display the HDR rendition made of it.
    if ((f == FileFormat::JPEG || f == FileFormat::AVIF) && !img->tiles) ApplyGainMap(data, size, f, *img, opt);
    DropOpaqueAlpha(*img);
    if (f != FileFormat::GZIP && f != FileFormat::ZSTD) AttachGeoRef(data, size, f == FileFormat::TIFF, opt.page, opt.sourcePath, *img);
    img->decodeMs = NowMs() - t0;
    if (img->format.empty()) img->format = FormatName(f);
    if (opt.computeStats) {
        ComputeStats(*img);
        RefineBitDepth(*img);
        ComputeLightPeak(*img);
    }
    if (img->tiles) img->tiles->SetFormat(*img);  // (its parts to come out as it has)
    return img;
}
}  // namespace

bool HdrHeader(const uint8_t* head, size_t size, size_t& need)
{
    need = 0;
    if (size >= 8 && head[0] == 0x89 && head[1] == 'P') return PngHdrHeader(head, size, need);
    if (size >= 4 && head[0] == 'I' && head[1] == 'I' && head[2] == 0xBC) return JxrScRgbHeader(head, size, need);
    return false;
}

bool IsJpeg2000Data(const uint8_t* data, size_t size)
{
    FileFormat f = DetectFormat(data, size, L"");
    return f == FileFormat::J2KBox || f == FileFormat::J2KStream;
}

bool IsRawData(const uint8_t* data, size_t size, const std::wstring& nameHint)
{
    return DetectFormat(data, size, ExtensionOf(nameHint)) == FileFormat::RAW;
}

namespace {
ImagePtr DecodePreviewUnguarded(const uint8_t* data, size_t size, const std::wstring& nameHint, uint32_t maxDim, std::string& err,
                                const DecodeOptions& whole)
{
    const std::wstring ext = ExtensionOf(nameHint);
    FileFormat f = DetectFormat(data, size, ext);
    auto img = std::make_shared<Image>();
    const double t0 = NowMs();
    if (f == FileFormat::JPEG) {
        if (whole.tilesFromFile && WantsTiles(JpegWholeBytes(data, size), whole)) return nullptr;  // (its first picture is there as soon)
        if (!WantsJpegPreview(data, size) || !DecodeJpegPreview(data, size, *img, err, whole.cancel)) return nullptr;
    } else if (f == FileFormat::J2KBox || f == FileFormat::J2KStream) {
        if (std::string no; whole.tilesFromFile && WantsTiles(Jpeg2000WholeBytes(data, size), whole) && Jpeg2000HasParts(data, size, no)) return nullptr;
        if (!DecodeJpeg2000Preview(data, size, maxDim, *img, err)) return nullptr;
        img->format = f == FileFormat::J2KBox ? "JPEG 2000 family" : "JPEG 2000 codestream";
    } else if (f == FileFormat::RAW) {
        if (!DecodeRawPreview(data, size, ext, *img, err)) return nullptr;
    } else if (f == FileFormat::TIFF) {  // an overview of the page
        DecodeOptions opt = whole;
        opt.fitSide = maxDim;
        opt.progress = nullptr;
        img = DecodeMemoryUnguarded(data, size, nameHint, err, opt);
        if (!img || img->scale <= 1.0 || img->tiles) return nullptr;
        img->isPreview = true;
        return img;
    } else {
        return nullptr;
    }
    img->decodeMs = NowMs() - t0;
    ComputeStats(*img);
    return img;
}

// A header's sizes can ask for more memory than there is (or than a size_t holds: Image::Allocate): an error for
// that file, not the end of the viewer, of Explorer's thumbnail host or of a neighbour's read-ahead.
template <class F>
ImagePtr Guarded(std::string& err, F&& decode)
{
    try {
        return decode();
    } catch (const std::bad_alloc&) {
        err = "not enough memory for its pixels";
    } catch (const std::exception& ex) {
        err = ex.what();
    }
    return nullptr;
}
}  // namespace

ImagePtr DecodeMemory(const uint8_t* data, size_t size, const std::wstring& nameHint, std::string& err,
    const DecodeOptions& opt)
{
    return Guarded(err, [&] { return DecodeMemoryUnguarded(data, size, nameHint, err, opt); });
}

ImagePtr DecodePreview(const uint8_t* data, size_t size, const std::wstring& nameHint, uint32_t maxDim, std::string& err,
                       const DecodeOptions& opt)
{
    return Guarded(err, [&] { return DecodePreviewUnguarded(data, size, nameHint, maxDim, err, opt); });
}

namespace {
std::atomic<bool> g_mapToDecode{true};
}
void SetMapToDecode(bool on) { g_mapToDecode = on; }

bool MapsToDecode(const std::wstring& path, const std::atomic<uint64_t>* budget)
{
    if (!g_mapToDecode) return false;
    wchar_t full[MAX_PATH * 4], root[MAX_PATH * 4];
    if (!GetFullPathNameW(path.c_str(), DWORD(std::size(full)), full, nullptr) ||
        !GetVolumePathNameW(full, root, DWORD(std::size(root))) || GetDriveTypeW(root) != DRIVE_FIXED) return false;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    uint8_t head[4096];
    DWORD got = 0;
    const BOOL ok = ReadFile(h, head, sizeof(head), &got, nullptr);
    CloseHandle(h);
    if (!ok || got < 16) return false;
    const FileFormat f = DetectFormat(head, got, ExtensionOf(path));
    if (f == FileFormat::J2KBox || f == FileFormat::J2KStream) return TooLargeWhole(Jpeg2000WholeBytes(head, got), budget);
    return f == FileFormat::TIFF || f == FileFormat::COMIC;
}

bool FileBytes::Open(const std::wstring& path, std::string& err, Progress* progress, const std::atomic<uint64_t>* budget,
                     const std::atomic<bool>* cancel)
{
    Clear();
    if (MapsToDecode(path, budget)) {
        map_ = std::make_unique<MappedFile>(path);
        if (map_->data) return true;
        map_.reset();  // (no address space for it, say: read)
    }
    return ReadWholeFile(path, read_, err, progress, cancel);
}

ImagePtr DecodeFile(const std::wstring& path, std::string& err, const DecodeOptions& opt)
{
    const double t0 = NowMs();
    FileBytes file;
    if (!file.Open(path, err)) return nullptr;
    const double readMs = NowMs() - t0;
    DecodeOptions o = opt;
    if (IsComicName(path)) o.sourcePath = path;  // (its directory kept for the next page)
    ImagePtr img = DecodeMemory(file.data(), file.size(), FileNameOf(path), err, o);
    if (img) {
        img->readMs = readMs;
        img->fileBytes = file.size();
    }
    return img;
}

} // namespace deneb
