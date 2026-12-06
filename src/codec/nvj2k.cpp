#include "codec/nvj2k.h"

#include "codec/gpuload.h"

#include <windows.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>

#ifdef DENEB_WITH_NVJPEG2K
#include <cuda_runtime_api.h>
#include <nvjpeg2k.h>
#endif

namespace deneb::nvj2k {

namespace {
std::mutex g_stateMutex;
std::condition_variable g_stateCv;
State g_state = State::NotStarted;
std::string g_status;
double g_initMs = 0;

void SetState(State s, std::string status)
{
    {
        std::lock_guard lk(g_stateMutex);
        g_state = s;
        g_status = std::move(status);
    }
    g_stateCv.notify_all();
}

#ifdef DENEB_WITH_NVJPEG2K
struct Session {
    cudaStream_t stream = nullptr;
    nvjpeg2kHandle_t handle = nullptr;
    nvjpeg2kDecodeState_t state = nullptr;
    nvjpeg2kDecodeParams_t params = nullptr;
    nvjpeg2kStream_t js = nullptr;
    void* dev = nullptr;
    size_t devCap = 0;
    uint8_t* pinned = nullptr;
    size_t pinCap = 0;
};
Session* g_session = nullptr;  // intentionally never freed (CUDA teardown at exit is slow and fragile)
std::mutex g_decodeMutex;

void InitThread()
{
    const double t0 = NowMs();
    HMODULE m = LoadLibraryExW(L"nvjpeg2k_0.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!m) m = LoadLibraryW(L"nvjpeg2k_0.dll");
    if (!m) { SetState(State::Unavailable, "nvjpeg2k_0.dll not found"); return; }
    int count = 0;
    if (cudaGetDeviceCount(&count) != cudaSuccess || count <= 0) {
        SetState(State::Unavailable, "no CUDA device / driver");
        return;
    }
    cudaDeviceProp prop{};
    cudaGetDeviceProperties(&prop, 0);
    if (cudaSetDevice(0) != cudaSuccess || cudaFree(nullptr) != cudaSuccess) {
        SetState(State::Unavailable, "CUDA context creation failed");
        return;
    }
    auto* s = new Session;
    bool ok = cudaStreamCreateWithFlags(&s->stream, cudaStreamNonBlocking) == cudaSuccess &&
              nvjpeg2kCreateSimple(&s->handle) == NVJPEG2K_STATUS_SUCCESS &&
              nvjpeg2kDecodeStateCreate(s->handle, &s->state) == NVJPEG2K_STATUS_SUCCESS &&
              nvjpeg2kDecodeParamsCreate(&s->params) == NVJPEG2K_STATUS_SUCCESS &&
              nvjpeg2kStreamCreate(&s->js) == NVJPEG2K_STATUS_SUCCESS;
    if (!ok) {
        SetState(State::Unavailable, "nvJPEG2000 initialisation failed");
        return;
    }
    g_session = s;
    g_initMs = NowMs() - t0;
    Log("nvJPEG2000 ready on %s in %.1f ms", prop.name, g_initMs);
    SetState(State::Ready, Format("%s, init %.0f ms", prop.name, g_initMs));
    // Watch the GPU's load from now on: while other programs keep it busy, decodes may go to the CPU.
    char bus[32] = {};
    gpuload::Start(cudaDeviceGetPCIBusId(bus, int(sizeof(bus)), 0) == cudaSuccess ? bus : nullptr);
}

bool Reserve(void*& p, size_t& cap, size_t need, bool pinned)
{
    if (p && cap >= need) return true;
    if (p) pinned ? cudaFreeHost(p) : cudaFree(p);
    p = nullptr;
    cap = 0;
    cudaError_t e = pinned ? cudaHostAlloc(&p, need, cudaHostAllocDefault) : cudaMalloc(&p, need);
    if (e != cudaSuccess) { p = nullptr; return false; }
    cap = need;
    return true;
}
#endif
}

bool Compiled()
{
#ifdef DENEB_WITH_NVJPEG2K
    return true;
#else
    return false;
#endif
}

void StartInit()
{
#ifdef DENEB_WITH_NVJPEG2K
    {
        std::lock_guard lk(g_stateMutex);
        if (g_state != State::NotStarted) return;
        g_state = State::Initializing;
    }
    std::thread(InitThread).detach();
#else
    SetState(State::Unavailable, "built without nvJPEG2000");
#endif
}

State GetState()
{
    std::lock_guard lk(g_stateMutex);
    return g_state;
}

bool WaitReady(double timeoutMs)
{
    std::unique_lock lk(g_stateMutex);
    if (g_state == State::NotStarted) return false;
    g_stateCv.wait_for(lk, std::chrono::microseconds(int64_t(timeoutMs * 1000)),
        [] { return g_state == State::Ready || g_state == State::Unavailable; });
    return g_state == State::Ready;
}

double InitMs() { return g_initMs; }

std::string StatusText()
{
    std::lock_guard lk(g_stateMutex);
    switch (g_state) {
    case State::NotStarted: return "GPU decoder idle";
    case State::Initializing: return "GPU decoder starting";
    default: return g_status;
    }
}

bool Decode(const uint8_t* data, size_t size, Image& out, std::string& err, const std::atomic<bool>* abandon)
{
#ifdef DENEB_WITH_NVJPEG2K
    if (GetState() != State::Ready || !g_session) { err = "nvJPEG2000 not available"; return false; }
    auto abandoned = [&] { return abandon && abandon->load(); };
    std::lock_guard lk(g_decodeMutex);
    if (abandoned()) return false;
    Session& s = *g_session;
    const double t0 = NowMs();
    if (nvjpeg2kStreamParse(s.handle, data, size, 0, 0, s.js) != NVJPEG2K_STATUS_SUCCESS) {
        err = "nvJPEG2000: parse failed";
        return false;
    }
    nvjpeg2kImageInfo_t ii{};
    nvjpeg2kStreamGetImageInfo(s.js, &ii);
    if (ii.num_components < 1 || ii.num_components > 4) { err = "nvJPEG2000: unsupported component count"; return false; }
    nvjpeg2kImageComponentInfo_t ci[4]{};
    for (uint32_t c = 0; c < ii.num_components; ++c) nvjpeg2kStreamGetImageComponentInfo(s.js, &ci[c], c);
    const uint32_t nc = ii.num_components;
    const uint32_t w = ci[0].component_width, h = ci[0].component_height;
    uint32_t prec = 0;
    for (uint32_t c = 0; c < nc; ++c) {
        if (ci[c].sgn) { err = "nvJPEG2000: signed samples (CPU path)"; return false; }
        if (c < 3 && (ci[c].component_width != w || ci[c].component_height != h) && nc < 3) {
            err = "nvJPEG2000: subsampled components (CPU path)";
            return false;
        }
        prec = std::max<uint32_t>(prec, ci[c].precision);
    }
    if (prec > 16 || prec == 0) { err = "nvJPEG2000: precision > 16 (CPU path)"; return false; }
    const bool wide = prec > 8;
    const size_t bps = wide ? 2 : 1;
    const uint32_t outComps = nc;
    if (nc >= 3) nvjpeg2kDecodeParamsSetRGBOutput(s.params, 1);
    else nvjpeg2kDecodeParamsSetRGBOutput(s.params, 0);
    nvjpeg2kDecodeParamsSetOutputFormat(s.params, NVJPEG2K_FORMAT_INTERLEAVED);
    const size_t pitch = size_t(w) * outComps * bps;
    const size_t bytes = pitch * h;
    if (!Reserve(s.dev, s.devCap, bytes, false) || !Reserve(reinterpret_cast<void*&>(s.pinned), s.pinCap, bytes, true)) {
        err = "nvJPEG2000: out of GPU memory";
        return false;
    }
    void* planes[4] = {s.dev, nullptr, nullptr, nullptr};
    size_t pitches[4] = {pitch, 0, 0, 0};
    nvjpeg2kImage_t img{planes, pitches, wide ? NVJPEG2K_UINT16 : NVJPEG2K_UINT8, outComps};
    nvjpeg2kStatus_t st = nvjpeg2kDecodeImage(s.handle, s.state, s.js, s.params, &img, s.stream);
    if (st != NVJPEG2K_STATUS_SUCCESS) {
        err = Format("nvJPEG2000: decode failed (status %d)", int(st));
        return false;
    }
    if (cudaMemcpyAsync(s.pinned, s.dev, bytes, cudaMemcpyDeviceToHost, s.stream) != cudaSuccess ||
        cudaStreamSynchronize(s.stream) != cudaSuccess) {
        err = "nvJPEG2000: CUDA error";
        return false;
    }
    const double tGpu = NowMs();
    gpuload::AddOwnGpuMs(tGpu - t0);  // not counted as other programs' load
    if (abandoned()) return false;
    out.Allocate(w, h, nc, wide ? PixelType::U16 : PixelType::U8, prec);
    const uint8_t* src = s.pinned;
    if (out.channels == outComps) {
        ParallelRange(bytes, size_t(4) << 20, [&](size_t b, size_t e) { std::memcpy(out.pixels.data() + b, src + b, e - b); });
    } else {  // RGB -> RGBA (opaque alpha)
        const uint32_t maxv = wide ? 0xFFFFu : 0xFFu;
        ParallelRange(h, 16, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1; ++y) {
                if (wide) {
                    const uint16_t* sp = reinterpret_cast<const uint16_t*>(src + y * pitch);
                    uint16_t* dp = reinterpret_cast<uint16_t*>(out.Row(uint32_t(y)));
                    const uint16_t a = uint16_t(std::min<uint32_t>(maxv, (1u << prec) - 1));
                    for (uint32_t x = 0; x < w; ++x) { dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2]; dp[3] = a; sp += 3; dp += 4; }
                } else {
                    const uint8_t* sp = src + y * pitch;
                    uint8_t* dp = out.Row(uint32_t(y));
                    for (uint32_t x = 0; x < w; ++x) { dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2]; dp[3] = 255; sp += 3; dp += 4; }
                }
            }
        });
    }
    out.decoder = "nvJPEG2000 (GPU)";
    out.details = Format("%ux%u tiles", ii.num_tiles_x, ii.num_tiles_y);
    Log("nvJPEG2000 decode %ux%u x%u %u-bit: gpu %.1f ms, host copy %.1f ms", w, h, nc, prec, tGpu - t0, NowMs() - tGpu);
    return true;
#else
    (void)data; (void)size; (void)out; (void)abandon;
    err = "built without nvJPEG2000";
    return false;
#endif
}

} // namespace deneb::nvj2k
