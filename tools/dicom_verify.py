"""Checks Deneb's DICOM reader against pydicom on every file under samples/dicom/ (INDEX.json, tools/dicom_index.py).

    samples/dicom/.venv/Scripts/python -I tools/dicom_verify.py [substring ...]

For each image file, its first, middle and last frame are decoded by deneb-cli (dump --page N, info --page N) and by
pydicom (or imagecodecs / zlib where pydicom 3 cannot, as dicom_index.py does), and compared in Deneb's terms: the
modality's values (Rescale Slope / Intercept applied, the frame's functional groups first), colour as RGB, a palette
looked up. Lossless transfer syntaxes must match exactly; lossy ones are reported with their PSNR and largest
difference (the decoders differ). Also checked: the page count, the file's window (the first Window Center / Width)
and the inversion (MONOCHROME1, Presentation LUT Shape INVERSE). Files without pixels and files damaged on purpose
must fail with a message, never crash.
"""
import json
import math
import subprocess
import sys
import tempfile
import warnings
from pathlib import Path

import numpy as np
import pydicom

sys.path.insert(0, str(Path(__file__).resolve().parent))
import dicom_index as di  # noqa: E402  (fallback_decode, KNOWN_BAD, TS)

ROOT = Path(__file__).resolve().parent.parent
BASE = ROOT / "samples" / "dicom"
CLI = ROOT / "build" / "release" / "deneb-cli.exe"
LOSSY = {"1.2.840.10008.1.2.4.50", "1.2.840.10008.1.2.4.51", "1.2.840.10008.1.2.4.53", "1.2.840.10008.1.2.4.55",
         "1.2.840.10008.1.2.4.81", "1.2.840.10008.1.2.4.91", "1.2.840.10008.1.2.4.93", "1.2.840.10008.1.2.4.203",
         "1.2.840.10008.1.2.4.111", "1.2.840.10008.1.2.4.112"}
CRASH = {3221225477, 3221225725, 3221226505, 3221225620}  # access violation, stack overflow, heap corruption, /0
# what the reader refuses on purpose, for now (its message)
NOT_YET = ("whole slide's tiles", "colour of 32 bits allocated")
# Files whose header misstates how their JPEG is coded: the reference is pydicom's reading of the coding the markers
# give. GDCM wrote YCbCr (component IDs 1,2,3) under RGB; the same pixel data is pydicom/SC_rgb_jpeg_lossy_gdcm.dcm
# as YBR_FULL, and only YCbCr gives its colour bars.
CODED_AS = {"pylibjpeg-data/JPEGBaseline/SC_rgb_jpeg_lossy_gdcm.dcm": "YBR_FULL"}


def cli(*args):
    r = subprocess.run([str(CLI), *map(str, args)], capture_output=True, timeout=600)
    return r.returncode, r.stdout.decode("utf-8", "replace").strip()


def parse_info(line):
    f = line.split("\t")
    w, h = map(int, f[1].split("x"))
    info = {"w": w, "h": h, "ch": int(f[2].split("=")[1]), "type": f[3], "format": f[5], "decoder": f[6]}
    for x in f[7:]:
        if x.startswith("window="):
            lo, hi = x[7:].split(" ", 1)[0].split("..")
            info["window"] = (float(lo), float(hi))
        elif x == "inverted":
            info["inverted"] = True
        elif x.startswith("page "):
            info["pages"] = int(x.split()[-1])
    return info


def item(seq, i):
    return seq[i] if seq is not None and len(seq) > i else None


def frame_values(ds, i):
    """Window (first centre / width, function), rescale of frame i: the frame's functional group, the shared one, the
    top level."""
    v = {"wc": None, "ww": None, "fn": "LINEAR", "slope": 1.0, "icpt": 0.0, "lut": None}

    def take(src):
        if src is None:
            return
        if "WindowCenter" in src and "WindowWidth" in src:
            wc, ww = src.WindowCenter, src.WindowWidth
            wc = wc[0] if isinstance(wc, pydicom.multival.MultiValue) else wc
            ww = ww[0] if isinstance(ww, pydicom.multival.MultiValue) else ww
            if wc is not None and ww is not None and str(wc) != "" and str(ww) != "":
                v["wc"], v["ww"] = float(wc), float(ww)
        if "VOILUTFunction" in src:
            v["fn"] = str(src.VOILUTFunction).upper()
        if "RescaleSlope" in src or "RescaleIntercept" in src:
            v["slope"] = float(src.get("RescaleSlope", 1) or 1)
            v["icpt"] = float(src.get("RescaleIntercept", 0) or 0)

    def groups(g):
        if g is None:
            return
        take(item(g.get("FrameVOILUTSequence"), 0))
        take(item(g.get("PixelValueTransformationSequence"), 0))

    take(ds)
    lut = item(ds.get("VOILUTSequence"), 0)
    d = lut.get("LUTDescriptor") if lut is not None else None
    if d is not None and len(d) >= 2:
        n = d[0] or 65536
        first = d[1]
        v["lut"] = (float(first), float(first + n - 1))
    groups(item(ds.get("SharedFunctionalGroupsSequence"), 0))
    groups(item(ds.get("PerFrameFunctionalGroupsSequence"), i))
    return v


def reference(ds, rec, i, cache):
    """Frame i as pydicom (or the fallback) decodes it: stored values, colour as pydicom gives it."""
    ts = rec["ts"]
    if ts not in di.ENCAPSULATED_UNKNOWN and ts != "1.2.840.10008.1.2.1.98":
        try:
            if rec["frames"] > 1:
                ds.pixel_array_options(index=i)
            if rec["file"] in CODED_AS:
                ds.PhotometricInterpretation = CODED_AS[rec["file"]]
                return np.asarray(ds.pixel_array), f"pydicom, read as {CODED_AS[rec['file']]}"
            return np.asarray(ds.pixel_array), "pydicom"
        except Exception as e:  # noqa: BLE001
            err = f"pydicom: {type(e).__name__}: {e}"
        else:
            err = ""
    else:
        err = ""
    if "all" not in cache:
        cache["all"] = di.fallback_decode(ds, ts, rec["frames"])
    a = np.asarray(cache["all"])
    if rec["frames"] > 1:
        a = a[i]
    # pydicom's reading of stored values: Bits Stored of them, sign-extended when Pixel Representation is 1
    bits = int(rec["bits_stored"] or rec["bits_allocated"])
    if a.dtype.kind in "ui" and rec["spp"] == 1 and bits < 64:
        u = a.astype(np.int64) & ((1 << bits) - 1)
        if rec["signed"]:
            u = np.where(u >= (1 << (bits - 1)), u - (1 << bits), u)
        a = u
    return a, "fallback" + (f" ({err[:80]})" if err else "")


def hp_transform(ds):
    """The HP colour transform a JPEG-LS frame says it was written with (its mrfx APP8 segment): 0 for none."""
    from pydicom.encaps import generate_frames
    frag = next(generate_frames(ds.PixelData, number_of_frames=int(ds.get("NumberOfFrames", 1) or 1)))
    k = frag.find(b"mrfx", 0, 2048)
    return frag[k + 4] if k > 0 and k + 4 < len(frag) else 0


def undo_hp(a, kind, bits):
    """pyjpegls hands the colour transform back as it was coded; CharLS (Deneb) undoes it, as ISO 14495-2 says."""
    m, half = 1 << bits, 1 << (bits - 1)
    a = a.astype(np.int64)
    r, g, b = a[..., 0], a[..., 1], a[..., 2]
    if kind == 1:  # HP1: R-G, G, B-G
        r, b = (r + g - half) % m, (b + g - half) % m
    elif kind == 2:  # HP2: R-G, G, B-(R+G)/2
        r = (r + g - half) % m
        b = (b + ((r + g) >> 1) - half) % m
    else:
        raise ValueError(f"HP{kind} colour transform: not undone here")
    return np.stack([r, g, b], -1)


def to_deneb(ds, rec, arr, v):
    """The reference in Deneb's representation: float64 values, (h, w) or (h, w, 3)."""
    pi = rec["photometric"]
    if pi == "PALETTE COLOR":
        from pydicom.pixels import apply_color_lut
        return np.asarray(apply_color_lut(arr, ds)).astype(np.float64)
    a = arr.astype(np.float64)
    if rec["spp"] == 1 and "Float" not in rec["pixel_tag"]:
        a = a * v["slope"] + v["icpt"]
    return a


def deneb_array(raw, info, spp):
    bps = {"u8": 1, "u16": 2, "f32": 4}[info["type"]]
    dt = {"u8": np.uint8, "u16": np.dtype("<u2"), "f32": np.dtype("<f4")}[info["type"]]
    a = np.frombuffer(raw, dtype=dt)
    ch = 3 if spp == 3 or info["ch"] == 3 else 1
    if a.size != info["w"] * info["h"] * ch:
        raise ValueError(f"dump of {len(raw)} bytes for {info['w']}x{info['h']}x{ch} {info['type']} ({bps} bytes)")
    return a.reshape((info["h"], info["w"], ch) if ch == 3 else (info["h"], info["w"])).astype(np.float64)


def expected_window(v):
    if v["wc"] is not None and v["ww"] is not None and v["ww"] > 0:
        c, w = v["wc"], v["ww"]
        if v["fn"] == "LINEAR_EXACT":
            return c - w / 2, c + w / 2
        lo, hi = c - 0.5 - (w - 1) / 2, c - 0.5 + (w - 1) / 2
        return lo, (hi if hi > lo else lo + 1)
    if v["lut"] and v["lut"][1] > v["lut"][0]:
        return v["lut"]
    return None


def check_image(rec, tmp):
    path = BASE / rec["file"]
    problems, notes = [], []
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")
        ds = pydicom.dcmread(path, force=True)
        if not rec.get("meta") or "TransferSyntaxUID" not in getattr(ds, "file_meta", {}):
            ds.file_meta = getattr(ds, "file_meta", None) or pydicom.dataset.FileMetaDataset()
            ds.file_meta.TransferSyntaxUID = rec["ts"]
    if rec["photometric"] == "PALETTE COLOR" and rec["ts"] == "1.2.840.10008.1.2.2":
        # pydicom reads a palette's 16-bit entries in the machine's byte order, a big-endian file's too (its
        # little-endian twin, OBXXXX1A_2frame, has them as Deneb reads them): its bytes swapped for it
        for c in ("Red", "Green", "Blue"):
            kw = f"{c}PaletteColorLookupTableData"
            if kw in ds and len(ds[kw].value) == 2 * (ds[f"{c}PaletteColorLookupTableDescriptor"].value[0] or 65536):
                ds[kw].value = np.frombuffer(ds[kw].value, ">u2").astype("<u2").tobytes()
    n = rec["frames"]
    frames = sorted({0, n // 2, n - 1})
    cache = {}
    lossy = rec["ts"] in LOSSY or "lossy" in rec.get("notes", [])
    worst_psnr = math.inf
    for i in frames:
        code, out = cli("info", path, "--page", i + 1)
        if code in CRASH:
            return [f"frame {i + 1}: deneb-cli crashed (0x{code:08X})"], notes
        if out.startswith("FAIL"):
            problems.append(f"frame {i + 1}: {out.split(chr(9))[-1]}")
            continue
        info = parse_info(out)
        if n > 1 and info.get("pages") != n:
            problems.append(f"pages {info.get('pages')} (the file has {n})")
        dump = tmp / "frame.raw"
        code, out2 = cli("dump", path, dump, "--page", i + 1)
        if code:
            problems.append(f"frame {i + 1}: dump {out2}")
            continue
        try:
            got = deneb_array(dump.read_bytes(), info, rec["spp"] if rec["photometric"] != "PALETTE COLOR" else 3)
        except ValueError as e:
            problems.append(f"frame {i + 1}: {e}")
            continue
        v = frame_values(ds, i)
        with warnings.catch_warnings():
            warnings.simplefilter("ignore")
            try:
                arr, how = reference(ds, rec, i, cache)
            except Exception as e:  # noqa: BLE001
                notes.append(f"no reference ({type(e).__name__}: {str(e)[:80]}); Deneb: {info['type']} {info['w']}x{info['h']}")
                continue
        if rec["spp"] == 3 and rec["ts"] in ("1.2.840.10008.1.2.4.80", "1.2.840.10008.1.2.4.81") and how == "pydicom":
            hp = hp_transform(ds)
            if hp:
                arr = undo_hp(arr, hp, int(rec["bits_stored"]))
                how += f", HP{hp} colour transform undone"
        ref = to_deneb(ds, rec, arr, v)
        if ref.ndim == 3 and ref.shape[2] == 1:
            ref = ref[:, :, 0]
        if ref.shape != got.shape:
            problems.append(f"frame {i + 1}: shape {got.shape}, reference {ref.shape} ({how})")
            continue
        if info["type"] == "f32":
            ref = ref.astype(np.float32).astype(np.float64)
        diff = np.abs(got - ref)
        mx = float(diff.max()) if diff.size else 0.0
        if mx:
            peak = max(float(np.max(ref)) - float(np.min(ref)), 1.0)
            mse = float(np.mean(diff ** 2))
            psnr = 10 * math.log10(peak * peak / mse) if mse else math.inf
            worst_psnr = min(worst_psnr, psnr)
            where = np.unravel_index(int(np.argmax(diff)), diff.shape)
            msg = (f"frame {i + 1}: max diff {mx:g} at {tuple(int(x) for x in where)} (Deneb {got[where]:g}, "
                   f"reference {ref[where]:g}), PSNR {psnr:.1f} dB, {np.count_nonzero(diff)} of {diff.size} differ ({how})")
            (notes if lossy and psnr >= 40 else problems).append(msg)
        # window and inversion (gray only)
        if rec["spp"] == 1 and rec["photometric"] != "PALETTE COLOR":
            want = expected_window(v)
            have = info.get("window")
            if want is None and have is not None:
                problems.append(f"frame {i + 1}: window {have} where the file has none")
            elif want is not None and (have is None or abs(have[0] - want[0]) > 1e-3 * max(1, abs(want[0])) or
                                       abs(have[1] - want[1]) > 1e-3 * max(1, abs(want[1]))):
                problems.append(f"frame {i + 1}: window {have}, expected {want}")
            inv = rec["photometric"] == "MONOCHROME1" or str(ds.get("PresentationLUTShape", "")).upper() == "INVERSE"
            if inv != bool(info.get("inverted")):
                problems.append(f"frame {i + 1}: inverted {bool(info.get('inverted'))}, expected {inv}")
    if lossy and worst_psnr < math.inf:
        notes.append(f"lossy: worst PSNR {worst_psnr:.1f} dB")
    return problems, notes


def main():
    want = sys.argv[1:]
    recs = json.loads((BASE / "INDEX.json").read_text(encoding="utf-8"))
    tally = {"ok": 0, "problem": 0, "refused": 0, "bad ok": 0, "not yet": 0}
    with tempfile.TemporaryDirectory() as t:
        tmp = Path(t)
        for rec in recs:
            if want and not any(w in rec["file"] for w in want):
                continue
            path = BASE / rec["file"]
            kind = rec.get("kind")
            bad = rec["file"] in di.KNOWN_BAD
            if kind != "image":
                code, out = cli("info", path)
                if code in CRASH:
                    print(f"CRASH  {rec['file']}: 0x{code:08X}")
                    tally["problem"] += 1
                elif out.startswith("FAIL"):
                    tally["refused"] += 1
                    print(f"refused {rec['file']}: {out.split(chr(9))[-1]}")
                elif bad:  # damaged on purpose: what can be read of it
                    tally["bad ok"] += 1
                    print(f"bad ok {rec['file']} ({di.KNOWN_BAD[rec['file']]}): opened, {out.split(chr(9))[7]}")
                else:
                    tally["problem"] += 1
                    print(f"OPENED {rec['file']} ({kind}): {out[:160]}")
                continue
            try:
                problems, notes = check_image(rec, tmp)
            except subprocess.TimeoutExpired:
                problems, notes = ["timed out"], []
            if bad:
                status = "bad ok" if not any("crashed" in p for p in problems) else "problem"
                tally[status] += 1
                print(f"{'bad ok' if status == 'bad ok' else 'CRASH '} {rec['file']} ({di.KNOWN_BAD[rec['file']]}): "
                      f"{'; '.join(problems + notes)[:300]}")
                continue
            if problems and all(any(n in p for n in NOT_YET) for p in problems):
                tally["not yet"] += 1
                print(f"not yet {rec['file']}: {problems[0]}")
                continue
            tally["problem" if problems else "ok"] += 1
            line = f"{'OK    ' if not problems else 'FAIL  '} {rec['file']} [{rec['ts_name']}, {rec['photometric']}, {rec['frames']} fr]"
            if problems or notes:
                line += ": " + "; ".join(problems + notes)
            print(line[:600])
    print(" ".join(f"{k}={v}" for k, v in tally.items()))
    return 1 if tally["problem"] else 0


if __name__ == "__main__":
    sys.exit(main())
