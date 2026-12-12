// The histogram under the curve (C key): 256 bins of gray, or of R, G and B, from a sparse grid of samples of the
// image's own textures (every step-th pixel each way, about a quarter of a million in all). A feel for where the
// values lie, not a count to read: one dispatch per tile, every one adding into the same bins.

cbuffer HistCB : register(b0)
{
    uint4  gHistGrid;   // x, y: the first sample in the tile; z, w: samples across and down in this tile
    uint4  gHistStep;   // x: step between samples (pixels); y: 1 gray, 3 RGB
    float4 gHistScale;  // x: texture value -> 0..1 of the image's nominal range
};

Texture2D<float4> gTex : register(t0);
RWByteAddressBuffer gBins : register(u0);  // 3 x 256 uints: gray (or R), G, B

groupshared uint sBins[768];

[numthreads(16, 16, 1)]
void CSHist(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
    uint k;
    for (k = gi; k < 768; k += 256) sBins[k] = 0;
    GroupMemoryBarrierWithGroupSync();
    const uint2 cell = gid.xy * 16 + tid.xy;
    if (cell.x < gHistGrid.z && cell.y < gHistGrid.w) {
        const int2 p = int2(gHistGrid.xy + cell * gHistStep.x);
        const float3 v = gTex.Load(int3(p, 0)).rgb * gHistScale.x;
        const uint3 b = uint3(clamp(v * 256.0, 0.0, 255.0));
        // A NaN (an undefined pixel: a FITS BLANK, the edge of a registered frame) is not counted. Tested on the bits,
        // which the compiler cannot fold away as it may isnan().
        const bool3 undef = (asuint(v) & 0x7fffffffu) > 0x7f800000u;
        if (!undef.r) InterlockedAdd(sBins[b.r], 1);
        if (gHistStep.y >= 3) {
            if (!undef.g) InterlockedAdd(sBins[256 + b.g], 1);
            if (!undef.b) InterlockedAdd(sBins[512 + b.b], 1);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    for (k = gi; k < 768; k += 256)
        if (sBins[k]) gBins.InterlockedAdd(k * 4, sBins[k]);
}
