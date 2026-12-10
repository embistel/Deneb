"""The colour-adjustment demo of the README (docs/images/color.webp): every frame is a Deneb --shot of
docs/images/Art_Nouveau_goddess.png, so what it shows is the app itself: B (brightness / contrast), N (saturation /
temperature), C (a curve over the histogram), T (auto colour, then its curve) and N on a selected region only.

    python tools/make_color_demo.py [Deneb.exe] [out.webp]

The status panel is off: each frame is a fresh launch, so its decode time would change from frame to frame (the
overlays show the values).
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
EXE = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "build" / "release" / "Deneb.exe"
OUT = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / "docs" / "images" / "color.webp"
SRC = ROOT / "docs" / "images" / "Art_Nouveau_goddess.png"
W, H = 960, 540
VIEW = ["--size", f"{W}x{H}", "--zoom", "0.9375", "--at", "512,470", "--status-panel", "off"]
FACE = (330, 300, 700, 640)  # the region of the last scene: the face (image pixels, x0,y0,x1,y1)


def ease(t):
    return t * t * (3 - 2 * t)


def path(points, steps):
    """steps values from points[0] to points[-1] through the others, eased on each leg."""
    out = []
    legs = len(points) - 1
    for leg in range(legs):
        a, b = points[leg], points[leg + 1]
        n = max(1, steps // legs)
        for i in range(1, n + 1):
            t = ease(i / n)
            out.append(tuple(round(x + (y - x) * t) for x, y in zip(a, b)))
    return out


def curve(t):
    """The S-curve being dragged in: the diagonal at t = 0."""
    lo, hi = 0.25 - 0.05 * t, 0.75 + 0.06 * t
    return f"0,0;0.25,{lo:.3f};0.75,{hi:.3f};1,1"


def frames():
    """(arguments after the file, milliseconds) of each frame."""
    f = [([], 1300)]  # as opened
    bc = (6, 16)
    for b, c in path([(0, 0), (4, -6), bc], 10):  # B held: brightness up, contrast up
        f.append((["--adjust", f"{b},{c}", "--adjust-overlay"], 70))
    f[-1] = (f[-1][0], 500)
    st = (18, 8)
    for s, t in path([(0, 0), (20, 30), (28, -22), st], 18):  # N held: saturation up, warmer, cooler, a little warm
        f.append((["--adjust", f"{bc[0]},{bc[1]},{s},{t}", "--adjust-start", f"{bc[0]},{bc[1]},0,0", "--color-overlay"], 70))
    f[-1] = (f[-1][0], 500)
    tone = ["--adjust", f"{bc[0]},{bc[1]},{st[0]},{st[1]}"]
    f.append((tone, 1000))  # released
    for i in range(1, 11):  # C held: an S-curve dragged in
        f.append((tone + ["--curve", curve(ease(i / 10)), "--curve-overlay"], 70))
    f[-1] = (f[-1][0], 600)
    f.append((tone + ["--curve", curve(1)], 1200))  # released
    f.append(([], 500))  # Ctrl+R: as opened
    f.append((["--auto-color"], 1100))  # T
    f.append((["--auto-color", "--curve-overlay"], 1500))  # C after T: its curve, ready to edit
    f.append((["--auto-color"], 900))
    x0, y0, x1, y1 = FACE
    for i in range(1, 7):  # a right-drag around the face
        t = ease(i / 6)
        f.append((["--roi", f"{x0},{y0},{round(x0 + (x1 - x0) * t)},{round(y0 + (y1 - y0) * t)}"], 60))
    roi = ["--roi", f"{x0},{y0},{x1},{y1}"]
    for s, t in path([(0, 0), (22, 28)], 10):  # N held over the selection: the face alone warmer
        f.append((roi + ["--color", f"{s},{t}", "--color-overlay", "roi"], 70))
    f[-1] = (f[-1][0], 500)
    f.append((roi + ["--color", "22,28"], 1800))
    return f


def main():
    work = Path(tempfile.mkdtemp(prefix="deneb_demo_"))
    try:
        img = work / SRC.name
        shutil.copy(SRC, img)
        shots = []
        for i, (args, ms) in enumerate(frames()):
            shot = work / f"f{i:03}.png"
            subprocess.run([str(EXE), str(img), "--shot", str(shot)] + VIEW + args, check=True)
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
