"""Reads every DICOM file under samples/dicom/ and writes samples/dicom/INDEX.md and INDEX.json from what the files
say (transfer syntax, size, photometric interpretation, bits, LUTs, fragments) and from a reference decode.

    samples/dicom/.venv/Scripts/python -I tools/dicom_index.py

Needs pydicom 3 and its decoders, best in a venv of their own (not the Python that tools/corpus.py uses):

    python -m venv samples/dicom/.venv
    samples/dicom/.venv/Scripts/python -m pip install pydicom numpy pylibjpeg pylibjpeg-openjpeg pylibjpeg-libjpeg
        pylibjpeg-rle pyjpegls imagecodecs

The reference decode is pydicom's pixel_array (frames, rows, columns, samples; stored values, before Rescale, LUTs or
windowing), or for transfer syntaxes pydicom 3.0 does not know (JPEG XL, Deflated Image Frame Compression) each frame
through imagecodecs or zlib. Its hash is the SHA-256 of those values packed little-endian in that order. Multi-frame
files of more than 256 MB of pixels are decoded for their first frame only. The files come from tools/fetch_dicomset.py.
"""
import gzip
import hashlib
import io
import json
import struct
import sys
import warnings
import zlib
from pathlib import Path

import numpy as np
import pydicom
from pydicom.uid import UID

ROOT = Path(__file__).resolve().parent.parent
BASE = ROOT / "samples" / "dicom"
SKIP_SUFFIX = {".ts", ".py", ".md", ".rst", ".json", ".txt", ".sh", ".mjs", ".icc", ".dump", ".zip", ".part"}
BIG = 256 << 20

TS = {
    "1.2.840.10008.1.2": "Implicit VR LE",
    "1.2.840.10008.1.2.1": "Explicit VR LE",
    "1.2.840.10008.1.2.1.98": "Encapsulated Uncompressed",
    "1.2.840.10008.1.2.1.99": "Deflated Explicit VR LE",
    "1.2.840.10008.1.2.2": "Explicit VR BE",
    "1.2.840.10008.1.2.4.50": "JPEG Baseline",
    "1.2.840.10008.1.2.4.51": "JPEG Extended (12-bit)",
    "1.2.840.10008.1.2.4.53": "JPEG Spectral (6/8, retired)",
    "1.2.840.10008.1.2.4.55": "JPEG Full Progression (10/12, retired)",
    "1.2.840.10008.1.2.4.57": "JPEG Lossless P14",
    "1.2.840.10008.1.2.4.70": "JPEG Lossless SV1",
    "1.2.840.10008.1.2.4.80": "JPEG-LS Lossless",
    "1.2.840.10008.1.2.4.81": "JPEG-LS Near-Lossless",
    "1.2.840.10008.1.2.4.90": "JPEG 2000 Lossless",
    "1.2.840.10008.1.2.4.91": "JPEG 2000",
    "1.2.840.10008.1.2.4.92": "JPEG 2000 Part 2 MC Lossless",
    "1.2.840.10008.1.2.4.93": "JPEG 2000 Part 2 MC",
    "1.2.840.10008.1.2.4.100": "MPEG-2 MP@ML",
    "1.2.840.10008.1.2.4.102": "MPEG-4 AVC",
    "1.2.840.10008.1.2.4.107": "HEVC Main",
    "1.2.840.10008.1.2.4.110": "JPEG XL Lossless",
    "1.2.840.10008.1.2.4.111": "JPEG XL JPEG Recompression",
    "1.2.840.10008.1.2.4.112": "JPEG XL",
    "1.2.840.10008.1.2.4.201": "HTJ2K Lossless",
    "1.2.840.10008.1.2.4.202": "HTJ2K Lossless RPCL",
    "1.2.840.10008.1.2.4.203": "HTJ2K",
    "1.2.840.10008.1.2.5": "RLE Lossless",
    "1.2.840.10008.1.2.8.1": "Deflated Image Frame Compression",
}
# damaged on purpose, as their sources say (pydicom's README.txt, pylibjpeg-data's __init__.py)
KNOWN_BAD = {
    "pydicom/badVR.dcm": "values with the wrong VR (NumberOfFrames '1A')",
    "pydicom/JPEG2000-embedded-sequence-delimiter.dcm": "4 codestream bytes replaced by a Sequence Delimiter",
    "pydicom/MR_truncated.dcm": "Pixel Data shorter than Rows x Columns",
    "pydicom-data/emri_small_jpeg_2k_lossless_too_short.dcm": "J2K codestream cut short",
    "pylibjpeg-data/JPEG2000Lossless/966.dcm": "invalid COM marker at offset 4099003 (966_fixed.dcm without it)",
    "pylibjpeg-data/JPEGLossless/JPEGLossless_1s_1f_i_16_16_bad.dcm": "named bad by pylibjpeg-data",
}
ENCAPSULATED_UNKNOWN = {"1.2.840.10008.1.2.4.110", "1.2.840.10008.1.2.4.111", "1.2.840.10008.1.2.4.112",
                        "1.2.840.10008.1.2.8.1"}


def fragments(buf):
    """Item lengths of an encapsulated Pixel Data value: [BOT, fragment, ...], or None if it is not one."""
    items, off = [], 0
    while off + 8 <= len(buf):
        g, e, n = struct.unpack_from("<HHI", buf, off)
        if (g, e) == (0xFFFE, 0xE0DD):
            break
        if (g, e) != (0xFFFE, 0xE000):
            return None
        items.append(n)
        off += 8 + n
    return items


PROGRESSION = {0: "LRCP", 1: "RLCP", 2: "RPCL", 3: "PCRL", 4: "CPRL"}
J2K_MARKERS = {0x50: "CAP", 0x53: "COC", 0x55: "TLM", 0x57: "PLM", 0x5D: "QCC", 0x5E: "RGN", 0x5F: "POC",
               0x60: "PPM", 0x63: "CRG"}
SOF = {0xC0: "baseline", 0xC1: "extended", 0xC2: "progressive", 0xC3: "lossless", 0xC5: "hierarchical",
       0xC6: "hierarchical", 0xC7: "hierarchical", 0xC9: "arithmetic", 0xCA: "arithmetic", 0xCB: "arithmetic",
       0xCD: "arithmetic", 0xCE: "arithmetic", 0xCF: "arithmetic", 0xF7: "JPEG-LS"}


def codestream(frag):
    """The coding choices in a frame's first fragment that a decoder has to handle, as short tokens."""
    t = []
    if frag[:12] == b"\0\0\0\x0cjP  \r\n\x87\n":
        t.append("JP2 boxes")
        i = frag.find(b"\xff\x4f\xff\x51")
        frag = frag[i:] if i >= 0 else b""
    if frag[:4] == b"\xff\x4f\xff\x51" and len(frag) > 42:
        xs, ys, xo, yo, tw, th, txo, tyo = struct.unpack_from(">8I", frag, 8)
        tiles = -(-(xs - txo) // max(tw, 1)) * -(-(ys - tyo) // max(th, 1))
        t.append("1 tile" if tiles == 1 else "tiles")
        p = 2
        while p + 4 <= len(frag) and frag[p] == 0xFF and frag[p + 1] != 0x90:  # main header, up to the first SOT
            m, n = frag[p + 1], struct.unpack_from(">H", frag, p + 2)[0]
            if m == 0x52 and p + 14 <= len(frag):
                scod, po, layers, mct, lev, cbw, cbh, _, wav = struct.unpack_from(">BBHBBBBBB", frag, p + 4)
                t += [PROGRESSION.get(po, f"progression {po}"), "1 layer" if layers == 1 else "layers",
                      f"levels {lev}", f"code-block {1 << cbw + 2}x{1 << cbh + 2}", "5/3" if wav else "9/7"]
                t += ["MCT"] * bool(mct) + ["precincts"] * (scod & 1) + ["SOP"] * (scod >> 1 & 1) + ["EPH"] * (scod >> 2 & 1)
            elif m in J2K_MARKERS:
                t.append(J2K_MARKERS[m])
            p += 2 + n
    elif frag[:2] == b"\xff\xd8":
        p = 2
        while p + 4 <= len(frag):
            if frag[p] != 0xFF:
                break
            m = frag[p + 1]
            if m == 0xFF:
                p += 1
                continue
            n = struct.unpack_from(">H", frag, p + 2)[0]
            seg = frag[p + 4:p + 2 + n]
            if m in SOF and len(seg) >= 6:
                prec, nc = seg[0], seg[5]
                t += [SOF[m], f"P{prec}", f"{nc} comp"]
                samp = {seg[7 + 3 * c] for c in range(nc) if len(seg) > 7 + 3 * c}
                if len(samp) > 1:
                    t.append("subsampled")
            elif m == 0xDD and len(seg) >= 2 and struct.unpack_from(">H", seg)[0]:
                t.append("restart")
            elif m == 0xE0 and seg[:4] == b"JFIF":
                t.append("JFIF")
            elif m == 0xEE and seg[:5] == b"Adobe" and len(seg) >= 12:
                t.append(f"Adobe transform {seg[11]}")
            elif m == 0xF8:
                t.append("LSE")
            elif m == 0xCC:
                t.append("arithmetic")
            elif m == 0xDA and len(seg) >= 4:
                ns = seg[0]
                ss, se, al = seg[1 + 2 * ns], seg[2 + 2 * ns], seg[3 + 2 * ns] & 15
                if "JPEG-LS" in t:
                    t += [f"NEAR {ss}" if ss else "NEAR 0", f"ILV {se}"]
                elif "lossless" in t:
                    t.append(f"predictor {ss}")
                    if al:
                        t.append("point transform")
                break
            p += 2 + n
    elif frag[:2] == b"\xff\x0a" or frag[:12] == b"\0\0\0\x0cJXL \r\n\x87\n":
        t.append("JXL codestream" if frag[:2] == b"\xff\x0a" else "JXL container")
    return t


def first_fragment(buf, items):
    off = 8 + items[0]
    return buf[off + 8:off + 8 + items[1]] if len(items) > 1 else b""


def frame_bytes(ds, n):
    from pydicom.encaps import generate_frames
    return list(generate_frames(ds.PixelData, number_of_frames=n))


def native_frame(raw, rows, cols, spp, bits, signed):
    """One frame of Explicit VR LE pixel bytes (colour by pixel) as an array."""
    if bits == 1:
        a = np.unpackbits(np.frombuffer(raw, np.uint8), bitorder="little")[: rows * cols]
        return a.reshape(rows, cols)
    dt = np.dtype(("<i" if signed else "<u") + str(bits // 8))
    a = np.frombuffer(raw[: rows * cols * spp * dt.itemsize], dtype=dt)
    return a.reshape((rows, cols, spp) if spp > 1 else (rows, cols))


def fallback_decode(ds, ts, nframes):
    """Each frame through imagecodecs (or zlib, or as it is), for what pydicom 3.0 cannot decode: JPEG XL, deflated
    and encapsulated uncompressed frames, the retired JPEG processes, JPEG that its plugins refuse."""
    import imagecodecs as ic
    rows, cols, spp = int(ds.Rows), int(ds.Columns), int(getattr(ds, "SamplesPerPixel", 1))
    bits, signed = int(ds.BitsAllocated), int(getattr(ds, "PixelRepresentation", 0)) == 1
    n = 1 if nframes * rows * cols * spp * max(bits // 8, 1) > BIG else nframes
    if ts == "1.2.840.10008.1.2.8.1":
        chain = [lambda b: native_frame(zlib.decompress(b, -15), rows, cols, spp, bits, signed)]
    elif ts == "1.2.840.10008.1.2.1.98":
        chain = [lambda b: native_frame(b, rows, cols, spp, bits, signed)]
    elif ts.startswith("1.2.840.10008.1.2.4.11"):
        chain = [ic.jpegxl_decode]
    elif ts.startswith("1.2.840.10008.1.2.4.20"):
        chain = [ic.htj2k_decode, ic.jpeg2k_decode]
    elif ts.startswith("1.2.840.10008.1.2.4.9"):
        chain = [ic.jpeg2k_decode]
    elif ts.startswith("1.2.840.10008.1.2.4.8"):
        chain = [ic.jpegls_decode]
    elif ts.startswith("1.2.840.10008.1.2.4.5") or ts == "1.2.840.10008.1.2.4.70":
        chain = [ic.jpeg8_decode, ic.ljpeg_decode, ic.jpegsof3_decode]
    else:
        raise NotImplementedError(f"no fallback for {ts}")
    out = []
    for fb in frame_bytes(ds, nframes)[:n]:
        errors = []
        for dec in chain:
            try:
                out.append(np.asarray(dec(fb)))
                break
            except Exception as e:  # noqa: BLE001
                errors.append(f"{getattr(dec, '__name__', 'raw')}: {e}")
        else:
            raise RuntimeError("; ".join(errors))
    arr = np.stack(out)
    return arr[0] if len(out) == 1 and nframes == 1 else arr


def summarize(arr):
    a = np.ascontiguousarray(arr)
    le = a.astype(a.dtype.newbyteorder("<"), copy=False) if a.dtype.byteorder == ">" else a
    finite = a[np.isfinite(a)] if a.dtype.kind == "f" else a
    lo, hi = (finite.min().item(), finite.max().item()) if finite.size else (None, None)
    return {"dtype": str(a.dtype), "shape": list(a.shape), "min": lo, "max": hi,
            "sha256": hashlib.sha256(le.tobytes()).hexdigest()}


def describe(path):
    raw = path.read_bytes()
    rec = {"file": path.relative_to(BASE).as_posix(), "bytes": len(raw)}
    if path.suffix == ".gz":
        raw = gzip.decompress(raw)
        rec["wrapper"] = "gzip"
    elif path.suffix == ".zst":
        import imagecodecs
        raw = bytes(imagecodecs.zstd_decode(raw))
        rec["wrapper"] = "zstd"
    rec["preamble"] = len(raw) >= 132 and raw[128:132] == b"DICM"
    if rec["preamble"] and raw[:4] in (b"II*\0", b"MM\0*", b"II+\0", b"MM\0+"):
        rec["tiff_preamble"] = True  # dual-personality DICOM + TIFF
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        try:
            ds = pydicom.dcmread(io.BytesIO(raw), force=True)
            ds.Rows if "Rows" in ds else None  # touch: deferred parse errors surface here
        except Exception as e:  # noqa: BLE001
            rec["error"] = f"{type(e).__name__}: {e}"[:160]
            return rec
        if not rec["preamble"] and not any(k in ds for k in ("SOPClassUID", "Modality", "Rows", "PatientID")):
            rec["error"] = "not DICOM"
            return rec
        meta = getattr(ds, "file_meta", None)
        ts = str(meta.TransferSyntaxUID) if meta is not None and "TransferSyntaxUID" in meta else ""
        rec["meta"] = meta is not None and len(meta) > 0
        if not ts:
            ts = ("1.2.840.10008.1.2" if ds.is_implicit_VR else "1.2.840.10008.1.2.1") if ds.is_little_endian \
                else "1.2.840.10008.1.2.2"
            rec["ts_guessed"] = True
        rec["ts"] = ts
        rec["ts_name"] = TS.get(ts, UID(ts).name)
        sop = str(ds.get("SOPClassUID", "") or (meta.get("MediaStorageSOPClassUID", "") if meta else ""))
        rec["sop"] = UID(sop).name if sop else ""
        rec["modality"] = str(ds.get("Modality", ""))
        if "DirectoryRecordSequence" in ds:
            rec["kind"] = "DICOMDIR"
            return rec
        pix = next((t for t in ("PixelData", "FloatPixelData", "DoubleFloatPixelData") if t in ds), None)
        if pix is None or "Rows" not in ds:
            rec["kind"] = "no pixels"
            return rec
        rec["kind"] = "image"
        rec["pixel_tag"] = pix
        g = lambda k, d=None: ds.get(k, d)  # noqa: E731
        notes = []

        def num(k, d):
            v = g(k, d)
            try:
                return int(v) if v not in (None, "") else d
            except (TypeError, ValueError):
                notes.append(f"bad {k} {str(v)!r}")
                return d
        rec.update(cols=num("Columns", 0), rows=num("Rows", 0), spp=num("SamplesPerPixel", 1),
                   frames=num("NumberOfFrames", 1), photometric=str(g("PhotometricInterpretation", "")),
                   bits_allocated=num("BitsAllocated", 0), bits_stored=num("BitsStored", 0),
                   high_bit=num("HighBit", 0), signed=num("PixelRepresentation", 0) == 1)
        if rec["spp"] > 1 and "PlanarConfiguration" in ds:
            rec["planar"] = num("PlanarConfiguration", 0)
        if "RescaleSlope" in ds or "RescaleIntercept" in ds:
            notes.append(f"rescale {float(g('RescaleSlope', 1) or 1):g}x{float(g('RescaleIntercept', 0) or 0):+g}")
        if "WindowCenter" in ds:
            wc, ww = g("WindowCenter"), g("WindowWidth")
            first = lambda v: v[0] if isinstance(v, pydicom.multival.MultiValue) else v  # noqa: E731
            n = len(wc) if isinstance(wc, pydicom.multival.MultiValue) else 1
            try:
                notes.append(f"window {float(first(wc)):g}/{float(first(ww)):g}" + (f" (+{n - 1})" if n > 1 else ""))
            except (TypeError, ValueError, IndexError):
                notes.append(f"bad window {wc!r}/{ww!r}")
        # enhanced multi-frame objects keep rescale and window in functional groups, shared or per frame
        for where, seqname in (("shared", "SharedFunctionalGroupsSequence"), ("per frame", "PerFrameFunctionalGroupsSequence")):
            fg = g(seqname)
            if not fg:
                continue
            items = fg if where == "per frame" else fg[:1]
            voi = {(str(i.FrameVOILUTSequence[0].get("WindowCenter")), str(i.FrameVOILUTSequence[0].get("WindowWidth")))
                   for i in items if "FrameVOILUTSequence" in i and len(i.FrameVOILUTSequence)}
            pvt = {(str(i.PixelValueTransformationSequence[0].get("RescaleSlope")),
                    str(i.PixelValueTransformationSequence[0].get("RescaleIntercept")))
                   for i in items if "PixelValueTransformationSequence" in i and len(i.PixelValueTransformationSequence)}
            if voi:
                fc, fw = sorted(voi)[0]
                notes.append(f"{where} FG window {fc}/{fw}" + (f" ({len(voi)} differ)" if len(voi) > 1 else ""))
            if pvt and pvt != {("1", "0")}:
                s, i0 = sorted(pvt)[0]
                notes.append(f"{where} FG rescale {s}x{i0}" + (f" ({len(pvt)} differ)" if len(pvt) > 1 else ""))
        if "VOILUTSequence" in ds:
            notes.append("VOI LUT seq")
        if "ModalityLUTSequence" in ds:
            notes.append("Modality LUT seq")
        if "PresentationLUTShape" in ds:
            notes.append(f"P-LUT {ds.PresentationLUTShape}")
        if "SegmentedRedPaletteColorLookupTableData" in ds:
            notes.append("segmented palette")
        elif "RedPaletteColorLookupTableData" in ds:
            notes.append(f"palette {int(ds.RedPaletteColorLookupTableDescriptor[2])}-bit")
        if any(0x6000 <= el.tag.group <= 0x601E and el.tag.element == 0x3000 for el in ds):
            notes.append("overlay")
        if "IconImageSequence" in ds:
            notes.append("icon")
        if "ICCProfile" in ds:
            notes.append("ICC")
        if "DimensionOrganizationType" in ds:
            notes.append(str(ds.DimensionOrganizationType))
        if "TotalPixelMatrixColumns" in ds:
            notes.append(f"matrix {int(ds.TotalPixelMatrixColumns)}x{int(ds.TotalPixelMatrixRows)}")
        it = g("ImageType")
        if rec["sop"].startswith("VL Whole Slide") and it is not None and len(it) > 2:
            notes.append(str(it[2]))
        if "LossyImageCompression" in ds and str(ds.LossyImageCompression) == "01":
            notes.append("lossy")
        if pix == "PixelData" and UID(ts).is_transfer_syntax and UID(ts).is_encapsulated or ts in ENCAPSULATED_UNKNOWN:
            items = fragments(ds.PixelData)
            if items:
                rec["fragments"] = len(items) - 1
                rec["bot"] = items[0] > 0
                if len(items) - 1 > rec["frames"]:
                    notes.append(f"{len(items) - 1} fragments")
                if not items[0] and rec["frames"] > 1:
                    notes.append("no BOT")
                frag = first_fragment(ds.PixelData, items)
                if ts.endswith(".1.2.5") and len(frag) >= 4:
                    rec["codestream"] = [f"RLE {struct.unpack_from('<I', frag)[0]} segments"]
                else:
                    rec["codestream"] = codestream(frag)
            if "ExtendedOffsetTable" in ds:
                notes.append("EOT")
        rec["notes"] = notes
        # reference decode
        npx = rec["frames"] * rec["rows"] * rec["cols"] * rec["spp"] * max(rec["bits_allocated"] // 8, 1)
        if not rec["meta"] or "TransferSyntaxUID" not in ds.file_meta:
            ds.file_meta = getattr(ds, "file_meta", None) or pydicom.dataset.FileMetaDataset()
            ds.file_meta.TransferSyntaxUID = ts  # pydicom decodes only with one; the file's own encoding
        if rec["frames"] > 1 and npx > BIG:
            rec["decoded_frames"] = 1
        arr, errors = None, []
        if ts not in ENCAPSULATED_UNKNOWN and ts != "1.2.840.10008.1.2.1.98":
            try:
                if rec.get("decoded_frames"):
                    ds.pixel_array_options(index=0)
                arr, rec["decoder"] = ds.pixel_array, "pydicom"
            except Exception as e:  # noqa: BLE001
                errors.append(f"pydicom: {type(e).__name__}: {e}")
        encapsulated = ts in ENCAPSULATED_UNKNOWN or (UID(ts).is_transfer_syntax and UID(ts).is_encapsulated)
        if arr is None and encapsulated:
            try:
                arr = fallback_decode(ds, ts, rec["frames"])
                rec["decoder"] = "zlib" if ts.endswith(".8.1") else "raw" if ts.endswith(".98") else "imagecodecs"
            except Exception as e:  # noqa: BLE001
                errors.append(f"fallback: {type(e).__name__}: {e}")
        if arr is not None:
            rec["decode"] = summarize(arr)
        if errors:
            rec["decode_error" if arr is None else "pydicom_error"] = " | ".join(errors)[:300]
        if rec["file"] in KNOWN_BAD:
            rec["known_bad"] = KNOWN_BAD[rec["file"]]
    msgs = sorted({str(x.message).split("\n")[0][:120] for x in w})
    if msgs:
        rec["warnings"] = msgs
    return rec


def md_row(r):
    if "error" in r:
        return f"| `{r['file']}` | not read: {r['error']} | | | | | |"
    if r.get("kind") != "image":
        return f"| `{r['file']}` | {r.get('ts_name', '')} | {r.get('kind')}: {r.get('sop', '')} | | | | |"
    px = f"{r['cols']}x{r['rows']}" + (f"x{r['spp']}" if r["spp"] > 1 else "") + (
        f", {r['frames']} fr" if r["frames"] > 1 else "")
    bits = f"{r['bits_allocated']}/{r['bits_stored']}" + (" s" if r["signed"] else "") + (
        " float" if r["pixel_tag"] != "PixelData" else "")
    notes = list(r.get("notes", []))
    if not r.get("preamble"):
        notes.insert(0, "no preamble")
    if not r.get("meta"):
        notes.insert(0, "no file meta")
    if r.get("tiff_preamble"):
        notes.insert(0, "TIFF preamble")
    if r.get("wrapper"):
        notes.insert(0, r["wrapper"])
    if "planar" in r and r["planar"]:
        notes.append("planar 1")
    if r.get("codestream"):
        notes.append("*" + " ".join(r["codestream"]) + "*")
    d = r.get("decode")
    dec = (f"{d['min']}..{d['max']}" + (" (1st frame)" if r.get("decoded_frames") else "")
           + ("" if r.get("decoder") == "pydicom" else f" [{r['decoder']}]")
           + (" (pydicom fails)" if r.get("pydicom_error") else "")) if d else \
        f"**fails**: {r.get('decode_error', '')[:90]}"
    if r.get("known_bad"):
        dec = f"*damaged on purpose: {r['known_bad']}*; " + dec
    return (f"| `{r['file']}` | {r['ts_name']} | {r['modality']} {px} | {r['photometric']} | {bits} | "
            f"{', '.join(notes)} | {dec} |")


def main():
    files = sorted(p for p in BASE.rglob("*") if p.is_file() and ".venv" not in p.parts
                   and p.suffix.lower() not in SKIP_SUFFIX and p.name not in ("README",))
    recs = []
    for p in files:
        try:
            recs.append(describe(p))
        except Exception as e:  # noqa: BLE001  a header this script does not expect: say so, go on
            recs.append({"file": p.relative_to(BASE).as_posix(), "bytes": p.stat().st_size,
                         "error": f"index: {type(e).__name__}: {e}"[:160]})
        print(f"{len(recs):4}/{len(files)} {recs[-1]['file']}", file=sys.stderr)
    (BASE / "INDEX.json").write_text(json.dumps(recs, indent=1), encoding="utf-8")

    images = [r for r in recs if r.get("kind") == "image"]
    lines = ["# DICOM test files", "",
             "Written by `tools/dicom_index.py` from the files themselves; where they come from and under what terms is in",
             "[README.md](README.md). *Decoded* is the range of stored values pydicom (or imagecodecs / zlib, in brackets)",
             "decodes, before Rescale and LUTs; INDEX.json has the shape, type and a SHA-256 of those values for each.",
             "Bits: allocated/stored, s = signed.", ""]
    # coverage
    by_ts = {}
    for r in images:
        by_ts.setdefault(r["ts"], []).append(r)
    lines += ["## Transfer syntaxes", "", "| UID | Name | Images | Decoded | Fails |", "|---|---|---|---|---|"]
    for uid in sorted(set(TS) | set(by_ts), key=lambda u: [int(x) for x in u.split(".")]):
        rs = by_ts.get(uid, [])
        ok = sum(1 for r in rs if "decode" in r)
        lines.append(f"| `{uid}` | {TS.get(uid, UID(uid).name)} | {len(rs) or '**none**'} | {ok} | {len(rs) - ok} |")
    pi = {}
    for r in images:
        key = (r["photometric"], r["spp"])
        pi[key] = pi.get(key, 0) + 1
    lines += ["", "## Photometric interpretations", "", "| Photometric | Samples | Images |", "|---|---|---|"]
    lines += [f"| {k[0]} | {k[1]} | {v} |" for k, v in sorted(pi.items())]
    ba = {}
    for r in images:
        key = (r["bits_allocated"], r["signed"], r["pixel_tag"] != "PixelData")
        ba[key] = ba.get(key, 0) + 1
    lines += ["", "## Bits allocated", "", "| Bits allocated | Signed | Float | Images |", "|---|---|---|---|"]
    lines += [f"| {k[0]} | {'yes' if k[1] else ''} | {'yes' if k[2] else ''} | {v} |" for k, v in sorted(ba.items())]
    # per set
    sets = {}
    for r in recs:
        sets.setdefault(r["file"].split("/", 1)[0], []).append(r)
    for name, rs in sets.items():
        lines += ["", f"## {name}", "", "| File | Transfer syntax | Modality, pixels | Photometric | Bits | Notes | Decoded |",
                  "|---|---|---|---|---|---|---|"]
        lines += [md_row(r) for r in rs]
    (BASE / "INDEX.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    fails = [r for r in images if "decode_error" in r]
    print(f"{len(recs)} files, {len(images)} images, {len(fails)} reference decodes failed, "
          f"{sum(1 for r in recs if 'error' in r)} not read")


if __name__ == "__main__":
    main()
