// Curves, tone (brightness / contrast) and colour balance (saturation / temperature): adjust_cs.hlsl (baking it in
// when a file is saved) and the two image shaders for files that have an adjustment (image.hlsl, PSMain) — the
// exact functions for pixels shown one sample on one screen pixel, the "Freely" ones for filtered pixels. Constant
// buffer b1, laid out as AdjustConstants in src/adjust.h; the curve blocks (CurveTable) in t10.
//   0. curves (when the image or the region has some):  v = sample / nominal;  v = its block at v (x: gray, y z w: R G B)
//   1. tone:  c = (v - 0.5) * gain + 0.5 + b
//   2. colour (when hasColor, RGB only):
//        temperature:  (r, g, b) *= temp.xyz
//        saturation:   luma = (0.2126 * r + 0.7152 * g) + 0.0722 * b;  c = luma + (c - luma) * sat
//   3. integer quantise:  floor(clamp(c, 0, 1) * nominal + 0.5)
// Float samples (and alpha, which never comes here) are not clamped.

#define MAX_ROI_ADJUST 16

cbuffer AdjustCB : register(b1)
{
    float  gAdjNominal;       // native sample value of full white
    float  gAdjInvNominal;    // 1 / gAdjNominal
    uint   gAdjCount;         // region entries in use
    uint   gAdjInteger;       // 1: integer samples, 0: float
    float4 gAdjBase;          // gain, b, sat, hasColor
    float3 gAdjBaseTemp;      // temperature RGB gains
    float  gAdjActive;        // nonzero: there is something to adjust
    float4 gAdjRect[MAX_ROI_ADJUST];  // x0, y0, x1, y1 in displayed-image px, half-open
    float4 gAdjRoi[MAX_ROI_ADJUST];   // gain, b, sat, hasColor
    float4 gAdjTemp[MAX_ROI_ADJUST];  // tempR, tempG, tempB, the region's curve block + 1 (0: none)
    float4 gAdjCurve;                 // x: the image's curve block + 1 (0: none), y: blocks in use
};

#define CURVE_STEPS 1024  // kCurveSteps: a block has CURVE_STEPS + 1 entries, input i / CURVE_STEPS
Buffer<float4> gAdjCurveTable : register(t10);

// v (sample / nominal) through column c of curve block + 1 `block` (nonzero); CurveAt() in adjust.cpp computes the
// same operations. A float sample beyond 0..1 keeps its distance from the end.
float CurveAt(float v, uint c, uint block)
{
    const uint o0 = (block - 1u) * (CURVE_STEPS + 1u);
    precise float u = clamp(v, 0.0, 1.0);
    precise float f = u * CURVE_STEPS;
    const uint i = min(uint(f), CURVE_STEPS - 1u);
    precise float fr = f - float(i);
    const float a = gAdjCurveTable[o0 + i][c], b = gAdjCurveTable[o0 + i + 1][c];
    precise float y = a + (b - a) * fr;
    precise float o = v - u;
    return y + o;
}

float3 CurveFreely(float3 v, uint block)
{
    const uint o0 = (block - 1u) * (CURVE_STEPS + 1u);
    const float3 u = saturate(v), f = u * CURVE_STEPS;
    const uint3 i = min(uint3(f), CURVE_STEPS - 1u) + o0;
    const float3 fr = f - float3(i - o0);
    const float3 a = float3(gAdjCurveTable[i.r].y, gAdjCurveTable[i.g].z, gAdjCurveTable[i.b].w);
    const float3 b = float3(gAdjCurveTable[i.r + 1].y, gAdjCurveTable[i.g + 1].z, gAdjCurveTable[i.b + 1].w);
    return a + (b - a) * fr + (v - u);
}

// The adjustment in force at displayed-image pixel pos: that of the last region containing it, else the base.
// block: its curve block + 1, 0 when it has no curves.
void AdjustAt(float2 pos, out float4 bc, out float3 temp, out uint block)
{
    bc = gAdjBase;
    temp = gAdjBaseTemp;
    block = uint(gAdjCurve.x);
    [loop] for (uint i = 0; i < gAdjCount; ++i) {
        float4 r = gAdjRect[i];
        if (pos.x >= r.x && pos.y >= r.y && pos.x < r.z && pos.y < r.w) {
            bc = gAdjRoi[i];
            temp = gAdjTemp[i].xyz;
            block = uint(gAdjTemp[i].w);
        }
    }
}

// One sample (native units) through tone only. float32, rounded step by step, no fused multiply-add:
// adjust.cpp computes the same operations, so the CPU reference and the shaders give the same bits.
float AdjustValue(float sample, float gain, float b, uint block)
{
    precise float v = sample * gAdjInvNominal;
    [branch] if (block != 0) v = CurveAt(v, 0, block);
    precise float y = (v - 0.5) * gain + 0.5 + b;
    [branch] if (gAdjInteger) {
        y = clamp(y, 0.0, 1.0);
        precise float x = y * gAdjNominal + 0.5;
        y = floor(x);
    }
    return y;
}

float3 AdjustColor(float3 rgb, float2 pos)
{
    float4 bc;
    float3 temp;
    uint block;
    AdjustAt(pos, bc, temp, block);
    precise float vr = rgb.r * gAdjInvNominal, vg = rgb.g * gAdjInvNominal, vb = rgb.b * gAdjInvNominal;
    [branch] if (block != 0) {
        vr = CurveAt(vr, 1, block);
        vg = CurveAt(vg, 2, block);
        vb = CurveAt(vb, 3, block);
    }
    precise float r = (vr - 0.5) * bc.x + 0.5 + bc.y;
    precise float g = (vg - 0.5) * bc.x + 0.5 + bc.y;
    precise float b = (vb - 0.5) * bc.x + 0.5 + bc.y;
    [branch] if (bc.w != 0.0) {
        r = r * temp.x;
        g = g * temp.y;
        b = b * temp.z;
        precise float lr = 0.2126 * r;
        precise float lg = 0.7152 * g;
        precise float lb = 0.0722 * b;
        precise float luma = (lr + lg) + lb;
        precise float dr = (r - luma) * bc.z;
        precise float dg = (g - luma) * bc.z;
        precise float db = (b - luma) * bc.z;
        r = luma + dr;
        g = luma + dg;
        b = luma + db;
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
    }
    return float3(r, g, b);
}

// The same formula compiled freely (fused multiply-adds allowed): for pixels that came out of the resampling
// filter. They are there for the eye only, so a last-bit difference does not matter; and `precise` covers every
// value a precise one is computed from, which would cost that filter a quarter of its speed.
float3 AdjustColorFreely(float3 rgb, float2 pos)
{
    float4 bc;
    float3 temp;
    uint block;
    AdjustAt(pos, bc, temp, block);
    float3 v = rgb * gAdjInvNominal;
    [branch] if (block != 0) v = CurveFreely(v, block);
    float3 c = (v - 0.5) * bc.x + 0.5 + bc.y;
    [branch] if (bc.w != 0.0) {
        c *= temp;
        float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
        c = luma + (c - luma) * bc.z;
    }
    if (gAdjInteger) c = floor(clamp(c, 0.0, 1.0) * gAdjNominal + 0.5);
    return c;
}
