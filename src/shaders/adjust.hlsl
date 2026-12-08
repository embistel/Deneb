// Tone (brightness / contrast) and colour balance (saturation / temperature): adjust_cs.hlsl (baking it in when a
// file is saved) and the two image shaders for files that have an adjustment (image.hlsl, PSMain) — the exact
// functions for pixels shown one sample on one screen pixel, the "Freely" ones for filtered pixels. Constant buffer
// b1, laid out as AdjustConstants in src/adjust.h.
//   1. tone:  v = sample / nominal;  c = (v - 0.5) * gain + 0.5 + b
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
    float4 gAdjTemp[MAX_ROI_ADJUST];  // tempR, tempG, tempB, -
};

// The adjustment in force at displayed-image pixel pos: that of the last region containing it, else the base.
void AdjustAt(float2 pos, out float4 bc, out float3 temp)
{
    bc = gAdjBase;
    temp = gAdjBaseTemp;
    [loop] for (uint i = 0; i < gAdjCount; ++i) {
        float4 r = gAdjRect[i];
        if (pos.x >= r.x && pos.y >= r.y && pos.x < r.z && pos.y < r.w) {
            bc = gAdjRoi[i];
            temp = gAdjTemp[i].xyz;
        }
    }
}

// One sample (native units) through tone only. float32, rounded step by step, no fused multiply-add:
// adjust.cpp computes the same operations, so the CPU reference and the shaders give the same bits.
float AdjustValue(float sample, float gain, float b)
{
    precise float v = sample * gAdjInvNominal;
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
    AdjustAt(pos, bc, temp);
    precise float vr = rgb.r * gAdjInvNominal, vg = rgb.g * gAdjInvNominal, vb = rgb.b * gAdjInvNominal;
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
    AdjustAt(pos, bc, temp);
    float3 c = (rgb * gAdjInvNominal - 0.5) * bc.x + 0.5 + bc.y;
    [branch] if (bc.w != 0.0) {
        c *= temp;
        float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
        c = luma + (c - luma) * bc.z;
    }
    if (gAdjInteger) c = floor(clamp(c, 0.0, 1.0) * gAdjNominal + 0.5);
    return c;
}
