"""Benchmark chart (README, docs/performance.md) and tables (docs/performance.md) from tools/viewbench.py results.

    python tools/make_benchchart.py

Reads build/bench/results/open.csv (all viewers), open_161_20261215.csv (Deneb 1.6.1 as installed, viewer
"Deneb-1.6.1", with JPEGView measured again beside it), open_irfan.csv (IrfanView), open_quickview.csv (QuickView),
open_glide.csv (Glide, cold start) and open_glide_boost.csv (Glide with Speed Boost: its resident process
opens the file), the last four measured later. Writes docs/images/bench-jpeg-{light,dark}.svg and prints the
Markdown tables. Medians of launch -> image visible, in ms.
"""
import csv
import os
import statistics

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RES = os.path.join(ROOT, "build", "bench", "results")
OUT = os.path.join(ROOT, "docs", "images")

DENEB = "Deneb-1.6.1"  # the Deneb row, drawn in the accent colour
NAMES = {
    "Deneb-1.6.1": "Deneb 1.6.1",  # measured in open_161_20261215.csv
    "JPEGView": "JPEGView 1.3.46",
    "HoneyView": "HoneyView 5.53",
    "IrfanView": "IrfanView 4.76",
    "QuickView": "QuickView 6.59",
    "Glide": "Glide 5.2.9",
    "Glide-boost": "Glide (Speed Boost)",
    "Imagine": "Imagine 2.6.5",
    "FastStone": "FastStone 8.0",
    "XnViewMP": "XnView MP 1.12.3",
    "qView": "qView 7.1",
    "nomacs": "nomacs 3.22.5",
    "ImageGlass": "ImageGlass 10.0.6",
    "PhotoViewer": "Windows Photo Viewer",
}
FILES = ["web_2mp.jpg", "photo_12mp.jpg", "photo_20mp.jpg", "photo_45mp.jpg", "photo_45mp_prog.jpg",
         "photo_20mp_444.jpg", "photo_20mp_rot6.jpg", "photo_45mp_thumb.jpg"]
PANELS = [("web_2mp.jpg", "2 MP (1920×1080)"), ("photo_20mp.jpg", "20 MP (6000×3375)"),
          ("photo_45mp.jpg", "45 MP (8256×5504)")]

rows = [r for r in csv.DictReader(open(os.path.join(RES, "open.csv"))) if r["viewer"] != "Deneb"]
rows += [r for r in csv.DictReader(open(os.path.join(RES, "open_161_20261215.csv"))) if r["viewer"] == DENEB]
rows += [r for r in csv.DictReader(open(os.path.join(RES, "open_irfan.csv"))) if r["viewer"] == "IrfanView"]
rows += [r for r in csv.DictReader(open(os.path.join(RES, "open_quickview.csv"))) if r["viewer"] == "QuickView"]
rows += [r for r in csv.DictReader(open(os.path.join(RES, "open_glide.csv"))) if r["viewer"] == "Glide"]
rows += [r for r in csv.DictReader(open(os.path.join(RES, "open_glide_boost.csv"))) if r["viewer"] == "Glide-boost"]
med = {}
for v in NAMES:
    for f in FILES:
        xs = [float(r["visible_ms"]) for r in rows if r["viewer"] == v and r["file"] == f and float(r["visible_ms"]) >= 0]
        med[v, f] = statistics.median(xs) if xs else None
order = sorted(NAMES, key=lambda v: med[v, "photo_20mp.jpg"])

THEMES = {
    "light": dict(ink="#191919", ink2="#666666", grid="#e7e7e7", axis="#c2c2c2", accent="#257de0", other="#8e8e8e"),
    "dark": dict(ink="#efefef", ink2="#9c9c9c", grid="#30363d", axis="#484f58", accent="#338ced", other="#6e7681"),
}


def bar(x, y, w, h, r, fill):
    """Horizontal bar, square at the baseline (left), 4px rounded data end (right)."""
    r = min(r, w / 2, h / 2)
    return (f'<path d="M{x:.1f},{y:.1f} h{w - r:.1f} a{r},{r} 0 0 1 {r},{r} v{h - 2 * r:.1f} a{r},{r} 0 0 1 {-r},{r} '
            f'h{-(w - r):.1f} z" fill="{fill}"/>')


def svg(theme):
    t = THEMES[theme]
    W, label_w, gap, top, row, bh = 1000, 168, 26, 78, 27, 16
    panel_w = (W - label_w - 2 * gap - 8) / 3
    scale_max = 3000.0
    plot_w = panel_w - 48
    H = top + row * len(order) + 66
    font = "font-family=\"Segoe UI, -apple-system, Helvetica, Arial, sans-serif\""
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}" {font}>']
    o.append(f'<title>JPEG open time by image viewer: launch to image on screen, median ms</title>')
    o.append(f'<text x="0" y="22" font-size="17" font-weight="600" fill="{t["ink"]}">Launch → JPEG on screen (ms, lower is better)</text>')
    o.append(f'<text x="0" y="44" font-size="12.5" fill="{t["ink2"]}">Median of 5–9 launches, timed from the screen (DXGI Desktop Duplication, 30 Hz). '
             f'Xeon E5-2698 v3, RTX 3090, Windows 10, warm file cache, default settings.</text>')
    for i, v in enumerate(order):
        y = top + i * row
        weight = "600" if v == DENEB else "400"
        o.append(f'<text x="{label_w - 12}" y="{y + bh / 2 + 4.5:.1f}" font-size="13" font-weight="{weight}" text-anchor="end" fill="{t["ink"]}">{NAMES[v]}</text>')
    for p, (f, title) in enumerate(PANELS):
        x0 = label_w + p * (panel_w + gap)
        o.append(f'<text x="{x0}" y="{top - 14}" font-size="13" font-weight="600" fill="{t["ink"]}">{title}</text>')
        y_end = top + row * len(order) - (row - bh)
        for ms in (1000, 2000, 3000):
            gx = x0 + plot_w * ms / scale_max
            o.append(f'<line x1="{gx:.1f}" y1="{top - 4}" x2="{gx:.1f}" y2="{y_end + 4}" stroke="{t["grid"]}" stroke-width="1"/>')
            o.append(f'<text x="{gx:.1f}" y="{y_end + 20}" font-size="11.5" text-anchor="middle" fill="{t["ink2"]}">{ms}</text>')
        o.append(f'<line x1="{x0}" y1="{top - 4}" x2="{x0}" y2="{y_end + 4}" stroke="{t["axis"]}" stroke-width="1"/>')
        o.append(f'<text x="{x0}" y="{y_end + 20}" font-size="11.5" text-anchor="middle" fill="{t["ink2"]}">0</text>')
        for i, v in enumerate(order):
            ms = med[v, f]
            y = top + i * row
            w = max(2.0, plot_w * ms / scale_max)
            o.append(bar(x0 + 0.5, y, w, bh, 4, t["accent"] if v == DENEB else t["other"]))
            weight = "600" if v == DENEB else "400"
            o.append(f'<text x="{x0 + w + 6:.1f}" y="{y + bh / 2 + 4.5:.1f}" font-size="12" font-weight="{weight}" fill="{t["ink"]}">{ms:.0f}</text>')
    o.append(f'<text x="0" y="{H - 6}" font-size="12" fill="{t["ink2"]}">Glide (Speed Boost): opened by Glide\'s resident '
             f'background process. Every other viewer, Glide 5.2.9 included, was started fresh for each launch.</text>')
    o.append("</svg>")
    return "\n".join(o)


os.makedirs(OUT, exist_ok=True)
for theme in THEMES:
    with open(os.path.join(OUT, f"bench-jpeg-{theme}.svg"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write(svg(theme) + "\n")

cols = ["web_2mp.jpg", "photo_12mp.jpg", "photo_20mp.jpg", "photo_45mp.jpg", "photo_45mp_prog.jpg",
        "photo_20mp_444.jpg", "photo_20mp_rot6.jpg", "photo_45mp_thumb.jpg"]
for lang, head in (("ko", ["뷰어", "2 MP", "12 MP", "20 MP", "45 MP", "45 MP progressive", "20 MP 4:4:4", "20 MP EXIF 회전", "45 MP EXIF 썸네일"]),
                   ("en", ["Viewer", "2 MP", "12 MP", "20 MP", "45 MP", "45 MP progressive", "20 MP 4:4:4", "20 MP EXIF rotated", "45 MP EXIF thumbnail"])):
    print(f"\n[{lang}]")
    print("| " + " | ".join(head) + " |")
    print("|" + "---|" * len(head))
    for v in order:
        cells = [f"{med[v, f]:.0f}" if med[v, f] is not None else "–" for f in cols]
        name = NAMES[v]
        if v == DENEB:
            name, cells = f"**{name}**", [f"**{c}**" for c in cells]
        print("| " + " | ".join([name] + cells) + " |")

# How much faster Deneb is than the fastest other viewer, per file.
ratios = [min(med[v, f] for v in NAMES if v != DENEB) / med[DENEB, f] for f in cols]
print()
print(f"next fastest / Deneb: {min(ratios):.2f}-{max(ratios):.2f}x  ({', '.join(f'{r:.2f}' for r in ratios)})")
