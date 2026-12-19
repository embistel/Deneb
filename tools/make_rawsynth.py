"""Writes synthetic camera RAW files for the compressed formats no file of tools/fetch_rawset.py covers, into
samples/rawsynth/ (51 files, about 1 GB): deflate (floating point) and lossy (JPEG tile) DNGs, lossless JPEG DNGs
(tiled, and one JPEG of one strip),
Sony's YCbCr ARW (the M and S sizes: tiles of lossless JPEG, 4:2:0 or 4:2:2), Nikon's compressed NEF (lossless 12 and
14 bits, lossy 14 bits with its curve, lossy 12 and 14 bits with a split), Samsung's SRW of compression 32772,
Hasselblad's compressed 3FR (psv 1 and 11) and Panasonic's C8 RW2 (random bits in the frame of fetch_rawset.py's
DC-S1R RW2), with some made to fail in the ways the loaders check for. They test that a patched LibRaw reads them as
LibRaw does (build/rawcpu's rawbench: the same hash, and with -c the same for damaged copies), and time it.

    python tools/make_rawsynth.py            all of them
    python tools/make_rawsynth.py --check    small Sony, NEF, SRW and 3FR files, and the hash rawbench must print
                                             for each (worked out here from the pictures: the files decode to them)

Each file is made the same each time (fixed seeds). Needs numpy and Pillow. samples/ is not committed.
"""
import argparse
import io
import struct
import sys
import zlib
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "samples" / "rawsynth"

# --- TIFF ---------------------------------------------------------------------------------------------------------

T_BYTE, T_ASCII, T_SHORT, T_LONG, T_RATIONAL, T_UNDEFINED, T_SRATIONAL = 1, 2, 3, 4, 5, 7, 10
TSIZE = {T_BYTE: 1, T_ASCII: 1, T_SHORT: 2, T_LONG: 4, T_RATIONAL: 8, T_UNDEFINED: 1, T_SRATIONAL: 8}


def pack_vals(typ, vals):
    if typ == T_ASCII:
        return vals.encode() + b"\0"
    if typ in (T_BYTE, T_UNDEFINED):
        return bytes(vals)
    if typ == T_SHORT:
        return struct.pack("<%dH" % len(vals), *vals)
    if typ == T_LONG:
        return struct.pack("<%dI" % len(vals), *vals)
    if typ == T_RATIONAL:
        return b"".join(struct.pack("<II", n, d) for n, d in vals)
    if typ == T_SRATIONAL:
        return b"".join(struct.pack("<ii", n, d) for n, d in vals)
    raise ValueError(typ)


def write_tiff(path, tags, tiles, strips=False):
    """A little-endian TIFF of one IFD; tags: (tag, type, values); TileOffsets and TileByteCounts come from tiles
    (or StripOffsets and StripByteCounts, with strips)."""
    otag, ctag = (273, 279) if strips else (324, 325)
    tags = [t for t in tags if t[0] not in (otag, ctag)]
    tags.append((otag, T_LONG, [0] * len(tiles)))
    tags.append((ctag, T_LONG, [len(t) for t in tiles]))
    tags.sort(key=lambda t: t[0])
    n = len(tags)
    ifd_size = 2 + n * 12 + 4
    data_at = 8 + ifd_size
    blobs = []
    entries = []
    for tag, typ, vals in tags:
        raw = pack_vals(typ, vals)
        count = len(raw) // TSIZE[typ] if typ != T_ASCII else len(raw)
        if len(raw) <= 4:
            entries.append((tag, typ, count, raw.ljust(4, b"\0"), None))
        else:
            if data_at % 2:
                blobs.append(b"\0")
                data_at += 1
            entries.append((tag, typ, count, struct.pack("<I", data_at), tag))
            blobs.append(raw)
            data_at += len(raw)
    tile_at = (data_at + 15) & ~15
    offs = []
    at = tile_at
    for t in tiles:
        offs.append(at)
        at += len(t)
    out = bytearray(b"II*\0" + struct.pack("<I", 8) + struct.pack("<H", n))
    blob_bytes = bytearray(b"".join(blobs))
    blob_base = 8 + ifd_size
    for tag, typ, count, val, ext in entries:
        if tag == otag:
            raw = pack_vals(T_LONG, offs)
            if ext is None:
                val = raw.ljust(4, b"\0")
            else:
                o = struct.unpack("<I", val)[0] - blob_base
                blob_bytes[o:o + len(raw)] = raw
        out += struct.pack("<HHI", tag, typ, count) + val
    out += struct.pack("<I", 0) + blob_bytes + b"\0" * (tile_at - data_at)
    for t in tiles:
        out += t
    Path(path).write_bytes(out)


def dng_tags(w, h, samples, cfa):
    tags = [
        (254, T_LONG, [0]), (256, T_LONG, [w]), (257, T_LONG, [h]),
        (271, T_ASCII, "Deneb"), (272, T_ASCII, "Synthetic"), (277, T_SHORT, [samples]), (284, T_SHORT, [1]),
        (50706, T_BYTE, [1, 4, 0, 0]), (50707, T_BYTE, [1, 1, 0, 0]), (50708, T_ASCII, "Deneb Synthetic"),
        (50721, T_SRATIONAL, [(10000, 10000), (0, 10000), (0, 10000), (0, 10000), (10000, 10000), (0, 10000),
                              (0, 10000), (0, 10000), (10000, 10000)]),
        (50728, T_RATIONAL, [(1, 1), (1, 1), (1, 1)]),
        (50778, T_SHORT, [21]),
    ]
    if cfa:
        tags += [(262, T_SHORT, [32803]), (33421, T_SHORT, [2, 2]), (33422, T_BYTE, [0, 1, 1, 2]),
                 (50710, T_BYTE, [0, 1, 2]), (50711, T_SHORT, [1])]
    else:
        tags.append((262, T_SHORT, [34892]))
    return tags


def picture(w, h, samples, seed):
    rng = np.random.default_rng(seed)
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    base = 0.5 + 0.4 * np.sin(x / 37.0) * np.cos(y / 23.0)
    chans = [base * (0.6 + 0.2 * c) + rng.normal(0, 0.02, (h, w)).astype(np.float32) for c in range(samples)]
    return np.clip(np.stack(chans, axis=-1), 0, 1.5).astype(np.float32)


# --- deflate (floating point) and lossy DNG ---------------------------------------------------------------------

def fp_encode_row(vals, bps, channels):
    """A row's floats as DNG's floating point predictor stores them: byte planes, most significant first, each byte
    less the one `channels` before it."""
    n = vals.size
    b = vals.astype(">f4" if bps == 4 else ">f2").view(np.uint8).reshape(n, bps)
    e = np.concatenate([b[:, k] for k in range(bps)]).astype(np.int16)
    out = e.copy()
    out[channels:] = e[channels:] - e[:-channels]
    return (out & 0xff).astype(np.uint8).tobytes()


def deflate_dng(path, w, h, tw, th, samples, bps, predictor, cfa, seed=1, level=6, img=None):
    if img is None:
        img = picture(w, h, samples, seed)
    xf = {3: 1, 34894: 2, 34895: 4}[predictor]
    tiles = []
    for ty in range(0, h, th):
        for tx in range(0, w, tw):
            tile = np.zeros((th, tw, samples), np.float32)
            part = img[ty:ty + th, tx:tx + tw]
            tile[:part.shape[0], :part.shape[1]] = part
            raw = b"".join(fp_encode_row(tile[r].reshape(-1), bps, samples * xf) for r in range(th))
            tiles.append(zlib.compress(raw, level))
    tags = dng_tags(w, h, samples, cfa) + [
        (258, T_SHORT, [bps * 8] * samples), (259, T_SHORT, [8]), (317, T_SHORT, [predictor]),
        (322, T_LONG, [tw]), (323, T_LONG, [th]), (339, T_SHORT, [3] * samples)]
    write_tiff(path, tags, tiles)


def odd_float_dng(path, w, h, tw, th, kind, seed):
    """Floats LibRaw's conversion to integers treats apart: NaN after a row's largest values, infinities, negatives."""
    rng = np.random.default_rng(seed)
    img = picture(w, h, 1, seed)
    if kind == "nanlost":
        img[5, :w // 2, 0] = 1e6
        img[5, w - 1, 0] = np.nan
        img[200:210, ::7, 0] = 3e5
    elif kind == "inf":
        img[rng.integers(0, h, 50), rng.integers(0, w, 50), 0] = np.inf
        img[rng.integers(0, h, 50), rng.integers(0, w, 50), 0] = -np.inf
        img[rng.integers(0, h, 50), rng.integers(0, w, 50), 0] = np.nan
    elif kind == "neg":
        img[...] -= 0.6
        img[rng.integers(0, h, 500), rng.integers(0, w, 500), 0] = 7e4
    deflate_dng(path, w, h, tw, th, 1, 4, 3, True, seed, img=img)


def lossy_dng(path, w, h, tw, th, seed=1, quality=90, big_at=None, gray_at=None):
    """JPEG tiles; big_at: that tile larger than a tile (reaching into its neighbours), gray_at: that one grayscale."""
    img = (picture(w, h, 3, seed) / 1.5 * 255).astype(np.uint8)
    rng = np.random.default_rng(seed)
    tiles = []
    k = 0
    for ty in range(0, h, th):
        for tx in range(0, w, tw):
            tile = np.zeros((th, tw, 3), np.uint8)
            part = img[ty:ty + th, tx:tx + tw]
            tile[:part.shape[0], :part.shape[1]] = part
            bio = io.BytesIO()
            if k == big_at:
                noise = rng.integers(0, 255, (th + 70, tw + 90, 3), dtype=np.uint8)
                Image.fromarray(noise, "RGB").save(bio, "JPEG", quality=80)
            elif k == gray_at:
                Image.fromarray(tile[:, :, 0], "L").save(bio, "JPEG", quality=80)
            else:
                Image.fromarray(tile, "RGB").save(bio, "JPEG", quality=quality)
            tiles.append(bio.getvalue())
            k += 1
    tags = dng_tags(w, h, 3, False) + [(258, T_SHORT, [8, 8, 8]), (259, T_SHORT, [34892]),
                                       (322, T_LONG, [tw]), (323, T_LONG, [th])]
    write_tiff(path, tags, tiles)


# --- lossless JPEG (SOF3) ---------------------------------------------------------------------------------------

LENS = [2, 3, 3, 3, 3, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13]  # code length of each difference category 0..15


def huff_codes():
    order = sorted(range(16), key=lambda c: (LENS[c], c))
    bits = [0] * 17
    for c in order:
        bits[LENS[c]] += 1
    codes = [0] * 16
    code = k = 0
    for length in range(1, 17):
        for _ in range(bits[length]):
            codes[order[k]] = code
            code += 1
            k += 1
        code <<= 1
    return bits, order, codes


BITS, ORDER, CODES = huff_codes()


def entropy(diffs):
    """The differences Huffman coded (one table, the categories above), padded with ones, 0xff stuffed."""
    d = diffs.astype(np.int64)
    a = np.abs(d)
    cat = np.zeros(d.shape, np.int64)
    nz = a > 0
    cat[nz] = np.floor(np.log2(a[nz])).astype(np.int64) + 1
    assert cat.max() <= 15
    extra = np.where(d >= 0, d, d + (1 << cat) - 1) & ((1 << cat) - 1)
    clen = np.array(LENS)[cat]
    v = (np.array(CODES)[cat] << cat) | extra
    length = clen + cat
    start = np.concatenate([[0], np.cumsum(length)[:-1]])
    total = int(length.sum())
    bits = np.ones((total + 7) // 8 * 8, np.uint8)
    bits[:total] = 0
    for k in range(int(length.max())):
        m = length > k
        bits[start[m] + k] = (v[m] >> (length[m] - 1 - k)) & 1
    by = np.packbits(bits)
    by = np.insert(by, np.nonzero(by == 0xff)[0] + 1, 0)
    return by.tobytes()


def seg(marker, payload):
    return struct.pack(">HH", marker, len(payload) + 2) + payload


def ljpeg(width, height, prec, comps, diffs):
    """comps: (id, sampling) of each component; one Huffman table for all; predictor 1."""
    dht = bytes([0x00]) + bytes(BITS[1:17]) + bytes(ORDER)
    sof = struct.pack(">BHHB", prec, height, width, len(comps)) + b"".join(bytes([i, s, 0]) for i, s in comps)
    sos = bytes([len(comps)]) + b"".join(bytes([i, 0x00]) for i, _ in comps) + bytes([1, 0, 0])
    return (b"\xff\xd8" + seg(0xffc4, dht) + seg(0xffc3, sof) + seg(0xffda, sos) + entropy(diffs) + b"\xff\xd9")


def lj_tile(t, clrs, prec):
    """A DNG tile as lossless JPEG of clrs components a row (the row's samples taken clrs at a time)."""
    th, tw = t.shape
    a = t.reshape(th, tw // clrs, clrs).astype(np.int64)
    p = np.zeros_like(a)
    p[:, 1:, :] = a[:, :-1, :]
    p[1:, 0, :] = a[:-1, 0, :]
    p[0, 0, :] = 1 << (prec - 1)
    return ljpeg(tw // clrs, th, prec, [(c + 1, 0x11) for c in range(clrs)], (a - p).reshape(-1))


def lossless_dng(path, w, h, tw, th, clrs, prec=14, seed=1):
    img = (picture(w, h, 1, seed)[..., 0] / 1.5 * ((1 << prec) - 1)).astype(np.int64)
    tiles = []
    for ty in range(0, h, th):
        for tx in range(0, w, tw):
            t = np.zeros((th, tw), np.int64)
            part = img[ty:ty + th, tx:tx + tw]
            t[:part.shape[0], :part.shape[1]] = part
            if part.shape[1] < tw:  # the padding repeats the edge, as DNG writers do
                t[:part.shape[0], part.shape[1]:] = part[:, -1:]
            if part.shape[0] < th:
                t[part.shape[0]:, :] = t[part.shape[0] - 1:part.shape[0], :]
            tiles.append(lj_tile(t, clrs, prec))
    tags = dng_tags(w, h, 1, True) + [(258, T_SHORT, [16]), (259, T_SHORT, [7]),
                                      (322, T_LONG, [tw]), (323, T_LONG, [th])]
    write_tiff(path, tags, tiles)


def lossless_dng_one(path, w, h, jw, jh, clrs, prec=14, seed=1, poke=None, rgb=False):
    """A lossless DNG of one strip that is one JPEG with no restart markers (as Ricoh's GR III writes): jw x jh values,
    taken clrs at a time, which LibRaw puts in rows of w, so more of them run on into the next rows. poke: {(row,
    column): difference} coded in place of the picture's (values past prec bits, or below 0: the loop's errors). rgb:
    a LinearRaw DNG of three samples a pixel (jw = 3 w)."""
    img = (picture(jw, jh, 1, seed)[..., 0] / 1.5 * ((1 << prec) - 1)).astype(np.int64)
    a = img.reshape(jh, jw // clrs, clrs)
    p = np.zeros_like(a)
    p[:, 1:, :] = a[:, :-1, :]
    p[1:, 0, :] = a[:-1, 0, :]
    p[0, 0, :] = 1 << (prec - 1)
    d = (a - p).reshape(jh, jw)
    for (r, c), v in (poke or {}).items():
        d[r, c] = v
    data = ljpeg(jw // clrs, jh, prec, [(c + 1, 0x11) for c in range(clrs)], d.reshape(-1))
    samples = 3 if rgb else 1
    tags = dng_tags(w, h, samples, not rgb) + [(258, T_SHORT, [16] * samples), (259, T_SHORT, [7]),
                                                 (278, T_LONG, [h])]
    write_tiff(path, tags, [data], strips=True)


# --- Sony YCbCr ARW -----------------------------------------------------------------------------------------------

SONY_PREC = 15
SONY_BASE = 1 << (SONY_PREC - 1)


def sony_tile420(Y, Cb, Cr):
    """Sony's order: y1 y2 (a row) y3 y4 (the next) cb cr for each 2x2 block, each predicted as LibRaw's
    decode_sony_ljpeg_420 predicts it."""
    th, tw = Y.shape
    s = np.stack([Y[0::2, 0::2], Y[0::2, 1::2], Y[1::2, 0::2], Y[1::2, 1::2], Cb, Cr], -1)
    p = np.zeros_like(s)
    p[:, 1:, 0] = Y[0::2, 1::2][:, :-1]
    p[:, 1:, 2] = Y[1::2, 1::2][:, :-1]
    p[:, 1:, 4] = Cb[:, :-1]
    p[:, 1:, 5] = Cr[:, :-1]
    p[1:, 0, 0] = Y[0::2, 0][:-1]
    p[1:, 0, 4] = Cb[:-1, 0]
    p[1:, 0, 5] = Cr[:-1, 0]
    p[:, 0, 2] = s[:, 0, 0]
    p[0, 0, 0] = p[0, 0, 4] = p[0, 0, 5] = SONY_BASE
    p[:, :, 1] = s[:, :, 0]
    p[:, :, 3] = s[:, :, 2]
    return ljpeg(tw, th, SONY_PREC, [(1, 0x22), (2, 0x11), (3, 0x11)], (s - p).reshape(-1))


def sony_tile422(Y, Cb, Cr):
    th, tw = Y.shape
    s = np.stack([Y[:, 0::2], Y[:, 1::2], Cb, Cr], -1)
    p = np.zeros_like(s)
    p[:, 1:, 0] = Y[:, 1::2][:, :-1]
    p[:, 1:, 2] = Cb[:, :-1]
    p[:, 1:, 3] = Cr[:, :-1]
    p[1:, 0, 0] = Y[:-1, 0]
    p[1:, 0, 2] = Cb[:-1, 0]
    p[1:, 0, 3] = Cr[:-1, 0]
    p[0, 0, 0] = p[0, 0, 2] = p[0, 0, 3] = SONY_BASE
    p[:, :, 1] = s[:, :, 0]
    return ljpeg(tw, th, SONY_PREC, [(1, 0x21), (2, 0x11), (3, 0x11)], (s - p).reshape(-1))


def sony_arw(path, w, h, tw=512, th=512, sub="420", seed=1):
    """Returns the Y, Cb, Cr LibRaw decodes it to (each 2x2 or 2x1 block sharing its chroma)."""
    rng = np.random.default_rng(seed)
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    planes = [8000 + 5000 * np.sin(x / 41.0) * np.cos(y / 29.0) + rng.normal(0, 60, (h, w)),
              SONY_BASE + 2500 * np.sin(x / 97.0 + 1) + rng.normal(0, 30, (h, w)),
              SONY_BASE + 2500 * np.cos(y / 83.0) + rng.normal(0, 30, (h, w))]
    Y, Cb, Cr = [np.clip(a, 0, 32767).astype(np.int64) for a in planes]
    ntx, nty = (w + tw - 1) // tw, (h + th - 1) // th
    Yp = np.zeros((nty * th, ntx * tw), np.int64)
    Yp[:h, :w] = Y
    Cbp = np.full_like(Yp, SONY_BASE)
    Cbp[:h, :w] = Cb
    Crp = np.full_like(Yp, SONY_BASE)
    Crp[:h, :w] = Cr
    tiles = []
    dec = np.zeros((nty * th, ntx * tw, 3), np.int64)
    for ty in range(nty):
        for tx in range(ntx):
            sl = (slice(ty * th, ty * th + th), slice(tx * tw, tx * tw + tw))
            y_, cb_, cr_ = Yp[sl], Cbp[sl], Crp[sl]
            if sub == "420":
                cbs, crs = cb_[0::2, 0::2], cr_[0::2, 0::2]
                tiles.append(sony_tile420(y_, cbs, crs))
                cbf, crf = (np.repeat(np.repeat(a, 2, 0), 2, 1) for a in (cbs, crs))
            else:
                cbs, crs = cb_[:, 0::2], cr_[:, 0::2]
                tiles.append(sony_tile422(y_, cbs, crs))
                cbf, crf = (np.repeat(a, 2, 1) for a in (cbs, crs))
            dec[sl[0], sl[1], 0], dec[sl[0], sl[1], 1], dec[sl[0], sl[1], 2] = y_, cbf, crf
    tags = [(254, T_LONG, [0]), (256, T_LONG, [w]), (257, T_LONG, [h]), (258, T_SHORT, [14, 14, 14]),
            (259, T_SHORT, [6]), (262, T_SHORT, [6]), (271, T_ASCII, "SONY"), (272, T_ASCII, "ILCE-7M4"),
            (277, T_SHORT, [3]), (284, T_SHORT, [1]), (322, T_LONG, [tw]), (323, T_LONG, [th])]
    write_tiff(path, tags, tiles)
    return dec[:h, :w]


def sony_shortened(src, dst, cuts):
    """A copy whose tiles' byte counts are cut (tile: bytes less), so LibRaw's bit reader runs past them."""
    b = bytearray(Path(src).read_bytes())
    n = struct.unpack_from("<H", b, 8)[0]
    for i in range(n):
        tag, typ, cnt, val = struct.unpack_from("<HHII", b, 10 + 12 * i)
        if tag == 325:
            lens = list(struct.unpack_from("<%dI" % cnt, b, val))
            for k, c in cuts.items():
                lens[k] = max(1, lens[k] - c)
            struct.pack_into("<%dI" % cnt, b, val, *lens)
    Path(dst).write_bytes(b)


def rawbench_hash(dec):
    """The hash rawbench prints for a Sony YCbCr file LibRaw decodes to dec (LibRaw's ycc2rgb, then the hash)."""
    Y = dec[..., 0].astype(np.float32)
    Cb = (dec[..., 1] - 16383).astype(np.float32)
    Cr = (dec[..., 2] - 16383).astype(np.float32)
    rgb = (Y + np.float32(1.40200) * Cr,
           Y - np.float32(0.34414) * Cb - np.float32(0.71414) * Cr,
           Y + np.float32(1.77200) * Cb)
    out = np.zeros(dec.shape[:2] + (4,), np.uint16)
    for c in range(3):
        out[..., c] = np.clip(rgb[c], 0, 65535).astype(np.uint32).astype(np.uint16)
    h, mask = 1469598103934665603, (1 << 64) - 1
    for v in out.reshape(-1).view(np.uint64).tolist():
        h = ((h ^ v) * 1099511628211) & mask
        h ^= h >> 29
    return "%016x" % h


# --- Nikon NEF (compressed, nikon_load_raw) ----------------------------------------------------------------------

# LibRaw's nikon_tree: counts of codes 1..16 bits long, then the values (a value's low 4 bits: the difference's bits)
NIKON_TREE = {
    "14 lossless": ([0, 1, 4, 2, 2, 3, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0],
                    [7, 6, 8, 5, 9, 4, 10, 3, 11, 12, 2, 0, 1, 13, 14]),
    "12 lossless": ([0, 1, 4, 2, 3, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0],
                    [5, 4, 6, 3, 7, 2, 8, 1, 9, 0, 10, 11, 12]),
    "14 lossy": ([0, 1, 4, 3, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0],
                 [5, 6, 4, 7, 8, 3, 9, 2, 1, 0, 10, 11, 12, 13, 14]),
    "12 lossy": ([0, 1, 5, 1, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0],
                 [5, 4, 3, 6, 2, 7, 1, 0, 8, 9, 11, 10, 12, 0]),  # (the last: the zero after LibRaw's 13)
    # past a split: a value's high 4 bits say how far its bits are shifted up (fewer bits, a coarser difference)
    "12 lossy split": ([0, 1, 5, 1, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0],
                       [0x39, 0x5a, 0x38, 0x27, 0x16, 5, 4, 3, 2, 1, 0, 11, 12, 12]),
    "14 lossy split": ([0, 1, 5, 1, 1, 1, 1, 1, 1, 1, 2, 0, 0, 0, 0, 0],
                       [8, 0x5c, 0x4b, 0x3a, 0x29, 7, 6, 5, 4, 3, 2, 1, 0, 13, 14]),
}


def nikon_codes(tree):
    """value -> (code, length), as LibRaw's make_decoder lays the table out (in order, by length)."""
    counts, values = NIKON_TREE[tree]
    out = {}
    code = k = 0
    for length in range(1, 17):
        for _ in range(counts[length - 1]):
            out[values[k]] = (code, length)
            code += 1
            k += 1
        code <<= 1
    return out


def samsung2_codes():
    """value -> (code, length) of samsung2_load_raw's table: (length << 8 | value), the codes given out in its order."""
    tab = [0x304, 0x307, 0x206, 0x205, 0x403, 0x600, 0x709, 0x80a, 0x90b, 0xa0c, 0xa0d, 0x501, 0x408, 0x402]
    out = {}
    at = 0
    for t in tab:
        length = t >> 8
        out[t & 0xff] = (at >> (10 - length), length)
        at += 1024 >> length
    return out


def nikon_bits(diffs, tree):
    """The differences as nikon_load_raw reads them: a code for the bit count, then the bits; no byte stuffing."""
    table = nikon_codes(tree) if isinstance(tree, str) else tree
    d = diffs.astype(np.int64)
    a = np.abs(d)
    cat = np.zeros(d.shape, np.int64)
    nz = a > 0
    cat[nz] = np.floor(np.log2(a[nz])).astype(np.int64) + 1
    assert all(int(c) in table for c in np.unique(cat))
    code = np.zeros(256, np.int64)
    clen = np.zeros(256, np.int64)
    for v, (c, n) in table.items():
        code[v], clen[v] = c, n
    extra = np.where(d >= 0, d, d + (1 << cat) - 1) & ((1 << cat) - 1)
    v = (code[cat] << cat) | extra
    length = clen[cat] + cat
    start = np.concatenate([[0], np.cumsum(length)[:-1]])
    total = int(length.sum())
    bits = np.zeros((total + 7) // 8 * 8 + 64, np.uint8)  # and 8 bytes of zeros after
    for k in range(int(length.max())):
        m = length > k
        bits[start[m] + k] = (v[m] >> (length[m] - 1 - k)) & 1
    return np.packbits(bits).tobytes()


def pack_codes(v, length):
    """Codes v of the given lengths, one after another from the top bit, and 8 bytes of zeros after them."""
    start = np.concatenate([[0], np.cumsum(length)[:-1]])
    total = int(length.sum())
    bits = np.zeros((total + 7) // 8 * 8 + 64, np.uint8)
    for k in range(int(length.max())):
        m = length > k
        bits[start[m] + k] = (v[m] >> (length[m] - 1 - k)) & 1
    return np.packbits(bits).tobytes()


def nikon_split_diff(sym, x):
    """The difference nikon_load_raw reads for a value sym and the bits x after its code."""
    ln, shl = sym & 15, sym >> 4
    d = (((x << 1) + 1) << shl) >> 1
    top = np.where(ln > 0, (d >> np.maximum(ln - 1, 0)) & 1, 1)
    return np.where(top == 0, d - ((1 << ln) - (shl == 0)), d)


def nikon_split_nef(path, w, h, bps, split, seed=1, poke=(), longs=0, preds=None):
    """A lossy NEF whose rows from split on are read with the tree after a split (ver 0x44 0x20, split at the
    makernote's 562). The values and bits are made first: each difference d is followed two pixels on (the first two
    columns: two rows down) by -d, so the values stay near the file's first predictions. split: any row (an odd one
    tests that the rows past it take the predictions of their own parity, as the Nikon 1 J5's split at 1555 does).
    poke: (row, col, value, bits) pairs set before that (a value the loop reports). longs: past the split, this many
    differences (and their partners) with the tree's longest codes, the large values past the others, each as small
    as its value allows and up or down to stay in range (the values with more bits than the others get, the shifted
    ones too). preds: the file's first predictions ([even rows][column], else random: rows of the two parities far
    apart, so that rows read with the other parity's run out of range, where close ones go unnoticed). Returns
    raw_image."""
    assert 0 < split < h
    rng = np.random.default_rng(seed)
    pre, post = NIKON_TREE["%d lossy" % bps], NIKON_TREE["%d lossy split" % bps]
    cap = 11 if bps == 14 else 9
    S = np.zeros((h, w), np.int64)
    for rows, (counts, values) in ((slice(0, split), pre), (slice(split, h), post)):
        vals = np.array(sorted(set(v for v in values if (v & 15) <= cap)), np.int64)
        wts = 0.75 ** (vals & 15)
        S[rows] = rng.choice(vals, size=(S[rows].shape), p=wts / wts.sum())
    nbits = (S & 15) - (S >> 4)
    X = rng.integers(0, 1 << 30, size=(h, w)) & ((1 << nbits) - 1)
    for r, c, sym, x in poke:
        S[r, c], X[r, c] = sym, x
    nbits = (S & 15) - (S >> 4)
    # the partners: columns 2.. in fours (the last two take -d of the first two), columns 0 and 1 in fours of rows
    for c in range(4, w):
        if (c - 2) % 4 >= 2:
            S[:, c] = S[:, c - 2]
            nbits[:, c] = nbits[:, c - 2]
            X[:, c] = ~X[:, c - 2] & ((1 << nbits[:, c]) - 1)
    for r in range(2, h):
        if r % 4 >= 2 and (r < split or r - 2 >= split):  # (a partner across the split: another tree)
            S[r, :2] = S[r - 2, :2]
            nbits[r, :2] = nbits[r - 2, :2]
            X[r, :2] = ~X[r - 2, :2] & ((1 << nbits[r, :2]) - 1)
    D = nikon_split_diff(S, X)
    vp = [[int(rng.integers(4200, 12000) if bps == 14 else rng.integers(1100, 2900)) for _ in range(2)]
          for _ in range(2)]
    if preds is not None:
        vp = [list(preds[0]), list(preds[1])]

    def values(D):
        V = np.zeros((h, w), np.int64)
        for p in range(2):
            for c in range(2):
                V[p::2, c] = vp[p][c] + np.cumsum(D[p::2, c])
        for p in range(2):
            V[:, 2 + p::2] = V[:, p:p + 1] + np.cumsum(D[:, 2 + p::2], axis=1)
        return V

    V = values(D)
    if longs:
        big = sorted(set(v for v in post[1] if (v & 15) > cap))
        firsts = np.array([c for c in range(2, w - 2) if (c - 2) % 4 < 2], np.int64)
        at = rng.choice((h - split) * len(firsts), size=longs, replace=False)
        for r, c, sym in zip(split + at // len(firsts), firsts[at % len(firsts)], rng.choice(big, size=longs)):
            n = (int(sym) & 15) - (int(sym) >> 4)
            up, down = 1 << (n - 1), (1 << (n - 1)) - 1  # (the bits of the smallest difference up, and down)
            base = int(V[r, c] - D[r, c])
            if base + int(nikon_split_diff(sym, up)) < 1 << bps:
                x = up
            elif base + int(nikon_split_diff(sym, down)) >= 0:
                x = down
            else:
                continue
            S[r, c], X[r, c], nbits[r, c] = sym, x, n
            S[r, c + 2], X[r, c + 2], nbits[r, c + 2] = sym, ~x & ((1 << n) - 1), n
        D = nikon_split_diff(S, X)
        V = values(D)
    assert V.min() >= -16 and V.max() < 32768
    codes = []
    for rows, tree in ((slice(0, split), pre), (slice(split, h), post)):
        counts, values = tree
        code = np.zeros(256, np.int64)
        clen = np.zeros(256, np.int64)
        c = k = 0
        for length in range(1, 17):
            for _ in range(counts[length - 1]):
                if not clen[values[k]]:  # (a value with two codes: the shorter)
                    code[values[k]], clen[values[k]] = c, length
                c += 1
                k += 1
            c <<= 1
        s, x, n = S[rows].reshape(-1), X[rows].reshape(-1), nbits[rows].reshape(-1)
        assert (clen[s] > 0).all()
        codes.append(((code[s] << n) | x, clen[s] + n))
    data = pack_codes(np.concatenate([codes[0][0], codes[1][0]]), np.concatenate([codes[0][1], codes[1][1]]))
    maxv = 1 << bps
    pts = np.round(((np.arange(257) / 256.0) ** 1.6) * (maxv - 1400) + np.arange(257) * (maxv // 16384 or 1)) \
        .astype(np.int64)
    meta = bytearray(600)
    meta[0], meta[1] = 0x44, 0x20
    struct.pack_into("<4H", meta, 2, vp[0][0], vp[0][1], vp[1][0], vp[1][1])
    struct.pack_into("<H", meta, 10, len(pts))
    struct.pack_into("<%dH" % len(pts), meta, 12, *pts.tolist())
    struct.pack_into("<H", meta, 562, split)
    raw = nikon_curve(pts, maxv)[np.clip(V, 0, 0x3fff)]
    mn = (b"Nikon\0\x02\x10\0\0" + b"II*\0" + struct.pack("<I", 8) + struct.pack("<H", 1) +
          struct.pack("<HHII", 0x96, T_UNDEFINED, len(meta), 26) + struct.pack("<I", 0) + bytes(meta))
    ifd0 = [(254, T_LONG, [0]), (256, T_LONG, [w]), (257, T_LONG, [h]), (258, T_SHORT, [bps]),
            (259, T_SHORT, [34713]), (262, T_SHORT, [32803]), (271, T_ASCII, "NIKON CORPORATION"),
            (272, T_ASCII, "NIKON D850"), (273, T_LONG, [0]), (277, T_SHORT, [1]), (278, T_LONG, [h]),
            (279, T_LONG, [len(data)]), (284, T_SHORT, [1]), (33421, T_SHORT, [2, 2]),
            (33422, T_BYTE, [0, 1, 1, 2]), (34665, T_LONG, [0])]
    write_tiff_strips(path, ifd0, [(0x927c, T_UNDEFINED, list(mn))], data)
    return raw.astype(np.uint16)


def nikon_curve(points, maxv=16384):
    """LibRaw's nikon_read_curve for ver 0x44 0x20: points every step, the rest linearly between them."""
    step = maxv // (len(points) - 1)
    curve = np.arange(0x10000, dtype=np.int64)
    curve[np.arange(len(points)) * step] = points
    i = np.arange(maxv)
    lo = i - i % step
    curve[:maxv] = (curve[lo] * (step - i % step) + curve[lo + step] * (i % step)) // step
    return curve


def nikon_nef(path, w, h, bps=14, lossy=False, seed=1, poke=None):
    """Returns the raw_image LibRaw unpacks it to (poke: {(row, col): value}, values the loop reports as errors when
    they reach 1 << bps; LibRaw then writes curve[min(value, 0x3fff)])."""
    rng = np.random.default_rng(seed)
    top = (1 << bps) - 1
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    base = 0.45 + 0.35 * np.sin(x / 53.0) * np.cos(y / 31.0) + 0.1 * ((x.astype(np.int64) + y.astype(np.int64)) & 1)
    V = np.clip(base * top + rng.normal(0, top * 0.01, (h, w)), 0, top - 1).astype(np.int64)
    vp = [[int(rng.integers(0, top)) for _ in range(2)] for _ in range(2)]
    for (r, c), val in (poke or {}).items():
        V[r, c] = val
    P = np.zeros_like(V)
    P[:, 2:] = V[:, :-2]
    P[2:, :2] = V[:-2, :2]
    for r in range(min(2, h)):
        P[r, 0], P[r, 1] = vp[r][0], vp[r][1]
    tree = "%d %s" % (bps, "lossy" if lossy else "lossless")
    data = nikon_bits((V - P).reshape(-1), tree)
    meta = bytearray(600)
    meta[0], meta[1] = (0x44, 0x20) if lossy else (0x46, 0x30)
    struct.pack_into("<4H", meta, 2, vp[0][0], vp[0][1], vp[1][0], vp[1][1])
    if lossy:
        pts = np.round(((np.arange(257) / 256.0) ** 1.6) * 15000 + np.arange(257)).astype(np.int64)
        struct.pack_into("<H", meta, 10, len(pts))
        struct.pack_into("<%dH" % len(pts), meta, 12, *pts.tolist())
        raw = nikon_curve(pts)[np.minimum(V, 0x3fff)]
    else:
        raw = np.minimum(V, 0x3fff)
    mn = (b"Nikon\0\x02\x10\0\0" + b"II*\0" + struct.pack("<I", 8) + struct.pack("<H", 1) +
          struct.pack("<HHII", 0x96, T_UNDEFINED, len(meta), 26) + struct.pack("<I", 0) + bytes(meta))
    ifd0 = [(254, T_LONG, [0]), (256, T_LONG, [w]), (257, T_LONG, [h]), (258, T_SHORT, [bps]),
            (259, T_SHORT, [34713]), (262, T_SHORT, [32803]), (271, T_ASCII, "NIKON CORPORATION"),
            (272, T_ASCII, "NIKON D850"), (273, T_LONG, [0]), (277, T_SHORT, [1]), (278, T_LONG, [h]),
            (279, T_LONG, [len(data)]), (284, T_SHORT, [1]), (33421, T_SHORT, [2, 2]),
            (33422, T_BYTE, [0, 1, 1, 2]), (34665, T_LONG, [0])]
    exif = [(0x927c, T_UNDEFINED, list(mn))]
    write_tiff_strips(path, ifd0, exif, data)
    return raw.astype(np.uint16)


def samsung2_srw(path, w, h, bps=14, seed=1, poke=None):
    """Samsung's SRW of compression 32772 (samsung2_load_raw: NEF-like rows, predictions from 0); returns raw_image."""
    rng = np.random.default_rng(seed)
    top = (1 << bps) - 1
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    base = 0.45 + 0.35 * np.sin(x / 47.0) * np.cos(y / 37.0)
    V = np.clip(base * top + rng.normal(0, top * 0.01, (h, w)), 0, top).astype(np.int64)
    for (r, c), val in (poke or {}).items():
        V[r, c] = val
    P = np.zeros_like(V)
    P[:, 2:] = V[:, :-2]
    P[2:, :2] = V[:-2, :2]
    data = nikon_bits((V - P).reshape(-1), samsung2_codes())
    ifd0 = [(254, T_LONG, [0]), (256, T_LONG, [w]), (257, T_LONG, [h]), (258, T_SHORT, [bps]),
            (259, T_SHORT, [32772]), (262, T_SHORT, [32803]), (271, T_ASCII, "SAMSUNG"), (272, T_ASCII, "NX mini"),
            (273, T_LONG, [0]), (277, T_SHORT, [1]), (278, T_LONG, [h]), (279, T_LONG, [len(data)]),
            (284, T_SHORT, [1]), (33421, T_SHORT, [2, 2]), (33422, T_BYTE, [0, 1, 1, 2]), (40976, T_LONG, [0])]
    write_tiff_strips(path, ifd0, None, data)
    return V.astype(np.uint16)


def pack_fields(vals, lens):
    """Bit fields (value, length) one after another, most significant bit first."""
    vals = np.asarray(vals, np.int64)
    lens = np.asarray(lens, np.int64)
    start = np.concatenate([[0], np.cumsum(lens)[:-1]])
    total = int(lens.sum())
    bits = np.zeros((total + 7) // 8 * 8, np.uint8)
    for k in range(int(lens.max())):
        m = lens > k
        bits[start[m] + k] = (vals[m] >> (lens[m] - 1 - k)) & 1
    return np.packbits(bits).tobytes()


def hasselblad_3fr(path, w, h, psv=1, seed=1):
    """Hasselblad's compressed 3FR (hasselblad_load_raw): a lossless JPEG header, then for each two pixels two codes
    and their two differences, read as little-endian 32-bit words; each row starts from 0x8000, psv 11 adds half the
    change two rows up. Returns raw_image."""
    rng = np.random.default_rng(seed)
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    base = 0x8000 + 14000 * np.sin(x / 61.0) * np.cos(y / 43.0) + 3000 * ((x.astype(np.int64) + y.astype(np.int64)) & 1)
    V = np.clip(base + rng.normal(0, 150, (h, w)), 0, 65535).astype(np.int64)
    P = np.full_like(V, 0x8000)
    P[:, 2:] = V[:, :-2]
    if psv == 11:
        P[2:, 2:] += V[:-2, 2:] // 2 - V[:-2, :-2] // 2
    d = (V - P).reshape(-1)
    a = np.abs(d)
    cat = np.zeros(d.shape, np.int64)
    nz = a > 0
    cat[nz] = np.floor(np.log2(a[nz])).astype(np.int64) + 1
    assert cat.max() <= 15
    extra = np.where(d >= 0, d, d + (1 << cat) - 1) & ((1 << cat) - 1)
    code = np.array(CODES)[cat]
    clen = np.array(LENS)[cat]
    # each two pixels: code A, code B, bits A, bits B
    vals = np.stack([code[0::2], code[1::2], extra[0::2], extra[1::2]], -1).reshape(-1)
    lens = np.stack([clen[0::2], clen[1::2], cat[0::2], cat[1::2]], -1).reshape(-1)
    keep = lens > 0
    stream = pack_fields(vals[keep], lens[keep])
    stream += b"\0" * ((-len(stream)) % 4) + b"\0" * 16
    words = np.frombuffer(stream, dtype=">u4").astype("<u4").tobytes()
    dht = bytes([0x00]) + bytes(BITS[1:17]) + bytes(ORDER)
    sof = struct.pack(">BHHB", 16, h, w, 1) + bytes([1, 0x11, 0])
    sos = bytes([1, 1, 0x00, psv, 0, 0])
    head = b"\xff\xd8" + seg(0xffc4, dht) + seg(0xffc3, sof) + b"\0" + seg(0xffda, sos)  # LibRaw skips a byte here
    data = head + words
    ifd0 = [(254, T_LONG, [0]), (256, T_LONG, [w]), (257, T_LONG, [h]), (258, T_SHORT, [16]),
            (259, T_SHORT, [7]), (262, T_SHORT, [32803]), (271, T_ASCII, "Hasselblad"), (272, T_ASCII, "CFV"),
            (273, T_LONG, [0]), (277, T_SHORT, [1]), (278, T_LONG, [h]), (279, T_LONG, [len(data)]),
            (284, T_SHORT, [1]), (33421, T_SHORT, [2, 2]), (33422, T_BYTE, [0, 1, 1, 2])]
    write_tiff_strips(path, ifd0, None, data)
    return V.astype(np.uint16)


def ifd_bytes(tags, at):
    """An IFD at file offset at, its values that do not fit after it; next IFD 0."""
    tags = sorted(tags, key=lambda t: t[0])
    n = len(tags)
    blob_at = at + 2 + 12 * n + 4
    head = bytearray(struct.pack("<H", n))
    blobs = bytearray()
    for tag, typ, vals in tags:
        raw = pack_vals(typ, vals)
        count = len(raw) // TSIZE[typ] if typ != T_ASCII else len(raw)
        if len(raw) <= 4:
            head += struct.pack("<HHI", tag, typ, count) + raw.ljust(4, b"\0")
        else:
            if (blob_at + len(blobs)) % 2:
                blobs += b"\0"
            head += struct.pack("<HHII", tag, typ, count, blob_at + len(blobs))
            blobs += raw
    return bytes(head + struct.pack("<I", 0) + blobs)


def write_tiff_strips(path, ifd0, exif, data):
    """IFD0 with one strip and, unless exif is None, an EXIF IFD (34665 and 273 are filled in)."""
    size0 = len(ifd_bytes(ifd0, 8))
    exif_at = (8 + size0 + 1) & ~1
    sizee = len(ifd_bytes(exif, exif_at)) if exif else 0
    data_at = (exif_at + sizee + 15) & ~15
    ifd0 = [(t, ty, [exif_at] if t == 34665 else [data_at] if t == 273 else v) for t, ty, v in ifd0]
    out = bytearray(b"II*\0" + struct.pack("<I", 8))
    out += ifd_bytes(ifd0, 8)
    out += b"\0" * (exif_at - len(out))
    if exif:
        out += ifd_bytes(exif, exif_at)
    out += b"\0" * (data_at - len(out))
    out += data
    Path(path).write_bytes(out)


def rawbench_hash_raw(raw):
    """The hash rawbench prints for a raw_image (rows of raw_width 16-bit values)."""
    h, mask = 1469598103934665603, (1 << 64) - 1
    b = np.ascontiguousarray(raw, dtype="<u2").tobytes()
    words = np.frombuffer(b[:len(b) // 8 * 8], dtype="<u8").tolist()
    for v in words:
        h = ((h ^ v) * 1099511628211) & mask
        h ^= h >> 29
    for byte in b[len(b) // 8 * 8:]:
        h = ((h ^ byte) * 1099511628211) & mask
    return "%016x" % h


# --- Panasonic C8 RW2 ---------------------------------------------------------------------------------------------

def pana8_rw2(path, container, w, h, strips, seed, shifts=False, tight=None):
    """A Panasonic RawFormat 8 (C8) RW2 in a real RW2's clothes: the container's first IFD and all before its raw data
    kept (its sizes and borders set to w x h), RawFormat 8, the C8 tags (0x39 to 0x48) added, the IFD moved before
    the data (a cut file still opens), and each strip random bits: a complete code reads any bits, so the file tests
    that a patched LibRaw reads it as LibRaw does (rawbench against rawbench_base; no hash is worked out here). The
    code: indices 0..6 three bits, then one bit longer each; shifts: some indices' differences shifted up (tag 0x41).
    tight: "pass" or "fail", the last strip's size cut to just past or just short of the 64 bits DecodeC8 reads from
    its last code."""
    d = Path(container).read_bytes()
    assert d[:4] == b"IIU\0"
    ifd = struct.unpack_from("<I", d, 4)[0]
    ents = {}
    for k in range(struct.unpack_from("<H", d, ifd)[0]):
        tag, typ, cnt = struct.unpack_from("<HHI", d, ifd + 2 + 12 * k)
        ents[tag] = (typ, cnt, d[ifd + 2 + 12 * k + 8:ifd + 2 + 12 * k + 12])
    head = d[:struct.unpack_from("<I", ents[0x118][2])[0]]
    lens = [3] * 7 + [4, 5, 6, 7, 8, 9, 10, 11, 12, 12]
    code, c, prev = {}, 0, lens[0]
    for i in sorted(range(17), key=lambda i: (lens[i], i)):  # canonical
        c <<= lens[i] - prev
        prev = lens[i]
        code[i] = c
        c += 1
    assert c == 1 << prev
    shift = [0] * 17
    if shifts:
        shift[1], shift[13], shift[14], shift[15], shift[16] = 1, 1, 1, 2, 2
    used = [lens[i] + max(0, i - shift[i]) for i in range(17)]
    bits_per = sum(2.0 ** -lens[i] * used[i] for i in range(17))
    rng = np.random.default_rng(seed)
    ws = [(w // 2 // strips) * 2] * strips
    ws[0] += w - sum(ws)
    ifd_at = (len(head) + 7) // 8 * 8
    start = ifd_at + 4096
    data, offs, sizes = bytearray(), [], []
    for sw in ws:
        nb = (int((h // 2) * (4 * (sw // 2)) * bits_per * 1.03 / 8) + 8192 + 7) // 8 * 8
        offs.append(start + len(data))
        sizes.append(nb * 8)
        data += rng.integers(0, 256, nb, dtype=np.uint8).tobytes()
    if tight:
        # where the last strip's last code starts (bits from each byte's lowest, as invertBits has them)
        i = strips - 1
        b0 = offs[i] - start
        bits = np.unpackbits(np.frombuffer(bytes(data[b0:b0 + sizes[i] // 8]), np.uint8), bitorder="little")
        n16 = len(bits) - 16
        w16 = np.zeros(n16, np.uint32)
        for k in range(16):
            w16 |= bits[k:k + n16].astype(np.uint32) << (15 - k)
        idx16 = np.zeros(65536, np.int64)
        for k in range(17):
            idx16[code[k] << (16 - lens[k]):(code[k] + 1) << (16 - lens[k])] = k
        w16l, idxl, pos = w16.tolist(), idx16.tolist(), 0
        for _ in range((h // 2) * (4 * (ws[i] // 2)) - 1):
            pos += used[idxl[w16l[pos]]]
        sizes[i] = (pos + 64) // 64 * 64 + (64 if tight == "pass" else 0)
        assert tight == "pass" or pos % 64  # (on a word the 64 bits would fit)

    def short(v):
        return (T_SHORT, 1, struct.pack("<HH", v, 0))

    def five(vals, f):
        return struct.pack("<H", strips) + struct.pack("<12" + f, *(vals + [0] * (12 - len(vals))))

    extra = {0x39: struct.pack("<H6I", 6, *([0] * 6)),  # (gamma: the identity up to 0xfffe)
             0x3A: struct.pack("<H", 6) + b"".join(struct.pack("<HH", 0, v) for v in [0] + [0xFFFF] * 5),
             0x40: struct.pack("<H", 17) + b"".join(struct.pack("<HH", lens[i], code[i]) for i in range(17)),
             0x41: struct.pack("<H17H", 17, *shift),
             0x44: five(offs, "I"), 0x45: five([sum(ws[:i]) for i in range(strips)], "I"), 0x46: five(sizes, "I"),
             0x47: five(ws, "H"), 0x48: five([h] * strips, "H")}
    ents[0x2d] = short(8)
    for t, v in ((0x2, w), (0x3, h), (0x4, 0), (0x5, 0), (0x6, h), (0x7, w), (0x2f, 0), (0x30, 0), (0x31, h),
                 (0x32, w), (0x33, 0), (0x34, 0), (0x35, h), (0x36, w), (0x3B, 0x3FFF), (0x3C, 2000), (0x3D, 2100),
                 (0x3E, 2200), (0x3F, 2050), (0x42, strips), (0x43, 0)):
        ents[t] = short(v)
    for t, v in ((0x117, len(data)), (0x118, start), (0x122, start + len(data))):
        ents[t] = (T_LONG, 1, struct.pack("<I", v))
    tags = sorted(set(ents) | set(extra))
    vals_at = ifd_at + 2 + 12 * len(tags) + 4
    blob, ifdb = bytearray(), bytearray(struct.pack("<H", len(tags)))
    for t in tags:
        if t in extra:
            ifdb += struct.pack("<HHII", t, T_UNDEFINED, len(extra[t]), vals_at + len(blob))
            blob += extra[t]
        else:
            typ, cnt, raw = ents[t]
            ifdb += struct.pack("<HHI", t, typ, cnt) + raw
    ifdb += struct.pack("<I", 0)
    pre = bytearray(head) + b"\0" * (ifd_at - len(head)) + ifdb + blob
    assert len(pre) <= start
    out = pre + b"\0" * (start - len(pre)) + data
    struct.pack_into("<I", out, 4, ifd_at)
    Path(path).write_bytes(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true", help="small Sony and NEF files and the hash rawbench must print")
    ap.add_argument("--out", default=str(OUT))
    ap.add_argument("--rw2", default=str(ROOT / "samples" / "raw" / "DC-S1R_P1000077.RW2"),
                    help="the RW2 the C8 files are made in (tools/fetch_rawset.py fetches it)")
    args = ap.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    if args.check:
        for sub in ("420", "422"):
            dec = sony_arw(out / ("sonyycc_check_%s.arw" % sub), 1100, 700, 512, 512, sub, 5)
            print("sonyycc_check_%s.arw" % sub, rawbench_hash(dec))
        for name, bps, lossy in (("nef_check_14.nef", 14, False), ("nef_check_12.nef", 12, False),
                                 ("nef_check_lossy.nef", 14, True)):
            print(name, rawbench_hash_raw(nikon_nef(out / name, 1204, 800, bps, lossy, 7)))
        for name, bps, split, preds in (("nef_check_split14.nef", 14, 400, None),
                                        ("nef_check_split12.nef", 12, 296, None),
                                        ("nef_check_split14_odd.nef", 14, 401, ((6000, 6100), (6010, 6090))),
                                        ("nef_check_split12_odd.nef", 12, 299, ((2000, 2100), (2010, 2090)))):
            print(name, rawbench_hash_raw(nikon_split_nef(out / name, 1204, 800, bps, split, 10, longs=60,
                                                          preds=preds)))
        print("srw2_check.srw", rawbench_hash_raw(samsung2_srw(out / "srw2_check.srw", 1204, 800, 14, 8)))
        for psv in (1, 11):
            name = "3fr_check_psv%d.3fr" % psv
            print(name, rawbench_hash_raw(hasselblad_3fr(out / name, 1204, 800, psv, 9)))
        return
    deflate_dng(out / "fp32_cfa_p3_256.dng", 3000, 2000, 256, 256, 1, 4, 3, True)
    deflate_dng(out / "fp16_cfa_p34894_256.dng", 3000, 2000, 256, 256, 1, 2, 34894, True, seed=2)
    deflate_dng(out / "fp32_rgb_p34895_512.dng", 2500, 1700, 512, 384, 3, 4, 34895, False, seed=3)
    deflate_dng(out / "fp16_rgb_p3_odd.dng", 1999, 1333, 192, 160, 3, 2, 3, False, seed=4)
    deflate_dng(out / "fp32_cfa_onetile.dng", 800, 600, 800, 600, 1, 4, 3, True, seed=5)
    deflate_dng(out / "fp32_cfa_big.dng", 8000, 6000, 512, 512, 1, 4, 3, True, seed=6, level=1)
    odd_float_dng(out / "odd_nanlost.dng", 2400, 1600, 256, 256, "nanlost", 11)
    odd_float_dng(out / "odd_inf.dng", 2400, 1600, 256, 256, "inf", 12)
    odd_float_dng(out / "odd_neg.dng", 2400, 1600, 256, 256, "neg", 13)
    lossy_dng(out / "lossy_256.dng", 4000, 3000, 256, 256)
    lossy_dng(out / "lossy_odd.dng", 2999, 1999, 512, 384, seed=7)
    lossy_dng(out / "lossy_onetile.dng", 640, 480, 640, 480, seed=8)
    lossy_dng(out / "lossy_big.dng", 8192, 5464, 256, 256, seed=9)
    lossy_dng(out / "lossyodd_big.dng", 2000, 1500, 256, 256, seed=21, quality=85, big_at=9)
    lossy_dng(out / "lossyodd_bigedge.dng", 2000, 1500, 256, 256, seed=21, quality=85, big_at=7)
    lossy_dng(out / "lossyodd_gray.dng", 2000, 1500, 256, 256, seed=21, quality=85, gray_at=12)
    lossless_dng(out / "lj_cfa2_256_big.dng", 6000, 4000, 256, 256, 2, 14, 1)
    lossless_dng(out / "lj_cfa1_odd.dng", 3001, 2001, 512, 384, 1, 16, 2)
    lossless_dng(out / "lj_cfa2_onetile.dng", 640, 480, 640, 480, 2, 12, 3)
    lossless_dng_one(out / "lj_one_cfa2.dng", 6000, 4000, 6000, 4000, 2, 14, 4)
    lossless_dng_one(out / "lj_one_runon.dng", 1000, 600, 1200, 500, 2, 12, 5)
    lossless_dng_one(out / "lj_one_over16.dng", 1200, 800, 1200, 800, 1, 16, 6,
                     {(300, 7): 30000, (500, 0): 30000, (700, 900): -30000})
    lossless_dng_one(out / "lj_one_rgb.dng", 1500, 1000, 4500, 1000, 3, 14, 7, rgb=True)
    sony_arw(out / "sonyycc_m420.arw", 4608, 3072, 512, 512, "420", 1)
    sony_arw(out / "sonyycc_s422.arw", 3456, 2304, 512, 512, "422", 2)
    sony_arw(out / "sonyycc_big420.arw", 6000, 4000, 512, 512, "420", 3)
    sony_shortened(out / "sonyycc_m420.arw", out / "sonyshort_small.arw", {3: 1, 4: 2, 10: 3, 11: 1, 20: 2, 40: 3})
    sony_shortened(out / "sonyycc_m420.arw", out / "sonyshort_big.arw", {2: 40, 7: 900, 15: 5000, 33: 123})
    sony_shortened(out / "sonyycc_m420.arw", out / "sonyshort_mix.arw", {k: (k % 4) + 1 for k in range(0, 54, 3)})
    nikon_nef(out / "nef_14_lossless.nef", 8288, 5520, 14, False, 1)
    nikon_nef(out / "nef_12_lossless.nef", 6048, 4032, 12, False, 2)
    nikon_nef(out / "nef_14_lossy.nef", 8288, 5520, 14, True, 3)
    nikon_nef(out / "nef_14_over.nef", 1204, 800, 14, False, 4, {(100, 500): 16390, (700, 3): 20000})
    nikon_nef(out / "nef_12_over.nef", 1204, 800, 12, False, 5, {(0, 0): 4096, (1, 1203): 5000})
    nikon_split_nef(out / "nef_split14.nef", 8288, 5520, 14, 2760, 6, longs=4000)
    nikon_split_nef(out / "nef_split12.nef", 6048, 4032, 12, 2016, 7, longs=4000)
    nikon_split_nef(out / "nef_split12_odd.nef", 5584, 3726, 12, 1555, 12, longs=4000,
                    preds=((2000, 2100), (2010, 2090)))
    nikon_split_nef(out / "nef_split14_over.nef", 1204, 800, 14, 400, 8, ((600, 6, 14, 0x3fff),))
    nikon_split_nef(out / "nef_split12_over.nef", 1204, 800, 12, 296, 9, ((20, 2, 12, 0xfff),))
    samsung2_srw(out / "srw2_14.srw", 5472, 3648, 14, 1)
    samsung2_srw(out / "srw2_12.srw", 4608, 3072, 12, 2)
    samsung2_srw(out / "srw2_over.srw", 1204, 800, 12, 3, {(10, 10): 4100, (799, 0): 4500})
    hasselblad_3fr(out / "3fr_psv1.3fr", 8272, 6200, 1, 1)
    hasselblad_3fr(out / "3fr_psv11.3fr", 8272, 6200, 11, 2)
    hasselblad_3fr(out / "3fr_psv11_odd.3fr", 1810, 1203, 11, 3)
    if Path(args.rw2).is_file():
        pana8_rw2(out / "c8_24mp.rw2", args.rw2, 6024, 4020, 4, 1)
        pana8_rw2(out / "c8_47mp_shifts.rw2", args.rw2, 8448, 5632, 5, 2, True)
        pana8_rw2(out / "c8_mid2_shifts.rw2", args.rw2, 2048, 1040, 2, 3, True)
        pana8_rw2(out / "c8_mid5.rw2", args.rw2, 5120, 1040, 5, 4)
        pana8_rw2(out / "c8_tight_pass.rw2", args.rw2, 2048, 1040, 2, 5, True, "pass")
        pana8_rw2(out / "c8_tight_fail.rw2", args.rw2, 2048, 1040, 2, 5, True, "fail")
    else:
        print("no C8 files: they need %s (tools/fetch_rawset.py)" % args.rw2)
    for f in sorted(out.iterdir()):
        print("%-28s %11d" % (f.name, f.stat().st_size))


if __name__ == "__main__":
    sys.exit(main())
