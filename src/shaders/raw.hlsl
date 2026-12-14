// Camera RAW: the Bayer mosaic is demosaiced where it is drawn. Included by image.hlsl in its variants compiled
// with DENEB_IMAGE_RAW: the image shaders for an image whose pixels are the sensor's mosaic (image.h RawBayer),
// one channel, R16_UNORM: the mosaic white-balanced already (RawNormalize when the tile is packed), so a tap is
// a load. In RawCB (renderer.cpp) beside it: the colour of each 2x2 phase and the camera's colour matrix; in
// gRawTone LibRaw's tone curve (codec/raw.cpp makes both). At
// the mosaic's own resolution each screen pixel is demosaiced (PSMain); below 50% the pixels are the half-size
// image PSDownRaw makes of the 2x2 quads (EnsureMips), resampled as those of any other image. raw_demosaic.inc
// is the demosaic itself, shared with the CPU twin of Image::Sample and DevelopRawImage.
//
// A Bayer tile is uploaded with a border of RAW_HALO pixels around it (renderer.cpp): its neighbours' pixels, and
// at the image's edge the image reflected. So every window the demosaic reads lies in the tile's own texture, at
// a position of the same phase as the site it stands for, and no tile's demosaic depends on another being there.
// Four: each site's demosaic reads the 7x7 window around it (RAW_REACH in raw_demosaic.inc), and a smooth
// magnification (RawDevelopFiltered) also demosaics the pixel up and left of the one under the screen pixel, one
// further out.

cbuffer RawCB : register(b2)
{
    uint   gRawPattern;  // colour at (0, 0) of the image: 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR
    uint3  gRawPad;
    float4 gRawM0;       // linear camera RGB -> linear sRGB (rows): LibRaw's rgb_cam
    float4 gRawM1;
    float4 gRawM2;
    float4 gRawUnbalance;  // per phase: a site's value times this is the same before the white balance (Ctrl+6)
};
Buffer<uint> gRawTone : register(t14);  // LibRaw's curve: linear 16-bit in, sRGB 16-bit out

// Pixels of border around a Bayer tile, as renderer.cpp uploads it (kRawHalo in image.h).
#define RAW_HALO 4

static const int2 RAW_HALO2 = int2(RAW_HALO, RAW_HALO);

// Colour (0 R, 1 G, 2 B) of a sensor site's 2x2 phase: the pattern gives the phase of red, blue is its diagonal
// opposite, the two others are green (RawBayer::ColorOf).
int RawColorOf(uint phase)
{
    return CfaColorOf(gRawPattern, phase);
}

// The sensor site (dx, dy) from tile-local p: its white-balanced linear value, an integer 0..65535 (p a pixel
// of the tile; dx, dy constants).
float RawTap(int2 p, int dx, int dy)
{
    return round(gTex.Load(int3(p + int2(dx, dy) + RAW_HALO2, 0)).r * 65535.0f);
}

#define RAW_FUNC
#define RAW_OUT out float3
#define RAW_REF(name) inout float name
#define RAW_FOR [unroll] for
float RawAbs(float x) { return abs(x); }
#define RAW_TAPS int2 p,
#define RAW_NAME RawDemosaic
#define TAP(dx, dy) RawTap(p, dx, dy)
#include "raw_demosaic.inc"
#undef RAW_NAME
#undef TAP
#undef RAW_TAPS
#undef RAW_REF
#undef RAW_OUT
#undef RAW_FUNC
#undef RAW_FOR
#if RAW_HALO <= RAW_REACH
#error A Bayer tile's border must cover the demosaic's window and one more pixel
#endif

// Linear camera RGB -> linear sRGB (LibRaw's convert_to_rgb: float products, truncated to an integer), then its
// tone curve: the 99th percentile and the sRGB transfer (codec/raw.cpp).
float3 RawTone(float3 lin)
{
    precise float r = gRawM0.x * lin.r + gRawM0.y * lin.g + gRawM0.z * lin.b;
    precise float g = gRawM1.x * lin.r + gRawM1.y * lin.g + gRawM1.z * lin.b;
    precise float b = gRawM2.x * lin.r + gRawM2.y * lin.g + gRawM2.z * lin.b;
    const int3 k = clamp(int3(r, g, b), 0, 65535);
    return float3(gRawTone[k.r], gRawTone[k.g], gRawTone[k.b]);
}

// The demosaiced pixel at tile-local position p: native 16-bit sRGB values (R, G, B, opaque), what an image
// decoded to RGB would hold there.
float4 RawDevelop(int2 p)
{
    const int c0 = RawColorOf(uint((p.y & 1) << 1) | uint(p.x & 1));
    const int cx = RawColorOf(uint((p.y & 1) << 1) | uint((p.x + 1) & 1));
    precise float3 lin = 0;
    RawDemosaic(p, c0, cx, lin);
    float4 v = float4(RawTone(lin), 65535.0f);
    return v;
}

// CFA (Ctrl+5, flag 26): the sensor site at p in its filter's colour, through the same tone curve as a developed
// pixel: native 16-bit values, opaque. From 1600% the site as it is (the other two colours 0, no colour matrix: a
// site has one colour). Up to 400% a 2x2 quad reads as the colour image there, in colour and in brightness, not as
// a darker green (two of its four sites are green, and each site lights one colour of three): the site counts
// four times (red, blue: one a quad) or twice (green: two), and the developed pixel is mixed in, at kCfaMix or
// more: in a bright part as much as keeps a red or blue site (four times, the first to reach white) below white,
// all of it at white. The quad's mean is then the developed pixel's, its sites the less distinct the brighter it
// is. Between the two, from one to the other (kCfaMix: image.hlsl, which a debayered frame's sites share).
// Ctrl+6 (flag 27): the site in grey, its value before the white balance (RawUnbalanced), through the same curve.
float RawUnbalanced(int2 p, uint phase)
{
    precise float v = RawTap(p, 0, 0) * gRawUnbalance[phase];
    return floor(v);
}

float4 RawSite(int2 p)
{
    const uint phase = uint((p.y & 1) << 1) | uint(p.x & 1);
    [branch] if (gFlags & (1u << 27)) {
        const float g = float(gRawTone[clamp(int(RawUnbalanced(p, phase)), 0, 65535)]);
        return float4(g, g, g, 65535.0f);
    }
    const int c = RawColorOf(phase);
    const float near = saturate((4.0f - log2(gZoom)) * 0.5f);  // 1 up to 400%, 0 from 1600%
    const float gainRB = 1.0f + 3.0f * near;  // a red or blue site's weight (a green one's: 1 + near)
    const float v = RawTap(p, 0, 0) * (c == 1 ? 1.0f + near : gainRB);
    float3 o = float3(c == 0 ? v : 0.0f, c == 1 ? v : 0.0f, c == 2 ? v : 0.0f);
    [branch] if (near > 0.0f) {
        const int cx = RawColorOf(uint((p.y & 1) << 1) | uint((p.x + 1) & 1));
        float3 lin = 0;
        RawDemosaic(p, c, cx, lin);
        const float3 developed = float3(dot(gRawM0.xyz, lin), dot(gRawM1.xyz, lin), dot(gRawM2.xyz, lin));
        // Its brightest colour as a part of the curve's white (the curve: that white, then the sRGB transfer).
        const float e = float(gRawTone[clamp(int(max(developed.r, max(developed.g, developed.b))), 0, 65535)]) / 65535.0f;
        const float top = e <= 0.04045f ? e / 12.92f : pow((e + 0.055f) / 1.055f, 2.4f);
        const float keep = top > 0.0f ? saturate((gainRB - 1.0f / top) / (gainRB - 1.0f)) : 0.0f;
        o = lerp(o, developed, max(kCfaMix * near, keep));
    }
    const int3 k = clamp(int3(o), 0, 65535);
    return float4(float(gRawTone[k.r]), float(gRawTone[k.g]), float(gRawTone[k.b]), 65535.0f);
}

// The same site's own value, for the digits: what the demosaic gets (black subtracted, white balanced, 0..65535),
// under Ctrl+6 before the white balance, as the status bar gives it (App::StatusRight, RawNormalize on the CPU: the
// same number). In its colour's channel, the other two 0, the colour in alpha (Shade's digits).
float4 RawSiteValue(int2 p)
{
    const uint phase = uint((p.y & 1) << 1) | uint(p.x & 1);
    const int c = RawColorOf(phase);
    const float v = (gFlags & (1u << 27)) ? RawUnbalanced(p, phase) : RawTap(p, 0, 0);
    return float4(c == 0 ? v : 0.0f, c == 1 ? v : 0.0f, c == 2 ? v : 0.0f, float(c));
}

// Zoomed in with the pixel grid off: the demosaiced pixels around the position (texel centres on integers),
// linearly blended, a smooth magnification as of any other image. On a texel's centre only one is computed.
float4 RawDevelopFiltered(float2 local)
{
    const float2 c = clamp(local - 0.5, -gTileRect.xy, gImageSize - gTileRect.xy - 1.0);
    const float2 f = floor(c);
    const int2 p = clamp(int2(f), int2(-1, -1), (int2)gTileRect.zw - 1);
    const float2 r = c - f;
    float4 v00 = RawDevelop(p);
    float4 t = v00;
    [branch]
    if (r.x != 0.0f || r.y != 0.0f) {
        float4 v10 = RawDevelop(p + int2(1, 0)), v01 = RawDevelop(p + int2(0, 1)), v11 = RawDevelop(p + 1);
        t = lerp(lerp(v00, v10, r.x), lerp(v01, v11, r.x), r.y);
    }
    return t;
}

// First reduced level of a Bayer tile (half size), drawn by EnsureMips: each pixel is one 2x2 quad of the mosaic,
// each colour the mean of the sites of that colour in the quad (the halo supplies the mirrored edge site on an
// odd-sized tile so every quad has 1 R, 2 G and 1 B), developed as a demosaiced pixel is. GenerateMips makes the rest.
float4 PSDownRaw(float4 pos : SV_Position) : SV_Target
{
    const int2 p = (int2)pos.xy * 2;
    precise float3 sum = float3(0, 0, 0);
    [unroll]
    for (int i = 0; i < 4; ++i) {
        const int2 s = p + int2(i & 1, i >> 1);
        const uint phase = uint(i);  // p is even, so s's phase is i
        const float v = RawTap(p, i & 1, i >> 1);
        const int c = RawColorOf(phase);
        if (c == 0) sum.r += v;
        else if (c == 1) sum.g += v;
        else sum.b += v;
    }
    const precise float3 lin = float3(sum.r, sum.g * 0.5f, sum.b);
    return float4(RawTone(lin) * (1.0f / 65535.0f), 1.0f);
}
