#include "codec/gpuload.h"

#include "util.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>

namespace deneb::gpuload {

namespace {
// The few NVML entry points used, declared here so nothing links nvml.lib (Deneb must start without an NVIDIA driver).
using nvmlReturn_t = int;  // NVML_SUCCESS = 0
struct nvmlDevice_st;
using nvmlDevice_t = nvmlDevice_st*;
struct nvmlUtilization_t { unsigned int gpu, memory; };
using InitFn = nvmlReturn_t (*)();
using ByBusFn = nvmlReturn_t (*)(const char*, nvmlDevice_t*);
using ByIndexFn = nvmlReturn_t (*)(unsigned int, nvmlDevice_t*);
using UtilFn = nvmlReturn_t (*)(nvmlDevice_t, nvmlUtilization_t*);

constexpr DWORD kIntervalMs = 500;

std::once_flag g_started;
std::atomic<uint64_t> g_ownGpuUs{0};
std::atomic<uint32_t> g_reading{0};  // 0 = none, else 0x10000 | gpu << 8 | cpu
std::atomic<int> g_busyPercent{kBusyPercent};

uint64_t Ticks(const FILETIME& f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

// System-wide CPU time and this process's share, all cores summed (100 ns units).
struct CpuTimes {
    uint64_t idle = 0, total = 0, own = 0;
    bool Read()
    {
        FILETIME i, k, u, c, e, pk, pu;
        if (!GetSystemTimes(&i, &k, &u) || !GetProcessTimes(GetCurrentProcess(), &c, &e, &pk, &pu)) return false;
        idle = Ticks(i);
        total = Ticks(k) + Ticks(u);  // kernel time includes the idle time
        own = Ticks(pk) + Ticks(pu);
        return true;
    }
};

int Percent(double v) { return std::clamp(int(v + 0.5), 0, 100); }

void Sampler(std::string bus)
{
    HMODULE m = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) { Log("GPU load: nvml.dll not found, JPEG 2000 stays on the GPU"); return; }
    auto init = reinterpret_cast<InitFn>(GetProcAddress(m, "nvmlInit_v2"));
    auto byBus = reinterpret_cast<ByBusFn>(GetProcAddress(m, "nvmlDeviceGetHandleByPciBusId_v2"));
    auto byIndex = reinterpret_cast<ByIndexFn>(GetProcAddress(m, "nvmlDeviceGetHandleByIndex_v2"));
    auto util = reinterpret_cast<UtilFn>(GetProcAddress(m, "nvmlDeviceGetUtilizationRates"));
    const double t0 = NowMs();
    nvmlDevice_t dev = nullptr;
    // The CUDA device (the one nvJPEG2000 decodes on) by PCI bus id: NVML numbers devices differently.
    if (!init || !util || init() != 0 ||
        !((byBus && !bus.empty() && byBus(bus.c_str(), &dev) == 0) || (byIndex && byIndex(0, &dev) == 0))) {
        Log("GPU load: NVML unavailable, JPEG 2000 stays on the GPU");
        return;
    }
    Log("GPU load: NVML ready in %.1f ms (%s)", NowMs() - t0, bus.empty() ? "device 0" : bus.c_str());

    CpuTimes prev;
    prev.Read();
    uint64_t prevOwnGpu = g_ownGpuUs.load();
    double prevT = NowMs();
    bool wasCpu = false;
    for (;;) {
        Sleep(kIntervalMs);
        CpuTimes now;
        if (!now.Read()) continue;
        const double t = NowMs();
        const uint64_t ownGpu = g_ownGpuUs.load();
        nvmlUtilization_t u{};
        if (util(dev, &u) == 0 && now.total > prev.total && t > prevT) {
            // Other programs only: Deneb's own decoding (OpenJPH fills every core, nvJPEG2000 the GPU) would
            // otherwise make the path just chosen look busy and send the next image to the other one.
            const double total = double(now.total - prev.total);
            const double busy = total - double(now.idle - prev.idle);
            const double own = double(now.own - prev.own);
            const int cpu = Percent((busy - own) * 100.0 / total);
            const int gpu = Percent(double(u.gpu) - double(ownGpu - prevOwnGpu) / 10.0 / (t - prevT));
            g_reading.store(0x10000u | uint32_t(gpu) << 8 | uint32_t(cpu), std::memory_order_relaxed);
            const bool cpuNow = PreferCpu(Reading{true, gpu, cpu});
            if (cpuNow != wasCpu)
                Log("GPU load: GPU %d%%, CPU %d%% (other processes) - JPEG 2000 on the %s", gpu, cpu, cpuNow ? "CPU" : "GPU");
            wasCpu = cpuNow;
        } else {
            g_reading.store(0, std::memory_order_relaxed);  // no reading (GPU reset?): GPU as before
        }
        prev = now;
        prevOwnGpu = ownGpu;
        prevT = t;
    }
}
} // namespace

void Start(const char* pciBusId)
{
    std::string bus = pciBusId ? pciBusId : "";
    std::call_once(g_started, [&] { std::thread(Sampler, std::move(bus)).detach(); });
}

void SetBusyPercent(int percent) { g_busyPercent.store(percent > 0 ? std::clamp(percent, 1, 100) : 0, std::memory_order_relaxed); }

int BusyPercent() { return g_busyPercent.load(std::memory_order_relaxed); }

void AddOwnGpuMs(double ms)
{
    if (ms > 0) g_ownGpuUs.fetch_add(uint64_t(ms * 1000.0), std::memory_order_relaxed);
}

Reading Current()
{
    const uint32_t v = g_reading.load(std::memory_order_relaxed);
    Reading r;
    if (v) {
        r.valid = true;
        r.gpu = int((v >> 8) & 0xFF);
        r.cpu = int(v & 0xFF);
    }
    return r;
}

std::string StatusText()
{
    const Reading r = Current();
    if (!r.valid) return {};
    return Format("GPU %d%%, CPU %d%% (other programs)%s", r.gpu, r.cpu, PreferCpu(r) ? " - decoding on the CPU" : "");
}

} // namespace deneb::gpuload
