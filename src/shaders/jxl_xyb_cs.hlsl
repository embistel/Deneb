// JPEG XL's lossy (VarDCT, XYB) images made into 8-bit sRGB on the integrated GPU (codec/jxlgpu.cpp), band by band:
// XYB -> linear sRGB (dec_xyb-inl.h XybToRgb with the image's opsin parameters), the sRGB transfer function
// (stage_from_linear) and 8-bit output with libjxl's ordered dither (stage_write.cc) into RGBA. The X, Y, B planes come
// from libjxl's DenebXybStage (Deneb's libjxl: ports/libjxl), a band's rows in its own buffers.

ByteAddressBuffer pX : register(t0);
ByteAddressBuffer pY : register(t1);
ByteAddressBuffer pB : register(t2);
RWByteAddressBuffer rgba : register(u0);  // from row rowStart

cbuffer XybCB : register(b0)
{
    uint width, height, stride, rowStart;  // stride: samples a plane row, a multiple of 8
    uint rows, bytes, ditherMask, planeRow0; // bytes: 2 (float16 planes) or 4 (float32); ditherMask: 3 like AVX2, 7 the
                                           // table; planeRow0: the image row the planes' first row is (bands: their top)
    float4 cbrtBias;                       // opsin_biases_cbrt
    float4 bias;                           // opsin_biases
    float4 m0, m1, m2;                     // inverse opsin matrix rows
    float4 dither[32];                     // kDither: 8 rows of 16
};

float SrgbEncode(float v)
{
    const float a = abs(v);
#ifdef SRGB_POW
    const float e = a <= 0.0031308f ? a * 12.92f : 1.055f * pow(a, 1.0f / 2.4f) - 0.055f;
#else
    // libjxl's TF_SRGB::EncodedFromDisplay: a rational polynomial of sqrt (error about 5e-7).
    const float s = sqrt(a);
    float yp = 7.352629620e-01f, yq = 2.424867759e-02f;
    yp = mad(yp, s, 1.474205315e+00f);  yq = mad(yq, s, 9.258482155e-01f);
    yp = mad(yp, s, 3.903842876e-01f);  yq = mad(yq, s, 1.340816930e+00f);
    yp = mad(yp, s, 5.287254571e-03f);  yq = mad(yq, s, 3.036675394e-01f);
    yp = mad(yp, s, -5.135152395e-04f); yq = mad(yq, s, 1.004519624e-02f);
    const float e = a <= 0.0031308f ? a * 12.92f : yp / yq;
#endif
    return v < 0 ? -e : e;
}

uint To8(float v, uint x, uint y)
{
    const uint i = (y & 7) * 16 + (x & ditherMask);
    float s = v * 255.0f + dither[i >> 2][i & 3];
    s = clamp(s, 0.0f, 255.0f);
    return uint(round(s));  // round_ne, as NearestInt
}

void Samples8(ByteAddressBuffer p, uint at, out float s[8])
{
    if (bytes == 2) {
        const uint4 w = p.Load4(at * 2);
        s[0] = f16tof32(w.x); s[1] = f16tof32(w.x >> 16);
        s[2] = f16tof32(w.y); s[3] = f16tof32(w.y >> 16);
        s[4] = f16tof32(w.z); s[5] = f16tof32(w.z >> 16);
        s[6] = f16tof32(w.w); s[7] = f16tof32(w.w >> 16);
    } else {
        const uint4 a = p.Load4(at * 4), b = p.Load4(at * 4 + 16);
        s[0] = asfloat(a.x); s[1] = asfloat(a.y); s[2] = asfloat(a.z); s[3] = asfloat(a.w);
        s[4] = asfloat(b.x); s[5] = asfloat(b.y); s[6] = asfloat(b.z); s[7] = asfloat(b.w);
    }
}

// A thread 8 pixels of a row.
[numthreads(64, 1, 1)]
void CSXyb(uint3 id : SV_DispatchThreadID)
{
    const uint x0 = id.x * 8, yb = id.y, y = rowStart + yb;
    if (x0 >= width || yb >= rows) return;
    const uint at = (y - planeRow0) * stride + x0;
    float sx[8], sy[8], sb[8];
    Samples8(pX, at, sx);
    Samples8(pY, at, sy);
    Samples8(pB, at, sb);
    const uint n = min(8u, width - x0), o = (yb * width + x0) * 4;
    [unroll] for (uint i = 0; i < 8; ++i) {
        if (i < n) {
            const float gr = (sy[i] + sx[i]) - cbrtBias.x, gg = (sy[i] - sx[i]) - cbrtBias.y, gb = sb[i] - cbrtBias.z;
            const float3 mixed = float3(gr * gr * gr + bias.x, gg * gg * gg + bias.y, gb * gb * gb + bias.z);
            const float r = dot(m0.xyz, mixed), g = dot(m1.xyz, mixed), b = dot(m2.xyz, mixed);
            const uint x = x0 + i;
            rgba.Store(o + i * 4, To8(SrgbEncode(r), x, y) | (To8(SrgbEncode(g), x, y) << 8) | (To8(SrgbEncode(b), x, y) << 16) | 0xFF000000u);
        }
    }
}
