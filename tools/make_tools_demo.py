"""The icon bar demo of the README (docs/images/tools.webp): every frame is a Deneb --shot of
docs/images/Art_Nouveau_goddess.png. The pointer goes down the bar (each icon's name and key), the icons open their
panels one after the other, then Adjust > View adjust tools hides the bar: B still opens its panel, where the bar was,
and the bar comes back.

    python tools/make_tools_demo.py [Deneb.exe] [out.webp]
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
OUT = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / "docs" / "images" / "tools.webp"
SRC = ROOT / "docs" / "images" / "Art_Nouveau_goddess.png"
W, H = 960, 540
VIEW = ["--size", f"{W}x{H}", "--zoom", "0.9375", "--at", "512,470", "--status-panel", "off"]
TOOLS = "bhjuc"


def ease(t):
    return t * t * (3 - 2 * t)


def frames():
    """(arguments after the file, milliseconds) of each frame."""
    bar = ["--tool", "none"]
    f = [(bar, 1000)]
    for t in TOOLS:  # the pointer down the bar: each icon's name and key
        f.append((bar + ["--tool-hover", t], 650))
    for t in TOOLS:  # a click on each: its panel, straight from the one before
        f.append((["--tool", t, "--tool-hover", t], 1000))
    f.append((bar + ["--tool-hover", "c"], 700))  # C's icon again: closed
    off = ["--tool-bar", "off"]
    f.append((bar + off, 1100))  # Adjust > View adjust tools off: the bar goes
    f.append((["--tool", "b"] + off, 700))  # B: its panel, where the bar was
    for i in range(1, 9):  # and it works as ever
        t = ease(i / 8)
        f.append((["--tool", "b", "--adjust", f"{round(12 * t)},{round(20 * t)}"] + off, 70))
    f[-1] = (f[-1][0], 700)
    tone = ["--adjust", "12,20"]
    f.append((tone + bar + off, 800))  # Esc: closed
    f.append((tone + bar, 1600))  # View adjust tools on: the bar is back
    return f


def main():
    work = Path(tempfile.mkdtemp(prefix="deneb_tools_"))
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
