"""Builds synthetic GeoTIFF / BigTIFF test files in samples/geo/synth/, each with a known answer.

    python tools/make_geoset.py            about 300 MB
    python tools/make_geoset.py --big      adds two files near and past 4 GB (a classic TIFF of 3.9 GB, a BigTIFF of
                                           4.6 GB): +8.5 GB, a few minutes
    python tools/make_geoset.py --only georef,bands

Needs numpy, Pillow, rasterio (its wheels carry GDAL and PROJ) and tifffile (+ imagecodecs, for JPEG XL in TIFF):
    pip install rasterio tifffile imagecodecs

Every picture is drawn upright (north up) first: a terrain of hills and valleys, "TOP" in its top-left corner, and
in colour pictures red, green and blue patches marked R, G, B under it. A reader that puts the rows the right way up
and reads the samples right shows TOP upright and each patch in its own colour. Files are written by GDAL (through
rasterio), as real GeoTIFFs are; tifffile writes the few layouts GDAL does not (JPEG XL, big-endian BigTIFF, a
multi-page stack, an external overview file).

synth/INDEX.md lists every file with what it tests and what a correct reader shows. synth/georef.json has, for every
georeferenced file, GDAL's and PROJ's answer: the CRS, the affine transform, the four corners, and the centre pixel in
map units and in longitude / latitude: what a coordinate readout must agree with.
"""
import argparse
import json
import warnings
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "samples" / "geo" / "synth"
INDEX = []  # (section, file, tests, expected)
GEOREF = {}

warnings.filterwarnings("ignore", message=".*NotGeoreferenced.*")
warnings.filterwarnings("ignore", category=UserWarning, module="rasterio")


def note(section, path, tests, expect):
    INDEX.append((section, path.relative_to(OUT).as_posix(), tests, expect))
    size = sum(p.stat().st_size for p in path.parent.glob(path.name + "*")) if path.exists() else 0
    print(f"  {path.relative_to(OUT).as_posix():46} {size / 1e6:9.2f} MB")


# ------------------------------------------------------------------ scenes (upright, north up)
def label(h, w, colour, text="TOP"):
    """The TOP label (and R G B patches) of an h x w picture: rgb (h, w, 3) uint8 and its coverage (h, w) 0..1."""
    s = max(12, min(h, w) // 12)
    pad = s // 2
    rgb, cov = Image.new("RGB", (w, h)), Image.new("L", (w, h))
    d, dc = ImageDraw.Draw(rgb), ImageDraw.Draw(cov)
    font = ImageFont.load_default(size=s)
    b = d.textbbox((pad, pad), text, font=font)
    box = (b[0] - pad // 2, b[1] - pad // 2, b[2] + pad // 2, b[3] + pad // 2)
    dc.rectangle(box, fill=255)
    d.rectangle(box, fill=(0, 0, 0))
    d.text((pad, pad), text, fill=(255, 255, 255), font=font)
    if colour:
        y = box[3] + pad
        for i, (name, c) in enumerate((("R", (255, 0, 0)), ("G", (0, 255, 0)), ("B", (0, 0, 255)))):
            x = pad + i * 2 * s
            r = (x, y, x + int(1.7 * s), y + int(1.7 * s))
            d.rectangle(r, fill=c)
            dc.rectangle(r, fill=255)
            d.text((x + s // 3, y + s // 5), name, fill=(255, 255, 255) if name != "G" else (0, 0, 0), font=font)
    return np.asarray(rgb), np.asarray(cov) / 255.0


def terrain(h, w, seed=1):
    """Hills and valleys, 0..1 (float32): a sum of Gaussian hills, a ridge, a river valley and a little noise."""
    rng = np.random.default_rng(seed)
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    y /= h
    x /= w
    z = 0.25 + 0.15 * x
    for _ in range(14):
        cx, cy, r, a = rng.uniform(0, 1), rng.uniform(0, 1), rng.uniform(0.04, 0.2), rng.uniform(0.1, 0.5)
        z += a * np.exp(-((x - cx) ** 2 + (y - cy) ** 2) / (2 * r * r))
    z += 0.12 * np.exp(-((y - 0.3 - 0.4 * x) ** 2) / 0.002)  # a ridge from top-left to bottom-right
    z -= 0.18 * np.exp(-((x - 0.65 - 0.08 * np.sin(y * 9)) ** 2) / 0.0015)  # a river valley, north to south
    z += 0.01 * rng.standard_normal((h, w)).astype(np.float32)
    z = (z - z.min()) / (z.max() - z.min())
    return z.astype(np.float32)


def hillshade(z, az=315, alt=45):
    gy, gx = np.gradient(z * 40)
    slope = np.pi / 2 - np.arctan(np.hypot(gx, gy))
    aspect = np.arctan2(-gx, gy)
    a, al = np.radians(az), np.radians(alt)
    s = np.sin(al) * np.sin(slope) + np.cos(al) * np.cos(slope) * np.cos(a - aspect)
    return np.clip(s, 0, 1)


def gray(h, w, seed=1):
    """Terrain 0..1 with TOP burnt in (TOP white on black)."""
    z = terrain(h, w, seed)
    rgb, cov = label(h, w, False)
    return (z * (1 - cov) + cov * rgb[..., 0] / 255.0).astype(np.float32)


def photo(h, w, seed=1):
    """An aerial-photo-like RGB picture (uint8, bands first) and its near-infrared band (vegetation bright)."""
    z = terrain(h, w, seed)
    hs = hillshade(z)
    water = z < 0.18
    veg = (z > 0.18) & (z < 0.62)
    r = np.where(water, 30, np.where(veg, 70 + 60 * z, 150 + 80 * z))
    g = np.where(water, 70, np.where(veg, 110 + 50 * z, 140 + 70 * z))
    b = np.where(water, 120, np.where(veg, 50 + 30 * z, 130 + 70 * z))
    shade = 0.45 + 0.75 * hs
    rgb = np.stack([r, g, b], -1) * shade[..., None]
    lab, cov = label(h, w, True)
    rgb = rgb * (1 - cov[..., None]) + lab * cov[..., None]
    nir = np.where(water, 15, np.where(veg, 200 + 40 * hs, 110 + 40 * hs)) * (1 - cov) + cov * 128
    return np.clip(rgb, 0, 255).astype(np.uint8).transpose(2, 0, 1), np.clip(nir, 0, 255).astype(np.uint8)


# ------------------------------------------------------------------ writers
def rio():
    import rasterio  # noqa: PLC0415
    return rasterio


def utm52(w, h, px=30.0):
    """A transform near Seoul in UTM zone 52N (EPSG:32652): x 300 km, y 4160 km at the top-left, px metres."""
    from rasterio.transform import from_origin  # noqa: PLC0415
    return "EPSG:32652", from_origin(300000.0, 4160000.0, px, px)


def write(path, bands, crs=None, transform=None, nodata=None, mask=None, colormap=None, descriptions=None,
          scales=None, offsets=None, units=None, tags=None, env=None, overviews=None, **opts):
    """bands: (count, h, w) array. opts: GDAL GTiff creation options (tiled, blockxsize, compress, predictor ...)."""
    rasterio = rio()
    path.parent.mkdir(parents=True, exist_ok=True)
    for p in path.parent.glob(path.name + ".*"):  # .aux.xml / .ovr / .tfw of an earlier run
        p.unlink()
    count, h, w = bands.shape
    prof = dict(driver="GTiff", width=w, height=h, count=count, dtype=opts.pop("dtype", bands.dtype.name),
                crs=crs, transform=transform, nodata=nodata)
    prof.update(opts)
    with rasterio.Env(**(env or {})):
        with rasterio.open(path, "w", **prof) as dst:
            dst.write(bands)
            if mask is not None:
                dst.write_mask(mask)
            if colormap:
                dst.write_colormap(1, colormap)
            for i, d in enumerate(descriptions or (), 1):
                dst.set_band_description(i, d)
            if scales:
                dst.scales = scales
            if offsets:
                dst.offsets = offsets
            if units:
                dst.units = units
            if tags:
                dst.update_tags(**tags)
            if overviews:
                from rasterio.enums import Resampling  # noqa: PLC0415
                dst.build_overviews(overviews, Resampling.average if colormap is None else Resampling.nearest)
    return path


def cog(path, bands, crs, transform, nodata=None, mask=None, **cogopts):
    """A Cloud Optimized GeoTIFF: GDAL's COG driver (CreateCopy), overviews down to 512 px, ghost header."""
    rasterio = rio()
    from rasterio import shutil as rshutil  # noqa: PLC0415
    tmp = path.with_suffix(".src.tif")
    write(tmp, bands, crs, transform, nodata=nodata, mask=mask, tiled=True, blockxsize=512, blockysize=512,
          env={"GDAL_TIFF_INTERNAL_MASK": True}, BIGTIFF="IF_SAFER")
    with rasterio.Env(GDAL_TIFF_INTERNAL_MASK=True):
        rshutil.copy(tmp, path, driver="COG", **cogopts)
    rshutil.delete(tmp)
    return path


def geotags_of(path):
    """The GeoTIFF tags of a file GDAL wrote, for tifffile to write again: (code, dtype, count, value, write once)."""
    import tifffile  # noqa: PLC0415
    out = []
    with tifffile.TiffFile(path) as t:
        for code in (33550, 33922, 34264, 34735, 34736, 34737, 42112, 42113):
            tag = t.pages[0].tags.get(code)
            if tag is not None:
                out.append((code, tag.dtype, tag.count, tag.value, True))
    return out


def georef_of(path, key=None):
    """GDAL's and PROJ's reading of a file's georeferencing, for georef.json."""
    rasterio = rio()
    from rasterio.warp import transform as warp  # noqa: PLC0415
    with rasterio.open(path) as ds:
        r = {"size": [ds.width, ds.height]}
        if ds.crs:
            r["crs"] = ds.crs.to_string()
            r["crs_name"] = ds.crs.to_wkt().split('"')[1] if '"' in ds.crs.to_wkt() else ""
            try:
                r["units"] = ds.crs.linear_units
            except Exception:  # noqa: BLE001
                pass
        t = ds.transform
        if not t.is_identity:
            r["transform_gdal"] = list(t.to_gdal())
            w, h = ds.width, ds.height
            pts = {"top_left": (0, 0), "top_right": (w, 0), "bottom_left": (0, h), "bottom_right": (w, h),
                   "centre_pixel": ((w // 2) + 0.5, (h // 2) + 0.5)}
            xy = {k: t * v for k, v in pts.items()}
            r["corners_map"] = {k: [round(v[0], 6), round(v[1], 6)] for k, v in xy.items()}
            r["centre_pixel_index"] = [w // 2, h // 2]
            if ds.crs:
                xs, ys = warp(ds.crs, "EPSG:4326", [v[0] for v in xy.values()], [v[1] for v in xy.values()])
                r["corners_lonlat"] = {k: [round(a, 8), round(b, 8)] for k, a, b in zip(xy, xs, ys)}
        gcps, gcrs = ds.gcps
        if gcps:
            r["gcps"] = [[g.col, g.row, g.x, g.y] for g in gcps]
            r["gcp_crs"] = gcrs.to_string() if gcrs else None
        if ds.rpcs:
            r["rpc"] = True
        r["nodata"] = ds.nodata if ds.nodata is None or np.isfinite(ds.nodata) else str(ds.nodata)
        r["area_or_point"] = ds.tags().get("AREA_OR_POINT")
        r["scales"], r["offsets"] = list(ds.scales), list(ds.offsets)
        r["descriptions"] = list(ds.descriptions)
    GEOREF[key or path.relative_to(OUT).as_posix()] = r
    return r


# ------------------------------------------------------------------ sections
def types_set():
    sec = "Sample types (one band, UTM 52N, tiled 256, Deflate)"
    h, w = 600, 800
    g = gray(h, w)
    crs, tr = utm52(w, h)
    cases = [
        ("u8", "uint8", 0, 255, "Byte"), ("i8", "int8", -100, 100, "Int8 (SampleFormat 2, 8 bits: GDAL 3.7+)"),
        ("u16", "uint16", 0, 65535, "UInt16, full range"), ("i16", "int16", -500, 4500, "Int16 DEM in metres"),
        ("u32", "uint32", 0, 4.0e9, "UInt32"), ("i32", "int32", -2.0e9, 2.0e9, "Int32"),
        ("u64", "uint64", 0, 1.0e15, "UInt64 (GDAL 3.5+)"), ("i64", "int64", -1.0e15, 1.0e15, "Int64 (GDAL 3.5+)"),
        ("f16", "float16", 0.0, 1.0, "Float16 (SampleFormat 3, 16 bits)"),
        ("f32", "float32", -500.25, 4500.75, "Float32 DEM in metres"),
        ("f64", "float64", -1e-3, 1e-3, "Float64, tiny values (a deformation map)"),
    ]
    for name, dt, lo, hi, what in cases:
        v = lo + g.astype(np.float64) * (hi - lo)
        a = (np.round(v) if np.dtype(dt).kind in "iu" else v).astype(dt)
        p = write(OUT / "types" / f"{name}.tif", a[None], crs, tr, tiled=True, blockxsize=256, blockysize=256,
                  compress="deflate")
        note(sec, p, what, f"Upright TOP over hills; values {lo:g} .. {hi:g} (TOP white = the maximum); the window"
                           " fitted to that range")
    # Complex SAR-like data: amplitude is the terrain, phase turns along x.
    amp = 50 + 950 * g
    ph = np.linspace(0, 8 * np.pi, w)[None, :]
    z = amp * np.exp(1j * ph)
    for name, dt, what in (("cint16", "complex_int16", "CInt16 (SampleFormat 5): SAR single-look complex"),
                           ("cfloat32", "complex64", "CFloat32 (SampleFormat 6)"),
                           ("cfloat64", "complex128", "CFloat64 (SampleFormat 6, 128 bits a sample)")):
        a = z.astype(np.complex64 if dt != "complex128" else np.complex128)
        if dt == "complex_int16":
            a = (np.round(z.real) + 1j * np.round(z.imag)).astype(np.complex64)
        p = write(OUT / "types" / f"{name}.tif", a[None], crs, tr, dtype=dt, tiled=True, blockxsize=256,
                  blockysize=256, compress="deflate")
        note(sec, p, what, "Amplitude |z| = the terrain (50..1000) with TOP; real part alone shows stripes along x."
                           " Not black, no crash")


def nodata_set():
    sec = "No data, masks, alpha"
    h, w = 600, 800
    g = gray(h, w, 2)
    crs, tr = utm52(w, h)
    yy, xx = np.mgrid[0:h, 0:w]
    sea = xx < (w * 0.22 + 40 * np.sin(yy / 50.0))  # the west: sea, no data
    collar = (xx + yy < 150) | (xx - yy > w - 150) | ((w - xx) + (h - yy) < 150) | (yy - xx > h - 150)

    dem = np.round(-50 + 3000 * g).astype(np.int16)
    a = np.where(sea, np.int16(-32768), dem)
    p = write(OUT / "nodata" / "i16_nodata_-32768.tif", a[None], crs, tr, nodata=-32768, tiled=True, compress="deflate",
              predictor=2)
    note(sec, p, "Int16 DEM, sea = -32768 (GDAL_NODATA tag 42113)", "Sea (west, wavy coast) undefined (background /"
         " transparent), not the darkest grey; window and statistics from land only: -50 .. 2950")
    f = (-50 + 3000 * g).astype(np.float32)
    for name, nd, what in (("f32_nodata_-9999", -9999.0, "Float32, no data -9999"),
                           ("f32_nodata_nan", float("nan"), "Float32, no data NaN"),
                           ("f32_nodata_-3.4e38", float(np.finfo(np.float32).min), "Float32, no data = -FLT_MAX "
                                                                                   "(ArcGIS)")):
        a = np.where(sea, np.float32(nd), f)
        p = write(OUT / "nodata" / f"{name}.tif", a[None], crs, tr, nodata=nd, tiled=True, compress="deflate",
                  predictor=3)
        note(sec, p, what + ", predictor 3", "As i16_nodata_-32768.tif (-50 .. 2950 on land)")
    a = np.where(sea, 0, np.round(1 + 254 * g)).astype(np.uint8)
    p = write(OUT / "nodata" / "u8_nodata_0.tif", a[None], crs, tr, nodata=0, tiled=True, compress="deflate")
    note(sec, p, "Byte, no data 0", "Sea undefined; land 1..255")
    a = np.where(sea, 65535, np.round(64000 * g)).astype(np.uint16)
    p = write(OUT / "nodata" / "u16_nodata_65535.tif", a[None], crs, tr, nodata=65535, tiled=True, compress="deflate")
    note(sec, p, "UInt16, no data 65535 (the type's maximum)", "Sea undefined; land 0..64000 fills the window")

    rgb, nir = photo(h, w, 3)
    rgb0 = np.where(collar[None], 0, np.maximum(rgb, 1)).astype(np.uint8)
    p = write(OUT / "nodata" / "rgb_nodata_0.tif", rgb0, crs, tr, nodata=0, tiled=True, compress="deflate",
              photometric="RGB")
    note(sec, p, "RGB orthophoto with a black collar (corners cut), no data 0 on every band", "Collar transparent "
         "(it is black in viewers that ignore GDAL_NODATA); inside, real blacks do not occur (min 1)")
    p = write(OUT / "nodata" / "rgb_mask_internal.tif", rgb, crs, tr, mask=np.where(collar, 0, 255).astype(np.uint8),
              tiled=True, compress="deflate", photometric="RGB", env={"GDAL_TIFF_INTERNAL_MASK": True})
    note(sec, p, "RGB + internal 1-bit mask (a second IFD, NewSubfileType 4: GDAL's per-dataset mask)",
         "Collar transparent; one page, not two (the mask is not a page)")
    rgba = np.concatenate([rgb, np.where(collar, 0, 255)[None].astype(np.uint8)])
    p = write(OUT / "nodata" / "rgba_alpha.tif", rgba, crs, tr, tiled=True, compress="deflate", photometric="RGB",
              alpha="YES")
    note(sec, p, "RGBA, 4th band unassociated alpha (ExtraSamples 2)", "Collar transparent")
    ga = np.stack([np.round(255 * g).astype(np.uint8), np.where(sea, 0, 255).astype(np.uint8)])
    p = write(OUT / "nodata" / "gray_alpha.tif", ga, crs, tr, tiled=True, compress="deflate", alpha="YES")
    note(sec, p, "Grey + alpha (2 bands, ExtraSamples 2)", "Sea transparent")
    fi = np.where(sea, np.float32(np.inf), f)
    p = write(OUT / "nodata" / "f32_inf.tif", fi[None], crs, tr, tiled=True, compress="deflate")
    note(sec, p, "Float32 with +inf in the sea, no nodata tag", "The window from finite values (-50 .. 2950), "
         "+inf drawn as the brightest or undefined; no NaN/inf in the statistics")


def bands_set():
    sec = "Bands"
    h, w = 600, 800
    crs, tr = utm52(w, h, 0.6)
    rgb, nir = photo(h, w, 4)
    rgbn = np.concatenate([rgb, nir[None]])
    p = write(OUT / "bands" / "rgbn_u8.tif", rgbn, crs, tr, tiled=True, compress="deflate", photometric="RGB",
              descriptions=["red", "green", "blue", "nir"])
    note(sec, p, "4 bands R, G, B, NIR (PhotometricInterpretation RGB, ExtraSamples 0 = unspecified): as NAIP",
         "Opaque RGB photo. If the 4th band were taken for alpha the water (NIR 15) turns nearly transparent and "
         "the land half transparent")
    p = write(OUT / "bands" / "rgba_default_4band.tif", rgbn, crs, tr, tiled=True, compress="deflate")
    note(sec, p, "The same 4 bands written with GDAL's defaults: ExtraSamples 2 (alpha) on a band that is NIR",
         "As the file says: the NIR band as alpha, water nearly transparent (right for the file, wrong for the data)")
    ms = np.stack([np.round(nir.astype(np.float32) * (40 + 30 * i) * (0.4 + 0.15 * (i % 3))).astype(np.uint16)
                   if i >= 6 else np.round(rgb[[2, 2, 1, 1, 0, 0][i]].astype(np.float32) * (40 + 30 * i)).astype(np.uint16)
                   for i in range(8)])
    names = ["coastal", "blue", "green", "yellow", "red", "rededge", "nir1", "nir2"]
    p = write(OUT / "bands" / "ms8_u16.tif", ms, crs, tr, tiled=True, compress="deflate", predictor=2,
              descriptions=names, interleave="pixel")
    note(sec, p, "8 bands UInt16 (MinIsBlack, 7 extra samples): Maxar / WorldView multispectral, band names in "
                 "GDAL_METADATA", "Band 1 grey by default (or a natural composite 5,3,2); each band reachable; "
                                  "names shown")
    s2 = np.stack([np.round(1000 + 25 * (rgb[i % 3].astype(np.float32) if i < 7 else nir.astype(np.float32))
                            * (1 + 0.1 * i)).astype(np.uint16) for i in range(13)])
    names = ["B01", "B02", "B03", "B04", "B05", "B06", "B07", "B08", "B8A", "B09", "B10", "B11", "B12"]
    p = write(OUT / "bands" / "s2_13band_u16.tif", s2, crs, tr, tiled=True, compress="deflate", predictor=2,
              interleave="band", descriptions=names, scales=[0.0001] * 13, offsets=[-0.1] * 13)
    note(sec, p, "13 bands UInt16, band-interleaved (PlanarConfig 2), scale 0.0001 offset -0.1 (Sentinel-2 L2A "
                 "reflectance)", "Band 1 grey; pixel readout as reflectance (DN * 0.0001 - 0.1) as well as DN")
    p = write(OUT / "bands" / "three_band_minisblack.tif", rgb, crs, tr, tiled=True, compress="deflate",
              photometric="MINISBLACK")
    note(sec, p, "3 bands, PhotometricInterpretation MinIsBlack (not RGB: e.g. principal components)",
         "Band 1 grey (as GDAL / QGIS), not an RGB picture")
    p = write(OUT / "bands" / "rgb_band_interleaved.tif", rgb, crs, tr, tiled=True, compress="deflate",
              photometric="RGB", interleave="band")
    note(sec, p, "RGB, PlanarConfig 2 (separate planes), tiled", "Upright TOP, R G B patches in their colours")
    sar = np.stack([(0.02 + 0.3 * gray(h, w, 5)).astype(np.float32), (0.005 + 0.06 * gray(h, w, 6)).astype(np.float32)])
    p = write(OUT / "bands" / "sar_vv_vh_f32.tif", sar, crs, tr, tiled=True, compress="deflate",
              descriptions=["VV", "VH"])
    note(sec, p, "2 bands Float32 (SAR VV, VH backscatter), ExtraSamples 0", "VV in grey; the 2nd band is not alpha")


def compress_set():
    sec = "Compression and predictors"
    n = 2048
    crs, tr = utm52(n, n)
    dem = np.round(100 + 3500 * gray(n, n, 7)).astype(np.uint16)
    for name, opts, what in (
        ("u16_none", dict(), "none"),
        ("u16_packbits", dict(compress="packbits"), "PackBits"),
        ("u16_lzw", dict(compress="lzw"), "LZW"),
        ("u16_lzw_pred2", dict(compress="lzw", predictor=2), "LZW + horizontal predictor"),
        ("u16_deflate_pred2", dict(compress="deflate", predictor=2, zlevel=6), "Deflate + predictor 2"),
        ("u16_zstd_pred2", dict(compress="zstd", predictor=2), "ZSTD + predictor 2"),
        ("u16_lzma", dict(compress="lzma"), "LZMA"),
        ("u16_lerc", dict(compress="lerc", max_z_error=0), "LERC, lossless (MAX_Z_ERROR 0)"),
        ("u16_lerc_deflate", dict(compress="lerc_deflate", max_z_error=0), "LERC + Deflate"),
        ("u16_lerc_zstd", dict(compress="lerc_zstd", max_z_error=0), "LERC + ZSTD"),
    ):
        p = write(OUT / "compress" / f"{name}.tif", dem[None], crs, tr, tiled=True, blockxsize=512, blockysize=512,
                  **opts)
        note(sec, p, f"UInt16 DEM 2048 x 2048, tiled 512, {what}", "All u16_* files decode to the same pixels "
                                                                   "(100 .. 3600)")
    f = (100.5 + 3500 * gray(n, n, 7)).astype(np.float32)
    for name, opts, what, exp in (
        ("f32_deflate_pred3", dict(compress="deflate", predictor=3), "Deflate + floating-point predictor (3)", "same"),
        ("f32_lzw_pred3", dict(compress="lzw", predictor=3), "LZW + predictor 3", "same"),
        ("f32_zstd_pred3", dict(compress="zstd", predictor=3), "ZSTD + predictor 3", "same"),
        ("f32_lerc_0.05", dict(compress="lerc", max_z_error=0.05), "LERC lossy, MAX_Z_ERROR 0.05",
         "within 0.05 of f32_deflate_pred3"),
    ):
        p = write(OUT / "compress" / f"{name}.tif", f[None], crs, tr, tiled=True, blockxsize=512, blockysize=512,
                  **opts)
        note(sec, p, f"Float32 DEM 2048 x 2048, {what}", f"Pixels {exp} (100.5 .. 3600.5)")
    rgb, _ = photo(n, n, 8)
    for name, opts, what, exp in (
        ("rgb_deflate", dict(compress="deflate", photometric="RGB"), "Deflate", "reference pixels"),
        ("rgb_jpeg_ycbcr", dict(compress="jpeg", photometric="YCBCR", jpeg_quality=85),
         "JPEG, YCbCr 2x2 (GDAL's usual JPEG layout)", "close to rgb_deflate, colours right (not green/pink)"),
        ("rgb_jpeg_rgb", dict(compress="jpeg", photometric="RGB", jpeg_quality=85), "JPEG in RGB (no YCbCr)",
         "close to rgb_deflate"),
        ("rgb_webp_lossless", dict(compress="webp", webp_lossless=True, photometric="RGB"), "WebP lossless",
         "same as rgb_deflate"),
        ("rgb_webp_q80", dict(compress="webp", webp_level=80, photometric="RGB"), "WebP lossy 80",
         "close to rgb_deflate"),
    ):
        p = write(OUT / "compress" / f"{name}.tif", rgb, crs, tr, tiled=True, blockxsize=512, blockysize=512, **opts)
        note(sec, p, f"RGB 2048 x 2048, {what}", f"Upright TOP, R G B patches; {exp}")
    try:  # JPEG XL in TIFF (compression 50002, GDAL's): GDAL wheels lack it, tifffile + imagecodecs write it
        import tifffile  # noqa: PLC0415
        tags = geotags_of(OUT / "compress" / "rgb_deflate.tif")
        p = OUT / "compress" / "rgb_jxl_lossless.tif"
        tifffile.imwrite(p, rgb.transpose(1, 2, 0), photometric="rgb", tile=(512, 512), compression="jpegxl",
                         compressionargs={"lossless": True}, extratags=tags)
        note(sec, p, "RGB, JPEG XL lossless (compression 50002, tifffile)", "Same as rgb_deflate")
        p = OUT / "compress" / "u16_jxl_lossless.tif"
        tifffile.imwrite(p, dem, photometric="minisblack", tile=(512, 512), compression="jpegxl",
                         compressionargs={"lossless": True}, extratags=geotags_of(OUT / "compress" / "u16_none.tif"))
        note(sec, p, "UInt16 DEM, JPEG XL lossless (50002)", "Same as u16_none")
    except Exception as e:  # noqa: BLE001
        print(f"  (JPEG XL in TIFF skipped: {e})")


def layout_set():
    sec = "Strips, tiles, odd sizes"
    h, w = 1501, 1999
    crs, tr = utm52(w, h)
    rgb, _ = photo(h, w, 9)
    for name, opts, what in (
        ("strip_1row", dict(blockysize=1, compress="deflate"), "1501 strips of one row"),
        ("strip_single", dict(blockysize=h), "one strip of the whole picture, uncompressed"),
        ("tiled_16", dict(tiled=True, blockxsize=16, blockysize=16, compress="deflate"), "tiles of 16 x 16 "
                                                                                         "(11 750 tiles)"),
        ("tiled_256", dict(tiled=True, blockxsize=256, blockysize=256, compress="deflate"), "tiles of 256"),
        ("tiled_1024", dict(tiled=True, blockxsize=1024, blockysize=1024, compress="deflate"),
         "tiles of 1024, the last row and column mostly padding"),
        ("tiled_band_interleaved", dict(tiled=True, interleave="band", compress="deflate"), "tiles, separate planes"),
        ("strips_band_interleaved", dict(blockysize=16, interleave="band", compress="lzw"), "strips, separate planes"),
    ):
        p = write(OUT / "layout" / f"{name}.tif", rgb, crs, tr, photometric="RGB", **opts)
        note(sec, p, f"RGB 1999 x 1501 (odd), {what}", "Upright TOP, R G B patches; all layout/ files the same "
                                                       "pixels; no seam at tile edges")


def cog_set():
    sec = "Cloud Optimized GeoTIFF and overviews"
    import tifffile  # noqa: PLC0415
    n = 8192
    crs, tr = utm52(n, n, 0.5)
    rgb, _ = photo(n, n, 10)
    yy, xx = np.ogrid[0:n, 0:n]
    collar = ((xx + yy) < 900) | (((n - xx) + (n - yy)) < 900)
    p = cog(OUT / "cog" / "rgb_jpeg_cog.tif", rgb, crs, tr, mask=np.where(collar, 0, 255).astype(np.uint8),
            compress="JPEG", quality=85, blocksize=512)
    note(sec, p, "COG 8192 x 8192 RGB, JPEG YCbCr, 512 tiles, 4 overviews (4096 .. 512) and an internal mask "
                 "with its own overviews; ghost header", "One page (overviews and masks are not pages); top-left and"
                                                         " bottom-right corners transparent; zoomed out, the overviews"
                                                         " used (fast first picture)")
    dem = (50.25 + 2500 * gray(n // 2, n // 2, 11)).astype(np.float32)
    dem[: n // 16, :] = -9999
    crs2, tr2 = utm52(n // 2, n // 2, 10)
    p = cog(OUT / "cog" / "dem_f32_cog.tif", dem[None], crs2, tr2, nodata=-9999, compress="DEFLATE", predictor="YES",
            blocksize=512)
    note(sec, p, "COG 4096 x 4096 Float32 DEM, Deflate + predictor 3, nodata -9999 (a strip at the top), overviews",
         "One page; top strip undefined; heights 50.25 .. 2550.25")
    u16 = np.round(100 + 3000 * gray(n // 2, n // 2, 12)).astype(np.uint16)
    p = cog(OUT / "cog" / "u16_lerc_zstd_cog.tif", u16[None], crs2, tr2, compress="LERC_ZSTD", max_z_error=0,
            blocksize=256)
    note(sec, p, "COG UInt16, LERC + ZSTD, 256 tiles", "One page; 100 .. 3100")
    # A plain tiled GeoTIFF and an external overview file (name.tif.ovr: reduced levels, one IFD each).
    base = (np.round(255 * gray(4096, 4096, 13))).astype(np.uint8)
    crs3, tr3 = utm52(4096, 4096, 2)
    p = write(OUT / "cog" / "external_ovr.tif", base[None], crs3, tr3, tiled=True, compress="deflate")
    levels = [base[::2 ** k, ::2 ** k] for k in range(1, 5)]
    with tifffile.TiffWriter(OUT / "cog" / "external_ovr.tif.ovr") as tw:
        for lv in levels:
            tw.write(lv, photometric="minisblack", tile=(256, 256), compression="deflate", subfiletype=1)
    note(sec, p, "Plain tiled GeoTIFF + external_ovr.tif.ovr (4 levels, as gdaladdo -ro writes)",
         "One page; the .ovr levels used when zoomed out (if read); never shown as pages")
    # Pages that are pictures (a time series), not overviews.
    crs4, tr4 = utm52(800, 600)
    tags = geotags_of(OUT / "types" / "u8.tif") if (OUT / "types" / "u8.tif").exists() else []
    with tifffile.TiffWriter(OUT / "cog" / "timeseries_5pages.tif") as tw:
        for k in range(5):
            g = gray(600, 800, 20 + k)
            tw.write(np.round(255 * g).astype(np.uint8), photometric="minisblack", tile=(256, 256),
                     compression="deflate", extratags=tags if k == 0 else [])
    note(sec, OUT / "cog" / "timeseries_5pages.tif", "5 full-size pages (NewSubfileType 0): a time series, not "
                                                     "overviews", "5 pages, each with TOP and different hills")


def georef_set():
    sec = "Georeferencing (answers in georef.json)"
    rasterio = rio()
    from affine import Affine  # noqa: PLC0415
    from rasterio.control import GroundControlPoint  # noqa: PLC0415
    from rasterio.crs import CRS  # noqa: PLC0415
    from rasterio.rpc import RPC  # noqa: PLC0415
    h, w = 400, 600
    rgb, _ = photo(h, w, 30)
    g = np.round(255 * gray(h, w, 30)).astype(np.uint8)[None]
    common = dict(tiled=True, compress="deflate", photometric="RGB")

    def one(name, what, expect, crs, tr, bands=rgb, **kw):
        p = write(OUT / "georef" / f"{name}.tif", bands, crs, tr, **{**common, **kw})
        r = georef_of(p)
        ll = r.get("corners_lonlat", {}).get("centre_pixel")
        note(sec, p, what, expect + (f"; centre pixel ({w // 2}, {h // 2}) at lon {ll[0]:.6f}, lat {ll[1]:.6f}"
                                     if ll else ""))
        return p

    one("epsg4326", "Geographic WGS 84 (EPSG:4326): ModelTiepoint + ModelPixelScale, Seoul", "Degrees; north up",
        "EPSG:4326", Affine(0.0005, 0, 126.95, 0, -0.0005, 37.60))
    one("epsg3857", "Web Mercator (EPSG:3857)", "Metres (not true metres on the ground)", "EPSG:3857",
        Affine(10, 0, 14132000, 0, -10, 4520000))
    one("utm52n", "UTM zone 52N (EPSG:32652), 30 m", "Metres", "EPSG:32652", Affine(30, 0, 315000, 0, -30, 4165000))
    one("korea_5186", "Korea 2000 / Central Belt 2010 (EPSG:5186): Korean national TM", "Metres", "EPSG:5186",
        Affine(5, 0, 198000, 0, -5, 553000))
    one("korea_5179", "Korea 2000 / Unified CS (EPSG:5179, UTM-K)", "Metres", "EPSG:5179",
        Affine(5, 0, 953000, 0, -5, 1953000))
    one("rotated", "Rotated 30 degrees: ModelTransformationTag (no tiepoint / scale)", "The picture drawn as stored "
        "(rotation shown in the info panel); coordinates follow the rotation", "EPSG:32652",
        Affine.translation(315000, 4165000) * Affine.rotation(-30) * Affine.scale(30, -30))
    one("south_up", "South up: positive y pixel size (rows stored from the south)", "TOP is stored upside down: "
        "a raw viewer shows it upside down; flipped by the georeference it reads upright", "EPSG:32652",
        Affine(30, 0, 315000, 0, 30, 4153000), bands=rgb[:, ::-1, :].copy())
    p = one("pixel_is_point", "GTRasterTypeGeoKey = PixelIsPoint (AREA_OR_POINT=Point): tiepoint at a pixel's "
            "centre", "Corners half a pixel off those of utm52n's convention; GDAL's transform is the area one",
            "EPSG:32652", Affine(30, 0, 315000, 0, -30, 4165000), tags={"AREA_OR_POINT": "Point"})
    one("custom_lcc", "User-defined Lambert conformal conic (no EPSG code: ProjectedCSTypeGeoKey 32767 + "
        "parameters)", "Metres; the CRS named from its parameters", CRS.from_proj4(
            "+proj=lcc +lat_1=30 +lat_2=60 +lat_0=38 +lon_0=127 +x_0=0 +y_0=0 +datum=WGS84 +units=m +no_defs"),
        Affine(100, 0, -30000, 0, -100, 20000))
    one("feet_2227", "NAD83 / California zone 3 in US survey feet (EPSG:2227)", "Feet, not metres",
        "EPSG:2227", Affine(5, 0, 6000000, 0, -5, 2120000))
    one("compound_vertical", "Compound CRS UTM 52N + EGM96 height (EPSG:32652+5773): VerticalCSTypeGeoKey",
        "Heights in metres above the geoid", "EPSG:32652+5773", Affine(30, 0, 315000, 0, -30, 4165000),
        bands=np.round(gray(h, w, 31) * 1000).astype(np.int16)[None], photometric="MINISBLACK")
    one("antimeridian", "EPSG:4326 across 180 degrees (170 .. 190 east)", "Longitudes past 180 (or wrapped to "
        "-170)", "EPSG:4326", Affine(20 / w, 0, 170, 0, -10 / h, -10))
    one("scale_offset_kelvin", "UInt16 land surface temperature, scale 0.02 offset 0 (Kelvin), unit K "
        "(GDAL_METADATA)", "Readout DN and kelvin (DN * 0.02): 250 .. 330 K", "EPSG:4326",
        Affine(0.01, 0, 126, 0, -0.01, 38), bands=np.round((250 + 80 * gray(h, w, 32)) / 0.02).astype(np.uint16)[None],
        photometric="MINISBLACK", scales=[0.02], offsets=[0.0], units=["K"])
    # GCPs only (no transform): a scanned map.
    p = OUT / "georef" / "gcps_only.tif"
    gcps = [GroundControlPoint(0, 0, 126.9, 37.6), GroundControlPoint(0, w, 127.1, 37.62),
            GroundControlPoint(h, 0, 126.88, 37.45), GroundControlPoint(h, w, 127.08, 37.47)]
    write(p, rgb, None, None, **common)
    with rasterio.open(p, "r+") as ds:
        ds.gcps = (gcps, CRS.from_epsg(4326))
    georef_of(p)
    note(sec, p, "Four ground control points (four ModelTiepoints), no pixel scale: a scanned map",
         "No affine transform: coordinates only from the GCPs (or none); the GCPs in the info panel")
    # RPCs: a satellite image's rational polynomial camera model (tag 50844).
    p = OUT / "georef" / "rpc.tif"
    rpc = RPC(height_off=50, height_scale=500, lat_off=37.55, lat_scale=0.05, line_den_coeff=[1] + [0] * 19,
              line_num_coeff=[0, 0, -1] + [0] * 17, line_off=h / 2, line_scale=h / 2, long_off=127.0,
              long_scale=0.07, samp_den_coeff=[1] + [0] * 19, samp_num_coeff=[0, 1] + [0] * 18, samp_off=w / 2,
              samp_scale=w / 2)
    write(p, rgb, None, None, **common)
    with rasterio.open(p, "r+") as ds:
        ds.rpcs = rpc
    georef_of(p)
    note(sec, p, "RPC coefficients (RPCCoefficientTag 50844), no transform", "No affine transform; RPC noted in the"
                                                                             " info panel")
    # Georeferencing outside the TIFF: a baseline TIFF + world file + .prj; and a GDAL .aux.xml.
    p = write(OUT / "georef" / "worldfile.tif", rgb, "EPSG:32652", Affine(30, 0, 315000, 0, -30, 4165000),
              profile="BASELINE", tfw="YES", photometric="RGB", compress="deflate")
    for side in p.parent.glob(p.name + ".aux.xml"):
        side.unlink()
    p.with_suffix(".prj").write_text(rasterio.crs.CRS.from_epsg(32652).to_wkt(version="WKT1_ESRI"))
    georef_of(p)
    note(sec, p, "Baseline TIFF (no GeoTIFF tags) + worldfile.tfw + worldfile.prj", "Coordinates from the world file"
                                                                                  " (pixel centre convention) and "
                                                                                  "the .prj")
    p = write(OUT / "georef" / "aux_xml.tif", g, "EPSG:32652", Affine(30, 0, 315000, 0, -30, 4165000),
              profile="BASELINE", nodata=0, compress="deflate")
    georef_of(p)
    note(sec, p, "Baseline TIFF + aux_xml.tif.aux.xml (GDAL PAM: CRS, geotransform, nodata 0)", "Coordinates and "
                                                                                             "nodata from the .aux.xml")
    p = write(OUT / "georef" / "no_georef.tif", rgb, None, None, **common)
    note(sec, p, "A GeoTIFF writer's file with no georeferencing", "An ordinary picture: no coordinates, no errors")


def palette_set():
    sec = "Palettes and bit depths"
    h, w = 600, 800
    crs, tr = utm52(w, h, 10)
    g = gray(h, w, 40)
    classes = np.digitize(g, [0.15, 0.3, 0.45, 0.6, 0.75, 0.9]).astype(np.uint8) * 10 + 10  # 10, 20 .. 70
    classes[g > 0.999] = 100  # TOP
    cmap = {10: (0, 100, 200, 255), 20: (250, 230, 160, 255), 30: (0, 160, 0, 255), 40: (240, 150, 255, 255),
            50: (250, 0, 0, 255), 60: (180, 180, 180, 255), 70: (240, 240, 240, 255), 100: (255, 255, 0, 255)}
    p = write(OUT / "palette" / "u8_landcover.tif", classes[None], crs, tr, colormap=cmap, nodata=0, tiled=True,
              compress="deflate", photometric="PALETTE")
    note(sec, p, "UInt8 classes with a colour map (WorldCover-like), nodata 0", "Water blue, crops pale, forest "
         "green ... TOP yellow; readout shows the class value (10 .. 70, 100), not a colour")
    p = write(OUT / "palette" / "u16_palette.tif", (classes.astype(np.uint16) * 300)[None], crs, tr,
              colormap={k * 300: v for k, v in cmap.items()}, tiled=True, compress="deflate", photometric="PALETTE")
    note(sec, p, "UInt16 with a 65536-entry colour map", "As u8_landcover.tif")
    for bits in (1, 2, 4):
        a = np.minimum((g * (1 << bits)).astype(np.uint8), (1 << bits) - 1)
        p = write(OUT / "palette" / f"nbits{bits}.tif", a[None], crs, tr, nbits=bits, compress="deflate")
        note(sec, p, f"{bits}-bit grey (NBITS={bits}, BitsPerSample {bits})", f"{1 << bits} grey levels, "
                                                                               "TOP white, 0 black (MinIsBlack)")
    a = np.round(4095 * g).astype(np.uint16)
    p = write(OUT / "palette" / "u16_nbits12.tif", a[None], crs, tr, nbits=12, compress="deflate")
    note(sec, p, "12-bit samples packed (BitsPerSample 12)", "0 .. 4095: TOP white, the window to 4095")
    a = np.round(16777215 * g).astype(np.uint32)
    p = write(OUT / "palette" / "u32_nbits24.tif", a[None], crs, tr, nbits=24, compress="deflate")
    note(sec, p, "24-bit samples packed (BitsPerSample 24)", "0 .. 16777215")


def bigtiff_set(big):
    sec = "BigTIFF"
    import tifffile  # noqa: PLC0415
    h, w = 600, 800
    crs, tr = utm52(w, h)
    rgb, _ = photo(h, w, 50)
    p = write(OUT / "bigtiff" / "bigtiff_le.tif", rgb, crs, tr, BIGTIFF="YES", tiled=True, compress="deflate",
              photometric="RGB")
    note(sec, p, "A small BigTIFF (II, version 43, 8-byte offsets), little-endian", "Upright TOP, R G B patches")
    p = OUT / "bigtiff" / "bigtiff_be.tif"
    tifffile.imwrite(p, rgb.transpose(1, 2, 0), bigtiff=True, byteorder=">", photometric="rgb", tile=(256, 256),
                     compression="deflate", extratags=geotags_of(OUT / "bigtiff" / "bigtiff_le.tif"))
    note(sec, p, "BigTIFF big-endian (MM, version 43), tifffile", "As bigtiff_le.tif")
    p = OUT / "bigtiff" / "bigtiff_u16_be_strips.tif"
    a = np.round(65535 * gray(h, w, 51)).astype(np.uint16)
    tifffile.imwrite(p, a, bigtiff=True, byteorder=">", photometric="minisblack", rowsperstrip=7)
    note(sec, p, "BigTIFF big-endian UInt16, uncompressed strips of 7 rows (bytes swapped by the reader)",
         "Upright TOP, smooth hills (no speckle: byte order right)")
    # 100 000 x 100 000 (10 GP) mostly empty: SPARSE_OK, a few tiles painted, overviews down to 390 px.
    rasterio = rio()
    from rasterio.enums import Resampling  # noqa: PLC0415
    from rasterio.windows import Window  # noqa: PLC0415
    n = 100000
    p = OUT / "bigtiff" / "huge_sparse_10gp.tif"
    for old in p.parent.glob(p.name + "*"):
        old.unlink()
    crs5, tr5 = utm52(n, n, 1)
    with rasterio.Env(GDAL_CACHEMAX=512):
        with rasterio.open(p, "w", driver="GTiff", width=n, height=n, count=1, dtype="uint8", crs=crs5, transform=tr5,
                           tiled=True, blockxsize=512, blockysize=512, compress="deflate", sparse_ok=True,
                           BIGTIFF="YES", nodata=0) as dst:
            k = 4096
            for (x, y, seed) in ((0, 0, 60), (n - k, 0, 61), (0, n - k, 62), (n - k, n - k, 63),
                                 (n // 2 - k // 2, n // 2 - k // 2, 64)):
                tile = np.maximum(1, np.round(255 * gray(k, k, seed))).astype(np.uint8)
                dst.write(tile[None], window=Window(x, y, k, k))
            dst.build_overviews([2, 4, 8, 16, 32, 64, 128, 256], Resampling.nearest)
    note(sec, p, "100 000 x 100 000 (10 GP) BigTIFF, sparse (most tiles absent: offset 0), five 4096 px pictures "
                 "(the corners and the centre), 8 overview levels", "Opens from an overview, never by allocating 10 GB "
                                                                    "(or says it is too large); absent tiles = nodata")
    if not big:
        return
    # Near and past 4 GB: offsets beyond 2^31 / 2^32.
    for name, n, bt, what in (("classic_3.9gb.tif", 44000, "NO", "Classic TIFF of 3.9 GB (offsets past 2^31: "
                                                                 "a reader with signed 32-bit offsets fails)"),
                              ("bigtiff_4.6gb.tif", 48000, "YES", "BigTIFF of 4.6 GB, uncompressed tiles (offsets "
                                                                  "past 2^32)")):
        p = OUT / "bigtiff" / name
        for old in p.parent.glob(p.name + "*"):
            old.unlink()
        crs6, tr6 = utm52(n, n, 1)
        with rasterio.open(p, "w", driver="GTiff", width=n, height=n, count=1, dtype="uint16", crs=crs6,
                           transform=tr6, tiled=True, blockxsize=1024, blockysize=1024, BIGTIFF=bt) as dst:
            band = 4000
            for y0 in range(0, n, band):
                hh = min(band, n - y0)
                yy = np.arange(y0, y0 + hh, dtype=np.float32)[:, None] / n
                xx = np.arange(n, dtype=np.float32)[None, :] / n
                a = (60000 * (0.5 * xx + 0.5 * yy)).astype(np.uint16)  # 0 at the top-left .. 60000 bottom-right
                if y0 == 0:
                    lab, cov = label(2000, 6000, False)
                    a[:2000, :6000] = np.where(cov > 0, lab[..., 0].astype(np.uint16) * 257, a[:2000, :6000])
                dst.write(a[None], window=Window(0, y0, n, hh))
        note(sec, p, what, f"{n} x {n} UInt16: a diagonal ramp, 0 at the top-left to 60000 at the bottom-right, "
                           "TOP in the corner; the bottom-right pixel 59998 .. 60000")


def broken_set():
    sec = "Damaged files (must fail cleanly or show what is there)"
    src = OUT / "cog" / "rgb_jpeg_cog.tif"
    if src.exists():
        data = src.read_bytes()
        p = OUT / "broken" / "cog_truncated_60pct.tif"
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data[: int(len(data) * 0.6)])
        note(sec, p, "rgb_jpeg_cog.tif cut at 60 % (an interrupted download)", "An error or the part that is there "
                                                                              "(overviews come first in a COG); no "
                                                                              "crash, no hang")
    src = OUT / "layout" / "strip_single.tif"
    if src.exists():
        data = src.read_bytes()
        p = OUT / "broken" / "strip_truncated.tif"
        p.write_bytes(data[: len(data) // 2])
        note(sec, p, "One uncompressed strip, file cut in half", "An error or the top half; no crash")
    src = OUT / "georef" / "utm52n.tif"
    if src.exists():
        import tifffile  # noqa: PLC0415
        data = bytearray(src.read_bytes())
        with tifffile.TiffFile(src) as t:
            tag = t.pages[0].tags[34735]
            off = tag.valueoffset
        # GeoKeyDirectory header: version, revision, minor, key count: claim 200 keys
        data[off + 6: off + 8] = (200).to_bytes(2, "little")
        p = OUT / "broken" / "geokeys_overcount.tif"
        p.write_bytes(bytes(data))
        note(sec, p, "GeoKeyDirectory says 200 keys, holds far fewer", "The picture shown; georeferencing ignored (or the "
                                                               "keys that are there); no crash")


SECTIONS = {
    "types": types_set, "nodata": nodata_set, "bands": bands_set, "compress": compress_set, "layout": layout_set,
    "cog": cog_set, "georef": georef_set, "palette": palette_set, "bigtiff": None, "broken": broken_set,
}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--big", action="store_true", help="add the 3.9 GB classic TIFF and the 4.6 GB BigTIFF")
    ap.add_argument("--only", help="comma-separated sections: " + ", ".join(SECTIONS))
    args = ap.parse_args()
    only = args.only.split(",") if args.only else list(SECTIONS)
    OUT.mkdir(parents=True, exist_ok=True)
    for name in SECTIONS:
        if name not in only:
            continue
        print(name)
        if name == "bigtiff":
            bigtiff_set(args.big)
        else:
            SECTIONS[name]()
    if args.only:  # a partial run keeps the other sections' entries
        old = OUT / "georef.json"
        if old.exists():
            GEOREF.update({k: v for k, v in json.loads(old.read_text(encoding="utf-8")).items() if k not in GEOREF})
    (OUT / "georef.json").write_text(json.dumps(GEOREF, indent=1, default=str), encoding="utf-8")
    lines = ["# Synthetic GeoTIFF / BigTIFF test files", "",
             "Made by `tools/make_geoset.py` (GDAL through rasterio; tifffile where GDAL cannot). Each picture is "
             "drawn north up with TOP in its top-left corner, and R, G, B patches under it in colour pictures. "
             "*Expected* is what a correct reader shows. georef.json has GDAL's and PROJ's answers for the "
             "coordinates.", ""]
    section = None
    for sec, f, tests, expect in INDEX:
        if sec != section:
            lines += ["", f"## {sec}", "", "| File | Tests | Expected |", "|---|---|---|"]
            section = sec
        lines.append(f"| `{f}` | {tests} | {expect} |")
    if args.only and (OUT / "INDEX.md").exists():
        print("(partial run: INDEX.md written for these sections only; run without --only for the whole index)")
        idx = OUT / "INDEX.partial.md"
    else:
        idx = OUT / "INDEX.md"
    idx.write_text("\n".join(lines) + "\n", encoding="utf-8")
    total = sum(p.stat().st_size for p in OUT.rglob("*") if p.is_file())
    print(f"{len(INDEX)} files, {total / 1e6:.0f} MB; see {idx}")


if __name__ == "__main__":
    main()
