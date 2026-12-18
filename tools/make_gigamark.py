"""The 1.3-gigapixel test file of the viewer benchmark (docs/performance.md, "1.3-gigapixel JPEG").

    python tools/make_gigamark.py [src.jpg] [out.jpg]

Defaults: build/bench/nasa_orig/carina.jpg (NASA's Roman Carina Nebula mosaic, 45680x28406, see
tools/make_screenshots.py) -> build/bench/nasa/carina_1300mp_mark.jpg. The mosaic gets the colour marker
tools/viewbench.py watches for (a magenta block a sixth of the image wide and high in its centre; pixels that
already look like a marker colour are pulled halfway to grey first, as tools/make_benchset.py does) and is encoded
again as the original is: its quantisation tables and sampling, a restart marker every MCU row, its ICC profile and
EXIF. About 4 GB of RAM for the pixels; a minute or two on one thread each way.
"""
import os
import sys
import time

import numpy as np
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from make_benchset import COLORS  # noqa: E402

Image.MAX_IMAGE_PIXELS = None


def restart_interval(path):
    """The DRI value of a JPEG file (0: none), from its markers before the first scan."""
    with open(path, "rb") as f:
        head = f.read(1 << 20)
    i = 2
    while i + 4 <= len(head) and head[i] == 0xFF:
        m, n = head[i + 1], int.from_bytes(head[i + 2:i + 4], "big")
        if m == 0xDD:
            return int.from_bytes(head[i + 4:i + 6], "big")
        if m == 0xDA:
            break
        i += 2 + n
    return 0


def sanitize_rows(a):
    """make_benchset.sanitize on a band of rows, in place: a whole 1.3 GP image at int16 would take 8 GB per copy."""
    hi, lo = a >= 170, a <= 90
    hit = np.zeros(a.shape[:2], bool)
    for c in COLORS.values():
        m = np.ones(a.shape[:2], bool)
        for ch, t in enumerate(c):
            m &= hi[..., ch] if t else lo[..., ch]
        hit |= m
    if hit.any():
        a[hit] = ((a[hit].astype(np.int16) + 128) // 2).astype(np.uint8)
    return int(hit.sum())


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build", "bench", "nasa_orig", "carina.jpg")
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, "build", "bench", "nasa", "carina_1300mp_mark.jpg")
    t0 = time.time()
    im = Image.open(src)
    qtables, info = im.quantization, dict(im.info)
    sampling = {(1, 1, 1, 1, 1, 1): 0, (2, 1, 1, 1, 1, 1): 1, (2, 2, 1, 1, 1, 1): 2}.get(tuple(im.layer[0][1:3] + im.layer[1][1:3] + im.layer[2][1:3]), 0)
    dri = restart_interval(src)
    print(f"{src}: {im.size[0]}x{im.size[1]} {im.mode}, sampling {sampling} (0 = 4:4:4), restart interval {dri}, "
          f"ICC {len(info.get('icc_profile', b''))} B, EXIF {len(info.get('exif', b''))} B", flush=True)
    a = np.asarray(im.convert("RGB")).copy()
    del im
    print(f"decoded in {time.time() - t0:.1f} s", flush=True)
    h, w = a.shape[:2]
    pulled = sum(sanitize_rows(a[y:y + 1024]) for y in range(0, h, 1024))
    bw, bh = w // 6, h // 6
    x0, y0 = (w - bw) // 2, (h - bh) // 2
    a[y0:y0 + bh, x0:x0 + bw] = COLORS["magenta"]
    print(f"marker {bw}x{bh} at {x0},{y0}; {pulled} pixels pulled to grey", flush=True)
    kw = dict(qtables=qtables, subsampling=sampling, optimize=False)
    if dri:
        # Pillow counts restart intervals in MCU rows or MCUs; a whole row per marker is what Deneb and cameras write.
        mcu_w = 8 * (2 if sampling in (1, 2) else 1)
        kw["restart_marker_rows" if dri % ((w + mcu_w - 1) // mcu_w) == 0 else "restart_marker_blocks"] = (
            dri // ((w + mcu_w - 1) // mcu_w) if dri % ((w + mcu_w - 1) // mcu_w) == 0 else dri)
    for k in ("icc_profile", "exif"):
        if info.get(k):
            kw[k] = info[k]
    t1 = time.time()
    Image.fromarray(a, "RGB").save(out, "JPEG", **kw)
    print(f"wrote {out}: {os.path.getsize(out) / 1e9:.2f} GB in {time.time() - t1:.1f} s "
          f"(restart interval {restart_interval(out)})", flush=True)


if __name__ == "__main__":
    main()
