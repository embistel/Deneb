#pragma once
// Where a map's pixels are on the earth: its coordinate reference system (geographic or projected: datum, ellipsoid,
// projection), the transform from its pixels to map coordinates, and the sums made with them: a pixel's longitude and
// latitude (in the CRS's own datum, and in WGS 84 through the datum's Helmert transformation), distances and areas on
// the ellipsoid. The projections are computed here, not by PROJ: EPSG's methods that hold nearly all its projected
// CRSs (Transverse Mercator, Lambert Conic Conformal, Albers, Mercator, the stereographics, Lambert Azimuthal Equal
// Area, Cassini-Soldner, Hotine Oblique Mercator, Polyconic, Azimuthal Equidistant, the cylindricals, Equal Earth) and
// GeoTIFF's sinusoidal and Miller, each as PROJ computes it (to a millimetre: tools/georef_check.py). The CRSs EPSG
// defines come from a table made from PROJ's proj.db (tools/make_epsg_table.py, codec/epsg_data.inc).
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace deneb {

// EPSG's projection method codes computed here (GeoProjection), and two of GeoTIFF's own that EPSG has none for.
namespace geomethod {
constexpr uint32_t TransverseMercator = 9807, TransverseMercatorSouth = 9808, TransverseMercator3D = 1111;
constexpr uint32_t Lcc1SP = 9801, Lcc2SP = 9802, Lcc2SPBelgium = 9803, Lcc1SPB = 1102, Lcc2SPMichigan = 1051, LccWest = 9826;
constexpr uint32_t Albers = 9822;
constexpr uint32_t MercatorA = 9804, MercatorB = 9805, PseudoMercator = 1024, MercatorSpherical = 1026;
constexpr uint32_t PolarStereoA = 9810, PolarStereoB = 9829, ObliqueStereo = 9809;
constexpr uint32_t Laea = 9820, LaeaSpherical = 1027;
constexpr uint32_t Cassini = 9806;
constexpr uint32_t HotineA = 9812, HotineB = 9815;
constexpr uint32_t EquidistantCylindrical = 1028, EquidistantCylindricalSpherical = 1029, Equirectangular = 9842,
                   EquirectangularOld = 9823;
constexpr uint32_t Lcea = 9835, LceaSpherical = 9834;
constexpr uint32_t Polyconic = 9818;
constexpr uint32_t AzimuthalEquidistant = 1125;
constexpr uint32_t EqualEarth = 1078;
constexpr uint32_t EquidistantConic = 1119, Orthographic = 9840;
// GeoTIFF's CT_Sinusoidal, CT_MillerCylindrical, CT_Robinson, CT_VanDerGrinten and CT_Stereographic (PROJ's stere, the
// oblique on the conformal sphere), not EPSG's: 90000 + the CT code
constexpr uint32_t Sinusoidal = 90024, Miller = 90020, Robinson = 90023, VanDerGrinten = 90025, Stereographic = 90014;
}  // namespace geomethod

// A coordinate reference system: what the file says, filled in from the EPSG table where it names a code.
struct Crs {
    enum class Kind : uint8_t { None, Geographic, Projected, Geocentric, Other };
    Kind kind = Kind::None;
    uint32_t epsg = 0;              // the CRS's own EPSG code (projected, or geographic); 0: none, or one of its own
    std::wstring name;              // "WGS 84 / UTM zone 52N", or what the file calls one of its own
    // Its geographic CRS: datum, ellipsoid, prime meridian.
    uint32_t geogEpsg = 0, datumEpsg = 0, ellipsoidEpsg = 0;
    std::wstring geogName, datumName, ellipsoidName;
    double a = 0, invf = 0;         // the ellipsoid: semi-major axis (m), inverse flattening (0: a sphere); a 0: none
    double pm = 0;                  // the prime meridian, degrees east of Greenwich
    std::wstring pmName;
    double angularUnit = 1;         // degrees in a unit of a geographic CRS's axes (a grad: 0.9)
    std::wstring angularUnitName;
    // To WGS 84: a Helmert transformation, position vector convention (tx ty tz m, rx ry rz arc-seconds, ds ppm), and
    // its accuracy in metres (0: not known). wgs84: the datum is WGS 84's own (or within a metre of it: no shift).
    bool toWgs84 = false, wgs84 = false;
    double helmert[7] = {};
    double helmertAccuracy = 0;
    // The projection: an EPSG method (geomethod) and its parameters by EPSG code (angles in degrees, lengths in metres,
    // scales as factors). method 0: none (a geographic CRS), or one not computed here (methodName says which).
    uint32_t method = 0, conversionEpsg = 0;
    std::wstring methodName, conversionName;
    std::vector<std::pair<uint16_t, double>> params;
    double linearUnit = 1;          // metres in a unit of a projected CRS's axes
    std::wstring linearUnitName;
    // The vertical CRS of a compound one: the samples' heights.
    uint32_t vertEpsg = 0;
    std::wstring vertName;
    double vertUnit = 1;
    std::wstring vertUnitName;
    std::string wkt;                // as a sidecar's WKT gave it (empty: from GeoKeys, or an EPSG code)

    double Param(uint16_t code, double fallback = 0) const;
    bool HasParam(uint16_t code) const;
    void SetParam(uint16_t code, double v);
    bool HasEllipsoid() const { return a > 0; }
};

// The EPSG table (codec/epsg_data.inc, read once on first use).
// A CRS by its EPSG code: projected or geographic (vertical: FillVertical); false when the table has none.
bool CrsFromEpsg(uint32_t code, Crs& out);
// A geographic CRS's fields into out (its datum, ellipsoid, prime meridian, Helmert), keeping out's projection.
bool GeogFromEpsg(uint32_t code, Crs& out);
// A datum's (its ellipsoid and prime meridian): for a CRS of its own on an EPSG datum.
bool DatumFromEpsg(uint32_t code, Crs& out);
bool EllipsoidFromEpsg(uint32_t code, Crs& out);
bool PrimeMeridianFromEpsg(uint32_t code, Crs& out);
// A conversion's (ProjectionGeoKey): its method and parameters.
bool ConversionFromEpsg(uint32_t code, Crs& out);
bool VerticalFromEpsg(uint32_t code, Crs& out);
// A unit: metres (length) or degrees (angle) in it; false when the table has none. dms: EPSG 9110's DDD.MMSSsss.
bool UnitFromEpsg(uint32_t code, double& factor, bool& angle, std::wstring& name, bool* dms = nullptr);
// The Helmert of a geographic CRS to WGS 84 that applies at lon/lat (degrees), the most accurate there.
bool HelmertFromEpsg(uint32_t geog, double lon, double lat, double h[7], double& accuracy);
// The EPSG method name of a method code ("Transverse Mercator"), or empty.
std::wstring MethodName(uint32_t method);
// The data the table holds: "EPSG v12.029 (2025-10-02), from PROJ 9.8.1".
std::string EpsgTableVersion();

// A CRS's sums, prepared once (its projection's constants): map coordinates (in the CRS's own units) to longitude and
// latitude (degrees east of Greenwich, on its own datum) and back, and on to WGS 84.
class GeoProjection {
public:
    explicit GeoProjection(const Crs& crs);
    ~GeoProjection();
    GeoProjection(const GeoProjection&) = delete;
    GeoProjection& operator=(const GeoProjection&) = delete;
    // Map coordinates can be made longitude and latitude: a geographic CRS, or a projection computed here.
    bool Ok() const;
    bool Inverse(double x, double y, double& lon, double& lat) const;
    bool Forward(double lon, double lat, double& x, double& y) const;
    // Longitude and latitude on the CRS's datum to WGS 84's (through its Helmert; unchanged when the datum is WGS 84's
    // or within a metre of it); false when there is no way.
    bool ToWgs84(double lon, double lat, double& wlon, double& wlat) const;
    bool HasWgs84() const;
    // On its ellipsoid: the geodesic distance between two points (metres) and its azimuth at the first (degrees from
    // north); the area of a polygon of points joined by geodesics short enough to be taken as straight (m²).
    double Distance(double lon1, double lat1, double lon2, double lat2, double* azimuth = nullptr) const;
    double Area(const std::vector<std::pair<double, double>>& lonLat) const;
    const Crs& crs() const;

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// A TIFF's GeoKeys as they are in the file: written again with its pixels (EncodeTiff).
struct GeoKeyTags {
    std::vector<uint16_t> directory;  // 34735
    std::vector<double> doubles;      // 34736
    std::string ascii;                // 34737
};

// Where a picture is on the earth: its CRS and how its pixels map onto map coordinates.
struct GeoRef {
    Crs crs;
    std::shared_ptr<const GeoProjection> proj;  // made by Prepare
    // GDAL's geotransform, on the pixels as given (their corners: pixel (i, j) covers [i, i + 1) x [j, j + 1)):
    // X = gt[0] + px * gt[1] + py * gt[2], Y = gt[3] + px * gt[4] + py * gt[5]. A PixelIsPoint file's is moved half a
    // pixel, as GDAL moves it.
    bool hasTransform = false;
    double gt[6] = {0, 1, 0, 0, 0, 1};
    bool pixelIsPoint = false;
    // Ground control points only (a picture not yet put on a grid): shown as information, no transform.
    struct Gcp {
        double px = 0, py = 0, x = 0, y = 0, z = 0;
    };
    std::vector<Gcp> gcps;
    bool rpc = false;               // it has RPC coefficients (a satellite's camera model: not computed here)
    std::wstring source;            // where it came from: "GeoTIFF keys", "GeoTIFF keys, citation", "file.aux.xml", "file.tfw + file.prj"
    std::wstring citation;          // the file's own words for its CRS (GTCitation ...), when they say more than the name
    uint32_t width = 0, height = 0; // the pixels its transform is on
    // Turned to be shown: 1 the file's rows were south up and are shown north up (the transform follows), 2 its
    // columns east to west and shown west to east.
    int turned = 0;
    std::string warning;            // what could not be read of it ("unknown datum 6999")
    // GDAL's metadata of each band (its description, scale, offset, unit), when the file has some.
    struct Band {
        std::wstring name, unit;
        std::string color;  // GDAL's colour interpretation, lower case ("red", "nir" ...; empty: not given)
        double scale = 1, offset = 0;
        bool scaled = false;
    };
    std::vector<Band> bands;
    std::shared_ptr<const GeoKeyTags> keys;  // the GeoKeys its CRS came from; null: from a sidecar

    // proj from crs, once crs is complete.
    void Prepare();
    bool Located() const { return hasTransform && proj && proj->Ok(); }
    void PixelToMap(double px, double py, double& x, double& y) const;
    bool MapToPixel(double x, double y, double& px, double& py) const;
    // On the ground (the ellipsoid): the length of a straight line of the pixels (continuous pixel coordinates) as a
    // chain of short geodesics, metres; the area of a rectangle of them (x0, y0, x1, y1), m². NaN: not located.
    double GroundLength(double px0, double py0, double px1, double py1) const;
    double GroundArea(double x0, double y0, double x1, double y1) const;
    // The angle of the pixels' rows from east, degrees (0: north up; a ModelTransformation's rotation).
    double Rotation() const;
    // The size of a pixel along a row and down a column, in the CRS's units (metres x linearUnit, or degrees).
    double PixelSizeX() const;
    double PixelSizeY() const;
    // This transform for the same pixels turned by an EXIF orientation (1..8, as Image::orientation applies it to
    // pixels of w x h), then scaled to pixels of outW x outH (a reduced copy: a TIFF overview, a preview).
    GeoRef Turned(int orientation, uint32_t w, uint32_t h, uint32_t outW, uint32_t outH) const;
    // This transform for the w x h of its pixels from (x, y).
    GeoRef Cropped(uint32_t x, uint32_t y, uint32_t w, uint32_t h) const;
    // The same place for samples that are no longer the bands' values (adjusted): without their scale, offset and unit.
    GeoRef WithoutUnits() const;
};

// Reading it from files (codec/georef.cpp).
// A TIFF page's GeoTIFF keys (ModelTiepoint and ModelPixelScale, or ModelTransformation; the GeoKey directory, read as
// libgeotiff and GDAL read it: a PixelIsPoint file's transform moved half a pixel as GDAL moves it), its RPC tag and
// GDAL's metadata; on the page's stored pixels. False when it has none of them.
bool ReadTiffGeoRef(const uint8_t* data, size_t size, uint32_t page, GeoRef& out);
// Where a file's pixels are, as GDAL finds it: GDAL's .aux.xml next to it (CRS, transform, the bands' metadata), then
// a TIFF page's own keys (tiff), then a world file (.tfw / .tifw for .tif, .jgw for .jpg ...; .wld) with the CRS of
// its .prj; the transform from the first that has one, the CRS too. path empty: the file's own alone. On its stored
// pixels, width x height (0: the TIFF page's).
bool ReadGeoRef(const uint8_t* data, size_t size, bool tiff, uint32_t page, const std::wstring& path, uint32_t width,
                uint32_t height, GeoRef& out);
// A CRS from WKT (1 or 2, OGC's or ESRI's) or "EPSG:n"; a CRS EPSG defines (its AUTHORITY / ID) from the table.
bool CrsFromWkt(const std::string& wkt, Crs& out);

// What a TIFF of w x h pixels at this place has in its tags (EncodeTiff): the file's own GeoKeys, or ones made of its CRS
// (its EPSG code, else its WKT in the citation, as ESRI writes it and GDAL reads it), and the transform of these pixels.
struct GeoTiffTags {
    GeoKeyTags keys;
    std::vector<double> scale, tie, matrix;  // 33550, 33922, 34264
    std::string metadata;                    // 42112: GDAL's metadata of the bands
};
// bands: the file's band (0-based) of each sample written.
GeoTiffTags MakeGeoTiffTags(const GeoRef& g, const std::vector<uint32_t>& bands);

// Text for the info panel and the status bar.
// 37.613506°N  (digits after the point)
std::wstring FormatLat(double lat, int digits = 6);
std::wstring FormatLon(double lon, int digits = 6);
// 37°36'48.61"N
std::wstring FormatDms(double deg, bool lat, int secDigits = 2);
// A length in metres: "12.3 m", "4.56 km"
std::wstring FormatMetres(double m);
std::wstring FormatArea(double m2);
// The place of a point of a located map's pixels (px, py: continuous, (0, 0) the first pixel's corner) for the status
// bar: "37.5612°N  127.0073°E", to the digit of about a pixel's size; mapToo: then its map coordinates
// ("E 324015.0  N 4159015.0 m", or the degrees of a geographic CRS's own datum). Empty: not located, or off the earth.
std::wstring FormatPlace(const GeoRef& g, double px, double py, bool mapToo);
// A band's value in its unit: the stored value v by GDAL's scale and offset ("293.15 K"); empty when the band has
// neither a scale nor a unit.
std::wstring FormatBandValue(const GeoRef& g, size_t band, double v);

}  // namespace deneb
