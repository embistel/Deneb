#pragma once
// The two networks of WinkyUpscaler 2 (WinkyNet, one design in two sizes) and their weights, for both of the backends.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "api.h"

namespace deneb {

// Sizes in channels, multiples of 16.
struct UpscaleNet {
    const char* name;
    int trunk, blocks;       // of the half resolution, and how many blocks of it
    int detail, pre, post;   // of the full resolution, and its blocks before the trunk and after
    int up2, up4;            // of the picture enlarged 2 and 4 times
    // A view is cut into tiles of at most so many pixels, their margins with them, for the video memory (some 400 MB).
    uint32_t mostPixels;
    // What a tile takes along of the image around it, but where the view ends (kUpscaleMargin): Detailed looks farther, and
    // with 32 its tiles were up to 36/255 off beside a seam, with 64 up to 6, 0.04 on average.
    uint32_t margin;
    int bandRows;            // rows of the image the enlarging layers make at once (at 4x they take the most memory)
};
inline constexpr UpscaleNet kUpscaleNets[kUpscaleModels] = {{"Fast", 128, 7, 32, 0, 1, 16, 8, 640 * 1024, 32, 128},
                                                             {"Detailed", 192, 20, 64, 1, 2, 32, 16, 400 * 1024, 64, 64}};

// The weights out of a file of tools/make_upscale_weights.py: half floats, and how many float4s each block has of them.
struct UpscaleWeights {
    std::vector<uint32_t> sizes;
    std::vector<uint16_t> half;
};
bool ReadWeights(const uint8_t* file, size_t bytes, UpscaleWeights& w, std::string& err);

}  // namespace deneb
