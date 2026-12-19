// OpenEXR's half samples to RGBA floats on the integrated GPU (codec/exrgpu.cpp): one stripe of an image's rows as
// tinyexr decoded them. gIn holds each row's channels one after another (R, G, B and A, or a gray image's one
// channel), each channel's halves padded to whole words; gOut is the image's pixels, a pixel an element (one view of
// the whole buffer: a view reaches 2^27 elements, 2 GB of pixels so; a view of a part that ends 256 to 512 MB into a
// larger buffer is refused by Intel's driver).
// A thread turns two pixels into R G B A floats with tinyexr's half_to_float, bit for bit.

ByteAddressBuffer gIn : register(t0);
RWBuffer<uint4> gOut : register(u0);

cbuffer ExrCB : register(b0)
{
    uint gWidth;  // pixels a row
    uint gRows;   // rows in the stripe
    uint gPlane;  // bytes of one channel's halves in a row
    uint gMode;   // 0: gray, its channel in all four (as tinyexr's LoadEXR has it); 1: RGB, alpha 1; 2: RGBA
    uint gFirst;  // the stripe's first pixel in the image
    uint3 gPad;
};

// tinyexr's half_to_float, in integers: the same 32 bits for each of the 65536 halves (infinities and NaNs with their
// payloads, denormals made normal).
uint HalfToFloat(uint h)
{
    const uint s = (h & 0x8000u) << 16;
    const uint e = (h >> 10) & 0x1fu;
    const uint m = h & 0x3ffu;
    if (e == 31u) return s | 0x7f800000u | (m << 13);
    if (e != 0u) return s | ((e + 112u) << 23) | (m << 13);
    if (m == 0u) return s;
    const uint b = firstbithigh(m);  // the value is m * 2^-24: its top bit gives the exponent
    return s | ((b + 103u) << 23) | ((m << (23u - b)) & 0x7fffffu);
}

uint2 Pair(uint at)
{
    const uint w = gIn.Load(at);
    return uint2(HalfToFloat(w & 0xffffu), HalfToFloat(w >> 16));
}

[numthreads(64, 1, 1)]
void CSExrHalf(uint3 id : SV_DispatchThreadID)
{
    const uint pairs = (gWidth + 1u) / 2u;
    if (id.x >= pairs || id.y >= gRows) return;
    const uint channels = gMode == 0u ? 1u : gMode == 1u ? 3u : 4u;
    const uint at = id.y * channels * gPlane + id.x * 4u;
    const uint2 r = Pair(at);
    uint2 g = r, b = r, a = r;
    if (gMode != 0u) {
        g = Pair(at + gPlane);
        b = Pair(at + 2u * gPlane);
        a = gMode == 2u ? Pair(at + 3u * gPlane) : uint2(0x3f800000u, 0x3f800000u);
    }
    const uint o = gFirst + id.y * gWidth + id.x * 2u;
    gOut[o] = uint4(r.x, g.x, b.x, a.x);
    if (id.x * 2u + 1u < gWidth) gOut[o + 1u] = uint4(r.y, g.y, b.y, a.y);
}
