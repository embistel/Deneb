"""Writes TIFF test files for Deneb's TIFF decoder (src/codec/tiff.cpp) into <out-dir> (426 files, 1.2 GB):
uncompressed ones, read in place, and deflate ones, read by libtiff (in parallel from 1 MP and 8 strips or tiles), in
both byte orders, as strips and tiles, contiguous and planar, every sample type the decoder keeps (8/16/32-bit
integers, signed ones, half and float), gray, gray + alpha, RGB, RGBA and extra samples, min-is-white, FillOrder 2,
predictor 2, multi-page files, widths around the byte shuffles' steps, BigTIFF, and 46 broken files (offsets past
the end, byte counts zero, short or missing, strips missing, cut files, corrupt deflate data). Then Pillow's own TIFFs: every
mode in every compression it writes, and JPEG. The files are written by hand (libtiff writes no broken ones), except
Pillow's.

    python tools/make_tiffset.py <out-dir> [photo]

A build is checked against an older one with deneb-cli hash --pages over every file (all threads, --threads 1 and 3):
pixels and error texts must be the same.
"""
import os
import struct
import sys
import zlib

import numpy as np
from PIL import Image

out = sys.argv[1]
os.makedirs(out, exist_ok=True)
rng = np.random.default_rng(7)

DT = {(8, 1): "u1", (16, 1): "u2", (32, 1): "u4", (8, 2): "i1", (16, 2): "i2", (32, 2): "i4", (16, 3): "f2", (32, 3): "f4"}


def picture(h, w, spp, bps, sf):
    """Smooth gradients plus noise, so wrong rows, swapped bytes or channels show in the hash."""
    y, x = np.mgrid[0:h, 0:w]
    chans = []
    for c in range(spp):
        base = (x * (c + 1) * 7 + y * (5 - c) * 3 + c * 41) % 997 / 997.0
        base = base + rng.random((h, w)) * 0.05
        chans.append(base)
    a = np.stack(chans, -1)
    if sf == 3:
        return (a * 4 - 1).astype(np.float32)  # some negatives and values past 1
    if sf == 2:
        lim = 2 ** (bps - 1)
        return np.clip((a - 0.5) * 2 * lim, -lim, lim - 1).astype(np.int64)
    return np.clip(a * (2 ** bps), 0, 2 ** bps - 1).astype(np.uint64)


def write(name, h, w, spp=3, bps=8, sf=1, photo=2, order="<", planar=1, rps=None, tile=None, comp=1,
          predictor=1, extra=None, fill=1, orient=None, pages=None, mangle=None, no_rps=False, ifd_first=False,
          big=False):
    """One page (or pages: a list of dicts) written by hand: header, image data, IFD at the end. big: BigTIFF."""
    pages = pages or [dict(h=h, w=w, spp=spp, bps=bps, sf=sf, photo=photo, planar=planar, rps=rps, tile=tile,
                           comp=comp, predictor=predictor, extra=extra, fill=fill, orient=orient, no_rps=no_rps)]
    magic = b"II" if order == "<" else b"MM"
    # BigTIFF: version 43, offset size 8, the first IFD's offset in 8 bytes; IFD counts of 8 bytes, entries of 20
    # (tag, type, count of 8, value or offset of 8), next-IFD offsets of 8; offsets and byte counts as LONG8 (16).
    hdr, cnt, ent, val, nxt = (16, "Q", 20, 8, "Q") if big else (8, "H", 12, 4, "I")
    body = bytearray(struct.pack(order + "2sHHHQ", magic, 43, 8, 0, 0) if big else
                     struct.pack(order + "2sHI", magic, 42, 0))
    chunk_type = 16 if big else 4
    ifd_offsets = []
    ifds = []
    for p in pages:
        h, w, spp, bps, sf = p["h"], p["w"], p["spp"], p["bps"], p["sf"]
        a = picture(h, w, spp, bps, sf)
        dt = np.dtype(order + DT[(bps, sf)])
        a = a.astype(dt)
        planes = [a[..., c:c + 1] for c in range(spp)] if p["planar"] == 2 else [a]
        chunks = []
        tile = p["tile"]
        for pl in planes:
            if tile:
                tw, th = tile
                for ty in range(0, h, th):
                    for tx in range(0, w, tw):
                        t = np.zeros((th, tw, pl.shape[2]), dt)
                        part = pl[ty:ty + th, tx:tx + tw]
                        t[:part.shape[0], :part.shape[1]] = part
                        chunks.append(t)
            else:
                r = p["rps"] or h
                for y in range(0, h, r):
                    chunks.append(pl[y:y + r])
        datas = []
        for c in chunks:
            if p["predictor"] == 2:
                c = c.copy()
                c[:, 1:] = (c[:, 1:].astype(np.int64) - c[:, :-1].astype(np.int64)).astype(dt)
            raw = c.tobytes()
            if p["fill"] == 2:
                raw = bytes(int(f"{b:08b}"[::-1], 2) for b in raw)
            datas.append(zlib.compress(raw) if p["comp"] == 8 else raw)
        offs = []
        for d in datas:
            offs.append(len(body))
            body += d
            if len(body) % 2:
                body += b"\0"
        tags = {256: (4, [w]), 257: (4, [h]), 258: (3, [bps] * spp), 259: (3, [p["comp"]]), 262: (3, [p["photo"]]),
                277: (3, [spp]), 284: (3, [p["planar"]]), 339: (3, [sf] * spp)}
        if p["fill"] != 1:
            tags[266] = (3, [p["fill"]])
        if p["predictor"] != 1:
            tags[317] = (3, [p["predictor"]])
        if p["orient"]:
            tags[274] = (3, [p["orient"]])
        nextra = spp - (3 if p["photo"] == 2 else 1)
        if nextra > 0:
            tags[338] = (3, p["extra"] or [0] * nextra)
        counts = [len(d) for d in datas]
        if tile:
            tags[322] = (4, [tile[0]])
            tags[323] = (4, [tile[1]])
            tags[324] = (chunk_type, offs)
            tags[325] = (chunk_type, counts)
        else:
            if not p["no_rps"]:
                tags[278] = (4, [p["rps"] or h])
            tags[273] = (chunk_type, offs)
            tags[279] = (chunk_type, counts)
        ifds.append(tags)

    def build_ifd(tags, at):
        n = len(tags)
        extra_at = at + struct.calcsize(cnt) + n * ent + val
        entries, blobs = [], bytearray()
        for tag in sorted(tags):
            typ, vals = tags[tag]
            fmt = {3: "H", 4: "I", 16: "Q"}[typ]
            data = struct.pack(order + fmt * len(vals), *vals)
            head = struct.pack(order + "HH" + cnt.replace("H", "I"), tag, typ, len(vals))
            if len(data) <= val:
                entries.append(head + data.ljust(val, b"\0"))
            else:
                entries.append(head + struct.pack(order + nxt, extra_at + len(blobs)))
                blobs += data
                if len(blobs) % 2:
                    blobs += b"\0"
        return struct.pack(order + cnt, n) + b"".join(entries) + bytes(val) + blobs

    for tags in ifds:
        if mangle and "tags" in mangle:
            mangle["tags"](tags)
    if ifd_first:  # (one page) the IFD before the data, so that cutting the file cuts the data
        tags = ifds[0]
        shift = len(build_ifd(tags, hdr))
        for t in (273, 324):
            if t in tags:
                typ, vals = tags[t]
                tags[t] = (typ, [v + shift for v in vals])
        body = body[:hdr] + build_ifd(tags, hdr) + body[hdr:]
        ifd_offsets = [hdr]
    else:  # IFDs after the data, each pointing at the next
        for tags in ifds:
            ifd_offsets.append(len(body))
            body += build_ifd(tags, len(body))
    struct.pack_into(order + nxt, body, hdr - val, ifd_offsets[0])
    for i in range(len(ifd_offsets) - 1):
        n = struct.unpack_from(order + cnt, body, ifd_offsets[i])[0]
        struct.pack_into(order + nxt, body, ifd_offsets[i] + struct.calcsize(cnt) + n * ent, ifd_offsets[i + 1])
    if mangle and "bytes" in mangle:
        body = mangle["bytes"](body)
    with open(os.path.join(out, name + ".tif"), "wb") as f:
        f.write(body)


S, M = (193, 257), (1100, 1201)  # small (odd), over 1 MP
for order, tag in (("<", "le"), (">", "be")):
    for comp, cn in ((1, "none"), (8, "zip")):
        for (h, w), sz in ((S, "s"), (M, "m")):
            k = f"{cn}_{tag}_{sz}"
            write(f"{k}_u8_gray", h, w, 1, 8, 1, 1, order, rps=16, comp=comp)
            write(f"{k}_u8_gray_onestrip", h, w, 1, 8, 1, 1, order, comp=comp)
            write(f"{k}_u8_rgb", h, w, 3, 8, 1, 2, order, rps=7, comp=comp)
            write(f"{k}_u8_rgba", h, w, 4, 8, 1, 2, order, rps=32, comp=comp, extra=[2])
            write(f"{k}_u8_graya", h, w, 2, 8, 1, 1, order, rps=9, comp=comp, extra=[1])
            write(f"{k}_u8_rgb2x", h, w, 5, 8, 1, 2, order, rps=10, comp=comp)
            write(f"{k}_u8_gray2x", h, w, 3, 8, 1, 1, order, rps=10, comp=comp)
            write(f"{k}_u8_white", h, w, 1, 8, 1, 0, order, rps=16, comp=comp)
            write(f"{k}_u16_gray", h, w, 1, 16, 1, 1, order, rps=16, comp=comp)
            write(f"{k}_u16_rgb", h, w, 3, 16, 1, 2, order, rps=5, comp=comp)
            write(f"{k}_u16_rgba", h, w, 4, 16, 1, 2, order, rps=16, comp=comp, extra=[2])
            write(f"{k}_u16_white", h, w, 1, 16, 1, 0, order, rps=16, comp=comp)
            write(f"{k}_f32_gray", h, w, 1, 32, 3, 1, order, rps=16, comp=comp)
            write(f"{k}_f32_rgb", h, w, 3, 32, 3, 2, order, rps=16, comp=comp)
            write(f"{k}_f16_rgb", h, w, 3, 16, 3, 2, order, rps=16, comp=comp)
            write(f"{k}_i8_gray", h, w, 1, 8, 2, 1, order, rps=16, comp=comp)
            write(f"{k}_i16_gray", h, w, 1, 16, 2, 1, order, rps=16, comp=comp)
            write(f"{k}_i32_rgb", h, w, 3, 32, 2, 2, order, rps=16, comp=comp)
            write(f"{k}_u32_gray", h, w, 1, 32, 1, 1, order, rps=16, comp=comp)
            write(f"{k}_planar_u8_rgb", h, w, 3, 8, 1, 2, order, planar=2, rps=16, comp=comp)
            write(f"{k}_planar_u16_rgba", h, w, 4, 16, 1, 2, order, planar=2, rps=16, comp=comp, extra=[2])
            write(f"{k}_planar_u8_gray2x", h, w, 3, 8, 1, 1, order, planar=2, rps=16, comp=comp)
            write(f"{k}_planar_f32_rgb", h, w, 3, 32, 3, 2, order, planar=2, rps=16, comp=comp)
            write(f"{k}_tile_u8_rgb", h, w, 3, 8, 1, 2, order, tile=(64, 48), comp=comp)
            write(f"{k}_tile_u8_gray", h, w, 1, 8, 1, 1, order, tile=(32, 16), comp=comp)
            write(f"{k}_tile_u16_rgb", h, w, 3, 16, 1, 2, order, tile=(48, 32), comp=comp)
            write(f"{k}_tile_planar_u16_rgb", h, w, 3, 16, 1, 2, order, planar=2, tile=(64, 64), comp=comp)
            write(f"{k}_tile_f32_rgba", h, w, 4, 32, 3, 2, order, tile=(32, 32), comp=comp, extra=[2])
            write(f"{k}_tile_big", h, w, 3, 8, 1, 2, order, tile=(512, 512), comp=comp)
            write(f"{k}_orient6", h, w, 3, 8, 1, 2, order, rps=16, comp=comp, orient=6)
            write(f"{k}_no_rps", h, w, 3, 8, 1, 2, order, comp=comp, no_rps=True)
        if comp == 8:
            write(f"zip_{tag}_m_u8_rgb_pred", M[0], M[1], 3, 8, 1, 2, order, rps=8, comp=8, predictor=2)
            write(f"zip_{tag}_m_u16_rgb_pred", M[0], M[1], 3, 16, 1, 2, order, rps=8, comp=8, predictor=2)
    # widths around the 16- and 8-pixel steps of the shuffles
    for w in (1, 2, 15, 16, 17, 31, 33, 47, 48, 49):
        write(f"none_{tag}_w{w}_u8_rgb", 9, w, 3, 8, 1, 2, order, rps=4)
        write(f"none_{tag}_w{w}_u16_rgb", 9, w, 3, 16, 1, 2, order, rps=4)
        write(f"none_{tag}_w{w}_u16_gray", 9, w, 1, 16, 1, 1, order, rps=4)
    write(f"none_{tag}_h1", 1, 300, 3, 8, 1, 2, order)
    write(f"none_{tag}_fill2", S[0], S[1], 1, 8, 1, 1, order, rps=16, fill=2)
    write(f"none_{tag}_fill2_u16", S[0], S[1], 1, 16, 1, 1, order, rps=16, fill=2)
    write(f"none_{tag}_pages", 0, 0, order=order, pages=[
        dict(h=S[0], w=S[1], spp=1, bps=8, sf=1, photo=1, planar=1, rps=16, tile=None, comp=1, predictor=1, extra=None, fill=1, orient=None, no_rps=False),
        dict(h=M[0], w=M[1], spp=3, bps=16, sf=1, photo=2, planar=1, rps=64, tile=None, comp=1, predictor=1, extra=None, fill=1, orient=None, no_rps=False),
        dict(h=S[0], w=S[1], spp=3, bps=8, sf=1, photo=2, planar=2, rps=None, tile=(32, 32), comp=1, predictor=1, extra=None, fill=1, orient=None, no_rps=False)])
    # BigTIFF: offsets and byte counts of 8 bytes
    h, w = M
    write(f"big_{tag}_u8_rgb", h, w, 3, 8, 1, 2, order, rps=16, big=True)
    write(f"big_{tag}_u16_rgb_onestrip", h, w, 3, 16, 1, 2, order, big=True)
    write(f"big_{tag}_planar_u16_rgba", h, w, 4, 16, 1, 2, order, planar=2, rps=16, extra=[2], big=True)
    write(f"big_{tag}_planar_u8_rgb_onestrip", h, w, 3, 8, 1, 2, order, planar=2, big=True)
    write(f"big_{tag}_tile_f32_rgb", h, w, 3, 32, 3, 2, order, tile=(64, 48), big=True)
    write(f"big_{tag}_zip_u8_rgb", h, w, 3, 8, 1, 2, order, rps=16, comp=8, big=True)
    write(f"big_{tag}_pages", 0, 0, order=order, big=True, pages=[
        dict(h=S[0], w=S[1], spp=1, bps=8, sf=1, photo=1, planar=1, rps=16, tile=None, comp=1, predictor=1, extra=None, fill=1, orient=None, no_rps=False),
        dict(h=M[0], w=M[1], spp=3, bps=16, sf=1, photo=2, planar=1, rps=64, tile=None, comp=1, predictor=1, extra=None, fill=1, orient=None, no_rps=False)])
    write(f"bad_{tag}_big_offset_past_end", h, w, 3, 8, 1, 2, order, rps=16, big=True,
          mangle={"tags": lambda t: t.__setitem__(273, (16, t[273][1][:5] + [2 ** 40] + t[273][1][6:]))})
    write(f"bad_{tag}_big_cut", h, w, 3, 8, 1, 2, order, rps=16, big=True, ifd_first=True,
          mangle={"bytes": lambda b: b[:len(b) * 2 // 3]})

    # Broken files (uncompressed: the in-place path must send them to libtiff, which fails or reads as before)
    def cut(n):
        return {"bytes": lambda b: b[:n]}

    def set_tag(tag, fn):
        def m(tags):
            typ, vals = tags[tag]
            tags[tag] = (typ, fn(list(vals)))
        return {"tags": m}

    def drop_tag(tag):
        return {"tags": lambda tags: tags.pop(tag, None)}

    h, w = M
    base = dict(h=h, w=w, spp=3, bps=8, sf=1, photo=2, order=order, rps=16)
    write(f"bad_{tag}_offset_past_end", mangle=set_tag(273, lambda v: v[:5] + [10 ** 9] + v[6:]), **base)
    write(f"bad_{tag}_offset_near_end", mangle=set_tag(273, lambda v: v[:-1] + [v[-1] + 10 ** 6]), **base)
    write(f"bad_{tag}_counts_zero", mangle=set_tag(279, lambda v: [0] * len(v)), **base)
    write(f"bad_{tag}_counts_short", mangle=set_tag(279, lambda v: [x // 2 for x in v]), **base)
    write(f"bad_{tag}_counts_huge", mangle=set_tag(279, lambda v: [10 ** 9] * len(v)), **base)
    write(f"bad_{tag}_counts_missing", mangle=drop_tag(279), **base)
    write(f"bad_{tag}_few_offsets", mangle=set_tag(273, lambda v: v[:len(v) // 2]), **base)
    write(f"bad_{tag}_offsets_shuffled", mangle=set_tag(273, lambda v: v[::-1]), **base)
    write(f"bad_{tag}_rps_zero", mangle=set_tag(278, lambda v: [0]), **base)
    write(f"bad_{tag}_rps_huge", mangle=set_tag(278, lambda v: [h * 4]), **base)
    write(f"bad_{tag}_rps_smaller", mangle=set_tag(278, lambda v: [8]), **base)
    write(f"bad_{tag}_rps_larger", mangle=set_tag(278, lambda v: [32]), **base)
    write(f"bad_{tag}_tile_offset_past_end", h=h, w=w, spp=3, bps=8, sf=1, photo=2, order=order, tile=(64, 64),
          mangle=set_tag(324, lambda v: v[:3] + [10 ** 9] + v[4:]))
    write(f"bad_{tag}_tile_few", h=h, w=w, spp=3, bps=8, sf=1, photo=2, order=order, tile=(64, 64),
          mangle=set_tag(324, lambda v: v[:-7]))
    write(f"bad_{tag}_planar_few", h=h, w=w, spp=3, bps=8, sf=1, photo=2, order=order, planar=2, rps=16,
          mangle=set_tag(273, lambda v: v[:len(v) - 10]))
    full = os.path.getsize(os.path.join(out, f"none_{tag}_m_u8_rgb.tif"))
    for i, frac in enumerate((0.3, 0.7, 0.999)):
        write(f"bad_{tag}_cut{i}", mangle=cut(int(full * frac)), ifd_first=True, **base)
    write(f"bad_{tag}_onestrip_cut", h=h, w=w, spp=1, bps=8, sf=1, photo=1, order=order, mangle=cut(int(h * w * 0.6)), ifd_first=True)
    write(f"bad_{tag}_tile_cut", h=h, w=w, spp=3, bps=16, sf=1, photo=2, order=order, tile=(64, 64), mangle=cut(int(full * 1.2)), ifd_first=True)
    write(f"ok_{tag}_ifd_first", ifd_first=True, **base)
    write(f"bad_{tag}_zip_corrupt", h=h, w=w, spp=3, bps=8, sf=1, photo=2, order=order, rps=16, comp=8,
          mangle={"bytes": lambda b: b[:5000] + bytes(1000) + b[6000:]})

# Pillow's own (libtiff): every mode and compression it writes.
src = np.asarray(Image.open(sys.argv[2]).convert("RGB")) if len(sys.argv) > 2 else (picture(1100, 1201, 3, 8, 1)).astype(np.uint8)
im = Image.fromarray(src[:1100, :1201])
modes = {"L": im.convert("L"), "LA": im.convert("LA"), "RGB": im, "RGBA": im.convert("RGBA"), "1": im.convert("1"),
         "P": im.convert("P"), "CMYK": im.convert("CMYK"), "I;16": im.convert("L").point(lambda v: v).convert("I;16"),
         "F": im.convert("F"), "I": im.convert("I")}
for mode, m in modes.items():
    for comp in (None, "tiff_lzw", "tiff_adobe_deflate", "packbits"):
        try:
            m.save(os.path.join(out, f"pil_{mode.replace(';', '')}_{comp or 'none'}.tif"), compression=comp)
        except Exception as e:  # noqa: BLE001
            print("skip", mode, comp, e)
for q in (50, 92):
    im.save(os.path.join(out, f"pil_RGB_jpeg{q}.tif"), compression="jpeg", quality=q)
im.convert("YCbCr").save(os.path.join(out, "pil_YCbCr_jpeg.tif"), compression="jpeg")
im.convert("L").save(os.path.join(out, "pil_L_jpeg.tif"), compression="jpeg")
print(len(os.listdir(out)), "files")
