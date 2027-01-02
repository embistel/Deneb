#pragma once
// Background decode + GPU upload with a priority queue and an LRU-by-distance cache.
// The first path in each Request() is the image on screen; the rest are prefetch candidates.
#include "codec/codec.h"
#include "renderer.h"
#include "stretch.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace deneb {

// What the loader decodes is a source: a file, or one page of a multi-page file. Every page after the first is named
// "path|N" (N: the 0-based page; '|' is never in a Windows path); the first page is the path itself, so opening a
// file is the same whether it has one page or many.
std::wstring PageSource(const std::wstring& path, uint32_t page);
// The file of a source, and (page != null) its page.
std::wstring SourceFile(const std::wstring& source, uint32_t* page = nullptr);

// What the workers write into one after it was handed out (its preview is shown while the image is decoded: image, gpu,
// error, the previews dropped) is under the loader's lock: the window reads it through Loader::State and ImageOf. (Read
// without it, done could be seen set before the image is, on ARM64, and a pointer copied while it changes on any CPU.)
struct CacheEntry {
    std::wstring path;         // the source: a file, or "file|N" for one of its later pages
    ImagePtr image;
    GpuImagePtr gpu;
    ImagePtr preview;          // reduced-resolution image shown until `image` is ready
    GpuImagePtr previewGpu;
    std::string error;
    uint32_t pages = 0;        // a page that cannot be read, of a comic book: how many it has (the others may be fine)
    std::atomic<bool> done{false};
    bool inFlight = false;
    bool deferred = false;     // too large to prefetch: decoded only once it is the image on screen
    std::atomic<bool> cancel{false};
    bool onlyShown = false;    // under the loader's lock: too large to prefetch, being decoded for the screen: given up once another is there
    // Decoded and going onto the GPU on the loader's thread: not shown until it is there (Get, GetShowable), else
    // the window's next frame would wait for the upload (hundreds of ms for a gigapixel image) and stall what moves.
    std::atomic<bool> uploading{false};
    std::mutex uploadMutex;
    std::atomic<bool> windowWaits{false};  // for that one: the window is about to draw it (EnsureGpu)
    bool uploadTried = false;  // under the loader's lock: its image went (or is going) onto the GPU once, gpu or not
    bool bgJob = false;        // under the loader's lock: a background decode of it is under way
    Progress progress;         // while it is decoded: reading, decoding, uploading (LoadProgress)
    double started = 0;        // NowMs() when its decode began
    uint32_t gen = 0;          // the loader's decode options (their generation) it was decoded with
    bool lens = true;          // DecodeOptions::lensCorrection it was decoded with
    bool cameraColor = true;   // DecodeOptions::cameraColor it was decoded with
    float hdrHeadroom = 0, hdrWhite = 0;  // DecodeOptions::hdrHeadroom / hdrWhiteNits it was decoded with
    bool rawDevelop = false;   // a camera RAW developed when it was decoded (Settings > Develop RAW files, or Redevelop RAW for it)
    // The auto stretch statistics of image (stretch.h), measured once it is decoded and on the GPU (Loader::Stretch),
    // or by the window when it needed them first (KeepStretch). Under the loader's lock; reset with image.
    std::shared_ptr<const StretchStats> stretch;
    uint64_t Bytes() const
    {
        return (image ? image->TotalBytes() : 0) +
               (gpu ? gpu->bytes + gpu->mipBytes.load(std::memory_order_relaxed) + gpu->residentBytes.load(std::memory_order_relaxed) : 0) +
               (preview ? preview->TotalBytes() * 2 : 0);
    }
};
using EntryPtr = std::shared_ptr<CacheEntry>;

// An entry as it is at one moment (Loader::State).
struct EntryState {
    ImagePtr image, preview;
    GpuImagePtr gpu, previewGpu;
    std::string error;
    bool done = false, uploading = false;
};

class Loader {
public:
    ~Loader();
    void Start(Renderer* renderer, HWND notify, UINT message, int workers);
    void SetNotifyWindow(HWND hwnd) { notify_ = hwnd; }
    void SetDeviceReady();
    void SetBudget(uint64_t bytes) { budget_ = bytes; budget_.notify_all(); }
    // Settings > GPU codec. Off: JPEG 2000 always decodes on the CPU (decodes already running finish as they are).
    void SetGpuDecode(bool on);
    // Settings > Integrated GPU (with the GPU codec on). Off: the integrated GPU decodes nothing (its JPEG engine, JPEG
    // XL's last steps), from the next decode on.
    void SetIgpu(bool on) { igpu_ = on; }
    // Settings > Develop RAW files. Off: a camera RAW opens as its embedded picture alone (no development). RAW files kept
    // decoded the other way are dropped, as for SetBayer.
    void SetRawDevelop(bool on);
    // The GPU decoder is not going to start (no Direct3D display): JPEG 2000 neighbours no longer wait for it.
    void EndGpuHold();
    // The window's first frame is painted: a multi-page file's next pages no longer wait for the GPU decoder (gpuHold_).
    void FirstFramePainted();
    // Which images get their auto stretch statistics measured ahead: those of astronomy files (FITS) and those of
    // the others, as the display stretch of each is the STF (App::StretchMode). Images decoded from now on.
    void SetAutoStretch(bool astro, bool others) { stretchAstro_ = astro; stretchOthers_ = others; }
    // ... and a colour FITS picture's, for the auto colour it opens with (App::AutoColorOnOpen).
    void SetFitsAutoColor(bool on) { stretchColor_ = on; }
    // The statistics measured ahead for e's image (null: none yet), and the window's own, kept for the next time.
    std::shared_ptr<const StretchStats> Stretch(const EntryPtr& e);
    void KeepStretch(const EntryPtr& e, const ImagePtr& of, const StretchStats& s);
    // View > Bayer pattern, --bayer (DecodeOptions::bayer): FITS images decoded with another value are dropped, and
    // decoded again when they are wanted (one decoding now is dropped when it ends).
    void SetBayer(int bayer);
    // Ctrl+B (DecodeOptions::bands): multi-band TIFF pages decoded with other bands are dropped, as for SetBayer.
    void SetBands(uint32_t bands);
    // View > Lens correction (DecodeOptions::lensCorrection): camera RAWs decoded with the other value are dropped, as
    // for SetBayer.
    void SetLens(bool on);
    // Settings > Camera colour (DecodeOptions::cameraColor): camera RAWs developed on the GPU with the other value
    // are dropped, as for SetBayer.
    void SetCameraColor(bool on);
    // The HDR display a gain map is applied for (DecodeOptions::hdrHeadroom, hdrWhiteNits; 0: none, an SDR display):
    // images with a gain map decoded for another are dropped, as for SetBayer.
    void SetGainMapOutput(float headroom, float whiteNits);
    // View > Redevelop RAW: the camera RAW at path developed from the sensor's values (until the program ends), whatever
    // Settings > Develop RAW files says; what is cached of it is dropped, to be decoded again when it is wanted.
    void DevelopRaw(const std::wstring& path);
    // An image read in tiles though it fits in the memory (DecodeOptions::tilesWhenLarge) decoded whole, once, for what works
    // on all its pixels: as DevelopRaw.
    void DecodeWhole(const std::wstring& path);

    // Replaces the wanted set (priority order). Entries outside it may be evicted when over budget. The first `nearEnd`
    // are read as they always are (decoded, put on the GPU); the rest is the background (a multi-page file's other
    // pages): decoded on the CPU at low priority when nothing nearer waits, on a quarter of the threads at most, as long
    // as they fit the budget with the rest, and kept in memory without GPU textures. One that comes near is put on the
    // GPU, one that goes back into the background gives its textures up.
    void Request(const std::vector<std::wstring>& wanted, size_t nearEnd = ~size_t(0));
    // Finished entry for path (image or error), or nullptr.
    EntryPtr Get(const std::wstring& path);
    // For a thumbnail of path (a page): 1 and its decoded image (with its min / max, which a thumbnail then only
    // reads), -1 while it is wanted and yet to be decoded (ask again later), 0 neither (decode it yourself).
    int ImageFor(const std::wstring& path, ImagePtr& img);
    // Blocks until path is finished (or has a preview) or timeout; returns the entry or nullptr.
    EntryPtr WaitFor(const std::wstring& path, double timeoutMs, bool previewIsEnough = false);
    // Entry that has either the finished image or a preview.
    EntryPtr GetShowable(const std::wstring& path);
    // What e holds now, taken together, and its finished image alone (e null: nothing).
    EntryState State(const EntryPtr& e) const;
    ImagePtr ImageOf(const EntryPtr& e) const;
    // GPU textures for an entry's image (or preview), uploading now if nobody has yet. Thread-safe. ahead: a worker's, for
    // an image the window does not wait for (UploadAhead).
    GpuImagePtr EnsureGpu(const EntryPtr& e, bool preview, bool ahead = false);
    // The textures of a decoded entry when they are there, else null; coming: a worker has them to make yet, or is at it.
    GpuImagePtr GpuOf(const EntryPtr& e, bool& coming);
    bool DeviceReady() const { return deviceReady_; }
    // Drops a cached entry (reload).
    void Evict(const std::wstring& path);
    // How far the decode of path is (as Progress::Read), its stage, and how long it has been under way: false when
    // it is not being decoded (not begun, or done and shown).
    bool LoadProgress(const std::wstring& path, double& at, double& upTo, bool& known, const wchar_t*& stage, double& ms);
    // A file renamed on disk: its entries, and those of its pages, go on under the new name. One still being decoded
    // is left as it is (it is decoded again under the new name when that is wanted).
    void Rename(const std::wstring& from, const std::wstring& to);
    uint64_t CachedBytes();
    size_t CachedCount();

private:
    void Worker();
    bool WaitDevice();
    // The auto stretch statistics of e's image, after its upload: counted on the GPU (an 8- or 16-bit image all on
    // it), else on the CPU.
    void MeasureStretchAhead(const EntryPtr& e);
    void EvictLocked();
    uint64_t BudgetNow(uint64_t cached) const;  // budget_, or less where little memory is free (cached: what the entries hold)
    static std::wstring Key(const std::wstring& path);

    Renderer* renderer_ = nullptr;
    HWND notify_ = nullptr;
    UINT message_ = 0;
    std::vector<std::thread> threads_;
    mutable std::mutex m_;
    std::condition_variable cv_, doneCv_;
    std::map<std::wstring, EntryPtr> entries_;
    std::vector<std::wstring> wanted_;     // keys, priority order
    std::unordered_set<std::wstring> wantedSet_;  // the same keys, to look up
    size_t near_ = 0;                      // wanted_'s first entries read as always; the rest is the background (Request)
    int workers_ = 0;
    int backgroundBusy_ = 0;               // background decodes under way (pick: max-threads / 4, 1 .. workers_ - 1)
    std::map<std::wstring, uint64_t> pageBytes_;  // a multi-page file (key) and the bytes of its largest page decoded
    std::wstring bgFile_;                  // the file read in the background, since when, and whether all of it is told
    double bgStart_ = 0;
    bool bgLogged_ = false;
    bool bgOneFile_ = false;               // the background is pages of bgFile_ alone (BackgroundFitsLocked)
    // Where pick goes on looking for a background page to decode: past the last one it took (from near_ after a
    // Request), not from the first each time (thousands of pages: each pick went through all those decoded).
    size_t bgNext_ = 0;
    // The bytes EvictLocked left in the cache, and those of the background pages decoded since: while that is within
    // the budget, a background page does not go through every entry to evict nothing (held the lock a few thousand
    // times for a file of that many pages). The others' decodes and Request evict as before, counting afresh.
    uint64_t evictTotal_ = 0;
    bool painted_ = false;                 // under m_: FirstFramePainted
    bool BackgroundFitsLocked(const CacheEntry& e) const;  // one more background page decoded stays within the budget
    std::atomic<bool> deviceReady_{false};
    std::atomic<bool> gpuDecode_{true};
    std::atomic<bool> igpu_{true};
    std::atomic<bool> stretchAstro_{true}, stretchOthers_{false}, stretchColor_{true};
    bool checkStretch_ = false;  // DENEB_STRETCH_CHECK=1: the GPU's statistics checked against the CPU's (logged)
    int bayer_ = 0;     // under m_
    uint32_t bands_ = 0;  // under m_
    bool lens_ = true;  // under m_
    bool cameraColor_ = true;  // under m_
    float hdrHeadroom_ = 0, hdrWhite_ = 0;  // under m_
    void DropLocked(bool (*matters)(const ImagePtr&));  // what an option changes: dropped, to be decoded again
    bool rawDevelop_ = false;  // under m_
    std::vector<std::wstring> developKeys_;  // under m_: the RAWs Redevelop RAW was given (keys)
    bool WantsDevelopLocked(const CacheEntry& e) const;  // Develop RAW on, or Redevelop RAW given for it
    std::vector<std::wstring> wholeKeys_;    // under m_: the images DecodeWhole was given, until they are decoded (keys)
    bool WantsWholeLocked(const CacheEntry& e) const;
    uint32_t gen_ = 0;  // under m_: one more each time the Bayer option changes
    std::mutex deviceMutex_;
    std::condition_variable deviceCv_;
    bool stop_ = false;
    // Under m_: JPEG 2000 neighbours read ahead wait for the GPU decoder (Start), which gpuHoldThread_ watches.
    bool gpuHold_ = false;
    std::thread gpuHoldThread_;
    std::atomic<uint64_t> budget_{0};  // (0: not set yet, the first image being asked for before the settings are read)
};

} // namespace deneb
