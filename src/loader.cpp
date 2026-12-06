#include "loader.h"

#include "codec/gpuload.h"
#include "codec/nvj2k.h"

#include <algorithm>

namespace deneb {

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
        {
            std::unique_lock lk(m_);
            cv_.wait(lk, [&] {
                if (stop_) return true;
                for (const auto& k : wanted_) {
                    auto it = entries_.find(k);
                    if (it != entries_.end() && !it->second->done && !it->second->inFlight) return true;
                }
                return false;
            });
            if (stop_) return;
            for (size_t i = 0; i < wanted_.size(); ++i) {
                auto it = entries_.find(wanted_[i]);
                if (it != entries_.end() && !it->second->done && !it->second->inFlight) {
                    job = it->second;
                    isCurrent = i == 0;
                    break;
                }
            }
            if (!job) continue;
            job->inFlight = true;
        }
        // Prefetch decodes run below normal priority so they never steal time from the image on screen.
        SetThreadPriority(GetCurrentThread(), isCurrent ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_BELOW_NORMAL);
        DecodeOptions opt;
        opt.cancel = &job->cancel;
        std::string err;
        const double t0 = NowMs();
        ImagePtr img;
        Buffer file;
        if (ReadWholeFile(job->path, file, err)) {
            const double readMs = NowMs() - t0;
            const bool isJ2k = IsJpeg2000Data(file.data(), file.size());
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
            if (isCurrent && !job->preview && (j2kPreview || WantsJpegPreview(file.data(), file.size()))) {
                std::string perr;
                ImagePtr pv = DecodePreview(file.data(), file.size(), FileNameOf(job->path), 2048, perr);
                if (pv) {
                    Log("preview %s: 1/%u %ux%u in %.1f ms", WideToUtf8(FileNameOf(job->path)).c_str(), pv->scale, pv->width, pv->height, NowMs() - t0);
                    {
                        std::lock_guard lk(m_);
                        job->preview = pv;
                    }
                    doneCv_.notify_all();
                    if (notify_) PostMessageW(notify_, message_, 0, 0);
                }
            }
            img = DecodeMemory(file.data(), file.size(), FileNameOf(job->path), err, opt);
            if (img) {
                img->readMs = readMs;
                img->fileBytes = file.size();
            }
            file.Clear();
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
