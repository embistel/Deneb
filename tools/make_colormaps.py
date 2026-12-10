# Writes src/shaders/colormap_table.inc, the tables of View > Colour map: matplotlib's viridis and inferno (256
# entries each, sRGB 0..1) as one flat list, included both by src/shaders/image.hlsl and by src/colormap.cpp.
#   python tools/make_colormaps.py            (needs matplotlib; written with 3.11)
import os

import matplotlib

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "shaders", "colormap_table.inc")
MAPS = ["viridis", "inferno"]  # the order of ColorMap (colormap.h), after Gray

lines = [
    "// False-colour maps: matplotlib's viridis and inferno (Nathaniel J. Smith, Stefan van der Walt, Eric Firing;",
    "// CC0 1.0, public domain), 256 entries each, sRGB-encoded 0..1, one map after the other in this order.",
    "// Included as the initialiser of a [512][3] table by src/shaders/image.hlsl and src/colormap.cpp: written by",
    "// tools/make_colormaps.py, do not edit by hand.",
]
rows = []
for name in MAPS:
    colors = matplotlib.colormaps[name].colors
    assert len(colors) == 256, name
    rows.append("// " + name)
    rows += ["%.6ff, %.6ff, %.6ff," % tuple(c) for c in colors]
last = max(i for i, r in enumerate(rows) if not r.startswith("//"))
rows[last] = rows[last].rstrip(",")  # no comma after the last value
with open(OUT, "w", newline="\n") as f:
    f.write("\n".join(lines + rows) + "\n")
print(os.path.normpath(OUT), len(rows) - len(MAPS), "entries")
