"""The open sequence of one viewer and file: the whole window, captured for 2 s from launch, one PNG per change.

    python probe_open.py <viewer> <file> [out dir]

Writes <out dir>/<NN>_<seconds>.png (default build/astrobench/res/probe_tl/<file name>/): the first is the first
picture, the last the final one. export_dash.py reads Deneb's from there (first picture against final picture).
Leave the PC alone meanwhile, as for bench.py.
"""
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bench  # noqa: E402
import mss  # noqa: E402
import numpy as np  # noqa: E402
from PIL import Image  # noqa: E402

name, file = sys.argv[1], sys.argv[2]
out = Path(sys.argv[3]) if len(sys.argv) > 3 else bench.WORK / "res" / "probe_tl" / Path(file).name
out.mkdir(parents=True, exist_ok=True)


def one():
    with mss.MSS() as sct:
        region = {"left": bench.WX, "top": bench.WY, "width": bench.WW, "height": bench.WH}
        proc, h, t0, tw = bench.launch(name, file)
        frames = []
        while time.perf_counter() - t0 < 2.0:
            now = time.perf_counter()
            frames.append((now - t0, np.asarray(sct.grab(region))[:, :, 2::-1][::2, ::2].astype(np.int16)))
        bench.close(proc, h)
    prev = None
    k = 0
    for t, f in frames:
        if prev is None or bench.moved(f, prev):
            d = None if prev is None else round(float(np.abs(f - prev).mean()), 2)
            print(f"{t:.3f}s change {d}")
            Image.fromarray(np.ascontiguousarray(f.astype(np.uint8))).save(out / f"{k:02d}_{t:.3f}.png")
            k += 1
        prev = f
    print("window at", round(tw, 3), "captures", len(frames))


bench.attempt(one)
