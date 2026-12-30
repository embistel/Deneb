// JPEG XL's last steps on the integrated GPU while libjxl still decodes the rest. Deneb's libjxl (ports/libjxl,
// deneb-igpu-hooks.patch) hands a frame out before it makes pixels of it (jxl/deneb_hooks.h), into buffers given here
// that libjxl writes and the GPU reads in place (an integrated GPU with unified memory: the same memory):
//   - a JPEG recompressed losslessly (a jbrd box): the JPEG's coefficients (libjxl's entropy decode, on its threads),
//     which the GPU makes into the pixels libjpeg-turbo makes of the original JPEG (shaders/jxl_jpeg_cs.hlsl: the
//     chroma IDCT, then the luma IDCT, h2v1 / h2v2 fancy upsampling and YCbCr -> RGB in one pass: the same bytes);
//   - a lossy (VarDCT, XYB) image drawn as one frame: its X, Y, B planes after libjxl's filters (float16 where the CPU
//     has F16C), which the GPU makes into 8-bit sRGB with libjxl's dither (shaders/jxl_xyb_cs.hlsl; within 2 levels).
// In bands of 256 rows (a row of libjxl's groups): the libjxl worker that completes a band hands it to the GPU (or
// leaves it to the worker already doing that: no thread waits to be woken), so the GPU works while libjxl decodes the
// rest. The band buffers come round in a ring (a slot goes to a later band once the GPU has its band), kept from file to
// file and given back after a few idle seconds. The pixels go into a buffer the image keeps mapped (Buffer::Adopt):
// never copied. Measured on an i9-14900HX's UHD Graphics: docs/dev/roadmap.md.
//
// One decode at a time has the GPU: the image on screen waits for it a moment, a neighbour read ahead does not.
// Anything that goes wrong on the GPU (a buffer not made or mapped, a band waited for too long) makes libjxl's decode
// fail at once (a hook returns null): jxl.cpp then decodes the file again with libjxl alone. Three in a row and the GPU
// is left alone until Deneb starts again.
#include "codec/jxlgpu.h"

#include "arch.h"
#include "codec/igpu_device.h"
#include "util.h"

#include <windows.h>

#include <jxl/deneb_hooks.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "jxl_fused_cs.h"
#include "jxl_idct_cs.h"
#include "jxl_xyb_cs.h"

namespace deneb::jxlgpu {

namespace {

using Microsoft::WRL::ComPtr;

constexpr UINT64 kView = UINT64(1) << 29;               // a raw view's largest size (2^27 elements of 4 bytes); see Uav
constexpr UINT kBandRows = 256;                         // a band: a row of libjxl's groups
constexpr UINT64 kMaxBuffer = 0xFFFFFFF0ull;            // D3D11_BUFFER_DESC::ByteWidth is 32 bits
static_assert(kMaxPixels * 4 < kMaxBuffer, "the pixels in one buffer");
std::atomic<uint64_t> g_maxPixels{kMaxPixels};
constexpr double kStuckMs = 5000;                       // a band's buffer waited for longer: the decode fails
constexpr double kIdleMs = 5000;                        // the band buffers given back after this long without a decode

// IdctCB and ColorCB in jxl_jpeg_cs.hlsl, XybCB in jxl_xyb_cs.hlsl.
struct IdctCB {
    UINT blocksW, nBlocks, pitch, groupsX, blockRow0, pad[3];
    UINT quant[64];
};
struct ColorCB {
    UINT width, height, ncomp, hs, vs, pitchY, pitchC, cw, ch, rowStart, rows, yBlocksW, coefRow0, pad[3];
    UINT yQuant[64];
};
struct XybCB {
    UINT width, height, stride, rowStart, rows, bytes, ditherMask, planeRow0;
    float cbrtBias[4], bias[4], m0[4], m1[4], m2[4];
    float dither[128];
};
static_assert(sizeof(IdctCB) % 16 == 0 && sizeof(ColorCB) % 16 == 0 && sizeof(XybCB) % 16 == 0, "constant buffers");

// libjxl's ordered dither for 8-bit output (render_pipeline/stage_write.cc kDither).
const float kDither[128] = {
    -0.4921875f, 0.0078125f, -0.3671875f, 0.1328125f, -0.4609375f, 0.0390625f, -0.3359375f, 0.1640625f,
    -0.4921875f, 0.0078125f, -0.3671875f, 0.1328125f, -0.4609375f, 0.0390625f, -0.3359375f, 0.1640625f,
    0.2578125f, -0.2421875f, 0.3828125f, -0.1171875f, 0.2890625f, -0.2109375f, 0.4140625f, -0.0859375f,
    0.2578125f, -0.2421875f, 0.3828125f, -0.1171875f, 0.2890625f, -0.2109375f, 0.4140625f, -0.0859375f,
    -0.3046875f, 0.1953125f, -0.4296875f, 0.0703125f, -0.2734375f, 0.2265625f, -0.3984375f, 0.1015625f,
    -0.3046875f, 0.1953125f, -0.4296875f, 0.0703125f, -0.2734375f, 0.2265625f, -0.3984375f, 0.1015625f,
    0.4453125f, -0.0546875f, 0.3203125f, -0.1796875f, 0.4765625f, -0.0234375f, 0.3515625f, -0.1484375f,
    0.4453125f, -0.0546875f, 0.3203125f, -0.1796875f, 0.4765625f, -0.0234375f, 0.3515625f, -0.1484375f,
    -0.4453125f, 0.0546875f, -0.3203125f, 0.1796875f, -0.4765625f, 0.0234375f, -0.3515625f, 0.1484375f,
    -0.4453125f, 0.0546875f, -0.3203125f, 0.1796875f, -0.4765625f, 0.0234375f, -0.3515625f, 0.1484375f,
    0.3046875f, -0.1953125f, 0.4296875f, -0.0703125f, 0.2734375f, -0.2265625f, 0.3984375f, -0.1015625f,
    0.3046875f, -0.1953125f, 0.4296875f, -0.0703125f, 0.2734375f, -0.2265625f, 0.3984375f, -0.1015625f,
    -0.2578125f, 0.2421875f, -0.3828125f, 0.1171875f, -0.2890625f, 0.2109375f, -0.4140625f, 0.0859375f,
    -0.2578125f, 0.2421875f, -0.3828125f, 0.1171875f, -0.2890625f, 0.2109375f, -0.4140625f, 0.0859375f,
    0.4921875f, -0.0078125f, 0.3671875f, -0.1328125f, 0.4609375f, -0.0390625f, 0.3359375f, -0.1640625f,
    0.4921875f, -0.0078125f, 0.3671875f, -0.1328125f, 0.4609375f, -0.0390625f, 0.3359375f, -0.1640625f,
};

std::atomic<State> g_state{State::NotStarted};
std::mutex g_stateM;
std::condition_variable g_stateCv;
std::string g_status;  // under g_stateM

igpu::UmaDevice g_d;  // made by the start thread, then only read
ComPtr<ID3D11ComputeShader> g_csIdct, g_csFused, g_csXyb;
int g_planeBytes = 2;  // the lossy planes: float16 where libjxl's stage converts them (F16C), else float32

std::timed_mutex g_gpuM;  // one decode at a time; the rings under it
std::atomic<int> g_jpegs{0}, g_lossy{0}, g_failed{0}, g_failedInRow{0};
std::atomic<int64_t> g_heldBytes{0};  // pixels images hold in the GPU's buffers now

void Settle(State s, const std::string& status)
{
    {
        std::lock_guard lk(g_stateM);
        g_status = status;
        g_state.store(s);
    }
    g_stateCv.notify_all();
}

bool HasF16c()
{
#if DENEB_NEON
    return true;  // (half floats are part of every 64-bit ARM processor)
#else
    int r[4];
    __cpuid(r, 1);
    const bool osxsave = r[2] & (1 << 27), avx = r[2] & (1 << 28), f16c = r[2] & (1 << 29);
    return osxsave && avx && f16c && (_xgetbv(0) & 6) == 6;
#endif
}

// ---- buffers

bool RawBuffer(UINT64 bytes, UINT bind, UINT cpu, ComPtr<ID3D11Buffer>& b)
{
    if (bytes > kMaxBuffer) return false;
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = UINT((bytes + 15) & ~UINT64(15));
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = bind;
    d.CPUAccessFlags = cpu;
    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    return SUCCEEDED(g_d.device->CreateBuffer(&d, nullptr, &b));
}

bool Srv(ID3D11Buffer* b, UINT64 first, UINT64 bytes, ComPtr<ID3D11ShaderResourceView>& v)
{
    D3D11_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    d.BufferEx.FirstElement = UINT(first / 4);
    d.BufferEx.NumElements = UINT((bytes + 15) / 16 * 4);
    d.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    return SUCCEEDED(g_d.device->CreateShaderResourceView(b, &d, &v));
}

// Of a buffer past kView too, where D3D11 (Intel's UHD Graphics 630, 2026-12-24) makes a view only when its end, modulo
// 512 MB, is not past the buffer's own: a 1600 MB buffer takes views ending in the first 64 MB of each 512. Such a
// view's end is moved up to the next multiple of 512 MB or the buffer's end: the shaders write their own rows only.
bool Uav(ID3D11Buffer* b, UINT64 first, UINT64 bytes, ComPtr<ID3D11UnorderedAccessView>& v)
{
    D3D11_BUFFER_DESC whole{};
    b->GetDesc(&whole);
    UINT64 end = first + ((bytes + 3) & ~UINT64(3));
    if (whole.ByteWidth > kView && end % kView > whole.ByteWidth % kView) {
        const UINT64 up = std::min<UINT64>((end + kView - 1) / kView * kView, whole.ByteWidth);
        if (up - first <= kView) end = up;
    }
    D3D11_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    d.Buffer.FirstElement = UINT(first / 4);
    d.Buffer.NumElements = UINT((end - first) / 4);
    d.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    return SUCCEEDED(g_d.device->CreateUnorderedAccessView(b, &d, &v));
}

bool ConstantBuffer(UINT bytes, ComPtr<ID3D11Buffer>& b)
{
    D3D11_BUFFER_DESC d{bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
    return SUCCEEDED(g_d.device->CreateBuffer(&d, nullptr, &b));
}

// A band's buffer that libjxl writes and the GPU reads in place: a JPEG's Y, Cb, Cr coefficients one after another in
// buf[0], or a lossy image's X, Y, B planes a buffer each.
struct Slot {
    ComPtr<ID3D11Buffer> buf[3];
    ComPtr<ID3D11ShaderResourceView> srv[3];
    UINT64 cap = 0;                    // bytes of each buffer
    UINT64 off[3] = {}, len[3] = {};   // JPEG: where each component is in buf[0]
    void* ptr[3] = {};
    bool mapped = false;               // under the decode's ctxLock
    std::atomic<int64_t> band{-1};     // the band it is mapped for (-1: none)
    std::atomic<bool> claimed{false};  // a worker maps it for a new band
    std::atomic<bool> making{false};   // the maker thread makes its buffers
};

// The slots, kept from file to file (more and larger ones only), and a JPEG's chroma planes (as large as the image's,
// the GPU's alone). Under g_gpuM.
struct Ring {
    std::vector<std::unique_ptr<Slot>> slots;
    ComPtr<ID3D11Buffer> plane[2];
    ComPtr<ID3D11ShaderResourceView> planeSrv[2];
    ComPtr<ID3D11UnorderedAccessView> planeUav[2];
    UINT64 planeBytes = 0;
    int buffers = 1;  // a slot's buffers
    uint64_t Bytes() const
    {
        uint64_t n = planeBytes * 2;
        for (const auto& s : slots) n += s->cap * buffers;
        return n;
    }
    void Clear()
    {
        slots.clear();
        for (int i = 0; i < 2; ++i) {
            planeSrv[i].Reset();
            planeUav[i].Reset();
            plane[i].Reset();
        }
        planeBytes = 0;
    }
};
Ring g_jpegRing, g_xybRing;

// The rings given back once no decode has had the GPU for kIdleMs.
std::atomic<double> g_lastUse{0};
std::mutex g_trimM;
std::condition_variable g_trimCv;
bool g_trimArmed = false;  // under g_trimM

void TrimLoop()
{
    std::unique_lock lk(g_trimM);
    for (;;) {
        g_trimCv.wait(lk, [] { return g_trimArmed; });
        const double idle = NowMs() - g_lastUse.load();
        if (idle < kIdleMs) {
            g_trimCv.wait_for(lk, std::chrono::milliseconds(int(kIdleMs - idle) + 10));
            continue;
        }
        g_trimArmed = false;
        std::unique_lock gpu(g_gpuM, std::try_to_lock);
        if (!gpu.owns_lock()) continue;  // a decode now: it arms the trim again when it is done
        const double mb = double(g_jpegRing.Bytes() + g_xybRing.Bytes()) / 1048576.0;
        g_jpegRing.Clear();
        g_xybRing.Clear();
        if (mb > 0) Log("JPEG XL iGPU: %.0f MB of band buffers given back (idle %.0f s)", mb, idle / 1000);
    }
}

struct Band {
    ComPtr<ID3D11Buffer> cb[3];              // JPEG: the Cb and Cr IDCTs' constants, then the colour pass's; lossy: cb[0]
    ComPtr<ID3D11UnorderedAccessView> uav;   // its rows of the pixels
    UINT top = 0, rows = 0;                  // pixel rows
    UINT blockRow0 = 0, blockRows = 0;       // JPEG: luma block rows
    UINT gx[2] = {}, gy[2] = {};             // JPEG: the chroma IDCTs' thread groups
    std::atomic<uint64_t> done{0};           // JPEG: luma blocks written; lossy: samples
    std::atomic<bool> chroma{false};         // JPEG: its chroma IDCTs sent
    std::atomic<bool> sent{false};           // made into pixels: its slot free for a later band
};

// The pixels' buffer, mapped while the image keeps it.
struct Mapped {
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Buffer> buffer;
    int64_t bytes;
    ~Mapped()
    {
        context->Unmap(buffer.Get(), 0);
        g_heldBytes -= bytes;
    }
};

}  // namespace

// ---- one decode

struct Hybrid::Run {
    enum class What { None, Jpeg, Xyb };
    int waitMs = 0;
    UINT imageW = 0, imageH = 0;     // the image's size as stored, from its header
    std::unique_lock<std::timed_mutex> gpu{g_gpuM, std::defer_lock};
    jxl::DenebJpegHooks jh;
    jxl::DenebXybHooks xh;
    What what = What::None;
    bool engaged = false;            // a frame went to the GPU or was turned away at its set-up
    bool done = false;               // Finish made the pixels
    std::atomic<bool> failed{false};
    bool gpuFault = false;           // the failure was the GPU's (not a frame it does not take)
    std::string why;                 // the failure, under m
    uint8_t sink[4096];              // libjxl's JPEG buffer: not written
    double t0 = 0, tFrame = 0;
    ID3D11DeviceContext* ctx = g_d.context.Get();

    UINT W = 0, H = 0;
    // JPEG
    UINT hs = 1, vs = 1, bw[3] = {}, bh[3] = {}, vsh[3] = {}, BR = kBandRows / 8;  // BR: a band's luma block rows
    const int32_t* quant[3] = {};
    // lossy
    UINT stride = 0;  // plane samples a row
    int bytes = 2;
    jxl::DenebOpsin opsin{};

    Ring* ring = nullptr;
    UINT nslots = 0;
    ComPtr<ID3D11Buffer> out;
    std::vector<std::unique_ptr<Band>> bands;

    std::thread maker;                   // makes the slots (and a JPEG's chroma planes) while libjxl decodes the DC groups
    std::atomic<bool> resMaking{false};  // the chroma planes being made
    std::mutex ctxLock, m;               // the context's calls in order; pending
    std::vector<int> pending, sending;
    bool constantsSet = false;
    std::atomic<bool> decoding{false};
    std::atomic<int> sentInDecode{0}, waits{0};
    int leftOver = 0;

    UINT Bands() const { return UINT(bands.size()); }
    Slot& SlotOf(size_t b) { return *ring->slots[b % nslots]; }

    void Fail(const std::string& what, bool fault = true)
    {
        bool expect = false;
        if (!failed.compare_exchange_strong(expect, true)) return;
        std::lock_guard lk(m);
        why = what;
        gpuFault = fault;
    }

    // The GPU for this decode: the image large enough, the GPU free within waitMs, room in its memory budget.
    bool Acquire(uint32_t w, uint32_t h, std::string& no)
    {
        const uint64_t px = uint64_t(w) * h;
        if (px < kMinPixels) { no = "smaller than 8 MP"; return false; }
        if (px > MaxPixels()) { no = Format("larger than %.0f MP", MaxPixels() / 1e6); return false; }
        if (!gpu.owns_lock()) {
            const bool locked = waitMs < 0 ? (gpu.lock(), true)
                              : waitMs == 0 ? gpu.try_lock()
                                            : gpu.try_lock_for(std::chrono::milliseconds(waitMs));
            if (!locked) { no = "the iGPU busy with another file"; return false; }
        }
        DXGI_QUERY_VIDEO_MEMORY_INFO mem{};
        if (SUCCEEDED(g_d.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem)) &&
            mem.CurrentUsage + px * 6 > mem.Budget) {  // the pixels, and room for the band buffers
            no = Format("the GPU's memory budget has no room (%.1f of %.1f GB used)", mem.CurrentUsage / 1e9, mem.Budget / 1e9);
            gpu.unlock();
            return false;
        }
        return true;
    }

    bool MakeOut()
    {
        const UINT64 pixels = UINT64(W) * H * 4, band = UINT64(W) * 4 * kBandRows;
        UINT64 all = pixels;
        // Past one view: a band that lies across a multiple of 512 MB ends within the first `band` bytes of the next,
        // and so must the buffer not (Uav).
        if (all > kView && all % kView < band) all += band;
        if (!RawBuffer(all, D3D11_BIND_UNORDERED_ACCESS, D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE, out)) return false;
        if (all <= kView) return true;
        // The views tried before libjxl hands the frame over: a driver with another rule costs no second decode.
        for (UINT64 top = 0; top < pixels; top += band) {
            ComPtr<ID3D11UnorderedAccessView> v;
            if (Uav(out.Get(), top, std::min(band, pixels - top), v)) continue;
            Log("JPEG XL iGPU: a view at %.0f MB of a %.0f MB buffer refused: images over 134 MP left to libjxl from now on",
                top / 1048576.0, all / 1048576.0);
            g_maxPixels = kView / 4;
            out.Reset();
            return false;
        }
        return true;
    }

    // ---- slots

    // JPEG: each component's place in a slot (a band's block rows of it, 64 KB aligned).
    UINT64 Layout(UINT64 off[3], UINT64 len[3]) const
    {
        UINT64 at = 0;
        for (int c = 0; c < 3; ++c) {
            off[c] = at;
            len[c] = (UINT64(bw[c]) * (BR >> vsh[c]) * 128 + 0xFFFF) & ~UINT64(0xFFFF);
            at += len[c];
        }
        return at;
    }
    UINT64 PlaneBytes() const { return (UINT64(stride) * kBandRows * bytes + 0xFFFF) & ~UINT64(0xFFFF); }

    bool SlotBigEnough(const Slot& s) const
    {
        if (what == What::Xyb) return s.cap >= PlaneBytes() && s.srv[2];
        UINT64 off[3], len[3];
        if (s.cap < Layout(off, len)) return false;
        for (int c = 0; c < 3; ++c)
            if (s.off[c] != off[c] || s.len[c] != len[c] || !s.srv[c]) return false;
        return true;
    }

    bool MakeSlot(Slot& s)
    {
        if (what == What::Xyb) {
            const UINT64 need = PlaneBytes();
            if (need > kView) return false;
            if (s.cap < need) {
                s.cap = 0;
                for (int c = 0; c < 3; ++c) {
                    s.srv[c].Reset();
                    s.buf[c].Reset();
                    if (!RawBuffer(need, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, s.buf[c]) ||
                        !Srv(s.buf[c].Get(), 0, need, s.srv[c]))
                        return false;
                }
                s.cap = need;
            }
            return true;
        }
        UINT64 off[3], len[3];
        const UINT64 total = Layout(off, len);
        if (s.cap < total) {
            for (auto& v : s.srv) v.Reset();
            s.buf[0].Reset();
            s.cap = 0;
            if (!RawBuffer(total, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, s.buf[0])) return false;
            s.cap = total;
        }
        for (int c = 0; c < 3; ++c) {
            if (s.srv[c] && s.off[c] == off[c] && s.len[c] == len[c]) continue;
            s.srv[c].Reset();
            if (len[c] > kView || !Srv(s.buf[0].Get(), off[c], len[c], s.srv[c])) return false;
            s.off[c] = off[c];
            s.len[c] = len[c];
        }
        return true;
    }

    bool MakePlanes()
    {
        const UINT64 need = UINT64(bw[1]) * 8 * bh[1] * 8;
        if (need <= ring->planeBytes) return true;
        const UINT64 bytes = (need + 0xFFFF) & ~UINT64(0xFFFF);
        if (bytes > kView) return false;
        ring->planeBytes = 0;
        for (int i = 0; i < 2; ++i) {
            ring->planeSrv[i].Reset();
            ring->planeUav[i].Reset();
            ring->plane[i].Reset();
            if (!RawBuffer(bytes, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, ring->plane[i]) ||
                !Srv(ring->plane[i].Get(), 0, bytes, ring->planeSrv[i]) || !Uav(ring->plane[i].Get(), 0, bytes, ring->planeUav[i]))
                return false;
        }
        ring->planeBytes = bytes;
        return true;
    }

    // The ring for this image: want slots at least (more kept from a taller image are used too, as many as it has
    // bands at most); those too small made again, with the chroma planes, by the maker thread.
    void StartRing(UINT want, bool planes)
    {
        while (ring->slots.size() < want) ring->slots.push_back(std::make_unique<Slot>());
        nslots = std::max<UINT>(1, std::min(UINT(ring->slots.size()), Bands()));
        std::vector<Slot*> todo;
        for (UINT i = 0; i < nslots; ++i) {
            Slot& s = *ring->slots[i];
            s.band = -1;
            s.claimed = false;
            if (!SlotBigEnough(s)) {
                s.making = true;
                todo.push_back(&s);
            }
        }
        resMaking = planes;
        if (todo.empty() && !planes) return;
        maker = std::thread([this, todo, planes] {
            if (planes) {
                if (!MakePlanes()) Fail("the chroma planes not made");
                resMaking.store(false, std::memory_order_release);
                Drain();
            }
            for (Slot* s : todo) {
                if (!failed.load() && !MakeSlot(*s)) Fail("a band buffer not made");
                s->making.store(false, std::memory_order_release);
            }
        });
    }

    // Under ctxLock.
    bool MapSlot(Slot& s)
    {
        D3D11_MAPPED_SUBRESOURCE ms{};
        if (what == What::Jpeg) {
            if (FAILED(ctx->Map(s.buf[0].Get(), 0, D3D11_MAP_WRITE, 0, &ms)) || !ms.pData) return false;
            for (int c = 0; c < 3; ++c) s.ptr[c] = static_cast<uint8_t*>(ms.pData) + s.off[c];
        } else {
            for (int c = 0; c < 3; ++c) {
                if (FAILED(ctx->Map(s.buf[c].Get(), 0, D3D11_MAP_WRITE, 0, &ms)) || !ms.pData) {
                    for (int k = 0; k < c; ++k) ctx->Unmap(s.buf[k].Get(), 0);
                    return false;
                }
                s.ptr[c] = ms.pData;
            }
        }
        s.mapped = true;
        return true;
    }
    void UnmapSlot(Slot& s)
    {
        if (!s.mapped) return;
        for (int c = 0; c < (what == What::Jpeg ? 1 : 3); ++c) ctx->Unmap(s.buf[c].Get(), 0);
        s.mapped = false;
    }

    // A slot goes to bands in order: band b only once band b - nslots has had it and has been made into pixels (or, for
    // the first nslots bands, once it is free). So a band waited for is always older than the one waiting, and the
    // oldest can always be finished. False (the decode fails) when the decode failed meanwhile or it takes too long.
    bool Claim(Slot& s, int64_t b)
    {
        const double start = NowMs();
        bool waited = false;
        for (;;) {
            if (failed.load(std::memory_order_relaxed)) return false;
            const int64_t cur = s.band.load(std::memory_order_acquire);
            if (cur == b) break;
            const bool turn = b < int64_t(nslots) ? cur == -1
                                                  : cur == b - int64_t(nslots) && bands[size_t(cur)]->sent.load(std::memory_order_acquire);
            bool expect = false;
            if (turn && !s.claimed.load(std::memory_order_relaxed) && s.claimed.compare_exchange_strong(expect, true)) {
                if (s.band.load(std::memory_order_acquire) != cur) {  // (taken meanwhile)
                    s.claimed.store(false, std::memory_order_release);
                    continue;
                }
                while (s.making.load(std::memory_order_acquire)) {
                    waited = true;
                    SwitchToThread();
                }
                bool ok = !failed.load() && (SlotBigEnough(s) || MakeSlot(s));
                if (ok) {
                    std::lock_guard lk(ctxLock);
                    ok = MapSlot(s);
                }
                if (!ok) {
                    s.claimed.store(false, std::memory_order_release);
                    Fail("a band buffer not made or not mapped");
                    return false;
                }
                s.band.store(b, std::memory_order_release);
                s.claimed.store(false, std::memory_order_release);
                Drain();
                break;
            }
            // Not its turn yet (the slot's band not made into pixels yet, or mapped for this band by another worker).
            Drain();
            SwitchToThread();
            waited = true;
            if (NowMs() - start > kStuckMs) {
                Fail(Format("band %lld waited %.0f s for its buffer", (long long)b, kStuckMs / 1000));
                return false;
            }
        }
        if (waited) ++waits;
        return true;
    }

    bool TestFailure()
    {
        if (igpu::TestMode() != "fail") return false;
        Fail("a failure made for a test (DENEB_IGPU_TEST=fail)");
        return true;
    }

    // ---- sending bands to the GPU

    // Sends the bands waiting, unless another worker is sending (which takes them along before it lets go), or the
    // chroma planes are still being made (the maker sends them when it is done): no one waits.
    void Drain()
    {
        for (;;) {
            if (resMaking.load(std::memory_order_acquire)) return;
            {
                std::lock_guard lk(m);
                if (pending.empty()) return;
            }
            if (!ctxLock.try_lock()) return;
            {
                std::lock_guard lk(m);
                sending.swap(pending);
            }
            for (int x : sending) Send(x);
            if (!sending.empty()) ctx->Flush();
            sending.clear();
            ctxLock.unlock();
        }
    }

    // Under ctxLock, at the first band sent (libjxl sets the quantization tables in its AC global section).
    void JpegConstants()
    {
        for (UINT bi = 0; bi < Bands(); ++bi) {
            Band& b = *bands[bi];
            for (int i = 1; i < 3; ++i) {
                const UINT r0 = b.blockRow0 >> vsh[i], rows = r0 < bh[i] ? std::min(BR >> vsh[i], bh[i] - r0) : 0;
                IdctCB cb{bw[i], bw[i] * rows, bw[i] * 8, 0, r0};
                const UINT groups = (cb.nBlocks + 7) / 8;
                cb.groupsX = std::max(1u, std::min(groups, 65535u));
                b.gx[i - 1] = groups ? cb.groupsX : 0;
                b.gy[i - 1] = (groups + cb.groupsX - 1) / cb.groupsX;
                for (int q = 0; q < 64; ++q) cb.quant[q] = UINT(quant[i][q]);
                ctx->UpdateSubresource(b.cb[i - 1].Get(), 0, nullptr, &cb, 0, 0);
            }
            ColorCB cb{W, H, 3, hs, vs, bw[0] * 8, bw[1] * 8, (W + hs - 1) / hs, (H + vs - 1) / vs, b.top, b.rows, bw[0], b.blockRow0};
            for (int q = 0; q < 64; ++q) cb.yQuant[q] = UINT(quant[0][q]);
            ctx->UpdateSubresource(b.cb[2].Get(), 0, nullptr, &cb, 0, 0);
        }
        constantsSet = true;
    }

    // Under ctxLock: band bi is whole.
    void Send(int bi)
    {
        Band& b = *bands[bi];
        Slot& s = SlotOf(bi);
        UnmapSlot(s);
        if (what == What::Xyb) {
            ID3D11ShaderResourceView* srvs[3] = {s.srv[0].Get(), s.srv[1].Get(), s.srv[2].Get()};
            ctx->CSSetShader(g_csXyb.Get(), nullptr, 0);
            ctx->CSSetShaderResources(0, 3, srvs);
            ctx->CSSetConstantBuffers(0, 1, b.cb[0].GetAddressOf());
            ctx->CSSetUnorderedAccessViews(0, 1, b.uav.GetAddressOf(), nullptr);
            ctx->Dispatch(((W + 7) / 8 + 63) / 64, b.rows, 1);
            b.sent.store(true, std::memory_order_release);
            if (decoding) ++sentInDecode;
            return;
        }
        // JPEG: its chroma IDCTs, then the colour pass of each band whose chroma (and its neighbours') is now there.
        while (resMaking.load(std::memory_order_acquire)) SwitchToThread();  // (Finish's leftovers: the maker joined)
        if (!constantsSet) JpegConstants();
        ctx->CSSetShader(g_csIdct.Get(), nullptr, 0);
        ID3D11ShaderResourceView* none[3] = {};
        ctx->CSSetShaderResources(0, 3, none);
        for (int i = 1; i < 3; ++i) {
            if (!b.gx[i - 1]) continue;
            ctx->CSSetConstantBuffers(0, 1, b.cb[i - 1].GetAddressOf());
            ctx->CSSetUnorderedAccessViews(0, 1, ring->planeUav[i - 1].GetAddressOf(), nullptr);
            ctx->CSSetShaderResources(0, 1, s.srv[i].GetAddressOf());
            ctx->Dispatch(b.gx[i - 1], b.gy[i - 1], 1);
        }
        b.chroma.store(true, std::memory_order_release);
        for (int k = std::max(0, bi - 1); k <= std::min(int(Bands()) - 1, bi + 1); ++k) Colour(k);
    }

    bool ChromaAround(int k) const
    {
        if (!bands[k]->chroma.load(std::memory_order_acquire)) return false;
        if (vs == 2) {  // h2v2 upsampling reads a chroma row of the bands above and below
            if (k > 0 && !bands[k - 1]->chroma.load(std::memory_order_acquire)) return false;
            if (k + 1 < int(Bands()) && !bands[k + 1]->chroma.load(std::memory_order_acquire)) return false;
        }
        return true;
    }

    // Under ctxLock: band k's luma IDCT, upsampling and colour, once its chroma and its neighbours' are sent.
    void Colour(int k)
    {
        Band& b = *bands[k];
        if (b.sent.load(std::memory_order_relaxed) || !ChromaAround(k)) return;
        Slot& s = SlotOf(k);
        ctx->CSSetShader(g_csFused.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, b.cb[2].GetAddressOf());
        ctx->CSSetUnorderedAccessViews(0, 1, b.uav.GetAddressOf(), nullptr);
        ID3D11ShaderResourceView* srvs[3] = {s.srv[0].Get(), ring->planeSrv[0].Get(), ring->planeSrv[1].Get()};
        ctx->CSSetShaderResources(0, 3, srvs);
        ctx->Dispatch((bw[0] + 7) / 8, (b.rows + 7) / 8, 1);
        b.sent.store(true, std::memory_order_release);
        if (decoding) ++sentInDecode;
    }

    void Unbind()
    {
        ID3D11UnorderedAccessView* noUav = nullptr;
        ID3D11ShaderResourceView* none[3] = {};
        ctx->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
        ctx->CSSetShaderResources(0, 3, none);
    }

    // ---- set-up

    bool SetupJpeg(const jxl::DenebJpegFrame& f, std::string& no)
    {
        if (f.components != 3) { no = Format("%zu components", f.components); return false; }
        if (!f.ycbcr) { no = "an RGB JPEG"; return false; }  // (the colour pass converts from YCbCr)
        if (f.width != W || f.height != H) { no = "the JPEG's size is not the image's"; return false; }
        hs = UINT(f.h_samp_factor[0]);
        vs = UINT(f.v_samp_factor[0]);
        for (int c = 1; c < 3; ++c)
            if (f.h_samp_factor[c] != 1 || f.v_samp_factor[c] != 1) { no = "chroma sampled more than luma"; return false; }
        if (!((hs == 1 && vs == 1) || (hs == 2 && vs == 1) || (hs == 2 && vs == 2))) {
            no = Format("%ux%u sampling", hs, vs);
            return false;
        }
        for (int c = 0; c < 3; ++c) {
            bw[c] = UINT(f.width_in_blocks[c]);
            bh[c] = UINT(f.height_in_blocks[c]);
            vsh[c] = c && vs == 2 ? 1 : 0;
            quant[c] = f.quant[c];
            if (!quant[c]) { no = "no quantization table"; return false; }
        }
        if (UINT64(bw[0]) * 8 < W || UINT64(bh[0]) * 8 < H || bw[1] * hs < bw[0] || (bh[1] << vsh[1]) < bh[0]) {
            no = "the components' blocks do not cover the image";
            return false;
        }
        if (UINT64(bw[1]) * 8 * bh[1] * 8 > kView) { no = "a chroma plane past one view"; return false; }
        for (UINT r0 = 0; r0 < bh[0]; r0 += BR) {
            auto b = std::make_unique<Band>();
            b->blockRow0 = r0;
            b->blockRows = std::min(BR, bh[0] - r0);
            b->top = r0 * 8;
            if (b->top >= H) break;
            b->rows = std::min(b->blockRows * 8, H - b->top);
            bands.push_back(std::move(b));
        }
        if (!MakeBands(true)) { no = "the pixels' views not made"; return false; }
        ring = &g_jpegRing;
        ring->buffers = 1;
        const UINT groupRows = (H + 255) / 256;
        StartRing((groupRows + 3) / 4 + 4, UINT64(bw[1]) * 8 * bh[1] * 8 > ring->planeBytes);
        return true;
    }

    bool SetupXyb(const jxl::DenebOpsin& o, std::string& no)
    {
        stride = (W + 7) & ~7u;
        bytes = g_planeBytes;
        opsin = o;
        if (PlaneBytes() > kView) { no = "a band's planes past one view"; return false; }
        for (UINT top = 0; top < H; top += kBandRows) {
            auto b = std::make_unique<Band>();
            b->top = top;
            b->rows = std::min(kBandRows, H - top);
            bands.push_back(std::move(b));
        }
        if (!MakeBands(false)) { no = "the pixels' views not made"; return false; }
        {
            std::lock_guard lk(ctxLock);
            for (auto& bp : bands) {
                XybCB cb{};
                cb.width = W;
                cb.height = H;
                cb.stride = stride;
                cb.rowStart = bp->top;
                cb.rows = bp->rows;
                cb.bytes = UINT(bytes);
                // as libjxl on this processor (LoadDup128): its 8 lanes on AVX2 repeat the table's first 4 columns, NEON's
                // 4 take all 8 columns by turns
                cb.ditherMask = DENEB_NEON ? 7 : 3;
                cb.planeRow0 = bp->top;
                for (int i = 0; i < 3; ++i) {
                    cb.cbrtBias[i] = opsin.biases_cbrt[i];
                    cb.bias[i] = opsin.biases[i];
                    cb.m0[i] = opsin.inverse_matrix[(0 + i) * 4];
                    cb.m1[i] = opsin.inverse_matrix[(3 + i) * 4];
                    cb.m2[i] = opsin.inverse_matrix[(6 + i) * 4];
                }
                std::memcpy(cb.dither, kDither, sizeof kDither);
                ctx->UpdateSubresource(bp->cb[0].Get(), 0, nullptr, &cb, 0, 0);
            }
        }
        ring = &g_xybRing;
        ring->buffers = 3;
        const UINT groupRows = (H + 255) / 256;
        StartRing((groupRows + 3) / 4 + 3, false);
        return true;
    }

    bool MakeBands(bool jpeg)
    {
        for (auto& bp : bands) {
            if (UINT64(bp->rows) * W * 4 > kView || !Uav(out.Get(), UINT64(bp->top) * W * 4, UINT64(bp->rows) * W * 4, bp->uav))
                return false;
            if (jpeg) {
                if (!ConstantBuffer(sizeof(IdctCB), bp->cb[0]) || !ConstantBuffer(sizeof(IdctCB), bp->cb[1]) ||
                    !ConstantBuffer(sizeof(ColorCB), bp->cb[2]))
                    return false;
            } else if (!ConstantBuffer(sizeof(XybCB), bp->cb[0])) {
                return false;
            }
        }
        return true;
    }

    // ---- libjxl's hooks

    static bool TakeJpeg(void* user, const jxl::DenebJpegFrame* f)
    {
        Run& r = *static_cast<Run*>(user);
        r.engaged = true;
        std::string no;
        if (r.what != What::Jpeg || !r.SetupJpeg(*f, no)) {
            r.Fail(no.empty() ? "not set up for a JPEG" : no, no == "the pixels' views not made");
            r.jh.refused = true;
            return false;
        }
        r.tFrame = NowMs();
        r.decoding = true;
        return true;
    }

    static int16_t* CoeffRow(void* user, size_t c, size_t row)
    {
        Run& r = *static_cast<Run*>(user);
        if (r.failed.load(std::memory_order_relaxed) || r.TestFailure() || c > 2) return nullptr;
        const UINT brc = r.BR >> r.vsh[c];
        const size_t b = row / brc;
        if (b >= r.bands.size()) {
            r.Fail("a block row past the bands");
            return nullptr;
        }
        Slot& s = r.SlotOf(b);
        if (s.band.load(std::memory_order_acquire) != int64_t(b) && !r.Claim(s, int64_t(b))) return nullptr;
        return static_cast<int16_t*>(s.ptr[c]) + (row - b * brc) * r.bw[c] * 64;
    }

    static void JpegWritten(void* user, size_t y0, size_t, size_t ys, size_t xs)
    {
        Run& r = *static_cast<Run*>(user);
        if (r.failed.load(std::memory_order_relaxed)) return;
        const size_t b = y0 / r.BR;
        if (b >= r.bands.size() || (y0 + ys - 1) / r.BR != b) {
            r.Fail("a group across two bands");
            return;
        }
        Band& band = *r.bands[b];
        if (band.done.fetch_add(xs * ys, std::memory_order_acq_rel) + xs * ys == uint64_t(band.blockRows) * r.bw[0]) {
            {
                std::lock_guard lk(r.m);
                r.pending.push_back(int(b));
            }
            r.Drain();
        }
    }

    static bool XybPlanes(void* user, size_t w, size_t h, const jxl::DenebOpsin& o, void* outp[3], size_t* outStride, int* outBytes)
    {
        Run& r = *static_cast<Run*>(user);
        if (w != r.imageW || h != r.imageH) return false;
        std::string no;
        if (!r.Acquire(uint32_t(w), uint32_t(h), no)) {
            if (uint64_t(w) * h >= kMinPixels) Log("JPEG XL iGPU: a lossy image left to libjxl (%s)", no.c_str());
            return false;
        }
        r.W = UINT(w);
        r.H = UINT(h);
        r.what = What::Xyb;
        if (!r.MakeOut() || !r.SetupXyb(o, no)) {
            Log("JPEG XL iGPU: a lossy image left to libjxl (%s)", no.empty() ? "the pixels' buffer not made" : no.c_str());
            r.Abandon();
            return false;
        }
        r.engaged = true;
        r.tFrame = NowMs();
        r.decoding = true;
        for (int c = 0; c < 3; ++c) outp[c] = &r;  // (not written: band_planes_for gives the planes)
        *outStride = r.stride;
        *outBytes = r.bytes;
        r.xh.band_rows = kBandRows;
        r.xh.band_planes = nullptr;
        r.xh.band_planes_for = &PlanesFor;
        r.xh.written = &XybWritten;
        return true;
    }

    static void* const* PlanesFor(void* user, size_t b)
    {
        Run& r = *static_cast<Run*>(user);
        if (r.failed.load(std::memory_order_relaxed) || r.TestFailure()) return nullptr;
        if (b >= r.bands.size()) {
            r.Fail("a row past the bands");
            return nullptr;
        }
        Slot& s = r.SlotOf(b);
        if (s.band.load(std::memory_order_acquire) != int64_t(b) && !r.Claim(s, int64_t(b))) return nullptr;
        return s.ptr;
    }

    static void XybWritten(void* user, size_t y, size_t n)
    {
        Run& r = *static_cast<Run*>(user);
        if (r.failed.load(std::memory_order_relaxed)) return;
        const size_t b = y / kBandRows;
        if (b >= r.bands.size()) return;
        Band& band = *r.bands[b];
        if (band.done.fetch_add(n, std::memory_order_acq_rel) + n == uint64_t(band.rows) * r.W) {
            {
                std::lock_guard lk(r.m);
                r.pending.push_back(int(b));
            }
            r.Drain();
        }
    }

    // ---- the end

    // Whatever was set up for the frame let go of (the slots unmapped and free for the next decode), the GPU too.
    void Abandon()
    {
        decoding = false;
        if (maker.joinable()) maker.join();
        if (ring) {
            std::lock_guard lk(ctxLock);
            for (auto& s : ring->slots) {
                UnmapSlot(*s);
                s->band = -1;
                s->claimed = false;
            }
            Unbind();
        }
        bands.clear();
        out.Reset();
        what = What::None;
        if (gpu.owns_lock()) gpu.unlock();
    }

    bool Finish(Image& img, std::string& err)
    {
        decoding = false;
        if (maker.joinable()) maker.join();
        if (failed.load()) {
            err = why;
            return false;
        }
        if (what == What::None) return true;
        if (!engaged) {  // (JpegSink gave libjxl the buffer, but it never set up a JPEG frame)
            err = "libjxl did not decode the JPEG's coefficients";
            return false;
        }
        const double tDecoded = NowMs();
        Drain();
        {
            std::lock_guard lk(ctxLock);
            for (UINT i = 0; i < Bands(); ++i)
                if (what == What::Jpeg ? !bands[i]->chroma.load() : !bands[i]->sent.load()) {
                    ++leftOver;
                    Send(int(i));
                }
            if (what == What::Jpeg)
                for (UINT i = 0; i < Bands(); ++i) Colour(int(i));
            Unbind();
        }
        for (UINT i = 0; i < Bands(); ++i)
            if (!bands[i]->sent.load()) {
                err = "a band not made into pixels";
                return false;
            }
        const uint64_t n = uint64_t(W) * H * 4;
        if (img.width != W || img.height != H || img.channels != 4 || img.type != PixelType::U8 || img.TotalBytes() != n) {
            err = "the image is not 8-bit RGB of the frame's size";
            return false;
        }
        D3D11_MAPPED_SUBRESOURCE ms{};
        HRESULT hr;
        {
            std::lock_guard lk(ctxLock);
            hr = ctx->Map(out.Get(), 0, D3D11_MAP_READ_WRITE, 0, &ms);  // (waits for the GPU)
        }
        if (FAILED(hr) || !ms.pData) {
            err = Format("the pixels not mapped (0x%08lX)", static_cast<unsigned long>(hr));
            Fail(err);
            return false;
        }
        std::shared_ptr<void> keep(new Mapped{g_d.context, out, int64_t(n)});
        g_heldBytes += int64_t(n);
        img.pixels.Adopt(static_cast<uint8_t*>(ms.pData), size_t(n), std::move(keep));
        img.decoder = kDecoderName;
        done = true;
        const double tEnd = NowMs();
        Log("JPEG XL iGPU: %ux%u %s; libjxl to the frame %.1f ms, the frame %.1f, the bands left after it %.1f (%d of %u "
            "bands sent during the decode, %d made after; %d waits for a buffer); images hold %.0f MB",
            W, H, what == What::Jpeg ? (vs == 2 ? "JPEG 4:2:0" : hs == 2 ? "JPEG 4:2:2" : "JPEG 4:4:4") : "lossy",
            tFrame - t0, tDecoded - tFrame, tEnd - tDecoded, sentInDecode.load(), Bands(), leftOver, waits.load(),
            g_heldBytes.load() / 1048576.0);
        return true;
    }

    ~Run()
    {
        const bool used = what != What::None || engaged;
        const What made = what;
        Abandon();
        if (used) {
            g_lastUse = NowMs();
            {
                std::lock_guard lk(g_trimM);
                g_trimArmed = true;
            }
            g_trimCv.notify_all();
        }
        if (done) {
            g_failedInRow = 0;
            ++(made == What::Jpeg ? g_jpegs : g_lossy);
        } else if (failed.load() && gpuFault) {
            ++g_failed;
            Log("JPEG XL iGPU: failed (%s)", why.c_str());
            if (++g_failedInRow >= 3) {
                Log("JPEG XL iGPU: three decodes in a row failed, left alone from now on");
                Settle(State::Unavailable, "three decodes in a row failed (" + why + ")");
            }
        } else if (failed.load()) {
            Log("JPEG XL iGPU: not taken (%s)", why.c_str());
        }
    }
};

Hybrid::Hybrid(uint32_t width, uint32_t height, int waitMs)
{
    const uint64_t px = uint64_t(width) * height;
    if (g_state.load() != State::Ready || px < kMinPixels || px > MaxPixels()) return;
    run_ = std::make_unique<Run>();
    Run& r = *run_;
    r.waitMs = waitMs;
    r.imageW = width;
    r.imageH = height;
    r.t0 = NowMs();
    r.jh.user = &r;
    r.jh.take = &Run::TakeJpeg;
    r.jh.coeff_row = &Run::CoeffRow;
    r.jh.written = &Run::JpegWritten;
    r.xh.user = &r;
    r.xh.planes = &Run::XybPlanes;
    jxl::g_deneb_jpeg_hooks = &r.jh;
    jxl::g_deneb_xyb_hooks = &r.xh;
}

Hybrid::~Hybrid()
{
    if (!run_) return;
    jxl::g_deneb_jpeg_hooks = nullptr;
    jxl::g_deneb_xyb_hooks = nullptr;
}

uint8_t* Hybrid::JpegSink(size_t& size)
{
    if (!run_) return nullptr;
    Run& r = *run_;
    std::string no;
    if (!r.Acquire(r.imageW, r.imageH, no)) {
        Log("JPEG XL iGPU: a JPEG left to libjxl (%s)", no.c_str());
        return nullptr;
    }
    r.W = r.imageW;
    r.H = r.imageH;
    r.what = Run::What::Jpeg;
    if (!r.MakeOut()) {
        Log("JPEG XL iGPU: a JPEG left to libjxl (its pixels' buffer not made)");
        r.Abandon();
        return nullptr;
    }
    size = sizeof r.sink;
    return r.sink;
}

bool Hybrid::Finish(Image& out, std::string& err) { return !run_ || run_->Finish(out, err); }

bool Hybrid::Engaged() const { return run_ && (run_->engaged || run_->what != Run::What::None); }

std::string Hybrid::Why() const
{
    if (!run_ || !run_->failed.load()) return {};
    std::lock_guard lk(run_->m);
    return run_->why;
}

const char* Hybrid::Kind() const
{
    if (!run_ || !run_->done) return "";
    return run_->what == Run::What::Jpeg ? "JPEG" : "lossy";
}

uint64_t MaxPixels() { return g_maxPixels.load(); }

// ---- start

namespace {
void InitThread()
{
    const double t0 = NowMs();
    std::string err;
    igpu::UmaDevice d;
    bool ok = igpu::CreateUmaDevice(0, d, err);
    if (ok) {
        HRESULT hr;
        if (FAILED(hr = d.device->CreateComputeShader(g_CSJxlIdct, sizeof g_CSJxlIdct, nullptr, &g_csIdct)) ||
            FAILED(hr = d.device->CreateComputeShader(g_CSJxlFused, sizeof g_CSJxlFused, nullptr, &g_csFused)) ||
            FAILED(hr = d.device->CreateComputeShader(g_CSJxlXyb, sizeof g_CSJxlXyb, nullptr, &g_csXyb))) {
            err = Format("CreateComputeShader failed (0x%08lX)", static_cast<unsigned long>(hr));
            ok = false;
        }
    }
    if (!ok) {
        Log("JPEG XL iGPU: unavailable (%s)", err.c_str());
        Settle(State::Unavailable, err);
        return;
    }
    g_d = d;
    g_planeBytes = HasF16c() ? 2 : 4;
    std::thread(TrimLoop).detach();
    const double ms = NowMs() - t0;
    Log("JPEG XL iGPU: %s, ready in %.1f ms (lossy planes float%d)", g_d.name.c_str(), ms, g_planeBytes * 8);
    Settle(State::Ready, Format("%s: ready in %.0f ms", g_d.name.c_str(), ms));
}
}  // namespace

void StartInit()
{
    State expected = State::NotStarted;
    if (!g_state.compare_exchange_strong(expected, State::Starting)) return;
    std::thread(InitThread).detach();
}

State GetState() { return g_state.load(); }

bool WaitReady(int ms)
{
    std::unique_lock lk(g_stateM);
    g_stateCv.wait_for(lk, std::chrono::milliseconds(ms), [] {
        const State s = g_state.load();
        return s == State::Ready || s == State::Unavailable;
    });
    return g_state.load() == State::Ready;
}

std::string StatusText()
{
    const State s = g_state.load();
    std::string text;
    {
        std::lock_guard lk(g_stateM);
        text = s == State::NotStarted ? "not started" : s == State::Starting ? "starting" : s == State::Unavailable ? "unavailable: " + g_status : g_status;
    }
    if (s == State::NotStarted || s == State::Starting) return text;
    return text + Format("; %d decoded (%d JPEG, %d lossy), %d failed, %.0f MB of images held", g_jpegs.load() + g_lossy.load(),
                         g_jpegs.load(), g_lossy.load(), g_failed.load(), g_heldBytes.load() / 1048576.0);
}

} // namespace deneb::jxlgpu
