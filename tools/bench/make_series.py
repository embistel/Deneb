"""Night series for the navigation benchmark: N frames of one star field, dithered, with noise and a sky gradient,
one frame clouded (brighter sky, fainter stars). 16-bit unsigned FITS (BZERO 32768), ROWORDER TOP-DOWN.

    python make_series.py <out dir> <mono|osc> [n] [width] [height]

osc: a Bayer RGGB mosaic (BAYERPAT RGGB), sensor sensitivities R 0.62, G 1, B 0.78.
"""
import sys
from pathlib import Path

import numpy as np

out, kind = Path(sys.argv[1]), sys.argv[2]
n = int(sys.argv[3]) if len(sys.argv) > 3 else 20
W = int(sys.argv[4]) if len(sys.argv) > 4 else 6248
H = int(sys.argv[5]) if len(sys.argv) > 5 else 4176
out.mkdir(parents=True, exist_ok=True)
rng = np.random.default_rng(316)

# The field: star positions and fluxes (power law), a little wider than the frame for the dither.
NS = 4000
sx = rng.uniform(-60, W + 60, NS)
sy = rng.uniform(-60, H + 60, NS)
flux = 6000 * (rng.pareto(1.3, NS) + 1)
flux = np.minimum(flux, 3000000)
col = rng.normal(0, 0.25, NS)  # star colour: <0 bluer, >0 redder
yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
grad = (xx / W * 0.35 + yy / H * 0.15).astype(np.float32)
if kind == "osc":
    site = np.empty((H, W), np.int8)
    site[0::2, 0::2], site[0::2, 1::2], site[1::2, 0::2], site[1::2, 1::2] = 0, 1, 1, 2  # RGGB
    sens = np.array([0.62, 1.0, 0.78], np.float32)

R = 7
ky, kx = np.mgrid[-R:R + 1, -R:R + 1].astype(np.float32)


def header(cards):
    s = ""
    for k, v in cards:
        if isinstance(v, str):
            s += f"{k:<8}= {repr(v).replace(chr(34), chr(39)):<20}".ljust(80)[:80]
        elif isinstance(v, bool):
            s += f"{k:<8}= {'T' if v else 'F':>20}".ljust(80)
        else:
            s += f"{k:<8}= {v:>20}".ljust(80)
    s += "END".ljust(80)
    s += " " * ((2880 - len(s) % 2880) % 2880)
    return s.encode("ascii")


for i in range(n):
    cloud = i == 6
    dx, dy = rng.uniform(-20, 20, 2)
    sky = 1000 * (1 + grad) * (2.2 if cloud else 1.0)
    img = np.zeros((H, W), np.float32)
    sigma = rng.uniform(1.4, 1.9)
    psf = np.exp(-(kx ** 2 + ky ** 2) / (2 * sigma ** 2))
    psf /= psf.sum()
    for x, y, f, c in zip(sx + dx, sy + dy, flux * (0.45 if cloud else 1.0), col):
        ix, iy = int(round(x)), int(round(y))
        if ix < R or iy < R or ix >= W - R or iy >= H - R:
            continue
        stamp = f * psf
        if kind == "osc":
            w3 = np.array([1 + c, 1, 1 - c], np.float32).clip(0.2)
            s = site[iy - R:iy + R + 1, ix - R:ix + R + 1]
            stamp = stamp * w3[s] * sens[s]
        img[iy - R:iy + R + 1, ix - R:ix + R + 1] += stamp
    if kind == "osc":
        img += sky * sens[site]
    else:
        img += sky
    img += 520  # bias
    img = rng.poisson(np.maximum(img, 0)).astype(np.float32) + rng.normal(0, 8, (H, W)).astype(np.float32)
    data = np.clip(img, 0, 65535).astype(np.uint16)
    cards = [("SIMPLE", True), ("BITPIX", 16), ("NAXIS", 2), ("NAXIS1", W), ("NAXIS2", H),
             ("BZERO", 32768), ("BSCALE", 1), ("ROWORDER", "TOP-DOWN"), ("EXPTIME", 120.0),
             ("IMAGETYP", "Light Frame"), ("OBJECT", "BenchField")]
    if kind == "osc":
        cards += [("BAYERPAT", "RGGB"), ("XBAYROFF", 0), ("YBAYROFF", 0)]
    raw = (data.astype(np.int32) - 32768).astype(">i2").tobytes()
    pad = (2880 - len(raw) % 2880) % 2880
    name = out / f"{kind}_{i + 1:03d}.fits"
    name.write_bytes(header(cards) + raw + b"\0" * pad)
    print(name.name, "cloud" if cloud else "", flush=True)
