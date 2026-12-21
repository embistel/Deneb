"""Checks where Deneb puts each test file's pixels on the earth (geo.h, codec/georef.cpp) against GDAL and PROJ.

    python tools/georef_check.py [--out samples/geo/GEOREF.md] [files or folders ...]

For every TIFF under samples/geo (or the files and folders given) it runs `deneb-cli geo --json` (many files to a
run) and compares, file by file:

  * the transform with GDAL's (rasterio: the .aux.xml, the file's keys, a world file, in GDAL's order);
  * the CRS: the EPSG code GDAL finds, else (a CRS of the file's own) the ellipsoid;
  * longitude and latitude of a 5 x 5 grid of pixel corners: Deneb's projection against PROJ's (pyproj, from the
    file's CRS to its own geographic CRS, prime meridian and unit counted), in millimetres on the ground, and back;
  * WGS 84's longitude and latitude against PROJ's choice of transformation (information: a grid PROJ has, or the
    ballpark it falls back to, may differ from the one Helmert Deneb takes, by up to its stated accuracy).

Verdicts: OK (transform and CRS as GDAL's, every point within 1 mm), CRS (the CRS differs, no points to compare),
FAR (a point off by more than 1 mm), CODE (the points agree, but GDAL names another EPSG code or finds one
by matching the definition), LOCAL (GDAL's CRS is a local one, and Deneb does not place it either), KNOWN (a
difference explained in KNOWN), MISS (GDAL locates it, Deneb does not), EXTRA (the reverse), DIFF (the
transform differs), NONE (neither has a place).
"""
import argparse
import json
import math
import subprocess
import sys
from pathlib import Path

import numpy as np
import pyproj
import rasterio
from rasterio.errors import NotGeoreferencedWarning

import warnings

warnings.filterwarnings("ignore", category=NotGeoreferencedWarning)
warnings.filterwarnings("ignore")

ROOT = Path(__file__).resolve().parent.parent
CLI = ROOT / "build" / "release" / "deneb-cli.exe"
EXTS = {".tif", ".tiff", ".gtif", ".jpg", ".png"}


def files_of(args):
    out = []
    for a in args or [str(ROOT / "samples" / "geo")]:
        p = Path(a)
        if p.is_dir():
            out += sorted(q for q in p.rglob("*") if q.suffix.lower() in EXTS and q.is_file())
        elif p.is_file():
            out.append(p)
    return out


def deneb(files):
    res = {}
    for i in range(0, len(files), 40):
        chunk = files[i:i + 40]
        r = subprocess.run([str(CLI), "geo", "--json"] + [str(f) for f in chunk], capture_output=True, timeout=600)
        lines = r.stdout.decode("utf-8", "replace").splitlines()
        for f, line in zip(chunk, lines):
            try:
                res[f] = json.loads(line)
            except json.JSONDecodeError:
                res[f] = {"error": line[:200]}
    return res


def ground_mm(lon1, lat1, lon2, lat2):
    """Small distances on the sphere of 6371 km, in mm."""
    dlat = math.radians(lat2 - lat1)
    dlon = math.radians(((lon2 - lon1 + 180) % 360) - 180) * math.cos(math.radians((lat1 + lat2) / 2))
    return 6371000e3 * math.hypot(dlat, dlon)


def geodetic_of(crs):
    """The CRS's own geographic CRS and how to make its coordinates degrees east of Greenwich."""
    g = crs.geodetic_crs
    pm = g.prime_meridian
    pm_deg = pm.longitude * (pm.unit_conversion_factor * 180 / math.pi) if pm else 0.0
    unit = g.axis_info[0].unit_conversion_factor * 180 / math.pi if g.axis_info else 1.0
    lonlat = pyproj.Transformer.from_crs(crs, g, always_xy=True)
    return lonlat, pm_deg, unit


# Files where GDAL or PROJ cannot be followed (the reason)
KNOWN = {
    "cyl_equi.tif": "GDAL finds no ellipsoid 7023 (International 1967) and takes WGS 84's; Deneb takes ED50's",
    "tiff_srs_iau_2015_30110.tif": "PROJ has no transformation for the Moon's CRS",
    "3376.tif": "GDAL reads its IMAGINE .aux (HFA), Deneb does not",
    "vdg.tif": "PROJ's vandg inverse loses digits a few metres from the central meridian (its own forward of its "
               "answer misses by 5 cm); PROJ's forward of Deneb's answer lands on the point",
}


def check(path, d):
    row = {"file": str(path.relative_to(ROOT)) if path.is_relative_to(ROOT) else str(path)}
    if "error" in d:
        row.update(verdict="ERROR", note=d["error"])
        return row
    try:
        ds = rasterio.open(path)
    except Exception as e:  # GDAL cannot open it
        row.update(verdict="SKIP", note=f"GDAL: {str(e)[:60]}")
        return row
    with ds:
        gcrs = ds.crs
        gt_ref = ds.transform.to_gdal() if not ds.transform.is_identity else None
        gcps = ds.gcps[0] if ds.gcps else []
    row["deneb"] = d.get("name", "") + (f" (EPSG:{d['epsg']})" if d.get("epsg") else "")
    row["gdal"] = (gcrs.to_string() if gcrs else "-")[:60]
    located = d.get("located", False)
    local = bool(gcrs) and gcrs.to_wkt().startswith(("LOCAL_CS", "ENGCRS", "ENGINEERINGCRS"))
    if gt_ref is None and not d.get("transform"):
        if not gcps:
            row["verdict"] = "NONE"
            return row
        mine = d.get("gcpList", [])
        off = max((max(abs(m[0] - g.col), abs(m[1] - g.row), abs(m[2] - g.x), abs(m[3] - g.y))
                   for m, g in zip(mine, gcps)), default=0)
        row["verdict"] = "OK" if len(mine) == len(gcps) and off < 1e-6 else "DIFF"
        row["note"] = f"{len(gcps)} GCPs" + (f", {len(mine)} here, off {off:.3g}" if row["verdict"] == "DIFF" else "")
        return row
    if gt_ref is None:
        row.update(verdict="EXTRA", note="GDAL has no transform")
        return row
    if not d.get("transform"):
        row.update(verdict="MISS", note="no transform")
        return row
    gt = d["gt"]
    scale = max(abs(v) for v in gt_ref[1:3] + gt_ref[4:6]) or 1
    dgt = max(abs(gt[i] - gt_ref[i]) for i in (1, 2, 4, 5)) / scale
    origin = max(abs(gt[0] - gt_ref[0]), abs(gt[3] - gt_ref[3]))
    row["gt"] = "same" if origin <= 1e-6 * max(1, scale) and dgt <= 1e-9 else f"off {origin:.3g}"
    # the CRS
    crs_note = ""
    ref_epsg = None
    if gcrs:
        try:
            ref_epsg = gcrs.to_epsg()
        except Exception:
            ref_epsg = None
    if ref_epsg and d.get("epsg") and ref_epsg != d["epsg"]:
        crs_note = f"EPSG {d['epsg']} vs GDAL {ref_epsg}"
    elif ref_epsg and not d.get("epsg"):
        crs_note = f"GDAL: EPSG {ref_epsg}"
    # the points
    worst = None
    back = 0.0
    wgs = None
    if gcrs and located:
        try:
            crs = pyproj.CRS.from_wkt(gcrs.to_wkt())
            lonlat, pm_deg, unit = geodetic_of(crs)
            to84 = pyproj.Transformer.from_crs(crs, 4326, always_xy=True)
            for p in d["points"]:
                px, py, x, y, lon, lat, x2, y2, wlon, wlat = p
                if lon is None:
                    continue
                rl, rb = lonlat.transform(x, y)
                if not (np.isfinite(rl) and np.isfinite(rb)):
                    continue
                rl = rl * unit + pm_deg
                rb = rb * unit
                e = ground_mm(lon, lat, rl, rb)
                worst = e if worst is None else max(worst, e)
                if x2 is not None:
                    back = max(back, math.hypot(x2 - x, y2 - y) * d.get("unit", 1) * 1000)
                if wlon is not None:
                    wl, wb = to84.transform(x, y)
                    if np.isfinite(wl):
                        w = ground_mm(wlon, wlat, wl, wb) / 1000
                        wgs = w if wgs is None else max(wgs, w)
        except Exception as ex:
            crs_note += f" pyproj: {str(ex)[:50]}"
    row["mm"] = "-" if worst is None else f"{worst:.3g}"
    row["back"] = f"{back:.2g}" if located else "-"
    row["wgs84"] = "-" if wgs is None else f"{wgs:.3g}"
    if local and not located and row["gt"] == "same":
        row.update(verdict="LOCAL", note="neither places it on the earth" + (f" ({d.get('methodName')})" if d.get("methodName") else ""))
        return row
    if path.name in KNOWN:
        row["note"] = KNOWN[path.name]
    if gcrs and not located:
        row.update(verdict="KNOWN" if path.name in KNOWN else "MISS", note=row.get("note") or ((d.get("methodName") or d.get("name") or "no CRS") + " " + crs_note))
        return row
    if row["gt"] != "same":
        row["verdict"] = "DIFF"
    elif worst is not None and worst > 1.0:
        row["verdict"] = "FAR"
    elif crs_note and worst is not None:
        row["verdict"] = "CODE"  # the same points; GDAL names another EPSG code (or finds one by matching)
    elif crs_note:
        row["verdict"] = "CRS"
    else:
        row["verdict"] = "OK"
    row["note"] = row.get("note") or crs_note.strip()
    if path.name in KNOWN and row["verdict"] != "OK":
        row["verdict"] = "KNOWN"
    return row


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("paths", nargs="*")
    ap.add_argument("--out", default=str(ROOT / "samples" / "geo" / "GEOREF.md"))
    a = ap.parse_args()
    files = files_of(a.paths)
    results = deneb(files)
    rows = [check(f, results.get(f, {"error": "no output"})) for f in files]
    counts = {}
    for r in rows:
        counts[r["verdict"]] = counts.get(r["verdict"], 0) + 1
    lines = ["# Deneb's georeferencing against GDAL and PROJ", "",
             f"`python tools/georef_check.py` ({len(rows)} files): " + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())), "",
             "mm: the farthest of 25 pixel corners from PROJ's longitude and latitude (on the CRS's own datum), in "
             "millimetres; back: the projection back, mm; WGS 84: the farthest from PROJ's WGS 84, in metres "
             "(the datum shifts may differ).", "",
             "| file | verdict | Deneb | GDAL | transform | mm | back | WGS 84 m | note |", "|---|---|---|---|---|---|---|---|---|"]
    for r in rows:
        lines.append("| {file} | {verdict} | {deneb} | {gdal} | {gt} | {mm} | {back} | {wgs84} | {note} |".format(
            **{k: str(r.get(k, "")).replace("|", "/") for k in ("file", "verdict", "deneb", "gdal", "gt", "mm", "back", "wgs84", "note")}))
    Path(a.out).write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(", ".join(f"{k} {v}" for k, v in sorted(counts.items())))
    for r in rows:
        if r["verdict"] not in ("OK", "NONE", "SKIP"):
            print(f"  {r['verdict']:6} {r['file']}: {r.get('deneb', '')} | {r.get('gdal', '')} | gt {r.get('gt', '')} | "
                  f"mm {r.get('mm', '')} | {r.get('note', '')}")


if __name__ == "__main__":
    sys.exit(main())
