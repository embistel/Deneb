"""Writes src/codec/epsg_data.inc: the coordinate reference systems Deneb can compute, from PROJ's proj.db (the EPSG
Geodetic Parameter Dataset), as a zstd-compressed text table in a C++ byte array.

    python tools/make_epsg_table.py              (needs: pip install pyproj imagecodecs)

The table (one record a line, fields split by |, before compression):

    E code|name|a|1/f                  ellipsoid (1/f 0: a sphere), metres
    D code|name|ellipsoid|pm           geodetic datum and its prime meridian
    M code|name|longitude              prime meridian, degrees east of Greenwich
    G code|name|datum                  geographic 2D CRS
    H code|tx,ty,tz,rx,ry,rz,ds|accuracy|south,west,north,east
                                       a Helmert transformation of geographic CRS code to WGS 84 (position vector
                                       convention: metres, arc-seconds, ppm), its accuracy in metres and where it
                                       applies; to a CRS of a datum WGS 84 holds within a metre (ETRS89, NAD83,
                                       KGD2002 ...) when EPSG has none to WGS 84 itself
    C code|name|method|param=value;... conversion (a projection and its parameters: EPSG parameter codes, angles in
                                       degrees, lengths in metres, scales as factors)
    P code|name|geographic|conversion|unit|axes
                                       projected CRS; unit: metres per unit of its axes; axes "ne" when its first axis
                                       is the northing (GeoTIFF and GDAL still give easting first)
    V code|name|unit                   vertical CRS
    U code|name|factor|kind            unit of measure: metres (kind l) or degrees (kind a) per unit; factor 0: the
                                       sexagesimal DMS of EPSG 9110 (DDD.MMSSsss)

Only the projections geo.cpp computes are written (their EPSG method codes in METHODS), deprecated CRSs too (files
still name them), with every datum, ellipsoid and conversion they need.
"""
import math
import os
import sqlite3
import sys
from pathlib import Path

import imagecodecs
import pyproj

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "src" / "codec" / "epsg_data.inc"

# EPSG method codes of the projections geo.cpp computes
METHODS = {
    9807, 9808, 1111,               # Transverse Mercator, south orientated, 3D
    9801, 9802, 9803, 1102, 1051, 9826,  # Lambert Conic Conformal: 1SP, 2SP, Belgium, 1SP B, Michigan, west orientated
    9822,                           # Albers Equal Area
    9804, 9805, 1024, 1026,         # Mercator A, B, Popular Visualisation, spherical
    9810, 9829,                     # Polar Stereographic A, B
    9809,                           # Oblique Stereographic
    9820, 1027,                     # Lambert Azimuthal Equal Area, spherical
    9806,                           # Cassini-Soldner
    9812, 9815,                     # Hotine Oblique Mercator A, B
    1028, 1029, 9842, 9823,         # Equidistant Cylindrical (and spherical)
    9835, 9834,                     # Lambert Cylindrical Equal Area (and spherical)
    9818,                           # American Polyconic
    1125,                           # Azimuthal Equidistant
    1078,                           # Equal Earth
    1119, 9840,                     # Equidistant Conic, Orthographic
}
# Geographic CRSs on a datum WGS 84 holds within about a metre: a Helmert to one of them stands for one to WGS 84
WGS84_LIKE = {"4326", "4258", "4269", "4737", "4283", "7844", "4612", "6668", "4490", "4674", "4148", "4167", "4617",
              "4619", "4624", "4627", "4640", "4659", "4661", "4667", "4670", "4686", "4689", "4694", "4746", "4747",
              "4755", "4758", "4759", "4761", "4762", "4763", "4764", "4765", "4952", "5252", "5264", "5340", "5354"}


def main():
    db = Path(pyproj.datadir.get_data_dir()) / "proj.db"
    c = sqlite3.connect(db)
    c.row_factory = sqlite3.Row
    uom = {(r["auth_name"], str(r["code"])): r for r in c.execute("select * from unit_of_measure")}

    def angle_deg(v, ua, uc):
        u = uom[(ua, str(uc))]
        if str(uc) == "9110":  # sexagesimal DMS: DDD.MMSSsss
            s = -1 if v < 0 else 1
            v = abs(v)
            d = math.floor(v)
            m = math.floor(round((v - d) * 100, 8))
            sec = (v - d) * 10000 - m * 100
            return s * (d + m / 60 + sec / 3600)
        return v * u["conv_factor"] * 180 / math.pi

    def convert(v, ua, uc):
        if v is None:
            return None
        u = uom[(ua, str(uc))]
        if u["type"] == "angle":
            return angle_deg(v, ua, uc)
        return v * u["conv_factor"]

    lines = []
    # conversions of the supported methods
    convs = {}
    for r in c.execute("select * from conversion_table where auth_name='EPSG'"):
        if int(r["method_code"]) not in METHODS:
            continue
        ps = []
        for i in range(1, 8):
            code = r[f"param{i}_code"]
            if code is None:
                continue
            v = convert(r[f"param{i}_value"], r[f"param{i}_uom_auth_name"], r[f"param{i}_uom_code"])
            ps.append(f"{code}={v:.12g}")
        convs[str(r["code"])] = f"C {r['code']}|{r['name']}|{r['method_code']}|{';'.join(ps)}"

    # projected CRSs on them
    axes_of = {}
    for r in c.execute("select coordinate_system_code cs, orientation, coordinate_system_order o, uom_auth_name ua, uom_code uc "
                       "from axis where auth_name='EPSG'"):
        axes_of.setdefault(str(r["cs"]), []).append(r)
    projected, geog_used = [], set()
    for r in c.execute("select * from projected_crs where auth_name='EPSG'"):
        if r["conversion_auth_name"] != "EPSG" or str(r["conversion_code"]) not in convs or r["geodetic_crs_auth_name"] != "EPSG":
            continue
        ax = sorted(axes_of.get(str(r["coordinate_system_code"]), []), key=lambda a: a["o"])
        if not ax:
            continue
        u = uom[(ax[0]["ua"], str(ax[0]["uc"]))]
        if u["type"] != "length":
            continue
        order = "ne" if ax[0]["orientation"] in ("north", "south") else "en"
        projected.append(f"P {r['code']}|{r['name']}|{r['geodetic_crs_code']}|{r['conversion_code']}|{u['conv_factor']:.15g}|{order}")
        geog_used.add(str(r["geodetic_crs_code"]))

    # geographic CRSs (all 2D ones: GeographicTypeGeoKey names them), their Helmerts to WGS 84 and where they apply
    extent = {}
    for r in c.execute("select u.object_code code, e.south_lat s, e.west_lon w, e.north_lat n, e.east_lon e from usage u "
                       "join extent e on e.auth_name=u.extent_auth_name and e.code=u.extent_code "
                       "where u.object_table_name='helmert_transformation' and u.object_auth_name='EPSG'"):
        extent.setdefault(str(r["code"]), (r["s"], r["w"], r["n"], r["e"]))
    helmert = {}
    direct = set()
    rows = list(c.execute("select * from helmert_transformation_table where auth_name='EPSG' and deprecated=0 "
                          "and target_crs_auth_name='EPSG' and method_code in (9603, 9606, 9607)"))
    for r in rows:
        if str(r["target_crs_code"]) == "4326":
            direct.add(str(r["source_crs_code"]))
    for r in rows:
        src, dst = str(r["source_crs_code"]), str(r["target_crs_code"])
        if dst != "4326" and not (dst in WGS84_LIKE and src not in direct and src not in WGS84_LIKE):
            continue
        acc = r["accuracy"] if r["accuracy"] is not None else 999
        box = extent.get(str(r["code"]), (-90, -180, 90, 180))
        t = [r["tx"] or 0, r["ty"] or 0, r["tz"] or 0]
        t = [convert(v, r["translation_uom_auth_name"] or "EPSG", r["translation_uom_code"] or 9001) for v in t]
        rot = [0.0, 0.0, 0.0]
        ds = 0.0
        if int(r["method_code"]) != 9603:
            for i, k in enumerate(("rx", "ry", "rz")):
                rot[i] = convert(r[k] or 0, r["rotation_uom_auth_name"], r["rotation_uom_code"]) * 3600  # arc-seconds
            ds = convert(r["scale_difference"] or 0, r["scale_difference_uom_auth_name"], r["scale_difference_uom_code"]) * 1e6
            if int(r["method_code"]) == 9607:  # coordinate frame -> position vector
                rot = [-v for v in rot]
        helmert.setdefault(src, set()).add(f"H {src}|{','.join(f'{v:.10g}' for v in t + rot + [ds])}|{acc:g}|"
                                           f"{','.join(f'{v:g}' for v in box)}")
    geogs, datums_used = [], set()
    for r in c.execute("select * from geodetic_crs where auth_name='EPSG' and type='geographic 2D'"):
        if r["datum_auth_name"] != "EPSG":
            continue
        geogs.append(f"G {r['code']}|{r['name']}|{r['datum_code']}")
        datums_used.add(str(r["datum_code"]))
    missing = geog_used - {g.split("|")[0][2:] for g in geogs}
    if missing:  # projected CRSs on a 3D or deprecated geographic CRS: their datum still
        for r in c.execute(f"select * from geodetic_crs where auth_name='EPSG' and code in ({','.join(missing)})"):
            geogs.append(f"G {r['code']}|{r['name']}|{r['datum_code']}")
            datums_used.add(str(r["datum_code"]))
    known = {g.split("|")[0][2:] for g in geogs}
    helmerts = sorted(h for src, hs in helmert.items() if src in known for h in hs)

    # datums (every one: GeogGeodeticDatumGeoKey names them) and their ellipsoids
    pms = [f"M {r['code']}|{r['name']}|{angle_deg(r['longitude'], r['uom_auth_name'], r['uom_code']):.12g}"
           for r in c.execute("select * from prime_meridian where auth_name='EPSG'")]
    datums, ells_used = [], set()
    for r in c.execute("select * from geodetic_datum where auth_name='EPSG'"):
        if r["ellipsoid_auth_name"] != "EPSG":
            continue
        datums.append(f"D {r['code']}|{r['name']}|{r['ellipsoid_code']}|{r['prime_meridian_code']}")
        ells_used.add(str(r["ellipsoid_code"]))
    ells = []
    for r in c.execute("select * from ellipsoid where auth_name='EPSG'"):
        a = convert(r["semi_major_axis"], r["uom_auth_name"], r["uom_code"])
        if r["inv_flattening"] is not None:
            invf = r["inv_flattening"]
        else:
            b = convert(r["semi_minor_axis"], r["uom_auth_name"], r["uom_code"])
            invf = 0 if b == a else a / (a - b)
        ells.append(f"E {r['code']}|{r['name']}|{a:.12g}|{invf:.12g}")

    verts = []
    for r in c.execute("select v.code, v.name, a.uom_auth_name ua, a.uom_code uc from vertical_crs v join axis a on "
                       "a.coordinate_system_auth_name=v.coordinate_system_auth_name and a.coordinate_system_code=v.coordinate_system_code "
                       "where v.auth_name='EPSG'"):
        verts.append(f"V {r['code']}|{r['name']}|{uom[(r['ua'], str(r['uc']))]['conv_factor']:.12g}")

    units = []
    for r in c.execute("select * from unit_of_measure where auth_name='EPSG' and type in ('length', 'angle')"):
        if str(r["code"]) == "9110":
            units.append(f"U 9110|{r['name']}|0|a")
        elif r["conv_factor"] is not None:
            f = r["conv_factor"] * (180 / math.pi if r["type"] == "angle" else 1)
            units.append(f"U {r['code']}|{r['name']}|{f:.15g}|{'a' if r['type'] == 'angle' else 'l'}")
    lines = units + pms + ells + datums + geogs + helmerts + list(convs.values()) + projected + verts
    text = ("\n".join(lines) + "\n").encode("utf-8")
    packed = imagecodecs.zstd_encode(text, level=19)
    meta = c.execute("select key, value from metadata").fetchall()
    version = {k: v for k, v in meta}
    head = (f"// Generated by tools/make_epsg_table.py from PROJ {pyproj.proj_version_str}'s proj.db "
            f"(EPSG {version.get('EPSG.VERSION', '?')}, {version.get('EPSG.DATE', '?')}): do not edit.\n"
            "// The EPSG Geodetic Parameter Dataset (epsg.org), its coordinate reference systems that geo.cpp computes:\n"
            f"// {len(projected)} projected, {len(geogs)} geographic, {len(verts)} vertical; {len(text)} bytes of text, zstd-compressed.\n")
    body = [f"static const char kEpsgVersion[] = \"EPSG {version.get('EPSG.VERSION', '?')} ({version.get('EPSG.DATE', '?')}), "
            f"from PROJ {pyproj.proj_version_str}\";",
            f"static const size_t kEpsgTextSize = {len(text)};", f"static const unsigned char kEpsgData[{len(packed)}] = {{"]
    for i in range(0, len(packed), 24):
        body.append("    " + ",".join(str(b) for b in packed[i:i + 24]) + ",")
    body.append("};")
    OUT.write_text(head + "\n".join(body) + "\n", encoding="utf-8", newline="\n")
    print(f"{OUT}: {len(projected)} projected, {len(geogs)} geographic, {len(datums)} datums, {len(ells)} ellipsoids, "
          f"{len(convs)} conversions, {len(helmerts)} Helmerts, {len(verts)} vertical; {len(text)} bytes -> {len(packed)} compressed")


if __name__ == "__main__":
    sys.exit(main())
