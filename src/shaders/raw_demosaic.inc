// The demosaic of a camera RAW's Bayer mosaic, written once and compiled twice: into image.hlsl (raw.hlsl,
// DENEB_IMAGE_RAW) for the screen and into codec/raw.cpp for Image::Sample and DevelopRawImage (lens_cs.hlsl takes
// RAW_SITE and RawMedian9 to do the same for a group of sites at once, without RAW_NAME). A pixel must be
// the same in both (the status bar shows the pixel the GPU drew; a saved file has it), so this is float arithmetic
// in one fixed order with no library calls: the HLSL side is `precise` where it is used.
//
// The site being demosaiced is at (0, 0). TAP(dx, dy) is the white-balanced linear value (0..65535, an integer) of
// the sensor site (dx, dy) away, dx and dy in -3..3 (beyond the image's edge, the image mirrored about it); it
// reads it from taps, the function's first parameter. The includer defines, before this file: TAP, RAW_TAPS (the
// type and name of taps), RAW_OUT (how the demosaic writes the colour: r, g, b), RAW_REF(name) (a float parameter
// a function changes in place), RAW_NAME (the demosaic's name), RAW_FUNC (storage class), RAW_FOR (loops over
// fixed counts: unrolled in a shader) and RawAbs (the absolute value of a float). centerColor is the colour of
// the site (0 R, 1 G, 2 B); for a green site colorX is the colour of its neighbours along x (0 or 2).
//
// Quality first, as LibRaw's own AHD does it (a 7x7 window per pixel):
//  - the site itself: red and blue sites take green from Hamilton - Adams along both axes (the mean of the two
//    greens beside the site, with half the second difference of its own colour between them), blended by the
//    squared gradients so that at an edge the estimate along it wins; green sites keep their sample
//  - red and blue relative to that green: the median, over the site and its eight neighbours, of what each of
//    the nine estimates for its own colour minus its green. Each of them is developed the same way, red and blue
//    sites from their difference to green at the four diagonal sites of that colour, along both diagonals,
//    blended the same way. Single false colours of a fine pattern (moire) and of noise are a minority of the
//    nine and go; the colour of an edge, the majority's, stays
// The 7x7 window is read once: the windows of the nine sites all lie in it.
#ifndef RAW_REACH
#define RAW_REACH 3
#endif
#ifndef RAW_FOR
#define RAW_FOR for
#endif
#ifndef RAW_MEDIAN_DEFINED
#define RAW_MEDIAN_DEFINED
// Two values by increasing value (a compare-exchange of a sorting network).
RAW_FUNC void RawCx(RAW_REF(x), RAW_REF(y))
{
    const float lo = x < y ? x : y;
    y = x < y ? y : x;
    x = lo;
}
// The middle of nine, as 24 compare-exchanges.
RAW_FUNC float RawMedian9(float a, float b, float c, float d, float e, float f, float g, float h, float i)
{
    RawCx(e, f);
    RawCx(d, e);
    RawCx(f, g);
    RawCx(c, d);
    RawCx(e, f);
    RawCx(g, h);
    RawCx(b, c);
    RawCx(d, e);
    RawCx(f, g);
    RawCx(h, i);
    RawCx(a, b);
    RawCx(c, d);
    RawCx(e, f);
    RawCx(g, h);
    RawCx(b, c);
    RawCx(d, e);
    RawCx(f, g);
    RawCx(h, i);
    RawCx(c, d);
    RawCx(e, f);
    RawCx(g, h);
    RawCx(d, e);
    RawCx(f, g);
    RawCx(e, f);
    return e;
}
#endif

#ifndef RAW_SITE
// One site's own demosaic, in place (ro, go, bo: float variables): c is its colour and cx, for a green site, the
// colour beside it along x; RAW_T(dx, dy) the site (dx, dy) from it, dx and dy in -2..2. A red or blue site takes
// green from Hamilton - Adams along both axes, blended by the squared gradients, and its other colour from the four
// diagonal sites of that colour; a green site takes red and blue from its neighbours along each axis. A macro, so
// that the window demosaic below and a caller with its own taps (lens_cs.hlsl, each site once for a group of
// sites) run the very same arithmetic.
#define RAW_SITE(c, cx, ro, go, bo)                                                                                   \
    if ((c) != 1) {                                                                                                   \
        const float ctr = RAW_T(0, 0);                                                                                \
        const float w = RAW_T(-1, 0), e = RAW_T(1, 0), n = RAW_T(0, -1), s = RAW_T(0, 1);                            \
        const float ww = RAW_T(-2, 0), ee = RAW_T(2, 0), nn = RAW_T(0, -2), ss = RAW_T(0, 2);                        \
        const float gh = (w + e) * 0.5f + (ctr + ctr - ww - ee) * 0.25f;                                              \
        const float gv = (n + s) * 0.5f + (ctr + ctr - nn - ss) * 0.25f;                                              \
        const float dh = RawAbs(w - e) + RawAbs(ww - ee);                                                             \
        const float dv = RawAbs(n - s) + RawAbs(nn - ss);                                                             \
        const float dh2 = dh * dh, dv2 = dv * dv;                                                                     \
        const float g = dh2 + dv2 > 0.0f ? (dh2 * gv + dv2 * gh) / (dh2 + dv2) : (gh + gv) * 0.5f;                    \
        /* Green at each diagonal site of the other colour: the mean of the four greens around it. */                \
        const float nw = RAW_T(-1, -1), ne = RAW_T(1, -1), sw = RAW_T(-1, 1), se = RAW_T(1, 1);                      \
        const float gnw = (n + w + RAW_T(-2, -1) + RAW_T(-1, -2)) * 0.25f;                                            \
        const float gne = (n + e + RAW_T(2, -1) + RAW_T(1, -2)) * 0.25f;                                              \
        const float gsw = (s + w + RAW_T(-2, 1) + RAW_T(-1, 2)) * 0.25f;                                              \
        const float gse = (s + e + RAW_T(2, 1) + RAW_T(1, 2)) * 0.25f;                                                \
        const float d1 = (nw - gnw + se - gse) * 0.5f; /* north-west to south-east */                                \
        const float d2 = (ne - gne + sw - gsw) * 0.5f; /* north-east to south-west */                                \
        const float k1 = RawAbs(nw - se) + RawAbs(gnw - gse);                                                         \
        const float k2 = RawAbs(ne - sw) + RawAbs(gne - gsw);                                                         \
        const float k12 = k1 + k2;                                                                                    \
        const float other = g + (k12 > 0.0f ? (k2 * d1 + k1 * d2) / k12 : (d1 + d2) * 0.5f);                          \
        ro = (c) == 0 ? ctr : other;                                                                                  \
        go = g;                                                                                                       \
        bo = (c) == 0 ? other : ctr;                                                                                  \
    } else {                                                                                                          \
        const float ctr = RAW_T(0, 0);                                                                                \
        const float w = RAW_T(-1, 0), e = RAW_T(1, 0), n = RAW_T(0, -1), s = RAW_T(0, 1);                            \
        const float ww = RAW_T(-2, 0), ee = RAW_T(2, 0), nn = RAW_T(0, -2), ss = RAW_T(0, 2);                        \
        const float a = (w + e) * 0.5f + (ctr + ctr - ww - ee) * 0.25f;                                               \
        const float b = (n + s) * 0.5f + (ctr + ctr - nn - ss) * 0.25f;                                               \
        ro = (cx) == 0 ? a : b;                                                                                       \
        go = ctr;                                                                                                     \
        bo = (cx) == 0 ? b : a;                                                                                       \
    }
#endif

#ifdef RAW_NAME
RAW_FUNC void RAW_NAME(RAW_TAPS int centerColor, int colorX, RAW_OUT rgb)
{
    // The 7x7 window: t[j][i] is the site (i - 3, j - 3) away, read once.
    float t[7][7];
    RAW_FOR (int wy = 0; wy < 7; ++wy)
        RAW_FOR (int wx = 0; wx < 7; ++wx)
            t[wy][wx] = TAP(wx - 3, wy - 3);
#define RAW_T(dx, dy) t[sy + (dy) + 3][sx + (dx) + 3]
    // The site (i == 4) and the eight around it, each as its own demosaic has it: its red and blue minus its green.
    float rg[9], bg[9];
    float g0 = 0.0f;
    RAW_FOR (int i = 0; i < 9; ++i)
    {
        const int sx = i % 3 - 1, sy = i / 3 - 1;
        int c, cx;
        if (centerColor == 1) {
            // A green site: diagonally the other green (red and blue the other way round left and right of it), left
            // and right of the site colorX, above and below the third colour.
            c = ((sx + sy) & 1) != 0 ? (sy == 0 ? colorX : 2 - colorX) : 1;
            cx = 2 - colorX;
        } else {
            // A red or blue site: diagonally the other of the two, beside it green, whose colour along x is the
            // site's colour at its left and right and the other one above and below.
            c = ((sx + sy) & 1) != 0 ? 1 : 2 - centerColor;
            cx = sx == 0 ? 2 - centerColor : centerColor;
        }
        if (i == 4) {  // the site itself: its own colours (the lines above give those of the sites around it)
            c = centerColor;
            cx = colorX;
        }
        float ro, go, bo;
        RAW_SITE(c, cx, ro, go, bo)
        rg[i] = ro - go;
        bg[i] = bo - go;
        if (i == 4) g0 = go;
    }
#undef RAW_T
    rgb.r = g0 + RawMedian9(rg[0], rg[1], rg[2], rg[3], rg[4], rg[5], rg[6], rg[7], rg[8]);
    rgb.g = g0;
    rgb.b = g0 + RawMedian9(bg[0], bg[1], bg[2], bg[3], bg[4], bg[5], bg[6], bg[7], bg[8]);
}
#endif
