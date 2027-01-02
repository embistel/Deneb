// Upscaling 4x with a small neural network, WinkyUpscaler 2 (https://github.com/zyromay/WinkyUpscaler-2,
// Apache-2.0): the layers of its two sizes, Fast and Detailed, a compute shader each. src/upscale/upscaler.cpp dispatches them in order.
//
// The features are RGBA16F texture arrays, four channels a slice; a texel outside one reads as 0, which is the
// network's own padding. A layer's weights are a constant buffer (tools/make_upscale_weights.py writes them in the
// order read here): the index is the same for a whole thread group, which every vendor's hardware reads cheaply.
// A thread makes NO float4s of one pixel, so each texel it fetches is used for all of them. (Threads beyond a texture's
// edge write nothing, which Direct3D 11 guarantees: no test for them, fxc takes minutes over an early return here.)
//
// Compiled once per layer and size (CMakeLists.txt):
//   LAYER   which one (below)
//   NI      input slices, KK taps (1, 4: 2x2 with stride 2, 9: 3x3), NO output float4s a thread

#define HEAD 0     // 3x3 on the image
#define HALF_RES 1 // 2x2, stride 2
#define DEPTHWISE 2// 7x7, each channel by itself
#define GATE 3     // two 1x1: value * sigmoid(gate)
#define ADD 4      // convolution + what the block began with
#define RELU 5     // convolution, negative values cut
#define TO_FULL 6  // 1x1 of trunk + its input, 2x2 pixels from it, + the detail branch
#define UP 7       // 3x3, 2x2 pixels from it, negative values cut
#define TAIL 8     // 3x3 to RGB, + the image enlarged bilinearly

cbuffer Step : register(b0)
{
    int2 gSize;     // pixels of what is written (of the layer's own grid: for UP and TO_FULL, before the 2x2)
    int  gRow;      // first row of this dispatch
    int  gSlice;    // first float4 written
    int  gInOff;    // rows: where the input texture begins, and the output one (bands of the last layers)
    int  gOutOff;
    int  gGray;     // HEAD, TAIL: the image has one channel
    int  gPad;
};

#if LAYER == HEAD || LAYER == TAIL
Texture2D<float4> gImage : register(t2);
SamplerState gLinear : register(s0);
#endif
Texture2DArray<float4> gIn  : register(t0);
Texture2DArray<float4> gAdd : register(t1);
#if LAYER == TO_FULL
Texture2DArray<float4> gLast : register(t3);  // the detail branch
#endif
#if LAYER == TAIL
RWTexture2D<unorm float4> gOut : register(u0);
#else
RWTexture2DArray<float4> gOut : register(u0);
#endif

// The weights of one dispatch: of the NO float4s it writes (GATE: value, gate, value ...). For each, a 4x4 matrix an input
// texel, and the bias. Declared at that size, and as matrices: fxc takes minutes over a variable index into a large array,
// and with float4s and an index of (i * KK + k) * 4 + channel it once read the wrong ones (LAYER RELU, NI 32).
#if LAYER == DEPTHWISE
struct Output { float4 tap[49]; float4 bias; };
#else
struct Output { row_major float4x4 texel[NI * KK]; float4 bias; };
#endif
#if LAYER == GATE
cbuffer Weights : register(b1) { Output W[NO * 2]; };
#else
cbuffer Weights : register(b1) { Output W[NO]; };
#endif

int2 Tap(uint k)
{
#if KK == 9
    return int2(int(k % 3) - 1, int(k / 3) - 1);
#elif KK == 4
    return int2(k & 1, k >> 1);
#else
    return int2(0, 0);
#endif
}

float4 In(int2 p, uint i)
{
#if LAYER == HEAD
    uint w, h;
    gImage.GetDimensions(w, h);
    const float4 c = gImage.Load(int3(min(p, int2(w, h) - 1), 0));
    const float inside = all(p >= 0 && p < gSize) ? 1 : 0;
    return float4(((gGray ? c.rrr : c.rgb) - 0.45) * inside, 0);
#elif LAYER == TO_FULL
    return gIn.Load(int4(p, i, 0)) + gAdd.Load(int4(p, i, 0));
#else
    return gIn.Load(int4(p.x, p.y - gInOff, i, 0));
#endif
}

#if LAYER == DEPTHWISE
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const int2 p = int2(id.x, id.y + gRow);
    [unroll] for (int o = 0; o < NO; ++o) {
        float4 sum = W[o].bias;
        [unroll] for (int y = 0; y < 7; ++y)
            [unroll] for (int x = 0; x < 7; ++x) sum += gIn.Load(int4(p + int2(x - 3, y - 3), gSlice + o, 0)) * W[o].tap[y * 7 + x];
        gOut[uint3(p, gSlice + o)] = sum;
    }
}
#else
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const int2 p = int2(id.x, id.y + gRow);
    uint o, k;
#if LAYER == GATE
    float4 sum[NO], gate[NO];
    [unroll] for (o = 0; o < NO; ++o) {
        sum[o] = W[o * 2].bias;
        gate[o] = W[o * 2 + 1].bias;
    }
#else
    float4 sum[NO];
    [unroll] for (o = 0; o < NO; ++o) sum[o] = W[o].bias;
#endif
#if NI * KK >= 32
    [loop]  // (unrolled, a program too long for the GPU's instruction cache: 3 times slower)
#else
    [unroll]
#endif
    for (uint i = 0; i < NI; ++i) {
        [unroll] for (k = 0; k < KK; ++k) {
#if LAYER == HALF_RES
            const float4 t = In(p * 2 + Tap(k), i);
#else
            const float4 t = In(p + Tap(k), i);
#endif
            [unroll] for (o = 0; o < NO; ++o) {
#if LAYER == GATE
                sum[o] += mul(t, W[o * 2].texel[i * KK + k]);
                gate[o] += mul(t, W[o * 2 + 1].texel[i * KK + k]);
#else
                sum[o] += mul(t, W[o].texel[i * KK + k]);
#endif
            }
        }
    }
    const uint s = gSlice;
#if LAYER == GATE
    [unroll] for (o = 0; o < NO; ++o) gOut[uint3(p, s + o)] = sum[o] / (1 + exp(-gate[o]));
#elif LAYER == ADD
    [unroll] for (o = 0; o < NO; ++o) gOut[uint3(p, s + o)] = sum[o] + gAdd.Load(int4(p, s + o, 0));
#elif LAYER == RELU
    [unroll] for (o = 0; o < NO; ++o) gOut[uint3(p, s + o)] = max(sum[o], 0);
#elif LAYER == TO_FULL || LAYER == UP
    // The 4 float4s of this thread are 4 channels of the 4 pixels made from this one (NO = 4).
    [unroll] for (o = 0; o < 4; ++o) {
        const int2 q = p * 2 + int2(o & 1, o >> 1);
#if LAYER == TO_FULL
        gOut[uint3(q, s / 4)] = sum[o] + gLast.Load(int4(q, s / 4, 0));
#else
        // (rows beyond the image, made for the next layer's 3x3 at the edge of a band: its padding)
        gOut[uint3(q.x, q.y - gOutOff, s / 4)] = p.y < 0 || p.y >= gSize.y ? 0 : max(sum[o], 0);
#endif
    }
#elif LAYER == TAIL
    uint w, h;
    gImage.GetDimensions(w, h);
    const float4 base = gImage.SampleLevel(gLinear, (float2(p) + 0.5) / (4 * float2(w, h)), 0);  // (weights in eighths: exact)
    gOut[uint2(p)] = gGray ? float4(saturate(sum[0].rgb + base.rrr), 1) : float4(saturate(sum[0].rgb + base.rgb), base.a);
#else
    [unroll] for (o = 0; o < NO; ++o) gOut[uint3(p, s + o)] = sum[o];
#endif
}
#endif
