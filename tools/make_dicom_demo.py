"""The DICOM demo of the README (docs/images/dicom.webp): every frame is a Deneb --shot of one breast tomosynthesis
series, so what it shows is the app itself: the row of frame thumbnails stepped through from the first frame to the
last and back, View > Colour map (gray, viridis, inferno, with the colour bar), then a curve (C) dragged over the
histogram to spread the dense tissue's values. The window keeps one size and the image fills it throughout: zoomed
so that the tissue does, the chest wall at the right edge (the series is upright, the window wide).

    python tools/make_dicom_demo.py <series.dcm> [Deneb.exe] [out.webp]

The series is not in the repository: NCI Imaging Data Commons, collection ea1141 (CC BY 4.0, DOI 10.7937/2bas-hr33),
SeriesInstanceUID 1.3.6.1.4.1.14519.5.2.1.1620.1225.207370879835365869847849446347, a Hologic Selenia Dimensions
tomosynthesis of 61 frames, 1890 x 2457, 10-bit, uncompressed (566 MB). The status bar stays on: it does not change
from one launch to the next, and it shows the page bar and the frame.
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
SRC = Path(sys.argv[1])
EXE = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / "build" / "release" / "Deneb.exe"
OUT = Path(sys.argv[3]) if len(sys.argv) > 3 else ROOT / "docs" / "images" / "dicom.webp"
W, H = 960, 540  # as color.webp
PAGES, SHOWN = 61, 30  # the series' frames; the one the colour scenes are on
IMG_W = 1890
ZOOM = 0.85
VIEW = ["--zoom", f"{ZOOM}", "--at", f"{IMG_W - W / 2 / ZOOM - 1:.0f},1380"]  # the image's right edge at the window's
CURVE = [(0, 0), (0.2, 0.04), (0.4, 0.45), (0.65, 0.88), (1, 1)]  # the tissue's values (about 0.2 .. 0.6) spread


def ease(t):
    return t * t * (3 - 2 * t)


def curve(t):
    """The curve being dragged in: the diagonal at t = 0, CURVE at 1."""
    return ";".join(f"{x:g},{x + (y - x) * t:.3f}" for x, y in CURVE)


def frames():
    """(arguments after the file, milliseconds) of each frame."""
    f = [(["--page", "1"], 1000), (["--page", "1", "--page-row"], 500)]  # the first frame; '.': the row of frames
    for p in range(2, PAGES + 1):  # held down: every frame, its thumbnail and the row along
        f.append((["--page", str(p), "--page-row"], 45))
    f[-1] = (f[-1][0], 500)
    for p in list(range(PAGES - 2, SHOWN, -2)) + [SHOWN]:  # and back, faster
        f.append((["--page", str(p), "--page-row"], 35))
    f[-1] = (f[-1][0], 700)
    page = ["--page", str(SHOWN)]
    f.append((page, 600))  # the row hides
    for m in ("viridis", "inferno"):  # View > Colour map, with the colour bar
        f.append((page + ["--colormap", m, "--color-bar"], 900))
    mapped = page + ["--colormap", "inferno", "--color-bar"]
    for i in range(1, 11):  # C: the curve dragged over the histogram
        f.append((mapped + ["--tool", "c", "--curve", curve(ease(i / 10))], 70))
    f[-1] = (f[-1][0], 900)
    f.append((mapped + ["--curve", curve(1)], 1800))  # closed
    return [(VIEW + args, ms) for args, ms in f]


def main():
    work = Path(tempfile.mkdtemp(prefix="deneb_demo_"))
    try:
        shots = []
        for i, (args, ms) in enumerate(frames()):
            shot = work / f"f{i:03}.png"
            subprocess.run([str(EXE), str(SRC), "--shot", str(shot), "--size", f"{W}x{H}"] + args, check=True)
            shots.append((shot, ms))
            print(f"\r{i + 1} frames", end="", flush=True)
        print()
        images = [Image.open(shot).convert("RGB") for shot, _ in shots]
        images[0].save(OUT, save_all=True, append_images=images[1:], duration=[ms for _, ms in shots], loop=0,
                       quality=76, method=6)
        print(f"{OUT}: {len(images)} frames, {sum(ms for _, ms in shots) / 1000:.1f} s, {os.path.getsize(OUT) / 1e6:.2f} MB")
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
