// Shaded relief and the terrain map (relief.h; src/relief.cpp is the CPU twin): in the variants of image.hlsl compiled
// with DENEB_IMAGE_RELIEF alone, made when either is first switched on. Flag bit 31: the terrain map.
cbuffer ReliefCB : register(b3)
{
    float4 gLight;         // toward the light, in the image's axes: right, down, up; w: 1 / its up part
    float4 gSlope;         // of a difference of 1 between neighbouring pixels: across, down; the latitude of row 0, its change a row
    uint   gReliefOn;
    uint   gReliefChannel;
    float2 gReliefPad;
};

static const float3 kTerrain[9] = {
#include "terrain_table.inc"
};
float3 Terrain(float v)
{
    float x = saturate(pow(saturate(v), gMapShape.x)) * 8.0;  // (varied as Inferno is: its colours moved along)
    uint i = min((uint)x, 7u);
    return lerp(kTerrain[i], kTerrain[i + 1], x - i);
}

bool Has(float v) { return (asuint(v) & 0x7F800000u) != 0x7F800000u; }  // (isnan is optimised away)

float HeightOf(float4 t) { return (gReliefChannel == 0 ? t.r : gReliefChannel == 1 ? t.g : gReliefChannel == 2 ? t.b : t.a) * gTexScale; }

// The texel under tile-local image position local, of the level the kernel reads.
float4 NearestTexel(float2 local)
{
    uint lw, lh, levels;
    gTex.GetDimensions(gLevel, lw, lh, levels);
    return gTex.Load(int3(clamp((int2)floor(local * float2(lw, lh) / gTileRect.zw), int2(0, 0), int2(lw, lh) - 1), gLevel));
}

// The mean difference from a to b a pixel, of the neighbours there are, c between them (relief.cpp Difference): added
// to sum.x with its weight in sum.y.
void Difference(float a, float c, float b, float w, inout float2 sum)
{
    const bool ha = Has(a), hc = Has(c), hb = Has(b);
    if (ha && hb) sum += float2(w * 0.5 * (b - a), w);
    else if (hc && hb) sum += float2(w * (b - c), w);
    else if (hc && ha) sum += float2(w * (c - a), w);
}

// The light on the screen pixel at tile-local image position local: 0 .. 1, below 0 where there is no value. The slopes
// of the texels around it (of the level the kernel reads) between them when the picture is filtered, the pixel's own
// when it is not. Texels past the picture's edge, or a reduced level's tile, are missing ones: the slope is then taken
// from one side.
float ReliefLight(float2 local, bool smooth_)
{
    uint lw, lh, levels;
    gTex.GetDimensions(gLevel, lw, lh, levels);
    const float2 ratio = float2(lw, lh) / gTileRect.zw;  // level texels per image pixel
    const float2 c = local * ratio - 0.5;
    const int2 at = smooth_ ? (int2)floor(c) : clamp((int2)floor(local * ratio), int2(0, 0), int2(lw, lh) - 1);
    const bool across = (gFlags & 16) != 0;
    const int2 first = across ? -(int2)gTileRect.xy : int2(0, 0);
    const int2 last = across ? (int2)(gImageSize - gTileRect.xy) - 1 : int2(lw, lh) - 1;
    const float none = asfloat(0x7FC00000u);
    float h[4][4];
    [unroll] for (int j = 0; j < 4; ++j)
        [unroll] for (int i = 0; i < 4; ++i) {
            const int2 p = at + int2(i, j) - 1;
            h[j][i] = none;
            [branch] if (all(p >= first) && all(p <= last) && (smooth_ || (i < 3 && j < 3))) {
                float4 t;
                [branch] if (across) t = TexelAcross(p);
                else t = gTex.Load(int3(p, gLevel));
                h[j][i] = HeightOf(t);
            }
        }
    const float2 f = smooth_ ? saturate(c - at) : float2(0, 0);
    float3 slope = 0;  // x, y, the weight of the texels that have one
    [unroll] for (int v = 0; v < 2; ++v)
        [unroll] for (int u = 0; u < 2; ++u) {
            const float w = (u ? f.x : 1 - f.x) * (v ? f.y : 1 - f.y);
            [branch] if (w > 0 && Has(h[v + 1][u + 1])) {
                float2 gx = 0, gy = 0;
                [unroll] for (int k = 0; k < 3; ++k) {
                    const float q = k == 1 ? 2.0 : 1.0;
                    Difference(h[v + k][u], h[v + k][u + 1], h[v + k][u + 2], q, gx);
                    Difference(h[v][u + k], h[v + 1][u + k], h[v + 2][u + k], q, gy);
                }
                slope += w * float3(gx.y > 0 ? gx.x / gx.y : 0, gy.y > 0 ? gy.x / gy.y : 0, 1);
            }
        }
    if (slope.z <= 0) return -1;
    float2 g = slope.xy / slope.z * ratio * gSlope.xy;
    if (gSlope.w != 0) g.x /= max(cos(gSlope.z + gSlope.w * (local.y + gTileRect.y)), 0.01);
    return max((gLight.z - dot(g, gLight.xy)) / sqrt(1 + dot(g, g)), 0);
}

// A colour of a colour map under light: a flat pixel's as it is.
float3 ReliefColor(float3 c, float light)
{
    const float k = light * gLight.w;
    return k < 1 ? c * (0.2 + 0.8 * k) : lerp(c, float3(1, 1, 1), (k - 1) * 0.75);
}

static float gReliefLight = 1;  // of the pixel being drawn (PSMain, for Shade)
