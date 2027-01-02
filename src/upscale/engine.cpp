// DenebUpscale.dll: the upscaling engine (upscaler.h) as Deneb.exe has it (api.h).
#include "api.h"
#include "upscaler.h"

#include "util.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <memory>

namespace deneb {

using Microsoft::WRL::ComPtr;

namespace {

constexpr WORD kWeights = 200;     // res/upscale.rc: Fast's, and Detailed's after
constexpr double kTimingMs = 250;  // a GPU that seems too slow is timed for that long: it may only be waking up

void Put(char* to, size_t size, const std::string& text)
{
    if (to && size) snprintf(to, size, "%s", text.c_str());
}

class Engine final : public UpscaleEngine {
public:
    bool Open(ID3D11Device* renderer, double speed, std::string& err)
    {
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&Put), &self);
        Upscaler::File files[kUpscaleModels];
        for (WORD i = 0; i < kUpscaleModels; ++i) {
            const HRSRC res = self ? FindResourceW(self, MAKEINTRESOURCEW(kWeights + i), RT_RCDATA) : nullptr;
            const HGLOBAL data = res ? LoadResource(self, res) : nullptr;
            files[i] = {data ? static_cast<const uint8_t*>(LockResource(data)) : nullptr, res ? SizeofResource(self, res) : 0};
            if (!files[i].data) { err = "no weights"; return false; }
        }
        up_.SetSpeed(speed);
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        return Upscaler::OwnDevice(renderer, device, context, err) &&
               up_.Create(device.Get(), context.Get(), files, err);
    }
    std::string TakeNote() { return up_.TakeNote(); }

    void Run(const UpscaleAsk& ask, UpscaleAnswer& answer) override
    {
        answer = {};
        std::string err;
        up_.FullClock(true);
        try {
            Upscale(ask, answer, err);
        } catch (const std::exception& e) {
            err = e.what();
        }
        up_.FullClock(false);
        Put(answer.err, sizeof answer.err, err);
        Put(answer.note, sizeof answer.note, up_.TakeNote());
    }
    bool RunPixels(const UpscalePixels& ask, UpscaleAnswer& answer) override
    {
        answer = {};
        bool ok = false;
        std::string err;
        up_.FullClock(true);
        try {
            ok = up_.RunPixels(ask, err, answer.stats);
        } catch (const std::exception& e) {
            err = e.what();
        }
        up_.FullClock(false);
        Put(answer.err, sizeof answer.err, err);
        Put(answer.note, sizeof answer.note, up_.TakeNote());
        return ok;
    }
    double Estimate(UpscaleModel model, uint32_t w, uint32_t h, const PixelRect& inner, bool own) const override
    {
        return own && up_.OwnSpeed(model) <= 0 ? 0 : up_.EstimatePartMs(model, w, h, inner);
    }
    double Speed() const override { return up_.Speed(kUpscaleFast); }
    const char* Backend() const override { return up_.Backend(); }
    void Trim() override { up_.Trim(); }
    void Release() override { delete this; }

private:
    void Upscale(const UpscaleAsk& ask, UpscaleAnswer& answer, std::string& err)
    {
        // The pixels, on this device.
        ComPtr<ID3D11Texture2D> image;
        ComPtr<IDXGIKeyedMutex> key;
        ComPtr<IDXGIResource> res;
        HANDLE handle = nullptr;
        HRESULT hr = ask.image ? ask.image->QueryInterface(IID_PPV_ARGS(&res)) : E_POINTER;
        if (SUCCEEDED(hr)) hr = res->GetSharedHandle(&handle);
        if (SUCCEEDED(hr)) hr = up_.Device()->OpenSharedResource(handle, IID_PPV_ARGS(&image));
        if (SUCCEEDED(hr)) hr = image.As(&key);
        if (SUCCEEDED(hr)) hr = key->AcquireSync(1, 2000);
        if (hr != S_OK) { err = Format("the pixels did not arrive (0x%08lX)", hr); return; }  // (WAIT_TIMEOUT too)
        const std::unique_ptr<IDXGIKeyedMutex, void (*)(IDXGIKeyedMutex*)> held(key.Get(), [](IDXGIKeyedMutex* k) { k->ReleaseSync(0); });

        const std::function<bool()> stop = [&ask] { return ask.stop && ask.stop(ask.of); };
        const auto estimate = [&](UpscaleModel m) { return up_.EstimatePartMs(m, ask.w, ask.h, ask.inner); };
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> srv;
        // What an earlier run of Deneb found too slow may have been on battery: timed once more.
        if (ask.mostMs > 0 && ask.model == kUpscaleFast && !timed_ && estimate(kUpscaleFast) > ask.mostMs) up_.SetSpeed(0);
        if (ask.mostMs > 0 && up_.Speed(kUpscaleFast) <= 0 && !stop()) {
            // A GPU not timed yet: a small part first, twice (the driver may compile the shaders in the first run), and while
            // that is too slow again: a GPU at its idle clock takes 0.1 s of work to come up.
            const PixelRect corner{0, 0, std::min(ask.w, 160u), std::min(ask.h, 120u)};
            const double at = NowMs();
            bool ok = true;
            for (int i = 0; ok && (i < 2 || (NowMs() - at < kTimingMs && estimate(kUpscaleFast) > ask.mostMs)); ++i)
                ok = up_.RunPart(kUpscaleFast, image.Get(), ask.w, ask.h, corner, ask.gray, stop, tex, srv, err);
            answer.probeMs = NowMs() - at;
            if (!ok) { up_.SetSpeed(0); return; }  // (stopped half-way: not known yet)
            timed_ = answer.timed = true;
        }
        if (stop()) return;
        answer.estimate = estimate(ask.model);
        if (ask.mostMs > 0 && answer.estimate > ask.mostMs) { answer.slow = true; return; }
        if (up_.RunPart(ask.model, image.Get(), ask.w, ask.h, ask.inner, ask.gray, stop, tex, srv, err, &answer.stats)) answer.result = tex.Detach();
    }

    Upscaler up_;
    bool timed_ = false;  // by this engine, not from an earlier run of Deneb
};

}  // namespace
}  // namespace deneb

extern "C" __declspec(dllexport) deneb::UpscaleEngine* __cdecl DenebUpscaleOpen(uint32_t api, ID3D11Device* renderer, double speed, char* err,
                                                                                size_t errSize, char* note, size_t noteSize)
{
    using namespace deneb;
    if (api != kUpscaleApi) return nullptr;
    std::string why;
    try {
        auto engine = std::make_unique<Engine>();
        const bool ok = engine->Open(renderer, speed, why);
        Put(note, noteSize, engine->TakeNote());
        if (ok) return engine.release();
    } catch (const std::exception& e) {
        why = e.what();
    }
    Put(err, errSize, why.empty() ? "no engine" : why);
    return nullptr;
}
static_assert(std::is_same_v<decltype(&DenebUpscaleOpen), deneb::UpscaleOpenFn>);
