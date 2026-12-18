"""SVG test set for tools/svgbench.cpp: light and heavy documents of the kinds a viewer meets.

    python tools/make_svgset.py [outdir]        (default build/svgspike/corpus)

Deterministic (fixed seeds). The two SVGs of this repository are copied in as the light cases.
  icon.svg            res/sw_deneb.svg: 16 paths, crisp edges
  chart_text.svg      docs/images/bench-jpeg-xeon-dark.svg: a chart with 74 <text> elements
  mpl_plot.svg        a 2x2 matplotlib figure, text as paths, an embedded base64 PNG (<image>)
  mpl_plot_text.svg   the same with real <text> elements
  mpl_scatter100k.svg 100,000 markers as <use> elements under a clip path
  map_polys.svg       20,000 filled and stroked polygons, about 700,000 vertices (map / CAD like)
  gradients_300.svg   300 large translucent Bezier blobs filled with gradients (fill-rate bound)
  gradients_3000.svg  3,000 of them
  text_heavy.svg      2,000 lines of text in three fonts (Latin and Korean)
  clip_mask.svg       groups under clip paths, masks and group opacity (offscreen layers)
"""
import math
import os
import shutil
import sys

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build", "svgspike", "corpus")
os.makedirs(OUT, exist_ok=True)


def write(name, parts):
    path = os.path.join(OUT, name)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("".join(parts))
    print(f"{name}\t{os.path.getsize(path) / 1024:.0f} KB")


def color(rng):
    return "#%02x%02x%02x" % tuple(int(v) for v in rng.integers(30, 230, 3))


# ---- the repository's own
shutil.copyfile(os.path.join(ROOT, "res", "sw_deneb.svg"), os.path.join(OUT, "icon.svg"))
shutil.copyfile(os.path.join(ROOT, "docs", "images", "bench-jpeg-xeon-dark.svg"), os.path.join(OUT, "chart_text.svg"))
print("icon.svg, chart_text.svg copied")

# ---- matplotlib figures
import matplotlib

matplotlib.use("svg")
import matplotlib.pyplot as plt


def figure(name, fonttype):
    plt.rcParams["svg.fonttype"] = fonttype
    plt.rcParams["svg.hashsalt"] = "deneb"
    rng = np.random.default_rng(1)
    fig, ax = plt.subplots(2, 2, figsize=(12, 8))
    x = np.linspace(0, 20, 2000)
    for k in range(10):
        ax[0, 0].plot(x, np.sin(x * (1 + k / 7)) * np.exp(-x / (6 + k)) + rng.normal(0, 0.02, x.size), lw=0.8, label=f"series {k}")
    ax[0, 0].legend(fontsize=7, ncol=2)
    ax[0, 0].set_title("Damped oscillations")
    ax[0, 1].scatter(rng.normal(0, 1, 5000), rng.normal(0, 1, 5000), s=6, alpha=0.4, c=rng.random(5000), cmap="viridis")
    ax[0, 1].set_title("5,000 points")
    ax[1, 0].hist(rng.gamma(2, 2, 20000), bins=120, color="#257de0")
    ax[1, 0].set_xlabel("value")
    ax[1, 0].set_ylabel("count")
    ax[1, 1].imshow(rng.random((64, 64)), cmap="inferno", interpolation="nearest")
    ax[1, 1].set_title("64 x 64 image")
    fig.tight_layout()
    fig.savefig(os.path.join(OUT, name), metadata={"Date": None})
    plt.close(fig)
    print(f"{name}\t{os.path.getsize(os.path.join(OUT, name)) / 1024:.0f} KB")


figure("mpl_plot.svg", "path")
figure("mpl_plot_text.svg", "none")

plt.rcParams["svg.fonttype"] = "path"
rng = np.random.default_rng(2)
fig, ax = plt.subplots(figsize=(12, 8))
ax.scatter(rng.normal(0, 1, 100000), rng.normal(0, 1, 100000), s=4, alpha=0.5, c=rng.random(100000), cmap="plasma")
ax.set_title("100,000 points")
fig.savefig(os.path.join(OUT, "mpl_scatter100k.svg"), metadata={"Date": None})
plt.close(fig)
print(f"mpl_scatter100k.svg\t{os.path.getsize(os.path.join(OUT, 'mpl_scatter100k.svg')) / 1024:.0f} KB")

# ---- map-like: 200 x 100 cells, a jittered polygon in each
rng = np.random.default_rng(3)
W, H = 4000, 2000
parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}">\n',
         f'<rect width="{W}" height="{H}" fill="#dfe9f2"/>\n<g stroke="#333" stroke-width="0.3" stroke-linejoin="round">\n']
vertices = 0
for cy in range(100):
    for cx in range(200):
        n = int(rng.integers(24, 48))
        a = np.sort(rng.random(n)) * 2 * math.pi
        r = 12 * (0.6 + 0.5 * rng.random(n))
        px = (cx + 0.5) * 20 + r * np.cos(a)
        py = (cy + 0.5) * 20 + r * np.sin(a)
        d = "M" + "L".join(f"{u:.1f},{v:.1f}" for u, v in zip(px, py)) + "Z"
        parts.append(f'<path d="{d}" fill="{color(rng)}"/>\n')
        vertices += n
parts.append("</g>\n</svg>\n")
write("map_polys.svg", parts)
print(f"  map_polys: 20000 paths, {vertices} vertices")


# ---- large translucent blobs with gradients
def blobs(name, count, seed):
    rng = np.random.default_rng(seed)
    W, H = 4000, 2250
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}">\n<defs>\n']
    for g in range(64):
        stops = "".join(f'<stop offset="{o}" stop-color="{color(rng)}"/>' for o in (0, 0.5, 1))
        if g % 2:
            parts.append(f'<radialGradient id="g{g}" cx="0.5" cy="0.5" r="0.6">{stops}</radialGradient>\n')
        else:
            parts.append(f'<linearGradient id="g{g}" x1="0" y1="0" x2="1" y2="1">{stops}</linearGradient>\n')
    parts.append(f'</defs>\n<rect width="{W}" height="{H}" fill="#101418"/>\n')
    for i in range(count):
        cx, cy = rng.random() * W, rng.random() * H
        n = int(rng.integers(5, 9))
        base = 50 + 350 * rng.random()
        ang = np.arange(n) * 2 * math.pi / n + rng.random()
        rad = base * (0.7 + 0.6 * rng.random(n))
        px, py = cx + rad * np.cos(ang), cy + rad * np.sin(ang)
        # a smooth closed curve through the points (Catmull-Rom as cubic Beziers)
        d = [f"M{px[0]:.1f},{py[0]:.1f}"]
        for k in range(n):
            p0, p1, p2, p3 = (k - 1) % n, k, (k + 1) % n, (k + 2) % n
            c1x, c1y = px[p1] + (px[p2] - px[p0]) / 6, py[p1] + (py[p2] - py[p0]) / 6
            c2x, c2y = px[p2] - (px[p3] - px[p1]) / 6, py[p2] - (py[p3] - py[p1]) / 6
            d.append(f"C{c1x:.1f},{c1y:.1f} {c2x:.1f},{c2y:.1f} {px[p2]:.1f},{py[p2]:.1f}")
        parts.append(f'<path d="{"".join(d)}Z" fill="url(#g{i % 64})" fill-opacity="0.6"/>\n')
    parts.append("</svg>\n")
    write(name, parts)


blobs("gradients_300.svg", 300, 4)
blobs("gradients_3000.svg", 3000, 5)

# ---- text
rng = np.random.default_rng(6)
W, H = 2400, 3200
latin = "The quick brown fox jumps over the lazy dog 0123456789"
korean = "다람쥐 헌 쳇바퀴에 타고파 키스의 고유조건은 입술끼리 만나야"
fonts = ["Segoe UI", "Malgun Gothic", "Consolas"]
parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}">\n',
         f'<rect width="{W}" height="{H}" fill="#ffffff"/>\n']
y = 0.0
for i in range(2000):
    size = float(rng.integers(8, 25))
    y += size * 1.25
    if y > H - 10:
        y = size * 1.25
    font = fonts[i % 3]
    text = korean if font == "Malgun Gothic" else latin
    weight = 700 if i % 5 == 0 else 400
    parts.append(f'<text x="{float(rng.integers(0, 1400))}" y="{y:.1f}" font-family="{font}" font-size="{size}" '
                 f'font-weight="{weight}" fill="{color(rng)}">{text} #{i}</text>\n')
parts.append("</svg>\n")
write("text_heavy.svg", parts)

# ---- clip paths, masks, group opacity
rng = np.random.default_rng(7)
W, H = 3200, 1800
parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}">\n<defs>\n',
         '<linearGradient id="fade" x1="0" y1="0" x2="1" y2="0"><stop offset="0" stop-color="#fff"/>'
         '<stop offset="1" stop-color="#000"/></linearGradient>\n',
         '<linearGradient id="lg" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ffd166"/>'
         '<stop offset="1" stop-color="#ef476f"/></linearGradient>\n']
for i in range(200):
    cx, cy, r = rng.random() * W, rng.random() * H, 60 + 200 * rng.random()
    parts.append(f'<clipPath id="c{i}"><circle cx="{cx:.1f}" cy="{cy:.1f}" r="{r:.1f}"/></clipPath>\n')
for i in range(20):
    x, y = rng.random() * (W - 800), rng.random() * (H - 500)
    parts.append(f'<mask id="m{i}" maskUnits="userSpaceOnUse" x="{x:.1f}" y="{y:.1f}" width="800" height="500">'
                 f'<rect x="{x:.1f}" y="{y:.1f}" width="800" height="500" fill="url(#fade)"/></mask>\n')
parts.append(f'</defs>\n<rect width="{W}" height="{H}" fill="#0b1029"/>\n')
for i in range(200):
    parts.append(f'<g clip-path="url(#c{i})" opacity="0.7">\n')
    for k in range(20):
        x, y = rng.random() * W, rng.random() * H
        parts.append(f'<rect x="{x:.1f}" y="{y:.1f}" width="{80 + 400 * rng.random():.1f}" height="{40 + 300 * rng.random():.1f}" '
                     f'fill="{"url(#lg)" if k % 4 == 0 else color(rng)}"/>\n')
    parts.append("</g>\n")
for i in range(20):
    parts.append(f'<g mask="url(#m{i})"><rect width="{W}" height="{H}" fill="{color(rng)}"/></g>\n')
parts.append("</svg>\n")
write("clip_mask.svg", parts)
