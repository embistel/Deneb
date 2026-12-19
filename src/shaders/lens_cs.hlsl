// A camera RAW's lens distortion corrected (codec/lens.h; lens_gpu.cpp runs these), a band of output rows at a time:
//  CSDemosaic  the mosaic's rows the band reads (gUpload: the sensor's values, 16 bits each) demosaiced as the screen
//              demosaics them (raw_demosaic.inc): linear RGB 0..65535, rounded, into gScratch. A group of 32 x 8 sites
//              reads the 38 x 14 under their windows once (gTile) and demosaics each of the 34 x 10 around them on
//              its own once (gSite), where each site's 7x7 window demosaic does its eight neighbours' again
//  CSRemosaic  each site of the band takes its own colour from gScratch, Catmull-Rom at the position the lens warp
//              gives, made a sensor value again (RawNormalize turned round): gSites. The picture stays a mosaic, and
//              everything after (the screen's demosaic, tiles, saving) is as for any other file
//  CSWarpRgb   a developed picture (X-Trans: linear RGBA16 rows in gUpload): each pixel Catmull-Rom at the
//              position the lens warp gives: gRgb
//  CSWarpRing  the same from the rows the X-Trans develop left on the GPU (xtrans_gpu.cpp): a ring of gUpRows rows
//              in gScratch, image row y at y % gUpRows
// A position is a pixel's centre (i + 0.5); the taps beyond the rows held take the nearest row held (and column).

cbuffer LensCB : register(b0)
{
    int    gWidth;       // the image
    int    gHeight;
    int    gBandTop;     // the band: output rows gBandTop .. + gBandRows
    int    gBandRows;
    int    gSrcTop;      // the rows the taps read (gScratch, or gUpload for CSWarpRgb): image rows gSrcTop .. + gSrcRows
    int    gSrcRows;
    int    gUpTop;       // CSDemosaic: gUpload's rows of sensor values, image rows gUpTop .. + gUpRows
    int    gUpRows;      // (CSWarpRing: the rows the ring holds)
    uint   gPattern;     // colour at (0, 0): 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR
    uint3  gPad0;
    float4 gBlack;       // per 2x2 phase, as RawBayer has them
    float4 gScale;
    float  gCx;          // LensWarp
    float  gCy;
    float  gRadius;
    float  gK;           // scale / radius
    float  gKt0;
    float  gKt1;
    float  gTableStep;   // (entries - 1) / tableMax
    float  gPad1;
};

ByteAddressBuffer         gUpload  : register(t0);
Buffer<float>             gTable   : register(t1);  // LensWarp::ratio
RWStructuredBuffer<uint2> gScratch : register(u0);  // R | G << 16, B | A << 16
RWBuffer<uint>            gSites   : register(u1);  // R16_UINT: the band's sites
RWBuffer<uint4>           gRgb     : register(u2);  // R16G16B16A16_UINT: the band's pixels

// LensWarp::ratio's last entry (kLensTable - 1).
static const float kTableLast = 511.0f;

// LensWarp::Map.
float2 LensSource(float2 p)
{
    const float2 c = float2(gCx, gCy);
    const float2 v = (p - c) * gK;
    const float r2 = v.x * v.x + v.y * v.y;
    const float t = sqrt(r2) * gTableStep;
    float ratio;
    [branch] if (t >= kTableLast) {
        ratio = gTable[uint(kTableLast)];
    } else {
        const uint i = uint(t);
        ratio = gTable[i] + (gTable[i + 1] - gTable[i]) * (t - float(i));
    }
    const float2 tangential = float2(gKt0 * 2.0f * v.x * v.y + gKt1 * (r2 + 2.0f * v.x * v.x),
                                     gKt1 * 2.0f * v.x * v.y + gKt0 * (r2 + 2.0f * v.y * v.y));
    return c + gRadius * (v * ratio + tangential);
}

void CatmullRom(float f, out float w[4])
{
    const float f2 = f * f, f3 = f2 * f;
    w[0] = 0.5f * (-f3 + 2.0f * f2 - f);
    w[1] = 0.5f * (3.0f * f3 - 5.0f * f2 + 2.0f);
    w[2] = 0.5f * (-3.0f * f3 + 4.0f * f2 + f);
    w[3] = 0.5f * (f3 - f2);
}

int LensColorOf(uint phase)  // image.hlsl CfaColorOf
{
    const uint px = (gPattern & 1u) ^ (phase & 1u), py = (gPattern >> 1) ^ (phase >> 1);
    return px == py ? (px == 0 ? 0 : 2) : 1;
}

int Mirror(int i, int n)  // image.h MirrorBayerIndex, for i at most a few pixels out
{
    if (i < 0) i = -i;
    if (i >= n) i = 2 * (n - 1) - i;
    return i;
}

// The sensor site (dx, dy) from p, white-balanced (RawNormalize), from gUpload.
float LensTap(int2 p, int dx, int dy)
{
    const int x = Mirror(p.x + dx, gWidth), y = Mirror(p.y + dy, gHeight);
    const uint at = (uint(y - gUpTop) * uint(gWidth) + uint(x)) * 2u;
    const uint word = gUpload.Load(at & ~3u);
    const uint v = (at & 2u) != 0 ? word >> 16 : word & 0xFFFFu;
    const uint phase = uint((y & 1) << 1) | uint(x & 1);
    precise float d = float(v) - gBlack[phase];
    precise float n = floor(d * gScale[phase]);
    return min(d > 0.0f ? n : 0.0f, 65535.0f);
}

// CSDemosaic's group: 32 x 8 sites (lens_gpu.cpp dispatches it so). gTile: the sites under their 7x7 windows, each
// read and white-balanced once (LensTap); gSite: the group's sites and those around them, each demosaiced on its own
// once (RAW_SITE: red - green, green, blue - green). The window demosaic (raw_demosaic.inc) then is the median of
// nine of these, as there.
#define LENS_GROUP_W 32
#define LENS_GROUP_H 8
#define LENS_SITE_W (LENS_GROUP_W + 2)
#define LENS_SITE_H (LENS_GROUP_H + 2)
#define LENS_TILE_W (LENS_GROUP_W + 6)
#define LENS_TILE_H (LENS_GROUP_H + 6)
groupshared float gTile[LENS_TILE_H][LENS_TILE_W];
groupshared float3 gSite[LENS_SITE_H][LENS_SITE_W];

#define RAW_FUNC
#define RAW_REF(name) inout float name
float RawAbs(float x) { return abs(x); }
#include "raw_demosaic.inc"

// The site at (sx, sy) of gSite (gTile's (sx + 2, sy + 2)): colour c, cx along x for a green one.
float3 LensSite(int sx, int sy, int c, int cx)
{
#define RAW_T(dx, dy) gTile[sy + 2 + (dy)][sx + 2 + (dx)]
    precise float ro, go, bo;
    RAW_SITE(c, cx, ro, go, bo)
#undef RAW_T
    precise float3 v = float3(ro - go, go, bo - go);
    return v;
}

[numthreads(16, 16, 1)]
void CSDemosaic(uint3 group : SV_GroupID, uint index : SV_GroupIndex)
{
    const int x0 = int(group.x) * LENS_GROUP_W, row0 = int(group.y) * LENS_GROUP_H;  // rows from gSrcTop
    for (uint i = index; i < uint(LENS_TILE_W * LENS_TILE_H); i += 256u) {
        const int tx = int(i % uint(LENS_TILE_W)), ty = int(i / uint(LENS_TILE_W));
        const int row = row0 + ty - 3;
        // (rows no site of the band's reads stay out: they may be past the uploaded ones)
        gTile[ty][tx] = row < gSrcRows + 3 ? LensTap(int2(x0 + tx - 3, gSrcTop + row), 0, 0) : 0.0f;
    }
    GroupMemoryBarrierWithGroupSync();
    // The green sites first and then the red and blue ones (half of each row each), so that the threads run together
    // (a wave) mostly go the same way through RAW_SITE.
    const uint half = uint(LENS_SITE_W * LENS_SITE_H) / 2u, perRow = uint(LENS_SITE_W) / 2u;
    for (uint j = index; j < 2u * half; j += 256u) {
        const bool green = j < half;
        const uint k = green ? j : j - half;
        const int sy = int(k / perRow);
        const int y = gSrcTop + row0 + sy - 1;
        const uint greenX = 1u ^ (gPattern & 1u) ^ (gPattern >> 1) ^ uint(y & 1);  // the column parity of a green site
        const int sx = 2 * int(k % perRow) + int((green ? greenX : greenX ^ 1u) ^ 1u);  // (x0 - 1 is odd)
        const int x = x0 - 1 + sx;
        const uint phase = uint((y & 1) << 1) | uint(x & 1);
        gSite[sy][sx] = LensSite(sx, sy, LensColorOf(phase), LensColorOf(phase ^ 1u));
    }
    GroupMemoryBarrierWithGroupSync();
    const int sx = int(index % uint(LENS_GROUP_W)) + 1, sy = int(index / uint(LENS_GROUP_W)) + 1;
    const int x = x0 + sx - 1, row = row0 + sy - 1;
    if (x >= gWidth || row >= gSrcRows) return;
    float rg[9], bg[9];
    [unroll] for (int n = 0; n < 9; ++n) {
        const float3 v = gSite[sy + n / 3 - 1][sx + n % 3 - 1];
        rg[n] = v.x;
        bg[n] = v.z;
    }
    const float g0 = gSite[sy][sx].y;
    precise float3 lin;
    lin.r = g0 + RawMedian9(rg[0], rg[1], rg[2], rg[3], rg[4], rg[5], rg[6], rg[7], rg[8]);
    lin.g = g0;
    lin.b = g0 + RawMedian9(bg[0], bg[1], bg[2], bg[3], bg[4], bg[5], bg[6], bg[7], bg[8]);
    const uint3 k = uint3(clamp(round(lin), 0.0f, 65535.0f));
    gScratch[uint(row) * uint(gWidth) + uint(x)] = uint2(k.r | (k.g << 16), k.b | 0xFFFF0000u);
}

[numthreads(16, 16, 1)]
void CSRemosaic(uint3 id : SV_DispatchThreadID)
{
    const int x = int(id.x), row = int(id.y);
    if (x >= gWidth || row >= gBandRows) return;
    const int y = gBandTop + row;
    const uint phase = uint((y & 1) << 1) | uint(x & 1);
    const int c = LensColorOf(phase);
    const float2 s = LensSource(float2(x, y) + 0.5f) - 0.5f;
    const float2 s0 = floor(s);
    float wx[4], wy[4];
    CatmullRom(s.x - s0.x, wx);
    CatmullRom(s.y - s0.y, wy);
    const int ix = int(s0.x) - 1, iy = int(s0.y) - 1;
    float sum = 0.0f;
    [unroll] for (int j = 0; j < 4; ++j) {
        const uint sy = uint(clamp(iy + j, gSrcTop, gSrcTop + gSrcRows - 1) - gSrcTop);
        float across = 0.0f;
        [unroll] for (int i = 0; i < 4; ++i) {
            const uint sx = uint(clamp(ix + i, 0, gWidth - 1));
            const uint2 v = gScratch[sy * uint(gWidth) + sx];
            const uint ch = c == 0 ? (v.x & 0xFFFFu) : c == 1 ? (v.x >> 16) : (v.y & 0xFFFFu);
            across += wx[i] * float(ch);
        }
        sum += wy[j] * across;
    }
    const float lin = clamp(sum, 0.0f, 65535.0f);
    const float raw = lin / gScale[phase] + gBlack[phase];
    // White stays white (rounding down could put it a step below).
    gSites[uint(row) * uint(gWidth) + uint(x)] = uint(clamp(lin >= 65535.0f ? ceil(raw) : round(raw), 0.0f, 65535.0f));
}

// A pixel of the band: Catmull-Rom at its source position, from the uploaded rows or (ring) the ring of developed rows.
void WarpRgb(uint3 id, bool ring)
{
    const int x = int(id.x), row = int(id.y);
    if (x >= gWidth || row >= gBandRows) return;
    const int y = gBandTop + row;
    const float2 s = LensSource(float2(x, y) + 0.5f) - 0.5f;
    const float2 s0 = floor(s);
    float wx[4], wy[4];
    CatmullRom(s.x - s0.x, wx);
    CatmullRom(s.y - s0.y, wy);
    const int ix = int(s0.x) - 1, iy = int(s0.y) - 1;
    float3 sum = 0.0f;
    [unroll] for (int j = 0; j < 4; ++j) {
        const uint sy = uint(clamp(iy + j, gSrcTop, gSrcTop + gSrcRows - 1));
        float3 across = 0.0f;
        [unroll] for (int i = 0; i < 4; ++i) {
            const uint sx = uint(clamp(ix + i, 0, gWidth - 1));
            uint2 v;
            if (ring) v = gScratch[(sy % uint(gUpRows)) * uint(gWidth) + sx];
            else v = gUpload.Load2(((sy - uint(gSrcTop)) * uint(gWidth) + sx) * 8u);
            across += wx[i] * float3(float(v.x & 0xFFFFu), float(v.x >> 16), float(v.y & 0xFFFFu));
        }
        sum += wy[j] * across;
    }
    const uint3 k = uint3(clamp(round(sum), 0.0f, 65535.0f));
    gRgb[uint(row) * uint(gWidth) + uint(x)] = uint4(k, 65535u);
}

[numthreads(16, 16, 1)]
void CSWarpRgb(uint3 id : SV_DispatchThreadID) { WarpRgb(id, false); }

[numthreads(16, 16, 1)]
void CSWarpRing(uint3 id : SV_DispatchThreadID) { WarpRgb(id, true); }
