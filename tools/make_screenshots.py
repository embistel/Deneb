"""Renders the README and manual images through Deneb's real GPU path (--shot) from the synthetic demo files
(python tools/make_demo.py samples/demo; deneb-mkjph samples/demo/wafer16k.pgm samples/demo/wafer16k.jph;
deneb-cli encode samples/demo/mandelbrot.png samples/demo/mandelbrot.jxl).

The zoom animation (zoom.webp) is drawn from NASA's Carina Nebula mosaic of the Roman Space Telescope, its 100% JPEG
(45680x28406, 1.3 GB, "Downloads" on https://science.nasa.gov/asset/roman/carina-nebula-complex/), saved as
build/bench/nasa_orig/carina.jpg (a short name, so the status bar fits). Image: NASA, STScI, Caltech/IPAC.

The manual's pictures (manual-*.webp) are of the same demo files, the portrait Art_Nouveau_goddess.png and a page of
Winsor McCay's Little Nemo in Slumberland (3 December 1905, public domain) out of a .cbz of the strips in COMIC.

    python tools/make_screenshots.py [Deneb.exe] [--no-zoom]

Give it a portable copy of Deneb (a Deneb.ini beside it): the keys in the quick help are then the default ones.
--no-zoom leaves the zoom animation out, which takes minutes and needs NASA's file.
"""
import math
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
ARGS = [a for a in sys.argv[1:] if not a.startswith("--")]
EXE = Path(ARGS[0]).resolve() if ARGS else ROOT / "build" / "release" / "Deneb.exe"
DEMO = ROOT / "samples" / "demo"
NASA = ROOT / "build" / "bench" / "nasa_orig" / "carina.jpg"
COMIC = ROOT / "build" / "comic" / "real" / "nemo" / "little-nemo-all-421.cbz"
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
    args += kw.get("more", [])
    subprocess.run(args, timeout=180, check=False)
    if not Path(out).exists():
        raise RuntimeError(f"no shot: {out}")


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    TMP.mkdir(parents=True, exist_ok=True)
    wafer, mandel = DEMO / "wafer16k.jph", DEMO / "mandelbrot.jxl"
    defect = {"zoom": 2, "at": (4840, 3345)}
    jobs = [
        (wafer, "overview.png", {"info": True}),
        (wafer, "values-12bit.png", {"zoom": 40, "at": (8190.5, 3925.5)}),
        (mandel, "values-rgb.png", {"zoom": 56, "at": (740.5, 340.5)}),
        (wafer, "roi.png", {"zoom": 1.5, "at": (4840, 3345), "roi": (4760, 3270, 4930, 3430)}),
        *((mandel, f"quickhelp-{page}.png", {"quick_help": page}) for page in (1, 2, 3)),
        (OUT / "Art_Nouveau_goddess.png", "manual-window.webp", {"info": True, "more": ["--tool-hover", "b"]}),
        (wafer, "manual-colormap.webp",
         {**defect, "more": ["--colormap", "viridis", "--color-bar", "--clip-high", "3300"]}),
        (wafer, "manual-profile.webp",
         {**defect, "more": ["--tool", "l", "--profile", "3345,12", "--mouse", "700,200"]}),
        (wafer, "manual-stats.webp", {**defect, "roi": (4700, 3250, 4980, 3440), "more": ["--tool", "n"]}),
        (COMIC, "manual-comic.webp", {"more": ["--page", "8", "--page-row"]}),
    ]
    with ThreadPoolExecutor(3) as pool:
        list(pool.map(lambda job: still(*job), jobs))
    if "--no-zoom" not in sys.argv:
        zoom_animation()
    print("wrote", OUT)


def still(image, name, options):
    """One picture of docs/images: a .png as Deneb renders it, a .webp made from it."""
    if not name.endswith(".webp"):
        shot(image, OUT / name, **options)
        return
    png = TMP / (Path(name).stem + ".png")
    shot(image, png, **options)
    picture = Image.open(png).convert("RGB")
    if name == "manual-window.webp":
        number_parts(picture)
    picture.save(OUT / name, quality=88, method=6)


# The parts of the window as the manual's second chapter numbers them: where the disc goes, and which way a small
# arrow points from it, for the edges that show nothing until the pointer rests there (the icons are shown as it does).
PARTS = [(284, 24, None), (1206, 88, None), (1206, 214, None), (1206, 624, None), (548, 707, None),
         (32, 400, "left"), (640, 662, "down"), (640, 32, "up")]


def number_parts(picture):
    draw = ImageDraw.Draw(picture)
    font = ImageFont.truetype("segoeuib.ttf", 16)
    for number, (x, y, arrow) in enumerate(PARTS, 1):
        if arrow == "left":
            draw.polygon([(x - 27, y), (x - 17, y - 7), (x - 17, y + 7)], fill="#ffd34d", outline="black")
        elif arrow == "down":
            draw.polygon([(x, y + 27), (x - 7, y + 17), (x + 7, y + 17)], fill="#ffd34d", outline="black")
        elif arrow == "up":
            draw.polygon([(x, y - 27), (x - 7, y - 17), (x + 7, y - 17)], fill="#ffd34d", outline="black")
        draw.ellipse([x - 13, y - 13, x + 13, y + 13], fill="#ffd34d", outline="black", width=2)
        draw.text((x, y), str(number), font=font, fill="black", anchor="mm")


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
