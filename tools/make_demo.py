"""Synthetic demo images for the README (no real inspection data):
    demo/wafer16k.pgm  16384x8192 12-bit gray "wafer inspection" image (die grid, bus lines, pads, defects,
                       illumination fall-off, sensor noise)  -> encode with deneb-mkjph to .jph
    demo/mandelbrot.png 4096x2304 8-bit RGB

    python tools/make_demo.py <out dir>
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image

W, H = 16384, 8192
DIE, STREET = 336, 20
PITCH = DIE + STREET
rng = np.random.default_rng(7)


def wafer_rows(y0, y1):
    y, x = np.mgrid[y0:y1, 0:W].astype(np.float32)
    dx, dy = x % PITCH, y % PITCH
    die_x, die_y = (x // PITCH).astype(np.int32), (y // PITCH).astype(np.int32)
    in_die = (dx < DIE) & (dy < DIE)
    v = np.full(x.shape, 900.0, np.float32)                       # street
    v[in_die] = 1700.0                                            # die body
    # bus lines (horizontal every 24 px, 5 px thick) and vertical spines
    bus = in_die & ((dy % 24) < 5) & (dx > 30) & (dx < DIE - 30)
    v[bus] = 2650.0
    spine = in_die & ((dx % 56) < 7) & (dy > 30) & (dy < DIE - 30)
    v[spine] = 2350.0
    # pad ring: 14 px squares every 28 px along the die border
    ring = in_die & ((dx < 22) | (dx > DIE - 22) | (dy < 22) | (dy > DIE - 22))
    pad = ring & ((dx % 28) < 14) & ((dy % 28) < 14)
    v[pad] = 3500.0
    # wafer edge: dark outside a big ellipse
    cx, cy = W / 2, H / 2
    outside = ((x - cx) / (W * 0.49)) ** 2 + ((y - cy) / (H * 0.49)) ** 2 > 1.0
    v[outside] = 250.0
    # illumination fall-off and sensor noise
    v *= 1.0 - 0.18 * (((x - cx) / W) ** 2 + ((y - cy) / H) ** 2)
    v += rng.normal(0, 28, v.shape).astype(np.float32)
    # a few defects: dark particles on chosen dies
    for ddx, ddy, r in [(13, 9, 9), (27, 4, 14), (6, 15, 6), (35, 12, 11), (20, 18, 7)]:
        px, py = ddx * PITCH + DIE * 0.62, ddy * PITCH + DIE * 0.41
        d = (x - px) ** 2 + (y - py) ** 2
        v[d < r * r] *= 0.35
    return np.clip(v, 0, 4095).astype(np.uint16)


def write_wafer(path):
    with open(path, "wb") as f:
        f.write(f"P5\n{W} {H}\n4095\n".encode())
        for y0 in range(0, H, 512):
            f.write(wafer_rows(y0, min(H, y0 + 512)).astype(">u2").tobytes())


def mandelbrot(path, w=4096, h=2304, it=160):
    re = np.linspace(-0.7469, -0.7459, w, dtype=np.float64)
    im = np.linspace(0.1102 - 0.000281, 0.1102 + 0.000281, h, dtype=np.float64)
    c = re[None, :] + 1j * im[:, None]
    z = np.zeros_like(c)
    n = np.zeros(c.shape, np.float32)
    alive = np.ones(c.shape, bool)
    for i in range(it):
        z[alive] = z[alive] ** 2 + c[alive]
        esc = alive & (np.abs(z) > 2)
        n[esc] = i + 1 - np.log2(np.log(np.abs(z[esc]) + 1e-9) + 1e-9)
        alive &= ~esc
    t = np.where(alive, 0, n / it)
    rgb = np.stack([0.5 + 0.5 * np.cos(6.283 * (t * 3 + 0.0)), 0.5 + 0.5 * np.cos(6.283 * (t * 3 + 0.33)),
                    0.5 + 0.5 * np.cos(6.283 * (t * 3 + 0.67))], -1)
    rgb[alive] = 0
    Image.fromarray((rgb * 255).astype(np.uint8)).save(path)


if __name__ == "__main__":
    out = Path(sys.argv[1] if len(sys.argv) > 1 else "demo")
    out.mkdir(parents=True, exist_ok=True)
    write_wafer(out / "wafer16k.pgm")
    mandelbrot(out / "mandelbrot.png")
    print("wrote", out)
