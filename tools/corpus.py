"""Builds a test corpus in samples/ and verifies Deneb's decoders against reference decoders / sources.

    python tools/corpus.py [--real path/to/frame.bmp.gz] [--skip-build]

For every file: Deneb decodes it (deneb-cli dump -> packed native pixels) and the result is compared with
the lossless source (JPH/JXL/JLS/PNG/TIFF/...) or with Pillow/OpenCV for lossy formats (small tolerance).
"""
import argparse
import gzip
import os
import shutil
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image

os.environ.setdefault("OPENCV_IO_ENABLE_OPENEXR", "1")
import cv2  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
BIN = ROOT / "build" / "release"
CLI = BIN / "deneb-cli.exe"
MKJPH = BIN / "deneb-mkjph.exe"
OUT = ROOT / "samples"
rng = np.random.default_rng(1234)


def run(*args):
    r = subprocess.run([str(a) for a in args], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"{args}: {r.stdout}{r.stderr}")
    return r.stdout


# ------------------------------------------------------------------ sources
def make_sources(real_path):
    src = {}
    if real_path and Path(real_path).exists():
        data = gzip.decompress(Path(real_path).read_bytes())
        import io
        real = np.asarray(Image.open(io.BytesIO(data)).convert("L"))
        shutil.copy(real_path, OUT / "luciora_real.bmp.gz")
        src["real"] = real
        tile = real[:4096, :]
        frame = np.tile(tile, (1, 16384 // tile.shape[1] + 1))[:, :16384]
    else:
        frame = (rng.integers(0, 64, (4096, 16384)) + np.linspace(0, 160, 16384)[None, :]).astype(np.uint8)
    src["frame"] = np.ascontiguousarray(frame)
    y, x = np.mgrid[0:3000, 0:4096]
    g12 = (2048 + 1500 * np.sin(x / 300.0) * np.cos(y / 220.0) + rng.normal(0, 40, (3000, 4096))).clip(0, 4095)
    src["gray12"] = g12.astype(np.uint16)
    y, x = np.mgrid[0:1080, 0:1920]
    rgb = np.stack([(x * 255 / 1919), (y * 255 / 1079), ((x + y) % 256)], -1)
    rgb[200:500, 300:900] = [230, 40, 60]
    rgb += rng.normal(0, 6, rgb.shape)
    src["rgb"] = rgb.clip(0, 255).astype(np.uint8)
    rgba = np.concatenate([src["rgb"][:480, :640], (np.mgrid[0:480, 0:640][1] * 255 / 639).astype(np.uint8)[..., None]], -1)
    src["rgba"] = np.ascontiguousarray(rgba)
    y, x = np.mgrid[0:700, 0:1000]
    rgb16 = np.stack([x * 65535 / 999, y * 65535 / 699, (x * y) % 65536], -1) + rng.normal(0, 300, (700, 1000, 3))
    src["rgb16"] = rgb16.clip(0, 65535).astype(np.uint16)
    src["gray_odd"] = (rng.integers(0, 256, (777, 1001))).astype(np.uint8)
    y, x = np.mgrid[0:600, 0:20000]
    src["wide"] = ((x // 37 + y // 23) % 2 * 120 + (x % 256) // 2).astype(np.uint8)
    y, x = np.mgrid[0:512, 0:512]
    src["float"] = np.stack([x / 511.0 * 4.0, y / 511.0, np.full_like(x, 0.25, dtype=float)], -1).astype(np.float32)
    return src


def write_pgm(path, a, maxval):
    with open(path, "wb") as f:
        f.write(f"P5\n{a.shape[1]} {a.shape[0]}\n{maxval}\n".encode())
        f.write(a.astype(">u2" if maxval > 255 else np.uint8).tobytes())


def write_qoi(path, a):
    """Reference QOI encoder (all ops)."""
    h, w, ch = a.shape
    px = a.reshape(-1, ch)
    if ch == 3:
        px = np.concatenate([px, np.full((len(px), 1), 255, np.uint8)], 1)
    out = bytearray(b"qoif" + w.to_bytes(4, "big") + h.to_bytes(4, "big") + bytes([ch, 0]))
    index = [(0, 0, 0, 0)] * 64
    prev = (0, 0, 0, 255)
    run_ = 0
    for i in range(len(px)):
        p = tuple(int(v) for v in px[i])
        if p == prev:
            run_ += 1
            if run_ == 62 or i == len(px) - 1:
                out.append(0xC0 | (run_ - 1)); run_ = 0
            continue
        if run_:
            out.append(0xC0 | (run_ - 1)); run_ = 0
        h_ = (p[0] * 3 + p[1] * 5 + p[2] * 7 + p[3] * 11) % 64
        if index[h_] == p:
            out.append(h_)
        else:
            index[h_] = p
            if p[3] == prev[3]:
                dr, dg, db = ((p[0] - prev[0] + 128) % 256) - 128, ((p[1] - prev[1] + 128) % 256) - 128, ((p[2] - prev[2] + 128) % 256) - 128
                if -2 <= dr <= 1 and -2 <= dg <= 1 and -2 <= db <= 1:
                    out.append(0x40 | ((dr + 2) << 4) | ((dg + 2) << 2) | (db + 2))
                elif -32 <= dg <= 31 and -8 <= dr - dg <= 7 and -8 <= db - dg <= 7:
                    out += bytes([0x80 | (dg + 32), ((dr - dg + 8) << 4) | (db - dg + 8)])
                else:
                    out += bytes([0xFE, p[0], p[1], p[2]])
            else:
                out += bytes([0xFF, *p])
        prev = p
    out += bytes([0] * 7 + [1])
    Path(path).write_bytes(out)


def build(src):
    files = []  # (name, expected array or None, tolerance, reference kind)

    def add(name, exp, tol=0):
        files.append((name, exp, tol))

    if "real" in src:
        run(MKJPH, OUT / "luciora_real.bmp.gz", OUT / "luciora_real.jph")
        add("luciora_real.bmp.gz", src["real"])
        add("luciora_real.jph", src["real"])
    f = src["frame"]
    Image.fromarray(f).save(OUT / "frame16384.bmp")
    (OUT / "frame16384.bmp.gz").write_bytes(gzip.compress((OUT / "frame16384.bmp").read_bytes(), 6))
    run(MKJPH, OUT / "frame16384.bmp", OUT / "frame16384.jph")
    run(CLI, "encode", OUT / "frame16384.bmp", OUT / "frame16384_openjph.jph")
    add("frame16384.bmp", f); add("frame16384.bmp.gz", f); add("frame16384.jph", f); add("frame16384_openjph.jph", f)

    g = src["gray12"]
    write_pgm(OUT / "gray12.pgm", g, 4095)
    run(MKJPH, OUT / "gray12.pgm", OUT / "gray12.jph")
    Image.fromarray(g).save(OUT / "gray12.png")
    Image.fromarray(g).save(OUT / "gray12.tif", compression="tiff_lzw")
    run(CLI, "encode", OUT / "gray12.pgm", OUT / "gray12.jxl")
    run(CLI, "encode", OUT / "gray12.pgm", OUT / "gray12.jls")
    for n in ["gray12.pgm", "gray12.jph", "gray12.png", "gray12.tif", "gray12.jxl", "gray12.jls"]:
        add(n, g)

    c = src["rgb"]
    im = Image.fromarray(c)
    im.save(OUT / "rgb.png"); add("rgb.png", c)
    im.save(OUT / "rgb.jpg", quality=92); add("rgb.jpg", "pillow", 2)
    im.save(OUT / "rgb_lossless.webp", lossless=True); add("rgb_lossless.webp", c)
    im.save(OUT / "rgb_lossy.webp", quality=85); add("rgb_lossy.webp", "pillow", 3)
    im.save(OUT / "rgb.avif", quality=80); add("rgb.avif", "pillow", 3)
    im.save(OUT / "rgb.jp2", irreversible=False); add("rgb.jp2", c)
    im.save(OUT / "rgb.j2k", irreversible=True, quality_mode="rates", quality_layers=[20]); add("rgb.j2k", "pillow", 1)
    im.save(OUT / "rgb_lzw.tif", compression="tiff_lzw"); add("rgb_lzw.tif", c)
    im.save(OUT / "rgb_jpeg.tif", compression="jpeg"); add("rgb_jpeg.tif", "pillow", 3)
    im.save(OUT / "rgb.bmp"); add("rgb.bmp", c)
    im.save(OUT / "rgb.tga"); add("rgb.tga", c)
    im.save(OUT / "rgb.ppm"); add("rgb.ppm", c)
    im.quantize(64).save(OUT / "rgb.gif"); add("rgb.gif", "pillow", 0)
    write_qoi(OUT / "rgb.qoi", c[:240, :320]); add("rgb.qoi", c[:240, :320])
    run(MKJPH, OUT / "rgb.png", OUT / "rgb.jph"); add("rgb.jph", c)
    run(CLI, "encode", OUT / "rgb.png", OUT / "rgb.jxl"); add("rgb.jxl", c)
    run(CLI, "encode", OUT / "rgb.png", OUT / "rgb_lossy.jxl", "--lossy"); add("rgb_lossy.jxl", c, "psnr30")
    run(CLI, "encode", OUT / "rgb.png", OUT / "rgb.jls"); add("rgb.jls", c)
    (OUT / "rgb.png.gz").write_bytes(gzip.compress((OUT / "rgb.png").read_bytes())); add("rgb.png.gz", c)
    (OUT / "rgb.jph.gz").write_bytes(gzip.compress((OUT / "rgb.jph").read_bytes())); add("rgb.jph.gz", c)

    a = src["rgba"]
    Image.fromarray(a).save(OUT / "rgba.png"); add("rgba.png", a)
    Image.fromarray(a).save(OUT / "rgba.webp", lossless=True); add("rgba.webp", "pillow", 0)
    Image.fromarray(a).save(OUT / "rgba.tif"); add("rgba.tif", a)
    write_qoi(OUT / "rgba.qoi", a[:120, :160]); add("rgba.qoi", a[:120, :160])

    c16 = src["rgb16"]
    cv2.imwrite(str(OUT / "rgb16.png"), c16[..., ::-1]); add("rgb16.png", c16)
    cv2.imwrite(str(OUT / "rgb16.tif"), c16[..., ::-1]); add("rgb16.tif", c16)
    run(MKJPH, OUT / "rgb16.png", OUT / "rgb16.jph"); add("rgb16.jph", c16)

    go = src["gray_odd"]
    Image.fromarray(go).save(OUT / "gray_odd.png"); add("gray_odd.png", go)
    Image.fromarray(go).save(OUT / "gray_odd.bmp"); add("gray_odd.bmp", go)
    Image.fromarray(go).save(OUT / "gray_odd.jpg", quality=95); add("gray_odd.jpg", "pillow", 2)
    Image.fromarray(go).save(OUT / "gray_odd.pgm"); add("gray_odd.pgm", go)
    run(MKJPH, OUT / "gray_odd.png", OUT / "gray_odd.jph"); add("gray_odd.jph", go)

    w = src["wide"]
    Image.fromarray(w).save(OUT / "wide.png"); add("wide.png", w)
    run(MKJPH, OUT / "wide.png", OUT / "wide.jph"); add("wide.jph", w)

    fl = src["float"]
    cv2.imwrite(str(OUT / "float.pfm"), fl[..., ::-1]); add("float.pfm", fl, 1e-6)
    cv2.imwrite(str(OUT / "float.hdr"), fl[..., ::-1]); add("float.hdr", "cv2", 0.02)
    run(CLI, "encode", OUT / "rgb.png", OUT / "rgb.exr"); add("rgb.exr", (c / 255.0).astype(np.float32), 1e-6)
    return files


def reference(name, kind):
    p = OUT / name
    if kind == "pillow":
        im = Image.open(p)
        if im.mode == "P":
            im = im.convert("RGBA" if "transparency" in im.info else "RGB")
        return np.asarray(im)
    if kind == "cv2":
        a = cv2.imread(str(p), cv2.IMREAD_UNCHANGED)
        return a[..., ::-1] if a.ndim == 3 else a
    raise ValueError(kind)


GPU = False


def deneb_decode(name):
    raw = OUT / "_dump.raw"
    args = [CLI, "dump", OUT / name, raw] + (["--gpu"] if GPU else [])
    info = run(*args).strip().split("\t")
    w, h = map(int, info[1].split("x"))
    ch = int(info[2].split("=")[1])
    dtype = {"u8": np.uint8, "u16": np.uint16, "f32": np.float32}[info[3]]
    a = np.fromfile(raw, dtype=dtype)
    a = a.reshape(h, w) if ch == 1 else a.reshape(h, w, ch)
    return a, info


def compare(ours, exp, tol):
    if ours.ndim == 2 and exp.ndim == 3:  # Deneb collapses gray RGB
        if not (np.array_equal(exp[..., 0], exp[..., 1]) and np.array_equal(exp[..., 0], exp[..., 2])):
            return False, "Deneb gray, reference color"
        exp = exp[..., 0]
    if ours.ndim == 3 and exp.ndim == 2:
        return False, "Deneb color, reference gray"
    if ours.shape != exp.shape:
        return False, f"shape {ours.shape} vs {exp.shape}"
    d = np.abs(ours.astype(np.float64) - exp.astype(np.float64))
    mx, mean = float(d.max()), float(d.mean())
    if isinstance(tol, str) and tol.startswith("psnr"):
        mse = float((d ** 2).mean())
        psnr = 99.0 if mse == 0 else 10 * np.log10(255.0 ** 2 / mse)
        return psnr >= float(tol[4:]), f"PSNR {psnr:.1f} dB (mean {mean:.3g})"
    return (mx <= tol if tol >= 1 or tol == 0 else mx <= tol), f"max|diff| {mx:.4g} mean {mean:.4g}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--real")
    ap.add_argument("--gpu", action="store_true", help="decode JPEG 2000 with nvJPEG2000 (CLI --gpu)")
    ap.add_argument("--only", help="substring filter on file names (verification only)")
    args = ap.parse_args()
    global GPU
    GPU = args.gpu
    OUT.mkdir(exist_ok=True)
    src = make_sources(args.real)
    files = build(src)
    if args.only:
        files = [f for f in files if args.only in f[0]]
    ok_all = True
    print(f"{'file':28} {'result':6} {'decoder':26} detail")
    for name, exp, tol in files:
        try:
            ours, info = deneb_decode(name)
            ref = reference(name, exp) if isinstance(exp, str) else exp
            ok, detail = compare(ours, ref, tol)
        except Exception as e:  # noqa: BLE001
            ok, detail, info = False, str(e)[:200], ["", "", "", "", "", "", ""]
        ok_all &= ok
        print(f"{name:28} {'OK' if ok else 'FAIL':6} {info[6] if len(info) > 6 else '':26} {detail}  {info[5] if len(info) > 5 else ''}")
    (OUT / "_dump.raw").unlink(missing_ok=True)
    print("ALL OK" if ok_all else "FAILURES")
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main())
