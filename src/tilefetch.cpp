#include "tilefetch.h"
#include "util.h"

#include <windows.h>

#include <algorithm>

namespace deneb {

namespace {
// A 64th of the computer's memory, 128 to 512 MB: some hundred tiles of 1024 x 1024 RGB.
uint64_t KeepBytes()
{
    MEMORYSTATUSEX ms{sizeof(ms)};
    const uint64_t total = GlobalMemoryStatusEx(&ms) ? ms.ullTotalPhys : (uint64_t(8) << 30);
    return std::clamp<uint64_t>(total / 64, uint64_t(128) << 20, uint64_t(512) << 20);
}

// Tiles read at once. Each is decoded by the pool's threads too where it is large enough for that: a few keep the drive and
// the CPU busy, more would only make the first of them later.
unsigned Workers() { return std::clamp(std::thread::hardware_concurrency() / 4, 2u, 6u); }
}

TileFetcher::TileFetcher(std::shared_ptr<TileReader> reader, uint32_t tileSize, std::function<void()> ready)
    : reader_(std::move(reader)), tileSize_(tileSize), budget_(KeepBytes()), ready_(std::move(ready))
{
}

TileFetcher::~TileFetcher()
{
    {
        std::lock_guard lk(m_);
        stop_ = true;
        for (Job* j : jobs_) j->cancel = true;
    }
    cv_.notify_all();
    for (std::thread& t : threads_) t.join();
}

ImagePtr TileFetcher::Get(const Key& key, bool* failed)
{
    std::lock_guard lk(m_);
    const auto it = kept_.find(key.Id());
    if (failed) *failed = it != kept_.end() && it->second.failed;
    if (it == kept_.end()) return nullptr;
    it->second.use = ++clock_;
    return it->second.image;
}

void TileFetcher::Want(const std::vector<Key>& keys)
{
    bool work = false;
    {
        std::lock_guard lk(m_);
        want_ = keys;
        for (Job* j : jobs_) {
            const bool still = std::any_of(j->keys.begin(), j->keys.end(), [&](const Key& k) {
                return (hasProbe_ && probe_.Id() == k.Id()) || std::any_of(want_.begin(), want_.end(), [&](const Key& w) { return w.Id() == k.Id(); });
            });
            if (!still) j->cancel = true;
        }
        for (const Key& k : want_) work = work || !kept_.count(k.Id());
        if (work && threads_.empty() && !stop_)
            for (unsigned i = 0; i < Workers(); ++i) threads_.emplace_back([this] { Worker(); });
    }
    if (work) cv_.notify_all();
}

void TileFetcher::Probe(const Key* key)
{
    {
        std::lock_guard lk(m_);
        hasProbe_ = key != nullptr;
        if (!key) return;
        probe_ = *key;
        if (kept_.count(probe_.Id())) return;
        if (threads_.empty() && !stop_)
            for (unsigned i = 0; i < Workers(); ++i) threads_.emplace_back([this] { Worker(); });
    }
    cv_.notify_all();
}

void TileFetcher::Clear()
{
    std::lock_guard lk(m_);
    want_.clear();
    hasProbe_ = false;
    for (Job* j : jobs_) j->cancel = true;
    for (auto it = kept_.begin(); it != kept_.end();) it = it->second.failed ? std::next(it) : kept_.erase(it);
    bytes_ = 0;
}

bool TileFetcher::Pick(Job& job)
{
    const auto open = [&](const Key& k) {
        if (kept_.count(k.Id())) return false;
        for (const Job* j : jobs_)
            for (const Key& r : j->keys)
                if (r.Id() == k.Id() && !j->cancel) return false;
        return true;
    };
    job.keys.clear();
    if (hasProbe_ && open(probe_)) {
        job.keys.push_back(probe_);
        return true;
    }
    for (const Key& k : want_) {
        if (!open(k)) continue;
        job.keys.push_back(k);
        // Compressed strips: the rows of one tile are those of all beside it, so they are read together.
        if (reader_->RowsWhole(k.shift))
            for (const Key& o : want_)
                if (o.shift == k.shift && o.row == k.row && o.col != k.col && open(o)) job.keys.push_back(o);
        return true;
    }
    return false;
}

void TileFetcher::EvictLocked()
{
    if (bytes_ <= budget_) return;
    std::vector<std::pair<uint64_t, uint64_t>> old;  // last use, id
    for (const auto& [id, e] : kept_)
        if (e.image && std::none_of(want_.begin(), want_.end(), [&](const Key& k) { return k.Id() == id; })) old.emplace_back(e.use, id);
    std::sort(old.begin(), old.end());
    for (const auto& [use, id] : old) {
        if (bytes_ <= budget_) break;
        const auto it = kept_.find(id);
        bytes_ -= it->second.image->TotalBytes();
        kept_.erase(it);
    }
}

void TileFetcher::Worker()
{
    for (;;) {
        Job job;
        {
            std::unique_lock lk(m_);
            cv_.wait(lk, [&] { return stop_ || Pick(job); });
            if (stop_) return;
            jobs_.push_back(&job);
        }
        const uint32_t shift = job.keys[0].shift, row = job.keys[0].row;
        uint32_t c0 = job.keys[0].col, c1 = c0;
        for (const Key& k : job.keys) c0 = std::min(c0, k.col), c1 = std::max(c1, k.col);
        const uint32_t lw = uint32_t((uint64_t(reader_->Width()) + (uint64_t(1) << shift) - 1) >> shift);
        const uint32_t lh = uint32_t((uint64_t(reader_->Height()) + (uint64_t(1) << shift) - 1) >> shift);
        const uint32_t x = c0 * tileSize_, y = row * tileSize_;
        std::string err;
        const double t0 = NowMs();
        ImagePtr all;
        if (x < lw && y < lh) all = reader_->Read(shift, x, y, std::min(lw, (c1 + 1) * tileSize_) - x, std::min(lh - y, tileSize_), err, &job.cancel);
        else err = "outside the picture";
        std::vector<ImagePtr> parts(job.keys.size());
        if (all)
            for (size_t i = 0; i < parts.size(); ++i)
                parts[i] = c0 == c1 ? all : CropImage(*all, job.keys[i].col * tileSize_ - x, 0, tileSize_, all->height);
        if (!job.cancel && LogEnabled())
            Log("tile level %u, %u,%u%s: %s in %.1f ms", shift, c0, row, c0 == c1 ? "" : Format(" to %u", c1).c_str(), all ? "read" : err.c_str(), NowMs() - t0);
        bool came = false;
        {
            std::lock_guard lk(m_);
            jobs_.erase(std::find(jobs_.begin(), jobs_.end(), &job));
            if (hasProbe_ && !job.cancel && std::any_of(job.keys.begin(), job.keys.end(), [&](const Key& k) { return k.Id() == probe_.Id(); }))
                hasProbe_ = false;  // answered
            for (size_t i = 0; i < parts.size(); ++i) {
                if (!parts[i] && job.cancel) continue;  // (given up: to be read again if it is wanted again)
                Entry& e = kept_[job.keys[i].Id()];
                if (e.image) continue;
                e.image = parts[i];
                e.failed = !parts[i];
                e.use = ++clock_;
                if (e.image) bytes_ += e.image->TotalBytes();
                came = true;
            }
            EvictLocked();
        }
        if (came && ready_ && !told_.exchange(true)) ready_();
    }
}

} // namespace deneb
