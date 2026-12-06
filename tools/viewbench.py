"""Viewer benchmark: how fast do image viewers put a JPEG on the screen?

Drives deneb-viewbench (tools/viewbench.cpp), which launches a viewer and times, from the screen itself,
when the test image's marker becomes visible. Test images come from tools/make_benchset.py.

    python tools/viewbench.py probe   [--viewers a,b]            one run each, snapshots in <bench>/probe
    python tools/viewbench.py open    [--runs 15] [--files ...]  launch-to-visible per viewer and file
    python tools/viewbench.py nav     [--runs 5] [--steps 8]     next-image time in a folder of 20-24 MP photos
    python tools/viewbench.py report                             summary tables from the CSV files

Source photos (CC0, Wikimedia Commons), stored in <bench>/photos/src:
    sugarloaf.jpg  "Sugarloaf Cable Car viewed from Rio de Janeiro, Brazil.jpg" (8256x5504, Nikon Z 7II)
    bourtzi.jpg    "Bourtzi castle harbour Karystos Euboea Greece.jpg" (6000x3663, Sony ILCE-7)
    tertre.jpg     "Restaurants, Place du Tertre, Paris 30 September 2019.jpg" (6000x3375, Sony ILCE-7M3)

Everything (viewers, photos, results) lives under build/bench, which is not committed.
"""
import argparse
import csv
import json
import os
import statistics
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BENCH = os.path.join(ROOT, "build", "bench")
HARNESS = os.path.join(ROOT, "build", "release", "deneb-viewbench.exe")
V = os.path.join(BENCH, "viewers")
LOCAL = os.environ.get("LOCALAPPDATA", "")

# name -> launch description. "cmd" gets the file path appended (quoted); "kill" lists image names to
# terminate before and after each run (viewers that reuse a running instance would otherwise cheat).
VIEWERS = {
    "Deneb": dict(exe=os.path.join(LOCAL, "Programs", "Deneb", "Deneb.exe"), kill=["Deneb.exe"], key="next"),
    "Deneb-dev": dict(exe=os.path.join(ROOT, "build", "release", "Deneb.exe"), kill=["Deneb.exe"], key="next"),
    "HoneyView": dict(exe=os.path.join(V, "honeyview", "Honeyview32.exe"), kill=["Honeyview32.exe"], key="next"),
    "JPEGView": dict(exe=os.path.join(V, "jpegview", "JPEGView.exe"), kill=["JPEGView.exe"], key="next"),
    "FastStone": dict(exe=os.path.join(V, "faststone", "FSViewer80", "FSViewer.exe"), kill=["FSViewer.exe"], key="next"),
    "XnViewMP": dict(exe=os.path.join(V, "xnviewmp", "XnViewMP", "xnviewmp.exe"), kill=["xnviewmp.exe"], key="next"),
    "ImageGlass": dict(exe=os.path.join(V, "imageglass", "ImageGlass_10.0.6.906_win-x64", "ImageGlass.exe"),
                       kill=["ImageGlass.exe"], key="right"),
    "qView": dict(exe=os.path.join(V, "qview", "qView", "qView.exe"), kill=["qView.exe"], key="right"),
    "nomacs": dict(exe=os.path.join(V, "nomacs", "nomacs-3.22.5", "nomacs.exe"), kill=["nomacs.exe"], key="right"),
    "Imagine": dict(exe=os.path.join(LOCAL, "Imagine", "Imagine64.exe"), kill=["Imagine64.exe"], key="next"),
    "IrfanView": dict(exe=os.path.join(os.environ.get("ProgramFiles", r"C:\Program Files"), "IrfanView", "i_view64.exe"),
                      kill=["i_view64.exe"], key="next"),
    "QuickView": dict(exe=os.path.join(V, "quickview", "QuickView.exe"), kill=["QuickView.exe"], key="right"),
    # Windows Photo Viewer takes the rest of the command line as the path: no quotes.
    "PhotoViewer": dict(cmd='rundll32.exe "C:\\Program Files\\Windows Photo Viewer\\PhotoViewer.dll", ImageView_Fullscreen',
                        kill=[], key="right", quote=False),
    # The Photos app through its protocol, as Explorer hands it over (ActivateForFile times out here).
    "Photos": dict(fmt='explorer.exe "ms-photos:viewer?fileName={path}"', kill=["Photos.exe"], key="right"),
}
# The Photos app is defined but left out: started from a script it either times out (ActivateForFile)
# or brings up the "how do you want to open this" chooser, so there is no fair way to time it.
DEFAULT_SET = ["Deneb", "HoneyView", "JPEGView", "FastStone", "XnViewMP", "ImageGlass", "qView", "nomacs", "Imagine",
               "IrfanView", "QuickView", "PhotoViewer"]
OPEN_FILES = ["web_2mp.jpg", "photo_12mp.jpg", "photo_20mp.jpg", "photo_45mp.jpg", "photo_45mp_prog.jpg",
              "photo_20mp_444.jpg", "photo_20mp_rot6.jpg", "photo_45mp_thumb.jpg"]


def harness_args(viewer, path, color="magenta", extra=()):
    v = VIEWERS[viewer]
    # Two fully covered 32x32 cells: enough for viewers that open in a small window (ImageGlass).
    args = [HARNESS, "--color", color, "--min-cells", "2"]
    if "fmt" in v:
        args += ["--cmd", v["fmt"].format(path=path)]
    elif "aumid" in v:
        args += ["--aumid", v["aumid"], "--file", path]
    elif "progid" in v:  # through a file-type class, e.g. an MSIX package's AppX... ProgID
        args += ["--progid", v["progid"], "--file", path]
    else:
        base = v.get("cmd") or f'"{v["exe"]}"'
        args += ["--cmd", f'{base} "{path}"' if v.get("quote", True) else f"{base} {path}"]
    if v["kill"]:
        args += ["--kill", ",".join(v["kill"])]
    return args + list(extra)


def run(args, timeout=90):
    try:
        p = subprocess.run(args, capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return {"error": "harness timeout"}
    line = (p.stdout.strip().splitlines() or ["{}"])[-1]
    try:
        return json.loads(line)
    except json.JSONDecodeError:
        return {"error": line[:200]}


def viewers_arg(s):
    names = s.split(",") if s else DEFAULT_SET
    for n in names:
        if n not in VIEWERS:
            sys.exit(f"unknown viewer {n}; known: {', '.join(VIEWERS)}")
    return names


def cmd_probe(a):
    out = os.path.join(BENCH, "probe")
    os.makedirs(out, exist_ok=True)
    f = os.path.join(BENCH, "photos", "open", a.file)
    for name in viewers_arg(a.viewers):
        r = run(harness_args(name, f, extra=["--timeout", "15000", "--snap", os.path.join(out, f"{name}_fail.bmp"),
                                              "--snap-ok", os.path.join(out, f"{name}_ok.bmp")]))
        print(f"{name:12s} {json.dumps(r)}", flush=True)
        time.sleep(1.0)


def cmd_setup(a):
    """First launch of each viewer: confirms first-run dialogs with Enter (only while the viewer has the
    focus) so later runs open straight to the image. Snapshots in <bench>/probe."""
    out = os.path.join(BENCH, "probe")
    os.makedirs(out, exist_ok=True)
    f = os.path.join(BENCH, "photos", "open", a.file)
    for name in viewers_arg(a.viewers):
        r = run(harness_args(name, f, extra=["--timeout", "25000", "--accept-dialogs", "6",
                                              "--snap", os.path.join(out, f"{name}_setup_fail.bmp")]))
        print(f"{name:12s} {json.dumps(r)}", flush=True)
        time.sleep(1.0)


def cmd_open(a):
    names = viewers_arg(a.viewers)
    files = a.files.split(",") if a.files else OPEN_FILES
    path = os.path.join(BENCH, "results", a.out or "open.csv")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    new = not os.path.exists(path)
    with open(path, "a", newline="") as fh:
        w = csv.writer(fh)
        if new:
            w.writerow(["time", "run", "viewer", "file", "visible_ms", "window_ms", "launch_ms", "error"])
        for r in range(a.runs):
            # Rotate the viewer order each round so slow drift (thermal, background work) spreads evenly.
            order = names[r % len(names):] + names[:r % len(names)]
            for fname in files:
                for name in order:
                    res = run(harness_args(name, os.path.join(BENCH, "photos", "open", fname), extra=["--timeout", "20000"]))
                    w.writerow([time.strftime("%H:%M:%S"), r, name, fname, res.get("visible_ms", -1), res.get("window_ms", -1),
                                res.get("launch_ms", -1), res.get("error", "")])
                    fh.flush()
                    print(f"[{r + 1}/{a.runs}] {fname:22s} {name:12s} visible {res.get('visible_ms', -1):7.1f} ms"
                          f"  window {res.get('window_ms', -1):7.1f} ms {res.get('error', '')}", flush=True)
                    time.sleep(a.gap)


def cmd_nav(a):
    names = viewers_arg(a.viewers)
    path = os.path.join(BENCH, "results", a.out or "nav.csv")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    new = not os.path.exists(path)
    first = os.path.join(BENCH, "photos", "nav", "nav_01.jpg")
    with open(path, "a", newline="") as fh:
        w = csv.writer(fh)
        if new:
            w.writerow(["time", "run", "viewer", "dwell_ms", "step", "ms", "open_ms"])
        for r in range(a.runs):
            order = names[r % len(names):] + names[:r % len(names)]
            for name in order:
                extra = ["--timeout", "20000", "--nav", str(a.steps), "--key", VIEWERS[name]["key"], "--dwell", str(a.dwell),
                         "--colors", "magenta,green,cyan"]
                res = run(harness_args(name, first, extra=extra), timeout=120)
                steps = res.get("nav_ms", [])
                for i, ms in enumerate(steps):
                    w.writerow([time.strftime("%H:%M:%S"), r, name, a.dwell, i + 1, ms, res.get("visible_ms", -1)])
                fh.flush()
                shown = " ".join(f"{x:.0f}" for x in steps)
                print(f"[{r + 1}/{a.runs}] {name:12s} open {res.get('visible_ms', -1):7.1f}  steps(ms): {shown}"
                      f"{'' if res.get('viewer_fg', True) else '  (viewer not in foreground)'} {res.get('error', '')}", flush=True)
                time.sleep(a.gap)


def pct(xs, q):
    xs = sorted(xs)
    if not xs:
        return float("nan")
    k = (len(xs) - 1) * q
    lo, hi = int(k), min(int(k) + 1, len(xs) - 1)
    return xs[lo] + (xs[hi] - xs[lo]) * (k - lo)


def cmd_report(a):
    res = os.path.join(BENCH, "results")
    p = os.path.join(res, a.open or "open.csv")
    if os.path.exists(p):
        rows = list(csv.DictReader(open(p)))
        files = [f for f in OPEN_FILES if any(r["file"] == f for r in rows)]
        viewers = sorted({r["viewer"] for r in rows}, key=lambda v: DEFAULT_SET.index(v) if v in DEFAULT_SET else 99)
        print("launch -> image visible, median ms (p90) [failures]")
        print("viewer".ljust(12) + "".join(f.replace(".jpg", "").rjust(20) for f in files))
        for v in viewers:
            line = v.ljust(12)
            for f in files:
                xs = [float(r["visible_ms"]) for r in rows if r["viewer"] == v and r["file"] == f]
                ok = [x for x in xs if x >= 0]
                fail = len(xs) - len(ok)
                cell = f"{statistics.median(ok):.0f} ({pct(ok, 0.9):.0f})" if ok else "-"
                if fail:
                    cell += f" [{fail}]"
                line += cell.rjust(20)
            print(line)
    p = os.path.join(res, a.nav or "nav.csv")
    if os.path.exists(p):
        rows = list(csv.DictReader(open(p)))
        print("\nnext image (PageDown/Right) -> visible, ms")
        for v in sorted({r["viewer"] for r in rows}, key=lambda v: DEFAULT_SET.index(v) if v in DEFAULT_SET else 99):
            xs = [float(r["ms"]) for r in rows if r["viewer"] == v]
            ok = [x for x in xs if x >= 0]
            if ok:
                print(f"{v:12s} median {statistics.median(ok):6.0f}  p90 {pct(ok, 0.9):6.0f}  n={len(ok)}"
                      f"{f'  failed {len(xs) - len(ok)}' if len(xs) > len(ok) else ''}")


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("probe"); p.add_argument("--viewers"); p.add_argument("--file", default="web_2mp.jpg")
    p = sub.add_parser("setup"); p.add_argument("--viewers"); p.add_argument("--file", default="web_2mp.jpg")
    p = sub.add_parser("open"); p.add_argument("--viewers"); p.add_argument("--files"); p.add_argument("--runs", type=int, default=15)
    p.add_argument("--gap", type=float, default=0.5); p.add_argument("--out")
    p = sub.add_parser("nav"); p.add_argument("--viewers"); p.add_argument("--runs", type=int, default=5)
    p.add_argument("--steps", type=int, default=8); p.add_argument("--dwell", type=int, default=1200)
    p.add_argument("--gap", type=float, default=0.5); p.add_argument("--out")
    p = sub.add_parser("report"); p.add_argument("--open"); p.add_argument("--nav")
    a = ap.parse_args()
    {"probe": cmd_probe, "setup": cmd_setup, "open": cmd_open, "nav": cmd_nav, "report": cmd_report}[a.cmd](a)


if __name__ == "__main__":
    main()
