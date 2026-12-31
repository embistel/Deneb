#pragma once
// Thumbnails of the folder's images for the browse list (App's quick browsing), and a little about each file.
//
// Explorer's own thumbnails come first: its thumbnail cache has those of every image Explorer has shown, and asking it
// costs a read of a few kB. The rest are made in the background, on a thread in Windows' background mode (lowest CPU,
// I/O and memory priority), a file at a time: through the shell, so Explorer's cache has them from then on (Deneb's
// own thumbnail provider makes those of the formats it registers), and else with Deneb's own decoders, on that thread
// alone. That pass goes on through the whole folder, whether the list is shown or not, nearest the image on screen
// first; the rows on screen jump the queue.
//
// Two threads: a quick one asks Explorer's cache (never making anything) and reads each file's size, date and XMP
// (rating, a colour adjustment kept); a slow one makes what the cache did not have. The thumbnails are kept in memory
// up to a budget, those farthest from the image on screen dropped first (they come back from Explorer's cache).
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace deneb {

struct Image;

// A number for a thumbnail made outside a ThumbCache (an animation's frame), of the same series.
uint64_t NewThumbSerial();

struct Thumb {
    uint64_t serial = 0;         // a number of its own (the window's bitmaps are kept under it)
    uint32_t width = 0, height = 0;
    std::vector<uint32_t> bgra;  // premultiplied BGRA, top-down, the long side at most the list's size
    bool explorer = false;       // Explorer's (its cache, or the shell made it); else Deneb's decoders
};

// What the list says of a file beside its thumbnail.
struct ThumbFileInfo {
    bool read = false;
    int rating = 0;              // 1..5 stars, 0 none, -1 rejected
    std::wstring label;          // its colour label ("Red" ...), empty: none
    bool colorKept = false;      // its XMP keeps a colour adjustment of Deneb's
    std::wstring colorText;      // which: "B+12 C-5 Curve"
    uint64_t bytes = 0;
    uint64_t written = 0;        // its last write (FILETIME), 0 when not known
};

class ThumbCache {
public:
    ThumbCache() = default;
    ~ThumbCache();
    ThumbCache(const ThumbCache&) = delete;
    ThumbCache& operator=(const ThumbCache&) = delete;

    // The threads, and the window told (message, nothing in its parameters) when a thumbnail or a file's information
    // near the focus is ready. At most one such message waits at a time: Ack() when it has been taken.
    void Start(HWND notify, UINT message);
    void Ack() { posted_.store(false, std::memory_order_relaxed); }
    // The folder's images in the order the list shows them; px: the long side of a thumbnail. What is already known of
    // a file stays (a new order, a file gone or added); another px makes the thumbnails again.
    void SetList(const std::vector<std::wstring>& files, uint32_t px);
    // The image on screen (or highlighted) and the rows the list shows [first, last] (-1, -1: no list): theirs first.
    void SetFocus(int index, int first, int last);
    std::shared_ptr<const Thumb> Get(const std::wstring& path);
    bool Failed(const std::wstring& path);                  // no thumbnail can be made of it
    bool Info(const std::wstring& path, ThumbFileInfo& out);  // false: not read yet
    void Forget(const std::wstring& path);      // its pixels changed: the thumbnail made again, the rest read again
    void ForgetInfo(const std::wstring& path);  // its XMP changed: read again
    // How many of the folder's images have a thumbnail (in memory, or in Explorer's cache), and how many there are.
    void Counts(size_t& ready, size_t& total);
    // Before Start: how many either side of the focus are made (100), and whether the rest are made in the background
    // too while there is room (the folder's: yes; a file's pages: no, a thousand-page stack is not decoded whole).
    void SetReach(int reach, bool sweep) { reach_ = reach; sweepAll_ = sweep; }
    // After Start: another reach (a file's pages all read ahead: all of them).
    void ChangeReach(int reach);
    // Before Start: where an image already decoded comes from (a file's pages, from the loader): 1 and the image
    // (only read), -1 one that is coming (asked again after Retry), 0 none (made as without it).
    using Source = std::function<int(const std::wstring& path, std::shared_ptr<Image>& img)>;
    void SetSource(Source source) { source_ = std::move(source); }
    void Retry();  // the source has more: those that were coming are asked again
    // How many threads make them (1): more for a comic book's pages, which can be gone through faster than one makes them.
    void SetMakers(int makers);

private:
    struct Entry {
        std::shared_ptr<const Thumb> thumb;
        bool looked = false;      // Explorer's cache asked
        bool inCache = false;     // ... and it has one (or the shell made one)
        bool failed = false;      // neither the shell nor Deneb could make one
        bool swept = false;       // the background pass is done with it
        bool coming = false;      // the source will have it (SetSource): not made until Retry
        bool infoBusy = false, busy = false;
        size_t index = 0;         // in list_
        uint32_t epoch = 0;       // one more for each Forget: what a job made of the file before is not kept
        uint32_t infoEpoch = 0;   // ... and for each ForgetInfo
        ThumbFileInfo info;
    };
    enum class Job { None, Info, Look, Make, Sweep };
    void QuickRun();
    void SlowRun(int maker);
    // Under m_: the next job for the quick (slow) thread, its index into list_.
    Job NextQuick(size_t& i);
    Job NextSlow(size_t& i);
    int Distance(size_t i) const;          // rows from the focus (the rows shown: 0)
    void Notify(size_t i);                 // a message to the window when i is near enough to be seen
    void Evict();                          // under m_: thumbnails beyond the budget dropped, the farthest first
    bool RoomFor(size_t i) const;          // under m_: made, i's would stay (else it would be dropped, and made, again and again)

    HWND notify_ = nullptr;
    UINT message_ = 0;
    std::atomic<bool> posted_{false};
    std::mutex m_;
    std::condition_variable quickCv_, slowCv_;
    std::vector<std::wstring> list_, keys_;  // the paths, and as kept (lower case)
    std::unordered_map<std::wstring, Entry> entries_;
    std::vector<Entry*> at_;                 // list_'s entries (the map's nodes do not move)
    uint32_t px_ = 96;
    uint64_t gen_ = 1;                       // one more each time px_ changes: a thumbnail made for another size goes
    int focus_ = 0, first_ = -1, last_ = -1;
    size_t sweep_ = 0;                       // the background pass: how far through list_
    int reach_ = 100;                        // SetReach
    bool sweepAll_ = true;
    Source source_;
    size_t bytes_ = 0;
    bool stop_ = false, started_ = false;
    int makers_ = 1;                         // SetMakers: the slow threads at work
    uint32_t made_ = 0;                      // for the log: how many since there was nothing to make, and from when
    double madeFrom_ = 0;
    std::thread quick_;
    std::vector<std::thread> slow_;
};

} // namespace deneb
