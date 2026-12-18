// The integrated GPU's JPEG engine output (codec/igpu.cpp) made into Deneb's pixels, as libjpeg-turbo makes them.
//
// The engine (the MJPEG decoder of the GPU's video block, through Media Foundation) gives YUY2: one texel, read as
// R8G8B8A8_UINT, is two pixels, Y0 Cb Y1 Cr. 4:2:2 chroma is as coded; of 4:2:0 chroma each row comes twice (rows
// 2k and 2k + 1 both hold the coded row k). From that, as libjpeg-turbo's decoder does it: the chroma upsampled with
// its "fancy" triangle filters (jdsample.c: h2v1 for 4:2:2; h2v2 for 4:2:0, from the coded rows), and YCbCr to RGB
// in jdcolor.c's fixed point. The pixels go into a raw buffer the CPU reads in place (unified memory: no copy).
//
// CSRgba: RGBA (alpha 255), width x 4 bytes a row, a thread a pair of pixels. CSGray: Y only, width bytes a row,
// a thread four bytes of the buffer (rows are not 4-byte aligned).

Texture2D<uint4> src : register(t0);
RWByteAddressBuffer dst : register(u0);

cbuffer Yuy2CB : register(b0)
{
    uint width;   // pixels a row
    uint rows;    // rows of this band
    uint pairs;   // texels a row: (width + 1) / 2, the chroma columns
    uint pitch;   // bytes a row of dst
    uint v2;      // 4:2:0: each chroma row twice
    uint crows;   // 4:2:0: coded chroma rows, (height + 1) / 2
    uint top;     // the band's first row (dst starts there)
    uint stride;  // CSGray: threads a row of thread groups (64 x the groups across)
    uint bytes;   // CSGray: bytes of this band
    uint pad0, pad1, pad2;
};

uint Clamp8(int v) { return uint(clamp(v, 0, 255)); }

// jdcolor.c's ycc_rgb_convert: R = Y + 1.40200 Cr, G = Y - 0.34414 Cb - 0.71414 Cr, B = Y + 1.77200 Cb in 16-bit
// fixed point, rounded (G's two terms summed before the shift, as its table does).
uint Rgba(int y, int cb, int cr)
{
    cb -= 128;
    cr -= 128;
    const int r = y + ((91881 * cr + 32768) >> 16);
    const int g = y + ((-22554 * cb - 46802 * cr + 32768) >> 16);
    const int b = y + ((116130 * cb + 32768) >> 16);
    return Clamp8(r) | (Clamp8(g) << 8) | (Clamp8(b) << 16) | 0xFF000000u;
}

// Cb, Cr of the coded chroma row r (4:2:0) at column c, both clamped to the image.
int2 Chroma420(uint c, uint r)
{
    const uint4 t = src.Load(int3(min(c, pairs - 1), 2 * min(r, crows - 1), 0));
    return int2(t.y, t.w);
}

[numthreads(64, 4, 1)]
void CSRgba(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x, y = top + id.y;  // the pair of pixels 2i, 2i + 1 of row y: chroma column i
    if (i >= pairs || id.y >= rows) return;
    const uint4 c = src.Load(int3(i, y, 0));
    int2 o0, o1;
    if (v2) {
        // h2v2: a column sum of 3 x the nearer coded row + the further one, then across: (3 x this column + the
        // neighbour's + 8 or 7) >> 4; at the row's ends 4 x this column. Rows past the image repeat the edge.
        const uint r = y >> 1;
        const uint far = (y & 1) ? min(r + 1, crows - 1) : (r > 0 ? r - 1 : 0);
        const int2 s = 3 * Chroma420(i, r) + Chroma420(i, far);
        const int2 sl = i > 0 ? 3 * Chroma420(i - 1, r) + Chroma420(i - 1, far) : s;
        const int2 sr = i + 1 < pairs ? 3 * Chroma420(i + 1, r) + Chroma420(i + 1, far) : s;
        o0 = i > 0 ? (3 * s + sl + 8) >> 4 : (4 * s + 8) >> 4;
        o1 = i + 1 < pairs ? (3 * s + sr + 7) >> 4 : (4 * s + 7) >> 4;
    } else {
        // h2v1: (3 x this column + the neighbour + 1 or 2) >> 2; at the row's ends this column.
        const int2 s = int2(c.y, c.w);
        const int2 sl = i > 0 ? int2(src.Load(int3(i - 1, y, 0)).yw) : s;
        const int2 sr = i + 1 < pairs ? int2(src.Load(int3(i + 1, y, 0)).yw) : s;
        o0 = i > 0 ? (3 * s + sl + 1) >> 2 : s;
        o1 = i + 1 < pairs ? (3 * s + sr + 2) >> 2 : s;
    }
    const uint o = id.y * pitch + i * 8;
    if (2 * i + 1 < width) dst.Store2(o, uint2(Rgba(int(c.x), o0.x, o0.y), Rgba(int(c.z), o1.x, o1.y)));
    else dst.Store(o, Rgba(int(c.x), o0.x, o0.y));
}

[numthreads(64, 1, 1)]
void CSGray(uint3 id : SV_DispatchThreadID)
{
    const uint k = id.y * stride + id.x;  // bytes 4k .. 4k + 3 of the band
    if (4 * k >= bytes) return;
    uint word = 0;
    [unroll] for (uint b = 0; b < 4; ++b) {
        const uint p = 4 * k + b;
        if (p < bytes) {  // (past it: the buffer's padding to a whole word)
            const uint y = p / width, x = p - y * width;
            const uint4 t = src.Load(int3(x >> 1, top + y, 0));
            word |= ((x & 1) ? t.z : t.x) << (8 * b);
        }
    }
    dst.Store(4 * k, word);
}
