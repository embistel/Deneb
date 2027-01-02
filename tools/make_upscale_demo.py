"""The upscaling picture of the README (docs/images/upscale.webp): four Deneb --shots at 400 %, each view with the Lanczos
filter and beside it upscaled (Detailed), as U does it. Needs DenebUpscale.dll beside Deneb.exe and a graphics card.

Two public-domain pictures of Wikimedia Commons, saved as build/bench/upscale/paris-1739.jpg and starry-night.jpg:
https://commons.wikimedia.org/wiki/File:1739_map_of_Paris_by_Michel-%C3%89tienne_Turgot_and_Louis_Bretez.jpg (39973x32000, 500 MB)
https://commons.wikimedia.org/wiki/File:Van_Gogh_-_Starry_Night_-_Google_Art_Project.jpg (30000x23756, 215 MB)

    python tools/make_upscale_demo.py
"""
import shutil
import subprocess
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "build" / "bench" / "upscale"
RUN = ROOT / "build" / "shots" / "upscale"  # Deneb with settings of its own, so that this PC's do not matter
OUT = ROOT / "docs" / "images" / "upscale.webp"
SIZE, GAP = (700, 440), 6
SCENES = [("paris-1739.jpg", (22552, 25178)), ("starry-night.jpg", (9660, 12230))]
VIEWS = [("Lanczos", ["--zoom-in", "smooth"]), ("AI upscaling", ["--zoom-in", "upscaled", "--upscale"])]


def main():
    shutil.rmtree(RUN, ignore_errors=True)
    RUN.mkdir(parents=True)
    release = ROOT / "build" / "release"
    for f in [release / "Deneb.exe", *release.glob("*.dll")]:
        shutil.copy2(f, RUN)
    (RUN / "Deneb.ini").write_text("[View]\nsmooth-filter=lanczos\nupscale-key=detailed\n")
    font = ImageFont.truetype("segoeuib.ttf", 17)
    sheet = Image.new("RGBA", (2 * SIZE[0] + GAP, len(SCENES) * SIZE[1] + GAP))
    for row, (name, at) in enumerate(SCENES):
        folder = RUN / Path(name).stem  # alone in its folder: no place in a list in the status bar
        folder.mkdir()
        (folder / name).hardlink_to(SRC / name)
        for col, (label, view) in enumerate(VIEWS):
            png = RUN / f"{Path(name).stem}-{col}.png"
            subprocess.run([str(RUN / "Deneb.exe"), str(folder / name), "--size", "%dx%d" % SIZE, "--shot", str(png), "--zoom", "4",
                            "--at", "%d,%d" % at, "--tool-bar", "off", *view], timeout=120, check=True)
            shot = Image.open(png).convert("RGBA")
            chip = Image.new("RGBA", shot.size)
            draw = ImageDraw.Draw(chip)
            draw.rounded_rectangle((12, 12, 12 + draw.textlength(label, font) + 22, 42), 6, fill=(20, 22, 26, 205))
            draw.text((23, 27), label, font=font, fill="white", anchor="lm")
            sheet.paste(Image.alpha_composite(shot, chip), (col * (SIZE[0] + GAP), row * (SIZE[1] + GAP)))
    sheet.save(OUT, quality=88, method=6)
    print("wrote", OUT, sheet.size, OUT.stat().st_size, "bytes")


if __name__ == "__main__":
    main()
