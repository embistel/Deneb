#include "loader.h"

#include "codec/gpuload.h"
#include "codec/nvj2k.h"
#include "xmp.h"

#include <algorithm>
#include <cstring>
#include <cwchar>

namespace deneb {

namespace {

// What EstimateDecodedBytes says of a file that is not prefetched whatever the budget: it is decoded when shown.
const uint64_t kDecodedWhenShown = ~uint64_t(0);

// Decoded size of a JPEG or PNG from its size fields in the first 256 KB of the file, without reading the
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

// The file's XMP onto img: from its bytes (a .gz or .zst wrapper holds none that can be read), else its sidecar.
void TakeXmp(Image& img, const uint8_t* data, size_t size, const std::wstring& file, const std::wstring& name)
{
    img.xmp = FindXmpPacket(data, size, name);
    img.xmpSidecar = img.xmp.empty() && ReadXmpSidecar(file, img.xmp);
    img.xmpRead = true;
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
    for (int i = 0; i < workers; ++i) threads_.emplace_back([this] { Worker(); });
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
    return it != entries_.end() && it->second->done ? it->second : nullptr;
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
    return it != entries_.end() && (it->second->done || it->second->preview) ? it->second : nullptr;
}

void Loader::Evict(const std::wstring& path)
{
    std::lock_guard lk(m_);
    auto it = entries_.find(Key(path));
    if (it != entries_.end() && !it->second->inFlight) entries_.erase(it);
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
        {
            std::unique_lock lk(m_);
            // The first wanted entry not yet decoded; a deferred one only when it is the image on screen.
            auto pick = [&] {
                for (size_t i = 0; i < wanted_.size(); ++i) {
                    auto it = entries_.find(wanted_[i]);
                    if (it != entries_.end() && !it->second->done && !it->second->inFlight && (i == 0 || !it->second->deferred)) {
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
                }
            }
        } else if (ReadWholeFile(file, data, err, &job->progress)) {
            const double readMs = NowMs() - t0;
            job->progress.Stage(L"Decoding", 0.15, 0.95);  // (the decoders do not say how far they are)
            // The XMP comes with the image (rating, point tags, an adjustment kept there): from the bytes read.
            Image xmpOf;
            TakeXmp(xmpOf, data.data(), data.size(), file, name);
            const bool isJ2k = IsJpeg2000Data(data.data(), data.size());
            // JPEG 2000 on the CPU when GPU decoding is off, or while other programs keep the GPU busy and the CPU
            // is less loaded. Set for every file: a name.jph.gz only turns out to be JPEG 2000 after inflating.
            const bool gpuDecode = gpuDecode_;
            const gpuload::Reading load = gpuload::Current();
            const bool cpuRoute = !gpuDecode || gpuload::PreferCpu(load);
            if (cpuRoute) opt.j2kPath = CpuGpu::ForceCpu;
            if (isJ2k && !gpuDecode) Log("J2K route CPU: GPU decode off");
            else if (isJ2k && load.valid)
                Log("J2K route %s: GPU %d%%, CPU %d%% (other processes)", cpuRoute ? "CPU" : "GPU", load.gpu, load.cpu);
            // Progressive preview for the image on screen: a JPEG 2000 reduced-resolution decode while the
            // GPU decoder is cold or busy (a small fraction of the work, identical at fit zoom), or the DC
            // scans of a large progressive JPEG (whose full decode cannot be split across threads).
            const bool j2kPreview = isJ2k && (cpuRoute || nvj2k::GetState() != nvj2k::State::Ready);
            if (isCurrent && !job->preview && (j2kPreview || WantsJpegPreview(data.data(), data.size()))) {
                std::string perr;
                ImagePtr pv = DecodePreview(data.data(), data.size(), name, 2048, perr);
                if (pv) {
                    pv->xmp = xmpOf.xmp;
                    pv->xmpRead = true;
                    pv->xmpSidecar = xmpOf.xmpSidecar;
                    Log("preview %s: 1/%u %ux%u in %.1f ms", WideToUtf8(FileNameOf(job->path)).c_str(), pv->scale, pv->width, pv->height, NowMs() - t0);
                    {
                        std::lock_guard lk(m_);
                        job->preview = pv;
                    }
                    doneCv_.notify_all();
                    if (notify_) PostMessageW(notify_, message_, 0, 0);
                }
            }
            img = DecodeMemory(data.data(), data.size(), name, err, opt);
            if (img) {
                img->readMs = readMs;
                img->fileBytes = data.size();
                img->xmp = std::move(xmpOf.xmp);
                img->xmpRead = true;
                img->xmpSidecar = xmpOf.xmpSidecar;
                if (isJ2k && cpuRoute && img->decoderWhy.empty() && img->decoder.rfind("nvJPEG2000", 0) != 0)
                    img->decoderWhy = !gpuDecode ? "Config > GPU codec is off"
                                                 : Format("other programs kept the GPU busy (GPU %d%%, CPU %d%%)", load.gpu, load.cpu);
            }
            data.Clear();
        }
        if (img) Log("decoded %s: read %.1f inflate %.1f decode %.1f (total %.1f ms) [%s]", WideToUtf8(FileNameOf(job->path)).c_str(),
                     img->readMs, img->inflateMs, img->decodeMs, NowMs() - t0, img->decoder.c_str());
        // Publish the CPU image first (the window can show it before the GPU device exists), then upload.
        {
            std::lock_guard lk(m_);
            if (job->cancel && !img) {
                job->done = false;  // cancelled: may be requested again later
                job->inFlight = false;
            } else {
                job->image = img;
                job->error = img ? std::string() : (err.empty() ? "decode failed" : err);
                job->done = true;
                if (!img) job->inFlight = false;
            }
        }
        doneCv_.notify_all();
        cv_.notify_all();
        if (notify_) PostMessageW(notify_, message_, 0, 0);
        if (img) {
            job->progress.Stage(L"Uploading", 0.95, 1);
            if (WaitDevice()) EnsureGpu(job, false);
            {
                std::lock_guard lk(m_);
                job->inFlight = false;
                job->preview.reset();
                job->previewGpu.reset();
                EvictLocked();
            }
            doneCv_.notify_all();
            cv_.notify_all();
            if (notify_) PostMessageW(notify_, message_, 0, 0);
        }
    }
}

} // namespace deneb
