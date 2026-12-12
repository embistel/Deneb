"""Astro viewer benchmark (Deneb, Tenmon, AstroViewer), measured from outside the same way for every viewer: the
screen is captured while it works. tools/bench/run.sh runs the whole set; see tools/bench/README.md.

    python bench.py open  <viewer> <out.json> <file> [runs] [--bayer]           launch with the file -> settled
    python bench.py nav   <viewer> <out.json> <first file> [steps] [--bayer]    the next-image key, step by step
    python bench.py burst <viewer> <out.json> <first file> [n] [gap s] [--bayer] n presses fast, forth and back, twice
    python bench.py shot  <viewer> <out dir> <file>... [--bayer]                the settled window of each file, as PNG

Settled: the picture in the view area no longer changes (2 s for open, 1 s for a step, 1.5 s after a burst); its time
is that of the first capture from which every later one is the same picture. The window is put at the same place and
size (topmost) as soon as it appears, and put back whenever it moves or something covers it; the pointer is moved off.
--bayer: the file is a colour filter array; Tenmon's debayer button is then pressed after the picture settles.

Run it in the foreground and leave the PC alone: any input from the mouse or keyboard aborts the measurement, which
starts again (its viewer closed) once the PC has been idle for 20 s. Only processes this script starts are closed
(WM_CLOSE, then terminate after 5 s).

The viewers: DENEB_EXE (default build/release/Deneb.exe), TENMON_EXE (default build/astrobench/tenmon/tenmon.exe),
ASTROVIEWER_EXE (default the per-user install in %LOCALAPPDATA%\\AstroViewer).
"""
import ctypes
import json
import os
import subprocess
import sys
import time
from ctypes import wintypes
from pathlib import Path

import mss
import numpy as np
import psutil

ctypes.windll.shcore.SetProcessDpiAwareness(2)
sys.stdout.reconfigure(encoding="utf-8")
sys.stderr.reconfigure(encoding="utf-8")
user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.windll.kernel32
user32.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.UINT]
user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.IsZoomed.argtypes = [wintypes.HWND]
user32.IsIconic.argtypes = [wintypes.HWND]
user32.IsWindowVisible.argtypes = [wintypes.HWND]
user32.GetWindow.argtypes = [wintypes.HWND, wintypes.UINT]
user32.GetWindow.restype = wintypes.HWND
user32.GetTopWindow.argtypes = [wintypes.HWND]
user32.GetTopWindow.restype = wintypes.HWND
user32.GetForegroundWindow.restype = wintypes.HWND
user32.SetForegroundWindow.argtypes = [wintypes.HWND]
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
user32.WindowFromPoint.argtypes = [wintypes.POINT]
user32.WindowFromPoint.restype = wintypes.HWND
user32.GetAncestor.argtypes = [wintypes.HWND, wintypes.UINT]
user32.GetAncestor.restype = wintypes.HWND
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.AttachThreadInput.argtypes = [wintypes.DWORD, wintypes.DWORD, wintypes.BOOL]

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "build" / "astrobench"
LOCAL = Path(os.environ.get("LOCALAPPDATA", Path.home() / "AppData" / "Local"))
VIEWERS = {
    "deneb": {"exe": os.environ.get("DENEB_EXE", str(ROOT / "build" / "release" / "Deneb.exe")),
              "next": [0x27], "prev": [0x25]},
    "tenmon": {"exe": os.environ.get("TENMON_EXE", str(WORK / "tenmon" / "tenmon.exe")),
               "next": [0x27], "prev": [0x25]},
    # Ctrl+arrows: AstroViewer's Next / Previous Image.
    "astroviewer": {"exe": os.environ.get("ASTROVIEWER_EXE", str(LOCAL / "AstroViewer" / "current" / "AstroViewer.App.exe")),
                    "next": [0x11, 0x27], "prev": [0x11, 0x25]},
}
# Where the picture is, as fractions of the window (inside the image view of every viewer's layout).
VIEW = {"deneb": (0.30, 0.25, 0.70, 0.75), "tenmon": (0.40, 0.25, 0.80, 0.75), "astroviewer": (0.20, 0.25, 0.55, 0.65)}
WX, WY, WW, WH = 40, 40, 1800, 1100  # physical pixels

WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


class LASTINPUTINFO(ctypes.Structure):
    _fields_ = [("cbSize", wintypes.UINT), ("dwTime", wintypes.DWORD)]


_ours = [kernel32.GetTickCount()]


def injected():
    _ours[0] = kernel32.GetTickCount()


def user_input_since(tick):
    """Input that is not ours came after `tick` (GetTickCount ms)."""
    li = LASTINPUTINFO(ctypes.sizeof(LASTINPUTINFO), 0)
    user32.GetLastInputInfo(ctypes.byref(li))
    return li.dwTime > max(tick, _ours[0] + 300)


class Busy(Exception):
    pass


def wait_idle(quiet=20):
    """Waits until nobody has touched the mouse or keyboard for `quiet` s."""
    said = False
    while True:
        li = LASTINPUTINFO(ctypes.sizeof(LASTINPUTINFO), 0)
        user32.GetLastInputInfo(ctypes.byref(li))
        idle = (kernel32.GetTickCount() - li.dwTime) / 1000
        if idle >= quiet and not user_input_since(kernel32.GetTickCount() - int(quiet * 1000)):
            return
        if not said:
            print("waiting: the PC is in use", flush=True)
            said = True
        time.sleep(2)


def windows_of(pid):
    found = []

    def cb(h, _):
        p = wintypes.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(h):
            r = wintypes.RECT()
            user32.GetWindowRect(h, ctypes.byref(r))
            if r.right - r.left > 300 and r.bottom - r.top > 200 and not user32.GetWindow(h, 4):  # no owner
                found.append(h)
        return True

    user32.EnumWindows(WNDENUMPROC(cb), 0)
    return found


TOPMOST = [True]


def front(h):
    """The window at its place and size, in front (always on top while TOPMOST), with the focus."""
    if user32.IsZoomed(h) or user32.IsIconic(h):
        user32.ShowWindow(h, 9)  # restore (not maximised)
    user32.SetWindowPos(h, wintypes.HWND(-1 if TOPMOST[0] else 0), WX, WY, WW, WH, 0x0040)
    fg = user32.GetForegroundWindow()
    if fg != h:
        t1 = user32.GetWindowThreadProcessId(fg, None)
        t2 = kernel32.GetCurrentThreadId()
        user32.AttachThreadInput(t2, t1, True)
        user32.SetForegroundWindow(h)
        user32.AttachThreadInput(t2, t1, False)
    park()


def park():
    """The pointer off the window (only when it is over it), so that no hover shows in the picture."""
    pt = wintypes.POINT()
    user32.GetCursorPos(ctypes.byref(pt))
    if WX <= pt.x < WX + WW and WY <= pt.y < WY + WH:
        user32.SetCursorPos(WX + WW + 200, WY + WH + 150)
        injected()


class KEYBDINPUT(ctypes.Structure):
    _fields_ = [("wVk", wintypes.WORD), ("wScan", wintypes.WORD), ("dwFlags", wintypes.DWORD),
                ("time", wintypes.DWORD), ("dwExtraInfo", ctypes.c_size_t)]


class INPUT(ctypes.Structure):
    class _U(ctypes.Union):
        _fields_ = [("ki", KEYBDINPUT), ("pad", ctypes.c_byte * 32)]
    _anonymous_ = ("u",)
    _fields_ = [("type", wintypes.DWORD), ("u", _U)]


def press(vks):
    seq = []
    for vk in vks:
        seq.append((vk, 0x0001 if vk in (0x25, 0x26, 0x27, 0x28) else 0))
    for vk in reversed(vks):
        seq.append((vk, 0x0002 | (0x0001 if vk in (0x25, 0x26, 0x27, 0x28) else 0)))
    arr = (INPUT * len(seq))()
    for i, (vk, fl) in enumerate(seq):
        arr[i].type = 1
        arr[i].ki = KEYBDINPUT(vk, user32.MapVirtualKeyW(vk, 0), fl, 0, 0)  # with its scan code, as a keyboard sends it
    user32.SendInput(len(seq), arr, ctypes.sizeof(INPUT))
    injected()


def title(h):
    buf = ctypes.create_unicode_buffer(512)
    user32.GetWindowTextW(h, buf, 512)
    return buf.value


def click(x, y):
    user32.SetCursorPos(x, y)
    user32.mouse_event(0x0002, 0, 0, 0, 0)
    user32.mouse_event(0x0004, 0, 0, 0, 0)
    injected()
    time.sleep(0.05)
    park()


def tenmon_debayer_button():
    """Tenmon's Debayer CFA toolbar button, third from the right (it does not keep the toggle between runs)."""
    return WX + WW - 154, WY + 133


def tenmon_debayer_on(sct):
    x, y = tenmon_debayer_button()
    a = np.asarray(sct.grab({"left": x - 23, "top": y - 3, "width": 4, "height": 6}))[:, :, :3].astype(int)
    b, g, r = a[..., 0].mean(), a[..., 1].mean(), a[..., 2].mean()
    return bool(b > 120 and r < 60)  # the blue of a checked button


def focus(h):
    """Puts the window in front with the keyboard focus; a click on its title bar when Windows refuses the switch.
    True when it has the focus."""
    front(h)
    for _ in range(3):
        if user32.GetForegroundWindow() == h:
            return True
        click(WX + WW // 2, WY + 18)
        time.sleep(0.15)
    return user32.GetForegroundWindow() == h


def grab(sct, region):
    a = np.asarray(sct.grab(region))[:, :, :3]
    return a[::2, ::2].astype(np.int16)


def view_region(name):
    fx0, fy0, fx1, fy1 = VIEW[name]
    return {"left": WX + int(WW * fx0), "top": WY + int(WH * fy0), "width": int(WW * (fx1 - fx0)), "height": int(WH * (fy1 - fy0))}


def on_top(h, region):
    """The window is what is seen at the corners and the middle of the region."""
    xs = (region["left"] + 2, region["left"] + region["width"] // 2, region["left"] + region["width"] - 3)
    ys = (region["top"] + 2, region["top"] + region["height"] // 2, region["top"] + region["height"] - 3)
    for x in xs:
        for y in ys:
            w = user32.WindowFromPoint(wintypes.POINT(x, y))
            if not w or user32.GetAncestor(w, 2) != h:
                r = user32.GetAncestor(w, 2) if w else None
                pid = wintypes.DWORD()
                user32.GetWindowThreadProcessId(r, ctypes.byref(pid))
                cls = ctypes.create_unicode_buffer(128)
                user32.GetClassNameW(r, cls, 128)
                rc = wintypes.RECT()
                user32.GetWindowRect(r, ctypes.byref(rc))
                LAST_COVER[0] = f"at {(x, y)}: {cls.value} {title(r)[:40]!r} pid {pid.value} {(rc.left, rc.top, rc.right, rc.bottom)}"
                LAST_COVER[0] += " | z: " + zorder(h)
                return False
    return True


LAST_COVER = [""]


def zorder(h):
    """The first visible windows from the top, with their topmost flag, and where the viewer's window is."""
    user32.GetWindowLongPtrW.restype = ctypes.c_ssize_t
    rows = []
    w = user32.GetTopWindow(None)
    i = 0
    while w and len(rows) < 8:
        if user32.IsWindowVisible(w):
            rc = wintypes.RECT(); user32.GetWindowRect(w, ctypes.byref(rc))
            if rc.right - rc.left > 300:
                ex = user32.GetWindowLongPtrW(w, -20)
                rows.append(f"{'*' if w == h else ''}{title(w)[:16]!r}{' T' if ex & 8 else ''}")
        if w == h:
            break
        w = user32.GetWindow(w, 2); i += 1
    return " > ".join(rows)


def placed(h):
    r = wintypes.RECT()
    user32.GetWindowRect(h, ctypes.byref(r))
    return (r.left, r.top, r.right - r.left, r.bottom - r.top) == (WX, WY, WW, WH) and not user32.IsZoomed(h)


def moved(a, b):
    """Any visible change: on average, or in a few pixels (stars of another frame over the same sky)."""
    d = np.abs(a - b)
    return d.mean() > 0.3 or (d > 24).mean() > 2e-5


def same(a, b):
    """The same picture: no star that is not in both."""
    d = np.abs(a - b)
    return d.mean() < 1.0 and (d > 24).mean() < 2e-5


def settle(sct, region, t0, quiet, timeout, until_changed_from=None, h=None):
    """Captures until the picture has been still for `quiet` s (and differs from until_changed_from, if given).
    h: the window, put back in its place whenever the viewer moves or sizes it.
    Returns the time of the first capture from which the picture is the final one, and the captures."""
    frames = []
    last_change = time.perf_counter()
    prev = None
    changed = until_changed_from is None
    covered = 0
    start_tick = kernel32.GetTickCount()
    while True:
        now = time.perf_counter()
        if user_input_since(start_tick):
            raise Busy()
        if h and (not placed(h) or not on_top(h, region)):
            front(h)
            last_change = time.perf_counter()
            covered += 1
            if covered > 200:
                print("covered: the window is not on top;", LAST_COVER[0], "placed", placed(h), flush=True)
                return None, frames
        f = grab(sct, region)
        frames.append((now, f))
        if prev is not None and moved(f, prev):
            last_change = now
        if not changed and not same(f, until_changed_from):
            changed = True
        prev = f
        if changed and now - last_change >= quiet and f.std() > 3:
            break
        if now - t0 > timeout:
            return None, frames
    final = frames[-1][1]
    k = len(frames) - 1
    while k > 0 and same(frames[k - 1][1], final):
        k -= 1
    return frames[k][0] - t0, frames


LIVE = []


def launch(name, file):
    v = VIEWERS[name]
    t0 = time.perf_counter()
    proc = subprocess.Popen([v["exe"], str(file)])
    LIVE.append(proc)
    h = None
    while time.perf_counter() - t0 < 30:
        ws = windows_of(proc.pid)
        if ws:
            h = ws[0]
            break
        time.sleep(0.005)
    t_window = time.perf_counter() - t0
    if h:
        front(h)
    return proc, h, t0, t_window


def close(proc, h):
    if proc.poll() is None:
        if not h:
            ws = windows_of(proc.pid)
            h = ws[0] if ws else None
        if h:
            user32.PostMessageW(h, 0x0010, 0, 0)
        try:
            proc.wait(5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(5)
    if proc in LIVE:
        LIVE.remove(proc)


def attempt(fn, tries=6):
    """fn() once nobody uses the PC; again from the start (its viewer closed) when someone does meanwhile."""
    for _ in range(tries):
        wait_idle()
        try:
            return fn()
        except Busy:
            print("interrupted: the PC was used; again", flush=True)
            for proc in list(LIVE):
                close(proc, None)
    raise RuntimeError("the PC was in use every time")


def peak_mb(proc):
    try:
        m = psutil.Process(proc.pid).memory_info()
        return round(m.peak_wset / 2**20), round(m.private / 2**20)
    except psutil.Error:
        return None, None


def tenmon_debayer(sct, h, region, cur):
    """Turns Tenmon's debayer on; the time until the picture settles in colour (None if it did not change)."""
    front(h)
    time.sleep(0.2)
    ts = time.perf_counter()
    click(*tenmon_debayer_button())
    t, frames = settle(sct, region, ts, 1.5, 30, until_changed_from=cur, h=h)
    return t, frames


def astroviewer_select(sct, h, region):
    """AstroViewer opened from the command line (as from Explorer) does nothing on Next / Previous Image, by key or
    menu, until an image has been opened from its gallery; and Ctrl+arrows only move the gallery's focus while the
    gallery has it. So: the second thumbnail is opened, then the image is clicked. The steps start from file 2."""
    cur = grab(sct, region)
    focus(h)
    click(WX + 365, WY + 925)
    t, frames = settle(sct, region, time.perf_counter(), 1.5, 30, until_changed_from=cur, h=h)
    # The gallery keeps the keyboard focus after that click; opening and closing the View menu takes it away.
    TOPMOST[0] = False  # the menu is a window of its own, which would open under an always-on-top one
    focus(h)
    click(WX + 124, WY + 68)
    time.sleep(0.6)
    press([0x1B])
    time.sleep(0.4)
    TOPMOST[0] = True
    focus(h)
    t, frames = settle(sct, region, time.perf_counter(), 1.0, 30, h=h)
    return frames


def run_open(name, file, runs, bayer=False):
    out = []
    with mss.MSS() as sct:
        def one(r):
            proc, h, t0, tw = launch(name, file)
            region = view_region(name)
            t, frames = settle(sct, region, t0, 2.0, 90, h=h)
            row = {"run": r + 1, "window_s": round(tw, 3), "settled_s": None if t is None else round(t, 3)}
            if bayer and name == "tenmon" and t is not None:
                td, frames = tenmon_debayer(sct, h, region, frames[-1][1])
                row["debayer_click_s"] = None if td is None else round(td, 3)
                row["debayer_on"] = tenmon_debayer_on(sct)
            row["peak_ws_mb"], row["private_mb"] = peak_mb(proc)
            close(proc, h)
            return row
        for r in range(runs):
            out.append(attempt(lambda: one(r)))
            print(name, Path(file).name, out[-1], flush=True)
            time.sleep(1.0)
    return out


def run_nav(name, file, steps, bayer=False):
    def whole():
        res = {"steps": []}
        with mss.MSS() as sct:
            proc, h, t0, tw = launch(name, file)
            region = view_region(name)
            t, frames = settle(sct, region, t0, 2.0, 90, h=h)
            res["open_s"] = None if t is None else round(t, 3)
            if bayer and name == "tenmon":
                td, frames = tenmon_debayer(sct, h, region, frames[-1][1])
                res["debayer_click_s"], res["debayer_on"] = None if td is None else round(td, 3), tenmon_debayer_on(sct)
            if name == "astroviewer":
                frames = astroviewer_select(sct, h, region)
            cur = frames[-1][1]
            for i in range(steps):
                if not focus(h):
                    res["focus_failed"] = res.get("focus_failed", 0) + 1
                time.sleep(0.3)
                ts = time.perf_counter()
                press(VIEWERS[name]["next"])
                t, frames = settle(sct, region, ts, 1.0, 30, until_changed_from=cur, h=h)
                res["steps"].append(None if t is None else round(t, 3))
                res.setdefault("titles", []).append(title(h))
                print(name, "step", i + 1, res["steps"][-1], res["titles"][-1], flush=True)
                if t is None:
                    break
                cur = frames[-1][1]
            res["peak_ws_mb"], res["private_mb"] = peak_mb(proc)
            close(proc, h)
        return res
    res = attempt(whole)
    s = [x for x in res["steps"] if x is not None]
    if s:
        res["median_s"] = round(float(np.median(s)), 3)
        res["p95_s"] = round(float(np.percentile(s, 95)), 3)
    return res


def run_burst(name, file, n, rounds, bayer=False, gap=0.04):
    """n presses of the next key `gap` s apart, then n of the previous key, `rounds` times: the time until the picture
    settles (still for 1.5 s) from the last press and from the first, and the window title then."""
    def whole():
        res = {"bursts": [], "gap_s": gap}
        with mss.MSS() as sct:
            proc, h, t0, tw = launch(name, file)
            region = view_region(name)
            t, frames = settle(sct, region, t0, 2.0, 90, h=h)
            if bayer and name == "tenmon":
                td, frames = tenmon_debayer(sct, h, region, frames[-1][1])
            if name == "astroviewer":
                frames = astroviewer_select(sct, h, region)
            cur = frames[-1][1]
            for r in range(rounds):
                for key in ("next", "prev"):
                    if not focus(h):
                        res["focus_failed"] = res.get("focus_failed", 0) + 1
                    time.sleep(0.5)
                    tf = time.perf_counter()
                    for i in range(n):
                        if i:
                            time.sleep(gap)
                        press(VIEWERS[name][key])
                    ts = time.perf_counter()
                    t, frames = settle(sct, region, ts, 1.5, 60, until_changed_from=cur, h=h)
                    res["bursts"].append({"key": key, "after_last_s": None if t is None else round(t, 3),
                                          "from_first_s": None if t is None else round(t + ts - tf, 3), "title": title(h)})
                    print(name, res["bursts"][-1], flush=True)
                    if t is None:
                        break
                    cur = frames[-1][1]
            res["peak_ws_mb"], res["private_mb"] = peak_mb(proc)
            close(proc, h)
        return res
    return attempt(whole)


def run_shot(name, outdir, files, bayer=False):
    from PIL import Image
    outdir = Path(outdir)
    outdir.mkdir(parents=True, exist_ok=True)
    res = {}
    with mss.MSS() as sct:
        def one(f):
            proc, h, t0, tw = launch(name, f)
            t, frames = settle(sct, view_region(name), t0, 2.0, 15, h=h)
            if bayer and name == "tenmon" and t is not None:
                tenmon_debayer(sct, h, view_region(name), frames[-1][1])
            img = np.asarray(sct.grab({"left": WX, "top": WY, "width": WW, "height": WH}))[:, :, 2::-1]
            Image.fromarray(np.ascontiguousarray(img)).save(outdir / (Path(f).name + ".png"))
            ttl = title(h) if h else ""
            close(proc, h)
            return t, ttl
        for f in files:
            t, ttl = attempt(lambda: one(f))
            res[Path(f).name] = {"s": None if t is None else round(t, 3), "title": ttl}
            print(name, Path(f).name, res[Path(f).name], flush=True)
            time.sleep(0.5)
    return res


if __name__ == "__main__":
    args = sys.argv[1:]
    bayer = "--bayer" in args
    args = [a for a in args if a != "--bayer"]
    mode, name, out = args[0], args[1], args[2]
    if not Path(VIEWERS[name]["exe"]).is_file():
        sys.exit(f"{name}: {VIEWERS[name]['exe']} is not there; set {name.upper()}_EXE")
    if mode == "open":
        r = run_open(name, args[3], int(args[4]) if len(args) > 4 else 5, bayer)
    elif mode == "burst":
        r = run_burst(name, args[3], int(args[4]) if len(args) > 4 else 10, 2, bayer, float(args[5]) if len(args) > 5 else 0.04)
    elif mode == "nav":
        r = run_nav(name, args[3], int(args[4]) if len(args) > 4 else 19, bayer)
    else:
        r = run_shot(name, out, args[3:], bayer)
        out = str(Path(out) / "times.json")
    Path(out).write_text(json.dumps(r, indent=1))
