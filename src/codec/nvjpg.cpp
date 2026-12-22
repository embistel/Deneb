#include "codec/nvjpg.h"

#include "codec/gpuload.h"
#include "codec/nvj2k.h"
#include "util.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <vector>

#ifdef DENEB_WITH_NVJPEG
#include <cuda_runtime_api.h>
#include <nvjpeg.h>
#endif

namespace deneb::nvjpg {

namespace {
#ifdef DENEB_WITH_NVJPEG
struct Session {
    bool tried = false, ok = false;
    std::string why;
    cudaStream_t cs = nullptr;
    nvjpegHandle_t handle = nullptr;
    nvjpegJpegDecoder_t decoder = nullptr;
    nvjpegJpegStream_t stream = nullptr;
    nvjpegDecodeParams_t params = nullptr;
    // The decode state and its buffers grow to the largest image decoded: made anew after a large one, so the GPU
    // memory it took goes back (to Direct3D, other programs).
    nvjpegJpegState_t state = nullptr;
    nvjpegBufferPinned_t pinBuf = nullptr;
    nvjpegBufferDevice_t devBuf = nullptr;
    void* out = nullptr;  // the decoded pixels, interleaved RGB or gray, on the GPU
    size_t outCap = 0;
    uint8_t* stage[2] = {};  // pinned: the pixels on their way to host memory, a band of rows at a time
    size_t stageCap = 0;
    cudaEvent_t landed[2] = {};
};
std::timed_mutex g_mutex;  // one decode at a time: one state, one set of buffers
Session g_s;

// A TIFF's tiles (TileLane): kept from file to file, but for more memory than kKeepBytes.
struct Lane {
    std::mutex busy;
    cudaStream_t cs = nullptr;
    cudaEvent_t landed = nullptr;
    nvjpegJpegState_t state = nullptr;
    void* dev = nullptr;
    void* pin = nullptr;
    size_t cap = 0;
    int batch = 0, format = -1;  // what the state is initialised for
    uint64_t need = 0;
};
Lane g_lanes[kTileLanes];

void DropLane(Lane& l)
{
    if (l.state) nvjpegJpegStateDestroy(l.state);
    if (l.dev) cudaFree(l.dev);
    if (l.pin) cudaFreeHost(l.pin);
    l.state = nullptr;
    l.dev = l.pin = nullptr;
    l.cap = 0;
    l.batch = 0;
    l.need = 0;
}

constexpr size_t kStageBytes = size_t(16) << 20;   // a band of rows to host memory while the CPU spreads the last one
constexpr size_t kKeepBytes = size_t(768) << 20;   // a decode that took more GPU memory than this gives it back after

void DropState(Session& s)
{
    if (s.state) nvjpegJpegStateDestroy(s.state);
    if (s.pinBuf) nvjpegBufferPinnedDestroy(s.pinBuf);
    if (s.devBuf) nvjpegBufferDeviceDestroy(s.devBuf);
    if (s.out) cudaFree(s.out);
    s.state = nullptr;
    s.pinBuf = nullptr;
    s.devBuf = nullptr;
    s.out = nullptr;
    s.outCap = 0;
}

bool MakeState(Session& s)
{
    if (s.state) return true;
    if (nvjpegDecoderStateCreate(s.handle, s.decoder, &s.state) != NVJPEG_STATUS_SUCCESS ||
        nvjpegBufferPinnedCreate(s.handle, nullptr, &s.pinBuf) != NVJPEG_STATUS_SUCCESS ||
        nvjpegBufferDeviceCreate(s.handle, nullptr, &s.devBuf) != NVJPEG_STATUS_SUCCESS ||
        nvjpegStateAttachPinnedBuffer(s.state, s.pinBuf) != NVJPEG_STATUS_SUCCESS ||
        nvjpegStateAttachDeviceBuffer(s.state, s.devBuf) != NVJPEG_STATUS_SUCCESS) {
        DropState(s);
        return false;
    }
    return true;
}

// What a decode takes on the GPU at its peak: its output, about 3.3 bytes a pixel and 3.2 a coded sample for the
// coefficients and the Huffman decoder's work (measured: 11.1 bytes a pixel in all at 4:2:0, 15.9 at 4:4:4, from 24
// to 393 MP).
uint64_t NeedBytes(uint64_t w, uint64_t h, uint64_t samples, unsigned nc)
{
    return w * h * (nc == 1 ? 1 : 3) + w * h * 33 / 10 + samples * 32 / 10 + (uint64_t(64) << 20);
}

// Only with room left beside it: Direct3D keeps the picture in the same memory and other programs may want some
// (1 GB, or an eighth of a larger GPU's). False with why when it does not fit (or the free memory is unknown).
bool Fits(uint64_t w, uint64_t h, uint64_t need, std::string& why)
{
    size_t freeB = 0, totalB = 0;
    if (cudaMemGetInfo(&freeB, &totalB) != cudaSuccess) {
        why = "the GPU's free memory is unknown";
        return false;
    }
    const uint64_t reserve = std::max<uint64_t>(uint64_t(1) << 30, uint64_t(totalB) / 8);
    if (need + reserve <= freeB) return true;
    why = Format("it needs %.1f GB of GPU memory, %.1f GB free", double(need) / 1e9, double(freeB) / 1e9);
    Log("nvJPEG: %llux%llu would take about %.0f MB of GPU memory, %.0f MB free: decoded on the CPU", (unsigned long long)w,
        (unsigned long long)h, double(need) / 1e6, double(freeB) / 1e6);
    return false;
}

// Made on the first decode, once nvj2k's CUDA session is up (a few ms): nvJPEG's own handle, decoder and buffers.
bool Open(Session& s)
{
    if (s.tried) return s.ok;
    s.tried = true;
    const double t0 = NowMs();
    // Delay-loaded: never called before the DLL is known to be there (a missing one would raise an exception).
    HMODULE m = LoadLibraryExW(L"nvjpeg64_13.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!m) m = LoadLibraryW(L"nvjpeg64_13.dll");
    if (!m) {
        s.why = "nvjpeg64_13.dll not found";
        Log("nvJPEG: %s (JPEG decodes on the CPU)", s.why.c_str());
        return false;
    }
    const bool ok = cudaStreamCreateWithFlags(&s.cs, cudaStreamNonBlocking) == cudaSuccess &&
                    nvjpegCreateEx(NVJPEG_BACKEND_DEFAULT, nullptr, nullptr, NVJPEG_FLAGS_UPSAMPLING_WITH_INTERPOLATION,
                                   &s.handle) == NVJPEG_STATUS_SUCCESS &&
                    nvjpegDecoderCreate(s.handle, NVJPEG_BACKEND_GPU_HYBRID, &s.decoder) == NVJPEG_STATUS_SUCCESS &&
                    nvjpegJpegStreamCreate(s.handle, &s.stream) == NVJPEG_STATUS_SUCCESS &&
                    nvjpegDecodeParamsCreate(s.handle, &s.params) == NVJPEG_STATUS_SUCCESS &&
                    cudaEventCreateWithFlags(&s.landed[0], cudaEventDisableTiming) == cudaSuccess &&
                    cudaEventCreateWithFlags(&s.landed[1], cudaEventDisableTiming) == cudaSuccess && MakeState(s);
    if (!ok) {
        s.why = "nvJPEG initialisation failed";
        Log("nvJPEG: %s (JPEG decodes on the CPU)", s.why.c_str());
        return false;
    }
    s.ok = true;
    Log("nvJPEG ready in %.1f ms (GPU-assisted Huffman decode)", NowMs() - t0);
    return true;
}
#endif
} // namespace

bool Compiled()
{
#ifdef DENEB_WITH_NVJPEG
    return true;
#else
    return false;
#endif
}

std::string StatusText()
{
#ifdef DENEB_WITH_NVJPEG
    std::lock_guard lk(g_mutex);
    if (!g_s.tried) return nvj2k::GetState() == nvj2k::State::Ready ? "ready (made on the first JPEG)" : nvj2k::StatusText();
    return g_s.ok ? "ready" : g_s.why;
#else
    return "built without nvJPEG";
#endif
}

namespace {
std::mutex g_warmMutex;
std::condition_variable g_warmCv;
bool g_warm = false;
} // namespace

void MarkWarm()
{
    {
        std::lock_guard lk(g_warmMutex);
        g_warm = true;
    }
    g_warmCv.notify_all();
}

bool WaitWarm(int ms)
{
    std::unique_lock lk(g_warmMutex);
    return g_warmCv.wait_for(lk, std::chrono::milliseconds(std::max(0, ms)), [] { return g_warm; });
}

std::string MemoryWhyNot(uint64_t width, uint64_t height, uint64_t samples, unsigned components)
{
    std::string why;
#ifdef DENEB_WITH_NVJPEG
    if (nvj2k::GetState() == nvj2k::State::Ready) Fits(width, height, NeedBytes(width, height, samples, components), why);
#else
    (void)width; (void)height; (void)samples; (void)components;
#endif
    return why;
}

TileLane::TileLane(int index, uint32_t w, uint32_t h, bool gray, uint32_t count) : index_(index), w_(w), h_(h), count_(count), gray_(gray)
{
#ifdef DENEB_WITH_NVJPEG
    if (index < 0 || index >= kTileLanes || nvj2k::GetState() != nvj2k::State::Ready) { why_ = "CUDA is not up"; return; }
    Lane& l = g_lanes[index];
    if (!l.busy.try_lock()) { why_ = "the GPU was decoding another image"; return; }
    const auto fail = [&](const std::string& why) {
        DropLane(l);
        l.busy.unlock();
        why_ = why;
    };
    {   // nvJPEG's handle, made with the first decode's session (its warm-up holds the lock for a moment)
        std::unique_lock lk(g_mutex, std::defer_lock);
        if (!lk.try_lock_for(std::chrono::milliseconds(40)) || !Open(g_s)) { fail("nvJPEG is busy or unavailable"); return; }
    }
    const size_t bytes = size_t(w) * h * (gray ? 1 : 3) * count;
    const uint64_t need = NeedBytes(w, uint64_t(h) * count, uint64_t(w) * h * count * (gray ? 1 : 3), gray ? 1 : 3);
    std::string why;
    if (need > l.need && !Fits(w, uint64_t(h) * count, need - l.need, why)) { fail(why); return; }
    if (!l.cs && (cudaStreamCreateWithFlags(&l.cs, cudaStreamNonBlocking) != cudaSuccess ||
                  cudaEventCreateWithFlags(&l.landed, cudaEventDisableTiming | cudaEventBlockingSync) != cudaSuccess))
        { fail("no CUDA stream"); return; }
    if (l.cap < bytes) {
        if (l.dev) cudaFree(l.dev);
        if (l.pin) cudaFreeHost(l.pin);
        l.dev = l.pin = nullptr;
        l.cap = 0;
        if (cudaMalloc(&l.dev, bytes) != cudaSuccess || cudaHostAlloc(&l.pin, bytes, cudaHostAllocDefault) != cudaSuccess)
            { fail("out of GPU memory"); return; }
        l.cap = bytes;
    }
    if (!l.state && nvjpegJpegStateCreate(g_s.handle, &l.state) != NVJPEG_STATUS_SUCCESS) { fail("nvJPEG could not start"); return; }
    const int format = gray ? NVJPEG_OUTPUT_Y : NVJPEG_OUTPUT_RGBI;
    if (l.batch != int(count) || l.format != format) {
        if (nvjpegDecodeBatchedInitialize(g_s.handle, l.state, int(count), 1, nvjpegOutputFormat_t(format)) != NVJPEG_STATUS_SUCCESS)
            { fail("nvJPEG refused the batch"); return; }
        l.batch = int(count);
        l.format = format;
    }
    l.need = std::max(l.need, need);
    ok_ = true;
#else
    why_ = "built without nvJPEG";
#endif
}

TileLane::~TileLane()
{
#ifdef DENEB_WITH_NVJPEG
    if (!ok_) return;
    Lane& l = g_lanes[index_];
    if (l.need > kKeepBytes) DropLane(l);
    l.busy.unlock();
#endif
}

const uint8_t* TileLane::Decode(const uint8_t* const* data, const size_t* sizes, std::string& err)
{
#ifdef DENEB_WITH_NVJPEG
    if (!ok_) { err = why_; return nullptr; }
    Lane& l = g_lanes[index_];
    if (!l.state) { err = "nvJPEG failed before"; return nullptr; }
    const size_t pitch = size_t(w_) * (gray_ ? 1 : 3), bytes = pitch * h_;
    std::vector<nvjpegImage_t> img(count_);
    for (uint32_t i = 0; i < count_; ++i) {
        img[i] = {};
        img[i].channel[0] = static_cast<unsigned char*>(l.dev) + bytes * i;
        img[i].pitch[0] = pitch;
    }
    const double t0 = NowMs();
    const nvjpegStatus_t st = nvjpegDecodeBatched(g_s.handle, l.state, data, sizes, img.data(), l.cs);
    if (st != NVJPEG_STATUS_SUCCESS || cudaMemcpyAsync(l.pin, l.dev, bytes * count_, cudaMemcpyDeviceToHost, l.cs) != cudaSuccess ||
        cudaEventRecord(l.landed, l.cs) != cudaSuccess || cudaEventSynchronize(l.landed) != cudaSuccess) {
        err = Format("nvJPEG failed on a batch of tiles (status %d)", int(st));
        cudaStreamSynchronize(l.cs);
        DropLane(l);  // a fresh state for the next file
        return nullptr;
    }
    gpuload::AddOwnGpuMs((NowMs() - t0) / kTileLanes);  // not counted as other programs' load (the lanes overlap)
    return static_cast<const uint8_t*>(l.pin);
#else
    (void)data; (void)sizes;
    err = why_;
    return nullptr;
#endif
}

bool Decode(const uint8_t* data, size_t size, Image& out, std::string& err, bool wait)
{
#ifdef DENEB_WITH_NVJPEG
    // err: why the CPU decodes it instead (the info panel's Decoder line); empty without a GPU to decode on.
    const nvj2k::State st0 = nvj2k::GetState();  // CUDA comes up with the JPEG 2000 decoder
    if (st0 != nvj2k::State::Ready) {
        if (st0 != nvj2k::State::Unavailable) err = "the GPU decoder starts after the first frame";
        return false;
    }
    // The GPU on another file (a read-ahead of a large one can take it for most of a second): the image wanted now
    // waits a moment, a read-ahead not at all, and the CPU takes it.
    std::unique_lock lk(g_mutex, std::defer_lock);
    if (wait ? !lk.try_lock_for(std::chrono::milliseconds(40)) : !lk.try_lock()) {
        err = "the GPU was decoding another image";
        return false;
    }
    Session& s = g_s;
    if (!Open(s) || !MakeState(s)) {
        err = s.why.empty() ? "nvJPEG could not start" : s.why;
        return false;
    }
    const double t0 = NowMs();
    err = "nvJPEG cannot decode this JPEG";  // (until it is known to)
    if (nvjpegJpegStreamParse(s.handle, data, size, 0, 0, s.stream) != NVJPEG_STATUS_SUCCESS) return false;
    unsigned w = 0, h = 0, nc = 0, prec = 0;
    nvjpegJpegStreamGetFrameDimensions(s.stream, &w, &h);
    nvjpegJpegStreamGetComponentsNum(s.stream, &nc);
    nvjpegJpegStreamGetSamplePrecision(s.stream, &prec);
    nvjpegChromaSubsampling_t css = NVJPEG_CSS_UNKNOWN;
    nvjpegJpegStreamGetChromaSubsampling(s.stream, &css);
    if (!w || !h || prec != 8 || (nc != 1 && nc != 3) || css == NVJPEG_CSS_UNKNOWN) return false;
    const bool gray = nc == 1;
    nvjpegDecodeParamsSetOutputFormat(s.params, gray ? NVJPEG_OUTPUT_Y : NVJPEG_OUTPUT_RGBI);
    nvjpegDecodeParamsSetROI(s.params, 0, 0, -1, -1);
    int unsupported = 1;
    if (nvjpegDecoderJpegSupported(s.decoder, s.stream, s.params, &unsupported) != NVJPEG_STATUS_SUCCESS || unsupported) return false;
    uint64_t samples = 0;
    for (unsigned c = 0; c < nc; ++c) {
        unsigned cw = 0, ch = 0;
        nvjpegJpegStreamGetComponentDimensions(s.stream, c, &cw, &ch);
        samples += uint64_t(cw) * ch;
    }
    const size_t pitch = size_t(w) * (gray ? 1 : 3), outBytes = pitch * h;
    const uint64_t need = NeedBytes(w, h, samples, nc);
    if (!Fits(w, h, need, err)) return false;
    err = "out of GPU memory";
    if (s.outCap < outBytes) {
        if (s.out) cudaFree(s.out);
        s.out = nullptr;
        s.outCap = 0;
        if (cudaMalloc(&s.out, outBytes) != cudaSuccess) {
            s.out = nullptr;
            return false;
        }
        s.outCap = outBytes;
    }
    nvjpegImage_t img{};
    img.channel[0] = static_cast<unsigned char*>(s.out);
    img.pitch[0] = pitch;
    nvjpegStatus_t st = nvjpegDecodeJpegHost(s.handle, s.decoder, s.state, s.params, s.stream);
    const double tHost = NowMs();
    if (st == NVJPEG_STATUS_SUCCESS) st = nvjpegDecodeJpegTransferToDevice(s.handle, s.decoder, s.state, s.stream, s.cs);
    if (st == NVJPEG_STATUS_SUCCESS) st = nvjpegDecodeJpegDevice(s.handle, s.decoder, s.state, &img, s.cs);
    if (st == NVJPEG_STATUS_SUCCESS && cudaStreamSynchronize(s.cs) != cudaSuccess) st = NVJPEG_STATUS_EXECUTION_FAILED;
    if (st != NVJPEG_STATUS_SUCCESS) {
        err = Format("nvJPEG failed (status %d)", int(st));
        Log("nvJPEG: %ux%u failed (status %d): decoded on the CPU", w, h, int(st));
        DropState(s);  // a fresh state for the next one
        return false;
    }
    const double tGpu = NowMs();
    gpuload::AddOwnGpuMs(tGpu - tHost);  // not counted as other programs' load
    // To host memory a band of rows at a time, through two pinned buffers: while one band crosses the bus the CPU
    // spreads the one before into the image's rows (RGB to RGBA).
    const size_t bandRows = std::max<size_t>(1, kStageBytes / pitch), bandBytes = bandRows * pitch;
    if (s.stageCap < bandBytes) {
        for (uint8_t*& p : s.stage) {
            if (p) cudaFreeHost(p);
            p = nullptr;
        }
        s.stageCap = 0;
        if (cudaHostAlloc(reinterpret_cast<void**>(&s.stage[0]), bandBytes, cudaHostAllocDefault) != cudaSuccess ||
            cudaHostAlloc(reinterpret_cast<void**>(&s.stage[1]), bandBytes, cudaHostAllocDefault) != cudaSuccess) {
            for (uint8_t*& p : s.stage) {
                if (p) cudaFreeHost(p);
                p = nullptr;
            }
            return false;
        }
        s.stageCap = bandBytes;
    }
    out.Allocate(w, h, gray ? 1 : 3, PixelType::U8, 8);
    const size_t bands = (size_t(h) + bandRows - 1) / bandRows;
    const auto send = [&](size_t b) {
        const size_t y0 = b * bandRows, rows = std::min(bandRows, size_t(h) - y0);
        return cudaMemcpyAsync(s.stage[b & 1], static_cast<const uint8_t*>(s.out) + y0 * pitch, rows * pitch, cudaMemcpyDeviceToHost,
                               s.cs) == cudaSuccess &&
               cudaEventRecord(s.landed[b & 1], s.cs) == cudaSuccess;
    };
    bool moved = send(0);
    for (size_t b = 0; b < bands && moved; ++b) {
        if (b + 1 < bands) moved = send(b + 1);
        if (!moved || cudaEventSynchronize(s.landed[b & 1]) != cudaSuccess) {
            moved = false;
            break;
        }
        const uint8_t* src = s.stage[b & 1];
        const size_t y0 = b * bandRows, rows = std::min(bandRows, size_t(h) - y0);
        ParallelRange(rows, 8, [&](size_t r0, size_t r1) {
            for (size_t r = r0; r < r1; ++r) {
                const uint8_t* sp = src + r * pitch;
                uint8_t* dp = out.Row(uint32_t(y0 + r));
                if (gray) {
                    std::memcpy(dp, sp, w);
                } else {
                    for (unsigned x = 0; x < w; ++x, sp += 3, dp += 4) {
                        dp[0] = sp[0];
                        dp[1] = sp[1];
                        dp[2] = sp[2];
                        dp[3] = 255;
                    }
                }
            }
        });
    }
    if (!moved) {
        cudaStreamSynchronize(s.cs);
        err = "nvJPEG: copy to host memory failed";
        Log("%s", err.c_str());
        out = Image{};
        return false;
    }
    if (need > kKeepBytes) DropState(s);  // its GPU memory back; made anew for the next one
    err.clear();
    out.decoder = "nvJPEG (GPU)";
    Log("nvJPEG decode %ux%u %s: host %.1f ms, GPU %.1f ms, to host memory %.1f ms (about %.0f MB of GPU memory)", w, h,
        gray ? "gray" : css == NVJPEG_CSS_420 ? "4:2:0" : css == NVJPEG_CSS_422 ? "4:2:2" : css == NVJPEG_CSS_444 ? "4:4:4" : "YCbCr",
        tHost - t0, tGpu - tHost, NowMs() - tGpu, double(need) / 1e6);
    return true;
#else
    (void)data; (void)size; (void)out; (void)err; (void)wait;
    return false;
#endif
}

} // namespace deneb::nvjpg
