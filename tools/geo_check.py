"""Opens every TIFF of samples/geo with deneb-cli and checks the pixels against GDAL (rasterio): where Deneb stands.

    python tools/geo_check.py                       synth and real, writes samples/geo/CHECK.md
    python tools/geo_check.py samples/geo/synth/nodata --out -    one folder, the table to stdout
    python tools/geo_check.py --cli build/release/deneb-cli.exe --timeout 300

For each file: deneb-cli dump (decode, write the packed pixels) or, past --max-mp megapixels, deneb-cli info (decode
only). The status is OK, FAIL (Deneb's error), CRASH (the process died), or TIMEOUT. Then, if the picture is small
enough, its pixels are compared with what GDAL reads of the same file:

  same       every sample equal (NaN where GDAL has NaN)
  ~N         largest difference N (lossy files: JPEG, WebP, LERC with an error bound)
  DIFF N     a larger difference than a lossy codec explains (N: share of samples off)
  SHAPE      another size or channel count than GDAL's (e.g. an overview opened, a band taken for alpha)
  -          not compared (no GDAL reading, too large, complex samples)

GDAL's reading is the reference for the stored values, not for how a viewer should draw them: Deneb turns signed and
32/64-bit integers into float, a palette into RGBA, MinIsWhite into MinIsBlack; the comparison follows those rules.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import time
import warnings
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
GEO = ROOT / "samples" / "geo"
warnings.filterwarnings("ignore")


def parse_info(line):
    f = line.rstrip("\n").split("\t")
    if len(f) < 9:
        return None
    w, h = (int(v) for v in f[1].split("x"))
    info = {"w": w, "h": h, "ch": int(f[2].split("=")[1]), "type": f[3], "bits": f[4].split("=")[1],
            "format": f[5], "decoder": f[6], "details": f[7].strip("[]")}
    m = re.search(r"decode=([\d.]+)", line)
    info["ms"] = float(m.group(1)) if m else 0.0
    m = re.search(r"page (\d+) of (\d+)", line)
    info["pages"] = int(m.group(2)) if m else 1
    m = re.search(r"range=(\S+?)\.\.(\S+)", line)
    info["range"] = (m.group(1), m.group(2)) if m else ("", "")
    return info


def reference(path):
    """GDAL's pixels as Deneb would hold them: (h, w, c) array, or None; a note; and what marks undefined pixels
    ({"nodata": value or None, "mask": GDAL's dataset mask (0 / 255) when it has one other than an alpha band})."""
    import rasterio  # noqa: PLC0415
    from rasterio.enums import MaskFlags  # noqa: PLC0415
    with rasterio.Env(GDAL_DISABLE_READDIR_ON_OPEN="EMPTY_DIR" if path.suffix.lower() == ".ovr" else "FALSE"):
        with rasterio.open(path) as ds:
            undefined = {"nodata": ds.nodata, "mask": None}
            flags = ds.mask_flag_enums[0] if ds.count else []
            if MaskFlags.all_valid not in flags and MaskFlags.alpha not in flags:
                undefined["mask"] = ds.dataset_mask()
            if ds.dtypes[0].startswith("complex"):  # its amplitude, as Deneb shows it
                return np.moveaxis(np.abs(ds.read()), 0, -1).astype(np.float32), "complex", undefined
            ci = [c.name for c in ds.colorinterp]
            if ds.count == 1 and ci[0] == "palette":
                cmap = ds.colormap(1)
                a = ds.read(1)
                lut = np.zeros((max(cmap) + 1 if cmap else 256, 4), np.uint8)
                for k, v in cmap.items():
                    lut[k] = v
                rgba = lut[np.clip(a, 0, len(lut) - 1)]
                return rgba, "palette", undefined
            bands = ds.read()
            return np.moveaxis(bands, 0, -1), ",".join(ci), undefined


def reference_tifffile(path, gdal_error):
    """tifffile's pixels of the first page, (h, w, c), for a file GDAL could not read; else GDAL's error again."""
    import tifffile  # noqa: PLC0415
    try:
        with tifffile.TiffFile(path) as t:
            pg = t.pages[0]
            if pg.compression not in (34712, 50002, 52546):
                raise gdal_error
            a = pg.asarray()
            axes = pg.axes
    except tifffile.TiffFileError:
        raise gdal_error from None
    a = a.reshape(a.shape[-3:] if a.ndim > 3 else a.shape)
    if a.ndim == 2:
        a = a[..., None]
    elif axes.endswith("YX") and len(axes) >= 3:  # planar: S Y X
        a = np.moveaxis(a, 0, -1)
    return a, "tifffile", {"nodata": None, "mask": None}


def bits_of(path):
    try:
        import tifffile  # noqa: PLC0415
        with tifffile.TiffFile(path) as t:
            return int(t.pages[0].bitspersample)
    except Exception:  # noqa: BLE001
        return None


def compare(ref, got, lossy, kind="", bits=None, undefined=None):
    """kind: GDAL's colour interpretation of the bands ("gray,undefined,..."), bits: the file's BitsPerSample,
    undefined: reference()'s nodata and mask. Deneb draws undefined samples as NaN (a float picture) and undefined
    pixels of an RGB picture, or masked ones, as transparent: an alpha channel GDAL reads as the dataset mask."""
    note = ""
    undefined = undefined or {}
    nd, mask = undefined.get("nodata"), undefined.get("mask")
    interp = kind.split(",")
    shown = min(got.shape[2], ref.shape[2])
    if np.issubdtype(got.dtype, np.floating) and nd is not None and not np.isnan(nd) and kind != "palette":
        ref = ref.astype(np.float64)
        colour = ref[..., : min(shown, 3)]
        colour[colour == nd] = np.nan
    if mask is not None and ref.shape[:2] == got.shape[:2] and got.shape[2] in (2, 4) \
            and ref.shape[2] >= got.shape[2] - 1 and mask.shape == ref.shape[:2]:
        # Deneb's alpha is the mask: after the colour bands it shows (gray: the first; RGB: three)
        full = 255 if got.dtype == np.uint8 else 65535 if got.dtype == np.uint16 else 1.0
        if ref.shape[2] > got.shape[2] - 1 and kind != "palette":
            note += f"; {ref.shape[2] - got.shape[2] + 1} of {ref.shape[2]} bands not read"
        ref = np.concatenate([ref[..., : got.shape[2] - 1].astype(np.float64),
                              (mask.astype(np.float64) / 255 * full)[..., None]], axis=2)
        kind = ",".join(interp[: got.shape[2] - 1] + ["alpha"])
        interp = kind.split(",")
    if ref.shape[:2] == got.shape[:2] and got.shape[2] in (2, 4) and len(interp) >= got.shape[2] \
            and interp[got.shape[2] - 1] not in ("alpha", "palette"):
        note = f"; band {got.shape[2]} ({interp[got.shape[2] - 1]}) taken as alpha"
    if ref.shape != got.shape:
        # Deneb keeps RGB + alpha; a palette is RGB(A); a grey picture with GDAL's palette expanded is 4 channels
        if ref.shape[:2] == got.shape[:2] and ref.shape[2] == 4 and got.shape[2] == 3:
            ref = ref[..., :3]
        elif ref.shape[:2] == got.shape[:2] and got.shape[2] < ref.shape[2]:
            if kind != "palette":  # (a grey palette Deneb keeps as grey)
                note += f"; {ref.shape[2] - got.shape[2]} of {ref.shape[2]} bands not read"
            ref = ref[..., : got.shape[2]]
        else:
            return f"SHAPE {got.shape[1]}x{got.shape[0]}x{got.shape[2]} vs GDAL {ref.shape[1]}x{ref.shape[0]}x{ref.shape[2]}"
    if kind == "palette" and got.dtype == np.uint16:  # a 16-bit colour map, which GDAL gives as 8 bits (/ 257)
        got = got // 257
        note += "; 16-bit colour map"
    r = ref.astype(np.float64)
    g = got.astype(np.float64)
    nan = np.isnan(r)
    if (np.isnan(g) != nan).any():
        return "DIFF (NaN where GDAL has none, or the reverse)" + note
    d = np.abs(np.where(nan | (r == g), 0, r - g))
    if not d.size or d.max() == 0:
        return "same" + note
    if bits and bits < 8 or bits in (12,):  # samples of fewer bits shown on the full 8 / 16-bit scale
        full = 255 if got.dtype == np.uint8 else 65535
        k = full / ((1 << bits) - 1)
        if np.abs(np.where(nan, 0, r * k - g)).max() <= k / 2 + 0.5:
            return f"same, scaled {bits} -> {8 if full == 255 else 16} bits" + note
        if bits == 12 and np.abs(np.where(nan, 0, r * 16 - g)).max() <= 16:
            return "same, shifted 12 -> 16 bits" + note
    scale = max(1.0, float(np.nanmax(np.abs(r))) if r.size else 1.0)
    rel = d.max() / scale
    if d.max() <= 0.5 and np.issubdtype(got.dtype, np.floating) and not np.issubdtype(ref.dtype, np.floating):
        return "same" + note  # integers held as float32 (rounding of values past 2^24)
    if rel < 2e-7:
        return "same" + note
    off = float((d > 0).mean())
    if lossy and (d.max() <= 16 or rel < 0.02):
        return f"~{d.max():g}" + note
    if np.issubdtype(ref.dtype, np.integer) and ref.dtype.itemsize >= 4 and rel < 1e-6:
        return f"~{d.max():g} (float32 precision)" + note
    return f"DIFF max {d.max():g}, {off * 100:.1f}% off" + note


def dtype_of(t):
    return {"U8": np.uint8, "U16": np.uint16, "F32": np.float32}.get(t.upper())


def run_one(cli, path, timeout, max_mp, tmp):
    import rasterio  # noqa: PLC0415
    mp = None
    try:
        with rasterio.open(path) as ds:
            mp = ds.width * ds.height / 1e6
    except Exception:  # noqa: BLE001
        try:
            import tifffile  # noqa: PLC0415
            with tifffile.TiffFile(path) as t:
                mp = t.pages[0].imagewidth * t.pages[0].imagelength / 1e6
        except Exception:  # noqa: BLE001
            pass
    dump = mp is not None and mp <= max_mp
    raw = Path(tmp) / "out.raw"
    if raw.exists():
        raw.unlink()
    cmd = [str(cli), "dump", str(path), str(raw)] if dump else [str(cli), "info", str(path)]
    t0 = time.perf_counter()
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, encoding="utf-8", errors="replace")
    except subprocess.TimeoutExpired:
        return {"status": "TIMEOUT", "wall": timeout}
    wall = time.perf_counter() - t0
    out = (p.stdout or "").strip().splitlines()
    if p.returncode not in (0, 1) or (not out and p.returncode != 0):
        return {"status": "CRASH", "wall": wall, "err": f"exit 0x{p.returncode & 0xFFFFFFFF:08X}"}
    line = out[-1] if out else ""
    if line.startswith("FAIL"):
        return {"status": "FAIL", "wall": wall, "err": line.split("\t")[-1].replace("FAIL ", "")}
    info = parse_info(line)
    if not info:
        return {"status": "FAIL", "wall": wall, "err": line[:120]}
    r = {"status": "OK", "wall": wall, **info, "check": "-"}
    if dump and raw.exists():
        try:
            try:
                ref, kind, undefined = reference(path)
            except Exception as e:  # noqa: BLE001
                # GDAL's wheel has no JPEG XL or JPEG 2000 in TIFF: tifffile's reading (imagecodecs) instead
                ref, kind, undefined = reference_tifffile(path, e)
            if ref is not None:
                dt = dtype_of(info["type"])
                got = np.fromfile(raw, dtype=dt).reshape(info["h"], info["w"], -1)
                lossy = bool(re.search(r"jpeg|webp|lerc|ojpeg", info["details"] + str(path.name), re.I))
                # bands Deneb picked (a natural colour picture from the band names, "bands 5, 3, 2 of 8 as RGB"):
                # compared with those of GDAL's
                picked = re.search(r"bands (\d+), (\d+), (\d+) of \d+ as RGB", info["details"])
                if picked and ref.ndim == 3:
                    idx = [int(b) - 1 for b in picked.groups()]
                    ref = ref[..., idx]
                    kind = ",".join(kind.split(",")[i] if i < len(kind.split(",")) else "undefined" for i in idx)
                # a map stored south up (or east left) is shown north up (decision 6): GDAL's rows turned the same way
                turned = re.search(r"flipped north up|mirrored east right|turned north up", info["details"])
                if turned and ref.ndim == 3:
                    if turned.group(0) != "mirrored east right":
                        ref = ref[::-1]
                        if undefined and undefined.get("mask") is not None:
                            undefined["mask"] = undefined["mask"][::-1]
                    if turned.group(0) != "flipped north up":
                        ref = ref[:, ::-1]
                        if undefined and undefined.get("mask") is not None:
                            undefined["mask"] = undefined["mask"][:, ::-1]
                r["check"] = compare(ref, got, lossy, kind, bits_of(path), undefined)
                if turned:
                    r["check"] += f"; {turned.group(0)}"
                if picked:
                    r["check"] += f"; bands {', '.join(picked.groups())}"
            else:
                r["check"] = f"- ({kind})"
        except Exception as e:  # noqa: BLE001
            r["check"] = f"- (GDAL: {str(e)[:60]})"
    return r


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("paths", nargs="*", help="files or folders (default: samples/geo/synth and samples/geo/real)")
    ap.add_argument("--cli", default=str(ROOT / "build" / "release" / "deneb-cli.exe"))
    ap.add_argument("--timeout", type=float, default=180)
    ap.add_argument("--max-mp", type=float, default=150, help="compare pixels up to this many megapixels")
    ap.add_argument("--out", default=str(GEO / "CHECK.md"), help="the table (markdown); - for stdout")
    args = ap.parse_args()
    roots = [Path(p) for p in args.paths] or [GEO / "synth", GEO / "real"]
    files = []
    for r in roots:
        if r.is_file():
            files.append(r)
        else:
            files += sorted(p for p in r.rglob("*") if p.is_file() and re.search(r"\.tiff?$", p.name, re.I))
    rows, counts = [], {}
    with tempfile.TemporaryDirectory() as tmp:
        for i, f in enumerate(files, 1):
            r = run_one(args.cli, f, args.timeout, args.max_mp, tmp)
            counts[r["status"]] = counts.get(r["status"], 0) + 1
            rel = f.relative_to(GEO).as_posix() if f.is_relative_to(GEO) else str(f)
            if r["status"] == "OK":
                what = f"{r['w']}x{r['h']} ch{r['ch']} {r['type']}" + (f" p{r['pages']}" if r["pages"] > 1 else "")
                row = (rel, "OK", what, r["decoder"], r["details"], f"{r['ms']:.0f}", r["check"])
            else:
                row = (rel, r["status"], "", "", r.get("err", ""), f"{r['wall'] * 1000:.0f}", "")
            rows.append(row)
            print(f"[{i}/{len(files)}] " + " | ".join(row), flush=True)
    head = ["File", "Status", "Deneb's picture", "Decoder", "Details / error", "ms", "vs GDAL"]
    md = [f"# deneb-cli on samples/geo ({time.strftime('%Y-%m-%d %H:%M')})", "",
          f"`{args.cli}`, {len(files)} files: " + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())), "",
          "| " + " | ".join(head) + " |", "|" + "---|" * len(head)]
    md += ["| " + " | ".join(c.replace("|", "/") for c in row) + " |" for row in rows]
    if args.out == "-":
        print("\n".join(md))
    else:
        Path(args.out).write_text("\n".join(md) + "\n", encoding="utf-8")
        print(f"{len(files)} files: {counts}; table in {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
