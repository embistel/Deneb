#include "renderer.h"
#include "cmyk.h"

#include "adjust_cs.h"
#include "colormap.h"
#include "down_ps.h"
#include "down_raw_ps.h"
#include "down_vs.h"
#include "hist_cs.h"
#include "image_adjexact_ps.h"
#include "image_adjfree_ps.h"
#include "image_ps.h"
#include "image_raw_adjexact_ps.h"
#include "image_raw_adjfree_ps.h"
#include "image_raw_ps.h"
#include "image_relief_adjexact_ps.h"
#include "image_relief_adjfree_ps.h"
#include "image_relief_ps.h"
#include "image_vs.h"
#include "relief.h"
#include "stats_count_cs.h"
#include "stats_sum_cs.h"

#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <d3d11sdklayers.h>

#include <algorithm>
#include <cmath>
#include <type_traits>
#include <vector>

namespace deneb {

namespace {
struct alignas(16) Constants {
    float viewport[2];
    float anchorScreen[2];
    float anchorImage[2];
    float zoom;
    float texScale;
    float tileRect[4];
    float lo[4];
    float invRange[4];
    uint32_t channels;
    uint32_t srcChannels;
    uint32_t channelMode;
    uint32_t flags;
    float glyphBox[4];
    uint32_t textMode;
    float textHeight;
    float glyphAspect;
    float glyphLod;
    float alphaMax;
    float gridMinZoom;
    uint32_t filter;  // resampling kernel: 1 linear, 2 cubic (cubicB, cubicC), 3 Lanczos
    uint32_t level;   // mip level of the bound texture the kernel reads
    // Colour transform (PQ / HLG / BT.2020 images), see color.h.
    float csc[3][4];
    uint32_t transfer;
    uint32_t output;
    float refWhite;
    float outScale;
    float srcPeakPq;
    float dstPeakPq;
    uint32_t toneMap;
    float hlgGamma;
    float uiScale;
    float cubicB;
    float cubicC;
    float tileStride;    // GpuImage::tileSize (neighbouring tiles bound: flag 16)
    float imageSize[2];  // image px, where the kernel stops when it reads across tiles
    float clipLo, clipHi;  // clipping warning (flags 21, 22): native, an integer image's half a step inside
    float clipLoColor[4];
    float clipHiColor[4];
    float backColor[4];    // flag 23: the window's background colour, sRGB
    float mid[4];          // midtones balance of R, G, B after the window (0.5: linear)
    float mapShape[4];     // the colour map's variation: exponent, hue spread, helix turns, Viridis's middle hue
    float fit[4];          // GamutFit (color.h): of the colour transform, low and high, and of the monitor's table
    float fitLuma[4];      // luminance weights of the monitor's red, green and blue
    float wide[3][4];      // output 2: the monitor's linear light -> scRGB's
    float leastScale;
    float pad[3];
};
static_assert(sizeof(Constants) == 432, "constant buffer layout must match image.hlsl");

// b0 of adjust_cs.hlsl (b1 is the same AdjustConstants the image shader draws with).
struct alignas(16) ApplyConstants {
    int32_t region[4];       // x0, y0, x1, y1 of the image: what this dispatch writes
    int32_t outOrigin[2];    // x, y of the rectangle the planes cover
    int32_t tileOrigin[2];   // x, y of the tile being read
    uint32_t layout[4];      // bytes per row of a plane, bytes per plane, planes, samples per thread
    float format[4];         // texture value -> native units (255, 65535, 1), bytes per sample, colour planes
    int32_t outEnd[4];       // x past the rectangle the planes cover (then unused)
};
static_assert(sizeof(ApplyConstants) == 80, "constant buffer layout must match adjust_cs.hlsl");

// b2 of raw.hlsl: the Bayer pattern and the camera's colour matrix for the GPU demosaic (the tiles hold the
// white-balanced linear mosaic already: RawNormalize at upload), and per phase what undoes the white balance (Ctrl+6).
struct alignas(16) RawConstants {
    uint32_t pattern;
    uint32_t pad[3];
    float m[3][4];
    float unbalance[4];
};
static_assert(sizeof(RawConstants) == 80, "constant buffer layout must match raw.hlsl");

DXGI_FORMAT TextureFormat(PixelType t, uint32_t ch)
{
    switch (t) {
    case PixelType::U8: return ch == 1 ? DXGI_FORMAT_R8_UNORM : ch == 2 ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    case PixelType::U16: return ch == 1 ? DXGI_FORMAT_R16_UNORM : ch == 2 ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16G16B16A16_UNORM;
    case PixelType::F32: return ch == 1 ? DXGI_FORMAT_R32_FLOAT : ch == 2 ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT;
    }
    return DXGI_FORMAT_UNKNOWN;
}

bool MakeTileTexture(ID3D11Device* device, DXGI_FORMAT fmt, const void* data, UINT pitch, uint32_t texW, uint32_t texH, GpuTile& t,
                     HRESULT& hr, bool dynamic = false)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = texW;
    d.Height = texH;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.Usage = dynamic ? D3D11_USAGE_DEFAULT : D3D11_USAGE_IMMUTABLE;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA s{};
    s.pSysMem = data;
    s.SysMemPitch = pitch;
    hr = device->CreateTexture2D(&d, &s, &t.tex);
    if (SUCCEEDED(hr)) hr = device->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv);
    if (FAILED(hr)) {
        t.tex.Reset();
        t.srv.Reset();
        return false;
    }
    return true;
}

bool CreateRawToneBuffer(ID3D11Device* device, const RawBayer& b, ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11ShaderResourceView>& srv,
                         HRESULT& hr)
{
    // gRawTone is a Buffer<uint>, so the 16-bit entries go up one by one.
    std::vector<uint32_t> table(65536);
    const uint16_t* src = RawToneTable(b);
    for (uint32_t i = 0; i < 65536; ++i) table[i] = src[i];
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 65536u * sizeof(uint32_t);
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = table.data();
    hr = device->CreateBuffer(&bd, &init, &buf);
    if (FAILED(hr)) return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_R32_UINT;
    sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    sd.Buffer.FirstElement = 0;
    sd.Buffer.NumElements = 65536;
    hr = device->CreateShaderResourceView(buf.Get(), &sd, &srv);
    if (FAILED(hr)) {
        buf.Reset();
        return false;
    }
    return true;
}

// Packs a (tw + 2*kRawHalo) x (th + 2*kRawHalo) R16_UNORM Bayer tile into scratch: interior halo pixels come from
// adjacent tiles, while pixels beyond the image edge are reflected with MirrorBayerIndex (preserving Bayer phase).
// What goes in is the mosaic white-balanced (RawNormalize), so the shader reads linear values without arithmetic.
bool MakeBayerTileTexture(ID3D11Device* device, const Image& img, GpuTile& t, Buffer& scratch, bool dynamic, HRESULT& hr)
{
    const int halo = int(kRawHalo);
    const uint32_t hw = t.w + 2 * kRawHalo, hh = t.h + 2 * kRawHalo;
    const size_t pitch = size_t(hw) * sizeof(uint16_t);
    scratch.Resize(pitch * hh);
    const int W = int(img.width), H = int(img.height);
    const RawBayer& b = *img.raw;
    const auto* srcBase = reinterpret_cast<const uint16_t*>(img.pixels.data());
    auto* dstBase = reinterpret_cast<uint16_t*>(scratch.data());
    const int xStart = int(t.x) - halo;
    const auto fillRows = [&](size_t r0, size_t r1) {
        for (size_t r = r0; r < r1; ++r) {
            const int sy = MirrorBayerIndex(int(t.y) - halo + int(r), H);
            const uint32_t rowPhase = (uint32_t(sy) & 1u) << 1;
            const uint16_t* sRow = srcBase + size_t(sy) * img.width;
            uint16_t* dRow = dstBase + r * hw;
            for (int c = 0; c < int(hw); ++c) {
                const int sx = MirrorBayerIndex(xStart + c, W);
                dRow[c] = uint16_t(RawNormalize(sRow[sx], b.black[rowPhase | (uint32_t(sx) & 1u)],
                                                b.scale[rowPhase | (uint32_t(sx) & 1u)]));
            }
        }
    };
    if (hh >= 64) ParallelRange(hh, 32, fillRows);
    else fillRows(0, hh);
    return MakeTileTexture(device, DXGI_FORMAT_R16_UNORM, scratch.data(), UINT(pitch), hw, hh, t, hr, dynamic);
}

size_t StreamLevelBytesPerPixel(const GpuImage& gpu, uint32_t shift)
{
    if (gpu.rawBayer) return shift == 0 ? 2 : 8;
    return size_t(gpu.channels) * BytesPerSample(gpu.type);
}

DXGI_FORMAT StreamLevelFormat(const GpuImage& gpu, uint32_t shift)
{
    if (gpu.rawBayer) return shift == 0 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R16G16B16A16_UNORM;
    return TextureFormat(gpu.type, gpu.channels);
}

uint64_t StreamTileVramBytes(const GpuImage& gpu, uint32_t shift, uint32_t w, uint32_t h)
{
    if (gpu.rawBayer && shift == 0) return uint64_t(w + 2 * kRawHalo) * (h + 2 * kRawHalo) * 2;
    return uint64_t(w) * h * StreamLevelBytesPerPixel(gpu, shift);
}

constexpr size_t kRingPerFrame = 2;       // tiles of the ring (one around the screen) uploaded per frame
constexpr double kStreamUploadMs = 6.0;  // tile uploads per frame stop after this long (the rest come next frame)

// DENEB_D3D_DEBUG=1: the Direct3D debug layer (Graphics Tools), which validates everything the context is told
// and explains failures. Renderer::D3dMessages() puts its last messages in the log when baking fails.
bool D3dDebug()
{
    static const bool on = GetEnvironmentVariableW(L"DENEB_D3D_DEBUG", nullptr, 0) > 0;
    return on;
}

// What type says of the display whose GDI name is gdiName, into info (a DISPLAYCONFIG_ struct); false when unknown.
template <class Info>
bool DisplayDetail(const wchar_t* gdiName, DISPLAYCONFIG_DEVICE_INFO_TYPE type, Info& info)
{
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) return false;
    for (UINT32 i = 0; i < np; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof(src);
        src.header.adapterId = paths[i].sourceInfo.adapterId;
        src.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || wcscmp(src.viewGdiDeviceName, gdiName) != 0) continue;
        info = {};
        info.header.type = type;
        info.header.size = sizeof(info);
        info.header.adapterId = paths[i].targetInfo.adapterId;
        info.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&info.header) == ERROR_SUCCESS) return true;
    }
    return false;
}

// Windows "SDR content brightness" of the display whose GDI name is gdiName, in cd/m² (80 when unknown).
float SdrWhiteNits(const wchar_t* gdiName)
{
    DISPLAYCONFIG_SDR_WHITE_LEVEL wl;
    return DisplayDetail(gdiName, DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, wl) && wl.SDRWhiteLevel ? wl.SDRWhiteLevel / 1000.0f * 80.0f : 80.0f;
}
}

bool Renderer::CreateDevice(std::string& err)
{
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got{};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | (D3dDebug() ? D3D11_CREATE_DEVICE_DEBUG : 0);
    HRESULT hr = E_FAIL;
    // DENEB_ADAPTER=<n>: on that adapter, for testing on the integrated GPU of a computer that has another too.
    wchar_t n[8];
    if (const DWORD len = GetEnvironmentVariableW(L"DENEB_ADAPTER", n, DWORD(std::size(n))); len > 0 && len < std::size(n)) {
        ComPtr<IDXGIFactory1> factory;
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumAdapters(UINT(_wtoi(n)), &adapter)))
            hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, UINT(std::size(levels)),
                D3D11_SDK_VERSION, &device_, &got, &context_);
    }
    if (FAILED(hr))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, UINT(std::size(levels)),
            D3D11_SDK_VERSION, &device_, &got, &context_);
    if (FAILED(hr))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, UINT(std::size(levels)),
            D3D11_SDK_VERSION, &device_, &got, &context_);
    if (FAILED(hr)) { err = Format("Direct3D 11 device creation failed (0x%08lX)", hr); return false; }
    featureLevel_ = got;
    maxTexture_ = got >= D3D_FEATURE_LEVEL_11_0 ? 16384 : 8192;
    // The immediate context is used from more than one thread: the UI thread draws with it, and the loader's threads
    // count values with it (CountValues). Protected, each call into it takes the runtime's lock; computeMutex_ keeps
    // a compute shader's set-up and dispatch together.
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(context_.As(&mt))) mt->SetMultithreadProtected(TRUE);
    else Log("Direct3D: no multithread protection (values are counted on the CPU)");
    multithread_ = mt != nullptr;
    ComPtr<IDXGIDevice1> dxgiDevice;
    if (SUCCEEDED(device_.As(&dxgiDevice))) {
        dxgiDevice->SetMaximumFrameLatency(1);
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter))) {
            DXGI_ADAPTER_DESC desc{};
            adapter->GetDesc(&desc);
            adapterName_ = WideToUtf8(desc.Description);
            D3D11_FEATURE_DATA_D3D11_OPTIONS2 o{};
            discrete_ = !(desc.VendorId == 0x1414 && desc.DeviceId == 0x8c) &&  // (WARP: the processor)
                        SUCCEEDED(device_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &o, sizeof o)) && !o.UnifiedMemoryArchitecture;
        }
    }
    return EnsurePipeline();
}

bool Renderer::EnsurePipeline()
{
    if (FAILED(device_->CreateVertexShader(g_VSImage, sizeof(g_VSImage), nullptr, &vs_)) ||
        FAILED(device_->CreatePixelShader(g_PSImage, sizeof(g_PSImage), nullptr, &ps_)))
        return false;
    device_->CreateVertexShader(g_VSFull, sizeof(g_VSFull), nullptr, &downVs_);
    device_->CreatePixelShader(g_PSDown, sizeof(g_PSDown), nullptr, &downPs_);
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(Constants);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    device_->CreateBuffer(&bd, nullptr, &cb_);
    bd.ByteWidth = sizeof(AdjustConstants);
    device_->CreateBuffer(&bd, nullptr, &adjustCb_);
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    device_->CreateSamplerState(&sd, &pointSampler_);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    device_->CreateSamplerState(&sd, &linearSampler_);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = FALSE;
    device_->CreateRasterizerState(&rd, &raster_);
    return vs_ && ps_ && cb_;
}

bool Renderer::AttachWindow(HWND hwnd, std::string& err)
{
    hwnd_ = hwnd;
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    device_.As(&dxgiDevice);
    dxgiDevice->GetAdapter(&adapter);
    adapter->GetParent(IID_PPV_ARGS(&factory));
    RECT rc;
    GetClientRect(hwnd, &rc);
    width_ = UINT(std::max<LONG>(1, rc.right - rc.left));
    height_ = UINT(std::max<LONG>(1, rc.bottom - rc.top));
    viewW_ = width_;
    viewH_ = height_;
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = width_;
    d.Height = height_;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    // Three buffers: with two, Present waited a whole refresh for one to come free whenever the compositor still held
    // both (measured where a drag goes on after a pause, #9).
    d.BufferCount = 3;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    // With a waitable object for the frame latency (WaitForFrame); without one where that is refused.
    HRESULT hr = E_FAIL;
    for (const UINT flags : {UINT(DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT), 0u}) {
        d.Flags = flags;
        // Not stretched: while the window is being resized, Windows can show a frame of one size in a window of the
        // other. Stretched to fit, the image visibly jumped in size for that moment; unscaled it is only cut off at
        // the right and the bottom (the caller presents and resizes in the order that keeps the frame the larger of
        // the two, and where it is not, the background colour shows: BeginFrame).
        d.Scaling = DXGI_SCALING_NONE;
        hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd, &d, nullptr, nullptr, &swapChain_);
        if (FAILED(hr)) {
            d.Scaling = DXGI_SCALING_STRETCH;
            hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd, &d, nullptr, nullptr, &swapChain_);
        }
        if (SUCCEEDED(hr)) break;
    }
    if (FAILED(hr)) { err = Format("swap chain creation failed (0x%08lX)", hr); return false; }
    swapFlags_ = d.Flags;
    ComPtr<IDXGISwapChain2> waitableChain;
    if (swapFlags_ && SUCCEEDED(swapChain_.As(&waitableChain))) {
        waitableChain->SetMaximumFrameLatency(1);
        frameWait_ = waitableChain->GetFrameLatencyWaitableObject();
    }
    Log("swap chain: %u buffers, %s", d.BufferCount, frameWait_ ? "frames wait for the display" : "Present waits for the display");
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    CreateRenderTarget();
    return true;
}

void Renderer::CreateRenderTarget()
{
    ComPtr<ID3D11Texture2D> back;
    swapChain_->GetBuffer(0, IID_PPV_ARGS(&back));
    rtv_.Reset();
    device_->CreateRenderTargetView(back.Get(), nullptr, &rtv_);
}

void Renderer::Resize(UINT w, UINT h)
{
    w = std::max(1u, w);
    h = std::max(1u, h);
    if (!swapChain_ || (w == width_ && h == height_)) return;
    if (onBeforeResize) onBeforeResize();
    rtv_.Reset();
    layer_.Reset();
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->Flush();
    const HRESULT hr = swapChain_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, swapFlags_);
    // Track the real buffer size: if the resize failed (e.g. a lingering D2D/D3D reference), keep the old size so
    // the next WM_SIZE/Render retries instead of drawing HUD coordinates for a size the buffer does not have.
    DXGI_SWAP_CHAIN_DESC1 sd{};
    if (SUCCEEDED(swapChain_->GetDesc1(&sd))) {
        width_ = sd.Width;
        height_ = sd.Height;
    } else if (SUCCEEDED(hr)) {
        width_ = w;
        height_ = h;
    }
    if (FAILED(hr)) Log("ResizeBuffers %ux%u failed (0x%08lX) %s", w, h, hr, D3dMessages().c_str());
    viewW_ = width_;
    viewH_ = height_;
    CreateRenderTarget();
    if (onAfterResize) onAfterResize();
}

GpuImagePtr Renderer::Upload(const Image& img, std::string& err, bool dynamic, const UploadAhead* ahead) const
{
    if (!device_) { err = "no GPU device"; return nullptr; }
    // Whole, with the reduced levels zooming out below 50% adds (a third more, or 4/3 for a 1-ch Bayer RAW whose
    // reduced levels are half-res RGBA16), or streamed.
    const bool bayer = img.IsRawBayer();
    const uint64_t whole = uint64_t(img.TotalBytes());
    const uint64_t mipsEst = bayer ? whole * 4 / 3 : whole / 3;
    if (img.tiles) return UploadStreamed(img, err, ahead);  // (more of it in its file)
    if (!dynamic && !img.IsPreview() && whole + mipsEst > streamBudget_.load(std::memory_order_relaxed)) {
        GpuImagePtr s = UploadStreamed(img, err, ahead);
        if (s || !err.empty()) return s;
    }
    auto gpu = std::make_shared<GpuImage>();
    gpu->width = img.width;
    gpu->height = img.height;
    gpu->channels = img.channels;
    gpu->type = img.type;
    gpu->dynamic = dynamic;
    gpu->rawBayer = bayer;
    if (bayer) {
        HRESULT hr = S_OK;
        if (!CreateRawToneBuffer(device_.Get(), *img.raw, gpu->rawToneBuf, gpu->rawToneSrv, hr)) {
            err = Format("GPU tone table upload failed (0x%08lX)", hr);
            return nullptr;
        }
        gpu->bytes += 65536u * sizeof(uint16_t);
    }
    const DXGI_FORMAT fmt = TextureFormat(img.type, img.channels);
    const size_t pb = img.PixelBytes();
    // Keep each tile at or below ~512 MiB and within the hardware limit (even tile size for Bayer phase alignment).
    uint32_t tileSize = bayer ? ((maxTexture_ - 2 * kRawHalo) & ~1u) : maxTexture_;
    while (tileSize > 1024 && size_t(tileSize) * tileSize * pb > (size_t(512) << 20)) tileSize = (tileSize / 2) & ~1u;
    gpu->tileSize = tileSize;
    Buffer haloScratch;
    for (uint32_t ty = 0; ty < img.height; ty += tileSize) {
        for (uint32_t tx = 0; tx < img.width; tx += tileSize) {
            GpuTile t;
            t.x = tx;
            t.y = ty;
            t.w = std::min(tileSize, img.width - tx);
            t.h = std::min(tileSize, img.height - ty);
            HRESULT hr = S_OK;
            if (bayer) {
                if (!MakeBayerTileTexture(device_.Get(), img, t, haloScratch, dynamic, hr)) {
                    err = Format("GPU texture upload failed (0x%08lX)", hr);
                    return nullptr;
                }
                gpu->bytes += uint64_t(t.w + 2 * kRawHalo) * (t.h + 2 * kRawHalo) * pb;
            } else {
                if (!MakeTileTexture(device_.Get(), fmt, img.Row(ty) + size_t(tx) * pb, UINT(img.RowBytes()), t.w, t.h, t, hr, dynamic)) {
                    err = Format("GPU texture upload failed (0x%08lX)", hr);
                    return nullptr;
                }
                gpu->bytes += uint64_t(t.w) * t.h * pb;
            }
            gpu->tiles.push_back(std::move(t));
        }
    }
    return gpu;
}

// The pyramid of a streamed image: level k is the image reduced 2^k times, down to 256 px or less on the long side,
// cut into tiles of 1024 px (512 for 8- and 16-byte pixels or Bayer RAWs whose reduced levels are 8-byte RGBA16).
// Levels 0 and 1 are read from the image itself when their tiles are needed (level 1 reduced / quad-demosaiced on
// the fly); levels 2+ are kept here on the CPU. The coarse levels that fit in a quarter of the budget (from level 2
// on) are uploaded now and always kept: the whole image can be drawn from them at once.
// A picture too large for the memory (Image::tiles): the pyramid is the full picture's, img its level baseShift (which
// takes the place of level 0 in the above), and the finer levels come from its file while they are drawn (TileFetcher).
GpuImagePtr Renderer::UploadStreamed(const Image& img, std::string& err, const UploadAhead* ahead) const
{
    const double t0 = NowMs();
    const bool bayer = img.IsRawBayer();
    const size_t pb = img.PixelBytes();
    const uint32_t tileSize = (bayer || pb >= 8) ? 512 : 1024;
    auto gpu = std::make_shared<GpuImage>();
    const uint32_t base = img.tiles ? uint32_t(std::lround(std::log2(img.scale))) : 0;
    gpu->width = img.FullWidth();
    gpu->height = img.FullHeight();
    gpu->channels = img.channels;
    gpu->type = img.type;
    gpu->tileSize = tileSize;
    gpu->streamed = true;
    gpu->baseShift = base;
    if (img.tiles) gpu->fetch = std::make_shared<TileFetcher>(img.tiles, tileSize, tilesRead_);
    gpu->rawBayer = bayer;
    if (bayer) {
        HRESULT hr = S_OK;
        if (!CreateRawToneBuffer(device_.Get(), *img.raw, gpu->rawToneBuf, gpu->rawToneSrv, hr)) {
            err = Format("GPU tone table upload failed (0x%08lX)", hr);
            return nullptr;
        }
        gpu->pinnedBytes += 65536u * sizeof(uint16_t);
    }
    for (uint32_t shift = 0, w = gpu->width, h = gpu->height;; ++shift, w = (w + 1) / 2, h = (h + 1) / 2) {
        StreamLevel l;
        l.shift = shift;
        l.width = w;
        l.height = h;
        l.cols = (w + tileSize - 1) / tileSize;
        l.rows = (h + tileSize - 1) / tileSize;
        l.tiles.resize(size_t(l.cols) * l.rows);
        for (uint32_t r = 0; r < l.rows; ++r)
            for (uint32_t c = 0; c < l.cols; ++c) {
                GpuTile& t = l.tiles[size_t(r) * l.cols + c];
                t.x = c * tileSize;
                t.y = r * tileSize;
                t.w = std::min(tileSize, w - t.x);
                t.h = std::min(tileSize, h - t.y);
            }
        gpu->levels.push_back(std::move(l));
        if (shift >= base && (std::max(w, h) <= 256 || shift >= 30)) break;
    }
    if (!img.tiles && gpu->levels.size() < 3) return nullptr;  // small enough to upload whole after all
    if (gpu->levels[base].width != img.width || gpu->levels[base].height != img.height) { err = "the picture in memory is not a level of the whole"; return nullptr; }
    const uint64_t pinCap = std::max<uint64_t>(streamBudget_.load(std::memory_order_relaxed) / 4, uint64_t(4) << 20);
    size_t firstPinned = gpu->levels.size() - 1;
    while (firstPinned > (img.tiles ? base : 2) &&
           uint64_t(gpu->levels[firstPinned - 1].width) * gpu->levels[firstPinned - 1].height *
                   StreamLevelBytesPerPixel(*gpu, gpu->levels[firstPinned - 1].shift) <=
               pinCap)
        --firstPinned;
    uint64_t cpuBytes = 0;
    for (size_t i = base + 2; i < gpu->levels.size(); ++i) {
        StreamLevel& l = gpu->levels[i];
        auto px = std::make_shared<Image>();
        px->Allocate(l.width, l.height, img.srcChannels, img.type, img.bitDepth);
        if (bayer) {
            if (i == 2) {
                // Build 1/4-scale RGBA16 directly from Bayer 2x2 quads in parallel row strips (small temp scratch).
                const uint32_t l1w = gpu->levels[1].width;
                const uint32_t l1h = gpu->levels[1].height;
                ParallelRange(l.height, 16, [&](size_t r0, size_t r1) {
                    const uint32_t y1Start = std::max(uint32_t(r0) * 2u, 4u) - 4u;  // with the rows the filter reads above and below
                    const uint32_t y1Rows = std::min(l1h, uint32_t(r1) * 2u + 4u) - y1Start;
                    const uint32_t srcY = y1Start * 2u;
                    const uint32_t srcH = std::min(img.height - srcY, y1Rows * 2u);
                    std::vector<uint16_t> strip(size_t(l1w) * y1Rows * 4u);
                    DevelopRawQuads(img, 0, srcY, img.width, srcH, strip.data(), size_t(l1w) * 4u);
                    ShrinkBlock(PixelType::U16, 4, 2, reinterpret_cast<const uint8_t*>(strip.data()), size_t(l1w) * 8u, l1w, y1Rows, 0,
                                uint32_t(r0) - y1Start / 2u, l.width, uint32_t(r1 - r0), px->Row(uint32_t(r0)), px->RowBytes(), false);
                });
            } else {
                const Image& from = *gpu->levels[i - 1].pixels;
                ShrinkBlock(PixelType::U16, 4, 2, from.pixels.data(), from.RowBytes(), from.width, from.height, 0, 0, l.width, l.height,
                            px->pixels.data(), px->RowBytes());
            }
        } else {
            if (px->channels != img.channels) { err = "pyramid level format mismatch"; return nullptr; }
            const Image& from = i == base + 2 ? img : *gpu->levels[i - 1].pixels;
            ShrinkBlock(img.type, img.channels, i == base + 2 ? 4 : 2, from.pixels.data(), from.RowBytes(), from.width, from.height, 0, 0,
                        l.width, l.height, px->pixels.data(), px->RowBytes());
        }
        cpuBytes += px->TotalBytes();
        l.pixels = std::move(px);
    }
    const double tPyramid = NowMs();
    for (size_t i = firstPinned; i < gpu->levels.size(); ++i) {
        StreamLevel& l = gpu->levels[i];
        l.pinned = true;
        Buffer scratch;
        for (GpuTile& t : l.tiles) {
            if (!MakeStreamTile(*gpu, l, t, &img, scratch)) {
                err = "GPU texture upload failed";
                return nullptr;
            }
            gpu->pinnedBytes += StreamTileVramBytes(*gpu, l.shift, t.w, t.h);
        }
    }
    // The level fit-to-window needs in the window as it is now, when the budget has room for all of it: here too, so
    // an image decoded ahead while browsing is sharp from its first frame. It is the first to go when tiles must. One
    // that is not on screen yet gets it beyond the budget too (UploadAhead), until it is.
    const double tPinned = NowMs();
    const UINT vw = viewW_, vh = viewH_;
    const uint64_t budget = streamBudget_.load(std::memory_order_relaxed);
    gpu->fitMost = std::max(budget, ahead ? std::min(ahead->most, VideoMemoryBudget() / 16) : 0);
    const bool within = FitLevel(*gpu, budget) >= 0;
    const int fitLevel = within || (ahead && ahead->still) ? FitLevel(*gpu, gpu->fitMost) : -1;
    if (fitLevel >= 0) {
        Buffer scratch;
        StreamLevel& fl = gpu->levels[size_t(fitLevel)];
        // Beyond the budget the image on screen goes first (at launch its own tiles are still coming in). A second at the
        // most: a window that is covered draws nothing.
        double waited = 0;
        const auto goOn = [&] {
            while (ahead->still()) {
                if (streamSettled_ || waited > 1000) return true;
                const double t = NowMs();
                Sleep(5);
                waited += NowMs() - t;
            }
            return false;
        };
        for (GpuTile& t : fl.tiles) {
            if ((!within && !goOn()) || !MakeStreamTile(*gpu, fl, t, &img, scratch)) break;
            gpu->residentBytes += StreamTileVramBytes(*gpu, fl.shift, t.w, t.h);
        }
    }
    gpu->bytes = gpu->pinnedBytes + cpuBytes;
    Log("streamed %ux%u: %zu levels of %u px tiles, levels %zu+ kept on the GPU (%.1f MB in %.1f ms), CPU pyramid %.1f MB in "
        "%.1f ms, fit level %d for %ux%u (%.1f MB in %.1f ms), budget %.0f MB", gpu->width, gpu->height, gpu->levels.size(), tileSize,
        firstPinned, gpu->pinnedBytes / 1048576.0, tPinned - tPyramid, cpuBytes / 1048576.0, tPyramid - t0, fitLevel, vw, vh,
        gpu->residentBytes / 1048576.0, NowMs() - tPinned, budget / 1048576.0);
    return gpu;
}

int Renderer::FitLevel(const GpuImage& gpu, uint64_t most) const
{
    const UINT vw = viewW_, vh = viewH_;
    if (!vw || !vh || gpu.levels.empty()) return -1;
    const double fit = std::min({double(vw) / gpu.width, double(vh) / gpu.height, 1.0});
    const size_t l = fit >= 1.0 ? 0 : size_t(std::floor(std::log2(1.0 / fit)));
    if (l < gpu.baseShift || l >= gpu.levels.size() || gpu.levels[l].pinned) return -1;
    const uint64_t bytes = uint64_t(gpu.levels[l].width) * gpu.levels[l].height * StreamLevelBytesPerPixel(gpu, gpu.levels[l].shift);
    return gpu.pinnedBytes + bytes <= most ? int(l) : -1;
}

bool Renderer::MakeStreamTile(const GpuImage& gpu, const StreamLevel& l, GpuTile& t, const Image* src, Buffer& scratch) const
{
    HRESULT hr = S_OK;
    if (gpu.rawBayer && l.shift == 0) {
        if (!src || !src->IsRawBayer()) return false;
        if (!MakeBayerTileTexture(device_.Get(), *src, t, scratch, false, hr)) {
            Log("stream Bayer tile %u,%u failed (0x%08lX)", t.x, t.y, hr);
            return false;
        }
        return true;
    }
    const size_t pb = StreamLevelBytesPerPixel(gpu, l.shift);
    const uint8_t* data = nullptr;
    UINT pitch = 0;
    if (l.pixels) {
        data = l.pixels->Row(t.y) + size_t(t.x) * pb;
        pitch = UINT(l.pixels->RowBytes());
    } else if (!src || l.shift < gpu.baseShift) {
        return false;
    } else if (l.shift == gpu.baseShift) {
        data = src->Row(t.y) + size_t(t.x) * pb;
        pitch = UINT(src->RowBytes());
    } else if (gpu.rawBayer) {  // level 1 of a Bayer RAW: 2x2-quad demosaic into RGBA16
        if (!src->IsRawBayer()) return false;
        const uint32_t sx = t.x * 2, sy = t.y * 2;
        const uint32_t sw = std::min(src->width - sx, t.w * 2), sh = std::min(src->height - sy, t.h * 2);
        pitch = UINT(size_t(t.w) * 8);
        scratch.Resize(size_t(pitch) * t.h);
        DevelopRawQuads(*src, sx, sy, sw, sh, reinterpret_cast<uint16_t*>(scratch.data()), size_t(t.w) * 4);
        data = scratch.data();
    } else {  // the level after the image's own: the image under and around the tile, reduced
        pitch = UINT(size_t(t.w) * pb);
        scratch.Resize(size_t(pitch) * t.h);
        ShrinkBlock(gpu.type, gpu.channels, 2, src->pixels.data(), src->RowBytes(), src->width, src->height, t.x, t.y, t.w, t.h, scratch.data(), pitch);
        data = scratch.data();
    }
    if (!MakeTileTexture(device_.Get(), StreamLevelFormat(gpu, l.shift), data, pitch, t.w, t.h, t, hr)) {
        Log("stream tile %u,%u of level %u failed (0x%08lX)", t.x, t.y, l.shift, hr);
        return false;
    }
    return true;
}

bool Renderer::UploadStreamTile(GpuImage& gpu, StreamLevel& l, size_t index, const Image* src)
{
    GpuTile& t = l.tiles[index];
    if (!MakeStreamTile(gpu, l, t, src, streamScratch_)) return false;
    gpu.residentBytes += StreamTileVramBytes(gpu, l.shift, t.w, t.h);
    return true;
}

void Renderer::ReleaseStreamTiles(GpuImage& gpu, int keep)
{
    uint64_t kept = 0;
    for (StreamLevel& l : gpu.levels) {
        if (l.pinned) continue;
        for (GpuTile& t : l.tiles) {
            if (int(l.shift) == keep) {
                if (t.srv) kept += StreamTileVramBytes(gpu, l.shift, t.w, t.h);
                continue;
            }
            t.srv.Reset();
            t.tex.Reset();
        }
    }
    gpu.residentBytes = kept;
    if (gpu.fetch) gpu.fetch->Clear();
}

void Renderer::TrimStreamed(std::vector<GpuImagePtr> images)
{
    const GpuImagePtr shown = lastStreamed_.lock();
    std::erase_if(images, [&](const GpuImagePtr& g) { return !g || !g->streamed || !g->residentBytes || g == shown || Beside(g.get()); });
    uint64_t total = 0;
    for (const GpuImagePtr& g : images) total += g->residentBytes;
    if (!total) return;
    const uint64_t most = std::max(VideoMemoryBudget() / 4, streamBudget_.load(std::memory_order_relaxed));
    if (total <= most) return;
    std::sort(images.begin(), images.end(), [](const GpuImagePtr& a, const GpuImagePtr& b) { return a->lastDrawn < b->lastDrawn; });
    for (const GpuImagePtr& g : images) {
        if (total <= most) break;
        total -= g->residentBytes;
        ReleaseStreamTiles(*g);
    }
    Log("stream: images left behind keep %.0f MB of tiles (of at most %.0f)", total / 1048576.0, most / 1048576.0);
}

DXGI_QUERY_VIDEO_MEMORY_INFO Renderer::VideoMemory() const
{
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIAdapter3> adapter3;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (!device_ || FAILED(device_.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) || FAILED(adapter.As(&adapter3)) ||
        FAILED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
        return {};
    return info;
}

bool Renderer::UpdateImage(GpuImage& gpu, const Image& img)
{
    if (!gpu.dynamic || gpu.width != img.width || gpu.height != img.height || gpu.channels != img.channels || gpu.type != img.type)
        return false;
    const size_t pb = img.PixelBytes();
    for (GpuTile& t : gpu.tiles)
        context_->UpdateSubresource(t.tex.Get(), 0, nullptr, img.Row(t.y) + size_t(t.x) * pb, UINT(img.RowBytes()), 0);
    gpu.mipsBuilt = false;  // reduced levels are rebuilt from the new pixels when needed (their textures are kept)
    return true;
}

bool Renderer::BindRawState(const RawBayer& bayer, ID3D11ShaderResourceView* toneSrv)
{
    if (!toneSrv) return false;
    if (!rawCb_) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(RawConstants);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->CreateBuffer(&bd, nullptr, &rawCb_))) return false;
    }
    RawConstants rc{};
    rc.pattern = bayer.pattern;
    std::memcpy(rc.m, bayer.camToSrgb, sizeof(rc.m));
    for (uint32_t p = 0; p < 4; ++p) rc.unbalance[p] = bayer.Unbalance(p);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(context_->Map(rawCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
    std::memcpy(m.pData, &rc, sizeof(rc));
    context_->Unmap(rawCb_.Get(), 0);
    context_->PSSetConstantBuffers(2, 1, rawCb_.GetAddressOf());
    context_->PSSetShaderResources(14, 1, &toneSrv);  // t14 (raw.hlsl); t11..t13 are colour management's
    return true;
}

// Reduced levels for zooming out below 50%, each drawn here from the one before it (PSDown; the first of a camera RAW:
// its 2x2 Bayer quads demosaiced into RGBA16). Not GenerateMips: its 2x2 mean leaves moire. Leaves the main render
// target and viewport bound.
void Renderer::EnsureMips(GpuImage& gpu, const RawBayer* raw)
{
    if (gpu.mipsBuilt) return;
    if (!downVs_ || !downPs_) return;
    const bool bayer = gpu.rawBayer;
    if (bayer) {
        if (!raw || !gpu.rawToneSrv) return;
        if (!downRawPs_) device_->CreatePixelShader(g_PSDownRaw, sizeof(g_PSDownRaw), nullptr, &downRawPs_);
        if (!downRawPs_) return;
    }
    gpu.mipsBuilt = true;
    const DXGI_FORMAT fmt = bayer ? DXGI_FORMAT_R16G16B16A16_UNORM : TextureFormat(gpu.type, gpu.channels);
    const uint64_t pb = bayer ? 8u : uint64_t(gpu.channels) * (gpu.type == PixelType::U8 ? 1 : gpu.type == PixelType::U16 ? 2 : 4);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->IASetInputLayout(nullptr);
    context_->VSSetShader(downVs_.Get(), nullptr, 0);
    context_->RSSetState(raster_.Get());
    ID3D11SamplerState* samplers[2] = {pointSampler_.Get(), linearSampler_.Get()};
    context_->PSSetSamplers(0, 2, samplers);
    if (bayer && !BindRawState(*raw, gpu.rawToneSrv.Get())) {
        gpu.mipsBuilt = false;
        return;
    }
    for (GpuTile& t : gpu.tiles) {
        if (t.w < 2 && t.h < 2) continue;
        const UINT w1 = std::max(1u, t.w / 2), h1 = std::max(1u, t.h / 2);
        if (!t.mipTex) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = w1;
            d.Height = h1;
            d.MipLevels = 0;
            d.ArraySize = 1;
            d.Format = fmt;
            d.SampleDesc.Count = 1;
            d.Usage = D3D11_USAGE_DEFAULT;
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            bool ok = SUCCEEDED(device_->CreateTexture2D(&d, nullptr, &t.mipTex)) &&
                      SUCCEEDED(device_->CreateShaderResourceView(t.mipTex.Get(), nullptr, &t.mipSrv));
            if (ok) t.mipTex->GetDesc(&d);
            t.mipViews.resize(ok ? d.MipLevels : 0);
            for (UINT l = 0; ok && l < d.MipLevels; ++l) {
                const CD3D11_SHADER_RESOURCE_VIEW_DESC sd(D3D11_SRV_DIMENSION_TEXTURE2D, fmt, l, 1);
                const CD3D11_RENDER_TARGET_VIEW_DESC rd(D3D11_RTV_DIMENSION_TEXTURE2D, fmt, l);
                ok = SUCCEEDED(device_->CreateShaderResourceView(t.mipTex.Get(), &sd, &t.mipViews[l].srv)) &&
                     SUCCEEDED(device_->CreateRenderTargetView(t.mipTex.Get(), &rd, &t.mipViews[l].rtv));
            }
            if (!ok) {
                t.mipTex.Reset();
                t.mipSrv.Reset();
                t.mipViews.clear();
                continue;
            }
            t.mipLevels = d.MipLevels;
            gpu.mipBytes += uint64_t(w1) * h1 * pb * 4 / 3;
        }
        for (uint32_t l = 0; l < t.mipLevels; ++l) {
            const D3D11_VIEWPORT vp{0, 0, float(std::max(1u, w1 >> l)), float(std::max(1u, h1 >> l)), 0, 1};
            context_->RSSetViewports(1, &vp);
            context_->PSSetShader(bayer && l == 0 ? downRawPs_.Get() : downPs_.Get(), nullptr, 0);
            context_->OMSetRenderTargets(1, t.mipViews[l].rtv.GetAddressOf(), nullptr);  // (before the level it held is read)
            context_->PSSetShaderResources(0, 1, l ? t.mipViews[l - 1].srv.GetAddressOf() : t.srv.GetAddressOf());
            context_->Draw(3, 0);
        }
    }
    ID3D11ShaderResourceView* none = nullptr;
    context_->PSSetShaderResources(0, 1, &none);
    if (bayer) context_->PSSetShaderResources(14, 1, &none);
    context_->OMSetRenderTargets(1, drawRtv_ ? &drawRtv_ : rtv_.GetAddressOf(), nullptr);
    const D3D11_VIEWPORT vp{0, 0, float(width_), float(height_), 0, 1};
    context_->RSSetViewports(1, &vp);
}

void Renderer::EnsureGlyphAtlas()
{
    if (glyphSrv_) return;
    // Digits and a few symbols rendered once with GDI (Consolas), then mip-mapped on the CPU.
    constexpr int kCellW = 96, kCellH = 128, kCells = 16, kW = kCellW * kCells, kH = kCellH;
    const wchar_t glyphs[] = L"0123456789.-e+ ";
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = kW;
    bi.bmiHeader.biHeight = -kH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    std::memset(bits, 0, size_t(kW) * kH * 4);
    HFONT font = CreateFontW(-96, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetTextColor(dc, RGB(255, 255, 255));
    SetBkMode(dc, TRANSPARENT);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SIZE adv{};
    GetTextExtentPoint32W(dc, L"0", 1, &adv);
    const int top = (kCellH - tm.tmHeight) / 2;
    for (int i = 0; i < 15; ++i) TextOutW(dc, i * kCellW + (kCellW - adv.cx) / 2, top, &glyphs[i], 1);
    GdiFlush();
    // Ink bounds of the digits define the glyph box (so digits fill the text rows).
    const uint8_t* px = static_cast<const uint8_t*>(bits);
    int inkTop = kH, inkBottom = 0;
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kCellW * 10; ++x)
            if (px[(size_t(y) * kW + x) * 4 + 1] > 40) { inkTop = std::min(inkTop, y); inkBottom = std::max(inkBottom, y); }
    if (inkTop > inkBottom) { inkTop = top; inkBottom = top + tm.tmHeight - 1; }
    const int pad = 3;
    const float boxTop = float(inkTop - pad), boxH = float(inkBottom - inkTop + 1 + 2 * pad);
    const float boxLeft = float((kCellW - adv.cx) / 2), boxW = float(adv.cx);
    glyphBox_[0] = boxLeft / kCellW;
    glyphBox_[1] = boxTop / kCellH;
    glyphBox_[2] = boxW / kCellW;
    glyphBox_[3] = boxH / kCellH;
    glyphAspect_ = boxW / boxH;
    glyphBoxPx_ = boxH;

    // R8 mip chain.
    std::vector<std::vector<uint8_t>> mips;
    std::vector<uint8_t> level(size_t(kW) * kH);
    for (size_t i = 0; i < level.size(); ++i) level[i] = px[i * 4 + 1];
    int w = kW, h = kH;
    mips.push_back(level);
    while (w > 1 || h > 1) {
        int nw = std::max(1, w / 2), nh = std::max(1, h / 2);
        std::vector<uint8_t> next(size_t(nw) * nh);
        const auto& prev = mips.back();
        for (int y = 0; y < nh; ++y)
            for (int x = 0; x < nw; ++x) {
                int x0 = std::min(w - 1, x * 2), x1 = std::min(w - 1, x * 2 + 1), y0 = std::min(h - 1, y * 2), y1 = std::min(h - 1, y * 2 + 1);
                next[size_t(y) * nw + x] = uint8_t((prev[size_t(y0) * w + x0] + prev[size_t(y0) * w + x1] + prev[size_t(y1) * w + x0] + prev[size_t(y1) * w + x1] + 2) / 4);
            }
        mips.push_back(std::move(next));
        w = nw;
        h = nh;
    }
    std::vector<D3D11_SUBRESOURCE_DATA> init(mips.size());
    w = kW;
    for (size_t i = 0; i < mips.size(); ++i) {
        init[i].pSysMem = mips[i].data();
        init[i].SysMemPitch = UINT(w);
        w = std::max(1, w / 2);
    }
    D3D11_TEXTURE2D_DESC d{};
    d.Width = kW;
    d.Height = kH;
    d.MipLevels = UINT(mips.size());
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_IMMUTABLE;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> tex;
    if (SUCCEEDED(device_->CreateTexture2D(&d, init.data(), &tex))) device_->CreateShaderResourceView(tex.Get(), nullptr, &glyphSrv_);
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBmp);
    DeleteObject(font);
    DeleteObject(bmp);
    DeleteDC(dc);
}

TextLayout Renderer::ComputeTextLayout(const Image& img, uint32_t channelMode, double zoom, bool cfa) const
{
    TextLayout t;
    const bool composite = channelMode == 0 && img.srcChannels >= 3;
    if (cfa) t.mode = img.type == PixelType::F32 ? 7 : 6;
    else if (composite && img.IsCmyk()) t.mode = 8;  // the four inks in percent
    else if (composite) t.mode = img.type == PixelType::F32 ? 5 : (img.type == PixelType::U8 || img.bitDepth <= 8) ? 3 : 4;
    else t.mode = img.type == PixelType::F32 ? 2 : (img.type == PixelType::U8 || img.bitDepth <= 8) ? 0 : 1;
    const uint32_t rows = t.mode == 8 ? 4 : t.mode == 0 || t.mode >= 6 ? 1 : t.mode <= 2 ? 2 : 3;
    const uint32_t cols = t.mode <= 3 || t.mode == 8 ? 3 : 5;
    const double cell = zoom;
    const double byWidth = cell * 0.70 / (cols * glyphAspect_);  // ~15% margin each side between cells
    const double byHeight = cell * 0.80 / (rows * 1.08);
    t.height = float(std::min({byWidth, byHeight, cell * 0.42}));
    t.visible = t.height >= 7.0;
    return t;
}

void Renderer::QueryDisplay()
{
    if (displayForced_ || !hwnd_) return;
    // A fresh factory: an old one keeps the output state it saw when created (HDR toggled since).
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return;
    displayFactory_ = factory;
    const HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    DisplayInfo d;
    d.monitor = mon;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i, adapter.Reset()) {
        ComPtr<IDXGIOutput> out;
        for (UINT j = 0; adapter->EnumOutputs(j, &out) != DXGI_ERROR_NOT_FOUND; ++j, out.Reset()) {
            ComPtr<IDXGIOutput6> out6;
            DXGI_OUTPUT_DESC1 desc{};
            if (FAILED(out.As(&out6)) || FAILED(out6->GetDesc1(&desc)) || desc.Monitor != mon) continue;
            d.hdr = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
            if (desc.MaxLuminance > 1) d.peakNits = desc.MaxLuminance;
            if (d.hdr) d.sdrWhiteNits = SdrWhiteNits(desc.DeviceName);
            const FLOAT* const xy[4] = {desc.RedPrimary, desc.GreenPrimary, desc.BluePrimary, desc.WhitePoint};
            for (int i = 0; i < 4; ++i) std::copy(xy[i], xy[i] + 2, d.primaries[i]);
            display_ = d;
            Log("display %ls: %s, peak %.0f cd/m2, SDR white %.0f cd/m2", desc.DeviceName, d.hdr ? "HDR" : "SDR", d.peakNits, d.sdrWhiteNits);
            return;
        }
    }
    display_ = d;
}

bool Renderer::MonitorIsHdr(HWND window) const
{
    if (displayForced_ || display_.monitor) return display_.hdr;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO ac;
    // (wideColorEnforced: an SDR monitor with Windows' automatic colour management on)
    return GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &mi) &&
           DisplayDetail(mi.szDevice, DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, ac) && ac.advancedColorEnabled && !ac.wideColorEnforced;
}

void Renderer::ForceHdrDisplay(float peakNits, float sdrWhiteNits)
{
    displayForced_ = true;
    display_.hdr = peakNits > 0;
    if (!display_.hdr) return;
    display_.peakNits = std::max(peakNits, 100.0f);
    display_.sdrWhiteNits = std::clamp(sdrWhiteNits, 80.0f, 480.0f);
}

void Renderer::SetOutput(bool hdrImage, const float (*wide)[3])
{
    const bool hdr = hdrImage && display_.hdr, on = swapChain_ && (hdr || wide);
    const DXGI_FORMAT fmt = on ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
    if (swapChain_ && fmt != backFormat_) {
        const double t0 = NowMs();
        if (onBeforeResize) onBeforeResize();
        rtv_.Reset();
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        context_->Flush();
        const HRESULT hr = swapChain_->ResizeBuffers(0, width_, height_, fmt, swapFlags_);
        if (SUCCEEDED(hr)) backFormat_ = fmt;
        ComPtr<IDXGISwapChain3> sc3;
        if (SUCCEEDED(swapChain_.As(&sc3))) {
            const DXGI_COLOR_SPACE_TYPE cs = backFormat_ == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                          : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
            UINT support = 0;
            if (SUCCEEDED(sc3->CheckColorSpaceSupport(cs, &support)) && (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT))
                sc3->SetColorSpace1(cs);
        }
        CreateRenderTarget();
        if (onAfterResize) onAfterResize();
        Log("swap chain -> %s (0x%08lX) in %.1f ms", fmt == DXGI_FORMAT_R16G16B16A16_FLOAT ? "FP16 scRGB" : "BGRA8 sRGB", hr, NowMs() - t0);
    }
    output_.hdr = hdr && backFormat_ == DXGI_FORMAT_R16G16B16A16_FLOAT;
    output_.wide = !hdr && wide && backFormat_ == DXGI_FORMAT_R16G16B16A16_FLOAT;
    output_.sdrWhiteNits = display_.hdr ? display_.sdrWhiteNits : kScRgbUnit;
    output_.peakNits = display_.hdr || !output_.wide ? display_.peakNits : output_.sdrWhiteNits;
    if (output_.wide) std::memcpy(wide_, wide, sizeof(wide_));
}

void Renderer::SetColorConversion(const std::shared_ptr<const ColorConversion>& conv)
{
    if (conv == colorConv_) return;
    colorConv_ = conv;
    for (auto& srv : colorSrv_) srv.Reset();
    if (!conv || !device_) return;
    for (const ConversionSrv& c : convSrvs_)
        if (c.conv == conv) {
            for (size_t i = 0; i < std::size(colorSrv_); ++i) colorSrv_[i] = c.srv[i];
            return;
        }
    constexpr UINT n = ColorConversion::kNodes, m = ColorConversion::kCurve;
    D3D11_TEXTURE3D_DESC td{};
    td.Width = td.Height = td.Depth = n;
    td.MipLevels = 1;
    td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;  // read with Load, interpolated in the shader (no filtering)
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{conv->Table().data(), n * 16, n * n * 16};
    ComPtr<ID3D11Texture3D> tex;
    bool ok = SUCCEEDED(device_->CreateTexture3D(&td, &init, &tex)) && SUCCEEDED(device_->CreateShaderResourceView(tex.Get(), nullptr, &colorSrv_[0]));
    D3D11_TEXTURE1D_DESC cd{};
    cd.Width = m;
    cd.MipLevels = cd.ArraySize = 1;
    cd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    cd.Usage = D3D11_USAGE_IMMUTABLE;
    cd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    for (int i = 1; i <= 2 && ok; ++i) {
        D3D11_SUBRESOURCE_DATA curve{(i == 1 ? conv->Shape() : conv->Unshape()).data(), m * 16, 0};
        ComPtr<ID3D11Texture1D> t1;
        ok = SUCCEEDED(device_->CreateTexture1D(&cd, &curve, &t1)) && SUCCEEDED(device_->CreateShaderResourceView(t1.Get(), nullptr, &colorSrv_[i]));
    }
    if (!ok) {
        Log("colour table: no textures, drawn as stored");
        for (auto& srv : colorSrv_) srv.Reset();
        return;
    }
    if (convSrvs_.size() >= 4) convSrvs_.erase(convSrvs_.begin());
    convSrvs_.push_back({conv, {colorSrv_[0], colorSrv_[1], colorSrv_[2]}});
}

ID3D11ShaderResourceView* Renderer::CmykSrv(const std::shared_ptr<const CmykTable>& table)
{
    if (!table || !device_) return nullptr;
    if (table == cmykTable_) return cmykSrv_.Get();
    cmykTable_ = table;
    cmykSrv_.Reset();
    constexpr UINT n = CmykTable::kNodes;
    D3D11_TEXTURE3D_DESC td{};
    td.Width = td.Height = n;
    td.Depth = n * n;  // Y + n K
    td.MipLevels = 1;
    td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;  // read with Load, interpolated in the shader
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{table->Texels().data(), n * 16, n * n * 16};
    ComPtr<ID3D11Texture3D> tex;
    if (FAILED(device_->CreateTexture3D(&td, &init, &tex)) || FAILED(device_->CreateShaderResourceView(tex.Get(), nullptr, &cmykSrv_))) {
        Log("CMYK table: no texture");
        cmykSrv_.Reset();
    }
    return cmykSrv_.Get();
}

void Renderer::BeginFrame(float r, float g, float b)
{
    backSrgb_[0] = r, backSrgb_[1] = g, backSrgb_[2] = b;
    if (output_.ScRgb()) {  // the sRGB background colour at the SDR white level
        const float k = output_.sdrWhiteNits / kScRgbUnit;
        r = SrgbToLinear(r) * k;
        g = SrgbToLinear(g) * k;
        b = SrgbToLinear(b) * k;
    }
    const float clear[4] = {r, g, b, 1};
    // What Windows shows of the window beyond a frame that is smaller than it (a resize under way): the same colour.
    if (swapChain_ && std::memcmp(clear, backColor_, sizeof(clear)) != 0) {
        std::memcpy(backColor_, clear, sizeof(clear));
        const DXGI_RGBA c{r, g, b, 1};
        swapChain_->SetBackgroundColor(&c);
    }
    context_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
    context_->ClearRenderTargetView(rtv_.Get(), clear);
    D3D11_VIEWPORT vp{0, 0, float(width_), float(height_), 0, 1};
    context_->RSSetViewports(1, &vp);
}

// How far the picture's colours lie outside the monitor's: measured when it is first drawn through this conversion.
GamutFit Renderer::FitOf(GpuImage& gpu, const Image& img) const
{
    GamutFit fit{};
    if (!colorConv_ || output_.hdr || !GamutFitOn()) return fit;
    if (gpu.fitConv != colorConv_->id) {
        const double t0 = NowMs();
        gpu.reach = colorConv_->FitOf(img);
        gpu.fitConv = colorConv_->id;
        if (colorConv_->most.On() && LogEnabled())
            Log("colours outside the monitor's: %.2f below, %.2f above of at most %.2f, %.2f, measured in %.1f ms", gpu.reach.low, gpu.reach.high,
                colorConv_->most.low, colorConv_->most.high, NowMs() - t0);
    }
    fit = gpu.reach;
    // An HDR monitor shows a colour brighter than SDR white as it is.
    if (output_.wide && output_.peakNits >= output_.sdrWhiteNits * fit.high) fit.high = 1;
    return fit;
}

void Renderer::DrawImage(GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust, const CurveTable* curve,
                         const UpscaledParts& upscaled)
{
    const auto drawUpscaled = [&] {
        for (GpuTile* const part : upscaled)
            if (part) DrawUpscaled(*part, gpu, img, view, adjust);
    };
    ++frame_;
    streamPending_ = streamAwaited_ = false;
    streamSpentMs_ = 0;
    fit_ = FitOf(gpu, img);
    AdjustConstants noCurve;
    adjust = BindCurves(adjust, curve, noCurve);
    // Only the streamed image on screen keeps tiles beyond its pinned levels; the one before it those that show it whole
    // (a step back is as quick as a step on: TrimStreamed). One still on screen beside it keeps them all.
    if (const GpuImagePtr last = lastStreamed_.lock(); last && last.get() != &gpu) {
        if (!Beside(last.get())) ReleaseStreamTiles(*last, FitLevel(*last, last->fitMost));
        lastStreamed_.reset();
    }
    if (gpu.streamed) {
        DrawStreamed(gpu, img, view, adjust);
        streamSettled_ = !streamPending_ && !streamAwaited_;
        drawUpscaled();
        return;
    }
    streamSettled_ = true;
    DrawWhole(gpu, img, view, adjust);
    drawUpscaled();
}

bool Renderer::Beside(const GpuImage* gpu) const
{
    return std::any_of(beside_.begin(), beside_.end(), [&](const std::weak_ptr<GpuImage>& b) { return b.lock().get() == gpu; });
}

void Renderer::KeepBeside(const GpuImage* shown, const std::vector<GpuImagePtr>& images)
{
    if (beside_.empty() && images.empty()) return;
    for (const std::weak_ptr<GpuImage>& b : beside_) {
        const GpuImagePtr g = b.lock();
        if (!g || g.get() == shown || g == lastStreamed_.lock() || std::find(images.begin(), images.end(), g) != images.end()) continue;
        ReleaseStreamTiles(*g, FitLevel(*g, g->fitMost));
    }
    beside_.clear();
    for (const GpuImagePtr& g : images)
        if (g && g->streamed && g.get() != shown) beside_.push_back(g);
}

void Renderer::DrawBeside(GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust, const CurveTable* curve)
{
    const GamutFit fit = fit_;
    fit_ = FitOf(gpu, img);
    AdjustConstants noCurve;
    adjust = BindCurves(adjust, curve, noCurve);
    if (gpu.streamed) {
        const std::weak_ptr<GpuImage> shown = lastStreamed_;
        const bool pending = streamPending_, awaited = streamAwaited_;
        const double since = awaitedSince_;
        streamPending_ = streamAwaited_ = false;
        drawingBeside_ = true;
        DrawStreamed(gpu, img, view, adjust);
        drawingBeside_ = false;
        awaitedSince_ = since;
        lastStreamed_ = shown;
        streamPending_ |= pending;
        streamAwaited_ |= awaited;
        streamSettled_ = !streamPending_ && !streamAwaited_;
    } else {
        DrawWhole(gpu, img, view, adjust);
    }
    fit_ = fit;
}

const AdjustConstants* Renderer::BindCurves(const AdjustConstants* adjust, const CurveTable* curve, AdjustConstants& without)
{
    if (!adjust || adjust->curveBlocks == 0.0f) return adjust;
    if (ID3D11ShaderResourceView* srv = curve ? CurveSrv(*curve) : nullptr) {
        context_->PSSetShaderResources(10, 1, &srv);
        return adjust;
    }
    without = *adjust;
    without.curve = 0.0f;
    without.curveBlocks = 0.0f;
    for (float(&c)[3][4] : without.color) c[2][3] = 0.0f;
    return &without;
}

void Renderer::DrawOverview(GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust, const CurveTable* curve,
                            float left, float top, double zoom)
{
    context_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);  // (the overlay may have drawn since)
    const D3D11_VIEWPORT vp{0, 0, float(width_), float(height_), 0, 1};
    context_->RSSetViewports(1, &vp);
    ViewState v = view;
    v.zoom = zoom;
    v.originX = left;
    v.originY = top;
    v.grid = v.values = false;
    v.cfa = 0;
    if (v.filter == ZoomFilter::Nearest) v.filter = ZoomFilter::CatmullRom;  // (a picture this small is only noise without one)
    AdjustConstants noCurve;
    adjust = BindCurves(adjust, curve, noCurve);
    if (!gpu.streamed) {
        DrawWhole(gpu, img, v, adjust);
        return;
    }
    // The level whose scale leaves the zoom in (0.5, 1], or the finest of those that are always there.
    const int last = int(gpu.levels.size()) - 1;
    int pinned = last;
    while (pinned > 0 && gpu.levels[size_t(pinned) - 1].pinned) --pinned;
    const int want = v.zoom >= 1.0 ? 0 : int(std::floor(std::log2(1.0 / v.zoom)));
    DrawLevel(gpu, gpu.levels[size_t(std::clamp(want, pinned, last))], img, v, adjust, false);
}

void Renderer::DrawWhole(GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust)
{
    // A preview (reduced resolution or embedded) is drawn with its pixels scaled up; no grid/values on it.
    ViewState v = view;
    if (img.IsPreview()) {
        v.zoom *= img.scale;
        v.grid = v.values = false;
    }
    const size_t cols = gpu.tileSize ? (gpu.width + gpu.tileSize - 1) / gpu.tileSize : 1;
    TileGrid grid;
    grid.tiles = gpu.tiles.data();
    grid.cols = cols;
    grid.rows = cols ? gpu.tiles.size() / cols : 0;
    grid.tileSize = gpu.tileSize;
    grid.width = gpu.width;
    grid.height = gpu.height;
    grid.extentW = double(img.FullWidth()) / img.scale;  // a preview: the full image's size over its scale
    grid.extentH = double(img.FullHeight()) / img.scale;
    DrawTiles(grid, &gpu, img, v, adjust, gpu.rawBayer && img.IsRawBayer(), gpu.rawToneSrv.Get(), gpu.rawBayer);
}

// As an image of one tile, 4 times the image's size at a quarter of its zoom: the window, the adjustment, the colour
// management and the orientation are those of the image itself. Always smoothed: it has no pixels of the file to show.
void Renderer::DrawUpscaled(GpuTile& part, const GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust)
{
    ViewState v = view;
    v.zoom /= 4;
    v.grid = v.values = false;
    if (v.inFilter == ZoomFilter::Nearest) v.inFilter = ZoomFilter::CatmullRom;
    v.filter = v.inFilter;  // (below 400% it is drawn smaller than it is)
    AdjustConstants scaled;
    if (adjust) {  // its regions are in pixels of img
        scaled = *adjust;
        const float s = 4.0f * float(gpu.width) / float(std::max(1u, img.width));
        for (uint32_t i = 0; i < scaled.roiCount; ++i)
            for (float& e : scaled.rect[i]) e *= s;
        adjust = &scaled;
    }
    TileGrid grid;
    grid.tiles = &part;
    grid.cols = grid.rows = 1;
    grid.tileSize = std::max(part.w, part.h);
    grid.width = gpu.width * 4;
    grid.height = gpu.height * 4;
    grid.extentW = grid.width;
    grid.extentH = grid.height;
    grid.leastScale = 0.36f;  // (150 % is 3/8 of it)
    DrawTiles(grid, nullptr, img, v, adjust, false, nullptr, false);
}

bool Renderer::CopyPart(const GpuImage& gpu, const PixelRect& need, PixelRect& part, ComPtr<ID3D11Texture2D>& tex, std::string& err)
{
    tex.Reset();
    if (gpu.type != PixelType::U8 || gpu.rawBayer || !gpu.tileSize || !need.w || !need.h || !part.Holds(need) || part.x + part.w > gpu.width ||
        part.y + part.h > gpu.height) { err = "not a part of an 8-bit image"; return false; }
    if (gpu.streamed && (gpu.levels.empty() || gpu.levels[0].shift != 0)) { err = "no full resolution"; return false; }
    const std::vector<GpuTile>& tiles = gpu.streamed ? gpu.levels[0].tiles : gpu.tiles;
    const uint32_t ts = gpu.tileSize, cols = (gpu.width + ts - 1) / ts;
    // All tiles under a rectangle on the GPU.
    const auto there = [&](uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
        for (uint32_t r = y0 / ts; r <= (y1 - 1) / ts; ++r)
            for (uint32_t c = x0 / ts; c <= (x1 - 1) / ts; ++c)
                if (const size_t i = size_t(r) * cols + c; i >= tiles.size() || !tiles[i].tex) return false;
        return true;
    };
    const uint32_t nx1 = need.x + need.w, ny1 = need.y + need.h;
    if (!there(need.x, need.y, nx1, ny1)) { err = "not all of it is on the GPU yet"; return false; }
    // Above and below first, then the sides over the height that leaves.
    uint32_t x0 = part.x, y0 = part.y, x1 = part.x + part.w, y1 = part.y + part.h;
    if (y0 < need.y && !there(need.x, y0, nx1, need.y)) y0 = need.y / ts * ts;
    if (y1 > ny1 && !there(need.x, ny1, nx1, y1)) y1 = std::min(y1, (ny1 + ts - 1) / ts * ts);
    if (x0 < need.x && !there(x0, y0, need.x, y1)) x0 = there(need.x / ts * ts, y0, nx1, y1) ? need.x / ts * ts : need.x;
    if (x1 > nx1 && !there(nx1, y0, x1, y1)) x1 = std::min(x1, (nx1 + ts - 1) / ts * ts);
    part = {x0, y0, x1 - x0, y1 - y0};
    D3D11_TEXTURE2D_DESC td{}, of{};
    tiles[size_t(need.y / ts) * cols + need.x / ts].tex->GetDesc(&of);
    td.Width = part.w;
    td.Height = part.h;
    td.MipLevels = td.ArraySize = 1;
    td.Format = of.Format;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    ComPtr<IDXGIKeyedMutex> key;
    HRESULT hr = device_->CreateTexture2D(&td, nullptr, &tex);
    if (SUCCEEDED(hr)) hr = tex.As(&key);
    if (SUCCEEDED(hr)) hr = key->AcquireSync(0, 0);
    if (FAILED(hr)) { err = Format("a %ux%u texture failed (0x%08lX)", td.Width, td.Height, hr); return false; }
    for (uint32_t r = y0 / ts; r <= (y1 - 1) / ts; ++r)
        for (uint32_t c = x0 / ts; c <= (x1 - 1) / ts; ++c) {
            const GpuTile& t = tiles[size_t(r) * cols + c];
            const uint32_t ax = std::max(x0, t.x), ay = std::max(y0, t.y), bx = std::min(x1, t.x + t.w), by = std::min(y1, t.y + t.h);
            if (ax >= bx || ay >= by || !t.tex) continue;
            const D3D11_BOX box{ax - t.x, ay - t.y, 0, bx - t.x, by - t.y, 1};
            context_->CopySubresourceRegion(tex.Get(), 0, ax - x0, ay - y0, 0, t.tex.Get(), 0, &box);
        }
    key->ReleaseSync(1);
    context_->Flush();
    return true;
}

bool Renderer::OpenShared(ID3D11Texture2D* theirs, GpuTile& tile, std::string& err)
{
    ComPtr<IDXGIResource> res;
    ComPtr<IDXGIKeyedMutex> key;
    HANDLE handle = nullptr;
    HRESULT hr = theirs ? theirs->QueryInterface(IID_PPV_ARGS(&res)) : E_POINTER;
    if (SUCCEEDED(hr)) hr = res->GetSharedHandle(&handle);
    if (SUCCEEDED(hr)) hr = device_->OpenSharedResource(handle, IID_PPV_ARGS(&tile.tex));
    if (SUCCEEDED(hr)) hr = tile.tex.As(&key);
    if (SUCCEEDED(hr)) hr = key->AcquireSync(1, 0);  // (theirs is done with it)
    if (SUCCEEDED(hr) && hr != S_OK) hr = E_FAIL;    // WAIT_TIMEOUT, WAIT_ABANDONED
    if (SUCCEEDED(hr)) hr = device_->CreateShaderResourceView(tile.tex.Get(), nullptr, &tile.srv);
    if (FAILED(hr)) {
        err = Format("the result cannot be drawn (0x%08lX)", hr);
        tile = {};
        return false;
    }
    return true;
}

void Renderer::DrawTiles(const TileGrid& grid, GpuImage* mips, const Image& img, const ViewState& v,
                         const AdjustConstants* adjust, bool rawLevel, ID3D11ShaderResourceView* rawToneSrv, bool gpuIsRaw)
{
    if (v.values && v.zoom >= 8.0) EnsureGlyphAtlas();  // layout needs the real glyph aspect
    // Ctrl+5 / Ctrl+6 from 100% up: a Bayer mosaic as its sites, never blended. A camera RAW's tiles are
    // demosaiced here (rawLevel: raw.hlsl RawSite); a frame debayered on the CPU (FITS BAYERPAT) is read back
    // from its RGB (image.hlsl FrameSite), its pattern as red's phase in flag bits 28..29.
    const bool sitesOn = v.cfa != 0 && v.channelMode == 0 && v.zoom >= 0.999;
    const bool frameSites = sitesOn && !img.IsRawBayer() && img.BayerSites();
    const bool greySites = v.cfa == 2 && ((sitesOn && rawLevel) || frameSites);
    const TextLayout text = ComputeTextLayout(img, v.channelMode, v.zoom, (sitesOn && rawLevel) || frameSites);
    const bool showValues = v.values && text.visible && glyphSrv_;
    // Zoomed out, a linear or cubic kernel widened to the zoom resamples the image. Zoomed in, a kernel at its plain
    // width (4x4 for cubic) interpolates, or none (inFilter Nearest: pixels stay pixels, as with the grid and the
    // values). Exactly 100% is never filtered: pixels land on screen pixels (Mitchell-Netravali would soften them, and
    // the others only cost time). Below 50% the kernel reads the reduced level 2^-level, so the scale left for it is
    // in (0.5, 1] and it never spans more than 8 texels per axis (12 for Lanczos).
    const ZoomFilter filter = v.zoom > 1.0 ? v.inFilter : v.filter;
    const bool resample = !frameSites && filter != ZoomFilter::Nearest && v.zoom != 1.0;
    const uint32_t level = resample && mips ? uint32_t(std::max(0.0, std::floor(std::log2(1.0 / v.zoom)))) : 0;
    if (level > 0) EnsureMips(*mips, rawLevel ? img.raw.get() : nullptr);

    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->IASetInputLayout(nullptr);
    context_->VSSetShader(vs_.Get(), nullptr, 0);
    // A file with a brightness / contrast adjustment: pixels the resampling filter made take the image shader
    // compiled freely, one sample on one screen pixel the one with the exact formula (image.hlsl, PSMain); a
    // file without one the shader that has no such code at all. Each is made when it is first needed.
    ID3D11PixelShader* psStd = ps_.Get();
    if (adjust) {
        ComPtr<ID3D11PixelShader>& want = resample ? psAdjustFree_ : psAdjustExact_;
        const BYTE* code = resample ? g_PSImageAdjustFree : g_PSImageAdjustExact;
        if (!want) device_->CreatePixelShader(code, resample ? sizeof(g_PSImageAdjustFree) : sizeof(g_PSImageAdjustExact), nullptr, &want);
        if (want) psStd = want.Get();
    }
    // Shaded relief, the terrain map: of a gray view, by shaders of their own.
    const bool heights = (v.relief || v.colorMap == uint32_t(ColorMap::Terrain)) && !img.IsRawBayer() && !frameSites &&
                         (img.srcChannels <= 2 ? v.channelMode <= 1 : v.channelMode != 0 && !img.IsCmyk());
    bool reliefBound = false;
    if (heights) {
        const int k = !adjust ? 0 : resample ? 1 : 2;
        static const struct { const BYTE* code; size_t size; } kCode[3] = {{g_PSImageRelief, sizeof(g_PSImageRelief)},
            {g_PSImageReliefAdjustFree, sizeof(g_PSImageReliefAdjustFree)}, {g_PSImageReliefAdjustExact, sizeof(g_PSImageReliefAdjustExact)}};
        const double t0 = NowMs();
        const bool make = !psRelief_[k];
        if (make) device_->CreatePixelShader(kCode[k].code, kCode[k].size, nullptr, &psRelief_[k]);
        if (!reliefCb_) {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = sizeof(ReliefConstants);
            bd.Usage = D3D11_USAGE_DYNAMIC;
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            device_->CreateBuffer(&bd, nullptr, &reliefCb_);
        }
        if (make) Log("relief shader %d made in %.1f ms", k, NowMs() - t0);
        D3D11_MAPPED_SUBRESOURCE m;
        if (psRelief_[k] && reliefCb_ && SUCCEEDED(context_->Map(reliefCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            const ReliefConstants r = MakeReliefConstants(img, v, double(img.FullWidth()) / (grid.extentW > 0 ? grid.extentW : grid.width));
            std::memcpy(m.pData, &r, sizeof(r));
            context_->Unmap(reliefCb_.Get(), 0);
            context_->PSSetConstantBuffers(3, 1, reliefCb_.GetAddressOf());
            psStd = psRelief_[k].Get();
            reliefBound = true;
        }
    }
    ID3D11PixelShader* psRaw = nullptr;
    bool rawBound = false;
    if (rawLevel && img.IsRawBayer() && rawToneSrv) {
        ComPtr<ID3D11PixelShader>& want = !adjust ? psRaw_ : (resample ? psRawAdjustFree_ : psRawAdjustExact_);
        const BYTE* code = !adjust ? g_PSImageRaw : (resample ? g_PSImageRawAdjustFree : g_PSImageRawAdjustExact);
        const size_t codeSize = !adjust ? sizeof(g_PSImageRaw) : (resample ? sizeof(g_PSImageRawAdjustFree) : sizeof(g_PSImageRawAdjustExact));
        if (!want) device_->CreatePixelShader(code, codeSize, nullptr, &want);
        if (want && BindRawState(*img.raw, rawToneSrv)) {
            psRaw = want.Get();
            rawBound = true;
        }
    }
    ID3D11PixelShader* curPs = nullptr;
    context_->RSSetState(raster_.Get());
    ID3D11SamplerState* samplers[2] = {pointSampler_.Get(), linearSampler_.Get()};
    context_->PSSetSamplers(0, 2, samplers);
    context_->VSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    context_->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    // Written with every draw that uses it, so the shader never sees the previous image's adjustment.
    if (adjust && adjustCb_) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(context_->Map(adjustCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, adjust, sizeof(AdjustConstants));
            context_->Unmap(adjustCb_.Get(), 0);
        }
        context_->PSSetConstantBuffers(1, 1, adjustCb_.GetAddressOf());
    }

    // Anchor: an integer image coordinate near the viewport centre, computed in double precision. The view's
    // orientation maps image points to points of the image as shown (which originX / originY and the zoom place).
    const int orient = v.orientation;
    const double ew = grid.extentW > 0 ? grid.extentW : grid.width, eh = grid.extentH > 0 ? grid.extentH : grid.height;
    const auto toScreen = [&](double x, double y, double& sx, double& sy) {
        double dx, dy;
        ImageToOriented(orient, ew, eh, x, y, dx, dy);
        sx = v.originX + dx * v.zoom;
        sy = v.originY + dy * v.zoom;
    };
    double cx, cy;
    OrientedToImage(orient, ew, eh, (width_ * 0.5 - v.originX) / v.zoom, (height_ * 0.5 - v.originY) / v.zoom, cx, cy);
    const double ax = std::clamp(std::floor(cx), 0.0, double(grid.width));
    const double ay = std::clamp(std::floor(cy), 0.0, double(grid.height));
    double asx, asy;
    toScreen(ax, ay, asx, asy);
    Constants c{};
    c.viewport[0] = float(width_);
    c.viewport[1] = float(height_);
    c.anchorImage[0] = float(ax);
    c.anchorImage[1] = float(ay);
    c.anchorScreen[0] = float(asx);
    c.anchorScreen[1] = float(asy);
    c.zoom = float(v.zoom);
    c.texScale = img.type == PixelType::U8 ? 255.0f : img.type == PixelType::U16 ? 65535.0f : 1.0f;
    c.channels = img.channels;
    c.srcChannels = img.srcChannels;
    c.channelMode = v.channelMode;
    for (int i = 0; i < 4; ++i) {
        c.lo[i] = v.lo[i];
        float range = v.hi[i] - v.lo[i];
        c.invRange[i] = std::fabs(range) > 1e-20f ? 1.0f / range : 1e20f;
        c.mid[i] = i < 3 ? v.mid[i] : 0.5f;
    }
    if (greySites) {  // Ctrl+6: every site through one window, green's (a debayered frame's stretch is per colour)
        c.lo[0] = c.lo[2] = c.lo[1];
        c.invRange[0] = c.invRange[2] = c.invRange[1];
        c.mid[0] = c.mid[2] = c.mid[1];
    }
    c.flags = (v.grid && v.zoom >= 8.0 ? 1u : 0u) | (showValues ? 2u : 0u) | (resample ? 4u : 0u) | 8u | OrientationBits(orient) << 16 |
              (v.colorMap & 3u) << 19 | (greySites ? 1u << 27 : 0u);
    if (reliefBound && v.colorMap == uint32_t(ColorMap::Terrain)) c.flags |= 1u << 31;
    if (frameSites) c.flags |= 1u << 26 | uint32_t(img.cfa.find('R') & 3) << 28;
    if (img.alphaOnBackground) {  // a drawing: on the window's background, as on a page
        c.flags |= 1u << 23;
        std::memcpy(c.backColor, backSrgb_, sizeof(backSrgb_));
    }
    // Clipping warning: of a gray image or one channel shown alone, as the colour map (never of RGB).
    if (img.srcChannels <= 2 || v.channelMode != 0) {
        const float half = img.type == PixelType::F32 ? 0.0f : 0.5f;  // 250 is 249.999 after the texture's UNORM
        c.flags |= (v.clipHiOn ? 1u << 21 : 0u) | (v.clipLoOn ? 1u << 22 : 0u);
        c.clipHi = float(v.clipHi) - half;
        c.clipLo = float(v.clipLo) + half;
        const ColorMap map = v.colorMap < kColorMapCount ? ColorMap(v.colorMap) : ColorMap::Gray;
        ClipColor(map, false, c.clipLoColor);
        ClipColor(map, true, c.clipHiColor);
    }
    {
        // The colour map's variation (1s as it is; never of RGB: the shader uses it for a gray view alone).
        const MapShape shape = MapShapeOf(v.colorMap < kColorMapCount ? ColorMap(v.colorMap) : ColorMap::Gray, v.MapShapeNow());
        c.mapShape[0] = shape.exponent;
        c.mapShape[1] = shape.spread;
        c.mapShape[2] = shape.turns;
        c.mapShape[3] = shape.hueMiddle;
    }
    c.filter = filter == ZoomFilter::Linear ? 1u : filter == ZoomFilter::Lanczos ? 3u : 2u;
    // Catmull-Rom: B = 0, C = 1/2; Mitchell: B = C = 1/3; Bicubic: the one with a = -C = -3/4 (OpenCV's)
    c.cubicB = filter == ZoomFilter::Mitchell ? 1.0f / 3 : 0.0f;
    c.cubicC = filter == ZoomFilter::Mitchell ? 1.0f / 3 : filter == ZoomFilter::Bicubic ? 0.75f : 0.5f;
    std::memcpy(c.glyphBox, glyphBox_, sizeof(glyphBox_));
    c.textMode = text.mode;
    c.textHeight = text.height;
    c.glyphAspect = glyphAspect_;
    c.glyphLod = std::max(0.0f, std::log2(glyphBoxPx_ / std::max(1.0f, text.height)));
    c.alphaMax = float(img.NominalMax());
    c.gridMinZoom = 8.0f;
    // Colour management: the image's colours into the monitor's (flag 24), of a picture shown as one (not a channel
    // alone, nor the false colour of a gray image), but for an HDR one on an HDR display (Windows' to convert). An
    // HDR / BT.2020 image's table starts from BT.2020 (colorprofile.h): with its transform (not the raw signal, L).
    const bool falseColor = v.MapDrawn() && (img.srcChannels <= 2 || v.channelMode != 0);
    const bool convert = colorSrv_[0] && !output_.hdr && v.channelMode == 0 && !falseColor && (v.colorManage || !img.color.Managed());
    // PQ / HLG / BT.2020: tone-mapped / gamut-converted in the shader. Everything else keeps transfer 0 (as stored).
    const ColorTransform ct = v.colorManage ? MakeColorTransform(img, output_, convert) : ColorTransform{};
    std::memcpy(c.csc, ct.csc, sizeof(c.csc));
    c.transfer = uint32_t(ct.transfer);
    c.output = output_.hdr ? 1u : output_.wide ? 2u : 0u;
    c.refWhite = ct.refWhite;
    c.outScale = ct.outScale;
    c.srcPeakPq = ct.srcPeakPq;
    c.dstPeakPq = ct.dstPeakPq;
    c.toneMap = uint32_t(ct.toneMap);
    c.hlgGamma = ct.hlgGamma;
    c.uiScale = output_.ScRgb() ? output_.sdrWhiteNits / kScRgbUnit : 1.0f;
    if (output_.wide)
        for (int r = 0; r < 3; ++r) std::copy(wide_[r], wide_[r] + 3, c.wide[r]);
    c.tileStride = float(grid.tileSize);
    c.leastScale = grid.leastScale;
    c.imageSize[0] = float(grid.width);
    c.imageSize[1] = float(grid.height);
    c.fit[0] = ct.fit.low;
    c.fit[1] = ct.fit.high;
    c.fit[2] = c.fit[3] = 1;
    if (convert) {
        c.flags |= 1u << 24;
        if (colorConv_ && fit_.On()) {
            c.fit[2] = fit_.low;
            c.fit[3] = fit_.high;
            std::copy(colorConv_->luma, colorConv_->luma + 3, c.fitLuma);
        }
        ID3D11ShaderResourceView* color[3] = {colorSrv_[0].Get(), colorSrv_[1].Get(), colorSrv_[2].Get()};
        context_->PSSetShaderResources(11, 3, color);
    }
    // CMYK: the inks through their table (flag 30, t15); the window is on their light, K's the three colours' mean.
    ID3D11ShaderResourceView* cmykSrv = img.IsCmyk() ? CmykSrv(img.cmyk) : nullptr;
    if (cmykSrv) {
        c.flags |= 1u << 30;
        const float lo = (v.lo[0] + v.lo[1] + v.lo[2]) / 3, hi = (v.hi[0] + v.hi[1] + v.hi[2]) / 3;
        c.lo[3] = lo;
        c.invRange[3] = std::fabs(hi - lo) > 1e-20f ? 1.0f / (hi - lo) : 1e20f;
        c.mid[3] = (c.mid[0] + c.mid[1] + c.mid[2]) / 3;
        context_->PSSetShaderResources(15, 1, &cmykSrv);
    }
    const uint32_t baseFlags = c.flags;
    const size_t cols = grid.cols, rows = grid.rows, count = cols * rows;

    for (size_t i = 0; i < count; ++i) {
        GpuTile& t = grid.tiles[i];
        if (!t.srv) continue;  // a streamed tile that is not on the GPU
        double ax0, ay0, ax1, ay1;
        toScreen(t.x, t.y, ax0, ay0);
        toScreen(double(t.x) + t.w, double(t.y) + t.h, ax1, ay1);
        const double sx0 = std::min(ax0, ax1), sy0 = std::min(ay0, ay1), sx1 = std::max(ax0, ax1), sy1 = std::max(ay0, ay1);
        if (sx1 < 0 || sy1 < 0 || sx0 > width_ || sy0 > height_) continue;
        c.tileRect[0] = float(t.x);
        c.tileRect[1] = float(t.y);
        c.tileRect[2] = float(t.w);
        c.tileRect[3] = float(t.h);
        // A tile whose reduced levels are missing (or too few) falls back to the closest level it has.
        const uint32_t tileLevel = t.mipSrv ? std::min(level, t.mipLevels) : 0;
        const bool tileRaw = rawBound && tileLevel == 0;
        ID3D11PixelShader* wantPs = tileRaw ? psRaw : psStd;
        if (wantPs != curPs) {
            context_->PSSetShader(wantPs, nullptr, 0);
            curPs = wantPs;
        }
        c.channels = (gpuIsRaw && !tileRaw) ? 4u : img.channels;
        c.level = tileLevel > 0 ? tileLevel - 1 : 0;
        // On the full-resolution level the kernel reads on into the 8 neighbouring tiles (t2..t9, row by row,
        // the tile itself left out), so smooth zoom shows no seam where tiles meet. Reduced levels stop at the
        // tile edge (zoomed out below 50% a seam is under a screen pixel). Bayer tiles carry their own 3-px halo,
        // so they need no neighbour SRVs.
        ID3D11ShaderResourceView* srvs[10] = {tileLevel > 0 ? t.mipSrv.Get() : t.srv.Get(), glyphSrv_.Get()};
        const bool across = !tileRaw && (resample || reliefBound) && tileLevel == 0 && count > 1;
        uint32_t bound = 0;
        if (across) {
            const ptrdiff_t row = ptrdiff_t(i / cols), col = ptrdiff_t(i % cols);
            int k = 2;
            for (ptrdiff_t dy = -1; dy <= 1; ++dy)
                for (ptrdiff_t dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    const ptrdiff_t r = row + dy, cc = col + dx;
                    const bool inside = r >= 0 && cc >= 0 && size_t(r) < rows && size_t(cc) < cols;
                    srvs[k] = inside ? grid.tiles[size_t(r) * cols + size_t(cc)].srv.Get() : nullptr;
                    if (srvs[k]) bound |= 256u << (k - 2);
                    ++k;
                }
        }
        c.flags = baseFlags | (tileRaw ? (1u << 25) : 0u) | (tileRaw && sitesOn ? (1u << 26) : 0u) | (across ? 16u : 0u) | bound;
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(context_->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) continue;
        std::memcpy(m.pData, &c, sizeof(c));
        context_->Unmap(cb_.Get(), 0);
        context_->PSSetShaderResources(0, 10, srvs);
        context_->Draw(4, 0);
    }
    ID3D11ShaderResourceView* none[12] = {};
    context_->PSSetShaderResources(0, 10, none);
    if (convert) context_->PSSetShaderResources(11, 3, none);
    if (rawBound) context_->PSSetShaderResources(14, 1, none);
    if (cmykSrv) context_->PSSetShaderResources(15, 1, none);
}

void Renderer::DrawLevel(GpuImage& gpu, StreamLevel& l, const Image& img, const ViewState& view, const AdjustConstants* adjust, bool haveSource)
{
    ViewState v = view;
    const double s = double(uint64_t(1) << l.shift);
    v.zoom = view.zoom * s;
    if (l.shift) v.grid = v.values = false;
    AdjustConstants scaled;
    if (adjust && l.shift) {  // regions are pixels of the image
        scaled = *adjust;
        for (uint32_t i = 0; i < scaled.roiCount; ++i)
            for (int k = 0; k < 4; ++k) scaled.rect[i][k] = float(scaled.rect[i][k] / s);
        adjust = &scaled;
    }
    TileGrid grid;
    grid.tiles = l.tiles.data();
    grid.cols = l.cols;
    grid.rows = l.rows;
    grid.tileSize = gpu.tileSize;
    grid.width = l.width;
    grid.height = l.height;
    grid.extentW = gpu.width / s;
    grid.extentH = gpu.height / s;
    // Level 0 of a Bayer RAW is the mosaic itself (demosaiced as it is drawn); level 1 up is developed on the CPU.
    DrawTiles(grid, nullptr, img, v, adjust, haveSource && gpu.rawBayer && l.shift == 0, gpu.rawToneSrv.Get(), gpu.rawBayer);
}

// A streamed image: the level whose scale leaves the zoom in (0.5, 1] (as the reduced levels of a whole image do),
// drawn as an image of its own at zoom x 2^level. Its tiles under the window (and a few pixels beyond, which the
// kernel reads) are uploaded, nearest the centre first, for up to kStreamUploadMs a frame. Until all of them are
// there, the levels around it that are on the GPU are drawn first (the pinned one is complete): a coarser picture,
// never a hole. Tiles nothing drew this frame are dropped, least recently used first, beyond the budget.
// A level finer than the picture in memory (GpuImage::baseShift) comes from the file: its tiles are asked for, and drawn once
// they have been read (streamAwaited_), the finest level in memory meanwhile.
void Renderer::DrawStreamed(GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust)
{
    lastStreamed_ = gpu.weak_from_this();
    gpu.lastDrawn = frame_;
    // Levels 0 and 1 are read from the image the GpuImage was made from: without it, level 2 is the finest.
    const StreamLevel& own = gpu.levels[std::min(size_t(gpu.baseShift), gpu.levels.size() - 1)];
    const bool haveSource = img.width == own.width && img.height == own.height && img.channels == gpu.channels && img.type == gpu.type &&
                            img.pixels.data() && (gpu.fetch ? img.tiles != nullptr : !img.IsPreview());
    const Image* src = haveSource ? &img : nullptr;
    const int last = int(gpu.levels.size()) - 1;
    int pinned = last;
    while (pinned > 0 && gpu.levels[size_t(pinned) - 1].pinned) --pinned;
    int want = view.zoom >= 1.0 ? 0 : int(std::floor(std::log2(1.0 / view.zoom)));
    want = std::clamp(want, haveSource ? 0 : std::min(2, last), last);

    // A point of the window in pixels of a level 2^shift times smaller than the image, through the view's orientation.
    const auto windowToLevel = [&](uint32_t shift, double sx, double sy, double& x, double& y) {
        const double s = double(uint64_t(1) << shift), z = view.zoom * s;
        OrientedToImage(view.orientation, gpu.width / s, gpu.height / s, (sx - view.originX) / z, (sy - view.originY) / z, x, y);
    };
    // Tiles of level l under the window, widened by margin pixels of the level: false when none.
    struct Range { uint32_t c0, c1, r0, r1; };  // half-open
    const auto visible = [&](const StreamLevel& l, double margin, Range& out) {
        double ax, ay, bx, by;
        windowToLevel(l.shift, 0, 0, ax, ay);
        windowToLevel(l.shift, width_, height_, bx, by);
        const double x0 = std::min(ax, bx) - margin, x1 = std::max(ax, bx) + margin;
        const double y0 = std::min(ay, by) - margin, y1 = std::max(ay, by) + margin;
        if (x1 <= 0 || y1 <= 0 || x0 >= l.width || y0 >= l.height) return false;
        const double ts = gpu.tileSize;
        out.c0 = uint32_t(std::max(0.0, std::floor(x0 / ts)));
        out.r0 = uint32_t(std::max(0.0, std::floor(y0 / ts)));
        out.c1 = std::min(l.cols, uint32_t(std::ceil(std::min(x1, double(l.width)) / ts)));
        out.r1 = std::min(l.rows, uint32_t(std::ceil(std::min(y1, double(l.height)) / ts)));
        return out.c0 < out.c1 && out.r0 < out.r1;
    };
    const auto markUsed = [&](StreamLevel& l, const Range& r) {
        for (uint32_t y = r.r0; y < r.r1; ++y)
            for (uint32_t x = r.c0; x < r.c1; ++x) {
                GpuTile& t = l.tiles[size_t(y) * l.cols + x];
                if (t.srv) t.lastUse = frame_;
            }
    };

    // The wanted level: what is missing, nearest the centre first.
    StreamLevel& wl = gpu.levels[size_t(want)];
    Range need{};
    std::vector<size_t> missing;
    uint64_t keepBudget = streamBudget_.load(std::memory_order_relaxed);  // at least the pinned level + screen + ring
    if (drawingBeside_) keepBudget /= 4;
    const bool any = visible(wl, 5.0, need);
    const bool fromFile = gpu.fetch && wl.shift < gpu.baseShift;
    std::vector<TileFetcher::Key> asked;
    // Puts tile i of the wanted level on the GPU. 1: done, 0: being read from the file, -1: it cannot be.
    const auto put = [&](size_t i) {
        if (!fromFile) return UploadStreamTile(gpu, wl, i, src) ? 1 : -1;
        const TileFetcher::Key key{wl.shift, uint32_t(i % wl.cols), uint32_t(i / wl.cols)};
        bool lost = false;
        const ImagePtr px = gpu.fetch->Get(key, &lost);
        if (!px) {
            if (!lost) asked.push_back(key);
            return lost ? -1 : 0;
        }
        GpuTile& t = wl.tiles[i];
        HRESULT hr = S_OK;
        if (px->width != t.w || px->height != t.h || px->channels != gpu.channels || px->type != gpu.type ||
            !MakeTileTexture(device_.Get(), StreamLevelFormat(gpu, wl.shift), px->pixels.data(), UINT(px->RowBytes()), t.w, t.h, t, hr)) {
            Log("tile %u,%u of level %u not on the GPU (%ux%u, 0x%08lX)", key.col, key.row, key.shift, px->width, px->height, hr);
            return -1;
        }
        gpu.residentBytes += StreamTileVramBytes(gpu, wl.shift, t.w, t.h);
        return 1;
    };
    if (gpu.fetch) gpu.fetch->Told();
    if (any && !wl.pinned) {
        double cx, cy;
        windowToLevel(wl.shift, width_ * 0.5, height_ * 0.5, cx, cy);
        std::vector<std::pair<double, size_t>> order;
        for (uint32_t y = need.r0; y < need.r1; ++y)
            for (uint32_t x = need.c0; x < need.c1; ++x) {
                const size_t i = size_t(y) * wl.cols + x;
                const GpuTile& t = wl.tiles[i];
                if (t.srv) continue;
                const double dx = t.x + t.w * 0.5 - cx, dy = t.y + t.h * 0.5 - cy;
                order.emplace_back(dx * dx + dy * dy, i);
            }
        std::sort(order.begin(), order.end());
        const double t0 = NowMs() - streamSpentMs_;
        size_t uploaded = 0;
        bool failed = false, more = false;
        for (const auto& [d, i] : order) {
            // After a failure (out of video memory): draw what there is, try again on the next frame something asks for.
            if (failed || (uploaded && NowMs() - t0 > kStreamUploadMs)) {
                missing.push_back(i);
                more = true;
                continue;
            }
            const int r = put(i);
            if (r > 0) { ++uploaded; continue; }
            missing.push_back(i);
            if (r < 0 && !fromFile) failed = true;  // (one that cannot be read leaves the others)
        }
        streamSpentMs_ = NowMs() - t0;
        if (more && !failed) streamPending_ = true;
        streamAwaited_ = !asked.empty();
        if (uploaded && LogEnabled())
            Log("stream level %d: %zu tiles in %.1f ms, %zu to go, on the GPU %.1f MB (+ coarse %.1f MB), process %.1f MB", want,
                uploaded, NowMs() - t0, missing.size(), gpu.residentBytes / 1048576.0, gpu.pinnedBytes / 1048576.0,
                VideoMemoryUsage() / 1048576.0);
        markUsed(wl, need);
        // The ring: one more tile all around the screen, kept resident so a pan never waits for an upload when a tile
        // edge crosses the window. It is uploaded once everything on screen is there, nearest the centre first and at
        // most kRingPerFrame tiles a frame (several at once would be a hitch of their own). Tiles of it are not held to the
        // budget: it is the most that is kept beyond screen + ring, and what is not drawn this frame goes first.
        const Range ring{need.c0 ? need.c0 - 1 : 0, std::min(wl.cols, need.c1 + 1), need.r0 ? need.r0 - 1 : 0, std::min(wl.rows, need.r1 + 1)};
        markUsed(wl, ring);
        if (missing.empty() || fromFile) {
            const uint64_t tileBytes = StreamTileVramBytes(gpu, wl.shift, gpu.tileSize, gpu.tileSize);
            // Beyond screen + ring, one more row and column are kept (the ones a pan has just left): without them a
            // drag back and forth over a tile edge dropped a column of tiles and sent it again at every crossing
            // (#9: 0.8 GB of tiles in a 6 s drag in a 2800x1700 window, where screen + ring is more than the budget).
            const uint64_t ringW = ring.c1 - ring.c0, ringH = ring.r1 - ring.r0;
            keepBudget = std::max(keepBudget, gpu.pinnedBytes + (ringW * ringH + ringW + ringH + 1) * tileBytes);
            std::vector<std::pair<double, size_t>> ringOrder;
            for (uint32_t y = ring.r0; y < ring.r1; ++y)
                for (uint32_t x = ring.c0; x < ring.c1; ++x) {
                    const size_t i = size_t(y) * wl.cols + x;
                    const GpuTile& t = wl.tiles[i];
                    if (t.srv) continue;
                    const double dx = t.x + t.w * 0.5 - cx, dy = t.y + t.h * 0.5 - cy;
                    ringOrder.emplace_back(dx * dx + dy * dy, i);
                }
            std::sort(ringOrder.begin(), ringOrder.end());
            size_t done = 0;
            for (const auto& [d, i] : ringOrder) {
                if (done == kRingPerFrame) { streamPending_ = true; break; }
                const int r = missing.empty() ? put(i) : 0;
                if (!r) {  // (from the file: asked for after those on screen, and taken when they are all there)
                    if (!missing.empty()) asked.push_back({wl.shift, uint32_t(i % wl.cols), uint32_t(i / wl.cols)});
                    continue;
                }
                if (r < 0 && fromFile) continue;
                if (r < 0) break;
                wl.tiles[i].lastUse = frame_;
                ++done;
            }
            if (done && LogEnabled())
                Log("stream ring: %zu tiles, %zu to go, on the GPU %.1f MB (+ coarse %.1f MB, keep %.1f MB)", done, ringOrder.size() - done,
                    gpu.residentBytes / 1048576.0, gpu.pinnedBytes / 1048576.0, keepBudget / 1048576.0);
        }
    }

    if (gpu.fetch) gpu.fetch->Want(asked);
    if (!fromFile || missing.empty()) {
        if (awaitedSince_ && fromFile) Log("tiles from the file: all on screen after %.0f ms (level %d)", NowMs() - awaitedSince_, want);
        awaitedSince_ = 0;
    } else if (!awaitedSince_) {
        awaitedSince_ = NowMs();
    }
    // While the file is read: the level in memory under the window, where nothing finer is drawn yet (a tile or a few).
    if (fromFile && !missing.empty() && haveSource) {
        StreamLevel& bl = gpu.levels[gpu.baseShift];
        Range r;
        if (!bl.pinned && visible(bl, 0.0, r)) {
            const double t0 = NowMs();
            for (uint32_t y = r.r0; y < r.r1; ++y)
                for (uint32_t x = r.c0; x < r.c1; ++x) {
                    const size_t i = size_t(y) * bl.cols + x;
                    if (!bl.tiles[i].srv && NowMs() - t0 < kStreamUploadMs) UploadStreamTile(gpu, bl, i, src);
                }
        }
    }

    const auto draw = [&](StreamLevel& l) { DrawLevel(gpu, l, img, view, adjust, haveSource); };
    if (!missing.empty()) {
        // Coarse to fine: the pinned level (whole), the levels between it and the wanted one, then the next finer
        // level (zooming out, its tiles are still there): each where its tiles are on the GPU.
        for (int l = std::max(pinned, want + 1); l > want; --l) {
            Range r;
            if (!visible(gpu.levels[size_t(l)], 0.0, r)) continue;
            markUsed(gpu.levels[size_t(l)], r);
            draw(gpu.levels[size_t(l)]);
        }
        if (want > 0) {
            Range r;
            if (visible(gpu.levels[size_t(want) - 1], 0.0, r)) {
                markUsed(gpu.levels[size_t(want) - 1], r);
                draw(gpu.levels[size_t(want) - 1]);
            }
        }
    }
    draw(wl);

    // Over the budget: tiles no draw needed this frame go, least recently used first.
    const uint64_t budget = keepBudget;
    if (gpu.pinnedBytes + gpu.residentBytes > budget) {
        struct OldTile {
            uint64_t use;
            GpuTile* tile;
            uint32_t shift;
        };
        std::vector<OldTile> old;
        for (StreamLevel& l : gpu.levels)
            if (!l.pinned)
                for (GpuTile& t : l.tiles)
                    if (t.srv && t.lastUse != frame_) old.push_back({t.lastUse, &t, l.shift});
        std::sort(old.begin(), old.end(), [](const OldTile& a, const OldTile& b) { return a.use < b.use; });
        for (const OldTile& o : old) {
            if (gpu.pinnedBytes + gpu.residentBytes <= budget) break;
            o.tile->srv.Reset();
            o.tile->tex.Reset();
            gpu.residentBytes -= StreamTileVramBytes(gpu, o.shift, o.tile->w, o.tile->h);
        }
    }
}

bool Renderer::CaptureBackBuffer(std::vector<uint8_t>& rgb, UINT& w, UINT& h, std::vector<float>* scRgb)
{
    ComPtr<ID3D11Texture2D> back;
    if (!swapChain_ || FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
    D3D11_TEXTURE2D_DESC d;
    back->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device_->CreateTexture2D(&d, nullptr, &staging))) return false;
    context_->CopyResource(staging.Get(), back.Get());
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    w = d.Width;
    h = d.Height;
    rgb.resize(size_t(w) * h * 3);
    if (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        auto half = [](uint16_t v) {
            const uint32_t sign = uint32_t(v & 0x8000) << 16, e = (v >> 10) & 0x1F, m = v & 0x3FF;
            float f;
            if (e == 0) f = std::ldexp(float(m), -24);
            else if (e == 31) f = m ? NAN : INFINITY;
            else f = std::ldexp(float(m | 0x400), int(e) - 25);
            return sign ? -f : f;
        };
        const float inv = kScRgbUnit / std::max(output_.sdrWhiteNits, 1.0f);
        if (scRgb) scRgb->resize(size_t(w) * h * 3);
        for (UINT y = 0; y < h; ++y) {
            const uint16_t* s = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch);
            for (UINT x = 0; x < w; ++x)
                for (int c = 0; c < 3; ++c) {
                    const float v = half(s[x * 4 + c]);
                    const size_t i = (size_t(y) * w + x) * 3 + c;
                    if (scRgb) (*scRgb)[i] = v;
                    rgb[i] = uint8_t(std::clamp(LinearToSrgb(std::clamp(v * inv, 0.0f, 1.0f)), 0.0f, 1.0f) * 255.0f + 0.5f);
                }
        }
        context_->Unmap(staging.Get(), 0);
        return true;
    }
    for (UINT y = 0; y < h; ++y) {
        const uint8_t* s = static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch;
        uint8_t* o = rgb.data() + size_t(y) * w * 3;
        for (UINT x = 0; x < w; ++x) { o[x * 3] = s[x * 4 + 2]; o[x * 3 + 1] = s[x * 4 + 1]; o[x * 3 + 2] = s[x * 4]; }
    }
    context_->Unmap(staging.Get(), 0);
    return true;
}

bool Renderer::RenderView(GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust, const CurveTable* curve,
                          const std::shared_ptr<const ColorConversion>& conv, UINT x, UINT y, UINT w, UINT h, std::vector<uint8_t>& rgb,
                          bool& partial, const std::function<void()>& more)
{
    partial = false;
    if (!device_ || !rtv_ || !w || !h || x + w > width_ || y + h > height_) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width_;  // the window's: the view's origin and zoom place the image in it as on screen
    td.Height = height_;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;  // the SDR swap chain's
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &target)) || FAILED(device_->CreateRenderTargetView(target.Get(), nullptr, &rtv)))
        return false;
    td.Width = w;
    td.Height = h;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &staging))) return false;
    // For this one draw: SDR, and conv's colour table in place of the window's.
    const OutputInfo output = output_;
    const std::shared_ptr<const ColorConversion> windowConv = colorConv_;
    ComPtr<ID3D11ShaderResourceView> windowSrv[std::size(colorSrv_)];
    for (size_t i = 0; i < std::size(colorSrv_); ++i) windowSrv[i] = std::move(colorSrv_[i]);
    const bool pending = streamPending_, awaited = streamAwaited_;
    output_.hdr = output_.wide = false;
    colorConv_.reset();
    if (conv) SetColorConversion(conv);
    const float clear[4] = {backSrgb_[0], backSrgb_[1], backSrgb_[2], 1};
    drawRtv_ = rtv.Get();
    context_->OMSetRenderTargets(1, &drawRtv_, nullptr);
    context_->ClearRenderTargetView(rtv.Get(), clear);
    const D3D11_VIEWPORT vp{0, 0, float(width_), float(height_), 0, 1};
    context_->RSSetViewports(1, &vp);
    DrawImage(gpu, img, view, adjust, curve);
    if (more) more();
    partial = streamPending_ || streamAwaited_;
    drawRtv_ = nullptr;
    context_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
    output_ = output;
    colorConv_ = windowConv;
    for (size_t i = 0; i < std::size(colorSrv_); ++i) colorSrv_[i] = std::move(windowSrv[i]);
    streamPending_ = pending;
    streamAwaited_ = awaited;
    const D3D11_BOX box{x, y, 0, x + w, y + h, 1};
    context_->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, target.Get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    rgb.resize(size_t(w) * h * 3);
    for (UINT row = 0; row < h; ++row) {
        const uint8_t* s = static_cast<const uint8_t*>(m.pData) + size_t(row) * m.RowPitch;
        uint8_t* o = rgb.data() + size_t(row) * w * 3;
        for (UINT i = 0; i < w; ++i) { o[i * 3] = s[i * 4 + 2]; o[i * 3 + 1] = s[i * 4 + 1]; o[i * 3 + 2] = s[i * 4]; }
    }
    context_->Unmap(staging.Get(), 0);
    return true;
}

void Renderer::WaitForFrame()
{
    if (!frameWait_) return;
    if (!frameWaited_) frameLate_ = WaitForSingleObjectEx(frameWait_, frameLate_ ? 0 : kFrameWaitMs, FALSE) != WAIT_OBJECT_0;
    frameWaited_ = false;
}

namespace {
ComPtr<ID3D11Texture2D> BackTexture(ID3D11RenderTargetView* rtv)
{
    ComPtr<ID3D11Resource> res;
    ComPtr<ID3D11Texture2D> tex;
    if (rtv) rtv->GetResource(&res);
    if (res) res.As(&tex);
    return tex;
}
bool SameShape(ID3D11Texture2D* a, ID3D11Texture2D* b)
{
    D3D11_TEXTURE2D_DESC da{}, db{};
    a->GetDesc(&da);
    b->GetDesc(&db);
    return da.Width == db.Width && da.Height == db.Height && da.Format == db.Format;
}
} // namespace

bool Renderer::SaveLayer()
{
    const ComPtr<ID3D11Texture2D> back = BackTexture(rtv_.Get());
    if (!back) return false;
    if (layer_ && !SameShape(layer_.Get(), back.Get())) layer_.Reset();
    if (!layer_) {
        D3D11_TEXTURE2D_DESC d{};
        back->GetDesc(&d);
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.SampleDesc = {1, 0};
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        d.CPUAccessFlags = 0;
        d.MiscFlags = 0;
        if (FAILED(device_->CreateTexture2D(&d, nullptr, &layer_))) return false;
    }
    context_->CopyResource(layer_.Get(), back.Get());
    return true;
}

bool Renderer::RestoreLayer()
{
    const ComPtr<ID3D11Texture2D> back = BackTexture(rtv_.Get());
    if (!layer_ || !back || !SameShape(layer_.Get(), back.Get())) return false;
    context_->CopyResource(back.Get(), layer_.Get());
    return true;
}

void Renderer::Present()
{
    if (!swapChain_ || deviceLost_) return;
    const HRESULT hr = swapChain_->Present(1, 0);
    if (hr == DXGI_STATUS_OCCLUDED) frameLate_ = frameWait_ != nullptr;  // not composed: nothing to wait for
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        deviceLost_ = true;
        frameLate_ = frameWait_ != nullptr;  // no frame is waited for any more
        Log("Present -> 0x%08lX: device lost (reason 0x%08lX)", hr, HRESULT(device_->GetDeviceRemovedReason()));
        return;
    }
    if (hr != S_OK) Log("Present -> 0x%08lX", hr);  // e.g. DXGI_STATUS_OCCLUDED
}

// ---------------------------------------------------------------------------------------------- brightness / contrast
std::string Renderer::D3dMessages() const
{
    ComPtr<ID3D11InfoQueue> queue;
    if (!D3dDebug() || FAILED(device_->QueryInterface(IID_PPV_ARGS(&queue)))) return {};
    std::string s;
    const UINT64 n = queue->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (UINT64 i = n > 6 ? n - 6 : 0; i < n; ++i) {
        SIZE_T size = 0;
        queue->GetMessage(i, nullptr, &size);
        std::vector<uint8_t> buf(size);
        auto* msg = reinterpret_cast<D3D11_MESSAGE*>(buf.data());
        if (SUCCEEDED(queue->GetMessage(i, msg, &size))) s += std::string(msg->pDescription) + " | ";
    }
    return s;
}

ID3D11ShaderResourceView* Renderer::CurveSrv(const CurveTable& t)
{
    const uint32_t blocks = std::min(t.blocks, kCurveBlocks);
    if (!blocks) return nullptr;
    const size_t bytes = size_t(blocks) * sizeof(CurveBlock);  // only the blocks in use go up
    if (!curveSrv_) {
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = UINT(sizeof(CurveBlock) * kCurveBlocks);
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device_->CreateBuffer(&bd, nullptr, &curveBuf_))) return nullptr;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        sd.Buffer.FirstElement = 0;
        sd.Buffer.NumElements = (kCurveSteps + 1) * kCurveBlocks;
        if (FAILED(device_->CreateShaderResourceView(curveBuf_.Get(), &sd, &curveSrv_))) {
            curveBuf_.Reset();
            return nullptr;
        }
        curveLast_ = std::make_unique<CurveTable>();
        curveLast_->blocks = 0;
    }
    if (curveLast_->blocks != blocks || std::memcmp(curveLast_->v, t.v, bytes) != 0) {
        const D3D11_BOX box{0, 0, 0, UINT(bytes), 1, 1};
        context_->UpdateSubresource(curveBuf_.Get(), 0, &box, t.v, 0, 0);
        std::memcpy(curveLast_->v, t.v, bytes);
        curveLast_->blocks = blocks;
    }
    return curveSrv_.Get();
}

namespace {
struct alignas(16) HistConstants {
    uint32_t grid[4];   // first sample in the tile x, y; samples across, down
    uint32_t step[4];   // step, channels (1 or 3)
    float scale[4];     // texture value -> 0..1 of the nominal range
};
static_assert(sizeof(HistConstants) == 48, "constant buffer layout must match hist_cs.hlsl");
}  // namespace

bool Renderer::Histogram(GpuImage& gpu, const Image& img, const int* rect, uint32_t bins[768], std::string& err)
{
    std::fill(bins, bins + 768, 0u);
    err.clear();
    if (featureLevel_ < D3D_FEATURE_LEVEL_11_0 || !device_) { err = "no compute shaders"; return false; }
    if (img.IsCmyk()) { err = "CMYK: the light of the inks, counted on the CPU"; return false; }  // SampleHistogram
    if (!histCs_) {
        if (FAILED(device_->CreateComputeShader(g_CSHist, sizeof(g_CSHist), nullptr, &histCs_))) { err = "histogram shader failed"; return false; }
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(HistConstants);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        bool ok = SUCCEEDED(device_->CreateBuffer(&bd, nullptr, &histCb_));
        bd = {};
        bd.ByteWidth = 768 * 4;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        ok = ok && SUCCEEDED(device_->CreateBuffer(&bd, nullptr, &histBins_));
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_TYPELESS;
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.NumElements = 768;
        ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        ok = ok && SUCCEEDED(device_->CreateUnorderedAccessView(histBins_.Get(), &ud, &histUav_));
        bd = {};
        bd.ByteWidth = 768 * 4;
        bd.Usage = D3D11_USAGE_STAGING;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ok = ok && SUCCEEDED(device_->CreateBuffer(&bd, nullptr, &histStaging_));
        if (!ok) {
            histCs_.Reset();
            err = "histogram buffers failed";
            return false;
        }
    }
    // The tiles to sample: the image's own, or the finest level a streamed image always keeps on the GPU.
    // With rect, only its pixels (scaled to that level: its start rounded down, its end up).
    std::vector<GpuTile>* tiles = &gpu.tiles;
    uint32_t lw = gpu.width, lh = gpu.height, shift = 0;
    if (gpu.streamed) {
        const StreamLevel* best = nullptr;
        for (const StreamLevel& l : gpu.levels)
            if (l.pinned && (!best || l.shift < best->shift)) best = &l;
        if (!best) { err = "no level on the GPU"; return false; }
        tiles = const_cast<std::vector<GpuTile>*>(&best->tiles);
        lw = best->width;
        lh = best->height;
        shift = best->shift;
    } else if (gpu.rawBayer) {
        // A Bayer mosaic holds one colour per pixel: the histogram is of its first reduced level, developed (RGBA16).
        if (!img.IsRawBayer()) { err = "the RAW's parameters are missing"; return false; }
        EnsureMips(gpu, img.raw.get());
        shift = 1;
        lw = std::max(1u, gpu.width / 2);
        lh = std::max(1u, gpu.height / 2);
    }
    const bool rawTiles = !gpu.streamed && gpu.rawBayer;
    uint32_t r0 = 0, r1 = 0, r2 = lw, r3 = lh;
    if (rect) {
        const auto lo = [&](int v, uint32_t n) { return std::min(uint32_t(std::max(v, 0)) >> shift, n); };
        const auto hi = [&](int v, uint32_t n) { return std::min((uint32_t(std::max(v, 0)) + (1u << shift) - 1u) >> shift, n); };
        r0 = lo(rect[0], lw);
        r1 = lo(rect[1], lh);
        r2 = hi(rect[2], lw);
        r3 = hi(rect[3], lh);
        if (r2 <= r0 || r3 <= r1) { err = "empty rectangle"; return false; }
    }
    const uint64_t pixels = uint64_t(r2 - r0) * (r3 - r1);
    const uint32_t step = std::max(1u, uint32_t(std::ceil(std::sqrt(double(pixels) / 262144.0))));
    HistConstants c{};
    c.step[0] = step;
    c.step[1] = img.srcChannels >= 3 ? 3u : 1u;
    const double texScale = img.type == PixelType::U8 ? 255.0 : img.type == PixelType::U16 ? 65535.0 : 1.0;
    c.scale[0] = float(texScale / AdjustMax(img));  // the curves' 0..1 (a float image in ADU: its own top)
    const UINT zero[4] = {};
    std::lock_guard compute(computeMutex_);
    context_->ClearUnorderedAccessViewUint(histUav_.Get(), zero);
    context_->CSSetShader(histCs_.Get(), nullptr, 0);
    context_->CSSetConstantBuffers(0, 1, histCb_.GetAddressOf());
    context_->CSSetUnorderedAccessViews(0, 1, histUav_.GetAddressOf(), nullptr);
    uint32_t dispatched = 0;
    for (const GpuTile& t : *tiles) {
        // A Bayer tile's texture is its mosaic with a border; what is sampled is its reduced level, a quarter of the tile.
        ID3D11ShaderResourceView* srv = t.srv.Get();
        uint32_t tx = t.x, ty = t.y, tw = t.w, th = t.h;
        if (rawTiles) {
            srv = t.mipSrv.Get();
            if (!srv) continue;
            tx /= 2;
            ty /= 2;
            tw = std::max(1u, tw / 2);
            th = std::max(1u, th / 2);
        }
        if (!srv) continue;
        // The samples at whole multiples of step from the rectangle's corner that lie in this tile.
        const uint32_t ax0 = std::max(tx, r0), ay0 = std::max(ty, r1), ax1 = std::min(tx + tw, r2), ay1 = std::min(ty + th, r3);
        if (ax0 >= ax1 || ay0 >= ay1) continue;
        const uint32_t fx = r0 + (ax0 - r0 + step - 1) / step * step, fy = r1 + (ay0 - r1 + step - 1) / step * step;
        if (fx >= ax1 || fy >= ay1) continue;
        c.grid[0] = fx - tx;
        c.grid[1] = fy - ty;
        c.grid[2] = (ax1 - fx + step - 1) / step;
        c.grid[3] = (ay1 - fy + step - 1) / step;
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(context_->Map(histCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) break;
        std::memcpy(m.pData, &c, sizeof(c));
        context_->Unmap(histCb_.Get(), 0);
        context_->CSSetShaderResources(0, 1, &srv);
        context_->Dispatch((c.grid[2] + 15) / 16, (c.grid[3] + 15) / 16, 1);
        ++dispatched;
    }
    ID3D11ShaderResourceView* noSrv = nullptr;
    ID3D11UnorderedAccessView* noUav = nullptr;
    context_->CSSetShaderResources(0, 1, &noSrv);
    context_->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    context_->CSSetShader(nullptr, nullptr, 0);
    if (!dispatched) { err = "no tile on the GPU"; return false; }
    context_->CopyResource(histStaging_.Get(), histBins_.Get());
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(context_->Map(histStaging_.Get(), 0, D3D11_MAP_READ, 0, &m))) { err = "histogram read-back failed"; return false; }
    std::memcpy(bins, m.pData, 768 * 4);
    context_->Unmap(histStaging_.Get(), 0);
    return true;
}

namespace {
struct alignas(16) CountConstants {
    uint32_t tile[4];   // tile width, height; channels counted; bins
    uint32_t count[4];  // thread groups across the tile; copies of the bins
    float scale[4];     // texture value (UNORM) -> code
};
static_assert(sizeof(CountConstants) == 48, "constant buffer layout must match stats_cs.hlsl");
constexpr uint32_t kCountCopies = 16;                     // copies of the bins (stats_cs.hlsl)
constexpr uint32_t kCountMost = 3 * 65536;                // channels x bins at most
constexpr double kCountWaitMs = 5000;                     // a count the GPU has not finished by then: on the CPU instead
}  // namespace

bool Renderer::CountValues(const GpuImage& gpu, uint32_t channels, std::vector<uint32_t>& counts, std::string& err)
{
    err.clear();
    if (!device_ || !multithread_ || featureLevel_ < D3D_FEATURE_LEVEL_11_0) { err = "no compute shaders"; return false; }
    if (gpu.type == PixelType::F32) { err = "a float image"; return false; }
    if (gpu.streamed || gpu.tiles.empty()) { err = "not all of it is on the GPU"; return false; }
    if (channels != 1 && channels != 3) { err = "not 1 or 3 channels"; return false; }
    for (const GpuTile& t : gpu.tiles)
        if (!t.srv) { err = "a tile is missing"; return false; }
    const uint32_t bins = gpu.type == PixelType::U8 ? 256 : 65536, n = channels * bins;
    std::lock_guard one(countMutex_);
    if (!countCs_) {
        bool ok = SUCCEEDED(device_->CreateComputeShader(g_CSStatsCount, sizeof(g_CSStatsCount), nullptr, &countCs_)) &&
                  SUCCEEDED(device_->CreateComputeShader(g_CSStatsSum, sizeof(g_CSStatsSum), nullptr, &countSumCs_));
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(CountConstants);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ok = ok && SUCCEEDED(device_->CreateBuffer(&bd, nullptr, &countCb_));
        const auto rawBuffer = [&](UINT words, ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11UnorderedAccessView>& uav) {
            D3D11_BUFFER_DESC d{};
            d.ByteWidth = words * 4;
            d.Usage = D3D11_USAGE_DEFAULT;
            d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
            ud.Format = DXGI_FORMAT_R32_TYPELESS;
            ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            ud.Buffer.NumElements = words;
            ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
            return SUCCEEDED(device_->CreateBuffer(&d, nullptr, &buf)) && SUCCEEDED(device_->CreateUnorderedAccessView(buf.Get(), &ud, &uav));
        };
        ok = ok && rawBuffer(kCountCopies * kCountMost, countCopies_, countCopiesUav_) && rawBuffer(kCountMost, countSum_, countSumUav_);
        bd = {};
        bd.ByteWidth = kCountMost * 4;
        bd.Usage = D3D11_USAGE_STAGING;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ok = ok && SUCCEEDED(device_->CreateBuffer(&bd, nullptr, &countStaging_));
        if (!ok) {
            countCs_.Reset();
            err = "count shaders or buffers failed";
            return false;
        }
        // A fence to wait on (Windows 10 1703 and a WDDM 2 driver), else the read-back is polled.
        ComPtr<ID3D11Device5> device5;
        if (SUCCEEDED(device_.As(&device5)) && SUCCEEDED(context_.As(&countContext4_)) &&
            SUCCEEDED(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&countFence_)))) {
            countEvent_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
            if (!countEvent_) countFence_.Reset();
        }
    }
    {
        std::lock_guard compute(computeMutex_);
        CountConstants c{};
        c.tile[2] = channels;
        c.tile[3] = bins;
        c.count[1] = kCountCopies;
        c.scale[0] = gpu.type == PixelType::U8 ? 255.0f : 65535.0f;
        const auto constants = [&]() {
            D3D11_MAPPED_SUBRESOURCE m;
            if (FAILED(context_->Map(countCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
            std::memcpy(m.pData, &c, sizeof(c));
            context_->Unmap(countCb_.Get(), 0);
            return true;
        };
        const UINT zero[4] = {};
        context_->ClearUnorderedAccessViewUint(countCopiesUav_.Get(), zero);
        context_->CSSetShader(countCs_.Get(), nullptr, 0);
        context_->CSSetConstantBuffers(0, 1, countCb_.GetAddressOf());
        ID3D11UnorderedAccessView* uavs[2] = {countCopiesUav_.Get(), countSumUav_.Get()};
        context_->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
        bool ok = true;
        for (const GpuTile& t : gpu.tiles) {
            c.tile[0] = t.w;
            c.tile[1] = t.h;
            c.count[0] = (t.w + 15) / 16;
            if (!(ok = constants())) break;
            ID3D11ShaderResourceView* srv = t.srv.Get();
            context_->CSSetShaderResources(0, 1, &srv);
            context_->Dispatch((t.w + 15) / 16, (t.h + 15) / 16, 1);
        }
        ID3D11ShaderResourceView* noSrv = nullptr;
        context_->CSSetShaderResources(0, 1, &noSrv);
        if (ok && (ok = constants())) {
            context_->CSSetShader(countSumCs_.Get(), nullptr, 0);
            context_->Dispatch((n + 255) / 256, 1, 1);
        }
        ID3D11UnorderedAccessView* noUav[2] = {};
        context_->CSSetUnorderedAccessViews(0, 2, noUav, nullptr);
        context_->CSSetShader(nullptr, nullptr, 0);
        if (!ok) { err = "constant buffer failed"; return false; }
        D3D11_BOX box{0, 0, 0, n * 4, 1, 1};
        context_->CopySubresourceRegion(countStaging_.Get(), 0, 0, 0, 0, countSum_.Get(), 0, &box);
        if (countFence_) countContext4_->Signal(countFence_.Get(), ++countFenceValue_);
        context_->Flush();  // to the GPU now: nothing else may flush the context for a while (an idle window)
    }
    // Read once the GPU is done, the context taken only to look: the UI thread draws meanwhile. Woken by the fence
    // when there is one; else looked at every timer tick (1 to 15.6 ms).
    const double t0 = NowMs();
    bool done = false;
    if (countFence_) {
        if (countFence_->GetCompletedValue() < countFenceValue_ &&
            SUCCEEDED(countFence_->SetEventOnCompletion(countFenceValue_, countEvent_.get())))
            WaitForSingleObject(countEvent_.get(), DWORD(kCountWaitMs));
        done = countFence_->GetCompletedValue() >= countFenceValue_;
    }
    for (;;) {
        D3D11_MAPPED_SUBRESOURCE m{};
        // Done: a plain map, which returns at once (one that must not wait may still say the GPU is busy, the
        // runtime not having seen the fence yet). Never a map that waits on the GPU: it would hold the context's
        // lock, and the frame, meanwhile.
        const HRESULT hr = context_->Map(countStaging_.Get(), 0, D3D11_MAP_READ, done ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == S_OK) {
            const uint32_t* p = static_cast<const uint32_t*>(m.pData);
            counts.assign(p, p + n);
            context_->Unmap(countStaging_.Get(), 0);
            return true;
        }
        if (hr != DXGI_ERROR_WAS_STILL_DRAWING) { err = Format("read-back failed (0x%08lX)", hr); return false; }
        if (NowMs() - t0 > kCountWaitMs) { err = "the GPU did not finish"; return false; }
        Sleep(1);
    }
}

bool Renderer::EnsureCompute()
{
    if (adjustCs_) return true;
    if (featureLevel_ < D3D_FEATURE_LEVEL_11_0) return false;  // no compute shaders: the CPU reference does it
    if (FAILED(device_->CreateComputeShader(g_CSAdjust, sizeof(g_CSAdjust), nullptr, &adjustCs_))) return false;
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(ApplyConstants);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&bd, nullptr, &adjustCsCb_))) adjustCs_.Reset();
    return adjustCs_ && adjustCsCb_;
}

bool Renderer::ApplyAdjust(GpuImage& gpu, const Image& img, const AdjustConstants& adjust, const CurveTable* curve, uint32_t x, uint32_t y,
                           uint32_t w, uint32_t h, GpuPlanes& planes, std::string& err)
{
    err.clear();
    // A Bayer mosaic has no RGB pixels to read on the GPU: BakeAdjust develops them on the CPU and adjusts there.
    if (img.IsRawBayer()) { err = "a Bayer mosaic is developed on the CPU"; return false; }
    // CMYK inks: four planes, adjusted as their light (adjust.cpp ApplyAdjust); the compute shader writes three.
    if (img.IsCmyk()) { err = "CMYK inks are adjusted on the CPU"; return false; }
    if (!EnsureCompute() || !adjustCb_) { err = "no compute shader"; return false; }
    ID3D11ShaderResourceView* curveSrv = nullptr;
    if (adjust.curveBlocks != 0.0f && (!curve || !(curveSrv = CurveSrv(*curve)))) { err = "no curve table on the GPU"; return false; }
    if (!gpu.tileSize || !w || !h || uint64_t(x) + w > gpu.width || uint64_t(y) + h > gpu.height) { err = "rectangle outside the image"; return false; }
    const uint32_t count = img.srcChannels == 3 ? 3 : img.channels;  // the RGB padding channel is not written
    const uint32_t bytes = uint32_t(BytesPerSample(img.type)), spt = 4 / bytes;
    // In 64 bits: a plane of 4 GiB or more wrapped round to a size that fits, and its buffer came out too small for
    // the image (wrong pixels in the file, no error). Such a plane is baked on the CPU (BakeAdjust). Below that,
    // Direct3D says what fits: a buffer or a view it refuses sends the bake to the CPU too. (A view of more than
    // 2^27 uints, which the D3D11 limits name, was measured to work and to give the CPU's pixels: 17000 x 17000
    // 16-bit, RTX 3090.)
    const uint64_t pitch64 = (uint64_t(w) * bytes + 3u) & ~uint64_t(3), planeBytes64 = pitch64 * h;
    if (planeBytes64 > UINT32_MAX) {
        err = Format("a plane of %llu MB is more than a GPU buffer takes", (unsigned long long)(planeBytes64 >> 20));
        return false;
    }
    const uint32_t pitch = uint32_t(pitch64), planeBytes = uint32_t(planeBytes64);
    if (gpu.streamed && (uint64_t(pitch) * h * count > kMaxStreamedPlaneBytes || gpu.levels.empty() || img.width != gpu.width ||
                         img.height != gpu.height)) {
        err = "image streamed in tiles: its planes would not fit";
        return false;
    }
    for (uint32_t p = 0; p < count; ++p) {
        if (planes.plane[p] && planes.capacity[p] >= planeBytes) continue;
        if (planes.plane[p]) nvj2k::UnregisterGpu(planes.cudaRegistration[p]);
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = planeBytes;
        bd.Usage = D3D11_USAGE_DEFAULT;  // no misc flags, as in CUDA's Direct3D 11 interop sample
        bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        const HRESULT hr = device_->CreateBuffer(&bd, nullptr, &planes.plane[p]);
        if (FAILED(hr)) {
            planes.Release();
            err = Format("GPU buffer of %u MB failed (0x%08lX)", planeBytes >> 20, hr);
            return false;
        }
        planes.capacity[p] = planeBytes;
    }
    for (uint32_t p = count; p < 4; ++p) {
        if (planes.plane[p]) nvj2k::UnregisterGpu(planes.cudaRegistration[p]);
        planes.plane[p].Reset();
        planes.capacity[p] = 0;
    }
    planes.count = count;
    planes.width = w;
    planes.height = h;
    planes.pitch = pitch;
    planes.planeBytes = planeBytes;
    planes.type = img.type;
    planes.bitDepth = img.bitDepth;
    planes.srcChannels = img.srcChannels;

    ID3D11UnorderedAccessView* uavs[4] = {};
    ComPtr<ID3D11UnorderedAccessView> uav[4];
    for (uint32_t p = 0; p < count; ++p) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_UINT;  // one uint per 4 bytes: typed, so the buffers need no raw-view flag
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.NumElements = planeBytes / 4;
        if (FAILED(device_->CreateUnorderedAccessView(planes.plane[p].Get(), &ud, &uav[p]))) { err = "GPU buffer view failed"; return false; }
        uavs[p] = uav[p].Get();
    }
    // Compute state only: the frame drawing sets all of its own state again on its next call.
    std::lock_guard compute(computeMutex_);
    context_->CSSetShader(adjustCs_.Get(), nullptr, 0);
    context_->CSSetConstantBuffers(0, 1, adjustCsCb_.GetAddressOf());
    context_->CSSetConstantBuffers(1, 1, adjustCb_.GetAddressOf());
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(context_->Map(adjustCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { err = "constant buffer failed"; return false; }
    std::memcpy(m.pData, &adjust, sizeof(adjust));
    context_->Unmap(adjustCb_.Get(), 0);
    if (curveSrv) context_->CSSetShaderResources(10, 1, &curveSrv);
    context_->CSSetUnorderedAccessViews(0, count, uavs, nullptr);
    ApplyConstants c{};
    c.outOrigin[0] = int32_t(x);
    c.outOrigin[1] = int32_t(y);
    c.layout[0] = pitch;
    c.layout[1] = planeBytes;
    c.layout[2] = count;
    c.layout[3] = spt;
    c.format[0] = img.type == PixelType::U8 ? 255.0f : img.type == PixelType::U16 ? 65535.0f : 1.0f;
    c.format[1] = float(bytes);
    c.format[2] = float(img.srcChannels >= 3 ? 3 : 1);  // the planes after them are alpha: copied, not adjusted
    c.outEnd[0] = int32_t(x + w);
    const uint32_t groupW = 64 * spt;
    bool ok = true;
    Buffer scratch;
    for (GpuTile& t : gpu.streamed ? gpu.levels[0].tiles : gpu.tiles) {
        const int64_t x0 = std::max<int64_t>(t.x, x), y0 = std::max<int64_t>(t.y, y);
        const int64_t x1 = std::min<int64_t>(int64_t(t.x) + t.w, int64_t(x) + w), y1 = std::min<int64_t>(int64_t(t.y) + t.h, int64_t(y) + h);
        if (x1 <= x0 || y1 <= y0) continue;
        // The shader starts its threads on the uint holding x0 (a whole number of samples-per-thread steps from
        // the output's left edge), so every uint lies inside its (padded) row. A uint a tile edge cuts gets its
        // samples from both tiles' dispatches, each writing only its own bytes.
        const int64_t startX = int64_t(x) + ((x0 - x) / spt) * spt;
        c.region[0] = int32_t(x0);
        c.region[1] = int32_t(y0);
        c.region[2] = int32_t(x1);
        c.region[3] = int32_t(y1);
        c.tileOrigin[0] = int32_t(t.x);
        c.tileOrigin[1] = int32_t(t.y);
        // A streamed image's tile that is not on the GPU: a texture for this dispatch only.
        GpuTile once;
        ID3D11ShaderResourceView* srv = t.srv.Get();
        if (!srv) {
            once.x = t.x;
            once.y = t.y;
            once.w = t.w;
            once.h = t.h;
            if (!MakeStreamTile(gpu, gpu.levels[0], once, &img, scratch)) { err = "GPU texture upload failed"; ok = false; break; }
            srv = once.srv.Get();
        }
        if (FAILED(context_->Map(adjustCsCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { ok = false; break; }
        std::memcpy(m.pData, &c, sizeof(c));
        context_->Unmap(adjustCsCb_.Get(), 0);
        context_->CSSetShaderResources(0, 1, &srv);
        context_->Dispatch(UINT32((x1 - startX + groupW - 1) / groupW), UINT32((y1 - y0 + 7) / 8), 1);
    }
    // Nothing stays bound: a buffer must not be a UAV while the frame draws or CUDA maps it.
    ID3D11ShaderResourceView* noSrv = nullptr;
    ID3D11UnorderedAccessView* noUav[4] = {};
    context_->CSSetShaderResources(0, 1, &noSrv);
    context_->CSSetShaderResources(10, 1, &noSrv);
    context_->CSSetUnorderedAccessViews(0, 4, noUav, nullptr);
    context_->CSSetShader(nullptr, nullptr, 0);
    if (!ok) {
        if (err.empty()) err = "constant buffer failed";
        return false;
    }
    context_->Flush();  // the planes are read back or encoded right after this
    return true;
}

bool Renderer::ReadPlanes(const GpuPlanes& planes, Image& img, std::string& err)
{
    if (!planes.count || !planes.plane[0]) { err = "no GPU planes"; return false; }
    img.Allocate(planes.width, planes.height, planes.srcChannels, planes.type, planes.bitDepth);
    const uint32_t bytes = uint32_t(BytesPerSample(img.type)), ch = img.channels, w = planes.width, h = planes.height;
    if (ch == 4 && planes.srcChannels == 3) {  // the padding channel: opaque, as the decoders leave it
        const uint32_t maxCode = uint32_t(img.NominalMax());
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                uint8_t* a = img.Row(y) + (size_t(x) * 4 + 3) * bytes;
                if (bytes == 1) *a = uint8_t(maxCode);
                else if (bytes == 2) *reinterpret_cast<uint16_t*>(a) = uint16_t(maxCode);
                else *reinterpret_cast<float*>(a) = 1.0f;
            }
    }
    // A block of rows at a time: a plane can be larger than a staging buffer is allowed to be.
    const UINT blockBytes = std::min<UINT>(planes.planeBytes, 8u << 20);
    if (!staging_ || stagingCapacity_ < blockBytes) {
        staging_.Reset();
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = blockBytes;
        bd.Usage = D3D11_USAGE_STAGING;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device_->CreateBuffer(&bd, nullptr, &staging_))) { err = "GPU read-back buffer failed"; return false; }
        stagingCapacity_ = blockBytes;
    }
    const uint32_t rowsPerBlock = std::max(1u, blockBytes / planes.pitch);
    D3D11_MAPPED_SUBRESOURCE m;
    for (uint32_t p = 0; p < planes.count; ++p) {
        for (uint32_t y0 = 0; y0 < h; y0 += rowsPerBlock) {
            const uint32_t rows = std::min(rowsPerBlock, h - y0);
            const UINT first = y0 * planes.pitch;  // byte offsets into this plane's own buffer
            D3D11_BOX box{first, 0, 0, first + rows * planes.pitch, 1, 1};
            context_->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, planes.plane[p].Get(), 0, &box);
            if (FAILED(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                err = "GPU read-back failed";
                Log("read-back failed: device removal reason 0x%08lX %s", HRESULT(device_->GetDeviceRemovedReason()), D3dMessages().c_str());
                return false;
            }
            for (uint32_t r = 0; r < rows; ++r) {
                const uint8_t* s = static_cast<const uint8_t*>(m.pData) + size_t(r) * planes.pitch;
                uint8_t* d = img.Row(y0 + r);
                if (bytes == 1) {
                    for (uint32_t i = 0; i < w; ++i) d[size_t(i) * ch + p] = s[i];
                } else if (bytes == 2) {
                    const uint16_t* s16 = reinterpret_cast<const uint16_t*>(s);
                    uint16_t* d16 = reinterpret_cast<uint16_t*>(d);
                    for (uint32_t i = 0; i < w; ++i) d16[size_t(i) * ch + p] = s16[i];
                } else {
                    const float* s32 = reinterpret_cast<const float*>(s);
                    float* d32 = reinterpret_cast<float*>(d);
                    for (uint32_t i = 0; i < w; ++i) d32[size_t(i) * ch + p] = s32[i];
                }
            }
            context_->Unmap(staging_.Get(), 0);
        }
    }
    return true;
}

} // namespace deneb
