"""Renders the README images through Deneb's real GPU path (--shot) from the synthetic demo files
(python tools/make_demo.py samples/demo; deneb-mkjph samples/demo/wafer16k.pgm samples/demo/wafer16k.jph;
deneb-cli encode samples/demo/mandelbrot.png samples/demo/mandelbrot.jxl).

    python tools/make_screenshots.py
"""
import math
import subprocess
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
EXE = ROOT / "build" / "release" / "Deneb.exe"
DEMO = ROOT / "samples" / "demo"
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
    for flag in ("info", "help-overlay"):
        if kw.get(flag.replace("-", "_")):
            args.append("--" + flag)
    subprocess.run(args, timeout=60, check=False)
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
    shot(mandel, OUT / "help.png", help_overlay=True)

    # Zoom animation: fit view -> 4000% on a pad corner, centre gliding to the target.
    w, h = 960, 540
    z0, z1 = min(w / 16384, h / 8192), 40.0
    c0, c1 = (8192.0, 4096.0), (8190.5, 3925.5)
    frames = []
    n = 34
    for i in range(n):
        t = i / (n - 1)
        z = z0 * (z1 / z0) ** t
        g = min(1.0, (math.log(z / z0) / math.log(z1 / z0)) * 1.8)
        g = g * g * (3 - 2 * g)
        c = (c0[0] + (c1[0] - c0[0]) * g, c0[1] + (c1[1] - c0[1]) * g)
        p = TMP / f"f{i:03d}.png"
        shot(wafer, p, size=(w, h), zoom=z, at=c)
        frames.append(Image.open(p).convert("RGB"))
        print(f"frame {i + 1}/{n} zoom {z:.4f}")
    durations = [700] + [90] * (n - 2) + [2200]
    frames[0].save(OUT / "zoom.webp", save_all=True, append_images=frames[1:], duration=durations, loop=0,
                   quality=82, method=6)
    print("wrote", OUT)


if __name__ == "__main__":
    main()
