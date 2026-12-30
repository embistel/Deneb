// The upscaling networks through CUDA: the weights as the kernels want them, the memory, and the order of the launches.
#include "cuda.h"

#ifdef DENEB_WITH_CUDA_UPSCALE
#include "cuda_args.h"
#include "util.h"

#include <cuda_runtime_api.h>
#include <cuda_d3d11_interop.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "upscale_cuda.h"  // g_upscaleCuda: kernels.cu, compiled

namespace deneb {

using Microsoft::WRL::ComPtr;

namespace {

enum Kernel : int { kHead, kHalf, kDepthwise, kGate, kMix, kLocal, kToFull, kRepA, kRepB, kUp1, kUp2, kTail, kKernels };
constexpr const char* kNames[kKernels] = {"Head", "Half", "Depthwise", "Gate", "Mix", "Local", "ToFull", "RepA", "RepB", "Up1", "Up2", "Tail"};  // (after the network's)

// The convolutions, in and out in float4s, their taps, and how many channels of the output a warp makes at once.
struct Shape { int in4, taps, out4, warpOuts; bool shuffled; };
constexpr Shape ShapeOf(const UpscaleNet& n, Kernel k)
{
    const int t = n.trunk / 4, d = n.detail / 4;
    switch (k) {
    case kHead: return {1, 9, d, 0, false};
    case kHalf: return {d, 4, t, 32, false};
    case kDepthwise: return {1, 49, t, 0, false};
    case kGate: return {t, 1, t, 16, false};
    case kMix: return {t, 1, t, 32, false};
    case kLocal: return {t, 9, t, 32, false};
    case kToFull: return {t, 1, n.detail, 32, true};
    case kRepA:
    case kRepB: return {d, 9, d, 32, false};
    case kUp1: return {d, 9, n.up2, 32, true};
    case kUp2: return {n.up2 / 4, 9, n.up4, 32, true};
    default: return {n.up4 / 4, 9, 1, 0, false};
    }
}

constexpr int kGrid = 128; // the textures' sizes: a view a pixel wider than the last one needs no new ones
constexpr uint64_t kMostKept = 1024 * 1024;  // pixels, of sizes put together

enum Map : int { kFull0, kFull1, kFull2, kStart, kA, kB, kLocalOut, kGated, kBand2, kBand4, kMaps };

int Up(int v, int to) { return (v + to - 1) / to * to; }

}  // namespace

struct UpscaleCuda::State {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    int gpu = 0;
    cudaLibrary_t library = nullptr;
    cudaStream_t stream = nullptr;
    cudaEvent_t event = nullptr;

    struct Layer { Kernel kernel; const void* weights; const float* bias; };
    struct Net {
        cudaKernel_t kernel[kKernels] = {};
        std::vector<Layer> layers;   // in the network's order
        void* weights = nullptr;     // of all of them; null: not loaded
    } nets[kUpscaleModels];

    UpscaleModel model = kUpscaleFast;      // the network the memory is laid out for now, and its image's size
    uint32_t w = 0, h = 0;
    uint32_t mostW = 0, mostH = 0;          // of the textures
    size_t mostBytes = 0;                   // of the memory
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D11Texture2D> image, result;
    cudaGraphicsResource_t shared[2] = {};  // of image, result
    void* memory = nullptr;                 // the features, and image and result as the kernels have them
    uint64_t videoBytes = 0;
    CudaMap map[kMaps];
    uint8_t *imageData = nullptr, *resultData = nullptr;

    uint32_t PixelBytes() const { return format == DXGI_FORMAT_R8_UNORM ? 1 : 4; }
    size_t Layout(UpscaleModel model, uint32_t w, uint32_t h, size_t& features);
    void Free();
};

UpscaleCuda::UpscaleCuda() : s_(std::make_unique<State>()) {}

UpscaleCuda::~UpscaleCuda()
{
    State& s = *s_;
    if (!s.stream && !s.library) return;
    cudaSetDevice(s.gpu);
    s.Free();
    for (const State::Net& n : s.nets)
        if (n.weights) cudaFree(n.weights);
    if (s.event) cudaEventDestroy(s.event);
    if (s.stream) cudaStreamDestroy(s.stream);
    if (s.library) cudaLibraryUnload(s.library);
}

std::unique_ptr<UpscaleCuda> UpscaleCuda::Make(ID3D11Device* device, ID3D11DeviceContext* context, std::string& err)
{
    std::unique_ptr<UpscaleCuda> u(new UpscaleCuda);
    State& s = *u->s_;
    s.device = device;
    s.context = context;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC ad{};
    if (FAILED(s.device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&ad))) { err = "no adapter"; return nullptr; }
    if (ad.VendorId != 0x10DE) { err = "not an NVIDIA GPU"; return nullptr; }
    cudaDeviceProp prop{};
    const char* at = "device";
    cudaError_t e = cudaD3D11GetDevice(&s.gpu, adapter.Get());
    if (e == cudaSuccess) e = cudaGetDeviceProperties(&prop, s.gpu);
    if (e == cudaSuccess && prop.major * 10 + prop.minor < 75) { err = Format("no matrix units (compute %d.%d)", prop.major, prop.minor); return nullptr; }
    if (e == cudaSuccess) e = cudaSetDevice(s.gpu);
    if (e == cudaSuccess) at = "kernels", e = cudaLibraryLoadData(&s.library, g_upscaleCuda, nullptr, nullptr, 0, nullptr, nullptr, 0);
    if (e == cudaSuccess) at = "stream", e = cudaStreamCreateWithFlags(&s.stream, cudaStreamNonBlocking);
    if (e == cudaSuccess) e = cudaEventCreateWithFlags(&s.event, cudaEventDisableTiming | cudaEventBlockingSync);
    if (e != cudaSuccess) { err = Format("%s: %s", at, cudaGetErrorString(e)); return nullptr; }
    return u;
}

bool UpscaleCuda::Has(UpscaleModel model) const { return s_->nets[model].weights != nullptr; }

// The file has them as the shaders read them (tools/make_upscale_weights.py): for each output float4, each input float4,
// each tap, each of its 4 channels, what it gives the 4 outputs; the bias last. The kernels: matrices of 16 input by 16
// output channels, those of 16 outputs together (kernels.cu, Convolve).
bool UpscaleCuda::Load(UpscaleModel model, const UpscaleWeights& file, std::string& err)
{
    const UpscaleNet& net = kUpscaleNets[model];
    State::Net& to = s_->nets[model];
    std::vector<Kernel> order{kHead};
    for (int b = 0; b < net.pre; ++b) order.insert(order.end(), {kRepA, kRepB});
    order.push_back(kHalf);
    for (int b = 0; b < net.blocks; ++b) order.insert(order.end(), {kDepthwise, kGate, kMix, kLocal, kMix});
    order.push_back(kToFull);
    for (int b = 0; b < net.post; ++b) order.insert(order.end(), {kRepA, kRepB});
    order.insert(order.end(), {kUp1, kUp2, kTail});
    const uint16_t *data = file.half.data(), *const end = data + file.half.size();

    std::vector<uint8_t> all;
    const auto room = [&](size_t n) {  // each at a multiple of 256 bytes
        const size_t at = (all.size() + 255) & ~size_t(255);
        all.resize(at + n);
        return at;
    };
    const auto toFloat = [](uint16_t v) {
        const uint32_t sign = uint32_t(v & 0x8000) << 16, exp = (v >> 10) & 31, man = v & 1023;
        uint32_t bits = sign;
        if (exp) bits |= (exp + 112) << 23 | man << 13;
        else if (man) {
            const float f = float(man) / 16777216.0f;  // 2^-24
            std::memcpy(&bits, &f, 4);
            bits |= sign;
        }
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    };
    std::vector<std::pair<size_t, size_t>> where;  // weights, bias
    for (const Kernel k : order) {
        const Shape p = ShapeOf(net, k);
        const size_t each = size_t(k == kDepthwise ? p.taps : p.in4 * p.taps * 4) + 1;  // float4s an output float4
        const int parts = k == kGate ? 2 : 1;
        const size_t n = size_t(p.out4) * parts * each * 4;
        if (size_t(end - data) < n) { err = "the weights are cut short"; return false; }
        const uint16_t* const v = data;
        data += n;
        if (!p.warpOuts) {  // a plain kernel: as they are, in floats
            const size_t at = room(n * 4);
            for (size_t i = 0; i < n; ++i) reinterpret_cast<float*>(all.data() + at)[i] = toFloat(v[i]);
            where.emplace_back(at, at);
            continue;
        }
        const int in = p.in4 * 4, out = p.out4 * 4, of = out / 4;
        const size_t one = size_t(out) * p.taps * in, w = room(one * parts * 2), b = room(size_t(out) * 16 * parts * 4);
        uint16_t* const wt = reinterpret_cast<uint16_t*>(all.data() + w);
        float* const bt = reinterpret_cast<float*>(all.data() + b);
        for (int part = 0; part < parts; ++part)
            for (int o = 0; o < out; ++o) {
                // (shuffled: the kernel has the channels of each of the 4 pixels together)
                const int o4 = p.shuffled ? o % of / 4 * 4 + o / of : o / 4, c = p.shuffled ? o % of % 4 : o % 4;
                const uint16_t* const from = v + (size_t(o4) * parts + part) * each * 4;
                for (int i = 0; i < in; ++i)
                    for (int t = 0; t < p.taps; ++t)
                        wt[one * part + (size_t(o / 16) * p.taps * (in / 16) + t * (in / 16) + i / 16) * 256 + (i % 16) * 16 + o % 16] =
                            from[(size_t(i / 4) * p.taps + t) * 16 + (i % 4) * 4 + c];
                for (int r = 0; r < 16; ++r) bt[(size_t(part) * out + o / 16 * 16) * 16 + r * 16 + o % 16] = toFloat(from[(each - 1) * 4 + c]);
            }
        where.emplace_back(w, b);
    }
    if (data != end) { err = "other weights than expected"; return false; }
    cudaError_t e = cudaSetDevice(s_->gpu);
    for (int i = 0; i < kKernels && e == cudaSuccess; ++i) e = cudaLibraryGetKernel(&to.kernel[i], s_->library, (std::string(net.name) + kNames[i]).c_str());
    void* weights = nullptr;
    if (e == cudaSuccess) e = cudaMalloc(&weights, all.size());
    if (e == cudaSuccess) e = cudaMemcpy(weights, all.data(), all.size(), cudaMemcpyHostToDevice);
    if (e != cudaSuccess) {
        if (weights) cudaFree(weights);
        err = Format("weights: %s", cudaGetErrorString(e));
        return false;
    }
    to.weights = weights;
    to.layers.clear();
    const uint8_t* const base = static_cast<const uint8_t*>(weights);
    for (size_t i = 0; i < order.size(); ++i) to.layers.push_back({order[i], base + where[i].first, reinterpret_cast<const float*>(base + where[i].second)});
    return true;
}

void UpscaleCuda::State::Free()
{
    for (cudaGraphicsResource_t& r : shared) {
        if (r) cudaGraphicsUnregisterResource(r);
        r = nullptr;
    }
    image.Reset();
    result.Reset();
    if (memory) cudaFree(memory);
    memory = nullptr;
    w = h = mostW = mostH = 0;
    mostBytes = 0;
}

void UpscaleCuda::Trim()
{
    if (!s_->mostW) return;
    cudaSetDevice(s_->gpu);
    s_->Free();
}

ID3D11Texture2D* UpscaleCuda::Result() const { return s_->result.Get(); }

// Where each of the maps, the image and the result are in the memory for an image of w x h. What it takes; features: of the maps.
size_t UpscaleCuda::State::Layout(UpscaleModel model, uint32_t w, uint32_t h, size_t& features)
{
    const UpscaleNet& net = kUpscaleNets[model];
    const int W = int(w + 1) & ~1, H = int(h + 1) & ~1, band = std::min(net.bandRows, H);
    struct { int channels, w, h; } size[kMaps];
    for (const int i : {kFull0, kFull1, kFull2}) size[i] = {net.detail, W, H};
    for (const int i : {kStart, kA, kB, kLocalOut, kGated}) size[i] = {net.trunk, W / 2, H / 2};
    size[kBand2] = {net.up2, W * 2, 2 * band + 4};
    size[kBand4] = {net.up4, W * 4, 4 * band + 4};
    size_t total = 0;
    const auto take = [&](size_t bytes) {
        uint8_t* const p = static_cast<uint8_t*>(memory) + total;
        total += (bytes + 511) & ~size_t(511);
        return p;
    };
    for (int i = 0; i < kMaps; ++i) {
        // (a warp reads whole matrices: up to a multiple of 16 pixels, 32 for the 2x2 with stride 2, and a tap beyond)
        map[i].stride = Up(size[i].w, 32) + 2 * kCudaBorder + 2;
        map[i].top = 0;
        map[i].data = take(size_t(map[i].stride) * size_t(size[i].h + 2 * kCudaBorder) * size[i].channels * 2);
    }
    features = total;
    imageData = take(size_t(w) * h * PixelBytes());
    resultData = take(size_t(w) * h * 64);
    return total;
}

ID3D11Texture2D* UpscaleCuda::Image(UpscaleModel model, uint32_t w, uint32_t h, DXGI_FORMAT format, std::string& err)
{
    State& s = *s_;
    err.clear();
    if (!Has(model)) { err = "no weights"; return nullptr; }
    if (format != DXGI_FORMAT_R8_UNORM && format != DXGI_FORMAT_R8G8B8A8_UNORM) { err = Format("pixels of format %d", int(format)); return nullptr; }
    if (!w || !h || w > 4096 || h > 4096) { err = "nothing to do"; return nullptr; }
    cudaError_t e = cudaSetDevice(s.gpu);
    size_t features = 0;
    if (e == cudaSuccess && (w > s.mostW || h > s.mostH || format != s.format)) {
        uint32_t mw = (w + kGrid - 1) / kGrid * kGrid, mh = (h + kGrid - 1) / kGrid * kGrid;  // (at most 4096)
        if (const uint32_t bw = std::max(mw, s.mostW), bh = std::max(mh, s.mostH); uint64_t(bw) * bh <= kMostKept) mw = bw, mh = bh;
        s.Free();
        s.format = format;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = mw;
        td.Height = mh;
        td.MipLevels = td.ArraySize = 1;
        td.Format = format;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr = s.device->CreateTexture2D(&td, nullptr, &s.image);
        td.Width = mw * 4;
        td.Height = mh * 4;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (SUCCEEDED(hr)) hr = s.device->CreateTexture2D(&td, nullptr, &s.result);
        if (FAILED(hr)) { err = Format("textures failed (0x%08lX)", hr); s.Free(); return nullptr; }
        e = cudaGraphicsD3D11RegisterResource(&s.shared[0], s.image.Get(), cudaGraphicsRegisterFlagsNone);
        if (e == cudaSuccess) e = cudaGraphicsD3D11RegisterResource(&s.shared[1], s.result.Get(), cudaGraphicsRegisterFlagsNone);
        s.mostW = mw;
        s.mostH = mh;
    }
    if (e == cudaSuccess && (w != s.w || h != s.h || model != s.model)) {
        s.w = 0;
        // One memory for both networks: what the largest so far took.
        if (const size_t bytes = s.Layout(model, uint32_t(Up(int(w), kGrid)), uint32_t(Up(int(h), kGrid)), features); bytes > s.mostBytes) {
            if (s.memory) cudaFree(s.memory);
            s.memory = nullptr;
            s.mostBytes = 0;
            if ((e = cudaMalloc(&s.memory, bytes)) == cudaSuccess) s.mostBytes = bytes;
        }
        s.Layout(model, w, h, features);
        if (e == cudaSuccess)
            e = cudaMemsetAsync(s.memory, 0, features, s.stream);  // (the borders are elsewhere now)
        s.model = model;
        s.w = w;
        s.h = h;
    }
    if (e != cudaSuccess) { err = Format("%ux%u: %s", w, h, cudaGetErrorString(e)); s.Free(); return nullptr; }
    s.videoBytes = s.mostBytes + size_t(s.mostW) * s.mostH * (64 + s.PixelBytes());
    return s.image.Get();
}

bool UpscaleCuda::Run(bool gray, double pieceMs, double speed, const std::function<bool()>& stop, Stats& stats, std::string& err)
{
    State& s = *s_;
    err.clear();
    stats = {};
    if (!s.w) { err = "no image"; return false; }
    const UpscaleNet& net = kUpscaleNets[s.model];
    const State::Net& on = s.nets[s.model];
    const int W = int(s.w + 1) & ~1, H = int(s.h + 1) & ~1, hw = W / 2, hh = H / 2, band = std::min(net.bandRows, H);

    struct Step { Kernel kernel; CudaStep a; double macs; };  // macs: a row
    std::vector<Step> plan;
    size_t next = 0;
    const auto layer = [&](Map in, Map out, const CudaMap* add, const CudaMap* add2, int w, int h, int row, int end) -> Step& {
        const State::Layer& l = on.layers[next++];
        const Shape p = ShapeOf(net, l.kernel);
        Step t{l.kernel, {}, double(w) * p.in4 * p.taps * p.out4 * (l.kernel == kDepthwise ? 4 : l.kernel == kGate ? 32 : 16)};
        t.a.in = s.map[in];
        t.a.out = s.map[out];
        if (add) t.a.add = *add;
        if (add2) t.a.add2 = *add2;
        t.a.weights = l.weights;
        t.a.bias = l.bias;
        t.a.width = w;
        t.a.height = h;
        t.a.row = row;
        t.a.end = end;
        t.a.image = s.imageData;
        t.a.result = s.resultData;
        t.a.pixelBytes = s.PixelBytes();
        t.a.imagePitch = s.w * t.a.pixelBytes;
        t.a.imageWidth = int(s.w);
        t.a.imageHeight = int(s.h);
        t.a.gray = gray || t.a.pixelBytes == 1;
        plan.push_back(t);
        return plan.back();
    };
    // The detail branch is in kFull0 or kFull1, each pair of its layers (RepA, RepB) takes it to the other.
    Map f = kFull0;
    const auto rep = [&] {
        const Map to = f == kFull0 ? kFull1 : kFull0;
        layer(f, kFull2, nullptr, nullptr, W, H, 0, H);
        layer(kFull2, to, &s.map[f], nullptr, W, H, 0, H);
        f = to;
    };
    layer(kFull0, f, nullptr, nullptr, W, H, 0, H);  // (Head: from the image)
    for (int b = 0; b < net.pre; ++b) rep();
    layer(f, kStart, nullptr, nullptr, hw, hh, 0, hh);
    Map x = kStart;
    for (int b = 0; b < net.blocks; ++b) {
        layer(x, kLocalOut, nullptr, nullptr, hw, hh, 0, hh);
        layer(kLocalOut, kGated, nullptr, nullptr, hw, hh, 0, hh);
        layer(kGated, kB, &s.map[x], nullptr, hw, hh, 0, hh);
        layer(kB, kLocalOut, nullptr, nullptr, hw, hh, 0, hh);
        layer(kLocalOut, kA, &s.map[kB], b == net.blocks - 1 ? &s.map[kStart] : nullptr, hw, hh, 0, hh);
        x = kA;
    }
    const Map full = f == kFull0 ? kFull1 : kFull0;
    layer(kA, full, &s.map[f], nullptr, hw, hh, 0, hh);
    f = full;
    for (int b = 0; b < net.post; ++b) rep();
    const size_t up = next;
    for (int top = 0; top < H; top += band) {  // as in upscaler.cpp, Plan
        const int end = std::min(H, top + band);
        next = up;
        layer(f, kBand2, nullptr, nullptr, W, H, top - 1, end + 1).a.out.top = 2 * top - 2;
        Step& two = layer(kBand2, kBand4, nullptr, nullptr, W * 2, H * 2, 2 * top - 1, 2 * end + 1);
        two.a.in.top = 2 * top - 2;
        two.a.out.top = 4 * top - 2;
        layer(kBand4, kFull0, nullptr, nullptr, W * 4, H * 4, 4 * top, 4 * end).a.in.top = 4 * top - 2;
    }
    for (const Step& t : plan) stats.macs += t.macs * (t.a.end - t.a.row);
    stats.videoBytes = s.videoBytes;

    cudaError_t e = cudaSetDevice(s.gpu);
    const auto failed = [&](const char* what) {
        if (e == cudaSuccess) return false;
        err = Format("%s: %s", what, cudaGetErrorString(e));
        return true;
    };
    double t0 = NowMs();
    // The image, out of its texture; then the texture is Direct3D's again while the kernels run.
    s.context->Flush();
    cudaArray_t array = nullptr;
    if (e == cudaSuccess) e = cudaGraphicsMapResources(1, &s.shared[0], s.stream);
    if (failed("image")) return false;
    e = cudaGraphicsSubResourceGetMappedArray(&array, s.shared[0], 0, 0);
    const size_t row = size_t(s.w) * s.PixelBytes();
    if (e == cudaSuccess) e = cudaMemcpy2DFromArrayAsync(s.imageData, row, array, 0, 0, row, s.h, cudaMemcpyDeviceToDevice, s.stream);
    if (const cudaError_t un = cudaGraphicsUnmapResources(1, &s.shared[0], s.stream); e == cudaSuccess) e = un;
    if (failed("image")) return false;

    double room = speed > 0 ? speed * pieceMs : 5e8;
    size_t at = 0;
    int from = plan[0].a.row;
    while (at < plan.size()) {
        const double asked = NowMs();
        if (stop && stop()) return false;
        const double began = NowMs();
        t0 += began - asked;
        double macs = 0;
        while (at < plan.size() && macs < room && e == cudaSuccess) {
            const Step& t = plan[at];
            const int rows = std::min(t.a.end - from, std::max(8, int(std::min((room - macs) / t.macs, 1e6))));
            CudaStep a = t.a;
            a.row = from;
            a.end = from + rows;
            const Shape p = ShapeOf(net, t.kernel);
            dim3 grid, block;
            if (p.warpOuts) {
                block = dim3(32 * kCudaWarps);
                grid = dim3((unsigned(a.width + 63) / 64 * unsigned(rows) * unsigned(p.out4 * 4 / p.warpOuts) + kCudaWarps - 1) / kCudaWarps);
            } else {
                block = dim3(256);
                grid = dim3((unsigned(a.width) * unsigned(rows) * unsigned(p.out4) + 255) / 256);
            }
            void* args[] = {&a};
            e = cudaLaunchKernel(on.kernel[t.kernel], grid, block, args, 0, s.stream);
            macs += t.macs * rows;
            from += rows;
            if (from >= t.a.end && ++at < plan.size()) from = plan[at].a.row;
        }
        if (e == cudaSuccess) e = cudaEventRecord(s.event, s.stream);
        if (e == cudaSuccess) e = cudaEventSynchronize(s.event);
        if (failed("a kernel")) return false;
        const double ms = NowMs() - began;
        ++stats.pieces;
        stats.longest = std::max(stats.longest, ms);
        room = std::clamp(macs / std::max(ms, 0.05) * pieceMs, room / 4, room * 4);
    }
    e = cudaGraphicsMapResources(1, &s.shared[1], s.stream);
    if (failed("result")) return false;
    e = cudaGraphicsSubResourceGetMappedArray(&array, s.shared[1], 0, 0);
    if (e == cudaSuccess) e = cudaMemcpy2DToArrayAsync(array, 0, 0, s.resultData, size_t(s.w) * 16, size_t(s.w) * 16, size_t(s.h) * 4, cudaMemcpyDeviceToDevice, s.stream);
    if (const cudaError_t un = cudaGraphicsUnmapResources(1, &s.shared[1], s.stream); e == cudaSuccess) e = un;
    if (failed("result")) return false;
    stats.ms = NowMs() - t0;
    return true;
}

}  // namespace deneb

#else

namespace deneb {
struct UpscaleCuda::State {};
UpscaleCuda::UpscaleCuda() = default;
UpscaleCuda::~UpscaleCuda() = default;
std::unique_ptr<UpscaleCuda> UpscaleCuda::Make(ID3D11Device*, ID3D11DeviceContext*, std::string& err)
{
    err = "built without it";
    return nullptr;
}
bool UpscaleCuda::Has(UpscaleModel) const { return false; }
bool UpscaleCuda::Load(UpscaleModel, const UpscaleWeights&, std::string&) { return false; }
ID3D11Texture2D* UpscaleCuda::Image(UpscaleModel, uint32_t, uint32_t, DXGI_FORMAT, std::string&) { return nullptr; }
ID3D11Texture2D* UpscaleCuda::Result() const { return nullptr; }
bool UpscaleCuda::Run(bool, double, double, const std::function<bool()>&, Stats&, std::string&) { return false; }
void UpscaleCuda::Trim() {}
}  // namespace deneb

#endif
