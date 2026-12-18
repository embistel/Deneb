// JPEG XL's recompressed JPEGs made into pixels on the integrated GPU (codec/jxlgpu.cpp), band by band: libjxl
// decodes the JPEG's coefficients into a band's buffer (coef: its rows of Y, Cb and Cr; CSIdct: blockRow0, CSFused:
// coefRow0, the component block row of the buffer's first row), the chroma planes and the pixels are as large as the
// image. The same bytes as libjpeg-turbo 3.x's decode of the original JPEG: the ISLOW IDCT (jidctint.c, with its range
// limit), the fancy upsampling (jdsample.c, h2v1 / h2v2) and YCbCr -> RGB (jdcolor.c).

// ---- CSIdct: one component's blocks (64 int16 each, natural order, as libjpeg keeps them) to its sample plane.

ByteAddressBuffer coef : register(t0);
RWByteAddressBuffer plane : register(u0);

cbuffer IdctCB : register(b0)
{
    uint blocksW;  // blocks a row
    uint nBlocks;  // blocks of the component
    uint pitch;    // plane bytes a row (blocksW x 8)
    uint groupsX;  // thread groups across the dispatch
    uint blockRow0;  // the plane block row of the buffer's first block
    uint ipad0, ipad1, ipad2;
    uint4 quant[16];  // the quantization table, natural order, 4 entries each
};

#define CONST_BITS 13
#define PASS1_BITS 2
static const int FIX_0_298631336 = 2446;
static const int FIX_0_390180644 = 3196;
static const int FIX_0_541196100 = 4433;
static const int FIX_0_765366865 = 6270;
static const int FIX_0_899976223 = 7373;
static const int FIX_1_175875602 = 9633;
static const int FIX_1_501321110 = 12299;
static const int FIX_1_847759065 = 15137;
static const int FIX_1_961570560 = 16069;
static const int FIX_2_053119869 = 16819;
static const int FIX_2_562915447 = 20995;
static const int FIX_3_072711026 = 25172;

groupshared int gsIn[8 * 64];  // dequantized coefficients of the group's 8 blocks
groupshared int gsWs[8 * 64];  // after the first pass (jidctint.c's workspace)

// One 8-point pass of jpeg_idct_islow, DESCALE by n at the end.
void Idct8(int i0, int i1, int i2, int i3, int i4, int i5, int i6, int i7, int n, out int o[8])
{
    int z2 = i2, z3 = i6;
    int z1 = (z2 + z3) * FIX_0_541196100;
    int tmp2 = z1 + z3 * -FIX_1_847759065;
    int tmp3 = z1 + z2 * FIX_0_765366865;
    int tmp0 = (i0 + i4) << CONST_BITS;
    int tmp1 = (i0 - i4) << CONST_BITS;
    const int tmp10 = tmp0 + tmp3, tmp13 = tmp0 - tmp3, tmp11 = tmp1 + tmp2, tmp12 = tmp1 - tmp2;
    tmp0 = i7; tmp1 = i5; tmp2 = i3; tmp3 = i1;
    z1 = tmp0 + tmp3;
    z2 = tmp1 + tmp2;
    z3 = tmp0 + tmp2;
    int z4 = tmp1 + tmp3;
    const int z5 = (z3 + z4) * FIX_1_175875602;
    tmp0 *= FIX_0_298631336;
    tmp1 *= FIX_2_053119869;
    tmp2 *= FIX_3_072711026;
    tmp3 *= FIX_1_501321110;
    z1 *= -FIX_0_899976223;
    z2 *= -FIX_2_562915447;
    z3 *= -FIX_1_961570560;
    z4 *= -FIX_0_390180644;
    z3 += z5;
    z4 += z5;
    tmp0 += z1 + z3;
    tmp1 += z2 + z4;
    tmp2 += z2 + z3;
    tmp3 += z1 + z4;
    const int r = 1 << (n - 1);
    o[0] = (tmp10 + tmp3 + r) >> n;
    o[7] = (tmp10 - tmp3 + r) >> n;
    o[1] = (tmp11 + tmp2 + r) >> n;
    o[6] = (tmp11 - tmp2 + r) >> n;
    o[2] = (tmp12 + tmp1 + r) >> n;
    o[5] = (tmp12 - tmp1 + r) >> n;
    o[3] = (tmp13 + tmp0 + r) >> n;
    o[4] = (tmp13 - tmp0 + r) >> n;
}

// jdmaster.c's post-IDCT range limit: the low 10 bits, read as signed, plus 128, clamped.
uint RangeLimit(int x)
{
    const int s = ((x & 1023) ^ 512) - 512;
    return uint(clamp(s + 128, 0, 255));
}

[numthreads(64, 1, 1)]
void CSIdct(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    const uint b = gi >> 3, lane = gi & 7, base = b * 64;
    const uint block = (gid.y * groupsX + gid.x) * 8 + b;
    const bool valid = block < nBlocks;
    // Row `lane` of the block, dequantized.
    if (valid) {
        const uint4 w = coef.Load4(block * 128 + lane * 16);
        const uint4 q0 = quant[lane * 2], q1 = quant[lane * 2 + 1];
        const uint o = base + lane * 8;
        gsIn[o + 0] = (int(w.x << 16) >> 16) * int(q0.x);
        gsIn[o + 1] = (int(w.x) >> 16) * int(q0.y);
        gsIn[o + 2] = (int(w.y << 16) >> 16) * int(q0.z);
        gsIn[o + 3] = (int(w.y) >> 16) * int(q0.w);
        gsIn[o + 4] = (int(w.z << 16) >> 16) * int(q1.x);
        gsIn[o + 5] = (int(w.z) >> 16) * int(q1.y);
        gsIn[o + 6] = (int(w.w << 16) >> 16) * int(q1.z);
        gsIn[o + 7] = (int(w.w) >> 16) * int(q1.w);
    }
    GroupMemoryBarrierWithGroupSync();
    // Pass 1: column `lane`.
    if (valid) {
        int c[8], o[8];
        [unroll] for (uint k = 0; k < 8; ++k) c[k] = gsIn[base + k * 8 + lane];
        if ((c[1] | c[2] | c[3] | c[4] | c[5] | c[6] | c[7]) == 0) {
            [unroll] for (uint k2 = 0; k2 < 8; ++k2) o[k2] = c[0] << PASS1_BITS;
        } else {
            Idct8(c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], CONST_BITS - PASS1_BITS, o);
        }
        [unroll] for (uint k3 = 0; k3 < 8; ++k3) gsWs[base + k3 * 8 + lane] = o[k3];
    }
    GroupMemoryBarrierWithGroupSync();
    // Pass 2: row `lane`, to 8 samples.
    if (valid) {
        int w[8];
        uint px[8];
        [unroll] for (uint k = 0; k < 8; ++k) w[k] = gsWs[base + lane * 8 + k];
        if ((w[1] | w[2] | w[3] | w[4] | w[5] | w[6] | w[7]) == 0) {
            const uint v = RangeLimit((w[0] + 16) >> 5);
            [unroll] for (uint k2 = 0; k2 < 8; ++k2) px[k2] = v;
        } else {
            int o[8];
            Idct8(w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], CONST_BITS + PASS1_BITS + 3, o);
            [unroll] for (uint k2 = 0; k2 < 8; ++k2) px[k2] = RangeLimit(o[k2]);
        }
        const uint bx = block % blocksW, by = block / blocksW;
        plane.Store2(((blockRow0 + by) * 8 + lane) * pitch + bx * 8,
                     uint2(px[0] | (px[1] << 8) | (px[2] << 16) | (px[3] << 24), px[4] | (px[5] << 8) | (px[6] << 16) | (px[7] << 24)));
    }
}

// ---- the chroma planes and the luma to RGBA (CSFused).

ByteAddressBuffer pCb : register(t1);
ByteAddressBuffer pCr : register(t2);
RWByteAddressBuffer rgba : register(u0);  // from row rowStart

cbuffer ColorCB : register(b0)
{
    uint width, height, ncomp, hs;
    uint vs, pitchY, pitchC, cw;  // cw, ch: the chroma's downsampled size (jdinput.c)
    uint ch, rowStart, rows, yBlocksW;  // rowStart: a multiple of 8 for CSFused
    uint coefRow0, cpad0, cpad1, cpad2;  // CSFused: the luma block row of the coefficient buffer's first block
    uint4 yQuant[16];  // CSFused: the luma's quantization table, natural order
};

uint ByteAt(ByteAddressBuffer b, uint a) { return (b.Load(a & ~3u) >> ((a & 3u) << 3)) & 255u; }

uint Clamp8(int v) { return uint(clamp(v, 0, 255)); }

#ifndef FLOAT_COLOUR
uint Rgba(int y, int cb, int cr)
{
    cb -= 128;
    cr -= 128;
    const int r = y + ((91881 * cr + 32768) >> 16);
    const int g = y + ((-22554 * cb - 46802 * cr + 32768) >> 16);
    const int b = y + ((116130 * cb + 32768) >> 16);
    return Clamp8(r) | (Clamp8(g) << 8) | (Clamp8(b) << 16) | 0xFF000000u;
}
#else
// The same in float: every product and sum an integer under 2^24, so exact; x 2^-16 then floor is the >> 16.
uint Rgba(int y, int cb, int cr)
{
    const float fb = float(cb - 128), fr = float(cr - 128), fy = float(y);
    const float r = fy + floor(mad(fr, 91881.0, 32768.0) * (1.0 / 65536.0));
    const float g = fy + floor(mad(fb, -22554.0, mad(fr, -46802.0, 32768.0)) * (1.0 / 65536.0));
    const float b = fy + floor(mad(fb, 116130.0, 32768.0) * (1.0 / 65536.0));
    const uint3 c = uint3(clamp(float3(r, g, b), 0.0, 255.0));
    return c.x | (c.y << 8) | (c.z << 16) | 0xFF000000u;
}
#endif

// The chroma of output pixel (x, y), any column (edges clamped as libjpeg's first and last column cases do).
int ChromaAt(ByteAddressBuffer p, uint x, uint y)
{
    if (hs == 1) return int(ByteAt(p, y * pitchC + x));
    const uint c = x >> 1, nb = (x & 1) ? min(c + 1, cw - 1) : (c > 0 ? c - 1 : 0);
    if (vs == 1) {
        const uint row = y * pitchC;
        const int t = int(ByteAt(p, row + c)), u = int(ByteAt(p, row + nb));
        return (x & 1) ? (3 * t + u + 2) >> 2 : (3 * t + u + 1) >> 2;
    }
    const uint r = y >> 1, far = (y & 1) ? min(r + 1, ch - 1) : (r > 0 ? r - 1 : 0);
    const uint a = r * pitchC, f = far * pitchC;
    const int t = 3 * int(ByteAt(p, a + c)) + int(ByteAt(p, f + c));
    const int u = 3 * int(ByteAt(p, a + nb)) + int(ByteAt(p, f + nb));
    return (x & 1) ? (3 * t + u + 7) >> 4 : (3 * t + u + 8) >> 4;
}

// Chroma columns c0 - 1 .. c0 + 4 of a coded row (c0 a multiple of 4, c0 + 4 < cw), column -1 as column 0.
void Six(ByteAddressBuffer p, uint row, uint c0, out int s[6])
{
    const uint w = p.Load(row + c0);
    s[1] = int(w & 255);
    s[2] = int((w >> 8) & 255);
    s[3] = int((w >> 16) & 255);
    s[4] = int(w >> 24);
    const uint left = p.Load(row + max(c0, 4u) - 4);  // (an address in the buffer: the left column of column 0 is itself)
    s[0] = c0 > 0 ? int(left >> 24) : s[1];
    s[5] = int(p.Load(row + c0 + 4) & 255);
}

// 8 chroma values of the pixels 2 c0 .. 2 c0 + 7 of row y (2:1 across).
void Chroma8(ByteAddressBuffer p, uint c0, uint y, out int v[8])
{
    int t[6];
    if (vs == 1) {
        Six(p, y * pitchC, c0, t);
        [unroll] for (uint j = 0; j < 4; ++j) {
            v[2 * j] = (3 * t[j + 1] + t[j] + 1) >> 2;
            v[2 * j + 1] = (3 * t[j + 1] + t[j + 2] + 2) >> 2;
        }
    } else {
        const uint r = y >> 1, far = (y & 1) ? min(r + 1, ch - 1) : (r > 0 ? r - 1 : 0);
        int n[6], f[6];
        Six(p, r * pitchC, c0, n);
        Six(p, far * pitchC, c0, f);
        [unroll] for (uint k = 0; k < 6; ++k) t[k] = 3 * n[k] + f[k];
        [unroll] for (uint j = 0; j < 4; ++j) {
            v[2 * j] = (3 * t[j + 1] + t[j] + 8) >> 4;
            v[2 * j + 1] = (3 * t[j + 1] + t[j + 2] + 7) >> 4;
        }
    }
}

// The pixels x0 .. x0 + n - 1 of row y, their luma yv, to RGBA at o (bytes into rgba).
void Convert8(uint yv[8], uint x0, uint y, uint n, uint o)
{
    uint px[8];
    if (ncomp == 1) {
        [unroll] for (uint i = 0; i < 8; ++i) px[i] = yv[i] * 0x010101u | 0xFF000000u;
    } else if (hs == 2 && (x0 >> 1) + 4 < cw) {
        int cb[8], cr[8];
        Chroma8(pCb, x0 >> 1, y, cb);
        Chroma8(pCr, x0 >> 1, y, cr);
        [unroll] for (uint i = 0; i < 8; ++i) px[i] = Rgba(int(yv[i]), cb[i], cr[i]);
    } else if (hs == 1) {
        const uint2 bw = pCb.Load2(y * pitchC + x0), rw = pCr.Load2(y * pitchC + x0);
        [unroll] for (uint i = 0; i < 8; ++i) {
            const uint sh = (i & 3) * 8;
            px[i] = Rgba(int(yv[i]), int(((i < 4 ? bw.x : bw.y) >> sh) & 255u), int(((i < 4 ? rw.x : rw.y) >> sh) & 255u));
        }
    } else {
        [unroll] for (uint i = 0; i < 8; ++i) {
            const uint x = x0 + min(i, n - 1);
            px[i] = Rgba(int(yv[i]), ChromaAt(pCb, x, y), ChromaAt(pCr, x, y));
        }
    }
    if (n == 8) {
        rgba.Store4(o, uint4(px[0], px[1], px[2], px[3]));
        rgba.Store4(o + 16, uint4(px[4], px[5], px[6], px[7]));
    } else {
        for (uint i = 0; i < n; ++i) rgba.Store(o + 4 * i, px[i]);
    }
}

// ---- CSFused: a group 8 luma blocks side by side: their IDCT into groupshared memory, then each thread a row of a
// block to RGBA, with the chroma from its planes (CSIdct). No luma plane written or read.
// t0 the luma's coefficients (coef), t1 / t2 the chroma planes, u0 rgba from row rowStart.

[numthreads(64, 1, 1)]
void CSFused(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    const uint b = gi >> 3, lane = gi & 7, base = b * 64;
    const uint bx = gid.x * 8 + b, by = rowStart / 8 + gid.y;
    const bool valid = bx < yBlocksW;
    const uint block = (by - coefRow0) * yBlocksW + bx;
    if (valid) {
        const uint4 w = coef.Load4(block * 128 + lane * 16);
        const uint4 q0 = yQuant[lane * 2], q1 = yQuant[lane * 2 + 1];
        const uint o = base + lane * 8;
        gsIn[o + 0] = (int(w.x << 16) >> 16) * int(q0.x);
        gsIn[o + 1] = (int(w.x) >> 16) * int(q0.y);
        gsIn[o + 2] = (int(w.y << 16) >> 16) * int(q0.z);
        gsIn[o + 3] = (int(w.y) >> 16) * int(q0.w);
        gsIn[o + 4] = (int(w.z << 16) >> 16) * int(q1.x);
        gsIn[o + 5] = (int(w.z) >> 16) * int(q1.y);
        gsIn[o + 6] = (int(w.w << 16) >> 16) * int(q1.z);
        gsIn[o + 7] = (int(w.w) >> 16) * int(q1.w);
    }
    GroupMemoryBarrierWithGroupSync();
    if (valid) {
        int c[8], o[8];
        [unroll] for (uint k = 0; k < 8; ++k) c[k] = gsIn[base + k * 8 + lane];
        if ((c[1] | c[2] | c[3] | c[4] | c[5] | c[6] | c[7]) == 0) {
            [unroll] for (uint k2 = 0; k2 < 8; ++k2) o[k2] = c[0] << PASS1_BITS;
        } else {
            Idct8(c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], CONST_BITS - PASS1_BITS, o);
        }
        [unroll] for (uint k3 = 0; k3 < 8; ++k3) gsWs[base + k3 * 8 + lane] = o[k3];
    }
    GroupMemoryBarrierWithGroupSync();
    if (valid) {  // the samples back into gsIn: block b, row lane
        int w[8];
        [unroll] for (uint k = 0; k < 8; ++k) w[k] = gsWs[base + lane * 8 + k];
        if ((w[1] | w[2] | w[3] | w[4] | w[5] | w[6] | w[7]) == 0) {
            const int v = int(RangeLimit((w[0] + 16) >> 5));
            [unroll] for (uint k2 = 0; k2 < 8; ++k2) gsIn[base + lane * 8 + k2] = v;
        } else {
            int o[8];
            Idct8(w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], CONST_BITS + PASS1_BITS + 3, o);
            [unroll] for (uint k2 = 0; k2 < 8; ++k2) gsIn[base + lane * 8 + k2] = int(RangeLimit(o[k2]));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    // Thread gi: row r of block seg.
    const uint r = gi >> 3, seg = gi & 7;
    const uint x0 = (gid.x * 8 + seg) * 8, y = by * 8 + r;
    if (x0 >= width || y >= height || y - rowStart >= rows) return;
    uint yv[8];
    [unroll] for (uint i = 0; i < 8; ++i) yv[i] = uint(gsIn[seg * 64 + r * 8 + i]);
    Convert8(yv, x0, y, min(8u, width - x0), ((y - rowStart) * width + x0) * 4);
}
