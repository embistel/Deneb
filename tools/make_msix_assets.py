"""Generates packaging/msix/Assets/*.png, the Microsoft Store package logos, from the same drawing as
res/deneb.ico (tools/make_icon.py). Requires Pillow.

    python tools/make_msix_assets.py

File names carry MRT qualifiers (scale-N, targetsize-N, altform-unplated); makepri indexes them into
resources.pri, and the manifest refers to the unqualified name (Assets\\Square44x44Logo.png).
"""
from pathlib import Path

from PIL import Image

from make_icon import make

OUT = Path(__file__).resolve().parent.parent / "packaging" / "msix" / "Assets"
ICON = make()  # 512x512 RGBA, rounded square edge to edge


def icon(size: int) -> Image.Image:
    return ICON.resize((size, size), Image.LANCZOS)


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
