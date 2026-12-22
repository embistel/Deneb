// Where a map is on the earth, as its file says (geo.h): a TIFF page's GeoTIFF keys (read here from the directory's
// bytes, as libgeotiff and GDAL read them), GDAL's .aux.xml, a world file and its .prj; the WKT those hold; and the
// info panel's lines for it.
#include "codec/bandmath.h"
#include "codec/codec.h"
#include "geo.h"
#include "util.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <map>
#include <set>
#include <string_view>

namespace deneb {

namespace {

constexpr double kDeg = 3.14159265358979323846 / 180;

// ---------------------------------------------------------------------------------------------- a TIFF page's tags
struct Tags {
    const uint8_t* p = nullptr;
    size_t n = 0;
    bool le = true, big = false;
    struct Entry {
        uint16_t tag = 0, type = 0;
        uint64_t count = 0, at = 0;  // where the values are (inside the file)
    };
    std::vector<Entry> e;

    uint16_t U16(uint64_t o) const { return le ? ReadLE16(p + o) : ReadBE16(p + o); }
    uint32_t U32(uint64_t o) const { return le ? ReadLE32(p + o) : ReadBE32(p + o); }
    uint64_t U64(uint64_t o) const
    {
        const uint64_t a = U32(o), b = U32(o + 4);
        return le ? a | b << 32 : a << 32 | b;
    }
    static size_t TypeSize(uint16_t type)
    {
        switch (type) {
        case 1: case 2: case 6: case 7: return 1;
        case 3: case 8: return 2;
        case 4: case 9: case 11: case 13: return 4;
        case 5: case 10: case 12: case 16: case 17: case 18: return 8;
        default: return 0;
        }
    }
    const Entry* Find(uint16_t tag) const
    {
        for (const Entry& x : e)
            if (x.tag == tag) return &x;
        return nullptr;
    }
    // Value i of a numeric entry as a double.
    double Num(const Entry& x, uint64_t i) const
    {
        const uint64_t o = x.at + i * TypeSize(x.type);
        switch (x.type) {
        case 1: case 7: return p[o];
        case 6: return int8_t(p[o]);
        case 3: return U16(o);
        case 8: return int16_t(U16(o));
        case 4: case 13: return U32(o);
        case 9: return int32_t(U32(o));
        case 5: { const uint32_t d = U32(o + 4); return d ? double(U32(o)) / d : 0; }
        case 10: { const int32_t d = int32_t(U32(o + 4)); return d ? double(int32_t(U32(o))) / d : 0; }
        case 11: { const uint32_t v = U32(o); float f; std::memcpy(&f, &v, 4); return f; }
        case 12: { const uint64_t v = U64(o); double d; std::memcpy(&d, &v, 8); return d; }
        case 16: case 18: return double(U64(o));
        case 17: return double(int64_t(U64(o)));
        default: return 0;
        }
    }
    std::vector<double> Nums(uint16_t tag, uint64_t limit = 1 << 20) const
    {
        std::vector<double> out;
        if (const Entry* x = Find(tag))
            for (uint64_t i = 0; i < x->count && i < limit; ++i) out.push_back(Num(*x, i));
        return out;
    }
    std::string Text(uint16_t tag) const
    {
        const Entry* x = Find(tag);
        if (!x || (x->type != 2 && x->type != 7 && x->type != 1)) return {};
        std::string s(reinterpret_cast<const char*>(p + x->at), size_t(x->count));
        while (!s.empty() && s.back() == '\0') s.pop_back();
        return s;
    }
};

// The tags of directory dir (counted along the chain, as TiffPageDirectory counts) of the TIFF or BigTIFF at p.
bool ReadTags(const uint8_t* p, size_t n, uint32_t dir, Tags& t)
{
    if (!p || n < 16) return false;
    if (p[0] == 'I' && p[1] == 'I') t.le = true;
    else if (p[0] == 'M' && p[1] == 'M') t.le = false;
    else return false;
    t.p = p;
    t.n = n;
    const uint16_t magic = t.U16(2);
    if (magic != 42 && magic != 43) return false;
    t.big = magic == 43;
    uint64_t off = t.big ? t.U64(8) : t.U32(4);
    for (uint32_t i = 0;; ++i) {
        if (off < 8 || off >= n || i > 100000) return false;
        const uint64_t count = t.big ? (off + 8 <= n ? t.U64(off) : 0) : (off + 2 <= n ? t.U16(off) : 0);
        const uint64_t esz = t.big ? 20 : 12, first = off + (t.big ? 8 : 2);
        if (!count || count > 100000 || first > n || count > (n - first) / esz) return false;
        const uint64_t nextAt = first + count * esz;
        if (i == dir) {
            t.e.clear();
            for (uint64_t k = 0; k < count; ++k) {
                const uint64_t o = first + k * esz;
                Tags::Entry x;
                x.tag = t.U16(o);
                x.type = t.U16(o + 2);
                x.count = t.big ? t.U64(o + 4) : t.U32(o + 4);
                const size_t ts = Tags::TypeSize(x.type);
                if (!ts || !x.count || x.count > n / ts) continue;
                const uint64_t bytes = x.count * ts;
                const uint64_t inl = t.big ? 8 : 4;
                x.at = bytes <= inl ? o + (t.big ? 12 : 8) : (t.big ? t.U64(o + 12) : t.U32(o + 8));
                if (x.at > n || bytes > n - x.at) continue;
                t.e.push_back(x);
            }
            return true;
        }
        if (nextAt + (t.big ? 8 : 4) > n) return false;
        off = t.big ? t.U64(nextAt) : t.U32(nextAt);
    }
}

// ---------------------------------------------------------------------------------------------- WKT
struct Node {
    std::string key;
    std::vector<std::string> values;  // the quoted strings and numbers, in order
    std::vector<Node> kids;
    const Node* Kid(std::string_view k) const
    {
        for (const Node& c : kids)
            if (_stricmp(c.key.c_str(), std::string(k).c_str()) == 0) return &c;
        return nullptr;
    }
    std::string Value(size_t i) const { return i < values.size() ? values[i] : std::string(); }
    double Number(size_t i, double fallback = 0) const
    {
        if (i >= values.size() || values[i].empty()) return fallback;
        char* end = nullptr;
        const double v = std::strtod(values[i].c_str(), &end);
        return end && *end == '\0' ? v : fallback;
    }
};

bool ParseNode(std::string_view s, size_t& at, Node& out, int depth = 0)
{
    const auto skip = [&] { while (at < s.size() && std::isspace(uint8_t(s[at]))) ++at; };
    skip();
    const size_t k0 = at;
    while (at < s.size() && (std::isalnum(uint8_t(s[at])) || s[at] == '_')) ++at;
    out.key.assign(s.substr(k0, at - k0));
    skip();
    if (out.key.empty() || depth > 40) return false;
    if (at >= s.size() || (s[at] != '[' && s[at] != '(')) return true;  // a bare keyword (AXIS's EAST)
    const char close = s[at] == '[' ? ']' : ')';
    ++at;
    for (;;) {
        skip();
        if (at >= s.size()) return false;
        if (s[at] == close) {
            ++at;
            return true;
        }
        if (s[at] == ',') {
            ++at;
            continue;
        }
        if (s[at] == '"') {
            std::string v;
            ++at;
            while (at < s.size()) {
                if (s[at] == '"') {
                    if (at + 1 < s.size() && s[at + 1] == '"') {  // "" stands for a quote
                        v += '"';
                        at += 2;
                        continue;
                    }
                    break;
                }
                v += s[at++];
            }
            ++at;
            out.values.push_back(std::move(v));
        } else if (std::isdigit(uint8_t(s[at])) || s[at] == '-' || s[at] == '+' || s[at] == '.') {
            const size_t v0 = at;
            while (at < s.size() && (std::isalnum(uint8_t(s[at])) || s[at] == '-' || s[at] == '+' || s[at] == '.')) ++at;
            out.values.emplace_back(s.substr(v0, at - v0));
        } else {
            Node kid;
            if (!ParseNode(s, at, kid, depth + 1)) return false;
            if (kid.kids.empty() && kid.values.empty()) out.values.push_back(kid.key);  // EAST, NORTH
            else out.kids.push_back(std::move(kid));
        }
    }
}

std::string Lower(std::string s)
{
    for (char& c : s) c = char(std::tolower(uint8_t(c)));
    return s;
}

// "Transverse_Mercator", "Transverse Mercator", "transverse mercator" alike
std::string Squeeze(const std::string& s)
{
    std::string out;
    for (char c : s)
        if (std::isalnum(uint8_t(c))) out += char(std::tolower(uint8_t(c)));
    return out;
}

// An AUTHORITY["EPSG","n"] or ID["EPSG",n] of a node: n, else 0.
uint32_t EpsgOf(const Node& n)
{
    for (const char* k : {"AUTHORITY", "ID"})
        if (const Node* a = n.Kid(k))
            if (Lower(a->Value(0)) == "epsg") return uint32_t(std::strtoul(a->Value(1).c_str(), nullptr, 10));
    return 0;
}

// The projection of a WKT 1 PROJECTION name (OGC's and ESRI's): its EPSG method, and the EPSG parameter of each of
// the WKT's parameter names.
uint32_t WktMethod(const std::string& name, const Node& projcs)
{
    using namespace geomethod;
    const std::string s = Squeeze(name);
    const auto has = [&](const char* p) {
        for (const Node& k : projcs.kids)
            if (Lower(k.key) == "parameter" && Squeeze(k.Value(0)) == p) return true;
        return false;
    };
    if (s == "transversemercator" || s == "gausskruger") return TransverseMercator;
    if (s == "transversemercatorsouthorientated" || s == "transversemercatorsouthoriented") return TransverseMercatorSouth;
    if (s == "lambertconformalconic1sp") return Lcc1SP;
    if (s == "lambertconformalconic2sp" || s == "lambertconformalconic2spbelgium") return s.size() > 25 ? Lcc2SPBelgium : Lcc2SP;
    if (s == "lambertconformalconic")  // ESRI's: two standard parallels, or a scale and one
        return has("standardparallel2") && !has("scalefactor") ? Lcc2SP : has("standardparallel2") ? Lcc2SP : Lcc1SP;
    if (s == "albersconicequalarea" || s == "albers") return Albers;
    if (s == "mercator1sp") return MercatorA;
    if (s == "mercator2sp") return MercatorB;
    if (s == "mercator") return has("standardparallel1") ? MercatorB : MercatorA;
    if (s == "popularvisualisationpseudomercator" || s == "mercatorauxiliarysphere") return PseudoMercator;
    if (s == "polarstereographic" || s == "stereographicnorthpole" || s == "stereographicsouthpole") return PolarStereoA;  // (B: below)
    if (s == "obliquestereographic" || s == "doublestereographic") return ObliqueStereo;
    if (s == "lambertazimuthalequalarea") return Laea;
    if (s == "cassinisoldner" || s == "cassini") return Cassini;
    if (s == "hotineobliquemercator" || s == "hotineobliquemercatorazimuthnaturalorigin" || s == "rectifiedskeworthomorphicnaturalorigin")
        return HotineA;
    if (s == "hotineobliquemercatorazimuthcenter" || s == "obliquemercator" || s == "rectifiedskeworthomorphiccenter") return HotineB;
    if (s == "equirectangular" || s == "equidistantcylindrical" || s == "platecarree") return EquidistantCylindrical;
    if (s == "cylindricalequalarea" || s == "lambertcylindricalequalarea") return Lcea;
    if (s == "polyconic" || s == "americanpolyconic") return Polyconic;
    if (s == "azimuthalequidistant") return AzimuthalEquidistant;
    if (s == "equalearth") return EqualEarth;
    if (s == "sinusoidal") return Sinusoidal;
    if (s == "millercylindrical") return Miller;
    if (s == "robinson") return Robinson;
    if (s == "vandergrinten" || s == "vandergrinteni") return VanDerGrinten;
    if (s == "stereographic") return Stereographic;
    if (s == "orthographic") return Orthographic;
    if (s == "equidistantconic") return EquidistantConic;
    return 0;
}

uint16_t WktParam(uint32_t method, const std::string& name)
{
    using namespace geomethod;
    const std::string s = Squeeze(name);
    const bool conic2 = method == Lcc2SP || method == Lcc2SPBelgium || method == Lcc2SPMichigan || method == Albers ||
                        method == EquidistantConic;
    const bool hotine = method == HotineA || method == HotineB;
    if (s == "falseeasting") return conic2 ? 8826 : method == HotineB ? 8816 : 8806;
    if (s == "falsenorthing") return conic2 ? 8827 : method == HotineB ? 8817 : 8807;
    if (s == "scalefactor") return hotine ? 8815 : 8805;
    if (s == "standardparallel1") return method == PolarStereoB ? 8832 : 8823;
    if (s == "standardparallel2") return 8824;
    if (s == "centralmeridian" || s == "longitudeoforigin" || s == "longitudeofcenter" || s == "longitudeofcentre") {
        if (conic2) return 8822;
        if (hotine) return 8812;
        if (method == PolarStereoB) return 8833;
        return 8802;
    }
    if (s == "latitudeoforigin" || s == "latitudeofcenter" || s == "latitudeofcentre") {
        if (conic2) return 8821;
        if (hotine) return 8811;
        if (method == PolarStereoB) return 8832;
        return 8801;
    }
    if (s == "azimuth") return 8813;
    if (s == "rectifiedgridangle") return 8814;
    if (s == "ellipsoidscalingfactor") return 1038;
    return 0;
}

// A geographic CRS node (WKT 1 GEOGCS; WKT 2 BASEGEOGCRS, GEOGCRS, BASEGEODCRS, GEODCRS) into crs.
void WktGeog(const Node& g, Crs& crs)
{
    crs.geogName = Utf8ToWide(g.Value(0));
    if (const uint32_t code = EpsgOf(g); code && GeogFromEpsg(code, crs)) {
        crs.geogName = Utf8ToWide(g.Value(0));
    } else {
        const Node* datum = g.Kid("DATUM");
        if (!datum) datum = g.Kid("TRF");
        if (!datum) datum = g.Kid("GEODETICDATUM");
        if (datum) {
            const uint32_t dcode = EpsgOf(*datum);
            if (!dcode || !DatumFromEpsg(dcode, crs)) {
                crs.datumName = Utf8ToWide(datum->Value(0));
                const Node* sph = datum->Kid("SPHEROID");
                if (!sph) sph = datum->Kid("ELLIPSOID");
                if (sph) {
                    if (const uint32_t ecode = EpsgOf(*sph); !ecode || !EllipsoidFromEpsg(ecode, crs)) {
                        crs.ellipsoidName = Utf8ToWide(sph->Value(0));
                        double unit = 1;
                        if (const Node* u = sph->Kid("LENGTHUNIT")) unit = u->Number(1, 1);
                        crs.a = sph->Number(1) * unit;
                        crs.invf = sph->Number(2);
                    }
                }
                // GDAL's names for WGS 84's datum
                const std::string dn = Squeeze(datum->Value(0));
                crs.wgs84 = dn == "wgs1984" || dn == "dwgs1984" || dn == "worldgeodeticsystem1984" || dn == "worldgeodeticsystem1984ensemble";
            }
            if (const Node* tw = datum->Kid("TOWGS84"); tw && tw->values.size() >= 3) {
                for (size_t i = 0; i < 7; ++i) crs.helmert[i] = tw->Number(i);
                crs.toWgs84 = true;
            }
        }
        if (const Node* pm = g.Kid("PRIMEM"); pm) {
            const uint32_t pcode = EpsgOf(*pm);
            if (!pcode || !PrimeMeridianFromEpsg(pcode, crs)) {
                double unit = 1;  // WKT 1: degrees; WKT 2: its ANGLEUNIT
                if (const Node* u = pm->Kid("ANGLEUNIT")) unit = u->Number(1, kDeg) / kDeg;
                crs.pm = pm->Number(1) * unit;
                crs.pmName = Utf8ToWide(pm->Value(0));
            }
        }
    }
    if (const Node* u = g.Kid("UNIT"); u && u->Number(1) > 0) {
        crs.angularUnit = u->Number(1) / kDeg;
        crs.angularUnitName = Utf8ToWide(u->Value(0));
    }
    if (const Node* cs = g.Kid("CS"); cs)  // WKT 2: the unit is in the axes (or after CS)
        (void)cs;
    if (const Node* u = g.Kid("ANGLEUNIT"); u && u->Number(1) > 0) {
        crs.angularUnit = u->Number(1) / kDeg;
        crs.angularUnitName = Utf8ToWide(u->Value(0));
    }
}

bool CrsFromNode(const Node& top, Crs& crs)
{
    const std::string key = Lower(top.key);
    if (key == "compd_cs" || key == "compoundcrs") {
        bool ok = false;
        for (const Node& k : top.kids) {
            const std::string kk = Lower(k.key);
            if (kk == "vert_cs" || kk == "vertcrs" || kk == "verticalcrs") {
                crs.vertName = Utf8ToWide(k.Value(0));
                if (const uint32_t v = EpsgOf(k)) VerticalFromEpsg(v, crs);
            } else if (!ok) ok = CrsFromNode(k, crs);
        }
        if (ok) crs.name = Utf8ToWide(top.Value(0));
        return ok;
    }
    const bool projected = key == "projcs" || key == "projcrs" || key == "projectedcrs";
    const bool geographic = key == "geogcs" || key == "geogcrs" || key == "geographiccrs" || key == "geodcrs" || key == "geodeticcrs";
    if (key == "geoccs") {
        crs.kind = Crs::Kind::Geocentric;
        crs.name = Utf8ToWide(top.Value(0));
        return true;
    }
    if (key == "local_cs" || key == "engcrs" || key == "engineeringcrs") {  // a local grid: not on the earth
        crs.kind = Crs::Kind::Other;
        crs.name = Utf8ToWide(top.Value(0));
        return true;
    }
    if (!projected && !geographic) return false;
    const std::wstring name = Utf8ToWide(top.Value(0));
    // A CRS EPSG defines: the table's (its name as the WKT gives it)
    if (const uint32_t code = EpsgOf(top); code && CrsFromEpsg(code, crs)) {
        crs.name = name;
        return true;
    }
    crs.name = name;
    if (geographic) {
        crs.kind = Crs::Kind::Geographic;
        WktGeog(top, crs);
        return crs.HasEllipsoid();
    }
    crs.kind = Crs::Kind::Projected;
    const Node* g = nullptr;
    for (const char* k : {"GEOGCS", "BASEGEOGCRS", "BASEGEODCRS", "GEOGCRS", "GEODCRS"})
        if (!g) g = top.Kid(k);
    if (g) WktGeog(*g, crs);
    // WKT 2: CONVERSION[METHOD[..., ID[EPSG, m]], PARAMETER[..., v, unit, ID[EPSG, p]]]
    if (const Node* conv = top.Kid("CONVERSION")) {
        crs.conversionName = Utf8ToWide(conv->Value(0));
        if (const uint32_t c = EpsgOf(*conv); c && ConversionFromEpsg(c, crs)) {
        } else if (const Node* m = conv->Kid("METHOD")) {
            crs.methodName = Utf8ToWide(m->Value(0));
            crs.method = EpsgOf(*m);
            if (!crs.method) crs.method = WktMethod(m->Value(0), *conv);
            for (const Node& p : conv->kids) {
                if (Lower(p.key) != "parameter") continue;
                uint16_t code = uint16_t(EpsgOf(p));
                if (!code) code = WktParam(crs.method, p.Value(0));
                double v = p.Number(1);
                if (const Node* u = p.Kid("ANGLEUNIT")) v *= u->Number(1, kDeg) / kDeg;
                else if (const Node* lu = p.Kid("LENGTHUNIT")) v *= lu->Number(1, 1);
                else if (const Node* su = p.Kid("SCALEUNIT")) v *= su->Number(1, 1);
                if (code) crs.SetParam(code, v);
            }
        }
        for (const Node& k : top.kids)  // the axes' unit
            if (Lower(k.key) == "lengthunit") crs.linearUnit = k.Number(1, 1), crs.linearUnitName = Utf8ToWide(k.Value(0));
        for (const Node& k : top.kids)
            if (Lower(k.key) == "axis")
                if (const Node* lu = k.Kid("LENGTHUNIT")) crs.linearUnit = lu->Number(1, 1), crs.linearUnitName = Utf8ToWide(lu->Value(0));
        if (crs.methodName.empty()) crs.methodName = MethodName(crs.method);
        return crs.HasEllipsoid();
    }
    // WKT 1
    if (const Node* pr = top.Kid("PROJECTION")) {
        crs.methodName = Utf8ToWide(pr->Value(0));
        crs.method = WktMethod(pr->Value(0), top);
        const std::string esri = Squeeze(pr->Value(0));
        for (const Node& p : top.kids)
            if (Lower(p.key) == "parameter")
                if (const uint16_t code = WktParam(crs.method, p.Value(0))) crs.SetParam(code, p.Number(1));
        // Polar stereographic: a pole's latitude of origin is variant A, another variant B's standard parallel
        if (crs.method == geomethod::PolarStereoA) {
            double lat = crs.Param(8801, esri == "stereographicsouthpole" ? -90 : 90);
            if (crs.HasParam(8823)) lat = crs.Param(8823);  // ESRI's standard parallel
            if (std::abs(std::abs(lat) - 90) > 1e-9) {
                crs.method = geomethod::PolarStereoB;
                const double lon = crs.Param(8802);
                crs.params.erase(std::remove_if(crs.params.begin(), crs.params.end(),
                                                [](const auto& q) { return q.first == 8801 || q.first == 8802 || q.first == 8823 || q.first == 8805; }),
                                 crs.params.end());
                crs.SetParam(8832, lat);
                crs.SetParam(8833, lon);
            } else crs.SetParam(8801, lat);
        }
        // ESRI's Lambert with one standard parallel: 1SP at that latitude
        if (crs.method == geomethod::Lcc1SP && !crs.HasParam(8801) && crs.HasParam(8823)) crs.SetParam(8801, crs.Param(8823));
        if (crs.method == geomethod::Lcc2SP && !crs.HasParam(8821) && crs.HasParam(8801)) crs.SetParam(8821, crs.Param(8801));
        if (crs.method == geomethod::Lcc2SP && !crs.HasParam(8822) && crs.HasParam(8802)) crs.SetParam(8822, crs.Param(8802));
    }
    if (const Node* u = top.Kid("UNIT"); u && u->Number(1) > 0) {
        crs.linearUnit = u->Number(1);
        crs.linearUnitName = Utf8ToWide(u->Value(0));
    }
    if (crs.method) crs.methodName = MethodName(crs.method);
    return crs.HasEllipsoid();
}

// ---------------------------------------------------------------------------------------------- GeoKeys
enum : uint16_t {
    GTModelType = 1024, GTRasterType = 1025, GTCitation = 1026,
    GeographicType = 2048, GeogCitation = 2049, GeogGeodeticDatum = 2050, GeogPrimeMeridian = 2051,
    GeogLinearUnits = 2052, GeogLinearUnitSize = 2053, GeogAngularUnits = 2054, GeogAngularUnitSize = 2055,
    GeogEllipsoid = 2056, GeogSemiMajorAxis = 2057, GeogSemiMinorAxis = 2058, GeogInvFlattening = 2059,
    GeogPrimeMeridianLong = 2061, GeogTOWGS84 = 2062,
    ProjectedCSType = 3072, PCSCitation = 3073, Projection = 3074, ProjCoordTrans = 3075, ProjLinearUnits = 3076,
    ProjLinearUnitSize = 3077, ProjStdParallel1 = 3078, ProjStdParallel2 = 3079, ProjNatOriginLong = 3080,
    ProjNatOriginLat = 3081, ProjFalseEasting = 3082, ProjFalseNorthing = 3083, ProjFalseOriginLong = 3084,
    ProjFalseOriginLat = 3085, ProjFalseOriginEasting = 3086, ProjFalseOriginNorthing = 3087, ProjCenterLong = 3088,
    ProjCenterLat = 3089, ProjCenterEasting = 3090, ProjCenterNorthing = 3091, ProjScaleAtNatOrigin = 3092,
    ProjScaleAtCenter = 3093, ProjAzimuthAngle = 3094, ProjStraightVertPoleLong = 3095, ProjRectifiedGridAngle = 3096,
    VerticalCSType = 4096, VerticalCitation = 4097, VerticalDatum = 4098, VerticalUnits = 4099,
};

struct GeoKeys {
    struct Key {
        uint16_t loc = 0, count = 0, off = 0;
    };
    std::map<uint16_t, Key> keys;
    std::vector<double> dbl;
    std::string ascii;

    bool Has(uint16_t k) const { return keys.count(k) != 0; }
    int Short(uint16_t k, int fallback = 0) const
    {
        const auto it = keys.find(k);
        return it != keys.end() && it->second.loc == 0 ? it->second.off : fallback;
    }
    bool Double(uint16_t k, double& v, size_t i = 0) const
    {
        const auto it = keys.find(k);
        if (it == keys.end() || it->second.loc != 34736 || i >= it->second.count || size_t(it->second.off) + i >= dbl.size()) return false;
        v = dbl[it->second.off + i];
        return true;
    }
    std::string Ascii(uint16_t k) const
    {
        const auto it = keys.find(k);
        if (it == keys.end() || it->second.loc != 34737 || it->second.off >= ascii.size()) return {};
        std::string s = ascii.substr(it->second.off, it->second.count);
        while (!s.empty() && (s.back() == '|' || s.back() == '\0' || s.back() == ' ')) s.pop_back();
        return s;
    }
};

// A unit of a GeoKey: its EPSG code, else the size given in the size key (metres or radians in a unit).
void KeyUnit(const GeoKeys& k, uint16_t unitKey, uint16_t sizeKey, bool angle, double& factor, std::wstring& name, bool& dms)
{
    dms = false;
    const int code = k.Short(unitKey);
    bool isAngle = false;
    if (code && code != 32767 && UnitFromEpsg(uint32_t(code), factor, isAngle, name, &dms) && isAngle == angle) return;
    double size;
    if (k.Double(sizeKey, size) && size > 0) {
        factor = angle ? size / kDeg : size;
        name = L"user-defined";
        return;
    }
    factor = 1;
    name = angle ? L"degree" : L"metre";
}

double FromDms(double v)  // EPSG 9110's DDD.MMSSsss
{
    const double s = v < 0 ? -1 : 1;
    v = std::abs(v);
    const double d = std::floor(v);
    const double m = std::floor(std::round((v - d) * 100 * 1e8) / 1e8);
    const double sec = (v - d) * 10000 - m * 100;
    return s * (d + m / 60 + sec / 3600);
}

// A CRS of the file's own from its keys: the projection's method and parameters (as libgeotiff's GTIFFetchProjParms
// reads each coordinate transformation's keys).
void UserProjection(const GeoKeys& k, Crs& crs, double angular, bool dms, double linear)
{
    using namespace geomethod;
    const auto ang = [&](std::initializer_list<uint16_t> keys, double& v) {
        for (uint16_t key : keys)
            if (k.Double(key, v)) {
                v = dms ? FromDms(v) : v * angular;
                return true;
            }
        return false;
    };
    const auto len = [&](std::initializer_list<uint16_t> keys, double& v) {
        for (uint16_t key : keys)
            if (k.Double(key, v)) {
                v *= linear;
                return true;
            }
        return false;
    };
    const auto num = [&](std::initializer_list<uint16_t> keys, double& v) {
        for (uint16_t key : keys)
            if (k.Double(key, v)) return true;
        return false;
    };
    double v;
    // the parameter code from the first of keys the file has (angles, lengths, scales)
    const auto A = [&](uint16_t code, std::initializer_list<uint16_t> keys) { if (ang(keys, v)) crs.SetParam(code, v); };
    const auto L = [&](uint16_t code, std::initializer_list<uint16_t> keys) { if (len(keys, v)) crs.SetParam(code, v); };
    const auto N = [&](uint16_t code, std::initializer_list<uint16_t> keys) { if (num(keys, v)) crs.SetParam(code, v); };
    const int ct = k.Short(ProjCoordTrans);
    // libgeotiff's order of the keys: the origin's latitude and longitude (natural origin, false origin, centre),
    // the false easting and northing (false, centre, false origin), the scale (natural origin, centre)
#define LAT_KEYS {ProjNatOriginLat, ProjFalseOriginLat, ProjCenterLat}
#define LON_KEYS {ProjNatOriginLong, ProjFalseOriginLong, ProjCenterLong}
#define FE_KEYS {ProjFalseEasting, ProjCenterEasting, ProjFalseOriginEasting}
#define FN_KEYS {ProjFalseNorthing, ProjCenterNorthing, ProjFalseOriginNorthing}
#define SCALE_KEYS {ProjScaleAtNatOrigin, ProjScaleAtCenter}
    const auto offsets = [&](uint16_t e, uint16_t n) {
        L(e, FE_KEYS);
        L(n, FN_KEYS);
    };
    const auto natural = [&](uint32_t method, bool scale) {  // origin, scale, false easting and northing
        crs.method = method;
        A(8801, LAT_KEYS);
        A(8802, LON_KEYS);
        if (scale) N(8805, SCALE_KEYS);
        offsets(8806, 8807);
    };
    static const struct {
        int ct;
        const wchar_t* name;
    } kNames[] = {{1, L"Transverse Mercator"}, {2, L"Transverse Mercator (modified Alaska)"}, {3, L"Oblique Mercator"},
                  {4, L"Laborde Oblique Mercator"}, {5, L"Rosenmund Oblique Mercator"}, {6, L"Oblique Mercator (spherical)"},
                  {7, L"Mercator"}, {8, L"Lambert Conic Conformal (2SP)"}, {9, L"Lambert Conic Conformal (1SP)"},
                  {10, L"Lambert Azimuthal Equal Area"}, {11, L"Albers Equal Area"}, {12, L"Azimuthal Equidistant"},
                  {13, L"Equidistant Conic"}, {14, L"Stereographic"}, {15, L"Polar Stereographic"},
                  {16, L"Oblique Stereographic"}, {17, L"Equirectangular"}, {18, L"Cassini-Soldner"}, {19, L"Gnomonic"},
                  {20, L"Miller Cylindrical"}, {21, L"Orthographic"}, {22, L"Polyconic"}, {23, L"Robinson"},
                  {24, L"Sinusoidal"}, {25, L"Van der Grinten"}, {26, L"New Zealand Map Grid"},
                  {27, L"Transverse Mercator (South Orientated)"}, {28, L"Cylindrical Equal Area"},
                  {9815, L"Hotine Oblique Mercator (variant B)"}};
    for (const auto& n : kNames)
        if (n.ct == ct) crs.methodName = n.name;
    switch (ct) {
    case 1: natural(TransverseMercator, true); break;
    case 27: natural(TransverseMercatorSouth, true); break;
    case 16: natural(ObliqueStereo, true); break;
    case 9: natural(Lcc1SP, true); break;
    case 22: natural(Polyconic, false); break;
    case 18: natural(Cassini, false); break;
    case 10: natural(Laea, false); break;
    case 14: natural(Stereographic, true); break;
    case 21: natural(Orthographic, false); break;
    case 12: natural(AzimuthalEquidistant, false); break;
    case 7: {
        // a standard parallel makes it GDAL's Mercator_2SP (when the scale is not given otherwise)
        double scale = 1;
        num(SCALE_KEYS, scale);
        if (k.Has(ProjStdParallel1) && scale == 1) {
            crs.method = MercatorB;
            A(8823, {ProjStdParallel1});
            A(8802, LON_KEYS);
            offsets(8806, 8807);
        } else natural(MercatorA, true);
        break;
    }
    case 8: case 11: case 13:
        crs.method = ct == 8 ? Lcc2SP : ct == 11 ? Albers : EquidistantConic;
        A(8823, {ProjStdParallel1});
        A(8824, {ProjStdParallel2});
        A(8821, LAT_KEYS);
        A(8822, LON_KEYS);
        offsets(8826, 8827);
        break;
    case 15: {
        double lat = 90, lon = 0, scale = 1;
        ang(LAT_KEYS, lat);
        ang({ProjStraightVertPoleLong, ProjNatOriginLong, ProjFalseOriginLong, ProjCenterLong}, lon);
        num(SCALE_KEYS, scale);
        if (std::abs(std::abs(lat) - 90) < 1e-9) {
            crs.method = PolarStereoA;
            crs.SetParam(8801, lat);
            crs.SetParam(8802, lon);
            crs.SetParam(8805, scale);
        } else {
            crs.method = PolarStereoB;
            crs.SetParam(8832, lat);
            crs.SetParam(8833, lon);
        }
        offsets(8806, 8807);
        break;
    }
    case 17:
        natural(EquidistantCylindrical, false);
        A(8823, {ProjStdParallel1});
        break;
    case 28:
        crs.method = Lcea;
        A(8823, {ProjStdParallel1});
        A(8802, LON_KEYS);
        offsets(8806, 8807);
        break;
    case 3: case 9815: {
        const bool b = ct == 9815;
        crs.method = b ? HotineB : HotineA;
        A(8811, LAT_KEYS);
        A(8812, LON_KEYS);
        double az = 0, skew = 90;  // (libgeotiff's defaults)
        ang({ProjAzimuthAngle}, az);
        ang({ProjRectifiedGridAngle}, skew);
        crs.SetParam(8813, az);
        crs.SetParam(8814, skew);
        N(8815, SCALE_KEYS);
        offsets(uint16_t(b ? 8816 : 8806), uint16_t(b ? 8817 : 8807));
        break;
    }
    case 24: case 20: case 23: case 25:
        crs.method = ct == 24 ? Sinusoidal : ct == 20 ? Miller : ct == 23 ? Robinson : VanDerGrinten;
        A(8802, LON_KEYS);
        offsets(8806, 8807);
        break;
#undef LAT_KEYS
#undef LON_KEYS
#undef FE_KEYS
#undef FN_KEYS
#undef SCALE_KEYS
    default:  // not computed here (methodName says which); its parameters as they are, for the info panel
        crs.method = 0;
        break;
    }
    if (crs.method) crs.methodName = MethodName(crs.method);
}

// ERDAS IMAGINE's citations: "IMAGINE GeoTIFF Support\nCopyright ...\nProjection Name = UTM\nUnits = meters\n..." to
// "Projection Name = UTM; Units = meters" (its banner and version lines left out); name gets the projection's name
std::string TidyCitation(const std::string& citation, std::string* name = nullptr)
{
    if (citation.rfind("IMAGINE GeoTIFF Support", 0) != 0) return citation;
    std::string out;
    size_t at = 0;
    while (at < citation.size()) {
        size_t end = citation.find('\n', at);
        if (end == std::string::npos) end = citation.size();
        std::string line = citation.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (std::isspace(uint8_t(line.back())) || line.back() == '|')) line.pop_back();
        if (line.find(" = ") == std::string::npos || line.rfind("GeoTIFF Units", 0) == 0 || line.find("$Revision") != std::string::npos)
            continue;
        if (name && line.rfind("Projection Name = ", 0) == 0 && line.substr(18) != "Unknown") *name = line.substr(18);
        out += (out.empty() ? "" : "; ") + line;
    }
    return out;
}

// ERDAS IMAGINE's citations name the units ("Units = us_survey_feet"); GDAL takes them when no key does
bool ImagineUnits(const std::string& citation, double& factor, std::wstring& name)
{
    if (citation.find("IMAGINE GeoTIFF") == std::string::npos) return false;
    size_t at = 0;
    while ((at = citation.find("Units = ", at)) != std::string::npos) {
        const bool geotiff = at >= 8 && citation.compare(at - 8, 8, "GeoTIFF ") == 0;
        at += 8;
        if (geotiff) continue;
        std::string u;
        while (at < citation.size() && !std::isspace(static_cast<unsigned char>(citation[at])) && citation[at] != '|')
            u += char(std::tolower(static_cast<unsigned char>(citation[at++])));
        if (u.rfind("us_survey_feet", 0) == 0) factor = 1200.0 / 3937, name = L"US survey foot";
        else if (u.rfind("international_feet", 0) == 0 || u.rfind("feet", 0) == 0) factor = 0.3048, name = L"foot";
        else if (u.rfind("meters", 0) == 0) factor = 1, name = L"metre";
        else return false;
        return true;
    }
    return false;
}

bool CrsFromKeys(const GeoKeys& k, GeoRef& g)
{
    Crs& crs = g.crs;
    int model = k.Short(GTModelType);
    const int pcs = k.Short(ProjectedCSType), gcs = k.Short(GeographicType);
    if (!model) model = pcs ? 1 : gcs ? 2 : 0;
    const std::string rawCitation = k.Ascii(GTCitation) + "\n" + k.Ascii(PCSCitation);
    std::string imagineName;
    std::string citation = TidyCitation(k.Ascii(GTCitation), &imagineName);
    std::string pcsCitation = TidyCitation(k.Ascii(PCSCitation), &imagineName), geogCitation = k.Ascii(GeogCitation);
    // ESRI writes its WKT in a citation: "ESRI PE String = PROJCS[...]"
    for (const std::string* c : {&citation, &pcsCitation}) {
        const size_t at = c->find("ESRI PE String = ");
        if (at == std::string::npos || (pcs && pcs != 32767)) continue;
        Crs w;
        if (CrsFromWkt(c->substr(at + 17), w)) {
            crs = w;
            g.citation = Utf8ToWide(*c);
            return true;
        }
    }
    if (model == 3) {
        crs.kind = Crs::Kind::Geocentric;
        crs.name = L"geocentric";
        return true;
    }
    if (model != 1 && model != 2) {
        crs.kind = Crs::Kind::Other;
        crs.name = !imagineName.empty() ? Utf8ToWide(imagineName)
                   : citation.empty() || citation.find(" = ") != std::string::npos ? L"none (model type " + std::to_wstring(model) + L")"
                                                                                    : Utf8ToWide(citation);
        if (citation.find(" = ") != std::string::npos) g.citation = Utf8ToWide(citation);
        return model != 0;
    }
    // A CRS EPSG defines
    if (model == 1 && pcs > 0 && pcs != 32767 && CrsFromEpsg(uint32_t(pcs), crs)) {
        if (!citation.empty() && Utf8ToWide(citation) != crs.name) g.citation = Utf8ToWide(citation);
        // its coordinates in other units than EPSG's (as GDAL takes the units key): the same CRS, in those units
        double lf = 1;
        std::wstring lname;
        bool ldms;
        const bool keyed = k.Has(ProjLinearUnits) || k.Has(ProjLinearUnitSize);
        if (keyed) KeyUnit(k, ProjLinearUnits, ProjLinearUnitSize, false, lf, lname, ldms);
        if (keyed || ImagineUnits(rawCitation, lf, lname)) {
            if (std::abs(lf - crs.linearUnit) > 1e-12 * lf) {
                crs.linearUnit = lf;
                crs.linearUnitName = lname;
                crs.name += L" (in " + lname + L")";
                crs.epsg = 0;
            }
        }
    } else if (model == 2 && gcs > 0 && gcs != 32767 && CrsFromEpsg(uint32_t(gcs), crs)) {
        if (!citation.empty() && Utf8ToWide(citation) != crs.name) g.citation = Utf8ToWide(citation);
    } else {
        // Its own: the geographic CRS (EPSG's, else its datum, ellipsoid, prime meridian), then the projection
        bool geogOk = gcs > 0 && gcs != 32767 && GeogFromEpsg(uint32_t(gcs), crs);
        if (!geogOk) {
            int datum = k.Short(GeogGeodeticDatum);
            if (datum >= 4000 && datum < 5000) datum += 2000;  // (a geographic CRS's code given for its datum)
            bool datumOk = datum > 0 && datum != 32767 && DatumFromEpsg(uint32_t(datum), crs);
            if (!datumOk) {
                const int ell = k.Short(GeogEllipsoid);
                if (!(ell > 0 && ell != 32767 && EllipsoidFromEpsg(uint32_t(ell), crs))) {
                    double lf = 1, a = 0, b = 0, invf = 0;
                    std::wstring lname;
                    bool dms;
                    KeyUnit(k, GeogLinearUnits, GeogLinearUnitSize, false, lf, lname, dms);
                    if (k.Double(GeogSemiMajorAxis, a)) {
                        crs.a = a * lf;
                        if (k.Double(GeogInvFlattening, invf)) crs.invf = invf;
                        else if (k.Double(GeogSemiMinorAxis, b) && b > 0) crs.invf = a == b ? 0 : a / (a - b);
                        crs.ellipsoidName = L"user-defined";
                    }
                }
                if (datum && datum != 32767) g.warning = "unknown datum " + std::to_string(datum);
                if (crs.a == 6378137.0 && std::abs(crs.invf - 298.257223563) < 1e-6) crs.wgs84 = true;
            }
            crs.geogName = geogCitation.empty() ? (crs.datumName.empty() ? L"user-defined" : crs.datumName) : Utf8ToWide(geogCitation);
            const int pm = k.Short(GeogPrimeMeridian);
            if (pm && pm != 32767) PrimeMeridianFromEpsg(uint32_t(pm), crs);
        }
        double af = 1;
        bool dms = false;
        std::wstring aname;
        KeyUnit(k, GeogAngularUnits, GeogAngularUnitSize, true, af, aname, dms);
        if (k.Has(GeogAngularUnits) || k.Has(GeogAngularUnitSize)) {
            crs.angularUnit = dms ? 1 : af;
            crs.angularUnitName = aname;
        }
        double pml;
        if (k.Double(GeogPrimeMeridianLong, pml)) crs.pm = dms ? FromDms(pml) : pml * af;
        double tw[7] = {};
        size_t ntw = 0;
        for (; ntw < 7 && k.Double(GeogTOWGS84, tw[ntw], ntw); ++ntw) {}
        if (ntw == 3 || ntw == 7) {
            std::copy(tw, tw + 7, crs.helmert);
            crs.toWgs84 = true;
        }
        if (model == 2) {
            crs.kind = Crs::Kind::Geographic;
            crs.name = crs.geogName;
            if (crs.name.empty() && !citation.empty()) crs.name = Utf8ToWide(citation);
        } else if (!k.Has(Projection) && !k.Has(ProjCoordTrans)) {
            // projected, but with no projection: a local grid (GDAL's LOCAL_CS)
            crs.kind = Crs::Kind::Other;
            crs.name = !imagineName.empty() ? Utf8ToWide(imagineName) + L" (no projection given)"
                       : !pcsCitation.empty() ? Utf8ToWide(pcsCitation) : !citation.empty() ? Utf8ToWide(citation) : L"local grid";
        } else {
            crs.kind = Crs::Kind::Projected;
            double lf = 1;
            std::wstring lname;
            bool ldms;
            KeyUnit(k, ProjLinearUnits, ProjLinearUnitSize, false, lf, lname, ldms);
            crs.linearUnit = lf;
            crs.linearUnitName = lname;
            const int conv = k.Short(Projection);
            if (!(conv > 0 && conv != 32767 && ConversionFromEpsg(uint32_t(conv), crs)))
                UserProjection(k, crs, crs.angularUnit, dms, lf);
            crs.name = !imagineName.empty() ? Utf8ToWide(imagineName)
                       : !pcsCitation.empty() && pcsCitation != citation ? Utf8ToWide(pcsCitation)
                       : !citation.empty() && imagineName.empty() && citation.find(" = ") == std::string::npos ? Utf8ToWide(citation)
                       : L"user-defined (" + (crs.methodName.empty() ? std::wstring(L"no projection") : crs.methodName) + L")";
        }
        if (!citation.empty() && Utf8ToWide(citation) != crs.name) g.citation = Utf8ToWide(citation);
    }
    // The vertical CRS of a compound one
    const int vcs = k.Short(VerticalCSType);
    if (vcs > 0 && vcs != 32767) VerticalFromEpsg(uint32_t(vcs), crs);
    else if (const std::string vc = k.Ascii(VerticalCitation); !vc.empty()) crs.vertName = Utf8ToWide(vc);
    if (const int vu = k.Short(VerticalUnits); vu && vu != 32767 && (vcs <= 0 || vcs == 32767)) {
        double f;
        bool angle;
        std::wstring name;
        if (UnitFromEpsg(uint32_t(vu), f, angle, name) && !angle) crs.vertUnit = f, crs.vertUnitName = name;
    }
    return true;
}

// GDAL's metadata (tag 42112, an .aux.xml's): each band's description, scale, offset and unit.
void TakeGdalMetadata(const std::string& xml, GeoRef& g)
{
    size_t at = 0;
    for (;;) {
        const size_t i = xml.find("<Item", at);
        if (i == std::string::npos) break;
        const size_t gt = xml.find('>', i), end = xml.find("</Item>", i);
        if (gt == std::string::npos || end == std::string::npos || end < gt) break;
        at = end + 7;
        const std::string head = xml.substr(i, gt - i), value = xml.substr(gt + 1, end - gt - 1);
        const auto attr = [&](const char* name) {
            const std::string key = std::string(name) + "=\"";
            const size_t p = head.find(key);
            if (p == std::string::npos) return std::string();
            const size_t q = head.find('"', p + key.size());
            return q == std::string::npos ? std::string() : head.substr(p + key.size(), q - p - key.size());
        };
        const std::string sample = attr("sample"), role = Lower(attr("role")), name = Lower(attr("name"));
        if (sample.empty()) continue;
        const size_t b = size_t(std::strtoul(sample.c_str(), nullptr, 10));
        if (b > 4096) continue;
        if (g.bands.size() <= b) g.bands.resize(b + 1);
        GeoRef::Band& band = g.bands[b];
        if (role == "description" || (role.empty() && name == "description")) band.name = Utf8ToWide(value);
        else if (role == "scale") band.scale = std::strtod(value.c_str(), nullptr), band.scaled = true;
        else if (role == "offset") band.offset = std::strtod(value.c_str(), nullptr), band.scaled = true;
        else if (role == "unittype") band.unit = Utf8ToWide(value);
        else if (role == "colorinterp") band.color = Lower(value);
    }
}

// The text of an XML element <tag ...>text</tag> at or after from (empty: none)
std::string Element(const std::string& xml, const char* tag, size_t from = 0, size_t* after = nullptr)
{
    const std::string open = std::string("<") + tag;
    size_t i = xml.find(open, from);
    while (i != std::string::npos && !(xml[i + open.size()] == '>' || xml[i + open.size()] == ' ')) i = xml.find(open, i + 1);
    if (i == std::string::npos) return {};
    const size_t gt = xml.find('>', i);
    const std::string close = std::string("</") + tag + ">";
    const size_t end = gt == std::string::npos ? std::string::npos : xml.find(close, gt);
    if (end == std::string::npos) return {};
    if (after) *after = end + close.size();
    std::string s = xml.substr(gt + 1, end - gt - 1);
    // the entities GDAL writes
    for (const auto& [from2, to] : {std::pair<const char*, const char*>{"&quot;", "\""}, {"&lt;", "<"}, {"&gt;", ">"}, {"&apos;", "'"}, {"&amp;", "&"}}) {
        size_t p = 0;
        while ((p = s.find(from2, p)) != std::string::npos) {
            s.replace(p, std::strlen(from2), to);
            p += std::strlen(to);
        }
    }
    return s;
}

bool ReadText(const std::wstring& path, std::string& out, size_t limit = 16 << 20)
{
    MappedFile f(path);
    if (!f.data || f.size > limit) return false;
    out.assign(reinterpret_cast<const char*>(f.data), f.size);
    if (out.size() >= 3 && uint8_t(out[0]) == 0xEF && uint8_t(out[1]) == 0xBB && uint8_t(out[2]) == 0xBF) out.erase(0, 3);
    return true;
}

bool Exists(const std::wstring& path)
{
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

}  // namespace

bool CrsFromWkt(const std::string& text, Crs& out)
{
    std::string s = text;
    while (!s.empty() && std::isspace(uint8_t(s.back()))) s.pop_back();
    size_t lead = 0;
    while (lead < s.size() && std::isspace(uint8_t(s[lead]))) ++lead;
    s.erase(0, lead);
    // "EPSG:32652", as GDAL's .aux.xml may hold
    if (_strnicmp(s.c_str(), "EPSG:", 5) == 0) return CrsFromEpsg(uint32_t(std::strtoul(s.c_str() + 5, nullptr, 10)), out);
    Node top;
    size_t at = 0;
    if (!ParseNode(s, at, top)) return false;
    Crs crs;
    if (!CrsFromNode(top, crs)) return false;
    crs.wkt = std::move(s);
    out = std::move(crs);
    return true;
}

bool ReadTiffGeoRef(const uint8_t* data, size_t size, uint32_t page, GeoRef& out)
{
    Tags t;
    if (!ReadTags(data, size, TiffPageDirectory(data, size, page), t)) return false;
    GeoRef g;
    if (const Tags::Entry* w = t.Find(256)) g.width = uint32_t(t.Num(*w, 0));
    if (const Tags::Entry* h = t.Find(257)) g.height = uint32_t(t.Num(*h, 0));
    const std::vector<double> scale = t.Nums(33550, 3), tie = t.Nums(33922), matrix = t.Nums(34264, 16);
    const std::vector<double> dir = t.Nums(34735);
    g.rpc = t.Find(50844) != nullptr;
    TakeGdalMetadata(t.Text(42112), g);
    if (dir.size() < 4 && tie.empty() && matrix.empty()) {
        if (g.bands.empty() && !g.rpc) return false;
        out = std::move(g);
        return true;  // GDAL's band metadata alone (or RPC): no place on the earth
    }
    // the keys
    GeoKeys k;
    if (dir.size() >= 4) {
        const size_t count = size_t(dir[3]);
        for (size_t i = 0; i < count && 4 + i * 4 + 3 < dir.size(); ++i) {
            const size_t o = 4 + i * 4;
            k.keys[uint16_t(dir[o])] = {uint16_t(dir[o + 1]), uint16_t(dir[o + 2]), uint16_t(dir[o + 3])};
        }
        k.dbl = t.Nums(34736);
        k.ascii = t.Text(34737);
    }
    g.source = L"GeoTIFF keys";
    if (!k.keys.empty()) {
        CrsFromKeys(k, g);
        auto keys = std::make_shared<GeoKeyTags>();
        for (const double v : dir) keys->directory.push_back(uint16_t(v));
        keys->doubles = k.dbl;
        keys->ascii = k.ascii;
        g.keys = std::move(keys);
    }
    g.pixelIsPoint = k.Short(GTRasterType) == 2;
    // the transform: ModelTransformation, else one tiepoint and the pixel scale, else ground control points
    if (matrix.size() == 16) {
        g.hasTransform = true;
        g.gt[0] = matrix[3], g.gt[1] = matrix[0], g.gt[2] = matrix[1];
        g.gt[3] = matrix[7], g.gt[4] = matrix[4], g.gt[5] = matrix[5];
    } else if (tie.size() >= 6 && scale.size() >= 2 && (tie.size() == 6 || tie.size() / 6 == 1)) {
        g.hasTransform = true;
        g.gt[1] = scale[0], g.gt[2] = 0;
        g.gt[4] = 0, g.gt[5] = -std::abs(scale[1]);  // (a negative scale taken as positive, as GDAL takes it)
        g.gt[0] = tie[3] - tie[0] * g.gt[1];
        g.gt[3] = tie[4] - tie[1] * g.gt[5];
    } else if (tie.size() >= 6) {
        for (size_t i = 0; i + 5 < tie.size(); i += 6) g.gcps.push_back({tie[i], tie[i + 1], tie[i + 3], tie[i + 4], tie[i + 5]});
        if (g.gcps.size() == 1 && scale.size() >= 2) g.gcps.clear();
    }
    if (g.hasTransform && g.pixelIsPoint) {  // GDAL moves a PixelIsPoint file's transform half a pixel
        g.gt[0] -= 0.5 * g.gt[1] + 0.5 * g.gt[2];
        g.gt[3] -= 0.5 * g.gt[4] + 0.5 * g.gt[5];
    }
    if (g.pixelIsPoint)  // and its ground control points (on the pixels' centres)
        for (GeoRef::Gcp& p : g.gcps) p.px += 0.5, p.py += 0.5;
    out = std::move(g);
    return true;
}

namespace {

// An attribute of an element's start tag: name="value" (entities as Element turns them)
std::string Attr(const std::string& tag, const char* name)
{
    const std::string key = std::string(" ") + name + "=";
    const size_t i = tag.find(key);
    if (i == std::string::npos || i + key.size() >= tag.size()) return {};
    const char q = tag[i + key.size()];
    const size_t end = tag.find(q, i + key.size() + 1);
    if (end == std::string::npos) return {};
    std::string v = tag.substr(i + key.size() + 1, end - i - key.size() - 1);
    const std::string wrapped = "<a>" + v + "</a>";
    return Element(wrapped, "a");
}

std::vector<double> Doubles(const std::string& xml)  // <Double>..</Double>...
{
    std::vector<double> v;
    size_t at = 0;
    for (;;) {
        const std::string d = Element(xml, "Double", at, &at);
        if (d.empty()) break;
        v.push_back(std::strtod(d.c_str(), nullptr));
    }
    return v;
}

// The TIFF's resolution in pixels per inch (0: none, or not in inches)
struct PageInfo {
    uint32_t width = 0, height = 0;
    double xdpi = 0, ydpi = 0;
};

// ArcGIS's GeodataXform (an .aux.xml's root in 9.3, its xml:ESRI metadata since 10): the CRS, and a first-order
// polynomial or ground control points, as GDAL's PAM reads them
void TakeGeodataXform(const std::string& xml, const PageInfo& page, GeoRef& g, bool& found)
{
    const std::string x = Element(xml, "GeodataXform");
    if (x.empty()) return;
    if (const std::string wkt = Element(Element(x, "SpatialReference"), "WKT"); !wkt.empty()) {
        Crs c;
        if (CrsFromWkt(wkt, c)) g.crs = std::move(c), found = true;
    }
    if (g.hasTransform) return;  // (a GeoTransform of the .aux.xml's own comes first)
    const std::vector<double> src = Doubles(Element(x, "SourceGCPs")), dst = Doubles(Element(x, "TargetGCPs"));
    if (!src.empty() && src.size() == dst.size()) {
        bool allNegative = true;
        for (size_t i = 1; i < src.size(); i += 2) allNegative = allNegative && src[i] <= 0;
        // in inches from the bottom left when the page has a resolution in inches and they all fall on it (as GDAL
        // ends up with ArcGIS 9.3's)
        bool inches = !allNegative && page.xdpi > 0 && page.ydpi > 0 && page.width && page.height;
        for (size_t i = 0; inches && i + 1 < src.size(); i += 2)
            inches = src[i] >= 0 && src[i] <= page.width / page.xdpi && src[i + 1] >= 0 && src[i + 1] <= page.height / page.ydpi;
        g.gcps.clear();
        for (size_t i = 0; i + 1 < src.size(); i += 2) {
            double px = src[i], py = allNegative ? -src[i + 1] : src[i + 1];
            if (inches) px = src[i] * page.xdpi, py = page.height - src[i + 1] * page.ydpi;
            g.gcps.push_back({px, py, dst[i], dst[i + 1], 0});
        }
        found = true;
        return;
    }
    const std::vector<double> cx = Doubles(Element(x, "CoeffX")), cy = Doubles(Element(x, "CoeffY"));
    if (cx.size() == 3 && cy.size() == 3 && Element(x, "PolynomialOrder") == "1") {
        // on the pixels' centres, the rows counted upwards
        g.gt[1] = cx[1], g.gt[2] = -cx[2], g.gt[4] = cy[1], g.gt[5] = -cy[2];
        g.gt[0] = cx[0] - 0.5 * g.gt[1] - 0.5 * g.gt[2];
        g.gt[3] = cy[0] - 0.5 * g.gt[4] - 0.5 * g.gt[5];
        g.hasTransform = found = true;
    }
}

// GDAL's .aux.xml: the CRS, the transform or ground control points, the bands' metadata
bool ReadPam(const std::wstring& path, const PageInfo& page, GeoRef& g)
{
    bool found = false;
    std::string xml;
    if (Exists(path + L".aux.xml") && ReadText(path + L".aux.xml", xml)) {
        const std::string srs = Element(xml, "SRS"), gt = Element(xml, "GeoTransform");
        if (!srs.empty() && CrsFromWkt(srs, g.crs)) found = true;
        if (!gt.empty()) {
            double v[6];
            if (std::sscanf(gt.c_str(), "%lf ,%lf ,%lf ,%lf ,%lf ,%lf", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6 ||
                std::sscanf(gt.c_str(), "%lf,%lf,%lf,%lf,%lf,%lf", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6) {
                std::copy(v, v + 6, g.gt);
                g.hasTransform = found = true;
            }
        }
        // <GCPList Projection="..."><GCP Id="" Info="" Pixel="" Line="" X="" Y="" Z=""/>...</GCPList>
        if (const size_t gl = xml.find("<GCPList"); gl != std::string::npos && !g.hasTransform) {
            const size_t glEnd = xml.find('>', gl);
            if (glEnd != std::string::npos) {
                if (g.crs.kind == Crs::Kind::None)
                    if (const std::string proj = Attr(xml.substr(gl, glEnd - gl), "Projection"); !proj.empty()) CrsFromWkt(proj, g.crs);
                const size_t close = xml.find("</GCPList>", glEnd);
                size_t at = glEnd;
                while ((at = xml.find("<GCP ", at)) != std::string::npos && (close == std::string::npos || at < close)) {
                    const size_t e = xml.find('>', at);
                    if (e == std::string::npos) break;
                    const std::string tag = " " + xml.substr(at + 5, e - at - 5);
                    const auto num = [&](const char* n) { return std::strtod(Attr(tag, n).c_str(), nullptr); };
                    g.gcps.push_back({num("Pixel"), num("Line"), num("X"), num("Y"), num("Z")});
                    at = e;
                }
                found = found || !g.gcps.empty();
            }
        }
        TakeGeodataXform(xml, page, g, found);
        // the bands: <PAMRasterBand band="1"><Description>..</Description><Metadata>...</Metadata></PAMRasterBand>
        TakeGdalMetadata(xml, g);
        size_t at = 0;
        for (;;) {
            const size_t i = xml.find("<PAMRasterBand", at);
            if (i == std::string::npos) break;
            const size_t end = xml.find("</PAMRasterBand>", i);
            if (end == std::string::npos) break;
            const std::string band = xml.substr(i, end - i);
            at = end;
            const size_t bp = band.find("band=\"");
            if (bp == std::string::npos) continue;
            const size_t b = size_t(std::strtoul(band.c_str() + bp + 6, nullptr, 10));
            if (!b || b > 4096) continue;
            if (g.bands.size() < b) g.bands.resize(b);
            GeoRef::Band& gb = g.bands[b - 1];
            if (const std::string d = Element(band, "Description"); !d.empty()) gb.name = Utf8ToWide(d);
            if (const std::string u = Element(band, "UnitType"); !u.empty()) gb.unit = Utf8ToWide(u);
            if (const std::string c = Element(band, "ColorInterp"); !c.empty()) gb.color = Lower(c);
            if (const std::string s = Element(band, "Scale"); !s.empty()) gb.scale = std::strtod(s.c_str(), nullptr), gb.scaled = true;
            if (const std::string o = Element(band, "Offset"); !o.empty()) gb.offset = std::strtod(o.c_str(), nullptr), gb.scaled = true;
        }
        if (found || !g.bands.empty()) g.source = FileNameOf(path) + L".aux.xml";
        if (g.crs.kind == Crs::Kind::None && !g.hasTransform && g.gcps.empty() && g.bands.empty()) found = false;
    }
    return found || !g.bands.empty();
}

// A world file: the transform (of the pixels' centres), its .prj the CRS
bool ReadWorld(const std::wstring& path, GeoRef& g)
{
    bool found = false;
    {
        const std::wstring ext = ExtensionOf(path), stem = path.substr(0, path.size() - ext.size() - (ext.empty() ? 0 : 1));
        std::vector<std::wstring> names;
        if (ext.size() >= 2) names.push_back(stem + L"." + ext.substr(0, 1) + ext.substr(ext.size() - 1) + L"w");  // .tfw, .jgw
        if (!ext.empty()) names.push_back(stem + L"." + ext + L"w");  // .tifw, .jpgw
        names.push_back(stem + L".wld");
        names.push_back(path + L".wld");
        for (const std::wstring& name : names) {
            std::string text;
            if (!Exists(name) || !ReadText(name, text, 4096)) continue;
            double v[6];
            const char* p = text.c_str();
            int got = 0;
            for (; got < 6; ++got) {
                char* end;
                v[got] = std::strtod(p, &end);
                if (end == p) break;
                p = end;
            }
            if (got < 6 || v[0] == 0 || v[3] == 0) continue;
            // A, D, B, E, C, F: C and F are the centre of the top-left pixel
            g.gt[1] = v[0], g.gt[4] = v[1], g.gt[2] = v[2], g.gt[5] = v[3];
            g.gt[0] = v[4] - 0.5 * v[0] - 0.5 * v[2];
            g.gt[3] = v[5] - 0.5 * v[1] - 0.5 * v[3];
            g.hasTransform = found = true;
            g.source = FileNameOf(name);
            if (g.crs.kind == Crs::Kind::None) {
                std::string prj;
                for (const std::wstring& pn : {stem + L".prj", path + L".prj"})
                    if (Exists(pn) && ReadText(pn, prj, 1 << 20) && CrsFromWkt(prj, g.crs)) {
                        g.source += L" + " + FileNameOf(pn);
                        break;
                    }
            }
            break;
        }
    }
    return found;
}

}  // namespace

GeoTiffTags MakeGeoTiffTags(const GeoRef& g, const std::vector<uint32_t>& bands)
{
    GeoTiffTags t;
    bool point = false;
    if (g.keys) {
        t.keys = *g.keys;
        // (PixelIsPoint kept, or said, as the transform below is written)
        for (size_t i = 4; i + 3 < t.keys.directory.size(); i += 4)
            if (t.keys.directory[i] == GTRasterType) t.keys.directory[i + 3] = g.pixelIsPoint ? 2 : 1, point = g.pixelIsPoint;
    } else {
        const Crs& c = g.crs;
        const bool projected = c.kind == Crs::Kind::Projected, geographic = c.kind == Crs::Kind::Geographic;
        std::vector<uint16_t> k;
        const auto add = [&](uint16_t key, uint16_t loc, uint16_t count, uint16_t value) { k.insert(k.end(), {key, loc, count, value}); };
        const auto text = [&](uint16_t key, const std::string& s) {
            add(key, 34737, uint16_t(s.size() + 1), uint16_t(t.keys.ascii.size()));
            t.keys.ascii += s + "|";
        };
        if ((projected || geographic) && c.epsg && c.epsg < 32767) {
            add(GTModelType, 0, 1, projected ? 1 : 2);
            add(GTRasterType, 0, 1, 1);
            add(projected ? ProjectedCSType : GeographicType, 0, 1, uint16_t(c.epsg));
            if (c.vertEpsg && c.vertEpsg < 32767) add(VerticalCSType, 0, 1, uint16_t(c.vertEpsg));
        } else if (!c.wkt.empty() && c.wkt.size() < 60000) {  // (as GDAL writes its ESRI_PE flavour)
            add(GTModelType, 0, 1, 32767);
            add(GTRasterType, 0, 1, 1);
            text(GTCitation, c.name.empty() ? "unknown" : WideToUtf8(c.name).substr(0, 1000));
            text(PCSCitation, "ESRI PE String = " + c.wkt);
        }
        if (!k.empty()) {
            t.keys.directory = {1, 1, 0, uint16_t(k.size() / 4)};
            t.keys.directory.insert(t.keys.directory.end(), k.begin(), k.end());
        }
    }
    const double half = point ? 0.5 : 0;
    if (g.hasTransform) {
        const double x = g.gt[0] + half * (g.gt[1] + g.gt[2]), y = g.gt[3] + half * (g.gt[4] + g.gt[5]);
        if (g.gt[2] == 0 && g.gt[4] == 0 && g.gt[1] > 0 && g.gt[5] < 0) {
            t.scale = {g.gt[1], -g.gt[5], 0};
            t.tie = {0, 0, 0, x, y, 0};
        } else {
            t.matrix = {g.gt[1], g.gt[2], 0, x, g.gt[4], g.gt[5], 0, y, 0, 0, 0, 0, 0, 0, 0, 1};
        }
    } else {
        for (const GeoRef::Gcp& p : g.gcps) t.tie.insert(t.tie.end(), {p.px - half, p.py - half, 0, p.x, p.y, p.z});
    }
    // the bands' names, scales, offsets and units
    const auto escaped = [](const std::string& s) {
        std::string o;
        for (const char c : s) {
            if (c == '&') o += "&amp;";
            else if (c == '<') o += "&lt;";
            else if (c == '>') o += "&gt;";
            else if (c == '"') o += "&quot;";
            else o += c;
        }
        return o;
    };
    std::string items;
    for (size_t i = 0; i < bands.size(); ++i) {
        if (bands[i] >= g.bands.size()) continue;
        const GeoRef::Band& b = g.bands[bands[i]];
        const auto item = [&](const char* name, const char* role, const std::string& value) {
            items += Format("  <Item name=\"%s\" sample=\"%zu\" role=\"%s\">", name, i, role) + escaped(value) + "</Item>\n";
        };
        if (!b.name.empty()) item("DESCRIPTION", "description", WideToUtf8(b.name));
        if (b.scaled) {
            item("OFFSET", "offset", Format("%.17g", b.offset));
            item("SCALE", "scale", Format("%.17g", b.scale));
        }
        if (!b.unit.empty()) item("UNITTYPE", "unittype", WideToUtf8(b.unit));
    }
    if (!items.empty()) t.metadata = "<GDALMetadata>\n" + items + "</GDALMetadata>\n";
    return t;
}

namespace {
// The band (1-based, 0 none) that is each BandRole: by GDAL's colour interpretation, else by the band's name (words, or
// Sentinel-2's B02 .. B12), else by the file's (a Landsat scene's, whose bands are numbered otherwise each generation).
void RolesOf(const GeoRef& g, const std::wstring& path, uint32_t role[kBandRoles])
{
    std::fill_n(role, kBandRoles, 0u);
    const auto put = [&](BandRole r, size_t band) { if (!role[uint32_t(r)] && band < 255) role[uint32_t(r)] = uint32_t(band) + 1; };
    std::vector<std::vector<std::string>> words(g.bands.size());  // of its name, lower case
    std::set<std::string> codes;                                  // b2, b8a ...
    const auto codeOf = [](const std::string& w) {  // "b02", "band2" -> "b2"
        size_t i = w.rfind("band", 0) == 0 ? 4 : w.rfind("b", 0) == 0 ? 1 : 0;
        if (!i || i >= w.size()) return std::string();
        while (i < w.size() && w[i] == '0') ++i;
        const std::string n = w.substr(i);
        const bool ok = !n.empty() && n.size() <= 3 && std::isdigit(uint8_t(n[0])) &&
                        std::all_of(n.begin(), n.end(), [&](const char& c) { return std::isdigit(uint8_t(c)) || (c == 'a' && &c == &n.back()); });
        return ok ? "b" + n : std::string();
    };
    for (size_t i = 0; i < g.bands.size(); ++i) {
        std::string w;
        for (const char c : Lower(WideToUtf8(g.bands[i].name)) + " ") {
            if (std::isalnum(uint8_t(c))) { w += c; continue; }
            if (w.empty()) continue;
            words[i].push_back(w);
            if (const std::string code = codeOf(w); !code.empty()) codes.insert(code);
            w.clear();
        }
    }
    for (size_t i = 0; i < g.bands.size(); ++i) {
        const std::string& c = g.bands[i].color;
        if (c == "blue") put(BandRole::Blue, i);
        else if (c == "green") put(BandRole::Green, i);
        else if (c == "red") put(BandRole::Red, i);
        else if (c == "nir") put(BandRole::Nir, i);
        else if (c == "swir") put(role[uint32_t(BandRole::Swir1)] ? BandRole::Swir2 : BandRole::Swir1, i);
    }
    for (size_t i = 0; i < g.bands.size(); ++i) {
        const auto has = [&](const char* w) { return std::find(words[i].begin(), words[i].end(), w) != words[i].end(); };
        const bool edge = has("edge") || has("rededge");
        if (has("nir") || has("nir08") || has("nearinfrared") || has("infrared") && has("near")) put(BandRole::Nir, i);
        else if (has("swir1") || has("swir16") || has("swir") && (has("1") || has("16"))) put(BandRole::Swir1, i);
        else if (has("swir2") || has("swir22") || has("swir") && (has("2") || has("22"))) put(BandRole::Swir2, i);
        else if (has("red") && !edge) put(BandRole::Red, i);
        else if (has("green")) put(BandRole::Green, i);
        else if (has("blue")) put(BandRole::Blue, i);
    }
    // Numbered bands: blue, green, red, near infrared, shortwave 1 and 2 of ...
    static const char* const kSentinel2[kBandRoles] = {"b2", "b3", "b4", "b8", "b11", "b12"};
    static const char* const kLandsat8[kBandRoles] = {"b2", "b3", "b4", "b5", "b6", "b7"};
    static const char* const kLandsat4[kBandRoles] = {"b1", "b2", "b3", "b4", "b5", "b7"};
    const std::string file = Lower(WideToUtf8(FileNameOf(path)));
    const auto named = [&](std::initializer_list<const char*> of) { return std::any_of(of.begin(), of.end(), [&](const char* s) { return file.find(s) != std::string::npos; }); };
    const char* const* codeFor = named({"lc08", "lc09", "lc8", "lo08"}) ? kLandsat8 : named({"le07", "lt05", "lt04", "le7", "lt5"}) ? kLandsat4
                               : codes.count("b8a") || (codes.count("b8") && codes.count("b12")) || named({"s2a", "s2b", "s2c", "sentinel2", "sentinel-2"}) ? kSentinel2 : nullptr;
    if (!codeFor) return;
    for (uint32_t r = 0; r < kBandRoles; ++r)
        for (size_t i = 0; i < words.size(); ++i)
            for (const std::string& w : words[i])
                if (codeOf(w) == codeFor[r]) put(BandRole(r), i);
}
}  // namespace

uint32_t TiffBandsFor(const uint8_t* data, size_t size, uint32_t page, const std::wstring& path, uint32_t bands)
{
    if (!bands) return NaturalColorBands(data, size, page, path);
    if (BandOpOf(bands) != BandOp::Index) return bands;
    const uint32_t i = (bands & 0xFFFFFF) - 1;
    if (i >= kBandIndexCount) return 0;
    GeoRef g;
    ReadGeoRef(data, size, true, page, path, 0, 0, g);
    uint32_t role[kBandRoles];
    RolesOf(g, path, role);
    const BandIndexInfo& info = IndexInfo(BandIndex(i));
    const uint32_t a = role[uint32_t(info.a)], b = role[uint32_t(info.b)];
    if (a && b) return IndexPick(BandIndex(i), a, b);
    const uint32_t natural = NaturalColorBands(data, size, page, path);
    return natural ? natural : bands;
}

uint32_t NaturalColorBands(const uint8_t* data, size_t size, uint32_t page, const std::wstring& path)
{
    GeoRef g;
    ReadGeoRef(data, size, true, page, path, 0, 0, g);
    if (g.bands.size() < 3) return 0;
    // the colour interpretation first (GDAL's COLORINTERP), else the description ("red", "Red (B4)", "B4 (red)")
    int rgb[3] = {0, 0, 0};
    static const char* const kColors[3] = {"red", "green", "blue"};
    static const wchar_t* const kNames[3] = {L"red", L"green", L"blue"};
    for (size_t i = 0; i < g.bands.size() && i < 255; ++i)
        for (int k = 0; k < 3; ++k)
            if (!rgb[k] && g.bands[i].color == kColors[k]) rgb[k] = int(i) + 1;
    if (!rgb[0] || !rgb[1] || !rgb[2]) {
        rgb[0] = rgb[1] = rgb[2] = 0;
        for (size_t i = 0; i < g.bands.size() && i < 255; ++i) {
            std::wstring n = g.bands[i].name;
            for (wchar_t& c : n) c = wchar_t(std::towlower(c));
            for (int k = 0; k < 3; ++k)
                if (!rgb[k] && (n == kNames[k] || n.find(std::wstring(L"(") + kNames[k] + L")") != std::wstring::npos ||
                                n.rfind(std::wstring(kNames[k]) + L" ", 0) == 0))
                    rgb[k] = int(i) + 1;
        }
    }
    if (!rgb[0] || !rgb[1] || !rgb[2]) return 0;
    return PackBands(uint32_t(rgb[0]), uint32_t(rgb[1]), uint32_t(rgb[2]));
}

void AttachGeoRef(const uint8_t* data, size_t size, bool tiff, uint32_t page, const std::wstring& path, Image& img)
{
    if (!tiff && (path.empty() || page)) return;  // (sidecars are the first page's)
    const int orient = img.orientation;
    const uint32_t fw = img.FullWidth(), fh = img.FullHeight();
    if (!fw || !fh) return;
    // the stored size: a TIFF page's from its tags (an overview may have been decoded), else the picture's turned back
    const bool swaps = OrientationSwaps(orient);
    GeoRef g;
    if (!ReadGeoRef(data, size, tiff, page, path, tiff ? 0 : swaps ? fh : fw, tiff ? 0 : swaps ? fw : fh, g)) return;
    if (!g.width || !g.height) g.width = swaps ? fh : fw, g.height = swaps ? fw : fh;
    GeoRef shown = g.Turned(orient, g.width, g.height, fw, fh);
    // stored south up (rows from south to north) or east to west, and not rotated: turned to show north up, west left
    if (shown.hasTransform && shown.gt[2] == 0 && shown.gt[4] == 0 && (shown.gt[5] > 0 || shown.gt[1] < 0)) {
        const int extra = ComposeOrientation(shown.gt[5] > 0 ? 4 : 1, shown.gt[1] < 0 ? 2 : 1);
        ApplyOrientation(img, extra);
        if (img.tiles) img.tiles->Turn(extra);
        shown = shown.Turned(extra, fw, fh, fw, fh);
        shown.turned = (extra == 4 || extra == 3 ? 1 : 0) | (extra == 2 || extra == 3 ? 2 : 0);
        const char* what = extra == 4 ? "flipped north up" : extra == 2 ? "mirrored east right" : "turned north up";
        img.details += img.details.empty() ? what : std::string(", ") + what;
    }
    shown.Prepare();
    img.geo = std::make_shared<const GeoRef>(std::move(shown));
}

bool ReadGeoRef(const uint8_t* data, size_t size, bool tiff, uint32_t page, const std::wstring& path, uint32_t width,
                uint32_t height, GeoRef& out)
{
    GeoRef internal, pam, world;
    const bool hasInternal = tiff && ReadTiffGeoRef(data, size, page, internal);
    PageInfo info;
    if (tiff) {  // (the page's size and resolution, for a sidecar's transform)
        Tags t;
        if (ReadTags(data, size, TiffPageDirectory(data, size, page), t)) {
            if (const Tags::Entry* w = t.Find(256)) info.width = uint32_t(t.Num(*w, 0));
            if (const Tags::Entry* h = t.Find(257)) info.height = uint32_t(t.Num(*h, 0));
            const Tags::Entry* unit = t.Find(296);
            if (!unit || t.Num(*unit, 0) == 2) {  // (inches, the default)
                if (const Tags::Entry* xr = t.Find(282)) info.xdpi = t.Num(*xr, 0);
                if (const Tags::Entry* yr = t.Find(283)) info.ydpi = t.Num(*yr, 0);
            }
        }
        if (!width) width = info.width, height = info.height;
    }
    if (!info.height) info.width = width, info.height = height;
    const bool hasPam = !path.empty() && ReadPam(path, info, pam);
    // a world file only when neither has a transform (GDAL's order: PAM, INTERNAL, TABFILE, WORLDFILE)
    const bool hasWorld = !path.empty() && !pam.hasTransform && !internal.hasTransform && ReadWorld(path, world);
    if (!hasInternal && !hasPam && !hasWorld) return false;
    GeoRef g;
    const GeoRef* t = pam.hasTransform ? &pam : internal.hasTransform ? &internal : world.hasTransform ? &world : nullptr;
    if (t) {
        g.hasTransform = true;
        std::copy(t->gt, t->gt + 6, g.gt);
        g.pixelIsPoint = t->pixelIsPoint;
        g.source = t->source;
    } else g.gcps = !pam.gcps.empty() ? pam.gcps : internal.gcps;
    const GeoRef* c = pam.crs.kind != Crs::Kind::None ? &pam : internal.crs.kind != Crs::Kind::None ? &internal
                                                      : world.crs.kind != Crs::Kind::None ? &world : nullptr;
    if (c) {
        g.crs = c->crs;
        g.citation = c->citation;
        g.warning = c->warning;
        g.keys = c->keys;
        if (c != t && !c->source.empty()) g.source += (g.source.empty() ? L"" : L", CRS from ") + c->source;
    }
    if (g.source.empty()) g.source = hasPam ? pam.source : internal.source;
    g.rpc = internal.rpc;
    // the bands: the file's, what the .aux.xml says over them
    g.bands = internal.bands;
    if (g.bands.size() < pam.bands.size()) g.bands.resize(pam.bands.size());
    for (size_t i = 0; i < pam.bands.size(); ++i) {
        const GeoRef::Band& b = pam.bands[i];
        if (!b.name.empty()) g.bands[i].name = b.name;
        if (!b.unit.empty()) g.bands[i].unit = b.unit;
        if (b.scaled) g.bands[i].scale = b.scale, g.bands[i].offset = b.offset, g.bands[i].scaled = true;
    }
    g.width = width ? width : internal.width;
    g.height = height ? height : internal.height;
    if (g.hasTransform && g.crs.kind == Crs::Kind::None && g.gt[0] == 0 && g.gt[1] == 1 && g.gt[2] == 0 && g.gt[3] == 0 &&
        g.gt[4] == 0 && g.gt[5] == 1)
        g.hasTransform = false;  // (a transform that says nothing: the pixels' own grid, as GDAL leaves it out)
    if (!g.hasTransform && g.gcps.empty() && g.crs.kind == Crs::Kind::None && g.bands.empty() && !g.rpc) return false;
    out = std::move(g);
    return true;
}

}  // namespace deneb

namespace deneb {

namespace {

std::wstring Num(double v, int digits = 6)
{
    wchar_t buf[64];
    swprintf(buf, 64, L"%.*g", digits, v);
    return buf;
}

std::wstring Fixed(double v, int decimals)
{
    wchar_t buf[64];
    swprintf(buf, 64, L"%.*f", decimals, v);
    return buf;
}

// "m", "US ft" ...
std::wstring UnitShort(const std::wstring& name, double metres)
{
    if (metres == 1) return L"m";
    if (std::abs(metres - 0.3048) < 1e-9) return L"ft";
    if (std::abs(metres - 1200.0 / 3937) < 1e-12) return L"US ft";
    if (name.empty()) return Num(metres) + L" m";
    return name;
}

// The parameters of a projection of the file's own, in a line: "lat 38°, lon 127°, k 1, E 200000 m, N 600000 m"
std::wstring ParamText(const Crs& c)
{
    static const struct {
        uint16_t code;
        const wchar_t* name;
        int kind;  // 0 angle, 1 length, 2 scale
    } kNames[] = {
        {8801, L"lat0", 0}, {8802, L"lon0", 0}, {8805, L"k", 2}, {8806, L"E0", 1}, {8807, L"N0", 1},
        {8811, L"lat centre", 0}, {8812, L"lon centre", 0}, {8813, L"azimuth", 0}, {8814, L"skew", 0}, {8815, L"k", 2},
        {8816, L"E centre", 1}, {8817, L"N centre", 1}, {8821, L"lat0", 0}, {8822, L"lon0", 0}, {8823, L"lat1", 0},
        {8824, L"lat2", 0}, {8826, L"E0", 1}, {8827, L"N0", 1}, {8832, L"lat ts", 0}, {8833, L"lon0", 0},
    };
    std::wstring s;
    for (const auto& p : c.params) {
        const wchar_t* name = nullptr;
        int kind = 0;
        for (const auto& n : kNames)
            if (n.code == p.first) name = n.name, kind = n.kind;
        if (!name) continue;
        s += (s.empty() ? L"" : L", ") + std::wstring(name) + L" " + Num(p.second, 10) + (kind == 0 ? L"\u00B0" : kind == 1 ? L" m" : L"");
    }
    return s;
}

}  // namespace

std::vector<ExifLine> DescribeGeo(const GeoRef& g)
{
    std::vector<ExifLine> out;
    const auto add = [&](const std::wstring& label, const std::wstring& value, const std::wstring& link = {}) {
        if (!value.empty()) out.push_back({label, value, ExifLine::Group::Map, link});
    };
    const Crs& c = g.crs;
    const bool projected = c.kind == Crs::Kind::Projected, geographic = c.kind == Crs::Kind::Geographic;
    // what it is on
    if (c.kind != Crs::Kind::None) {
        std::wstring crs = c.name.empty() ? L"(no name)" : c.name;
        if (c.epsg) crs += L"  (EPSG:" + std::to_wstring(c.epsg) + L")";
        if (c.vertEpsg || !c.vertName.empty()) crs += L" + " + (c.vertName.empty() ? L"EPSG:" + std::to_wstring(c.vertEpsg) : c.vertName);
        add(L"CRS", crs);
    }
    if (projected) {
        std::wstring p = c.methodName.empty() ? L"(unknown)" : c.methodName;
        if (!c.epsg && !c.params.empty()) p += L": " + ParamText(c);
        if (!c.method) p += L"  (not computed here)";
        add(L"Projection", p);
    }
    if (projected || geographic) {
        std::wstring d = c.datumName.empty() ? c.geogName : c.datumName;
        if (!c.ellipsoidName.empty() && (c.datumEpsg == 0 || c.datumName.empty()))
            d += (d.empty() ? L"" : L", ") + c.ellipsoidName + L" (a " + Num(c.a, 10) + L" m, 1/f " + Num(c.invf, 12) + L")";
        if (c.pm != 0) d += L", prime meridian " + (c.pmName.empty() ? L"" : c.pmName + L" ") + FormatLon(c.pm, 6);
        add(L"Datum", d);
    }
    if (c.vertEpsg || !c.vertName.empty()) add(L"Heights", (c.vertName.empty() ? L"EPSG:" + std::to_wstring(c.vertEpsg) : c.vertName) +
                                                  (c.vertUnitName.empty() ? L"" : L", " + c.vertUnitName));
    if (!g.citation.empty()) add(L"Citation", g.citation.size() > 120 ? g.citation.substr(0, 119) + L"\u2026" : g.citation);
    // where its pixels are
    if (g.hasTransform) {
        const std::wstring unit = geographic ? L"\u00B0" : L" " + UnitShort(c.linearUnitName, c.linearUnit);
        const double sx = g.PixelSizeX(), sy = g.PixelSizeY();
        const int digits = geographic ? 9 : 6;
        std::wstring px = Num(sx, digits) + (sx == sy ? L"" : L" \u00D7 " + Num(sy, digits)) + unit;
        if (geographic && g.proj && g.proj->Ok()) {  // a degree's metres there
            double x, y, lon, lat;
            g.PixelToMap(g.width / 2.0, g.height / 2.0, x, y);
            if (g.proj->Inverse(x, y, lon, lat)) {
                const double dx = g.proj->Distance(lon, lat, lon + sx * c.angularUnit, lat), dy = g.proj->Distance(lon, lat, lon, lat + sy * c.angularUnit);
                px += L"  (" + FormatMetres(dx) + (std::abs(dx - dy) < 0.005 * dx ? L"" : L" \u00D7 " + FormatMetres(dy)) + L" at the centre)";
            }
        }
        if (g.pixelIsPoint) px += L", PixelIsPoint";
        add(L"Pixel", px);
        if (const double r = g.Rotation(); std::abs(r) > 1e-9 && std::abs(r) < 179.999999)
            add(L"Rotation", Fixed(r, 4) + L"\u00B0 (drawn as stored)");
        if (g.turned) add(L"Shown", g.turned == 1 ? L"north up (its rows run south up)" : g.turned == 2 ? L"west to east (its columns run east to west)"
                                                                                              : L"north up, west to east (turned round)");
        // its corners and centre
        const double W = g.width, H = g.height;
        double x0, y0, x1, y1;
        g.PixelToMap(0, 0, x0, y0);
        g.PixelToMap(W, H, x1, y1);
        if (projected) {
            const int dec = std::abs(sx) >= 1 ? 1 : 3;
            add(L"Extent", L"E " + Fixed(std::min(x0, x1), dec) + L" \u2026 " + Fixed(std::max(x0, x1), dec) + L", N " +
                               Fixed(std::min(y0, y1), dec) + L" \u2026 " + Fixed(std::max(y0, y1), dec) + unit);
        }
        if (g.Located()) {
            const GeoProjection& p = *g.proj;
            static const struct {
                const wchar_t* name;
                double u, v;
            } kCorners[] = {{L"Upper left", 0, 0}, {L"Upper right", 1, 0}, {L"Lower left", 0, 1}, {L"Lower right", 1, 1}, {L"Centre", 0.5, 0.5}};
            for (const auto& k : kCorners) {
                double x, y, lon, lat;
                g.PixelToMap(k.u * W, k.v * H, x, y);
                if (!p.Inverse(x, y, lon, lat)) continue;
                std::wstring link;
                double wlon, wlat;
                if (k.u == 0.5 && p.ToWgs84(lon, lat, wlon, wlat))
                    link = L"https://www.google.com/maps/search/?api=1&query=" + Fixed(wlat, 6) + L"," + Fixed(wlon, 6);
                add(k.name, FormatLat(lat, 6) + L"  " + FormatLon(lon, 6), link);
            }
            // on the earth: the datum its longitudes and latitudes are on; WGS 84's when another
            if (!c.wgs84) {
                if (p.HasWgs84()) {
                    std::wstring w = L"on " + (c.datumName.empty() ? c.geogName : c.datumName) + L"; WGS 84's through ";
                    w += c.toWgs84 ? L"its Helmert" + (c.helmertAccuracy > 0 ? L" (\u00B1" + Num(c.helmertAccuracy, 3) + L" m)" : std::wstring()) : L"no shift";
                    add(L"Lon/lat", w);
                } else add(L"Lon/lat", L"on " + (c.datumName.empty() ? c.geogName : c.datumName) + L" (no shift to WGS 84 known)");
            }
            // the ground it covers: the footprint's edges, 32 points each, on the ellipsoid
            std::vector<std::pair<double, double>> ring;
            bool ok = true;
            for (int side = 0; side < 4 && ok; ++side)
                for (int i = 0; i < 32 && ok; ++i) {
                    const double t = i / 32.0;
                    const double u = side == 0 ? t : side == 1 ? 1 : side == 2 ? 1 - t : 0;
                    const double v = side == 0 ? 0 : side == 1 ? t : side == 2 ? 1 : 1 - t;
                    double x, y, lon, lat;
                    g.PixelToMap(u * W, v * H, x, y);
                    ok = p.Inverse(x, y, lon, lat);
                    ring.emplace_back(lon, lat);
                }
            if (ok) add(L"Area", FormatArea(p.Area(ring)));
        }
    } else if (!g.gcps.empty()) {
        add(L"GCPs", std::to_wstring(g.gcps.size()) + L" ground control points (no transform: the picture is not on a grid)");
    }
    if (g.rpc) add(L"RPC", L"a satellite camera model (RPC; not used here)");
    // GDAL's band metadata
    std::wstring names, scales;
    for (size_t i = 0; i < g.bands.size(); ++i) {
        const GeoRef::Band& b = g.bands[i];
        if (!b.name.empty()) names += (names.empty() ? L"" : L", ") + std::to_wstring(i + 1) + L" " + b.name;
        if (b.scaled || !b.unit.empty()) {
            std::wstring s = std::to_wstring(i + 1) + L": ";
            if (b.scaled) s += L"value \u00D7 " + Num(b.scale, 8) + (b.offset ? (b.offset < 0 ? L" \u2212 " : L" + ") + Num(std::abs(b.offset), 8) : L"");
            if (!b.unit.empty()) s += (b.scaled ? L" " : L"") + b.unit;
            scales += (scales.empty() ? L"" : L";  ") + s;
        }
    }
    if (!names.empty()) add(L"Bands", names);
    if (!scales.empty()) add(L"Units", scales);
    if (!g.source.empty()) add(L"From", g.source);
    if (!g.warning.empty()) add(L"Warning", Utf8ToWide(g.warning));
    return out;
}

}  // namespace deneb
