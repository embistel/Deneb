// Deneb image shader: one pass per texture tile.
//  - nearest-neighbour (Texture.Load) or smooth (trilinear) sampling
//  - window/level from native units (8/16-bit integers or float) to display
//  - channel isolation (R/G/B/A shown as gray), alpha over a checkerboard
//  - pixel grid and per-pixel values drawn from a digit atlas when zoomed in:
//      8-bit           000
//      >8-bit / float  000   (upper digits: value / 100)
//                      .00   (lower two digits)
//      RGB composite   three rows (R, G, B)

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
    uint   gFlags;         // 1 grid, 2 values, 4 smooth, 8 alpha checkerboard
    float4 gGlyphBox;      // glyph box inside an atlas cell: offset.xy, size.zw (normalised to the cell)
    uint   gTextMode;      // 0 int3, 1 split int, 2 split float, 3 rgb8, 4 rgb wide int, 5 rgb float
    float  gTextHeight;    // glyph height (px)
    float  gGlyphAspect;   // glyph width / height
    float  gGlyphLod;      // atlas mip level for gTextHeight
    float  gAlphaMax;      // native value of opaque alpha
    float  gGridMinZoom;   // grid appears from this zoom
    float2 gPad;
};

Texture2D<float4> gTex    : register(t0);
Texture2D<float>  gGlyphs : register(t1);
SamplerState gPoint  : register(s0);
SamplerState gLinear : register(s1);

struct VSOut { float4 pos : SV_Position; };

VSOut VSMain(uint id : SV_VertexID)
{
    float2 corner = float2(id & 1, id >> 1);                    // triangle strip 0..3
    float2 rel = (gTileRect.xy - gAnchorImage) + corner * gTileRect.zw;  // exact integers
    float2 screen = gAnchorScreen + rel * gZoom;
    VSOut o;
    o.pos = float4(screen.x / gViewport.x * 2 - 1, 1 - screen.y / gViewport.y * 2, 0, 1);
    return o;
}

static const uint GLYPH_DOT = 10, GLYPH_MINUS = 11, GLYPH_E = 12, GLYPH_PLUS = 13, GLYPH_SPACE = 14;

float4 Native(float4 t)
{
    float4 v = t * gTexScale;
    if (gChannels == 1) return float4(v.r, v.r, v.r, gAlphaMax);
    if (gChannels == 2) return float4(v.r, v.r, v.r, v.g);
    return v;
}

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

float4 PSMain(VSOut input) : SV_Target
{
    float2 local = (gAnchorImage - gTileRect.xy) + (input.pos.xy - gAnchorScreen) / gZoom;  // tile-local image position
    int2 cell = clamp((int2)floor(local), int2(0, 0), (int2)gTileRect.zw - 1);
    float4 raw = Native(gTex.Load(int3(cell, 0)));
    float4 t = raw;
    if (gFlags & 4) t = Native(gTex.Sample(gLinear, local / gTileRect.zw));

    float4 n = saturate((t - gLo) * gInvRange);
    float3 col;
    float alpha = 1;
    if (gChannelMode == 0) {
        col = n.rgb;
        if (gSrcChannels == 2 || gSrcChannels == 4) alpha = n.a;
    } else {
        uint c = gChannelMode - 1;
        float v = c == 0 ? n.r : c == 1 ? n.g : c == 2 ? n.b : n.a;
        col = float3(v, v, v);
    }
    if ((gFlags & 8) && alpha < 1) {
        uint2 q = (uint2)(input.pos.xy / 8);
        float chk = ((q.x + q.y) & 1) ? 0.24 : 0.17;
        col = lerp(float3(chk, chk, chk), col, alpha);
    }

    float cellPx = gZoom;
    float2 f = frac(local) * cellPx;   // position inside the pixel cell (screen px)

    if ((gFlags & 1) && cellPx >= gGridMinZoom) {
        if (f.x < 1.0 || f.y < 1.0) {
            float lum = dot(col, float3(0.299, 0.587, 0.114));
            col = lerp(col, lum > 0.5 ? float3(0, 0, 0) : float3(1, 1, 1), 0.28);
        }
    }

    if (gFlags & 2) {
        uint rows = gTextMode == 0 ? 1 : gTextMode <= 2 ? 2 : 3;
        uint cols = gTextMode <= 3 ? 3 : 5;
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
                uint glyph = GLYPH_SPACE;
                float dim = 1.0;
                float3 tc = TextColorFor(col);
                if (gTextMode == 0) {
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
                    float v = row == 0 ? raw.r : row == 1 ? raw.g : raw.b;
                    if (gTextMode == 5) FloatGlyph(v, ci, cols, glyph, dim);
                    else IntGlyph((uint)(max(v, 0) + 0.5), ci, cols, glyph, dim);
                    float3 tint = row == 0 ? float3(1, 0.25, 0.25) : row == 1 ? float3(0.25, 1, 0.25) : float3(0.35, 0.55, 1);
                    float lum = dot(col, float3(0.299, 0.587, 0.114));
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
                col = lerp(col, haloColor, saturate(halo * 1.2) * 0.55 * dim);
                col = lerp(col, tc, saturate(a * 1.15) * dim);
            }
        }
    }
    return float4(col, 1);
}
