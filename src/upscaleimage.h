#pragma once
// DenebUpscale.dll loaded, and an image enlarged with it for a file: Save as and Save to, from 150% up, when the
// user chose it there. (What is on screen: upscaleview.cpp.)
#include "image.h"
#include "upscale/api.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <memory>
#include <mutex>
#include <string>

namespace deneb {

// An engine of DenebUpscale.dll, beside Deneb.exe; the DLL is loaded the first time, for good (CUDA's runtime in it does not
// like to go). Null: err. Any thread but the window's.
std::shared_ptr<UpscaleEngine> OpenUpscaleEngine(ID3D11Device* renderer, double speed, std::string& err);

// A DICOM or a FITS image: its pixels are measurements, to which a network would add what was not measured.
bool MeasuredImage(const Image& img);
// Pixels of the kind the networks take: 8-bit, RGB or gray.
bool UpscalerTakes(const Image& img);

class ImageUpscaler {
public:
    ImageUpscaler(ID3D11Device* renderer, UpscaleModel model, double speed) : renderer_(renderer), model_(model), speed_(speed) {}

    // Whether w x h made toW x toH is enlarged enough for it: 150 % or more, both sides one and a half times as long (or the
    // half pixel short of it that rounding to whole pixels takes).
    static bool Enlarges(uint32_t w, uint32_t h, uint32_t toW, uint32_t toH)
    {
        return 2 * uint64_t(toW) + 1 >= 3 * uint64_t(w) && 2 * uint64_t(toH) + 1 >= 3 * uint64_t(h);
    }
    // In a few words why not this image, for the dialogs; null when it can. (Looks through the alpha of an RGBA one.)
    static const wchar_t* Not(const Image& img);

    // img at w x h: made 4 times larger by the network, then to that size with ResizeImage's filter, a strip at a time, so that
    // it takes some 200 MB besides the two images however large they are. Null: cancelled (err empty) or failed.
    // Any thread but the window's; of several, one after another.
    ImagePtr Resize(const Image& img, uint32_t w, uint32_t h, Progress& progress, std::string& err);
    // The engine goes, with its video memory (some ms: not on the window's thread).
    void Close();
    const wchar_t* Name() const { return model_ == kUpscaleDetailed ? L"Detailed" : L"Fast"; }

private:
    Microsoft::WRL::ComPtr<ID3D11Device> renderer_;
    UpscaleModel model_;
    double speed_;
    std::timed_mutex busy_;
    std::shared_ptr<UpscaleEngine> engine_;
    std::string failed_;  // why there is none: not tried again
};

} // namespace deneb
