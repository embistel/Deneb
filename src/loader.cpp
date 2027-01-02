#include "loader.h"

#include "codec/avifgpu.h"
#include "codec/comic.h"
#include "codec/heifgpu.h"
#include "codec/gpuload.h"
#include "codec/igpu.h"
#include "codec/nvj2k.h"
#include "codec/nvjpg.h"
#include "xmp.h"

#include <algorithm>
#include <cstring>
#include <cwchar>

namespace deneb {

namespace {

// What EstimateDecodedBytes says of a file that is not prefetched whatever the budget: it is decoded when shown.
const uint64_t kDecodedWhenShown = ~uint64_t(0);

// Decoded size of a JPEG, PNG, JPEG 2000, JPEG XL, FITS, DICOM or TIFF from its size fields in the first 256 KB of the file (a
// TIFF's wherever they are), without reading the rest; 0 when the format is another or the header does not fit in that much.
// kDecodedWhenShown for an SVG that fills those 256 KB.
uint64_t EstimateDecodedBytes(const std::wstring& path)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    std::vector<uint8_t> head(size_t(256) << 10);
    DWORD got = 0;
    const BOOL ok = ReadFile(h, head.data(), DWORD(head.size()), &got, nullptr);
    CloseHandle(h);
    if (!ok) return 0;
    const uint8_t* d = head.data();
    const size_t n = got;
    if (n >= 26 && !std::memcmp(d, "\x89PNG\r\n\x1a\n", 8) && !std::memcmp(d + 12, "IHDR", 4))
        return uint64_t(ReadBE32(d + 16)) * ReadBE32(d + 20) * (d[24] == 16 ? 8 : 4);
    if (const uint64_t fits = FitsDecodedBytes(d, n)) return fits;
    if (const uint64_t dicom = DicomDecodedBytes(d, n)) return dicom;
    if (IsJpeg2000Data(d, n)) return Jpeg2000WholeBytes(d, n);
    if (const uint64_t jxl = JxlWholeBytes(d, n)) return jxl;
    if (n >= 16 && ((d[0] == 'I' && d[1] == 'I') || (d[0] == 'M' && d[1] == 'M')) && DetectFormat(d, n, ExtensionOf(path)) == FileFormat::TIFF) {
        // (its directory may be anywhere in the file)
        std::unique_ptr<void, decltype(&CloseHandle)> f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                                                    nullptr, OPEN_EXISTING, 0, nullptr), &CloseHandle);
        LARGE_INTEGER size{};
        if (f.get() == INVALID_HANDLE_VALUE) { f.release(); return 0; }
        if (!GetFileSizeEx(f.get(), &size)) return 0;
        return TiffDecodedBytes([&](uint64_t at, void* dst, size_t want) {
            OVERLAPPED ov{};
            ov.Offset = DWORD(at);
            ov.OffsetHigh = DWORD(at >> 32);
            DWORD read = 0;
            return ReadFile(f.get(), dst, DWORD(want), &read, &ov) && read == want;
        }, uint64_t(size.QuadPart));
    }
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) {
        // An SVG costs by the number of its elements, whatever its size in pixels, and its drawing cannot be
        // cancelled: one of 256 KB or more takes from a good part of a second to many seconds (and, with layers,
        // gigabytes). Not for a neighbour that may never be looked at.
        const bool svg = LooksLikeSvg(d, n) || (n >= 2 && d[0] == 0x1F && d[1] == 0x8B && ExtensionOf(path) == L"svgz");
        return svg && n == head.size() ? kDecodedWhenShown : 0;
    }
    for (size_t p = 2; p + 9 < n && d[p] == 0xFF;) {
        const uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }  // fill byte
        if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7) || m == 0x01) { p += 2; continue; }
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC)  // SOFn: P, Y, X
            return JpegWholeBytes(d, n);
        if (m == 0xDA || m == 0xD9) return 0;
        p += 2 + size_t(ReadBE16(d + p + 2));
    }
    return 0;
}

// The file's XMP onto img: from its bytes (a .gz or .zst wrapper holds none that can be read), else its sidecar; a
// camera RAW's sidecar first, else the camera's packet in it.
void TakeXmp(Image& img, const uint8_t* data, size_t size, const std::wstring& file, const std::wstring& name)
{
    img.xmp = XmpOfFile(data, size, file, name, &img.xmpSidecar, &img.xmpSidecarLater);  // (a newer sidecar: App, after the frame)
    TakeFitsTags(data, size, img.xmp);  // a FITS file's tags are in its REGION table
    img.xmpRead = true;
}

// The file's ICC profile (what its colours mean on screen, colorprofile.h) and where the camera focused: from its headers,
// as Save reads them.
void TakeIcc(Image& img, const uint8_t* data, size_t size, const std::wstring& name, uint32_t page)
{
    SourceMeta meta;
    meta.wantExif = false;  // (a JPEG's comes all the same, for its colour space)
    ReadSourceMeta(data, size, name, meta, page);
    img.icc = std::move(meta.icc);
    // A JPEG with no profile: the colour space a camera's EXIF names (Adobe RGB, as DCF marks it). Not a camera RAW's:
    // its EXIF names the camera's JPEG setting, and Deneb develops it in its own colours.
    const bool jpeg = size >= 2 && data[0] == 0xFF && data[1] == 0xD8;
    img.exifSpace = jpeg && img.icc.empty() && !meta.exif.empty() ? ExifColorSpace(meta.exif.data(), meta.exif.size())
                                                                  : Image::ExifSpace::None;
    img.focus = ReadFocusPoints(data, size, name, page, meta.exif);
}

void CopyIcc(Image& to, const Image& from)
{
    to.icc.Resize(from.icc.size());
    if (!from.icc.empty()) std::memcpy(to.icc.data(), from.icc.data(), from.icc.size());
    to.exifSpace = from.exifSpace;
    to.focus = from.focus;
}
} // namespace

Loader::~Loader()
{
    {
        std::lock_guard lk(m_);
        stop_ = true;
    }
    cv_.notify_all();
    deviceCv_.notify_all();
    for (auto& t : threads_) t.detach();  // the process exits right after; never wait on a decode
    if (gpuHoldThread_.joinable()) gpuHoldThread_.join();  // (it looks every 50 ms)
}

std::wstring PageSource(const std::wstring& path, uint32_t page)
{
    return page ? path + L"|" + std::to_wstring(page) : path;
}

std::wstring SourceFile(const std::wstring& source, uint32_t* page)
{
    const size_t bar = source.rfind(L'|');
    if (page) *page = bar == std::wstring::npos ? 0 : uint32_t(wcstoul(source.c_str() + bar + 1, nullptr, 10));
    return bar == std::wstring::npos ? source : source.substr(0, bar);
}

std::wstring Loader::Key(const std::wstring& path) { return ToLower(path); }

void Loader::Start(Renderer* renderer, HWND notify, UINT message, int workers)
{
    renderer_ = renderer;
    notify_ = notify;
    message_ = message;
    workers_ = workers;
    wchar_t check[8] = {};
    checkStretch_ = GetEnvironmentVariableW(L"DENEB_STRETCH_CHECK", check, 8) && check[0] == L'1';
    for (int i = 0; i < workers; ++i) threads_.emplace_back([this] { Worker(); });
    // JPEG and JPEG 2000 neighbours read ahead while the GPU decoder starts wait for it instead of decoding on the
    // CPU beside the image on screen: that one has the CPU to itself, and they go to the GPU as soon as it is up, both
    // at work at once (a JPEG the GPU does not take, a small or restart-marked one, a moment later on the CPU) (CUDA starts after the first GPU frame: App::WarmUpGpuDecode). Not when no GPU decoder can be expected,
    // and 3 s at most (one that never starts: no Direct3D display, a start that hangs).
    if (gpuDecode_ && nvj2k::Expected()) {
        gpuHold_ = true;
        gpuHoldThread_ = std::thread([this] {
            constexpr double kMostMs = 3000;
            const double t0 = NowMs();
            nvj2k::State st = nvj2k::State::NotStarted;
            for (;;) {
                st = nvj2k::WaitSettled(50);
                if (st == nvj2k::State::Ready || st == nvj2k::State::Unavailable || NowMs() - t0 >= kMostMs) break;
                std::lock_guard lk(m_);
                if (stop_ || !gpuHold_) return;
            }
            // nvJPEG's warm-up decode follows the start (about 15 ms): a JPEG let go before it ends would find the
            // decoder busy and go to the CPU.
            if (st == nvj2k::State::Ready) nvjpg::WaitWarm(int(std::max(0.0, kMostMs - (NowMs() - t0))));
            {
                std::lock_guard lk(m_);
                if (!gpuHold_) return;
                gpuHold_ = false;
            }
            cv_.notify_all();
            Log("JPEG / JPEG 2000 read-ahead: no longer held, the GPU decoder %s",
                st == nvj2k::State::Ready ? "is ready" : st == nvj2k::State::Unavailable ? "is unavailable" : "has not started in 3 s");
        });
    }
}

void Loader::SetGpuDecode(bool on)
{
    gpuDecode_ = on;
    if (!on) EndGpuHold();
}

void Loader::EndGpuHold()
{
    {
        std::lock_guard lk(m_);
        if (!gpuHold_) return;
        gpuHold_ = false;
    }
    cv_.notify_all();
}

void Loader::FirstFramePainted()
{
    {
        std::lock_guard lk(m_);
        painted_ = true;
    }
    cv_.notify_all();
}

void Loader::SetDeviceReady()
{
    {
        std::lock_guard lk(deviceMutex_);
        deviceReady_ = true;
    }
    deviceCv_.notify_all();
    { std::lock_guard lk(m_); }  // (a worker between its pick and its wait sees it: pick reads it under m_)
    cv_.notify_all();            // the images decoded before it go onto the GPU (pick's uploads)
}

void Loader::Request(const std::vector<std::wstring>& wanted, size_t nearEnd)
{
    std::vector<GpuImagePtr> left;  // on the GPU, no longer near the image on screen
    {
        std::lock_guard lk(m_);
        wanted_.clear();
        wantedSet_.clear();
        size_t nearCount = 0;
        for (size_t i = 0; i < wanted.size(); ++i) {
            const std::wstring& p = wanted[i];
            std::wstring k = Key(p);
            if (!wantedSet_.insert(k).second) continue;
            if (i < nearEnd) ++nearCount;
            wanted_.push_back(k);
            auto& e = entries_[k];
            if (!e) {
                e = std::make_shared<CacheEntry>();
                e->path = p;
            }
            // (one too large to prefetch, left while it decodes: it does not go on as a neighbour, seconds on every core
            // beside the image that is on screen now, but is decoded when it is shown again, as if it had never begun)
            e->cancel = wanted_.size() > 1 && e->inFlight && e->onlyShown;
        }
        near_ = nearCount;
        // A page being decoded in the background that has come near (a slow decode on a quarter of the threads): read
        // again at once, as a near one, in a fresh entry; the background decode finishes into the old one, let go.
        for (size_t i = 0; i < near_; ++i) {
            EntryPtr& e = entries_[wanted_[i]];
            if (e->inFlight && e->bgJob) {
                e->cancel = true;
                auto fresh = std::make_shared<CacheEntry>();
                fresh->path = e->path;
                e = std::move(fresh);
            }
        }
        bgNext_ = near_;
        bgOneFile_ = false;
        if (near_ < wanted_.size()) {  // a file's pages in the background: when they are all decoded (pick's log)
            std::wstring file = SourceFile(wanted_[near_]);
            if (file != bgFile_) {
                bgFile_ = std::move(file);
                bgStart_ = NowMs();
                bgLogged_ = false;
            }
            const std::wstring& f = bgFile_;
            bgOneFile_ = std::all_of(wanted_.begin() + ptrdiff_t(near_), wanted_.end(), [&](const std::wstring& k) {
                return k.size() >= f.size() && !k.compare(0, f.size(), f) && (k.size() == f.size() || k[f.size()] == L'|');
            });
        }
        // A page gone back into the background gives its GPU textures up (the window keeps the one it shows): the video
        // memory holds the pages near the one on screen, not the whole file.
        for (size_t i = near_; i < wanted_.size(); ++i) {
            CacheEntry& e = *entries_[wanted_[i]];
            if (e.gpu && e.done && !e.inFlight && !e.uploading) {
                e.gpu.reset();
                e.uploadTried = false;
            }
        }
        // Cancel decodes nobody wants any more (only cooperative decoders react).
        for (auto& [k, e] : entries_)
            if (!wantedSet_.count(k)) {
                if (e->inFlight) e->cancel = true;
                else if (e->gpu && !e->uploading) left.push_back(e->gpu);
            }
        EvictLocked();
    }
    if (!left.empty()) renderer_->TrimStreamed(std::move(left));
    cv_.notify_all();
}

bool Loader::BackgroundFitsLocked(const CacheEntry& e) const
{
    const auto it = pageBytes_.find(Key(SourceFile(e.path)));
    if (it == pageBytes_.end()) return true;  // (none decoded yet: the one on screen is, as a rule)
    const uint64_t limit = BudgetNow(evictTotal_) / 10 * 9;
    // The background being pages of one file: all of them as large as its largest decoded, and on the GPU too, beside
    // the near entries, fit without adding them up one by one (a few thousand, for each page picked).
    if (bgOneFile_) {
        uint64_t nearBytes = 0;
        for (size_t i = 0; i < near_ && i < wanted_.size(); ++i)
            if (const auto x = entries_.find(wanted_[i]); x != entries_.end()) nearBytes += x->second->Bytes();
        if (nearBytes + uint64_t(wanted_.size() - near_ + backgroundBusy_ + 1) * it->second * 2 <= limit) return true;
    }
    // What is wanted: the rest goes first when the budget is exceeded (EvictLocked).
    uint64_t used = 0;
    for (const std::wstring& k : wanted_)
        if (const auto x = entries_.find(k); x != entries_.end()) used += x->second->Bytes();
    return used + uint64_t(backgroundBusy_ + 1) * it->second <= limit;
}

EntryPtr Loader::Get(const std::wstring& path)
{
    std::lock_guard lk(m_);
    auto it = entries_.find(Key(path));
    return it != entries_.end() && it->second->done && !it->second->uploading ? it->second : nullptr;
}

int Loader::ImageFor(const std::wstring& path, ImagePtr& img)
{
    std::lock_guard lk(m_);
    const std::wstring k = Key(path);
    const auto it = entries_.find(k);
    if (it == entries_.end()) return 0;
    const CacheEntry& e = *it->second;
    if (e.done) {
        if (!e.image || !e.image->statsValid) return 0;
        img = e.image;
        return 1;
    }
    return wantedSet_.count(k) && !e.deferred ? -1 : 0;
}

EntryPtr Loader::WaitFor(const std::wstring& path, double timeoutMs, bool previewIsEnough)
{
    std::unique_lock lk(m_);
    const std::wstring k = Key(path);
    auto ready = [&] {
        auto it = entries_.find(k);
        return it != entries_.end() && (it->second->done || (previewIsEnough && it->second->preview));
    };
    doneCv_.wait_for(lk, std::chrono::microseconds(int64_t(timeoutMs * 1000)), ready);
    return ready() ? entries_.find(k)->second : nullptr;
}

EntryPtr Loader::GetShowable(const std::wstring& path)
{
    std::lock_guard lk(m_);
    auto it = entries_.find(Key(path));
    return it != entries_.end() && ((it->second->done && !it->second->uploading) || it->second->preview) ? it->second : nullptr;
}

EntryState Loader::State(const EntryPtr& e) const
{
    if (!e) return {};
    std::lock_guard lk(m_);
    return {e->image, e->preview, e->gpu, e->previewGpu, e->error, e->done, e->uploading};
}

ImagePtr Loader::ImageOf(const EntryPtr& e) const
{
    if (!e) return nullptr;
    std::lock_guard lk(m_);
    return e->image;
}

void Loader::Evict(const std::wstring& path)
{
    std::lock_guard lk(m_);
    auto it = entries_.find(Key(path));
    if (it != entries_.end() && !it->second->inFlight) entries_.erase(it);
}

namespace {
// Images the Bayer option changes: FITS (a frame of it may be a Bayer one).
bool BayerMatters(const ImagePtr& img) { return img && img->format.rfind("FITS", 0) == 0; }
// Images the bands option changes: multi-band TIFF pages.
bool BandsMatter(const ImagePtr& img) { return img && img->bandCount > 1; }
// ... and band maths, or the way complex samples are shown: any TIFF page either is for.
bool MathMatters(const ImagePtr& img) { return img && (img->bandCount > 1 || img->mathBands || img->complexSamples); }
// Images the lens option changes: camera RAWs developed from the sensor's values (not their embedded pictures).
bool LensMatters(const ImagePtr& img)
{
    if (!img || img->decoder.rfind("LibRaw", 0) != 0) return false;
    for (const char* not_ : {"preview", "thumbnail", "half-size", "embedded picture"})
        if (img->decoder.find(not_) != std::string::npos) return false;
    return true;
}
// Images the camera colour option changes: camera RAWs developed on the GPU (those LibRaw develops keep its colour).
bool GainMapMatters(const ImagePtr& img) { return img && img->gainMap; }
bool ColorMatters(const ImagePtr& img) { return img && (img->decoder == "LibRaw (GPU Bayer)" || img->decoder == "LibRaw (GPU X-Trans)"); }
// A camera RAW shown as the camera's embedded picture (Settings > Develop RAW files off): decoded again once it is to be
// developed. A developed one is kept when the option goes off.
bool EmbeddedRaw(const ImagePtr& img) { return img && img->decoder == "LibRaw (embedded picture)"; }
} // namespace

bool Loader::WantsDevelopLocked(const CacheEntry& e) const
{
    return rawDevelop_ || std::find(developKeys_.begin(), developKeys_.end(), Key(e.path)) != developKeys_.end();
}

void Loader::SetRawDevelop(bool on)
{
    {
        std::lock_guard lk(m_);
        if (on == rawDevelop_) return;
        rawDevelop_ = on;
        // Off: what is developed stays (the RAWs after it show their embedded picture). On: the embedded pictures go.
        if (on) {
            for (auto it = entries_.begin(); it != entries_.end();) {
                CacheEntry& e = *it->second;
                if (!EmbeddedRaw(e.image)) { ++it; continue; }
                if (!e.inFlight) { it = entries_.erase(it); continue; }
                e.done = false;  // still uploading: dropped when that ends (Worker)
                ++it;
            }
        }
    }
    cv_.notify_all();
}

void Loader::DevelopRaw(const std::wstring& path)
{
    {
        std::lock_guard lk(m_);
        const std::wstring k = Key(path);
        if (std::find(developKeys_.begin(), developKeys_.end(), k) == developKeys_.end()) developKeys_.push_back(k);
        auto it = entries_.find(k);
        if (it != entries_.end()) {
            if (!it->second->inFlight) entries_.erase(it);
            else it->second->done = false;  // decoding or uploading: decoded again when that ends (Worker)
        }
    }
    cv_.notify_all();
}

bool Loader::WantsWholeLocked(const CacheEntry& e) const
{
    return std::find(wholeKeys_.begin(), wholeKeys_.end(), Key(e.path)) != wholeKeys_.end();
}

void Loader::DecodeWhole(const std::wstring& path)
{
    {
        std::lock_guard lk(m_);
        const std::wstring k = Key(path);
        if (std::find(wholeKeys_.begin(), wholeKeys_.end(), k) != wholeKeys_.end()) return;  // under way
        wholeKeys_.push_back(k);
        auto it = entries_.find(k);
        if (it != entries_.end()) {
            if (!it->second->inFlight) entries_.erase(it);
            else it->second->done = false;  // still going onto the GPU: decoded again when that ends (Worker)
        }
    }
    cv_.notify_all();
}

void Loader::SetBayer(int bayer)
{
    {
        std::lock_guard lk(m_);
        if (bayer == bayer_) return;
        bayer_ = bayer;
        ++gen_;
        for (auto it = entries_.begin(); it != entries_.end();) {
            CacheEntry& e = *it->second;
            if (!BayerMatters(e.image)) { ++it; continue; }
            if (!e.inFlight) { it = entries_.erase(it); continue; }
            e.done = false;  // still uploading: dropped when that ends (Worker)
            ++it;
        }
    }
    cv_.notify_all();
}

void Loader::SetBands(uint32_t bands)
{
    {
        std::lock_guard lk(m_);
        if (bands == bands_) return;
        const bool math = (bands_ | bands) >> 24 != 0;
        bands_ = bands;
        ++gen_;
        DropLocked(math ? MathMatters : BandsMatter);
    }
    cv_.notify_all();
}

void Loader::DropLocked(bool (*matters)(const ImagePtr&))
{
    for (auto it = entries_.begin(); it != entries_.end();) {
        CacheEntry& e = *it->second;
        if (!matters(e.image)) { ++it; continue; }
        if (!e.inFlight) { it = entries_.erase(it); continue; }
        e.done = false;  // still uploading: dropped when that ends (Worker)
        ++it;
    }
}

void Loader::SetLens(bool on)
{
    {
        std::lock_guard lk(m_);
        if (on == lens_) return;
        lens_ = on;
        DropLocked(LensMatters);
    }
    cv_.notify_all();
}

void Loader::SetCameraColor(bool on)
{
    {
        std::lock_guard lk(m_);
        if (on == cameraColor_) return;
        cameraColor_ = on;
        DropLocked(ColorMatters);
    }
    cv_.notify_all();
}

void Loader::SetGainMapOutput(float headroom, float whiteNits)
{
    {
        std::lock_guard lk(m_);
        if (headroom == hdrHeadroom_ && whiteNits == hdrWhite_) return;
        hdrHeadroom_ = headroom;
        hdrWhite_ = whiteNits;
        DropLocked(GainMapMatters);
    }
    cv_.notify_all();
}

void Loader::Rename(const std::wstring& from, const std::wstring& to)
{
    std::lock_guard lk(m_);
    const std::wstring key = Key(from), pages = key + L"|";
    std::vector<EntryPtr> moved;
    for (auto it = entries_.begin(); it != entries_.end();) {
        const bool mine = it->first == key || it->first.rfind(pages, 0) == 0;
        if (!mine || it->second->inFlight) {
            ++it;
            continue;
        }
        uint32_t page = 0;
        SourceFile(it->second->path, &page);
        it->second->path = PageSource(to, page);
        moved.push_back(it->second);
        it = entries_.erase(it);
    }
    for (const EntryPtr& e : moved) entries_[Key(e->path)] = e;
    if (std::find(developKeys_.begin(), developKeys_.end(), key) != developKeys_.end()) developKeys_.push_back(Key(to));
}

uint64_t Loader::CachedBytes()
{
    std::lock_guard lk(m_);
    uint64_t total = 0;
    for (auto& [k, e] : entries_) total += e->Bytes();
    return total;
}

size_t Loader::CachedCount()
{
    std::lock_guard lk(m_);
    size_t n = 0;
    for (auto& [k, e] : entries_) n += e->done && e->image ? 1 : 0;
    return n;
}

uint64_t Loader::BudgetNow(uint64_t cached) const
{
    // On a computer with little memory left, as much as leaves the same again free.
    const uint64_t set = budget_;
    return std::min(set ? set : uint64_t(3) << 30, std::max((FreeMemory() + cached) / 2, uint64_t(256) << 20));
}

void Loader::EvictLocked()
{
    uint64_t total = 0;
    for (auto& [k, e] : entries_) total += e->Bytes();
    const uint64_t budget = BudgetNow(total);
    // Unwanted finished entries go first (oldest map order is arbitrary but fine); then the least
    // important wanted ones, never the current image (wanted_[0]).
    for (auto it = entries_.begin(); it != entries_.end() && total > budget;) {
        auto& e = it->second;
        if (!e->inFlight && !wantedSet_.count(it->first)) {
            total -= e->Bytes();
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
    // Drop unwanted error/empty entries regardless of budget.
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (!it->second->inFlight && !it->second->done && !wantedSet_.count(it->first))
            it = entries_.erase(it);
        else
            ++it;
    }
    for (size_t i = wanted_.size(); i-- > 1 && total > budget;) {
        auto it = entries_.find(wanted_[i]);
        if (it != entries_.end() && it->second->done && !it->second->inFlight) {
            total -= it->second->Bytes();
            entries_.erase(it);
        }
    }
    evictTotal_ = total;
}

GpuImagePtr Loader::EnsureGpu(const EntryPtr& e, bool preview, bool ahead)
{
    if (!e || !deviceReady_) return nullptr;
    if (!ahead) e->windowWaits = true;   // (a worker's upload of it, waiting for the image on screen, ends at once)
    std::lock_guard ul(e->uploadMutex);  // one upload per entry, whoever asks first
    if (!ahead) e->windowWaits = false;
    ImagePtr img;
    {
        std::lock_guard lk(m_);
        if (GpuImagePtr g = preview ? e->previewGpu : e->gpu) return g;
        img = preview ? e->preview : e->image;
    }
    if (!img) return nullptr;
    std::string err;
    // A neighbour's upload goes on past the video memory budget while it is one (UploadAhead): a sixteenth of the memory
    // budget, which counts what is on the GPU too, so that five of them do not push each other out.
    UploadAhead beyond;
    {
        std::lock_guard lk(m_);
        beyond.most = BudgetNow(evictTotal_) / 16;
    }
    if (ahead)
        beyond.still = [&, k = Key(e->path)] {
            std::lock_guard lk(m_);
            return !e->windowWaits && !stop_ && !wanted_.empty() && wanted_[0] != k && wantedSet_.count(k) != 0;
        };
    const double t0 = NowMs();
    GpuImagePtr g = renderer_->Upload(*img, err, false, &beyond);
    if (!preview) img->uploadMs = NowMs() - t0;
    Log("upload %s%s: %.1f ms %s", WideToUtf8(FileNameOf(e->path)).c_str(), preview ? " (preview)" : "", NowMs() - t0, err.c_str());
    std::lock_guard lk(m_);
    (preview ? e->previewGpu : e->gpu) = g;
    return g;
}

GpuImagePtr Loader::GpuOf(const EntryPtr& e, bool& coming)
{
    std::lock_guard lk(m_);
    coming = !e->gpu && (e->inFlight || !e->uploadTried) && wantedSet_.count(Key(e->path)) != 0;
    return e->gpu;
}

bool Loader::LoadProgress(const std::wstring& path, double& at, double& upTo, bool& known, const wchar_t*& stage, double& ms)
{
    std::lock_guard lk(m_);
    const auto it = entries_.find(Key(path));
    if (it == entries_.end() || !it->second->inFlight) return false;
    const CacheEntry& e = *it->second;
    e.progress.Read(at, upTo, known);
    stage = e.progress.Label();
    ms = NowMs() - e.started;
    return true;
}

std::shared_ptr<const StretchStats> Loader::Stretch(const EntryPtr& e)
{
    std::lock_guard lk(m_);
    return e ? e->stretch : nullptr;
}

void Loader::KeepStretch(const EntryPtr& e, const ImagePtr& of, const StretchStats& s)
{
    std::lock_guard lk(m_);
    if (e && !e->stretch && e->image == of) e->stretch = std::make_shared<const StretchStats>(s);
}

void Loader::MeasureStretchAhead(const EntryPtr& e)
{
    ImagePtr img;
    GpuImagePtr gpu;
    {
        std::lock_guard lk(m_);
        if (!e->image || e->stretch) return;
        img = e->image;
        gpu = e->gpu;
    }
    // Only an image whose min / max the decoder found (ComputeStats): MeasureStretch then only reads it, as the window
    // may meanwhile (any other is measured when it is shown). A colour picture is stretched only with one channel shown
    // by itself (App::ShownStretch): measured then; a colour FITS picture now, for the auto colour it opens with.
    const bool colour = stretchColor_.load() && LinearColorImage(*img);
    if (!img->statsValid || img->IsRawBayer() ||
        (!colour && (StretchChannels(*img) != 1 || !(AstroImage(*img) ? stretchAstro_.load() : stretchOthers_.load()))))
        return;
    const std::string name = WideToUtf8(FileNameOf(e->path));
    StretchStats s;
    bool counted = false;
    if (gpu && img->type != PixelType::F32) {
        const double t0 = NowMs();
        std::vector<uint32_t> counts;
        std::string err;
        if (renderer_->CountValues(*gpu, StretchChannels(*img), counts, err)) {
            s = StretchFromCounts(*img, counts.data());
            s.ms = NowMs() - t0;
            counted = true;
        } else {
            Log("stretch of %s: not counted on the GPU (%s), on the CPU", name.c_str(), err.c_str());
        }
    }
    if (!counted) s = MeasureStretch(*img);
    if (counted && checkStretch_) {
        const StretchStats cpu = MeasureStretch(*img);
        Log("stretch check %s: the GPU's %s the CPU's (median %.17g / %.17g, MADN %.17g / %.17g; %.1f / %.1f ms)", name.c_str(),
            SameStretch(s, cpu) ? "are" : "DIFFER FROM", s.median[0], cpu.median[0], s.madn[0], cpu.madn[0], s.ms, cpu.ms);
    }
    {
        std::lock_guard lk(m_);
        if (e->stretch || e->image != img) return;  // the window measured it first, or it was decoded again
        e->stretch = std::make_shared<const StretchStats>(s);
    }
    Log("stretch of %s ahead: median %.6g, MADN %.6g, in %.1f ms on the %s", name.c_str(), s.median[0], s.madn[0], s.ms,
        s.gpu ? "GPU" : "CPU");
}

bool Loader::WaitDevice()
{
    std::unique_lock lk(deviceMutex_);
    deviceCv_.wait(lk, [&] { return deviceReady_.load() || stop_; });
    return deviceReady_.load();
}

void Loader::Worker()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    for (;;) {
        SetThreadLimit(0);  // (a background job's, below)
        SetThreadBackground(false);  // (a neighbour's, below)
        EntryPtr job;
        bool isCurrent = false, background = false, upload = false;
        uint64_t pageBytes = 0;  // a page of this file decoded before: its bytes (0: none)
        uint64_t budget = 0;
        int bayer = 0;
        uint32_t bands = 0;
        bool whole = false;
        {
            std::unique_lock lk(m_);
            // The first wanted entry not yet decoded; a deferred one only when it is the image on screen, a JPEG or
            // JPEG 2000 neighbour not while it waits for the GPU decoder (gpuHold_), but for a later page of a file once
            // the window's first frame is painted (a DICOM frame: the CPU takes it). A background one (a page past near_)
            // while fewer than a quarter of the threads decode those and it fits the budget. Or a near one decoded in the
            // background, to go onto the GPU. The background is looked through from past the last page taken (bgNext_),
            // round to its start: its first pages are decoded, as a rule.
            auto pick = [&] {
                const bool painted = painted_;
                bool bgPending = false;  // a background page not decoded yet
                const size_t n = wanted_.size(), bgCount = n > near_ ? n - near_ : 0;
                if (bgNext_ < near_ || bgNext_ >= n) bgNext_ = near_;
                for (size_t s = 0; s < n; ++s) {
                    const size_t i = s < near_ ? s : near_ + (bgNext_ - near_ + (s - near_)) % bgCount;
                    auto it = entries_.find(wanted_[i]);
                    if (it == entries_.end() || it->second->inFlight) {
                        bgPending |= i >= near_;
                        continue;
                    }
                    CacheEntry& e = *it->second;
                    const bool bg = i >= near_;
                    if (!e.done) {
                        if (i != 0 && e.deferred) continue;
                        bgPending |= bg;
                        if (bg) {
                            // The rest is further away: wait for a worker, or for room in the budget. As many at once
                            // as a quarter of the threads (on four cores one: the others stay with the near ones).
                            const int most = std::clamp(int(MaxThreads()) / 4, 1, std::max(1, workers_ - 1));
                            if (backgroundBusy_ >= most || !BackgroundFitsLocked(e)) return false;
                        } else if (i != 0 && gpuHold_ && IsGpuDecodeName(SourceFile(e.path)) &&
                                   !(painted && e.path.find(L'|') != std::wstring::npos)) {
                            continue;
                        }
                        job = it->second;
                        isCurrent = i == 0;
                        background = bg;
                        if (bg) bgNext_ = i + 1;
                        return true;
                    }
                    if (!bg && e.image && !e.gpu && !e.uploadTried && !e.uploading && deviceReady_) {
                        job = it->second;
                        upload = true;
                        isCurrent = i == 0;
                        return true;
                    }
                }
                if (!bgLogged_ && near_ < wanted_.size() && !bgPending) {
                    bgLogged_ = true;
                    Log("read ahead: the %zu pages wanted of %s decoded in %.0f ms", wanted_.size() - near_,
                        WideToUtf8(FileNameOf(bgFile_)).c_str(), NowMs() - bgStart_);
                }
                return false;
            };
            cv_.wait(lk, [&] { return stop_ || pick(); });
            if (stop_) return;
            job->inFlight = true;
            if (upload) {
                job->uploadTried = true;
            } else {
                job->uploadTried = false;
                if (background) {
                    ++backgroundBusy_;
                    job->bgJob = true;
                }
                if (const auto pb = pageBytes_.find(Key(SourceFile(job->path))); pb != pageBytes_.end()) pageBytes = pb->second;
            }
        }
        if (upload) {  // a page decoded in the background (or before the GPU device) has come near: onto the GPU
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            SetThreadBackground(!isCurrent);  // a neighbour's pyramid on the background pool (below)
            EnsureGpu(job, false, true);
            MeasureStretchAhead(job);  // (its auto stretch, on the GPU now)
            {
                std::lock_guard lk(m_);
                job->inFlight = false;
                EvictLocked();
            }
            cv_.notify_all();
            continue;
        }
        {
            std::lock_guard lk(m_);
            job->started = NowMs();
            job->onlyShown = false;
            job->gen = gen_;
            bayer = bayer_;
            bands = bands_;
            job->lens = lens_;
            job->cameraColor = cameraColor_;
            job->hdrHeadroom = hdrHeadroom_;
            job->hdrWhite = hdrWhite_;
            job->rawDevelop = WantsDevelopLocked(*job);
            whole = WantsWholeLocked(*job);
            job->progress.Stage(L"Reading", 0, 0.15);
            uint64_t cached = 0;
            for (const auto& [k, e] : entries_) cached += e->Bytes();
            budget = BudgetNow(cached);
        }
        // Prefetch decodes run below normal priority so they never steal time from the image on screen; the background
        // ones lower still, below the near ones, and on half the threads at most (the codecs' own pools run at normal
        // priority; pick lets a quarter of the threads take background jobs at once, so on four cores one, on two).
        SetThreadPriority(GetCurrentThread(), isCurrent    ? THREAD_PRIORITY_ABOVE_NORMAL
                                              : background ? THREAD_PRIORITY_LOWEST
                                                           : THREAD_PRIORITY_BELOW_NORMAL);
        if (background) SetThreadLimit(std::max(1u, MaxThreads() / 2));
        // Their ParallelFor work on the background pool, below normal priority too: the image on screen's decode,
        // pyramid and upload take the cores from it. (On the one pool, a neighbour's decode had every pool thread until
        // it was done, and the pyramid of the image on screen was left to its own thread.) Codecs' own thread pools
        // (OpenJPEG, dav1d ...) still run at normal priority.
        SetThreadBackground(!isCurrent);
        uint32_t page = 0;
        const std::wstring file = SourceFile(job->path, &page), name = FileNameOf(file);
        // The image on screen, a JPEG: the iGPU's JPEG engine kept for it while its file is read and decoded (a
        // neighbour's smaller file, read sooner, would otherwise take the engine first).
        igpu::ScreenClaim screenClaim(isCurrent && gpuDecode_ && igpu_ && IsGpuDecodeName(file) && !IsJpeg2000Name(file));
        avifgpu::ScreenClaim avifClaim(isCurrent && gpuDecode_ && igpu_ && IsAvifName(file));  // (the same for its AV1 decoder)
        heifgpu::ScreenClaim heifClaim(isCurrent && gpuDecode_ && igpu_ && IsHeifName(file));  // (and its HEVC decoder)
        // A neighbour whose decoded pixels would take over a quarter of the cache budget is not prefetched: it would
        // double the memory of a huge image on screen (its file and pixels next to the current ones) and compete with
        // its upload. It decodes when it is shown. (A page: the file's estimate, or the largest of its pages decoded.)
        if (!isCurrent) {
            const uint64_t estimate = std::max(pageBytes, EstimateDecodedBytes(file));
            if (estimate > budget / 4) {
                if (estimate == kDecodedWhenShown)
                    Log("prefetch %s deferred: a large SVG is drawn when it is shown", WideToUtf8(FileNameOf(job->path)).c_str());
                else
                    Log("prefetch %s deferred: would decode to %.0f MB, over a quarter of the %.0f MB budget",
                        WideToUtf8(FileNameOf(job->path)).c_str(), double(estimate) / (1 << 20), double(budget) / (1 << 20));
                {
                    std::lock_guard lk(m_);
                    job->deferred = true;
                    job->inFlight = false;
                    if (background) {
                        --backgroundBusy_;
                        job->bgJob = false;
                    }
                }
                cv_.notify_all();
                continue;
            }
        }
        DecodeOptions opt;
        opt.cancel = &job->cancel;
        opt.page = page;
        opt.bayer = bayer;
        opt.bands = bands;
        opt.lensCorrection = job->lens;
        opt.cameraColor = job->cameraColor;
        opt.sourcePath = file;  // (a map's sidecars)
        opt.tilesWhenLarge = !whole;
        opt.tilesFromFile = true;
        opt.viewBudget = &budget_;
        opt.hdrHeadroom = job->hdrHeadroom;
        opt.hdrWhiteNits = job->hdrWhite;
        opt.progress = &job->progress;
        // A picture to show until the whole image is there.
        const auto showPreview = [&](const ImagePtr& pv, double since) {
            Log("preview %s: 1/%.2g %ux%u in %.1f ms", WideToUtf8(FileNameOf(job->path)).c_str(), pv->scale, pv->width, pv->height, NowMs() - since);
            {
                std::lock_guard lk(m_);
                job->preview = pv;
            }
            doneCv_.notify_all();
            if (notify_) PostMessageW(notify_, message_, 0, 0);
        };
        std::string err;
        const double t0 = NowMs();
        ImagePtr img;
        FileBytes data;
        const bool dicom = IsDicomName(name), comic = IsComicName(name);
        uint32_t pages = 0;
        if (page > 0 || dicom || comic) {
            // A later page of a multi-page file: mapped, so a stack of many pages is never read whole for each one
            // (libtiff reads that page's directory and strips). A DICOM file's first frame too: a tomosynthesis
            // series of a few hundred MB is read only as far as that frame's fragments. So is a comic book's first page.
            MappedFile map(file);
            job->progress.Stage(L"Decoding", 0, 0.95);
            if (dicom || comic) {  // its frames are JPEG 2000 or JPEG: routed as those files are (below)
                const gpuload::Reading load = gpuload::Current();
                if (!gpuDecode_ || gpuload::PreferCpu(load)) opt.j2kPath = opt.jpegPath = CpuGpu::ForceCpu;
                if (comic && (background || opt.jpegPath == CpuGpu::ForceCpu)) opt.rawPath = opt.jxlPath = opt.avifPath = CpuGpu::ForceCpu;
                opt.igpu = igpu_;
                opt.gpuWait = isCurrent;
                // A background frame to a GPU decoder that is free now, else the CPU: the GPU and the CPU take the
                // frames side by side (i9-14900HX, RTX 4060 Laptop: the 101 background frames of a 1996x2457 JPEG 2000
                // tomosynthesis in 2.2 s against 2.8 opened at launch, 1.7 against 2.5 with the GPU up). The frame on
                // screen waits at most for the one frame a GPU is on (the iGPU's JPEG engine not even that: it is kept
                // for it). The JPEG decoders' size rules keep small JPEG frames on the CPU, faster there; a small
                // JPEG 2000 frame is no slower on nvJPEG2000 (64x64 3.3 ms against 3.6).
                opt.gpuIfFree = background;
                opt.wantWhy = gpuDecode_ && nvj2k::GetState() != nvj2k::State::Unavailable;
            } else {  // a TIFF's JPEG or JPEG 2000 tiles: the GPUs share them as they do the first page's (below)
                if (background || !gpuDecode_ || gpuload::PreferCpu(gpuload::Current())) opt.j2kPath = opt.jpegPath = CpuGpu::ForceCpu;
                opt.igpu = igpu_;
            }
            if (!map.data) err = "cannot open the file";
            else {
                const double readMs = NowMs() - t0;
                if (!dicom && !comic && isCurrent && !whole && !job->preview && WantsTiffPreview(map.data, map.size, page, 2048)) {
                    std::string perr;
                    if (ImagePtr pv = DecodePreview(map.data, map.size, name, 2048, perr, opt)) {
                        TakeXmp(*pv, map.data, map.size, file, name);
                        TakeIcc(*pv, map.data, map.size, name, page);
                        showPreview(pv, t0);
                    }
                }
                img = DecodeMemory(map.data, map.size, name, err, opt);
                if (img) {
                    img->readMs = readMs;
                    img->fileBytes = map.size;
                    TakeXmp(*img, map.data, map.size, file, name);
                    if (!comic) TakeIcc(*img, map.data, map.size, name, page);  // (a comic book's page comes with its own)
                } else if (comic) {
                    pages = ComicPageCount(map.data, map.size, file);
                }
            }
        } else if (data.Open(file, err, &job->progress, &budget_, &job->cancel)) {
            const double readMs = NowMs() - t0;
            if (isCurrent && data.size() > 4 && data.data()[0] == 0xFF && data.data()[1] == 0xD8 &&
                JpegWholeBytes(data.data(), data.size()) > budget / 4) {  // (deferred as a neighbour, above)
                std::lock_guard lk(m_);
                job->onlyShown = true;
                if (wanted_.empty() || wanted_[0] != Key(job->path)) job->cancel = true;  // left while it was read
            }
            job->progress.Stage(L"Decoding", data.Mapped() ? 0 : 0.15, 0.95);  // (the decoders do not say how far they are, but TIFF's)
            // The XMP comes with the image (rating, point tags, an adjustment kept there): from the bytes read.
            Image xmpOf;
            TakeXmp(xmpOf, data.data(), data.size(), file, name);
            TakeIcc(xmpOf, data.data(), data.size(), name, 0);
            const bool isJ2k = IsJpeg2000Data(data.data(), data.size());
            // JPEG 2000, JPEG and X-Trans RAW on the CPU when GPU decoding is off, or while other programs keep the GPU
            // busy and the CPU is less loaded. Set for every file: a name.jph.gz only turns out to be JPEG 2000 after
            // inflating.
            const bool gpuDecode = gpuDecode_;
            const gpuload::Reading load = gpuload::Current();
            const bool cpuRoute = background || !gpuDecode || gpuload::PreferCpu(load);
            if (cpuRoute) opt.j2kPath = opt.jpegPath = opt.rawPath = opt.jxlPath = opt.avifPath = CpuGpu::ForceCpu;
            opt.igpu = igpu_;
            opt.gpuWait = isCurrent;  // a read-ahead does not queue behind another file on the GPU: the CPU takes it
            opt.wantWhy = gpuDecode && nvj2k::GetState() != nvj2k::State::Unavailable;  // for the info panel
            if (isJ2k && !gpuDecode) Log("J2K route CPU: GPU decode off");
            else if (isJ2k && load.valid)
                Log("J2K route %s: GPU %d%%, CPU %d%% (other processes)", cpuRoute ? "CPU" : "GPU", load.gpu, load.cpu);
            // Progressive preview for the image on screen: a JPEG 2000 reduced-resolution decode while the
            // GPU decoder is cold or busy (a small fraction of the work, identical at fit zoom), the DC
            // scans of a large progressive JPEG, or the embedded JPEG preview of a camera RAW file. Not for an
            // HTJ2K the iGPU's hybrid takes: that has all of it about as soon (67 MP in 30 ms on a UHD Graphics).
            const bool j2kPreview = isJ2k && (cpuRoute || nvj2k::GetState() != nvj2k::State::Ready) &&
                                    !(!cpuRoute && igpu_ && Jpeg2000ForIgpu(data.data(), data.size()));
            const bool rawPreview = IsRawData(data.data(), data.size(), name);
            const bool isTiff = DetectFormat(data.data(), data.size(), ExtensionOf(name)) == FileFormat::TIFF;
            // Settings > Develop RAW files off: the camera's own embedded picture is the image (no development, neighbours too).
            // A RAW without a usable one (none, or a small icon) is developed as before.
            if (rawPreview && !job->rawDevelop) {
                std::string perr;
                if (ImagePtr pv = DecodePreview(data.data(), data.size(), name, 0, perr)) {
                    pv->isPreview = false;
                    pv->scale = 1.0;
                    pv->fullWidth = pv->fullHeight = 0;
                    pv->decoder = "LibRaw (embedded picture)";  // (decoderWhy says why the CPU decoded a file: not this)
                    img = pv;
                    Log("embedded picture %s: %ux%u in %.1f ms", WideToUtf8(FileNameOf(job->path)).c_str(), pv->width, pv->height, NowMs() - t0);
                }
            }
            // A RAW being developed has its embedded picture first wherever it is in the list: moved to while it
            // develops, it shows that picture until the develop is ready.
            if (!img && (isCurrent || (rawPreview && job->rawDevelop)) && !job->preview &&
                (j2kPreview || rawPreview || WantsJpegPreview(data.data(), data.size()) || (isTiff && !whole && WantsTiffPreview(data.data(), data.size(), 0, 2048)))) {
                std::string perr;
                ImagePtr pv = DecodePreview(data.data(), data.size(), name, 2048, perr, opt);
                if (pv) {
                    pv->xmp = xmpOf.xmp;
                    pv->xmpRead = true;
                    pv->xmpSidecar = xmpOf.xmpSidecar;
                    pv->xmpSidecarLater = xmpOf.xmpSidecarLater;
                    CopyIcc(*pv, xmpOf);
                    showPreview(pv, t0);
                }
            }
            // A large lossy or recompressed JPEG XL gives its 1/8 picture from the one decode.
            const std::function<void(const ImagePtr&)> jxlPreview = [&](const ImagePtr& pv) {
                pv->xmp = xmpOf.xmp;
                pv->xmpRead = true;
                pv->xmpSidecar = xmpOf.xmpSidecar;
                pv->xmpSidecarLater = xmpOf.xmpSidecarLater;
                CopyIcc(*pv, xmpOf);
                showPreview(pv, t0);
            };
            if (isCurrent && !job->preview) opt.preview = &jxlPreview;
            if (!img) img = DecodeMemory(data.data(), data.size(), name, err, opt);
            if (img) {
                img->readMs = readMs;
                img->fileBytes = data.size();
                img->xmp = std::move(xmpOf.xmp);
                img->xmpRead = true;
                img->xmpSidecar = xmpOf.xmpSidecar;
                img->xmpSidecarLater = xmpOf.xmpSidecarLater;
                img->icc = std::move(xmpOf.icc);
                img->exifSpace = xmpOf.exifSpace;
                img->focus = xmpOf.focus;
                if ((isJ2k || img->format == "JPEG") && cpuRoute && img->decoderWhy.empty() && !IsGpuJpegDecoder(img->decoder))
                    img->decoderWhy = !gpuDecode ? "the GPU codec is off in Settings"
                                                 : Format("other programs kept the GPU busy (GPU %d%%, CPU %d%%)", load.gpu, load.cpu);
            }
            data.Clear();
        }
        if (img) Log("decoded %s: read %.1f inflate %.1f decode %.1f (total %.1f ms) [%s%s%s]%s", WideToUtf8(FileNameOf(job->path)).c_str(),
                     img->readMs, img->inflateMs, img->decodeMs, NowMs() - t0, img->decoder.c_str(),
                     img->decoderWhy.empty() ? "" : ": ", img->decoderWhy.c_str(), background ? " in the background" : "");
        // Publish the CPU image first (the window can show it before the GPU device exists), then upload.
        bool stale = false;
        {
            std::lock_guard lk(m_);
            // decoded with a Bayer, lens or camera colour option no longer in force, or the embedded picture of a RAW
            // now to be developed (or Redevelop RAW given while it decoded)
            stale = (job->gen != gen_ && (BayerMatters(img) || BandsMatter(img))) || (job->lens != lens_ && LensMatters(img)) ||
                    (job->cameraColor != cameraColor_ && ColorMatters(img)) || (EmbeddedRaw(img) && WantsDevelopLocked(*job)) ||
                    ((job->hdrHeadroom != hdrHeadroom_ || job->hdrWhite != hdrWhite_) && GainMapMatters(img)) ||
                    (img && img->tiles && !whole && WantsWholeLocked(*job));
            if (whole && !stale) std::erase(wholeKeys_, Key(job->path));  // (once: shown again later, it opens in tiles)
            if (stale) {
                job->done = false;  // to be decoded again
                job->inFlight = false;
            } else if (!img && (job->cancel || err == "cancelled")) {
                // Cancelled: may be requested again later, or has been since it gave up (Request took the flag back).
                job->done = false;
                job->inFlight = false;
            } else {
                job->image = img;
                job->stretch.reset();
                job->error = img ? std::string() : (err.empty() ? "decode failed" : err);
                job->pages = pages;
                job->done = true;
                // (no device yet: the window may show it without one; a background page stays off the GPU)
                job->uploading = img && !background && deviceReady_.load();
                if (!img) job->inFlight = false;
                if (img && (page > 0 || img->pageCount > 1)) {  // the largest page decoded (pages of other sizes: a pyramid)
                    uint64_t& most = pageBytes_[Key(file)];
                    most = std::max<uint64_t>(most, img->TotalBytes());
                }
            }
            if (background && !(img && !stale)) {
                --backgroundBusy_;
                job->bgJob = false;
            }
        }
        doneCv_.notify_all();
        cv_.notify_all();
        if (notify_) PostMessageW(notify_, message_, 0, 0);
        if (img && !stale) {
            job->progress.Stage(L"Uploading", 0.95, 1);
            // Not before the GPU device is there: the worker goes on decoding meanwhile (the window shows the image
            // without one), and a worker puts it on the GPU once it is (pick's uploads), its stretch with it.
            if (!background && deviceReady_) {
                EnsureGpu(job, false, true);
                {
                    std::lock_guard lk(m_);
                    job->uploadTried = true;
                }
                // Its auto stretch now, not when it is shown: there it would hold up the frame of the key that shows
                // it. (A background page's when it comes near: on the CPU it would take all the cores.)
                MeasureStretchAhead(job);
            }
            {
                std::lock_guard lk(m_);
                job->inFlight = false;
                job->uploading = false;
                if (background) {
                    --backgroundBusy_;
                    job->bgJob = false;
                }
                job->preview.reset();
                job->previewGpu.reset();
                if ((job->gen != gen_ && BayerMatters(job->image)) ||
                    (job->lens != lens_ && LensMatters(job->image)) ||
                    (job->cameraColor != cameraColor_ && ColorMatters(job->image)) ||
                    ((job->hdrHeadroom != hdrHeadroom_ || job->hdrWhite != hdrWhite_) && GainMapMatters(job->image)) ||
                    (EmbeddedRaw(job->image) && WantsDevelopLocked(*job)) ||
                    (job->image && job->image->tiles && WantsWholeLocked(*job))) {  // an option changed while it uploaded
                    job->done = false;
                    job->image.reset();
                    job->gpu.reset();
                    job->stretch.reset();
                }
                if (!background || (evictTotal_ += job->Bytes()) > BudgetNow(evictTotal_)) EvictLocked();
            }
            doneCv_.notify_all();
            cv_.notify_all();
            if (notify_) PostMessageW(notify_, message_, 0, 0);
        }
    }
}

} // namespace deneb
