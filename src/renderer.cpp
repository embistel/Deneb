#include "renderer.h"

#include "adjust_cs.h"
#include "down_ps.h"
#include "down_vs.h"
#include "image_adjexact_ps.h"
#include "image_adjfree_ps.h"
#include "image_ps.h"
#include "image_vs.h"

#include <dxgi1_6.h>
#include <d3d11sdklayers.h>

#include <algorithm>
#include <cmath>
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
    uint32_t filter;  // resampling kernel: 1 linear, 2 cubic (cubicB, cubicC)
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
    float pad3[2];
};
static_assert(sizeof(Constants) == 256, "constant buffer layout must match image.hlsl");

// b0 of adjust_cs.hlsl (b1 is the same AdjustConstants the image shader draws with).
struct alignas(16) ApplyConstants {
    int32_t region[4];       // x0, y0, x1, y1 of the image: what this dispatch writes
    int32_t outOrigin[2];    // x, y of the rectangle the planes cover
    int32_t tileOrigin[2];   // x, y of the tile being read
    uint32_t layout[4];      // bytes per row of a plane, bytes per plane, planes, samples per thread
    float format[4];         // texture value -> native units (255, 65535, 1), bytes per sample, colour planes
};
static_assert(sizeof(ApplyConstants) == 64, "constant buffer layout must match adjust_cs.hlsl");

DXGI_FORMAT TextureFormat(PixelType t, uint32_t ch)
{
    switch (t) {
    case PixelType::U8: return ch == 1 ? DXGI_FORMAT_R8_UNORM : ch == 2 ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    case PixelType::U16: return ch == 1 ? DXGI_FORMAT_R16_UNORM : ch == 2 ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16G16B16A16_UNORM;
    case PixelType::F32: return ch == 1 ? DXGI_FORMAT_R32_FLOAT : ch == 2 ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT;
    }
    return DXGI_FORMAT_UNKNOWN;
}

// DENEB_D3D_DEBUG=1: the Direct3D debug layer (Graphics Tools), which validates everything the context is told
// and explains failures. Renderer::D3dMessages() puts its last messages in the log when baking fails.
bool D3dDebug()
{
    static const bool on = GetEnvironmentVariableW(L"DENEB_D3D_DEBUG", nullptr, 0) > 0;
    return on;
}

// Windows "SDR content brightness" of the display whose GDI name is gdiName, in cd/m² (80 when unknown).
float SdrWhiteNits(const wchar_t* gdiName)
{
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return 80.0f;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) return 80.0f;
    for (UINT32 i = 0; i < np; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof(src);
        src.header.adapterId = paths[i].sourceInfo.adapterId;
        src.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || wcscmp(src.viewGdiDeviceName, gdiName) != 0) continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL wl{};
        wl.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        wl.header.size = sizeof(wl);
        wl.header.adapterId = paths[i].targetInfo.adapterId;
        wl.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&wl.header) == ERROR_SUCCESS && wl.SDRWhiteLevel) return wl.SDRWhiteLevel / 1000.0f * 80.0f;
    }
    return 80.0f;
}
}

bool Renderer::CreateDevice(std::string& err)
{
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got{};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | (D3dDebug() ? D3D11_CREATE_DEVICE_DEBUG : 0);
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, UINT(std::size(levels)),
        D3D11_SDK_VERSION, &device_, &got, &context_);
    if (FAILED(hr))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, UINT(std::size(levels)),
            D3D11_SDK_VERSION, &device_, &got, &context_);
    if (FAILED(hr)) { err = Format("Direct3D 11 device creation failed (0x%08lX)", hr); return false; }
    featureLevel_ = got;
    maxTexture_ = got >= D3D_FEATURE_LEVEL_11_0 ? 16384 : 8192;
    ComPtr<IDXGIDevice1> dxgiDevice;
    if (SUCCEEDED(device_.As(&dxgiDevice))) {
        dxgiDevice->SetMaximumFrameLatency(1);
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter))) {
            DXGI_ADAPTER_DESC desc{};
            adapter->GetDesc(&desc);
            adapterName_ = WideToUtf8(desc.Description);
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
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = width_;
    d.Height = height_;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.Scaling = DXGI_SCALING_NONE;
    d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    HRESULT hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd, &d, nullptr, nullptr, &swapChain_);
    if (FAILED(hr)) {
        d.Scaling = DXGI_SCALING_STRETCH;
        hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd, &d, nullptr, nullptr, &swapChain_);
    }
    if (FAILED(hr)) { err = Format("swap chain creation failed (0x%08lX)", hr); return false; }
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
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->Flush();
    swapChain_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
    width_ = w;
    height_ = h;
    CreateRenderTarget();
    if (onAfterResize) onAfterResize();
}

GpuImagePtr Renderer::Upload(const Image& img, std::string& err, bool dynamic) const
{
    if (!device_) { err = "no GPU device"; return nullptr; }
    auto gpu = std::make_shared<GpuImage>();
    gpu->width = img.width;
    gpu->height = img.height;
    gpu->channels = img.channels;
    gpu->type = img.type;
    gpu->dynamic = dynamic;
    const DXGI_FORMAT fmt = TextureFormat(img.type, img.channels);
    const size_t pb = img.PixelBytes();
    // Keep each tile at or below ~512 MiB and within the hardware limit.
    uint32_t tileSize = maxTexture_;
    while (tileSize > 1024 && size_t(tileSize) * tileSize * pb > (size_t(512) << 20)) tileSize /= 2;
    gpu->tileSize = tileSize;
    for (uint32_t ty = 0; ty < img.height; ty += tileSize) {
        for (uint32_t tx = 0; tx < img.width; tx += tileSize) {
            GpuTile t;
            t.x = tx;
            t.y = ty;
            t.w = std::min(tileSize, img.width - tx);
            t.h = std::min(tileSize, img.height - ty);
            D3D11_TEXTURE2D_DESC d{};
            d.Width = t.w;
            d.Height = t.h;
            d.MipLevels = 1;
            d.ArraySize = 1;
            d.Format = fmt;
            d.SampleDesc.Count = 1;
            d.Usage = dynamic ? D3D11_USAGE_DEFAULT : D3D11_USAGE_IMMUTABLE;
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA s{};
            s.pSysMem = img.Row(ty) + size_t(tx) * pb;
            s.SysMemPitch = UINT(img.RowBytes());
            HRESULT hr = device_->CreateTexture2D(&d, &s, &t.tex);
            if (FAILED(hr) || FAILED(device_->CreateShaderResourceView(t.tex.Get(), nullptr, &t.srv))) {
                err = Format("GPU texture upload failed (0x%08lX)", hr);
                return nullptr;
            }
            gpu->bytes += uint64_t(t.w) * t.h * pb;
            gpu->tiles.push_back(std::move(t));
        }
    }
    return gpu;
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

// Reduced levels for zooming out below 50%. Level 0 of mipTex is half the tile (a 2x2 box of the original, drawn
// here), the rest come from GenerateMips: about a third of the tile's size, where a full mip chain copied from
// the original would take more than its whole size again. Leaves the main render target and viewport bound.
void Renderer::EnsureMips(GpuImage& gpu)
{
    if (gpu.mipsBuilt) return;
    gpu.mipsBuilt = true;
    if (!downVs_ || !downPs_) return;
    const DXGI_FORMAT fmt = TextureFormat(gpu.type, gpu.channels);
    const uint64_t pb = uint64_t(gpu.channels) * (gpu.type == PixelType::U8 ? 1 : gpu.type == PixelType::U16 ? 2 : 4);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->IASetInputLayout(nullptr);
    context_->VSSetShader(downVs_.Get(), nullptr, 0);
    context_->PSSetShader(downPs_.Get(), nullptr, 0);
    context_->RSSetState(raster_.Get());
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
            d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
            if (FAILED(device_->CreateTexture2D(&d, nullptr, &t.mipTex)) ||
                FAILED(device_->CreateShaderResourceView(t.mipTex.Get(), nullptr, &t.mipSrv)) ||
                FAILED(device_->CreateRenderTargetView(t.mipTex.Get(), nullptr, &t.mipRtv))) {
                t.mipTex.Reset();
                t.mipSrv.Reset();
                t.mipRtv.Reset();
                continue;
            }
            t.mipTex->GetDesc(&d);
            t.mipLevels = d.MipLevels;
            gpu.mipBytes += uint64_t(w1) * h1 * pb * 4 / 3;
        }
        const D3D11_VIEWPORT vp{0, 0, float(w1), float(h1), 0, 1};
        context_->RSSetViewports(1, &vp);
        context_->OMSetRenderTargets(1, t.mipRtv.GetAddressOf(), nullptr);
        context_->PSSetShaderResources(0, 1, t.srv.GetAddressOf());
        context_->Draw(3, 0);
    }
    ID3D11ShaderResourceView* none = nullptr;
    context_->PSSetShaderResources(0, 1, &none);
    context_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
    const D3D11_VIEWPORT vp{0, 0, float(width_), float(height_), 0, 1};
    context_->RSSetViewports(1, &vp);
    for (GpuTile& t : gpu.tiles)
        if (t.mipSrv) context_->GenerateMips(t.mipSrv.Get());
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

TextLayout Renderer::ComputeTextLayout(const Image& img, uint32_t channelMode, double zoom) const
{
    TextLayout t;
    const bool composite = channelMode == 0 && img.srcChannels >= 3;
    if (composite) t.mode = img.type == PixelType::F32 ? 5 : (img.type == PixelType::U8 || img.bitDepth <= 8) ? 3 : 4;
    else t.mode = img.type == PixelType::F32 ? 2 : (img.type == PixelType::U8 || img.bitDepth <= 8) ? 0 : 1;
    const uint32_t rows = t.mode == 0 ? 1 : t.mode <= 2 ? 2 : 3;
    const uint32_t cols = t.mode <= 3 ? 3 : 5;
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
            display_ = d;
            Log("display %ls: %s, peak %.0f cd/m2, SDR white %.0f cd/m2", desc.DeviceName, d.hdr ? "HDR" : "SDR", d.peakNits, d.sdrWhiteNits);
            return;
        }
    }
    display_ = d;
}

void Renderer::ForceHdrDisplay(float peakNits, float sdrWhiteNits)
{
    displayForced_ = true;
    display_.hdr = true;
    display_.peakNits = std::max(peakNits, 100.0f);
    display_.sdrWhiteNits = std::clamp(sdrWhiteNits, 80.0f, 480.0f);
}

bool Renderer::SetHdrOutput(bool on)
{
    on = on && display_.hdr && swapChain_;
    const DXGI_FORMAT fmt = on ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
    if (swapChain_ && fmt != backFormat_) {
        if (onBeforeResize) onBeforeResize();
        rtv_.Reset();
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        context_->Flush();
        const HRESULT hr = swapChain_->ResizeBuffers(0, width_, height_, fmt, 0);
        if (SUCCEEDED(hr)) backFormat_ = fmt;
        ComPtr<IDXGISwapChain3> sc3;
        if (SUCCEEDED(swapChain_.As(&sc3))) {
            const DXGI_COLOR_SPACE_TYPE cs = backFormat_ == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                          : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
            UINT support = 0;
            if (SUCCEEDED(sc3->CheckColorSpaceSupport(cs, &support)) && (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT))
                sc3->SetColorSpace1(cs);
        }
        Log("swap chain -> %s (0x%08lX)", fmt == DXGI_FORMAT_R16G16B16A16_FLOAT ? "FP16 scRGB" : "BGRA8 sRGB", hr);
        CreateRenderTarget();
        if (onAfterResize) onAfterResize();
    }
    output_.hdr = backFormat_ == DXGI_FORMAT_R16G16B16A16_FLOAT;
    output_.peakNits = display_.peakNits;
    output_.sdrWhiteNits = display_.sdrWhiteNits;
    return output_.hdr;
}

void Renderer::BeginFrame(float r, float g, float b)
{
    if (output_.hdr) {  // scRGB: the sRGB background colour at the SDR white level
        const float k = output_.sdrWhiteNits / kScRgbUnit;
        r = SrgbToLinear(r) * k;
        g = SrgbToLinear(g) * k;
        b = SrgbToLinear(b) * k;
    }
    const float clear[4] = {r, g, b, 1};
    context_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
    context_->ClearRenderTargetView(rtv_.Get(), clear);
    D3D11_VIEWPORT vp{0, 0, float(width_), float(height_), 0, 1};
    context_->RSSetViewports(1, &vp);
}

void Renderer::DrawImage(GpuImage& gpu, const Image& img, const ViewState& view, const AdjustConstants* adjust)
{
    // A preview (reduced resolution) is drawn with its pixels scaled up; no grid/values on it.
    ViewState v = view;
    if (img.scale > 1) {
        v.zoom *= img.scale;
        v.grid = v.values = false;
    }
    if (v.values && v.zoom >= 8.0) EnsureGlyphAtlas();  // layout needs the real glyph aspect
    const TextLayout text = ComputeTextLayout(img, v.channelMode, v.zoom);
    const bool showValues = v.values && text.visible && glyphSrv_;
    // Zoomed out, a linear or cubic kernel widened to the zoom resamples the image. Zoomed in, the same kernel at
    // its plain width (4x4 for cubic) interpolates when the pixel grid is off; with the grid on, magnification
    // stays nearest-neighbour (pixels stay pixels). Exactly 100% is never filtered: pixels land on screen pixels
    // (Mitchell-Netravali would soften them, and the others only cost time). A preview follows the user's grid
    // setting (its own is forced off), so it looks like the image it stands in for. Below 50% the kernel reads the
    // reduced level 2^-level, so the scale left for it is in (0.5, 1] and it never spans more than 8 texels per axis.
    const bool resample = v.filter != ZoomFilter::Nearest && (v.zoom < 1.0 || (v.zoom > 1.0 && !view.grid));
    const uint32_t level = resample ? uint32_t(std::max(0.0, std::floor(std::log2(1.0 / v.zoom)))) : 0;
    if (level > 0) EnsureMips(gpu);

    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->IASetInputLayout(nullptr);
    context_->VSSetShader(vs_.Get(), nullptr, 0);
    // A file with a brightness / contrast adjustment: pixels the resampling filter made take the image shader
    // compiled freely, one sample on one screen pixel the one with the exact formula (image.hlsl, PSMain); a
    // file without one the shader that has no such code at all. Each is made when it is first needed.
    ID3D11PixelShader* ps = ps_.Get();
    if (adjust) {
        ComPtr<ID3D11PixelShader>& want = resample ? psAdjustFree_ : psAdjustExact_;
        const BYTE* code = resample ? g_PSImageAdjustFree : g_PSImageAdjustExact;
        if (!want) device_->CreatePixelShader(code, resample ? sizeof(g_PSImageAdjustFree) : sizeof(g_PSImageAdjustExact), nullptr, &want);
        if (want) ps = want.Get();
    }
    context_->PSSetShader(ps, nullptr, 0);
    context_->RSSetState(raster_.Get());
    ID3D11SamplerState* samplers[2] = {pointSampler_.Get(), linearSampler_.Get()};
    context_->PSSetSamplers(0, 2, samplers);
    context_->VSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    context_->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    // Written with every draw that uses it, so the shader never sees the previous image's adjustment.
    if (ps != ps_.Get() && adjustCb_) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(context_->Map(adjustCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, adjust, sizeof(AdjustConstants));
            context_->Unmap(adjustCb_.Get(), 0);
        }
        context_->PSSetConstantBuffers(1, 1, adjustCb_.GetAddressOf());
    }

    // Anchor: an integer image coordinate near the viewport centre, computed in double precision.
    const double ax = std::clamp(std::floor((width_ * 0.5 - v.originX) / v.zoom), 0.0, double(img.width));
    const double ay = std::clamp(std::floor((height_ * 0.5 - v.originY) / v.zoom), 0.0, double(img.height));
    Constants c{};
    c.viewport[0] = float(width_);
    c.viewport[1] = float(height_);
    c.anchorImage[0] = float(ax);
    c.anchorImage[1] = float(ay);
    c.anchorScreen[0] = float(v.originX + ax * v.zoom);
    c.anchorScreen[1] = float(v.originY + ay * v.zoom);
    c.zoom = float(v.zoom);
    c.texScale = img.type == PixelType::U8 ? 255.0f : img.type == PixelType::U16 ? 65535.0f : 1.0f;
    c.channels = img.channels;
    c.srcChannels = img.srcChannels;
    c.channelMode = v.channelMode;
    for (int i = 0; i < 4; ++i) {
        c.lo[i] = v.lo[i];
        float range = v.hi[i] - v.lo[i];
        c.invRange[i] = std::fabs(range) > 1e-20f ? 1.0f / range : 1e20f;
    }
    c.flags = (v.grid && v.zoom >= 8.0 ? 1u : 0u) | (showValues ? 2u : 0u) | (resample ? 4u : 0u) | 8u;
    c.filter = v.filter == ZoomFilter::Linear ? 1u : 2u;
    const bool mitchell = v.filter == ZoomFilter::Mitchell;  // B = C = 1/3; Catmull-Rom: B = 0, C = 1/2
    c.cubicB = mitchell ? 1.0f / 3 : 0.0f;
    c.cubicC = mitchell ? 1.0f / 3 : 0.5f;
    std::memcpy(c.glyphBox, glyphBox_, sizeof(glyphBox_));
    c.textMode = text.mode;
    c.textHeight = text.height;
    c.glyphAspect = glyphAspect_;
    c.glyphLod = std::max(0.0f, std::log2(glyphBoxPx_ / std::max(1.0f, text.height)));
    c.alphaMax = float(img.NominalMax());
    c.gridMinZoom = 8.0f;
    // PQ / HLG / BT.2020: tone-mapped / gamut-converted in the shader. Everything else keeps transfer 0 (as stored).
    const ColorTransform ct = v.colorManage ? MakeColorTransform(img, output_) : ColorTransform{};
    std::memcpy(c.csc, ct.csc, sizeof(c.csc));
    c.transfer = uint32_t(ct.transfer);
    c.output = output_.hdr ? 1u : 0u;
    c.refWhite = ct.refWhite;
    c.outScale = ct.outScale;
    c.srcPeakPq = ct.srcPeakPq;
    c.dstPeakPq = ct.dstPeakPq;
    c.toneMap = ct.toneMap ? 1u : 0u;
    c.hlgGamma = ct.hlgGamma;
    c.uiScale = output_.hdr ? output_.sdrWhiteNits / kScRgbUnit : 1.0f;
    c.tileStride = float(gpu.tileSize);
    c.imageSize[0] = float(gpu.width);
    c.imageSize[1] = float(gpu.height);
    const uint32_t baseFlags = c.flags;
    const size_t cols = gpu.tileSize ? (gpu.width + gpu.tileSize - 1) / gpu.tileSize : 1;
    const size_t rows = gpu.tiles.size() / cols;

    for (size_t i = 0; i < gpu.tiles.size(); ++i) {
        GpuTile& t = gpu.tiles[i];
        const double sx0 = v.originX + t.x * v.zoom, sy0 = v.originY + t.y * v.zoom;
        const double sx1 = sx0 + t.w * v.zoom, sy1 = sy0 + t.h * v.zoom;
        if (sx1 < 0 || sy1 < 0 || sx0 > width_ || sy0 > height_) continue;
        c.tileRect[0] = float(t.x);
        c.tileRect[1] = float(t.y);
        c.tileRect[2] = float(t.w);
        c.tileRect[3] = float(t.h);
        // A tile whose reduced levels are missing (or too few) falls back to the closest level it has.
        const uint32_t tileLevel = t.mipSrv ? std::min(level, t.mipLevels) : 0;
        c.level = tileLevel > 0 ? tileLevel - 1 : 0;
        // On the full-resolution level the kernel reads on into the 8 neighbouring tiles (t2..t9, row by row,
        // the tile itself left out), so smooth zoom shows no seam where tiles meet. Reduced levels stop at the
        // tile edge (zoomed out below 50% a seam is under a screen pixel).
        ID3D11ShaderResourceView* srvs[10] = {tileLevel > 0 ? t.mipSrv.Get() : t.srv.Get(), glyphSrv_.Get()};
        const bool across = resample && tileLevel == 0 && gpu.tiles.size() > 1;
        if (across) {
            const ptrdiff_t row = ptrdiff_t(i / cols), col = ptrdiff_t(i % cols);
            int k = 2;
            for (ptrdiff_t dy = -1; dy <= 1; ++dy)
                for (ptrdiff_t dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) continue;
                    const ptrdiff_t r = row + dy, cc = col + dx;
                    const bool inside = r >= 0 && cc >= 0 && size_t(r) < rows && size_t(cc) < cols;
                    srvs[k++] = inside ? gpu.tiles[size_t(r) * cols + size_t(cc)].srv.Get() : nullptr;
                }
        }
        c.flags = baseFlags | (across ? 16u : 0u);
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(context_->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) continue;
        std::memcpy(m.pData, &c, sizeof(c));
        context_->Unmap(cb_.Get(), 0);
        context_->PSSetShaderResources(0, 10, srvs);
        context_->Draw(4, 0);
    }
    ID3D11ShaderResourceView* none[10] = {};
    context_->PSSetShaderResources(0, 10, none);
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

void Renderer::Present()
{
    if (swapChain_) swapChain_->Present(1, 0);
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

bool Renderer::ApplyAdjust(GpuImage& gpu, const Image& img, const AdjustConstants& adjust, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                           GpuPlanes& planes, std::string& err)
{
    err.clear();
    if (!EnsureCompute() || !adjustCb_) { err = "no compute shader"; return false; }
    if (!gpu.tileSize || !w || !h || uint64_t(x) + w > gpu.width || uint64_t(y) + h > gpu.height) { err = "rectangle outside the image"; return false; }
    const uint32_t count = img.srcChannels == 3 ? 3 : img.channels;  // the RGB padding channel is not written
    const uint32_t bytes = uint32_t(BytesPerSample(img.type)), spt = 4 / bytes;
    const uint32_t pitch = (w * bytes + 3u) & ~3u, planeBytes = pitch * h;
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
    context_->CSSetShader(adjustCs_.Get(), nullptr, 0);
    context_->CSSetConstantBuffers(0, 1, adjustCsCb_.GetAddressOf());
    context_->CSSetConstantBuffers(1, 1, adjustCb_.GetAddressOf());
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(context_->Map(adjustCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { err = "constant buffer failed"; return false; }
    std::memcpy(m.pData, &adjust, sizeof(adjust));
    context_->Unmap(adjustCb_.Get(), 0);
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
    const uint32_t groupW = 64 * spt;
    bool ok = true;
    for (GpuTile& t : gpu.tiles) {
        const int64_t x0 = std::max<int64_t>(t.x, x), y0 = std::max<int64_t>(t.y, y);
        const int64_t x1 = std::min<int64_t>(int64_t(t.x) + t.w, int64_t(x) + w), y1 = std::min<int64_t>(int64_t(t.y) + t.h, int64_t(y) + h);
        if (x1 <= x0 || y1 <= y0) continue;
        // Threads start a whole number of samples-per-thread steps from the output's left edge, so every uint
        // they write lies inside its (padded) row.
        const int64_t startX = int64_t(x) + ((x0 - x + spt - 1) / spt) * spt;
        if (startX >= x1) continue;
        c.region[0] = int32_t(startX);
        c.region[1] = int32_t(y0);
        c.region[2] = int32_t(x1);
        c.region[3] = int32_t(y1);
        c.tileOrigin[0] = int32_t(t.x);
        c.tileOrigin[1] = int32_t(t.y);
        if (FAILED(context_->Map(adjustCsCb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { ok = false; break; }
        std::memcpy(m.pData, &c, sizeof(c));
        context_->Unmap(adjustCsCb_.Get(), 0);
        context_->CSSetShaderResources(0, 1, t.srv.GetAddressOf());
        context_->Dispatch(UINT32((x1 - startX + groupW - 1) / groupW), UINT32((y1 - y0 + 7) / 8), 1);
    }
    // Nothing stays bound: a buffer must not be a UAV while the frame draws or CUDA maps it.
    ID3D11ShaderResourceView* noSrv = nullptr;
    ID3D11UnorderedAccessView* noUav[4] = {};
    context_->CSSetShaderResources(0, 1, &noSrv);
    context_->CSSetUnorderedAccessViews(0, 4, noUav, nullptr);
    context_->CSSetShader(nullptr, nullptr, 0);
    if (!ok) { err = "constant buffer failed"; return false; }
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
