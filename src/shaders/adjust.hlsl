// Curves and levels, tone (brightness / contrast) and colour (R G B balance, hue / saturation):
// adjust_cs.hlsl (baking it in when a file is saved) and the two image shaders for files that have an adjustment
// (image.hlsl, PSMain) — the exact functions for pixels shown one sample on one screen pixel, the "Freely" ones for
// filtered pixels. Constant buffer b1, laid out as AdjustConstants in src/adjust.h; the curve blocks (CurveTable)
// in t10, the curves and the levels (black and white, gamma, midtone contrast, shadows / highlights) in one table.
//   0. curves and levels (when the image or the region has some):  v = sample / nominal;  v = its block at v (x: gray,
//      y z w: R G B), the block's input 0 .. its domain (1, or an HDR image's headroom under levels)
//   1. tone:  c = (v - 0.5) * gain + 0.5 + b   (b holds the contrast's pivot)
//   3. colour (when hasColor, RGB only):  (r, g, b) = M (r, g, b), row by row:  r' = (m00 * r + m01 * g) + m02 * b
//   4. integer quantise:  floor(clamp(c, 0, 1) * nominal + 0.5);  float:  c * nominal
// Float samples (and alpha, which never comes here) are not clamped. A float image's nominal is 1, or the 2^n - 1 that
// holds its top when its data run past 2 (AdjustMax, image.h).

#define MAX_ROI_ADJUST 16

cbuffer AdjustCB : register(b1)
{
    float  gAdjNominal;       // native sample value of full white
    float  gAdjInvNominal;    // 1 / gAdjNominal
    uint   gAdjCount;         // region entries in use
    uint   gAdjInteger;       // 1: integer samples, 0: float
    float4 gAdjBaseTone;      // gain, b (z, w unused)
    float4 gAdjBaseColor[3];  // the colour matrix by rows; w: 0 (unused), hasColor, active
    float4 gAdjCurve;         // x: the image's curve block + 1 (0: none), y: blocks in use, z: the blocks' domain, w: 1 / it
    float4 gAdjRect[MAX_ROI_ADJUST];       // x0, y0, x1, y1 in displayed-image px, half-open
    float4 gAdjTone[MAX_ROI_ADJUST];       // gain, b (z, w unused)
    float4 gAdjColor[3 * MAX_ROI_ADJUST];  // region i: rows 3i .. 3i + 2; w: 0 (unused), hasColor, its curve block + 1
};
#define gAdjActive (gAdjBaseColor[2].w != 0.0)

#define CURVE_STEPS 1024  // kCurveSteps: a block has CURVE_STEPS + 1 entries, input i / CURVE_STEPS
Buffer<float4> gAdjCurveTable : register(t10);

// v (sample / nominal) through column c of curve block + 1 `block` (nonzero); CurveAt() in adjust.cpp computes the
// same operations. A float sample beyond the blocks' domain keeps its distance from the end.
float CurveAt(float v, uint c, uint block)
{
    const uint o0 = (block - 1u) * (CURVE_STEPS + 1u);
    precise float s = v * gAdjCurve.w;
    precise float u = clamp(s, 0.0, 1.0);
    precise float f = u * CURVE_STEPS;
    const uint i = min(uint(f), CURVE_STEPS - 1u);
    precise float fr = f - float(i);
    const float a = gAdjCurveTable[o0 + i][c], b = gAdjCurveTable[o0 + i + 1][c];
    precise float y = a + (b - a) * fr;
    precise float e = u * gAdjCurve.z;
    precise float o = v - e;
    return y + o;
}

float3 CurveFreely(float3 v, uint block)
{
    const uint o0 = (block - 1u) * (CURVE_STEPS + 1u);
    const float3 u = saturate(v * gAdjCurve.w), f = u * CURVE_STEPS;
    const uint3 i = min(uint3(f), CURVE_STEPS - 1u) + o0;
    const float3 fr = f - float3(i - o0);
    const float3 a = float3(gAdjCurveTable[i.r].y, gAdjCurveTable[i.g].z, gAdjCurveTable[i.b].w);
    const float3 b = float3(gAdjCurveTable[i.r + 1].y, gAdjCurveTable[i.g + 1].z, gAdjCurveTable[i.b + 1].w);
    return a + (b - a) * fr + (v - u * gAdjCurve.z);
}

// The adjustment in force at displayed-image pixel pos: that of the last region containing it, else the base.
struct Adj {
    float4 tone;         // gain, b
    float4 m0, m1, m2;   // the colour matrix by rows (m1.w: hasColor)
    uint block;          // its curve block + 1, 0 when it has no curves
};

Adj AdjustAt(float2 pos)
{
    Adj a;
    a.tone = gAdjBaseTone;
    a.m0 = gAdjBaseColor[0];
    a.m1 = gAdjBaseColor[1];
    a.m2 = gAdjBaseColor[2];
    a.block = uint(gAdjCurve.x);
    [loop] for (uint i = 0; i < gAdjCount; ++i) {
        float4 r = gAdjRect[i];
        if (pos.x >= r.x && pos.y >= r.y && pos.x < r.z && pos.y < r.w) {
            a.tone = gAdjTone[i];
            a.m0 = gAdjColor[3 * i];
            a.m1 = gAdjColor[3 * i + 1];
            a.m2 = gAdjColor[3 * i + 2];
            a.block = uint(a.m2.w);
        }
    }
    return a;
}

// One sample (native units) through the tone. float32, rounded step by step, no fused multiply-add:
// adjust.cpp computes the same operations, so the CPU reference and the shaders give the same bits.
float AdjustValue(float sample, Adj a)
{
    precise float v = sample * gAdjInvNominal;
    [branch] if (a.block != 0) v = CurveAt(v, 0, a.block);
    precise float y = (v - 0.5) * a.tone.x + 0.5 + a.tone.y;
    [branch] if (gAdjInteger) {
        y = clamp(y, 0.0, 1.0);
        precise float x = y * gAdjNominal + 0.5;
        y = floor(x);
    } else {
        y = y * gAdjNominal;
    }
    return y;
}

float3 AdjustColor(float3 rgb, float2 pos)
{
    const Adj a = AdjustAt(pos);
    precise float vr = rgb.r * gAdjInvNominal, vg = rgb.g * gAdjInvNominal, vb = rgb.b * gAdjInvNominal;
    [branch] if (a.block != 0) {
        vr = CurveAt(vr, 1, a.block);
        vg = CurveAt(vg, 2, a.block);
        vb = CurveAt(vb, 3, a.block);
    }
    precise float r = (vr - 0.5) * a.tone.x + 0.5 + a.tone.y;
    precise float g = (vg - 0.5) * a.tone.x + 0.5 + a.tone.y;
    precise float b = (vb - 0.5) * a.tone.x + 0.5 + a.tone.y;
    [branch] if (a.m1.w != 0.0) {
        precise float r2 = (a.m0.x * r + a.m0.y * g) + a.m0.z * b;
        precise float g2 = (a.m1.x * r + a.m1.y * g) + a.m1.z * b;
        precise float b2 = (a.m2.x * r + a.m2.y * g) + a.m2.z * b;
        r = r2;
        g = g2;
        b = b2;
    }
    [branch] if (gAdjInteger) {
        r = clamp(r, 0.0, 1.0);
        g = clamp(g, 0.0, 1.0);
        b = clamp(b, 0.0, 1.0);
        precise float xr = r * gAdjNominal + 0.5;
        precise float xg = g * gAdjNominal + 0.5;
        precise float xb = b * gAdjNominal + 0.5;
        r = floor(xr);
        g = floor(xg);
        b = floor(xb);
    } else {
        r = r * gAdjNominal;
        g = g * gAdjNominal;
        b = b * gAdjNominal;
    }
    return float3(r, g, b);
}

// CMYK inks (image.hlsl flag 30; cmyk.h): adjusted as the light they leave of the paper, nominal - ink, so a value
// brightened is less ink. C, M, Y as R, G, B (their curves, the colour balance and hue / saturation: red up is cyan
// down); K as a gray value (the master curve and levels, the tone; no colour). ApplyAdjust in adjust.cpp does the same.
float4 AdjustInks(float4 ink, float2 pos)
{
    precise float4 light = gAdjNominal - ink;
    light.rgb = AdjustColor(light.rgb, pos);
    light.a = AdjustValue(light.a, AdjustAt(pos));
    precise float4 back = gAdjNominal - light;
    return back;
}

// The same formula compiled freely (fused multiply-adds allowed): for pixels that came out of the resampling
// filter. They are there for the eye only, so a last-bit difference does not matter; and `precise` covers every
// value a precise one is computed from, which would cost that filter a quarter of its speed.
float3 AdjustColorFreely(float3 rgb, float2 pos)
{
    const Adj a = AdjustAt(pos);
    float3 v = rgb * gAdjInvNominal;
    [branch] if (a.block != 0) v = CurveFreely(v, a.block);
    float3 c = (v - 0.5) * a.tone.x + 0.5 + a.tone.y;
    [branch] if (a.m1.w != 0.0) c = float3(dot(a.m0.xyz, c), dot(a.m1.xyz, c), dot(a.m2.xyz, c));
    if (gAdjInteger) c = floor(clamp(c, 0.0, 1.0) * gAdjNominal + 0.5);
    else c *= gAdjNominal;
    return c;
}

// K's light as AdjustValue takes it, compiled freely as well: AdjustValue's `precise` would reach back through the
// sample into the resampling filter (of every adjusted file, the branch being taken as the pixel is drawn).
float AdjustValueFreely(float sample, Adj a)
{
    float v = sample * gAdjInvNominal;
    [branch] if (a.block != 0) {
        const uint o0 = (a.block - 1u) * (CURVE_STEPS + 1u);
        const float u = saturate(v * gAdjCurve.w), f = u * CURVE_STEPS;
        const uint i = min(uint(f), CURVE_STEPS - 1u);
        const float lo = gAdjCurveTable[o0 + i].x, hi = gAdjCurveTable[o0 + i + 1].x;
        v = lo + (hi - lo) * (f - float(i)) + (v - u * gAdjCurve.z);
    }
    const float y = (v - 0.5) * a.tone.x + 0.5 + a.tone.y;
    return gAdjInteger ? floor(clamp(y, 0.0, 1.0) * gAdjNominal + 0.5) : y * gAdjNominal;
}

float4 AdjustInksFreely(float4 ink, float2 pos)
{
    float4 light = gAdjNominal - ink;
    light.rgb = AdjustColorFreely(light.rgb, pos);
    light.a = AdjustValueFreely(light.a, AdjustAt(pos));
    return gAdjNominal - light;
}
