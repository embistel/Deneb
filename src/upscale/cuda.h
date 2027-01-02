#pragma once
// The upscaling networks on an NVIDIA GPU's matrix units, through CUDA (kernels.cu): several times as fast as the
// Direct3D 11 shaders on the same GPU. For Upscaler (upscaler.h), which has those to fall back on.
#include <d3d11.h>
#include <windows.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "net.h"

namespace deneb {

class UpscaleCuda {
public:
    // On the GPU of a Direct3D 11 device whose immediate context nothing else uses meanwhile. Null (err) without NVIDIA's CUDA
    // driver, on a GPU without matrix units, or built without it.
    // Starts CUDA when nothing in Deneb has yet: not on the UI thread, as all of it.
    static std::unique_ptr<UpscaleCuda> Make(ID3D11Device* device, ID3D11DeviceContext* context, std::string& err);
    ~UpscaleCuda();

    // Whether a network's weights are on the GPU; and there with them.
    bool Has(UpscaleModel model) const;
    bool Load(UpscaleModel model, const UpscaleWeights& weights, std::string& err);

    // The texture to put an image of w x h into (R8 or RGBA8), at its upper left corner; Run then makes it 4 times larger,
    // with that network, into that of Result (RGBA8). Both are larger than asked for, so that they serve the next sizes too.
    // Null: failed (err).
    ID3D11Texture2D* Image(UpscaleModel model, uint32_t w, uint32_t h, DXGI_FORMAT format, std::string& err);
    ID3D11Texture2D* Result() const;

    struct Stats {
        double ms = 0, longest = 0;  // in all, less what stop took; the longest piece
        uint32_t pieces = 0;
        double macs = 0;             // the multiplications of it
        uint64_t videoBytes = 0;
    };
    // gray: only the first channel counts. The work goes to the GPU in pieces of about pieceMs, by `speed` (multiplications
    // a ms; 0: not known); stop is asked between them. False when stopped (err empty) or failed.
    bool Run(bool gray, double pieceMs, double speed, const std::function<bool()>& stop, Stats& stats, std::string& err);
    // Lets the memory for the features and the textures go.
    void Trim();

private:
    UpscaleCuda();
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace deneb
