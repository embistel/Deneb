#include "upscaler.h"

#include "util.h"

#include "upscale_fast_cs.h"      // the layers of each network, compiled: g_CSUpscaleFastHead ...
#include "upscale_detailed_cs.h"

#include <DirectXPackedVector.h>

#include <algorithm>
#include <cstring>
#include <iterator>

namespace deneb {

using Microsoft::WRL::ComPtr;

namespace {

enum Shader : uint32_t { kHead, kHalf, kDepthwise, kGate, kAdd, kLocal, kToFull, kRepA, kRepB, kUp1, kUp2, kTail, kShaders };
#define SHADER(NAME) {g_CSUpscale##NAME, sizeof(g_CSUpscale##NAME)}
#define SHADERS(NET)                                                                                                         \
    {SHADER(NET##Head), SHADER(NET##Half), SHADER(NET##Dw), SHADER(NET##Gate), SHADER(NET##Add), SHADER(NET##Local),           \
     SHADER(NET##ToFull), SHADER(NET##RepA), SHADER(NET##RepB), SHADER(NET##Up1), SHADER(NET##Up2), SHADER(NET##Tail)}
const struct { const BYTE* code; size_t size; } kCode[kUpscaleModels][kShaders] = {SHADERS(Fast), SHADERS(Detailed)};
#undef SHADERS
#undef SHADER

// The features: full resolution, half, the enlarged ones of a band (2x, 4x), the result.
enum Texture : int { kNone = -1, kFull0, kFull1, kFull2, kStart, kA, kB, kLocalOut, kGated, kBand2, kBand4, kOut, kTextures };

constexpr DWORD kWaitMs = 4000;

struct StepConstants {
    int32_t size[2];
    int32_t row, slice, inOff, outOff, gray, pad;
};

}  // namespace

// One dispatch: rows [row, end) of a grid w x h, some float4s (slices) of a layer.
struct Upscaler::Step {
    Shader shader;
    int in, add, last, out;
    uint32_t block;       // its weights
    int32_t w, h, row, end;
    uint32_t slice;
    int32_t inOff, outOff;
    double macs;          // multiplications a row
};

Upscaler::Upscaler() : arrays_(kTextures) {}
Upscaler::~Upscaler() = default;

bool Upscaler::OwnDevice(ID3D11Device* renderer, ComPtr<ID3D11Device>& device, ComPtr<ID3D11DeviceContext>& context, std::string& err)
{
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    HRESULT hr = renderer ? renderer->QueryInterface(IID_PPV_ARGS(&dxgi)) : E_POINTER;
    if (SUCCEEDED(hr)) hr = dxgi->GetAdapter(&adapter);
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    if (SUCCEEDED(hr))
        hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels, UINT(std::size(levels)), D3D11_SDK_VERSION, &device, nullptr, &context);
    if (FAILED(hr)) { err = Format("no device (0x%08lX)", hr); return false; }
    if (SUCCEEDED(device.As(&dxgi))) dxgi->SetGPUThreadPriority(-7);
    return true;
}

bool Upscaler::Create(ID3D11Device* device, ID3D11DeviceContext* context, const File (&weights)[kUpscaleModels], std::string& err)
{
    device_ = device;
    context_ = context;
    if (device_->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) { err = "no compute shaders"; return false; }
    std::copy(std::begin(weights), std::end(weights), files_);

    // NVIDIA's driver library, there with its driver only: its functions are had by number (github.com/NVIDIA/nvapi).
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC ad{};
    if (SUCCEEDED(device_.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&ad)) && ad.VendorId == 0x10DE) {
        if (const HMODULE nvapi = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            const auto query = reinterpret_cast<void*(__cdecl*)(unsigned)>(GetProcAddress(nvapi, "nvapi_QueryInterface"));
            const auto init = query ? reinterpret_cast<int(__cdecl*)()>(query(0x0150E828)) : nullptr;  // NvAPI_Initialize
            if (init && init() == 0) setSleepMode_ = reinterpret_cast<int(__cdecl*)(IUnknown*, void*)>(query(0xAC1CA9E0));
        }
        if (GetEnvironmentVariableW(L"DENEB_UPSCALE_D3D", nullptr, 0) == 0) {
            std::string why;
            UpscaleWeights w;
            cuda_ = UpscaleCuda::Make(device, context, why);
            if (cuda_ && !(ReadWeights(files_[kUpscaleFast].data, files_[kUpscaleFast].bytes, w, why) && cuda_->Load(kUpscaleFast, w, why))) cuda_.reset();
            if (!cuda_) note_ = "no CUDA (" + why + ")";
        }
    }
    return cuda_ || Shaders(kUpscaleFast, err);
}

// What Run needs for a network.
bool Upscaler::Shaders(UpscaleModel model, std::string& err)
{
    Net& net = nets_[model];
    if (!net.shaders.empty()) return true;
    UpscaleWeights file;
    if (!ReadWeights(files_[model].data, files_[model].bytes, file, err)) return false;
    uint32_t expected = 0;
    for (const Step& s : Plan(kUpscaleNets[model], 2, 2)) expected = std::max(expected, s.block + 1);
    const uint32_t blocks = uint32_t(file.sizes.size());
    if (blocks != expected) { err = "other weights than expected"; return false; }
    std::vector<ComPtr<ID3D11ComputeShader>> shaders(kShaders);
    for (uint32_t i = 0; i < kShaders; ++i)
        if (const HRESULT hr = device_->CreateComputeShader(kCode[model][i].code, kCode[model][i].size, nullptr, &shaders[i]); FAILED(hr)) {
            err = Format("compute shader %u failed (0x%08lX)", i, hr);
            return false;
        }
    const uint16_t* at = file.half.data();
    std::vector<float> full;
    std::vector<ComPtr<ID3D11Buffer>> buffers(blocks);
    for (uint32_t i = 0; i < blocks; ++i) {
        const size_t n = size_t(file.sizes[i]) * 4;
        full.resize(n);
        DirectX::PackedVector::XMConvertHalfToFloatStream(full.data(), 4, at, 2, n);
        at += n;
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = UINT(n * 4);
        bd.Usage = D3D11_USAGE_IMMUTABLE;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        const D3D11_SUBRESOURCE_DATA init{full.data(), 0, 0};
        if (const HRESULT hr = device_->CreateBuffer(&bd, &init, &buffers[i]); FAILED(hr)) {
            err = Format("weights failed (0x%08lX)", hr);
            return false;
        }
    }
    if (step_) {  // the rest is there, from the other network
        net = {std::move(shaders), std::move(buffers)};
        return true;
    }
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(StepConstants);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(device_->CreateBuffer(&bd, nullptr, &step_)) || FAILED(device_->CreateSamplerState(&sd, &linear_))) {
        err = "constant buffer failed";
        step_.Reset();
        return false;
    }
    ComPtr<ID3D11Device5> device5;
    if (SUCCEEDED(device_.As(&device5)) && SUCCEEDED(context_.As(&context4_)) &&
        SUCCEEDED(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
        event_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!event_) fence_.Reset();
    }
    if (!fence_) {
        const D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
        if (FAILED(device_->CreateQuery(&qd, &query_))) { err = "no query"; step_.Reset(); return false; }
    }
    net = {std::move(shaders), std::move(buffers)};
    return true;
}

bool Upscaler::Make(Array& a, uint32_t w, uint32_t h, uint32_t slices, std::string& err)
{
    if (a.tex && a.w == w && a.h == h && a.slices == slices) return true;
    a = {};
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = slices;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    const CD3D11_SHADER_RESOURCE_VIEW_DESC sd(D3D11_SRV_DIMENSION_TEXTURE2DARRAY, td.Format, 0, 1, 0, slices);
    const CD3D11_UNORDERED_ACCESS_VIEW_DESC ud(D3D11_UAV_DIMENSION_TEXTURE2DARRAY, td.Format, 0, 0, slices);
    HRESULT hr = device_->CreateTexture2D(&td, nullptr, &a.tex);
    if (SUCCEEDED(hr)) hr = device_->CreateShaderResourceView(a.tex.Get(), &sd, &a.srv);
    if (SUCCEEDED(hr)) hr = device_->CreateUnorderedAccessView(a.tex.Get(), &ud, &a.uav);
    if (FAILED(hr)) {
        a = {};
        err = Format("textures failed (%ux%ux%u, 0x%08lX)", w, h, slices, hr);
        return false;
    }
    a.w = w;
    a.h = h;
    a.slices = slices;
    return true;
}

// A network, w x h even. The weight blocks are counted up in the order make_upscale_weights.py wrote them.
std::vector<Upscaler::Step> Upscaler::Plan(const UpscaleNet& net, uint32_t w, uint32_t h)
{
    std::vector<Step> plan;
    uint32_t block = 0;
    const uint32_t trunk = uint32_t(net.trunk) / 4, detail = uint32_t(net.detail) / 4, two = uint32_t(net.up2) / 4, four = uint32_t(net.up4) / 4;
    const int32_t W = int32_t(w), H = int32_t(h), hw = W / 2, hh = H / 2;
    // A layer of `inputs` float4s and `taps`, writing `outputs` float4s, `each` of them a dispatch.
    const auto layer = [&](Shader s, int in, int add, int last, int out, int32_t gw, int32_t gh, uint32_t inputs, uint32_t taps, uint32_t outputs,
                           uint32_t each, double times = 1) {
        for (uint32_t at = 0; at < outputs; at += each)
            plan.push_back({s, in, add, last, out, block++, gw, gh, 0, gh, at, 0, 0, double(gw) * inputs * taps * 16 * each * times});
    };
    // The detail branch is in kFull0 or kFull1, each pair of its layers takes it to the other.
    int f = kFull0;
    const auto rep = [&] {
        const int to = f == kFull0 ? kFull1 : kFull0;
        layer(kRepA, f, kNone, kNone, kFull2, W, H, detail, 9, detail, 4);
        layer(kRepB, kFull2, f, kNone, to, W, H, detail, 9, detail, 4);
        f = to;
    };
    layer(kHead, kNone, kNone, kNone, f, W, H, 1, 9, detail, 8);
    for (int b = 0; b < net.pre; ++b) rep();
    layer(kHalf, f, kNone, kNone, kStart, hw, hh, detail, 4, trunk, 8);
    int x = kStart;
    for (int b = 0; b < net.blocks; ++b) {
        layer(kDepthwise, x, kNone, kNone, kLocalOut, hw, hh, 1, 49, trunk, 4, 0.25);
        layer(kGate, kLocalOut, kNone, kNone, kGated, hw, hh, trunk, 1, trunk, 4, 2);
        layer(kAdd, kGated, x, kNone, kB, hw, hh, trunk, 1, trunk, 8);
        layer(kLocal, kB, kNone, kNone, kLocalOut, hw, hh, trunk, 9, trunk, 2);
        layer(kAdd, kLocalOut, kB, kNone, kA, hw, hh, trunk, 1, trunk, 8);
        x = kA;
    }
    const int full = f == kFull0 ? kFull1 : kFull0;
    layer(kToFull, kA, kStart, f, full, hw, hh, trunk, 1, uint32_t(net.detail), 4);
    f = full;
    for (int b = 0; b < net.post; ++b) rep();
    // The enlarging layers, band by band: each makes what the next one's 3x3 reads beyond the band too.
    const uint32_t up1 = block, up2 = up1 + two, tail = up2 + four;  // (4 pixels of `two` float4s, 4 float4s a dispatch)
    const int32_t band = std::min(net.bandRows, H);
    for (int32_t top = 0; top < H; top += band) {
        const int32_t end = std::min(H, top + band);
        for (uint32_t i = 0; i < two; ++i)
            plan.push_back({kUp1, f, kNone, kNone, kBand2, up1 + i, W, H, top - 1, end + 1, i * 4, 0, 2 * top - 2, double(W) * detail * 9 * 16 * 4});
        for (uint32_t i = 0; i < four; ++i)
            plan.push_back({kUp2, kBand2, kNone, kNone, kBand4, up2 + i, W * 2, H * 2, 2 * top - 1, 2 * end + 1, i * 4, 2 * top - 2, 4 * top - 2,
                            double(W) * 2 * two * 9 * 16 * 4});
        plan.push_back({kTail, kBand4, kNone, kNone, kOut, tail, W * 4, H * 4, 4 * top, 4 * end, 0, 4 * top - 2, 0, double(W) * 4 * four * 9 * 16});
    }
    return plan;
}

bool Upscaler::Wait(double& ms, std::string& err)
{
    const double t0 = NowMs();
    bool done = false;
    if (fence_) {
        if (fence_->GetCompletedValue() < fenceValue_ && SUCCEEDED(fence_->SetEventOnCompletion(fenceValue_, event_.get())))
            WaitForSingleObject(event_.get(), kWaitMs);
        done = fence_->GetCompletedValue() >= fenceValue_;
    } else {
        while (!(done = context_->GetData(query_.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK) && NowMs() - t0 < kWaitMs) Sleep(1);
    }
    ms = NowMs() - t0;
    if (const HRESULT hr = device_->GetDeviceRemovedReason(); FAILED(hr)) { err = Format("the device was lost (0x%08lX)", hr); return false; }
    if (!done) err = "the GPU did not finish";
    return done;
}

double Upscaler::EstimateMs(UpscaleModel model, uint32_t w, uint32_t h) const
{
    const double speed = Speed(model);
    if (speed <= 0) return 0;
    double macs = 0;
    for (const Step& s : Plan(kUpscaleNets[model], (w + 1) & ~1u, (h + 1) & ~1u)) macs += s.macs * (s.end - s.row);
    return macs / speed;
}

// The part cut into as few tiles of about one size as keep to the network's most pixels, their margins with them.
std::vector<Upscaler::Tile> Upscaler::Tiles(const UpscaleNet& net, uint32_t w, uint32_t h, const Rect& inner)
{
    const uint32_t m = net.margin;
    const auto outer = [&](const Rect& r) {
        const uint32_t x0 = r.x > m ? r.x - m : 0, y0 = r.y > m ? r.y - m : 0;
        return Rect{x0, y0, std::min(w, r.x + r.w + m) - x0, std::min(h, r.y + r.h + m) - y0};
    };
    uint32_t cols = 1, rows = 1;
    const auto fits = [&] {
        return uint64_t(std::min(w, (inner.w + cols - 1) / cols + 2 * m)) * std::min(h, (inner.h + rows - 1) / rows + 2 * m) <= net.mostPixels;
    };
    while (!fits() && cols + rows < 64) {
        if (inner.w / cols > inner.h / rows) ++cols;
        else ++rows;
    }
    std::vector<Tile> tiles;
    for (uint32_t r = 0; r < rows; ++r)
        for (uint32_t c = 0; c < cols; ++c) {
            const uint32_t x0 = inner.w * c / cols, x1 = inner.w * (c + 1) / cols, y0 = inner.h * r / rows, y1 = inner.h * (r + 1) / rows;
            if (x1 == x0 || y1 == y0) continue;
            const Rect t{inner.x + x0, inner.y + y0, x1 - x0, y1 - y0};
            tiles.push_back({t, outer(t)});
        }
    return tiles;
}

double Upscaler::EstimatePartMs(UpscaleModel model, uint32_t w, uint32_t h, const Rect& inner) const
{
    double ms = 0;
    for (const Tile& t : Tiles(kUpscaleNets[model], w, h, inner)) ms += EstimateMs(model, t.outer.w, t.outer.h);
    return ms;
}

bool Upscaler::RunPart(UpscaleModel model, ID3D11Texture2D* image, uint32_t w, uint32_t h, const Rect& inner, bool gray, const std::function<bool()>& stop,
                       ComPtr<ID3D11Texture2D>& out, ComPtr<ID3D11ShaderResourceView>& outSrv, std::string& err, Stats* stats)
{
    const std::lock_guard<std::mutex> lock(busy_);
    err.clear();
    out.Reset();
    outSrv.Reset();
    if (!image || !inner.w || !inner.h || inner.x + inner.w > w || inner.y + inner.h > h) { err = "nothing to do"; return false; }
    ComPtr<ID3D11Texture2D> whole;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = inner.w * 4;
    td.Height = inner.h * 4;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;  // (what is shared must have both)
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    ComPtr<IDXGIKeyedMutex> key;
    HRESULT hr = device_->CreateTexture2D(&td, nullptr, &whole);
    if (SUCCEEDED(hr)) hr = whole.As(&key);
    if (SUCCEEDED(hr)) hr = key->AcquireSync(0, 0);
    if (FAILED(hr)) { err = Format("the result's texture failed (%ux%u, 0x%08lX)", td.Width, td.Height, hr); return false; }
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = 0;
    D3D11_TEXTURE2D_DESC of{};
    image->GetDesc(&of);
    if (cuda_ && !cuda_->Has(model)) {
        UpscaleWeights weights;
        if (!ReadWeights(files_[model].data, files_[model].bytes, weights, err) || !cuda_->Load(model, weights, err)) return false;
    }
    Stats all;
    for (const Tile& t : Tiles(kUpscaleNets[model], w, h, inner)) {
        const D3D11_BOX from{t.outer.x, t.outer.y, 0, t.outer.x + t.outer.w, t.outer.y + t.outer.h, 1};
        const uint32_t x = (t.inner.x - t.outer.x) * 4, y = (t.inner.y - t.outer.y) * 4;
        const D3D11_BOX box{x, y, 0, x + t.inner.w * 4, y + t.inner.h * 4, 1};
        const auto done = [&](ID3D11Texture2D* large, const auto& st) {
            context_->CopySubresourceRegion(whole.Get(), 0, (t.inner.x - inner.x) * 4, (t.inner.y - inner.y) * 4, 0, large, 0, &box);
            all.ms += st.ms;
            all.longest = std::max(all.longest, st.longest);
            all.pieces += st.pieces;
            all.videoBytes = std::max(all.videoBytes, st.videoBytes);
        };
        if (cuda_) {
            UpscaleCuda::Stats st;
            if (ID3D11Texture2D* const in = cuda_->Image(model, t.outer.w, t.outer.h, of.Format, err)) {
                context_->CopySubresourceRegion(in, 0, 0, 0, 0, image, 0, &from);
                if (cuda_->Run(gray, kPieceMs, Speed(model), stop, st, err)) {
                    Learn(model, st.macs, st.ms);
                    done(cuda_->Result(), st);
                    continue;
                }
                if (err.empty()) return false;
            }
            if (model != kUpscaleFast) return false;
            // Not again in this run of Deneb: this tile and the next ones with the shaders, about a quarter as fast.
            note_ = "CUDA failed (" + err + "): Direct3D from now on";
            cuda_.reset();
            speed_[kUpscaleFast] = Speed(kUpscaleFast) / 4;
            speed_[kUpscaleDetailed] = 0;
            err.clear();
        }
        ComPtr<ID3D11Texture2D> piece, large;
        ComPtr<ID3D11ShaderResourceView> pieceSrv, largeSrv;
        td.Width = t.outer.w;
        td.Height = t.outer.h;
        td.Format = of.Format;
        hr = device_->CreateTexture2D(&td, nullptr, &piece);
        if (SUCCEEDED(hr)) hr = device_->CreateShaderResourceView(piece.Get(), nullptr, &pieceSrv);
        if (FAILED(hr)) { err = Format("a tile's texture failed (0x%08lX)", hr); return false; }
        context_->CopySubresourceRegion(piece.Get(), 0, 0, 0, 0, image, 0, &from);
        Stats st;
        if (!Run(model, pieceSrv.Get(), t.outer.w, t.outer.h, gray, stop, large, largeSrv, err, &st)) return false;
        done(large.Get(), st);
    }
    if (FAILED(hr = device_->CreateShaderResourceView(whole.Get(), nullptr, &outSrv))) { err = Format("the result's view failed (0x%08lX)", hr); return false; }
    key->ReleaseSync(1);
    context_->Flush();
    out = std::move(whole);
    all.videoBytes += uint64_t(inner.w) * inner.h * 64;
    if (stats) *stats = all;
    return true;
}

// Each tile, its margins with it, in a texture of its own; its result back through one the CPU reads.
bool Upscaler::RunPixels(const UpscalePixels& ask, std::string& err, Stats& stats)
{
    err.clear();
    stats = {};
    const Rect& inner = ask.inner;
    if (ask.model >= kUpscaleModels || !ask.image || !ask.out || (ask.channels != 1 && ask.channels != 4) || !inner.w || !inner.h ||
        inner.x + inner.w > ask.w || inner.y + inner.h > ask.h) { err = "nothing to do"; return false; }
    const bool gray = ask.channels == 1;
    const std::function<bool()> stop = [&ask] { return ask.stop && ask.stop(ask.of); };
    ComPtr<ID3D11Texture2D> back;
    uint32_t backW = 0, backH = 0;
    for (const Tile& t : Tiles(kUpscaleNets[ask.model], ask.w, ask.h, inner)) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = t.outer.w;
        td.Height = t.outer.h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = gray ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init{ask.image + t.outer.y * ask.pitch + size_t(t.outer.x) * ask.channels, UINT(ask.pitch), 0};
        ComPtr<ID3D11Texture2D> image, large;
        ComPtr<ID3D11ShaderResourceView> srv;
        HRESULT hr = device_->CreateTexture2D(&td, &init, &image);
        if (FAILED(hr)) { err = Format("a tile's texture failed (0x%08lX)", hr); return false; }
        Stats st;
        if (!RunPart(ask.model, image.Get(), t.outer.w, t.outer.h, {t.inner.x - t.outer.x, t.inner.y - t.outer.y, t.inner.w, t.inner.h}, gray, stop,
                     large, srv, err, &st)) return false;
        const uint32_t w = t.inner.w * 4, h = t.inner.h * 4;
        if (w > backW || h > backH) {
            back.Reset();
            td.Width = backW = std::max(w, backW);
            td.Height = backH = std::max(h, backH);
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.Usage = D3D11_USAGE_STAGING;
            td.BindFlags = 0;
            td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(hr = device_->CreateTexture2D(&td, nullptr, &back))) { err = Format("a texture to read failed (0x%08lX)", hr); return false; }
        }
        ComPtr<IDXGIKeyedMutex> key;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(hr = large.As(&key)) && (hr = key->AcquireSync(1, kWaitMs)) == S_OK) {
            context_->CopySubresourceRegion(back.Get(), 0, 0, 0, 0, large.Get(), 0, nullptr);
            hr = context_->Map(back.Get(), 0, D3D11_MAP_READ, 0, &m);
            key->ReleaseSync(0);
        }
        if (hr != S_OK) { err = Format("the result did not arrive (0x%08lX)", hr); return false; }
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* const from = static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch;
            uint8_t* const to = ask.out + (size_t(t.inner.y - inner.y) * 4 + y) * ask.outPitch + size_t(t.inner.x - inner.x) * 4 * ask.channels;
            if (!gray) std::memcpy(to, from, size_t(w) * 4);
            else for (uint32_t x = 0; x < w; ++x) to[x] = uint8_t((from[x * 4] + from[x * 4 + 1] + from[x * 4 + 2] + 1) / 3);  // (all but the same)
        }
        context_->Unmap(back.Get(), 0);
        stats.ms += st.ms;
        stats.longest = std::max(stats.longest, st.longest);
        stats.pieces += st.pieces;
        stats.videoBytes = std::max(stats.videoBytes, st.videoBytes);
        if (ask.done) ask.done(ask.of, uint64_t(t.inner.w) * t.inner.h);
    }
    return true;
}

void Upscaler::FullClock(bool on)
{
    if (!setSleepMode_) return;
    struct {  // NV_SET_SLEEP_MODE_PARAMS, version 1
        uint32_t version;
        uint8_t lowLatency, boost;
        uint32_t minimumIntervalUs;
        uint8_t markers, queueTime, reserved[30];
    } mode{};
    static_assert(sizeof(mode) == 44);
    mode.version = uint32_t(sizeof(mode)) | 1u << 16;
    mode.lowLatency = mode.boost = on;
    setSleepMode_(device_.Get(), &mode);
}

void Upscaler::Trim()
{
    const std::lock_guard<std::mutex> lock(busy_);
    arrays_.assign(kTextures, {});
    if (cuda_) cuda_->Trim();
}

// Faster counts at once, slower little by little, and hardly from a short run: a GPU found at its idle clock, or busy,
// is not a slow one.
void Upscaler::Learn(UpscaleModel model, double macs, double ms)
{
    const double slower = ms > 300 ? 0.25 : 0.03;
    if (const double now = ms > 0 ? macs / ms : 0, was = Speed(model); now > 0) speed_[model] = now >= was ? now : (1 - slower) * was + slower * now;
}

bool Upscaler::Run(UpscaleModel model, ID3D11ShaderResourceView* image, uint32_t w, uint32_t h, bool gray, const std::function<bool()>& stop,
                   ComPtr<ID3D11Texture2D>& out, ComPtr<ID3D11ShaderResourceView>& outSrv, std::string& err, Stats* stats)
{
    err.clear();
    out.Reset();
    outSrv.Reset();
    if (!files_[model].data || !image || w == 0 || h == 0 || w > 4096 || h > 4096) { err = "nothing to do"; return false; }
    if (!Shaders(model, err)) return false;
    const UpscaleNet& net = kUpscaleNets[model];
    const uint32_t W = (w + 1) & ~1u, H = (h + 1) & ~1u, band = std::min(uint32_t(net.bandRows), H);
    for (const int i : {kFull0, kFull1, kFull2})
        if (!Make(arrays_[size_t(i)], W, H, uint32_t(net.detail) / 4, err)) return false;
    for (const int i : {kStart, kA, kB, kLocalOut, kGated})
        if (!Make(arrays_[size_t(i)], W / 2, H / 2, uint32_t(net.trunk) / 4, err)) return false;
    if (!Make(arrays_[kBand2], W * 2, 2 * band + 4, uint32_t(net.up2) / 4, err) ||
        !Make(arrays_[kBand4], W * 4, 4 * band + 4, uint32_t(net.up4) / 4, err)) return false;
    ComPtr<ID3D11UnorderedAccessView> outUav;
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w * 4;
        td.Height = h * 4;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        HRESULT hr = device_->CreateTexture2D(&td, nullptr, &out);
        if (SUCCEEDED(hr)) hr = device_->CreateShaderResourceView(out.Get(), nullptr, &outSrv);
        if (SUCCEEDED(hr)) hr = device_->CreateUnorderedAccessView(out.Get(), nullptr, &outUav);
        if (FAILED(hr)) {
            err = Format("the result's texture failed (%ux%u, 0x%08lX)", w * 4, h * 4, hr);
            out.Reset();
            return false;
        }
    }
    Stats st;
    st.videoBytes = uint64_t(w) * h * 64;
    for (const Array& a : arrays_) st.videoBytes += uint64_t(a.w) * a.h * a.slices * 8;

    const std::vector<Step> plan = Plan(net, W, H);
    double macsDone = 0;
    // The first piece small, unless the speed is known: a slow GPU has it done in some 10 ms.
    double speed = Speed(model), room = speed > 0 ? speed * kPieceMs : 5e8;
    size_t next = 0;
    int32_t row = plan[0].row;
    double t0 = NowMs();
    while (next < plan.size()) {
        const double asked = NowMs();
        if (stop && stop()) { out.Reset(); outSrv.Reset(); return false; }
        t0 += NowMs() - asked;
        double macs = 0;
        {
            context_->CSSetConstantBuffers(0, 1, step_.GetAddressOf());
            context_->CSSetSamplers(0, 1, linear_.GetAddressOf());
            bool ok = true;
            while (next < plan.size() && macs < room) {
                const Step& s = plan[next];
                // As many rows as there is room for, 8 at least (a thread group's).
                const int32_t rows = std::min(s.end - row, std::max(8, int32_t(std::min((room - macs) / s.macs, 1e6)) & ~7));
                D3D11_MAPPED_SUBRESOURCE m;
                if (!(ok = SUCCEEDED(context_->Map(step_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))) break;
                const StepConstants c{{s.w, s.h}, row, int32_t(s.slice), s.inOff, s.outOff, gray ? 1 : 0, 0};
                std::memcpy(m.pData, &c, sizeof(c));
                context_->Unmap(step_.Get(), 0);
                ID3D11UnorderedAccessView* none = nullptr;
                context_->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
                const auto srv = [&](int i) { return i == kNone ? nullptr : arrays_[size_t(i)].srv.Get(); };
                ID3D11ShaderResourceView* srvs[4] = {srv(s.in), srv(s.add), image, srv(s.last)};
                context_->CSSetShaderResources(0, 4, srvs);
                ID3D11UnorderedAccessView* uav = s.out == kOut ? outUav.Get() : arrays_[size_t(s.out)].uav.Get();
                context_->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
                context_->CSSetShader(nets_[model].shaders[s.shader].Get(), nullptr, 0);
                context_->CSSetConstantBuffers(1, 1, nets_[model].weights[s.block].GetAddressOf());
                context_->Dispatch(UINT(s.w + 7) / 8, UINT(rows + 7) / 8, 1);
                macs += s.macs * rows;
                row += rows;
                if (row >= s.end && ++next < plan.size()) row = plan[next].row;
            }
            ID3D11UnorderedAccessView* noUav = nullptr;
            ID3D11ShaderResourceView* noSrv[4] = {};
            context_->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
            context_->CSSetShaderResources(0, 4, noSrv);
            context_->CSSetShader(nullptr, nullptr, 0);
            if (!ok) { err = "constant buffer failed"; out.Reset(); outSrv.Reset(); return false; }
            if (fence_) context4_->Signal(fence_.Get(), ++fenceValue_);
            else context_->End(query_.Get());
            context_->Flush();
        }
        double ms = 0;
        if (!Wait(ms, err)) { out.Reset(); outSrv.Reset(); return false; }
        ++st.pieces;
        st.longest = std::max(st.longest, ms);
        macsDone += macs;
        // The next piece by this one's speed, at most 4 times as large (the first ones find a GPU at its idle clock).
        room = std::clamp(macs / std::max(ms, 0.05) * kPieceMs, room / 4, room * 4);
    }
    st.ms = NowMs() - t0;
    Learn(model, macsDone, st.ms);
    if (stats) *stats = st;
    return true;
}

} // namespace deneb
