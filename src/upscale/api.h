#pragma once
// What Deneb.exe and DenebUpscale.dll know of each other. The DLL holds all there is to upscaling (the network's weights,
// its Direct3D shaders and CUDA kernels, and what runs them): Deneb.exe is as small and starts as if there were none, and
// loads the DLL when a view is first upscaled (upscaleview.cpp), long after its start; never with Upscaling off.
//
// Each has a C runtime of its own. So plain data and virtual functions only: no memory of one is freed by the other,
// and no exception goes from one to the other.
#include <d3d11.h>

#include <cstddef>
#include <cstdint>

namespace deneb {

// A rectangle of an image's pixels.
struct PixelRect {
    uint32_t x = 0, y = 0, w = 0, h = 0;
    bool Meets(const PixelRect& r) const { return r.x < x + w && x < r.x + r.w && r.y < y + h && y < r.y + r.h; }
    bool Holds(const PixelRect& r) const { return r.x >= x && r.y >= y && r.x + r.w <= x + w && r.y + r.h <= y + h; }
};

// The two networks there are, one design in two sizes: Detailed takes 5 times as long, and draws lines and textures closer
// to what they are, with less that is not there.
enum UpscaleModel : uint32_t { kUpscaleFast, kUpscaleDetailed, kUpscaleModels };

// The rows and columns of the image taken along around the part wanted: the network looks that far (Fast's result at
// the part's edge is within 1/255 of the whole image's from 48 on, 5/255 at 32).
constexpr uint32_t kUpscaleMargin = 32;

struct UpscaleStats {
    double ms = 0;        // from the first piece of work to the end of the last
    double longest = 0;   // the longest piece the GPU had at once, ms
    uint32_t pieces = 0;
    uint64_t videoBytes = 0;
};

// The part `inner` of a texture (w x h, 8-bit, RGB or, gray, its first channel), 4 times larger.
struct UpscaleAsk {
    UpscaleModel model = kUpscaleFast;
    ID3D11Texture2D* image = nullptr;  // of the renderer's device, shared; its keyed mutex is at key 1, and at 0 after
    uint32_t w = 0, h = 0;
    PixelRect inner;
    bool gray = false;
    double mostMs = 0;                 // > 0: only when the GPU does it within that; one not timed yet is, first
    bool(__cdecl* stop)(void* of) = nullptr;  // asked between two pieces of the work: true ends it; it may take its time
    void* of = nullptr;
};
struct UpscaleAnswer {
    ID3D11Texture2D* result = nullptr;  // RGBA8, shared, its keyed mutex at key 1; the caller's to release. Null: stopped, slow or failed
    bool slow = false;                  // mostMs was not enough
    bool timed = false;                 // the GPU was timed for it
    double estimate = 0, probeMs = 0;   // what it was thought to take; the timing
    UpscaleStats stats;
    char err[256] = {};                 // empty: not failed
    char note[256] = {};                // for the log
};

// The part `inner` of an image in memory (w x h of any size, 8-bit), 4 times larger into memory: for a file.
struct UpscalePixels {
    UpscaleModel model = kUpscaleFast;
    const uint8_t* image = nullptr;
    size_t pitch = 0;
    uint32_t channels = 4;             // 4: RGBA, opaque; 1: gray
    uint32_t w = 0, h = 0;
    PixelRect inner;
    uint8_t* out = nullptr;            // 4 inner.w x 4 inner.h, as many channels
    size_t outPitch = 0;
    bool(__cdecl* stop)(void* of) = nullptr;                    // as UpscaleAsk's
    void(__cdecl* done)(void* of, uint64_t pixels) = nullptr;   // now and then: so many pixels of inner more are made
    void* of = nullptr;
};
// The rows of an image that are best made at once: a tile's, without its margins (net.h).
constexpr uint32_t kUpscaleRows[kUpscaleModels] = {736, 504};

// All of it on any thread but the window's, except Estimate, Speed and Backend; one Run or RunPixels at a time.
class UpscaleEngine {
public:
    virtual void Run(const UpscaleAsk& ask, UpscaleAnswer& answer) = 0;
    // Of the answer: err and note, stats. False when stopped (err empty) or failed.
    virtual bool RunPixels(const UpscalePixels& ask, UpscaleAnswer& answer) = 0;
    // What Run would take, ms, from the speed of the runs so far (0: none yet); own: of runs of this model, else 0.
    virtual double Estimate(UpscaleModel model, uint32_t w, uint32_t h, const PixelRect& inner, bool own = false) const = 0;
    // The speed, of Fast's runs: multiplications a ms. Kept between runs of Deneb, so that the first one is not a guess.
    virtual double Speed() const = 0;
    virtual const char* Backend() const = 0;  // "CUDA" or "Direct3D"
    virtual void Trim() = 0;                  // lets the working textures go; waits for a run
    virtual void Release() = 0;               // the end of it

protected:
    ~UpscaleEngine() = default;
};

// Goes up with every change of this file: a DLL of another version of Deneb is not used.
constexpr uint32_t kUpscaleApi = 3;
constexpr wchar_t kUpscaleDll[] = L"DenebUpscale.dll";
constexpr char kUpscaleOpen[] = "DenebUpscaleOpen";  // its one export

// An engine on the adapter the renderer's device is on. speed: of an earlier run of Deneb, 0 not known. Null: err, or,
// with another api than the DLL's, null and err untouched.
using UpscaleOpenFn = UpscaleEngine*(__cdecl*)(uint32_t api, ID3D11Device* renderer, double speed, char* err, size_t errSize, char* note,
                                               size_t noteSize);

} // namespace deneb
