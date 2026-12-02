"""Generates res/deneb.ico: a four-pointed star (Deneb) over a pixel grid. Requires Pillow."""
import math
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

S = 512


def make(size: int = S) -> Image.Image:
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    r = S * 0.18
    d.rounded_rectangle((8, 8, S - 8, S - 8), radius=r, fill=(18, 22, 34, 255))
    # pixel grid (nearest-neighbour cells) in the lower-left
    cell = S // 16
    for gy in range(9, 15):
        for gx in range(1, 7):
            v = 40 + ((gx * 37 + gy * 53) % 5) * 22
            d.rectangle((gx * cell, gy * cell, (gx + 1) * cell - 3, (gy + 1) * cell - 3), fill=(v // 2, v // 2 + 10, v + 20, 255))
    # glow
    glow = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glow)
    cx, cy = S * 0.58, S * 0.42
    gd.ellipse((cx - S * 0.22, cy - S * 0.22, cx + S * 0.22, cy + S * 0.22), fill=(120, 170, 255, 120))
    glow = glow.filter(ImageFilter.GaussianBlur(S * 0.06))
    img.alpha_composite(glow)
    d = ImageDraw.Draw(img)
    # four-pointed star
    outer, inner = S * 0.36, S * 0.07
    pts = []
    for i in range(8):
        a = -math.pi / 2 + i * math.pi / 4
        rr = outer if i % 2 == 0 else inner
        pts.append((cx + rr * math.cos(a), cy + rr * math.sin(a)))
    d.polygon(pts, fill=(235, 242, 255, 255))
    d.ellipse((cx - S * 0.05, cy - S * 0.05, cx + S * 0.05, cy + S * 0.05), fill=(255, 255, 255, 255))
    return img


if __name__ == "__main__":
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent / "res" / "deneb.ico"
    make().save(out, sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])
    print("wrote", out)
