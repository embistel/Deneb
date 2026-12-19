// HEIC on the integrated GPU (codec/heifgpu.cpp), two passes.
//
// CSPaste (HEIC_PASTE): a picture the GPU's HEVC decoder made (NV12: 8-bit 4:2:0; a grid's tile, or the one picture)
// put into the image's planes at its place, as libheif puts a grid together: a thread one chroma sample and the 2 x 2
// luma samples it covers, those inside the image.
//
// CSRgba: the image's planes made into RGBA as codec/yuv420.h makes them on the CPU (libyuv's
// I420ToARGBMatrixFilter: chroma upsampled 2x with libyuv's bilinear rows, then YuvPixel's 6-bit fixed point with the
// matrix's constants; the same arithmetic as nv12_cs.hlsl), each pixel written where the image's orientation (EXIF,
// irot and imir) puts it. A thread one chroma sample: the 2 x 2 pixels it covers. Upsampled chroma of pixel X (and so
// of row Y): the near sample X >> 1 weighs 3, the far one (X odd: the next; X even: the previous) 1, clamped to the
// plane; across and down (9 near-near + 3 + 3 + far-far + 8) >> 4. libyuv's edges come out of the clamp, except the
// last column of an odd width, which libyuv takes from the near column alone.

#ifdef HEIC_PASTE

Texture2DArray<uint> tileY : register(t0);    // the picture's slice of the decoder's texture: its Y plane
Texture2DArray<uint2> tileUV : register(t1);  // and its UV plane
RWTexture2D<uint> planeY : register(u0);      // the image's planes
RWTexture2D<uint2> planeUV : register(u1);

cbuffer PasteCB : register(b0)
{
    uint x0, y0;  // the picture's place in the image (even)
    uint w, h;    // its pixels inside the image
    uint pad0, pad1, pad2, pad3;
};

[numthreads(16, 8, 1)]
void CSPaste(uint3 id : SV_DispatchThreadID)
{
    const uint cx = id.x, cy = id.y;
    if (2 * cx >= w || 2 * cy >= h) return;
    planeUV[uint2(x0 / 2 + cx, y0 / 2 + cy)] = tileUV.Load(int4(cx, cy, 0, 0));
    [unroll] for (uint j = 0; j < 2; ++j) {
        [unroll] for (uint i = 0; i < 2; ++i) {
            const uint x = 2 * cx + i, y = 2 * cy + j;
            if (x < w && y < h) planeY[uint2(x0 + x, y0 + y)] = tileY.Load(int4(x, y, 0, 0));
        }
    }
}

#else

Texture2D<uint> lumaTex : register(t0);     // the image's Y plane
Texture2D<uint2> chromaTex : register(t1);  // and its UV plane

RWByteAddressBuffer dst : register(u0);

cbuffer RgbaCB : register(b0)
{
    uint width, height;  // the image's pixels, before it is turned
    uint cw, ch;         // chroma samples: (width + 1) / 2, (height + 1) / 2
    uint pitch;          // bytes a row of dst (of the turned image)
    uint top;            // the band's first row of the turned image (dst starts there)
    uint rows;           // rows of this band
    uint orient;         // EXIF orientation 1..8
    int yg, yb;          // libyuv's YuvConstants: Y scale and bias
    int ub, ug;          // U to B, U to G
    int vg, vr;          // V to G, V to R
    uint pad0, pad1;
};

int2 C(int x, int y) { return int2(chromaTex.Load(int3(x, y, 0))); }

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

// Pixel (x, y) of the image written where orient puts it (image.cpp's OrientPixels, the other way round), when that
// row is in the band.
void Put(uint x, uint y, uint v)
{
    uint dx = x, dy = y;
    switch (orient) {
    case 2: dx = width - 1 - x; break;
    case 3: dx = width - 1 - x; dy = height - 1 - y; break;
    case 4: dy = height - 1 - y; break;
    case 5: dx = y; dy = x; break;
    case 6: dx = height - 1 - y; dy = x; break;
    case 7: dx = height - 1 - y; dy = width - 1 - x; break;
    case 8: dx = y; dy = width - 1 - x; break;
    default: break;
    }
    if (dy < top || dy - top >= rows) return;
    dst.Store((dy - top) * pitch + dx * 4, v);
}

[numthreads(32, 4, 1)]
void CSRgba(uint3 id : SV_DispatchThreadID)
{
    const int cx = int(id.x), cy = int(id.y);
    if (uint(cx) >= cw || uint(cy) >= ch) return;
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
    const bool two = x0 + 1 < width;
    Put(x0, y0, Rgba(lumaTex.Load(int3(x0, y0, 0)), u0));
    if (two) Put(x0 + 1, y0, Rgba(lumaTex.Load(int3(x0 + 1, y0, 0)), u1));
    if (y0 + 1 < height) {
        Put(x0, y0 + 1, Rgba(lumaTex.Load(int3(x0, y0 + 1, 0)), d0));
        if (two) Put(x0 + 1, y0 + 1, Rgba(lumaTex.Load(int3(x0 + 1, y0 + 1, 0)), d1));
    }
}

#endif
