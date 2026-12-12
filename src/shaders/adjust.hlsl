// Curves, tone (brightness / contrast), light (highlights / shadows) and colour (R G B balance, hue / saturation):
// adjust_cs.hlsl (baking it in when a file is saved) and the two image shaders for files that have an adjustment
// (image.hlsl, PSMain) — the exact functions for pixels shown one sample on one screen pixel, the "Freely" ones for
// filtered pixels. Constant buffer b1, laid out as AdjustConstants in src/adjust.h; the curve blocks (CurveTable)
// in t10.
//   0. curves (when the image or the region has some):  v = sample / nominal;  v = its block at v (x: gray, y z w: R G B)
//   1. tone:  c = (v - 0.5) * gain + 0.5 + b
//   2. light (when hasLight), each channel:  u = clamp(c, 0, 1);  w = 1 - u;  c = c + (((sk * u) * w) * w + ((hk * u) * u) * w)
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
    float4 gAdjBaseTone;      // gain, b, sk, hk
    float4 gAdjBaseColor[3];  // the colour matrix by rows; w: hasLight, hasColor, active
    float4 gAdjCurve;         // x: the image's curve block + 1 (0: none), y: blocks in use
    float4 gAdjRect[MAX_ROI_ADJUST];       // x0, y0, x1, y1 in displayed-image px, half-open
    float4 gAdjTone[MAX_ROI_ADJUST];       // gain, b, sk, hk
    float4 gAdjColor[3 * MAX_ROI_ADJUST];  // region i: rows 3i .. 3i + 2; w: hasLight, hasColor, its curve block + 1
};
#define gAdjActive (gAdjBaseColor[2].w != 0.0)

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
struct Adj {
    float4 tone;         // gain, b, sk, hk
    float4 m0, m1, m2;   // the colour matrix by rows (m0.w: hasLight, m1.w: hasColor)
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

// Light (step 2) of one value; Light() in adjust.cpp.
float Light(float c, float sk, float hk)
{
    precise float u = clamp(c, 0.0, 1.0);
    precise float w = 1.0 - u;
    precise float s = ((sk * u) * w) * w;
    precise float h = ((hk * u) * u) * w;
    precise float y = c + (s + h);
    return y;
}

// One sample (native units) through tone and light. float32, rounded step by step, no fused multiply-add:
// adjust.cpp computes the same operations, so the CPU reference and the shaders give the same bits.
float AdjustValue(float sample, Adj a)
{
    precise float v = sample * gAdjInvNominal;
    [branch] if (a.block != 0) v = CurveAt(v, 0, a.block);
    precise float y = (v - 0.5) * a.tone.x + 0.5 + a.tone.y;
    [branch] if (a.m0.w != 0.0) y = Light(y, a.tone.z, a.tone.w);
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
    [branch] if (a.m0.w != 0.0) {
        r = Light(r, a.tone.z, a.tone.w);
        g = Light(g, a.tone.z, a.tone.w);
        b = Light(b, a.tone.z, a.tone.w);
    }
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

// The same formula compiled freely (fused multiply-adds allowed): for pixels that came out of the resampling
// filter. They are there for the eye only, so a last-bit difference does not matter; and `precise` covers every
// value a precise one is computed from, which would cost that filter a quarter of its speed.
float3 AdjustColorFreely(float3 rgb, float2 pos)
{
    const Adj a = AdjustAt(pos);
    float3 v = rgb * gAdjInvNominal;
    [branch] if (a.block != 0) v = CurveFreely(v, a.block);
    float3 c = (v - 0.5) * a.tone.x + 0.5 + a.tone.y;
    [branch] if (a.m0.w != 0.0) {
        const float3 u = saturate(c), w = 1.0 - u;
        c += a.tone.z * u * w * w + a.tone.w * u * u * w;
    }
    [branch] if (a.m1.w != 0.0) c = float3(dot(a.m0.xyz, c), dot(a.m1.xyz, c), dot(a.m2.xyz, c));
    if (gAdjInteger) c = floor(clamp(c, 0.0, 1.0) * gAdjNominal + 0.5);
    else c *= gAdjNominal;
    return c;
}
