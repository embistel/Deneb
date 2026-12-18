"""Benchmark chart (README, docs/performance.md) and tables (docs/performance.md) from tools/viewbench.py results.

    python tools/make_benchchart.py

Reads the viewer comparison on the Core i9-14900HX laptop (18 December 2026, Deneb 1.6.10 as installed against 13
other viewers, every one of them in the same session): build/bench/results/open_laptop.csv (JPEG, 5 runs),
jxl_laptop.csv (JPEG XL, 5 runs; ImageGlass from jxl_laptop_ig.csv, measured again on 19 December), giga_laptop.csv
(the 1.3-gigapixel JPEG, 3 runs) and mem_giga_laptop.csv (tools/viewmem.py on that file, 3 runs). Writes
docs/images/bench-jpeg-laptop-{light,dark}.svg and prints the Markdown tables. Medians of launch -> image visible, in ms.

docs/images/bench-jpeg-xeon-{light,dark}.svg, the earlier comparison on the dual Xeon E5-2698 v3 / RTX 3090 (Deneb 1.6.1),
were made by this script's version before 18 December 2026 and are kept as they are.
"""
import csv
import os
import statistics

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RES = os.path.join(ROOT, "build", "bench", "results")
OUT = os.path.join(ROOT, "docs", "images")

DENEB = "Deneb"  # the Deneb row, drawn in the accent colour
NAMES = {
    "Deneb": "Deneb 1.6.10",
    "JPEGView": "JPEGView 1.3.46",
    "HoneyView": "HoneyView 5.53",
    "IrfanView": "IrfanView 4.76",
    "QuickView": "QuickView 6.59",
    "Glide": "Glide 5.2.10",
    "Glide-boost": "Glide (Speed Boost)",
    "Imagine": "Imagine 2.8.3",
    "FastStone": "FastStone 8.5",
    "XnViewMP": "XnView MP 1.12.4",
    "qView": "qView 7.1",
    "nomacs": "nomacs 3.22.5",
    "ImageGlass": "ImageGlass 10.0.6",
    "PhotoViewer": "Windows Photo Viewer",
}
NAMES_KO = dict(NAMES, HoneyView="꿀뷰(HoneyView) 5.53", PhotoViewer="Windows 사진 뷰어")
FILES = ["web_2mp.jpg", "photo_12mp.jpg", "photo_20mp.jpg", "photo_45mp.jpg", "photo_45mp_prog.jpg",
         "photo_20mp_444.jpg", "photo_20mp_rot6.jpg", "photo_45mp_thumb.jpg"]
PANELS = [("web_2mp.jpg", "2 MP (1920×1080)"), ("photo_20mp.jpg", "20 MP (6000×3375)"),
          ("photo_45mp.jpg", "45 MP (8256×5504)")]
JXL = ["jxl_2mp.jxl", "jxl_20mp.jxl", "jxl_45mp.jxl", "jxl_100mp.jxl", "jxl_ll_20mp.jxl", "jxl_ll_100mp.jxl"]


def medians(name):
    """{(viewer, file name): median visible_ms over the runs that showed the image, or None}"""
    runs = {}
    for r in csv.DictReader(open(os.path.join(RES, name))):
        key = (r["viewer"], os.path.basename(r["file"].replace("\\", "/")))
        runs.setdefault(key, [])
        if float(r["visible_ms"]) >= 0:
            runs[key].append(float(r["visible_ms"]))
    return {k: statistics.median(v) if v else None for k, v in runs.items()}


med = medians("open_laptop.csv")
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
    scale_max = 600.0
    plot_w = panel_w - 48
    H = top + row * len(order) + 66
    font = "font-family=\"Segoe UI, -apple-system, Helvetica, Arial, sans-serif\""
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}" {font}>']
    o.append(f'<title>JPEG open time by image viewer: launch to image on screen, median ms</title>')
    o.append(f'<text x="0" y="22" font-size="17" font-weight="600" fill="{t["ink"]}">Launch → JPEG on screen (ms, lower is better)</text>')
    o.append(f'<text x="0" y="44" font-size="12.5" fill="{t["ink2"]}">Median of 5 launches, timed from the screen (DXGI Desktop Duplication, 60 Hz). '
             f'Core i9-14900HX laptop, RTX 4060, Windows 11, warm file cache, default settings.</text>')
    for i, v in enumerate(order):
        y = top + i * row
        weight = "600" if v == DENEB else "400"
        o.append(f'<text x="{label_w - 12}" y="{y + bh / 2 + 4.5:.1f}" font-size="13" font-weight="{weight}" text-anchor="end" fill="{t["ink"]}">{NAMES[v]}</text>')
    for p, (f, title) in enumerate(PANELS):
        x0 = label_w + p * (panel_w + gap)
        o.append(f'<text x="{x0}" y="{top - 14}" font-size="13" font-weight="600" fill="{t["ink"]}">{title}</text>')
        y_end = top + row * len(order) - (row - bh)
        for ms in (200, 400, 600):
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
             f'background process. Every other viewer, Glide 5.2.10 included, was started fresh for each launch.</text>')
    o.append("</svg>")
    return "\n".join(o)


os.makedirs(OUT, exist_ok=True)
for theme in THEMES:
    with open(os.path.join(OUT, f"bench-jpeg-laptop-{theme}.svg"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write(svg(theme) + "\n")


def table(head, viewers, names, cells):
    print("| " + " | ".join(head) + " |")
    print("|" + "---|" * len(head))
    for v in viewers:
        row = cells(v)
        name = names[v]
        if v == DENEB:
            name, row = f"**{name}**", [f"**{c}**" for c in row]
        print("| " + " | ".join([name] + row) + " |")


def ms(x):
    return f"{x:.0f}" if x is not None else "–"


def ratios(m, files, viewers):
    """How much sooner Deneb shows each file than the fastest other viewer."""
    rs = [min(m[v, f] for v in viewers if v != DENEB and m.get((v, f)) is not None) / m[DENEB, f] for f in files]
    return f"{min(rs):.2f}-{max(rs):.2f}x  ({', '.join(f'{r:.2f}' for r in rs)})"


for lang, names, head in (
        ("en", NAMES, ["Viewer", "2 MP", "12 MP", "20 MP", "45 MP", "45 MP progressive", "20 MP 4:4:4", "20 MP EXIF rotated", "45 MP EXIF thumbnail"]),
        ("ko", NAMES_KO, ["뷰어", "2 MP", "12 MP", "20 MP", "45 MP", "45 MP progressive", "20 MP 4:4:4", "20 MP EXIF 회전", "45 MP EXIF 썸네일"])):
    print(f"\n[JPEG, {lang}]")
    table(head, order, names, lambda v: [ms(med[v, f]) for f in FILES])
print("\nJPEG, next fastest / Deneb:", ratios(med, FILES, NAMES))

jxl = medians("jxl_laptop.csv")
# ImageGlass, measured again on 19 December 2026 with its thumbnail cache emptied before each run (jxl_laptop_ig.csv,
# beside Deneb 1.6.11): on 18 December its cached preview, shown while it decodes, had passed for the image in 1 to 3 of
# the 5 runs of every file.
jxl.update({k: v for k, v in medians("jxl_laptop_ig.csv").items() if k[0] == "ImageGlass"})
jxl_viewers = sorted({v for v, _ in jxl}, key=lambda v: jxl[v, "jxl_100mp.jxl"])
for lang, names, head in (
        ("en", NAMES, ["Viewer", "2 MP", "20 MP", "45 MP", "100 MP", "20 MP lossless", "100 MP lossless"]),
        ("ko", NAMES_KO, ["뷰어", "2 MP", "20 MP", "45 MP", "100 MP", "20 MP 무손실", "100 MP 무손실"])):
    print(f"\n[JPEG XL, {lang}]")
    table(head, jxl_viewers, names, lambda v: [ms(jxl[v, f]) for f in JXL])
print("\nJPEG XL, next fastest / Deneb:", ratios(jxl, JXL, jxl_viewers))

giga = medians("giga_laptop.csv")
mem = {}
for r in csv.DictReader(open(os.path.join(RES, "mem_giga_laptop.csv"))):
    mem.setdefault(r["viewer"], []).append(r)


def mem_med(v, col):
    xs = [float(r[col]) for r in mem.get(v, []) if float(r[col]) >= 0]
    return f"{statistics.median(xs):.0f}" if xs else "–"


g_file = "carina_1300mp_mark.jpg"
g_viewers = sorted({v for v, _ in giga}, key=lambda v: (giga[v, g_file] is None, giga[v, g_file] or 0))
for lang, names, head in (
        ("en", NAMES, ["Viewer", "On screen (s)", "Peak RAM (MB)", "RAM once shown (MB)", "GPU, dedicated (MB)", "GPU, shared (MB)"]),
        ("ko", NAMES_KO, ["뷰어", "화면 표시 (초)", "최대 RAM (MB)", "표시 후 RAM (MB)", "GPU 전용 (MB)", "GPU 공유 (MB)"])):
    print(f"\n[1.3 GP, {lang}]")
    table(head, g_viewers, names, lambda v: [f"{giga[v, g_file] / 1000:.2f}" if giga[v, g_file] is not None else "–"]
          + [mem_med(v, c) for c in ("peak_private_mb", "private_mb", "gpu_dedicated_mb", "gpu_shared_mb")])
print("\n1.3 GP, next fastest / Deneb:", ratios(giga, [g_file], g_viewers))
