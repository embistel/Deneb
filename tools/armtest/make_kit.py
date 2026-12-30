"""Puts everything a test on a Windows on ARM64 PC needs into one folder, and what the x64 build makes of it beside it.

    python tools/armtest/make_kit.py [--x64 build/release] [--arm64 build/release-arm64] [--samples samples]
                                     [--out build/armtest] [--zip]

Both builds from the same sources, each with deneb-simdops and deneb-simdtest (tools/simdtest/README.md) and deneb-cli.
The x64 one runs here, for the expected results; its programs go into the folder too, to run emulated on the ARM64 PC.
Copy the folder there and start run.cmd: run.ps1 does the test and packs a report.
"""
import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
PROGRAMS = ["deneb-cli.exe", "deneb-simdops.exe", "deneb-simdtest.exe"]
MB = 1 << 20
# Not pictures, and what a picture folder has beside them.
SKIP = {".md", ".txt", ".json", ".csv", ".py", ".c", ".cpp", ".h", ".cmd", ".html", ".sha256", ".zip", ".pdf", ".xml", ".ini",
        ".rst", ".exe", ".dll", ".chm", ".lic"}
# Lossy JPEG XL alone: libjxl's own NEON and AVX2 code approximate a few functions each in its way.
OFF_BY_ONE = {".jxl"}
# What is saved, and how: deneb-cli encode, the lossy ones at quality 90.
SAVES = [("png",), ("tif",), ("jph",), ("bmp",), ("jxl",), ("webp",), ("jpg",), ("jxl", "--lossy"), ("webp", "--lossy")]


def pick(root: Path, cap: int):
    """The pictures of the folder itself, and of each folder in it three of every type: small, middling and large. Of
    camera RAW one for each maker's folder and type, each a decoder of its own (larger ones too)."""
    chosen = [p for p in sorted(root.iterdir()) if p.is_file() and p.suffix.lower() not in SKIP and p.stat().st_size <= cap]
    for top in sorted(p for p in root.iterdir() if p.is_dir()):
        groups, raw = {}, top.name == "raw"
        for p in top.rglob("*"):
            if any(part.startswith(".") for part in p.relative_to(root).parts):
                continue  # (a Python environment beside the pictures)
            if p.is_file() and p.suffix.lower() not in SKIP and 0 < p.stat().st_size <= (3 * cap if raw else cap):
                key = (p.parent.name if raw else "", p.suffix.lower())
                groups.setdefault(key, []).append(p)
        for g in groups.values():
            g.sort(key=lambda p: (p.stat().st_size, str(p)))
            chosen += [g[0]] if raw else sorted({g[0], g[len(g) // 2], g[-1]})
    return chosen


def run(exe: Path, *args):
    r = subprocess.run([str(exe), *map(str, args)], capture_output=True, encoding="utf-8", errors="replace")
    return r.returncode, r.stdout


def saves(cli: Path, kit: Path, entries: list):
    """What the x64 build saves: of every kind of picture (its channels and samples) the largest here below 30 megapixels,
    as each type. The file's hash; where two processors may make different ones (lossy), the file itself too."""
    kinds = {}
    for e in entries:
        w, h, ch = map(int, e["size"].split("x")) if "error" not in e else (0, 0, 0)
        if 0 < w * h <= 30e6 and w * h > kinds.get((ch, e["type"]), (0,))[0]:
            kinds[ch, e["type"]] = (w * h, e["file"])
    made = []
    (kit / "expected/saves").mkdir()
    for _, source in kinds.values():
        for ext, *options in SAVES:
            name = f"{source}{'-lossy' if options else ''}.{ext}"
            to = kit / "expected/saves" / name
            code, out = run(cli, "encode", kit / "samples" / source, to, *options)
            entry = {"source": source, "file": name, "options": options}
            if code:
                entry["error"] = out.strip()
            else:
                entry.update(sha256=hashlib.sha256(to.read_bytes()).hexdigest(), bytes=to.stat().st_size,
                             pixels=run(cli, "hash", to, "--cpu", "--no-igpu")[1].split("\t")[0])
                if not options and ext != "jpg":
                    to.unlink()
            made.append(entry)
    return made


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--x64", type=Path, default=ROOT / "build/release")
    ap.add_argument("--arm64", type=Path, default=ROOT / "build/release-arm64")
    ap.add_argument("--samples", type=Path, default=ROOT / "samples")
    ap.add_argument("--out", type=Path, default=ROOT / "build/armtest")
    ap.add_argument("--exclude", action="append", default=[], help="samples whose path contains this stay out")
    ap.add_argument("--also", action="append", default=[], help="a sample to take whatever its size (a path in the folder, or a whole one)")
    ap.add_argument("--max-mb", type=int, default=10, help="no sample larger than this (camera RAW: three times)")
    ap.add_argument("--zip", action="store_true")
    a = ap.parse_args()
    for d in (a.x64, a.arm64):
        for p in PROGRAMS + ["Deneb.exe"]:
            if not (d / p).exists():
                sys.exit(f"{d / p} is missing: build it first (tools/simdtest/README.md)")

    kit = a.out / "Deneb-ARM64-test"
    if kit.exists():
        shutil.rmtree(kit)
    for name, src in (("arm64", a.arm64), ("x64", a.x64)):
        (kit / name).mkdir(parents=True)
        for f in [*map(src.joinpath, PROGRAMS), src / "Deneb.exe", src / "deneb_config.exe", src / "DenebThumb.dll", *src.glob("*.dll")]:
            if f.exists() and not f.name.startswith("nv"):  # (NVIDIA's: no such GPU there)
                shutil.copy2(f, kit / name / f.name)
    for f in (ROOT / "LICENSE", a.arm64 / "THIRD_PARTY_NOTICES.txt"):  # they go wherever the programs go
        if f.exists():
            shutil.copy2(f, kit / (f.stem + ".txt"))
    for f in a.arm64.glob("DenebSetup-*-arm64.exe"):
        shutil.copy2(f, kit / f.name)
    for f in ("run.cmd", "run.ps1", "README.txt"):
        shutil.copy2(HERE / f, kit / f)

    chosen = [p for p in pick(a.samples, a.max_mb * MB) if not any(x in str(p) for x in a.exclude)]
    chosen = list(dict.fromkeys(chosen + [a.samples / x for x in a.also]))
    expected = kit / "expected"
    expected.mkdir()
    cli = a.x64 / "deneb-cli.exe"

    def one(numbered):
        # Plain names, so no console's code page or path length is part of the test.
        i, p = numbered
        name = f"{i:03d}{p.suffix.lower()}"
        # (.nii.gz and the like: the type is in the name before)
        if p.suffix.lower() == ".gz":
            name = f"{i:03d}{Path(p.stem).suffix.lower()}.gz"
        to = kit / "samples" / name
        shutil.copy2(p, to)
        code, out = run(cli, "hash", to, "--cpu", "--no-igpu")
        line = out.strip().split("\t")
        entry = {"file": name, "from": p.relative_to(a.samples).as_posix() if p.is_relative_to(a.samples) else p.name, "mb": round(p.stat().st_size / MB, 2)}
        if code == 0 and len(line) == 4:
            if p.suffix.lower() in OFF_BY_ONE:  # its pixels too: the x64 program may not run there
                run(cli, "dump", to, expected / (name + ".raw"), "--cpu", "--no-igpu")
            if p.suffix.lower() == ".raf":  # X-Trans: this PC's GPU, whose colours the CPU's way has not
                pixels = expected / (name + ".gpu.raw")
                if "GPU X-Trans" not in run(cli, "dump", to, pixels, "--no-igpu")[1]:
                    pixels.unlink(missing_ok=True)
            entry.update(sha256=line[0], size=line[2], type=line[3], tolerance=1 if p.suffix.lower() in OFF_BY_ONE else 0)
        else:
            entry["error"] = line[-1]
            if p.stat().st_size > MB:  # a refusal needs no large file
                to.unlink()
                return None
        return entry

    (kit / "samples").mkdir()
    with ThreadPoolExecutor(4) as pool:  # (each decode uses the processor's threads itself)
        entries = [e for e in pool.map(one, enumerate(chosen, 1)) if e]
    (expected / "samples.json").write_text(json.dumps(entries, indent=1, ensure_ascii=False), encoding="utf-8")
    (expected / "saves.json").write_text(json.dumps(saves(cli, kit, entries), indent=1), encoding="utf-8")
    code, out = run(a.x64 / "deneb-simdops.exe")
    if code:
        sys.exit("deneb-simdops failed on x64")
    (expected / "simdops.txt").write_text(out, encoding="ascii")
    if run(a.x64 / "deneb-simdtest.exe", "write", expected / "simdtest.bin")[0]:
        sys.exit("deneb-simdtest failed on x64")
    size = sum(f.stat().st_size for f in kit.rglob("*") if f.is_file())
    print(f"{kit}: {len(entries)} samples ({sum('error' in e for e in entries)} that must fail), {size / MB:.0f} MB")
    if a.zip:
        print(shutil.make_archive(str(kit), "zip", a.out, kit.name))


if __name__ == "__main__":
    main()
