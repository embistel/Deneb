#include "codec/lens.h"

#include "image.h"
#include "util.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>

namespace deneb {

namespace {

// ---- A TIFF structure in the file's bytes (bounds checked) -------------------------------------------------------

struct Tiff {
    const uint8_t* d = nullptr;
    size_t n = 0;
    size_t base = 0;  // offsets are from here
    bool le = true;

    bool Has(size_t off, size_t len) const { return base <= n && off <= n - base && len <= n - base - off; }
    uint16_t U16(size_t off) const
    {
        if (!Has(off, 2)) return 0;
        const uint8_t* p = d + base + off;
        return le ? uint16_t(p[0] | p[1] << 8) : uint16_t(p[0] << 8 | p[1]);
    }
    uint32_t U32(size_t off) const
    {
        if (!Has(off, 4)) return 0;
        const uint8_t* p = d + base + off;
        return le ? uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24
                  : uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
    }
};

// A TIFF header ("II*\0" or "MM\0*"; Panasonic's RW2 and RWL "IIU\0") at base: its first IFD's offset, 0 if none.
uint32_t OpenTiff(Tiff& t, const uint8_t* d, size_t n, size_t base)
{
    t.d = d;
    t.n = n;
    t.base = base;
    if (!t.Has(0, 8)) return 0;
    const uint8_t* p = d + base;
    if (p[0] == 'I' && p[1] == 'I') t.le = true;
    else if (p[0] == 'M' && p[1] == 'M') t.le = false;
    else return 0;
    if (t.U16(2) != 42 && t.U16(2) != 0x55) return 0;
    return t.U32(4);
}

struct Entry {
    uint16_t tag = 0, type = 0;
    uint32_t count = 0;
    size_t value = 0;  // offset of the value (from the TIFF's base)
};

size_t TypeSize(uint16_t type)
{
    switch (type) {
    case 1: case 2: case 6: case 7: return 1;
    case 3: case 8: return 2;
    case 4: case 9: case 11: case 13: return 4;
    case 5: case 10: case 12: return 8;
    default: return 0;
    }
}

bool ReadIfd(const Tiff& t, uint32_t off, std::vector<Entry>& out, uint32_t* next = nullptr)
{
    out.clear();
    if (!off || !t.Has(off, 2)) return false;
    const uint32_t count = t.U16(off);
    if (count == 0 || count > 1000 || !t.Has(off + 2, size_t(count) * 12 + 4)) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t e = off + 2 + size_t(i) * 12;
        Entry en;
        en.tag = t.U16(e);
        en.type = t.U16(e + 2);
        en.count = t.U32(e + 4);
        const size_t bytes = TypeSize(en.type) * en.count;
        if (!TypeSize(en.type)) continue;
        en.value = bytes <= 4 ? e + 8 : t.U32(e + 8);
        if (!t.Has(en.value, bytes)) continue;
        out.push_back(en);
    }
    if (next) *next = t.U32(off + 2 + size_t(count) * 12);
    return true;
}

const Entry* Find(const std::vector<Entry>& ifd, uint16_t tag)
{
    for (const Entry& e : ifd)
        if (e.tag == tag) return &e;
    return nullptr;
}

double Number(const Tiff& t, const Entry& e, uint32_t i)
{
    if (i >= e.count) return 0.0;
    const size_t o = e.value + size_t(i) * TypeSize(e.type);
    switch (e.type) {
    case 1: case 7: return t.Has(o, 1) ? double(t.d[t.base + o]) : 0.0;
    case 6: return t.Has(o, 1) ? double(int8_t(t.d[t.base + o])) : 0.0;
    case 3: return t.U16(o);
    case 8: return int16_t(t.U16(o));
    case 4: case 13: return t.U32(o);
    case 9: return int32_t(t.U32(o));
    case 5: { const uint32_t den = t.U32(o + 4); return den ? double(t.U32(o)) / den : 0.0; }
    case 10: { const int32_t den = int32_t(t.U32(o + 4)); return den ? double(int32_t(t.U32(o))) / den : 0.0; }
    case 11: { const uint32_t u = t.U32(o); float f; std::memcpy(&f, &u, 4); return f; }
    case 12: {
        const uint64_t u = uint64_t(t.U32(t.le ? o : o + 4)) | uint64_t(t.U32(t.le ? o + 4 : o)) << 32;
        double v;
        std::memcpy(&v, &u, 8);
        return v;
    }
    default: return 0.0;
    }
}

// The first entry with tag in the IFD chain from off and the SubIFDs (0x14a) and EXIF IFDs (0x8769) below it.
bool FindTag(const Tiff& t, uint32_t off, uint16_t tag, Entry& found, std::set<uint32_t>& seen, int depth = 0)
{
    std::vector<Entry> ifd;
    for (int chain = 0; off && chain < 16 && depth < 4; ++chain) {
        if (!seen.insert(off).second) return false;
        uint32_t next = 0;
        if (!ReadIfd(t, off, ifd, &next)) return false;
        if (const Entry* e = Find(ifd, tag)) {
            found = *e;
            return true;
        }
        const std::vector<Entry> here = ifd;
        for (const Entry& e : here)
            if (e.tag == 0x14a || e.tag == 0x8769)
                for (uint32_t i = 0; i < e.count && i < 8; ++i)
                    if (FindTag(t, uint32_t(Number(t, e, i)), tag, found, seen, depth + 1)) return true;
        off = next;
    }
    return false;
}

// ---- The model ----------------------------------------------------------------------------------------------------

// Linear interpolation of (xs, ys) at x, the end values beyond the ends.
double Interp(double x, const std::vector<double>& xs, const std::vector<double>& ys)
{
    if (xs.empty()) return 0.0;
    if (x <= xs.front()) return ys.front();
    for (size_t i = 1; i < xs.size(); ++i)
        if (x <= xs[i]) {
            const double span = xs[i] - xs[i - 1];
            return span > 0.0 ? ys[i - 1] + (ys[i] - ys[i - 1]) * (x - xs[i - 1]) / span : ys[i];
        }
    return ys.back();
}

template <typename F>
void FillTable(LensWarp& w, double tableMax, F ratioOf)
{
    w.tableMax = float(tableMax);
    w.ratio.resize(kLensTable);
    for (int i = 0; i < kLensTable; ++i) w.ratio[size_t(i)] = float(ratioOf(tableMax * i / (kLensTable - 1)));
}

double RatioAt(const LensWarp& w, double r)
{
    const double t = r * (kLensTable - 1) / w.tableMax;
    if (t >= kLensTable - 1) return w.ratio.back();
    const int i = int(t);
    return w.ratio[size_t(i)] + (w.ratio[size_t(i) + 1] - w.ratio[size_t(i)]) * (t - i);
}

// The largest magnification s with which the edge of the frame (fw x fh about the centre) maps inside the frame:
// the corrected picture then fills it, as the camera's JPEG does (Sony and Fujifilm; checked against their JPEGs).
double FillScale(const LensWarp& w, double fw, double fh)
{
    const double hw = fw * 0.5, hh = fh * 0.5;
    constexpr int kPoints = 400;
    double lo = 0.5, hi = 2.0;
    for (int it = 0; it < 50; ++it) {
        const double s = (lo + hi) * 0.5;
        bool ok = true;
        for (int i = 0; i <= kPoints && ok; ++i) {
            const double a = double(i) / kPoints;
            const double pts[2][2] = {{hw * a, hh}, {hw, hh * a}};
            for (const auto& p : pts) {
                const double rho = std::hypot(p[0], p[1]);
                const double m = s * RatioAt(w, s * rho / w.radius);
                if (std::fabs(p[0] * m) > hw + 1e-9 || std::fabs(p[1] * m) > hh + 1e-9) { ok = false; break; }
            }
        }
        (ok ? lo : hi) = s;
    }
    return lo;
}

// The camera's frame: its crop, else the whole visible area.
void Frame(const LensInput& in, double& cx, double& cy, double& fw, double& fh)
{
    const bool crop = in.cropWidth > 0 && in.cropHeight > 0 && in.cropLeft >= 0 && in.cropTop >= 0 &&
                      uint32_t(in.cropLeft + in.cropWidth) <= in.width + 2 && uint32_t(in.cropTop + in.cropHeight) <= in.height + 2;
    if (crop) {
        cx = in.cropLeft + in.cropWidth * 0.5;
        cy = in.cropTop + in.cropHeight * 0.5;
        fw = in.cropWidth;
        fh = in.cropHeight;
    } else {
        cx = in.width * 0.5;
        cy = in.height * 0.5;
        fw = in.width;
        fh = in.height;
    }
}

bool StartsWith(const char* s, const char* prefix) { return s && std::strncmp(s, prefix, std::strlen(prefix)) == 0; }

// Sony: the raw IFD's DistortionCorrParams (0x7037), SSHORT[17]: n, then n values. The ratio at knots i / (n - 1)
// of the frame's half diagonal is 1 + value / 2^14 (linear between them, the last beyond); the picture is magnified
// by the fill scale.
bool ReadSony(const LensInput& in, LensWarp& w, std::string& why)
{
    Tiff t;
    const uint32_t ifd0 = OpenTiff(t, in.file, in.size, 0);
    Entry e;
    std::set<uint32_t> seen;
    if (!ifd0 || !FindTag(t, ifd0, 0x7037, e, seen)) { why = "no Sony 0x7037"; return false; }
    const int n = int(Number(t, e, 0));
    if (n < 2 || uint32_t(n) + 1 > e.count) { why = "Sony 0x7037 with " + std::to_string(n) + " knots"; return false; }
    std::vector<double> xs(static_cast<size_t>(n)), ys(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        xs[size_t(i)] = double(i) / (n - 1);
        ys[size_t(i)] = 1.0 + Number(t, e, uint32_t(i) + 1) / 16384.0;
    }
    double fw, fh, cx, cy;
    Frame(in, cx, cy, fw, fh);
    w.cx = float(cx);
    w.cy = float(cy);
    w.radius = float(0.5 * std::hypot(fw, fh));
    FillTable(w, 1.0, [&](double r) { return Interp(r, xs, ys); });
    w.scale = float(FillScale(w, fw, fh));
    w.source = "Sony";
    why = Format("Sony 0x7037: %d knots, %+.2f%% at the corner, fill %.5f", n, (ys.back() - 1.0) * 100.0,
                  double(w.scale));
    return true;
}

// Fujifilm: GeometricDistortionParams (0xF00B) in the RAF's own TIFF (its offset at byte 100), below 0xF000. 19
// values (newer bodies): the half diagonal / 9, 9 knots (radius / half diagonal), 9 distortions in percent; 23 (X-Pro1,
// X-Pro2, X-T1, X-T2, X20): the same with 11 of each. The ratio is 1 + distortion / 100, from 1 at the centre.
bool ReadFujifilm(const LensInput& in, LensWarp& w, std::string& why)
{
    if (in.size < 104 || std::memcmp(in.file, "FUJIFILM", 8) != 0) { why = "not a RAF"; return false; }
    const uint32_t at = uint32_t(in.file[100]) << 24 | uint32_t(in.file[101]) << 16 | uint32_t(in.file[102]) << 8 | in.file[103];
    Tiff t;
    const uint32_t ifd0 = OpenTiff(t, in.file, in.size, at);
    std::vector<Entry> ifd;
    if (!ifd0 || !ReadIfd(t, ifd0, ifd)) { why = "no RAF TIFF"; return false; }
    const Entry* sub = Find(ifd, 0xf000);
    std::vector<Entry> fuji;
    if (!sub || !ReadIfd(t, uint32_t(Number(t, *sub, 0)), fuji)) { why = "no RAF 0xF000"; return false; }
    const Entry* e = Find(fuji, 0xf00b);
    if (!e || (e->count != 19 && e->count != 23)) {
        why = e ? "RAF 0xF00B of " + std::to_string(e->count) + " values" : "no RAF 0xF00B";
        return false;
    }
    const uint32_t n = (e->count - 1) / 2;
    std::vector<double> xs, ys;
    if (Number(t, *e, 1) > 0.0) {  // the knots start past the centre: the centre's ratio is 1
        xs.push_back(0.0);
        ys.push_back(1.0);
    }
    bool any = false;
    for (uint32_t i = 0; i < n; ++i) {
        const double d = Number(t, *e, 1 + n + i);
        any |= d != 0.0;
        xs.push_back(Number(t, *e, 1 + i));
        ys.push_back(1.0 + d / 100.0);
    }
    if (!any) { why = "Fujifilm 0xF00B: no distortion"; return false; }
    for (size_t i = 1; i < xs.size(); ++i)
        if (!(xs[i] > xs[i - 1])) { why = "Fujifilm 0xF00B: knots out of order"; return false; }
    double fw, fh, cx, cy;
    Frame(in, cx, cy, fw, fh);
    const double r0 = Number(t, *e, 0) * n;
    w.cx = float(cx);
    w.cy = float(cy);
    w.radius = float(r0 > 100.0 ? r0 : 0.5 * std::hypot(fw, fh));
    if (n == 9) {
        // The newer layout's knots are uniform in r^2 (sqrt(k / 8)), and its distortion reads as a function of the
        // sensor's radius: interpolated in r^2, solved for the radius it lands on. Against the cameras' JPEGs (radial
        // error, rms over radius bins, fill scale not fitted) reading it at the corrected radius instead gave X-T5
        // 3.4 px, X-T4 1.9, X-H2S 2.4, X-T3 2.9; this 1.2, 1.3, 2.0, 3.1.
        std::vector<double> xs2(xs.size());
        for (size_t i = 0; i < xs.size(); ++i) xs2[i] = xs[i] * xs[i];
        FillTable(w, xs.back(), [&](double r) {
            double m = 1.0;
            for (int it = 0; it < 30; ++it) m = Interp(r * m * r * m, xs2, ys);
            return m;
        });
    } else {
        FillTable(w, xs.back(), [&](double r) { return Interp(r, xs, ys); });
    }
    w.scale = float(FillScale(w, fw, fh));
    w.source = "Fujifilm";
    why = Format("Fujifilm 0xF00B: %u knots, %+.2f%% at the corner, radius %.0f, fill %.5f", n,
                  (ys.back() - 1.0) * 100.0, double(w.radius), double(w.scale));
    return true;
}

// Nikon Z: the makernote's 0x0053, 176 bytes from "0100": from byte 16 three planes, each an int32 count and five
// rationals. The first three of the first plane, (k0, k1, k2), make the ratio 1 + k2 x^2 + k1 x^3 + k0 x^4 of a
// point's radius in the sensor's picture to its radius in the corrected one, x that radius over the frame's half
// diagonal; the corrected picture is then magnified by 1 / (1 + t), t the rational at byte 152. 0x0054, "0100" and
// two rationals, moves the optical centre from the frame's (pixels). Checked against the camera's JPEGs (Z 50 at
// 20 mm, Z 5, Z 7II at 70 mm): a median of 0.4 to 0.6 px apart, the magnification within 0.01%. The other two planes
// are not the lateral colour (R and B lie within a pixel of G uncorrected); they are not used.
bool ReadNikon(const LensInput& in, LensWarp& w, std::string& why)
{
    Tiff t;
    const uint32_t ifd0 = OpenTiff(t, in.file, in.size, 0);
    Entry mn;
    std::set<uint32_t> seen;
    if (!ifd0 || !FindTag(t, ifd0, 0x927c, mn, seen) || mn.count < 18) { why = "no makernote"; return false; }
    const uint8_t* m = in.file + mn.value;
    if (std::memcmp(m, "Nikon\0", 6) != 0) { why = "not a Nikon makernote"; return false; }
    Tiff mt;
    const uint32_t mifd = OpenTiff(mt, in.file, in.size, mn.value + 10);
    std::vector<Entry> ifd;
    if (!mifd || !ReadIfd(mt, mifd, ifd)) { why = "no Nikon makernote IFD"; return false; }
    const Entry* e = Find(ifd, 0x0053);
    if (!e || e->count < 176 || !mt.Has(e->value, 176)) { why = "no Nikon 0x0053"; return false; }
    if (std::memcmp(in.file + mt.base + e->value, "0100", 4) != 0) { why = "Nikon 0x0053 of another version"; return false; }
    auto i32 = [&](size_t byte) { return int32_t(mt.U32(e->value + byte)); };
    auto rational = [&](size_t byte) {
        const int32_t den = i32(byte + 4);
        return den ? double(i32(byte)) / den : 0.0;
    };
    // Plane p at 16 + p * 44: its count, then the rationals.
    const size_t plane = 16;
    const double k0 = rational(plane + 4), k1 = rational(plane + 12), k2 = rational(plane + 20);
    const double tail = rational(152);
    if (k0 == 0.0 && k1 == 0.0 && k2 == 0.0) { why = "Nikon 0x0053: no distortion"; return false; }
    if (!(tail > -0.5 && tail < 0.5)) { why = "Nikon 0x0053: magnification out of range"; return false; }
    double fw, fh, cx, cy;
    Frame(in, cx, cy, fw, fh);
    double ox = 0.0, oy = 0.0;
    const Entry* c = Find(ifd, 0x0054);
    if (c && c->count >= 20 && mt.Has(c->value, 20) && std::memcmp(in.file + mt.base + c->value, "0100", 4) == 0) {
        auto part = [&](size_t byte) {
            const int32_t den = int32_t(mt.U32(c->value + byte + 4));
            return den ? double(int32_t(mt.U32(c->value + byte))) / den : 0.0;
        };
        ox = part(4);
        oy = part(12);
        if (!(std::fabs(ox) < fw * 0.05 && std::fabs(oy) < fh * 0.05)) ox = oy = 0.0;  // not a centre's offset
    }
    w.cx = float(cx + ox);
    w.cy = float(cy + oy);
    w.radius = float(0.5 * std::hypot(fw, fh));
    const double s = 1.0 / (1.0 + tail);
    w.scale = float(s);
    // The table is looked up at s times the corrected radius (LensWarp::Map); the polynomial is of the radius itself.
    // Up to the visible area's farthest corner, magnified.
    const double far = std::hypot(std::max(w.cx, in.width - w.cx), std::max(w.cy, in.height - w.cy));
    const double rmax = std::max(1.0, s * far / w.radius * 1.02);
    FillTable(w, rmax, [&](double r) {
        const double x = r / s, x2 = x * x;
        return 1.0 + k2 * x2 + k1 * x2 * x + k0 * x2 * x2;
    });
    w.source = "Nikon";
    why = Format("Nikon 0x0053: %.5f x2 %+.5f x3 %+.5f x4, scale %.5f, centre %+.1f %+.1f", k2, k1, k0, s, ox, oy);
    return true;
}

// Panasonic and Leica (RW2, RWL): DistortionInfo (0x0119) in IFD0, 16 little-endian SSHORTs (exiftool's names). With
// rho a point's distance from the centre of the camera's frame over word 12 (the frame's half diagonal, in pixels), the
// camera puts the sensor's point at rho at rho (1 + k2 rho^2 + k4 rho^4 + k6 rho^6) / z in its picture: k2, k4, k6 words
// 8, 4 and 11 over 2^15, z = 1 + word 5 / 2^15 (its magnification, so the picture fills its frame). The correction is on
// when word 7's low 4 bits are 1. (As storytold/lightcraft#262 found it, measured against the cameras' JPEGs.) The ratio
// is the sensor's radius over the picture's, solved for each radius of the picture.
bool ReadPanasonic(const LensInput& in, LensWarp& w, std::string& why)
{
    Tiff t;
    const uint32_t ifd0 = OpenTiff(t, in.file, in.size, 0);
    std::vector<Entry> ifd;
    if (!ifd0 || !ReadIfd(t, ifd0, ifd)) { why = "not a RW2"; return false; }
    const Entry* e = Find(ifd, 0x0119);
    if (!e || e->count < 32 || !t.Has(e->value, 32)) { why = "no Panasonic 0x0119"; return false; }
    auto word = [&](int i) { return double(int16_t(t.U16(e->value + size_t(i) * 2))); };
    if ((int(word(7)) & 0x0f) != 1) { why = "Panasonic 0x0119: correction off"; return false; }
    const double n = word(12), k2 = word(8) / 32768.0, k4 = word(4) / 32768.0, k6 = word(11) / 32768.0;
    const double z = 1.0 + word(5) / 32768.0;
    double fw, fh, cx, cy;
    Frame(in, cx, cy, fw, fh);
    const double half = 0.5 * std::hypot(fw, fh);
    if (!(n > 0.5 * half && n < 2.0 * half)) { why = Format("Panasonic 0x0119: radius %.0f for a frame of %.0f", n, half); return false; }
    if (!(z > 0.75 && z < 1.25)) { why = Format("Panasonic 0x0119: magnification %.4f", z); return false; }
    // The camera's map, the sensor's radius to the picture's (before z), and the radius to which it still grows.
    auto camera = [&](double r) {
        const double r2 = r * r;
        return r * (1.0 + r2 * (k2 + r2 * (k4 + r2 * k6)));
    };
    double grows = 0.0;
    for (int i = 1; i <= 3000; ++i) {
        const double r = i / 1000.0;
        if (camera(r) <= camera(grows)) break;
        grows = r;
    }
    // Up to the visible area's farthest corner.
    const double far = std::hypot(std::max(cx, in.width - cx), std::max(cy, in.height - cy)) / n * 1.02;
    const double corner = half / n;
    if (camera(grows) < z * corner) { why = Format("Panasonic 0x0119: folds over at %.3f of the radius", grows); return false; }
    w.cx = float(cx);
    w.cy = float(cy);
    w.radius = float(n);
    w.scale = 1.0f;
    FillTable(w, std::max(far, corner), [&](double u) {
        if (u <= 0.0) return z;
        const double want = z * u;
        if (want >= camera(grows)) return grows / u;  // beyond the frame: as far as the map reaches
        double lo = 0.0, hi = grows;
        for (int it = 0; it < 60; ++it) (camera((lo + hi) * 0.5) < want ? lo : hi) = (lo + hi) * 0.5;
        return (lo + hi) * 0.5 / u;
    });
    w.source = "Panasonic";
    why = Format("Panasonic 0x0119: %.5f r2 %+.5f r4 %+.5f r6, radius %.0f, magnification %.5f (filling %.5f)", k2, k4,
                 k6, n, 1.0 / z, FillScale(w, fw, fh));
    return true;
}

// ---- Canon CR3: an ISO BMFF file ----------------------------------------------------------------------------------

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
constexpr uint32_t Fourcc(const char (&s)[5])
{
    return uint32_t(uint8_t(s[0])) << 24 | uint32_t(uint8_t(s[1])) << 16 | uint32_t(uint8_t(s[2])) << 8 | uint8_t(s[3]);
}

struct Box {
    uint32_t type = 0;
    size_t body = 0, end = 0;
};

// The box at at, within [at, end). false: none, or malformed.
bool NextBox(const uint8_t* d, size_t at, size_t end, Box& b)
{
    if (at > end || end - at < 8) return false;
    uint64_t size = Be32(d + at);
    size_t header = 8;
    if (size == 1) {
        if (end - at < 16) return false;
        size = uint64_t(Be32(d + at + 8)) << 32 | Be32(d + at + 12);
        header = 16;
    } else if (size == 0) {
        size = end - at;
    }
    if (size < header || size > end - at) return false;
    b.type = Be32(d + at + 4);
    b.body = at + header;
    b.end = at + size_t(size);
    return true;
}

// The first box of a type among those in [at, end).
bool FindBox(const uint8_t* d, size_t at, size_t end, uint32_t type, Box& found)
{
    Box b;
    for (int i = 0; i < 4096 && NextBox(d, at, end, b); ++i, at = b.end)
        if (b.type == type) {
            found = b;
            return true;
        }
    return false;
}

// The first sample of the CR3's CTMD track (its timed metadata): where it is in the file and its size.
bool Cr3Ctmd(const uint8_t* d, size_t n, size_t& off, size_t& size)
{
    Box moov, trak;
    if (!FindBox(d, 0, n, Fourcc("moov"), moov)) return false;
    size_t at = moov.body;
    for (int i = 0; i < 64 && NextBox(d, at, moov.end, trak); ++i, at = trak.end) {
        if (trak.type != Fourcc("trak")) continue;
        Box mdia, minf, stbl, stsd, stsz, chunk;
        if (!FindBox(d, trak.body, trak.end, Fourcc("mdia"), mdia) || !FindBox(d, mdia.body, mdia.end, Fourcc("minf"), minf) ||
            !FindBox(d, minf.body, minf.end, Fourcc("stbl"), stbl) || !FindBox(d, stbl.body, stbl.end, Fourcc("stsd"), stsd))
            continue;
        // stsd: version and flags, the entry count, then the first entry's size and format.
        if (stsd.end - stsd.body < 16 || Be32(d + stsd.body + 12) != Fourcc("CTMD")) continue;
        // stsz: version and flags, the size of every sample (0: each its own), the count, the sizes.
        if (!FindBox(d, stbl.body, stbl.end, Fourcc("stsz"), stsz) || stsz.end - stsz.body < 12) return false;
        uint64_t bytes = Be32(d + stsz.body + 4);
        if (!bytes) {
            if (stsz.end - stsz.body < 16 || !Be32(d + stsz.body + 8)) return false;
            bytes = Be32(d + stsz.body + 12);
        }
        // co64 or stco: version and flags, the count, the chunks' offsets.
        uint64_t o = 0;
        if (FindBox(d, stbl.body, stbl.end, Fourcc("co64"), chunk) && chunk.end - chunk.body >= 16)
            o = uint64_t(Be32(d + chunk.body + 8)) << 32 | Be32(d + chunk.body + 12);
        else if (FindBox(d, stbl.body, stbl.end, Fourcc("stco"), chunk) && chunk.end - chunk.body >= 12)
            o = Be32(d + chunk.body + 8);
        else
            return false;
        if (o >= n || bytes > n - o) return false;
        off = size_t(o);
        size = size_t(bytes);
        return true;
    }
    return false;
}

// The makernote in the CTMD sample's record of a type: records are a little-endian size and type, and from 12 bytes
// in, entries of a little-endian size and tag and then a TIFF; the makernote's tag is 0x927C. Its first IFD's offset,
// 0 if none.
uint32_t CtmdMakernote(const uint8_t* d, size_t off, size_t size, uint16_t type, Tiff& t)
{
    size_t q = off;
    const size_t end = off + size;
    while (end - q >= 6) {
        const uint32_t bytes = Le32(d + q);
        const uint16_t kind = uint16_t(d[q + 4] | d[q + 5] << 8);
        if (bytes < 6 || bytes > end - q) return 0;
        if (kind == type) {
            for (size_t p = q + 12; p + 8 <= q + bytes;) {
                const uint32_t entry = Le32(d + p), tag = Le32(d + p + 4);
                if (entry < 8 || entry > q + bytes - p) return 0;
                if (tag == 0x927c) return OpenTiff(t, d, p + entry, p + 8);
                p += entry;
            }
            return 0;
        }
        q += bytes;
    }
    return 0;
}

// The unit of the knots of Canon's distortion curve, in micrometres on the sensor (the file gives the pixel pitch):
// fitted against the cameras' JPEGs, 6.05 (R100) and 6.06 (G7 X Mark III); a third file left out of the fit (R50 V)
// came closest at 6.05 to 6.10.
constexpr double kCanonKnotUm = 6.06;

// Canon CR3: VignettingCorr (0x4015) of the makernote in the CTMD track's record 9, as int16 (the 0x5000 versions keep
// their header 178 words in). Header word 16 is the pixel pitch in nanometres. After the vignetting curve (8191 at the
// centre) come curves that start at 16384 (1), each with its knots (from 0, the radius in kCanonKnotUm); the third is
// the distortion: the sensor's radius over the picture's, at the picture's radius. The camera's settings, VignettingCorr2
// (0x4016) in record 7, say whether it corrected its JPEG (word 7): when it did not, neither does this. How the camera
// frames it went with the lens (CameraSettings 0x0001 word 22, the lens type): with an RF lens (61182; an R100 with the
// RF-S18-45 at 18 mm, an R50 V with the RF28) or a compact's own (65535; a G7 X Mark III) its JPEG keeps the size, and
// is magnified only where the corners would come from beyond the sensor (pincushion); with an EF or EF-M lens (an M50
// with the EF-M18-150 at 18 mm, an R5 with a Sigma 50 in its 1.6 crop) it is magnified to fill the frame (the M50's
// 2.70% wider, its fill scale 2.78%; the R5's 0.05%, its fill 0.05%). Checked against those JPEGs, a median of 0.3 to
// 1.3 px apart (the G7 X Mark III 2.7; with its scale fitted, 0.9988, 0.7). A CR2 holds no curve (an EOS 6D's 0x4015
// has none).
bool ReadCanon(const LensInput& in, LensWarp& w, std::string& why)
{
    if (in.size < 16 || std::memcmp(in.file + 4, "ftypcrx ", 8) != 0) { why = "Canon: not a CR3 (no correction in a CR2)"; return false; }
    size_t off = 0, size = 0;
    if (!Cr3Ctmd(in.file, in.size, off, size)) { why = "Canon CR3: no CTMD track"; return false; }
    Tiff t;
    std::vector<Entry> ifd;
    uint32_t ifd0 = CtmdMakernote(in.file, off, size, 7, t);
    int lensType = -1;
    if (ifd0 && ReadIfd(t, ifd0, ifd)) {
        if (const Entry* s = Find(ifd, 0x4016); s && s->count > 7 && Number(t, *s, 7) == 0.0) {
            why = "Canon CR3: distortion correction off in the camera";
            return false;
        }
        if (const Entry* s = Find(ifd, 0x0001); s && s->count > 22 && TypeSize(s->type) == 2)
            lensType = int(t.U16(s->value + 44));
    }
    ifd0 = CtmdMakernote(in.file, off, size, 9, t);
    const Entry* e = ifd0 && ReadIfd(t, ifd0, ifd) ? Find(ifd, 0x4015) : nullptr;
    if (!e || e->type != 7 || e->count < 128) { why = "Canon CR3: no 0x4015 in CTMD"; return false; }
    std::vector<int> v(e->count / 2);
    for (size_t i = 0; i < v.size(); ++i) v[i] = int16_t(t.U16(e->value + i * 2));
    const size_t h = v[0] >= 0x5000 ? 178 : 0;
    if (v.size() < h + 64) { why = Format("Canon CR3 0x4015 (%04x): %zu words", v[0], v.size()); return false; }
    const double pitch = v[h + 16] / 1000.0;
    if (!(pitch > 0.8 && pitch < 10.0)) { why = Format("Canon CR3 0x4015 (%04x): pitch %d nm", v[0], v[h + 16]); return false; }
    size_t i = h + 20;
    while (i < v.size() && !(v[i] == 8191 && v[i - 1] > 1 && v[i - 1] < 64)) ++i;
    std::vector<double> xs, ys;
    size_t curveEnd = 0;
    for (size_t j = i + 1, found = 0; j < v.size(); ++j) {
        if (v[j] != 16384 || !(v[j - 1] >= 0 && v[j - 1] < 64)) continue;
        size_t k = j;
        while (k < v.size() && v[k] != 0) ++k;
        if (k - j >= 8 && ++found == 3) {
            for (size_t m = j; m < k; ++m) ys.push_back(v[m] / 16384.0);
            curveEnd = k;
            break;
        }
        j = k;
    }
    const size_t n = ys.size();
    for (size_t j = curveEnd; n && j + n <= v.size() && xs.empty(); ++j) {
        if (v[j] != 0) continue;
        bool rising = true;
        for (size_t m = 1; m < n && rising; ++m) rising = v[j + m] > v[j + m - 1];
        if (rising && (j + n == v.size() || v[j + n] <= v[j + n - 1]))
            for (size_t m = 0; m < n; ++m) xs.push_back(v[j + m]);
    }
    if (xs.empty()) { why = Format("Canon CR3 0x4015 (%04x): no distortion curve", v[0]); return false; }
    for (double y : ys)
        if (!(y > 0.5 && y < 1.5)) { why = Format("Canon CR3 0x4015 (%04x): a ratio of %.3f", v[0], y); return false; }
    double fw, fh, cx, cy;
    Frame(in, cx, cy, fw, fh);
    w.cx = float(cx);
    w.cy = float(cy);
    w.radius = float(xs.back() * kCanonKnotUm / pitch);  // the last knot, in pixels
    for (double& x : xs) x /= xs.back();
    FillTable(w, 1.0, [&](double r) { return Interp(r, xs, ys); });
    const double fill = FillScale(w, fw, fh);
    const bool fills = lensType >= 0 && lensType != 61182 && lensType != 65535;  // an EF or EF-M lens
    w.scale = float(fills ? fill : std::min(1.0, fill));
    w.source = "Canon";
    why = Format("Canon CR3 0x4015 (%04x): %zu knots to %.0f px, %+.2f%% at the corner, pitch %.2f um, lens type %d, "
                 "scale %.5f (filling %.5f)",
                 v[0], n, double(w.radius), (RatioAt(w, 0.5 * std::hypot(fw, fh) * w.scale / w.radius) - 1.0) * 100.0, pitch,
                 lensType, double(w.scale), fill);
    return true;
}

// DNG: WarpRectilinear (opcode 1) in OpcodeList3, big-endian: per plane kr0..kr3, kt0, kt1, then the centre (cx, cy)
// as fractions of the image. r is of the distance from the centre to the farthest corner.
bool ReadDng(const LensInput& in, LensWarp& w, std::string& why)
{
    const uint8_t* p = in.dngOpcodes3;
    const size_t n = in.dngOpcodes3Size;
    if (!p || n < 4) { why = "no DNG OpcodeList3"; return false; }
    Tiff t;  // big-endian reads of the list
    t.d = p;
    t.n = n;
    t.le = false;
    const uint32_t ops = t.U32(0);
    size_t at = 4;
    for (uint32_t k = 0; k < ops && k < 64 && t.Has(at, 16); ++k) {
        const uint32_t id = t.U32(at), size = t.U32(at + 12);
        const size_t params = at + 16;
        if (!t.Has(params, size)) break;
        if (id == 1 && size >= 4) {
            const uint32_t planes = t.U32(params);
            if (planes == 0 || planes > 4 || size < 4 + planes * 48 + 16) { why = "DNG WarpRectilinear malformed"; return false; }
            auto f64 = [&](size_t byte) {
                const uint64_t u = uint64_t(t.U32(byte)) << 32 | t.U32(byte + 4);
                double v;
                std::memcpy(&v, &u, 8);
                return v;
            };
            const uint32_t plane = planes >= 3 ? 1 : 0;  // green of R, G, B
            const size_t k0 = params + 4 + size_t(plane) * 48;
            const double kr[4] = {f64(k0), f64(k0 + 8), f64(k0 + 16), f64(k0 + 24)};
            const double kt0 = f64(k0 + 32), kt1 = f64(k0 + 40);
            const size_t c0 = params + 4 + size_t(planes) * 48;
            const double fx = f64(c0), fy = f64(c0 + 8);
            if (!(fx > 0.0 && fx < 1.0 && fy > 0.0 && fy < 1.0)) { why = "DNG WarpRectilinear centre out of range"; return false; }
            const double cx = fx * in.width, cy = fy * in.height;
            const double far = std::hypot(std::max(cx, in.width - cx), std::max(cy, in.height - cy));
            bool identity = std::fabs(kt0) < 1e-9 && std::fabs(kt1) < 1e-9;
            for (int i = 0; i <= 16 && identity; ++i) {
                const double r = i / 16.0, r2 = r * r;
                identity = std::fabs(kr[0] + kr[1] * r2 + kr[2] * r2 * r2 + kr[3] * r2 * r2 * r2 - 1.0) < 1e-5;
            }
            if (identity) { why = "DNG WarpRectilinear: identity"; return false; }
            w.cx = float(cx);
            w.cy = float(cy);
            w.radius = float(far);
            w.scale = 1.0f;
            w.kt0 = float(kt0);
            w.kt1 = float(kt1);
            FillTable(w, 1.0, [&](double r) {
                const double r2 = r * r;
                return kr[0] + kr[1] * r2 + kr[2] * r2 * r2 + kr[3] * r2 * r2 * r2;
            });
            w.source = "DNG";
            why = Format("DNG WarpRectilinear (%u planes): kr %.5f %+.5f %+.5f %+.5f, kt %.2g %.2g", planes,
                          kr[0], kr[1], kr[2], kr[3], kt0, kt1);
                    return true;
        }
        at = params + size;
    }
    why = "no DNG WarpRectilinear";
    return false;
}

}  // namespace

bool Cr3TimedMakernote(const uint8_t* file, size_t size, uint16_t record, const uint8_t*& tiff, size_t& bytes)
{
    size_t off = 0, length = 0;
    Tiff t;
    if (size < 16 || std::memcmp(file + 4, "ftypcrx ", 8) != 0 || !Cr3Ctmd(file, size, off, length)) return false;
    if (!CtmdMakernote(file, off, length, record, t)) return false;
    tiff = t.d + t.base;
    bytes = t.n - t.base;
    return true;
}

void LensWarp::Map(float px, float py, float& sx, float& sy) const
{
    const float k = scale / radius;
    const float vx = (px - cx) * k, vy = (py - cy) * k;
    const float r2 = vx * vx + vy * vy;
    const float r = std::sqrt(r2);
    const float t = r * (float(kLensTable - 1) / tableMax);
    float ratioR;
    if (t >= float(kLensTable - 1)) {
        ratioR = ratio.back();
    } else {
        const int i = int(t);
        ratioR = ratio[size_t(i)] + (ratio[size_t(i) + 1] - ratio[size_t(i)]) * (t - float(i));
    }
    sx = cx + radius * (vx * ratioR + kt0 * 2.0f * vx * vy + kt1 * (r2 + 2.0f * vx * vx));
    sy = cy + radius * (vy * ratioR + kt1 * 2.0f * vx * vy + kt0 * (r2 + 2.0f * vy * vy));
}

void LensWarp::SourceRows(uint32_t width, uint32_t height, uint32_t y0, uint32_t y1, uint32_t& top, uint32_t& bottom) const
{
    // The map is smooth and one to one: a band's sources lie within those of its edge. Its top and bottom rows
    // sampled every 8 pixels, its left and right columns at every row; then the taps (one row above the position's,
    // two below) and a margin for what lies between the samples.
    float lo = 1e30f, hi = -1e30f;
    auto at = [&](float x, float y) {
        float sx, sy;
        Map(x, y, sx, sy);
        lo = std::min(lo, sy);
        hi = std::max(hi, sy);
    };
    for (uint32_t x = 0; x < width; x += 8) {
        at(float(x) + 0.5f, float(y0) + 0.5f);
        at(float(x) + 0.5f, float(y1) - 0.5f);
    }
    for (uint32_t y = y0; y < y1; ++y) {
        at(0.5f, float(y) + 0.5f);
        at(float(width) - 0.5f, float(y) + 0.5f);
    }
    at(float(width) - 0.5f, float(y0) + 0.5f);
    at(float(width) - 0.5f, float(y1) - 0.5f);
    const float t = std::floor(lo - 0.5f) - 3.0f, b = std::floor(hi - 0.5f) + 5.0f;
    top = uint32_t(std::clamp(t, 0.0f, float(height)));
    bottom = uint32_t(std::clamp(b, float(top), float(height)));
    if (bottom <= top) bottom = std::min(height, top + 1);
}

bool WarpRgbLensCpu(const LensWarp& warp, Image& img, const std::atomic<bool>* cancel)
{
    if (warp.Empty() || img.IsRawBayer() || img.type != PixelType::U16 || img.channels != 4) return false;
    const uint32_t w = img.width, h = img.height;
    if (!w || !h || img.pixels.size() < img.TotalBytes()) return false;
    const double t0 = NowMs();
    Buffer dst(img.TotalBytes());
    const auto* src = reinterpret_cast<const uint16_t*>(img.pixels.data());
    std::atomic<bool> stopped{false};
    ParallelRange(h, 8, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            if (cancel && cancel->load(std::memory_order_relaxed)) {
                stopped = true;
                return;
            }
            auto* out = reinterpret_cast<uint16_t*>(dst.data()) + y * w * 4;
            for (uint32_t x = 0; x < w; ++x, out += 4) {
                float sx, sy;
                warp.Map(float(x) + 0.5f, float(y) + 0.5f, sx, sy);
                sx -= 0.5f;
                sy -= 0.5f;
                const float fx = std::floor(sx), fy = std::floor(sy);
                float wx[4], wy[4];
                CatmullRom(sx - fx, wx);
                CatmullRom(sy - fy, wy);
                const int ix = int(fx) - 1, iy = int(fy) - 1;
                float acc[3] = {0.0f, 0.0f, 0.0f};
                for (int j = 0; j < 4; ++j) {
                    const uint16_t* row = src + size_t(std::clamp(iy + j, 0, int(h) - 1)) * w * 4;
                    float across[3] = {0.0f, 0.0f, 0.0f};
                    for (int i = 0; i < 4; ++i) {
                        const uint16_t* p = row + size_t(std::clamp(ix + i, 0, int(w) - 1)) * 4;
                        across[0] += wx[i] * float(p[0]);
                        across[1] += wx[i] * float(p[1]);
                        across[2] += wx[i] * float(p[2]);
                    }
                    for (int c = 0; c < 3; ++c) acc[c] += wy[j] * across[c];
                }
                for (int c = 0; c < 3; ++c) out[c] = uint16_t(std::clamp(std::lround(acc[c]), 0L, 65535L));
                out[3] = 65535u;
            }
        }
    });
    if (stopped) return false;
    img.pixels = std::move(dst);
    Log("raw: lens corrected on the CPU in %.0f ms (%s, RGB)", NowMs() - t0, warp.source);
    return true;
}

bool ReadLensWarp(const LensInput& in, LensWarp& warp, std::string& why)
{
    warp = LensWarp{};
    if (!in.file || in.width < 16 || in.height < 16) { why = "no image"; return false; }
    bool ok = false;
    if (in.dngOpcodes3 && in.dngOpcodes3Size) ok = ReadDng(in, warp, why);
    else if (StartsWith(in.make, "Sony")) ok = ReadSony(in, warp, why);
    else if (StartsWith(in.make, "Fujifilm") || StartsWith(in.make, "FUJIFILM")) ok = ReadFujifilm(in, warp, why);
    else if (StartsWith(in.make, "Nikon") || StartsWith(in.make, "NIKON")) ok = ReadNikon(in, warp, why);
    else if (StartsWith(in.make, "Panasonic") || StartsWith(in.make, "Leica")) ok = ReadPanasonic(in, warp, why);
    else if (StartsWith(in.make, "Canon")) ok = ReadCanon(in, warp, why);
    else why = std::string("no correction known for ") + (in.make ? in.make : "?");
    if (!ok) {
        warp = LensWarp{};
        return false;
    }
    // Nothing to do: the identity.
    bool identity = std::fabs(warp.scale - 1.0f) < 1e-5f && warp.kt0 == 0.0f && warp.kt1 == 0.0f;
    for (float r : warp.ratio) identity = identity && std::fabs(r - 1.0f) < 1e-5f;
    if (identity || !(warp.radius > 1.0f) || !(warp.scale > 0.5f && warp.scale < 2.0f)) {
        why += identity ? " (the identity)" : " (out of range)";
        warp = LensWarp{};
        return false;
    }
    return true;
}

}  // namespace deneb
