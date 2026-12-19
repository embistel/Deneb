// OpenEXR with the integrated GPU: see exrgpu.h.
//
// The image's rows are cut into stripes of whole blocks, about kStripes of them. Each stripe has a buffer of its own
// in the GPU's memory, which is the computer's, mapped while tinyexr's workers write its rows' halves into it; the
// worker that writes a stripe's last row unmaps it and sends it to the GPU (shaders/exr_half_cs.hlsl), which writes its
// RGBA floats into the image's buffer while the CPU decodes the blocks below. The image keeps that buffer mapped
// (Buffer::Adopt): the pixels are never copied. One decode at a time has the GPU. A decode whose GPU part fails is
// decoded again by tinyexr alone (exr.cpp); three in a row and the GPU is left alone until Deneb starts again.
// Measured on an i9-14900HX's UHD Graphics: docs/dev/roadmap.md.
#include "codec/exrgpu.h"

#include "codec/igpu_device.h"
#include "util.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "exr_half_cs.h"

namespace deneb::exrgpu {

namespace {

using Microsoft::WRL::ComPtr;

constexpr uint32_t kStripes = 48;           // about this many stripes an image
constexpr UINT64 kView = UINT64(1) << 29;   // what a raw view of a buffer reaches (2^27 elements of 4 bytes)
constexpr UINT kGroup = 64;                 // threads a group (pairs of pixels across a row)
constexpr uint32_t kMaxGroups = 65535;      // a dispatch's groups along x or y (a stripe's rows: one group each)

// ExrCB in exr_half_cs.hlsl.
struct ExrCB {
    UINT width, rows, plane, mode, first, pad[3];
};
static_assert(sizeof(ExrCB) == 32, "ExrCB");

std::atomic<State> g_state{State::NotStarted};
std::mutex g_stateM;
std::condition_variable g_stateCv;
std::string g_status;  // under g_stateM

igpu::UmaDevice g_d;  // made by the start thread, then only read
ComPtr<ID3D11ComputeShader> g_cs;
ComPtr<ID3D11Buffer> g_cb;  // under g_ctxM

std::timed_mutex g_gpuM;  // one decode at a time
std::mutex g_ctxM;        // the context's commands: one stripe's (or a decode's start or end) at a time
std::atomic<int> g_decoded{0}, g_failed{0}, g_failedInRow{0};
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

UINT64 Align(UINT64 v, UINT64 a) { return (v + a - 1) / a * a; }

// ---- buffers kept for the next decode
//
// As codec/j2kgpu.cpp keeps its own: a new buffer costs more than its making (Windows makes its memory the GPU's when
// the GPU first uses it). A decode's buffers, and the pixels' buffer once its image lets it go, are kept a while for
// the next decode, which takes those of its sizes (rounded up to an eighth of a power of two).

enum class Kind { In, Out };  // the CPU writes, the GPU reads | the GPU writes, the image reads

struct Pooled {
    Kind kind = Kind::In;
    UINT64 bytes = 0;
    ComPtr<ID3D11Buffer> buf;
    ComPtr<ID3D11ShaderResourceView> srv;  // (In)
    double at = 0;                         // when given back
};

struct PoolState {
    std::mutex m;
    std::condition_variable cv;
    std::vector<Pooled> free;
    UINT64 bytes = 0;
    bool trimming = false;  // the thread that lets idle buffers go is running
};
PoolState& Pool()
{
    static PoolState* p = new PoolState;  // (never destroyed: an image may give its buffer back as Deneb exits)
    return *p;
}

// Kept at most: an eighth of the GPU's memory budget (the computer's memory: about half of it), 256 MB to 1.5 GB. A
// 46 MP RGB decode leaves about 1.1 GB.
std::atomic<UINT64> g_poolMost{UINT64(512) << 20};
constexpr double kPoolIdleMs = 15000;  // kept this long unused

UINT64 SizeClass(UINT64 b)
{
    b = std::max<UINT64>(b, 65536);
    UINT64 p = 65536;
    while (p * 2 <= b) p *= 2;
    return Align(b, std::max<UINT64>(p / 8, 65536));
}

void Trimmer()
{
    PoolState& P = Pool();
    std::unique_lock lk(P.m);
    for (;;) {
        P.cv.wait_for(lk, std::chrono::seconds(1));
        const double now = NowMs();
        std::vector<Pooled> drop;
        for (size_t i = 0; i < P.free.size();)
            if (now - P.free[i].at > kPoolIdleMs) {
                P.bytes -= P.free[i].bytes;
                drop.push_back(std::move(P.free[i]));
                P.free.erase(P.free.begin() + i);
            } else {
                ++i;
            }
        if (!drop.empty()) {
            lk.unlock();
            drop.clear();
            lk.lock();
        }
        if (P.free.empty()) {
            P.trimming = false;
            return;
        }
    }
}

void Give(Pooled&& b)
{
    if (!b.buf) return;
    PoolState& P = Pool();
    std::vector<Pooled> drop;  // (let go after the lock)
    std::lock_guard lk(P.m);
    b.at = NowMs();
    P.bytes += b.bytes;
    P.free.push_back(std::move(b));
    while (P.bytes > g_poolMost.load()) {  // the longest kept go first
        size_t o = 0;
        for (size_t i = 1; i < P.free.size(); ++i)
            if (P.free[i].at < P.free[o].at) o = i;
        P.bytes -= P.free[o].bytes;
        drop.push_back(std::move(P.free[o]));
        P.free.erase(P.free.begin() + o);
    }
    if (!P.trimming && !P.free.empty()) {
        P.trimming = true;
        std::thread(Trimmer).detach();
    }
}

// Lets every kept buffer go (the GPU's memory budget wants the room).
void DropPool()
{
    PoolState& P = Pool();
    std::vector<Pooled> drop;
    std::lock_guard lk(P.m);
    drop.swap(P.free);
    P.bytes = 0;
}

UINT64 PoolBytes()
{
    std::lock_guard lk(Pool().m);
    return Pool().bytes;
}

// A buffer of at least need bytes: a kept one, or a new one.
bool Take(Kind kind, UINT64 need, Pooled& out, bool* kept = nullptr)
{
    if (kept) *kept = false;
    const UINT64 bytes = SizeClass(need);
    {
        PoolState& P = Pool();
        std::lock_guard lk(P.m);
        size_t best = SIZE_MAX;
        for (size_t i = 0; i < P.free.size(); ++i) {
            const Pooled& f = P.free[i];
            if (f.kind == kind && f.bytes >= bytes && f.bytes <= bytes + bytes / 4 &&
                (best == SIZE_MAX || f.bytes < P.free[best].bytes))
                best = i;
        }
        if (best != SIZE_MAX) {
            P.bytes -= P.free[best].bytes;
            out = std::move(P.free[best]);
            P.free.erase(P.free.begin() + best);
            if (kept) *kept = true;
            return true;
        }
    }
    out = Pooled{};
    out.kind = kind;
    out.bytes = bytes;
    if (bytes > UINT_MAX) return false;
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = UINT(bytes);
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = kind == Kind::In ? D3D11_BIND_SHADER_RESOURCE : D3D11_BIND_UNORDERED_ACCESS;
    d.CPUAccessFlags = kind == Kind::In ? D3D11_CPU_ACCESS_WRITE : D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    if (FAILED(g_d.device->CreateBuffer(&d, nullptr, &out.buf))) return false;
    if (kind == Kind::In) {
        if (bytes > kView) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format = DXGI_FORMAT_R32_TYPELESS;
        v.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        v.BufferEx.NumElements = UINT(bytes / 4);
        v.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        if (FAILED(g_d.device->CreateShaderResourceView(out.buf.Get(), &v, &out.srv))) return false;
    }
    return true;
}

} // namespace

bool PixelsKept(uint64_t bytes)
{
    const UINT64 want = SizeClass(bytes);
    PoolState& P = Pool();
    std::lock_guard lk(P.m);
    for (const Pooled& f : P.free)
        if (f.kind == Kind::Out && f.bytes >= want && f.bytes <= want + want / 4) return true;  // (as Take finds one)
    return false;
}

namespace {

// The pixels' buffer, mapped while the image keeps it, then kept for the next decode.
struct Mapped {
    ComPtr<ID3D11DeviceContext> context;
    Pooled out;
    int64_t bytes;
    ~Mapped()
    {
        context->Unmap(out.buf.Get(), 0);  // (the context is multithread protected: from the thread that lets the image go)
        g_heldBytes -= bytes;
        Give(std::move(out));
    }
};

// A stripe of rows: its buffer, mapped while the CPU writes it, and what has come of its rows.
struct Stripe {
    std::mutex m;
    uint32_t top = 0, rows = 0;
    uint32_t have = 0;          // rows written (once each)
    int writing = 0;            // workers writing rows into it now
    bool sent = false;          // unmapped and sent to the GPU
    std::vector<uint8_t> got;   // each row: written
    Pooled in;
    uint8_t* ptr = nullptr;     // while mapped
};

} // namespace

struct Rows::Job {
    std::unique_lock<std::timed_mutex> gpu{g_gpuM, std::defer_lock};
    ID3D11DeviceContext* ctx = g_d.context.Get();
    uint32_t W = 0, H = 0, channels = 0, mode = 0, S = 0;
    UINT plane = 0, line = 0;  // bytes: a channel's halves in a row, a row's
    Pooled out;
    ComPtr<ID3D11UnorderedAccessView> uav;  // the pixels' buffer, a pixel an element
    // The pixels' buffer is made on a thread of its own while the CPU decodes (after the stripes' are mapped): a new
    // one (an image keeps the last) costs tens of ms, its memory cleared, on its making or on the GPU's first use of
    // it, and this way more of that is spent while the CPU decodes (46 MP of ZIP: 100 ms in place of 110, 2026-12-19).
    // Stripes whole before it is made wait for it, and it sends them.
    std::thread maker;
    std::mutex outM;
    bool outReady = false;               // out and uav made, or outWhy (under outM; neither changes after)
    std::string outWhy;
    std::vector<Stripe*> waiting;        // whole stripes waiting for it
    double tOut = 0;
    bool outKept = false;                // a kept buffer
    std::vector<std::unique_ptr<Stripe>> stripes;
    std::atomic<bool> again{false};      // a row came after its stripe was sent
    std::atomic<bool> sendFailed{false};
    std::string sendWhy;                 // (under g_ctxM)
    std::atomic<int> sentDuring{0};      // stripes sent while the CPU still decoded
    double t0 = 0, tBegun = 0;

    // Sends s, all its rows in, to the GPU (under g_ctxM).
    void Send(Stripe& s)
    {
        ctx->Unmap(s.in.buf.Get(), 0);
        s.ptr = nullptr;
        D3D11_MAPPED_SUBRESOURCE m{};
        HRESULT hr;
        if (FAILED(hr = ctx->Map(g_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            sendFailed = true;
            sendWhy = Format("the constants not mapped (0x%08lX)", static_cast<unsigned long>(hr));
            return;
        }
        const ExrCB cb = {W, s.rows, plane, mode, s.top * W, {}};
        std::memcpy(m.pData, &cb, sizeof cb);
        ctx->Unmap(g_cb.Get(), 0);
        ctx->CSSetShader(g_cs.Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, g_cb.GetAddressOf());
        ctx->CSSetShaderResources(0, 1, s.in.srv.GetAddressOf());
        ctx->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);  // (bound again: another decode may have)
        ctx->Dispatch((((W + 1) / 2) + kGroup - 1) / kGroup, s.rows, 1);
        ctx->Flush();  // (Direct3D holds commands back otherwise)
    }

    // On the maker thread: the pixels' buffer and its view, then the stripes that waited for them.
    void MakeOut(UINT64 bytes)
    {
        Pooled o;
        ComPtr<ID3D11UnorderedAccessView> v;
        std::string no;
        bool kept = false;
        if (!Take(Kind::Out, bytes, o, &kept)) {
            no = "the pixels' buffer not made";
        } else {
            // one view of the whole buffer (views of parts that end 256 to 512 MB into it are refused, 2026-12-19)
            D3D11_UNORDERED_ACCESS_VIEW_DESC d{};
            d.Format = DXGI_FORMAT_R32G32B32A32_UINT;
            d.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            d.Buffer.NumElements = UINT(o.bytes / 16);
            if (const HRESULT hr = g_d.device->CreateUnorderedAccessView(o.buf.Get(), &d, &v); FAILED(hr))
                no = Format("a view of the pixels' buffer not made (0x%08lX)", static_cast<unsigned long>(hr));
        }
        std::vector<Stripe*> now;
        {
            std::lock_guard lk(outM);
            out = std::move(o);
            uav = std::move(v);
            outWhy = no;
            outKept = kept;
            tOut = NowMs();
            outReady = true;
            if (no.empty()) now.swap(waiting);
        }
        if (!now.empty()) {
            std::lock_guard lk(g_ctxM);
            for (Stripe* s : now) {
                Send(*s);
                ++sentDuring;
            }
        }
    }

    void JoinMaker()
    {
        if (maker.joinable()) maker.join();
    }

    ~Job() { JoinMaker(); }

    void Unbind()
    {
        ID3D11ShaderResourceView* noSrv = nullptr;
        ID3D11UnorderedAccessView* noUav = nullptr;
        ctx->CSSetShaderResources(0, 1, &noSrv);
        ctx->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    }

    // Unmaps what is still mapped and gives the buffers back (the pixels' too, unless an image took it).
    void Release()
    {
        JoinMaker();
        {
            std::lock_guard lk(g_ctxM);
            for (auto& s : stripes)
                if (s->ptr) {
                    ctx->Unmap(s->in.buf.Get(), 0);
                    s->ptr = nullptr;
                }
            Unbind();
        }
        for (auto& s : stripes) Give(std::move(s->in));
        stripes.clear();
        Give(std::move(out));
    }
};

Rows::Rows() = default;
Rows::~Rows() { Abort(); }

void Rows::Abort()
{
    if (!j_) return;
    j_->Release();
    j_.reset();
}

Result Rows::Begin(uint32_t width, uint32_t height, int channels, uint32_t blockLines, int waitMs, std::string& why)
{
    Abort();
    if (g_state.load() != State::Ready) { why = "the iGPU is not ready"; return Result::Declined; }
    if (channels != 1 && channels != 3 && channels != 4) { why = Format("%d channels", channels); return Result::Declined; }
    const UINT64 pixels = UINT64(width) * height;
    if (!width || !height || pixels * 16 > kMaxBytes) { why = "larger than the iGPU's buffer of pixels"; return Result::Declined; }
    auto j = std::make_unique<Job>();
    j->t0 = NowMs();
    j->W = width;
    j->H = height;
    j->channels = uint32_t(channels);
    j->mode = channels == 1 ? 0 : channels == 3 ? 1 : 2;
    j->plane = UINT((UINT64(width) + 1) / 2 * 4);
    j->line = j->plane * UINT(channels);
    // stripes of whole blocks, about kStripes of them, each within a view
    const uint32_t lines = std::clamp<uint32_t>(blockLines, 1, 32);
    const uint32_t want = (height + kStripes - 1) / kStripes;
    j->S = std::max<uint32_t>(lines, (want + lines - 1) / lines * lines);
    j->S = std::min<uint32_t>(j->S, kMaxGroups / lines * lines);  // (a very tall image: more stripes)
    if ((UINT64(width) + 1) / 2 > UINT64(kMaxGroups) * kGroup || UINT64(j->S) * j->line > kView) {
        why = "rows too wide for the iGPU";
        return Result::Declined;
    }
    const uint32_t ns = (height + j->S - 1) / j->S;
    const UINT64 total = SizeClass(pixels * 16) + UINT64(ns) * SizeClass(UINT64(j->S) * j->line);

    // the GPU: free within waitMs, room in its memory budget
    const bool locked = waitMs < 0 ? (j->gpu.lock(), true) : waitMs == 0 ? j->gpu.try_lock()
                                                                       : j->gpu.try_lock_for(std::chrono::milliseconds(waitMs));
    if (!locked) { why = "the iGPU busy with another file"; return Result::Declined; }
    DXGI_QUERY_VIDEO_MEMORY_INFO mem{};
    if (SUCCEEDED(g_d.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem)) && mem.CurrentUsage + total > mem.Budget &&
        PoolBytes()) {  // (the kept buffers count as used: let them go first)
        DropPool();
        g_d.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem);
    }
    if (mem.Budget && mem.CurrentUsage + total > mem.Budget) {
        why = Format("the GPU's memory budget has no room (%.1f of %.1f GB used, %.2f GB wanted)", mem.CurrentUsage / 1e9,
                     mem.Budget / 1e9, total / 1e9);
        return Result::Declined;
    }

    // the buffers: the pixels' on the side, each stripe's here, mapped
    std::string no;
    j->stripes.reserve(ns);
    for (uint32_t s = 0; s < ns && no.empty(); ++s) {
        auto st = std::make_unique<Stripe>();
        st->top = s * j->S;
        st->rows = std::min(j->S, height - st->top);
        st->got.assign(st->rows, 0);
        if (!Take(Kind::In, UINT64(j->S) * j->line, st->in)) no = "a stripe's buffer not made";
        j->stripes.push_back(std::move(st));
    }
    if (no.empty()) {
        std::lock_guard lk(g_ctxM);
        for (auto& st : j->stripes) {
            D3D11_MAPPED_SUBRESOURCE ms{};
            if (FAILED(j->ctx->Map(st->in.buf.Get(), 0, D3D11_MAP_WRITE, 0, &ms)) || !ms.pData) {
                no = "a stripe's buffer not mapped";
                break;
            }
            st->ptr = static_cast<uint8_t*>(ms.pData);
        }
    }
    if (no.empty()) {
        try {
            j->maker = std::thread([jp = j.get(), bytes = pixels * 16] { jp->MakeOut(bytes); });
        } catch (...) {
            j->MakeOut(pixels * 16);
        }
    }
    if (no.empty() && igpu::TestMode() == "fail") no = "DENEB_IGPU_TEST=fail";
    if (!no.empty()) {
        j->Release();
        why = no;
        ++g_failed;
        Log("EXR iGPU: failed (%s)", no.c_str());
        if (++g_failedInRow >= 3) {
            Log("EXR iGPU: three decodes in a row failed, left alone from now on");
            Settle(State::Unavailable, "three decodes in a row failed (" + no + ")");
        }
        return Result::Failed;
    }
    j->tBegun = NowMs();
    j_ = std::move(j);
    return Result::Done;
}

void Rows::Put(const uint8_t* const* ch, int first, int n)
{
    Job& j = *j_;
    const size_t rowBytes = size_t(j.W) * 2;
    int64_t y = std::max<int64_t>(first, 0);
    const int64_t end = std::min<int64_t>(int64_t(first) + n, j.H);
    while (y < end) {
        Stripe& s = *j.stripes[size_t(y / j.S)];
        const int64_t y1 = std::min<int64_t>(end, int64_t(s.top) + s.rows);
        {
            std::lock_guard lk(s.m);
            if (s.sent) {  // (a damaged file's blocks that claim the same rows: decoded one by one, in the table's order)
                j.again = true;
                y = y1;
                continue;
            }
            ++s.writing;
            for (int64_t r = y; r < y1; ++r)
                if (!s.got[size_t(r - s.top)]) {
                    s.got[size_t(r - s.top)] = 1;
                    ++s.have;
                }
        }
        for (int64_t r = y; r < y1; ++r) {
            uint8_t* o = s.ptr + size_t(r - s.top) * j.line;
            const size_t from = size_t(r - first) * rowBytes;
            for (uint32_t k = 0; k < j.channels; ++k) std::memcpy(o + size_t(k) * j.plane, ch[k] + from, rowBytes);
        }
        bool send;
        {
            std::lock_guard lk(s.m);
            --s.writing;
            send = !s.sent && s.writing == 0 && s.have == s.rows;
            if (send) s.sent = true;
        }
        if (send) {
            bool now;
            {
                std::lock_guard lk(j.outM);
                now = j.outReady;
                if (!now) j.waiting.push_back(&s);  // (the maker sends it)
                else if (!j.outWhy.empty()) send = false;  // (Finish fails)
            }
            if (now && send) {
                std::lock_guard lk(g_ctxM);
                j.Send(s);
                ++j.sentDuring;
            }
        }
        y = y1;
    }
}

Result Rows::Finish(Image& out, std::string& why)
{
    if (!j_) { why = "not begun"; return Result::Failed; }
    Job& j = *j_;
    const double tDecoded = NowMs();
    auto fail = [&](const std::string what) {  // (a copy: what may be the job's, let go here)
        j.Release();
        j_.reset();
        why = what;
        ++g_failed;
        Log("EXR iGPU: failed (%s)", what.c_str());
        if (++g_failedInRow >= 3) {
            Log("EXR iGPU: three decodes in a row failed, left alone from now on");
            Settle(State::Unavailable, "three decodes in a row failed (" + what + ")");
        }
        return Result::Failed;
    };
    j.JoinMaker();  // (the stripes that waited for the pixels' buffer sent)
    if (!j.outWhy.empty()) return fail(j.outWhy);
    const double tMade = j.tOut;
    const bool kept = j.outKept;
    if (j.again) {  // (not the GPU's fault: not counted)
        j.Release();
        j_.reset();
        why = "rows came again after their stripe went to the GPU";
        return Result::Failed;
    }
    // the stripes not sent yet: rows no block gave (a damaged file) as zeros
    int missing = 0;
    D3D11_MAPPED_SUBRESOURCE ms{};
    HRESULT hr;
    {
        std::lock_guard lk(g_ctxM);
        for (auto& s : j.stripes) {
            if (s->sent) continue;
            for (uint32_t r = 0; r < s->rows; ++r)
                if (!s->got[r]) {
                    std::memset(s->ptr + size_t(r) * j.line, 0, j.line);
                    ++missing;
                }
            s->sent = true;
            j.Send(*s);
        }
        j.Unbind();
        hr = j.sendFailed ? E_FAIL : j.ctx->Map(j.out.buf.Get(), 0, D3D11_MAP_READ_WRITE, 0, &ms);  // (waits for the GPU)
    }
    if (j.sendFailed) return fail(j.sendWhy);
    if (FAILED(hr) || !ms.pData) return fail(Format("the pixels' buffer not mapped (0x%08lX)", static_cast<unsigned long>(hr)));
    const double tGpu = NowMs();
    out.Shape(j.W, j.H, 4, PixelType::F32, 32);
    const int64_t bytes = int64_t(j.W) * j.H * 16;
    std::shared_ptr<void> keep(new Mapped{g_d.context, std::move(j.out), bytes});
    g_heldBytes += bytes;
    out.pixels.Adopt(static_cast<uint8_t*>(ms.pData), size_t(bytes), std::move(keep));
    out.decoder = kDecoderName;
    const int sent = j.sentDuring.load();
    const size_t ns = j.stripes.size();
    const uint32_t channels = j.channels, S = j.S;
    const double t0 = j.t0, tBegun = j.tBegun;
    j.Release();  // (the stripes' buffers back; the pixels' is the image's now)
    j_.reset();
    g_failedInRow = 0;
    ++g_decoded;
    Log("EXR iGPU: %ux%u, %u channels; set up %.1f ms (the pixels' buffer %s, ready at %.1f), decoded %.1f, the GPU after "
        "it %.1f (%d of %zu stripes of %u rows sent during the decode%s); images hold %.0f MB, %.0f MB kept for the next",
        out.width, out.height, channels, tBegun - t0, kept ? "kept" : "new", tMade - t0, tDecoded - tBegun, tGpu - tDecoded,
        sent, ns, S, missing ? Format(", %d rows missing", missing).c_str() : "", g_heldBytes.load() / 1048576.0,
        PoolBytes() / 1048576.0);
    return Result::Done;
}

// ---- start

namespace {
void InitThread()
{
    const double t0 = NowMs();
    std::string err;
    igpu::UmaDevice d;
    bool ok = igpu::CreateUmaDevice(0, d, err);
    if (ok) {
        HRESULT hr = d.device->CreateComputeShader(g_CSExrHalf, sizeof g_CSExrHalf, nullptr, &g_cs);
        if (SUCCEEDED(hr)) {
            D3D11_BUFFER_DESC cd{};
            cd.ByteWidth = sizeof(ExrCB);
            cd.Usage = D3D11_USAGE_DYNAMIC;
            cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            cd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            hr = d.device->CreateBuffer(&cd, nullptr, &g_cb);
        }
        if (FAILED(hr)) {
            err = Format("the shader or its constant buffer not made (0x%08lX)", static_cast<unsigned long>(hr));
            ok = false;
        }
    }
    if (!ok) {
        Log("EXR iGPU: unavailable (%s)", err.c_str());
        Settle(State::Unavailable, err);
        return;
    }
    g_d = d;
    DXGI_QUERY_VIDEO_MEMORY_INFO mem{};
    if (SUCCEEDED(g_d.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem)) && mem.Budget)
        g_poolMost = std::clamp<UINT64>(mem.Budget / 8, UINT64(256) << 20, UINT64(1536) << 20);
    const double ms = NowMs() - t0;
    Log("EXR iGPU: %s, ready in %.1f ms (memory budget %.1f GB: up to %.0f MB of buffers kept)", g_d.name.c_str(), ms,
        mem.Budget / 1e9, g_poolMost.load() / 1048576.0);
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
    return text + Format("; %d decoded, %d failed, %.0f MB of images held, %.0f MB kept for the next", g_decoded.load(),
                         g_failed.load(), g_heldBytes.load() / 1048576.0, PoolBytes() / 1048576.0);
}

} // namespace deneb::exrgpu
