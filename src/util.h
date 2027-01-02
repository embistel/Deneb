#pragma once
// Small shared helpers: timing, file I/O into raw buffers, string conversion, a parallel-for pool.
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace deneb {

// Monotonic milliseconds (QPC).
double NowMs();
// Milliseconds since this process was created (GetProcessTimes), for startup measurements.
double MsSinceProcessStart();

// Uninitialised memory (operator new[]'s: it throws as that does), which GiveBlock takes back; size: what TakeBlock made
// it. While a KeepBlocks lives (a job through many files), large blocks given back are kept, most bytes of them at once,
// for the next to want about as much: new memory from Windows costs a clearing of each of its pages as it is first
// touched, more of the processor than reading a picture into it does.
void* TakeBlock(size_t n, size_t& size);
void GiveBlock(void* p, size_t size) noexcept;
class KeepBlocks {
public:
    explicit KeepBlocks(uint64_t most);
    ~KeepBlocks();
    KeepBlocks(const KeepBlocks&) = delete;
    KeepBlocks& operator=(const KeepBlocks&) = delete;
};

// Uninitialised byte buffer (std::vector would zero-fill tens of MB for nothing). Its memory is its own, or memory
// it was given with Adopt (a GPU buffer the CPU reads in place: codec/igpu.cpp), kept alive by keep until the buffer
// lets go of it (Clear, a larger Resize, destruction).
class Buffer {
public:
    Buffer() = default;
    explicit Buffer(size_t n) { Resize(n); }
    Buffer(Buffer&& o) noexcept { *this = std::move(o); }
    Buffer& operator=(Buffer&& o) noexcept
    {
        if (this != &o) {
            own_ = std::move(o.own_);
            keep_ = std::move(o.keep_);
            p_ = o.p_;
            n_ = o.n_;
            cap_ = o.cap_;
            o.p_ = nullptr;
            o.n_ = o.cap_ = 0;
        }
        return *this;
    }
    void Resize(size_t n)
    {
        if (n > cap_) {
            keep_.reset();
            own_.reset();  // (before the new one: not both at once)
            size_t size = 0;
            uint8_t* const p = static_cast<uint8_t*>(TakeBlock(n, size));
            own_ = Own(p, Giver{size});
            p_ = p;
            cap_ = n;
        }
        n_ = n;
    }
    // n bytes at p (readable and writable), alive as long as keep is held.
    void Adopt(uint8_t* p, size_t n, std::shared_ptr<void> keep)
    {
        own_.reset();
        keep_ = std::move(keep);
        p_ = p;
        n_ = cap_ = n;
    }
    void Clear() { own_.reset(); keep_.reset(); p_ = nullptr; n_ = cap_ = 0; }
    uint8_t* data() { return p_; }
    const uint8_t* data() const { return p_; }
    size_t size() const { return n_; }
    bool empty() const { return n_ == 0; }
    bool adopted() const { return keep_ != nullptr; }
private:
    struct Giver {
        size_t size = 0;
        void operator()(uint8_t* p) const noexcept { GiveBlock(p, size); }
    };
    using Own = std::unique_ptr<uint8_t[], Giver>;
    Own own_;
    std::shared_ptr<void> keep_;
    uint8_t* p_ = nullptr;
    size_t n_ = 0, cap_ = 0;
};

// Work long enough to be watched (Save, opening a large file): how far it is, and a request to stop it. It goes in
// stages, each a part of the bar ([from, to) of 0..1) with a name; within one, done of total units (total 0: how
// far is not known, only that it goes on). Written by the threads doing the work, read by the window's.
class Progress {
public:
    void Stage(const wchar_t* label, double from, double to, uint64_t total = 0)
    {
        done_.store(0, std::memory_order_relaxed);
        total_.store(total, std::memory_order_relaxed);
        from_.store(from, std::memory_order_relaxed);
        to_.store(to, std::memory_order_relaxed);
        label_.store(label, std::memory_order_release);
    }
    void SetTotal(uint64_t total) { total_.store(total, std::memory_order_relaxed); }
    void Add(uint64_t n) { done_.fetch_add(n, std::memory_order_relaxed); }
    // How far along the bar: at (0..1), and whether the stage knows its length (known: at is exact; not: the work
    // is somewhere in [at, upTo)).
    void Read(double& at, double& upTo, bool& known) const
    {
        const double from = from_.load(std::memory_order_relaxed), to = to_.load(std::memory_order_relaxed);
        const uint64_t total = total_.load(std::memory_order_relaxed), done = done_.load(std::memory_order_relaxed);
        known = total > 0;
        at = known ? from + (to - from) * double(done < total ? done : total) / double(total) : from;
        upTo = to;
    }
    double From() const { return from_.load(std::memory_order_relaxed); }  // the stage's part of the bar
    double To() const { return to_.load(std::memory_order_relaxed); }
    const wchar_t* Label() const { return label_.load(std::memory_order_acquire); }
    void Cancel() { cancel_.store(true, std::memory_order_relaxed); }
    bool Cancelled() const { return cancel_.load(std::memory_order_relaxed); }
    const std::atomic<bool>* CancelFlag() const { return &cancel_; }
private:
    std::atomic<const wchar_t*> label_{L""};
    std::atomic<double> from_{0}, to_{0};
    std::atomic<uint64_t> done_{0}, total_{0};
    std::atomic<bool> cancel_{false};
};

// progress (optional): bytes read, as done of the stage the caller started (its total is set here); a cancel, its own
// or the flag, stops the read (false, err "cancelled").
bool ReadWholeFile(const std::wstring& path, Buffer& out, std::string& err, Progress* progress = nullptr,
                   const std::atomic<bool>* cancel = nullptr);
// Large files are read with several parallel readers by default (fast on SSDs and from the cache);
// turn it off for sequential bulk jobs on spinning disks.
void SetParallelFileReads(bool on);
// progress (optional): bytes written, as ReadWholeFile; a cancelled write deletes what it wrote.
bool WriteWholeFile(const std::wstring& path, const void* data, size_t n, std::string& err, Progress* progress = nullptr);
// Writes a file through path + ".deneb-tmp", put in place only once it is whole: a file being replaced is never left
// half written (by a failure, a cancel or the power going), and keeps its creation time, attributes and security
// (ReplaceFile). write(tmp) writes the temporary file; it is deleted when write or the replace fails.
bool WriteFileSafely(const std::wstring& path, std::string& err, const std::function<bool(const std::wstring& tmp)>& write);

// A file mapped read-only (data is null when it cannot be): only the pages read are loaded. Windows refuses to
// truncate a file while a view of it is mapped, so the bytes stay readable for as long as this lives.
struct MappedFile {
    const uint8_t* data = nullptr;
    size_t size = 0;
    explicit MappedFile(const std::wstring& path);
    ~MappedFile();
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
private:
    void* file_ = nullptr;  // HANDLE (null: none)
    void* map_ = nullptr;
};

std::wstring Utf8ToWide(std::string_view s);
std::string WideToUtf8(std::wstring_view s);
std::wstring ToLower(std::wstring s);
// Lower-case extension without the dot ("jph"), of the last component only.
std::wstring ExtensionOf(const std::wstring& path);
std::wstring FileNameOf(const std::wstring& path);
std::wstring DirectoryOf(const std::wstring& path);
std::wstring StemOf(const std::wstring& path);
// Running from the Microsoft Store package (MSIX). Its manifest starts Deneb.exe as a plain Win32 app, so Windows gives
// the package's identity to Deneb.exe but not to what it starts by its path (deneb_config.exe, Deneb.exe
// --explorer-badge): those know the package by its manifest beside them.
bool IsPackaged();
std::string Format(const char* fmt, ...);

// Runs fn(i) for i in [0, n) on a shared worker pool (calling thread participates). What fn throws, on whichever thread
// (no memory, mostly), comes out of ParallelFor once all have ended.
void ParallelFor(size_t n, const std::function<void(size_t)>& fn);
// Windows thread priority of the pool's workers (THREAD_PRIORITY_*; above normal by default, for the
// viewer). The Explorer thumbnail provider lowers it so thumbnail work yields to the user's programs.
void SetWorkerPriority(int priority);
int WorkerPriority();
// The calling thread's ParallelFor (and ParallelRange) runs on that thread alone, the pool left to the others: work
// in the background that must not take the viewer's cores (the browse list's thumbnails).
void SetThreadSerial(bool on);
// Splits [0, total) into roughly equal chunks of at least minChunk and runs fn(begin, end) in parallel.
void ParallelRange(size_t total, size_t minChunk, const std::function<void(size_t, size_t)>& fn);
// Chunks of [0, total) handed out in turn to whichever task asks next. Tasks that each keep state of their own (a
// histogram per task, ParallelFor over MaxThreads() of them) take as many chunks as their core gets through, so a
// slower core (a hybrid CPU's E-core, a core's second thread) takes fewer instead of holding up the rest with an
// equal share.
class ChunkQueue {
public:
    ChunkQueue(size_t total, size_t grain) : total_(total), grain_(grain ? grain : 1) {}
    // The next chunk [begin, end): false when none is left.
    bool Take(size_t& begin, size_t& end)
    {
        begin = next_.fetch_add(grain_, std::memory_order_relaxed);
        if (begin >= total_) return false;
        end = total_ - begin < grain_ ? total_ : begin + grain_;
        return true;
    }
private:
    std::atomic<size_t> next_{0};
    const size_t total_, grain_;
};
unsigned HardwareThreads();
// Physical cores of the fastest kind, at least 1: a hybrid CPU's P-cores without their second threads and without its
// E-cores, every core when they are all alike; of those the process's affinity mask allows, when it has one. Work cut
// into equal shares beforehand (the strips of a JPEG without restart markers) runs on no more threads than this, so
// no share waits on a slower core.
unsigned PerformanceCores();
// Most threads Deneb computes on at once: the max-threads setting, by default every hardware thread but one, so
// other programs keep a core (at least 1, at most HardwareThreads()). The shared pool (with the thread that calls
// ParallelFor), the JPEG strips and the codecs' own thread pools stay within it. The background pool
// (SetThreadBackground: the loader's read-ahead) is another of that size, below normal priority: with both busy, more
// threads run, its own giving way to the other pool and to other programs.
unsigned MaxThreads();
// The memory free now: what this process could take without others being written to the page file (nor past what Windows lets it).
uint64_t FreeMemory();
// n > 0: that many threads ("N"); n <= 0: every hardware thread but -n ("max", "max-N"); -1 is the default. The pool
// follows at once; codecs from their next decode.
void SetMaxThreads(int n);
// The calling thread's own limit below that (0: none): MaxThreads() on it gives at most n, so the codecs it runs take a
// share of the cores (the loader's background read-ahead); with 1 they run on that thread alone, at its priority.
void SetThreadLimit(unsigned n);
unsigned ThreadLimit();  // the calling thread's own (0: none), to put back after setting another
// One that changes while the thread works, read each time (where SetThreadLimit has set none; null: none).
void SetThreadLimitAt(const std::atomic<unsigned>* n);
// The calling thread's ParallelFor work is background work (the loader's read-ahead): done on a pool of its own, whose
// threads run below normal priority, so the work of the image on screen takes the cores from it at once.
void SetThreadBackground(bool on);
// The calling thread's ParallelFor runs on it alone (SetThreadSerial, or a limit of 1).
bool ThreadSerial();
// The calling thread has a limit of its own or runs serially: its timings are not those of the whole pool.
bool ThreadLimited();

// The power the computer runs on now: on battery or not, and the power mode Windows applies (Settings > System > Power
// & battery, battery saver included). For work whose best number of threads depends on how much power each core gets.
struct PowerState {
    bool battery = false;
    // EFFECTIVE_POWER_MODE: 0 battery saver, 1 best power efficiency, 2 balanced, 3 high performance (a legacy plan's),
    // 4 best performance, 5 game mode, 6 mixed reality; -1 not known (Windows 10 before 1809, or no answer yet).
    int mode = -1;
};
// The first call starts listening to the power mode (powrprof.dll), which stays for the life of the process: never
// from the Explorer thumbnail DLL, which can be unloaded. Windows answers with the current mode at once, on another
// thread; the first call waits a little for it.
PowerState CurrentPowerState();
// "ac.balanced", "battery.efficiency", "battery.saver" ... ("unknown" for the mode -1)
std::string PowerStateName(const PowerState& s);

// Optional timing/diagnostic log (enabled by --log or DENEB_LOG=1): %TEMP%\deneb.log
void EnableLog(bool on);
bool LogEnabled();
void Log(const char* fmt, ...);

inline uint16_t BSwap16(uint16_t v) { return uint16_t((v >> 8) | (v << 8)); }
inline uint32_t ReadBE32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
inline uint16_t ReadBE16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }
inline uint32_t ReadLE32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
inline uint16_t ReadLE16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }

} // namespace deneb
