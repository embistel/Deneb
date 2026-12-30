"""Viewer benchmark: how fast do image viewers put a JPEG on the screen?

Drives deneb-viewbench (tools/viewbench.cpp), which launches a viewer and times, from the screen itself,
when the test image's marker becomes visible. Test images come from tools/make_benchset.py.

    python tools/viewbench.py probe   [--viewers a,b]            one run each, snapshots in <bench>/probe
    python tools/viewbench.py open    [--runs 15] [--files ...]  launch-to-visible per viewer and file (a file is a name in
                                                                 <bench>/photos/open or a path; --timeout ms, default 20000;
                                                                 --snap-dir: the screen as the harness saw it, one BMP a run;
                                                                 --settle ms: for the viewers marked preview, go on until the
                                                                 picture has stood still that long, its changes in the CSV)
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

def first(*paths):
    """The first of these that exists (a portable copy in <bench>/viewers, else where an installer puts it)."""
    return next((p for p in paths if os.path.exists(p)), paths[0])


# name -> launch description. "cmd" gets the file path appended (quoted); "kill" lists image names to
# terminate before and after each run (viewers that reuse a running instance would otherwise cheat).
# "preview": shows a coarse picture of some files first (open --settle lists what follows it).
VIEWERS = {
    "Deneb": dict(exe=os.path.join(LOCAL, "Programs", "Deneb", "Deneb.exe"), kill=["Deneb.exe"], key="next", preview=True),
    "Deneb-dev": dict(exe=os.path.join(ROOT, "build", "release", "Deneb.exe"), kill=["Deneb.exe"], key="next", preview=True),
    "HoneyView": dict(exe=os.path.join(V, "honeyview", "Honeyview32.exe"), kill=["Honeyview32.exe"], key="next"),
    "JPEGView": dict(exe=os.path.join(V, "jpegview", "JPEGView.exe"), kill=["JPEGView.exe"], key="next"),
    "FastStone": dict(exe=first(os.path.join(V, "faststone", "FSViewer85", "FSViewer.exe"),
                                os.path.join(V, "faststone", "FSViewer80", "FSViewer.exe")), kill=["FSViewer.exe"], key="next"),
    "XnViewMP": dict(exe=os.path.join(V, "xnviewmp", "XnViewMP", "xnviewmp.exe"), kill=["xnviewmp.exe"], key="next"),
    # ImageGlass stretches its cached gallery thumbnail over the window while it decodes (EnableImagePreview, on by
    # default), and that preview's blurred marker passes for the image. Emptying its thumbnail cache is not enough: it
    # also takes Explorer's thumbnails. So the preview is switched off in this copy: every run times the full image.
    # Its check for updates is off too: once a new version is out, that window opens over the image while it decodes.
    "ImageGlass": dict(exe=os.path.join(V, "imageglass", "ImageGlass_10.0.6.906_win-x64", "ImageGlass.exe"),
                       kill=["ImageGlass.exe"], key="right",
                       clear=[os.path.join(V, "imageglass", "ImageGlass_10.0.6.906_win-x64", "_cache", "_thumbnails")],
                       config=("igconfig.json", {"EnableImagePreview": False, "AutoUpdate": "0"})),
    "qView": dict(exe=os.path.join(V, "qview", "qView", "qView.exe"), kill=["qView.exe"], key="right"),
    "nomacs": dict(exe=os.path.join(V, "nomacs", "nomacs-3.22.5", "nomacs.exe"), kill=["nomacs.exe"], key="right"),
    "Imagine": dict(exe=first(os.path.join(V, "imagine", "Imagine64.exe"), os.path.join(LOCAL, "Imagine", "Imagine64.exe")),
                    kill=["Imagine64.exe"], key="next"),
    "IrfanView": dict(exe=first(os.path.join(V, "irfanview", "i_view64.exe"),
                                os.path.join(os.environ.get("ProgramFiles", r"C:\Program Files"), "IrfanView", "i_view64.exe")),
                      kill=["i_view64.exe"], key="next"),
    "QuickView": dict(exe=os.path.join(V, "quickview", "QuickView.exe"), kill=["QuickView.exe"], key="right", preview=True),
    # Photonaut comes from the Microsoft Store only (9N345GH8FMC4). Opened through its file-type class, as Explorer does on a
    # double-click. The class name is the one its package registered (HKCU\Software\Classes\.jxl\OpenWithProgids).
    "Photonaut": dict(progid="AppX12kyegzxjm80yx6ynxf2q1xq4mevfghg", kill=["Photonaut.exe"], key="right"),
    # The same while Photonaut is already running with another photo in its window.
    "Photonaut-open": dict(progid="AppX12kyegzxjm80yx6ynxf2q1xq4mevfghg", kill=[], key="right", running="Photonaut.exe"),
    # Deneb started the way Photonaut has to be, through its file-type class: what the shell adds to a launch.
    "Deneb-class": dict(progid="Deneb.Image", kill=["Deneb.exe"], key="next"),
    # Glide treats being terminated while it decodes (it prefetches the rest of the folder) as a crash: such
    # files get quarantined and it falls back to a "safe start". So it is never killed: its window is closed
    # (WM_CLOSE) after each run. Cold start: Speed Boost off, the process exits on close.
    "Glide": dict(exe=os.path.join(V, "glide", "Glide.exe"), kill=["Glide.exe"], key="right", keep=True, speed_boost=False),
    # Speed Boost (Glide's default): a resident Glide.exe stays in standby after its window closes and opens the
    # next file when Glide.exe is launched again. Closing the window puts it back in standby.
    "Glide-boost": dict(exe=os.path.join(V, "glide", "Glide.exe"), kill=[], key="right", keep=True, speed_boost=True,
                        standby="Glide.exe"),
    # Windows Photo Viewer takes the rest of the command line as the path: no quotes.
    "PhotoViewer": dict(cmd='rundll32.exe "C:\\Program Files\\Windows Photo Viewer\\PhotoViewer.dll", ImageView_Fullscreen',
                        kill=[], key="right", quote=False),
    # The Photos app through its protocol, as Explorer hands it over (ActivateForFile times out here).
    "Photos": dict(fmt='explorer.exe "ms-photos:viewer?fileName={path}"', kill=["Photos.exe"], key="right"),
}
# The Photos app is defined but left out: started from a script it either times out (ActivateForFile)
# or brings up the "how do you want to open this" chooser, so there is no fair way to time it.
DEFAULT_SET = ["Deneb", "HoneyView", "JPEGView", "FastStone", "XnViewMP", "ImageGlass", "qView", "nomacs", "Imagine",
               "IrfanView", "QuickView", "Glide", "Glide-boost", "PhotoViewer"]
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
    if v.get("keep") or v.get("running"):
        args += ["--keep"]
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


STANDBY_WARMUP = 10.0  # seconds a freshly started resident gets before the first timed run
WM_CLOSE = 0x0010
UNMARKED = os.path.join(BENCH, "photos", "src", "tertre.jpg")  # what a viewer that is already running shows: no marker


def procs(image):
    import psutil
    return [p for p in psutil.process_iter(["name"]) if (p.info["name"] or "").lower() == image.lower()]


def top_windows(image):
    """Visible, non-minimised, unowned top-level windows of the processes with this image name."""
    import ctypes
    import ctypes.wintypes as wt
    user32 = ctypes.windll.user32
    pids = {p.pid for p in procs(image)}
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(hwnd, _):
        pid = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value in pids and user32.IsWindowVisible(hwnd) and not user32.IsIconic(hwnd) and not user32.GetWindow(hwnd, 4):
            found.append(hwnd)  # GW_OWNER (4) == 0
        return True

    user32.EnumWindows(cb, 0)
    return found


def close_windows(image, wait_exit, timeout=15.0):
    """Closes the viewer the way a person does (WM_CLOSE), then waits for the windows to go, or with
    wait_exit for the processes to end. Kills only as a last resort and says so."""
    import ctypes
    for h in top_windows(image):
        ctypes.windll.user32.PostMessageW(h, WM_CLOSE, 0, 0)
    deadline = time.time() + timeout
    while time.time() < deadline and (procs(image) if wait_exit else top_windows(image)):
        time.sleep(0.1)
    left = procs(image) if wait_exit else []
    if left:
        print(f"  ({image} did not exit after WM_CLOSE: killed)", flush=True)
        for p in left:
            p.kill()
        time.sleep(0.5)
    time.sleep(1.0)


def glide_speed_boost(exe, on):
    """Sets Glide's Speed Boost in the portable settings file (only while Glide is not running)."""
    path = os.path.join(os.path.dirname(exe), "glide.settings.json")
    if not os.path.exists(path):
        return
    with open(path, encoding="utf-8-sig") as fh:
        d = json.load(fh)
    if d.get("SpeedBoostEnabled") == on:
        return
    close_windows(os.path.basename(exe), wait_exit=True)
    for p in procs(os.path.basename(exe)):  # a resident in standby has no window to close
        p.kill()
        time.sleep(0.5)
    d["SpeedBoostEnabled"] = on
    with open(path, "w", encoding="utf-8") as fh:
        json.dump(d, fh, indent=2)


def end_running(image):
    for p in procs(image):
        p.kill()
    time.sleep(0.5)


def prepare(name):
    v = VIEWERS[name]
    if v.get("running"):
        end_running(v["running"])
        run(harness_args(name, UNMARKED, extra=["--timeout", "5000"]))  # there is no marker to see: this is the wait
        return
    image = os.path.basename(v.get("exe", ""))
    for d in v.get("clear", []):  # caches that would let a run show something other than the image sooner
        for e in os.scandir(d) if os.path.isdir(d) else []:
            if e.is_file():
                os.remove(e.path)
    if "config" in v:  # settings in the viewer's own JSON file, beside its program
        name_, wanted = v["config"]
        path = os.path.join(os.path.dirname(v["exe"]), name_)
        with open(path, encoding="utf-8-sig") as fh:
            d = json.load(fh)
        if any(d.get(k) != x for k, x in wanted.items()):
            d.update(wanted)
            with open(path, "w", encoding="utf-8") as fh:
                json.dump(d, fh, indent=2, ensure_ascii=False)
    if "speed_boost" in v:
        glide_speed_boost(v["exe"], v["speed_boost"])
    if v.get("keep") and not v.get("standby") and procs(image):
        close_windows(image, wait_exit=True)  # cold start: nothing of the viewer left running
    if v.get("standby") and not procs(v["standby"]):
        subprocess.Popen([v["exe"], "--background"])
        time.sleep(STANDBY_WARMUP)


def finish(name):
    v = VIEWERS[name]
    if v.get("running"):
        end_running(v["running"])
    elif v.get("standby"):
        close_windows(v["standby"], wait_exit=False)  # back to standby
    elif v.get("keep"):
        close_windows(os.path.basename(v["exe"]), wait_exit=True)


def run_viewer(name, args, timeout=90):
    prepare(name)
    try:
        return run(args, timeout)
    finally:
        finish(name)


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
        r = run_viewer(name, harness_args(name, f, extra=["--timeout", "15000", "--snap", os.path.join(out, f"{name}_fail.bmp"),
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
        r = run_viewer(name, harness_args(name, f, extra=["--timeout", "25000", "--accept-dialogs", "6",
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
            w.writerow(["time", "run", "viewer", "file", "visible_ms", "window_ms", "launch_ms", "error", "changes"])
        for r in range(a.runs):
            # Rotate the viewer order each round so slow drift (thermal, background work) spreads evenly.
            order = names[r % len(names):] + names[:r % len(names)]
            for fname in files:
                for name in order:
                    extra = ["--timeout", str(a.timeout)] + (["--settle", str(a.settle)] if a.settle and VIEWERS[name].get("preview") else [])
                    if a.snap_dir:
                        stem = os.path.splitext(os.path.basename(fname))[0]
                        extra += ["--snap-ok", os.path.join(a.snap_dir, f"{name}_{stem}_{r + 1}.bmp"),
                                  "--snap", os.path.join(a.snap_dir, f"{name}_{stem}_{r + 1}_fail.bmp")]
                    res = run_viewer(name, harness_args(name, os.path.join(BENCH, "photos", "open", fname), extra=extra),
                                     timeout=max(90, a.timeout / 1000 + 30))
                    w.writerow([time.strftime("%H:%M:%S"), r, name, fname, res.get("visible_ms", -1), res.get("window_ms", -1),
                                res.get("launch_ms", -1), res.get("error", ""), json.dumps(res["changes"]) if "changes" in res else ""])
                    fh.flush()
                    print(f"[{r + 1}/{a.runs}] {fname:22s} {name:12s} visible {res.get('visible_ms', -1):7.1f} ms"
                          f"  window {res.get('window_ms', -1):7.1f} ms {res.get('error', '')}"
                          f"{res.get('changes', '')}", flush=True)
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
                res = run_viewer(name, harness_args(name, first, extra=extra), timeout=120)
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
    p.add_argument("--timeout", type=int, default=20000, help="ms to wait for the image (120000 for the 1.3 GP file)")
    p.add_argument("--snap-dir", help="save the screen at the moment the image counted as visible, one BMP a run")
    p.add_argument("--settle", type=int, default=0,
                   help="after the image is visible, list its changes until it has stood still this many ms (viewers marked preview)")
    p = sub.add_parser("nav"); p.add_argument("--viewers"); p.add_argument("--runs", type=int, default=5)
    p.add_argument("--steps", type=int, default=8); p.add_argument("--dwell", type=int, default=1200)
    p.add_argument("--gap", type=float, default=0.5); p.add_argument("--out")
    p = sub.add_parser("report"); p.add_argument("--open"); p.add_argument("--nav")
    a = ap.parse_args()
    {"probe": cmd_probe, "setup": cmd_setup, "open": cmd_open, "nav": cmd_nav, "report": cmd_report}[a.cmd](a)


if __name__ == "__main__":
    main()
