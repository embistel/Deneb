#pragma once
// Upscaling 4x with a small neural network (WinkyUpscaler 2, Fast or Detailed, Apache-2.0), for what is on screen from 200% up (App,
// "Upscale"): on an NVIDIA RTX through CUDA (cuda.h), elsewhere, and where that fails, in Direct3D 11 compute shaders
// (shaders/upscale_cs.hlsl). In DenebUpscale.dll, with the weights, its resource; Deneb.exe has it through api.h.
#include <d3d11_4.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "api.h"
#include "cuda.h"
#include "net.h"

namespace deneb {

class Upscaler {
public:
    Upscaler();
    ~Upscaler();

    // A device of its own on the adapter the renderer's is on, at the lowest GPU priority: a call into the renderer's
    // context would wait for one in here, up to half a second while the driver compiles a shader the first time.
    static bool OwnDevice(ID3D11Device* renderer, Microsoft::WRL::ComPtr<ID3D11Device>& device, Microsoft::WRL::ComPtr<ID3D11DeviceContext>& context,
                          std::string& err);
    // With the weights of each network (the files tools/make_upscale_weights.py writes), which stay where they are and are
    // read when it is first run, on a device whose
    // immediate context nothing else uses. Any thread but the UI's, once. DENEB_UPSCALE_D3D (environment) set: no CUDA.
    struct File { const uint8_t* data = nullptr; size_t bytes = 0; };
    bool Create(ID3D11Device* device, ID3D11DeviceContext* context, const File (&weights)[kUpscaleModels], std::string& err);
    ID3D11Device* Device() const { return device_.Get(); }
    const char* Backend() const { return cuda_ ? "CUDA" : "Direct3D"; }

    // What there is to say in the log since the last time: why no CUDA, or no more.
    std::string TakeNote() { return std::exchange(note_, {}); }

    using Stats = UpscaleStats;
    // image (w x h, 8-bit, RGB or, gray, its first channel) 4 times larger into out (RGBA8). Any thread but the UI's: it
    // waits for the GPU, which gets the work in pieces of about kPieceMs, so that frames are drawn between them and
    // no piece comes near the 2 s after which Windows resets a GPU. stop: asked between two pieces; it may take its time,
    // while the GPU is wanted for something else (not counted in the speed). False when stopped (err empty) or failed.
    bool Run(UpscaleModel model, ID3D11ShaderResourceView* image, uint32_t w, uint32_t h, bool gray, const std::function<bool()>& stop,
             Microsoft::WRL::ComPtr<ID3D11Texture2D>& out, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& outSrv, std::string& err,
             Stats* stats = nullptr);

    using Rect = PixelRect;
    // The part `inner` of the texture image (w x h), 4 times larger into out: in tiles, each with a margin of what is
    // around it, so that the video memory it takes stays bounded whatever the size of the part (UpscaleNet::mostPixels).
    // With CUDA failing, Fast goes on with the shaders for good; Detailed, which is never needed, is given up.
    // Else as Run, but with CUDA where there is one. stats: of all of them. out can be opened on another device of the adapter: a keyed mutex, its key 1.
    bool RunPart(UpscaleModel model, ID3D11Texture2D* image, uint32_t w, uint32_t h, const Rect& inner, bool gray, const std::function<bool()>& stop,
                 Microsoft::WRL::ComPtr<ID3D11Texture2D>& out, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& outSrv, std::string& err,
                 Stats* stats = nullptr);

    // The same from memory into memory, tile by tile (RunPart).
    bool RunPixels(const UpscalePixels& ask, std::string& err, Stats& stats);

    // What Run would take for w x h, RunPart for a part, ms, from the speed of the runs so far (0: none yet).
    double EstimateMs(UpscaleModel model, uint32_t w, uint32_t h) const;
    double EstimatePartMs(UpscaleModel model, uint32_t w, uint32_t h, const Rect& inner) const;
    // The speed: multiplications a ms. Fast's is kept between runs of Deneb, so that the first one is not a guess, and is
    // Detailed's too until that has run (which is quicker than that by a third). OwnSpeed: 0 until then.
    double OwnSpeed(UpscaleModel model) const { return speed_[model].load(std::memory_order_relaxed); }
    double Speed(UpscaleModel model) const { const double own = OwnSpeed(model); return own > 0 ? own : OwnSpeed(kUpscaleFast); }
    void SetSpeed(double macsPerMs) { speed_[kUpscaleFast] = macsPerMs; }
    // While on, an NVIDIA GPU runs at its full clock whatever it has to do (what Reflex calls its boost). At rest it is at
    // a tenth of it, and takes 0.1 s of work to come up: longer than most runs. Off again as soon as the run is over.
    // Nothing on another GPU. Some 10 ms: not on the UI thread.
    void FullClock(bool on);
    // Lets the textures go (the weights and shaders stay). Some ms, and it waits for a run: not on the UI thread.
    void Trim();

    static constexpr double kPieceMs = 8;

private:
    struct Array {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
        uint32_t w = 0, h = 0, slices = 0;
    };
    struct Step;
    struct Tile { Rect inner, outer; };
    static std::vector<Tile> Tiles(const UpscaleNet& net, uint32_t w, uint32_t h, const Rect& inner);
    bool Shaders(UpscaleModel model, std::string& err);
    void Learn(UpscaleModel model, double macs, double ms);
    bool Make(Array& a, uint32_t w, uint32_t h, uint32_t slices, std::string& err);
    static std::vector<Step> Plan(const UpscaleNet& net, uint32_t w, uint32_t h);
    bool Wait(double& ms, std::string& err);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    std::mutex busy_;                    // of a run, or Trim
    std::unique_ptr<UpscaleCuda> cuda_;  // null: the shaders, made when there is no CUDA, or no more
    File files_[kUpscaleModels];         // the weights
    struct Net {                         // for the shaders: empty until it is run with them
        std::vector<Microsoft::WRL::ComPtr<ID3D11ComputeShader>> shaders;
        std::vector<Microsoft::WRL::ComPtr<ID3D11Buffer>> weights;
    } nets_[kUpscaleModels];
    Microsoft::WRL::ComPtr<ID3D11Buffer> step_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_;
    std::vector<Array> arrays_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context4_;
    Microsoft::WRL::ComPtr<ID3D11Fence> fence_;
    Microsoft::WRL::ComPtr<ID3D11Query> query_;  // without a fence: polled
    uint64_t fenceValue_ = 0;
    int (__cdecl* setSleepMode_)(IUnknown*, void*) = nullptr;  // NvAPI_D3D_SetSleepMode
    std::unique_ptr<void, decltype(&CloseHandle)> event_{nullptr, &CloseHandle};
    std::atomic<double> speed_[kUpscaleModels] = {};
    std::string note_;
};

} // namespace deneb
