// HTJ2K with the integrated GPU: see j2kgpu.h.
//
// OpenJPH reads the codestream, its code blocks' bytes left where they are in the file (ports/openjph), and lays it
// out (ojph::deneb::describe). The code blocks are decoded on the CPU's threads (ParallelFor), each straight into its
// subband's buffer: a buffer in the GPU's memory, which is the computer's, mapped while the CPU writes it, which the GPU
// then reads where the CPU wrote it. The wavelet is inverted a level a pass (shaders/j2k_idwt_cs.hlsl): a tile's
// levels below the last once their blocks are all in, its last level in stripes of band rows, each as soon as its
// blocks and its neighbours' are in, so the GPU works while the CPU still decodes. The last pass writes the pixels
// (colour transform, level shift, clamp) into a buffer the image keeps mapped (Buffer::Adopt), never copied. Subband
// samples are kept as 16 bits when the codestream says they fit (K_max <= 15): half what the GPU reads.
//
// One decode at a time has the GPU: the image on screen waits for it a moment, a neighbour read ahead does not. A
// decode the GPU's part fails is decoded again by OpenJPH alone (jpeg2000.cpp); three in a row and the GPU is left
// alone until Deneb starts again. Measured on an i9-14900HX's UHD Graphics: docs/dev/roadmap.md.
#include "codec/j2kgpu.h"

#include "codec/igpu_device.h"
#include "util.h"

#include <windows.h>

#include <openjph/ojph_arch.h>
#include <openjph/ojph_codestream.h>
#include <openjph/ojph_deneb.h>
#include <openjph/ojph_file.h>
#include <openjph/ojph_mem.h>
#include <openjph/ojph_params.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <malloc.h>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "j2k_level22_cs.h"
#include "j2k_level24_cs.h"
#include "j2k_level44_cs.h"
#include "j2k_top144_cs.h"
#include "j2k_top124_cs.h"
#include "j2k_top344_cs.h"
#include "j2k_top324_cs.h"

namespace deneb::j2kgpu {

namespace {

using Microsoft::WRL::ComPtr;
namespace od = ojph::deneb;

constexpr UINT64 kView = UINT64(1) << 29;  // what a raw view of a buffer reaches (2^27 elements of 4 bytes)
static_assert(kMaxBytes <= kView, "the pixels within one view");
constexpr uint32_t kStripeRows = 256;      // a stripe of the last level: at least this many band rows
constexpr uint32_t kWalk = 32;             // image rows a GPU thread walks down
constexpr size_t kChunk = 16;              // code blocks a turn of the CPU's threads

// LevelCB and TopCB in j2k_idwt_cs.hlsl.
struct LevelCB {
    UINT w, h, lw, lh, rows, dstPitch, pad0, pad1;
    INT a0, b0, e0, pad2, a1, b1, e1, pad3;
    UINT off[4], pitch[4];
};
struct TopCB {
    UINT w, h, lw, lh, rows, R0, R1, P;
    UINT outPitch, outBase, colour, maxv, alpha, bytes, pad0, pad1;
    INT a0, b0, e0, pad2, a1, b1, e1, pad3;
    UINT so[3][4], sp[3][4];
    INT shift[4];
};
static_assert(sizeof(LevelCB) % 16 == 0 && sizeof(TopCB) % 16 == 0, "constant buffers");

std::atomic<State> g_state{State::NotStarted};
std::mutex g_stateM;
std::condition_variable g_stateCv;
std::string g_status;  // under g_stateM

igpu::UmaDevice g_d;  // made by the start thread, then only read
// A level below the last: bands of 32 bits; of 16 with the LL band the source (level 1); of 16, a level's LL the source.
ComPtr<ID3D11ComputeShader> g_level[3];
ComPtr<ID3D11ComputeShader> g_top[2][2];  // the last level: [3 components][bands of 16 bits]
ComPtr<ID3D11Buffer> g_cbLevel, g_cbTop;  // under g_gpuM

std::timed_mutex g_gpuM;  // one decode at a time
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

// ---- buffers

UINT64 Align(UINT64 v, UINT64 a) { return (v + a - 1) / a * a; }

bool RawBuffer(UINT64 bytes, UINT bind, UINT cpu, ComPtr<ID3D11Buffer>& b)
{
    if (bytes > kView) return false;
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = UINT(Align(std::max<UINT64>(bytes, 16), 16));
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = bind;
    d.CPUAccessFlags = cpu;
    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    return SUCCEEDED(g_d.device->CreateBuffer(&d, nullptr, &b));
}

bool Srv(ID3D11Buffer* b, ComPtr<ID3D11ShaderResourceView>& v)
{
    D3D11_BUFFER_DESC bd;
    b->GetDesc(&bd);
    D3D11_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    d.BufferEx.FirstElement = 0;
    d.BufferEx.NumElements = bd.ByteWidth / 4;
    d.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    return SUCCEEDED(g_d.device->CreateShaderResourceView(b, &d, &v));
}

bool Uav(ID3D11Buffer* b, ComPtr<ID3D11UnorderedAccessView>& v)
{
    D3D11_BUFFER_DESC bd;
    b->GetDesc(&bd);
    D3D11_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    d.Buffer.FirstElement = 0;
    d.Buffer.NumElements = bd.ByteWidth / 4;
    d.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    return SUCCEEDED(g_d.device->CreateUnorderedAccessView(b, &d, &v));
}

// ---- buffers kept for the next decode
//
// A new buffer costs more than its making: the GPU's first work that uses it waits while Windows makes its memory the
// GPU's (measured: 50 MP RGB, about 25 ms to make the buffers and 30-60 ms more in the first pass). The buffers of a
// decode, and the pixels' buffer once its image lets it go, are kept a while for the next decode, which takes those
// of its sizes (sizes rounded up to an eighth of a power of two, so neighbours of slightly different sizes share them).

enum class Kind { In, Ll, Out };  // the CPU writes, the GPU reads | the GPU's own | the GPU writes, the image reads

struct Pooled {
    Kind kind = Kind::In;
    UINT64 bytes = 0;
    ComPtr<ID3D11Buffer> buf;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    double at = 0;  // when given back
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
// 96 MP RGB decode leaves about 940 MB.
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
    std::vector<Pooled> drop;
    {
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
bool Take(Kind kind, UINT64 need, Pooled& out)
{
    const UINT64 bytes = SizeClass(need);
    {
        PoolState& P = Pool();
        std::lock_guard lk(P.m);
        size_t best = SIZE_MAX;
        for (size_t i = 0; i < P.free.size(); ++i) {
            const Pooled& f = P.free[i];
            if (f.kind == kind && f.bytes >= bytes && f.bytes <= bytes + bytes / 4 && (best == SIZE_MAX || f.bytes < P.free[best].bytes))
                best = i;
        }
        if (best != SIZE_MAX) {
            P.bytes -= P.free[best].bytes;
            out = std::move(P.free[best]);
            P.free.erase(P.free.begin() + best);
            return true;
        }
    }
    out = Pooled{};
    out.kind = kind;
    out.bytes = bytes;
    const UINT bind = kind == Kind::In ? D3D11_BIND_SHADER_RESOURCE
                      : kind == Kind::Ll ? D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS
                                         : D3D11_BIND_UNORDERED_ACCESS;
    const UINT cpu = kind == Kind::In ? D3D11_CPU_ACCESS_WRITE : kind == Kind::Ll ? 0 : D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    if (!RawBuffer(bytes, bind, cpu, out.buf)) return false;
    if ((bind & D3D11_BIND_SHADER_RESOURCE) && !Srv(out.buf.Get(), out.srv)) return false;
    if ((bind & D3D11_BIND_UNORDERED_ACCESS) && !Uav(out.buf.Get(), out.uav)) return false;
    return true;
}

// The pixels' buffer, mapped while the image keeps it, then kept for the next decode.
struct Mapped {
    ComPtr<ID3D11DeviceContext> context;
    Pooled out;
    int64_t bytes;
    ~Mapped()
    {
        context->Unmap(out.buf.Get(), 0);
        g_heldBytes -= bytes;
        Give(std::move(out));
    }
};

// A buffer the CPU writes (mapped meanwhile) and the GPU reads.
struct InBuf {
    Pooled p;
    uint8_t* ptr = nullptr;  // while mapped
};

// One tile-component's buffers.
struct TileComp {
    InBuf low;                    // its bands below the last level
    std::vector<InBuf> stripes;   // its last level's HL, LH, HH, a stripe of band rows each
    UINT64 topOff[3] = {};        // HL, LH, HH in a stripe's buffer (bytes)
    Pooled ll[2];                 // the LL a level makes (32 bits), by the parity of the level
};

// One tile's progress.
struct TileRun {
    std::vector<uint32_t> R;     // the last level's stripes: band rows R[s] .. R[s + 1]
    uint32_t group0 = 0;         // its groups of blocks: group0 its levels below the last, group0 + 1 + s stripe s
    bool lowSent = false;        // (under the context's lock)
    std::vector<char> stripeIn, stripeSent;
};

ojph::ui32* Scratch();

struct Job {
    const od::layout& L;
    ID3D11DeviceContext* ctx = g_d.context.Get();
    uint32_t W = 0, H = 0, X0 = 0, Y0 = 0, nc = 0, bps = 1, bpp = 1, bitDepth = 8;
    UINT outPitch = 0;
    bool s16 = false;
    std::vector<int> bandLevel;          // by band: its resolution
    std::vector<UINT64> bandOff;         // by band below the last level: in its tile-component's low buffer (bytes)
    std::vector<uint32_t> bandPitch;     // by band: samples a row
    std::vector<TileComp> tc;            // by component of the layout
    std::vector<TileRun> tiles;
    std::unique_ptr<std::atomic<uint32_t>[]> left;  // by group: blocks not yet decoded
    uint32_t groups = 0;
    struct Item { uint32_t block, group; };
    std::vector<Item> order;
    Pooled out;                          // (given to the image, or back to the pool)
    std::mutex ctxM;                     // the context's calls in order
    std::atomic<bool> pumpAgain{false};
    std::atomic<int> sentDuring{0};      // last level passes sent while blocks were still being decoded
    int stripes = 0;
    bool decoding = true;                // (under ctxM)

    explicit Job(const od::layout& l) : L(l) {}
    ~Job()  // (nothing mapped or bound by then: Release)
    {
        for (auto& t : tc) {
            Give(std::move(t.low.p));
            for (auto& s : t.stripes) Give(std::move(s.p));
            Give(std::move(t.ll[0]));
            Give(std::move(t.ll[1]));
        }
        Give(std::move(out));
    }

    bool IsTop(uint32_t b) const
    {
        const auto& bd = L.bands[b];
        return bd.orient != 0 && bandLevel[b] == int(L.comps[bd.comp].decomps);
    }

    void Unmap(InBuf& b)
    {
        if (!b.ptr) return;
        ctx->Unmap(b.p.buf.Get(), 0);
        b.ptr = nullptr;
    }

    // Leaves nothing mapped and nothing bound (under ctxM).
    void Release()
    {
        for (auto& t : tc) {
            Unmap(t.low);
            for (auto& s : t.stripes) Unmap(s);
        }
        ID3D11ShaderResourceView* none[12] = {};
        ID3D11UnorderedAccessView* noUav = nullptr;
        ctx->CSSetShaderResources(0, 12, none);
        ctx->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    }

    template <class T> void SetConstants(ID3D11Buffer* cb, const T& v)
    {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, &v, sizeof v);
            ctx->Unmap(cb, 0);
        }
        ctx->CSSetConstantBuffers(0, 1, &cb);
    }

    // srvs: 12 (the slots past a pass's own null)
    void Bind(ID3D11ComputeShader* cs, ID3D11ShaderResourceView* const* srvs, ID3D11UnorderedAccessView* uav)
    {
        ID3D11UnorderedAccessView* noUav = nullptr;
        ctx->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);  // (a view read now may have been written last)
        ctx->CSSetShaderResources(0, 12, srvs);
        ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        ctx->CSSetShader(cs, nullptr, 0);
    }

    // Tile t's levels below the last (under ctxM): its bands' buffers made over to the GPU, a pass each level.
    void SendLow(size_t t)
    {
        const auto& tl = L.tiles[t];
        for (uint32_t k = 0; k < tl.num_comps; ++k) {
            const size_t ci = tl.first_comp + k;
            const auto& c = L.comps[ci];
            TileComp& m = tc[ci];
            Unmap(m.low);
            for (uint32_t r = 1; r < c.decomps; ++r) {
                const auto& lv = c.levels[r];
                const auto& lo = c.levels[r - 1];
                LevelCB q{};
                q.w = lv.w;
                q.h = lv.h;
                q.lw = (lv.w + 1) / 2;
                q.lh = (lv.h + 1) / 2;
                q.rows = kWalk;
                q.dstPitch = (lv.w + 3) & ~3u;
                q.a0 = c.steps[0].a; q.b0 = c.steps[0].b; q.e0 = INT(c.steps[0].e);
                q.a1 = c.steps[1].a; q.b1 = c.steps[1].b; q.e1 = INT(c.steps[1].e);
                for (int j = 0; j < 3; ++j) {  // (a band with no rows or columns: none, not read)
                    const uint32_t b = lv.band[j + 1];
                    q.off[j] = b == ~0u ? 0 : UINT(bandOff[b]);
                    q.pitch[j] = b == ~0u ? 0 : bandPitch[b];
                }
                ID3D11ShaderResourceView* src;
                if (r == 1) {
                    q.off[3] = UINT(bandOff[lo.band[0]]);
                    q.pitch[3] = bandPitch[lo.band[0]];
                    src = m.low.p.srv.Get();
                } else {
                    q.off[3] = 0;
                    q.pitch[3] = (lo.w + 3) & ~3u;
                    src = m.ll[(r - 1) & 1].srv.Get();
                }
                SetConstants(g_cbLevel.Get(), q);
                ID3D11ShaderResourceView* srvs[12] = {m.low.p.srv.Get(), src};
                Bind(g_level[!s16 ? 0 : r == 1 ? 1 : 2].Get(), srvs, m.ll[r & 1].uav.Get());
                ctx->Dispatch(((q.w + 3) / 4 + 63) / 64, (q.lh + kWalk / 2 - 1) / (kWalk / 2), 1);
            }
        }
        tiles[t].lowSent = true;
    }

    // Stripe s of tile t's last level (under ctxM), into the image.
    void SendStripe(size_t t, size_t s)
    {
        const auto& tl = L.tiles[t];
        const auto& c0 = L.comps[tl.first_comp];
        const auto& top = c0.levels[c0.decomps];
        const TileRun& tr = tiles[t];
        const size_t ns = tr.R.size() - 1;
        TopCB q{};
        q.w = top.w;
        q.h = top.h;
        q.lw = (top.w + 1) / 2;
        q.lh = (top.h + 1) / 2;
        q.rows = kWalk;
        q.R0 = tr.R[s];
        q.R1 = tr.R[s + 1];
        q.P = s > 0 ? tr.R[s] - tr.R[s - 1] : 0;
        q.outPitch = outPitch;
        q.outBase = UINT((size_t(c0.y0 - Y0) * outPitch) + size_t(c0.x0 - X0) * bpp);
        q.colour = tl.colour_transform ? 1 : 0;
        q.maxv = bps == 1 ? 255 : 65535;
        q.alpha = bps == 1 ? 255 : (1u << bitDepth) - 1;
        q.bytes = bps;
        q.a0 = c0.steps[0].a; q.b0 = c0.steps[0].b; q.e0 = INT(c0.steps[0].e);
        q.a1 = c0.steps[1].a; q.b1 = c0.steps[1].b; q.e1 = INT(c0.steps[1].e);
        ID3D11ShaderResourceView* srvs[12] = {};
        for (uint32_t k = 0; k < tl.num_comps; ++k) {
            const size_t ci = tl.first_comp + k;
            const auto& c = L.comps[ci];
            TileComp& m = tc[ci];
            q.shift[k] = c.is_signed ? 0 : INT(1u << (c.bit_depth - 1));
            for (int j = 0; j < 3; ++j) {
                const uint32_t b = c.levels[c.decomps].band[j + 1];
                q.so[k][j] = UINT(m.topOff[j]);
                q.sp[k][j] = b == ~0u ? 0 : bandPitch[b];
            }
            if (c.decomps == 1) {  // its LL source: the LL band
                const uint32_t b = c.levels[0].band[0];
                q.so[k][3] = UINT(bandOff[b]);
                q.sp[k][3] = bandPitch[b];
                srvs[4 * k + 3] = m.low.p.srv.Get();
            } else {               // the LL the level below made
                q.so[k][3] = 0;
                q.sp[k][3] = (c.levels[c.decomps - 1].w + 3) & ~3u;
                srvs[4 * k + 3] = m.ll[(c.decomps - 1) & 1].srv.Get();
            }
            srvs[4 * k + 0] = m.stripes[s > 0 ? s - 1 : s].p.srv.Get();
            srvs[4 * k + 1] = m.stripes[s].p.srv.Get();
            srvs[4 * k + 2] = m.stripes[s + 1 < ns ? s + 1 : s].p.srv.Get();
        }
        SetConstants(g_cbTop.Get(), q);
        Bind(g_top[nc == 3][s16].Get(), srvs, out.uav.Get());
        ctx->Dispatch(((q.w + 3) / 4 + 63) / 64, (q.R1 - q.R0 + kWalk / 2 - 1) / (kWalk / 2), 1);
        if (decoding) ++sentDuring;
    }

    // Whatever is now ready, sent to the GPU at once (under ctxM).
    void Pump()
    {
        bool sent = false;
        for (size_t t = 0; t < tiles.size(); ++t) {
            TileRun& tr = tiles[t];
            const auto& tl = L.tiles[t];
            if (!tr.lowSent) {
                if (left[tr.group0].load() != 0) continue;
                SendLow(t);
                sent = true;
            }
            const size_t ns = tr.R.size() - 1;
            for (size_t s = 0; s < ns; ++s) {
                if (tr.stripeIn[s] || left[tr.group0 + 1 + s].load() != 0) continue;
                for (uint32_t k = 0; k < tl.num_comps; ++k) Unmap(tc[tl.first_comp + k].stripes[s]);
                tr.stripeIn[s] = 1;
            }
            for (size_t s = 0; s < ns; ++s) {
                if (tr.stripeSent[s] || !tr.stripeIn[s] || (s > 0 && !tr.stripeIn[s - 1]) || (s + 1 < ns && !tr.stripeIn[s + 1]))
                    continue;
                SendStripe(t, s);
                tr.stripeSent[s] = 1;
                sent = true;
            }
        }
        if (sent) ctx->Flush();  // (Direct3D holds commands back otherwise; this waits a few ms at times, on one thread)
    }

    // One block decoded into its band's buffer, and its group's stripes sent if it was the group's last.
    bool DecodeBlock(const Item& it)
    {
        const od::block& b = L.blocks[it.block];
        const od::band& bd = L.bands[b.band];
        TileComp& m = tc[bd.comp];
        const size_t pitch = bandPitch[b.band];
        uint8_t* base;
        uint32_t y = b.y;
        if (IsTop(b.band)) {
            const TileRun& tr = tiles[L.comps[bd.comp].tile];
            const size_t s = it.group - tr.group0 - 1;
            base = m.stripes[s].ptr + m.topOff[bd.orient - 1];
            y -= tr.R[s];
        } else {
            base = m.low.ptr + bandOff[b.band];
        }
        ojph::ui32* scratch = Scratch();
        if (!scratch) return false;
        const bool ok = s16 ? od::decode16(L, b, reinterpret_cast<ojph::si16*>(base) + size_t(y) * pitch + b.x, pitch, scratch)
                            : od::decode(L, b, reinterpret_cast<int32_t*>(base) + size_t(y) * pitch + b.x, pitch, scratch);
        if (!ok) return false;
        if (left[it.group].fetch_sub(1) == 1) Kick();
        return true;
    }

    // A group of blocks is in: pumped by this thread, or by the one pumping now (no thread waits for another).
    void Kick()
    {
        pumpAgain.store(true);
        while (pumpAgain.load()) {
            std::unique_lock lk(ctxM, std::try_to_lock);
            if (!lk.owns_lock()) return;  // the thread that has it sees pumpAgain before it lets go
            if (!pumpAgain.exchange(false)) return;
            Pump();
        }
    }
};

// Block decoding's scratch, one per thread (kept: the pool's threads live as long as Deneb).
ojph::ui32* Scratch()
{
    struct S {
        ojph::ui32* p = nullptr;
        ~S() { _aligned_free(p); }
    };
    thread_local S s;
    if (!s.p) s.p = static_cast<ojph::ui32*>(_aligned_malloc(od::scratch_elements() * sizeof(ojph::ui32), 64));
    return s.p;
}

// What the shaders do not take, or "" (the layout checked against the image's shape).
std::string Unsupported(const od::layout& L, uint32_t nc, uint32_t X0, uint32_t bpp)
{
    if (L.tiles.empty()) return "no tiles";
    if (L.tiles.size() > kMaxTiles) return Format("%zu tiles (more than %u)", L.tiles.size(), kMaxTiles);
    for (const auto& tl : L.tiles) {
        if (tl.num_comps != nc) return "a tile of another number of components";
        const auto& c0 = L.comps[tl.first_comp];
        for (uint32_t k = 0; k < tl.num_comps; ++k) {
            const auto& c = L.comps[tl.first_comp + k];
            if (!c.reversible || c.steps.size() != 2) return "irreversible (9/7) wavelet";
            if (c.nlt_type3) return "a non-linearity (NLT)";
            if (c.downsampled) return "a subsampled component";
            if (c.is_signed) return "signed samples";
            if (c.decomps == 0) return "no wavelet levels";
            if (c.levels.size() != size_t(c.decomps) + 1) return "levels missing";
            for (uint32_t r = 1; r <= c.decomps; ++r) {
                const auto& lv = c.levels[r];
                if (!lv.horz || !lv.vert) return "a level transformed one way only";
                if ((lv.x0 & 1) || (lv.y0 & 1)) return "a level at an odd position";
                if (!lv.w || !lv.h) return "an empty level";
                // a band is missing only when it has no columns or no rows (a level 1 wide or 1 high)
                const bool noHigh[2] = {lv.w - (lv.w + 1) / 2 == 0, lv.h - (lv.h + 1) / 2 == 0};
                const bool empty[3] = {noHigh[0], noHigh[1], noHigh[0] || noHigh[1]};
                for (int j = 0; j < 3; ++j)
                    if ((lv.band[j + 1] == ~0u) != empty[j]) return "a level's band missing";
            }
            if (c.levels[0].band[0] == ~0u) return "the LL band missing";
            // the last level of a tile's components walked together
            const auto& top = c.levels[c.decomps], &top0 = c0.levels[c0.decomps];
            if (top.x0 != top0.x0 || top.y0 != top0.y0 || top.w != top0.w || top.h != top0.h)
                return "components of different sizes";
            for (int s = 0; s < 2; ++s)
                if (c.steps[s].a != c0.steps[s].a || c.steps[s].b != c0.steps[s].b || c.steps[s].e != c0.steps[s].e)
                    return "components with different wavelets";
        }
        // the pixels a GPU thread writes, whole words: a tile's first pixel on a word's first byte
        if (((size_t(c0.x0) - X0) * bpp) % 4) return "a tile not on a 4-byte boundary";
    }
    for (const auto& b : L.bands)
        if (b.wide) return "samples wider than 32 bits";
    return {};
}

// The last level's stripes of tile t: band rows where every top band of the tile starts a row of its blocks (or has
// no rows left), at least kStripeRows apart.
std::vector<uint32_t> Stripes(const od::layout& L, size_t t)
{
    const auto& tl = L.tiles[t];
    const auto& c0 = L.comps[tl.first_comp];
    const uint32_t lh = (c0.levels[c0.decomps].h + 1) / 2;
    std::vector<std::vector<uint32_t>> starts;  // per top band: its block rows' first rows
    std::vector<uint32_t> heights;
    for (uint32_t k = 0; k < tl.num_comps; ++k) {
        const auto& c = L.comps[tl.first_comp + k];
        for (int j = 1; j <= 3; ++j) {
            if (c.levels[c.decomps].band[j] == ~0u) continue;
            const auto& bd = L.bands[c.levels[c.decomps].band[j]];
            std::vector<uint32_t> ys;
            for (uint32_t i = 0; i < bd.num_blocks; ++i) ys.push_back(L.blocks[bd.first_block + i].y);
            std::sort(ys.begin(), ys.end());
            ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
            starts.push_back(std::move(ys));
            heights.push_back(bd.h);
        }
    }
    std::vector<uint32_t> R{0};
    if (starts.empty()) {  // (no high bands: one stripe)
        R.push_back(lh);
        return R;
    }
    for (uint32_t y : starts[0]) {
        if (y == 0 || y >= lh || y - R.back() < kStripeRows) continue;
        bool ok = true;
        for (size_t i = 0; i < starts.size() && ok; ++i)
            ok = y >= heights[i] || std::binary_search(starts[i].begin(), starts[i].end(), y);
        if (ok) R.push_back(y);
    }
    R.push_back(lh);
    return R;
}

} // namespace

Result Decode(const uint8_t* cs, size_t n, Image& out, int waitMs, const std::atomic<bool>* cancel, std::string& why)
{
    if (g_state.load() != State::Ready) { why = "the iGPU is not ready"; return Result::Declined; }
    const double t0 = NowMs();
    ojph::mem_infile in;
    in.open(cs, n);
    ojph::codestream code;
    od::layout L;
    uint32_t W = 0, H = 0, X0 = 0, Y0 = 0, nc = 0, prec = 0;
    try {
        code.read_headers(&in);
        ojph::param_siz siz = code.access_siz();
        nc = siz.get_num_components();
        X0 = siz.get_image_offset().x;
        Y0 = siz.get_image_offset().y;
        W = siz.get_image_extent().x - X0;
        H = siz.get_image_extent().y - Y0;
        if (nc != 1 && nc != 3) { why = Format("%u components", nc); return Result::Declined; }
        for (uint32_t c = 0; c < nc; ++c) {
            if (siz.is_signed(c)) { why = "signed samples"; return Result::Declined; }
            if (siz.get_downsampling(c).x != 1 || siz.get_downsampling(c).y != 1) { why = "a subsampled component"; return Result::Declined; }
            prec = std::max(prec, siz.get_bit_depth(c));
        }
        if (prec > 16) { why = "more than 16 bits a sample"; return Result::Declined; }
        code.set_planar(false);
        code.create();
        if (!od::describe(code, L, why)) return Result::Declined;
    } catch (const std::exception& e) {
        why = std::string("OpenJPH: ") + e.what();
        return Result::Declined;  // (the file's: OpenJPH alone says so again)
    } catch (...) {
        why = "OpenJPH: reading failed";
        return Result::Declined;
    }
    const double tParsed = NowMs();
    Job j(L);
    j.W = W; j.H = H; j.X0 = X0; j.Y0 = Y0; j.nc = nc;
    j.bps = prec > 8 ? 2 : 1;
    j.bpp = (nc == 3 ? 4 : 1) * j.bps;
    j.bitDepth = std::min<uint32_t>(prec, 16);
    if (std::string no = Unsupported(L, nc, X0, j.bpp); !no.empty()) {
        why = no;
        return Result::Declined;
    }
    // the image's rows: Deneb's layout (words: a row's bytes rounded up, copied out after when they are not whole)
    const size_t rowBytes = size_t(W) * j.bpp;
    j.outPitch = UINT(Align(rowBytes, 4));
    const bool copyOut = j.outPitch != rowBytes;
    if (UINT64(j.outPitch) * H > kMaxBytes) { why = "larger than the GPU's view of a buffer"; return Result::Declined; }

    // bands' places
    j.bandLevel.assign(L.bands.size(), 0);
    for (const auto& c : L.comps)
        for (uint32_t r = 0; r <= c.decomps; ++r)
            for (uint32_t b : c.levels[r].band)
                if (b != ~0u) j.bandLevel[b] = int(r);
    j.s16 = true;
    for (const auto& c : L.comps) if (c.decomps < 2) j.s16 = false;  // (a last level whose LL is the LL band reads 32 bits)
    for (const auto& b : L.bands) if (!b.reversible || b.K_max > 15) j.s16 = false;
    const UINT64 es = j.s16 ? 2 : 4;
    j.bandPitch.assign(L.bands.size(), 0);
    j.bandOff.assign(L.bands.size(), 0);
    j.tc.resize(L.comps.size());
    j.tiles.resize(L.tiles.size());
    std::vector<UINT64> lowBytes(L.comps.size(), 0), stripeBytes(L.comps.size(), 0), llBytes[2];
    llBytes[0].assign(L.comps.size(), 0);
    llBytes[1].assign(L.comps.size(), 0);
    for (size_t b = 0; b < L.bands.size(); ++b) {
        const auto& bd = L.bands[b];
        j.bandPitch[b] = j.s16 ? (bd.w + 1) & ~1u : bd.w;
        if (j.IsTop(uint32_t(b))) continue;
        j.bandOff[b] = lowBytes[bd.comp];
        lowBytes[bd.comp] += Align(UINT64(j.bandPitch[b]) * bd.h * es, 256);
    }
    UINT64 total = UINT64(j.outPitch) * H;
    for (size_t t = 0; t < L.tiles.size(); ++t) {
        TileRun& tr = j.tiles[t];
        tr.R = Stripes(L, t);
        const size_t ns = tr.R.size() - 1;
        uint32_t most = 0;
        for (size_t s = 0; s < ns; ++s) most = std::max(most, tr.R[s + 1] - tr.R[s]);
        tr.stripeIn.assign(ns, 0);
        tr.stripeSent.assign(ns, 0);
        j.stripes += int(ns);
        const auto& tl = L.tiles[t];
        for (uint32_t k = 0; k < tl.num_comps; ++k) {
            const size_t ci = tl.first_comp + k;
            const auto& c = L.comps[ci];
            TileComp& m = j.tc[ci];
            UINT64 at = 0;
            for (int q = 0; q < 3; ++q) {
                const uint32_t b = c.levels[c.decomps].band[q + 1];
                m.topOff[q] = at;
                if (b != ~0u) at += Align(UINT64(j.bandPitch[b]) * most * es, 256);
            }
            stripeBytes[ci] = at;
            for (uint32_t r = 1; r < c.decomps; ++r)
                llBytes[r & 1][ci] = std::max(llBytes[r & 1][ci], UINT64((c.levels[r].w + 3) & ~3u) * c.levels[r].h * 4);
            if (lowBytes[ci] > kView || stripeBytes[ci] > kView || llBytes[0][ci] > kView || llBytes[1][ci] > kView) {
                why = "a tile larger than the GPU's view of a buffer";
                return Result::Declined;
            }
            total += lowBytes[ci] + stripeBytes[ci] * ns + llBytes[0][ci] + llBytes[1][ci];
        }
    }

    // the GPU: free within waitMs, room in its memory budget
    std::unique_lock gpu(g_gpuM, std::defer_lock);
    const bool locked = waitMs < 0 ? (gpu.lock(), true) : waitMs == 0 ? gpu.try_lock()
                                                                      : gpu.try_lock_for(std::chrono::milliseconds(waitMs));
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

    // buffers: the pixels', and each tile-component's, those the CPU writes mapped
    auto fail = [&](const std::string& what) {  // (nothing left mapped or bound by then)
        why = what;
        ++g_failed;
        Log("HTJ2K iGPU: failed (%s)", what.c_str());
        if (++g_failedInRow >= 3) {
            Log("HTJ2K iGPU: three decodes in a row failed, left alone from now on");
            Settle(State::Unavailable, "three decodes in a row failed (" + what + ")");
        }
        return Result::Failed;
    };
    if (!Take(Kind::Out, UINT64(j.outPitch) * H, j.out)) return fail("the pixels' buffer not made");
    std::string no;
    {
        std::lock_guard lk(j.ctxM);
        for (size_t t = 0; t < L.tiles.size() && no.empty(); ++t) {
            const auto& tl = L.tiles[t];
            const size_t ns = j.tiles[t].R.size() - 1;
            for (uint32_t k = 0; k < tl.num_comps && no.empty(); ++k) {
                const size_t ci = tl.first_comp + k;
                TileComp& m = j.tc[ci];
                auto make = [&](InBuf& b, UINT64 bytes) {
                    D3D11_MAPPED_SUBRESOURCE ms{};
                    bytes = std::max<UINT64>(bytes, 256);  // (a tile one sample wide and high has no high bands)
                    if (!Take(Kind::In, bytes, b.p) || FAILED(j.ctx->Map(b.p.buf.Get(), 0, D3D11_MAP_WRITE, 0, &ms)) || !ms.pData)
                        return false;
                    b.ptr = static_cast<uint8_t*>(ms.pData);
                    return true;
                };
                if (!make(m.low, lowBytes[ci])) { no = "a band buffer not made"; break; }
                m.stripes.resize(ns);
                for (auto& sb : m.stripes)
                    if (no.empty() && !make(sb, stripeBytes[ci])) no = "a stripe buffer not made";
                for (int p = 0; p < 2 && no.empty(); ++p)
                    if (llBytes[p][ci] && !Take(Kind::Ll, llBytes[p][ci], m.ll[p]))
                        no = "an LL buffer not made";
            }
        }
        if (no.empty() && igpu::TestMode() == "fail") no = "DENEB_IGPU_TEST=fail";
        if (!no.empty()) j.Release();
    }
    if (!no.empty()) return fail(no);

    // the blocks in order: each tile's levels below the last, then its last level a stripe at a time
    std::vector<uint32_t> counts;
    for (size_t t = 0; t < L.tiles.size(); ++t) {
        TileRun& tr = j.tiles[t];
        const auto& tl = L.tiles[t];
        const size_t ns = tr.R.size() - 1;
        tr.group0 = uint32_t(counts.size());
        counts.resize(counts.size() + 1 + ns, 0);
        std::vector<std::vector<uint32_t>> byGroup(1 + ns);
        for (uint32_t k = 0; k < tl.num_comps; ++k) {
            const size_t ci = tl.first_comp + k;
            for (size_t b = 0; b < L.bands.size(); ++b) {
                const auto& bd = L.bands[b];
                if (bd.comp != ci) continue;
                const bool top = j.IsTop(uint32_t(b));
                for (uint32_t i = bd.first_block; i < bd.first_block + bd.num_blocks; ++i) {
                    size_t g = 0;
                    if (top) g = 1 + size_t(std::upper_bound(tr.R.begin(), tr.R.end() - 1, L.blocks[i].y) - tr.R.begin()) - 1;
                    byGroup[g].push_back(i);
                }
            }
        }
        for (size_t g = 0; g <= ns; ++g) {
            counts[tr.group0 + g] = uint32_t(byGroup[g].size());
            for (uint32_t i : byGroup[g]) j.order.push_back({i, tr.group0 + uint32_t(g)});
        }
    }
    j.groups = uint32_t(counts.size());
    j.left = std::make_unique<std::atomic<uint32_t>[]>(j.groups);
    for (uint32_t g = 0; g < j.groups; ++g) j.left[g] = counts[g];
    const double tReady = NowMs();
    {
        std::lock_guard lk(j.ctxM);
        j.Pump();  // (groups with no blocks)
    }

    // the blocks, on the CPU's threads, kChunk at a time (fewer turns at the shared counters)
    std::atomic<int> bad{0};
    std::atomic<bool> stop{false};
    const size_t chunks = (j.order.size() + kChunk - 1) / kChunk;
    ParallelFor(chunks, [&](size_t c) {
        if (stop.load(std::memory_order_relaxed)) return;
        if (cancel && (c & 15) == 0 && cancel->load()) {
            stop = true;
            return;
        }
        for (size_t n = c * kChunk, e = std::min(j.order.size(), n + kChunk); n < e; ++n)
            if (!j.DecodeBlock(j.order[n])) {
                ++bad;
                stop = true;
                return;
            }
    });
    const double tBlocks = NowMs();
    if (stop.load()) {
        {
            std::lock_guard lk(j.ctxM);
            j.Release();
        }
        if (bad.load()) {
            why = "a code block failed to decode";  // (the file's: OpenJPH alone says so again)
            return Result::Declined;
        }
        why = "cancelled";
        return Result::Cancelled;
    }
    {
        std::lock_guard lk(j.ctxM);
        j.decoding = false;
        j.Pump();
        for (const auto& tr : j.tiles)
            for (char sent : tr.stripeSent)
                if (!sent) no = "a stripe was not sent";
        j.Release();
    }
    if (!no.empty()) return fail(no);
    D3D11_MAPPED_SUBRESOURCE ms{};
    HRESULT hr;
    {
        std::lock_guard lk(j.ctxM);
        hr = j.ctx->Map(j.out.buf.Get(), 0, D3D11_MAP_READ_WRITE, 0, &ms);
    }
    if (FAILED(hr) || !ms.pData) return fail(Format("the pixels' buffer not mapped (0x%08lX)", static_cast<unsigned long>(hr)));
    const double tGpu = NowMs();
    const PixelType type = j.bps == 1 ? PixelType::U8 : PixelType::U16;
    if (!copyOut) {
        out.Shape(W, H, nc, type, j.bitDepth);
        const int64_t bytes = int64_t(rowBytes) * H;
        std::shared_ptr<void> keep(new Mapped{g_d.context, std::move(j.out), bytes});
        g_heldBytes += bytes;
        out.pixels.Adopt(static_cast<uint8_t*>(ms.pData), size_t(bytes), std::move(keep));
    } else {  // rows of a width whose bytes are no whole words: the GPU's rows padded, copied out
        out.Allocate(W, H, nc, type, j.bitDepth);
        const uint8_t* src = static_cast<const uint8_t*>(ms.pData);
        ParallelRange(H, 64, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1; ++y) std::memcpy(out.Row(uint32_t(y)), src + y * j.outPitch, rowBytes);
        });
        std::lock_guard lk(j.ctxM);
        j.ctx->Unmap(j.out.buf.Get(), 0);
    }
    out.decoder = kDecoderName;
    try {
        code.close();
    } catch (...) {
    }
    g_failedInRow = 0;
    ++g_decoded;
    const double tEnd = NowMs();
    Log("HTJ2K iGPU: %ux%u x%u %u-bit, %zu tiles, %s bands; parse %.1f ms, set up %.1f, blocks %.1f, the GPU after them "
        "%.1f, %s %.1f (%d of %d stripes sent during the blocks); images hold %.0f MB, %.0f MB kept for the next",
        W, H, nc, j.bitDepth, L.tiles.size(), j.s16 ? "16-bit" : "32-bit", tParsed - t0, tReady - tParsed, tBlocks - tReady,
        tGpu - tBlocks, copyOut ? "copied out" : "adopted", tEnd - tGpu, j.sentDuring.load(), j.stripes,
        g_heldBytes.load() / 1048576.0, PoolBytes() / 1048576.0);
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
        struct Code {
            const BYTE* p;
            size_t n;
            ComPtr<ID3D11ComputeShader>* cs;
        } codes[] = {
            {g_CSJ2kLevel44, sizeof g_CSJ2kLevel44, &g_level[0]}, {g_CSJ2kLevel22, sizeof g_CSJ2kLevel22, &g_level[1]},
            {g_CSJ2kLevel24, sizeof g_CSJ2kLevel24, &g_level[2]}, {g_CSJ2kTop144, sizeof g_CSJ2kTop144, &g_top[0][0]},
            {g_CSJ2kTop124, sizeof g_CSJ2kTop124, &g_top[0][1]},  {g_CSJ2kTop344, sizeof g_CSJ2kTop344, &g_top[1][0]},
            {g_CSJ2kTop324, sizeof g_CSJ2kTop324, &g_top[1][1]},
        };
        HRESULT hr = S_OK;
        for (auto& c : codes)
            if (FAILED(hr = d.device->CreateComputeShader(c.p, c.n, nullptr, c.cs->ReleaseAndGetAddressOf()))) break;
        D3D11_BUFFER_DESC cd{};
        cd.Usage = D3D11_USAGE_DYNAMIC;
        cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (SUCCEEDED(hr)) {
            cd.ByteWidth = sizeof(LevelCB);
            hr = d.device->CreateBuffer(&cd, nullptr, &g_cbLevel);
        }
        if (SUCCEEDED(hr)) {
            cd.ByteWidth = sizeof(TopCB);
            hr = d.device->CreateBuffer(&cd, nullptr, &g_cbTop);
        }
        if (FAILED(hr)) {
            err = Format("a shader or constant buffer not made (0x%08lX)", static_cast<unsigned long>(hr));
            ok = false;
        }
    }
    if (!ok) {
        Log("HTJ2K iGPU: unavailable (%s)", err.c_str());
        Settle(State::Unavailable, err);
        return;
    }
    g_d = d;
    DXGI_QUERY_VIDEO_MEMORY_INFO mem{};
    if (SUCCEEDED(g_d.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem)) && mem.Budget)
        g_poolMost = std::clamp<UINT64>(mem.Budget / 8, UINT64(256) << 20, UINT64(1536) << 20);
    const double ms = NowMs() - t0;
    Log("HTJ2K iGPU: %s, ready in %.1f ms (memory budget %.1f GB: up to %.0f MB of buffers kept)", g_d.name.c_str(), ms,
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

} // namespace deneb::j2kgpu
