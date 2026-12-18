// HTJ2K's inverse wavelet and colour transform on the integrated GPU (codec/j2kgpu.cpp): a reversible (5/3)
// codestream whose code blocks the CPU decodes, on its threads, into buffers this reads in place.
//
// A thread takes 4 columns of a level and walks down its rows: it synthesizes each band row horizontally as it reads
// it (OpenJPH's order: the rows first, then the columns) and the columns vertically from the rows it holds, so each
// band sample is read about once and each output written once.
//   CSLevel  a level below the last, of one component: into the next level's LL (int32).
//   CSTop    the last level of a tile's components, a stripe of its band rows at a time (the CPU still decodes the
//            stripes below it): into the image, colour transform (RCT), level shift and clamp done, in Deneb's layout
//            (gray, or RGBA with the alpha opaque; 8 or 16 bits a sample).
// Lifting as OpenJPH's generic reversible step, x -= (b + a * (left + right)) >> e, step 0 then step 1, a band's edge
// sample repeated past its edge. Level origins even (each row and column starts with a low sample).
//
// Compiled for NC (1 or 3 components: CSTop), BANDB (bytes a band sample: 2 when the CPU wrote si16, else 4) and LLB
// (bytes an LL source sample: 2 when it is the LL band itself in si16, 4 when a level below made it).

#ifndef NC
#define NC 1
#endif
#ifndef BANDB
#define BANDB 4
#endif
#ifndef LLB
#define LLB 4
#endif

#ifdef J2K_TOP
cbuffer TopCB : register(b0)
{
    uint w, h, lw, lh;          // the level, its low band
    uint rows, R0, R1, P;       // band rows a thread walks (R/2); this stripe's band rows [R0, R1); the stripe above's
    uint outPitch, outBase, colour, maxv;  // image row bytes; byte of the tile's first pixel; RCT; clamp
    uint alpha, bytes, pad0, pad1;         // RGBA's alpha; bytes a sample (1, 2)
    int a0, b0, e0, pad2;
    int a1, b1, e1, pad3;
    uint4 so[3];                // per component: HL, LH, HH (bytes, in a stripe's buffer), LL (bytes, in its source)
    uint4 sp[3];                // their pitches (samples)
    int4 shift;                 // level shift per component
};
#else
cbuffer LevelCB : register(b0)
{
    uint w, h, lw, lh;
    uint rows, dstPitch, pad0, pad1;       // dstPitch: the LL made, in samples (a multiple of 4)
    int a0, b0, e0, pad2;
    int a1, b1, e1, pad3;
    uint4 off;                  // HL, LH, HH (bytes, in the bands' buffer), LL (bytes, in its source)
    uint4 pitch;                // their pitches (samples)
};
#endif

// Sample i of a row at byte base (4-byte aligned) of n bytes a sample.
int Ls(ByteAddressBuffer b, uint base, uint i, uint n)
{
    if (n == 4) return asint(b.Load(base + i * 4));
    const uint v = b.Load(base + ((i * 2) & ~3u));
    return (i & 1) ? (asint(v) >> 16) : (asint(v << 16) >> 16);
}
int F0(int s) { return (b0 + a0 * s) >> e0; }
int F1(int s) { return (b1 + a1 * s) >> e1; }
int4 F0v(int4 s) { return (b0 + a0 * s) >> e0; }
int4 F1v(int4 s) { return (b1 + a1 * s) >> e1; }

// A row synthesized horizontally at columns 4k .. 4k+3: its low samples at byte lb of lo (ln bytes each), its high
// ones at hb of hi.
int4 Row(ByteAddressBuffer lo, uint lb, uint ln, ByteAddressBuffer hi, uint hb, uint k)
{
    const uint hw = w - lw;
    const uint i0 = 2 * k;
    if (hw == 0) return int4(Ls(lo, lb, 0, ln), 0, 0, 0);
    const int L0 = Ls(lo, lb, min(i0, lw - 1), ln);
    const int L1 = Ls(lo, lb, min(i0 + 1, lw - 1), ln);
    const int L2 = Ls(lo, lb, min(i0 + 2, lw - 1), ln);
    const int Hm = Ls(hi, hb, min(i0 > 0 ? i0 - 1 : 0, hw - 1), BANDB);
    const int H0 = Ls(hi, hb, min(i0, hw - 1), BANDB);
    const int H1 = Ls(hi, hb, min(i0 + 1, hw - 1), BANDB);
    const int H2 = Ls(hi, hb, min(i0 + 2, hw - 1), BANDB);
    const int E0 = L0 - F0(Hm + H0);
    const int E1 = L1 - F0(H0 + H1);
    const int E2 = L2 - F0(H1 + H2);
    // even samples past the last low one: the last one again
    const int E1x = i0 + 1 < lw ? E1 : E0;
    const int E2x = i0 + 2 < lw ? E2 : E1x;
    return int4(E0, H0 - F1(E0 + E1x), E1, H1 - F1(E1x + E2x));
}

#ifndef J2K_TOP
// ---------------------------------------------------------------- a level below the last

ByteAddressBuffer bands : register(t0);   // the component's bands below the last level
ByteAddressBuffer llSrc : register(t1);   // this level's LL: the LL band (bands again) or the level below's output
RWByteAddressBuffer dst : register(u0);

int4 Low(uint m, uint k) { return Row(llSrc, off.w + m * pitch.w * LLB, LLB, bands, off.x + m * pitch.x * BANDB, k); }
int4 High(uint m, uint k) { return Row(bands, off.y + m * pitch.y * BANDB, BANDB, bands, off.z + m * pitch.z * BANDB, k); }

void Emit(uint y, int4 v, uint k)
{
    const uint x = 4 * k;
    const uint o = (y * dstPitch + x) * 4;
    if (x + 3 < w) dst.Store4(o, asuint(v));
    else {
        dst.Store(o, asuint(v.x));
        if (x + 1 < w) dst.Store(o + 4, asuint(v.y));
        if (x + 2 < w) dst.Store(o + 8, asuint(v.z));
    }
}

[numthreads(64, 1, 1)]
void CSLevel(uint3 id : SV_DispatchThreadID)
{
    const uint k = id.x;
    if (4 * k >= w) return;
    const uint hh = h - lh;
    const uint m0 = id.y * (rows / 2);
    if (m0 >= lh) return;
    if (hh == 0) {  // one row
        Emit(0, Low(0, k), k);
        return;
    }
    const uint m1 = min(lh, m0 + rows / 2);
    int4 Hc = High(min(m0, hh - 1), k);
    int4 Ec = Low(m0, k) - F0v(High(min(m0 > 0 ? m0 - 1 : 0, hh - 1), k) + Hc);
    for (uint m = m0; m < m1; ++m) {
        Emit(2 * m, Ec, k);
        if (2 * m + 1 < h) {
            const int4 Hn = High(min(m + 1, hh - 1), k);
            const int4 En = m + 1 < lh ? Low(m + 1, k) - F0v(Hc + Hn) : Ec;
            Emit(2 * m + 1, Hc - F1v(Ec + En), k);
            Ec = En;
            Hc = Hn;
        }
    }
}

#else
// ---------------------------------------------------------------- the last level, a stripe at a time

// Per component: the stripe above, this stripe, the stripe below (their HL, LH, HH), the LL source.
ByteAddressBuffer a_p : register(t0);
ByteAddressBuffer a_c : register(t1);
ByteAddressBuffer a_n : register(t2);
ByteAddressBuffer a_l : register(t3);
#if NC == 3
ByteAddressBuffer b_p : register(t4);
ByteAddressBuffer b_c : register(t5);
ByteAddressBuffer b_n : register(t6);
ByteAddressBuffer b_l : register(t7);
ByteAddressBuffer c_p : register(t8);
ByteAddressBuffer c_c : register(t9);
ByteAddressBuffer c_n : register(t10);
ByteAddressBuffer c_l : register(t11);
#endif
RWByteAddressBuffer dst : register(u0);

// Band row m's low (LL with HL) and high (LH with HH) syntheses of component c: in the stripe above (only its last
// row is asked for), this one or the one below (only its first).
#define COMP_ROWS(NAME, c, Pb, Cb, Nb, Lb)                                                                   \
int4 NAME##Low(uint m, uint k)                                                                              \
{                                                                                                           \
    const uint lb = so[c].w + m * sp[c].w * LLB;                                                            \
    int4 v;                                                                                                 \
    if (m < R0) v = Row(Lb, lb, LLB, Pb, so[c].x + (m + P - R0) * sp[c].x * BANDB, k);                      \
    else if (m >= R1) v = Row(Lb, lb, LLB, Nb, so[c].x + (m - R1) * sp[c].x * BANDB, k);                    \
    else v = Row(Lb, lb, LLB, Cb, so[c].x + (m - R0) * sp[c].x * BANDB, k);                                 \
    return v;                                                                                               \
}                                                                                                           \
int4 NAME##High(uint m, uint k)                                                                             \
{                                                                                                           \
    int4 v;                                                                                                 \
    if (m < R0) {                                                                                           \
        const uint r = m + P - R0;                                                                          \
        v = Row(Pb, so[c].y + r * sp[c].y * BANDB, BANDB, Pb, so[c].z + r * sp[c].z * BANDB, k);            \
    } else if (m >= R1) {                                                                                   \
        const uint r = m - R1;                                                                              \
        v = Row(Nb, so[c].y + r * sp[c].y * BANDB, BANDB, Nb, so[c].z + r * sp[c].z * BANDB, k);            \
    } else {                                                                                                \
        const uint r = m - R0;                                                                              \
        v = Row(Cb, so[c].y + r * sp[c].y * BANDB, BANDB, Cb, so[c].z + r * sp[c].z * BANDB, k);            \
    }                                                                                                       \
    return v;                                                                                               \
}

COMP_ROWS(A, 0, a_p, a_c, a_n, a_l)
#if NC == 3
COMP_ROWS(B, 1, b_p, b_c, b_n, b_l)
COMP_ROWS(C, 2, c_p, c_c, c_n, c_l)
#endif

// Image row y, columns 4k .. 4k+3 of the tile (those inside it: w). The host sees that a word written here is the
// tile's alone, or past the image's right edge in a row's padding.
void Pack(uint y, int4 v0, int4 v1, int4 v2, uint k)
{
    const uint x = 4 * k;
    const uint base = outBase + y * outPitch;
#if NC == 1
    const int4 q = clamp(v0 + shift.x, 0, int(maxv));
    if (bytes == 1) dst.Store(base + x, uint(q.x) | (uint(q.y) << 8) | (uint(q.z) << 16) | (uint(q.w) << 24));
    else {
        dst.Store(base + 2 * x, uint(q.x) | (uint(q.y) << 16));
        if (x + 2 < w) dst.Store(base + 2 * x + 4, uint(q.z) | (uint(q.w) << 16));
    }
#else
    if (colour) {  // RCT
        const int4 g = v0 - ((v1 + v2) >> 2);
        const int4 r = v2 + g, b = v1 + g;
        v0 = r;
        v1 = g;
        v2 = b;
    }
    const uint4 r = uint4(clamp(v0 + shift.x, 0, int(maxv)));
    const uint4 g = uint4(clamp(v1 + shift.y, 0, int(maxv)));
    const uint4 b = uint4(clamp(v2 + shift.z, 0, int(maxv)));
    if (bytes == 1) {
        const uint4 px = r | (g << 8) | (b << 16) | (alpha << 24);
        if (x + 3 < w) dst.Store4(base + 4 * x, px);
        else {
            dst.Store(base + 4 * x, px.x);
            if (x + 1 < w) dst.Store(base + 4 * x + 4, px.y);
            if (x + 2 < w) dst.Store(base + 4 * x + 8, px.z);
        }
    } else {
        const uint4 rg = r | (g << 16), ba = b | (alpha << 16);
        const uint o = base + 8 * x;
        if (x + 3 < w) {
            dst.Store4(o, uint4(rg.x, ba.x, rg.y, ba.y));
            dst.Store4(o + 16, uint4(rg.z, ba.z, rg.w, ba.w));
        } else {
            dst.Store2(o, uint2(rg.x, ba.x));
            if (x + 1 < w) dst.Store2(o + 8, uint2(rg.y, ba.y));
            if (x + 2 < w) dst.Store2(o + 16, uint2(rg.z, ba.z));
        }
    }
#endif
}

[numthreads(64, 1, 1)]
void CSTop(uint3 id : SV_DispatchThreadID)
{
    const uint k = id.x;
    if (4 * k >= w) return;
    const uint hh = h - lh;
    const uint m0 = R0 + id.y * (rows / 2);
    if (m0 >= R1) return;
    if (hh == 0) {  // one row
#if NC == 3
        Pack(0, ALow(0, k), BLow(0, k), CLow(0, k), k);
#else
        Pack(0, ALow(0, k), 0, 0, k);
#endif
        return;
    }
    const uint m1 = min(R1, m0 + rows / 2);
    const uint mp = min(m0 > 0 ? m0 - 1 : 0, hh - 1), mc = min(m0, hh - 1);
    int4 HcA = AHigh(mc, k);
    int4 EcA = ALow(m0, k) - F0v(AHigh(mp, k) + HcA);
#if NC == 3
    int4 HcB = BHigh(mc, k), HcC = CHigh(mc, k);
    int4 EcB = BLow(m0, k) - F0v(BHigh(mp, k) + HcB);
    int4 EcC = CLow(m0, k) - F0v(CHigh(mp, k) + HcC);
#else
    const int4 EcB = 0, EcC = 0;
#endif
    for (uint m = m0; m < m1; ++m) {
        Pack(2 * m, EcA, EcB, EcC, k);
        if (2 * m + 1 < h) {
            const uint mn = min(m + 1, hh - 1);
            const bool more = m + 1 < lh;
            const int4 HnA = AHigh(mn, k);
            const int4 EnA = more ? ALow(m + 1, k) - F0v(HcA + HnA) : EcA;
            const int4 oA = HcA - F1v(EcA + EnA);
            EcA = EnA;
            HcA = HnA;
#if NC == 3
            const int4 HnB = BHigh(mn, k), HnC = CHigh(mn, k);
            const int4 EnB = more ? BLow(m + 1, k) - F0v(HcB + HnB) : EcB;
            const int4 EnC = more ? CLow(m + 1, k) - F0v(HcC + HnC) : EcC;
            const int4 oB = HcB - F1v(EcB + EnB), oC = HcC - F1v(EcC + EnC);
            EcB = EnB;
            HcB = HnB;
            EcC = EnC;
            HcC = HnC;
            Pack(2 * m + 1, oA, oB, oC, k);
#else
            Pack(2 * m + 1, oA, 0, 0, k);
#endif
        }
    }
}
#endif
