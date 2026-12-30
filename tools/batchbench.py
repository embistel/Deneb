"""Batch conversion benchmark: how long do image viewers take to save a folder of photos as another type?

Every viewer converts the same folder into an empty one, and the same outside observer times it: from the click on its
Convert / Save button (or from the launch, for a viewer told to by its command line) until the output folder looks as it
does at the end, every file closed. NTFS shows a file's size in the folder when the file is closed, so watching the
folder disturbs no program.

    python tools/batchbench.py make                      the test set: 12 BMPs from <bench>/photos/nav, in <bench>/batch/set
    python tools/batchbench.py run [--viewers a,b] [--types jpg,png] [--runs 3] [--limit 300]
    python tools/batchbench.py check                     a photo as each viewer saved it: size, distance from the original
    python tools/batchbench.py report                    the medians of <bench>/results/batch.csv

--threads 8 keeps every viewer to 8 logical processors (results in batch-8.csv).

What each viewer is set to: quality 90 for the lossy types, LZW for IrfanView's TIFF, everything else as it comes. Its own copies of the viewers are
in <bench>/batch/<name>, so nobody's settings change; IrfanView runs where it is installed, with settings of its own (/ini).

    Deneb       Save to (F9) on all files of the folder, driven through its window's messages
    XnViewMP    Batch convert, through UI Automation ("XnViewMP-mt": its "use multiple threads" on, at the most)
    FastStone   Batch Convert (F3), through its window's messages
    Honeyview   Image Conversion (/transform with the files), through its window's messages
    IrfanView   /convert on the command line
    nomacs      --batch on the command line

Needs pywinauto and psutil. Leave the computer alone while it runs: two of the viewers get key presses.
"""
import argparse
import csv
import ctypes as C
import glob
import os
import shutil
import statistics
import subprocess
import sys
import time
from ctypes import wintypes as W

import psutil

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BENCH = os.path.join(ROOT, "build", "bench")
HOME = os.path.join(BENCH, "batch")
SET = os.path.join(HOME, "set")
OUT = os.path.join(HOME, "out")
KEPT = os.path.join(HOME, "kept")
CSV = os.path.join(BENCH, "results", "batch.csv")
DENEB = os.environ.get("DENEB_EXE", os.path.join(ROOT, "build", "release", "Deneb.exe"))
QUALITY = 90
THREADS = 0  # --threads: the logical processors the viewers may use (0: all)

u = C.WinDLL("user32", use_last_error=True)
u.SendMessageW.argtypes = [W.HWND, W.UINT, C.c_size_t, C.c_ssize_t]
u.SendMessageW.restype = C.c_ssize_t
u.PostMessageW.argtypes = [W.HWND, W.UINT, C.c_size_t, C.c_ssize_t]
u.GetDlgItem.argtypes = [W.HWND, C.c_int]
u.GetDlgItem.restype = W.HWND
u.GetParent.argtypes = [W.HWND]
u.GetParent.restype = W.HWND
EACH = C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
WM_SETTEXT, WM_GETTEXT, WM_COMMAND, BM_CLICK = 0xC, 0xD, 0x111, 0xF5
CB_GETCOUNT, CB_GETLBTEXT, CB_SETCURSEL = 0x146, 0x148, 0x14E


def wait(what, seconds=20):
    end = time.perf_counter() + seconds
    while time.perf_counter() < end:
        r = what()
        if r:
            return r
        time.sleep(0.02)
    raise TimeoutError(getattr(what, "__name__", "wait"))


def class_of(h):
    b = C.create_unicode_buffer(200)
    u.GetClassNameW(h, b, 200)
    return b.value


def text_of(h):
    b = C.create_unicode_buffer(500)
    u.SendMessageW(h, WM_GETTEXT, 500, C.cast(b, C.c_void_p).value)
    return b.value


def set_text(h, text):
    b = C.create_unicode_buffer(text)
    u.SendMessageW(h, WM_SETTEXT, 0, C.cast(b, C.c_void_p).value)


def tops(pid, cls=""):
    found = []

    def one(h, _):
        p = W.DWORD()
        u.GetWindowThreadProcessId(W.HWND(h), C.byref(p))
        if p.value == pid and u.IsWindowVisible(W.HWND(h)) and class_of(h).startswith(cls):
            found.append(h)
        return True

    u.EnumWindows(EACH(one), 0)
    return found


def inside(h, cls="", text=None):
    found = []
    u.EnumChildWindows(W.HWND(h), EACH(lambda k, _: (found.append(k), True)[1]), 0)
    return [k for k in found if cls in class_of(k) and (text is None or text_of(k) == text)]


def choose(combo, starts):
    """The item of a combo box whose text starts with this, and its parent told."""
    for i in range(u.SendMessageW(combo, CB_GETCOUNT, 0, 0)):
        b = C.create_unicode_buffer(300)
        u.SendMessageW(combo, CB_GETLBTEXT, i, C.cast(b, C.c_void_p).value)
        if b.value.startswith(starts):
            u.SendMessageW(combo, CB_SETCURSEL, i, 0)
            u.SendMessageW(u.GetParent(combo), WM_COMMAND, (u.GetDlgCtrlID(W.HWND(combo)) & 0xFFFF) | 1 << 16, combo)
            return
    raise ValueError(f"no item {starts}")


def key(h, vk):
    u.PostMessageW(h, 0x100, vk, 1)
    u.PostMessageW(h, 0x101, vk, 1 | 3 << 30)


# --- the observer --------------------------------------------------------------------------------------------------

class Observer:
    """Looks at the output folder every few milliseconds from start() on; finish() gives the time it last changed."""

    def __init__(self, files, limit):
        self.files, self.limit, self.p = files, limit, None

    def start(self, process=None):
        self.t0, self.last, self.state, self.most = time.perf_counter(), 0.0, {}, 0
        if process:
            self.p = psutil.Process(process)

    def look(self):
        state = {e.name: e.stat().st_size for e in os.scandir(OUT)}
        if state != self.state:
            self.state, self.last = state, time.perf_counter() - self.t0

    def finish(self, over=lambda: False):
        """Until all files are there and nothing has changed for a while (or the program is over)."""
        n = 0
        while True:
            self.look()
            now = time.perf_counter() - self.t0
            n += 1
            if self.p and n % 20 == 0:
                try:
                    self.most = max(self.most, self.p.memory_info().rss)
                except psutil.Error:
                    pass
            done = len(self.state) >= self.files and all(self.state.values())
            if (done and now - self.last > 2.5) or (over() and now - self.last > 1):
                return self.last, done
            if now > self.limit:
                return self.last, False
            time.sleep(0.004)


# --- the viewers: each starts its conversion, and tells the observer when -------------------------------------------

def deneb(files, kind, watch):
    names = {"jpg": "JPEG", "png": "PNG", "tif": "TIFF", "webp": "WebP", "jxl": "JPEG XL", "jph": "JPH (HTJ2K)"}
    home = os.path.join(HOME, "deneb-settings")
    shutil.rmtree(home, ignore_errors=True)
    os.makedirs(os.path.join(home, "Deneb"))
    with open(os.path.join(home, "Deneb", "deneb_keys.ini"), "w", encoding="utf-16") as f:
        f.write("[Browse]\nSelect all images=A\n")  # (Ctrl+A cannot be posted to a window)
    if THREADS:
        with open(os.path.join(home, "Deneb", "Deneb.ini"), "w", encoding="utf-16") as f:
            f.write(f"[View]\nmax-threads={THREADS}\n")
    log = os.path.join(home, "deneb.log")
    env = dict(os.environ, APPDATA=home, TMP=home, TEMP=home)
    p = subprocess.Popen([DENEB, files[0], "--log"], env=env)

    def said(what):
        try:
            return what in open(log, encoding="utf-8", errors="replace").read()
        except OSError:
            return False

    try:
        h = wait(lambda: tops(p.pid, "DenebViewer"))[0]
        wait(lambda: said("GPU display active"))
        time.sleep(1)
        for vk in (0x28, 0x41, 0x78):  # Down: the list; A: all of it; F9: Save to
            key(h, vk)
            time.sleep(0.2)
        d = wait(lambda: tops(p.pid, "#32770"))[0]
        time.sleep(0.4)
        choose(u.GetDlgItem(d, 1015), names[kind])
        if kind in ("jpg", "webp", "jxl"):
            choose(u.GetDlgItem(d, 1017), str(QUALITY))
        set_text(u.GetDlgItem(d, 1002), OUT)
        time.sleep(0.3)
        watch.start(p.pid)
        u.PostMessageW(d, WM_COMMAND, 1, 0)
        return watch.finish()
    finally:
        p.kill()
        p.wait()


def irfanview(files, kind, watch):
    ini = os.path.join(HOME, "irfan_ini")
    os.makedirs(ini, exist_ok=True)
    exe = r"C:\Program Files\IrfanView\i_view64.exe"
    line = f'"{exe}" "{SET}\\*.bmp" /ini="{ini}" /convert="{OUT}\\*.{kind}" /jpgq={QUALITY} /tifc=1 /silent'
    watch.start()
    p = subprocess.Popen(line)
    watch.p = psutil.Process(p.pid)
    try:
        return watch.finish(lambda: p.poll() is not None)
    finally:
        p.kill()


def nomacs(files, kind, watch):
    batch = os.path.join(HOME, "nomacs.pnm")
    level = QUALITY if kind in ("jpg", "webp", "jxl") else -1
    slash = lambda p: p.replace("\\", "/")
    with open(batch, "w", encoding="utf-8") as f:
        f.write(f'[%General]\nFileList="{";".join(map(slash, files))}"\nOutputDirPath={slash(OUT)}\nFileNamePattern=<c:0>.{kind}\n'
                f"SaveInfo\\Compression={level}\nSaveInfo\\Mode=1\nSaveInfo\\DeleteOriginal=false\nSaveInfo\\InputDirIsOutputDir=false\n")
    folder = os.path.join(HOME, "nomacs")
    watch.start()
    p = subprocess.Popen([os.path.join(folder, "nomacs.exe"), "--batch", batch], cwd=folder, stdout=subprocess.DEVNULL)
    watch.p = psutil.Process(p.pid)
    try:
        return watch.finish(lambda: p.poll() is not None)
    finally:
        p.kill()


def faststone(files, kind, watch):
    item = {"jpg": "JPEG ", "png": "PNG", "tif": "TIFF", "webp": "WEBP"}[kind]
    p = subprocess.Popen([os.path.join(HOME, "faststone", "FSViewer.exe"), SET])
    try:
        h = wait(lambda: tops(p.pid, "FastStoneImageViewerMainForm"))[0]
        time.sleep(3)
        from pywinauto import Application
        from pywinauto.keyboard import send_keys
        Application(backend="win32").connect(process=p.pid).window(handle=h).set_focus()
        time.sleep(0.3)
        send_keys("{F3}")
        d = wait(lambda: tops(p.pid, "TBatchConvert"))[0]
        wait(lambda: any(u.IsWindowVisible(W.HWND(k)) for k in inside(d, "TPngBitBtn")))
        time.sleep(1)
        combo = [k for k in inside(d, "ComboBox") if "(*.jpg)" in text_of(k) and "(*.jpg;" not in text_of(k)]
        combo = combo or [k for k in inside(d, "ComboBox") if text_of(k).split(" ")[0] in ("PNG", "TIFF", "WEBP", "BMP")]  # (it keeps the last)
        choose(combo[0], item)
        time.sleep(0.5)
        # its two quality pages come at 90; the output folder's box is the edit without a text or with the last folder
        edits = [k for k in inside(d, "TTntEdit") if u.IsWindowVisible(W.HWND(k)) and not os.path.samefile(text_of(k) or OUT, SET)]
        set_text(edits[0], OUT)
        add = [k for k in inside(d, "TPngBitBtn")]
        add.sort(key=top_of)
        u.SendMessageW(add[3], BM_CLICK, 0, 0)  # Clear (the photo on the screen is in the list already), then Add All
        time.sleep(0.5)
        u.PostMessageW(add[1], BM_CLICK, 0, 0)
        time.sleep(1.5)
        watch.start(p.pid)
        u.PostMessageW(add[-1], BM_CLICK, 0, 0)  # Convert, the lowest
        return watch.finish()
    finally:
        p.kill()
        p.wait()


def top_of(h):
    r = W.RECT()
    u.GetWindowRect(W.HWND(h), C.byref(r))
    return r.top


def honeyview(files, kind, watch):
    p = subprocess.Popen([os.path.join(HOME, "honeyview", "Honeyview32.exe"), "/transform", *files])
    try:
        d = wait(lambda: tops(p.pid, "#32770"))[0]
        time.sleep(1.5)
        ids = {u.GetDlgCtrlID(W.HWND(k)): k for k in inside(d)}
        choose(ids[1184], {"jpg": "JPG", "png": "PNG", "webp": "WEBP"}[kind])
        if kind != "png":
            set_text(ids[1001], str(QUALITY))
        u.SendMessageW(ids[1139], BM_CLICK, 0, 0)  # Save to:
        set_text(ids[1141], OUT)
        u.SendMessageW(d, WM_COMMAND, 1141 | 0x300 << 16, ids[1141])
        time.sleep(0.3)
        watch.start(p.pid)
        u.PostMessageW(ids[1147], BM_CLICK, 0, 0)
        return watch.finish()
    finally:
        p.kill()
        p.wait()


def xnview(files, kind, watch, threads=False):
    from pywinauto import Desktop
    from pywinauto.keyboard import send_keys
    folder = os.path.join(HOME, "xnview")
    p = subprocess.Popen([os.path.join(folder, "xnviewmp.exe"), SET], cwd=folder)
    try:
        def main():
            return [w for w in Desktop(backend="uia").windows(process=p.pid) if w.element_info.class_name == "xnview"]

        w = wait(main)[0]
        time.sleep(5)  # (its thumbnails, and its news of an update)

        def dialog(name):
            return [x for x in w.children(control_type="Window") if name in (x.element_info.automation_id or "")]

        def by_id(x, name, kind_=None):
            return next(k for k in x.descendants(control_type=kind_) if (k.element_info.automation_id or "").endswith("." + name))

        for x in dialog("DlgUpdate"):
            by_id(x, "buttonBox.QPushButton", "Button").invoke()
            time.sleep(0.5)
        w.set_focus()
        by_id(w, "MyThumbListView", "List").set_focus()
        send_keys("^a")
        time.sleep(0.5)
        send_keys("^u")
        d = wait(lambda: dialog("ConvertDialog"))[0]
        time.sleep(0.5)
        tabs = d.descendants(control_type="TabItem")
        if str(len(files)) not in tabs[0].element_info.name:
            raise RuntimeError("the files are not all in its list: " + tabs[0].element_info.name)
        tabs[2].click_input()
        time.sleep(0.5)
        by_id(d, "rbDstFolder").click_input()
        edit = next(k for k in d.descendants(control_type="Edit") if "wDstFolder" in k.element_info.automation_id)
        edit.set_edit_text(OUT)
        wanted = {"jpg": "JPG", "png": "PNG", "tif": "TIF ", "webp": "WEBP", "jxl": "JXL"}[kind]
        combo = by_id(d, "cbFormat", "ComboBox")
        combo.click_input()
        time.sleep(0.4)
        send_keys(wanted, pause=0.02)  # (the open list goes to the item that starts with what is typed)
        send_keys("{ENTER}")
        time.sleep(0.4)
        if not combo.selected_text().startswith(wanted):
            raise ValueError(f"no type {wanted}: {combo.selected_text()}")
        spin = {"jpg": "sbJpegQuality", "webp": "sbQuality", "jxl": "sbQuality"}.get(kind)
        if spin:
            def options():
                by_id(d, "tbFormatSettings", "Button").click_input()
                return wait(lambda: [x for x in w.descendants(control_type="Window") if "DlgWriteSettings" in x.element_info.automation_id])[0]

            o = options()
            if kind != "jpg":
                by_id(o, "rbQuality", "RadioButton").click_input()  # (JPEG XL comes set to lossless)
            by_id(o, spin, "Spinner").iface_range_value.SetValue(QUALITY)
            next(k for k in o.descendants(control_type="Button") if "buttonBox" in k.element_info.automation_id).invoke()
            time.sleep(0.4)
            o = options()
            got = by_id(o, spin, "Spinner").iface_range_value.CurrentValue
            if got != QUALITY:
                raise ValueError(f"quality {got}")
            send_keys("{ESC}")
            time.sleep(0.4)
        box = by_id(d, "cbCore", "CheckBox")
        came = "on" if box.get_toggle_state() == 1 else "off"
        if (box.get_toggle_state() == 1) != threads:
            box.click_input()
        if threads:
            by_id(d, "cbOverwrite", "ComboBox").click_input()  # while it is to ask about a file that exists, it saves one at a time
            time.sleep(0.3)
            send_keys("{DOWN}{ENTER}")
            time.sleep(0.3)
            slider = by_id(d, "hsCore", "Slider")
            slider.set_focus()
            send_keys("{END}")
        time.sleep(0.4)
        watch.note = f"{combo.selected_text()}, {by_id(d, 'lCore').element_info.name if threads else 1} at once (the box came {came})"
        u.SetForegroundWindow(W.HWND(d.handle))
        go = by_id(d, "pbConvert", "Button")
        watch.start(p.pid)
        go.invoke()
        return watch.finish()
    finally:
        p.kill()
        p.wait()


VIEWERS = {
    "Deneb": (deneb, "jpg png tif webp jxl jph"),
    "XnViewMP": (xnview, "jpg png tif webp jxl"),
    "XnViewMP-mt": (lambda *a: xnview(*a, threads=True), "jpg png tif webp jxl"),
    "FastStone": (faststone, "jpg png tif webp"),
    "Honeyview": (honeyview, "jpg png webp"),
    "IrfanView": (irfanview, "jpg png tif"),
    "nomacs": (nomacs, "jpg png tif webp jxl"),
}


def make():
    from PIL import Image
    os.makedirs(SET, exist_ok=True)
    for i, p in enumerate(sorted(glob.glob(os.path.join(BENCH, "photos", "nav", "nav_*.jpg")))[:12], 1):
        Image.open(p).convert("RGB").save(os.path.join(SET, f"photo_{i:02d}.bmp"))
    print(len(os.listdir(SET)), "files,", sum(e.stat().st_size for e in os.scandir(SET)) / 1e6, "MB")


def run(a):
    files = sorted(glob.glob(os.path.join(SET, "*.bmp")))
    for f in files:  # in memory for everyone
        open(f, "rb").read()
    os.makedirs(os.path.dirname(CSV), exist_ok=True)
    new = not os.path.exists(CSV)
    with open(CSV, "a", newline="", encoding="utf-8") as f:
        table = csv.writer(f)
        if new:
            table.writerow(["viewer", "type", "seconds", "files", "MB", "memory MB", "done", "note"])
        for r in range(a.runs):
            for kind in a.types.split(","):
                for name in a.viewers.split(","):
                    go, kinds = VIEWERS[name]
                    if kind not in kinds.split():
                        continue
                    shutil.rmtree(OUT, ignore_errors=True)
                    os.makedirs(OUT)
                    watch = Observer(len(files), a.limit)
                    watch.note = ""
                    try:
                        seconds, done = go(files, kind, watch)
                    except Exception as e:  # noqa: BLE001 (one viewer's window that did not come up stops no other)
                        print(f"{name:12} {kind:5} {type(e).__name__}: {e}")
                        continue
                    size = sum(watch.state.values()) / 1e6
                    if watch.state:  # one of its files is kept, for a look at what it made (check)
                        os.makedirs(KEPT, exist_ok=True)
                        shutil.copy2(os.path.join(OUT, min(watch.state)), os.path.join(KEPT, f"{name}.{kind}"))
                    row = [name, kind, f"{seconds:.3f}", len(watch.state), f"{size:.1f}", watch.most >> 20, int(done), watch.note]
                    table.writerow(row)
                    f.flush()
                    print(f"{name:12} {kind:5} {seconds:8.2f} s  {len(watch.state):3} files {size:8.1f} MB  memory {watch.most >> 20:5} MB  {'' if done else 'NOT DONE'} {watch.note}")
                    time.sleep(1)


def check():
    """The first photo as each viewer saved it: its size, and how far its pixels are from the original's."""
    import numpy
    from PIL import Image
    Image.MAX_IMAGE_PIXELS = None
    cli = os.path.join(os.path.dirname(DENEB), "deneb-cli.exe")
    want = numpy.asarray(Image.open(min(glob.glob(os.path.join(SET, "*.bmp")))).convert("RGB")).astype(numpy.int16)
    for f in sorted(os.listdir(KEPT), key=lambda n: (n.rsplit(".", 1)[1], n)):
        p, raw = os.path.join(KEPT, f), os.path.join(HOME, "check.bmp")
        r = subprocess.run([cli, "encode", p, raw], capture_output=True, encoding="utf-8", errors="replace")  # (one decoder for all)
        if r.returncode:
            print(f"{f:20} {r.stdout.strip()}")
            continue
        d = numpy.asarray(Image.open(raw).convert("RGB")).astype(numpy.int16) - want
        mse = float((d.astype(numpy.float64) ** 2).mean())
        how = ""
        if f.endswith("jpg"):
            how = "sampling " + "x".join(map(str, Image.open(p).layer[0][1:3]))
        print(f"{f:20} {os.path.getsize(p) / 1e6:7.2f} MB  {'the same pixels' if not mse else f'PSNR {10 * numpy.log10(255 ** 2 / mse):.2f} dB'}  {how}")


def report():
    rows = {}
    with open(CSV, encoding="utf-8") as f:
        for r in csv.DictReader(f):
            rows.setdefault((r["type"], r["viewer"]), []).append(r)
    for (kind, name), l in sorted(rows.items()):
        good = [float(r["seconds"]) for r in l if r["done"] == "1"]
        print(f"{kind:5} {name:12} {statistics.median(good) if good else float('nan'):8.2f} s of {len(good)} ({len(l) - len(good)} not done)  {l[-1]['MB']:>7} MB  memory {max(int(r['memory MB']) for r in l)} MB")


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("what", choices=["make", "run", "check", "report"])
    ap.add_argument("--viewers", default=",".join(VIEWERS))
    ap.add_argument("--types", default="jpg,png,tif,webp,jxl,jph")
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--limit", type=float, default=300)
    ap.add_argument("--threads", type=int, default=0, help="keep the viewers to so many logical processors")
    ap.add_argument("--set", default=SET, help="another folder of BMPs")
    a = ap.parse_args()
    SET, THREADS = os.path.abspath(a.set), a.threads
    if THREADS:  # what this process may use, the viewers it starts may too
        psutil.Process().cpu_affinity(list(range(THREADS)))
        CSV = CSV.replace(".csv", f"-{THREADS}.csv")
    {"make": make, "run": lambda: run(a), "check": check, "report": report}[a.what]()
