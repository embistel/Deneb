#include "codec/nvj2k.h"

#include "cmyk.h"
#include "codec/codec.h"
#include "codec/gpuload.h"

#include <windows.h>
#ifdef DENEB_WITH_NVJPEG2K
#include <d3d11.h>
#endif

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

#ifdef DENEB_WITH_NVJPEG2K
#include <cuda_runtime_api.h>
#include <cuda_d3d11_interop.h>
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
    // Encoder (made on first use), and the device copies of host pixels it is fed.
    nvjpeg2kEncoder_t encoder = nullptr;
    nvjpeg2kEncodeState_t encState = nullptr;
    nvjpeg2kEncodeParams_t encParams = nullptr;
    void* encDev[4] = {};
    size_t encCap[4] = {};
};
Session* g_session = nullptr;  // intentionally never freed (CUDA teardown at exit is slow and fragile)
std::mutex g_decodeMutex;      // one CUDA user at a time: decodes and encodes alike

struct TileLane {
    cudaStream_t stream = nullptr;
    cudaEvent_t landed = nullptr;
    nvjpeg2kDecodeState_t state = nullptr;
    nvjpeg2kDecodeParams_t params = nullptr;
    nvjpeg2kStream_t js = nullptr;
    void* dev = nullptr;
    size_t devCap = 0;
    void* pin = nullptr;
    size_t pinCap = 0;
};
TileLane g_lanes[kTileLanes];
std::mutex g_lanesMutex;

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
    // nvJPEG on the same context, made here (its kernels loaded, its first buffers in place: about 15 ms) rather
    // than in the first photo's decode.
    WarmUpJpegGpu();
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

bool EnsureEncoder(Session& s, std::string& err)
{
    if (s.encoder) return true;
    if (nvjpeg2kEncoderCreateSimple(&s.encoder) != NVJPEG2K_STATUS_SUCCESS ||
        nvjpeg2kEncodeStateCreate(s.encoder, &s.encState) != NVJPEG2K_STATUS_SUCCESS ||
        nvjpeg2kEncodeParamsCreate(&s.encParams) != NVJPEG2K_STATUS_SUCCESS) {
        err = "nvJPEG2000: encoder initialisation failed";
        return false;
    }
    return true;
}

// The .jph of a planar input: Luciora's Htj2kCodec settings (as tools/mkjph.cpp always wrote them).
bool EncodePlanar(Session& s, void** data, size_t* pitch, uint32_t w, uint32_t h, uint32_t nc, uint32_t prec, bool wide,
                  JphEncodeOptions& opt, Buffer& out, std::string& err)
{
    nvjpeg2kImageComponentInfo_t comps[4];
    for (uint32_t c = 0; c < nc; ++c) comps[c] = nvjpeg2kImageComponentInfo_t{w, h, uint8_t(prec), 0};
    nvjpeg2kEncodeConfig_t cfg;
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.stream_type = NVJPEG2K_STREAM_J2K;
    cfg.color_space = nc >= 3 ? NVJPEG2K_COLORSPACE_SRGB : NVJPEG2K_COLORSPACE_GRAY;
    cfg.rsiz = NVJPEG2K_RSIZ_HT;
    cfg.image_width = w;
    cfg.image_height = h;
    if (w > opt.tileSize || h > opt.tileSize) {
        cfg.enable_tiling = 1;
        cfg.tile_width = std::min(w, opt.tileSize);
        cfg.tile_height = std::min(h, opt.tileSize);
    }
    cfg.num_components = nc;
    cfg.image_comp_info = comps;
    cfg.prog_order = NVJPEG2K_RPCL;
    cfg.num_layers = 1;
    cfg.mct_mode = nc >= 3 ? 1 : 0;
    const uint32_t minSide = std::min(cfg.enable_tiling ? cfg.tile_width : w, cfg.enable_tiling ? cfg.tile_height : h);
    uint32_t res = 1;
    while (res < 6 && (minSide >> res) >= 1) ++res;
    cfg.num_resolutions = res;
    cfg.code_block_w = 64;
    cfg.code_block_h = 64;
    cfg.encode_modes = NVJPEG2K_MODE_HT;
    cfg.irreversible = 0;
    if (nvjpeg2kEncodeParamsSetEncodeConfig(s.encParams, &cfg) != NVJPEG2K_STATUS_SUCCESS) {
        err = "nvJPEG2000: encode configuration rejected";
        return false;
    }
    nvjpeg2kImage_t in{data, pitch, wide ? NVJPEG2K_UINT16 : NVJPEG2K_UINT8, nc};
    Buffer cs;
    size_t len = 0;
    for (int r = 0; r < std::max(1, opt.repeat); ++r) {
        const double t0 = NowMs();
        if (nvjpeg2kEncode(s.encoder, s.encState, s.encParams, &in, s.stream) != NVJPEG2K_STATUS_SUCCESS ||
            cudaStreamSynchronize(s.stream) != cudaSuccess) {
            err = "nvJPEG2000: encode failed";
            return false;
        }
        if (nvjpeg2kEncodeRetrieveBitstream(s.encoder, s.encState, nullptr, &len, s.stream) != NVJPEG2K_STATUS_SUCCESS || !len) {
            err = "nvJPEG2000: no bitstream";
            return false;
        }
        cs.Resize(len);
        if (nvjpeg2kEncodeRetrieveBitstream(s.encoder, s.encState, cs.data(), &len, s.stream) != NVJPEG2K_STATUS_SUCCESS ||
            cudaStreamSynchronize(s.stream) != cudaSuccess) {
            err = "nvJPEG2000: bitstream retrieval failed";
            return false;
        }
        const double ms = NowMs() - t0;  // encode + bitstream download to the host
        if (r == 0) opt.firstMs = opt.bestMs = ms;
        else opt.bestMs = std::min(opt.bestMs, ms);
    }
    cs.Resize(len);
    WrapJphBoxes(out, w, h, nc, prec, cs.data(), len);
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
    // No NVIDIA driver (an Intel or AMD GPU alone): nothing to load or try, for every JPEG folder opened.
    if (!Expected()) {
        if (GetState() == State::NotStarted) SetState(State::Unavailable, "no NVIDIA driver / nvjpeg2k_0.dll");
        return;
    }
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

State WaitSettled(double timeoutMs)
{
    std::unique_lock lk(g_stateMutex);
    g_stateCv.wait_for(lk, std::chrono::microseconds(int64_t(timeoutMs * 1000)),
        [] { return g_state == State::Ready || g_state == State::Unavailable; });
    return g_state;
}

bool Expected()
{
#ifdef DENEB_WITH_NVJPEG2K
    static const bool found = [] {
        wchar_t dir[MAX_PATH], path[MAX_PATH];
        const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
        if (!n || n >= MAX_PATH) return false;
        if (GetFileAttributesW((std::wstring(dir, n) + L"\\nvcuda.dll").c_str()) == INVALID_FILE_ATTRIBUTES) return false;
        return SearchPathW(nullptr, L"nvjpeg2k_0.dll", nullptr, MAX_PATH, path, nullptr) != 0;  // the program's folder first
    }();
    return found;
#else
    return false;
#endif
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

TileLanes::TileLanes()
{
#ifdef DENEB_WITH_NVJPEG2K
    if (GetState() != State::Ready || !g_session || !g_lanesMutex.try_lock()) return;
    ok_ = true;
#endif
}

TileLanes::~TileLanes()
{
#ifdef DENEB_WITH_NVJPEG2K
    if (ok_) g_lanesMutex.unlock();
#endif
}

const uint8_t* TileLanes::Decode(int lane, const uint8_t* data, size_t size, uint32_t w, uint32_t h, uint32_t channels,
                                 uint32_t bytes, std::string& err)
{
#ifdef DENEB_WITH_NVJPEG2K
    if (!ok_ || lane < 0 || lane >= kTileLanes) { err = "no nvJPEG2000 lane"; return nullptr; }
    TileLane& l = g_lanes[lane];
    const nvjpeg2kHandle_t handle = g_session->handle;
    if (!l.js && (cudaStreamCreateWithFlags(&l.stream, cudaStreamNonBlocking) != cudaSuccess ||
                  cudaEventCreateWithFlags(&l.landed, cudaEventDisableTiming | cudaEventBlockingSync) != cudaSuccess ||
                  nvjpeg2kDecodeStateCreate(handle, &l.state) != NVJPEG2K_STATUS_SUCCESS ||
                  nvjpeg2kDecodeParamsCreate(&l.params) != NVJPEG2K_STATUS_SUCCESS ||
                  nvjpeg2kStreamCreate(&l.js) != NVJPEG2K_STATUS_SUCCESS)) {
        l = TileLane{};
        err = "nvJPEG2000: no lane";
        return nullptr;
    }
    const double t0 = NowMs();
    if (nvjpeg2kStreamParse(handle, data, size, 0, 0, l.js) != NVJPEG2K_STATUS_SUCCESS) { err = "nvJPEG2000: parse failed"; return nullptr; }
    nvjpeg2kImageInfo_t ii{};
    nvjpeg2kStreamGetImageInfo(l.js, &ii);
    if (ii.num_components != channels || channels < 1 || channels > 4) { err = "nvJPEG2000: another component count"; return nullptr; }
    for (uint32_t c = 0; c < channels; ++c) {
        nvjpeg2kImageComponentInfo_t ci{};
        nvjpeg2kStreamGetImageComponentInfo(l.js, &ci, c);
        if (ci.sgn || ci.component_width != w || ci.component_height != h || ci.precision > 16 || (ci.precision > 8) != (bytes == 2)) {
            err = "nvJPEG2000: a tile for the CPU";
            return nullptr;
        }
    }
    const size_t pitch = size_t(w) * channels * bytes, total = pitch * h;
    if (!Reserve(l.dev, l.devCap, total, false) || !Reserve(l.pin, l.pinCap, total, true)) { err = "nvJPEG2000: out of GPU memory"; return nullptr; }
    nvjpeg2kDecodeParamsSetRGBOutput(l.params, channels >= 3 ? 1 : 0);
    nvjpeg2kDecodeParamsSetOutputFormat(l.params, NVJPEG2K_FORMAT_INTERLEAVED);
    void* planes[4] = {l.dev, nullptr, nullptr, nullptr};
    size_t pitches[4] = {pitch, 0, 0, 0};
    nvjpeg2kImage_t img{planes, pitches, bytes == 2 ? NVJPEG2K_UINT16 : NVJPEG2K_UINT8, channels};
    if (nvjpeg2kDecodeImage(handle, l.state, l.js, l.params, &img, l.stream) != NVJPEG2K_STATUS_SUCCESS ||
        cudaMemcpyAsync(l.pin, l.dev, total, cudaMemcpyDeviceToHost, l.stream) != cudaSuccess ||
        cudaEventRecord(l.landed, l.stream) != cudaSuccess || cudaEventSynchronize(l.landed) != cudaSuccess) {
        cudaStreamSynchronize(l.stream);
        err = "nvJPEG2000: a tile's decode failed";
        return nullptr;
    }
    gpuload::AddOwnGpuMs((NowMs() - t0) / kTileLanes);  // not counted as other programs' load (the lanes overlap)
    return static_cast<const uint8_t*>(l.pin);
#else
    (void)lane; (void)data; (void)size; (void)w; (void)h; (void)channels; (void)bytes;
    err = "built without nvJPEG2000";
    return nullptr;
#endif
}

bool Decode(const uint8_t* data, size_t size, Image& out, std::string& err, const std::atomic<bool>* abandon, bool wait)
{
#ifdef DENEB_WITH_NVJPEG2K
    if (GetState() != State::Ready || !g_session) { err = "nvJPEG2000 not available"; return false; }
    auto abandoned = [&] { return abandon && abandon->load(); };
    std::unique_lock lk(g_decodeMutex, std::defer_lock);
    if (wait) lk.lock();
    else if (!lk.try_lock()) { err = kBusy; return false; }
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
    (void)data; (void)size; (void)out; (void)abandon; (void)wait;
    err = "built without nvJPEG2000";
    return false;
#endif
}

// ---------------------------------------------------------------------------------------------- encoder
bool EncodeReady()
{
    return GetState() == State::Ready;
}

bool EncodeJph(const Image& img, Buffer& out, std::string& err, JphEncodeOptions& opt)
{
#ifdef DENEB_WITH_NVJPEG2K
    if (!EncodeReady() || !g_session) { err = "nvJPEG2000 is not available"; return false; }
    if (img.type == PixelType::F32 || !img.width || !img.height) { err = "JPH export supports 8/16-bit integer images"; return false; }
    if (img.IsRawBayer()) {  // a camera RAW's mosaic: its developed pixels (one demosaiced RGB pixel a sensor site)
        const ImagePtr developed = DevelopRawImage(img);
        return developed ? EncodeJph(*developed, out, err, opt) : (err = "the RAW could not be developed", false);
    }
    if (img.IsCmyk()) {  // CMYK inks: the sRGB they are shown as (cmyk.h), as OpenJPH's EncodeJph has them
        const ImagePtr rgb = CmykToRgbImage(img);
        return rgb ? EncodeJph(*rgb, out, err, opt) : (err = "the CMYK colours could not be converted", false);
    }
    const uint32_t nc = img.srcChannels == 3 ? 3 : img.srcChannels == 1 ? 1 : img.channels;
    const uint32_t prec = img.type == PixelType::U8 ? 8 : img.bitDepth;
    const size_t bps = BytesPerSample(img.type);
    const uint32_t w = img.width, h = img.height, ch = img.channels;
    const size_t bytes = size_t(w) * h * bps;
    std::lock_guard lk(g_decodeMutex);
    Session& s = *g_session;
    if (!EnsureEncoder(s, err)) return false;
    void* data[4] = {};
    size_t pitch[4] = {};
    const double t0 = NowMs();
    // Interleaved -> planar, one upload per plane (a gray image is its own plane).
    Buffer host(size_t(nc) * bytes);
    for (uint32_t c = 0; c < nc; ++c) {
        uint8_t* dst = host.data() + size_t(c) * bytes;
        if (nc == 1 && ch == 1) {
            std::memcpy(dst, img.pixels.data(), bytes);
        } else {
            ParallelRange(h, 16, [&](size_t b, size_t e) {
                for (size_t y = b; y < e; ++y) {
                    const uint8_t* row = img.Row(uint32_t(y));
                    for (uint32_t x = 0; x < w; ++x) std::memcpy(dst + (y * w + x) * bps, row + (size_t(x) * ch + c) * bps, bps);
                }
            });
        }
        pitch[c] = size_t(w) * bps;
    }
    bool ok = true;
    for (uint32_t c = 0; c < nc && ok; ++c) {
        ok = Reserve(s.encDev[c], s.encCap[c], bytes, false) && cudaMemcpy(s.encDev[c], host.data() + size_t(c) * bytes, bytes, cudaMemcpyHostToDevice) == cudaSuccess;
        data[c] = s.encDev[c];
    }
    opt.uploadMs = NowMs() - t0;
    if (!ok) { err = "nvJPEG2000: out of GPU memory"; return false; }
    return EncodePlanar(s, data, pitch, w, h, nc, prec, bps == 2, opt, out, err);
#else
    (void)img; (void)out; (void)opt;
    err = "built without nvJPEG2000";
    return false;
#endif
}

bool EncodeJphFromGpu(GpuPlaneSet& p, Buffer& out, std::string& err, JphEncodeOptions& opt)
{
#ifdef DENEB_WITH_NVJPEG2K
    if (!EncodeReady() || !g_session) { err = "nvJPEG2000 is not available"; return false; }
    if (!p.ctx || p.planes < 1 || p.planes > 4 || !p.width || !p.height) { err = "nvJPEG2000: no planes to encode"; return false; }
    std::lock_guard lk(g_decodeMutex);
    Session& s = *g_session;
    if (!EnsureEncoder(s, err)) return false;
    // Registration is expensive: once per buffer, for as long as its owner keeps it.
    cudaGraphicsResource_t res[4];
    for (uint32_t c = 0; c < p.planes; ++c) {
        if (!p.registration[c]) {
            cudaGraphicsResource_t r = nullptr;
            const cudaError_t e = cudaGraphicsD3D11RegisterResource(&r, p.buffer[c], cudaGraphicsRegisterFlagsNone);
            if (e != cudaSuccess) {  // another GPU than CUDA's, a software device, ...: the caller goes through the host
                Log("nvJPEG2000: Direct3D buffer not registered with CUDA (%s)", cudaGetErrorString(e));
                err = Format("CUDA cannot map the Direct3D buffers (%s)", cudaGetErrorString(e));
                return false;
            }
            p.registration[c] = r;
        }
        res[c] = static_cast<cudaGraphicsResource_t>(p.registration[c]);
    }
    p.ctx->Flush();  // everything D3D was told to write is submitted: the map itself waits for it to be done
    void* data[4] = {};
    size_t pitch[4] = {p.pitch, p.pitch, p.pitch, p.pitch};
    bool ok = cudaGraphicsMapResources(int(p.planes), res, 0) == cudaSuccess;
    for (uint32_t c = 0; ok && c < p.planes; ++c) {
        size_t size = 0;
        ok = cudaGraphicsResourceGetMappedPointer(&data[c], &size, res[c]) == cudaSuccess && size >= size_t(p.pitch) * p.height;
    }
    if (ok) ok = EncodePlanar(s, data, pitch, p.width, p.height, p.planes, p.precision, p.wide, opt, out, err);
    else err = "CUDA cannot map the Direct3D buffers";
    cudaGraphicsUnmapResources(int(p.planes), res, 0);  // D3D may use the buffers again after this
    return ok;
#else
    (void)p; (void)out; (void)opt;
    err = "built without nvJPEG2000";
    return false;
#endif
}

void UnregisterGpu(void*& registration)
{
#ifdef DENEB_WITH_NVJPEG2K
    if (!registration) return;
    std::lock_guard lk(g_decodeMutex);
    cudaGraphicsUnregisterResource(static_cast<cudaGraphicsResource_t>(registration));  // before its buffer goes away
    registration = nullptr;
#endif
}

} // namespace deneb::nvj2k
