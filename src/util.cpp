#include "util.h"

#include <windows.h>
#include <appmodel.h>
#include <psapi.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <exception>
#include <map>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

namespace deneb {

double NowMs()
{
    static const double s_freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart); }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) * 1000.0 / s_freq;
}

double MsSinceProcessStart()
{
    FILETIME create, exit, kernel, user, now;
    if (!GetProcessTimes(GetCurrentProcess(), &create, &exit, &kernel, &user)) return 0;
    GetSystemTimePreciseAsFileTime(&now);
    ULARGE_INTEGER a{}, b{};
    a.LowPart = create.dwLowDateTime; a.HighPart = create.dwHighDateTime;
    b.LowPart = now.dwLowDateTime; b.HighPart = now.dwHighDateTime;
    return double(b.QuadPart - a.QuadPart) / 10000.0;
}

namespace {
std::atomic<bool> g_parallelReads{true};
}
void SetParallelFileReads(bool on) { g_parallelReads = on; }

MappedFile::MappedFile(const std::wstring& path)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    file_ = f;
    LARGE_INTEGER n{};
    if (!GetFileSizeEx(f, &n) || n.QuadPart <= 0) return;
    map_ = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!map_) return;
    data = static_cast<const uint8_t*>(MapViewOfFile(map_, FILE_MAP_READ, 0, 0, 0));
    if (data) size = size_t(n.QuadPart);
}

MappedFile::~MappedFile()
{
    if (data) UnmapViewOfFile(data);
    if (map_) CloseHandle(map_);
    if (file_) CloseHandle(file_);
}

uint64_t FreeMemory()
{
    // DENEB_FREE_MB: as on a computer that had that much free when Deneb started (to try what is done with little memory).
    static const uint64_t s_set = [] {
        wchar_t mb[32] = {};
        const DWORD n = GetEnvironmentVariableW(L"DENEB_FREE_MB", mb, 32);
        return n && n < 32 ? uint64_t(std::wcstoull(mb, nullptr, 10)) << 20 : uint64_t(0);
    }();
    if (s_set) {
        PROCESS_MEMORY_COUNTERS_EX pm{sizeof(pm)};
        K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof(pm));
        return s_set - std::min<uint64_t>(s_set, pm.PrivateUsage);
    }
    MEMORYSTATUSEX ms{sizeof(ms)};
    return GlobalMemoryStatusEx(&ms) ? std::min(ms.ullAvailPhys, ms.ullAvailPageFile) : uint64_t(2) << 30;
}

namespace {
constexpr size_t kLargeBlock = size_t(256) << 10;
std::mutex g_blocksMutex;
std::multimap<size_t, void*> g_blocks;  // by their size
uint64_t g_blocksKept = 0, g_blocksMost = 0;
std::atomic<int> g_keepBlocks{0};       // the KeepBlocks there are

std::multimap<size_t, void*> NoBlocks()  // those kept, kept no more
{
    std::multimap<size_t, void*> blocks;
    std::lock_guard lk(g_blocksMutex);
    blocks.swap(g_blocks);
    g_blocksKept = 0;
    return blocks;
}
void FreeBlocks(const std::multimap<size_t, void*>& blocks)
{
    for (const auto& [size, p] : blocks) delete[] static_cast<uint8_t*>(p);
}
}

void* TakeBlock(size_t n, size_t& size)
{
    if (n >= kLargeBlock && g_keepBlocks.load(std::memory_order_relaxed)) {
        std::lock_guard lk(g_blocksMutex);
        const auto it = g_blocks.lower_bound(n);
        if (it != g_blocks.end() && it->first - n <= n / 4) {
            void* const p = it->second;
            size = it->first;
            g_blocksKept -= size;
            g_blocks.erase(it);
            return p;
        }
    }
    size = n;
    try {
        return new uint8_t[n];
    } catch (const std::bad_alloc&) {
        if (!g_keepBlocks.load(std::memory_order_relaxed)) throw;
    }
    FreeBlocks(NoBlocks());  // (what is kept is in the way)
    return new uint8_t[n];
}

void GiveBlock(void* p, size_t size) noexcept
{
    if (p && size >= kLargeBlock && g_keepBlocks.load(std::memory_order_relaxed)) {
        try {
            std::lock_guard lk(g_blocksMutex);
            if (g_keepBlocks.load(std::memory_order_relaxed) && g_blocksKept + size <= g_blocksMost) {
                g_blocks.emplace(size, p);
                g_blocksKept += size;
                return;
            }
        } catch (const std::exception&) {}
    }
    delete[] static_cast<uint8_t*>(p);
}

KeepBlocks::KeepBlocks(uint64_t most)
{
    std::lock_guard lk(g_blocksMutex);
    g_blocksMost = most;
    ++g_keepBlocks;
}

KeepBlocks::~KeepBlocks()
{
    {
        std::lock_guard lk(g_blocksMutex);
        if (--g_keepBlocks) return;
    }
    // (Windows takes 0.4 s for 2 GB of them: the job is over without that.)
    auto blocks = NoBlocks();
    try {
        std::thread([blocks] { FreeBlocks(blocks); }).detach();
    } catch (const std::exception&) {
        FreeBlocks(blocks);
    }
}

bool ReadWholeFile(const std::wstring& path, Buffer& out, std::string& err, Progress* progress, const std::atomic<bool>* cancel)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = Format("cannot open file (error %lu)", GetLastError());
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || uint64_t(size.QuadPart) > (uint64_t(1) << 36)) {
        CloseHandle(h);
        err = "cannot get file size";
        return false;
    }
    out.Resize(size_t(size.QuadPart));
    if (progress) progress->SetTotal(out.size());
    // Read in pieces when someone watches: each adds to the progress, and a cancel stops between two.
    const size_t piece = progress ? size_t(16) << 20 : size_t(1) << 30;
    std::atomic<bool> cancelled{false};
    const auto readRange = [&](HANDLE f, size_t at, size_t end) {
        while (at < end) {
            if ((progress && progress->Cancelled()) || (cancel && *cancel)) cancelled = true;
            if (cancelled) return false;  // (by any of the readers: all of them stop)
            DWORD got = 0;
            if (!ReadFile(f, out.data() + at, DWORD(std::min(end - at, piece)), &got, nullptr) || got == 0) return false;
            at += got;
            if (progress) progress->Add(got);
        }
        return true;
    };
    // Large files: several readers on separate handles (a single ReadFile from the cache tops out near
    // 1 GB/s; parallel ranges scale, and SSDs like the deeper queue).
    if (g_parallelReads && out.size() >= (size_t(32) << 20)) {
        CloseHandle(h);
        const size_t parts = std::min<size_t>(8, std::max<size_t>(2, HardwareThreads() / 2));
        const size_t step = ((out.size() + parts - 1) / parts + 65535) & ~size_t(65535);
        std::atomic<bool> ok{true};
        ParallelFor(parts, [&](size_t i) {
            const size_t begin = i * step;
            if (begin >= out.size()) return;
            const size_t end = std::min(out.size(), begin + step);
            HANDLE hp = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (hp == INVALID_HANDLE_VALUE) { ok = false; return; }
            LARGE_INTEGER pos;
            pos.QuadPart = LONGLONG(begin);
            SetFilePointerEx(hp, pos, nullptr, FILE_BEGIN);
            if (!readRange(hp, begin, end)) ok = false;
            CloseHandle(hp);
        });
        if (!ok) err = cancelled ? "cancelled" : "read failed";
        return ok.load();
    }
    const bool ok = readRange(h, 0, out.size());
    if (!ok) err = cancelled ? "cancelled" : Format("read failed (error %lu)", GetLastError());
    CloseHandle(h);
    return ok;
}

bool WriteWholeFile(const std::wstring& path, const void* data, size_t n, std::string& err, Progress* progress)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = Format("cannot create file (error %lu)", GetLastError());
        return false;
    }
    if (progress) progress->SetTotal(n);
    const size_t piece = progress ? size_t(16) << 20 : size_t(1) << 30;
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t done = 0;
    while (done < n) {
        if (progress && progress->Cancelled()) {
            CloseHandle(h);
            DeleteFileW(path.c_str());
            err = "cancelled";
            return false;
        }
        DWORD chunk = DWORD(std::min(n - done, piece)), put = 0;
        if (!WriteFile(h, p + done, chunk, &put, nullptr) || put == 0) {
            err = Format("write failed (error %lu)", GetLastError());
            CloseHandle(h);
            return false;
        }
        done += put;
        if (progress) progress->Add(put);
    }
    CloseHandle(h);
    return true;
}

bool WriteFileSafely(const std::wstring& path, std::string& err, const std::function<bool(const std::wstring& tmp)>& write)
{
    const std::wstring tmp = path + L".deneb-tmp";
    if (!write(tmp)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    const bool exists = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (exists ? !ReplaceFileW(path.c_str(), tmp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS,
                               nullptr, nullptr)
               : !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        err = Format("cannot replace the file (error %lu)", GetLastError());
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

std::wstring Utf8ToWide(std::string_view s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string WideToUtf8(std::wstring_view s)
{
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string r(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), r.data(), n, nullptr, nullptr);
    return r;
}

std::wstring ToLower(std::wstring s)
{
    if (!s.empty()) CharLowerBuffW(s.data(), DWORD(s.size()));
    return s;
}

std::wstring FileNameOf(const std::wstring& path)
{
    size_t p = path.find_last_of(L"\\/");
    return p == std::wstring::npos ? path : path.substr(p + 1);
}

std::wstring DirectoryOf(const std::wstring& path)
{
    size_t p = path.find_last_of(L"\\/");
    return p == std::wstring::npos ? std::wstring() : path.substr(0, p);
}

bool IsPackaged()
{
    static const bool packaged = [] {
        UINT32 n = 0;
        if (GetCurrentPackageFullName(&n, nullptr) != APPMODEL_ERROR_NO_PACKAGE) return true;
        wchar_t buf[MAX_PATH * 4];
        const std::wstring exe(buf, GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf))));
        return GetFileAttributesW((DirectoryOf(exe) + L"\\AppxManifest.xml").c_str()) != INVALID_FILE_ATTRIBUTES;
    }();
    return packaged;
}

std::wstring ExtensionOf(const std::wstring& path)
{
    std::wstring name = FileNameOf(path);
    size_t p = name.find_last_of(L'.');
    return p == std::wstring::npos ? std::wstring() : ToLower(name.substr(p + 1));
}

std::wstring StemOf(const std::wstring& path)
{
    std::wstring name = FileNameOf(path);
    size_t p = name.find_last_of(L'.');
    return p == std::wstring::npos ? name : name.substr(0, p);
}

std::string Format(const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return {};
    if (size_t(n) < sizeof(buf)) return std::string(buf, size_t(n));
    std::string s(size_t(n), '\0');
    va_start(ap, fmt);
    vsnprintf(s.data(), size_t(n) + 1, fmt, ap);
    va_end(ap);
    return s;
}

// ------------------------------------------------------------------ parallel pool
namespace {
std::atomic<int> g_workerPriority{THREAD_PRIORITY_ABOVE_NORMAL};
std::atomic<int> g_maxThreads{-1};  // SetMaxThreads: > 0 that many, <= 0 every hardware thread but -n (max-1)

// The max-threads setting's threads: MaxThreads() without a thread's own limit (SetThreadLimit), the pool's size.
unsigned AllThreads()
{
    const int hw = int(HardwareThreads()), n = g_maxThreads.load(std::memory_order_relaxed);
    return unsigned(std::max(1, n > 0 ? std::min(n, hw) : hw + n));
}

// SetThreadBackground's; on a pool thread, its pool's kind (a ParallelFor inside an item is of the same kind)
thread_local bool t_background = false;

// Worker threads beside the thread that calls ParallelFor, which works too: AllThreads() in all, at most 32.
// Workers above that number (after SetMaxThreads lowered it) stay parked and take no work. Two pools: background work
// (SetThreadBackground: the loader's read-ahead) has threads of its own, below normal priority, so Windows takes the
// cores from it at once for the other pool's work, whose threads run above it. (With one pool, a neighbour's decode
// had every thread until it was done, its codec's workers each a long item, and the pyramid of the 2.6 GP image on
// screen was left to its own thread: 2.8 s against 0.15.) Made when first used: the background one after the image
// on screen is decoded.
class Pool {
public:
    explicit Pool(bool background) : background_(background) { Retune(); }
    ~Pool()
    {
        { std::lock_guard lk(m_); stop_ = true; }
        cv_.notify_all();
        park_.notify_all();
        for (auto& t : threads_) t.join();
    }
    size_t Workers() const { return active_.load(std::memory_order_relaxed); }
    void Submit(std::function<void()> f)
    {
        { std::lock_guard lk(m_); q_.push_back(std::move(f)); }
        cv_.notify_one();
    }
    void Retune()
    {
        {
            std::lock_guard lk(m_);
            const size_t n = std::min(AllThreads(), 32u) - 1;
            active_ = n;
            while (threads_.size() < n) threads_.emplace_back([this, i = threads_.size()] { Run(i); });
        }
        cv_.notify_all();
        park_.notify_all();
    }
private:
    void Run(size_t index)
    {
        int applied = THREAD_PRIORITY_NORMAL;
        if (background_) {
            t_background = true;
            if (SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL)) applied = THREAD_PRIORITY_BELOW_NORMAL;
        }
        for (;;) {
            std::function<void()> f;
            {
                std::unique_lock lk(m_);
                for (;;) {
                    if (stop_ && q_.empty()) return;
                    if (index >= active_) park_.wait(lk);  // over the limit: never woken for work
                    else if (q_.empty()) cv_.wait(lk);
                    else break;
                }
                f = std::move(q_.front());
                q_.pop_front();
            }
            if (!background_) {
                const int priority = g_workerPriority.load(std::memory_order_relaxed);
                if (priority != applied && SetThreadPriority(GetCurrentThread(), priority)) applied = priority;
            }
            f();
        }
    }
    const bool background_;
    std::vector<std::thread> threads_;
    std::deque<std::function<void()>> q_;
    std::mutex m_;
    std::condition_variable cv_, park_;
    std::atomic<size_t> active_{0};
    bool stop_ = false;
};
// Intentionally never destroyed: joining worker threads from a static destructor can deadlock when this
// code runs inside a DLL (the Explorer thumbnail provider) at unload time.
std::atomic<Pool*> g_pool{nullptr}, g_backgroundPool{nullptr};
Pool& GetPool(bool background)
{
    if (background) {
        static Pool* s_pool = [] {
            Pool* p = new Pool(true);
            g_backgroundPool = p;
            p->Retune();  // a SetMaxThreads that came while it was being made and found no pool yet
            return p;
        }();
        return *s_pool;
    }
    static Pool* s_pool = [] {
        Pool* p = new Pool(false);
        g_pool = p;
        p->Retune();
        return p;
    }();
    return *s_pool;
}
}

namespace {
thread_local unsigned t_limit = 0;                              // SetThreadLimit
thread_local const std::atomic<unsigned>* t_limitAt = nullptr;  // SetThreadLimitAt
unsigned Limit() { return t_limit || !t_limitAt ? t_limit : t_limitAt->load(std::memory_order_relaxed); }
}

unsigned MaxThreads()
{
    const unsigned all = AllThreads();
    const unsigned limit = Limit();
    return limit ? std::min(all, limit) : all;
}

void SetThreadLimit(unsigned n) { t_limit = n; }
void SetThreadLimitAt(const std::atomic<unsigned>* n) { t_limitAt = n; }
unsigned ThreadLimit() { return t_limit; }

void SetMaxThreads(int n)
{
    g_maxThreads = n;
    if (Pool* p = g_pool.load()) p->Retune();  // not made here: the first ParallelFor makes it
    if (Pool* p = g_backgroundPool.load()) p->Retune();
}

unsigned HardwareThreads()
{
    static const unsigned s_n = [] {
        DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        return n ? unsigned(n) : std::max(1u, std::thread::hardware_concurrency());
    }();
    return s_n;
}

unsigned PerformanceCores()
{
    static const unsigned s_n = [] {
        // One entry a logical processor (every processor group): its core and its efficiency class, higher faster.
        ULONG size = 0;
        GetSystemCpuSetInformation(nullptr, 0, &size, nullptr, 0);
        std::vector<uint8_t> buf(size);
        auto* info = reinterpret_cast<SYSTEM_CPU_SET_INFORMATION*>(buf.data());
        if (!size || !GetSystemCpuSetInformation(info, size, &size, nullptr, 0)) return HardwareThreads();
        // Only the processors the process may run on, when it has a mask (start /affinity, a tool that sets one) on a
        // computer with one processor group, where the mask covers them all.
        DWORD_PTR mask = 0, system = 0;
        const bool masked = GetActiveProcessorGroupCount() == 1 && GetProcessAffinityMask(GetCurrentProcess(), &mask, &system) &&
                            mask && mask != system;
        struct Lp { uint32_t core; uint8_t cls; };
        std::vector<Lp> lps;
        uint8_t top = 0;
        for (ULONG at = 0; at + sizeof(SYSTEM_CPU_SET_INFORMATION) <= size;) {
            const auto* e = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buf.data() + at);
            if (e->Size == 0) break;
            if (e->Type == CpuSetInformation &&
                (!masked || (e->CpuSet.LogicalProcessorIndex < 64 && (mask >> e->CpuSet.LogicalProcessorIndex & 1)))) {
                lps.push_back({uint32_t(e->CpuSet.Group) << 8 | e->CpuSet.CoreIndex, e->CpuSet.EfficiencyClass});
                top = std::max(top, e->CpuSet.EfficiencyClass);
            }
            at += e->Size;
        }
        std::vector<uint32_t> cores, fast;
        unsigned fastThreads = 0;
        for (const Lp& lp : lps) {
            cores.push_back(lp.core);
            if (lp.cls == top) {
                fast.push_back(lp.core);
                ++fastThreads;
            }
        }
        for (auto* v : {&cores, &fast}) {
            std::sort(v->begin(), v->end());
            v->erase(std::unique(v->begin(), v->end()), v->end());
        }
        if (fast.empty()) return HardwareThreads();
        Log("CPU: %zu logical processors on %zu cores, %zu of them the fastest kind (%u threads)%s%s", lps.size(),
            cores.size(), fast.size(), fastThreads, fast.size() < cores.size() ? ": a hybrid CPU" : "",
            masked ? ", those the process's affinity allows" : "");
        return unsigned(fast.size());
    }();
    return s_n;
}

void SetWorkerPriority(int priority) { g_workerPriority = priority; }
int WorkerPriority() { return g_workerPriority.load(std::memory_order_relaxed); }

namespace {
thread_local bool t_serial = false;
}

void SetThreadSerial(bool on) { t_serial = on; }

void SetThreadBackground(bool on) { t_background = on; }

bool ThreadSerial() { return t_serial || Limit() == 1; }

bool ThreadLimited() { return t_serial || Limit() != 0; }

// ------------------------------------------------------------------ power state
namespace {
std::atomic<int> g_powerMode{-1};
HANDLE g_powerModeKnown = nullptr;  // set by the first answer

void WINAPI OnPowerMode(int mode, void*)
{
    g_powerMode = mode;
    SetEvent(g_powerModeKnown);
}
}

PowerState CurrentPowerState()
{
    static const bool s_listening = [] {
        using Callback = void(WINAPI*)(int, void*);
        using Register = HRESULT(WINAPI*)(ULONG, Callback, void*, void**);
        const double t0 = NowMs();
        HMODULE dll = LoadLibraryExW(L"powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto reg = dll ? reinterpret_cast<Register>(GetProcAddress(dll, "PowerRegisterForEffectivePowerModeNotifications")) : nullptr;
        if (!reg) return false;
        g_powerModeKnown = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        void* handle = nullptr;
        // EFFECTIVE_POWER_MODE_V2 (Windows 10 1903: game mode and mixed reality too), else V1 (1809)
        if (FAILED(reg(2, OnPowerMode, nullptr, &handle)) && FAILED(reg(1, OnPowerMode, nullptr, &handle))) return false;
        WaitForSingleObject(g_powerModeKnown, 50);
        Log("power mode %d, known after %.1f ms", g_powerMode.load(), NowMs() - t0);
        return true;
    }();
    PowerState s;
    SYSTEM_POWER_STATUS ps;
    s.battery = GetSystemPowerStatus(&ps) && ps.ACLineStatus == 0;
    s.mode = s_listening ? g_powerMode.load(std::memory_order_relaxed) : -1;
    return s;
}

std::string PowerStateName(const PowerState& s)
{
    static const char* const kModes[] = {"saver", "efficiency", "balanced", "high-performance", "performance", "game", "mixed-reality"};
    return std::string(s.battery ? "battery." : "ac.") + (s.mode >= 0 && s.mode < 7 ? kModes[s.mode] : "unknown");
}

void ParallelFor(size_t n, const std::function<void(size_t)>& fn)
{
    if (n == 0) return;
    const unsigned limit = Limit();
    if (n == 1 || t_serial || limit == 1) {
        for (size_t i = 0; i < n; ++i) fn(i);
        return;
    }
    Pool& pool = GetPool(t_background);
    struct Shared {
        std::atomic<size_t> next{0};
        std::atomic<size_t> done{0};
        std::mutex m;
        std::condition_variable cv;
        std::exception_ptr failed;  // the first one thrown: the caller's to catch, once the others are done with fn
    };
    auto sh = std::make_shared<Shared>();
    const auto run = [&fn](Shared& s, size_t i) {
        try {
            fn(i);
        } catch (...) {
            std::lock_guard lk(s.m);
            if (!s.failed) s.failed = std::current_exception();
        }
    };
    const size_t helpers = std::min({n - 1, pool.Workers(), limit ? size_t(limit) - 1 : n});  // (SetThreadLimit)
    auto work = [sh, n, run] {
        size_t i;
        while ((i = sh->next.fetch_add(1)) < n) {
            run(*sh, i);
            if (sh->done.fetch_add(1) + 1 == n) {
                std::lock_guard lk(sh->m);
                sh->cv.notify_all();
            }
        }
    };
    size_t given = 0;
    const auto give = [&](size_t most) {
        try {
            for (; given < most && sh->next < n; ++given) pool.Submit(work);
        } catch (const std::bad_alloc&) {
            given = n;  // (no memory for its place in the queue: with the helpers there are)
        }
    };
    give(helpers);
    for (size_t i; (i = sh->next.fetch_add(1)) < n;) {
        run(*sh, i);
        if (t_limitAt) give(std::min({n - 1, pool.Workers(), size_t(std::max(Limit(), 1u)) - 1}));  // (more threads now than when it began: they join in)
        sh->done.fetch_add(1);
    }
    std::unique_lock lk(sh->m);
    sh->cv.wait(lk, [&] { return sh->done.load() == n; });
    if (sh->failed) std::rethrow_exception(sh->failed);
}

void ParallelRange(size_t total, size_t minChunk, const std::function<void(size_t, size_t)>& fn)
{
    if (total == 0) return;
    size_t chunks = std::min<size_t>(std::max<size_t>(1, total / std::max<size_t>(1, minChunk)), size_t(HardwareThreads()) * 2);
    if (chunks <= 1) { fn(0, total); return; }
    size_t step = (total + chunks - 1) / chunks;
    ParallelFor(chunks, [&](size_t c) {
        size_t b = c * step, e = std::min(total, b + step);
        if (b < e) fn(b, e);
    });
}

// ------------------------------------------------------------------ log
namespace {
std::atomic<bool> g_log{false};
std::mutex g_logMutex;
}
void EnableLog(bool on) { g_log = on; }
bool LogEnabled() { return g_log; }
void Log(const char* fmt, ...)
{
    if (!g_log) return;
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::lock_guard lk(g_logMutex);
    wchar_t tmp[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (!n) return;
    std::wstring path = std::wstring(tmp) + L"deneb.log";
    FILE* f = _wfopen(path.c_str(), L"a");
    if (!f) return;
    fprintf(f, "[%9.1f ms] %s\n", MsSinceProcessStart(), buf);
    fclose(f);
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");
}

} // namespace deneb
