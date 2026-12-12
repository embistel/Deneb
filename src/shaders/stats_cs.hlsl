// Exact counts of the values of an 8- or 16-bit image for the auto stretch (stretch.h: the median and the MADN come
// from them, the same numbers the CPU gets). Every pixel of a tile is counted (CSCount), one dispatch per tile, all
// adding into the same counts; then the copies are summed (CSSum).
//
// A sky background puts most pixels in a few hundred bins: one copy of the bins would have thousands of threads adding
// into the same few addresses. So there are gCount.y copies of them, each thread group adding into the one its
// position picks, and CSSum adds the copies up.

cbuffer StatsCB : register(b0)
{
    uint4  gTile;   // x, y: tile size; z: channels counted (1: the first, 3: R, G, B); w: bins (256 or 65536)
    uint4  gCount;  // x: groups across the tile; y: copies of the bins
    float4 gScale;  // x: texture value (UNORM 0..1) -> code (255 or 65535)
};

Texture2D<float4> gTex : register(t0);
RWByteAddressBuffer gCounts : register(u0);  // copies x channels x bins uints
RWByteAddressBuffer gSum : register(u1);     // channels x bins uints

[numthreads(16, 16, 1)]
void CSCount(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID)
{
    if (id.x >= gTile.x || id.y >= gTile.y) return;
    // UNORM: the stored code k is read as k / (2^n - 1), which the scale and the rounding take back to k exactly.
    const uint3 code = min(uint3(gTex.Load(int3(id.xy, 0)).rgb * gScale.x + 0.5), gTile.www - 1);
    const uint copy = (gid.y * gCount.x + gid.x) % gCount.y;
    const uint base = copy * gTile.z * gTile.w;
    gCounts.InterlockedAdd((base + code.r) * 4, 1);
    if (gTile.z >= 3) {
        gCounts.InterlockedAdd((base + gTile.w + code.g) * 4, 1);
        gCounts.InterlockedAdd((base + 2 * gTile.w + code.b) * 4, 1);
    }
}

[numthreads(256, 1, 1)]
void CSSum(uint3 id : SV_DispatchThreadID)
{
    const uint n = gTile.z * gTile.w;
    if (id.x >= n) return;
    uint s = 0;
    for (uint c = 0; c < gCount.y; ++c) s += gCounts.Load((c * n + id.x) * 4);
    gSum.Store(id.x * 4, s);
}
