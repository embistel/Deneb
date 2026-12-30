// What each block transform costs at each place of an image that JPEG XL encodes (codec/jxlencgpu.cpp): libjxl's own
// estimate (EstimateEntropy in lib/jxl/enc_ac_strategy.cc), its two parts apart: the bits, and what is lost.
//   transform -> quantize -> the bits from the levels; what the rounding took -> back to samples -> masked, to the 8th
// CSDct: the DCTs, W x H samples (REP places a group, CHANNELS of the three at once); CSSmall: IDENTITY, DCT2X2 and DCT4X4, an 8 x 8 block a group.
cbuffer CB : register(b0)
{
    uint width, planeSize;    // samples a row and in a plane: X, Y, B and the mask, one after the other in Source
    uint placesX, placesY;    // of the transform
    float3 fromY;             // the luma taken out of X, Y, B
    float costDelta;
    float zerosMul;
    uint3 pad;
    uint4 matrixAt;           // by transform (CSSmall's three; CSDct's first): its first float in Source: per channel n of
    uint4 normAt;             // the inverse, then n of the matrix (CSDct's by columns). normAt: its places' quant in Source
    uint4 outAt;              // its first float in Costs
};
ByteAddressBuffer Source : register(t0);  // floats
RWByteAddressBuffer Costs : register(u0);

static const float3 kChannelMul = float3(117165938.1, 1.0, 1.26677008);  // 10.2, 1 and 1.03 to the 8th

float Sample(uint plane, uint x, uint y) { return asfloat(Source.Load(4 * (plane * planeSize + y * width + x))); }
float3 Color(uint x, uint y)
{
    const float luma = Sample(1, x, y);
    return float3(Sample(0, x, y), luma, Sample(2, x, y)) - luma * fromY;
}
uint CeilLog2(uint n) { return n < 2 ? 0 : firstbithigh(n - 1) + 1; }
void Put(uint which, uint2 place, float bits, float loss, float samples, float norm)
{
    // (The 8th root as three square roots: exact enough on every GPU, pow() need not be.)
    Costs.Store2(4 * outAt[which] + 8 * (place.y * placesX + place.x),
                 asuint(float2(bits, sqrt(sqrt(sqrt(loss / samples))) * samples / norm)));
}

#ifdef W
// A line at a time in registers, by libjxl's own steps (lib/jxl/dct-inl.h); between the two directions the block is in
// group memory. A thread has a line of the longer side, or as many of the shorter as make up its length.
#if W < H
#define SHORT W
#else
#define SHORT H
#endif
#define ROWS (H / SHORT)      // rows a thread
#define COLUMNS (W / SHORT)   // columns a thread
#define SAMPLES (W * H)
groupshared float g_block[SAMPLES * CHANNELS * REP];
groupshared float3 g_sums[SHORT * CHANNELS * REP];  // a thread's roots, levels that are not 0, loss

static const float kSqrt2 = 1.41421356237309505;
// 1 / (2 cos((i + 1/2) pi / N)) at N / 2 + i.
static const float kSecants[64] = {
    0, 0, 0.5411961001, 1.306562965, 0.5097955791, 0.6013448869, 0.8999762231, 2.562915448, 0.5024192862,
    0.5224986149, 0.5669440348, 0.6468217834, 0.7881546235, 1.060677686, 1.722447098, 5.101148619,
    0.5006029982, 0.5054709599, 0.5154473099, 0.5310425911, 0.553103896, 0.5829349682, 0.622504123,
    0.6748083415, 0.744536271, 0.8393496454, 0.9725682379, 1.169439933, 1.484164616, 2.05778101, 3.407608418,
    10.19000812, 0.500150636, 0.5013584524, 0.5037887257, 0.5074711721, 0.5124514794, 0.5187927131,
    0.5265773152, 0.5359098169, 0.546920438, 0.5597698129, 0.574655184, 0.5918185359, 0.6115573479,
    0.6342389367, 0.6603198078, 0.6903721282, 0.7251205224, 0.765494165, 0.8127020908, 0.8683447152,
    0.934583597, 1.014408265, 1.112071621, 1.233832738, 1.389293959, 1.593972283, 1.87467598, 2.282050068,
    2.924628428, 4.084611078, 6.796750712, 20.37387817};

void Dct2(inout float v[2])
{
    const float a = v[0];
    v[0] = a + v[1];
    v[1] = a - v[1];
}
#define DCT(N, HALF)                                                                      \
    void Dct##N(inout float v[N])                                                         \
    {                                                                                     \
        float a[HALF], b[HALF];                                                           \
        uint i;                                                                           \
        [unroll] for (i = 0; i < HALF; ++i) {                                             \
            a[i] = v[i] + v[N - 1 - i];                                                   \
            b[i] = (v[i] - v[N - 1 - i]) * kSecants[HALF + i];                            \
        }                                                                                 \
        Dct##HALF(a);                                                                     \
        Dct##HALF(b);                                                                     \
        b[0] = b[0] * kSqrt2 + b[1];                                                      \
        [unroll] for (i = 1; i + 1 < HALF; ++i) b[i] += b[i + 1];                         \
        [unroll] for (i = 0; i < HALF; ++i) {                                             \
            v[2 * i] = a[i];                                                              \
            v[2 * i + 1] = b[i];                                                          \
        }                                                                                 \
    }
#define IDCT(N, HALF)                                                                     \
    void Idct##N(inout float v[N])                                                        \
    {                                                                                     \
        float a[HALF], b[HALF];                                                           \
        uint i;                                                                           \
        a[0] = v[0];                                                                      \
        b[0] = v[1] * kSqrt2;                                                             \
        [unroll] for (i = 1; i < HALF; ++i) {                                             \
            a[i] = v[2 * i];                                                              \
            b[i] = v[2 * i + 1] + v[2 * i - 1];                                           \
        }                                                                                 \
        Idct##HALF(a);                                                                    \
        Idct##HALF(b);                                                                    \
        [unroll] for (i = 0; i < HALF; ++i) {                                             \
            const float m = b[i] * kSecants[HALF + i];                                    \
            v[i] = a[i] + m;                                                              \
            v[N - 1 - i] = a[i] - m;                                                      \
        }                                                                                 \
    }
#define Idct2 Dct2
DCT(4, 2)
DCT(8, 4)
IDCT(4, 2)
IDCT(8, 4)
#if W > 8 || H > 8
DCT(16, 8)
IDCT(16, 8)
#endif
#if W > 16 || H > 16
DCT(32, 16)
IDCT(32, 16)
#endif
#if W > 32 || H > 32
DCT(64, 32)
IDCT(64, 32)
#endif
#define NAME_(a, b) a##b
#define NAME(a, b) NAME_(a, b)

[numthreads(SHORT, CHANNELS, REP)]
void CSDct(uint3 group : SV_GroupID, uint3 t : SV_GroupThreadID, uint me : SV_GroupIndex)
{
    const uint2 place = uint2(group.x * REP + t.z, group.y), origin = place * uint2(W, H);
    const bool inside = place.x < placesX;  // (else a place past the row's end: worked out for nothing)
    const uint base = (t.z * CHANNELS + t.y) * SAMPLES;
    const float norm = inside ? asfloat(Source.Load(4 * (normAt.x + place.y * placesX + place.x))) : 1;
    float bits = 0, lost = 0;
    uint i, k;
#if CHANNELS == 1
    [loop] for (uint c = 0; c < 3; ++c) {
#else
    {
        const uint c = t.y;
#endif
        const float luma = c == 0 ? fromY.x : c == 1 ? fromY.y : fromY.z;
        float row[W], column[H];
        [unroll] for (k = 0; k < ROWS; ++k) {
            const uint y = t.x * ROWS + k, at = (origin.y + y) * width + origin.x;
            [unroll] for (i = 0; i < W; i += 4) {
                float4 v = asfloat(Source.Load4(4 * (c * planeSize + at + i)));
                [branch] if (luma != 0) v -= luma * asfloat(Source.Load4(4 * (planeSize + at + i)));
                row[i] = v.x;
                row[i + 1] = v.y;
                row[i + 2] = v.z;
                row[i + 3] = v.w;
            }
            NAME(Dct, W)(row);
            [unroll] for (i = 0; i < W; ++i) g_block[base + y * W + i] = row[i] * (1.0 / SAMPLES);
        }
        GroupMemoryBarrierWithGroupSync();
        float3 sums = 0;
        [unroll] for (k = 0; k < COLUMNS; ++k) {
            const uint x = t.x * COLUMNS + k, matrix_ = 4 * (matrixAt.x + c * 2 * SAMPLES + x * H);
            [unroll] for (i = 0; i < H; ++i) column[i] = g_block[base + i * W + x];
            NAME(Dct, H)(column);
            [unroll] for (i = 0; i < H; i += 4) {
                const float4 v = float4(column[i], column[i + 1], column[i + 2], column[i + 3]) *
                                 (asfloat(Source.Load4(matrix_ + 4 * i)) * norm);
                const float4 level = round(v), off = (v - level) * asfloat(Source.Load4(matrix_ + 4 * (SAMPLES + i)));
                sums.x += dot(sqrt(abs(level)), 1);
                sums.y += dot(level != 0 ? 1.0 : 0.0, 1);
                column[i] = off.x;
                column[i + 1] = off.y;
                column[i + 2] = off.z;
                column[i + 3] = off.w;
            }
            NAME(Idct, H)(column);
            [unroll] for (i = 0; i < H; ++i) g_block[base + i * W + x] = column[i];
        }
        GroupMemoryBarrierWithGroupSync();
        [unroll] for (k = 0; k < ROWS; ++k) {
            const uint y = t.x * ROWS + k, at = 3 * planeSize + (origin.y + y) * width + origin.x;
            [unroll] for (i = 0; i < W; ++i) row[i] = g_block[base + y * W + i];
            NAME(Idct, W)(row);
            [unroll] for (i = 0; i < W; i += 4) {
                float4 v = float4(row[i], row[i + 1], row[i + 2], row[i + 3]) * asfloat(Source.Load4(4 * (at + i)));
                v *= v;
                v *= v;
                sums.z += dot(v, v);
            }
        }
        // The threads' sums: a channel's, then the block's.
        g_sums[me] = sums;
        GroupMemoryBarrierWithGroupSync();
        if (t.x == 0) {
            sums = 0;
            [loop] for (i = 0; i < SHORT; ++i) sums += g_sums[me + i];
            const uint n = CeilLog2(uint(sums.y) + 1) + 1;
            bits += costDelta * sums.x + zerosMul * (CeilLog2(n + 17) + n);
            lost += sums.z * (c == 0 ? kChannelMul.x : c == 1 ? kChannelMul.y : kChannelMul.z);
        }
#if CHANNELS == 1
        GroupMemoryBarrierWithGroupSync();
#else
        GroupMemoryBarrierWithGroupSync();
        if (t.x == 0) g_sums[me] = float3(bits, lost, 0);
        GroupMemoryBarrierWithGroupSync();
        if (t.x + t.y == 0) {
            bits += g_sums[me + SHORT].x + g_sums[me + 2 * SHORT].x;
            lost += g_sums[me + SHORT].y + g_sums[me + 2 * SHORT].y;
        }
#endif
    }
    if (t.x + t.y == 0 && inside) Put(0, place, bits, lost, SAMPLES, norm);
}
#endif

#ifdef SMALL
groupshared float3 g_pixels[64];
groupshared float3 g_x[64];
groupshared float3 g_y[64];
groupshared float4 g_sums[64];
groupshared float3 g_counts[64];

// cos((2x + 1) u pi / 8), sqrt(2) times that for u > 0.
static const float kCos4[16] = {1, 1, 1, 1, 1.306562965, 0.5411961001, -0.5411961001, -1.306562965,
                                1, -1, -1, 1, 0.5411961001, -1.306562965, 1.306562965, -0.5411961001};
float Cos4(uint u, uint x) { return kCos4[u * 4 + x]; }
float4 Signs(bool a, bool b) { return float4(1, b ? -1 : 1, a ? -1 : 1, a != b ? -1 : 1); }

// The levels of a coefficient, their part of the sums, and what the rounding took of it.
float3 Quantize(uint which, uint at, float3 v, float norm, out float3 roots, out float3 nonzeros)
{
    float3 inverse, matrix_;
    [unroll] for (uint c = 0; c < 3; ++c) {
        inverse[c] = asfloat(Source.Load(4 * (matrixAt[which] + c * 128 + at)));
        matrix_[c] = asfloat(Source.Load(4 * (matrixAt[which] + c * 128 + 64 + at)));
    }
    v *= inverse * norm;
    const float3 level = round(v);
    roots = sqrt(abs(level));
    nonzeros = level != 0 ? 1.0 : 0.0;
    return (v - level) * matrix_;
}

// The four 4 x 4 blocks' DCs, at (0, 0) .. (1, 1), as the first four coefficients; and back (then not divided).
float3 Hadamard(uint2 p, bool forward)
{
    const float4 s = Signs(p.x != 0, p.y != 0);
    return (forward ? 0.25 : 1.0) * (g_x[0] + s.y * g_x[1] + s.z * g_x[8] + s.w * g_x[9]);
}

[numthreads(8, 8, 1)]
void CSSmall(uint3 group : SV_GroupID, uint3 t : SV_GroupThreadID, uint me : SV_GroupIndex)
{
    const uint2 p = t.xy, origin = group.xy * 8;
    const float norm = asfloat(Source.Load(4 * (normAt.x + group.y * placesX + group.x)));
    const float mask = Sample(3, origin.x + p.x, origin.y + p.y);
    // As a sample: 4 x 4 block `block`, sample `in4` of it. As a coefficient: the blocks' coefficients interleaved.
    const uint2 block = p / 4, in4 = p % 4, cblock = p % 2, cin4 = p / 2;
    const uint first = block.y * 32 + block.x * 4, cfirst = cblock.y * 32 + cblock.x * 4;
    const uint dcAt = block.y * 8 + block.x;
    g_pixels[me] = Color(origin.x + p.x, origin.y + p.y);
    GroupMemoryBarrierWithGroupSync();
    uint i, j;
    [unroll] for (uint which = 0; which < 3; ++which) {
        float3 v = 0;
        if (which == 0) {  // IDENTITY: samples less the block's sample (1, 1), its mean, and at (1, 1) the first sample
            if (all(cin4 == 0)) {
                [unroll] for (i = 0; i < 4; ++i) [unroll] for (j = 0; j < 4; ++j) v += g_pixels[cfirst + i * 8 + j];
                v *= 1.0 / 16;
            } else {
                const uint2 from = all(cin4 == 1) ? uint2(0, 0) : cin4;
                v = g_pixels[cfirst + from.y * 8 + from.x] - g_pixels[cfirst + 9];
            }
        } else if (which == 1) {  // DCT2X2: three levels of 2 x 2 means and differences
            const float4 s = Signs(p.x >= 4, p.y >= 4);
            const uint at = in4.y * 16 + in4.x * 2;
            v = 0.25 * (g_pixels[at] + s.y * g_pixels[at + 1] + s.z * g_pixels[at + 8] + s.w * g_pixels[at + 9]);
        } else {  // DCT4X4: each block's, transposed
            [unroll] for (i = 0; i < 4; ++i) [unroll] for (j = 0; j < 4; ++j)
                v += (Cos4(cin4.x, i) * Cos4(cin4.y, j)) * g_pixels[cfirst + i * 8 + j];
            v *= 1.0 / 16;
        }
        g_x[me] = v;
        GroupMemoryBarrierWithGroupSync();
        if (which == 1) {
            if (all(p < 4)) {
                const float4 s = Signs(p.x >= 2, p.y >= 2);
                const uint at = (p.y % 2) * 16 + (p.x % 2) * 2;
                v = 0.25 * (g_x[at] + s.y * g_x[at + 1] + s.z * g_x[at + 8] + s.w * g_x[at + 9]);
            }
            GroupMemoryBarrierWithGroupSync();
            g_x[me] = v;
            GroupMemoryBarrierWithGroupSync();
        }
        if (all(p < 2)) v = Hadamard(p, true);
        float3 roots, nonzeros;
        v = Quantize(which, me, v, norm, roots, nonzeros);
        GroupMemoryBarrierWithGroupSync();
        g_x[me] = v;
        GroupMemoryBarrierWithGroupSync();
        if (which == 1) {
            if (all(p < 2)) v = Hadamard(p, false);
            GroupMemoryBarrierWithGroupSync();
            g_x[me] = v;
            GroupMemoryBarrierWithGroupSync();
            if (all(p < 4)) {
                const float4 s = Signs(p.x % 2, p.y % 2);
                const uint at = (p.y / 2) * 8 + p.x / 2;
                v = g_x[at] + s.y * g_x[at + 2] + s.z * g_x[at + 16] + s.w * g_x[at + 18];
            }
            GroupMemoryBarrierWithGroupSync();
            g_x[me] = v;
            GroupMemoryBarrierWithGroupSync();
            const float4 s = Signs(p.x % 2, p.y % 2);
            const uint at = (p.y / 2) * 8 + p.x / 2;
            v = g_x[at] + s.y * g_x[at + 4] + s.z * g_x[at + 32] + s.w * g_x[at + 36];
        } else {
            const float3 dc = Hadamard(block, false);
            if (which == 0) {
                float3 rest = 0;
                [unroll] for (i = 0; i < 4; ++i) [unroll] for (j = 0; j < 4; ++j)
                    if (i + j) rest += g_x[dcAt + i * 16 + j * 2];
                const float3 middle = dc - rest * (1.0 / 16);
                const uint2 from = all(in4 == 0) ? uint2(1, 1) : in4;
                v = all(in4 == 1) ? middle : g_x[dcAt + from.y * 16 + from.x * 2] + middle;
            } else {
                v = dc;
                [unroll] for (i = 0; i < 4; ++i) [unroll] for (j = 0; j < 4; ++j)
                    if (i + j) v += (Cos4(j, in4.y) * Cos4(i, in4.x)) * g_x[dcAt + i * 16 + j * 2];
            }
        }
        v *= mask;
        v *= v;
        v *= v;
        v *= v;
        g_sums[me] = float4(roots, dot(v, kChannelMul));
        g_counts[me] = nonzeros;
        GroupMemoryBarrierWithGroupSync();
        float4 sums = 0;
        float3 counts = 0;
        if (p.y == 0) [unroll] for (i = 0; i < 8; ++i) {
            sums += g_sums[i * 8 + p.x];
            counts += g_counts[i * 8 + p.x];
        }
        GroupMemoryBarrierWithGroupSync();
        if (p.y == 0) {
            g_sums[p.x] = sums;
            g_counts[p.x] = counts;
        }
        GroupMemoryBarrierWithGroupSync();
        if (me == 0) {
            sums = 0;
            counts = 0;
            [unroll] for (i = 0; i < 8; ++i) {
                sums += g_sums[i];
                counts += g_counts[i];
            }
            float bits = costDelta * (sums.x + sums.y + sums.z);
            [unroll] for (uint c = 0; c < 3; ++c) {
                const uint n = CeilLog2(uint(counts[c]) + 1) + 1;
                bits += zerosMul * (CeilLog2(n + 17) + n);
            }
            Put(which, group.xy, bits, sums.w, 64, norm);
        }
        GroupMemoryBarrierWithGroupSync();
    }
}
#endif
