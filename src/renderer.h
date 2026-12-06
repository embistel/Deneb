#pragma once
// Direct3D 11 renderer: flip-model swap chain, tiled textures in native precision, one shader pass per tile.
#include "image.h"

#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace deneb {

using Microsoft::WRL::ComPtr;

struct GpuTile {
    uint32_t x = 0, y = 0, w = 0, h = 0;
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11Texture2D> mipTex;          // built lazily for smooth (trilinear) mode
    ComPtr<ID3D11ShaderResourceView> mipSrv;
};

struct GpuImage {
    uint32_t width = 0, height = 0, channels = 0;
    PixelType type = PixelType::U8;
    std::vector<GpuTile> tiles;
    bool mipsBuilt = false;
    bool dynamic = false;    // DEFAULT usage: UpdateImage can overwrite it (animation frames)
    uint64_t bytes = 0;
};
using GpuImagePtr = std::shared_ptr<GpuImage>;

struct ViewState {
    double originX = 0, originY = 0;  // screen position of image pixel (0,0)'s top-left corner
    double zoom = 1;                  // screen px per image px
    uint32_t channelMode = 0;         // 0 composite, 1..4 = R, G, B, A isolated
    bool grid = true;
    bool values = true;
    bool smooth = false;
    float lo[4] = {0, 0, 0, 0};       // window per display channel (native units)
    float hi[4] = {255, 255, 255, 255};
};

// How per-pixel values are drawn at the current zoom (computed by the renderer, also used by the HUD).
struct TextLayout {
    bool visible = false;
    uint32_t mode = 0;     // matches gTextMode in image.hlsl
    float height = 0;      // glyph height in px
};

class Renderer {
public:
    Renderer() = default;
    ~Renderer() = default;
    bool CreateDevice(std::string& err);              // any thread; before AttachWindow
    bool AttachWindow(HWND hwnd, std::string& err);   // creates the swap chain
    void Resize(UINT w, UINT h);
    UINT Width() const { return width_; }
    UINT Height() const { return height_; }
    ID3D11Device* Device() const { return device_.Get(); }
    IDXGISwapChain1* SwapChain() const { return swapChain_.Get(); }
    std::string AdapterName() const { return adapterName_; }

    // Thread-safe (uses only the free-threaded device). dynamic: textures UpdateImage can overwrite later.
    GpuImagePtr Upload(const Image& img, std::string& err, bool dynamic = false) const;
    // Main thread only: replaces the pixels of a dynamic GpuImage with an image of the same size and format.
    bool UpdateImage(GpuImage& gpu, const Image& img);

    TextLayout ComputeTextLayout(const Image& img, uint32_t channelMode, double zoom) const;

    void BeginFrame(float r, float g, float b);
    void DrawImage(GpuImage& gpu, const Image& img, const ViewState& v);
    void Present();
    // Reads the current back buffer (call after drawing, before Present). RGB, top-down.
    bool CaptureBackBuffer(std::vector<uint8_t>& rgb, UINT& w, UINT& h);

    // Called around ResizeBuffers so the D2D overlay can drop/recreate its target bitmap.
    std::function<void()> onBeforeResize, onAfterResize;

private:
    bool EnsurePipeline();
    void EnsureGlyphAtlas();
    void EnsureMips(GpuImage& gpu);
    void CreateRenderTarget();

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11SamplerState> pointSampler_, linearSampler_;
    ComPtr<ID3D11RasterizerState> raster_;
    ComPtr<ID3D11ShaderResourceView> glyphSrv_;
    float glyphBox_[4] = {0, 0, 1, 1};
    float glyphAspect_ = 0.6f;
    float glyphBoxPx_ = 64.0f;
    HWND hwnd_ = nullptr;
    UINT width_ = 0, height_ = 0;
    UINT maxTexture_ = 16384;
    std::string adapterName_;
};

} // namespace deneb
