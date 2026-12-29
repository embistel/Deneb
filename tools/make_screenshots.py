"""Renders the README images through Deneb's real GPU path (--shot) from the synthetic demo files
(python tools/make_demo.py samples/demo; deneb-mkjph samples/demo/wafer16k.pgm samples/demo/wafer16k.jph;
deneb-cli encode samples/demo/mandelbrot.png samples/demo/mandelbrot.jxl).

The zoom animation (zoom.webp) is drawn from NASA's Carina Nebula mosaic of the Roman Space Telescope, its 100% JPEG
(45680x28406, 1.3 GB, "Downloads" on https://science.nasa.gov/asset/roman/carina-nebula-complex/), saved as
build/bench/nasa_orig/carina.jpg (a short name, so the status bar fits). Image: NASA, STScI, Caltech/IPAC.

    python tools/make_screenshots.py
"""
import math
import subprocess
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
EXE = ROOT / "build" / "release" / "Deneb.exe"
DEMO = ROOT / "samples" / "demo"
NASA = ROOT / "build" / "bench" / "nasa_orig" / "carina.jpg"
STAR = (31836.5, 11963.5)  # an orange star on the red nebula, right of the centre
OUT = ROOT / "docs" / "images"
TMP = ROOT / "build" / "shots" / "anim"


def shot(image, out, size=(1280, 720), **kw):
    args = [str(EXE), str(image), "--size", f"{size[0]}x{size[1]}", "--shot", str(out)]
    if "zoom" in kw:
        args += ["--zoom", f"{kw['zoom']:.6f}"]
    if "at" in kw:
        args += ["--at", f"{kw['at'][0]:.2f},{kw['at'][1]:.2f}"]
    if "roi" in kw:
        args += ["--roi", ",".join(str(v) for v in kw["roi"])]
    if kw.get("info"):
        args.append("--info")
    if "quick_help" in kw:
        args += ["--help-overlay", str(kw["quick_help"])]
    if kw.get("no_tags"):
        args += ["--point-tags", "off"]
    subprocess.run(args, timeout=180, check=False)
    if not Path(out).exists():
        raise RuntimeError(f"no shot: {out}")


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    TMP.mkdir(parents=True, exist_ok=True)
    wafer, mandel = DEMO / "wafer16k.jph", DEMO / "mandelbrot.jxl"
    shot(wafer, OUT / "overview.png", info=True)
    shot(wafer, OUT / "values-12bit.png", zoom=40, at=(8190.5, 3925.5))
    shot(mandel, OUT / "values-rgb.png", zoom=56, at=(740.5, 340.5))
    shot(wafer, OUT / "roi.png", zoom=1.5, at=(4840, 3345), roi=(4760, 3270, 4930, 3430))
    for page in (1, 2, 3):  # (the keys are this PC's: a portable copy of Deneb has the defaults)
        shot(mandel, OUT / f"quickhelp-{page}.png", quick_help=page)
    zoom_animation()
    print("wrote", OUT)


def zoom_animation():
    """NASA's 1.3-gigapixel Carina mosaic from the fit view to 4000% on a star, the centre gliding to it."""
    OUT.mkdir(parents=True, exist_ok=True)
    TMP.mkdir(parents=True, exist_ok=True)
    w, h = 1120, 630
    iw, ih = 45680, 28406
    z0, z1 = min(w / iw, h / ih), 40.0
    c0, c1 = (iw / 2, ih / 2), STAR
    frames = []
    n = 40
    for i in range(n):
        t = i / (n - 1)
        z = z0 * (z1 / z0) ** t
        g = min(1.0, (math.log(z / z0) / math.log(z1 / z0)) * 1.6)
        g = g * g * (3 - 2 * g)
        c = (c0[0] + (c1[0] - c0[0]) * g, c0[1] + (c1[1] - c0[1]) * g)
        p = TMP / f"f{i:03d}.png"
        shot(NASA, p, size=(w, h), zoom=z, at=c, no_tags=True)
        frames.append(Image.open(p).convert("RGB"))
        print(f"frame {i + 1}/{n} zoom {z:.4f}")
    durations = [900] + [90] * (n - 2) + [2400]
    frames[0].save(OUT / "zoom.webp", save_all=True, append_images=frames[1:], duration=durations, loop=0,
                   quality=82, method=6)


if __name__ == "__main__":
    main()
