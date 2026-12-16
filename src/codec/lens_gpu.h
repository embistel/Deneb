#pragma once

// The lens correction done inside the X-Trans develop (xtrans_gpu.cpp), on its device and under its lock: the develop
// writes its rows into a ring of rows on the GPU, and each band of the corrected picture is worked out from the ring as
// soon as the rows it reads are there (lens_cs.hlsl CSWarpRing), then read back. The developed picture is neither read
// back nor uploaded again, as it is when the correction follows the develop (WarpRgbLensGpu); the pixels are the same.

#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11UnorderedAccessView;

namespace deneb {

struct Image;
struct LensWarp;

class LensRing {
public:
    LensRing();
    ~LensRing();
    LensRing(const LensRing&) = delete;
    LensRing& operator=(const LensRing&) = delete;

    // The bands and the ring for a w x h picture developed `step` rows at a time (from the top). false (why): not this
    // way (the ring would pass 96 MB, or a band would need rows the ring no longer holds): develop, then correct.
    bool Plan(const LensWarp& warp, uint32_t w, uint32_t h, uint32_t step, std::string& why);
    // Rows the ring holds, a multiple of step: image row y at y % Rows().
    uint32_t Rows() const;
    // Its buffers on dev (the ring itself is the develop's: a structured buffer of uint2, R | G << 16, B | A << 16).
    bool Make(ID3D11Device* dev, std::string& err);
    // Rows [0, developed) are in the ring: works out every band they complete and reads the one before back into out
    // (RGBA16, w x h). It binds its own state: the develop's is to be bound again after.
    bool Advance(ID3D11DeviceContext* ctx, ID3D11UnorderedAccessView* ring, uint32_t developed, Image& out,
                 std::string& err);
    // Once every row is developed: the last band read back.
    bool Finish(ID3D11DeviceContext* ctx, Image& out, std::string& err);
    // For the log: bands of how many rows, and how many.
    uint32_t BandRows() const;
    size_t Bands() const;

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace deneb
