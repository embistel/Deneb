"""Keeps the DICOM test files a format test needs, and the big ones; sends the rest to the Recycle Bin.

    samples/dicom/.venv/Scripts/python -I tools/dicom_prune.py           what would go, and why each kept file stays
    samples/dicom/.venv/Scripts/python -I tools/dicom_prune.py --apply   send those to the Recycle Bin

Reads samples/dicom/INDEX.json (tools/dicom_index.py writes it). For every case a reader has to handle (a transfer
syntax with each photometric interpretation, bit depth, sample layout and multi-frame; each LUT, palette, overlay,
functional group and offset-table case; each container oddity; each file damaged on purpose) the largest file that has
it is kept, with the original it can be checked against (WG04 REF, Aliza raw-RGB). Files of 20 MB and up and every
file in idc/, nema-wg12/ and openslide/ are kept as they are. Each set's pruned.txt lists what went;
tools/fetch_dicomset.py does not fetch those again (its --all does). Run tools/dicom_index.py again afterwards.
"""
import argparse
import ctypes
import json
import re
import sys
from collections import defaultdict
from ctypes import wintypes
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "samples" / "dicom"
KEEP_SETS = ("idc", "nema-wg12", "openslide")
BIG = 20_000_000


def note_features(note, ts):
    """One indexer note -> the cases it stands for (numbers dropped)."""
    if m := re.match(r"rescale ([-\d.e+]+)x([-+\d.e]+)", note):
        s, i = float(m[1]), float(m[2])
        return {("rescale",)} if (s, i) != (1, 0) else set()
    if note.startswith("window"):
        return {("window",)} | ({("multi-value window",)} if "(+" in note else set())
    if m := re.match(r"(shared|per frame) FG (window|rescale)", note):
        return {("functional groups", m[1], m[2])} | ({("per-frame values differ",)} if "differ" in note else set())
    if note.startswith("bad "):
        return {("bad value", note.split()[1])}
    if note.startswith("P-LUT"):
        return {("presentation LUT", note.split()[1])}
    if m := re.match(r"(\d+) fragments", note):
        return {("fragments per frame > 1", ts)}
    if note == "no BOT":
        return {("multi-frame without BOT",)}
    if note.startswith("matrix"):
        return {("whole-slide pyramid",)}
    if note == "lossy":
        return set()
    return {(note,)}  # VOI LUT seq, palette 8-bit / 16-bit, overlay, icon, ICC, TILED_FULL, 3D, LABEL, ...


def features(r):
    f = set()
    name = r["file"]
    base = name.rsplit("/", 1)[-1]
    if "error" in r:
        f.add(("unreadable", r["error"][:30]))
    if not r.get("preamble"):
        f.add(("no preamble",))
    if r.get("meta") is False:
        f.add(("no file meta",))
    if r.get("tiff_preamble"):
        f.add(("TIFF header in the preamble",))
    if r.get("wrapper"):
        f.add(("wrapped", r["wrapper"]))
    if "." not in base:
        f.add(("no extension",))
    if r.get("known_bad"):
        f.add(("damaged", name))
    kind = r.get("kind")
    if kind and kind != "image":
        f.add(("no image", kind, r.get("sop", "")))
    if kind == "image":
        ts, ph, spp, frames = r["ts"], r["photometric"], r["spp"], r["frames"]
        bits = (r["bits_allocated"], r["bits_stored"], r["signed"])
        f |= {("transfer syntax", ts), ("ts + photometric", ts, ph), ("ts + bits", ts, *bits),
              ("ts + samples", ts, spp, r.get("planar", 0)), ("photometric + bits", ph, *bits),
              ("pixel element", r["pixel_tag"])}
        if frames > 1:
            f.add(("ts + multi-frame", ts))
        if r["high_bit"] != r["bits_stored"] - 1:
            f.add(("high bit not stored - 1",))
        if "pydicom_error" in r:
            f.add(("pydicom cannot decode", ts))
        for n in r.get("notes", []):
            f |= note_features(n, ts)
        for tok in r.get("codestream", []):  # coding choices inside the frame: progression, interleave, predictor ...
            if m := re.match(r"levels (\d+)", tok):
                lev = int(m[1])
                tok = "levels 0" if lev == 0 else "levels 1-5" if lev <= 5 else "levels 6-10" if lev <= 10 else "levels 11+"
            elif tok.startswith("NEAR ") and tok != "NEAR 0":
                tok = "NEAR > 0"
            f.add(("codestream", ts, tok))
    return f


def partners(name, present):
    """The files a kept file needs: the original it is checked against, the good copy of a damaged file, the files a
    DICOMDIR lists (a patient CD's layout)."""
    top, *rest = name.split("/")
    image = rest[-1].split("_")[0] if rest else ""
    if top in ("wg04", "chafey-htj2k") and not name.startswith("wg04/REF/"):
        return [f"wg04/REF/{image}_UNC.zst"]
    if top == "aliza-color" and name != "aliza-color/raw-RGB.dcm":
        return ["aliza-color/raw-RGB.dcm"]
    if present[name].get("known_bad") and name.endswith(".dcm"):
        return [name[:-4] + "_fixed.dcm"]
    if present[name].get("kind") == "DICOMDIR":
        folder = name.rsplit("/", 1)[0] + "/"
        return [n for n in present if n.startswith(folder)]
    return []


def recycle(paths):
    """Moves paths to the Recycle Bin in one shell operation (undoable from Explorer)."""
    class SHFILEOPSTRUCTW(ctypes.Structure):
        _fields_ = [("hwnd", wintypes.HWND), ("wFunc", wintypes.UINT), ("pFrom", wintypes.LPCWSTR),
                    ("pTo", wintypes.LPCWSTR), ("fFlags", ctypes.c_ushort), ("fAnyOperationsAborted", wintypes.BOOL),
                    ("hNameMappings", ctypes.c_void_p), ("lpszProgressTitle", wintypes.LPCWSTR)]
    FO_DELETE, FOF_SILENT, FOF_NOCONFIRMATION, FOF_ALLOWUNDO, FOF_NOERRORUI = 3, 4, 0x10, 0x40, 0x400
    op = SHFILEOPSTRUCTW(None, FO_DELETE, "".join(str(p) + "\0" for p in paths) + "\0", None,
                         FOF_SILENT | FOF_NOCONFIRMATION | FOF_ALLOWUNDO | FOF_NOERRORUI, False, None, None)
    rc = ctypes.windll.shell32.SHFileOperationW(ctypes.byref(op))
    if rc or op.fAnyOperationsAborted:
        raise SystemExit(f"Recycle Bin move failed (0x{rc:x})")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--apply", action="store_true", help="send the files that are not kept to the Recycle Bin")
    args = ap.parse_args()
    recs = {r["file"]: r for r in json.loads((OUT / "INDEX.json").read_text(encoding="utf-8"))}
    why = defaultdict(list)
    by_feature = defaultdict(list)
    for name, r in recs.items():
        for feat in features(r):
            by_feature[feat].append(name)
        if name.split("/")[0] in KEEP_SETS:
            why[name].append("kept set")
        elif r["bytes"] >= BIG:
            why[name].append("20 MB or more")
    for feat, names in by_feature.items():
        best = max(names, key=lambda n: (recs[n]["bytes"], n))
        why[best].append(" ".join(str(x) for x in feat))
    for name in list(why):
        for p in partners(name, recs):
            if p in recs and p not in why:
                why[p].append(f"needed by {name}")
    gone = sorted(set(recs) - set(why))
    # the other libraries' helpers that came with their sets (.ts fixtures, scripts, dumps): not DICOM, not needed
    book = ("sha256.txt", "duplicates.txt", "pruned.txt", "SOURCE.json")
    for p in sorted(OUT.glob("*/**/*")):
        rel = p.relative_to(OUT).as_posix()
        if p.is_file() and not rel.startswith(".venv/") and rel not in recs and not rel.endswith(book) \
                and not p.name.startswith("README"):  # where the files come from: kept
            gone.append(rel)
            recs[rel] = {"bytes": p.stat().st_size}
    kept_bytes = sum(recs[n]["bytes"] for n in why)
    gone_bytes = sum(recs[n]["bytes"] for n in gone)
    for name in sorted(why):
        print(f"keep {recs[name]['bytes'] / 1e6:8.2f} MB  {name}  <- {'; '.join(sorted(why[name]))[:150]}")
    per_set = defaultdict(lambda: [0, 0])
    for n in gone:
        per_set[n.split("/")[0]][0] += 1
        per_set[n.split("/")[0]][1] += recs[n]["bytes"]
    for s, (k, b) in sorted(per_set.items()):
        print(f"goes {s:15} {k:4} files {b / 1e6:8.1f} MB")
    print(f"kept {len(why)} files {kept_bytes / 1e6:.1f} MB; goes {len(gone)} files {gone_bytes / 1e6:.1f} MB")
    if not args.apply or not gone:
        return 0
    recycle([OUT / n for n in gone if (OUT / n).exists()])
    for s in per_set:
        listed = OUT / s / "pruned.txt"
        prior = set(listed.read_text(encoding="utf-8").splitlines()[1:]) if listed.exists() else set()
        rel = sorted((prior | {n.split("/", 1)[1] for n in gone if n.split("/")[0] == s})
                     - {n.split("/", 1)[1] for n in why if n.split("/")[0] == s})  # kept now: off the list
        (OUT / s / "pruned.txt").write_text("# in the Recycle Bin: not needed for a format test (tools/dicom_prune.py)\n"
                                            + "\n".join(rel) + "\n", encoding="utf-8")
    print("moved to the Recycle Bin; run tools/dicom_index.py again")
    return 0


if __name__ == "__main__":
    sys.exit(main())
