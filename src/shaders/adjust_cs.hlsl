// Bakes the adjustment (curves, tone, light, colour: adjust.hlsl) in for saving: reads the
// full-resolution texture of one tile and writes the adjusted samples of a rectangle of the image, one dispatch per
// tile. The output is planar, one buffer per channel (gray, gray + alpha, RGB, RGBA: what nvJPEG2000 takes as it
// is), rows padded to 4 bytes. A thread writes whole uints only (4 bytes x samples per thread), so no two threads
// of a dispatch touch the same uint. The uints are counted from the rectangle's left edge, so a tile edge can cut
// one (a rectangle starting at x = 1 in 8-bit: the uint of x = 8189..8192 has three samples in the left tile and
// one in the right). Both dispatches write it, each its own bytes, the other tile's kept as they are (read back:
// one dispatch on a UAV ends before the next starts), in whichever order the tiles come. Bytes past the rectangle
// are row padding: 0. The arithmetic is the image shader's, so what was on screen is what gets written. The planes are typed R32_UINT buffers (no raw views, no misc flags): CUDA maps
// them as they are when a .jph is saved.

#include "adjust.hlsl"

cbuffer ApplyCB : register(b0)
{
    int4   gRegion;      // x0, y0, x1, y1: the part of the image being written by this dispatch
    int2   gOutOrigin;   // x, y of the rectangle the planes cover
    int2   gTileOrigin;  // x, y of this tile in the image
    uint4  gLayout;      // bytes per row of a plane, bytes per plane, planes, samples per thread
    float4 gFormat;      // x: texture value -> native units (255, 65535, 1), y: bytes per sample, z: colour planes
    int4   gOutEnd;      // x: past the rectangle the planes cover
};

Texture2D<float4> gTex : register(t0);
RWBuffer<uint> gPlane0 : register(u0);
RWBuffer<uint> gPlane1 : register(u1);
RWBuffer<uint> gPlane2 : register(u2);
RWBuffer<uint> gPlane3 : register(u3);

[numthreads(64, 8, 1)]
void CSAdjust(uint3 gid : SV_GroupID, uint3 tid : SV_GROUPThreadID)
{
    const uint spt = gLayout.w, bytes = uint(gFormat.y);
    // The first thread's uint holds x0 (gRegion.x), the tile's first column of the rectangle, wherever in it.
    const int start = gOutOrigin.x + (gRegion.x - gOutOrigin.x) / int(spt) * int(spt);
    const int sx = start + int(gid.x * 64 * spt + tid.x * spt);
    const int sy = gRegion.y + int(gid.y * 8 + tid.y);
    if (sy >= gRegion.w || sx >= gRegion.z) return;
    const int lx = sx - gTileOrigin.x, ly = sy - gTileOrigin.y;
    const uint row = uint(sy - gOutOrigin.y) * gLayout.x + uint(sx - gOutOrigin.x) * bytes;
    const bool isRgb = uint(gFormat.z) >= 3;
    uint packed[4] = {0, 0, 0, 0};
    uint keep = 0;  // the bytes of another tile's samples: its dispatch writes them
    [unroll] for (uint k = 0; k < 4; ++k) {
        [branch] if (k >= spt) break;
        const int x = sx + int(k);
        [branch] if (x < gRegion.x || (x >= gRegion.z && x < gOutEnd.x)) {
            keep |= (bytes == 4 ? 0xFFFFFFFFu : ((1u << (8 * bytes)) - 1u)) << (k * 8 * bytes);
            continue;
        }
        [branch] if (x < gRegion.z) {  // past the rectangle: padding bytes, left at 0
            precise float4 raw = gTex.Load(int3(lx + int(k), ly, 0)) * gFormat.x;
            if (gAdjInteger) raw = round(raw);   // UNORM decode and back: the exact code
            float4 outv = raw;                   // alpha (after the colour planes) is never adjusted
            const float2 pos = float2(float(sx + int(k)), float(sy));
            if (isRgb) {
                outv.rgb = AdjustColor(raw.rgb, pos);
            } else {
                outv.r = AdjustValue(raw.r, AdjustAt(pos));
            }
            const uint shift = k * 8 * bytes;
            if (gAdjInteger) {
                packed[0] |= uint(outv.r) << shift;
                packed[1] |= uint(outv.g) << shift;
                packed[2] |= uint(outv.b) << shift;
                packed[3] |= uint(outv.a) << shift;
            } else {
                packed[0] |= asuint(outv.r) << shift;
                packed[1] |= asuint(outv.g) << shift;
                packed[2] |= asuint(outv.b) << shift;
                packed[3] |= asuint(outv.a) << shift;
            }
        }
    }
    const uint index = row >> 2;  // whole uints inside one row (the row pitch is a multiple of 4)
    [branch] if (keep != 0) {     // a uint a tile edge cuts: this tile's bytes only
        gPlane0[index] = (gPlane0[index] & keep) | packed[0];
        if (gLayout.z > 1) gPlane1[index] = (gPlane1[index] & keep) | packed[1];
        if (gLayout.z > 2) gPlane2[index] = (gPlane2[index] & keep) | packed[2];
        if (gLayout.z > 3) gPlane3[index] = (gPlane3[index] & keep) | packed[3];
        return;
    }
    gPlane0[index] = packed[0];   // every plane is its own buffer
    if (gLayout.z > 1) gPlane1[index] = packed[1];
    if (gLayout.z > 2) gPlane2[index] = packed[2];
    if (gLayout.z > 3) gPlane3[index] = packed[3];
}
