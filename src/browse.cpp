// Quick browsing (App's browse list), the files picked in it, Quick colour apply, and the jobs on many files at once:
// Copy to, Move to and Save to of a selection, deleting it.
#include "app.h"

#include "adjustgpu.h"
#include "appshared.h"
#include "codec/codec.h"
#include "codec/jxlencgpu.h"
#include "codec/nvj2k.h"
#include "dirlist.h"
#include "thumbnail.h"

#include <commctrl.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <winioctl.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cwchar>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace deneb {

namespace {

// [Browse] of deneb_keys.ini: the list's own keys (a keymap of their own, read before the window's).
enum : uint32_t { kBrowseOpen = 1, kBrowseBack, kBrowseSortNext, kBrowseSortPrev, kBrowsePageUp, kBrowsePageDown, kBrowseHome,
                  kBrowseEnd, kBrowseClear, kBrowsePick, kBrowsePickUpTo, kBrowsePickAll, kBrowsePickNone };

const wchar_t* const kSortNames[3] = {L"Name", L"Date", L"Size"};  // (A–Z, oldest first, largest first)

// The quick colour's curves in Deneb.ini, one a curve of AdjustSet.
static_assert(sizeof(QuickColorText::curves) / sizeof(QuickColorText::curves[0]) == kCurveCount);

float Smooth(float t)  // 0..1, gently at both ends
{
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

float EaseOut(float t)  // 0..1, quickly first
{
    t = std::clamp(t, 0.0f, 1.0f);
    return 1 - (1 - t) * (1 - t) * (1 - t);
}

std::wstring BytesText(uint64_t n)
{
    wchar_t buf[32];
    if (n >= (1ull << 30)) swprintf(buf, std::size(buf), L"%.2f GB", double(n) / (1ull << 30));
    else if (n >= (1ull << 20)) swprintf(buf, std::size(buf), L"%.1f MB", double(n) / (1ull << 20));
    else if (n >= 1024) swprintf(buf, std::size(buf), L"%.0f KB", double(n) / 1024);
    else swprintf(buf, std::size(buf), L"%llu bytes", static_cast<unsigned long long>(n));
    return buf;
}

std::wstring DateText(uint64_t written)  // FILETIME (UTC) in local time: "2026-12-13 14:05"
{
    if (!written) return {};
    FILETIME ft{DWORD(written), DWORD(written >> 32)};
    SYSTEMTIME utc{}, local{};
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return {};
    wchar_t buf[40];
    swprintf(buf, std::size(buf), L"%04u-%02u-%02u %02u:%02u", local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute);
    return buf;
}

}  // namespace

std::wstring ColourSummary(const AdjustSet& set)
{
    std::wstring s = set.base.IsIdentity() ? std::wstring() : AdjustText(set.base);
    const std::wstring curve = CurveText(set.curves);
    if (!curve.empty()) s += (s.empty() ? L"" : L" ") + curve;
    if (!set.rois.empty()) s += (s.empty() ? L"" : L" + ") + std::to_wstring(set.rois.size()) + L" ROI";
    return s;
}

// (The XMP's curve points are written to 4 digits, read back close to what they were.)
bool SameColour(const AdjustSet& a0, const AdjustSet& b0)
{
    const AdjustSet a = XmpAdjustForm(a0), b = XmpAdjustForm(b0);
    if (!(a.base == b.base) || !(a.rois == b.rois)) return false;
    for (uint32_t c = 0; c < kCurveCount; ++c) {
        const std::vector<CurvePoint>&pa = a.curves[c].points, &pb = b.curves[c].points;
        if (pa.size() != pb.size()) return false;
        for (size_t i = 0; i < pa.size(); ++i)
            if (std::fabs(pa[i].x - pb[i].x) > 1e-3f || std::fabs(pa[i].y - pb[i].y) > 1e-3f) return false;
    }
    return true;
}

std::wstring CurveIni(const Curve& c)
{
    std::wstring s;
    for (const CurvePoint& p : c.points) {
        wchar_t buf[48];
        swprintf(buf, std::size(buf), L"%s%.5g,%.5g", s.empty() ? L"" : L";", double(p.x), double(p.y));
        s += buf;
    }
    return s;
}

namespace {

bool IsJpegExt(const std::wstring& ext) { return ext == L"jpg" || ext == L"jpeg" || ext == L"jpe" || ext == L"jfif"; }

// The type Batch writes a file of extension ext as (0: none Deneb writes).
unsigned TypeOfExt(const std::wstring& ext)
{
    if (IsJpegExt(ext)) return kBatchJpeg;
    if (ext == L"png") return kBatchPng;
    if (ext == L"tif" || ext == L"tiff") return kBatchTiff;
    if (ext == L"jph") return kBatchJph;
    if (ext == L"webp") return kBatchWebp;
    if (ext == L"jxl") return kBatchJxl;
    if (ext == L"bmp") return kBatchBmp;
    return 0;
}

const wchar_t* ExtOfType(unsigned type)
{
    switch (type) {
    case kBatchTiff: return L"tif";
    case kBatchJph: return L"jph";
    case kBatchJpeg: return L"jpg";
    case kBatchWebp: return L"webp";
    case kBatchJxl: return L"jxl";
    case kBatchBmp: return L"bmp";
    default: return L"png";
    }
}

const wchar_t* TypeName(unsigned type)
{
    switch (type) {
    case kBatchTiff: return L"TIFF";
    case kBatchJph: return L"JPH";
    case kBatchJpeg: return L"JPEG";
    case kBatchWebp: return L"WebP";
    case kBatchJxl: return L"JPEG XL";
    case kBatchBmp: return L"BMP";
    default: return L"PNG";
    }
}

bool LosslessWebpImage(const Image& img) { return img.format == "WebP" && img.details.rfind("lossless", 0) == 0; }
bool LosslessJxlImage(const Image& img) { return img.format == "JPEG XL" && img.details.rfind("lossless", 0) == 0; }
// A file written over in its own type stays lossless when it was (WebP's, JPEG XL's).
bool LosslessOwn(unsigned type, const Image& img) { return type == kBatchWebp ? LosslessWebpImage(img) : type == kBatchJxl && LosslessJxlImage(img); }

enum class Outcome { Done, Skipped, Failed, Stopped };  // Stopped: by Esc, the file as it was

// img written as path in type (through a temporary file), with meta (ICC, EXIF), and xmp (null: none) inside it, or
// beside it for a .jph or a .bmp. lossless: WebP's and JPEG XL's. progress: cancelled while it is encoded, the encoder
// stops where it is and nothing is written. encoded: called with the file's size when all of it is in memory and only the
// disk is left: img may go then (a TIFF is written as it is encoded: not called).
bool WriteImage(const Image& img, const std::wstring& path, unsigned type, int quality, bool lossless, SourceMeta& meta, const Xmp* xmp,
                std::string& err, Progress& progress, const std::function<void(uint64_t)>& encoded)
{
    const auto put = [&](const Buffer& data) {
        if (progress.Cancelled()) { err = "cancelled"; return false; }
        encoded(data.size());
        return WriteFileSafely(path, err, [&](const std::wstring& tmp) { return WriteWholeFile(tmp, data.data(), data.size(), err); });
    };
    std::unique_ptr<Xmp> stamped;
    if (xmp) {
        stamped = std::make_unique<Xmp>(*xmp);
        stamped->Touch();
    }
    if (stamped && (type == kBatchTiff || type == kBatchJxl)) meta.xmp = stamped->Serialize(kXmpPadding);  // a TIFF's tag 700, a JPEG XL's box
    if (type == kBatchTiff)
        return WriteFileSafely(path, err, [&](const std::wstring& tmp) {
            if (!EncodeTiff(img, tmp, err, &meta, &progress)) return false;
            if (progress.Cancelled()) err = "cancelled";
            return !progress.Cancelled();
        });
    Buffer data;
    if (type == kBatchJph) {
        std::string via;
        if (!EncodeHostJph(img, data, err, via, &progress)) return false;
        AddJphExif(data, meta, img.width, img.height);
        if (!put(data)) return false;
        // The XMP beside it (name.jph.xmp); one there before goes when there is none now.
        if (stamped || HasXmpSidecar(path)) {
            std::string e;
            WriteXmp(path, stamped ? *stamped : Xmp(), e, XmpWrite::Replace);
        }
        return true;
    }
    bool ok = false;
    if (type == kBatchJpeg) ok = EncodeJpeg(img, quality, data, err, &meta, &progress);
    else if (type == kBatchWebp) ok = EncodeWebp(img, quality, lossless, data, err, &meta, &progress);
    else if (type == kBatchJxl) ok = EncodeJxl(img, quality, lossless, data, err, &meta, &progress);  // (its XMP is in, from meta)
    else if (type == kBatchBmp) ok = EncodeBmp(img, data, err);
    else ok = EncodePng(img, data, err, &meta, &progress);
    // (JPEG XL has its XMP as a box, from meta; a BMP's goes beside it, below)
    if (!ok || (stamped && type != kBatchJxl && type != kBatchBmp && !EmbedXmp(data, stamped.get(), err))) return false;
    if (!put(data)) return false;
    if (type == kBatchBmp && stamped) {  // what a BMP cannot hold, beside it (name.bmp.xmp), as a .jph's
        std::string e;
        WriteXmp(path, *stamped, e, XmpWrite::Replace);
    }
    return true;
}

ImagePtr DecodeForBatch(const std::wstring& path, bool gpuRaw, bool lens, bool cameraColor, std::string& err, const std::atomic<bool>& stop)
{
    DecodeOptions opt;
    opt.cancel = &stop;
    opt.lensCorrection = lens;  // as the viewer shows them
    opt.cameraColor = cameraColor;
    opt.j2kPath = opt.jpegPath = CpuGpu::ForceCpu;  // the GPU decoders are the viewer's
    // An X-Trans RAW developed where the viewer develops it (the GPU unless the GPU codec is off): what Save writes.
    if (!gpuRaw) opt.rawPath = CpuGpu::ForceCpu;
    // (its statistics too: what depth 16-bit samples that end at 4095 are of, which the colour edit and an 8-bit type go by)
    opt.sourcePath = path;  // (a map's sidecars; and a TIFF too large opens in tiles, refused below, not as an overview)
    ImagePtr img = DecodeFile(path, err, opt);
    if (img && img->tiles) {  // (what is in memory of it is the picture made smaller)
        err = "too large for the memory to write whole: open it and save a part";
        return nullptr;
    }
    if (img && stop) { err = "cancelled"; return nullptr; }
    // A camera RAW's mosaic developed here, once: for the file written of it (as each encoder would) and for its picture.
    if (img && img->IsRawBayer() && !(img = DevelopRawImage(*img))) err = "could not be developed";
    return img;
}

// img as the window shows it while a job works on it, before the job is done with it: made small as a thumbnail is
// (sRGB, 8-bit), its long side at most side. A preview of img, for App::ShowEntry. Null: none could be made.
ImagePtr PictureOf(Image& img, uint32_t side)
{
    const bool stats = img.statsValid;
    std::vector<uint32_t> px;
    uint32_t w = 0, h = 0;
    bool alpha = false;
    ImagePtr p;
    try {
        if (img.type == PixelType::F32 && !stats) ComputeStats(img);  // (what its values reach)
        MakeThumbnailBGRA(img, side, px, w, h, alpha);
        if (w && h && px.size() == size_t(w) * h) {
            p = std::make_shared<Image>();
            p->Allocate(w, h, alpha ? 4 : 3, PixelType::U8, 8);
            for (uint32_t y = 0; y < h; ++y) {
                const uint32_t* s = px.data() + size_t(y) * w;
                uint8_t* d = p->Row(y);
                for (uint32_t x = 0; x < w; ++x, d += 4) {
                    const uint32_t a = alpha ? s[x] >> 24 : 255;  // (premultiplied BGRA)
                    const auto c = [&](uint32_t v) { return uint8_t(a == 255 || !a ? v : std::min(255u, (v * 255 + a / 2) / a)); };
                    d[0] = c(s[x] >> 16 & 0xFF);
                    d[1] = c(s[x] >> 8 & 0xFF);
                    d[2] = c(s[x] & 0xFF);
                    d[3] = uint8_t(a);
                }
            }
            p->isPreview = true;
            p->scale = double(img.width) / w;
            p->fullWidth = img.width;
            p->fullHeight = img.height;
            p->format = img.format;
            ComputeStats(*p);
        }
    } catch (const std::exception&) {
        p = nullptr;  // (no memory for it: the job goes on without)
    }
    img.statsValid = stats;  // (what is written of img is as without its picture)
    return p;
}

// The memory a file takes on its way through a Save to, decoded as img and written as type: the image (as made another
// size too), its file, and what the encoder works in (bytes a pixel of an RGB image, a little more than measured).
uint64_t MemoryToWrite(const Image& img, uint64_t file, const Image& sized, unsigned type, bool lossless)
{
    const uint64_t px = uint64_t(sized.width) * sized.height, deep = BytesPerSample(sized.type);
    const uint64_t pixels = file + img.TotalBytes() + (&sized != &img ? sized.TotalBytes() : 0);
    // (JPEG XL is written 2048 x 2048 at a time, straight from the pixels: 45 MP took a quarter of a gigabyte.)
    if (type == kBatchJxl) return pixels + std::min<uint64_t>(px, 2048 * 2048) * 64 + px * sized.channels * deep / (lossless ? 1 : 3);
    if (type == kBatchJpeg) return pixels + px * 2;  // (strip by strip, too: the file, twice, and its strips' own)
    const uint64_t work = type == kBatchWebp ? (lossless ? 32 : 6) : 6 * deep;
    return pixels + px * work * (sized.channels >= 3 ? 3 : 1) / 3;
}

uint64_t SizeOfFile(const std::wstring& path)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) ? uint64_t(a.nFileSizeHigh) << 32 | a.nFileSizeLow : 0;
}

// Whether path is on a drive whose head has to move (a hard disk): files read from it at once are read slower than one
// after another. False where that is not known (a network drive).
bool OnHardDisk(const std::wstring& path)
{
    wchar_t volume[MAX_PATH] = {}, name[MAX_PATH] = {};
    if (!GetVolumePathNameW(path.c_str(), volume, MAX_PATH) || !GetVolumeNameForVolumeMountPointW(volume, name, MAX_PATH)) return false;
    std::wstring device = name;
    while (!device.empty() && device.back() == L'\\') device.pop_back();
    const HANDLE h = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    STORAGE_PROPERTY_QUERY query{StorageDeviceSeekPenaltyProperty, PropertyStandardQuery, {}};
    DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
    DWORD got = 0;
    const bool known = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &seek, sizeof(seek), &got, nullptr) &&
                       got >= sizeof(seek);
    CloseHandle(h);
    return known && seek.IncursSeekPenalty;
}

// The files of a Save to, several on their way at once (Settings > Files saved at once): no encoder keeps every core busy
// all the time, so files side by side make the job quicker. They are taken in their order, fewer of them where memory does
// not hold as many. A file that is encoded gives its memory and its place to the next while it is written. The first is
// alone: what a file takes is known after it. The one begun first has most of the threads, so that they are done one after
// another, not all at the same time.
class FileLanes {
public:
    struct Turn {
        size_t file = 0;
        uint64_t bytes = 0, held = 0;  // the file's size; the memory counted for it
        bool alone = true;             // no other is on its way beside it
        bool taken = false;            // Take gave it (a file tried again has its turn without)
        bool writing = false;          // encoded: only the disk is left
        std::atomic<unsigned> threads{0};  // its share of them now
    };

    // atOnce: how many are on their way together, not counting those being written. memory: the most they may take in all.
    FileLanes(const std::vector<std::wstring>& files, size_t atOnce, uint64_t memory, const std::atomic<bool>& cancel)
        : files_(files), lanes_(std::clamp<size_t>(atOnce, 1, std::max<size_t>(files.size(), 1))), memory_(memory), cancel_(cancel),
          named_(files.size(), 0), name_(files.size()), before_(files.size(), kNone)
    {
        // Two files of one name but for their type (a.bmp, a.png) want the same name when they are written as one type:
        // the first in the list has it, as when they were written one after another.
        std::unordered_map<std::wstring, size_t> last;
        for (size_t i = 0; i < files.size(); ++i) {
            const auto [it, fresh] = last.try_emplace(ToLower(StemOf(files[i])), i);
            if (!fresh) before_[i] = std::exchange(it->second, i);
        }
        all_ = MaxThreads();
        hardDisk_ = !files.empty() && OnHardDisk(files.front());
    }
    size_t Lanes() const { return std::min(lanes_ + 2, files_.size()); }  // the job's threads: two may be writing

    // The next file for the calling thread, once there is room for it: false when there is none (or the job is cancelled).
    // The thread's share of the threads is set for it (SetThreadLimitAt).
    bool Take(Turn& t)
    {
        std::lock_guard inOrder(order_);  // (the one waiting for room is the next one: none overtakes it)
        if (next_ >= files_.size()) return false;
        t.taken = t.writing = false;
        t.bytes = SizeOfFile(files_[next_]);
        const std::wstring ext = ExtensionOf(files_[next_]);
        std::unique_lock lk(m_);
        bool known = false;
        for (;;) {
            if (cancel_) return false;
            // Of a type not met yet, a few at once until one of them is decoded.
            const auto seen = seen_.find(ext);
            known = !seen_.empty();
            t.held = !known ? memory_ : seen == seen_.end() ? std::max(memory_ / 4, t.bytes) : uint64_t(double(t.bytes) * seen->second.memory / seen->second.files);
            if ((!running_ && inUse_ < memory_) || (known && running_ < lanes_ && inUse_ + t.held <= memory_)) break;
            changed_.wait_for(lk, std::chrono::milliseconds(50));  // (a cancel does not wake it)
        }
        t.file = next_++;
        t.taken = true;
        side_ = known ? std::clamp<uint64_t>(memory_ / std::max<uint64_t>(t.held, 1), 1, lanes_) : 1;
        inUse_ += t.held;
        ++running_;
        on_.push_back(&t);
        t.alone = Share() <= 1;
        SetThreadLimitAt(&t.threads);
        return true;
    }
    // What the file takes, once it is decoded: the next ones of its type are counted by it.
    void Takes(Turn& t, uint64_t bytes)
    {
        std::lock_guard lk(m_);
        inUse_ = inUse_ - t.held + bytes;
        t.held = bytes;
        if (t.bytes) {
            Seen& s = seen_[ExtensionOf(files_[t.file])];
            s.memory += double(bytes);
            s.files += double(t.bytes);
        }
        changed_.notify_all();
    }
    // It is encoded, its pixels gone: what is held of it is the file, bytes large, on its way to the disk.
    void Encoded(Turn& t, uint64_t bytes)
    {
        std::lock_guard lk(m_);
        if (!t.taken || t.writing) return;
        t.writing = true;
        inUse_ = inUse_ - t.held + bytes;
        t.held = bytes;
        --running_;
        std::erase(on_, &t);
        Share();
        changed_.notify_all();
    }
    void Over(Turn& t)
    {
        SetThreadLimitAt(nullptr);
        std::lock_guard lk(m_);
        inUse_ -= t.held;
        t.held = 0;
        if (!t.writing) --running_;
        std::erase(on_, &t);
        Share();
        named_[t.file] = 1;  // (it wants no name any more, if it had none)
        changed_.notify_all();
    }
    // A free name in folder for a file, no other's of the job either (its file may not be there yet). Empty: none is
    // free, or the job is cancelled.
    std::wstring Claim(const Turn& t, const std::wstring& folder, const std::wstring& name)
    {
        std::unique_lock lk(m_);
        while (before_[t.file] != kNone && !named_[before_[t.file]]) {
            if (cancel_) return {};
            changed_.wait_for(lk, std::chrono::milliseconds(50));
        }
        claimed_.erase(name_[t.file]);  // (one it had when it failed: it is tried again)
        const std::wstring path = FreeFileName(folder, name, [&](const std::wstring& p) { return claimed_.count(ToLower(p)) != 0; });
        name_[t.file] = ToLower(path);
        if (!path.empty()) claimed_.insert(name_[t.file]);
        named_[t.file] = 1;
        changed_.notify_all();
        return path;
    }
    // On a hard disk, the file read into Windows' cache, one at a time and from its start to its end: what decodes it finds
    // it there. Nothing on other drives, and for a file that is no small part of the memory (it is read as it is decoded).
    void ReadIn(const Turn& t)
    {
        if (!hardDisk_ || t.alone || !t.bytes || t.bytes > FreeMemory() / 8) return;
        std::lock_guard one(disk_);
        const HANDLE h = CreateFileW(files_[t.file].c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                     OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        Buffer piece(size_t(4) << 20);
        DWORD got = 0;
        while (!cancel_ && ReadFile(h, piece.data(), DWORD(piece.size()), &got, nullptr) && got) {}
        CloseHandle(h);
    }

private:
    // The threads shared among the files side by side, those on their way and those to come; how many files that is.
    uint64_t Share()
    {
        const uint64_t side = std::max<uint64_t>(std::clamp<uint64_t>(files_.size() - next_ + running_, 1, side_), on_.size());
        for (uint64_t i = 0; i < on_.size(); ++i) {
            // All to the one begun first, half to the others: the pool's threads come to them as it leaves some idle. The
            // job's first ones get few until the one before them is done: begun together they would end together, and so
            // all those after them, four files at a time and then none for a while.
            on_[i]->threads = !i ? all_ : std::max(on_[i]->file < side ? all_ / unsigned(8 * i) : all_ / 2, 2u);
        }
        return side;
    }
    static constexpr size_t kNone = ~size_t(0);
    const std::vector<std::wstring>& files_;
    const size_t lanes_;
    const uint64_t memory_;
    const std::atomic<bool>& cancel_;
    bool hardDisk_ = false;
    std::mutex order_, m_, disk_;
    std::condition_variable changed_;
    size_t next_ = 0, running_ = 0;
    uint64_t inUse_ = 0, side_ = 1;  // side_: as many files side by side as there is room for
    unsigned all_ = 1;
    std::vector<Turn*> on_;  // those on their way and not yet encoded, in the order they were begun
    struct Seen {
        double memory = 0, files = 0;  // what those decoded take, and the size of their files
    };
    std::unordered_map<std::wstring, Seen> seen_;  // by type: a small file of a large flat image says nothing of the others
    std::vector<uint8_t> named_;                 // has its name, or wants none
    std::vector<std::wstring> name_;             // the name it has, in lower case
    std::vector<size_t> before_;                 // the file before it with the same stem
    std::unordered_set<std::wstring> claimed_;   // the job's names, in lower case
};

}  // namespace

bool MoveToRecycleBin(const std::wstring& path)
{
    std::wstring from = path;
    from.push_back(L'\0');
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_WANTNUKEWARNING;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
}

// ---------------------------------------------------------------------------------------------- the browse list
std::vector<KeyCommand> App::BrowseKeyCommands()
{
    return {
        {kBrowseOpen, L"Browse", L"Open the highlighted image", L"Enter"},
        {kBrowseBack, L"Browse", L"Back to the image the list opened on", L"Esc"},
        {kBrowseSortNext, L"Browse", L"Next sort order", L"Right"},
        {kBrowseSortPrev, L"Browse", L"Previous sort order", L"Left"},
        {kBrowsePageUp, L"Browse", L"Page up", L"PageUp"},
        {kBrowsePageDown, L"Browse", L"Page down", L"PageDown"},
        {kBrowseHome, L"Browse", L"First image", L"Home"},
        {kBrowseEnd, L"Browse", L"Last image", L"End"},
        {kBrowseClear, L"Browse", L"Clear colour edit (XMP)", L"R"},
        {kBrowsePick, L"Browse", L"Select", L"Space"},
        {kBrowsePickUpTo, L"Browse", L"Select up to here", L"+Space"},
        {kBrowsePickAll, L"Browse", L"Select all images", L"^A"},
        {kBrowsePickNone, L"Browse", L"Clear the selection", L"^D"},
    };
}

void App::LoadBrowseKeys() { browseKeys_.Load(BrowseKeyCommands()); }

// The browse list's part of the quick help (App::DrawHelp): what brings it up is the window's keys, the rest its own.
Hud::HelpGroup App::BrowseHelp()
{
    const auto keys = [&](std::initializer_list<uint32_t> ids) { return HelpKeys(browseKeys_, ids); };
    Hud::HelpGroup g{L"The browse list"};
    g.column = 1;
    HelpAdd(g, BrowseListKeys(), L"Bring it up and go through it; held, faster and faster");
    g.rows.push_back({{L"Wheel", L"Drag"}, L"Move through it, over the thumbnails"});
    g.rows.push_back({{L"Click"}, L"Show that image"});
    HelpAdd(g, keys({kBrowsePageUp, kBrowsePageDown}), L"A page back, a page on");
    HelpAdd(g, keys({kBrowseSortPrev, kBrowseSortNext}), L"Sort by name, date or size");
    HelpAdd(g, keys({kBrowsePick, kBrowsePickAll}), L"Select images, or all: move, copy or save them together");
    HelpAdd(g, keys({kBrowsePickNone}), L"Clear the selection (a selection stays while the list is closed; this key clears it there too)");
    HelpAdd(g, keys({kBrowseOpen}), L"Open the highlighted one (or double-click it)");
    HelpAdd(g, keys({kBrowseBack}), L"Back to the image you came from");
    g.rows.push_back({{}, L"The file's keys act on those selected while the list is up (Save to with it closed too), else on the highlighted one; stars and labels on that one."});
    return g;
}

bool App::BrowseKey(WPARAM vk)
{
    const uint32_t id = browseKeys_.Find(uint32_t(vk), KeyMods());
    if (!id) return false;
    const auto page = [&] {  // as many files as the view shows above (or below) the middle
        const BrowseLayout l = LayOutBrowse();
        return std::max(1, int(l.half / std::max(1.0f, l.cell + l.gap)));
    };
    // A key of the selection is not one to keep the list up (OnKey lets go of the auto-open before this): picked or not,
    // the list goes as without a selection. The count starts again here: 500 ms from the key's release (BrowseKeyUp), or
    // from the image coming up.
    const auto pickKey = [&] {
        browse_.autoConfirm = true;
        browse_.keyDown = keyNow_;
    };
    switch (id) {
    case kBrowseOpen:
        if (!keyRepeat_) BrowseClose(true);
        return true;
    case kBrowseBack:
        if (keyRepeat_) return true;
        // The help, a panel, a selection: Esc closes those first (Cancel), the list after. The images picked are the
        // folder's, as its list is: they stay (Clear the selection lets go of them).
        if (helpPage_ || tool_ != Tool::None || measure_ != Tool::None || hasRoi_ || tagDrag_ >= 0) return false;
        BrowseClose(false);
        return true;
    case kBrowseSortNext:
    case kBrowseSortPrev:
        if (!keyRepeat_) BrowseSort(id == kBrowseSortNext ? 1 : -1);
        return true;
    case kBrowsePageUp: BrowseStep(-1, keyRepeat_, page()); return true;
    case kBrowsePageDown: BrowseStep(+1, keyRepeat_, page()); return true;
    case kBrowseHome: BrowseGo(0, false); return true;
    case kBrowseEnd: BrowseGo(int(files_.size()) - 1, false); return true;
    case kBrowseClear:
        if (!keyRepeat_) ClearXmpColor();
        return true;
    case kBrowsePick:
        if (!keyRepeat_) {
            PickToggle(index_);
            pickKey();
        }
        return true;
    case kBrowsePickUpTo:
        if (!keyRepeat_) {
            PickUpTo(index_);
            pickKey();
        }
        return true;
    case kBrowsePickAll:
        if (!keyRepeat_) {
            PickAll();
            pickKey();
        }
        return true;
    case kBrowsePickNone:
        if (!keyRepeat_) {
            PickNone();
            pickKey();
        }
        return true;
    }
    return false;
}

// The list closed and images still picked (the selection stays while it is closed): the list's own key for clearing the
// selection lets go of them here too, unless one of the window's commands has that key.
bool App::BrowseClosedKey(WPARAM vk)
{
    if (browse_.on || picked_.empty()) return false;
    if (browseKeys_.Find(uint32_t(vk), KeyMods()) != kBrowsePickNone) return false;
    if (keymap_.Find(uint32_t(vk), KeyMods())) return false;
    PickNone();
    Toast(L"Selection cleared", 1200);
    return true;
}

// ---------------------------------------------------------------------------------------------- files picked in it
std::vector<std::wstring> App::PickedFiles() const
{
    std::vector<std::wstring> files;
    if (picked_.empty()) return files;
    for (const std::wstring& f : files_)
        if (picked_.count(ToLower(f))) files.push_back(f);
    return files;
}

void App::PickToggle(int i)
{
    if (i < 0 || size_t(i) >= files_.size()) return;
    const std::wstring key = ToLower(files_[size_t(i)]);
    if (!picked_.erase(key)) picked_.insert(key);
    pickAll_ = false;
    pickFrom_ = files_[size_t(i)];
    InvalidateOverlay();
}

// All from the one last picked alone (none yet: the image the list opened on) up to i.
void App::PickUpTo(int i)
{
    if (i < 0 || size_t(i) >= files_.size()) return;
    int from = FindPath(files_, pickFrom_.empty() ? browse_.origin : pickFrom_);
    if (from < 0) from = i;
    for (int k = std::min(from, i); k <= std::max(from, i); ++k) picked_.insert(ToLower(files_[size_t(k)]));
    InvalidateOverlay();
}

void App::PickAll()
{
    if (picked_.size() == files_.size()) {
        PickNone();
        return;
    }
    PickAllListed();
}

void App::PickAllListed()
{
    for (const std::wstring& f : files_) picked_.insert(ToLower(f));
    pickAll_ = listSeq_ != scanSeq_;  // (just opened: the folder's list is still to come)
    InvalidateOverlay();
}

void App::PickNone()
{
    picked_.clear();
    pickFrom_.clear();
    pickAll_ = false;
    InvalidateOverlay();
}

void App::PrunePicked()
{
    if (picked_.empty()) return;
    std::unordered_set<std::wstring> still;
    for (const std::wstring& f : files_)
        if (std::wstring key = ToLower(f); picked_.count(key)) still.insert(std::move(key));
    picked_ = std::move(still);
}

void App::BrowseOpen()
{
    PageRowHide();  // the one list at a time
    if (browse_.on || files_.empty() || currentPath_.empty()) return;
    browse_.on = true;
    browse_.origin = currentPath_;
    browse_.hotRow = -1;
    browse_.held = browse_.autoConfirm = false;
    browse_.keyDown = 0;
    browse_.snapValid = false;
    // (in the order it was last put in, kept in Deneb.ini: the folder's list already is)
    browse_.pos = browse_.view = index_;  // (it comes in where it is: no glide)
    browse_.vel = 0;
    browse_.fling = false;
    browse_.frameAt = NowMs();
    browse_.bumpAt = browse_.sortAt = -1e9;
    browse_.tagLift = 0;
    if (!thumbsStarted_ && shot_.out.empty()) {
        thumbs_.Start(hwnd_, kMsgThumbs);
        thumbsStarted_ = true;
    }
    if (BrowseImageUp()) BrowseShown(shown_);
    SyncThumbs();
    Invalidate();
}

void App::BrowseClose(bool open)
{
    if (!browse_.on) return;
    BrowseCommit();
    browse_.on = false;
    browse_.fling = false;
    if (slider_.filesHeld) slider_.spent = SliderKind::Files;  // (closed by hand with the pointer there: OnSliderTimer let go of it before)
    slider_.filesHeld = false;
    if (slider_.kind == SliderKind::Files) EndSliderDrag();  // (only lets the mouse go: the list is down)
    // (The images picked stay: the folder's, as its list is. Another folder opened lets go of them, OpenPath.)
    browse_.held = browse_.autoConfirm = false;
    browse_.keyDown = 0;
    browse_.snapValid = false;
    browse_.hotRow = -1;
    KillTimer(hwnd_, kTimerBrowseLoad);
    KillTimer(hwnd_, kTimerBrowseConfirm);
    if (!open && !browse_.origin.empty() && _wcsicmp(browse_.origin.c_str(), currentPath_.c_str()) != 0) {
        const int i = FindPath(files_, browse_.origin);
        if (i >= 0) Navigate(i);  // back where the list opened (still cached, as a rule)
        else RequestAround();
    } else {
        RequestAround();
    }
    SyncThumbs();
    Invalidate();
}

void App::BrowseStep(int dir, bool repeat, int rows, bool paced)
{
    if (files_.empty() || currentPath_.empty()) return;
    if (!browse_.on) BrowseOpen();
    if (!browse_.on) return;
    const int n = int(files_.size());
    int step = std::max(1, rows);
    if (!repeat) {
        browse_.pressedAt = NowMs();
    } else if (!paced) {
        // Held: faster and faster (doubling every second and a half past 8, up to 64 a step: a folder of 100 000 files
        // gone through in under a minute), never more than a twentieth of the folder a step.
        const double t = NowMs() - browse_.pressedAt;
        const int speed = t < 700 ? 1 : t < 1600 ? 2 : t < 3000 ? 4 : t < 4500 ? 8 : t < 6000 ? 16 : t < 7500 ? 32 : 64;
        step *= std::min(speed, std::max(1, n / 20));
    }
    int target = index_ + dir * step;
    if (rows <= 1 && index_ == (dir > 0 ? n - 1 : 0)) target = StepTarget(dir, repeat);  // round the end
    target = std::clamp(target, 0, n - 1);
    if (target == index_) {  // an end: the list bumps against it
        const double now = NowMs();
        if (now - browse_.bumpAt > 280) {
            browse_.bumpAt = now;
            browse_.bumpDir = dir;
            InvalidateOverlay();
        }
        if (!repeat) BrowseGo(index_, false);  // it stops there all the same: opened as anywhere else
        return;
    }
    BrowseGo(target, repeat);
}

void App::BrowseGo(int target, bool held)
{
    if (files_.empty()) return;
    if (!browse_.on) BrowseOpen();
    if (!browse_.on) return;
    target = std::clamp(target, 0, int(files_.size()) - 1);
    const bool run = browse_.held;
    browse_.held = held;
    // Wherever it stops, its image is opened as with Enter once it has been up 500 ms: from a key, counted from
    // when the key is let go (BrowseKeyUp); from the mouse, at once.
    browse_.autoConfirm = true;
    browse_.keyDown = keyNow_;
    KillTimer(hwnd_, kTimerBrowseConfirm);
    if (target != index_ || !shown_) {
        BrowseCommit();  // the file left: its colour edit into its XMP
        if (held) {
            // What is cached shows on the way; nothing is decoded until the key pauses or is let go.
            Navigate(target, false);
            SetTimer(hwnd_, kTimerBrowseLoad, 150, nullptr);
        } else {
            KillTimer(hwnd_, kTimerBrowseLoad);
            Navigate(target);
        }
    } else {
        if (run && !held) {  // the strip let go on the image it showed while it was held: decoded now, not when the timer comes
            KillTimer(hwnd_, kTimerBrowseLoad);
            RequestAround();
        }
        Invalidate();
    }
    if (!browse_.keyDown && BrowseImageUp()) SetTimer(hwnd_, kTimerBrowseConfirm, 500, nullptr);
}

bool App::BrowseImageUp() const { return shown_ && !shownIsPreview_ && shown_->path == CurrentSource(); }

void App::BrowseKeyUp(WPARAM vk)
{
    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) return;
    if (browse_.held) {  // a held run ended: its image decoded now
        browse_.held = false;
        KillTimer(hwnd_, kTimerBrowseLoad);
        RequestAround();
    }
    if (!browse_.on || vk != browse_.keyDown) return;
    // The key that moved the highlight let go: its image is opened once it has been up for 500 ms (from now when
    // it is up already, else from when it comes up: BrowseShown).
    browse_.keyDown = 0;
    if (browse_.autoConfirm && BrowseImageUp()) SetTimer(hwnd_, kTimerBrowseConfirm, 500, nullptr);
}

void App::OnBrowseTimer(UINT_PTR id)
{
    KillTimer(hwnd_, id);
    if (id == kTimerBrowseLoad) {
        RequestAround();
        return;
    }
    if (batch_) return;  // the list stays up with a job (picked or not: as without a selection, it goes 500 ms after the image)
    // (Not up after all: BrowseShown starts it again when it is.) Not while the pointer holds the list: it goes when
    // the pointer leaves it (OnSliderTimer).
    const bool mouse = slider_.filesHeld || browse_.fling || (slider_.drag != SliderDrag::None && slider_.kind == SliderKind::Files);
    if (browse_.on && browse_.autoConfirm && !browse_.keyDown && BrowseImageUp() && !mouse) BrowseClose(true);
}

void App::BrowseShown(const EntryPtr& e)
{
    if (!browse_.on || !e || e->path != CurrentSource()) return;
    if (!browse_.snapValid || _wcsicmp(browse_.snapPath.c_str(), e->path.c_str()) != 0) {
        if (browse_.snapValid) BrowseCommit();  // (a file the highlight left another way: deleted, moved)
        const FileAdjust* fa = AdjustOf(e->path);
        browse_.snapPath = e->path;
        browse_.snap = fa ? fa->set : AdjustSet{};
        browse_.snapValid = true;
        uint32_t page = 0;
        SourceFile(e->path, &page);
        const ImagePtr img = loader_.ImageOf(e);
        browse_.snapXmp = img && page == 0 && img->pageCount <= 1 && !img->animated;
    }
    if (browse_.autoConfirm && !browse_.keyDown) SetTimer(hwnd_, kTimerBrowseConfirm, 500, nullptr);
}

void App::BrowseCommit()
{
    if (!browse_.snapValid) return;
    const std::wstring source = browse_.snapPath;
    const FileAdjust* fa = AdjustOf(source);
    const AdjustSet now = fa ? fa->set : AdjustSet{};
    if (now == browse_.snap) return;
    browse_.snap = now;  // dealt with
    const std::wstring file = SourceFile(source), name = FileNameOf(file);
    if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) return;  // gone (deleted, moved away)
    const AdjustSet form = XmpAdjustForm(now);
    if (!browse_.snapXmp || !form.rois.empty()) {
        Toast(L"Not kept in the XMP of " + name + (form.rois.empty() ? L": a page or frame of it" : L": adjusted regions") +
              L"  ·  Ctrl+S puts it into the pixels", 2800);
        return;
    }
    if (!XmpWritable(file)) return;
    FileXmp& fx = XmpFor(file);
    if (SameColour(fx.kept, form)) return;
    fx.Keep(form);
    StoreXmp(file);
    Toast(form.Empty() ? L"Colour edit taken out of the XMP of " + name
                       : L"Colour edit kept in the XMP of " + name + L"  ·  " + ColourSummary(form), 1600);
}

bool App::BrowseEditable()
{
    if (!browse_.on || !image_ || currentPath_.empty()) return true;
    if (!Decoding() && _wcsicmp(SourceFile(ShownPath()).c_str(), currentPath_.c_str()) == 0) return true;
    Toast(L"Not yet: " + FileNameOf(currentPath_) + L" is still being read", 1200);
    return false;
}

void App::BrowseSort(int dir)
{
    if (!browse_.on || files_.size() < 2) return;
    SortFiles((browse_.sort + 3 + dir) % 3);
    settings_.browseSort = uint32_t(browse_.sort);  // remembered: the next list, folder and window come in it
    Remember(L"browse-sort");
    browse_.pos = browse_.view = index_;  // the new order comes in (the tag flashes), no glide through it
    browse_.vel = 0;
    browse_.sortAt = NowMs();
    RequestAround();
    SyncThumbs();
    Invalidate();
}

void App::SortFiles(int mode)
{
    browse_.sort = std::clamp(mode, 0, 2);
    if (files_.size() < 2) return;
    struct Key {
        std::wstring path, name;
        uint64_t written = 0, bytes = 0;
    };
    std::vector<Key> keys(files_.size());
    for (size_t i = 0; i < files_.size(); ++i) {
        keys[i].path = files_[i];
        keys[i].name = FileNameOf(files_[i]);
    }
    if (browse_.sort != 0) {
        // One pass over the folder for every file's date and size.
        std::unordered_map<std::wstring, std::pair<uint64_t, uint64_t>> stat;
        const std::wstring dir = DirectoryOf(files_.front());
        WIN32_FIND_DATAW fd{};
        const HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                          FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                stat[ToLower(fd.cFileName)] = {(uint64_t(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime,
                                               (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow};
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        for (Key& k : keys) {
            const auto it = stat.find(ToLower(k.name));
            if (it != stat.end()) {
                k.written = it->second.first;
                k.bytes = it->second.second;
            } else if (WIN32_FILE_ATTRIBUTE_DATA a{}; GetFileAttributesExW(k.path.c_str(), GetFileExInfoStandard, &a)) {
                k.written = (uint64_t(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
                k.bytes = (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
            }
        }
    }
    const int mode2 = browse_.sort;
    std::stable_sort(keys.begin(), keys.end(), [mode2](const Key& a, const Key& b) {
        if (mode2 == 1 && a.written != b.written) return a.written < b.written;
        if (mode2 == 2 && a.bytes != b.bytes) return a.bytes > b.bytes;
        return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0;
    });
    for (size_t i = 0; i < keys.size(); ++i) files_[i] = std::move(keys[i].path);
    ++filesGen_;
    if (!currentPath_.empty()) index_ = std::max(0, FindPath(files_, currentPath_));
    UpdateTitle();  // its place in the folder: [n/N]
}

void App::SyncThumbs()
{
    if (!thumbsStarted_) return;
    const uint32_t px = uint32_t(std::lround(128 * DpiScale()));  // the middle one's square
    // Each change to the folder's list counts (filesGen_): no path compared a frame (a folder of 100 000 files took
    // a millisecond of each one while the list was up). The cheap checks stay as a safety net.
    bool changed = px != thumbPx_ || filesGen_ != thumbGen_ || files_.size() != thumbList_.size();
    if (!changed && index_ >= 0 && size_t(index_) < files_.size()) changed = files_[size_t(index_)] != thumbList_[size_t(index_)];
    if (changed) {
        thumbList_ = files_;
        thumbPx_ = px;
        thumbGen_ = filesGen_;
        thumbs_.SetList(files_, px);
    }
    if (browse_.on) {
        const BrowseLayout l = LayOutBrowse();
        thumbs_.SetFocus(std::max(index_, 0), l.first, l.last);
    } else {
        thumbs_.SetFocus(std::max(index_, 0), -1, -1);
    }
}

void App::OnThumbs()
{
    thumbs_.Ack();
    if (browse_.on || browse_.appear > 0) InvalidateOverlay();
}

bool App::XmpWritable(const std::wstring& file)
{
    if (save_ && (!_wcsicmp(save_->path.c_str(), file.c_str()) || !_wcsicmp(save_->from.c_str(), file.c_str()))) {
        Toast(L"Not changed: the file is being written. Try again when it is done", 2000);
        return false;
    }
    // A job that takes its files from the folder has them; one that only reads them (a copy, a save to another folder)
    // does not.
    const bool holds = batch_ && (batch_->kind == BatchKind::Move || batch_->kind == BatchKind::Delete);
    if (holds && std::any_of(batch_->files.begin(), batch_->files.end(), [&](const std::wstring& f) { return !_wcsicmp(f.c_str(), file.c_str()); })) {
        Toast(L"Not changed: a job is working on the folder's files. Try again when it is done", 2200);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------- quick colour
const AdjustSet& App::QuickColor()
{
    if (!quickColorRead_) {
        quickColorRead_ = true;
        if (shot_.out.empty()) {  // (shots never read Deneb.ini)
            const QuickColorText q = LoadQuickColor();
            AdjustSet set;
            if (!q.adjust.empty() && !ParseAdjust(q.adjust, set.base)) set.base = Adjust{};
            for (uint32_t c = 0; c < kCurveCount; ++c) {
                Curve curve;
                if (!q.curves[c].empty() && ParseCurve(q.curves[c], curve) && !curve.IsIdentity()) set.curves[c] = curve;
            }
            quickColor_ = set;
        }
    }
    return quickColor_;
}

void App::RememberQuickColor(const AdjustSet& set)
{
    const AdjustSet form = XmpAdjustForm(set);
    if (form.Empty() || !form.rois.empty()) return;
    QuickColor();  // read first: a later first read would put the older one back
    if (form == quickColor_) return;
    quickColor_ = form;
    QuickColorText q;
    if (!form.base.IsIdentity()) q.adjust = AdjustCsv(form.base);
    for (uint32_t c = 0; c < kCurveCount; ++c)
        if (!form.curves[c].Empty()) q.curves[c] = CurveIni(form.curves[c]);
    if (LogEnabled()) Log("quick colour -> %s%s%s", WideToUtf8(q.adjust).c_str(), q.adjust.empty() ? "" : " ", WideToUtf8(q.curves[0]).c_str());
    if (shot_.out.empty()) SaveQuickColor(q);
}

void App::NoteColourEdit(const AdjustSet& before, const AdjustSet& after)
{
    AdjustSet was = XmpAdjustForm(before), now = XmpAdjustForm(after);
    was.rois.clear();
    now.rois.clear();
    if (!SameColour(was, now)) RememberQuickColor(now);  // (back to no colour edit at all: the last one stays)
}

void App::QuickColorApply()
{
    const AdjustSet& quick = QuickColor();
    if (quick.Empty()) {
        Toast(L"No quick colour yet: adjust the colour of an image first (B, H, J, C, T)", 2600);
        return;
    }
    if (toolDrag_ || currentPath_.empty()) return;
    if (!image_ || Decoding() || !savedOver_.empty()) {
        Toast(L"Not yet: " + FileNameOf(currentPath_) + L" is still being read", 1200);
        return;
    }
    if (!BrowseEditable()) return;
    AdjustSet q = quick;
    if (!image_->IsCmyk()) q.curves[kCurveK] = Curve{};  // K's curve is of CMYK pictures only
    if (q.Empty()) {
        Toast(L"Quick colour is a K curve: of CMYK pictures only", 1600);
        return;
    }
    const std::wstring key = AdjustKey(ShownPath());
    FileAdjust& fa = adjusts_[key];
    if (SameColour(fa.set, q)) {
        Toast(L"Quick colour is on already: " + ColourSummary(q), 1200);
        return;
    }
    const AdjustSet before = fa.set;
    fa.set = q;
    fa.history.Record(before, fa.set);
    cropWasLast_ = false;
    Toast(L"Quick colour: " + ColourSummary(q) + (browse_.on ? L"  ·  kept in its XMP as you move on" : L"  ·  Ctrl+S keeps it"), 2000);
    Invalidate();
}

void App::ClearXmpColor()
{
    if (currentPath_.empty()) return;
    const std::wstring file = browse_.on || !image_ ? currentPath_ : ShownFile(), name = FileNameOf(file);
    if (!XmpWritable(file)) return;
    bool any = false;
    FileXmp& fx = XmpFor(file);
    // The session's adjustment of the file (its first page): one undo step.
    if (FileAdjust* fa = AdjustOf(file); fa && !fa->set.Empty()) {
        const AdjustSet before = fa->set;
        if (!SameColour(before, fx.original)) fa->own = before;
        fa->set = AdjustSet{};
        fa->history.Record(before, fa->set);
        cropWasLast_ = false;
        any = true;
    }
    if (!fx.kept.Empty()) {
        fx.Keep({});
        StoreXmp(file);
        any = true;
    }
    // The original stays in the file to go back to; cleared once more, with nothing else left, it goes too.
    const bool originalGone = !any && !fx.original.Empty();
    if (originalGone) {
        fx.original = {};
        fx.Keep({});
        StoreXmp(file);
    }
    if (browse_.snapValid && !_wcsicmp(SourceFile(browse_.snapPath).c_str(), file.c_str())) {
        const FileAdjust* fa = AdjustOf(browse_.snapPath);
        browse_.snap = fa ? fa->set : AdjustSet{};  // nothing left for the list to keep
    }
    if (any && !fx.original.Empty()) Toast(L"Colour edit cleared: " + name + L"  ·  the original stays in its XMP (clear once more: that too)", 2600);
    else Toast(any ? L"Colour edit cleared: " + name + L" (its XMP too)" : originalGone ? L"The original taken out of the XMP of " + name : L"No colour edit on " + name, 1400);
    Invalidate();
}

// ---------------------------------------------------------------------------------------------- layout and drawing
void App::StepBrowse()
{
    const double now = NowMs();
    // The time this frame moves things on: since the last one while they move (a late frame catches up, up to three
    // refreshes' worth), one refresh when they start (not the pause before: no jump on the first frame).
    const double gap = now - browse_.frameAt;
    browse_.frameAt = now;
    if (browse_.moving && gap > 2 && gap < 40) browse_.period += (gap - browse_.period) * 0.1;
    const double dt = browse_.moving ? std::clamp(gap, 0.0, 3 * browse_.period) : browse_.period;
    browse_.frameDt = dt;
    bool moving = false;
    // Coming in (110 ms) or going out (80 ms).
    if (browse_.on && browse_.appear < 1) {
        browse_.appear = std::min(1.0f, browse_.appear + float(dt / 110.0));
        moving = true;
    } else if (!browse_.on && browse_.appear > 0) {
        browse_.appear = std::max(0.0f, browse_.appear - float(dt / 80.0));
        moving = true;
    }
    browse_.moving = moving;
    // While the list is up, the decoders' threads (every core but one) at the priority of the GPU driver's own: a
    // thread of the driver woken for a frame then goes before them (Windows lifts a woken thread a step), where at
    // ABOVE_NORMAL a gigapixel decode kept it waiting and every frame of the list's motion took two refreshes.
    const int workers = browse_.on || browse_.appear > 0 ? THREAD_PRIORITY_NORMAL : THREAD_PRIORITY_ABOVE_NORMAL;
    if (workers != browse_.workers) {
        SetWorkerPriority(workers);
        browse_.workers = workers;
    }
    if (browse_.appear <= 0 || files_.empty()) {
        if (moving) InvalidateOverlay();
        return;
    }
    const int n = int(files_.size());
    const double goal = std::clamp(index_, 0, n - 1);
    double& p = browse_.pos;
    double& v = browse_.vel;
    if (slider_.drag >= SliderDrag::Strip && slider_.kind == SliderKind::Files) {
        // Held by the mouse (the strip, or the scroll bar's knob): where the pointer put it (SliderMove).
    } else if (browse_.fling) {
        // Let go moving: on at its speed, slowing down (a third of it gone each 130 ms), the file in the middle shown
        // on the way as a held key shows it; at an end, or slow enough, it stops at the nearest file.
        p += v * dt;
        v *= std::exp(-dt / 330.0);
        const bool end = p <= 0 || p >= n - 1;
        p = std::clamp(p, 0.0, double(n - 1));
        const int at = int(std::lround(p));
        if (end || std::fabs(v) < 0.0025) {
            browse_.fling = false;
            v = 0;
            SliderGo(SliderKind::Files, at, false);
        } else if (at != index_) {
            SliderGo(SliderKind::Files, at, true);
        }
        moving = true;
    } else {
        // To the current file on a critically damped spring, solved exactly for the frame: it sets off at once, keeps
        // its speed through the next key's step (no lurch at each one, a held key runs smoothly) and settles with no
        // long tail. From a long way off it covers only the last files of the way.
        p = std::clamp(p, -1.0, double(n));
        if (std::fabs(goal - p) > 8) p = goal - std::copysign(8.0, goal - p);
        constexpr double w = 0.042;  // a ms: 95 % of a step in 110 ms
        const double d0 = p - goal, c = v + w * d0, e = std::exp(-w * dt);
        p = goal + (d0 + c * dt) * e;
        v = (v - w * c * dt) * e;
        if (std::fabs(goal - p) < 0.002 && std::fabs(v) < 0.0004) {
            p = goal;
            v = 0;
        } else {
            moving = true;
        }
    }
    // A bump at an end: out and back in 320 ms.
    double bump = 0;
    if (const double t = now - browse_.bumpAt; t < 320) {
        const double u = t / 50.0;
        bump = browse_.bumpDir * 0.26 * u * std::exp(1 - u);
        moving = true;
    }
    browse_.view = p + bump;
    if (now - browse_.sortAt < 450) moving = true;
    browse_.moving = moving;
    if (moving) InvalidateOverlay();  // the next frame (Render validated this one's), the image as it is
}

App::BrowseLayout App::LayOutBrowse() const
{
    BrowseLayout l;
    const float s = DpiScale(), W = float(std::max(clientW_, 1));
    const Edge edge = settings_.fileSlider;
    const bool across = Across(edge);
    l.cell = std::round(64 * s);
    l.cellMid = std::round(128 * s);
    l.gap = std::round(18 * s);
    l.gapMid = std::round((across ? 24 : 44) * s);  // at the left or right the tag sits in it, over the middle one
    l.cellAlong = SpaceStrip(l.cell, across, l.gap, l.gapMid);
    // The thumbnails' axis 34 px in from the edge (the scroll bar between) and the middle one's half.
    l.axis = SliderAxis(edge, std::round(34 * s + l.cellMid / 2));
    const EdgeAxis& a = l.axis;
    l.half = (a.hi - a.lo) / 2;
    const D2D1_POINT_2F c = a.Point(a.mid, a.cross);
    l.cx = c.x;
    l.cy = c.y;
    const float past = l.cellMid / 2 + std::round(18 * s);  // the middle one's far side, and a gap
    float inner = 0;  // the room's inner end
    if (!across) {  // a text column beside the thumbnails, on the window's side
        const float width = std::clamp(W * 0.3f, 180 * s, 320 * s);
        if (edge == Edge::Left) {
            l.textLeft = l.cx + past;
            l.textRight = std::max(l.textLeft, std::min(W - 8 * s, l.textLeft + width));
            inner = l.textRight;
        } else {
            l.textRight = l.cx - past;
            l.textLeft = std::min(l.textRight, std::max(8 * s, l.textRight - width));
            inner = l.textLeft;
        }
    } else {  // the current file's text past the tag, a block centred on it (name, marks and three lines)
        const float width = std::clamp(W * 0.5f, 240 * s, 560 * s);
        l.textLeft = std::round(l.cx - width / 2);
        l.textRight = l.textLeft + width;
        l.textAt = a.cross + a.in * (l.cellMid / 2 + std::round(32 * s));
        inner = l.textAt + a.in * std::round((23 + 18 * 4) * s);
    }
    l.box = a.Rect(a.lo, a.hi, a.edgeAt, inner);
    const int n = int(files_.size());
    if (n == 0) return l;
    l.pos = browse_.on || browse_.appear > 0 ? browse_.view : double(index_);
    // The files on screen: as many as half the view holds each side of the middle, and one more.
    const double reach = 2 + (l.half + l.cellMid) / double(l.cell + l.gap);
    l.first = std::clamp(int(std::floor(l.pos - reach)), 0, n - 1);
    l.last = std::clamp(int(std::ceil(l.pos + reach)), 0, n - 1);
    return l;
}

D2D1_RECT_F App::BrowseCell(const BrowseLayout& l, int i, float* focus, D2D1_RECT_F* row) const
{
    const double d = double(i) - l.pos, a = std::fabs(d);
    const double nearest = l.cellMid / 2 + l.gapMid + l.cellAlong / 2;  // the middle's centre to its neighbours'
    const double off = a <= 1 ? a * nearest : nearest + (a - 1) * (l.cell + l.gap);
    const float f = 1 - Smooth(float(std::min(a, 1.0)));
    const float side = l.cell + (l.cellMid - l.cell) * f, len = l.cellAlong + (l.cellMid - l.cellAlong) * f;
    const EdgeAxis& ax = l.axis;
    const float along = ax.mid + float(d < 0 ? -off : off);
    if (focus) *focus = f;
    if (row) {  // the square and its text (at the top or bottom: the square, the gaps either side)
        const float h = std::max(len / 2 + std::max(0.0f, l.gap / 2), (l.cell + l.gap) / 2), out = l.cellMid / 2 + std::round(16 * DpiScale());
        const float inner = ax.Across() ? ax.cross + ax.in * (side / 2 + std::round(8 * DpiScale()))
                                        : (ax.edge == Edge::Left ? l.textRight : l.textLeft);
        *row = ax.Rect(along - h, along + h, ax.cross - ax.in * out, inner);
    }
    return ax.Rect(along - len / 2, along + len / 2, ax.cross - side / 2, ax.cross + side / 2);
}

bool App::InBrowseList(int x, int y) const { return BrowseRowAt(x, y) >= 0; }

int App::BrowseRowAt(int x, int y) const
{
    if (!browse_.on || files_.empty()) return -1;
    const BrowseLayout l = LayOutBrowse();
    if (x < l.box.left || x >= l.box.right || y < l.box.top || y >= l.box.bottom) return -1;
    // The one nearest the middle first: at the top or bottom the middle one's square reaches over its neighbours'.
    std::vector<std::pair<double, int>> order;
    for (int i = l.first; i <= l.last; ++i) order.emplace_back(std::fabs(double(i) - l.pos), i);
    std::sort(order.begin(), order.end());
    for (const auto& [dist, i] : order) {
        D2D1_RECT_F r{};
        BrowseCell(l, i, nullptr, &r);
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return i;
    }
    return -1;
}

void App::DrawBrowse()
{
    if (browse_.appear <= 0 || files_.empty()) return;
    const BrowseLayout l = LayOutBrowse();
    const int n = int(files_.size());
    const float s = DpiScale();
    const double now = NowMs();
    // Coming in: from the edge, fading in; a new order: the files come in again, a little.
    const float appear = EaseOut(browse_.appear);
    const float sortIn = EaseOut(float((now - browse_.sortAt) / 180.0));
    const EdgeAxis& ax = l.axis;
    const bool across = ax.Across();
    const float slide = ax.in * (-(1 - appear) * 32 * s - (1 - sortIn) * 18 * s);  // toward the edge
    const float slideX = across ? 0.0f : slide, slideY = across ? slide : 0.0f;
    Hud::BrowseView v;
    v.edge = int(ax.edge);
    v.tagBelow = ax.edge == Edge::Top;
    v.clip = SliderClip(ax);
    std::vector<std::pair<double, int>> order;  // farthest from the middle first: the current file over its neighbours
    for (int i = l.first; i <= l.last; ++i) order.emplace_back(std::fabs(double(i) - l.pos), i);
    std::sort(order.begin(), order.end(), std::greater<>());
    for (const auto& [dist, i] : order) {
        float focus = 0;
        D2D1_RECT_F cell = BrowseCell(l, i, &focus);
        // To the strip's ends, the last ones cut there (v.clip); those past them, their glow too, left out.
        const float along = ax.Along((cell.left + cell.right) / 2, (cell.top + cell.bottom) / 2);
        if (std::fabs(along - ax.mid) > l.half + l.cellMid / 2) continue;
        if (i == browse_.hotRow && i != index_) {  // under the pointer: a little larger
            const float g = (cell.right - cell.left) * 0.05f;
            cell = D2D1::RectF(cell.left - g, cell.top - g, cell.right + g, cell.bottom + g);
        }
        cell = D2D1::RectF(cell.left + slideX, cell.top + slideY, cell.right + slideX, cell.bottom + slideY);
        const std::wstring& path = files_[size_t(i)];
        Hud::BrowseItem it;
        it.cell = cell;
        if (across) {  // the text past the tag, centred on the thumbnail (the current file's alone)
            const float w = l.textRight - l.textLeft;
            it.textLeft = std::round(along - w / 2);
            it.textRight = it.textLeft + w;
            it.textAt = l.textAt + slideY;
        } else {
            it.textLeft = l.textLeft + slideX;
            it.textRight = l.textRight + slideX;
        }
        it.alpha = appear * (0.3f + 0.7f * sortIn);
        it.focus = focus;
        it.origin = !_wcsicmp(path.c_str(), browse_.origin.c_str());
        if (!picked_.empty() || batch_) {
            using Mark = Hud::BrowseItem::Mark;
            const std::wstring key = ToLower(path);
            if (picked_.count(key)) it.mark = Mark::Picked;
            if (batch_)
                if (const auto m = batch_->marks.find(key); m != batch_->marks.end())
                    it.mark = m->second == BatchMark::Done ? Mark::Done : m->second == BatchMark::Failed ? Mark::Failed : Mark::Skipped;
        }
        it.thumb = thumbs_.Get(path);
        it.failed = !it.thumb && thumbs_.Failed(path);
        it.name = across && focus < 0.02f ? std::wstring() : FileNameOf(path);
        // What is known of it: Deneb's copy of its XMP (with this session's changes) first, else what the cache read.
        ThumbFileInfo info;
        const bool haveInfo = thumbs_.Info(path, info);
        const FileXmp* fx = XmpOf(path);
        const int rating = fx ? fx->rating : info.rating;
        const std::wstring& label = fx ? fx->label : info.label;
        const bool kept = fx ? !fx->kept.Empty() : info.colorKept;
        const std::wstring keptText = fx ? ColourSummary(fx->kept) : info.colorText;
        const FileAdjust* fa = AdjustOf(path);
        const bool edited = fa && !SameColour(fa->set, fx ? fx->kept : AdjustSet{}) && (fx || !fa->set.Empty());
        it.marks = rating < 0 ? std::wstring(L"Rejected") : RatingStars(rating);
        if (!label.empty()) it.marks += L"   ● " + label;  // the dot in the label's colour
        if (edited) it.marks += L"   colour edited";
        else if (kept) it.marks += L"   colour (XMP)";
        if (across && focus < 0.02f) it.marks.clear();  // at the top or bottom the current file's text alone
        if (i == index_) {
            if (edited) it.lines.push_back(fa->set.Empty() ? L"Cleared, not kept yet" : ColourSummary(fa->set) + L"  (not kept yet)");
            else if (kept) it.lines.push_back(L"XMP: " + keptText);
            if (haveInfo) it.lines.push_back(DateText(info.written));
            std::wstring what = haveInfo ? BytesText(info.bytes) : std::wstring();
            const auto add = [&what](const std::wstring& t) { what += (what.empty() ? L"" : L" · ") + t; };
            if (image_ && !Decoding() && _wcsicmp(SourceFile(ShownPath()).c_str(), path.c_str()) == 0) {
                add(std::to_wstring(SourceWidth()) + L"×" + std::to_wstring(SourceHeight()));
                add(Utf8ToWide(image_->format));
            } else if (_wcsicmp(path.c_str(), currentPath_.c_str()) == 0 && !(batch_ && !batch_->cancel)) {
                add(L"reading…");
            }
            if (!what.empty()) it.lines.push_back(what);
        }
        v.items.push_back(std::move(it));
    }
    // The tag: the order and the place, just above the current file's picture (following its height).
    v.sort = kSortNames[std::clamp(browse_.sort, 0, 2)];
    v.place = std::to_wstring(std::clamp(index_, 0, n - 1) + 1) + L" / " + std::to_wstring(n);
    if (!picked_.empty()) v.place += L"  ·  " + std::to_wstring(picked_.size()) + L" selected";
    // While the mouse holds or flings the strip it can stop between two files: the tag rides on the current one then
    // (eased along, so letting go does not make it jump).
    const bool mouse = browse_.fling || (slider_.drag >= SliderDrag::Strip && slider_.kind == SliderKind::Files);
    float wide = l.cellMid, high = l.cellMid, along = 0;
    if (mouse && index_ >= 0 && index_ < n) {
        const D2D1_RECT_F c = BrowseCell(l, index_, nullptr);
        along = ax.Along((c.left + c.right) * 0.5f, (c.top + c.bottom) * 0.5f) - ax.mid;
        wide = c.right - c.left;
        high = c.bottom - c.top;
    }
    browse_.tagAlong += (along - browse_.tagAlong) * float(1 - std::exp(-browse_.frameDt / 35.0));
    if (std::fabs(along - browse_.tagAlong) < 0.5f) browse_.tagAlong = along;
    else InvalidateOverlay();
    float half = high / 3;
    if (index_ >= 0 && index_ < n)
        if (const auto t = thumbs_.Get(files_[size_t(index_)]); t && t->width && t->height)
            half = float(t->height) * std::min(wide / float(t->width), high / float(t->height)) / 2;
    half += 3 * s;  // its white box
    if (browse_.tagLift <= 0) browse_.tagLift = half;
    browse_.tagLift += (half - browse_.tagLift) * float(1 - std::exp(-browse_.frameDt / 35.0));
    if (std::fabs(half - browse_.tagLift) < 0.5f) browse_.tagLift = half;
    else InvalidateOverlay();
    // Close over its box (under it at the top edge).
    const D2D1_POINT_2F at = ax.Point(ax.mid + browse_.tagAlong, ax.cross);
    v.tag = v.tagBelow ? D2D1::Point2F(std::round(at.x + slideX), std::round(at.y + slideY + browse_.tagLift - 1 * s))
                       : D2D1::Point2F(std::round(at.x + slideX), std::round(at.y + slideY - browse_.tagLift + 1 * s));
    v.tagAlpha = appear;
    v.tagFlash = 1 - Smooth(float((now - browse_.sortAt) / 450.0));
    hud_.BrowseList(v);
    // The round scroll bar between the thumbnails and the edge: a long folder at a glance, and fast by its knob.
    DrawSliderBar(SliderKind::Files, ax, n, l.pos, 2 * l.half / double(l.cell + l.gap), appear);
}

// ---------------------------------------------------------------------------------------------- jobs on many files
void App::StartSaveTo(const std::wstring& title, const std::wstring& folder, std::vector<std::wstring> files, const SaveToOptions& opt)
{
    if (batch_ || save_) return;
    if (browse_.on) BrowseCommit();  // the highlighted file's colour edit into its XMP first: the job reads it there
    auto b = std::make_unique<Batch>();
    b->kind = BatchKind::SaveTo;
    b->title = title;
    b->folder = folder;
    b->files = std::move(files);
    b->type = opt.type;
    b->quality = int(opt.quality);
    b->lossless = opt.lossless && (opt.type == kBatchWebp || opt.type == kBatchJxl);
    b->bake = opt.bake;
    b->preset = opt.preset;
    b->size = opt.size;
    b->fit = opt.fit;
    if (!opt.size.empty()) b->upscaler = UpscalerFor(opt.enlarge);
    if (!browse_.on) {  // (up: the highlighted file's edit went into its XMP above, where the job reads it)
        // The list closed: a colour edit made since is the window's still (Ctrl+S keeps it in the XMP), so the job
        // takes each file's from here, as it is shown.
        for (const std::wstring& f : b->files) {
            const FileAdjust* fa = AdjustOf(f);
            if (fa) b->edits.emplace(ToLower(f), XmpAdjustForm(fa->set));
        }
    }
    // .jph files are encoded on the GPU many times as fast as by OpenJPH, which has one thread. A folder with no JPEG or
    // JPEG 2000 file (BMPs) has not started it yet: the dialog did as JPH was chosen, or it starts here (never with the
    // GPU codec off), and the job's threads wait for it (RunBatch).
    if (b->type == kBatchJph && settings_.gpuDecode && swapReady_) nvj2k::StartEncoder();
    if (b->type == kBatchJxl && !b->lossless && settings_.gpuDecode && swapReady_) jxlencgpu::Start();
    LaunchBatch(std::move(b));
}

void App::StartFileJob(BatchKind kind, const std::wstring& title, const std::wstring& folder, std::vector<std::wstring> files)
{
    if (batch_ || save_) return;
    if (browse_.on) BrowseCommit();  // the highlighted file's colour edit into its XMP first: the file goes as it is on disk
    auto b = std::make_unique<Batch>();
    b->kind = kind;
    b->title = title;
    b->folder = folder;
    b->files = std::move(files);
    LaunchBatch(std::move(b));
}

void App::LaunchBatch(std::unique_ptr<Batch> b)
{
    // Where they are in the list (the folder may have been read again while a dialog asked).
    {
        std::unordered_set<std::wstring> want;
        for (const std::wstring& f : b->files) want.insert(ToLower(f));
        b->files.clear();
        for (size_t i = 0; i < files_.size(); ++i)
            if (want.count(ToLower(files_[i]))) {
                b->files.push_back(files_[i]);
                b->rows.push_back(int(i));
            }
    }
    if (b->files.empty()) return;
    // What a key, the mouse or a controller holds ends here, and the list comes up.
    if (toolDrag_) ToolRelease(false);
    if (measureDrag_) MeasureRelease();
    if (pagePlaying_) SetPagePlay(false);
    EndSliderDrag();
    EndSpace();
    EndKeyPan();
    EndKeyZoom();
    EndKeyMove();
    EndNoAdjust();
    EndButtonRepeat();
    controllerAxes_.clear();
    helpPage_ = 0;
    slider_.waiting = SliderKind::None;
    slider_.filesHeld = slider_.framesHeld = slider_.toolsHeld = slider_.infoHeld = slider_.leaving = false;
    KillTimer(hwnd_, kTimerEdgeHover);
    KillTimer(hwnd_, kTimerEdgeLeave);
    KillTimer(hwnd_, kTimerEdgeOutside);
    slider_.looking = false;
    BrowseOpen();
    browse_.held = browse_.autoConfirm = browse_.fling = false;
    browse_.keyDown = 0;
    browse_.hotRow = -1;
    KillTimer(hwnd_, kTimerBrowseLoad);
    KillTimer(hwnd_, kTimerBrowseConfirm);
    if (b->kind != BatchKind::Copy) loader_.Request({});  // the images read ahead: the job has the computer, and its files
    if (xmpWriter_) xmpWriter_->Wait();  // what Deneb was writing, first
    b->pictureSide = uint32_t(std::clamp(std::max(clientW_, clientH_), 800, 2048));
    b->gpuRaw = settings_.gpuDecode;
    b->lens = settings_.lensCorrection;
    b->cameraColor = settings_.cameraColor;
    b->notify = hwnd_;
    b->memory = std::max(std::min(ramBudget_, FreeMemory() / 2), uint64_t(256) << 20);
    b->atOnce = settings_.saveAtOnce;
    Batch* job = b.get();
    batch_ = std::move(b);
    Log("batch: %s, %zu files", WideToUtf8(job->title).c_str(), job->files.size());
    job->thread = std::thread([this, job] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
        RunBatch(*job);
        if (com) CoUninitialize();
        const bool jph = job->type == kBatchJph, jxl = job->type == kBatchJxl;
        job->finished = true;
        PostMessageW(job->notify, kMsgBatch, 0, 0);
        if (jph) std::thread(nvj2k::TrimEncoder).detach();  // (a tenth of a second, which nothing waits for)
        if (jxl) jxlencgpu::Stop();
    });
    BatchFollow();
    Invalidate();
}

// On the batch's thread: nothing of the App but the Batch is touched here.
void App::RunBatch(Batch& b)
{
    const auto post = [&] {
        if (!b.posted.exchange(true) && !PostMessageW(b.notify, kMsgBatch, 0, 0)) b.posted = false;
    };
    // Save to's files go several at once (FileLanes), the other jobs' one after another.
    // What goes from file to file (KeepBlocks): as much as a file's own, or a quarter of the memory.
    std::optional<KeepBlocks> keep;
    const uint64_t kept = b.kind == BatchKind::SaveTo && b.files.size() > 1 ? std::min(b.memory / 4, uint64_t(512) << 20) : 0;
    if (kept) keep.emplace(kept);
    FileLanes lanes(b.files, b.atOnce, b.memory - kept, b.cancel);
    // The highlight goes on to file i, never back.
    const auto reach = [&b](size_t i) {
        size_t was = b.at;
        while (was < i && !b.at.compare_exchange_weak(was, i)) {}
    };
    std::atomic<double> pictureAt{-1e9};
    // The file it is on, decoded, for the window to show while it is written (set: the colour edit its XMP keeps). Of
    // files side by side, those that come well after the last one shown, and the highlight goes to them with it.
    const auto show = [&](const FileLanes::Turn& t, Image& img, const Xmp* xmp) {
        const size_t i = t.file;
        const double t0 = NowMs();
        if (!t.alone) {
            double was = pictureAt;
            if (i < b.at || (i + 1 < b.files.size() && t0 - was < 200) || !pictureAt.compare_exchange_strong(was, t0)) return;
        }
        const ImagePtr p = PictureOf(img, b.pictureSide);
        if (!p) return;
        AdjustSet set;
        if (xmp) xmp->Adjustment(set);
        if (LogEnabled()) Log("batch: a picture of %ux%u in %.1f ms", p->width, p->height, NowMs() - t0);
        {
            std::lock_guard lk(b.m);
            if (i < b.at) return;
            reach(i);
            b.picture = p;
            b.pictureOf = i;
            b.pictureSet = std::move(set);
        }
        post();
    };
    // The GPU's .jph encoder while it starts (StartSaveTo), until 3 s into the job (OpenJPH encodes if it is not up by
    // then). Not started, or not to be had: no wait.
    const double encoderBy = NowMs() + 3000;
    const auto awaitEncoder = [&] {
        while (!b.cancel && nvj2k::GetState() == nvj2k::State::Initializing && NowMs() < encoderBy) nvj2k::WaitReady(50);
    };
    // An encoder at work, which a cancel stops (CancelBatch).
    struct Encoding {
        Batch& b;
        Progress progress;
        explicit Encoding(Batch& of) : b(of)
        {
            std::lock_guard lk(b.m);
            b.encoding.push_back(&progress);
            if (b.cancel) progress.Cancel();
        }
        ~Encoding()
        {
            std::lock_guard lk(b.m);
            std::erase(b.encoding, &progress);
        }
    };
    std::vector<size_t> again;  // files that failed with others on their way: once more, alone (under b.m)
    // One file: false when the job stops at it. last: not tried again.
    const auto one = [&](FileLanes::Turn& t, bool last) {
        const size_t i = t.file;
        const std::wstring& path = b.files[i];
        const double t0 = NowMs();
        if (t.alone) {
            b.part = 0;
            reach(i);
            post();
        }
        std::string err;
        Outcome out = Outcome::Failed;
        std::wstring made, became;
        bool went = false;  // no longer there
        bool lookLeft = false;  // SaveTo: a preset's stretch or colour map was left out on it
        bool upscaleLeft = false;  // ... and it was enlarged with the filter, though upscaling was chosen
        // The file as it is to the job's folder, copied or moved (never over another file).
        const auto send = [&](bool move) {
            const std::wstring target = lanes.Claim(t, b.folder, FileNameOf(path));
            if (target.empty()) {
                err = "no free name";
                return Outcome::Failed;
            }
            double posted = NowMs();
            if (!SendFileTo(path, target, move, [&](uint64_t done, uint64_t total) {
                    if (t.alone) b.part = total ? double(done) / double(total) : 0.0;
                    if (const double now = NowMs(); now - posted > 30) {  // the bar goes on within a large file
                        posted = now;
                        post();
                    }
                    return !b.cancel;
                }, err)) return Outcome::Failed;
            made = target;
            if (move) {
                became = target;
                went = true;
            }
            return Outcome::Done;
        };
        try {
            const std::wstring ext = ExtensionOf(path);
            switch (b.kind) {
            case BatchKind::SaveTo: {
                // Each is saved to the folder as a new file, its original where it is. A file with nothing to do (of
                // the type already, no colour edit to put into the pixels or to keep in its XMP, no size) is copied
                // as it is, with its sidecars.
                const unsigned own = TypeOfExt(ext);
                lanes.ReadIn(t);
                Xmp xmp;
                const std::string packet = ReadXmpPacket(path);
                bool hasXmp = !packet.empty() && xmp.Parse(packet);
                AdjustSet kept;
                const bool inXmp = hasXmp && xmp.Adjustment(kept);  // the colour edit its XMP keeps
                // The list was closed: the window's colour edit of the file stands in for its XMP's (made since, and not
                // kept there yet), so that what was shown is what is saved.
                const auto window = b.edits.find(ToLower(path));
                AdjustSet set = window != b.edits.end() ? window->second : kept;
                bool other = !SameColour(set, kept);           // not what its XMP keeps
                bool bake = b.bake && !set.Empty();            // into the pixels, and out of the XMP
                bool touch = other || (b.bake && inXmp);       // the copy's XMP is written, with the edit it has now or without one
                const bool typed = !b.type || own == b.type;   // of the type already: whether chosen or "as it is"
                if (typed && !b.preset && !bake && !touch && b.size.empty()) { out = send(false); break; }
                ImagePtr img = DecodeForBatch(path, b.gpuRaw, b.lens, b.cameraColor, err, b.cancel);
                if (!img) break;
                const double decoded = NowMs();
                show(t, *img, hasXmp ? &xmp : nullptr);
                // A colour preset: its colour edit in place of that one (on what kind of image, the pixels say), and its
                // stretch, colour map and relief into the pixels of a gray image; an XMP has no place for them.
                PresetLook look;
                bool looks = false;
                if (b.preset) {
                    set = PresetColour(*b.preset, set, img->IsCmyk(), img->srcChannels <= 2);
                    other = !SameColour(set, kept);
                    bake = b.bake && !set.Empty();
                    touch = other || (b.bake && inXmp);
                    if (b.bake) looks = PresetLookOn(*b.preset, *img, look, lookLeft);  // (fitted to the file's own values)
                    if (typed && !bake && !touch && !looks && b.size.empty()) { out = send(false); break; }
                }
                hasXmp = hasXmp || (!b.bake && other && !set.Empty());  // a colour edit of its own, in an XMP of its own if the file had none
                const bool ownLossless = LosslessOwn(b.type ? b.type : own, *img);  // (as its file keeps it)
                if (looks && !(img = PutPresetLook(img, look, bake ? set : AdjustSet{}))) { err = "out of memory"; break; }
                // As it is: its own type, or PNG for one Deneb cannot write. A type chosen that cannot hold the image
                // (JPEG, WebP, BMP: 8-bit; JPEG XL: no float) leaves the file alone, as the dialog's note says.
                unsigned type = b.type ? b.type : own;
                const bool narrow = type == kBatchJpeg || type == kBatchWebp || type == kBatchBmp;  // 8-bit
                const bool cannot = (narrow && (img->type == PixelType::F32 || img->color.IsHdr())) || (type == kBatchJxl && img->type == PixelType::F32);
                if (b.type && cannot) { out = Outcome::Skipped; break; }
                if (!b.type && (!type || cannot)) type = kBatchPng;
                const bool lossless = b.type ? b.lossless : type == own && ownLossless;
                // The colour edit, into the pixels and out of the XMP (a K curve is of a CMYK picture's inks); the
                // window's or a preset's, not baked, kept in the copy's XMP, as Ctrl+S keeps it in a file's.
                if (bake && !looks) {
                    if (!img->IsCmyk()) set.curves[kCurveK] = Curve{};
                    ApplyAdjust(*img, set);
                }
                if (touch) xmp.SetAdjustment(b.bake ? AdjustSet{} : set, !img->IsCmyk());
                if (b.bake || looks) xmp.SetOriginal({});  // (of the pixels as they were)
                if (hasXmp)  // other programs' areas: the file is written upright
                    xmp.AreasAsShown(img->orientation != 1 ? img->orientation : img->storedTurn, img->width, img->height);
                ImagePtr sized = img;
                bool cut = false;
                Encoding encoding(b);
                if (!b.size.empty()) {
                    BatchSize size;
                    std::wstring norm, why;
                    if (!BatchSizeOf(b.size, img->width, img->height, b.fit, size, norm, why)) { err = WideToUtf8(why); break; }
                    ImagePtr part = img;
                    cut = size.cropW && size.cropH;
                    if (cut) part = CropImage(*img, size.cropX, size.cropY, size.cropW, size.cropH);
                    sized = nullptr;
                    if (part && b.upscaler && ImageUpscaler::Enlarges(part->width, part->height, size.width, size.height)) {
                        const wchar_t* const no = ImageUpscaler::Not(*part);
                        if (!no) sized = b.upscaler->Resize(*part, size.width, size.height, encoding.progress, err);
                        if (!sized && b.cancel) break;
                        upscaleLeft = !sized;
                        if (!sized) Log("batch: %s: enlarged with the filter: %s", WideToUtf8(FileNameOf(path)).c_str(), no ? WideToUtf8(no).c_str() : err.c_str());
                        err.clear();
                    }
                    if (part && !sized) sized = ResizeImage(*part, size.width, size.height);
                    if (!sized) { err = "could not resize"; break; }
                    if (hasXmp) {
                        if (size.cropW) xmp.MapRegions([](double&, double&, double&, double&) { return false; }, 0, 0);  // cut: tags go
                        else if (sized->width != img->width || sized->height != img->height)
                            xmp.MapRegions([](double&, double&, double&, double&) { return true; }, sized->width, sized->height);  // (their place is relative)
                    }
                }
                SourceMeta meta;
                ReadSourceMeta(path, meta);
                AddExifSpaceIcc(meta, path);
                meta.orientation = 1;  // (the decoder turned the pixels)
                meta.reframed = cut;
                if (looks && look.Drawn()) meta.icc = Buffer();  // a colour map's colours are sRGB, not the file's profile's
                if (hasXmp) xmp.DropPixelFields();
                const std::wstring target = lanes.Claim(t, b.folder, StemOf(path) + L"." + ExtOfType(type));
                if (target.empty()) { err = "no free name"; break; }
                lanes.Takes(t, MemoryToWrite(*img, t.bytes, *sized, type, lossless));
                if (type == kBatchJph) awaitEncoder();
                const double begun = NowMs();
                const auto encoded = [&](uint64_t bytes) {
                    if (LogEnabled())
                        Log("batch: %s: decoded in %.0f ms, waited %.0f ms, encoded in %.0f ms, %.1f MB", WideToUtf8(FileNameOf(path)).c_str(),
                            decoded - t0, begun - decoded, NowMs() - begun, double(bytes) / (1 << 20));
                    img.reset();
                    sized.reset();
                    lanes.Encoded(t, bytes);
                };
                if (!WriteImage(*sized, target, type, b.quality, lossless, meta, hasXmp ? &xmp : nullptr, err, encoding.progress, encoded)) break;
                made = target;
                out = Outcome::Done;
                break;
            }
            case BatchKind::Move:
            case BatchKind::Copy: out = send(b.kind == BatchKind::Move); break;
            case BatchKind::Delete:
                if (!MoveToRecycleBin(path)) { err = "not moved to the Recycle Bin"; break; }
                CarrySidecar(path, L"", false);  // its name.ext.xmp goes with it
                went = true;
                out = Outcome::Done;
                break;
            }
        } catch (const std::exception& e) {
            err = e.what();
            out = Outcome::Failed;
        } catch (...) {
            err = "failed";
            out = Outcome::Failed;
        }
        if (out == Outcome::Failed && b.cancel) out = Outcome::Stopped;
        // Beside others (the first has them too, once it is decoded) it may have been the memory that was short, or the
        // GPU's: tried again when they are done.
        if (out == Outcome::Failed && b.kind == BatchKind::SaveTo && b.files.size() > 1 && !last) {
            Log("batch: %s: %s, tried again later", WideToUtf8(FileNameOf(path)).c_str(), err.c_str());
            std::lock_guard lk(b.m);
            again.push_back(i);
            return true;
        }
        if (LogEnabled())
            Log("batch: %s: %s in %.0f ms", WideToUtf8(FileNameOf(path)).c_str(),
                out == Outcome::Done ? "done" : out == Outcome::Skipped ? "left alone" : out == Outcome::Stopped ? "stopped" : err.c_str(), NowMs() - t0);
        if (out == Outcome::Stopped) return false;
        {
            std::lock_guard lk(b.m);
            b.results.emplace_back(i, out == Outcome::Done ? BatchMark::Done : out == Outcome::Skipped ? BatchMark::Skipped : BatchMark::Failed);
            if (out == Outcome::Done) {
                ++b.ok;
                b.lookLeft += lookLeft;
                b.upscaleLeft += upscaleLeft;
                if (!made.empty()) b.made.push_back(made);
                if (went) b.gone.emplace_back(path, became);
            } else if (out == Outcome::Skipped) {
                ++b.skipped;
            } else {
                ++b.failed;
                if (b.firstError.empty()) b.firstError = FileNameOf(path) + L": " + Utf8ToWide(err.empty() ? "failed" : err);
            }
        }
        if (t.alone) b.part = 0;
        ++b.done;
        post();
        return true;
    };
    const auto lane = [&] {
        FileLanes::Turn t;
        while (lanes.Take(t)) {
            const bool on = one(t, false);
            lanes.Over(t);
            if (!on) break;
        }
    };
    std::vector<std::thread> beside;
    if (b.kind == BatchKind::SaveTo) {
        SetThreadBackground(true);  // (as this thread is: the window's work comes first)
        try {
            while (beside.size() + 1 < lanes.Lanes())
                beside.emplace_back([&] {
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                    SetThreadBackground(true);
                    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
                    lane();
                    if (com) CoUninitialize();
                });
        } catch (const std::system_error&) {}  // (no more threads to be had: those there are do)
    }
    lane();
    for (std::thread& t : beside) t.join();
    if (!again.empty()) {  // (none is added any more) What is kept from file to file, and the card's own, for them
        keep.reset();
        jxlencgpu::Stop();
    }
    for (const size_t i : again) {
        FileLanes::Turn t;
        t.file = i;
        t.bytes = SizeOfFile(b.files[i]);
        if (b.cancel || !one(t, true)) break;
    }
    if (b.upscaler) b.upscaler->Close();
    if (!b.cancel && !b.files.empty()) reach(b.files.size() - 1);
}

void App::OnBatch()
{
    if (!batch_) return;
    Batch& b = *batch_;
    b.posted = false;
    std::vector<std::pair<size_t, BatchMark>> results;
    ImagePtr picture;
    size_t pictureOf = 0;
    AdjustSet pictureSet;
    {
        std::lock_guard lk(b.m);
        results.swap(b.results);
        picture.swap(b.picture);
        pictureOf = b.pictureOf;
        pictureSet = std::move(b.pictureSet);
    }
    for (const auto& [i, mark] : results) {
        const std::wstring key = ToLower(b.files[i]);
        b.marks[key] = mark;
        if (mark != BatchMark::Failed) picked_.erase(key);  // those left (failed, or not done when it is stopped) stay picked
    }
    if (b.finished) {
        if (!b.cancel && b.kind == BatchKind::SaveTo) BatchFollow();  // (to the last file: the window may be some behind)
        BatchOver();
        return;
    }
    if (!b.cancel) BatchFollow();
    // The picture of the file it is on, where the window has none of it yet.
    if (picture && index_ == b.rows[pictureOf] && (!shown_ || _wcsicmp(SourceFile(shown_->path).c_str(), currentPath_.c_str()) != 0)) {
        // With the colour edit its XMP keeps, as the file is shown (TakeXmp); a K curve is of its inks, not of this picture.
        if (!pictureSet.Empty() && pictureSet.curves[kCurveK].Empty() && !AdjustOf(currentPath_)) {
            XmpFor(currentPath_);  // (what it keeps: the list says so)
            adjusts_[ToLower(currentPath_)].set = pictureSet;
        }
        auto e = std::make_shared<CacheEntry>();
        e->path = currentPath_;
        e->preview = std::move(picture);
        ShowEntry(e, true);
        Invalidate();
    }
    InvalidateOverlay();
}

// The highlight to the file the job is on, as a held key moves it: what is cached of it shows, nothing is decoded for it
// (but for a copy that takes a while).
void App::BatchFollow()
{
    if (!batch_) return;
    const size_t at = std::min<size_t>(batch_->at, batch_->rows.size() - 1);
    const int row = batch_->rows[at];
    if (row == index_ || row < 0 || size_t(row) >= files_.size()) return;
    browse_.autoConfirm = false;
    Navigate(row, false);
    if (batch_->kind == BatchKind::Copy) SetTimer(hwnd_, kTimerBrowseLoad, 150, nullptr);
}

// The job is over (or stopped): its thread ends, the list has what it left, and the file it was on is read and shown.
void App::BatchOver()
{
    if (batch_->thread.joinable()) batch_->thread.join();
    const std::unique_ptr<Batch> over = std::move(batch_);  // (the keys and the mouse are the window's again)
    Batch& b = *over;
    KillTimer(hwnd_, kTimerBrowseLoad);
    const size_t left = b.files.size() - b.ok - b.skipped - b.failed;
    std::wstring summary = b.title + (b.cancel && left ? L" stopped: " : L": ") + std::to_wstring(b.ok) + L" done";
    if (b.skipped) summary += L", " + std::to_wstring(b.skipped) + L" left alone";
    if (b.failed) summary += L", " + std::to_wstring(b.failed) + L" failed (" + b.firstError + L")";
    if (left) summary += L", " + std::to_wstring(left) + L" not done";
    if (b.lookLeft) summary += L"  \u00B7  the preset's stretch or colour map left out on " + std::to_wstring(b.lookLeft) + L" (colour, or another kind of image)";
    if (b.upscaleLeft) summary += L"  \u00B7  " + std::to_wstring(b.upscaleLeft) + L" enlarged with the filter, not AI upscaling";
    Log("batch over: %s", WideToUtf8(summary).c_str());
    // From here on as if a key had brought the highlight there and been let go: its image, once up, is opened and the
    // list goes, picked or not.
    browse_.autoConfirm = true;
    browse_.keyDown = 0;
    const FolderUse use = b.kind == BatchKind::Move ? FolderUse::Move : b.kind == BatchKind::SaveTo ? FolderUse::Save : FolderUse::Copy;
    if (b.kind != BatchKind::Delete && b.ok) RememberFolder(b.folder, use);
    if (b.Leaves()) {
        std::vector<std::wstring> gone;
        for (const auto& [from, to] : b.gone) {
            if (!to.empty()) CarryFileState(from, to);
            gone.push_back(from);
        }
        if (!gone.empty()) DropFiles(gone, summary);
        else RequestAround();
        if (files_.empty()) BrowseClose(true);
    } else {
        RequestAround();
        UpdateTitle();
    }
    const bool wrote = b.kind == BatchKind::SaveTo || b.kind == BatchKind::Copy;  // new files in the folder, maybe this one
    if (!currentPath_.empty() && (wrote || batchRescan_)) StartDirScan(currentPath_);
    batchRescan_ = false;
    if (browse_.autoConfirm && BrowseImageUp()) SetTimer(hwnd_, kTimerBrowseConfirm, 500, nullptr);
    Toast(summary, b.failed ? 5000 : 3200);
    Invalidate();
    if (closeAfterBatch_) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

// Files gone from the folder (moved away, deleted), many at once: the list without them, the image on screen the one
// after it where it is one of them (DropCurrent).
void App::DropFiles(const std::vector<std::wstring>& gone, const std::wstring& toast)
{
    std::unordered_set<std::wstring> keys;
    for (const std::wstring& f : gone) {
        keys.insert(ToLower(f));
        loader_.Evict(f);
    }
    const bool current = keys.erase(ToLower(currentPath_)) > 0;
    for (auto it = adjusts_.begin(); it != adjusts_.end();)
        it = keys.count(it->first.substr(0, it->first.find(L'|'))) ? adjusts_.erase(it) : std::next(it);
    for (const std::wstring& k : keys) {
        orients_.erase(k);
        xmps_.erase(k);
        picked_.erase(k);
    }
    files_.erase(std::remove_if(files_.begin(), files_.end(), [&](const std::wstring& f) { return keys.count(ToLower(f)) != 0; }), files_.end());
    index_ = std::max(0, FindPath(files_, currentPath_));
    ++filesGen_;
    deleteSeq_ = scanSeq_;  // folder lists read before now may still hold them
    if (current) DropCurrent(currentPath_, toast);
    else RequestAround();
    browse_.pos = browse_.view = std::max(0, index_);  // (no glide over those that are gone)
    browse_.vel = 0;
    UpdateTitle();
}

void App::CancelBatch()
{
    if (!batch_ || batch_->cancel) return;
    batch_->cancel = true;
    {
        std::lock_guard lk(batch_->m);
        for (Progress* p : batch_->encoding) p->Cancel();
    }
    BatchFollow();     // at the file it is on, which is read now
    if (!batch_->Leaves()) RequestAround();  // (those: once it is known which are gone)
    Invalidate();
}

} // namespace deneb
