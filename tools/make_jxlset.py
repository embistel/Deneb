"""Builds the JPEG XL test set for the viewer benchmark (tools/viewbench.py, tools/viewmem.py).

    python tools/make_jxlset.py              lossy: jxl_2mp, jxl_20mp, jxl_45mp, jxl_100mp
    python tools/make_jxlset.py --lossless   lossless: jxl_ll_20mp, jxl_ll_100mp

Same CC0 source photos and centre marker as tools/make_benchset.py. The 100 MP image (12288x8192) is a
2x2 composite of photo crops at native resolution. Encoded by deneb-cli with libjxl: lossy is distance 1.0
at the default effort, the same as cjxl's defaults for pixel input. Each file goes in its own folder under
build/bench/photos/jxl, so no viewer can prefetch a neighbour while it is being measured.
"""
import os
import subprocess
import sys
import time

from PIL import Image, ImageOps

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from make_benchset import mark  # noqa: E402

SRC = os.path.join(ROOT, "build", "bench", "photos", "src")
OUT = os.path.join(ROOT, "build", "bench", "photos", "jxl")
CLI = os.path.join(ROOT, "build", "release", "deneb-cli.exe")


def fit_crop(im, w, h):
    s = max(w / im.width, h / im.height)
    r = im.resize((round(im.width * s), round(im.height * s)), Image.LANCZOS) if s != 1 else im
    x, y = (r.width - w) // 2, (r.height - h) // 2
    return r.crop((x, y, x + w, y + h))


def main():
    sugar = Image.open(os.path.join(SRC, "sugarloaf.jpg")).convert("RGB")
    bourtzi = Image.open(os.path.join(SRC, "bourtzi.jpg")).convert("RGB")
    tertre = Image.open(os.path.join(SRC, "tertre.jpg")).convert("RGB")

    def composite_100mp():
        tw, th = 6144, 4096
        tiles = [sugar.crop((0, 0, tw, th)), ImageOps.mirror(sugar.crop((2112, 1408, 2112 + tw, 1408 + th))),
                 fit_crop(bourtzi, tw, th), fit_crop(tertre, tw, th)]
        im = Image.new("RGB", (tw * 2, th * 2))
        for i, t in enumerate(tiles):
            im.paste(t, ((i % 2) * tw, (i // 2) * th))
        return im

    lossless = "--lossless" in sys.argv
    if lossless:
        sets = [("jxl_ll_20mp", lambda: tertre), ("jxl_ll_100mp", composite_100mp)]
    else:
        sets = [("jxl_2mp", lambda: tertre.resize((1920, 1080), Image.LANCZOS)), ("jxl_20mp", lambda: tertre),
                ("jxl_45mp", lambda: sugar), ("jxl_100mp", composite_100mp)]
    for name, make in sets:
        d = os.path.join(OUT, name)
        os.makedirs(d, exist_ok=True)
        im = mark(make(), "magenta")
        bmp, jxl = os.path.join(d, name + ".bmp"), os.path.join(d, name + ".jxl")
        im.save(bmp)
        t0 = time.time()
        r = subprocess.run([CLI, "encode", bmp, jxl] + ([] if lossless else ["--lossy"]), capture_output=True, text=True)
        os.remove(bmp)
        print(f"{name}: {im.size[0]}x{im.size[1]} -> {os.path.getsize(jxl) / 1e6:.1f} MB, "
              f"encode {time.time() - t0:.1f} s {r.stdout.strip()} {r.stderr.strip()}", flush=True)


if __name__ == "__main__":
    main()
