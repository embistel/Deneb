#include "codec/nvj2k.h"

#include "cmyk.h"
#include "codec/codec.h"
#include "codec/gpuload.h"
#include "simd.h"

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
    // Encoder (made on first use: EnsureEncoder), and the state of the encodes of planes in Direct3D buffers.
    nvjpeg2kEncoder_t encoder = nullptr;
    nvjpeg2kEncodeState_t encState = nullptr;
    nvjpeg2kEncodeParams_t encParams = nullptr;
};
Session* g_session = nullptr;  // intentionally never freed (CUDA teardown at exit is slow and fragile)
std::mutex g_decodeMutex;      // one CUDA user at a time: decodes, and encodes of what is on the GPU

// Encodes of host pixels, a few at once (a job's files): while the GPU encodes one, the next one's pixels are on their way
// to it. A lane each: a state, a stream, the planes on the GPU, and two pieces of pinned memory the pixels go through.
struct EncodeLane {
    cudaStream_t stream = nullptr;
    cudaEvent_t sent[2] = {};
    nvjpeg2kEncodeState_t state = nullptr;
    nvjpeg2kEncodeParams_t params = nullptr;
    void* dev[4] = {};
    size_t cap[4] = {};
    void* pin = nullptr;
    size_t pinCap = 0;
    size_t growth = 0;  // GPU memory its encode may still take
    bool busy = false;
};
constexpr int kEncodeLanes = 3;
constexpr size_t kEncodePiece = size_t(8) << 20;
EncodeLane g_encodeLanes[kEncodeLanes];
std::mutex g_encodeLanesMutex;  // the busy flags, and the encoder's making
std::condition_variable g_encodeLaneFree;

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
    const double tLib = NowMs();
    int count = 0;
    if (cudaGetDeviceCount(&count) != cudaSuccess || count <= 0) {
        SetState(State::Unavailable, "no CUDA device / driver");
        return;
    }
    cudaDeviceProp prop{};
    cudaGetDeviceProperties(&prop, 0);
    const double tCuda = NowMs();
    if (cudaSetDevice(0) != cudaSuccess || cudaFree(nullptr) != cudaSuccess) {
        SetState(State::Unavailable, "CUDA context creation failed");
        return;
    }
    const double tContext = NowMs();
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
    Log("nvJPEG2000 ready on %s in %.1f ms (library %.1f, CUDA %.1f, its context %.1f, decoder %.1f)", prop.name, g_initMs,
        tLib - t0, tCuda - tLib, tContext - tCuda, NowMs() - tContext);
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

// The encoder (thread-safe, one for all states), with a state and its parameters made of it if there are none yet.
bool EnsureEncoder(Session& s, nvjpeg2kEncodeState_t& state, nvjpeg2kEncodeParams_t& params, std::string& err)
{
    std::lock_guard lk(g_encodeLanesMutex);
    if ((s.encoder || nvjpeg2kEncoderCreateSimple(&s.encoder) == NVJPEG2K_STATUS_SUCCESS) &&
        (state || nvjpeg2kEncodeStateCreate(s.encoder, &state) == NVJPEG2K_STATUS_SUCCESS) &&
        (params || nvjpeg2kEncodeParamsCreate(&params) == NVJPEG2K_STATUS_SUCCESS)) return true;
    err = "nvJPEG2000: encoder initialisation failed";
    return false;
}

// A lane's memory given back; the lane works again (EncodeJph makes what is missing).
void FreeLane(EncodeLane& l)
{
    if (l.stream) cudaStreamSynchronize(l.stream);  // (nothing goes on reading or writing it)
    if (l.state) nvjpeg2kEncodeStateDestroy(l.state);
    if (l.params) nvjpeg2kEncodeParamsDestroy(l.params);
    for (void*& d : l.dev) if (d) cudaFree(d);
    if (l.pin) cudaFreeHost(l.pin);
    for (cudaEvent_t& e : l.sent) if (e) cudaEventDestroy(e);
    if (l.stream) cudaStreamDestroy(l.stream);
    const bool busy = l.busy;
    l = EncodeLane{};
    l.busy = busy;
}

// A free lane for planes of bytes in all; a second one at a time only where the GPU has memory for it too (an encode takes
// 10 to 11 times its planes, as measured, the planes included), else once the others are done.
class LaneInUse {
public:
    explicit LaneInUse(size_t bytes)
    {
        std::unique_lock lk(g_encodeLanesMutex);
        for (;;) {
            bool others = false;
            size_t promised = 0;
            for (EncodeLane& l : g_encodeLanes)
                if (l.busy) others = true, promised += l.growth;
            for (EncodeLane& l : g_encodeLanes) {
                if (l.busy) continue;
                size_t have = 0, room = 0, total = 0;
                for (const size_t c : l.cap) have += c;
                l.growth = have < bytes ? (bytes - have) * 11 : 0;
                if (others && l.growth && (cudaMemGetInfo(&room, &total) != cudaSuccess || room < promised + l.growth)) continue;
                l.busy = true;
                lane_ = &l;
                return;
            }
            g_encodeLaneFree.wait(lk);
        }
    }
    ~LaneInUse()
    {
        {
            std::lock_guard lk(g_encodeLanesMutex);
            lane_->busy = false;
        }
        g_encodeLaneFree.notify_all();
    }
    LaneInUse(const LaneInUse&) = delete;
    LaneInUse& operator=(const LaneInUse&) = delete;
    EncodeLane& operator*() const { return *lane_; }
private:
    EncodeLane* lane_ = nullptr;
};

// n pixels of ch interleaved samples as nc planes, plane c at d + c * apart (bytes).
template <typename T>
void PartRow(const T* s, uint32_t ch, uint32_t nc, size_t n, uint8_t* d, size_t apart)
{
    size_t x = 0;
    if (ch == 1) {
        std::memcpy(d, s, n * sizeof(T));
        return;
    }
    if (ch == 4 && nc >= 3) {  // four registers of pixels to one of each plane
        const __m256i sort = sizeof(T) == 1
            ? _mm256_setr_epi8(0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15, 0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15)
            : _mm256_setr_epi8(0, 1, 8, 9, 2, 3, 10, 11, 4, 5, 12, 13, 6, 7, 14, 15, 0, 1, 8, 9, 2, 3, 10, 11, 4, 5, 12, 13, 6, 7, 14, 15);
        const __m256i join = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);
        constexpr size_t kStep = 32 / sizeof(T);
        for (; x + kStep <= n; x += kStep) {
            const __m256i* p = reinterpret_cast<const __m256i*>(s + x * 4);
            __m256i v[4];  // 8 bytes of each channel, in their order
            for (int i = 0; i < 4; ++i) v[i] = _mm256_permutevar8x32_epi32(_mm256_shuffle_epi8(_mm256_loadu_si256(p + i), sort), join);
            const __m256i rb0 = _mm256_unpacklo_epi64(v[0], v[1]), rb1 = _mm256_unpacklo_epi64(v[2], v[3]);
            const __m256i ga0 = _mm256_unpackhi_epi64(v[0], v[1]), ga1 = _mm256_unpackhi_epi64(v[2], v[3]);
            uint8_t* const q = d + x * sizeof(T);
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(q), _mm256_permute2x128_si256(rb0, rb1, 0x20));
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(q + apart), _mm256_permute2x128_si256(ga0, ga1, 0x20));
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(q + 2 * apart), _mm256_permute2x128_si256(rb0, rb1, 0x31));
            if (nc == 4) _mm256_storeu_si256(reinterpret_cast<__m256i*>(q + 3 * apart), _mm256_permute2x128_si256(ga0, ga1, 0x31));
        }
    }
    for (uint32_t c = 0; c < nc; ++c) {
        T* const q = reinterpret_cast<T*>(d + c * apart);
        for (size_t i = x; i < n; ++i) q[i] = s[i * ch + c];
    }
}

// The .jph of a planar input: Luciora's Htj2kCodec settings (as tools/mkjph.cpp always wrote them).
bool EncodePlanar(nvjpeg2kEncoder_t encoder, nvjpeg2kEncodeState_t state, nvjpeg2kEncodeParams_t params, cudaStream_t stream, void** data,
                  size_t* pitch, uint32_t w, uint32_t h, uint32_t nc, uint32_t prec, bool wide, JphEncodeOptions& opt, Buffer& out,
                  std::string& err)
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
    if (nvjpeg2kEncodeParamsSetEncodeConfig(params, &cfg) != NVJPEG2K_STATUS_SUCCESS) {
        err = "nvJPEG2000: encode configuration rejected";
        return false;
    }
    nvjpeg2kImage_t in{data, pitch, wide ? NVJPEG2K_UINT16 : NVJPEG2K_UINT8, nc};
    Buffer cs;
    size_t len = 0;
    for (int r = 0; r < std::max(1, opt.repeat); ++r) {
        const double t0 = NowMs();
        if (nvjpeg2kEncode(encoder, state, params, &in, stream) != NVJPEG2K_STATUS_SUCCESS ||
            cudaStreamSynchronize(stream) != cudaSuccess) {
            err = "nvJPEG2000: encode failed";
            return false;
        }
        opt.gpuMs = NowMs() - t0;
        if (nvjpeg2kEncodeRetrieveBitstream(encoder, state, nullptr, &len, stream) != NVJPEG2K_STATUS_SUCCESS || !len) {
            err = "nvJPEG2000: no bitstream";
            return false;
        }
        cs.Resize(len);
        if (nvjpeg2kEncodeRetrieveBitstream(encoder, state, cs.data(), &len, stream) != NVJPEG2K_STATUS_SUCCESS ||
            cudaStreamSynchronize(stream) != cudaSuccess) {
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
    const size_t rowBytes = size_t(w) * bps, bytes = rowBytes * h;
    void* data[4] = {};
    size_t pitch[4] = {};
    for (uint32_t c = 0; c < nc; ++c) pitch[c] = rowBytes;
    double t0 = NowMs();
    const LaneInUse in(bytes * nc);
    EncodeLane& l = *in;
    const double waited = NowMs() - t0;
    t0 = NowMs();
    if (!EnsureEncoder(*g_session, l.state, l.params, err)) return false;
    bool ok = l.stream || (cudaStreamCreateWithFlags(&l.stream, cudaStreamNonBlocking) == cudaSuccess &&
                           cudaEventCreateWithFlags(&l.sent[0], cudaEventDisableTiming | cudaEventBlockingSync) == cudaSuccess &&
                           cudaEventCreateWithFlags(&l.sent[1], cudaEventDisableTiming | cudaEventBlockingSync) == cudaSuccess);
    // The rows as planes, a piece at a time into pinned memory, which the GPU reads by itself (from other memory the driver
    // copies them first, in one thread), the next piece made while one is on its way.
    const uint32_t rows = uint32_t(std::clamp<size_t>(kEncodePiece / (rowBytes * nc), 1, h));
    const size_t piece = rowBytes * nc * rows;
    ok = ok && Reserve(l.pin, l.pinCap, piece * 2, true);
    for (uint32_t c = 0; c < nc && ok; ++c) {
        ok = Reserve(l.dev[c], l.cap[c], bytes, false);
        data[c] = l.dev[c];
    }
    for (uint32_t y0 = 0, k = 0; y0 < h && ok; y0 += rows, ++k) {
        const uint32_t n = std::min(rows, h - y0);
        uint8_t* const p = static_cast<uint8_t*>(l.pin) + (k & 1) * piece;
        ok = k < 2 || cudaEventSynchronize(l.sent[k & 1]) == cudaSuccess;  // (what was in this half is there)
        ParallelRange(n, std::max<size_t>((size_t(1) << 20) / (rowBytes * nc), 1), [&](size_t b, size_t e) {
            for (size_t r = b; r < e; ++r) {
                const uint8_t* s = img.Row(uint32_t(y0 + r));
                if (bps == 2) PartRow(reinterpret_cast<const uint16_t*>(s), ch, nc, w, p + r * rowBytes, n * rowBytes);
                else PartRow(s, ch, nc, w, p + r * rowBytes, n * rowBytes);
            }
        });
        for (uint32_t c = 0; c < nc && ok; ++c)
            ok = cudaMemcpyAsync(static_cast<uint8_t*>(l.dev[c]) + size_t(y0) * rowBytes, p + c * n * rowBytes, n * rowBytes,
                                 cudaMemcpyHostToDevice, l.stream) == cudaSuccess;
        ok = ok && cudaEventRecord(l.sent[k & 1], l.stream) == cudaSuccess;
    }
    if (ok && opt.repeat > 1) cudaStreamSynchronize(l.stream);  // (timed apart)
    opt.uploadMs = NowMs() - t0;
    if (!ok) {
        FreeLane(l);
        err = "nvJPEG2000: out of GPU memory";
        return false;
    }
    ok = EncodePlanar(g_session->encoder, l.state, l.params, l.stream, data, pitch, w, h, nc, prec, bps == 2, opt, out, err);
    if (!ok) FreeLane(l);
    else if (LogEnabled())
        Log("nvJPEG2000 encode %ux%u x%u %u-bit: waited %.1f ms, sent %.1f ms, encoded %.1f ms, fetched %.1f ms", w, h, nc, prec, waited,
            opt.uploadMs, opt.gpuMs, opt.bestMs - opt.gpuMs);
    return ok;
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
    if (!EnsureEncoder(s, s.encState, s.encParams, err)) return false;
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
    if (ok) ok = EncodePlanar(s.encoder, s.encState, s.encParams, s.stream, data, pitch, p.width, p.height, p.planes, p.precision, p.wide, opt, out, err);
    else err = "CUDA cannot map the Direct3D buffers";
    cudaGraphicsUnmapResources(int(p.planes), res, 0);  // D3D may use the buffers again after this
    return ok;
#else
    (void)p; (void)out; (void)opt;
    err = "built without nvJPEG2000";
    return false;
#endif
}

void StartEncoder()
{
    StartInit();
#ifdef DENEB_WITH_NVJPEG2K
    static std::atomic<bool> s_started{false};
    if (GetState() == State::Unavailable || s_started.exchange(true)) return;
    std::thread([] {
        if (WaitSettled(60000) != State::Ready) return;
        // A small picture encoded: the encoder is made and its kernels are loaded (a fifth of a second).
        const double t0 = NowMs();
        Image img;
        img.Allocate(256, 256, 3, PixelType::U8, 8);
        std::memset(img.pixels.data(), 0, img.pixels.size());
        Buffer out;
        std::string err;
        const bool ok = nvj2k::EncodeJph(img, out, err);
        Log("nvJPEG2000 encoder %s in %.1f ms", ok ? "ready" : err.c_str(), NowMs() - t0);
    }).detach();
#endif
}

void TrimEncoder()
{
#ifdef DENEB_WITH_NVJPEG2K
    std::lock_guard lk(g_encodeLanesMutex);
    for (EncodeLane& l : g_encodeLanes) {
        if (!l.busy) FreeLane(l);
    }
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
