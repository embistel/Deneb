"""The 61 MP frames of the open benchmark (9576 x 6388, the IMX455's size): a sky with a gradient and noise.

    python make_big.py [out dir]        default build/astrobench/big; about 1.1 GB

u16_61mp.fits (16-bit, 122 MB), f32_61mp.fits (32-bit float, 245 MB), rgb_f32_61mp.fits (three float planes,
734 MB). Plain headers (no ROWORDER, no stars): they measure reading and stretching size, not drawing.
Needs astropy.
"""
import sys
from pathlib import Path

import numpy as np
from astropy.io import fits

out = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[2] / "build" / "astrobench" / "big"
out.mkdir(parents=True, exist_ok=True)
h, w = 6388, 9576
rng = np.random.default_rng(1)
yy = np.linspace(0, 1, h, dtype=np.float32)[:, None]
sky = 1200 + 300 * yy + rng.normal(0, 40, (h, w)).astype(np.float32)
fits.PrimaryHDU(np.clip(sky, 0, 65535).astype(np.uint16)).writeto(out / "u16_61mp.fits", overwrite=True)
fits.PrimaryHDU(sky.astype(np.float32)).writeto(out / "f32_61mp.fits", overwrite=True)
fits.PrimaryHDU(np.stack([sky, sky * 1.1, sky * 0.9]).astype(np.float32)).writeto(out / "rgb_f32_61mp.fits", overwrite=True)
for p in sorted(out.glob("*_61mp.fits")):
    print(p.name, round(p.stat().st_size / 2**20), "MB")
