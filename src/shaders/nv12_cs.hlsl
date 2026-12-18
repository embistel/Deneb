// An AV1 picture the integrated GPU decoded (NV12: 8-bit 4:2:0) made into RGBA as libavif makes it through libyuv
// (I420ToARGBMatrixBilinear: chroma upsampled 2x with libyuv's bilinear rows, then YuvPixel's 6-bit fixed point with the
// matrix's constants), into a raw buffer the CPU reads in place (codec/avifgpu.cpp). The same pixels as libavif's.
//
// A thread one chroma sample: the 2 x 2 pixels it covers. Upsampled chroma of pixel X (and so of row Y): the near
// sample X >> 1 weighs 3, the far one (X odd: the next; X even: the previous) 1, clamped to the plane; across and down
// (9 near-near + 3 + 3 + far-far + 8) >> 4. libyuv's edges come out of the clamp, except the last column of an odd
// width, which libyuv takes from the near column alone.

Texture2DArray<uint> lumaTex : register(t0);     // the picture's slice of the decoder's texture: its Y plane
Texture2DArray<uint2> chromaTex : register(t1);  // and its UV plane

RWByteAddressBuffer dst : register(u0);

cbuffer Nv12CB : register(b0)
{
    uint width, height;  // pixels
    uint cw, ch;         // chroma samples: (width + 1) / 2, (height + 1) / 2
    uint pitch;          // bytes a row of dst
    uint top;            // the band's first row (even; dst starts there)
    uint rows;           // rows of this band
    uint pad0;
    int yg, yb;          // libyuv's YuvConstants: Y scale and bias
    int ub, ug;          // U to B, U to G
    int vg, vr;          // V to G, V to R
    uint pad1, pad2;
};

int2 C(int x, int y) { return int2(chromaTex.Load(int4(x, y, 0, 0))); }

uint Clamp8(int v) { return uint(clamp(v, 0, 255)); }

uint Rgba(uint y, int2 c)
{
    const int y1 = int((y * 257u * uint(yg)) >> 16) + yb;
    const int u = c.x - 128, v = c.y - 128;
    const int b = (y1 + u * ub) >> 6;
    const int g = (y1 - (u * ug + v * vg)) >> 6;
    const int r = (y1 + v * vr) >> 6;
    return Clamp8(r) | (Clamp8(g) << 8) | (Clamp8(b) << 16) | 0xFF000000u;
}

[numthreads(32, 4, 1)]
void CSRgba(uint3 id : SV_DispatchThreadID)
{
    const int cx = int(id.x), cy = int(top / 2 + id.y);
    if (uint(cx) >= cw || id.y * 2 >= rows) return;
    // The 3 x 3 chroma around (cx, cy), clamped to the plane.
    const int xl = max(cx - 1, 0), xr = min(cx + 1, int(cw) - 1);
    const int yu = max(cy - 1, 0), yd = min(cy + 1, int(ch) - 1);
    const int2 c00 = C(xl, yu), c01 = C(cx, yu), c02 = C(xr, yu);
    const int2 c10 = C(xl, cy), c11 = C(cx, cy), c12 = C(xr, cy);
    const int2 c20 = C(xl, yd), c21 = C(cx, yd), c22 = C(xr, yd);
    const int2 rowU0 = 3 * c11 + c01, rowU1 = 3 * c10 + c00, rowU2 = 3 * c12 + c02;  // the upper row: near cy, far cy - 1
    const int2 rowD0 = 3 * c11 + c21, rowD1 = 3 * c10 + c20, rowD2 = 3 * c12 + c22;  // the lower row: near cy, far cy + 1
    // Row 2cy uses far cy - 1 (rowU), row 2cy + 1 uses far cy + 1 (rowD); column 2cx far cx - 1, 2cx + 1 far cx + 1.
    const bool edgeL = 2 * cx == int(width) - 1 && (width & 1);  // pixel 2cx is the last of an odd width: no far column
    const int2 u0 = edgeL ? (4 * rowU0 + 8) >> 4 : (3 * rowU0 + rowU1 + 8) >> 4;
    const int2 u1 = (3 * rowU0 + rowU2 + 8) >> 4;
    const int2 d0 = edgeL ? (4 * rowD0 + 8) >> 4 : (3 * rowD0 + rowD1 + 8) >> 4;
    const int2 d1 = (3 * rowD0 + rowD2 + 8) >> 4;
    const uint x0 = 2 * uint(cx), y0 = 2 * uint(cy);
    const uint o = (y0 - top) * pitch + x0 * 4;
    const bool two = x0 + 1 < width;
    const uint l00 = lumaTex.Load(int4(x0, y0, 0, 0)), l01 = lumaTex.Load(int4(x0 + 1, y0, 0, 0));
    if (two) dst.Store2(o, uint2(Rgba(l00, u0), Rgba(l01, u1)));
    else dst.Store(o, Rgba(l00, u0));
    if (y0 + 1 < height && id.y * 2 + 1 < rows) {
        const uint l10 = lumaTex.Load(int4(x0, y0 + 1, 0, 0)), l11 = lumaTex.Load(int4(x0 + 1, y0 + 1, 0, 0));
        if (two) dst.Store2(o + pitch, uint2(Rgba(l10, d0), Rgba(l11, d1)));
        else dst.Store(o + pitch, Rgba(l10, d0));
    }
}
