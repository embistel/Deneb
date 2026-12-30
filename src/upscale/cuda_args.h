#pragma once
// What cuda.cpp hands to a kernel of kernels.cu (compiled by both cl and nvcc).
#include <cstdint>

namespace deneb {

constexpr int kCudaBorder = 3;  // pixels of zeros around the features: the 7x7's reach
constexpr int kCudaWarps = 4;   // warps in a block of the convolutions

// Features in GPU memory, half floats: `stride` pixels a row with the border; `top`: the row of the grid that is its first.
struct CudaMap {
    void* data = nullptr;
    int32_t stride = 0, top = 0;
};

// One launch: rows [row, end) of a layer's grid, width x height.
struct CudaStep {
    CudaMap in, out, add, add2;       // add2: null, or a second one to add
    const void* weights = nullptr;
    const float* bias = nullptr;
    int32_t width = 0, height = 0, row = 0, end = 0;
    const uint8_t* image = nullptr;   // the first and the last layer: 4 bytes a pixel, or 1; gray: only the first counts
    uint8_t* result = nullptr;        // RGBA, imageWidth * 4 a row
    uint32_t imagePitch = 0, pixelBytes = 4;
    int32_t imageWidth = 0, imageHeight = 0, gray = 0;
};

}  // namespace deneb
