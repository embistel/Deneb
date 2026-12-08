#pragma once
// Background decode + GPU upload with a priority queue and an LRU-by-distance cache.
// The first path in each Request() is the image on screen; the rest are prefetch candidates.
#include "codec/codec.h"
#include "renderer.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace deneb {

struct CacheEntry {
    std::wstring path;
    ImagePtr image;
    GpuImagePtr gpu;
    ImagePtr preview;          // reduced-resolution image shown until `image` is ready
    GpuImagePtr previewGpu;
    std::string error;
    bool done = false;
    bool inFlight = false;
    bool deferred = false;     // too large to prefetch: decoded only once it is the image on screen
    std::atomic<bool> cancel{false};
    std::mutex uploadMutex;
    uint64_t Bytes() const
    {
        return (image ? image->TotalBytes() : 0) +
               (gpu ? gpu->bytes + gpu->mipBytes.load(std::memory_order_relaxed) + gpu->residentBytes.load(std::memory_order_relaxed) : 0) +
               (preview ? preview->TotalBytes() * 2 : 0);
    }
};
using EntryPtr = std::shared_ptr<CacheEntry>;

class Loader {
public:
    ~Loader();
    void Start(Renderer* renderer, HWND notify, UINT message, int workers);
    void SetNotifyWindow(HWND hwnd) { notify_ = hwnd; }
    void SetDeviceReady();
    void SetBudget(uint64_t bytes) { budget_ = bytes; }
    // Config > GPU codec. Off: JPEG 2000 always decodes on the CPU (decodes already running finish as they are).
    void SetGpuDecode(bool on) { gpuDecode_ = on; }

    // Replaces the wanted set (priority order). Entries outside it may be evicted when over budget.
    void Request(const std::vector<std::wstring>& wanted);
    // Finished entry for path (image or error), or nullptr.
    EntryPtr Get(const std::wstring& path);
    // Blocks until path is finished (or has a preview) or timeout; returns the entry or nullptr.
    EntryPtr WaitFor(const std::wstring& path, double timeoutMs, bool previewIsEnough = false);
    // Entry that has either the finished image or a preview.
    EntryPtr GetShowable(const std::wstring& path);
    // GPU textures for an entry's image (or preview), uploading now if nobody has yet. Thread-safe.
    GpuImagePtr EnsureGpu(const EntryPtr& e, bool preview);
    bool DeviceReady() const { return deviceReady_; }
    // Drops a cached entry (reload).
    void Evict(const std::wstring& path);
    uint64_t CachedBytes();
    size_t CachedCount();

private:
    void Worker();
    bool WaitDevice();
    void EvictLocked();
    static std::wstring Key(const std::wstring& path);

    Renderer* renderer_ = nullptr;
    HWND notify_ = nullptr;
    UINT message_ = 0;
    std::vector<std::thread> threads_;
    std::mutex m_;
    std::condition_variable cv_, doneCv_;
    std::map<std::wstring, EntryPtr> entries_;
    std::vector<std::wstring> wanted_;     // keys, priority order
    std::atomic<bool> deviceReady_{false};
    std::atomic<bool> gpuDecode_{true};
    std::mutex deviceMutex_;
    std::condition_variable deviceCv_;
    bool stop_ = false;
    uint64_t budget_ = uint64_t(3) << 30;
};

} // namespace deneb
