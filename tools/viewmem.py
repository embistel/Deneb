"""Memory use of image viewers after opening one file (the JPEG XL set from tools/make_jxlset.py, or any file).

    python tools/viewmem.py [--viewers Deneb,qView,QuickView,Glide] [--files jxl_2mp,jxl_100mp] [--runs 3] [--wait 10]
    python tools/viewmem.py --viewers Deneb,IrfanView --path build/bench/nasa/carina_1300mp_mark.jpg --wait 30
                            [--waits IrfanView=40,qView=60] [--out mem_giga.csv]

Any viewer of tools/viewbench.py can be named (its launch as there); --waits gives some of them a wait of their own.

Per run: launch the viewer on the file, wait, sample, then kill it. Results are appended to
build/bench/results/mem.csv.
  peak_private   peak committed private memory (psutil peak_pagefile): the RAM high-water mark
  peak_wset      peak working set
  private, wset  at the end of the wait, after the image is on screen
  gpu_dedicated  "GPU Process Memory" Dedicated Usage for the pid (Windows performance counters).
                 -1 means the process had no GPU counters (it draws with the CPU).
  gpu_shared     its Shared Usage: where an integrated GPU's memory is (system RAM it maps for the GPU).
"""
import argparse
import csv
import os
import statistics
import subprocess
import time

import psutil

import viewbench  # same folder: Glide's graceful close and Speed Boost switch

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
JXL = os.path.join(ROOT, "build", "bench", "photos", "jxl")
V = os.path.join(ROOT, "build", "bench", "viewers")
VIEWERS = {n: v["exe"] for n, v in viewbench.VIEWERS.items() if "exe" in v and not v.get("speed_boost")}
VIEWERS["Photonaut"] = "Photonaut.exe"  # a Store app: opened through its file-type class (viewbench), found by its pid
VIEWERS["PhotoViewer"] = None  # rundll32 with Windows Photo Viewer (viewbench.VIEWERS["PhotoViewer"]["cmd"])
MB = 1024 * 1024
# Viewers closed with WM_CLOSE instead of being killed (Glide quarantines files when terminated mid-decode).
GRACEFUL = {"Glide"}


def kill_all(exe):
    name = os.path.basename(exe).lower()
    for p in psutil.process_iter(["name"]):
        if (p.info["name"] or "").lower() == name:
            try:
                p.kill()
            except psutil.Error:
                pass
    time.sleep(0.5)


def gpu_mem(pid):
    """(dedicated, shared) GPU memory of the process in MB; -1 for a process with no GPU counters. An integrated GPU
    has its memory in the shared part (system RAM), a graphics card in the dedicated part."""
    out = []
    for counter in ("Dedicated Usage", "Shared Usage"):
        ps = ("$s = (Get-Counter -ErrorAction SilentlyContinue "
              f"'\\GPU Process Memory(pid_{pid}_*)\\{counter}').CounterSamples; "
              "if ($s) { ($s | Measure-Object CookedValue -Sum).Sum } else { -1 }")
        r = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True)
        try:
            v = float(r.stdout.strip())
        except ValueError:
            v = -1.0
        out.append(v / MB if v >= 0 else -1.0)
    return tuple(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--viewers", default="Deneb,qView,QuickView")
    ap.add_argument("--files", default="jxl_2mp,jxl_20mp,jxl_45mp,jxl_100mp,jxl_ll_20mp,jxl_ll_100mp")
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--wait", type=float, default=10.0, help="seconds after launch; long enough for the slowest decode")
    ap.add_argument("--waits", default="", help="name=seconds,... for viewers that need another wait")
    ap.add_argument("--path", help="one file to open instead of the JPEG XL set")
    ap.add_argument("--out", default="mem.csv")
    a = ap.parse_args()
    viewers = a.viewers.split(",")
    files = [os.path.basename(a.path)] if a.path else a.files.split(",")
    waits = {k: float(v) for k, v in (x.split("=") for x in a.waits.split(",") if x)}
    out = os.path.join(ROOT, "build", "bench", "results", a.out)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    rows = []
    new = not os.path.exists(out)
    with open(out, "a", newline="") as fh:
        w = csv.writer(fh)
        if new:
            w.writerow(["run", "viewer", "file", "peak_private_mb", "peak_wset_mb", "private_mb", "wset_mb", "gpu_dedicated_mb",
                        "gpu_shared_mb"])
        for r in range(a.runs):
            for f in files:
                path = os.path.abspath(a.path) if a.path else os.path.join(JXL, f, f + ".jxl")
                for v in (viewers if r % 2 == 0 else viewers[::-1]):
                    exe = VIEWERS[v]
                    if v in GRACEFUL:
                        viewbench.glide_speed_boost(exe, False)  # cold start, exits on close
                        viewbench.close_windows(os.path.basename(exe), wait_exit=True)
                    t0 = time.time()
                    if "progid" in viewbench.VIEWERS[v]:
                        kill_all(exe)
                        pid = viewbench.run(viewbench.harness_args(v, path, extra=["--keep", "--timeout", "20000"]))["pid"]
                    elif exe:
                        kill_all(exe)
                        pid = subprocess.Popen([exe, path]).pid
                    else:  # Windows Photo Viewer takes the rest of the command line as the path: no quotes
                        pid = subprocess.Popen(viewbench.VIEWERS[v]["cmd"] + " " + path).pid
                    p = psutil.Process(pid)
                    time.sleep(max(0, waits.get(v, a.wait) - (time.time() - t0)))
                    mi = p.memory_info()
                    gd, gs = gpu_mem(pid)
                    mi2 = p.memory_info()
                    row = [r, v, f, max(mi.peak_pagefile, mi2.peak_pagefile) / MB, max(mi.peak_wset, mi2.peak_wset) / MB,
                           mi.private / MB, mi.wset / MB, gd, gs]
                    w.writerow(row[:3] + [f"{x:.1f}" for x in row[3:]])
                    fh.flush()
                    rows.append(row)
                    print(f"[{r + 1}/{a.runs}] {v:10s} {f:14s} peak {row[3]:6.0f}  shown {row[5]:6.0f}  gpu {gd:6.0f} + shared {gs:6.0f} MB",
                          flush=True)
                    if v in GRACEFUL:
                        viewbench.close_windows(os.path.basename(exe), wait_exit=True)
                    if exe:
                        kill_all(exe)
                    else:
                        try:
                            p.kill()
                        except psutil.Error:
                            pass
                        time.sleep(0.5)
    print("\nmedian MB: peak private / private after the image is shown / GPU dedicated / GPU shared")
    for v in viewers:
        for f in files:
            sel = [x for x in rows if x[1] == v and x[2] == f]
            med = lambda i: statistics.median(x[i] for x in sel)
            print(f"{v:10s} {f:14s} {med(3):7.0f} {med(5):7.0f} {med(7):7.0f} {med(8):7.0f}")


if __name__ == "__main__":
    main()
