"""Builds res/deneb.ico from the icon master res/Deneb_256.png (the source of truth for every Deneb icon image:
the viewer, the installer and tools/make_msix_assets.py all derive from it). Requires Pillow.

    python tools/make_icon.py [out.ico]

Sizes 16, 24, 32, 48, 64 and 128 are stored as 32-bit BMP entries (bottom-up BGRA + AND mask), 256 as PNG, the
layout Windows and the resource compiler expect. The master is resampled with premultiplied alpha so the
transparent corner cells do not bleed black into their neighbours.
"""
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
MASTER = ROOT / "res" / "Deneb_256.png"
SIZES = (16, 24, 32, 48, 64, 128, 256)


def load_master() -> Image.Image:
    img = Image.open(MASTER).convert("RGBA")
    if img.size != (256, 256):
        raise SystemExit(f"{MASTER} must be 256x256, is {img.size}")
    return img


def resize_premultiplied(img: Image.Image, size: int) -> Image.Image:
    """Box-filtered resize with premultiplied alpha, back to straight RGBA."""
    a = np.asarray(img).astype(np.float32)
    a[..., :3] *= a[..., 3:4] / 255.0
    pm = Image.fromarray(a.astype(np.uint8)).resize((size, size), Image.BOX)
    b = np.asarray(pm).astype(np.float32)
    al = b[..., 3:4]
    b[..., :3] = np.where(al > 0, b[..., :3] * 255.0 / np.maximum(al, 1.0), 0.0)
    return Image.fromarray(np.clip(b + 0.5, 0, 255).astype(np.uint8))


def bmp_entry(img: Image.Image) -> bytes:
    w, h = img.size
    a = np.asarray(img)[::-1]  # bottom-up rows
    xor = np.zeros((h, w, 4), np.uint8)
    xor[..., 0], xor[..., 1], xor[..., 2], xor[..., 3] = a[..., 2], a[..., 1], a[..., 0], a[..., 3]
    row_bytes = ((w + 31) // 32) * 4
    and_mask = bytearray()
    for y in range(h):
        row = bytearray(row_bytes)
        for x in range(w):
            if a[y, x, 3] == 0:
                row[x // 8] |= 0x80 >> (x % 8)
        and_mask += row
    header = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0, w * h * 4, 0, 0, 0, 0)
    return header + xor.tobytes() + bytes(and_mask)


def build(master: Image.Image) -> bytes:
    png256 = MASTER.read_bytes()  # the 256 entry is the master itself
    blobs = [png256 if s == 256 else bmp_entry(resize_premultiplied(master, s)) for s in SIZES]
    out = bytearray(struct.pack("<HHH", 0, 1, len(SIZES)))
    offset = 6 + 16 * len(SIZES)
    for s, blob in zip(SIZES, blobs):
        out += struct.pack("<BBBBHHII", 0 if s == 256 else s, 0 if s == 256 else s, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
    for blob in blobs:
        out += blob
    return bytes(out)


if __name__ == "__main__":
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "res" / "deneb.ico"
    out.write_bytes(build(load_master()))
    print("wrote", out)
