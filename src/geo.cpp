// Where a map's pixels are on the earth (geo.h): the EPSG table, the projections, the datum shift to WGS 84, geodesic
// distances and areas. The projections follow PROJ's own (its formulas, on an ellipsoid of semi-major axis 1, the
// false easting and northing added after), with exact solutions where PROJ uses a series PROJ itself has since made
// exact (the authalic latitude), so the two agree to well under a millimetre.
#include "geo.h"

#include "image.h"
#include "util.h"

#include <zstd.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstring>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace deneb {

namespace {

#include "codec/epsg_data.inc"

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180;
constexpr double kHalfPi = kPi / 2, kQuarterPi = kPi / 4;
constexpr double kArcSec = kPi / 648000;

// ---------------------------------------------------------------------------------------------- the EPSG table
struct Table {
    struct Unit { std::wstring name; double factor = 1; bool angle = false, dms = false; };
    struct Ell { std::wstring name; double a = 0, invf = 0; };
    struct Datum { std::wstring name; uint32_t ell = 0, pm = 0; };
    struct Pm { std::wstring name; double lon = 0; };
    struct Geog { std::wstring name; uint32_t datum = 0; };
    struct Helm { double h[7] = {}; double acc = 0; double box[4] = {}; };  // box: south, west, north, east
    struct Conv { std::wstring name; uint32_t method = 0; std::vector<std::pair<uint16_t, double>> params; };
    struct Proj { std::wstring name; uint32_t geog = 0, conv = 0; double unit = 1; };
    struct Vert { std::wstring name; double unit = 1; };
    std::unordered_map<uint32_t, Unit> units;
    std::unordered_map<uint32_t, Ell> ells;
    std::unordered_map<uint32_t, Datum> datums;
    std::unordered_map<uint32_t, Pm> pms;
    std::unordered_map<uint32_t, Geog> geogs;
    std::unordered_multimap<uint32_t, Helm> helms;
    std::unordered_map<uint32_t, Conv> convs;
    std::unordered_map<uint32_t, Proj> projs;
    std::unordered_map<uint32_t, Vert> verts;
};

std::vector<std::string_view> Split(std::string_view s, char sep)
{
    std::vector<std::string_view> out;
    size_t at = 0;
    for (;;) {
        const size_t p = s.find(sep, at);
        out.push_back(s.substr(at, p == std::string_view::npos ? std::string_view::npos : p - at));
        if (p == std::string_view::npos) break;
        at = p + 1;
    }
    return out;
}

double Num(std::string_view s) { return s.empty() ? 0 : std::strtod(std::string(s).c_str(), nullptr); }
uint32_t Code(std::string_view s) { return uint32_t(std::strtoul(std::string(s).c_str(), nullptr, 10)); }

const Table& Epsg()
{
    static Table t;
    static std::once_flag once;
    std::call_once(once, [] {
        std::string text(kEpsgTextSize, '\0');
        if (ZSTD_isError(ZSTD_decompress(text.data(), text.size(), kEpsgData, sizeof(kEpsgData)))) return;
        size_t at = 0;
        while (at < text.size()) {
            size_t end = text.find('\n', at);
            if (end == std::string::npos) end = text.size();
            const std::string_view line(text.data() + at, end - at);
            at = end + 1;
            if (line.size() < 3 || line[1] != ' ') continue;
            const std::vector<std::string_view> f = Split(line.substr(2), '|');
            const uint32_t code = Code(f[0]);
            switch (line[0]) {
            case 'U':
                if (f.size() >= 4) {
                    const double factor = Num(f[2]);
                    t.units[code] = {Utf8ToWide(f[1]), factor ? factor : 1, f[3] == "a", factor == 0};
                }
                break;
            case 'E':
                if (f.size() >= 4) t.ells[code] = {Utf8ToWide(f[1]), Num(f[2]), Num(f[3])};
                break;
            case 'M':
                if (f.size() >= 3) t.pms[code] = {Utf8ToWide(f[1]), Num(f[2])};
                break;
            case 'D':
                if (f.size() >= 4) t.datums[code] = {Utf8ToWide(f[1]), Code(f[2]), Code(f[3])};
                break;
            case 'G':
                if (f.size() >= 3) t.geogs[code] = {Utf8ToWide(f[1]), Code(f[2])};
                break;
            case 'H':
                if (f.size() >= 4) {
                    Table::Helm h;
                    const std::vector<std::string_view> v = Split(f[1], ','), b = Split(f[3], ',');
                    for (size_t i = 0; i < 7 && i < v.size(); ++i) h.h[i] = Num(v[i]);
                    h.acc = Num(f[2]);
                    for (size_t i = 0; i < 4 && i < b.size(); ++i) h.box[i] = Num(b[i]);
                    t.helms.emplace(code, h);
                }
                break;
            case 'C':
                if (f.size() >= 4) {
                    Table::Conv c{Utf8ToWide(f[1]), Code(f[2]), {}};
                    if (!f[3].empty())
                        for (std::string_view p : Split(f[3], ';')) {
                            const size_t eq = p.find('=');
                            if (eq != std::string_view::npos) c.params.emplace_back(uint16_t(Code(p.substr(0, eq))), Num(p.substr(eq + 1)));
                        }
                    t.convs[code] = std::move(c);
                }
                break;
            case 'P':
                if (f.size() >= 5) t.projs[code] = {Utf8ToWide(f[1]), Code(f[2]), Code(f[3]), Num(f[4])};
                break;
            case 'V':
                if (f.size() >= 3) t.verts[code] = {Utf8ToWide(f[1]), Num(f[2])};
                break;
            }
        }
    });
    return t;
}

// Datums WGS 84 holds within about a metre (the realisations of WGS 84, ITRF-based frames): no shift for them.
bool Wgs84Like(uint32_t datum)
{
    switch (datum) {
    case 6326: case 6258: case 6269: case 6737: case 6283: case 1168: case 6612: case 1128: case 6674: case 6167:
    case 1043: case 6619: case 6640: case 6659: case 6661: case 6747: case 6758: case 6759: case 6761: case 6762:
    case 6763: case 6764: case 6765: case 1116: case 1117: case 1118: case 1165: case 1166: case 1167:
        return true;
    default:
        return false;
    }
}

}  // namespace

double Crs::Param(uint16_t code, double fallback) const
{
    for (const auto& p : params)
        if (p.first == code) return p.second;
    return fallback;
}

bool Crs::HasParam(uint16_t code) const
{
    for (const auto& p : params)
        if (p.first == code) return true;
    return false;
}

void Crs::SetParam(uint16_t code, double v)
{
    for (auto& p : params)
        if (p.first == code) {
            p.second = v;
            return;
        }
    params.emplace_back(code, v);
}

bool EllipsoidFromEpsg(uint32_t code, Crs& out)
{
    const Table& t = Epsg();
    const auto it = t.ells.find(code);
    if (it == t.ells.end()) return false;
    out.ellipsoidEpsg = code;
    out.ellipsoidName = it->second.name;
    out.a = it->second.a;
    out.invf = it->second.invf;
    return true;
}

bool DatumFromEpsg(uint32_t code, Crs& out)
{
    const Table& t = Epsg();
    const auto it = t.datums.find(code);
    if (it == t.datums.end()) return false;
    out.datumEpsg = code;
    out.datumName = it->second.name;
    PrimeMeridianFromEpsg(it->second.pm, out);
    out.wgs84 = Wgs84Like(code);
    return EllipsoidFromEpsg(it->second.ell, out);
}

bool PrimeMeridianFromEpsg(uint32_t code, Crs& out)
{
    const Table& t = Epsg();
    const auto it = t.pms.find(code);
    if (it == t.pms.end()) return false;
    out.pm = it->second.lon;
    out.pmName = it->second.name;
    return true;
}

bool GeogFromEpsg(uint32_t code, Crs& out)
{
    const Table& t = Epsg();
    const auto it = t.geogs.find(code);
    if (it == t.geogs.end()) return false;
    out.geogEpsg = code;
    out.geogName = it->second.name;
    out.angularUnit = 1;
    out.angularUnitName = L"degree";
    return DatumFromEpsg(it->second.datum, out);
}

bool ConversionFromEpsg(uint32_t code, Crs& out)
{
    const Table& t = Epsg();
    const auto it = t.convs.find(code);
    if (it == t.convs.end()) return false;
    out.conversionEpsg = code;
    out.conversionName = it->second.name;
    out.method = it->second.method;
    out.methodName = MethodName(out.method);
    out.params = it->second.params;
    return true;
}

bool CrsFromEpsg(uint32_t code, Crs& out)
{
    const Table& t = Epsg();
    if (const auto it = t.projs.find(code); it != t.projs.end()) {
        if (!GeogFromEpsg(it->second.geog, out) || !ConversionFromEpsg(it->second.conv, out)) return false;
        out.kind = Crs::Kind::Projected;
        out.epsg = code;
        out.name = it->second.name;
        out.linearUnit = it->second.unit;
        out.linearUnitName = it->second.unit == 1 ? L"metre" : out.linearUnitName;
        if (it->second.unit != 1)
            for (const auto& u : t.units)
                if (!u.second.angle && std::abs(u.second.factor - it->second.unit) < 1e-12) {
                    out.linearUnitName = u.second.name;
                    break;
                }
        return true;
    }
    if (const auto it = t.geogs.find(code); it != t.geogs.end()) {
        if (!GeogFromEpsg(code, out)) return false;
        out.kind = Crs::Kind::Geographic;
        out.epsg = code;
        out.name = it->second.name;
        out.method = 0;
        return true;
    }
    return false;
}

bool VerticalFromEpsg(uint32_t code, Crs& out)
{
    const Table& t = Epsg();
    const auto it = t.verts.find(code);
    if (it == t.verts.end()) return false;
    out.vertEpsg = code;
    out.vertName = it->second.name;
    out.vertUnit = it->second.unit;
    out.vertUnitName = it->second.unit == 1 ? L"metre" : L"";
    if (it->second.unit != 1)
        for (const auto& u : t.units)
            if (!u.second.angle && std::abs(u.second.factor - it->second.unit) < 1e-12) {
                out.vertUnitName = u.second.name;
                break;
            }
    return true;
}

bool UnitFromEpsg(uint32_t code, double& factor, bool& angle, std::wstring& name, bool* dms)
{
    const Table& t = Epsg();
    const auto it = t.units.find(code);
    if (it == t.units.end()) return false;
    factor = it->second.factor;
    angle = it->second.angle;
    name = it->second.name;
    if (dms) *dms = it->second.dms;
    return true;
}

bool HelmertFromEpsg(uint32_t geog, double lon, double lat, double h[7], double& accuracy)
{
    const Table& t = Epsg();
    const auto [from, to] = t.helms.equal_range(geog);
    const Table::Helm* best = nullptr;
    for (auto it = from; it != to; ++it) {
        const Table::Helm& c = it->second;
        const bool inLat = lat >= c.box[0] - 1e-9 && lat <= c.box[2] + 1e-9;
        // (a box across the antimeridian has its west above its east)
        const bool inLon = c.box[1] <= c.box[3] ? lon >= c.box[1] - 1e-9 && lon <= c.box[3] + 1e-9
                                                : lon >= c.box[1] - 1e-9 || lon <= c.box[3] + 1e-9;
        if (!inLat || !inLon) continue;
        if (!best || c.acc < best->acc) best = &c;
    }
    if (!best) return false;
    std::copy(best->h, best->h + 7, h);
    accuracy = best->acc >= 999 ? 0 : best->acc;
    return true;
}

std::wstring MethodName(uint32_t method)
{
    using namespace geomethod;
    switch (method) {
    case TransverseMercator: case TransverseMercator3D: return L"Transverse Mercator";
    case TransverseMercatorSouth: return L"Transverse Mercator (South Orientated)";
    case Lcc1SP: return L"Lambert Conic Conformal (1SP)";
    case Lcc2SP: return L"Lambert Conic Conformal (2SP)";
    case Lcc2SPBelgium: return L"Lambert Conic Conformal (2SP Belgium)";
    case Lcc1SPB: return L"Lambert Conic Conformal (1SP variant B)";
    case Lcc2SPMichigan: return L"Lambert Conic Conformal (2SP Michigan)";
    case LccWest: return L"Lambert Conic Conformal (West Orientated)";
    case Albers: return L"Albers Equal Area";
    case MercatorA: return L"Mercator (variant A)";
    case MercatorB: return L"Mercator (variant B)";
    case PseudoMercator: return L"Popular Visualisation Pseudo Mercator";
    case MercatorSpherical: return L"Mercator (Spherical)";
    case PolarStereoA: return L"Polar Stereographic (variant A)";
    case PolarStereoB: return L"Polar Stereographic (variant B)";
    case ObliqueStereo: return L"Oblique Stereographic";
    case Laea: return L"Lambert Azimuthal Equal Area";
    case LaeaSpherical: return L"Lambert Azimuthal Equal Area (Spherical)";
    case Cassini: return L"Cassini-Soldner";
    case HotineA: return L"Hotine Oblique Mercator (variant A)";
    case HotineB: return L"Hotine Oblique Mercator (variant B)";
    case EquidistantCylindrical: case Equirectangular: case EquirectangularOld: return L"Equidistant Cylindrical";
    case EquidistantCylindricalSpherical: return L"Equidistant Cylindrical (Spherical)";
    case Lcea: return L"Lambert Cylindrical Equal Area";
    case LceaSpherical: return L"Lambert Cylindrical Equal Area (Spherical)";
    case Polyconic: return L"American Polyconic";
    case AzimuthalEquidistant: return L"Azimuthal Equidistant";
    case EqualEarth: return L"Equal Earth";
    case Sinusoidal: return L"Sinusoidal";
    case Miller: return L"Miller Cylindrical";
    case Robinson: return L"Robinson";
    case VanDerGrinten: return L"Van der Grinten";
    case Stereographic: return L"Stereographic";
    case EquidistantConic: return L"Equidistant Conic";
    case Orthographic: return L"Orthographic";
    default: return {};
    }
}

std::string EpsgTableVersion() { return kEpsgVersion; }

// ---------------------------------------------------------------------------------------------- the projections
namespace {

// Latitudes on an ellipsoid of eccentricity e (e2 = e * e), as PROJ and Karney's "Transverse Mercator with an
// accuracy of a few nanometers" compute them.
// e * atanh(e * x), the sphere's 0 when e is 0
double EAtanh(double x, double e) { return e > 0 ? e * std::atanh(e * x) : 0; }

// tan of the conformal latitude, from tan of the latitude
double Taupf(double tau, double e)
{
    if (!std::isfinite(tau)) return tau;
    const double tau1 = std::hypot(1.0, tau);
    const double sig = std::sinh(EAtanh(tau / tau1, e));
    return std::hypot(1.0, sig) * tau - sig * tau1;
}

// its inverse (Newton, as GeographicLib's Math::tauf)
double Tauf(double taup, double e)
{
    if (!std::isfinite(taup)) return taup;
    const double e2m = 1 - e * e;
    double tau = std::abs(taup) > 70 ? taup * std::exp(EAtanh(1, e)) : taup / e2m;
    const double stol = 1e-15 * std::max(1.0, std::abs(taup));
    for (int i = 0; i < 8; ++i) {
        const double taupa = Taupf(tau, e);
        const double dtau = (taup - taupa) * (1 + e2m * tau * tau) / (e2m * std::hypot(1.0, tau) * std::hypot(1.0, taupa));
        tau += dtau;
        if (!(std::abs(dtau) >= stol)) break;
    }
    return tau;
}

// PROJ's pj_tsfn: tan(pi/4 - phi/2) / ((1 - e sin phi) / (1 + e sin phi))^(e/2), exp of minus the isometric latitude
double Tsfn(double phi, double e)
{
    if (phi >= kHalfPi) return 0;
    if (phi <= -kHalfPi) return HUGE_VAL;
    return std::exp(-(std::asinh(std::tan(phi)) - EAtanh(std::sin(phi), e)));
}

// pj_phi2: the latitude whose tsfn is ts
double Phi2(double ts, double e) { return std::atan(Tauf(std::sinh(-std::log(ts)), e)); }

// pj_msfn: cos phi / sqrt(1 - e2 sin^2 phi)
double Msfn(double sinphi, double cosphi, double e2) { return cosphi / std::sqrt(1 - e2 * sinphi * sinphi); }

// pj_qsfn: the authalic q of sin phi
double Qsfn(double sinphi, double e)
{
    const double e2 = e * e;
    if (e < 1e-7) return 2 * sinphi;
    return (1 - e2) * (sinphi / (1 - e2 * sinphi * sinphi) + std::atanh(e * sinphi) / e);
}

// the latitude whose q is q (Newton; the poles where q reaches qp)
double PhiFromQ(double q, double e)
{
    const double e2 = e * e;
    const double qp = Qsfn(1, e);
    if (std::abs(q) >= qp) return q < 0 ? -kHalfPi : kHalfPi;
    double phi = std::asin(std::clamp(q / qp, -1.0, 1.0));
    for (int i = 0; i < 20; ++i) {
        const double s = std::sin(phi), c = std::cos(phi);
        if (std::abs(c) < 1e-15) break;
        const double w = 1 - e2 * s * s;
        const double d = (q - Qsfn(s, e)) * w * w / (2 * (1 - e2) * c);
        phi += d;
        if (std::abs(d) < 1e-15) break;
    }
    return std::clamp(phi, -kHalfPi, kHalfPi);
}

// Krüger's series to sixth order in n (Karney 2011): the transverse Mercator's, the meridian arc
struct Kruger {
    double a1 = 1;             // the rectifying radius, a = 1
    double alp[7] = {}, bet[7] = {};
    double e = 0;
    void Init(double f)
    {
        const double n = f / (2 - f), n2 = n * n, n3 = n2 * n, n4 = n3 * n, n5 = n4 * n, n6 = n5 * n;
        e = std::sqrt(f * (2 - f));
        a1 = (1 + n2 / 4 + n4 / 64 + n6 / 256) / (1 + n);
        alp[1] = n / 2 - 2 * n2 / 3 + 5 * n3 / 16 + 41 * n4 / 180 - 127 * n5 / 288 + 7891 * n6 / 37800;
        alp[2] = 13 * n2 / 48 - 3 * n3 / 5 + 557 * n4 / 1440 + 281 * n5 / 630 - 1983433 * n6 / 1935360;
        alp[3] = 61 * n3 / 240 - 103 * n4 / 140 + 15061 * n5 / 26880 + 167603 * n6 / 181440;
        alp[4] = 49561 * n4 / 161280 - 179 * n5 / 168 + 6601661 * n6 / 7257600;
        alp[5] = 34729 * n5 / 80640 - 3418889 * n6 / 1995840;
        alp[6] = 212378941 * n6 / 319334400;
        bet[1] = n / 2 - 2 * n2 / 3 + 37 * n3 / 96 - n4 / 360 - 81 * n5 / 512 + 96199 * n6 / 604800;
        bet[2] = n2 / 48 + n3 / 15 - 437 * n4 / 1440 + 46 * n5 / 105 - 1118711 * n6 / 3870720;
        bet[3] = 17 * n3 / 480 - 37 * n4 / 840 - 209 * n5 / 4480 + 5569 * n6 / 90720;
        bet[4] = 4397 * n4 / 161280 - 11 * n5 / 504 - 830251 * n6 / 7257600;
        bet[5] = 4583 * n5 / 161280 - 108847 * n6 / 3991680;
        bet[6] = 20648693 * n6 / 638668800;
    }
    // the conformal latitude's xi' and eta' of (lam, phi) on to the transverse Mercator's (xi, eta)
    void Forward(double lam, double phi, double& xi, double& eta) const
    {
        double xip, etap;
        if (std::abs(phi) >= kHalfPi) {
            xip = phi > 0 ? kHalfPi : -kHalfPi;
            etap = 0;
        } else {
            const double taup = Taupf(std::tan(phi), e);
            const double cl = std::cos(lam);
            xip = std::atan2(taup, cl);
            etap = std::asinh(std::sin(lam) / std::hypot(taup, cl));
        }
        xi = xip;
        eta = etap;
        for (int j = 1; j <= 6; ++j) {
            xi += alp[j] * std::sin(2 * j * xip) * std::cosh(2 * j * etap);
            eta += alp[j] * std::cos(2 * j * xip) * std::sinh(2 * j * etap);
        }
    }
    void Inverse(double xi, double eta, double& lam, double& phi) const
    {
        double xip = xi, etap = eta;
        for (int j = 1; j <= 6; ++j) {
            xip -= bet[j] * std::sin(2 * j * xi) * std::cosh(2 * j * eta);
            etap -= bet[j] * std::cos(2 * j * xi) * std::sinh(2 * j * eta);
        }
        const double s = std::sinh(etap), c = std::cos(xip);
        const double r = std::hypot(s, c);
        if (r > 0) {
            lam = std::atan2(s, c);
            phi = std::atan(Tauf(std::sin(xip) / r, e));
        } else {
            lam = 0;
            phi = xip > 0 ? kHalfPi : -kHalfPi;
        }
    }
    // the meridian arc from the equator to phi, and the latitude at an arc
    double Arc(double phi) const
    {
        double xi, eta;
        Forward(0, phi, xi, eta);
        return a1 * xi;
    }
    double Footpoint(double m) const
    {
        double lam, phi;
        Inverse(m / a1, 0, lam, phi);
        return phi;
    }
};

// Vincenty's geodesic on an ellipsoid (a, f): the inverse problem (false when it does not converge, for points
// nearly opposite each other) and the direct one. Radians, metres.
bool VincentyInverse(double a, double f, double phi1, double lam1, double phi2, double lam2, double& s, double& az1, double& az2)
{
    const double b = a * (1 - f);
    const double L = lam2 - lam1;
    const double u1 = std::atan((1 - f) * std::tan(phi1)), u2 = std::atan((1 - f) * std::tan(phi2));
    const double su1 = std::sin(u1), cu1 = std::cos(u1), su2 = std::sin(u2), cu2 = std::cos(u2);
    double lambda = L, sinSigma = 0, cosSigma = 1, sigma = 0, cos2Alpha = 1, cos2SigmaM = 0, sinLambda = 0, cosLambda = 1;
    int iter = 0;
    for (;; ++iter) {
        sinLambda = std::sin(lambda);
        cosLambda = std::cos(lambda);
        sinSigma = std::hypot(cu2 * sinLambda, cu1 * su2 - su1 * cu2 * cosLambda);
        if (sinSigma == 0) {
            s = az1 = az2 = 0;
            return true;
        }
        cosSigma = su1 * su2 + cu1 * cu2 * cosLambda;
        sigma = std::atan2(sinSigma, cosSigma);
        const double sinAlpha = cu1 * cu2 * sinLambda / sinSigma;
        cos2Alpha = 1 - sinAlpha * sinAlpha;
        cos2SigmaM = cos2Alpha != 0 ? cosSigma - 2 * su1 * su2 / cos2Alpha : 0;
        const double C = f / 16 * cos2Alpha * (4 + f * (4 - 3 * cos2Alpha));
        const double prev = lambda;
        lambda = L + (1 - C) * f * sinAlpha * (sigma + C * sinSigma * (cos2SigmaM + C * cosSigma * (-1 + 2 * cos2SigmaM * cos2SigmaM)));
        if (std::abs(lambda - prev) < 1e-13) break;
        if (iter > 200 || std::abs(lambda) > kPi * 1.0000001) return false;
    }
    const double uSq = cos2Alpha * (a * a - b * b) / (b * b);
    const double A = 1 + uSq / 16384 * (4096 + uSq * (-768 + uSq * (320 - 175 * uSq)));
    const double B = uSq / 1024 * (256 + uSq * (-128 + uSq * (74 - 47 * uSq)));
    const double ds = B * sinSigma * (cos2SigmaM + B / 4 * (cosSigma * (-1 + 2 * cos2SigmaM * cos2SigmaM) -
                                                            B / 6 * cos2SigmaM * (-3 + 4 * sinSigma * sinSigma) * (-3 + 4 * cos2SigmaM * cos2SigmaM)));
    s = b * A * (sigma - ds);
    az1 = std::atan2(cu2 * sinLambda, cu1 * su2 - su1 * cu2 * cosLambda);
    az2 = std::atan2(cu1 * sinLambda, -su1 * cu2 + cu1 * su2 * cosLambda);
    return true;
}

void VincentyDirect(double a, double f, double phi1, double lam1, double az1, double s, double& phi2, double& lam2)
{
    const double b = a * (1 - f);
    const double sa1 = std::sin(az1), ca1 = std::cos(az1);
    const double tu1 = (1 - f) * std::tan(phi1), cu1 = 1 / std::sqrt(1 + tu1 * tu1), su1 = tu1 * cu1;
    const double sigma1 = std::atan2(tu1, ca1);
    const double sinAlpha = cu1 * sa1, cos2Alpha = 1 - sinAlpha * sinAlpha;
    const double uSq = cos2Alpha * (a * a - b * b) / (b * b);
    const double A = 1 + uSq / 16384 * (4096 + uSq * (-768 + uSq * (320 - 175 * uSq)));
    const double B = uSq / 1024 * (256 + uSq * (-128 + uSq * (74 - 47 * uSq)));
    double sigma = s / (b * A), cos2SigmaM = 0, sinSigma = 0, cosSigma = 1;
    for (int i = 0; i < 200; ++i) {
        cos2SigmaM = std::cos(2 * sigma1 + sigma);
        sinSigma = std::sin(sigma);
        cosSigma = std::cos(sigma);
        const double ds = B * sinSigma * (cos2SigmaM + B / 4 * (cosSigma * (-1 + 2 * cos2SigmaM * cos2SigmaM) -
                                                                B / 6 * cos2SigmaM * (-3 + 4 * sinSigma * sinSigma) * (-3 + 4 * cos2SigmaM * cos2SigmaM)));
        const double prev = sigma;
        sigma = s / (b * A) + ds;
        if (std::abs(sigma - prev) < 1e-13) break;
    }
    sinSigma = std::sin(sigma);
    cosSigma = std::cos(sigma);
    cos2SigmaM = std::cos(2 * sigma1 + sigma);
    const double tmp = su1 * sinSigma - cu1 * cosSigma * ca1;
    phi2 = std::atan2(su1 * cosSigma + cu1 * sinSigma * ca1, (1 - f) * std::hypot(sinAlpha, tmp));
    const double lambda = std::atan2(sinSigma * sa1, cu1 * cosSigma - su1 * sinSigma * ca1);
    const double C = f / 16 * cos2Alpha * (4 + f * (4 - 3 * cos2Alpha));
    const double L = lambda - (1 - C) * f * sinAlpha * (sigma + C * sinSigma * (cos2SigmaM + C * cosSigma * (-1 + 2 * cos2SigmaM * cos2SigmaM)));
    lam2 = lam1 + L;
}

double Wrap(double lam)  // to [-pi, pi]
{
    if (lam >= -kPi && lam <= kPi) return lam;
    lam = std::fmod(lam + kPi, 2 * kPi);
    if (lam < 0) lam += 2 * kPi;
    return lam - kPi;
}

}  // namespace

struct GeoProjection::Impl {
    Crs crs;
    enum class M : uint8_t {
        None, Geog, Tm, Lcc, Albers, Merc, PolarStereo, ObliqueStereo, Laea, Cassini, Hotine, Eqc, Cea, Poly, Aeqd,
        EqualEarth, Sinu, Miller, Eqdc, Ortho, Stere, Robin, VanDerGrinten,
    };
    M m = M::None;
    // the ellipsoid (a in metres; the sums are on a = 1), the origin, the false easting and northing (metres)
    double a = 1, f = 0, es = 0, e = 0, k0 = 1, lam0 = 0, phi0 = 0, x0 = 0, y0 = 0;
    double unit = 1;   // metres in a map unit
    bool flipX = false, flipY = false;  // south or west orientated: the axes run the other way
    Kruger kr;
    // per projection
    double n = 0, c = 0, rho0 = 0, ml0 = 0;               // the conics, the arcs at the origin
    bool north = true;                                     // polar aspects
    double akm1 = 0;                                       // polar stereographic
    double gC = 0, gK = 0, gRatexp = 0, phic0 = 0, sinc0 = 0, cosc0 = 0, r2 = 0;  // oblique stereographic (Gauss)
    enum { NPole, SPole, Equit, Obliq } mode = Obliq;      // azimuthals
    double qp = 0, rq = 0, sinb1 = 0, cosb1 = 0, dd = 1, xmf = 1, ymf = 1;  // LAEA
    double hA = 0, hB = 0, hE = 0, singam = 0, cosgam = 0, sinrot = 0, cosrot = 1, u0 = 0, arb = 0, bra = 0, rb = 0;  // Hotine
    double rc = 1;                                         // equidistant cylindrical
    double rqda = 1;                                       // Equal Earth
    double mp = 0;                                         // azimuthal equidistant: the arc to the pole
    double sinph0 = 0, cosph0 = 1, nu0 = 1;                // orthographic
    double sinX1 = 0, cosX1 = 1;                           // stereographic: the conformal latitude of the origin

    bool Setup();
    bool Fwd(double lam, double phi, double& x, double& y) const;
    bool Inv(double x, double y, double& lam, double& phi) const;
    bool Newton(double x, double y, double& lam, double& phi) const;  // Inv's last steps: Fwd turned round
};

// Newton's steps from lam, phi to the point Fwd takes to x, y (for the inverses without a closed form)
bool GeoProjection::Impl::Newton(double x, double y, double& lam, double& phi) const
{
    for (int i = 0; i < 12; ++i) {
        double fx, fy, ax, ay, bx, by;
        constexpr double h = 1e-7;
        if (!Fwd(lam, phi, fx, fy)) return false;
        const double ex = x - fx, ey = y - fy;
        if (std::abs(ex) < 1e-14 && std::abs(ey) < 1e-14) return true;
        const double hp = phi > 0 ? -h : h;  // (away from the pole)
        if (!Fwd(lam + h, phi, ax, ay) || !Fwd(lam, phi + hp, bx, by)) return false;
        const double j11 = (ax - fx) / h, j21 = (ay - fy) / h, j12 = (bx - fx) / hp, j22 = (by - fy) / hp;
        const double det = j11 * j22 - j12 * j21;
        if (det == 0) return false;
        lam += (j22 * ex - j12 * ey) / det;
        phi = std::clamp(phi + (j11 * ey - j21 * ex) / det, -kHalfPi, kHalfPi);
    }
    return true;
}

namespace {

// Robinson's table, by 5 degrees of latitude (as PROJ's robin.cpp has it, in single precision): the parallels' length
// and place, each a cubic in the degrees past its node
struct RobinCoefs {
    float c0, c1, c2, c3;
};
const RobinCoefs kRobinX[] = {
    {1.0f, 2.2199e-17f, -7.15515e-05f, 3.1103e-06f}, {0.9986f, -0.000482243f, -2.4897e-05f, -1.3309e-06f},
    {0.9954f, -0.00083103f, -4.48605e-05f, -9.86701e-07f}, {0.99f, -0.00135364f, -5.9661e-05f, 3.6777e-06f},
    {0.9822f, -0.00167442f, -4.49547e-06f, -5.72411e-06f}, {0.973f, -0.00214868f, -9.03571e-05f, 1.8736e-08f},
    {0.96f, -0.00305085f, -9.00761e-05f, 1.64917e-06f}, {0.9427f, -0.00382792f, -6.53386e-05f, -2.6154e-06f},
    {0.9216f, -0.00467746f, -0.00010457f, 4.81243e-06f}, {0.8962f, -0.00536223f, -3.23831e-05f, -5.43432e-06f},
    {0.8679f, -0.00609363f, -0.000113898f, 3.32484e-06f}, {0.835f, -0.00698325f, -6.40253e-05f, 9.34959e-07f},
    {0.7986f, -0.00755338f, -5.00009e-05f, 9.35324e-07f}, {0.7597f, -0.00798324f, -3.5971e-05f, -2.27626e-06f},
    {0.7186f, -0.00851367f, -7.01149e-05f, -8.6303e-06f}, {0.6732f, -0.00986209f, -0.000199569f, 1.91974e-05f},
    {0.6213f, -0.010418f, 8.83923e-05f, 6.24051e-06f}, {0.5722f, -0.00906601f, 0.000182f, 6.24051e-06f},
    {0.5322f, -0.00677797f, 0.000275608f, 6.24051e-06f}};
const RobinCoefs kRobinY[] = {
    {-5.20417e-18f, 0.0124f, 1.21431e-18f, -8.45284e-11f}, {0.062f, 0.0124f, -1.26793e-09f, 4.22642e-10f},
    {0.124f, 0.0124f, 5.07171e-09f, -1.60604e-09f}, {0.186f, 0.0123999f, -1.90189e-08f, 6.00152e-09f},
    {0.248f, 0.0124002f, 7.10039e-08f, -2.24e-08f}, {0.31f, 0.0123992f, -2.64997e-07f, 8.35986e-08f},
    {0.372f, 0.0124029f, 9.88983e-07f, -3.11994e-07f}, {0.434f, 0.0123893f, -3.69093e-06f, -4.35621e-07f},
    {0.4958f, 0.0123198f, -1.02252e-05f, -3.45523e-07f}, {0.5571f, 0.0121916f, -1.54081e-05f, -5.82288e-07f},
    {0.6176f, 0.0119938f, -2.41424e-05f, -5.25327e-07f}, {0.6769f, 0.011713f, -3.20223e-05f, -5.16405e-07f},
    {0.7346f, 0.0113541f, -3.97684e-05f, -6.09052e-07f}, {0.7903f, 0.0109107f, -4.89042e-05f, -1.04739e-06f},
    {0.8435f, 0.0103431f, -6.4615e-05f, -1.40374e-09f}, {0.8936f, 0.00969686f, -6.4636e-05f, -8.547e-06f},
    {0.9394f, 0.00840947f, -0.000192841f, -4.2106e-06f}, {0.9761f, 0.00616527f, -0.000256f, -4.2106e-06f},
    {1.0f, 0.00328947f, -0.000319159f, -4.2106e-06f}};
constexpr int kRobinNodes = 18;
constexpr double kRobinFx = 0.8487, kRobinFy = 1.3523;
double RobinV(const RobinCoefs& c, double z) { return c.c0 + z * (c.c1 + z * (c.c2 + z * c.c3)); }
double RobinDV(const RobinCoefs& c, double z) { return c.c1 + 2 * z * c.c2 + z * z * 3 * c.c3; }

// The radius of the sphere of the ellipsoid's area, on a = 1, as PROJ's +R_A has it (a series in e²)
double AuthalicRadius(double es)
{
    return 1 - es * (1.0 / 6 + es * (17.0 / 360 + es * 67.0 / 3024));
}

// The stereographic's conformal latitude (PROJ's ssfn_)
double Ssfn(double phi, double sinphi, double e)
{
    sinphi *= e;
    return std::tan(0.5 * (kHalfPi + phi)) * std::pow((1 - sinphi) / (1 + sinphi), 0.5 * e);
}

}  // namespace

bool GeoProjection::Impl::Setup()
{
    using namespace geomethod;
    if (crs.kind == Crs::Kind::Geographic) {
        m = M::Geog;
        return true;
    }
    if (crs.kind != Crs::Kind::Projected || !crs.HasEllipsoid()) return false;
    a = crs.a;
    f = crs.invf > 0 ? 1 / crs.invf : 0;
    es = f * (2 - f);
    e = std::sqrt(es);
    unit = crs.linearUnit > 0 ? crs.linearUnit : 1;
    kr.Init(f);
    const auto P = [&](uint16_t code, double fallback = 0) { return crs.Param(code, fallback); };
    const auto Rad = [&](uint16_t code, double fallback = 0) { return crs.Param(code, fallback) * kDeg; };
    const uint32_t method = crs.method;
    switch (method) {
    case TransverseMercator: case TransverseMercator3D: case TransverseMercatorSouth:
        m = M::Tm;
        phi0 = Rad(8801), lam0 = Rad(8802), k0 = P(8805, 1), x0 = P(8806), y0 = P(8807);
        flipX = flipY = method == TransverseMercatorSouth;
        ml0 = kr.Arc(phi0);
        return true;
    case Lcc1SP: case Lcc2SP: case Lcc2SPBelgium: case Lcc1SPB: case Lcc2SPMichigan: case LccWest: {
        m = M::Lcc;
        double phi1, phi2;
        if (method == Lcc1SP || method == LccWest) {
            phi0 = phi1 = phi2 = Rad(8801), lam0 = Rad(8802), k0 = P(8805, 1), x0 = P(8806), y0 = P(8807);
        } else if (method == Lcc1SPB) {
            phi1 = phi2 = Rad(8801), k0 = P(8805, 1), phi0 = Rad(8821), lam0 = Rad(8822), x0 = P(8826), y0 = P(8827);
        } else {
            phi0 = Rad(8821), lam0 = Rad(8822), phi1 = Rad(8823), phi2 = Rad(8824), x0 = P(8826), y0 = P(8827);
            if (method == Lcc2SPMichigan) a *= P(1038, 1);
        }
        flipX = method == LccWest;
        if (std::abs(phi1 + phi2) < 1e-10) return false;
        double sinphi = std::sin(phi1);
        n = sinphi;
        const double m1 = Msfn(sinphi, std::cos(phi1), es), ml1 = Tsfn(phi1, e);
        if (std::abs(phi1 - phi2) >= 1e-10) {
            sinphi = std::sin(phi2);
            n = std::log(m1 / Msfn(sinphi, std::cos(phi2), es)) / std::log(ml1 / Tsfn(phi2, e));
        }
        c = rho0 = m1 * std::pow(ml1, -n) / n;
        rho0 *= std::abs(std::abs(phi0) - kHalfPi) < 1e-10 ? 0 : std::pow(Tsfn(phi0, e), n);
        if (method == Lcc2SPBelgium) lam0 += 29.2985 * kArcSec / n;
        return true;
    }
    case Albers: {
        m = M::Albers;
        phi0 = Rad(8821), lam0 = Rad(8822), x0 = P(8826), y0 = P(8827);
        const double phi1 = Rad(8823), phi2 = Rad(8824);
        if (std::abs(phi1 + phi2) < 1e-10) return false;
        double sinphi = std::sin(phi1), cosphi = std::cos(phi1);
        n = sinphi;
        const double m1 = Msfn(sinphi, cosphi, es), ml1 = Qsfn(sinphi, e);
        if (std::abs(phi1 - phi2) >= 1e-10) {
            sinphi = std::sin(phi2), cosphi = std::cos(phi2);
            const double m2 = Msfn(sinphi, cosphi, es), ml2 = Qsfn(sinphi, e);
            n = (m1 * m1 - m2 * m2) / (ml2 - ml1);
        }
        c = m1 * m1 + n * ml1;
        dd = 1 / n;
        rho0 = dd * std::sqrt(std::max(0.0, c - n * Qsfn(std::sin(phi0), e)));
        return true;
    }
    case MercatorA: case MercatorB: case PseudoMercator: case MercatorSpherical:
        m = M::Merc;
        lam0 = Rad(8802), x0 = P(8806), y0 = P(8807);
        if (method == MercatorB || (method == MercatorA && P(8801) != 0)) {
            // (variant A with a latitude of origin: PROJ takes that latitude as the standard parallel)
            const double ts = method == MercatorB ? Rad(8823) : Rad(8801);
            k0 = Msfn(std::sin(ts), std::cos(ts), es);
        } else k0 = P(8805, 1);
        if (method == PseudoMercator || method == MercatorSpherical) es = e = 0;  // spherical, on the semi-major axis
        return true;
    case PolarStereoA: case PolarStereoB: {
        m = M::PolarStereo;
        double ts;
        if (method == PolarStereoA) {
            phi0 = Rad(8801), lam0 = Rad(8802), k0 = P(8805, 1), x0 = P(8806), y0 = P(8807);
            north = phi0 > 0;
            ts = kHalfPi;
        } else {
            ts = Rad(8832), lam0 = Rad(8833), x0 = P(8806), y0 = P(8807);
            north = ts > 0;
            ts = std::abs(ts);
        }
        if (std::abs(ts - kHalfPi) < 1e-10)
            akm1 = 2 * k0 / std::sqrt(std::pow(1 + e, 1 + e) * std::pow(1 - e, 1 - e));
        else {
            const double t = std::sin(ts);
            akm1 = std::cos(ts) / Tsfn(ts, e) / std::sqrt(1 - es * t * t);
        }
        return true;
    }
    case ObliqueStereo: {
        m = M::ObliqueStereo;
        phi0 = Rad(8801), lam0 = Rad(8802), k0 = P(8805, 1), x0 = P(8806), y0 = P(8807);
        // pj_gauss_ini: the conformal sphere of the origin
        const double sphi = std::sin(phi0), cphi2 = std::cos(phi0) * std::cos(phi0);
        const double rcRadius = std::sqrt(1 - es) / (1 - es * sphi * sphi);
        gC = std::sqrt(1 + es * cphi2 * cphi2 / (1 - es));
        phic0 = std::asin(sphi / gC);
        gRatexp = 0.5 * gC * e;
        gK = std::tan(0.5 * phic0 + kQuarterPi) /
             (std::pow(std::tan(0.5 * phi0 + kQuarterPi), gC) * std::pow((1 - e * sphi) / (1 + e * sphi), gRatexp));
        sinc0 = std::sin(phic0), cosc0 = std::cos(phic0);
        r2 = 2 * rcRadius;
        return true;
    }
    case Laea: case LaeaSpherical: {
        m = M::Laea;
        phi0 = Rad(8801), lam0 = Rad(8802), x0 = P(8806), y0 = P(8807);
        if (method == LaeaSpherical) es = e = 0;
        const double t = std::abs(phi0);
        mode = std::abs(t - kHalfPi) < 1e-10 ? (phi0 < 0 ? SPole : NPole) : t < 1e-10 ? Equit : Obliq;
        qp = Qsfn(1, e);
        rq = std::sqrt(0.5 * qp);
        if (mode == Equit) {
            dd = 1 / rq, xmf = 1, ymf = 0.5 * qp;
        } else if (mode == Obliq) {
            const double sinphi = std::sin(phi0);
            sinb1 = Qsfn(sinphi, e) / qp;
            cosb1 = std::sqrt(1 - sinb1 * sinb1);
            dd = std::cos(phi0) / (std::sqrt(1 - es * sinphi * sinphi) * rq * cosb1);
            xmf = rq * dd;
            ymf = rq / dd;
        }
        return true;
    }
    case Cassini:
        m = M::Cassini;
        phi0 = Rad(8801), lam0 = Rad(8802), x0 = P(8806), y0 = P(8807);
        ml0 = kr.Arc(phi0);
        return true;
    case HotineA: case HotineB: {
        m = M::Hotine;
        phi0 = Rad(8811);
        const double lamc = Rad(8812), alpha = Rad(8813), gamma = Rad(8814, crs.Param(8813));
        k0 = P(8815, 1);
        if (method == HotineA) x0 = P(8806), y0 = P(8807);
        else x0 = P(8816), y0 = P(8817);
        const double sinph0 = std::sin(phi0), cosph0 = std::cos(phi0);
        const double con = 1 - es * sinph0 * sinph0;
        double D, F;
        if (std::abs(phi0) > 1e-10) {
            hB = std::sqrt(1 + es * cosph0 * cosph0 * cosph0 * cosph0 / (1 - es));
            hA = hB * k0 * std::sqrt(1 - es) / con;
            D = hB * std::sqrt(1 - es) / (cosph0 * std::sqrt(con));
            F = D * D - 1;
            F = F <= 0 ? 0 : (phi0 < 0 ? -std::sqrt(F) : std::sqrt(F));
            F += D;
            hE = F * std::pow(Tsfn(phi0, e), hB);
        } else {
            hB = 1 / std::sqrt(1 - es);
            hA = k0;
            hE = D = F = 1;
        }
        const double gamma0 = std::asin(std::clamp(std::sin(alpha) / D, -1.0, 1.0));
        lam0 = lamc - std::asin(std::clamp(0.5 * (F - 1 / F) * std::tan(gamma0), -1.0, 1.0)) / hB;
        singam = std::sin(gamma0), cosgam = std::cos(gamma0);
        sinrot = std::sin(gamma), cosrot = std::cos(gamma);
        rb = 1 / hB;
        arb = hA * rb;
        bra = 1 / arb;
        if (method == HotineA) u0 = 0;
        else {
            u0 = std::abs(arb * std::atan(std::sqrt(std::max(0.0, D * D - 1)) / std::cos(alpha)));
            if (phi0 < 0) u0 = -u0;
        }
        return true;
    }
    case EquidistantCylindrical: case EquidistantCylindricalSpherical: case Equirectangular: case EquirectangularOld:
    {   // on the ellipsoid, the meridian's arc (as PROJ 9 runs every variant, the spherical ones too)
        m = M::Eqc;
        phi0 = Rad(8801), lam0 = Rad(8802), x0 = P(8806), y0 = P(8807);
        const double ts = Rad(8823), s = std::sin(ts);
        rc = std::cos(ts) / std::sqrt(1 - es * s * s);
        ml0 = kr.Arc(phi0);
        return true;
    }
    case Lcea: case LceaSpherical: {
        m = M::Cea;
        lam0 = Rad(8802), x0 = P(8806), y0 = P(8807);
        if (method == LceaSpherical) es = e = 0;
        const double ts = Rad(8823), s = std::sin(ts);
        k0 = std::cos(ts) / std::sqrt(1 - es * s * s);
        qp = Qsfn(1, e);
        return true;
    }
    case Polyconic:
        m = M::Poly;
        phi0 = Rad(8801), lam0 = Rad(8802), x0 = P(8806), y0 = P(8807);
        ml0 = kr.Arc(phi0);
        return true;
    case AzimuthalEquidistant:
        m = M::Aeqd;
        phi0 = Rad(8801), lam0 = Rad(8802), x0 = P(8806), y0 = P(8807);
        mode = std::abs(std::abs(phi0) - kHalfPi) < 1e-10 ? (phi0 < 0 ? SPole : NPole) : std::abs(phi0) < 1e-10 ? Equit : Obliq;
        mp = mode == NPole ? kr.Arc(kHalfPi) : mode == SPole ? kr.Arc(-kHalfPi) : 0;
        return true;
    case EqualEarth:
        m = M::EqualEarth;
        lam0 = Rad(8802), x0 = P(8806), y0 = P(8807);
        qp = Qsfn(1, e);
        rqda = e > 0 ? std::sqrt(0.5 * qp) : 1;
        return true;
    case Sinusoidal:
        m = M::Sinu;
        lam0 = Rad(8802), x0 = P(8806), y0 = P(8807);
        return true;
    case Miller:  // on the sphere of the ellipsoid's area (GDAL gives PROJ +R_A)
        m = M::Miller;
        lam0 = Rad(8802), x0 = P(8806), y0 = P(8807);
        a *= AuthalicRadius(es);
        es = e = 0;
        return true;
    case Robinson: case VanDerGrinten:
        // on a sphere: the semi-major axis's (Robinson), the ellipsoid's area's (Van der Grinten), as PROJ has them
        m = method == Robinson ? M::Robin : M::VanDerGrinten;
        lam0 = Rad(8802), x0 = P(8806), y0 = P(8807);
        if (method == VanDerGrinten) a *= AuthalicRadius(es);
        es = e = 0;
        return true;
    case EquidistantConic: {  // PROJ's eqdc
        m = M::Eqdc;
        phi0 = Rad(8821), lam0 = Rad(8822), x0 = P(8826), y0 = P(8827);
        const double phi1 = Rad(8823), phi2 = Rad(8824, crs.Param(8823));
        double s = std::sin(phi1), cs = std::cos(phi1);
        n = s;
        const double m1 = Msfn(s, cs, es), ml1 = kr.Arc(phi1);
        if (std::abs(phi1 - phi2) >= 1e-10) {
            s = std::sin(phi2), cs = std::cos(phi2);
            n = (m1 - Msfn(s, cs, es)) / (kr.Arc(phi2) - ml1);
        }
        if (std::abs(n) < 1e-10) return false;
        c = ml1 + m1 / n;
        rho0 = c - kr.Arc(phi0);
        return true;
    }
    case Orthographic:  // EPSG's (PROJ's ortho on the ellipsoid)
        m = M::Ortho;
        phi0 = Rad(8801), lam0 = Rad(8802), x0 = P(8806), y0 = P(8807);
        sinph0 = std::sin(phi0), cosph0 = std::cos(phi0);
        nu0 = 1 / std::sqrt(1 - es * sinph0 * sinph0);
        return true;
    case Stereographic: {
        phi0 = Rad(8801), lam0 = Rad(8802), k0 = P(8805, 1), x0 = P(8806), y0 = P(8807);
        if (std::abs(std::abs(phi0) - kHalfPi) < 1e-10) {  // at a pole: the polar stereographic
            m = M::PolarStereo;
            north = phi0 > 0;
            akm1 = 2 * k0 / std::sqrt(std::pow(1 + e, 1 + e) * std::pow(1 - e, 1 - e));
            return true;
        }
        m = M::Stere;
        double t = std::sin(phi0);
        const double X = 2 * std::atan(Ssfn(phi0, t, e)) - kHalfPi;
        t *= e;
        akm1 = 2 * k0 * std::cos(phi0) / std::sqrt(1 - t * t);
        sinX1 = std::sin(X), cosX1 = std::cos(X);
        return true;
    }
    default:
        return false;
    }
}

bool GeoProjection::Impl::Fwd(double lam, double phi, double& x, double& y) const
{
    switch (m) {
    case M::Tm: {
        double xi, eta;
        kr.Forward(lam, phi, xi, eta);
        x = k0 * kr.a1 * eta;
        y = k0 * (kr.a1 * xi - ml0);
        return true;
    }
    case M::Lcc: {
        double rho;
        if (std::abs(std::abs(phi) - kHalfPi) < 1e-10) {
            if (phi * n <= 0) return false;
            rho = 0;
        } else rho = c * std::pow(Tsfn(phi, e), n);
        const double t = lam * n;
        x = k0 * rho * std::sin(t);
        y = k0 * (rho0 - rho * std::cos(t));
        return true;
    }
    case M::Albers: {
        double rho = c - n * Qsfn(std::sin(phi), e);
        if (rho < 0) return false;
        rho = dd * std::sqrt(rho);
        const double t = lam * n;
        x = rho * std::sin(t);
        y = rho0 - rho * std::cos(t);
        return true;
    }
    case M::Merc:
        if (std::abs(std::abs(phi) - kHalfPi) < 1e-10) return false;
        x = k0 * lam;
        y = k0 * (std::asinh(std::tan(phi)) - EAtanh(std::sin(phi), e));
        return true;
    case M::PolarStereo: {
        const double p = north ? phi : -phi;
        const double rho = akm1 * Tsfn(p, e);
        x = rho * std::sin(lam);
        y = north ? -rho * std::cos(lam) : rho * std::cos(lam);
        return true;
    }
    case M::ObliqueStereo: {
        // pj_gauss, then the stereographic of the sphere
        const double sp = std::sin(phi);
        const double chi = 2 * std::atan(gK * std::pow(std::tan(0.5 * phi + kQuarterPi), gC) * std::pow((1 - e * sp) / (1 + e * sp), gRatexp)) - kHalfPi;
        const double l = gC * lam;
        const double sinc = std::sin(chi), cosc = std::cos(chi), cosl = std::cos(l);
        const double denom = 1 + sinc0 * sinc + cosc0 * cosc * cosl;
        if (denom == 0) return false;
        const double k = k0 * r2 / denom;
        x = k * cosc * std::sin(l);
        y = k * (cosc0 * sinc - sinc0 * cosc * cosl);
        return true;
    }
    case M::Laea: {
        double coslam = std::cos(lam);
        const double sinlam = std::sin(lam), sinphi = std::sin(phi);
        double q = Qsfn(sinphi, e), sinb = 0, cosb = 0, b = 0;
        if (mode == Obliq || mode == Equit) {
            sinb = q / qp;
            const double cosb2 = 1 - sinb * sinb;
            cosb = cosb2 > 0 ? std::sqrt(cosb2) : 0;
        }
        switch (mode) {
        case Obliq: b = 1 + sinb1 * sinb + cosb1 * cosb * coslam; break;
        case Equit: b = 1 + cosb * coslam; break;
        case NPole: b = kHalfPi + phi, q = qp - q; break;
        case SPole: b = phi - kHalfPi, q = qp + q; break;
        }
        if (std::abs(b) < 1e-10) return false;
        switch (mode) {
        case Obliq:
            b = std::sqrt(2 / b);
            y = ymf * b * (cosb1 * sinb - sinb1 * cosb * coslam);
            x = xmf * b * cosb * sinlam;
            break;
        case Equit:
            b = std::sqrt(2 / (1 + cosb * coslam));
            y = b * sinb * ymf;
            x = xmf * b * cosb * sinlam;
            break;
        case NPole: case SPole:
            if (mode == NPole) coslam = -coslam;
            if (q >= 1e-15) {
                b = std::sqrt(q);
                x = b * sinlam;
                y = coslam * b;
            } else x = y = 0;
            break;
        }
        return true;
    }
    case M::Cassini: {
        if (es == 0) {  // the sphere's own
            x = std::asin(std::cos(phi) * std::sin(lam));
            y = std::atan2(std::tan(phi), std::cos(lam)) - phi0;
            return true;
        }
        double sn = std::sin(phi), cs = std::cos(phi);
        y = kr.Arc(phi);
        const double nn = 1 / std::sqrt(1 - es * sn * sn);
        const double tn = std::tan(phi), t = tn * tn;
        const double a1 = lam * cs;
        const double cc = cs * es * cs / (1 - es);
        const double a2 = a1 * a1;
        x = nn * a1 * (1 - a2 * t * (1.0 / 6 + (8 - t + 8 * cc) * a2 / 120));
        y -= ml0 - nn * tn * a2 * (0.5 + (5 - t + 6 * cc) * a2 / 24);
        return true;
    }
    case M::Hotine: {
        double u, v;
        if (std::abs(std::abs(phi) - kHalfPi) > 1e-10) {
            const double W = hE / std::pow(Tsfn(phi, e), hB);
            const double temp = 1 / W;
            const double S = 0.5 * (W - temp), T = 0.5 * (W + temp);
            const double V = std::sin(hB * lam);
            const double U = (S * singam - V * cosgam) / T;
            if (std::abs(std::abs(U) - 1) < 1e-10) return false;
            v = 0.5 * arb * std::log((1 - U) / (1 + U));
            const double cl = std::cos(hB * lam);
            u = std::abs(cl) < 1e-7 ? hA * lam : arb * std::atan2(S * cosgam + V * singam, cl);
        } else {
            v = phi > 0 ? arb * std::log(std::tan(kQuarterPi - 0.5 * std::asin(singam))) : arb * std::log(std::tan(kQuarterPi + 0.5 * std::asin(singam)));
            u = arb * phi;
        }
        u -= u0;
        x = v * cosrot + u * sinrot;
        y = u * cosrot - v * sinrot;
        return true;
    }
    case M::Eqc:
        x = rc * lam;
        y = kr.Arc(phi) - ml0;
        return true;
    case M::Cea:
        x = k0 * lam;
        y = 0.5 * Qsfn(std::sin(phi), e) / k0;
        return true;
    case M::Poly:
        if (std::abs(phi) <= 1e-10) {
            x = lam;
            y = -ml0;
        } else {
            const double sp = std::sin(phi), cp = std::cos(phi);
            const double ms = std::abs(cp) > 1e-10 ? Msfn(sp, cp, es) / sp : 0;
            const double l = lam * sp;
            x = ms * std::sin(l);
            y = (kr.Arc(phi) - ml0) + ms * (1 - std::cos(l));
        }
        return true;
    case M::Aeqd:
        if (mode == NPole || mode == SPole) {
            const double coslam = mode == NPole ? -std::cos(lam) : std::cos(lam);
            const double rho = std::abs(mp - kr.Arc(phi));
            x = rho * std::sin(lam);
            y = rho * coslam;
        } else {
            if (std::abs(lam) < 1e-10 && std::abs(phi - phi0) < 1e-10) {
                x = y = 0;
                return true;
            }
            double s, az1, az2;
            if (!VincentyInverse(1, f, phi0, 0, phi, lam, s, az1, az2)) return false;
            x = s * std::sin(az1);
            y = s * std::cos(az1);
        }
        return true;
    case M::EqualEarth: {
        constexpr double A1 = 1.340264, A2 = -0.081106, A3 = 0.000893, A4 = 0.003796, Mq = 0.8660254037844386;
        double sbeta = std::sin(phi);
        if (e > 0) sbeta = std::clamp(Qsfn(sbeta, e) / qp, -1.0, 1.0);
        const double psi = std::asin(Mq * sbeta), psi2 = psi * psi, psi6 = psi2 * psi2 * psi2;
        x = lam * std::cos(psi) / (Mq * (A1 + 3 * A2 * psi2 + psi6 * (7 * A3 + 9 * A4 * psi2)));
        y = psi * (A1 + A2 * psi2 + psi6 * (A3 + A4 * psi2));
        x *= rqda;
        y *= rqda;
        return true;
    }
    case M::Sinu: {
        const double s = std::sin(phi), cs = std::cos(phi);
        y = kr.Arc(phi);
        x = lam * cs / std::sqrt(1 - es * s * s);
        return true;
    }
    case M::Miller:
        x = lam;
        y = std::log(std::tan(kQuarterPi + phi * 0.4)) * 1.25;
        return true;
    case M::Eqdc: {
        const double rho = c - kr.Arc(phi);
        x = rho * std::sin(lam * n);
        y = rho0 - rho * std::cos(lam * n);
        return true;
    }
    case M::Ortho: {
        const double sp = std::sin(phi), cp = std::cos(phi), cl = std::cos(lam);
        if (sp * sinph0 + cp * cosph0 * cl < -1e-10) return false;  // the far side
        const double nu = 1 / std::sqrt(1 - es * sp * sp);
        x = nu * cp * std::sin(lam);
        y = nu * (sp * cosph0 - cp * sinph0 * cl) + es * (nu0 * sinph0 - nu * sp) * cosph0;
        return true;
    }
    case M::Stere: {
        const double sp = std::sin(phi);
        const double X = 2 * std::atan(Ssfn(phi, sp, e)) - kHalfPi;
        const double sinX = std::sin(X), cosX = std::cos(X), cl = std::cos(lam);
        const double den = cosX1 * (1 + sinX1 * sinX + cosX1 * cosX * cl);
        if (std::abs(den) < 1e-15) return false;
        const double A = akm1 / den;
        x = A * cosX * std::sin(lam);
        y = A * (cosX1 * sinX - sinX1 * cosX * cl);
        return true;
    }
    case M::Robin: {
        const double dphi = std::abs(phi);
        int i = int(std::floor(dphi * 11.45915590261646417544 + 1e-15));  // (the 5-degree node)
        if (i < 0) return false;
        if (i >= kRobinNodes) i = kRobinNodes;
        const double d = (dphi - 0.08726646259971647884 * i) / kDeg;
        x = RobinV(kRobinX[i], d) * kRobinFx * lam;
        y = RobinV(kRobinY[i], d) * kRobinFy;
        if (phi < 0) y = -y;
        return true;
    }
    case M::VanDerGrinten: {  // Snyder (29-1 ... 29-6), as PROJ's vandg
        constexpr double tol = 1e-10;
        double p2 = std::abs(phi / kHalfPi);
        if (p2 - tol > 1) return false;
        p2 = std::min(p2, 1.0);
        if (std::abs(phi) <= tol) {
            x = lam, y = 0;
        } else if (std::abs(lam) <= tol || std::abs(p2 - 1) < tol) {
            x = 0;
            y = kPi * std::tan(0.5 * std::asin(p2));
            if (phi < 0) y = -y;
        } else {
            const double al = 0.5 * std::abs(kPi / lam - lam / kPi), al2 = al * al;
            double g = std::sqrt(1 - p2 * p2);
            g = g / (p2 + g - 1);
            const double g2 = g * g;
            p2 = g * (2 / p2 - 1);
            p2 = p2 * p2;
            double xx = g - p2;
            g = p2 + al2;
            x = kPi * std::abs(al * xx + std::sqrt(al2 * xx * xx - g * (g2 - p2))) / g;
            if (lam < 0) x = -x;
            double yy = std::abs(x / kPi);
            yy = 1 - yy * (yy + 2 * al);
            if (yy < -tol) return false;
            y = yy < 0 ? 0 : std::sqrt(yy) * (phi < 0 ? -kPi : kPi);
        }
        return true;
    }
    default:
        return false;
    }
}

bool GeoProjection::Impl::Inv(double x, double y, double& lam, double& phi) const
{
    switch (m) {
    case M::Tm:
        kr.Inverse((y / k0 + ml0) / kr.a1, x / k0 / kr.a1, lam, phi);
        return true;
    case M::Lcc: {
        x /= k0;
        y = rho0 - y / k0;
        double rho = std::hypot(x, y);
        if (rho != 0) {
            if (n < 0) rho = -rho, x = -x, y = -y;
            phi = Phi2(std::pow(rho / c, 1 / n), e);
            lam = std::atan2(x, y) / n;
        } else {
            lam = 0;
            phi = n > 0 ? kHalfPi : -kHalfPi;
        }
        return true;
    }
    case M::Albers: {
        y = rho0 - y;
        double rho = std::hypot(x, y);
        if (rho != 0) {
            if (n < 0) rho = -rho, x = -x, y = -y;
            const double r = rho / dd;
            phi = PhiFromQ((c - r * r) / n, e);
            lam = std::atan2(x, y) / n;
        } else {
            lam = 0;
            phi = n > 0 ? kHalfPi : -kHalfPi;
        }
        return true;
    }
    case M::Merc:
        lam = x / k0;
        phi = std::atan(Tauf(std::sinh(y / k0), e));
        return true;
    case M::PolarStereo: {
        const double rho = std::hypot(x, y);
        const double p = Phi2(rho / akm1, e);
        phi = north ? p : -p;
        lam = rho == 0 ? 0 : north ? std::atan2(x, -y) : std::atan2(x, y);
        return true;
    }
    case M::ObliqueStereo: {
        x /= k0;
        y /= k0;
        double chi, l;
        const double rho = std::hypot(x, y);
        if (rho != 0) {
            const double cc = 2 * std::atan2(rho, r2), sinc = std::sin(cc), cosc = std::cos(cc);
            chi = std::asin(std::clamp(cosc * sinc0 + y * sinc * cosc0 / rho, -1.0, 1.0));
            l = std::atan2(x * sinc, rho * cosc0 * cosc - y * sinc0 * sinc);
        } else {
            chi = phic0;
            l = 0;
        }
        // pj_inv_gauss
        lam = l / gC;
        const double num = std::pow(std::tan(0.5 * chi + kQuarterPi) / gK, 1 / gC);
        phi = chi;
        for (int i = 0; i < 30; ++i) {
            const double es1 = e * std::sin(phi);
            const double next = 2 * std::atan(num * std::pow((1 - es1) / (1 + es1), -0.5 * e)) - kHalfPi;
            const double d = std::abs(next - phi);
            phi = next;
            if (d < 1e-15) break;
        }
        return true;
    }
    case M::Laea: {
        double ab;
        if (mode == Equit || mode == Obliq) {
            x /= dd;
            y *= dd;
            const double rho = std::hypot(x, y);
            if (rho < 1e-10) {
                lam = 0;
                phi = phi0;
                return true;
            }
            const double arg = 0.5 * rho / rq;
            if (arg > 1) return false;
            double sCe = 2 * std::asin(arg);
            const double cCe = std::cos(sCe);
            sCe = std::sin(sCe);
            x *= sCe;
            if (mode == Obliq) {
                ab = cCe * sinb1 + y * sCe * cosb1 / rho;
                y = rho * cosb1 * cCe - y * sinb1 * sCe;
            } else {
                ab = y * sCe / rho;
                y = rho * cCe;
            }
        } else {
            if (mode == NPole) y = -y;
            const double q = x * x + y * y;
            if (q == 0) {
                lam = 0;
                phi = phi0;
                return true;
            }
            ab = 1 - q / qp;
            if (mode == SPole) ab = -ab;
        }
        lam = std::atan2(x, y);
        phi = PhiFromQ(std::clamp(ab, -1.0, 1.0) * qp, e);
        return true;
    }
    case M::Cassini: {
        if (es == 0) {
            const double dd2 = y + phi0;
            phi = std::asin(std::clamp(std::sin(dd2) * std::cos(x), -1.0, 1.0));
            lam = std::atan2(std::tan(x), std::cos(dd2));
            return true;
        }
        const double ph1 = kr.Footpoint(ml0 + y);
        const double tn = std::tan(ph1), t = tn * tn;
        const double sn = std::sin(ph1);
        double r = 1 / (1 - es * sn * sn);
        const double nn = std::sqrt(r);
        r *= (1 - es) * nn;
        const double d = x / nn, d2 = d * d;
        phi = ph1 - (nn * tn / r) * d2 * (0.5 - (1 + 3 * t) * d2 / 24);
        lam = d * (1 + t * d2 * (-1.0 / 3 + (1 + 3 * t) * d2 / 15)) / std::cos(ph1);
        // then Newton's steps on the forward series, so that the two agree far from the meridian (as PROJ's do)
        for (int i = 0; i < 8; ++i) {
            double fx, fy, ax, ay, bx, by;
            constexpr double h = 1e-7;
            if (!Fwd(lam, phi, fx, fy) || !Fwd(lam + h, phi, ax, ay) || !Fwd(lam, phi + h, bx, by)) break;
            const double ex = x - fx, ey = y - fy;
            if (std::abs(ex) < 1e-13 && std::abs(ey) < 1e-13) break;
            const double j11 = (ax - fx) / h, j21 = (ay - fy) / h, j12 = (bx - fx) / h, j22 = (by - fy) / h;
            const double det = j11 * j22 - j12 * j21;
            if (det == 0) break;
            lam += (j22 * ex - j12 * ey) / det;
            phi += (j11 * ey - j21 * ex) / det;
        }
        return true;
    }
    case M::Hotine: {
        const double v = x * cosrot - y * sinrot;
        const double u = y * cosrot + x * sinrot + u0;
        const double Qp = std::exp(-bra * v);
        if (Qp == 0) return false;
        const double temp = 1 / Qp;
        const double Sp = 0.5 * (Qp - temp), Tp = 0.5 * (Qp + temp);
        const double Vp = std::sin(bra * u);
        const double Up = (Vp * cosgam + Sp * singam) / Tp;
        if (std::abs(std::abs(Up) - 1) < 1e-10) {
            lam = 0;
            phi = Up < 0 ? -kHalfPi : kHalfPi;
        } else {
            const double t = hE / std::sqrt((1 + Up) / (1 - Up));
            phi = Phi2(std::pow(t, 1 / hB), e);
            lam = -rb * std::atan2(Sp * cosgam - Vp * singam, std::cos(bra * u));
        }
        return true;
    }
    case M::Eqc:
        lam = x / rc;
        phi = kr.Footpoint(y + ml0);
        return true;
    case M::Cea:
        lam = x / k0;
        phi = PhiFromQ(std::clamp(2 * y * k0 / qp, -1.0, 1.0) * qp, e);
        return true;
    case M::Poly: {
        y += ml0;
        if (std::abs(y) <= 1e-10) {
            lam = x;
            phi = 0;
            return true;
        }
        const double r = y * y + x * x;
        phi = y;
        int i = 20;
        for (; i; --i) {
            const double sp = std::sin(phi), cp = std::cos(phi);
            if (std::abs(cp) < 1e-12) return false;
            double mlp = std::sqrt(1 - es * sp * sp);
            const double cc = sp * mlp / cp;
            const double ml = kr.Arc(phi);
            const double mlb = ml * ml + r;
            mlp = (1 - es) / (mlp * mlp * mlp);
            const double dPhi = (ml + ml + cc * mlb - 2 * y * (cc * ml + 1)) /
                                (es * sp * cp * (mlb - 2 * y * ml) / cc + 2 * (y - ml) * (cc * mlp - 1 / (sp * cp)) - mlp - mlp);
            phi += dPhi;
            if (std::abs(dPhi) <= 1e-12) break;
        }
        if (!i) return false;
        const double s = std::sin(phi);
        lam = std::asin(std::clamp(x * std::tan(phi) * std::sqrt(1 - es * s * s), -1.0, 1.0)) / s;
        return true;
    }
    case M::Aeqd: {
        const double rho = std::hypot(x, y);
        if (rho < 1e-12) {
            lam = 0;
            phi = phi0;
            return true;
        }
        if (mode == NPole || mode == SPole) {
            phi = kr.Footpoint(mode == NPole ? mp - rho : mp + rho);
            lam = mode == NPole ? std::atan2(x, -y) : std::atan2(x, y);
        } else VincentyDirect(1, f, phi0, 0, std::atan2(x, y), rho, phi, lam);
        return true;
    }
    case M::EqualEarth: {
        constexpr double A1 = 1.340264, A2 = -0.081106, A3 = 0.000893, A4 = 0.003796, Mq = 0.8660254037844386;
        x /= rqda;
        y /= rqda;
        double yc = y;
        for (int i = 0; i < 12; ++i) {
            const double y2 = yc * yc, y6 = y2 * y2 * y2;
            const double fy = yc * (A1 + A2 * y2 + y6 * (A3 + A4 * y2)) - y;
            const double fder = A1 + 3 * A2 * y2 + y6 * (7 * A3 + 9 * A4 * y2);
            const double tol = fy / fder;
            yc -= tol;
            if (std::abs(tol) < 1e-11) break;
        }
        const double y2 = yc * yc, y6 = y2 * y2 * y2;
        lam = Mq * x * (A1 + 3 * A2 * y2 + y6 * (7 * A3 + 9 * A4 * y2)) / std::cos(yc);
        const double sbeta = std::clamp(std::sin(yc) / Mq, -1.0, 1.0);
        phi = e > 0 ? PhiFromQ(sbeta * qp, e) : std::asin(sbeta);
        return true;
    }
    case M::Sinu: {
        phi = kr.Footpoint(y);
        if (std::abs(phi) >= kHalfPi - 1e-12) {
            lam = 0;
            return true;
        }
        const double s = std::sin(phi);
        lam = x * std::sqrt(1 - es * s * s) / std::cos(phi);
        return true;
    }
    case M::Miller:
        lam = x;
        phi = 2.5 * (std::atan(std::exp(0.8 * y)) - kQuarterPi);
        return true;
    case M::Eqdc: {
        double yy = rho0 - y, xx = x;
        double rho = std::hypot(xx, yy);
        if (rho == 0) {
            lam = 0;
            phi = n > 0 ? kHalfPi : -kHalfPi;
            return true;
        }
        if (n < 0) rho = -rho, xx = -xx, yy = -yy;
        phi = kr.Footpoint(c - rho);
        lam = std::atan2(xx, yy) / n;
        return true;
    }
    case M::Ortho: {
        // the sphere's inverse, then Newton's steps on the ellipsoid's forward
        const double rho = std::hypot(x, y);
        if (rho > 1 + 1e-9) return false;
        const double cc = std::asin(std::min(rho, 1.0)), sc = std::sin(cc), ccos = std::cos(cc);
        if (rho < 1e-15) {
            phi = phi0, lam = 0;
        } else {
            phi = std::asin(std::clamp(ccos * sinph0 + y * sc * cosph0 / rho, -1.0, 1.0));
            lam = std::atan2(x * sc, rho * ccos * cosph0 - y * sc * sinph0);
        }
        return es == 0 || Newton(x, y, lam, phi);
    }
    case M::Stere: {
        // on the conformal sphere, then its latitude back to the ellipsoid's (PROJ's stere)
        const double rho = std::hypot(x, y);
        double chi;
        if (rho < 1e-15) {
            chi = std::asin(sinX1), lam = 0;
        } else {
            const double cc = 2 * std::atan(rho * cosX1 / akm1), sc = std::sin(cc), ccos = std::cos(cc);
            chi = std::asin(std::clamp(ccos * sinX1 + y * sc * cosX1 / rho, -1.0, 1.0));
            lam = std::atan2(x * sc, rho * cosX1 * ccos - y * sinX1 * sc);
        }
        const double tp = std::tan(0.5 * (kHalfPi + chi));
        phi = chi;
        for (int i = 0; i < 15; ++i) {
            const double s = e * std::sin(phi);
            const double next = 2 * std::atan(tp * std::pow((1 + s) / (1 - s), 0.5 * e)) - kHalfPi;
            const bool done = std::abs(next - phi) < 1e-14;
            phi = next;
            if (done) break;
        }
        return true;
    }
    case M::Robin: {
        lam = x / kRobinFx;
        phi = std::abs(y / kRobinFy);
        if (phi >= 1) {
            if (phi > 1.000001) return false;
            phi = y < 0 ? -kHalfPi : kHalfPi;
            lam /= kRobinX[kRobinNodes].c0;
            return true;
        }
        int i = int(std::floor(phi * kRobinNodes));
        if (i < 0 || i >= kRobinNodes) return false;
        for (;;) {
            if (kRobinY[i].c0 > phi) --i;
            else if (kRobinY[i + 1].c0 <= phi) ++i;
            else break;
        }
        const RobinCoefs& T = kRobinY[i];
        double t = 5 * (phi - T.c0) / (kRobinY[i + 1].c0 - T.c0);
        for (int it = 0; it < 100; ++it) {
            const double t1 = (RobinV(T, t) - phi) / RobinDV(T, t);
            t -= t1;
            if (std::abs(t1) < 1e-10) break;
        }
        phi = (5 * i + t) * kDeg;
        if (y < 0) phi = -phi;
        lam /= RobinV(kRobinX[i], t);
        return std::abs(lam) <= kPi;
    }
    case M::VanDerGrinten: {  // Snyder (29-7 ... 29-18), as PROJ's vandg
        constexpr double tol = 1e-10, pisq = kPi * kPi;
        const double x2 = x * x, ay = std::abs(y);
        if (ay < tol) {
            phi = 0;
            const double t = x2 * x2 + 2 * pisq * (x2 + 0.5 * pisq);
            lam = std::abs(x) <= tol ? 0 : 0.5 * (x2 - pisq + std::sqrt(t)) / x;
            return true;
        }
        const double y2 = y * y, r = x2 + y2, r2 = r * r;
        const double c1 = -kPi * ay * (r + pisq);
        const double c3 = r2 + 2 * kPi * (ay * r + kPi * (y2 + kPi * (ay + kHalfPi)));
        double c2 = c1 + pisq * (r - 3 * y2);
        const double c0 = kPi * ay;
        c2 /= c3;
        const double al = c1 / c3 - c2 * c2 / 3;
        const double mm = 2 * std::sqrt(-al / 3);
        double d = 2.0 / 27 * c2 * c2 * c2 + (c0 * c0 - c2 * c1 / 3) / c3;
        if (std::abs(al * mm) < 1e-16) return false;
        d = 3 * d / (al * mm);
        const double t = std::abs(d);
        if (t - tol > 1) return false;
        d = t > 1 ? (d > 0 ? 0 : kPi) : std::acos(d);
        if (r > pisq) d = 2 * kPi - d;
        phi = kPi * (mm * std::cos(d / 3 + 4 * kPi / 3) - c2 / 3);
        if (y < 0) phi = -phi;
        const double t2 = r2 + 2 * pisq * (x2 - y2 + 0.5 * pisq);
        lam = std::abs(x) <= tol ? 0 : 0.5 * (r - pisq + (t2 <= 0 ? 0 : std::sqrt(t2))) / x;
        // (near the central meridian the longitude above loses its digits: Newton's steps on the forward put them back)
        Newton(x, y, lam, phi);
        return true;
    }
    default:
        return false;
    }
}

GeoProjection::GeoProjection(const Crs& crs) : p_(std::make_unique<Impl>())
{
    p_->crs = crs;
    if (!p_->Setup()) p_->m = Impl::M::None;
}

GeoProjection::~GeoProjection() = default;

const Crs& GeoProjection::crs() const { return p_->crs; }

bool GeoProjection::Ok() const { return p_->m != Impl::M::None; }

bool GeoProjection::Inverse(double x, double y, double& lon, double& lat) const
{
    const Impl& q = *p_;
    if (q.m == Impl::M::None) return false;
    if (q.m == Impl::M::Geog) {
        lon = x * q.crs.angularUnit + q.crs.pm;
        lat = y * q.crs.angularUnit;
        return std::isfinite(lon) && std::isfinite(lat);
    }
    double ex = x * q.unit - q.x0, ny = y * q.unit - q.y0;
    if (q.flipX) ex = -ex;
    if (q.flipY) ny = -ny;
    double lam, phi;
    if (!q.Inv(ex / q.a, ny / q.a, lam, phi) || !std::isfinite(lam) || !std::isfinite(phi)) return false;
    lon = Wrap(lam + q.lam0) / kDeg + q.crs.pm;
    lat = phi / kDeg;
    return true;
}

bool GeoProjection::Forward(double lon, double lat, double& x, double& y) const
{
    const Impl& q = *p_;
    if (q.m == Impl::M::None) return false;
    if (q.m == Impl::M::Geog) {
        x = (lon - q.crs.pm) / q.crs.angularUnit;
        y = lat / q.crs.angularUnit;
        return true;
    }
    double ex, ny;
    if (!q.Fwd(Wrap((lon - q.crs.pm) * kDeg - q.lam0), lat * kDeg, ex, ny)) return false;
    ex *= q.a;
    ny *= q.a;
    if (q.flipX) ex = -ex;
    if (q.flipY) ny = -ny;
    x = (ex + q.x0) / q.unit;
    y = (ny + q.y0) / q.unit;
    return std::isfinite(x) && std::isfinite(y);
}

bool GeoProjection::HasWgs84() const { return p_->crs.HasEllipsoid() && (p_->crs.wgs84 || p_->crs.toWgs84); }

bool GeoProjection::ToWgs84(double lon, double lat, double& wlon, double& wlat) const
{
    const Crs& c = p_->crs;
    if (!c.HasEllipsoid()) return false;
    if (c.wgs84 || (c.toWgs84 && std::all_of(c.helmert, c.helmert + 7, [](double v) { return v == 0; }))) {
        wlon = lon;
        wlat = lat;
        return true;
    }
    if (!c.toWgs84) return false;
    // geodetic -> geocentric on the datum's ellipsoid, the Helmert (position vector, small angles), back on WGS 84's
    const double f1 = c.invf > 0 ? 1 / c.invf : 0, e21 = f1 * (2 - f1);
    const double phi = lat * kDeg, lam = lon * kDeg;
    const double sp = std::sin(phi), cp = std::cos(phi);
    const double nu = c.a / std::sqrt(1 - e21 * sp * sp);
    const double X = nu * cp * std::cos(lam), Y = nu * cp * std::sin(lam), Z = nu * (1 - e21) * sp;
    const double* h = c.helmert;
    const double rx = h[3] * kArcSec, ry = h[4] * kArcSec, rz = h[5] * kArcSec, sc = 1 + h[6] * 1e-6;
    const double X2 = h[0] + sc * (X - rz * Y + ry * Z);
    const double Y2 = h[1] + sc * (rz * X + Y - rx * Z);
    const double Z2 = h[2] + sc * (-ry * X + rx * Y + Z);
    constexpr double a2 = 6378137.0, f2 = 1 / 298.257223563, e22 = f2 * (2 - f2);
    const double p = std::hypot(X2, Y2);
    double phi2 = std::atan2(Z2, p * (1 - e22));
    for (int i = 0; i < 10; ++i) {
        const double s = std::sin(phi2);
        const double nu2 = a2 / std::sqrt(1 - e22 * s * s);
        const double next = std::atan2(Z2 + e22 * nu2 * s, p);
        const double d = std::abs(next - phi2);
        phi2 = next;
        if (d < 1e-14) break;
    }
    wlon = std::atan2(Y2, X2) / kDeg;
    wlat = phi2 / kDeg;
    return true;
}

double GeoProjection::Distance(double lon1, double lat1, double lon2, double lat2, double* azimuth) const
{
    const Crs& c = p_->crs;
    const double a = c.HasEllipsoid() ? c.a : 6378137.0;
    const double f = c.HasEllipsoid() ? (c.invf > 0 ? 1 / c.invf : 0) : 1 / 298.257223563;
    double s, az1, az2;
    if (VincentyInverse(a, f, lat1 * kDeg, lon1 * kDeg, lat2 * kDeg, lon2 * kDeg, s, az1, az2)) {
        if (azimuth) *azimuth = az1 / kDeg;
        return s;
    }
    // nearly antipodal: the great circle on the sphere of the same mean radius (to a few hundredths of a per cent)
    const double p1 = lat1 * kDeg, p2 = lat2 * kDeg, dl = (lon2 - lon1) * kDeg;
    const double sig = std::acos(std::clamp(std::sin(p1) * std::sin(p2) + std::cos(p1) * std::cos(p2) * std::cos(dl), -1.0, 1.0));
    if (azimuth) *azimuth = std::atan2(std::sin(dl) * std::cos(p2), std::cos(p1) * std::sin(p2) - std::sin(p1) * std::cos(p2) * std::cos(dl)) / kDeg;
    return sig * a * (1 - f / 3);
}

double GeoProjection::Area(const std::vector<std::pair<double, double>>& lonLat) const
{
    // On the authalic sphere (the ellipsoid's areas kept): the spherical excess of the polygon of authalic latitudes.
    const Crs& c = p_->crs;
    const double a = c.HasEllipsoid() ? c.a : 6378137.0;
    const double f = c.HasEllipsoid() ? (c.invf > 0 ? 1 / c.invf : 0) : 1 / 298.257223563;
    const double e = std::sqrt(f * (2 - f));
    const double qp = Qsfn(1, e);
    const double rq2 = a * a * qp / 2;
    const size_t n = lonLat.size();
    if (n < 3) return 0;
    double sum = 0;
    for (size_t i = 0; i < n; ++i) {
        const auto& p1 = lonLat[i];
        const auto& p2 = lonLat[(i + 1) % n];
        const double b1 = std::asin(std::clamp(Qsfn(std::sin(p1.second * kDeg), e) / qp, -1.0, 1.0));
        const double b2 = std::asin(std::clamp(Qsfn(std::sin(p2.second * kDeg), e) / qp, -1.0, 1.0));
        const double dl = Wrap((p2.first - p1.first) * kDeg);
        const double t1 = std::tan(b1 / 2), t2 = std::tan(b2 / 2);
        sum += 2 * std::atan2(std::tan(dl / 2) * (t1 + t2), 1 + t1 * t2);
    }
    return std::abs(sum) * rq2;
}

// ---------------------------------------------------------------------------------------------- GeoRef
void GeoRef::Prepare()
{
    // The Helmert that applies where the picture is (its centre), when the file named none of its own.
    if (!crs.toWgs84 && !crs.wgs84 && crs.geogEpsg && hasTransform && width && height) {
        GeoProjection first(crs);
        double x, y, lon, lat;
        PixelToMap(width / 2.0, height / 2.0, x, y);
        if (first.Inverse(x, y, lon, lat) && HelmertFromEpsg(crs.geogEpsg, lon, lat, crs.helmert, crs.helmertAccuracy))
            crs.toWgs84 = true;
    }
    proj = std::make_shared<GeoProjection>(crs);
}

void GeoRef::PixelToMap(double px, double py, double& x, double& y) const
{
    x = gt[0] + px * gt[1] + py * gt[2];
    y = gt[3] + px * gt[4] + py * gt[5];
}

bool GeoRef::MapToPixel(double x, double y, double& px, double& py) const
{
    const double det = gt[1] * gt[5] - gt[2] * gt[4];
    if (det == 0) return false;
    const double dx = x - gt[0], dy = y - gt[3];
    px = (dx * gt[5] - dy * gt[2]) / det;
    py = (dy * gt[1] - dx * gt[4]) / det;
    return true;
}

double GeoRef::Rotation() const
{
    // the direction of a row (east: 0); a north-up grid has gt[4] 0
    return std::atan2(-gt[4], gt[1]) / kDeg;
}

double GeoRef::PixelSizeX() const { return std::hypot(gt[1], gt[4]); }
double GeoRef::PixelSizeY() const { return std::hypot(gt[2], gt[5]); }

double GeoRef::GroundLength(double px0, double py0, double px1, double py1) const
{
    if (!Located()) return std::numeric_limits<double>::quiet_NaN();
    constexpr int kPieces = 64;  // (a straight line of a map is not a geodesic: short pieces of it are, near enough)
    double sum = 0, plon = 0, plat = 0;
    for (int i = 0; i <= kPieces; ++i) {
        const double t = double(i) / kPieces;
        double x, y, lon, lat;
        PixelToMap(px0 + (px1 - px0) * t, py0 + (py1 - py0) * t, x, y);
        if (!proj->Inverse(x, y, lon, lat)) return std::numeric_limits<double>::quiet_NaN();
        if (i) sum += proj->Distance(plon, plat, lon, lat);
        plon = lon, plat = lat;
    }
    return sum;
}

double GeoRef::GroundArea(double x0, double y0, double x1, double y1) const
{
    if (!Located()) return std::numeric_limits<double>::quiet_NaN();
    constexpr int kSide = 32;
    const double cx[4] = {x0, x1, x1, x0}, cy[4] = {y0, y0, y1, y1};
    std::vector<std::pair<double, double>> ring;
    for (int side = 0; side < 4; ++side)
        for (int i = 0; i < kSide; ++i) {
            const double t = double(i) / kSide;
            const int n = (side + 1) % 4;
            double x, y, lon, lat;
            PixelToMap(cx[side] + (cx[n] - cx[side]) * t, cy[side] + (cy[n] - cy[side]) * t, x, y);
            if (!proj->Inverse(x, y, lon, lat)) return std::numeric_limits<double>::quiet_NaN();
            ring.emplace_back(lon, lat);
        }
    return std::abs(proj->Area(ring));
}

GeoRef GeoRef::Turned(int orientation, uint32_t w, uint32_t h, uint32_t outW, uint32_t outH) const
{
    GeoRef r = *this;
    const bool swaps = OrientationSwaps(orientation);
    const double shownW = swaps ? h : w, shownH = swaps ? w : h;
    const double sx = outW ? shownW / outW : 1, sy = outH ? shownH / outH : 1;
    // the stored pixel under a pixel of the output (corners), as an affine map: three points of it
    const auto at = [&](double u, double v, double& X, double& Y) {
        double px, py;
        OrientedToImage(orientation, w, h, u * sx, v * sy, px, py);
        PixelToMap(px, py, X, Y);
    };
    double x0, y0, x1, y1, x2, y2;
    at(0, 0, x0, y0);
    at(1, 0, x1, y1);
    at(0, 1, x2, y2);
    r.gt[0] = x0, r.gt[1] = x1 - x0, r.gt[2] = x2 - x0;
    r.gt[3] = y0, r.gt[4] = y1 - y0, r.gt[5] = y2 - y0;
    r.width = outW ? outW : uint32_t(shownW);
    r.height = outH ? outH : uint32_t(shownH);
    for (Gcp& g : r.gcps) {  // (stored pixel -> shown pixel)
        double u, v;
        ImageToOriented(orientation, w, h, g.px, g.py, u, v);
        g.px = u / sx;
        g.py = v / sy;
    }
    return r;
}

GeoRef GeoRef::Cropped(uint32_t x, uint32_t y, uint32_t w, uint32_t h) const
{
    GeoRef r = *this;
    PixelToMap(x, y, r.gt[0], r.gt[3]);
    r.width = w;
    r.height = h;
    for (Gcp& g : r.gcps) g.px -= x, g.py -= y;
    return r;
}

GeoRef GeoRef::WithoutUnits() const
{
    GeoRef r = *this;
    for (Band& b : r.bands) {
        b.scale = 1;
        b.offset = 0;
        b.scaled = false;
        b.unit.clear();
    }
    return r;
}

// ---------------------------------------------------------------------------------------------- text
std::wstring FormatLat(double lat, int digits)
{
    wchar_t buf[48];
    swprintf(buf, 48, L"%.*f\u00B0%c", digits, std::abs(lat), lat < 0 ? L'S' : L'N');
    return buf;
}

std::wstring FormatLon(double lon, int digits)
{
    while (lon > 180) lon -= 360;
    while (lon < -180) lon += 360;
    wchar_t buf[48];
    swprintf(buf, 48, L"%.*f\u00B0%c", digits, std::abs(lon), lon < 0 ? L'W' : L'E');
    return buf;
}

std::wstring FormatDms(double deg, bool lat, int secDigits)
{
    if (!lat) {
        while (deg > 180) deg -= 360;
        while (deg < -180) deg += 360;
    }
    const wchar_t hemi = lat ? (deg < 0 ? L'S' : L'N') : (deg < 0 ? L'W' : L'E');
    double v = std::abs(deg);
    const double scale = std::pow(10.0, secDigits);
    double total = std::round(v * 3600 * scale) / scale;  // seconds, rounded as shown
    const int d = int(total / 3600);
    total -= d * 3600.0;
    const int m = int(total / 60);
    const double s = total - m * 60.0;
    wchar_t buf[64];
    swprintf(buf, 64, L"%d\u00B0%02d'%0*.*f\"%c", d, m, secDigits + 3, secDigits, s, hemi);
    return buf;
}

std::wstring FormatMetres(double m)
{
    wchar_t buf[48];
    const double a = std::abs(m);
    if (a >= 100000) swprintf(buf, 48, L"%.1f km", m / 1000);
    else if (a >= 10000) swprintf(buf, 48, L"%.2f km", m / 1000);
    else if (a >= 100) swprintf(buf, 48, L"%.1f m", m);
    else if (a >= 1) swprintf(buf, 48, L"%.2f m", m);
    else swprintf(buf, 48, L"%.1f cm", m * 100);
    return buf;
}

std::wstring FormatPlace(const GeoRef& g, double px, double py, bool mapToo)
{
    if (!g.Located()) return {};
    double x, y, lon, lat;
    g.PixelToMap(px, py, x, y);
    if (!g.proj->Inverse(x, y, lon, lat) || !std::isfinite(lon) || !std::isfinite(lat)) return {};
    // the digits: the last about a pixel's size (a degree of latitude ~111 km)
    const bool geographic = g.crs.kind == Crs::Kind::Geographic;
    const double unit = geographic ? 0 : g.crs.linearUnit > 0 ? g.crs.linearUnit : 1;
    const double pixelDeg = geographic ? std::max(std::abs(g.PixelSizeX()), std::abs(g.PixelSizeY())) * g.crs.angularUnit
                                       : std::max(std::abs(g.PixelSizeX()), std::abs(g.PixelSizeY())) * unit / 111320.0;
    const int digits = pixelDeg > 0 ? std::clamp(int(std::ceil(-std::log10(pixelDeg))), 2, 8) : 6;
    std::wstring s = FormatLat(lat, digits) + L"  " + FormatLon(lon, digits);
    if (mapToo && !geographic) {
        const double pixel = std::max(std::abs(g.PixelSizeX()), std::abs(g.PixelSizeY()));
        const int md = pixel > 0 ? std::clamp(int(std::ceil(-std::log10(pixel))) + 1, 0, 4) : 1;
        wchar_t buf[96];
        swprintf(buf, 96, L"   E %.*f  N %.*f", md, x, md, y);
        s += buf;
        s += g.crs.linearUnitName.empty() || unit == 1 ? L" m" : L" " + g.crs.linearUnitName;
    }
    return s;
}

std::wstring FormatBandValue(const GeoRef& g, size_t band, double v)
{
    if (band >= g.bands.size() || !std::isfinite(v)) return {};
    const GeoRef::Band& b = g.bands[band];
    if (!b.scaled && b.unit.empty()) return {};
    const double w = b.scaled ? v * b.scale + b.offset : v;
    wchar_t buf[64];
    swprintf(buf, 64, L"%.6g", w);
    return b.unit.empty() ? std::wstring(buf) : std::wstring(buf) + L" " + b.unit;
}

std::wstring FormatArea(double m2)
{
    wchar_t buf[48];
    if (m2 >= 1e7) swprintf(buf, 48, L"%.1f km\u00B2", m2 / 1e6);
    else if (m2 >= 1e6) swprintf(buf, 48, L"%.2f km\u00B2", m2 / 1e6);
    else if (m2 >= 1e4) swprintf(buf, 48, L"%.2f ha", m2 / 1e4);
    else swprintf(buf, 48, L"%.1f m\u00B2", m2);
    return buf;
}

}  // namespace deneb
