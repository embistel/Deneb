"""Builds the icon overlays of Explorer's badge (DenebThumb.dll, res/thumb.rc): res/overlay_info.ico, the info
sign (a black "i" on a white disc) for a file with EXIF, and res/overlay_info_plus.ico, the same with a white "+"
beside it for a file whose XMP has point tags. Requires Pillow and numpy.

    python tools/make_overlay_icons.py [preview.png]

Explorer draws an overlay over the whole icon (or thumbnail) at the size it is shown, so each image is the icon's
full square, transparent but for the badge in its lower left corner. Every size is drawn on its own (16 times
larger, then reduced with premultiplied alpha), the badge a larger part of the small ones so it stays legible at
16 px. A faint dark edge round the disc and the "+" keeps them visible on white.
"""
import sys
from pathlib import Path

from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parent))
from make_icon import bmp_entry, resize_premultiplied  # noqa: E402

import struct  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 128, 256)
DISC = {16: 8, 20: 10, 24: 11, 32: 14, 40: 16, 48: 18, 64: 22, 96: 30, 128: 36, 256: 60}  # the disc's diameter
K = 16  # drawn this many times larger


def draw(size: int, plus: bool) -> Image.Image:
    d = DISC[size] * K
    e = max(1.0, DISC[size] * 0.09) * K  # the dark edge
    img = Image.new("RGBA", (size * K, size * K), (0, 0, 0, 0))
    g = ImageDraw.Draw(img)
    r = d / 2
    cx, cy = e + r, size * K - e - r

    def disc(x, y, rad, fill):
        g.ellipse((x - rad, y - rad, x + rad, y + rad), fill=fill)

    def rrect(x0, y0, x1, y1, rad, fill):
        g.rounded_rectangle((x0, y0, x1, y1), radius=rad, fill=fill)

    edge = (0, 0, 0, 115)
    disc(cx, cy, r + e, edge)
    if plus:
        arm, bar, gap = d * 0.27, d * 0.17, d * 0.12
        px = cx + r + gap + arm

        def cross(grow, fill):
            a, b = arm + grow, bar / 2 + grow
            rrect(px - a, cy - b, px + a, cy + b, bar * 0.3 + grow, fill)
            rrect(px - b, cy - a, px + b, cy + a, bar * 0.3 + grow, fill)

        cross(e, edge)
        cross(0, (255, 255, 255, 250))
    disc(cx, cy, r, (255, 255, 255, 250))
    ink = (18, 18, 22, 255)
    disc(cx, cy - d * 0.215, d * 0.095, ink)
    stem = d * 0.16
    rrect(cx - stem / 2, cy - d * 0.055, cx + stem / 2, cy + d * 0.28, stem * 0.3, ink)
    return resize_premultiplied(img, size)


def build(plus: bool) -> bytes:
    import io

    blobs = []
    for s in SIZES:
        im = draw(s, plus)
        if s >= 64:  # PNG entries for the large sizes (small files; Windows reads them since Vista)
            buf = io.BytesIO()
            im.save(buf, "PNG", optimize=True)
            blobs.append(buf.getvalue())
        else:
            blobs.append(bmp_entry(im))
    out = bytearray(struct.pack("<HHH", 0, 1, len(SIZES)))
    offset = 6 + 16 * len(SIZES)
    for s, blob in zip(SIZES, blobs):
        out += struct.pack("<BBBBHHII", 0 if s == 256 else s, 0 if s == 256 else s, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
    for blob in blobs:
        out += blob
    return bytes(out)


def preview(path: Path) -> None:
    """Both on white, mid gray and black: 16 to 48 px at 4 times their size, the larger ones as they are."""
    cols = [(255, 255, 255), (128, 128, 128), (20, 20, 20)]
    scale = {s: 4 if s <= 48 else 1 for s in SIZES}
    w = sum(s * scale[s] + 8 for s in SIZES) + 8
    sheet = Image.new("RGB", (w, (256 + 8) * 6 + 8), (200, 200, 200))
    y = 8
    for plus in (False, True):
        for bg in cols:
            x = 8
            for s in SIZES:
                tile = Image.new("RGBA", (s, s), bg + (255,))
                tile.alpha_composite(draw(s, plus))
                sheet.paste(tile.convert("RGB").resize((s * scale[s], s * scale[s]), Image.NEAREST), (x, y + 256 - s * scale[s]))
                x += s * scale[s] + 8
            y += 256 + 8
    sheet.save(path)


if __name__ == "__main__":
    (ROOT / "res" / "overlay_info.ico").write_bytes(build(False))
    (ROOT / "res" / "overlay_info_plus.ico").write_bytes(build(True))
    print("wrote res/overlay_info.ico, res/overlay_info_plus.ico")
    if len(sys.argv) > 1:
        preview(Path(sys.argv[1]))
