"""Generates packaging/msix/Assets/*.png, the Microsoft Store package logos, from the icon master
res/Deneb_256.png (the same image res/deneb.ico is built from by tools/make_icon.py). Requires Pillow.

    python tools/make_msix_assets.py

File names carry MRT qualifiers (scale-N, targetsize-N, altform-unplated); makepri indexes them into
resources.pri, and the manifest refers to the unqualified name (Assets\\Square44x44Logo.png).
"""
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
MASTER = ROOT / "res" / "Deneb_256.png"
OUT = ROOT / "packaging" / "msix" / "Assets"
ICON = Image.open(MASTER).convert("RGBA")  # 256x256, opaque cells with transparent corners


def icon(size: int) -> Image.Image:
    """The master at `size`, resampled with premultiplied alpha (no black fringe from the transparent cells)."""
    if size == ICON.size[0]:
        return ICON
    a = np.asarray(ICON).astype(np.float32)
    a[..., :3] *= a[..., 3:4] / 255.0
    pm = Image.fromarray(a.astype(np.uint8)).resize((size, size), Image.LANCZOS)
    b = np.asarray(pm).astype(np.float32)
    al = b[..., 3:4]
    b[..., :3] = np.where(al > 0, b[..., :3] * 255.0 / np.maximum(al, 1.0), 0.0)
    return Image.fromarray(np.clip(b + 0.5, 0, 255).astype(np.uint8))


def framed(w: int, h: int, fill: float) -> Image.Image:
    """The icon centred on a transparent canvas, its height `fill` of the canvas height (tiles)."""
    canvas = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    s = round(h * fill)
    canvas.alpha_composite(icon(s), ((w - s) // 2, (h - s) // 2))
    return canvas


def main() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    for old in OUT.glob("*.png"):
        old.unlink()
    files = {}
    for scale in (100, 200, 400):
        k = scale / 100
        files[f"StoreLogo.scale-{scale}.png"] = icon(round(50 * k))
        files[f"Square44x44Logo.scale-{scale}.png"] = icon(round(44 * k))
        files[f"Square150x150Logo.scale-{scale}.png"] = framed(round(150 * k), round(150 * k), 0.62)
        files[f"Wide310x150Logo.scale-{scale}.png"] = framed(round(310 * k), round(150 * k), 0.62)
        files[f"SmallTile.scale-{scale}.png"] = framed(round(71 * k), round(71 * k), 0.70)
    # Taskbar, Start list, file icons and the "Open with" list use these exact pixel sizes.
    for size in (16, 24, 32, 48, 256):
        files[f"Square44x44Logo.targetsize-{size}.png"] = icon(size)
        files[f"Square44x44Logo.targetsize-{size}_altform-unplated.png"] = icon(size)
    for name, img in files.items():
        img.save(OUT / name, optimize=True)
    print(f"wrote {len(files)} files to {OUT}")


if __name__ == "__main__":
    main()
