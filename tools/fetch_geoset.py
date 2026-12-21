"""Downloads real GeoTIFF / BigTIFF test files into samples/geo/real/<source>/. Files already there are kept.

    python tools/fetch_geoset.py              core set, about 1.1 GB
    python tools/fetch_geoset.py --big        and the large ones, about 2.6 GB more
    python tools/fetch_geoset.py --list       what it would fetch
    python tools/fetch_geoset.py --only gdal-autotest,osgeo

samples/ is not committed: these files come under their own terms (samples/geo/README.md lists them) and are for
local testing only. The synthetic set with known answers is tools/make_geoset.py.

Sources:
  osgeo          download.osgeo.org/geotiff/samples: the classic GeoTIFF samples (many projections, odd writers),
                 each with its .lgo (listgeo's output: the GeoKeys and corners, a known answer for the key parser)
  gdal-autotest  every TIFF in GDAL's autotest/gcore/data (pinned commit): ~380 tiny edge cases (BigTIFF byte
                 orders and offset types, LERC, JXL, predictors 2/3, Int8/Int64/Float16/complex, nodata, masks,
                 overviews, YCbCr, sparse files, deliberately broken files) with their .aux.xml / .ovr / .tfw
  copernicus-dem Copernicus GLO-30 DEM COGs: Float32, Deflate + floating-point predictor (3), overviews
  usgs-3dep      USGS 3DEP DEM: Float32, LZW, nodata -999999
  worldcover     ESA WorldCover 10 m: UInt8 palette classes, 36000 x 36000 (1.3 GP) in 87 MB, overviews
  sentinel2      Sentinel-2 L2A COGs of one scene over Seoul: UInt16 reflectance (scale/offset in the metadata),
                 the SCL class map, the 8-bit TCI, the small preview
  maxar          Maxar Open Data ARD: visual (RGB, JPEG/YCbCr COG), 8-band multispectral UInt16, panchromatic
  naip           USDA NAIP: 4-band RGBN UInt8 (the 4th band is near-infrared, not alpha), via Planetary Computer
  natural-earth  Natural Earth shaded relief rasters (plain RGB GeoTIFF in a zip, EPSG:4326, whole world)
"""
import argparse
import concurrent.futures as cf
import json
import re
import sys
import urllib.parse
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "samples" / "geo" / "real"
UA = {"User-Agent": "deneb-test-fetch"}

OSGEO = "https://download.osgeo.org/geotiff/samples/"
GDAL_SHA = "b5fd6513436efc2b211a059242fecca3d099dea0"  # OSGeo/gdal master, 2026-12-21
GDAL_RAW = f"https://raw.githubusercontent.com/OSGeo/gdal/{GDAL_SHA}/"
GDAL_DIRS = ("autotest/gcore/data/", "autotest/gcore/data/gtiff/")
COP = "https://copernicus-dem-30m.s3.amazonaws.com/"
S2 = ("https://e84-earth-search-sentinel-data.s3.us-west-2.amazonaws.com/sentinel-2-c1-l2a/52/S/CG/2026/11/"
      "S2B_T52SCG_20261107T022201_L2A/")
MAXAR = ("https://maxar-opendata.s3.amazonaws.com/events/Earthquake-Myanmar-March-2025/ard/46/122000133102/"
         "2025-03-30/10400100A4699C00-")
NAIP = "naip:v002/ca/2024/ca_060cm_2024/37122/m_3712213_se_10_060_20240520.tif"  # San Francisco, signed when fetched
NE = "https://naciscdn.org/naturalearth/"


def cop(tile):
    name = f"Copernicus_DSM_COG_10_{tile}_DEM"
    return f"{COP}{name}/{name}.tif"


# (source folder, url, big): big ones only with --big.
STATIC = [
    ("copernicus-dem", cop("N46_00_E007_00"), False),  # Bernese Alps
    ("copernicus-dem", cop("N33_00_E126_00"), False),  # Jeju (sea: the DEM's 0 or no data)
    ("usgs-3dep", "https://prd-tnm.s3.amazonaws.com/StagedProducts/Elevation/1/TIFF/current/n40w106/USGS_1_n40w106.tif", False),
    ("usgs-3dep", "https://prd-tnm.s3.amazonaws.com/StagedProducts/Elevation/13/TIFF/current/n40w106/USGS_13_n40w106.tif", True),
    ("worldcover", "https://esa-worldcover.s3.eu-central-1.amazonaws.com/v200/2021/map/ESA_WorldCover_10m_2021_v200_N36E126_Map.tif", False),
    ("sentinel2", S2 + "L2A_PVI.tif", False),
    ("sentinel2", S2 + "SCL.tif", False),
    ("sentinel2", S2 + "B04.tif", False),
    ("sentinel2", S2 + "TCI.tif", True),
    ("sentinel2", S2 + "B08.tif", True),
    ("maxar", MAXAR + "visual.tif", False),
    ("maxar", MAXAR + "ms.tif", False),
    ("maxar", MAXAR + "pan.tif", True),
    ("naip", NAIP, True),
    ("natural-earth", NE + "50m/raster/NE1_50M_SR_W.zip", False),
    ("natural-earth", NE + "10m/raster/NE1_HR_LC_SR_W.zip", True),
]


def get(url, timeout=60):
    with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=timeout) as r:
        return r.read()


def osgeo_files():
    """Every .tif and its companions under download.osgeo.org/geotiff/samples/, by walking the listings."""
    out, todo = [], [""]
    while todo:
        sub = todo.pop()
        html = get(OSGEO + sub).decode("latin-1")
        for href in re.findall(r'href="([^"?][^"]*)"', html):
            if href.startswith("..") or href.startswith("/") or "://" in href:
                continue
            if href.endswith("/"):
                todo.append(sub + href)
            elif re.search(r"\.(tif|tiff|lgo|txt|hdr|rep)$|^readme", href, re.I):
                out.append((("osgeo/" + sub).rstrip("/"), OSGEO + sub + href, False))
    return sorted(out)


def gdal_files():
    """The TIFFs of GDAL's autotest/gcore/data (and its gtiff/) at GDAL_SHA, and their sidecar files."""
    tree = json.loads(get(f"https://api.github.com/repos/OSGeo/gdal/git/trees/{GDAL_SHA}?recursive=1"))
    paths = {e["path"] for e in tree["tree"] if e["type"] == "blob"}
    out = []
    for d in GDAL_DIRS:
        here = {p[len(d):] for p in paths if p.startswith(d) and "/" not in p[len(d):]}
        tifs = {n for n in here if re.search(r"\.tiff?$", n, re.I)}
        stems = {re.sub(r"\.tiff?$", "", n, flags=re.I) for n in tifs}
        for n in sorted(here):
            side = any(n.startswith(t + ".") for t in tifs) or any(
                re.fullmatch(re.escape(s) + r"\.(tfw|tifw|wld|aux|ovr|msk|imd|rpb|prj)", n, re.I) for s in stems)
            if n in tifs or side:
                out.append(("gdal-autotest" + ("/gtiff" if d.endswith("gtiff/") else ""), GDAL_RAW + d + n, False))
    return out


def sign(url):
    """A Planetary Computer blob, with the anonymous read token of its collection."""
    if not url.startswith("naip:"):
        return url
    tok = json.loads(get("https://planetarycomputer.microsoft.com/api/sas/v1/token/naip"))["token"]
    return "https://naipeuwest.blob.core.windows.net/naip/" + url[5:] + "?" + tok


def fetch(sub, url):
    name = urllib.parse.unquote(url.split("?", 1)[0].rsplit("/", 1)[1])
    dest = OUT / sub / name
    if dest.exists() and dest.stat().st_size > 0:
        return dest, "kept"
    dest.parent.mkdir(parents=True, exist_ok=True)
    part = dest.with_name(dest.name + ".part")
    req = urllib.request.Request(sign(url), headers=UA)
    with urllib.request.urlopen(req, timeout=180) as r, open(part, "wb") as f:
        while chunk := r.read(1 << 20):
            f.write(chunk)
    part.replace(dest)
    return dest, "fetched"


def unzip(z):
    """The .tif (and its world file) of a Natural Earth zip, next to it."""
    with zipfile.ZipFile(z) as zf:
        for info in zf.infolist():
            n = Path(info.filename).name
            if not n or not re.search(r"\.(tif|tfw|prj|txt)$", n, re.I):
                continue
            dest = z.parent / n
            if not dest.exists():
                with zf.open(info) as src, open(dest, "wb") as f:
                    while chunk := src.read(1 << 20):
                        f.write(chunk)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--list", action="store_true", help="print what would be fetched")
    ap.add_argument("--big", action="store_true", help="the large files too (about 2.6 GB more)")
    ap.add_argument("--only", help="comma-separated source folders (osgeo, gdal-autotest, sentinel2, ...)")
    ap.add_argument("--jobs", type=int, default=6, help="downloads at once (default 6)")
    args = ap.parse_args()
    only = set(args.only.split(",")) if args.only else None
    want = lambda sub: only is None or sub.split("/")[0] in only  # noqa: E731
    files = []
    if want("osgeo"):
        files += osgeo_files()
    if want("gdal-autotest"):
        files += gdal_files()
    files += [f for f in STATIC if want(f[0])]
    files = [(s, u) for s, u, big in files if args.big or not big]
    if args.list:
        for sub, url in files:
            print(f"{sub:28} {url}")
        print(f"{len(files)} files")
        return 0
    failed = 0
    with cf.ThreadPoolExecutor(max(1, args.jobs)) as pool:
        jobs = {pool.submit(fetch, s, u): (s, u) for s, u in files}
        for job in cf.as_completed(jobs):
            sub, url = jobs[job]
            try:
                dest, what = job.result()
                if what == "fetched" or dest.stat().st_size > 5e6:
                    print(f"{what:8} {dest.relative_to(OUT).as_posix():70} {dest.stat().st_size / 1e6:9.2f} MB")
                if dest.suffix.lower() == ".zip":
                    unzip(dest)
            except Exception as e:  # noqa: BLE001
                failed += 1
                print(f"FAILED   {sub}/{url.split('?')[0].rsplit('/', 1)[1]}: {e}")
    total = sum(p.stat().st_size for p in OUT.rglob("*") if p.is_file() and p.suffix != ".part")
    print(f"{len(files) - failed} of {len(files)} files, {total / 1e6:.0f} MB in {OUT}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
