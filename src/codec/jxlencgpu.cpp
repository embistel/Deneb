#include "codec/jxlencgpu.h"

#include "util.h"

#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <jxl/deneb_hooks.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "jxl_dct16x16_cs.h"
#include "jxl_dct16x32_cs.h"
#include "jxl_dct16x8_cs.h"
#include "jxl_dct32x16_cs.h"
#include "jxl_dct32x32_cs.h"
#include "jxl_dct32x64_cs.h"
#include "jxl_dct64x32_cs.h"
#include "jxl_dct64x64_cs.h"
#include "jxl_dct8x16_cs.h"
#include "jxl_dct8x8_cs.h"
#include "jxl_small_cs.h"

namespace deneb::jxlencgpu {
namespace {

using Microsoft::WRL::ComPtr;

constexpr UINT kMaxSide = 2048;         // of a part of the image (libjxl's DC group)
constexpr size_t kSlots = 3;            // parts on their way at once, of files encoded side by side
constexpr DWORD kStuckMs = 5000;        // a part waited for longer: the card is left alone
constexpr UINT64 kOwnMemory = UINT64(1) << 30;  // a graphics card's own, at least

// The passes: libjxl's transforms (AcStrategyType) with their sizes in samples; the three small ones in one.
struct Pass {
    int transform[3];
    UINT w, h, rep;  // rep: places a group
    const BYTE* code;
    size_t size;
};
const Pass kPasses[] = {
    {{0, -1, -1}, 8, 8, 8, g_CSJxlDct8x8, sizeof g_CSJxlDct8x8},
    {{1, 2, 3}, 8, 8, 1, g_CSJxlSmall, sizeof g_CSJxlSmall},
    {{6, -1, -1}, 8, 16, 4, g_CSJxlDct8x16, sizeof g_CSJxlDct8x16},
    {{7, -1, -1}, 16, 8, 4, g_CSJxlDct16x8, sizeof g_CSJxlDct16x8},
    {{4, -1, -1}, 16, 16, 4, g_CSJxlDct16x16, sizeof g_CSJxlDct16x16},
    {{10, -1, -1}, 16, 32, 2, g_CSJxlDct16x32, sizeof g_CSJxlDct16x32},
    {{11, -1, -1}, 32, 16, 2, g_CSJxlDct32x16, sizeof g_CSJxlDct32x16},
    {{5, -1, -1}, 32, 32, 1, g_CSJxlDct32x32, sizeof g_CSJxlDct32x32},
    {{19, -1, -1}, 32, 64, 1, g_CSJxlDct32x64, sizeof g_CSJxlDct32x64},
    {{20, -1, -1}, 64, 32, 1, g_CSJxlDct64x32, sizeof g_CSJxlDct64x32},
    {{18, -1, -1}, 64, 64, 1, g_CSJxlDct64x64, sizeof g_CSJxlDct64x64},
};
constexpr size_t kPassCount = std::size(kPasses);

struct PassCB {  // CB in jxl_acs_cs.hlsl
    UINT width, planeSize, placesX, placesY;
    float fromY[3], costDelta;
    float zerosMul;
    UINT pad[3];
    UINT matrixAt[4], normAt[4], outAt[4];
};
static_assert(sizeof(PassCB) == 96);

// The most floats a part takes: its planes and mask, the quants of the places and the matrices; and those it gives.
constexpr size_t kBlocks = size_t(kMaxSide / 8) * (kMaxSide / 8);
constexpr size_t MostIn()
{
    size_t n = size_t(kMaxSide) * kMaxSide * 4;
    for (const Pass& p : kPasses) {
        const size_t samples = size_t(p.w) * p.h, count = p.transform[1] < 0 ? 1 : 3;
        n += kBlocks * 64 / samples + samples * 6 * count + 16;
    }
    return n;
}
constexpr size_t MostOut()
{
    size_t n = 0;
    for (const Pass& p : kPasses) n += (p.transform[1] < 0 ? 1 : 3) * (kBlocks * 64 / (size_t(p.w) * p.h) * 2 + 4);
    return n;
}

struct Slot {
    ComPtr<ID3D11Buffer> upload, source, costs, readback, constants[kPassCount];
    ComPtr<ID3D11ShaderResourceView> sourceView;
    ComPtr<ID3D11UnorderedAccessView> costsView;
    HANDLE done = nullptr;
    ~Slot() { if (done) CloseHandle(done); }
};

struct Card {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11Device5> device5;
    ComPtr<ID3D11DeviceContext> context;  // under m
    ComPtr<ID3D11DeviceContext4> context4;
    ComPtr<ID3D11Fence> fence;
    ComPtr<ID3D11ComputeShader> shaders[kPassCount];
    std::string name;
    std::mutex m;
    UINT64 last = 0;  // the fence's value signalled last
};

enum class CardState { None, Starting, Ready, Failed };
std::atomic<CardState> g_state{CardState::None};
std::mutex g_slotsMutex;  // these
std::condition_variable g_slotFree;
std::vector<std::unique_ptr<Slot>> g_free;
size_t g_slots = 0;
std::shared_ptr<Card> g_card;

std::string HrText(const char* what, HRESULT hr)
{
    char buf[96];
    std::snprintf(buf, sizeof buf, "%s failed (0x%08lX)", what, static_cast<unsigned long>(hr));
    return buf;
}

void Fail(const std::string& why)
{
    if (g_state.exchange(CardState::Failed) != CardState::Failed) Log("JPEG XL on the graphics card: %s: the CPU does it", why.c_str());
    g_slotFree.notify_all();
}

// The fastest GPU, when it is a graphics card: with memory of its own. (An integrated one shares the CPU's memory and
// power; not tried.)
bool MakeCard(Card& c, std::string& err)
{
    HMODULE dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE d3d = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using CreateFactory = HRESULT(WINAPI*)(REFIID, void**);
    auto createFactory = dxgi ? reinterpret_cast<CreateFactory>(GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
    auto createDevice = d3d ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(d3d, "D3D11CreateDevice")) : nullptr;
    if (!createFactory || !createDevice) { err = "no Direct3D 11"; return false; }
    ComPtr<IDXGIFactory6> factory;
    HRESULT hr = createFactory(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) { err = HrText("CreateDXGIFactory1 (IDXGIFactory6)", hr); return false; }
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0;; ++i) {
        adapter.Reset();
        if (FAILED(factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)))) {
            err = "no graphics card with memory of its own";
            return false;
        }
        DXGI_ADAPTER_DESC1 d{};
        if (FAILED(adapter->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || d.DedicatedVideoMemory < kOwnMemory) continue;
        c.name = WideToUtf8(d.Description);
        break;
    }
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    hr = createDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels,
                      UINT(std::size(levels)), D3D11_SDK_VERSION, &c.device, nullptr, &c.context);
    if (FAILED(hr)) { err = HrText("D3D11CreateDevice", hr); return false; }
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 o2{};
    if (SUCCEEDED(c.device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &o2, sizeof o2)) && o2.UnifiedMemoryArchitecture) {
        err = "no graphics card with memory of its own";
        return false;
    }
    if (FAILED(c.device.As(&c.device5)) || FAILED(c.context.As(&c.context4)) ||
        FAILED(hr = c.device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&c.fence)))) {
        err = "no fences";
        return false;
    }
    for (size_t i = 0; i < kPassCount; ++i)
        if (FAILED(hr = c.device->CreateComputeShader(kPasses[i].code, kPasses[i].size, nullptr, &c.shaders[i]))) {
            err = HrText("CreateComputeShader", hr);
            return false;
        }
    return true;
}

std::unique_ptr<Slot> MakeSlot(Card& c, std::string& err)
{
    auto s = std::make_unique<Slot>();
    s->done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HRESULT hr = s->done ? S_OK : E_FAIL;
    auto make = [&](size_t floats, D3D11_USAGE usage, UINT bind, UINT cpu, ComPtr<ID3D11Buffer>& b) {
        if (FAILED(hr)) return;
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = UINT(floats * sizeof(float));
        d.Usage = usage;
        d.BindFlags = bind;
        d.CPUAccessFlags = cpu;
        d.MiscFlags = bind ? UINT(D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS) : 0;
        hr = c.device->CreateBuffer(&d, nullptr, &b);
    };
    make(MostIn(), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_WRITE, s->upload);
    make(MostIn(), D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, s->source);
    make(MostOut(), D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, s->costs);
    make(MostOut(), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, s->readback);
    if (SUCCEEDED(hr)) {
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format = DXGI_FORMAT_R32_TYPELESS;
        v.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        v.BufferEx.NumElements = UINT(MostIn());
        v.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        hr = c.device->CreateShaderResourceView(s->source.Get(), &v, &s->sourceView);
    }
    if (SUCCEEDED(hr)) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC v{};
        v.Format = DXGI_FORMAT_R32_TYPELESS;
        v.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        v.Buffer.NumElements = UINT(MostOut());
        v.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        hr = c.device->CreateUnorderedAccessView(s->costs.Get(), &v, &s->costsView);
    }
    for (auto& b : s->constants) {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = sizeof(PassCB);
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (SUCCEEDED(hr)) hr = c.device->CreateBuffer(&d, nullptr, &b);
    }
    if (FAILED(hr)) { err = HrText("the buffers", hr); return nullptr; }
    return s;
}

std::unique_ptr<Slot> TakeSlot(Card& c)
{
    std::unique_lock lk(g_slotsMutex);
    g_slotFree.wait(lk, [] { return !g_free.empty() || g_slots < kSlots || g_state != CardState::Ready; });
    if (g_state != CardState::Ready) return nullptr;
    if (!g_free.empty()) {
        auto s = std::move(g_free.back());
        g_free.pop_back();
        return s;
    }
    ++g_slots;
    lk.unlock();
    std::string err;
    auto s = MakeSlot(c, err);
    if (!s) {
        { std::lock_guard again(g_slotsMutex); --g_slots; }
        Fail(err);
    }
    return s;
}

void GiveSlot(std::unique_ptr<Slot> s, const std::shared_ptr<Card>& of)
{
    {
        std::lock_guard lk(g_slotsMutex);
        if (of == g_card) g_free.push_back(std::move(s));
        else --g_slots;  // (Stop has let go of its card)
    }
    g_slotFree.notify_one();
}

// libjxl's quant of a place of w x h blocks (EstimateEntropy): the value, the larger of two, or the 16th norm.
void Norms(const float* quant, size_t stride, UINT bw, UINT bh, UINT placesX, UINT placesY, float* out)
{
    const UINT n = bw * bh;
    for (UINT y = 0; y < placesY; ++y) {
        const float* row = quant + size_t(y) * bh * stride;
        float* o = out + size_t(y) * placesX;
        if (n == 1) {
            std::memcpy(o, row, placesX * sizeof(float));
        } else if (n == 2) {
            for (UINT x = 0; x < placesX; ++x) o[x] = std::max(row[x * bw], bw == 2 ? row[x * bw + 1] : row[x * bw + stride]);
        } else {
            for (UINT x = 0; x < placesX; ++x) {
                float sum = 0;
                for (UINT j = 0; j < bh; ++j) {
                    const float* q = row + j * stride + size_t(x) * bw;
                    for (UINT i = 0; i < bw; ++i) {
                        float v = q[i] * q[i];
                        v *= v;
                        v *= v;
                        sum += v * v;
                    }
                }
                o[x] = std::sqrt(std::sqrt(std::sqrt(std::sqrt(sum / float(n)))));
            }
        }
    }
}

} // namespace

struct Search::State {
    jxl::DenebAcsHooks hooks;
    jxl::DenebAcsHooks* before = nullptr;
    std::shared_ptr<Card> card;
    Buffer costs;

    bool Costs(const jxl::DenebAcsFrame& f, const float* at[27])
    {
        if (g_state != CardState::Ready || f.xsize > kMaxSide || f.ysize > kMaxSide || !f.xsize || !f.ysize) return false;
        const UINT w = UINT(f.xsize), h = UINT(f.ysize), plane = w * h;
        struct Return {
            const std::shared_ptr<Card>& card;
            std::unique_ptr<Slot> s;
            ~Return() { if (s) GiveSlot(std::move(s), card); }
        } turn{card, TakeSlot(*card)};
        Slot* const s = turn.s.get();
        if (!s) return false;
        ID3D11DeviceContext* const ctx = card->context.Get();
        D3D11_MAPPED_SUBRESOURCE map{};
        HRESULT hr;
        {
            std::lock_guard lk(card->m);
            hr = ctx->Map(s->upload.Get(), 0, D3D11_MAP_WRITE, 0, &map);
        }
        if (FAILED(hr)) { Fail(HrText("Map", hr)); return false; }
        float* const in = static_cast<float*>(map.pData);
        PassCB cb[kPassCount]{};
        size_t inAt = size_t(plane) * 4, outAt = 0;
        size_t first[27]{};
        for (size_t i = 0; i < kPassCount; ++i) {
            const Pass& p = kPasses[i];
            PassCB& c = cb[i];
            const size_t samples = size_t(p.w) * p.h;
            c.width = w;
            c.planeSize = plane;
            c.placesX = w / p.w;
            c.placesY = h / p.h;
            c.fromY[0] = f.y_to_x;
            c.fromY[2] = f.y_to_b;
            c.costDelta = f.cost_delta;
            c.zerosMul = f.zeros_mul;
            const size_t places = size_t(c.placesX) * c.placesY;
            Norms(f.quant, f.quant_stride, p.w / 8, p.h / 8, c.placesX, c.placesY, in + inAt);
            c.normAt[0] = UINT(inAt);
            inAt += (places + 3) & ~size_t(3);
            for (int k = 0; k < 3 && p.transform[k] >= 0; ++k) {
                const int t = p.transform[k];
                c.matrixAt[k] = UINT(inAt);
                for (int ch = 0; ch < 3; ++ch) {
                    for (const float* m : {f.inv_matrix[t][ch], f.matrix[t][ch]}) {
                        if (p.w <= p.h) {
                            std::memcpy(in + inAt, m, samples * sizeof(float));  // (libjxl's order has the longer side as a row)
                        } else {
                            for (UINT x = 0; x < p.w; ++x)
                                for (UINT y = 0; y < p.h; ++y) in[inAt + size_t(x) * p.h + y] = m[size_t(y) * p.w + x];
                        }
                        inAt += samples;
                    }
                }
                c.outAt[k] = UINT(outAt);
                first[t] = outAt;
                outAt += (places * 2 + 3) & ~size_t(3);
            }
        }
        ParallelFor(size_t(4) * ((h + 63) / 64), [&](size_t i) {
            const size_t part = i / 4, y0 = part * 64, y1 = std::min<size_t>(y0 + 64, h), c = i % 4;
            const float* from = c < 3 ? f.xyb[c] : f.mask;
            const size_t stride = c < 3 ? f.xyb_stride : f.mask_stride;
            for (size_t y = y0; y < y1; ++y) std::memcpy(in + c * plane + y * w, from + y * stride, w * sizeof(float));
        });
        if (costs.size() < outAt * sizeof(float)) costs.Resize(outAt * sizeof(float));
        {
            std::lock_guard lk(card->m);
            ctx->Unmap(s->upload.Get(), 0);
            const D3D11_BOX used{0, 0, 0, UINT(inAt * sizeof(float)), 1, 1};
            ctx->CopySubresourceRegion(s->source.Get(), 0, 0, 0, 0, s->upload.Get(), 0, &used);
            ctx->CSSetShaderResources(0, 1, s->sourceView.GetAddressOf());
            ctx->CSSetUnorderedAccessViews(0, 1, s->costsView.GetAddressOf(), nullptr);
            for (size_t i = 0; i < kPassCount; ++i) {
                if (!cb[i].placesX || !cb[i].placesY) continue;
                ctx->UpdateSubresource(s->constants[i].Get(), 0, nullptr, &cb[i], 0, 0);
                ctx->CSSetConstantBuffers(0, 1, s->constants[i].GetAddressOf());
                ctx->CSSetShader(card->shaders[i].Get(), nullptr, 0);
                ctx->Dispatch((cb[i].placesX + kPasses[i].rep - 1) / kPasses[i].rep, cb[i].placesY, 1);
            }
            const D3D11_BOX got{0, 0, 0, UINT(outAt * sizeof(float)), 1, 1};
            ctx->CopySubresourceRegion(s->readback.Get(), 0, 0, 0, 0, s->costs.Get(), 0, &got);
            ctx->ClearState();
            hr = card->fence->SetEventOnCompletion(++card->last, s->done);
            if (SUCCEEDED(hr)) hr = card->context4->Signal(card->fence.Get(), card->last);
            ctx->Flush();
        }
        if (FAILED(hr)) { Fail(HrText("the fence", hr)); return false; }
        if (WaitForSingleObject(s->done, kStuckMs) != WAIT_OBJECT_0) { Fail("no answer"); return false; }
        {
            std::lock_guard lk(card->m);
            hr = ctx->Map(s->readback.Get(), 0, D3D11_MAP_READ, 0, &map);
        }
        if (FAILED(hr)) { Fail(HrText("Map", hr)); return false; }
        std::memcpy(costs.data(), map.pData, outAt * sizeof(float));
        {
            std::lock_guard lk(card->m);
            ctx->Unmap(s->readback.Get(), 0);
            hr = card->device->GetDeviceRemovedReason();
        }
        if (FAILED(hr)) { Fail(HrText("the device", hr)); return false; }
        for (const Pass& p : kPasses)
            for (const int t : p.transform)
                if (t >= 0) at[t] = reinterpret_cast<const float*>(costs.data()) + first[t];
        return true;
    }
};

Search::Search()
{
    if (g_state != CardState::Ready) return;
    s_ = std::make_unique<State>();
    {
        std::lock_guard lk(g_slotsMutex);
        s_->card = g_card;
    }
    if (!s_->card) { s_.reset(); return; }
    s_->hooks.user = s_.get();
    s_->hooks.costs = [](void* user, const jxl::DenebAcsFrame& f, const float* at[27]) {
        try {
            return static_cast<State*>(user)->Costs(f, at);
        } catch (const std::exception& e) {
            Fail(e.what());
            return false;
        }
    };
    s_->before = jxl::g_deneb_acs_hooks;
    jxl::g_deneb_acs_hooks = &s_->hooks;
}

Search::~Search()
{
    if (s_) jxl::g_deneb_acs_hooks = s_->before;
}

void Start()
{
    CardState none = CardState::None;
    if (!g_state.compare_exchange_strong(none, CardState::Starting)) return;
    auto start = [] {
        const double t0 = MsSinceProcessStart();
        auto card = std::make_shared<Card>();
        std::string err;
        if (!MakeCard(*card, err)) { Fail(err); return; }
        const std::string name = card->name;
        {
            std::lock_guard lk(g_slotsMutex);
            g_card = std::move(card);
        }
        g_state = CardState::Ready;
        Log("JPEG XL on the graphics card: %s ready in %.0f ms", name.c_str(), MsSinceProcessStart() - t0);
    };
    try {
        std::thread(start).detach();
    } catch (const std::exception& e) {
        Fail(e.what());
    }
}

void Stop()
{
    std::vector<std::unique_ptr<Slot>> slots;
    std::shared_ptr<Card> card;
    std::lock_guard lk(g_slotsMutex);
    slots.swap(g_free);
    g_slots -= slots.size();
    card.swap(g_card);
    CardState ready = CardState::Ready;
    g_state.compare_exchange_strong(ready, CardState::None);
}

} // namespace deneb::jxlencgpu
