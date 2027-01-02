// Deneb image shader: one pass per texture tile.
//  - nearest-neighbour (Texture.Load), or a linear / cubic kernel: widened to the zoom when zoomed out, at its
//    plain width when zoomed in with the pixel grid off
//  - window/level from native units (8/16-bit integers or float) to display
//  - channel isolation (R/G/B/A shown as gray), alpha over a checkerboard
//  - pixel grid and per-pixel values drawn from a digit atlas when zoomed in:
//      8-bit           000
//      >8-bit / float  000   (upper digits: value / 100)
//                      .00   (lower two digits)
//      RGB composite   three rows (R, G, B)
//  - brightness / contrast kept apart from the pixels (adjust.hlsl: constant buffer b1), in two of the three
//    ways this file is compiled: see PSMain
//  - a camera RAW's Bayer mosaic demosaiced per pixel (raw.hlsl, flag 25), in the variants compiled with
//    DENEB_IMAGE_RAW: the same three again, for those images only
//  - shaded relief and the terrain map (relief.hlsl, flags 5 and 31), in the variants compiled with
//    DENEB_IMAGE_RELIEF: the same three once more, for a gray image drawn with either

#if defined(DENEB_IMAGE_ADJUST_EXACT) || defined(DENEB_IMAGE_ADJUST_FREE)
#include "adjust.hlsl"
#endif

cbuffer CB : register(b0)
{
    float2 gViewport;      // render-target size (px)
    float2 gAnchorScreen;  // screen position of image pixel gAnchorImage (top-left corner)
    float2 gAnchorImage;   // integer image coordinate near the viewport (keeps float precision on huge images)
    float  gZoom;          // screen px per image px
    float  gTexScale;      // texture value -> native units (255, 65535 or 1)
    float4 gTileRect;      // tile x, y, w, h in image px
    float4 gLo;            // window low per display channel (native units)
    float4 gInvRange;      // 1 / (high - low)
    uint   gChannels;      // stored channels: 1, 2 or 4
    uint   gSrcChannels;   // meaningful channels: 1..4
    uint   gChannelMode;   // 0 composite, 1..4 = R, G, B, A isolated
    uint   gFlags;         // 1 grid, 2 values, 4 resample (zoomed out, or in with the grid off), 8 alpha checkerboard,
                           // 16 neighbouring tiles bound (resampling the full-resolution level of a tiled image);
                           // bits 8..15: which of the 8 neighbours (gNb0..gNb7) are bound (a streamed image's
                           // tile is not always on the GPU: the kernel then stops at that edge instead);
                           // bits 16..18: the view's orientation (OrientationBits: see ScreenToImageDir);
                           // bits 19..20: false colour of a gray view, 0 none, 1 viridis, 2 inferno, 3 log helix (ColorMap);
                           // bit 21 / 22: clipping warning at or above gClipHi / at or below gClipLo (a gray view);
                           // bit 23: alpha over gBackColor instead of the checkerboard (Image::alphaOnBackground);
                           // bit 24: colour management through gColorTable (DisplayColor);
                           // bit 25: a camera RAW's Bayer mosaic (raw.hlsl): this pixel is demosaiced here
                           // bit 26: a Bayer mosaic shown as its sites (Ctrl+5 / Ctrl+6), nearest: with 25 a camera
                           // RAW's (RawSite), without it a frame debayered on the CPU (FrameSite), whose pattern is
                           // bits 28..29 (the phase of its red, as gRawPattern);
                           // bit 27 (with 26): those sites in grey (Ctrl+6), all through one window (the CPU's)
                           // bit 30: CMYK inks (cmyk.h) in the four channels, drawn through gCmykTable (CmykColor)
    float4 gGlyphBox;      // glyph box inside an atlas cell: offset.xy, size.zw (normalised to the cell)
    uint   gTextMode;      // 0 int3, 1 split int, 2 split float, 3 rgb8, 4 rgb wide int, 5 rgb float,
                           // 6 / 7 a Bayer site (Ctrl+5 / Ctrl+6): its one value, wide int / float, in its filter's colour,
                           // 8 CMYK: four rows, each ink in percent (0 / 1 of a CMYK channel alone: its ink in percent)
    float  gTextHeight;    // glyph height (px)
    float  gGlyphAspect;   // glyph width / height
    float  gGlyphLod;      // atlas mip level for gTextHeight
    float  gAlphaMax;      // native value of opaque alpha
    float  gGridMinZoom;   // grid appears from this zoom
    uint   gFilter;        // resampling kernel: 1 linear (tent), 2 cubic (gCubicB, gCubicC), 3 Lanczos (a = 3)
    uint   gLevel;         // mip level of gTex the kernel reads (the CPU binds the reduced levels below 50%)
    // Colour transform for PQ / HLG / BT.2020 images (gTransfer 0: drawn as stored, the SDR path).
    float4 gCsc0;          // rows of source -> BT.709 linear matrix; w: source luminance weights (HLG OOTF)
    float4 gCsc1;
    float4 gCsc2;
    uint   gTransfer;      // 0 off, 1 SDR (sRGB curve), 2 linear, 3 PQ, 4 HLG
    uint   gOutput;        // 0 sRGB-encoded SDR swap chain, 1 linear scRGB (FP16 HDR swap chain), 2 the same for an SDR
                           // picture in the monitor's own colours: as 0 up to its table, whose linear light goes out
    float  gRefWhite;      // cd/m2 of signal 1.0 (SDR, linear) or the HLG nominal peak
    float  gOutScale;      // cd/m2 -> output units
    float  gSrcPeakPq;     // tone curve: source and target peaks as PQ codes
    float  gDstPeakPq;
    uint   gToneMap;       // 0 none, 1 BT.2390 EETF on maxRGB (HDR output), 2 the SDR curve on luminance (color.h)
    float  gHlgGamma;
    float  gUiScale;       // scRGB value of SDR white (grid, digits, checkerboard on an HDR swap chain)
    float  gCubicB;        // Mitchell-Netravali family: Catmull-Rom B = 0, C = 1/2; Mitchell B = C = 1/3; Bicubic B = 0, C = 3/4
    float  gCubicC;
    float  gTileStride;    // width / height of every tile but the last of a row / column (flag 16)
    float2 gImageSize;     // image px (flag 16: the kernel stops at the image edge, not the tile edge)
    // Clipping warning (flags 21, 22): native values, an integer image's already half a step inside (250 -> 249.5),
    // and the sRGB colours those pixels are painted.
    float  gClipLo;
    float  gClipHi;
    float4 gClipLoColor;
    float4 gClipHiColor;
    float4 gBackColor;     // flag 23: the window's background colour (sRGB)
    float4 gMid;           // midtones balance of R, G, B after the window (auto stretch): 0.5 linear
    // The colour map's variation (colormap.h MapShape), 1 each as the map is: x the exponent of Gray's value and of
    // where along Inferno a value falls, y Viridis's hue spread about its middle hue w (OKLCH radians), z the Log
    // helix's turns a doubling.
    float4 gMapShape;
    // Colours the output cannot show, brought in (GamutFit in color.h; 1: clipped): x, y of the colour transform, below 0 and
    // above 1, z, w of the monitor's table; and the luminance weights of the monitor's colours.
    float4 gFit;
    float4 gFitLuma;
    float4 gWide0;         // gOutput 2: rows of the monitor's linear light -> scRGB's
    float4 gWide1;
    float4 gWide2;
    float  gLeastScale;    // how far the kernel widens: to this scale (0.5, as reduced levels take over below it; an upscaled
                           // piece has none, and is drawn at 3/8 of its size at 150 %)
};

Texture2D<float4> gTex    : register(t0);
Texture2D<float>  gGlyphs : register(t1);
// Flag 16: the 8 neighbouring tiles at full resolution, row by row (above-left ... below-right, the tile itself
// left out), so the kernel reads across tile edges. Shader model 5 cannot index a texture array at run time.
Texture2D<float4> gNb0 : register(t2);
Texture2D<float4> gNb1 : register(t3);
Texture2D<float4> gNb2 : register(t4);
Texture2D<float4> gNb3 : register(t5);
Texture2D<float4> gNb4 : register(t6);
Texture2D<float4> gNb5 : register(t7);
Texture2D<float4> gNb6 : register(t8);
Texture2D<float4> gNb7 : register(t9);
// Flag 24: colour management (colorprofile.h), the image's colours -> the monitor's: each channel by its curve in (4096
// entries), the 65-node table, clamped, each channel's square root by its curve out. All read with Load and
// interpolated here in floats, as the CPU does it: a sampler's weights have 8 bits, too coarse for dark tones in a
// table of linear light.
Texture3D<float4> gColorTable   : register(t11);
Texture1D<float4> gColorShape   : register(t12);
Texture1D<float4> gColorUnshape : register(t13);
// Flag 30: CMYK inks -> sRGB (cmyk.h CmykTable), 17 nodes each way: C across, M down, Y + 17 K in depth.
Texture3D<float4> gCmykTable    : register(t15);
SamplerState gPoint  : register(s0);
SamplerState gLinear : register(s1);

struct VSOut { float4 pos : SV_Position; };

// The view's orientation (rotated / flipped, flag bits 16..18) on an offset: on screen -> in the image, and back.
// The image is sampled, filtered and adjusted in its own axes; only where its pixels land on screen moves.
float2 ScreenToImageDir(float2 d)
{
    float2 u = (gFlags & 0x10000) ? d.yx : d;
    return float2((gFlags & 0x20000) ? -u.x : u.x, (gFlags & 0x40000) ? -u.y : u.y);
}
float2 ImageToScreenDir(float2 r)
{
    float2 u = float2((gFlags & 0x20000) ? -r.x : r.x, (gFlags & 0x40000) ? -r.y : r.y);
    return (gFlags & 0x10000) ? u.yx : u;
}

VSOut VSMain(uint id : SV_VertexID)
{
    float2 corner = float2(id & 1, id >> 1);                    // triangle strip 0..3
    float2 rel = (gTileRect.xy - gAnchorImage) + corner * gTileRect.zw;  // exact integers
    float2 screen = gAnchorScreen + ImageToScreenDir(rel) * gZoom;
    VSOut o;
    o.pos = float4(screen.x / gViewport.x * 2 - 1, 1 - screen.y / gViewport.y * 2, 0, 1);
    return o;
}

static const uint GLYPH_DOT = 10, GLYPH_MINUS = 11, GLYPH_E = 12, GLYPH_PLUS = 13, GLYPH_SPACE = 14;

// ---- resampling
// Zoomed out, the kernel is widened by 1 / scale, so every texel under a screen pixel contributes (a plain 4x4
// bicubic would alias). The CPU picks the level that leaves a scale in (0.5, 1]: at most 8 texels per axis. Zoomed
// in the scale is 1: the plain kernel (4x4 for cubic). Weights are normalised, so the kernel simply stops at the
// tile edge, unless the neighbouring tiles are bound (flag 16): then it stops at the image edge.
float Kernel(float x)
{
    x = abs(x);
    if (gFilter == 1) return max(1 - x, 0);
    if (gFilter == 3) {  // Lanczos, a = 3: sinc(x) sinc(x / 3)
        if (x < 1e-5) return 1;
        if (x >= 3) return 0;
        float px = 3.14159265 * x;
        return 3 * sin(px) * sin(px / 3) / (px * px);
    }
    float B = gCubicB, C = gCubicC, x2 = x * x, x3 = x2 * x;
    if (x < 1) return ((12 - 9 * B - 6 * C) * x3 + (-18 + 12 * B + 6 * C) * x2 + (6 - 2 * B)) / 6;
    if (x < 2) return ((-B - 6 * C) * x3 + (6 * B + 30 * C) * x2 + (-12 * B - 48 * C) * x + (8 * B + 24 * C)) / 6;
    return 0;
}

// Full-resolution texel at tile-local p, which may lie in a neighbouring tile (flag 16; p within the image, at most
// a few texels outside the tile). Tiles left of / above this one are gTileStride wide / tall.
float4 TexelAcross(int2 p)
{
    int2 size = (int2)gTileRect.zw;
    int2 o = int2(p.x < 0 ? -1 : p.x >= size.x ? 1 : 0, p.y < 0 ? -1 : p.y >= size.y ? 1 : 0);
    int cell = (o.y + 1) * 3 + (o.x + 1);  // 4: the tile itself
    if (cell != 4 && !(gFlags & (256u << (cell < 4 ? cell : cell - 1)))) {  // that neighbour is not bound: edge texel
        p = clamp(p, int2(0, 0), size - 1);
        o = int2(0, 0);
    }
    int stride = (int)gTileStride;
    int3 q = int3(o.x < 0 ? p.x + stride : o.x > 0 ? p.x - size.x : p.x,
                  o.y < 0 ? p.y + stride : o.y > 0 ? p.y - size.y : p.y, 0);
    float4 v;
    [branch] switch ((o.y + 1) * 3 + (o.x + 1)) {
        case 0: v = gNb0.Load(q); break;
        case 1: v = gNb1.Load(q); break;
        case 2: v = gNb2.Load(q); break;
        case 3: v = gNb3.Load(q); break;
        case 4: v = gTex.Load(q); break;  // the tile itself (q = p)
        case 5: v = gNb4.Load(q); break;
        case 6: v = gNb5.Load(q); break;
        case 7: v = gNb6.Load(q); break;
        default: v = gNb7.Load(q); break;
    }
    return v;
}

// ---- Bayer sites (flag 26). The colour (0 R, 1 G, 2 B) of a site's 2x2 phase ((y & 1) << 1 | (x & 1)) under a
// pattern given as the phase of its red (0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR): blue is red's diagonal opposite, the two
// others are green (RawBayer::ColorOf).
int CfaColorOf(uint pattern, uint phase)
{
    const uint px = (pattern & 1u) ^ (phase & 1u), py = (pattern >> 1) ^ (phase >> 1);
    return px == py ? (px == 0 ? 0 : 2) : 1;
}

// Ctrl+5 up to 400%: the least share of the colour image mixed into a site (raw.hlsl RawSite says why).
static const float kCfaMix = 0.5f;

#ifdef DENEB_IMAGE_RAW
#include "raw.hlsl"  // a camera RAW's Bayer mosaic: demosaiced per pixel (flag 25)
#endif

// A frame debayered on the CPU (FITS BAYERPAT; codec/bayer.cpp) as its sites (flag 26 without 25). The debayer kept
// each site's own value in its colour's channel, so the mosaic is read back from the RGB pixel t (native units) at
// tile-local cell. value: that site's value in its colour's channel, the other two 0, the colour in alpha (the
// digits). Returned, what is shown: Ctrl+6 (flag 27) the value in grey (the CPU gives all three channels green's
// window); Ctrl+5 the site in its filter's colour, the others at the window's low end, and up to 400% weighted and
// the debayered pixel mixed in as a camera RAW's are (RawSite), its gains taken from the window's low end, which is
// what is black on screen (an astronomical frame's sky is above the file's zero).
float4 FrameSite(float4 t, int2 cell, out float4 value)
{
    const int2 at = cell + int2(gTileRect.xy);
    const int c = CfaColorOf((gFlags >> 28) & 3u, uint((at.y & 1) << 1) | uint(at.x & 1));
    const float v = c == 0 ? t.r : c == 1 ? t.g : t.b;
    value = float4(c == 0 ? v : 0.0f, c == 1 ? v : 0.0f, c == 2 ? v : 0.0f, float(c));
    [branch] if (gFlags & (1u << 27)) return float4(v, v, v, t.a);
    const float near = saturate((4.0f - log2(gZoom)) * 0.5f);  // 1 up to 400%, 0 from 1600%
    const float gainRB = 1.0f + 3.0f * near;
    const float lo = c == 0 ? gLo.r : c == 1 ? gLo.g : gLo.b;
    const float s = lo + (v - lo) * (c == 1 ? 1.0f + near : gainRB);
    float3 o = float3(c == 0 ? s : gLo.r, c == 1 ? s : gLo.g, c == 2 ? s : gLo.b);
    [branch] if (near > 0.0f) {
        const float3 w = (t.rgb - gLo.rgb) * gInvRange.rgb;  // the debayered pixel in the window, before the stretch
        const float top = max(w.r, max(w.g, w.b));
        const float keep = top > 0.0f ? saturate((gainRB - 1.0f / top) / (gainRB - 1.0f)) : 0.0f;
        o = lerp(o, t.rgb, max(kCfaMix * near, keep));
    }
    return float4(o, t.a);
}

float4 Resample(float2 local)  // tile-local image position -> filtered texture value
{
    uint lw, lh, levels;
    gTex.GetDimensions(gLevel, lw, lh, levels);
    float2 size = float2(lw, lh);
    float2 ratio = size / gTileRect.zw;              // level texels per image pixel
    float2 ks = clamp(gZoom / ratio, gLeastScale, 1.0);      // kernel scale (< 1 widens it)
    float2 r = (gFilter == 1 ? 1.0 : gFilter == 3 ? 3.0 : 2.0) / ks;      // support radius in texels
    float2 c = local * ratio - 0.5;                  // texel centres at integers
    bool across = (gFlags & 16) != 0;                // full resolution (ratio 1): tile-local = image px - tile origin
    int2 first = across ? -(int2)gTileRect.xy : 0;
    int2 last = across ? (int2)(gImageSize - gTileRect.xy) - 1 : (int2)size - 1;
    int2 lo = max((int2)floor(c - r) + 1, first);
    int2 hi = min((int2)floor(c + r), last);
    float4 sum = 0;
    float wsum = 0;
    [loop] for (int y = lo.y; y <= hi.y; ++y) {
        float wy = Kernel((y - c.y) * ks.y);
        [loop] for (int x = lo.x; x <= hi.x; ++x) {
            float w = wy * Kernel((x - c.x) * ks.x);
            float4 s;  // (?: would evaluate both sides)
            [branch] if (across) s = TexelAcross(int2(x, y));
            else s = gTex.Load(int3(x, y, gLevel));
            sum += w * s;
            wsum += w;
        }
    }
    return sum / wsum;
}

// The next reduced level of a tile, half the size of the one bound (EnsureMips).
float4 VSFull(uint id : SV_VertexID) : SV_Position
{
    float2 p = float2((id << 1) & 2, id & 2);  // one triangle covering the target
    return float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
}

float4 PSDown(float4 pos : SV_Position) : SV_Target
{
    // Catmull-Rom widened to the half size: 8 taps an axis (ShrinkBlock in image.cpp is the same on the CPU). A mean of
    // 2x2 texels alone lets fine regular detail through, a printed picture's dots above all, folded into a coarse
    // pattern that no zoom filter can take out again (moire). The taps go in pairs of one sign, each pair one bilinear
    // fetch between its two texels: 16 fetches for the 64 taps. Beyond the edge the sampler repeats the last texel.
    static const float kOffset[4] = {-2.75, -0.5 - 0.11328125 / 0.546875, 0.5 + 0.11328125 / 0.546875, 2.75};
    static const float kWeight[4] = {-0.046875, 0.546875, 0.546875, -0.046875};
    uint w, h;
    gTex.GetDimensions(w, h);
    const float2 mid = floor(pos.xy) * 2 + 1, texel = 1 / float2(w, h);  // the corner the output pixel's 2x2 texels share
    float4 sum = 0;
    [unroll] for (int y = 0; y < 4; ++y)
        [unroll] for (int x = 0; x < 4; ++x)
            sum += kWeight[y] * kWeight[x] * gTex.SampleLevel(gLinear, (mid + float2(kOffset[x], kOffset[y])) * texel, 0);
    // An undefined pixel (NaN) of a float image under the kernel: the mean of the 2x2 defined ones, so it does not
    // spread (tested by its bits: isnan is optimised away).
    [branch] if (any((asuint(sum) & 0x7FFFFFFF) > 0x7F800000)) {
        const int2 last = int2(w, h) - 1;
        float4 n = 0;
        sum = 0;
        [unroll] for (int i = 0; i < 4; ++i) {
            const float4 t = gTex.Load(int3(min((int2)mid - int2(i & 1, i >> 1), last), 0));
            const bool4 has = (asuint(t) & 0x7FFFFFFF) <= 0x7F800000;
            sum += has ? t : 0;
            n += has ? 1 : 0;
        }
        sum = n > 0 ? sum / max(n, 1) : asfloat(0x7FC00000);
    }
    return sum;
}

float4 Native(float4 t)
{
    float4 v = t * gTexScale;
    if (gChannels == 1) return float4(v.r, v.r, v.r, gAlphaMax);
    if (gChannels == 2) return float4(v.r, v.r, v.r, v.g);
    return v;
}

// One pixel of the bound full-resolution texture in native units (flag 25: a camera RAW's mosaic, demosaiced).
float4 PixelValue(int2 cell)
{
    float4 v = 0;
#ifdef DENEB_IMAGE_RAW
    [branch]
    if (gFlags & (1u << 25)) v = (gFlags & (1u << 26)) ? RawSite(cell) : RawDevelop(cell);
    else
#endif
    v = Native(gTex.Load(int3(cell, 0)));
    return v;
}

#ifdef DENEB_IMAGE_RELIEF
#include "relief.hlsl"  // shaded relief, the terrain map
#endif

uint Digit(uint v, uint place) // place: 0 = units
{
    [unroll] for (uint i = 0; i < 5; ++i) if (i < place) v /= 10;
    return v % 10;
}

uint Pow10(uint n) { uint r = 1; [unroll] for (uint i = 0; i < 6; ++i) if (i < n) r *= 10; return r; }

// Fixed-width integer, right aligned, n columns. Leading zeros are dimmed.
void IntGlyph(uint v, uint col, uint n, out uint glyph, out float dim)
{
    uint place = n - 1 - col;
    glyph = Digit(v, place);
    dim = (place > 0 && v < Pow10(place)) ? 0.33 : 1.0;
}

// Fixed-width float in n columns (non-negative part, '-' prefix when negative).
void FloatGlyph(float v, uint col, uint n, out uint glyph, out float dim)
{
    dim = 1.0;
    bool neg = v < 0;
    float a = abs(v);
    uint room = neg ? n - 1 : n;
    if (neg && col == 0) { glyph = GLYPH_MINUS; return; }
    uint c = neg ? col - 1 : col;
    uint intDigits = a < 10 ? 1 : a < 100 ? 2 : a < 1000 ? 3 : a < 10000 ? 4 : 5;
    if (intDigits > room) { glyph = GLYPH_PLUS; return; }
    uint decimals = intDigits + 1 < room ? room - intDigits - 1 : 0;
    uint scaled = (uint)(a * Pow10(decimals) + 0.5);
    uint totalDigits = intDigits + decimals;
    if (decimals > 0 && c == intDigits) { glyph = GLYPH_DOT; return; }
    uint di = (decimals > 0 && c > intDigits) ? c - 1 : c;   // digit index from the left
    uint place = totalDigits - 1 - di;
    glyph = Digit(scaled, place);
}

float3 TextColorFor(float3 bg)
{
    float lum = dot(bg, float3(0.299, 0.587, 0.114));
    return lum > 0.55 ? float3(0, 0, 0) : float3(1, 1, 1);
}

// ---- colour transform (PQ / HLG / BT.2020 images only; see color.cpp for the CPU twin)
float3 SrgbToLinear(float3 v) { return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }
float3 LinearToSrgb(float3 v) { return v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1.0 / 2.4) - 0.055; }

static const float PQ_M1 = 2610.0 / 16384.0, PQ_M2 = 2523.0 / 4096.0 * 128.0;
static const float PQ_C1 = 3424.0 / 4096.0, PQ_C2 = 2413.0 / 4096.0 * 32.0, PQ_C3 = 2392.0 / 4096.0 * 32.0;

float3 PqToNits(float3 e)
{
    float3 p = pow(saturate(e), 1.0 / PQ_M2);
    return 10000.0 * pow(max(p - PQ_C1, 0) / (PQ_C2 - PQ_C3 * p), 1.0 / PQ_M1);
}
float NitsToPq(float nits)
{
    float p = pow(saturate(nits / 10000.0), PQ_M1);
    return pow((PQ_C1 + PQ_C2 * p) / (1.0 + PQ_C3 * p), PQ_M2);
}
float3 HlgInverseOetf(float3 e)
{
    const float a = 0.17883277, b = 0.28466892, c = 0.55991073;
    e = saturate(e);
    return e <= 0.5 ? e * e / 3.0 : (exp((e - c) / a) + b) / 12.0;
}
// BT.2390 EETF on one value (cd/m2), computed in PQ space.
float Eetf(float nits)
{
    float e = NitsToPq(nits) / gSrcPeakPq;
    float maxLum = gDstPeakPq / gSrcPeakPq;
    float ks = max(1.5 * maxLum - 0.5, 0);
    if (e > ks) {
        float x = min((e - ks) / (1 - ks), 1), x2 = x * x, x3 = x2 * x;
        e = (2 * x3 - 3 * x2 + 1) * ks + (x3 - 2 * x2 + x) * (1 - ks) + (-2 * x3 + 3 * x2) * maxLum;
    }
    return PqToNits(e * gSrcPeakPq).x;
}
// The SDR curve (color.h) on a luminance (cd/m2): what to multiply the colour by.
float SdrToneRatio(float lum)
{
    lum = max(lum, 1e-4);
    float i = NitsToPq(lum);
    return PqToNits(pow(i, 1.18) * (1 + gDstPeakPq / (gSrcPeakPq * gSrcPeakPq) * i) / (1 + i / gDstPeakPq)).x / lum;
}
// BT.709 <-> BT.2020 (linear, D65), rows: scRGB output keeps the colours BT.709 cannot hold, clipped to BT.2020.
static const float3x3 k709To2020 = {0.6274039, 0.3292830, 0.0433131, 0.0690973, 0.9195404, 0.0113623,
                                    0.0163914, 0.0880133, 0.8955953};
static const float3x3 k2020To709 = {1.6604910, -0.5876411, -0.0728499, -0.1245505, 1.1328999, -0.0083494,
                                    -0.0181508, -0.1005789, 1.1187297};
// FitGamut() of color.cpp, where it is explained.
float3 FitCurve(float3 x, float reach, float most)
{
    float knee = 1 - most + most / reach;
    float3 u = x - knee;
    return u > 0 ? knee + u / (1 + u * (reach - 1) / ((reach - knee) * (1 - knee))) : x;
}
float3 FitGamut(float3 c, float light, float lo, float ref, float2 fit)
{
    [branch] if (fit.x > 1) {
        float m = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b));
        float a = light + (m - light) * 0.5;
        float reach = min(fit.x, (a - mn) / max(a - lo, 1e-6));
        if (reach > 1.0001 && a > 1e-6) {
            float d = (a - mn) / a, k = FitCurve(d, reach, 0.5).x / d;
            if (k < 1) c = lerp(a + (c - a) * k, a - a * FitCurve((a - c) / a, reach, 0.5), 0.25);
        }
    }
    [branch] if (fit.y > 1) {
        float m = max(c.r, max(c.g, c.b));
        float reach = min(fit.y, m / max(ref, 1e-6));
        if (reach > 1.0001) {
            float k = FitCurve(m, reach, 0.35).x / m;
            if (k < 1) c = lerp(c * k, FitCurve(c, reach, 0.35), 0.15);
        }
    }
    return c;
}
// Windowed signal (0..1, linear may exceed 1) -> output colour.
float3 ManagedColor(float3 s)
{
    float3 nits;
    if (gTransfer == 3) nits = PqToNits(s);
    else if (gTransfer == 4) {
        float3 e = HlgInverseOetf(s);
        float ys = dot(e, float3(gCsc0.w, gCsc1.w, gCsc2.w));
        nits = e * (gRefWhite * pow(max(ys, 1e-6), gHlgGamma - 1));
    } else if (gTransfer == 2) nits = s * gRefWhite;  // (negative: outside the primaries, clipped after the matrix)
    else nits = SrgbToLinear(saturate(s)) * gRefWhite;
    float3 rgb = float3(dot(gCsc0.xyz, nits), dot(gCsc1.xyz, nits), dot(gCsc2.xyz, nits));
    // SDR, the picture's colours beyond the output's brought in.
    [branch] if (gOutput != 1 && any(gFit.xy > 1)) {
        float lum = max(dot(nits, float3(gCsc0.w, gCsc1.w, gCsc2.w)), 0);
        float k = gOutScale * (gToneMap == 2 ? SdrToneRatio(lum) : 1);
        float lo = gTransfer == 2 ? 1e30 : min(nits.r, min(nits.g, nits.b)) * k;
        float ref = gTransfer == 1 ? max(nits.r, max(nits.g, nits.b)) * k : lum * k;
        return LinearToSrgb(saturate(FitGamut(rgb * k, lum * k, lo, ref, gFit.xy)));
    }
    // SDR: clipped to the output's primaries. scRGB: negative BT.709 values are the wider colours, which Windows
    // shows on an HDR display; only what lies outside BT.2020 too is clipped (a float file's stray negatives).
    rgb = gOutput == 1 ? mul(k2020To709, max(mul(k709To2020, rgb), 0)) : max(rgb, 0);
    if (gToneMap == 2) rgb *= SdrToneRatio(dot(nits, float3(gCsc0.w, gCsc1.w, gCsc2.w)));
    else if (gToneMap) {
        float m = max(rgb.r, max(rgb.g, rgb.b));
        if (m > 0) rgb *= Eetf(m) / m;
    }
    rgb *= gOutScale;
    return gOutput == 1 ? rgb : LinearToSrgb(saturate(rgb));
}
// ---- false colour (flag bits 19..20): a gray value (0..1, after the window) -> an sRGB-encoded colour: of viridis
// and inferno between the 256 entries of the map linearly, so 12/16-bit and float steps stay apart. src/colormap.cpp is its CPU twin.
static const float3 kColorMaps[512] = {
#include "colormap_table.inc"
};
#ifdef DENEB_IMAGE_RELIEF
uint ColorMapOf() { return (gFlags & 0x80000000u) ? 4 : (gFlags >> 19) & 3; }
#else
uint ColorMapOf() { return (gFlags >> 19) & 3; }
#endif
// sRGB-encoded -> OKLab (L, a, b).
float3 SrgbToOklab(float3 c)
{
    float3 lin = SrgbToLinear(c);
    float3 lms = float3(dot(lin, float3(0.4122214708, 0.5363325363, 0.0514459929)),
                        dot(lin, float3(0.2119034982, 0.6806995451, 0.1073969566)),
                        dot(lin, float3(0.0883024619, 0.2817188376, 0.6299787005)));
    lms = sign(lms) * pow(abs(lms), 1.0 / 3.0);
    return float3(dot(lms, float3(0.2104542553, 0.7936177850, -0.0040720468)),
                  dot(lms, float3(1.9779984951, -2.4285922050, 0.4505937099)),
                  dot(lms, float3(0.0259040371, 0.7827717662, -0.8086757660)));
}
// OKLab -> sRGB-encoded, toward the gray of the same lightness until sRGB has it.
float3 OklabToSrgb(float L, float a, float b)
{
    float3 lms = float3(L + 0.3963377774 * a + 0.2158037573 * b, L - 0.1055613458 * a - 0.0638541728 * b,
                        L - 0.0894841775 * a - 1.2914855480 * b);
    lms = lms * lms * lms;
    float3 lin = float3(dot(lms, float3(4.0767416621, -3.3077115913, 0.2309699292)),
                        dot(lms, float3(-1.2684380046, 2.6097574011, -0.3413193965)),
                        dot(lms, float3(-0.0041960863, -0.7034186147, 1.7076147010)));
    float g = L * L * L;
    float3 d = lin - g;
    float3 room = d > 0 ? (1 - g) / max(d, 1e-6) : g / max(-d, 1e-6);
    float k = min(1, min(room.x, min(room.y, room.z)));
    return LinearToSrgb(saturate(g + k * d));
}
// Map 3, the log helix (colormap.h): the hue once round for every doubling of the value (from 1/65535 of the window;
// gMapShape.z turns), the lightness rising a little, OKLCH L 0.44 .. 0.74, C 0.14 or toward the gray of the same
// lightness until sRGB has it. Computed, not a table: each of the 65536 steps of a 16-bit window is its own.
float3 LogHelix(float v)
{
    float oct = log2(1 + saturate(v) * 65535);
    float L = 0.44 + 0.30 * oct / 16, h = 6.2831853 * oct * gMapShape.z;
    return OklabToSrgb(L, 0.14 * cos(h), 0.14 * sin(h));
}
// A gray value of a gray view (0..1, after the window) on map, varied by gMapShape (map 0: gray, with its gamma).
float3 ColorMap(uint map, float v)
{
    float3 c;
    v = saturate(v);
#ifdef DENEB_IMAGE_RELIEF
    [branch] if (map == 4) return Terrain(v);
#endif
    [branch] if (map == 3) {
        c = LogHelix(v);
    } else if (map == 0) {
        float g = pow(v, gMapShape.x);
        c = float3(g, g, g);
    } else {
        if (gMapShape.x != 1) v = pow(v, gMapShape.x);  // Inferno: its colours moved along
        float x = v * 255.0;
        uint i = min((uint)x, 254u);
        uint base = (map - 1) * 256;
        c = lerp(kColorMaps[base + i], kColorMaps[base + i + 1], x - i);
        [branch] if (gMapShape.y != 1) {  // Viridis: each colour's hue spread from the middle one
            float3 lab = SrgbToOklab(c);
            float h = atan2(lab.z, lab.y);
            if (h < 0) h += 6.2831853;
            float ch = length(lab.yz), to = gMapShape.w + (h - gMapShape.w) * gMapShape.y;
            c = OklabToSrgb(lab.x, ch * cos(to), ch * sin(to));
        }
    }
    return c;
}

// Colour management (flag 24): a colour of the image, as the window leaves it (or as the HDR / BT.2020 transform
// gives it, sRGB), in the monitor's colours, from the table between its nodes (trilinear).
float3 ColorCurve(Texture1D<float4> curve, float3 c)
{
    float3 x = saturate(c) * 4095.0;
    int3 i = min(int3(x), 4094);
    float3 f = x - float3(i);
    float3 lo = float3(curve.Load(int2(i.r, 0)).r, curve.Load(int2(i.g, 0)).g, curve.Load(int2(i.b, 0)).b);
    float3 hi = float3(curve.Load(int2(i.r + 1, 0)).r, curve.Load(int2(i.g + 1, 0)).g, curve.Load(int2(i.b + 1, 0)).b);
    return lerp(lo, hi, f);
}
// Tetrahedral, as ColorConversion::Run (an affine function exactly).
float3 ColorTable(float3 c)
{
    float3 x = saturate(c) * 64.0;
    int3 i = min(int3(x), 63);
    float3 f = x - float3(i);
    int3 da, db;
    float3 w;
    if (f.x >= f.y) {
        if (f.y >= f.z)      { da = int3(1, 0, 0); db = int3(1, 1, 0); w = f.xyz; }
        else if (f.x >= f.z) { da = int3(1, 0, 0); db = int3(1, 0, 1); w = f.xzy; }
        else                 { da = int3(0, 0, 1); db = int3(1, 0, 1); w = f.zxy; }
    } else {
        if (f.x >= f.z)      { da = int3(0, 1, 0); db = int3(1, 1, 0); w = f.yxz; }
        else if (f.y >= f.z) { da = int3(0, 1, 0); db = int3(0, 1, 1); w = f.yzx; }
        else                 { da = int3(0, 0, 1); db = int3(0, 1, 1); w = f.zyx; }
    }
    float3 c0 = gColorTable.Load(int4(i, 0)).rgb;
    float3 a = gColorTable.Load(int4(i + da, 0)).rgb;
    float3 b = gColorTable.Load(int4(i + db, 0)).rgb;
    float3 c1 = gColorTable.Load(int4(i + 1, 0)).rgb;
    return c0 + w.x * (a - c0) + w.y * (b - a) + w.z * (c1 - b);
}
float3 DisplayColor(float3 c)
{
    float3 s = ColorCurve(gColorShape, c), v = ColorTable(s);
    [branch] if (any(gFit.zw > 1))  // (between the table and the curve out: the monitor's linear light)
        v = FitGamut(v, max(dot(v, gFitLuma.rgb), 0), min(s.r, min(s.g, s.b)), max(s.r, max(s.g, s.b)), gFit.zw);
    [branch] if (gOutput == 2) {
        v = max(v, 0);
        v = float3(dot(gWide0.rgb, v), dot(gWide1.rgb, v), dot(gWide2.rgb, v)) * gUiScale;
    } else v = ColorCurve(gColorUnshape, sqrt(saturate(v)));
    return v;
}

// CMYK (flag 30): inks (0 none .. 1 full) -> sRGB-encoded, as CmykTable::Apply: tetrahedral in C, M, Y within the
// two K slices about the ink's K, linear between them.
float3 CmykColor(float4 ink)
{
    float4 x = saturate(ink) * 16.0;
    int4 i = min(int4(x), 15);
    float4 f = x - float4(i);
    int3 da, db;
    float3 w;
    if (f.x >= f.y) {
        if (f.y >= f.z)      { da = int3(1, 0, 0); db = int3(1, 1, 0); w = f.xyz; }
        else if (f.x >= f.z) { da = int3(1, 0, 0); db = int3(1, 0, 1); w = f.xzy; }
        else                 { da = int3(0, 0, 1); db = int3(1, 0, 1); w = f.zxy; }
    } else {
        if (f.x >= f.z)      { da = int3(0, 1, 0); db = int3(1, 1, 0); w = f.yxz; }
        else if (f.y >= f.z) { da = int3(0, 1, 0); db = int3(0, 1, 1); w = f.yzx; }
        else                 { da = int3(0, 0, 1); db = int3(0, 1, 1); w = f.zyx; }
    }
    float3 s[2];
    [unroll] for (int k = 0; k < 2; ++k) {
        int3 p = int3(i.x, i.y, (i.w + k) * 17 + i.z);
        float3 c0 = gCmykTable.Load(int4(p, 0)).rgb;
        float3 a = gCmykTable.Load(int4(p + da, 0)).rgb;
        float3 b = gCmykTable.Load(int4(p + db, 0)).rgb;
        float3 c1 = gCmykTable.Load(int4(p + 1, 0)).rgb;
        s[k] = c0 + w.x * (a - c0) + w.y * (b - a) + w.z * (c1 - b);
    }
    return s[0] + f.w * (s[1] - s[0]);
}

// Display-encoded (sRGB) UI colour -> output space, and back (for contrast decisions). Identity on SDR.
float3 ToOut(float3 enc) { return gOutput != 0 ? SrgbToLinear(enc) * gUiScale : enc; }
float3 ToEnc(float3 col) { return gOutput != 0 ? LinearToSrgb(saturate(col / gUiScale)) : col; }

float4 Shade(float4 t, float4 raw, float4 probe, float2 local, float2 pos);

// Compiled three ways. Without a define: no brightness / contrast at all — the shader of every file that has
// none, and the one nearly every frame is drawn with. With DENEB_IMAGE_ADJUST_FREE for a file that has one while
// its pixels are filtered (zoomed out, or zoomed in with the grid off), with DENEB_IMAGE_ADJUST_EXACT while they
// are not (one sample on one screen pixel); the renderer picks by the frame.
// They are apart because of `precise`. The exact formula needs it (it gives the bits the saved file gets), and
// `precise` covers every value its values are computed from: in one shader together with the resampling filter,
// through whatever the two share, that costs the filter a quarter of its speed. A filtered pixel is there for
// the eye only (a saved file is made from the samples themselves), so its formula is compiled freely.
float4 PSMain(VSOut input) : SV_Target
{
    float2 local = (gAnchorImage - gTileRect.xy) + ScreenToImageDir((input.pos.xy - gAnchorScreen) / gZoom);  // tile-local image position
    int2 cell = clamp((int2)floor(local), int2(0, 0), (int2)gTileRect.zw - 1);
#ifdef DENEB_IMAGE_ADJUST_EXACT
    float4 raw = PixelValue(cell), t = raw;  // raw: the pixel's own value, for the digits
#ifdef DENEB_IMAGE_RAW
    [branch] if ((gFlags & (3u << 25)) == (3u << 25)) raw = RawSiteValue(cell);  // CFA: the site's own value
#endif
    [branch] if ((gFlags & (3u << 25)) == (1u << 26)) t = FrameSite(t, cell, raw);  // a debayered frame's sites
    float4 probe = raw;
    [branch] if (gAdjActive) {
        [branch] if (gFlags & (1u << 30)) t = AdjustInks(gAdjInteger ? round(t) : t, float2(cell) + gTileRect.xy);  // CMYK
        else t.rgb = AdjustColor(gAdjInteger ? round(t.rgb) : t.rgb, float2(cell) + gTileRect.xy);
    }
#else
    float4 raw = 0, t;  // raw: the pixel's own value, for the digits (>= 800%, level 0), also over a smooth image
    // The clipping warning tests the pixel's own value from 100% up (a smooth kernel overshoots at an edge, and the
    // digits and Copy have that value); zoomed out, what the screen pixel shows of several.
    const bool clipOwn = (gFlags & (3u << 21)) != 0 && gZoom >= 1;
#ifdef DENEB_IMAGE_RAW
    [branch]
    if (gFlags & (1u << 25)) {  // the mosaic's own resolution: demosaiced here, smoothly magnified when filtered
        [branch] if (gFlags & (1u << 26)) {  // CFA: the site under the screen pixel, never blended
            raw = RawSiteValue(cell);  // the digits: the site's own value (the status bar's)
            t = RawSite(cell);
        } else {
            raw = RawDevelop(cell);
            t = (gFlags & 4) ? RawDevelopFiltered(local) : raw;
        }
    } else
#endif
    if (gFlags & 4) {
        t = Native(Resample(local));
#ifdef DENEB_IMAGE_RELIEF
        if (!Has(t.r)) t = Native(NearestTexel(local));  // (the filter spreads a missing value over its width)
#endif
        if ((gFlags & 2) || clipOwn) raw = PixelValue(cell);
    } else t = raw = PixelValue(cell);
    // A debayered frame's sites (never resampled: the CPU leaves flag 4 off).
    [branch] if ((gFlags & (3u << 25)) == (1u << 26)) t = FrameSite(t, cell, raw);
    float4 probe = clipOwn ? raw : t;  // before brightness / contrast: the file's values
#ifdef DENEB_IMAGE_ADJUST_FREE
    [branch] if (gAdjActive) {
        [branch] if (gFlags & (1u << 30)) t = AdjustInksFreely(gAdjInteger ? round(t) : t, local + gTileRect.xy);  // CMYK
        else t.rgb = AdjustColorFreely(gAdjInteger ? round(t.rgb) : t.rgb, local + gTileRect.xy);
    }
#endif
#endif
#ifdef DENEB_IMAGE_RELIEF
    gReliefLight = 1;
    [branch] if (gReliefOn) gReliefLight = ReliefLight(local, (gFlags & 4) != 0);
    if (!Has(HeightOf(NearestTexel(local)))) gReliefLight = -1;
#endif
    return Shade(t, raw, probe, local, input.pos.xy);
}

#ifdef DENEB_IMAGE_RELIEF
#define MAP_DRAWN (map != 0 || gMapShape.x != 1 || gReliefOn || gReliefLight < 0)
// A gray view's colour: black where it has no value; the relief alone in gray, or the map's colour under its light.
float3 MapColor(uint map, float v)
{
    if (gReliefLight < 0) return float3(0, 0, 0);
    if (!gReliefOn) return ColorMap(map, v);
    float g = pow(gReliefLight, gMapShape.x);
    [branch] if (map == 0) return float3(g, g, g);
    return ReliefColor(ColorMap(map, v), gReliefLight);
}
#else
#define MAP_DRAWN (map != 0 || gMapShape.x != 1)
#define MapColor ColorMap
#endif

// A screen pixel from its value on: window / levels, colour, channels, alpha, grid, pixel values.
// raw: the pixel's own value (the digits show it whatever became of t); probe: the value the clipping warning
// tests (PSMain); local: tile-local image position.
// The grid and the digits are laid out in the pixel's cell as it is on screen, so they stay upright when the view
// is rotated or flipped: gAnchorScreen is a pixel corner, so the cell position is the fraction of the offset from it.
float4 Shade(float4 t, float4 raw, float4 probe, float2 local, float2 pos)
{
    const bool cmyk = (gFlags & (1u << 30)) != 0;
    float4 n;
    [branch] if (cmyk) {
        // CMYK: the window (and the midtones balance) on what each ink leaves of the paper's light, as on RGB's light,
        // K's from the CPU (the three colours' mean); n is then that light, 1 - the ink drawn.
        n = saturate(((gAlphaMax - t) - gLo) * gInvRange);
        [branch] if (any(gMid != 0.5)) n = (gMid - 1) * n / ((2 * gMid - 1) * n - gMid);
        probe = gAlphaMax - probe;  // the clipping warning of one ink alone: at no ink (white) / full ink (black)
    } else {
        n = saturate((t - gLo) * gInvRange);
        // Auto stretch: the midtones transfer function, (m - 1) x / ((2m - 1) x - m), in the shader itself and not as a
        // curve table, as a balance of 0.002 rises steeply from 0 and a table would band a dark sky.
        [branch] if (any(gMid.rgb != 0.5)) n.rgb = (gMid.rgb - 1) * n.rgb / ((2 * gMid.rgb - 1) * n.rgb - gMid.rgb);
    }
    float3 col;
    float alpha = 1;
    uint map = ColorMapOf();  // false colour: of a gray image, or of one channel shown alone (never of RGB)
    if (gChannelMode == 0) {
        col = cmyk ? CmykColor(1 - n) : n.rgb;
        if (gSrcChannels == 2 || gSrcChannels == 4) alpha = n.a;
        // the windowed signal, not tone-mapped (Gray too once its gamma is varied)
        if (MAP_DRAWN && gSrcChannels <= 2) col = ToOut(MapColor(map, n.r));
        else {
            if (gTransfer != 0) col = ManagedColor((t.rgb - gLo.rgb) * gInvRange.rgb);
            [branch] if (gFlags & (1u << 24)) col = DisplayColor(col);
            else if (gTransfer == 0 || gOutput != 1) col = ToOut(col);
        }
    } else {
        uint c = gChannelMode - 1;
        float v = c == 0 ? n.r : c == 1 ? n.g : c == 2 ? n.b : n.a;
        col = ToOut(MAP_DRAWN ? MapColor(map, v) : float3(v, v, v));
    }
    if ((gFlags & 8) && alpha < 1) {
        uint2 q = (uint2)(pos.xy / 8);
        float chk = ((q.x + q.y) & 1) ? 0.24 : 0.17;
        float3 under = (gFlags & (1u << 23)) ? gBackColor.rgb : float3(chk, chk, chk);
        [branch] if (gOutput == 2) {  // as on an SDR monitor: in the sRGB curve, here for the values below 0 as well
            float3 v = col / gUiScale;
            v = lerp(under, sign(v) * LinearToSrgb(abs(v)), alpha);
            col = sign(v) * SrgbToLinear(abs(v)) * gUiScale;
        } else col = lerp(ToOut(under), col, alpha);
    }
    // Clipping warning of a gray view (the CPU sets the flags only for a gray image or one channel shown alone):
    // painted over whatever the pixel is, before the grid and the digits, which keep their contrast on it.
    if (gFlags & (3u << 21)) {
        uint c = gChannelMode == 0 ? 0 : gChannelMode - 1;
        float v = c == 0 ? probe.r : c == 1 ? probe.g : c == 2 ? probe.b : probe.a;
        if ((gFlags & (1u << 21)) && v >= gClipHi) col = ToOut(gClipHiColor.rgb);
        else if ((gFlags & (1u << 22)) && v <= gClipLo) col = ToOut(gClipLoColor.rgb);
    }

    float cellPx = gZoom;
    float2 f = frac((pos - gAnchorScreen) / gZoom) * cellPx;   // position inside the pixel cell (screen px)

    if ((gFlags & 1) && cellPx >= gGridMinZoom) {
        if (f.x < 1.0 || f.y < 1.0) {
            float lum = dot(ToEnc(col), float3(0.299, 0.587, 0.114));
            col = lerp(col, ToOut(lum > 0.5 ? float3(0, 0, 0) : float3(1, 1, 1)), 0.28);
        }
    }

    if (gFlags & 2) {
        uint rows = gTextMode == 8 ? 4 : gTextMode == 0 || gTextMode >= 6 ? 1 : gTextMode <= 2 ? 2 : 3;
        uint cols = gTextMode <= 3 || gTextMode == 8 ? 3 : 5;
        float h = gTextHeight, cw = h * gGlyphAspect, lh = h * 1.08;
        float2 block = float2(cols * cw, rows * lh - (lh - h));
        float2 p = f - (cellPx - block) * 0.5;
        if (p.x >= 0 && p.y >= 0 && p.x < block.x && p.y < block.y) {
            uint row = (uint)(p.y / lh);
            uint ci = (uint)(p.x / cw);
            float2 g = float2((p.x - ci * cw) / cw, (p.y - row * lh) / h);
            if (g.y < 1.0 && row < rows && ci < cols) {
                uint channel = gChannelMode == 0 ? 0 : gChannelMode - 1;
                float value = channel == 0 ? raw.r : channel == 1 ? raw.g : channel == 2 ? raw.b : raw.a;
                // CMYK: an ink in percent (split, 16-bit: the percent's hundredths as mode 1 has a value's)
                if (cmyk) value *= (gTextMode == 1 ? 10000.0 : 100.0) / gAlphaMax;
                uint glyph = GLYPH_SPACE;
                float dim = 1.0;
                float3 tc = TextColorFor(ToEnc(col));
                if (gTextMode == 8) {
                    // Each ink on its row, in its colour (K gray)
                    float v = row == 0 ? raw.r : row == 1 ? raw.g : row == 2 ? raw.b : raw.a;
                    IntGlyph((uint)(max(v * 100.0 / gAlphaMax, 0) + 0.5), ci, 3, glyph, dim);
                    float3 tint = row == 0 ? float3(0.2, 0.85, 1) : row == 1 ? float3(1, 0.3, 0.85) : row == 2 ? float3(1, 0.9, 0.2)
                                                                                                         : float3(0.7, 0.7, 0.7);
                    float lum = dot(ToEnc(col), float3(0.299, 0.587, 0.114));
                    tc = lum > 0.55 ? tint * 0.45 : lerp(tint, float3(1, 1, 1), 0.25);
                } else if (gTextMode == 0) {
                    IntGlyph((uint)(max(value, 0) + 0.5), ci, 3, glyph, dim);
                } else if (gTextMode == 1) {
                    uint v = (uint)(max(value, 0) + 0.5);
                    if (row == 0) IntGlyph(v / 100, ci, 3, glyph, dim);
                    else if (ci == 0) { glyph = GLYPH_DOT; dim = 0.6; }
                    else glyph = Digit(v % 100, 2 - ci);
                } else if (gTextMode == 2) {
                    float a = abs(value);
                    if (row == 0) {
                        uint ip3 = (uint)min(floor(a), 999.0);
                        if (value < 0 && ci == 0) glyph = GLYPH_MINUS;
                        else IntGlyph(value < 0 ? min(ip3, 99u) : ip3, ci, 3, glyph, dim);
                        if (a >= 1000) glyph = GLYPH_PLUS;
                    } else {
                        uint frac2 = (uint)(frac(a) * 100 + 0.5);
                        frac2 = min(frac2, 99u);
                        if (ci == 0) { glyph = GLYPH_DOT; dim = 0.6; }
                        else glyph = Digit(frac2, 2 - ci);
                    }
                } else {
                    // A Bayer site: its value on one row (RawSiteValue / FrameSite hold it in its own colour's
                    // channel, the other two 0, and the colour in alpha)
                    uint tintRow = row;
                    float v = row == 0 ? raw.r : row == 1 ? raw.g : raw.b;
                    [branch] if (gTextMode >= 6) {
                        tintRow = uint(raw.a);
                        v = raw.r + raw.g + raw.b;
                    }
                    if (gTextMode == 5 || gTextMode == 7) FloatGlyph(v, ci, cols, glyph, dim);
                    else IntGlyph((uint)(max(v, 0) + 0.5), ci, cols, glyph, dim);
                    float3 tint = tintRow == 0 ? float3(1, 0.25, 0.25) : tintRow == 1 ? float3(0.25, 1, 0.25) : float3(0.35, 0.55, 1);
                    float lum = dot(ToEnc(col), float3(0.299, 0.587, 0.114));
                    tc = lum > 0.55 ? tint * 0.45 : lerp(tint, float3(1, 1, 1), 0.25);
                }
                float2 cellUV = gGlyphBox.xy + g * gGlyphBox.zw;
                float2 uv = float2((glyph + cellUV.x) / 16.0, cellUV.y);
                float a = gGlyphs.SampleLevel(gLinear, uv, gGlyphLod);
                // Contrasting outline (~1 px) so digits stay readable on any pixel colour.
                float2 d = float2(gGlyphBox.z / 16.0 / cw, gGlyphBox.w / h) * 1.25;
                float halo = max(max(gGlyphs.SampleLevel(gLinear, uv + float2(d.x, 0), gGlyphLod),
                                     gGlyphs.SampleLevel(gLinear, uv - float2(d.x, 0), gGlyphLod)),
                                 max(gGlyphs.SampleLevel(gLinear, uv + float2(0, d.y), gGlyphLod),
                                     gGlyphs.SampleLevel(gLinear, uv - float2(0, d.y), gGlyphLod)));
                float3 haloColor = dot(tc, float3(0.299, 0.587, 0.114)) > 0.5 ? float3(0, 0, 0) : float3(1, 1, 1);
                col = lerp(col, ToOut(haloColor), saturate(halo * 1.2) * 0.55 * dim);
                col = lerp(col, ToOut(tc), saturate(a * 1.15) * dim);
            }
        }
    }
    return float4(col, 1);
}
