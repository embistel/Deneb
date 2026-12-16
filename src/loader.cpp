#include "loader.h"

#include "codec/gpuload.h"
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

// Decoded size of a JPEG, PNG or FITS from its size fields in the first 256 KB of the file, without reading the
// rest; 0 when the format is another or the header does not fit in that much. kDecodedWhenShown for an SVG that
// fills those 256 KB.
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
            return uint64_t(ReadBE16(d + p + 5)) * ReadBE16(d + p + 7) * 4;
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

// The file's ICC profile (what its colours mean on screen, colorprofile.h): from its headers, as Save reads it.
void TakeIcc(Image& img, const uint8_t* data, size_t size, const std::wstring& name, uint32_t page)
{
    SourceMeta meta;
    ReadSourceMeta(data, size, name, meta, page);
    img.icc = std::move(meta.icc);
}

void CopyIcc(Image& to, const Image& from)
{
    to.icc.Resize(from.icc.size());
    if (!from.icc.empty()) std::memcpy(to.icc.data(), from.icc.data(), from.icc.size());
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

void Loader::SetDeviceReady()
{
    {
        std::lock_guard lk(deviceMutex_);
        deviceReady_ = true;
    }
    deviceCv_.notify_all();
}

void Loader::Request(const std::vector<std::wstring>& wanted)
{
    {
        std::lock_guard lk(m_);
        wanted_.clear();
        for (const auto& p : wanted) {
            std::wstring k = Key(p);
            if (std::find(wanted_.begin(), wanted_.end(), k) != wanted_.end()) continue;
            wanted_.push_back(k);
            auto& e = entries_[k];
            if (!e) {
                e = std::make_shared<CacheEntry>();
                e->path = p;
            }
            e->cancel = false;
        }
        // Cancel decodes nobody wants any more (only cooperative decoders react).
        for (auto& [k, e] : entries_)
            if (e->inFlight && std::find(wanted_.begin(), wanted_.end(), k) == wanted_.end()) e->cancel = true;
        EvictLocked();
    }
    cv_.notify_all();
}

EntryPtr Loader::Get(const std::wstring& path)
{
    std::lock_guard lk(m_);
    auto it = entries_.find(Key(path));
    return it != entries_.end() && it->second->done && !it->second->uploading ? it->second : nullptr;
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

void Loader::Evict(const std::wstring& path)
{
    std::lock_guard lk(m_);
    auto it = entries_.find(Key(path));
    if (it != entries_.end() && !it->second->inFlight) entries_.erase(it);
}

namespace {
// Images the Bayer option changes: FITS (a frame of it may be a Bayer one).
bool BayerMatters(const ImagePtr& img) { return img && img->format.rfind("FITS", 0) == 0; }
// Images the lens option changes: camera RAWs developed from the sensor's values (not their embedded pictures).
bool LensMatters(const ImagePtr& img)
{
    if (!img || img->decoder.rfind("LibRaw", 0) != 0) return false;
    for (const char* not_ : {"preview", "thumbnail", "half-size", "embedded picture"})
        if (img->decoder.find(not_) != std::string::npos) return false;
    return true;
}
// Images the camera colour option changes: camera RAWs developed on the GPU (those LibRaw develops keep its colour).
bool ColorMatters(const ImagePtr& img) { return img && (img->decoder == "LibRaw (GPU Bayer)" || img->decoder == "LibRaw (GPU X-Trans)"); }
// A camera RAW shown as the camera's embedded picture (Config > Develop RAW off): decoded again once it is to be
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

void Loader::EvictLocked()
{
    uint64_t total = 0;
    for (auto& [k, e] : entries_) total += e->Bytes();
    // Unwanted finished entries go first (oldest map order is arbitrary but fine); then the least
    // important wanted ones, never the current image (wanted_[0]).
    for (auto it = entries_.begin(); it != entries_.end() && total > budget_;) {
        auto& e = it->second;
        if (!e->inFlight && std::find(wanted_.begin(), wanted_.end(), it->first) == wanted_.end()) {
            total -= e->Bytes();
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
    // Drop unwanted error/empty entries regardless of budget.
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (!it->second->inFlight && !it->second->done && std::find(wanted_.begin(), wanted_.end(), it->first) == wanted_.end())
            it = entries_.erase(it);
        else
            ++it;
    }
    for (size_t i = wanted_.size(); i-- > 1 && total > budget_;) {
        auto it = entries_.find(wanted_[i]);
        if (it != entries_.end() && it->second->done && !it->second->inFlight) {
            total -= it->second->Bytes();
            entries_.erase(it);
        }
    }
}

GpuImagePtr Loader::EnsureGpu(const EntryPtr& e, bool preview)
{
    if (!e || !deviceReady_) return nullptr;
    std::lock_guard ul(e->uploadMutex);  // one upload per entry, whoever asks first
    ImagePtr img;
    {
        std::lock_guard lk(m_);
        if (GpuImagePtr g = preview ? e->previewGpu : e->gpu) return g;
        img = preview ? e->preview : e->image;
    }
    if (!img) return nullptr;
    std::string err;
    const double t0 = NowMs();
    GpuImagePtr g = renderer_->Upload(*img, err);
    if (!preview) img->uploadMs = NowMs() - t0;
    Log("upload %s%s: %.1f ms %s", WideToUtf8(FileNameOf(e->path)).c_str(), preview ? " (preview)" : "", NowMs() - t0, err.c_str());
    std::lock_guard lk(m_);
    (preview ? e->previewGpu : e->gpu) = g;
    return g;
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
    // may meanwhile (any other is measured when it is shown).
    if (!img->statsValid || img->IsRawBayer() || !(AstroImage(*img) ? stretchAstro_.load() : stretchOthers_.load())) return;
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
        EntryPtr job;
        bool isCurrent = false;
        uint64_t budget = 0;
        int bayer = 0;
        {
            std::unique_lock lk(m_);
            // The first wanted entry not yet decoded; a deferred one only when it is the image on screen, a JPEG or
            // JPEG 2000 neighbour not while it waits for the GPU decoder (gpuHold_).
            auto pick = [&] {
                for (size_t i = 0; i < wanted_.size(); ++i) {
                    auto it = entries_.find(wanted_[i]);
                    if (it != entries_.end() && !it->second->done && !it->second->inFlight &&
                        (i == 0 || (!it->second->deferred && !(gpuHold_ && IsGpuDecodeName(SourceFile(it->second->path)))))) {
                        job = it->second;
                        isCurrent = i == 0;
                        return true;
                    }
                }
                return false;
            };
            cv_.wait(lk, [&] { return stop_ || pick(); });
            if (stop_) return;
            job->inFlight = true;
            job->started = NowMs();
            job->gen = gen_;
            bayer = bayer_;
            job->lens = lens_;
            job->cameraColor = cameraColor_;
            job->rawDevelop = WantsDevelopLocked(*job);
            job->progress.Stage(L"Reading", 0, 0.15);
            budget = budget_;
        }
        // Prefetch decodes run below normal priority so they never steal time from the image on screen.
        SetThreadPriority(GetCurrentThread(), isCurrent ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_BELOW_NORMAL);
        uint32_t page = 0;
        const std::wstring file = SourceFile(job->path, &page), name = FileNameOf(file);
        // A neighbour whose decoded pixels would take over a quarter of the cache budget is not prefetched: it would
        // double the memory of a huge image on screen (its file and pixels next to the current ones) and compete with
        // its upload. It decodes when it is shown.
        if (!isCurrent) {
            const uint64_t estimate = EstimateDecodedBytes(file);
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
                }
                cv_.notify_all();
                continue;
            }
        }
        DecodeOptions opt;
        opt.cancel = &job->cancel;
        opt.page = page;
        opt.bayer = bayer;
        opt.lensCorrection = job->lens;
        opt.cameraColor = job->cameraColor;
        std::string err;
        const double t0 = NowMs();
        ImagePtr img;
        Buffer data;
        if (page > 0) {
            // A later page of a multi-page file: mapped, so a stack of many pages is never read whole for each one
            // (libtiff reads that page's directory and strips).
            MappedFile map(file);
            job->progress.Stage(L"Decoding", 0, 0.95);
            if (!map.data) err = "cannot open the file";
            else {
                const double readMs = NowMs() - t0;
                img = DecodeMemory(map.data, map.size, name, err, opt);
                if (img) {
                    img->readMs = readMs;
                    img->fileBytes = map.size;
                    TakeXmp(*img, map.data, map.size, file, name);
                    TakeIcc(*img, map.data, map.size, name, page);
                }
            }
        } else if (ReadWholeFile(file, data, err, &job->progress)) {
            const double readMs = NowMs() - t0;
            job->progress.Stage(L"Decoding", 0.15, 0.95);  // (the decoders do not say how far they are)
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
            const bool cpuRoute = !gpuDecode || gpuload::PreferCpu(load);
            if (cpuRoute) opt.j2kPath = opt.jpegPath = opt.rawPath = CpuGpu::ForceCpu;
            opt.gpuWait = isCurrent;  // a read-ahead does not queue behind another file on the GPU: the CPU takes it
            opt.wantWhy = gpuDecode && nvj2k::GetState() != nvj2k::State::Unavailable;  // for the info panel
            if (isJ2k && !gpuDecode) Log("J2K route CPU: GPU decode off");
            else if (isJ2k && load.valid)
                Log("J2K route %s: GPU %d%%, CPU %d%% (other processes)", cpuRoute ? "CPU" : "GPU", load.gpu, load.cpu);
            // Progressive preview for the image on screen: a JPEG 2000 reduced-resolution decode while the
            // GPU decoder is cold or busy (a small fraction of the work, identical at fit zoom), the DC
            // scans of a large progressive JPEG, or the embedded JPEG preview of a camera RAW file.
            const bool j2kPreview = isJ2k && (cpuRoute || nvj2k::GetState() != nvj2k::State::Ready);
            const bool rawPreview = IsRawData(data.data(), data.size(), name);
            // Config > Develop RAW off: the camera's own embedded picture is the image (no development, neighbours too).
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
                (j2kPreview || rawPreview || WantsJpegPreview(data.data(), data.size()))) {
                std::string perr;
                ImagePtr pv = DecodePreview(data.data(), data.size(), name, 2048, perr);
                if (pv) {
                    pv->xmp = xmpOf.xmp;
                    pv->xmpRead = true;
                    pv->xmpSidecar = xmpOf.xmpSidecar;
                    pv->xmpSidecarLater = xmpOf.xmpSidecarLater;
                    CopyIcc(*pv, xmpOf);
                    Log("preview %s: 1/%.2g %ux%u in %.1f ms", WideToUtf8(FileNameOf(job->path)).c_str(), pv->scale, pv->width, pv->height, NowMs() - t0);
                    {
                        std::lock_guard lk(m_);
                        job->preview = pv;
                    }
                    doneCv_.notify_all();
                    if (notify_) PostMessageW(notify_, message_, 0, 0);
                }
            }
            if (!img) img = DecodeMemory(data.data(), data.size(), name, err, opt);
            if (img) {
                img->readMs = readMs;
                img->fileBytes = data.size();
                img->xmp = std::move(xmpOf.xmp);
                img->xmpRead = true;
                img->xmpSidecar = xmpOf.xmpSidecar;
                img->xmpSidecarLater = xmpOf.xmpSidecarLater;
                img->icc = std::move(xmpOf.icc);
                if ((isJ2k || img->format == "JPEG") && cpuRoute && img->decoderWhy.empty() && img->decoder.rfind("nvJPEG", 0) != 0)
                    img->decoderWhy = !gpuDecode ? "Config > GPU codec is off"
                                                 : Format("other programs kept the GPU busy (GPU %d%%, CPU %d%%)", load.gpu, load.cpu);
            }
            data.Clear();
        }
        if (img) Log("decoded %s: read %.1f inflate %.1f decode %.1f (total %.1f ms) [%s%s%s]", WideToUtf8(FileNameOf(job->path)).c_str(),
                     img->readMs, img->inflateMs, img->decodeMs, NowMs() - t0, img->decoder.c_str(),
                     img->decoderWhy.empty() ? "" : ": ", img->decoderWhy.c_str());
        // Publish the CPU image first (the window can show it before the GPU device exists), then upload.
        bool stale = false;
        {
            std::lock_guard lk(m_);
            // decoded with a Bayer, lens or camera colour option no longer in force, or the embedded picture of a RAW
            // now to be developed (or Redevelop RAW given while it decoded)
            stale = (job->gen != gen_ && BayerMatters(img)) || (job->lens != lens_ && LensMatters(img)) ||
                    (job->cameraColor != cameraColor_ && ColorMatters(img)) || (EmbeddedRaw(img) && WantsDevelopLocked(*job));
            if (stale) {
                job->done = false;  // to be decoded again
                job->inFlight = false;
            } else if (job->cancel && !img) {
                job->done = false;  // cancelled: may be requested again later
                job->inFlight = false;
            } else {
                job->image = img;
                job->stretch.reset();
                job->error = img ? std::string() : (err.empty() ? "decode failed" : err);
                job->done = true;
                job->uploading = img && deviceReady_.load();  // (no device yet: the window may show it without one)
                if (!img) job->inFlight = false;
            }
        }
        doneCv_.notify_all();
        cv_.notify_all();
        if (notify_) PostMessageW(notify_, message_, 0, 0);
        if (img && !stale) {
            job->progress.Stage(L"Uploading", 0.95, 1);
            if (WaitDevice()) EnsureGpu(job, false);
            // Its auto stretch now, not when it is shown: there it would hold up the frame of the key that shows it.
            MeasureStretchAhead(job);
            {
                std::lock_guard lk(m_);
                job->inFlight = false;
                job->uploading = false;
                job->preview.reset();
                job->previewGpu.reset();
                if ((job->gen != gen_ && BayerMatters(job->image)) ||
                    (job->lens != lens_ && LensMatters(job->image)) ||
                    (job->cameraColor != cameraColor_ && ColorMatters(job->image)) ||
                    (EmbeddedRaw(job->image) && WantsDevelopLocked(*job))) {  // an option changed while it uploaded
                    job->done = false;
                    job->image.reset();
                    job->gpu.reset();
                    job->stretch.reset();
                }
                EvictLocked();
            }
            doneCv_.notify_all();
            cv_.notify_all();
            if (notify_) PostMessageW(notify_, message_, 0, 0);
        }
    }
}

} // namespace deneb
