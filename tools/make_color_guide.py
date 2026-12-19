"""The pictures of the colour guide (docs/color.md, docs/color.ko.md): every one is a Deneb --shot, so what they show
is the app itself. Where a step changes the whole picture, the left part is the photo before it and the right part
after it, with the panel open (the status panel, which lists what is applied, is the after one's).

    python tools/make_color_guide.py [Deneb.exe] [photo dir]

The photos are CC0, from Wikimedia Commons (see tools/viewbench.py), in build/bench/photos/src by default:
sugarloaf.jpg, bourtzi.jpg and tertre.jpg. The portrait is docs/images/Art_Nouveau_goddess.png (AI-generated). The
auto colour step uses a copy of sugarloaf.jpg given a blue cast here, as a camera or a scanner might.
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
EXE = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "build" / "release" / "Deneb.exe"
PHOTOS = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / "build" / "bench" / "photos" / "src"
OUT = ROOT / "docs" / "images"
W, H = 1280, 720
STATUS = 40  # the status panel at the bottom of a shot (26 px x 1.5), and a row to spare
FACE = (330, 300, 700, 640)  # the selection of the region step: the face (image pixels, x0,y0,x1,y1)


def rgb(x, y):
    """R, G, B of a point of J's colour circle (radius 1, y up), as the panel sets them."""
    s = 0.8660254037844386
    return f"{round(100 * y)},{round(100 * (s * x - 0.5 * y))},{round(100 * (-s * x - 0.5 * y))}"


S_CURVE = "0,0;0.25,0.19;0.75,0.82;1,1"

# name: (photo, arguments of the shot after, where the photo before ends: 0 none, 0.5 the left half)
STEPS = {
    "guide-bar": ("tertre.jpg", ["--tool", "none", "--tool-hover", "b"], 0),
    "guide-b": ("tertre.jpg", ["--tool", "b", "--adjust", "18,14"], 0.5),
    "guide-h": ("sugarloaf.jpg", ["--tool", "h", "--tone-levels", "0,45,500,0,10000,-30"], 0.5),  # shadows +45, highlights -30
    "guide-j": ("bourtzi.jpg", ["--tool", "j", "--rgb", rgb(0.12, 0.2)], 0.5),
    "guide-u": ("bourtzi.jpg", ["--tool", "j", "--panel-hover", "sat", "--hue", "0,30"], 0.5),  # J's inner circle, lit
    "guide-c": ("sugarloaf.jpg", ["--tool", "c", "--curve", S_CURVE], 0.5),
    "guide-t": ("sugarloaf-cast.jpg", ["--tool", "none", "--auto-color"], 0.4),  # the "Auto colour" note, top centre, all after
    "guide-t-curves": ("sugarloaf-cast.jpg", ["--auto-color", "--tool", "c"], 0),
    "guide-roi": ("Art_Nouveau_goddess.png", ["--roi", ",".join(map(str, FACE)), "--tool", "j", "--rgb", rgb(0.09, 0.26)], 0),
}


def label(draw, x, text, font):
    """A dark pill with white text, its left edge at x, just above the status panel."""
    l, t, r, b = draw.textbbox((0, 0), text, font=font)
    pad, bottom = 10, H - STATUS - 12
    box = (x, bottom - (b - t) - 2 * 6, x + (r - l) + 2 * pad, bottom)
    draw.rounded_rectangle(box, radius=8, fill=(12, 13, 16, 200))
    draw.text((x + pad - l, box[1] + 6 - t), text, font=font, fill=(255, 255, 255, 255))


def split(before, after, at):
    """before left of x = at * W, after right of it, a line between them and their labels."""
    x = round(at * W)
    out = after.copy()
    out.paste(before.crop((0, 0, x, H - STATUS)), (0, 0))
    over = Image.new("RGBA", out.size, (0, 0, 0, 0))
    draw = ImageDraw.Draw(over)
    draw.rectangle((x - 1, 0, x, H - STATUS - 1), fill=(255, 255, 255, 230))
    font = ImageFont.truetype("segoeuib.ttf", 20)
    label(draw, 14, "Before", font)
    label(draw, x + 14, "After", font)
    return Image.alpha_composite(out.convert("RGBA"), over).convert("RGB")


def main():
    work = Path(tempfile.mkdtemp(prefix="deneb_guide_"))
    try:
        sources = {}
        for name in ("sugarloaf.jpg", "bourtzi.jpg", "tertre.jpg"):
            if not (PHOTOS / name).exists():
                sys.exit(f"{PHOTOS / name} is missing (CC0 photos from Wikimedia Commons: see tools/viewbench.py)")
            sources[name] = PHOTOS / name
        sources["Art_Nouveau_goddess.png"] = ROOT / "docs" / "images" / "Art_Nouveau_goddess.png"
        # A blue cast: the red lowered, the blue raised and the blacks lifted towards blue.
        photo = np.asarray(Image.open(sources["sugarloaf.jpg"]).convert("RGB").resize((4128, 2752), Image.LANCZOS), np.float32)
        cast = photo * np.array([0.80, 0.93, 1.0], np.float32) + np.array([4, 14, 34], np.float32)
        cast_path = work / "sugarloaf-cast.jpg"
        Image.fromarray(np.clip(cast, 0, 255).astype(np.uint8)).save(cast_path, quality=93)
        sources["sugarloaf-cast.jpg"] = cast_path
        # Each photo alone in a folder of its own, so the status panel says [1/1].
        for name, src in list(sources.items()):
            folder = work / Path(name).stem
            folder.mkdir()
            if src.parent != folder:
                shutil.copy(src, folder / name)
            sources[name] = folder / name

        def shot(photo, args, out):
            subprocess.run([str(EXE), str(sources[photo]), "--shot", str(out), "--size", f"{W}x{H}"] + args, check=True)
            return Image.open(out).convert("RGB")

        for name, (photo, args, at) in STEPS.items():
            after = shot(photo, args, work / f"{name}.png")
            picture = split(shot(photo, ["--tool", "none"], work / f"{name}-before.png"), after, at) if at else after
            target = OUT / f"{name}.webp"
            picture.save(target, quality=82, method=6)
            print(f"{target.relative_to(ROOT)}  {target.stat().st_size // 1024} KB")
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
