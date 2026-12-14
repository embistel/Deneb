"""Builds tile-compressed FITS test files (fpack, .fz) in samples/astro/synth/fz/, each beside its plain twin.

    python tools/make_fpackset.py           about 32 MB
    python tools/make_fpackset.py --big     adds a 9576 x 6388 (61 MP) 16-bit RICE_1 frame for timing, with its twin:
                                            +210 MB

Needs astropy (its CompImageHDU writes the files; make_astroset.py does not use it). Each case is NAME.fits.fz,
written by astropy, and NAME.ref.fits: the image astropy reads back out of the .fz, written uncompressed with the same
BZERO / BSCALE / BLANK / ROWORDER / BAYERPAT. A reader that gets the .fz right decodes both to the same pixels, to the
bit (deneb-cli hash): an error in the dither's random sequence moves a value by less than one quantum, so no
tolerance is allowed. The cases cover RICE_1, GZIP_1, GZIP_2 and NOCOMPRESS on 8-, 16- and 32-bit integers and on
floats (quantized with NO_DITHER, SUBTRACTIVE_DITHER_1 and _2, and lossless), 2-D tiles that do not divide the image,
rows that fall back to GZIP_COMPRESSED_DATA (all NaN, constant), cubes, RGB planes and a Bayer frame. HCOMPRESS_1
and PLIO_1 files have no twin: Deneb reads neither, and says which it met.

fz/INDEX.md lists every file with what it tests.
"""
import argparse
from pathlib import Path

import numpy as np
from astropy.io import fits

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "samples" / "astro" / "synth" / "fz"
INDEX = []  # (file, tests)
W, H = 600, 400  # 64 x 64 tiles leave partial ones on the right (600 = 9 x 64 + 24) and at the top (400 = 6 x 64 + 16)


def sky(seed, h=H, w=W):
    """A sky in 0..1: a gradient, noise, a few hundred stars."""
    rng = np.random.default_rng(seed)
    y, x = np.mgrid[0:h, 0:w]
    img = 0.08 + 0.04 * x / w + 0.02 * y / h + rng.normal(0, 0.006, (h, w))
    for _ in range(max(20, h * w // 1000)):
        cx, cy, a, s = rng.uniform(0, w), rng.uniform(0, h), rng.uniform(0.05, 0.9), rng.uniform(0.7, 2.2)
        x0, x1, y0, y1 = int(max(cx - 8, 0)), int(min(cx + 9, w)), int(max(cy - 8, 0)), int(min(cy + 9, h))
        img[y0:y1, x0:x1] += a * np.exp(-((x[y0:y1, x0:x1] - cx) ** 2 + (y[y0:y1, x0:x1] - cy) ** 2) / (2 * s * s))
    return np.clip(img, 0, 1)


def write(name, data, tests, cards=(), twin=True, **kw):
    """name.fits.fz (data compressed as kw says, the cards in its header) and name.ref.fits (what astropy reads back)."""
    hdr = fits.Header()
    for k, v in cards:
        hdr[k] = v
    fz = OUT / f"{name}.fits.fz"
    fits.HDUList([fits.PrimaryHDU(), fits.CompImageHDU(data, header=hdr, **kw)]).writeto(fz, overwrite=True)
    INDEX.append((fz.name, tests))
    print(f"  {fz.name:40} {fz.stat().st_size / 1e6:7.2f} MB")
    if not twin:
        return
    # The stored values (no scaling) and the cards that give them meaning, as they come out of the .fz.
    with fits.open(fz, do_not_scale_image_data=True) as f:
        back, bh = f[1].data, f[1].header
        ref = fits.PrimaryHDU(np.array(back))
        for k in ("BZERO", "BSCALE", "BLANK", "ROWORDER", "BAYERPAT", "XBAYROFF", "YBAYROFF"):
            if k in bh:
                ref.header[k] = bh[k]
        ref.writeto(OUT / f"{name}.ref.fits", overwrite=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--big", action="store_true", help="also a 61 MP RICE_1 frame (timing)")
    args = ap.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)

    s = sky(1)
    u16 = np.round(s * 60000 + 500).astype(np.uint16)
    i16 = (u16.astype(np.int32) - 30000).astype(np.int16)
    u8 = np.round(s * 250).astype(np.uint8)
    i32 = (s * 4.0e6).astype(np.int32) - 1_000_000
    f32 = (s * 1000 - 80).astype(np.float32)
    f32n = f32.copy()
    f32n[17, 40:90] = np.nan            # NaN pixels in a quantized tile: ZBLANK
    f32n[5, :] = np.nan                 # a row all NaN: cannot be quantized, GZIP_COMPRESSED_DATA
    f32n[9, :] = 123.25                 # a constant row: no noise to quantize on
    f32n[30:40, 100:200] = 0.0          # exact zeros: kept exactly by SUBTRACTIVE_DITHER_2
    f64n = f32n.astype(np.float64) * 1.0001
    i16b = i16.copy()
    i16b[50:60, 50:60] = -32768         # BLANK

    write("rice_u16", u16, "RICE_1, 16-bit unsigned (BZERO 32768), a row per tile", compression_type="RICE_1")
    write("rice_i16_tile64", i16, "RICE_1, signed 16-bit, 64 x 64 tiles (partial at the right and the top)",
          compression_type="RICE_1", tile_shape=(64, 64))
    write("rice_u8", u8, "RICE_1, 8-bit (BYTEPIX 1)", compression_type="RICE_1")
    write("rice_i32", i32, "RICE_1, signed 32-bit (BYTEPIX 4)", compression_type="RICE_1")
    write("rice_i16_blank", i16b, "RICE_1, 16-bit with BLANK -32768 (undefined: NaN)", cards=[("BLANK", -32768)],
          compression_type="RICE_1")
    write("gzip1_i16", i16, "GZIP_1, 16-bit", compression_type="GZIP_1")
    write("gzip1_u8", u8, "GZIP_1, 8-bit", compression_type="GZIP_1")
    write("gzip2_i32_tile64", i32, "GZIP_2 (bytes shuffled), 32-bit, 64 x 64 tiles", compression_type="GZIP_2",
          tile_shape=(64, 64))
    write("gzip2_u16", u16, "GZIP_2, 16-bit unsigned", compression_type="GZIP_2")
    write("nocompress_i16", i16, "NOCOMPRESS: tiles stored as they are", compression_type="NOCOMPRESS")
    write("rice_f32_nodither", f32n, "RICE_1, float quantized, NO_DITHER; NaN, an all-NaN row, a constant row",
          compression_type="RICE_1", quantize_method=-1)
    write("rice_f32_dither1", f32n, "RICE_1, float quantized, SUBTRACTIVE_DITHER_1 (fpack's default)",
          compression_type="RICE_1", quantize_method=1)
    write("rice_f32_dither2", f32n, "RICE_1, float quantized, SUBTRACTIVE_DITHER_2 (zeros kept exact)",
          compression_type="RICE_1", quantize_method=2)
    write("rice_f32_dither1_seed", f32n, "RICE_1, SUBTRACTIVE_DITHER_1 with ZDITHER0 = 9999 (the seed wraps)",
          compression_type="RICE_1", quantize_method=1, dither_seed=9999)
    write("rice_f32_dither1_tile64", f32n, "RICE_1, SUBTRACTIVE_DITHER_1, 64 x 64 tiles",
          compression_type="RICE_1", quantize_method=1, tile_shape=(64, 64))
    write("gzip1_f32_dither1", f32n, "GZIP_1, float quantized, SUBTRACTIVE_DITHER_1", compression_type="GZIP_1",
          quantize_method=1)
    write("gzip2_f64_dither1", f64n, "GZIP_2, double quantized, SUBTRACTIVE_DITHER_1", compression_type="GZIP_2",
          quantize_method=1)
    write("gzip1_f32_lossless", f32n, "GZIP_1, float lossless (quantize_level 0)", compression_type="GZIP_1",
          quantize_level=0.0)
    write("gzip2_f64_lossless", f64n, "GZIP_2, double lossless", compression_type="GZIP_2", quantize_level=0.0)
    cube = np.stack([np.round(sky(10 + k) * 60000).astype(np.int16) - 30000 for k in range(5)]).astype(np.int16)
    write("rice_cube5", cube, "RICE_1, a cube of 5 planes (5 pages), 64 x 64 x 1 tiles", compression_type="RICE_1",
          tile_shape=(1, 64, 64))
    rgb = np.stack([sky(20 + k) * f for k, f in enumerate((1.0, 0.8, 0.6))]).astype(np.float32)
    write("rice_rgb_f32", rgb, "RICE_1, three float planes (R, G, B: one page), SUBTRACTIVE_DITHER_1",
          compression_type="RICE_1", quantize_method=1)
    bayer = np.round(sky(30) * 50000 + 1000).astype(np.uint16)
    bayer[0::2, 0::2] = (bayer[0::2, 0::2] * 1.3).clip(0, 65535).astype(np.uint16)  # R sites brighter
    write("rice_bayer_rggb", bayer, "RICE_1, a Bayer frame: BAYERPAT RGGB, ROWORDER TOP-DOWN (debayered)",
          cards=[("BAYERPAT", "RGGB"), ("ROWORDER", "TOP-DOWN")], compression_type="RICE_1")
    write("hcompress_i16", i16, "HCOMPRESS_1: not read (the error names it)", twin=False, compression_type="HCOMPRESS_1")
    write("plio_i16", np.abs(i16 // 4).astype(np.int16), "PLIO_1: not read (the error names it)", twin=False,
          compression_type="PLIO_1")
    if args.big:
        big = np.round(sky(40, 6388, 9576) * 60000 + 500).astype(np.uint16)
        write("big_rice_u16_61mp", big, "RICE_1, 9576 x 6388 16-bit unsigned (timing)", compression_type="RICE_1")

    lines = ["# Tile-compressed FITS (fpack)", "",
             "Each NAME.fits.fz has a twin NAME.ref.fits (no twin: not read). Both must decode to the same pixels.", "",
             "| File | Tests |", "|---|---|"]
    lines += [f"| `{f}` | {t} |" for f, t in INDEX]
    (OUT / "INDEX.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    total = sum(p.stat().st_size for p in OUT.iterdir())
    print(f"{len(INDEX)} cases, {total / 1e6:.0f} MB; see {OUT / 'INDEX.md'}")


if __name__ == "__main__":
    main()
