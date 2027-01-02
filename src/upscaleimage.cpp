#include "upscaleimage.h"

#include "util.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <iterator>

namespace deneb {

std::shared_ptr<UpscaleEngine> OpenUpscaleEngine(ID3D11Device* renderer, double speed, std::string& err)
{
    static std::mutex once;
    static UpscaleOpenFn open = nullptr;
    {
        const std::lock_guard lock(once);
        if (!open) {
            const double t0 = NowMs();
            wchar_t buf[MAX_PATH * 4];
            const std::wstring dll = DirectoryOf(std::wstring(buf, GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf))))) + L"\\" + kUpscaleDll;
            if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) { err = "DenebUpscale.dll is not beside Deneb.exe"; return nullptr; }
            // That file and no other; what it needs is Windows' own.
            const HMODULE m = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!m) { err = Format("DenebUpscale.dll does not load (error %lu)", GetLastError()); return nullptr; }
            open = reinterpret_cast<UpscaleOpenFn>(GetProcAddress(m, kUpscaleOpen));
            if (!open) { FreeLibrary(m); err = "DenebUpscale.dll is not Deneb's"; return nullptr; }
            Log("upscale: DenebUpscale.dll loaded in %.1f ms, %.0f ms after Deneb's start", NowMs() - t0, MsSinceProcessStart());
        }
    }
    char why[256] = "DenebUpscale.dll is of another version of Deneb", note[256] = "";
    UpscaleEngine* const engine = open(kUpscaleApi, renderer, speed, why, sizeof why, note, sizeof note);
    if (note[0]) Log("upscale: %s", note);
    if (!engine) { err = why; return nullptr; }
    return {engine, [](UpscaleEngine* e) { e->Release(); }};
}

bool MeasuredImage(const Image& img) { return img.format.rfind("DICOM", 0) == 0 || img.format.rfind("FITS", 0) == 0; }

bool UpscalerTakes(const Image& img)
{
    return img.type == PixelType::U8 && !img.IsRawBayer() && !img.IsCmyk() && !img.color.IsHdr() && !img.complexSamples;
}

const wchar_t* ImageUpscaler::Not(const Image& img)
{
    if (MeasuredImage(img)) return L"not for DICOM and FITS images";
    if (!UpscalerTakes(img)) return L"for 8-bit RGB and gray images";
    if (img.srcChannels != 2 && img.srcChannels != 4) return nullptr;
    if (img.srcChannels == 2 || img.channels != 4 || img.pixels.size() < img.TotalBytes()) return L"not for images with transparency";
    std::atomic<bool> clear{false};
    ParallelRange(img.height, 64, [&](size_t from, size_t to) {
        for (size_t y = from; y < to && !clear.load(std::memory_order_relaxed); ++y) {
            const uint8_t* const row = img.Row(uint32_t(y));
            uint8_t all = 255;
            for (uint32_t x = 0; x < img.width; ++x) all &= row[size_t(x) * 4 + 3];
            if (all != 255) clear = true;
        }
    });
    return clear ? L"not for images with transparency" : nullptr;
}

ImagePtr ImageUpscaler::Resize(const Image& img, uint32_t w, uint32_t h, Progress& progress, std::string& err)
{
    err.clear();
    std::unique_lock lock(busy_, std::defer_lock);
    while (!lock.try_lock_for(std::chrono::milliseconds(30)))
        if (progress.Cancelled()) return nullptr;
    if (!failed_.empty()) { err = failed_; return nullptr; }
    const double t0 = NowMs();
    if (!engine_ && !(engine_ = OpenUpscaleEngine(renderer_.Get(), speed_, failed_))) { err = failed_; return nullptr; }
    const double opened = NowMs();
    // Strips of a tile's rows, all alike; less of a very wide image, for the memory (64 bytes a pixel).
    const uint32_t most = std::clamp(uint32_t(4194304 / img.width), 128u, kUpscaleRows[model_]);
    const uint32_t rows = (img.height + (img.height + most - 1) / most - 1) / ((img.height + most - 1) / most);
    progress.SetTotal(uint64_t(img.width) * img.height);
    double gpu = 0;
    ImagePtr out = ResizeMade(img, 4, rows * 4, w, h, [&](uint32_t y, uint32_t n, uint8_t* to, size_t pitch) {
        UpscalePixels ask;
        ask.model = model_;
        ask.image = img.pixels.data();
        ask.pitch = img.RowBytes();
        ask.channels = img.channels;
        ask.w = img.width;
        ask.h = img.height;
        ask.inner = {0, y / 4, img.width, n / 4};
        ask.out = to;
        ask.outPitch = pitch;
        ask.stop = [](void* of) -> bool { return static_cast<Progress*>(of)->Cancelled(); };
        ask.done = [](void* of, uint64_t pixels) { static_cast<Progress*>(of)->Add(pixels); };
        ask.of = &progress;
        UpscaleAnswer answer;
        const bool ok = engine_->RunPixels(ask, answer);
        if (answer.note[0]) Log("upscale: %s", answer.note);
        gpu += answer.stats.ms;
        if (!ok) err = answer.err;
        return ok;
    });
    Log("upscale %ux%u to %ux%u for a file: %s, %s, %ls, %.0f ms, %.0f of them the GPU's; made ready %.0f", img.width, img.height, w, h,
        out ? "done" : err.empty() ? "stopped" : err.c_str(), engine_->Backend(), Name(), NowMs() - t0, gpu, opened - t0);
    return out;
}

void ImageUpscaler::Close()
{
    const std::lock_guard lock(busy_);
    engine_.reset();
}

} // namespace deneb
