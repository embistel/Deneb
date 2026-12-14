// A Fujifilm X-Trans RAW developed on the GPU (codec/xtrans_gpu.cpp): LibRaw's own steps, one compute pass each, in
// the same integer and float operations in the same order (`precise`, no fused multiply-adds), so the pixels are the
// ones LibRaw makes with Deneb's settings. In order:
//   CSScale      the sensor's values less black, times the white balance (LibRaw's copy_bayer, scale_colors)
//   CSGreen      green on every red and blue site, in four directions (xtrans_interpolate, one pass)
//   CSSolitary   red and blue on the solitary green sites
//   CSRedBlue    red on the blue sites and blue on the red ones
//   CSGreenBlock red and blue on the 2x2 blocks of green
//   CSDerive     CIELab of each direction and its derivative across it
//   CSHomogeneity  how many neighbours of each direction are as smooth as the smoothest
//   CSFinal      the most homogeneous directions averaged, the 8-pixel border filled from its neighbours
//                (border_interpolate), then camera RGB to linear sRGB (convert_to_rgb)
// LibRaw works in 512-pixel tiles; these passes work on the whole picture as if it were one tile, in bands of rows
// held by the scratch buffers. A pixel next to a seam between two of LibRaw's tiles can differ (LibRaw's own seams);
// no other may.

cbuffer XTransCB : register(b0)
{
    int    gWidth;        // the picture (LibRaw's visible area)
    int    gHeight;
    int    gScratchTop;   // the picture's row held by the scratch buffers' first row
    int    gScratchRows;  // rows the scratch buffers hold
    int4   gRange;        // this dispatch: x0, y0, x1, y1 (end exclusive); CSSolitary steps 3 at a time from x0, y0
    int    gSgRow;        // the solitary green's row and column, modulo 3
    int    gSgCol;
    int    gHasPattern;   // 1: a black level per site is left to take off with the white balance (LibRaw's cblack[6+])
    int    gOutTop;       // the picture's row held by the output buffer's first row
    uint   gRawPitch;     // CSScale: bytes from one row of the sensor's values to the next
    uint   gRawLeft;      // CSScale: the picture's first column in them
    uint2  gPad;
    uint4  gCfa[9];       // colour of each site of the 6x6 pattern, (row % 6) * 6 + col % 6: 0 R, 1 G, 2 B
    int4   gHex[36];      // LibRaw's allhex: (column, row) offset k of [row % 3][col % 3], ((r * 3 + c) * 8 + k), two a vector
    uint4  gBlack[9];     // black level per site: the colour's (LibRaw's cblack[colour] after adjust_bl)
    int4   gPattern[9];   // per site: the pattern's black left for scale_colors
    float4 gScale;        // LibRaw's scale_mul per colour
    float4 gXyz[3];       // LibRaw's xyz_cam (camera RGB -> XYZ over the white point), for CIELab
    float4 gCam[3];       // LibRaw's rgb_cam (camera RGB -> linear sRGB)
};

ByteAddressBuffer  gRaw     : register(t0);  // CSScale: the sensor's values, 16 bits each, from the picture's first row
Texture2D<uint>    gMosaic  : register(t1);  // the rest: CSScale's result, LibRaw's image[][colour] before the demosaic
Buffer<float>      gCbrt    : register(t2);  // LibRaw's cube-root table for CIELab, 65536 entries

RWTexture2D<uint>          gMosaicOut : register(u0);  // CSScale
RWStructuredBuffer<uint2>  gRgb  : register(u0);  // four directions of scratch rows: R | G << 16, B
RWStructuredBuffer<float4> gDrv  : register(u1);  // the derivative of each direction
RWStructuredBuffer<uint>   gHomo : register(u2);  // homogeneity of each direction, a byte each
RWStructuredBuffer<uint2>  gOut  : register(u3);  // the output rows: R | G << 16, B | opaque alpha << 16

int Site(int2 p) { return int((uint(p.y) % 6u) * 6u + uint(p.x) % 6u); }  // p is never negative
uint Cfa(int2 p) { const int s = Site(p); return gCfa[s >> 2][s & 3]; }
uint Mos(int2 p) { return gMosaic.Load(int3(p, 0)); }
int Clip(int v) { return clamp(v, 0, 65535); }

// allhex[row % 3][col % 3][k] as a (column, row) offset.
int2 Hex(int2 p, int k)
{
    const int i = int(((uint(p.y) % 3u) * 3u + uint(p.x) % 3u) * 8u) + k;
    const int4 v = gHex[i >> 1];
    return (i & 1) ? v.zw : v.xy;
}

uint Index(int2 p, int d) { return (uint(d) * uint(gScratchRows) + uint(p.y - gScratchTop)) * uint(gWidth) + uint(p.x); }
uint3 Rgb(int2 p, int d)
{
    const uint2 v = gRgb[Index(p, d)];
    return uint3(v.x & 0xFFFFu, v.x >> 16, v.y);
}
void SetRgb(int2 p, int d, uint3 c) { gRgb[Index(p, d)] = uint2(c.r | (c.g << 16), c.b); }
uint Channel(uint3 c, uint k) { return k == 0 ? c.r : k == 1 ? c.g : c.b; }

[numthreads(16, 16, 1)]
void CSScale(uint3 id : SV_DispatchThreadID)
{
    const int2 p = int2(id.xy);
    if (p.x >= gWidth || p.y >= gHeight) return;
    const int s = Site(p);
    const uint f = gCfa[s >> 2][s & 3];
    const uint at = uint(p.y) * gRawPitch + (gRawLeft + uint(p.x)) * 2u;
    const uint two = gRaw.Load(at & ~3u);
    const uint raw = (at & 2u) != 0 ? two >> 16 : two & 0xFFFFu;
    const uint black = gBlack[s >> 2][s & 3];
    const int v = raw > black ? int(raw - black) : 0;
    int scaled;
    if (gHasPattern != 0) {  // scale_colors_loop with cblack[6+]: a zero stays zero
        precise float m = float(v - gPattern[s >> 2][s & 3]) * gScale[f];
        scaled = v != 0 ? int(m) : 0;
    } else {
        precise float m = float(v) * gScale[f];
        scaled = int(m);
    }
    gMosaicOut[p] = uint(Clip(scaled));
}

// Green in four directions on each red and blue site, kept within the greens of its hexagon; a green site's own
// value in all four. Every site also starts with its own colour, nothing in the others (LibRaw's copy of image[]).
[numthreads(16, 16, 1)]
void CSGreen(uint3 id : SV_DispatchThreadID)
{
    const int2 p = gRange.xy + int2(id.xy);
    if (p.x >= gRange.z || p.y >= gRange.w) return;
    const uint f = Cfa(p);
    const int own = int(Mos(p));
    if (f == 1) {
        [unroll] for (int d = 0; d < 4; ++d) SetRgb(p, d, uint3(0, own, 0));
        return;
    }
    int lo = 0xFFFF, hi = 0;
    [unroll] for (int k = 0; k < 6; ++k) {
        const int g = int(Mos(p + Hex(p, k)));
        lo = min(lo, g);
        hi = max(hi, g);
    }
    const int2 h0 = Hex(p, 0), h1 = Hex(p, 1), h2 = Hex(p, 2), h3 = Hex(p, 3), h4 = Hex(p, 4), h5 = Hex(p, 5);
    int color[4];
    color[0] = 174 * (int(Mos(p + h1)) + int(Mos(p + h0))) - 46 * (int(Mos(p + 2 * h1)) + int(Mos(p + 2 * h0)));
    color[1] = 223 * int(Mos(p + h3)) + int(Mos(p + h2)) * 33 + 92 * (own - int(Mos(p - h2)));
    color[2] = 164 * int(Mos(p + h4)) + 92 * int(Mos(p - 2 * h4)) + 33 * (2 * own - int(Mos(p + 3 * h4)) - int(Mos(p - 3 * h4)));
    color[3] = 164 * int(Mos(p + h5)) + 92 * int(Mos(p - 2 * h5)) + 33 * (2 * own - int(Mos(p + 3 * h5)) - int(Mos(p - 3 * h5)));
    const int swap = (uint(p.y - gSgRow) % 3u) == 0 ? 1 : 0;
    [unroll] for (int c = 0; c < 4; ++c) {
        const int g = max(lo, min(color[c] >> 8, hi));
        SetRgb(p, c ^ swap, uint3(f == 0 ? own : 0, g, f == 2 ? own : 0));
    }
}

// Red and blue on each solitary green, from its neighbours one and two sites away across and down; of the diagonal
// pairs of directions, the one that changes less.
[numthreads(16, 16, 1)]
void CSSolitary(uint3 id : SV_DispatchThreadID)
{
    const int2 p = gRange.xy + 3 * int2(id.xy);
    if (p.x >= gRange.z || p.y >= gRange.w) return;
    int h = int(Cfa(p + int2(1, 0)));
    if (h == 1) return;  // not an X-Trans pattern (LibRaw stops there too)
    const int own = int(Mos(p));
    float diff[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    int red[6] = {0, 0, 0, 0, 0, 0}, blue[6] = {0, 0, 0, 0, 0, 0};
    [unroll] for (int d = 0; d < 6; ++d) {
        const int2 step = (d & 1) ? int2(0, 1) : int2(1, 0);
        const int dir = d < 2 ? d : d < 4 ? 2 : 3;
        [unroll] for (int c = 0; c < 2; ++c) {
            const int2 o = step * (1 << c);
            const uint3 a = Rgb(p + o, dir), b = Rgb(p - o, dir);
            const int g = 2 * own - int(a.g) - int(b.g);
            const int xa = int(Channel(a, uint(h))), xb = int(Channel(b, uint(h)));
            const int value = g + xa + xb;
            if (h == 0) red[d] = value;
            else blue[d] = value;
            if (d > 1) {
                precise float t = float(a.g) - float(b.g) - float(xa) + float(xb);
                precise float gf = float(g);
                precise float s = t * t + gf * gf;
                diff[d] = diff[d] + s;
            }
            h ^= 2;
        }
        if (d > 1 && (d & 1) != 0) {  // (HLSL's && evaluates both sides: diff[d - 1] only here)
            if (diff[d - 1] < diff[d]) {
                red[d] = red[d - 1];
                blue[d] = blue[d - 1];
            }
        }
        if (d < 2 || (d & 1) != 0) SetRgb(p, dir, uint3(Clip(red[d] / 2), own, Clip(blue[d] / 2)));
        h ^= 2;
    }
}

// Red on the blue sites and blue on the red ones, from the neighbours one site away or three, whichever way green
// changes less.
[numthreads(16, 16, 1)]
void CSRedBlue(uint3 id : SV_DispatchThreadID)
{
    const int2 p = gRange.xy + int2(id.xy);
    if (p.x >= gRange.z || p.y >= gRange.w) return;
    const uint native = Cfa(p);
    if (native == 1) return;
    const uint f = 2 - native;
    const bool down = (uint(p.y - gSgRow) % 3u) != 0;
    const int2 cs = down ? int2(0, 1) : int2(1, 0);
    const int2 hs = down ? int2(3, 0) : int2(0, 3);
    const int across = down ? 0 : 1;
    [unroll] for (int d = 0; d < 4; ++d) {
        const uint3 o = Rgb(p, d), cp = Rgb(p + cs, d), cm = Rgb(p - cs, d), hp = Rgb(p + hs, d), hm = Rgb(p - hs, d);
        const int g0 = int(o.g);
        const bool useC = d > 1 || ((d ^ across) & 1) != 0 ||
                          abs(g0 - int(cp.g)) + abs(g0 - int(cm.g)) < 2 * (abs(g0 - int(hp.g)) + abs(g0 - int(hm.g)));
        const uint3 a = useC ? cp : hp, b = useC ? cm : hm;
        const int v = Clip((int(Channel(a, f)) + int(Channel(b, f)) + 2 * g0 - int(a.g) - int(b.g)) / 2);
        SetRgb(p, d, f == 0 ? uint3(v, o.g, o.b) : uint3(o.r, o.g, v));
    }
}

// Red and blue on the greens of the 2x2 blocks, from the red and blue sites of their hexagon.
[numthreads(16, 16, 1)]
void CSGreenBlock(uint3 id : SV_DispatchThreadID)
{
    const int2 p = gRange.xy + int2(id.xy);
    if (p.x >= gRange.z || p.y >= gRange.w) return;
    if (Cfa(p) != 1 || (uint(p.y - gSgRow) % 3u) == 0 || (uint(p.x - gSgCol) % 3u) == 0) return;
    [unroll] for (int d = 0; d < 4; ++d) {
        const int2 ha = Hex(p, 2 * d), hb = Hex(p, 2 * d + 1);
        const uint3 o = Rgb(p, d), a = Rgb(p + ha, d), b = Rgb(p + hb, d);
        int r, bl;
        if (any(ha + hb != 0)) {
            const int g = 3 * int(o.g) - 2 * int(a.g) - int(b.g);
            r = Clip((g + 2 * int(a.r) + int(b.r)) / 3);
            bl = Clip((g + 2 * int(a.b) + int(b.b)) / 3);
        } else {
            const int g = 2 * int(o.g) - int(a.g) - int(b.g);
            r = Clip((g + int(a.r) + int(b.r)) / 2);
            bl = Clip((g + int(a.b) + int(b.b)) / 2);
        }
        SetRgb(p, d, uint3(r, o.g, bl));
    }
}

// LibRaw's cielab: (L, a, b) times 64, cut to integers.
int3 Lab(uint3 c)
{
    precise float x = 0.5f, y = 0.5f, z = 0.5f;
    x = x + gXyz[0].x * float(c.r);
    y = y + gXyz[1].x * float(c.r);
    z = z + gXyz[2].x * float(c.r);
    x = x + gXyz[0].y * float(c.g);
    y = y + gXyz[1].y * float(c.g);
    z = z + gXyz[2].y * float(c.g);
    x = x + gXyz[0].z * float(c.b);
    y = y + gXyz[1].z * float(c.b);
    z = z + gXyz[2].z * float(c.b);
    const float fx = gCbrt[Clip(int(x))], fy = gCbrt[Clip(int(y))], fz = gCbrt[Clip(int(z))];
    precise float l = 64.0f * (116.0f * fy - 16.0f);
    precise float a = 32000.0f * (fx - fy);
    precise float b = 12800.0f * (fy - fz);
    return int3(int(l), int(a), int(b));
}

// The derivative of each direction's CIELab across that direction (across, down and the two diagonals).
[numthreads(16, 16, 1)]
void CSDerive(uint3 id : SV_DispatchThreadID)
{
    const int2 p = gRange.xy + int2(id.xy);
    if (p.x >= gRange.z || p.y >= gRange.w) return;
    float4 dv;
    [unroll] for (int d = 0; d < 4; ++d) {
        const int2 f = d == 0 ? int2(1, 0) : d == 1 ? int2(0, 1) : d == 2 ? int2(1, 1) : int2(-1, 1);
        const int3 l0 = Lab(Rgb(p, d)), lp = Lab(Rgb(p + f, d)), lm = Lab(Rgb(p - f, d));
        const int g = 2 * l0.x - lp.x - lm.x;
        const int u = 2 * l0.y - lp.y - lm.y + g * 500 / 232;
        const int w = 2 * l0.z - lp.z - lm.z - g * 500 / 580;
        dv[d] = float(g * g + u * u + w * w);
    }
    gDrv[Index(p, 0)] = dv;
}

[numthreads(16, 16, 1)]
void CSHomogeneity(uint3 id : SV_DispatchThreadID)
{
    const int2 p = gRange.xy + int2(id.xy);
    if (p.x >= gRange.z || p.y >= gRange.w) return;
    const float4 c = gDrv[Index(p, 0)];
    float tr = min(min(c.x, c.y), min(c.z, c.w));
    tr *= 8.0f;
    uint4 n = 0;
    [unroll] for (int v = -1; v <= 1; ++v)
        [unroll] for (int h = -1; h <= 1; ++h) n += uint4(gDrv[Index(p + int2(h, v), 0)] <= tr);
    gHomo[Index(p, 0)] = n.x | (n.y << 8) | (n.z << 16) | (n.w << 24);
}

[numthreads(16, 16, 1)]
void CSFinal(uint3 id : SV_DispatchThreadID)
{
    const int2 p = gRange.xy + int2(id.xy);
    if (p.x >= gRange.z || p.y >= gRange.w) return;
    const uint native = Cfa(p);
    uint3 px = 0;
    if (p.x >= 6 && p.y >= 6 && p.x < gWidth - 6 && p.y < gHeight - 6) {
        uint4 hm = 0;
        [unroll] for (int v = -2; v <= 2; ++v)
            [unroll] for (int h = -2; h <= 2; ++h) {
                const int2 q = p + int2(h, v);
                if (q.x >= 7 && q.y >= 7 && q.x < gWidth - 7 && q.y < gHeight - 7) {
                    const uint m = gHomo[Index(q, 0)];
                    hm += uint4(m & 255u, (m >> 8) & 255u, (m >> 16) & 255u, m >> 24);
                }
            }
        uint top = max(max(hm.x, hm.y), max(hm.z, hm.w));
        top -= top >> 3;
        uint3 sum = 0;
        uint count = 0;
        [unroll] for (int d = 0; d < 4; ++d)
            if (hm[d] >= top) {
                sum += Rgb(p, d);
                ++count;
            }
        px = sum / count;
    } else {
        px = native == 0 ? uint3(Mos(p), 0, 0) : native == 1 ? uint3(0, Mos(p), 0) : uint3(0, 0, Mos(p));
    }
    if (p.x < 8 || p.y < 8 || p.x >= gWidth - 8 || p.y >= gHeight - 8) {
        uint3 sum = 0, count = 0;
        [unroll] for (int v = -1; v <= 1; ++v)
            [unroll] for (int h = -1; h <= 1; ++h) {
                const int2 q = p + int2(h, v);
                if (q.x >= 0 && q.y >= 0 && q.x < gWidth && q.y < gHeight) {
                    const uint c = Cfa(q), m = Mos(q);
                    if (c == 0) { sum.r += m; ++count.r; }
                    else if (c == 1) { sum.g += m; ++count.g; }
                    else { sum.b += m; ++count.b; }
                }
            }
        if (native != 0 && count.r != 0) px.r = sum.r / count.r;
        if (native != 1 && count.g != 0) px.g = sum.g / count.g;
        if (native != 2 && count.b != 0) px.b = sum.b / count.b;
    }
    precise float r = gCam[0].x * float(px.r) + gCam[0].y * float(px.g) + gCam[0].z * float(px.b);
    precise float g = gCam[1].x * float(px.r) + gCam[1].y * float(px.g) + gCam[1].z * float(px.b);
    precise float b = gCam[2].x * float(px.r) + gCam[2].y * float(px.g) + gCam[2].z * float(px.b);
    const uint3 o = uint3(clamp(int3(int(r), int(g), int(b)), 0, 65535));
    gOut[uint(p.y - gOutTop) * uint(gWidth) + uint(p.x)] = uint2(o.r | (o.g << 16), o.b | 0xFFFF0000u);
}
