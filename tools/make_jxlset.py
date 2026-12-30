"""Builds the JPEG XL test set for the viewer benchmark (tools/viewbench.py, tools/viewmem.py).

    python tools/make_jxlset.py              lossy: jxl_2mp, jxl_20mp, jxl_45mp, jxl_100mp
    python tools/make_jxlset.py --lossless   lossless: jxl_ll_20mp, jxl_ll_100mp
    python tools/make_jxlset.py --map        lossless: jxl_ll_148mp_map, a drawn city map (14000x10570)

Same CC0 source photos and centre marker as tools/make_benchset.py. The 100 MP image (12288x8192) is a
2x2 composite of photo crops at native resolution. Encoded by deneb-cli with libjxl: lossy is distance 1.0
at the default effort, the same as cjxl's defaults for pixel input. Each file goes in its own folder under
build/bench/photos/jxl, so no viewer can prefetch a neighbour while it is being measured.
"""
import os
import random
import subprocess
import sys
import time

from PIL import Image, ImageDraw, ImageFont, ImageOps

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


def drawn_map():
    """A city map of few colours: blocks, roads, areas and labels in 4x4 tiles, drawn at twice the size for smooth edges.
    Always the same picture (fixed seed, Arial)."""
    rnd = random.Random(7)
    pick, at = rnd.choice, rnd.randrange
    k, w, h, ground = 2, 3500, 2642, (242, 239, 233)
    fonts = [ImageFont.truetype("arial.ttf", s * k) for s in (11, 14, 20, 34)]
    im = Image.new("RGB", (14000, 10570), ground)
    for ty in range(0, im.height, h):
        for tx in range(0, im.width, w):
            t = Image.new("RGB", (w * k, h * k), ground)
            d = ImageDraw.Draw(t)
            for _ in range(30):  # parks, water
                x, y = at(w * k), at(h * k)
                r = at(100, 700)
                d.polygon([(x + at(-r, r), y + at(-r, r)) for _ in range(6)],
                          fill=pick([(200, 250, 204), (170, 211, 223), (224, 223, 223), (173, 209, 158)]))
            for _ in range(9000):  # buildings
                x, y = at(w * k), at(h * k)
                a, b, s = at(10, 60), at(10, 60), at(-12, 12)
                d.polygon([(x, y), (x + a, y + s), (x + a - s, y + b + s), (x - s, y + b)],
                          fill=(217, 208, 201), outline=(196, 182, 171))
            for count, width, colour, edge in ((260, 14, (255, 255, 255), (187, 187, 187)),
                                               (50, 24, (247, 250, 191), (160, 160, 60)),
                                               (14, 38, (249, 178, 156), (190, 90, 60))):  # roads
                roads = []
                for _ in range(count):
                    x, y = at(w * k), at(h * k)
                    road = [(x, y)]
                    dx, dy = at(-700, 700), at(-700, 700)
                    for _ in range(5):
                        x += dx + at(-150, 150)
                        y += dy + at(-150, 150)
                        road.append((x, y))
                    roads.append(road)
                for road in roads:
                    d.line(road, fill=edge, width=width + 5, joint="curve")
                for road in roads:
                    d.line(road, fill=colour, width=width, joint="curve")
            for _ in range(1400):  # labels
                f = rnd.choices(fonts, (6, 5, 2, 1))[0]
                s = "".join(pick("aeiourstlnmkgdhbp") for _ in range(at(4, 12))).title()
                s += pick([" St", " Road", "", " Park", " 12"])
                d.text((at(w * k), at(h * k)), s, font=f, fill=pick([(60, 60, 60), (0, 0, 0), (90, 60, 130)]),
                       stroke_width=k, stroke_fill=(255, 255, 255))
            im.paste(t.resize((w, h), Image.BOX), (tx, ty))
    return im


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

    lossless = "--lossless" in sys.argv or "--map" in sys.argv
    if "--map" in sys.argv:
        sets = [("jxl_ll_148mp_map", drawn_map)]
    elif lossless:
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
