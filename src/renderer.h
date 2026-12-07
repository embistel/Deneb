#pragma once
// Direct3D 11 renderer: flip-model swap chain, tiled textures in native precision, one shader pass per tile.
#include "color.h"
#include "image.h"

#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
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
    // Reduced levels for zooming out below 50%, built lazily: level 0 of mipTex is half the tile's size.
    ComPtr<ID3D11Texture2D> mipTex;
    ComPtr<ID3D11ShaderResourceView> mipSrv;
    ComPtr<ID3D11RenderTargetView> mipRtv;
    uint32_t mipLevels = 0;
};

struct GpuImage {
    uint32_t width = 0, height = 0, channels = 0;
    PixelType type = PixelType::U8;
    uint32_t tileSize = 0;         // tile stride: every tile but the last of a row / column is this wide / tall
    std::vector<GpuTile> tiles;    // row-major
    bool mipsBuilt = false;
    bool dynamic = false;    // DEFAULT usage: UpdateImage can overwrite it (animation frames)
    uint64_t bytes = 0;
    std::atomic<uint64_t> mipBytes{0};  // reduced levels, added on the UI thread once built (the loader counts them)
};
using GpuImagePtr = std::shared_ptr<GpuImage>;

// Zoom filter. It always applies zoomed out; zoomed in only while the pixel grid is off (with the grid on,
// magnification is nearest-neighbour: pixels stay pixels).
enum class ZoomFilter : uint32_t { Nearest, Linear, CatmullRom, Mitchell };

struct ViewState {
    double originX = 0, originY = 0;  // screen position of image pixel (0,0)'s top-left corner
    double zoom = 1;                  // screen px per image px
    uint32_t channelMode = 0;         // 0 composite, 1..4 = R, G, B, A isolated
    bool grid = true;
    bool values = true;
    ZoomFilter filter = ZoomFilter::CatmullRom;
    float lo[4] = {0, 0, 0, 0};       // window per display channel (native units)
    float hi[4] = {255, 255, 255, 255};
    bool colorManage = true;          // PQ/HLG/BT.2020 images tone-mapped (false: raw signal through the window)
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
    const OutputInfo& Output() const { return output_; }

    // HDR output. QueryDisplay reads the monitor under the window (Windows HDR on, peak luminance from
    // IDXGIOutput6::GetDesc1, SDR white level from DisplayConfig); it is only called while an HDR image is shown,
    // so SDR sessions never pay for it. SetHdrOutput switches the swap chain between BGRA8 (SDR) and FP16 scRGB
    // (DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709); it stays SDR unless the display is HDR.
    void QueryDisplay();
    void ForceHdrDisplay(float peakNits, float sdrWhiteNits);  // testing on SDR monitors (--hdr-display)
    bool DisplayIsHdr() const { return display_.hdr; }
    bool SetHdrOutput(bool on);

    // Thread-safe (uses only the free-threaded device). dynamic: textures UpdateImage can overwrite later.
    GpuImagePtr Upload(const Image& img, std::string& err, bool dynamic = false) const;
    // Main thread only: replaces the pixels of a dynamic GpuImage with an image of the same size and format.
    bool UpdateImage(GpuImage& gpu, const Image& img);

    TextLayout ComputeTextLayout(const Image& img, uint32_t channelMode, double zoom) const;

    void BeginFrame(float r, float g, float b);
    void DrawImage(GpuImage& gpu, const Image& img, const ViewState& v);
    void Present();
    // Reads the current back buffer (call after drawing, before Present). RGB, top-down. An FP16 (HDR) back buffer
    // is converted to sRGB with SDR white = 255; scRgb (optional) receives its raw linear RGB values.
    bool CaptureBackBuffer(std::vector<uint8_t>& rgb, UINT& w, UINT& h, std::vector<float>* scRgb = nullptr);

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
    ComPtr<ID3D11VertexShader> downVs_;  // 2x2 box reduction into a tile's first reduced level
    ComPtr<ID3D11PixelShader> downPs_;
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
    OutputInfo output_;   // SDR unless an HDR image is shown on an HDR display
    struct DisplayInfo {
        bool hdr = false;
        float peakNits = 1000;
        float sdrWhiteNits = 80;
        HMONITOR monitor = nullptr;
    } display_;
    bool displayForced_ = false;
    DXGI_FORMAT backFormat_ = DXGI_FORMAT_B8G8R8A8_UNORM;
};

} // namespace deneb
