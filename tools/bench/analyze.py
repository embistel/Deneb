"""Summaries of bench.py's results, and side-by-side sheets of the captures.

    python analyze.py [viewer ...]
Reads build/astrobench/res/<viewer>/*.json (from run.sh); writes build/astrobench/res/summary.json and
build/astrobench/res/sheets/*.png, one row per file and one column per viewer, to judge the pictures by eye.
"""
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

res = Path(__file__).resolve().parents[2] / "build" / "astrobench" / "res"
viewers = sys.argv[1:] or ["deneb", "tenmon", "astroviewer"]
viewers = [v for v in viewers if (res / v).is_dir()]


def med(xs):
    xs = [x for x in xs if x is not None]
    return round(float(np.median(xs)), 3) if xs else None


summary = {}
for v in viewers:
    d = res / v
    out = {}
    for f in sorted(d.glob("open_*.json")):
        runs = json.loads(f.read_text())
        row = {"settled_s": med([r["settled_s"] for r in runs]), "window_s": med([r["window_s"] for r in runs]),
               "runs": [r["settled_s"] for r in runs], "peak_ws_mb": max((r["peak_ws_mb"] or 0) for r in runs)}
        if any("debayer_click_s" in r for r in runs):
            row["debayer_click_s"] = med([r.get("debayer_click_s") for r in runs])
            row["debayer_on"] = all(r.get("debayer_on") for r in runs)
        out[f.stem] = row
    for f in sorted(d.glob("nav_*.json")):
        r = json.loads(f.read_text())
        steps = r["steps"]
        out[f.stem] = {"median_s": r.get("median_s"), "p95_s": r.get("p95_s"), "max_s": max([s for s in steps if s is not None], default=None),
                       "n": len(steps), "failed": sum(s is None for s in steps), "peak_ws_mb": r.get("peak_ws_mb"),
                       "last_title": (r.get("titles") or [""])[-1]}
        if "debayer_on" in r:
            out[f.stem]["debayer_on"] = r["debayer_on"]
    for f in sorted(d.glob("burst*.json")):
        r = json.loads(f.read_text())
        out[f.stem] = {"bursts": r["bursts"], "peak_ws_mb": r.get("peak_ws_mb")}
    summary[v] = out
(res / "summary.json").write_text(json.dumps(summary, indent=1))
print(json.dumps(summary, indent=1)[:6000])

# Sheets: one row per file, one column per viewer (the window capture, scaled).
sheets = res / "sheets"
sheets.mkdir(exist_ok=True)
try:
    font = ImageFont.truetype("arial.ttf", 18)
except OSError:
    font = ImageFont.load_default()
CW, CH = 600, 367
# The image area of each viewer's window at the bench size (1800 x 1100): nothing of the desktop around it.
CROP = {"deneb": (0, 44, 1720, 1064), "tenmon": (444, 186, 1760, 1026), "astroviewer": (10, 95, 1330, 830)}
for group in ("shots_plain", "shots_bayer"):
    names = []
    for v in viewers:
        for p in sorted((res / v / group).glob("*.png")):
            if p.name not in names:
                names.append(p.name)
    times = {v: json.loads((res / v / group / "times.json").read_text()) if (res / v / group / "times.json").exists() else {} for v in viewers}
    per = 6
    for k in range(0, len(names), per):
        chunk = names[k:k + per]
        sheet = Image.new("RGB", (CW * len(viewers), (CH + 26) * len(chunk)), (40, 40, 40))
        dr = ImageDraw.Draw(sheet)
        for i, n in enumerate(chunk):
            for j, v in enumerate(viewers):
                p = res / v / group / n
                x, y = j * CW, i * (CH + 26)
                t = times[v].get(n[:-4])
                if isinstance(t, dict):
                    t = t.get("s")
                dr.text((x + 6, y + 3), f"{v}: {n[:-4][:52]}  {'' if t is None else f'{t:.2f}s'}", fill=(255, 255, 0), font=font)
                if p.exists():
                    sheet.paste(Image.open(p).convert("RGB").crop(CROP[v]).resize((CW, CH), Image.LANCZOS), (x, y + 26))
                else:
                    dr.text((x + 20, y + 120), "(no capture)", fill=(255, 80, 80), font=font)
        sheet.save(sheets / f"{group}_{k // per + 1:02d}.png")
print("sheets in", sheets)
