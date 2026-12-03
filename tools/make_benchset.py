"""Builds the JPEG test set for the viewer benchmark (tools/viewbench.py) from a few source photos.

Every image gets a flat block of pure colour in its centre. The harness (deneb-viewbench) watches the
screen for that block, so it does not care where or at what zoom a viewer puts the image.

    python tools/make_benchset.py <src-dir> <out-dir>

<src-dir> must hold sugarloaf.jpg (8256x5504), bourtzi.jpg (6000x3663) and tertre.jpg (6000x3375):
CC0 photos from Wikimedia Commons (see tools/viewbench.py). The output is for local use only.
"""
import os
import struct
import sys

import numpy as np
from PIL import Image, ImageOps

COLORS = {"magenta": (255, 0, 255), "green": (0, 255, 0), "cyan": (0, 255, 255)}
NAV_CYCLE = ["magenta", "green", "cyan"]


def matches(px, name):
    """Same test as the harness: each channel either >= 190 or <= 70 depending on the target."""
    r, g, b = px
    tr, tg, tb = COLORS[name]
    ok = lambda v, t: v >= 190 if t else v <= 70
    return ok(r, tr) and ok(g, tg) and ok(b, tb)


def sanitize(im):
    """Pulls the rare photo pixels that already look like a marker colour halfway to grey, so the
    harness cannot mistake a saturated sign or awning for the marker (a few hundred pixels at most)."""
    a = np.asarray(im, dtype=np.int16)
    hi, lo = a >= 170, a <= 90
    hit = np.zeros(a.shape[:2], bool)
    for c in COLORS.values():
        m = np.ones(a.shape[:2], bool)
        for ch, t in enumerate(c):
            m &= hi[..., ch] if t else lo[..., ch]
        hit |= m
    if hit.any():
        a = a.copy()
        a[hit] = (a[hit] + 128) // 2
    return Image.fromarray(a.astype(np.uint8), "RGB")


def mark(im, color):
    im = sanitize(im.convert("RGB"))
    w, h = im.size
    bw, bh = w // 6, h // 6
    im.paste(COLORS[color], ((w - bw) // 2, (h - bh) // 2, (w - bw) // 2 + bw, (h - bh) // 2 + bh))
    return im


def exif_bytes(orientation=1, thumb_jpeg=None):
    """Minimal little-endian Exif: IFD0 {Orientation} and, optionally, IFD1 with a JPEG thumbnail."""
    def ifd(entries, next_off):
        out = struct.pack("<H", len(entries))
        for tag, typ, count, value in entries:
            out += struct.pack("<HHI", tag, typ, count)
            out += struct.pack("<HH", value, 0) if typ == 3 else struct.pack("<I", value)
        return out + struct.pack("<I", next_off)

    ifd0_off = 8
    ifd0_len = 2 + 12 * 1 + 4
    if thumb_jpeg is None:
        tiff = b"II*\x00" + struct.pack("<I", ifd0_off) + ifd([(0x0112, 3, 1, orientation)], 0)
    else:
        ifd1_off = ifd0_off + ifd0_len
        ifd1_len = 2 + 12 * 3 + 4
        data_off = ifd1_off + ifd1_len
        tiff = b"II*\x00" + struct.pack("<I", ifd0_off)
        tiff += ifd([(0x0112, 3, 1, orientation)], ifd1_off)
        tiff += ifd([(0x0103, 3, 1, 6), (0x0201, 4, 1, data_off), (0x0202, 4, 1, len(thumb_jpeg))], 0)
        tiff += thumb_jpeg
    return b"Exif\x00\x00" + tiff


def save(im, path, quality, subsampling="4:2:0", progressive=False, exif=None):
    kw = dict(quality=quality, subsampling=subsampling, progressive=progressive, optimize=False)
    if exif:
        kw["exif"] = exif
    im.save(path, "JPEG", **kw)


def false_positives(im, color):
    """Pixels outside the centre block that would match any marker colour, at screen-ish size."""
    small = im.copy()
    small.thumbnail((960, 960))
    w, h = small.size
    bw, bh = w // 6, h // 6
    x0, y0 = (w - bw) // 2 - 2, (h - bh) // 2 - 2
    bad = 0
    px = small.load()
    for y in range(h):
        for x in range(w):
            if x0 <= x <= x0 + bw + 4 and y0 <= y <= y0 + bh + 4:
                continue
            if any(matches(px[x, y], c) for c in COLORS):
                bad += 1
    return bad


def main():
    src, out = sys.argv[1], sys.argv[2]
    sugar = Image.open(os.path.join(src, "sugarloaf.jpg")).convert("RGB")
    bourtzi = Image.open(os.path.join(src, "bourtzi.jpg")).convert("RGB")
    tertre = Image.open(os.path.join(src, "tertre.jpg")).convert("RGB")
    os.makedirs(os.path.join(out, "open"), exist_ok=True)
    os.makedirs(os.path.join(out, "nav"), exist_ok=True)

    o = lambda name: os.path.join(out, "open", name)
    made = []

    im = mark(tertre.resize((1920, 1080), Image.LANCZOS), "magenta")
    save(im, o("web_2mp.jpg"), 85); made.append(("open/web_2mp.jpg", im))
    im = mark(bourtzi.resize((4536, 2769), Image.LANCZOS), "magenta")
    save(im, o("photo_12mp.jpg"), 92); made.append(("open/photo_12mp.jpg", im))
    im = mark(tertre, "magenta")
    save(im, o("photo_20mp.jpg"), 92); made.append(("open/photo_20mp.jpg", im))
    save(im, o("photo_20mp_444.jpg"), 95, subsampling="4:4:4")
    # Orientation 6: stored rotated 90 degrees counter-clockwise, displayed upright after rotation.
    save(im.rotate(90, expand=True), o("photo_20mp_rot6.jpg"), 92, exif=exif_bytes(orientation=6))
    im = mark(sugar, "magenta")
    save(im, o("photo_45mp.jpg"), 92); made.append(("open/photo_45mp.jpg", im))
    save(im, o("photo_45mp_prog.jpg"), 92, progressive=True)
    thumb = im.copy()
    thumb.thumbnail((160, 160))
    import io
    buf = io.BytesIO()
    thumb.save(buf, "JPEG", quality=85)
    save(im, o("photo_45mp_thumb.jpg"), 92, exif=exif_bytes(thumb_jpeg=buf.getvalue()))

    # Navigation folder: twelve 20-24 MP frames, marker colour cycling so each step is detectable.
    sources = []
    for i, (x, y) in enumerate([(0, 0), (2256, 1504), (1128, 752), (2256, 0)]):
        sources.append(sugar.crop((x, y, x + 6000, y + 4000)))
    sources += [bourtzi, tertre]
    frames = []
    for mirror in (False, True):
        for s in sources:
            frames.append(ImageOps.mirror(s) if mirror else s)
    order = [0, 4, 1, 5, 2, 6, 3, 7, 8, 10, 9, 11]
    for n, idx in enumerate(order):
        color = NAV_CYCLE[n % 3]
        im = mark(frames[idx], color)
        name = f"nav/nav_{n + 1:02d}.jpg"
        save(im, os.path.join(out, name), 92)
        if n < 3:
            made.append((name, im))

    for name, im in made:
        print(f"{name}: {im.size[0]}x{im.size[1]}, false-positive pixels at 960px: {false_positives(im, None)}")
    for root, _, files in os.walk(out):
        for f in sorted(files):
            p = os.path.join(root, f)
            print(f"  {os.path.relpath(p, out)}  {os.path.getsize(p) / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
