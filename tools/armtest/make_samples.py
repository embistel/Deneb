"""Made-up pictures for make_kit.py where the project's own samples are not at hand (the GitHub workflow).

    python tools/armtest/make_samples.py <folder> --cli build/release/deneb-cli.exe

Every type Pillow writes, and through deneb-cli's test encoders the ones it does not (JPEG XL, HTJ2K, JPEG-LS, OpenEXR).
"""
import argparse
import subprocess
from pathlib import Path

import numpy as np
from PIL import Image, features

ap = argparse.ArgumentParser()
ap.add_argument("folder", type=Path)
ap.add_argument("--cli", type=Path, required=True)
a = ap.parse_args()
out = a.folder
out.mkdir(parents=True, exist_ok=True)
rng = np.random.default_rng(15)

y, x = np.mgrid[0:1083, 0:1921]  # odd sizes: every row has a tail no vector covers
rgb = np.stack([x * 255 / 1920, y * 255 / 1082, (x + y) % 256], -1) + rng.normal(0, 6, (1083, 1921, 3))
rgb[200:500, 300:900] = [230, 40, 60]
rgb = Image.fromarray(rgb.clip(0, 255).astype(np.uint8))
gray = rgb.convert("L")
rgba = rgb.crop((0, 0, 641, 479)).convert("RGBA")
rgba.putalpha(gray.crop((0, 0, 641, 479)))
g16 = Image.fromarray((np.asarray(gray, np.uint16) * 257 + rng.integers(0, 200, (1083, 1921), np.uint16) // 2).astype(np.uint16))
flt = Image.fromarray((np.asarray(gray, np.float32) / 64).astype(np.float32))

rgb.save(out / "rgb.png")
rgba.save(out / "rgba.png")
gray.save(out / "gray.png")
g16.save(out / "gray16.png")
rgb.convert("P").save(out / "palette.png")
rgb.save(out / "rgb.bmp")
rgb.save(out / "rgb.ppm")
rgb.save(out / "rgb.tga")
rgb.save(out / "rgb.gif")
for name, sub in (("444", 0), ("422", 1), ("420", 2)):
    rgb.save(out / f"rgb{name}.jpg", quality=90, subsampling=sub)
rgb.save(out / "progressive.jpg", quality=85, progressive=True)
rgb.resize((6016, 4016), Image.Resampling.BICUBIC).save(out / "camera.jpg", quality=92, subsampling=2)  # 24 megapixels
gray.save(out / "gray.jpg", quality=90)
rgb.convert("CMYK").save(out / "cmyk.jpg", quality=90)
for c in ("raw", "tiff_lzw", "tiff_adobe_deflate", "packbits", "jpeg"):
    rgb.save(out / f"rgb_{c}.tif", compression=c)
g16.save(out / "gray16_lzw.tif", compression="tiff_lzw", tiffinfo={317: 2})
flt.save(out / "float_lzw.tif", compression="tiff_lzw", tiffinfo={317: 3})
flt.save(out / "float_deflate.tif", compression="tiff_adobe_deflate", tiffinfo={317: 3})
if features.check("webp"):
    rgb.save(out / "lossy.webp", quality=80)
    rgb.save(out / "lossless.webp", lossless=True)
    rgba.save(out / "alpha.webp", quality=80)
if features.check("jpg_2000"):
    rgb.save(out / "lossless.jp2")
    rgb.save(out / "lossy.j2k", irreversible=True, quality_mode="rates", quality_layers=[12])
if features.check("avif"):
    rgb.save(out / "rgb.avif", quality=80)
frames = [rgb.crop((i * 40, 0, i * 40 + 321, 243)) for i in range(8)]
frames[0].save(out / "moves.webp", save_all=True, append_images=frames[1:], duration=60, quality=80)
frames[0].save(out / "moves.png", save_all=True, append_images=frames[1:], duration=60)

for source, name, *options in (("rgb.png", "lossless.jxl"), ("rgb.png", "lossy.jxl", "--lossy"), ("gray16.png", "gray16.jxl"),
                               ("rgb.png", "rgb.jph"), ("gray16.png", "gray16.jph"), ("rgb.png", "rgb.jls"),
                               ("gray16.png", "gray16.jls"), ("float_lzw.tif", "float.exr")):
    r = subprocess.run([a.cli, "encode", out / source, out / name, *options], capture_output=True, text=True)
    if r.returncode or not (out / name).exists():
        raise SystemExit(f"{name}: {r.stdout}{r.stderr}")
print(f"{len(list(out.iterdir()))} files in {out}")
