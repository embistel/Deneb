"""Builds synthetic astro test files in samples/astro/synth/: FITS, XISF and SER, each with a known answer.

    python tools/make_astroset.py           about 300 MB
    python tools/make_astroset.py --big     adds a 9576 x 6388 (61 MP, IMX455-sized) 16-bit light frame: +122 MB

Every picture is drawn upright first, with "TOP" in its top-left corner; colour pictures and colour filter arrays
also get red, green and blue patches marked R, G, B under it. A reader that puts the rows the right way up and reads
the Bayer pattern right shows TOP the right way up and each patch in its own colour. Each file is then written the way
its case needs: FITS rows bottom-up (the FITS display convention) unless ROWORDER says TOP-DOWN; XISF and SER rows
top-down, as those formats define them.

The Bayer pattern of a FITS file follows the rule Han Kleijn's test images (Bayer_test_pattern_v6, see
samples/astro/README.md) agree on: BAYERPAT, XBAYROFF and YBAYROFF are read on the rows in top-down order, so a
BOTTOM-UP file is turned top-down before the pattern is laid on its first row; a file with no ROWORDER is top-down.

synth/INDEX.md lists every file with what it tests and what a correct reader shows.
"""
import argparse
import datetime
import gzip
import shutil
import struct
import zlib
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "samples" / "astro" / "synth"
INDEX = []  # (section, file, tests, expected)
LEVEL = 0.45  # the TOP label and the R G B patches: a fraction of full scale, visible with or without a stretch


def note(section, path, tests, expect):
    INDEX.append((section, path.relative_to(OUT).as_posix(), tests, expect))
    print(f"  {path.relative_to(OUT).as_posix():42} {path.stat().st_size / 1e6:7.2f} MB")


# ------------------------------------------------------------------ scene (upright, fractions of full scale)
def marks(h, w, colour):
    """The TOP label (and R G B patches) of an h x w picture: rgb (mh, mw, 3) and its coverage (mh, mw), both 0..1,
    for the picture's top-left mh x mw corner."""
    s = max(14, min(h, w) // 14)
    pad = s // 2
    mw, mh = min(w, pad + 6 * s + pad), min(h, 5 * s)
    rgb = Image.new("RGB", (mw, mh))
    cov = Image.new("L", (mw, mh))
    d, dc = ImageDraw.Draw(rgb), ImageDraw.Draw(cov)
    font = ImageFont.load_default(size=s)
    b = d.textbbox((pad, pad), "TOP", font=font)
    box = (b[0] - pad // 2, b[1] - pad // 2, b[2] + pad // 2, b[3] + pad // 2)
    dc.rectangle(box, fill=255)
    d.text((pad, pad), "TOP", fill=(255, 255, 255), font=font)
    if colour:
        y = box[3] + pad
        for i, (name, c) in enumerate((("R", (255, 0, 0)), ("G", (0, 255, 0)), ("B", (0, 0, 255)))):
            x = pad + i * 2 * s
            r = (x, y, x + int(1.7 * s), y + int(1.7 * s))
            d.rectangle(r, fill=c)
            dc.rectangle(r, fill=255)
            t = d.textbbox((0, 0), name, font=font)
            d.text((x + (r[2] - x - (t[2] - t[0])) // 2 - t[0], y + (r[3] - y - (t[3] - t[1])) // 2 - t[1]), name,
                   fill=(0, 0, 0), font=font)
    return np.asarray(rgb, np.float64) / 255, np.asarray(cov, np.float64) / 255


def with_marks(img):
    """img: upright (h, w), or (3, h, w) for colour, 0..1. A copy with the marks laid over its top-left corner:
    TOP for a gray picture, TOP and the R G B patches for a colour one."""
    out = img.copy()
    h, w = img.shape[-2:]
    rgb, cov = marks(h, w, img.ndim == 3)
    mh, mw = cov.shape
    if img.ndim == 2:
        out[:mh, :mw] = img[:mh, :mw] * (1 - cov) + LEVEL * rgb[..., 0] * cov
    else:
        out[:, :mh, :mw] = img[:, :mh, :mw] * (1 - cov) + LEVEL * rgb.transpose(2, 0, 1) * cov
    return out


def smooth_field(h, w, rng, blobs=14):
    """A smooth nebula-like map, 0..1."""
    gh, gw = max(8, h // 8), max(8, w // 8)
    y, x = np.mgrid[0:gh, 0:gw].astype(np.float64)
    n = np.zeros((gh, gw))
    for _ in range(blobs):
        cx, cy = rng.uniform(0, gw), rng.uniform(0, gh)
        s = rng.uniform(0.05, 0.22) * min(gw, gh)
        n += rng.uniform(0.3, 1.0) * np.exp(-((x - cx) ** 2 + (y - cy) ** 2) / (2 * s * s))
    n *= 1 + 0.35 * np.sin(x / gw * 9 + 2 * np.sin(y / gh * 5))
    n = np.clip(n / n.max(), 0, 1)
    return np.asarray(Image.fromarray(n.astype(np.float32), mode="F").resize((w, h), Image.BICUBIC), np.float64).clip(0, 1)


class Field:
    """One patch of sky: stars and nebulosity, rendered with a shift, a seeing and a sky of each frame's own."""

    def __init__(self, h, w, seed, colour=False, stars=None):
        rng = np.random.default_rng(seed)
        self.h, self.w, self.colour = h, w, colour
        n = stars or max(60, h * w // 2200)
        self.x = rng.uniform(-20, w + 20, n)
        self.y = rng.uniform(-20, h + 20, n)
        self.flux = 10 ** rng.uniform(-3.3, 0.7, n)  # peak as a fraction of full scale; above 1 saturates
        t = rng.uniform(0, 1, n)                      # 0 cool (red) .. 1 hot (blue)
        self.tint = np.stack([1.0 - 0.45 * t, 0.9 - 0.1 * np.abs(t - 0.5), 0.55 + 0.45 * t])
        self.ha = smooth_field(h, w, rng)                       # red emission
        self.oiii = smooth_field(h, w, rng, blobs=8) ** 1.5     # teal emission

    def render(self, shift=(0.0, 0.0), sigma=1.6, elong=1.0, angle=0.0, sky=1.0, transparency=1.0, noise_seed=None,
               pedestal=0.008, satellite=None, response=(1.0, 1.0, 1.0)):
        """Upright frame, 0..1 (clipped): (h, w), or (3, h, w) for colour. response: the R G B gain of a sensor."""
        h, w, c = self.h, self.w, (3 if self.colour else 1)
        img = np.zeros((c, h, w))
        sx, sy = sigma * elong, sigma
        r = int(np.ceil(4 * max(sx, sy))) + 1
        yy, xx = np.mgrid[-r:r + 1, -r:r + 1].astype(np.float64)
        ca, sa = np.cos(angle), np.sin(angle)
        norm = 1.6 * 1.6 / (sx * sy)  # same total light whatever the seeing: a wider star has a lower peak
        for x, y, f, tint in zip(self.x + shift[0], self.y + shift[1], self.flux * transparency, self.tint.T):
            ix, iy = int(np.floor(x)), int(np.floor(y))
            if ix < -r or iy < -r or ix >= w + r or iy >= h + r:
                continue
            dx, dy = xx - (x - ix), yy - (y - iy)
            u, v = dx * ca + dy * sa, -dx * sa + dy * ca
            psf = np.exp(-(u * u / (2 * sx * sx) + v * v / (2 * sy * sy))) * f * norm
            x0, y0, x1, y1 = max(ix - r, 0), max(iy - r, 0), min(ix + r + 1, w), min(iy + r + 1, h)
            p = psf[y0 - (iy - r):y1 - (iy - r), x0 - (ix - r):x1 - (ix - r)]
            if self.colour:
                img[:, y0:y1, x0:x1] += p[None] * tint[:, None, None]
            else:
                img[0, y0:y1, x0:x1] += p
        m = max(h, w)
        bg = (0.010 + 0.006 * np.arange(w)[None, :] / m + 0.003 * np.arange(h)[:, None] / m) * sky
        if self.colour:
            img += bg[None] * np.array([0.9, 1.0, 1.1])[:, None, None]
            img += 0.025 * transparency * (self.ha[None] * np.array([1.0, 0.12, 0.08])[:, None, None]
                                           + self.oiii[None] * np.array([0.08, 0.7, 0.8])[:, None, None])
        else:
            img += bg[None] + 0.02 * transparency * (self.ha + 0.6 * self.oiii)[None]
        if satellite:
            (ax, ay), (bx, by) = satellite
            py, px = np.mgrid[0:h, 0:w].astype(np.float64)
            t = np.clip(((px - ax) * (bx - ax) + (py - ay) * (by - ay)) / ((bx - ax) ** 2 + (by - ay) ** 2), 0, 1)
            d2 = (px - ax - t * (bx - ax)) ** 2 + (py - ay - t * (by - ay)) ** 2
            img += 0.35 * np.exp(-d2 / 2.0)[None]
        img *= np.array(response[:c])[:, None, None]
        rng = np.random.default_rng(noise_seed)
        img += pedestal
        img += rng.normal(0, 1, img.shape) * np.sqrt(np.maximum(img, 0) / 65535 * 0.6 + 0.0004 ** 2)
        img = np.clip(img, 0, 1)
        return img if self.colour else img[0]


def mosaic(rgb, pattern):
    """A colour filter array of an upright (3, h, w) picture, pattern on its first (top) row."""
    h, w = rgb.shape[1:]
    out = np.empty((h, w))
    for i, ch in enumerate(pattern):
        y, x = divmod(i, 2)
        out[y::2, x::2] = rgb["RGB".index(ch), y::2, x::2]
    return out


# ------------------------------------------------------------------ FITS
def card(key, value=None, comment=""):
    if value is None:  # COMMENT, HISTORY, a blank keyword
        return f"{key:<8}{comment}"[:80].ljust(80)
    if isinstance(value, (bool, np.bool_)):
        v = f"{'T' if value else 'F':>20}"
    elif isinstance(value, (int, np.integer)):
        v = f"{int(value):>20}"
    elif isinstance(value, float):
        s = repr(value).upper()
        v = f"{s if ('.' in s or 'E' in s) else s + '.':>20}"
    else:
        s = "'" + str(value).replace("'", "''").ljust(8) + "'"
        v = f"{s:<20}"
    c = f"{key:<8}= {v}"
    if comment:
        c += " / " + comment
    return c[:80].ljust(80)


def long_string(key, s, comment=""):
    """A string value too long for one card, by the CONTINUE convention (each part but the last ends in &)."""
    parts = [s[i:i + 60] for i in range(0, len(s), 60)]
    out = []
    for i, part in enumerate(parts):
        v = "'" + part.replace("'", "''") + ("&" if i < len(parts) - 1 else "") + "'"
        c = f"{key:<8}= {v}" if i == 0 else f"CONTINUE  {v}"
        if i == len(parts) - 1 and comment:
            c += " / " + comment
        out.append(c[:80].ljust(80))
    return out


def header(cards):
    s = "".join(cards) + "END".ljust(80)
    return (s + " " * (-len(s) % 2880)).encode("ascii")


DT = {8: ">u1", 16: ">i2", 32: ">i4", -32: ">f4", -64: ">f8"}


def hdu(stored, bitpix, extra=(), primary=True, bottom_up=True, extend=False):
    """One HDU. stored: the values as they go in the file (before BSCALE / BZERO), upright, (h, w) or (n, h, w);
    None for a header with no data. bottom_up: the first row written is the bottom one (the FITS convention)."""
    cards = [card("SIMPLE", True, "file does conform to FITS standard") if primary
             else card("XTENSION", "IMAGE", "IMAGE extension"), card("BITPIX", bitpix, "number of bits per data pixel")]
    if stored is None:
        cards.append(card("NAXIS", 0, "number of data axes"))
        data = b""
    else:
        a = np.asarray(stored)
        if bottom_up:
            a = a[..., ::-1, :]
        dims = a.shape[::-1]
        cards.append(card("NAXIS", len(dims), "number of data axes"))
        cards += [card(f"NAXIS{i + 1}", d, f"length of data axis {i + 1}") for i, d in enumerate(dims)]
        raw = np.ascontiguousarray(a).astype(DT[bitpix]).tobytes()
        data = raw + b"\0" * (-len(raw) % 2880)
    if not primary:
        cards += [card("PCOUNT", 0, "required keyword; must = 0"), card("GCOUNT", 1, "required keyword; must = 1")]
    elif extend:
        cards.append(card("EXTEND", True, "FITS dataset may contain extensions"))
    return header(cards + list(extra)) + data


def u16(x):
    return np.round(np.clip(x, 0, 1) * 65535).astype(np.int64)


def write(path, *hdus):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"".join(hdus))


def acq(exptime=120.0, date="2026-12-01T21:14:05.123", filt="L", imagetyp="Light Frame", camera="ZWO ASI2600MM Pro",
        temp=-10.0, gain=100, offset=50):
    return [card("IMAGETYP", imagetyp, "Type of exposure"), card("EXPTIME", exptime, "[s] Exposure duration"),
            card("DATE-OBS", date, "Time of observation (UTC)"), card("INSTRUME", camera, "Imaging instrument name"),
            card("TELESCOP", "Synthetic 400/2000 RC", "Name of telescope"), card("XBINNING", 1, "X axis binning"),
            card("YBINNING", 1, "Y axis binning"), card("XPIXSZ", 3.76, "[um] Pixel X axis size"),
            card("YPIXSZ", 3.76, "[um] Pixel Y axis size"), card("GAIN", gain, "Sensor gain"),
            card("OFFSET", offset, "Sensor gain offset"), card("CCD-TEMP", temp, "[degC] CCD temperature"),
            card("SET-TEMP", -10.0, "[degC] CCD temperature setpoint"), card("FILTER", filt, "Active filter name"),
            card("FOCALLEN", 2000.0, "[mm] Focal length"), card("OBJECT", "Synthetic field", "Name of the object"),
            card("RA", 83.8221, "[deg] RA of telescope"), card("DEC", -5.3911, "[deg] Declination of telescope")]


U16 = [card("BZERO", 32768, "offset data range to that of unsigned short"), card("BSCALE", 1, "default scaling factor")]


def make_fits(big):
    d = OUT / "fits"
    H, W = 800, 1200
    mono = Field(H, W, seed=11)
    col = Field(H, W, seed=12, colour=True)
    plain = mono.render(noise_seed=1)                                # 0..1, with a pedestal
    base = with_marks(plain)
    rgb = with_marks(col.render(noise_seed=2, pedestal=0.0))      # 0..1, a processed colour picture
    S = "FITS: pixel types"

    p = d / "u8.fits"
    write(p, hdu(np.round(base * 255), 8, acq()))
    note(S, p, "BITPIX 8 (unsigned bytes)", "Upright TOP; faint nebula and stars once stretched")

    p = d / "u16_bzero.fits"
    write(p, hdu(u16(base) - 32768, 16, U16 + acq()))
    note(S, p, "BITPIX 16 + BZERO 32768 (unsigned 16-bit, the usual camera file); rows bottom-up, no ROWORDER",
         "Upright TOP. Linear view nearly black (sky ~1500 of 65535): an auto stretch shows the nebula")
    gz = d / "u16_bzero.fits.gz"
    with open(p, "rb") as f, gzip.open(gz, "wb", compresslevel=6) as g:
        shutil.copyfileobj(f, g)
    note(S, gz, "the same in a .gz wrapper", "Same as u16_bzero.fits")

    signed = np.round((base - 0.008) * 32767).astype(np.int64)  # bias subtracted: the background goes below 0
    p = d / "i16_signed.fits"
    write(p, hdu(signed, 16, acq() + [card("HISTORY", None, "Bias subtracted, no BZERO: signed 16-bit")]))
    note(S, p, "BITPIX 16 with no BZERO: signed samples, some below 0", "Upright TOP; negative noise kept (min < 0)")

    p = d / "i16_bscale_bzero.fits"
    phys = base * 16000 + 1000  # physical = 0.25 * stored + 1000
    write(p, hdu(np.round((phys - 1000) / 0.25 - 32768), 16,
                 [card("BZERO", 1000.0 + 32768 * 0.25, "physical = BZERO + BSCALE * stored"),
                  card("BSCALE", 0.25)] + acq()))
    note(S, p, "BITPIX 16 with BSCALE 0.25 and BZERO 9192: physical values are fractional",
         "Upright TOP; values from about 1000 to 17000 in steps of 0.25")

    p = d / "i16_blank.fits"
    st = np.maximum(u16(base), 1) - 32768  # -32768 (BLANK) only where the bands are
    st[:, 300:340] = -32768
    st[500:520, :] = -32768
    write(p, hdu(st, 16, U16 + [card("BLANK", -32768, "value of undefined pixels")] + acq()))
    note(S, p, "BLANK: undefined pixels in a column band and a row band",
         "Upright TOP; the bands shown as undefined (not black, not counted in statistics or the stretch)")

    p = d / "u32_bzero.fits"
    write(p, hdu(np.round(base * 4294967295.0) - 2147483648, 32,
                 [card("BZERO", 2147483648, "unsigned 32-bit"), card("BSCALE", 1)] + acq()))
    note(S, p, "BITPIX 32 + BZERO 2^31 (unsigned 32-bit)", "Upright TOP")

    p = d / "i32.fits"
    write(p, hdu(np.round(base * 2.0e6), 32, acq() + [card("HISTORY", None, "Sum of 30 frames")]))
    note(S, p, "BITPIX 32 signed (a sum of frames, up to 2e6)", "Upright TOP")

    p = d / "f32_norm.fits"
    write(p, hdu(base.astype(np.float32), -32, acq()))
    note(S, p, "BITPIX -32, 0..1 (Siril, PixInsight)", "Upright TOP")

    p = d / "f32_adu.fits"
    write(p, hdu((base * 65535).astype(np.float32), -32, acq()))
    note(S, p, "BITPIX -32 in ADU, 0..65535 (some stackers)", "Upright TOP; looks the same as f32_norm.fits")

    yy, xx = np.mgrid[0:H, 0:W]
    a = np.deg2rad(4)
    u, v = (xx - W / 2) * np.cos(a) + (yy - H / 2) * np.sin(a), -(xx - W / 2) * np.sin(a) + (yy - H / 2) * np.cos(a)
    nan = base.astype(np.float32).copy()
    nan[(np.abs(u) > W / 2 - 40) | (np.abs(v) > H / 2 - 40)] = np.nan
    p = d / "f32_nan.fits"
    write(p, hdu(nan, -32, acq() + [card("HISTORY", None, "Registered: rotated 4 deg, NaN outside the frame")]))
    note(S, p, "BITPIX -32 with NaN round a turned frame (a registered sub)",
         "Upright TOP; NaN shown as undefined, ignored by statistics and the stretch")

    p = d / "f32_negative.fits"
    write(p, hdu((base - 0.02).astype(np.float32), -32, acq() + [card("HISTORY", None, "Background subtracted")]))
    note(S, p, "BITPIX -32 around 0 (background subtracted, about half the sky below 0)", "Upright TOP")

    p = d / "f64.fits"
    write(p, hdu(base.astype(np.float64), -64, acq()))
    note(S, p, "BITPIX -64", "Upright TOP")

    S = "FITS: rows"
    p = d / "u16_roworder_topdown.fits"
    write(p, hdu(u16(base) - 32768, 16, U16 + [card("ROWORDER", "TOP-DOWN", "Order of the rows in image array")]
                 + acq(), bottom_up=False))
    note(S, p, "ROWORDER TOP-DOWN, rows written top first (NINA, SharpCap, ASIAIR ...)",
         "Upright TOP when ROWORDER is followed; upside down in a viewer that always draws bottom-up (DS9, Siril)")
    p = d / "u16_roworder_bottomup.fits"
    write(p, hdu(u16(base) - 32768, 16, U16 + [card("ROWORDER", "BOTTOM-UP", "Order of the rows in image array")]
                 + acq()))
    note(S, p, "ROWORDER BOTTOM-UP", "Upright TOP")
    p = d / "u16_topdown_no_roworder.fits"
    write(p, hdu(u16(base) - 32768, 16, U16 + acq(), bottom_up=False))
    note(S, p, "Rows written top first with no ROWORDER (older capture programs)",
         "Upside-down TOP under the FITS convention: right for the file, which does not say. Flip with Shift+M")

    S = "FITS: colour, cubes, extensions"
    p = d / "rgb_u16.fits"
    write(p, hdu(u16(rgb) - 32768, 16, U16 + acq(filt="") + [card("CTYPE3", "RGB", "RGB image")]))
    note(S, p, "NAXIS3 = 3: R, G, B planes (16-bit)", "Upright TOP; R G B patches red, green, blue; red and teal nebula")
    p = d / "rgb_f32.fits"
    write(p, hdu(rgb.astype(np.float32), -32, acq(filt="")))
    note(S, p, "NAXIS3 = 3, float 0..1 (a Siril / PixInsight stack)", "As rgb_u16.fits")

    planes = []
    for k in range(7):  # a narrow-band scan: the nebula brightens, then fades; a moving object crosses
        f = plain + 0.04 * np.sin(np.pi * (k + 0.5) / 7) * mono.ha
        cy, cx = 200 + k * 40, 150 + k * 120
        f[cy - 3:cy + 4, cx - 3:cx + 4] += 0.5
        planes.append(with_marks(np.clip(f, 0, 1)))
    p = d / "cube_f32_7.fits"
    write(p, hdu(np.stack(planes).astype(np.float32), -32, acq() + [
        card("CTYPE3", "WAVE", "plane: wavelength"), card("CRVAL3", 6550.0), card("CDELT3", 2.5), card("CUNIT3", "Angstrom")]))
    note(S, p, "NAXIS3 = 7: a cube of 7 planes (not RGB)",
         "7 pages; the nebula brightens to plane 4 and fades; a bright dot moves down-right plane by plane")

    sci = base.astype(np.float32)
    err = np.sqrt(np.maximum(base, 0) / 65535 + 0.0004 ** 2).astype(np.float32)
    dq = np.zeros((H, W), np.int64)
    rng = np.random.default_rng(5)
    for _ in range(60):  # cosmic-ray hits and a few bad columns
        y, x = rng.integers(0, H), rng.integers(0, W)
        dq[max(y - 1, 0):y + 2, max(x - 1, 0):x + 2] = 8192
    dq[:, [77, 78, 640]] = 4
    preview = np.asarray(Image.fromarray(np.uint8(np.clip(base * 4 * 255, 0, 255))).resize((300, 200)), np.int64)
    p = d / "mef_sci_err_dq.fits"
    write(p, hdu(None, 8, [card("TELESCOP", "Synthetic"), card("OBJECT", "Synthetic field"),
                           card("COMMENT", None, " Science data in the extensions")], extend=True),
          hdu(sci, -32, [card("EXTNAME", "SCI"), card("BUNIT", "fraction")], primary=False),
          hdu(err, -32, [card("EXTNAME", "ERR")], primary=False),
          hdu(dq, 16, [card("EXTNAME", "DQ"), card("COMMENT", None, " 4 bad column, 8192 cosmic ray")], primary=False),
          hdu(preview, 8, [card("EXTNAME", "PREVIEW")], primary=False))
    note(S, p, "No data in the primary HDU, then 4 IMAGE extensions: SCI, ERR, DQ (int16 flags), PREVIEW (300 x 200)",
         "Opens on SCI (the first HDU with pixels); 4 pages, the last smaller; names shown (SCI, ERR, DQ, PREVIEW)")

    long_ = (U16 + acq() + [
        card("ROWORDER", "BOTTOM-UP", "Order of the rows in image array"),
        card("SWCREATE", "Deneb make_astroset.py", "Capture software"),
        *long_string("NOTES", "This is a long string value that goes on past the end of a single card, so it is "
                     "continued on the next cards by the CONTINUE convention, and ends here.", "a long string"),
        "HIERARCH ESO DET DIT = 1.5000 / [s] Integration time".ljust(80),
        "HIERARCH ESO TEL AMBI WINDSP = 3.25 / [m/s] Wind speed".ljust(80),
        card("CTYPE1", "RA---TAN", "TAN (gnomic) projection"), card("CTYPE2", "DEC--TAN", "TAN (gnomic) projection"),
        card("CRPIX1", 600.5), card("CRPIX2", 400.5), card("CRVAL1", 83.8221), card("CRVAL2", -5.3911),
        card("CD1_1", -0.000107), card("CD1_2", 0.0000012), card("CD2_1", 0.0000012), card("CD2_2", 0.000107),
        card("QUOTED", "O'Brien's scope", "a quote in a value is doubled"),
        card("EMPTY", "", "an empty string"), card("FLAG", False, "a logical")]
        + [card("HISTORY", None, f" step {i}: processing history line {i}") for i in range(1, 121)]
        + [card("COMMENT", None, " " + "comment " * 8) for _ in range(40)] + [card("", None, "  a blank keyword")])
    p = d / "header_long.fits"
    write(p, hdu(u16(base) - 32768, 16, long_))
    note(S, p, "A header of 200 cards: CONTINUE long strings, HIERARCH, WCS, HISTORY / COMMENT, a quote in a value",
         "Upright TOP; the header panel shows every card, NOTES as one string, the HIERARCH keys whole")

    S = "FITS: colour filter arrays (Bayer)"
    sensor = (0.62, 1.0, 0.78)  # the R G B response of a colour sensor: an unbalanced raw frame looks green
    raw = col.render(noise_seed=3, response=sensor)
    raw_up = with_marks(raw)
    for pat in ("RGGB", "GRBG", "GBRG", "BGGR"):
        p = d / f"cfa_{pat}.fits"
        write(p, hdu(u16(mosaic(raw_up, pat)) - 32768, 16, U16 + [
            card("BAYERPAT", pat, "Bayer color pattern"), card("XBAYROFF", 0, "X offset of Bayer array"),
            card("YBAYROFF", 0, "Y offset of Bayer array"), card("ROWORDER", "TOP-DOWN", "Order of the rows in image array")]
            + acq(camera="ZWO ASI2600MC Pro", filt=""), bottom_up=False))
        note(S, p, f"BAYERPAT {pat}, ROWORDER TOP-DOWN",
             "Debayered: upright TOP, R G B patches red, green, blue; a green cast until balanced (raw sensor colour)")
    p = d / "cfa_RGGB_bottomup.fits"
    write(p, hdu(u16(mosaic(raw_up, "RGGB")) - 32768, 16, U16 + [
        card("BAYERPAT", "RGGB", "Bayer color pattern"), card("ROWORDER", "BOTTOM-UP", "Order of the rows in image array")]
        + acq(camera="ZWO ASI2600MC Pro", filt="")))
    note(S, p, "BAYERPAT RGGB, ROWORDER BOTTOM-UP (even height): the pattern is read on the rows top-down",
         "As cfa_RGGB.fits. Laying RGGB on the first row as stored gives green and magenta patches: wrong")

    odd = Field(801, 1201, seed=13, colour=True)
    odd_up = with_marks(odd.render(noise_seed=4, response=sensor))
    p = d / "cfa_GRBG_bottomup_odd.fits"
    write(p, hdu(u16(mosaic(odd_up, "GRBG")) - 32768, 16, U16 + [
        card("BAYERPAT", "GRBG", "Bayer color pattern"), card("ROWORDER", "BOTTOM-UP", "Order of the rows in image array")]
        + acq(camera="ZWO ASI2600MC Pro", filt="")))
    note(S, p, "BAYERPAT GRBG, ROWORDER BOTTOM-UP, 1201 x 801 (odd): turning the rows over keeps the row parity",
         "Upright TOP, right colours. A reader that swaps the pattern's rows instead of turning the data gets it wrong")

    p = d / "cfa_no_bayerpat.fits"
    write(p, hdu(u16(mosaic(raw_up, "RGGB")) - 32768, 16, U16 + [
        card("ROWORDER", "TOP-DOWN", "Order of the rows in image array")] + acq(camera="Unknown OSC", filt=""),
        bottom_up=False))
    note(S, p, "A colour filter array (RGGB) with no BAYERPAT",
         "Gray with a fine 2 x 2 texture (the patches show it); right colours once the user picks RGGB")

    p = d / "cfa_RGGB_f32.fits"
    write(p, hdu(mosaic(raw_up, "RGGB").astype(np.float32), -32, [
        card("BAYERPAT", "RGGB", "Bayer color pattern"), card("ROWORDER", "TOP-DOWN", "Order of the rows in image array")]
        + acq(camera="ZWO ASI2600MC Pro", filt="") + [card("HISTORY", None, "Calibrated (Siril pp_): float CFA")],
        bottom_up=False))
    note(S, p, "A float 0..1 colour filter array (a calibrated sub)", "As cfa_RGGB.fits")

    if big:
        bh, bw = 6388, 9576
        print("  (61 MP frame: about a minute)")
        f = Field(bh, bw, seed=21, stars=bh * bw // 2600)
        img = with_marks(f.render(noise_seed=22))
        p = d / "big" / "u16_61mp.fits"
        write(p, hdu(u16(img) - 32768, 16, U16 + [card("ROWORDER", "TOP-DOWN", "Order of the rows in image array")]
                     + acq(camera="ZWO ASI6200MM Pro"), bottom_up=False))
        note("FITS: size", p, "9576 x 6388 16-bit (IMX455): 122 MB",
             "Upright TOP; the auto stretch of a 61 MP frame in well under a second")


def make_subs():
    """A night of 8 subs for culling: most good, some spoiled each in its own way."""
    d = OUT / "subs"
    f = Field(800, 1200, seed=31)
    rng = np.random.default_rng(32)
    t0 = datetime.datetime(2026, 12, 1, 21, 0, 0)
    bad = {3: "clouds: sky 3x brighter, stars at 35%", 5: "trailing: stars drawn out 6x along 30 deg",
           6: "a satellite trail across the frame", 8: "out of focus: stars 3.5x wider"}
    for i in range(1, 9):
        kw = dict(shift=tuple(rng.uniform(-6, 6, 2)), noise_seed=300 + i)
        if i == 3:
            kw.update(sky=3.0, transparency=0.35)
        if i == 5:
            kw.update(elong=6.0, angle=np.deg2rad(30))
        if i == 6:
            kw.update(satellite=((-50, 120), (1300, 720)))
        if i == 8:
            kw.update(sigma=1.6 * 3.5)
        img = with_marks(f.render(**kw))
        p = d / f"light_{i:03d}.fits"
        date = (t0 + datetime.timedelta(seconds=125 * (i - 1))).isoformat(timespec="milliseconds")
        write(p, hdu(u16(img) - 32768, 16, U16 + [card("ROWORDER", "TOP-DOWN", "Order of the rows in image array")]
                     + acq(date=date, temp=-10.0 + (0.3 if i == 7 else 0.0)), bottom_up=False))
        note("Subs to cull (one night)", p, f"Sub {i} of 8, dithered a few pixels",
             ("Spoiled: " + bad[i]) if i in bad else "Good")


# ------------------------------------------------------------------ XISF
XMLNS = ('xmlns="http://www.pixinsight.com/xisf" xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" '
         'xsi:schemaLocation="http://www.pixinsight.com/xisf http://pixinsight.com/xisf/xisf-1.0.xsd"')
XDT = {"UInt8": "u1", "UInt16": "u2", "UInt32": "u4", "Float32": "f4", "Float64": "f8"}


def write_xisf(path, arr, fmt, colour=False, storage="Planar", compression=None, big=False, bounds=None,
               keywords=(), props=(), cfa=None):
    """arr: upright (h, w) or (c, h, w), in the sample format's units. keywords: (name, value as FITS writes it,
    comment). props: (id, type, value)."""
    a = arr[None] if arr.ndim == 2 else arr
    c, h, w = a.shape
    dt = np.dtype((">" if big else "<") + XDT[fmt])
    a = a.astype(dt)
    raw = np.ascontiguousarray(a.transpose(1, 2, 0) if storage == "Normal" else a).tobytes()
    comp = ""
    block = raw
    if compression == "zlib":
        block, comp = zlib.compress(raw, 6), f' compression="zlib:{len(raw)}"'
    elif compression == "zlib+sh":
        sh = np.frombuffer(raw, np.uint8).reshape(-1, dt.itemsize).T.tobytes()
        block, comp = zlib.compress(sh, 6), f' compression="zlib+sh:{len(raw)}:{dt.itemsize}"'
    attrs = f'geometry="{w}:{h}:{c}" sampleFormat="{fmt}" colorSpace="{"RGB" if colour else "Gray"}"'
    if bounds:
        attrs += f' bounds="{bounds[0]}:{bounds[1]}"'
    attrs += f' pixelStorage="{storage}"'
    if big:
        attrs += ' byteOrder="big"'
    inner = "".join(f'<FITSKeyword name="{n}" value="{v}" comment="{cm}"/>' for n, v, cm in keywords)
    inner += "".join(f'<Property id="{i}" type="{t}">{v}</Property>' if t == "String"
                     else f'<Property id="{i}" type="{t}" value="{v}"/>' for i, t, v in props)
    if cfa:
        inner += f'<ColorFilterArray pattern="{cfa}" width="2" height="2" name="Bayer {cfa}"/>'
    now = "2026-12-11T00:00:00Z"
    meta = (f'<Metadata><Property id="XISF:CreationTime" type="TimePoint" value="{now}"/>'
            f'<Property id="XISF:CreatorApplication" type="String">Deneb make_astroset.py</Property></Metadata>')

    def xml(pos):
        return (f'<?xml version="1.0" encoding="UTF-8"?>\n<xisf version="1.0" {XMLNS}>'
                f'<Image {attrs} location="attachment:{pos}:{len(block)}"{comp}>{inner}</Image>{meta}</xisf>').encode()

    pos = 4096
    while 16 + len(xml(pos)) > pos:
        pos += 4096
    x = xml(pos)
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.write(b"XISF0100" + struct.pack("<II", len(x), 0) + x + b"\0" * (pos - 16 - len(x)) + block)


def make_xisf():
    d = OUT / "xisf"
    S = "XISF"
    H, W = 800, 1200
    base = with_marks(Field(H, W, seed=41).render(noise_seed=5))
    rgb = with_marks(Field(H, W, seed=42, colour=True).render(noise_seed=6, pedestal=0.0))
    kw = [("IMAGETYP", "'LIGHT'", "Type of exposure"), ("EXPOSURE", "120.0", "[s] Exposure duration"),
          ("EXPTIME", "120.0", "[s] Exposure duration"), ("GAIN", "100", "Sensor gain"),
          ("CCD-TEMP", "-10.0", "[degC] CCD temperature"), ("FILTER", "'L'", "Active filter name"),
          ("INSTRUME", "'ZWO ASI2600MM Pro'", "Imaging instrument name"),
          ("DATE-OBS", "'2026-12-01T21:14:05.123'", "Time of observation (UTC)")]
    props = [("Instrument:ExposureTime", "Float32", "120"), ("Instrument:Camera:Gain", "Float32", "100"),
             ("Instrument:Sensor:Temperature", "Float32", "-10"), ("Instrument:Filter:Name", "String", "L"),
             ("Observation:Object:Name", "String", "Synthetic field")]

    cases = [
        ("u8_gray.xisf", np.round(base * 255), "UInt8", {}, "UInt8 gray"),
        ("u16_gray.xisf", u16(base), "UInt16", dict(keywords=kw, props=props),
         "UInt16 gray, uncompressed, with FITSKeyword and Property elements (as NINA writes)"),
        ("u32_gray.xisf", np.round(base * 4294967295.0), "UInt32", {}, "UInt32 gray"),
        ("f32_gray.xisf", base, "Float32", dict(bounds=(0, 1)), "Float32 gray, bounds 0:1"),
        ("f64_gray.xisf", base, "Float64", dict(bounds=(0, 1)), "Float64 gray"),
        ("f32_adu_bounds.xisf", base * 65535, "Float32", dict(bounds=(0, 65535)), "Float32 with bounds 0:65535"),
        ("u16_gray_zlib.xisf", u16(base), "UInt16", dict(compression="zlib"), "zlib compression"),
        ("f32_gray_zlib_sh.xisf", base, "Float32", dict(compression="zlib+sh", bounds=(0, 1)),
         "zlib with byte shuffling (zlib+sh, item size 4)"),
        ("u16_gray_bigendian.xisf", u16(base), "UInt16", dict(big=True), 'byteOrder="big"'),
        ("f32_rgb_planar.xisf", rgb, "Float32", dict(colour=True, bounds=(0, 1)), "Float32 RGB, planar (the default)"),
        ("u16_rgb_normal.xisf", u16(rgb), "UInt16", dict(colour=True, storage="Normal"),
         'UInt16 RGB, pixelStorage="Normal" (interleaved)'),
    ]
    for name, arr, fmt, extra, tests in cases:
        p = d / name
        write_xisf(p, arr, fmt, **extra)
        expect = "Upright TOP" + ("; R G B patches red, green, blue" if extra.get("colour") else "")
        note(S, p, tests, expect)

    raw = Field(H, W, seed=43, colour=True).render(noise_seed=7, response=(0.62, 1.0, 0.78))
    p = d / "u16_cfa_RGGB.xisf"
    write_xisf(p, u16(mosaic(with_marks(raw), "RGGB")), "UInt16", cfa="RGGB",
               keywords=kw + [("BAYERPAT", "'RGGB'", "Sensor Bayer pattern"), ("XBAYROFF", "0", "Bayer X offset"),
                              ("YBAYROFF", "0", "Bayer Y offset")], props=props)
    note(S, p, "A colour filter array: ColorFilterArray element RGGB and a BAYERPAT keyword (XISF rows are top-down)",
         "Debayered: upright TOP, R G B patches red, green, blue")


# ------------------------------------------------------------------ SER
SER_ID = {"MONO": 0, "RGGB": 8, "GRBG": 9, "GBRG": 10, "BGGR": 11, "RGB": 100, "BGR": 101}


def ticks(t):  # .NET DateTime ticks: 100 ns since 0001-01-01
    d = t - datetime.datetime(1, 1, 1)
    return (d.days * 86400 + d.seconds) * 10_000_000 + d.microseconds * 10


def blur(img, sigma):
    """Gaussian blur of a (h, w) image through the FFT (wraps round; the background is dark)."""
    h, w = img.shape
    fy, fx = np.fft.fftfreq(h)[:, None], np.fft.rfftfreq(w)[None, :]
    return np.fft.irfft2(np.fft.rfft2(img) * np.exp(-2 * (np.pi * sigma) ** 2 * (fx * fx + fy * fy)), s=(h, w))


def planet_frames(n, h=384, w=512, seed=51):
    """n upright colour frames (3, h, w) of a banded planet with moons, jittered and blurred by the seeing."""
    rng = np.random.default_rng(seed)
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float64)
    frames = []
    for i in range(n):
        cx, cy = w * 0.45 + rng.normal(0, 4), h * 0.52 + rng.normal(0, 4)
        r = h * 0.3
        dx, dy = (xx - cx) / r, (yy - cy) / (r * 0.94)
        rr = dx * dx + dy * dy
        inside = rr < 1
        mu = np.sqrt(np.clip(1 - rr, 0, 1))
        lat = dy
        bands = 0.82 + 0.18 * np.sin(lat * 14 + 0.6 * np.sin(dx * 3 + i * 0.05))
        spot = np.exp(-(((dx - 0.25 + i * 0.004) / 0.12) ** 2 + ((dy - 0.35) / 0.07) ** 2))
        lum = np.where(inside, (0.35 + 0.65 * mu) * bands * 0.8, 0.0)
        img = np.stack([lum * (1.0 + 0.15 * spot), lum * (0.86 - 0.25 * spot), lum * (0.66 - 0.3 * spot)])
        for k, (mx, my) in enumerate(((0.82, 0.5), (0.9, 0.47), (0.12, 0.55))):
            img[:, (yy - h * my) ** 2 + (xx - w * mx + i * 0.2 * (k + 1)) ** 2 < 6] = 0.7
        s = rng.uniform(0.8, 2.6)  # seeing
        img = np.stack([blur(ch, s) for ch in img])
        img = np.clip(img + 0.01 + rng.normal(0, 0.004, img.shape), 0, 1)
        frames.append(with_marks(img))
    return frames


def write_ser(path, frames, kind, depth, le_flag, big_data=False, trailer=True, truncate_frames=None):
    """frames: upright 0..1 (3, h, w) colour frames, written as kind (MONO, a Bayer pattern, RGB, BGR)."""
    h, w = frames[0].shape[1:]
    full = (1 << depth) - 1
    dt = np.uint8 if depth <= 8 else np.dtype(">u2" if big_data else "<u2")
    body = []
    for f in frames:
        if kind == "MONO":
            a = f.mean(axis=0)
        elif kind in ("RGB", "BGR"):
            a = (f if kind == "RGB" else f[::-1]).transpose(1, 2, 0)
        else:
            a = mosaic(f, kind)
        body.append(np.round(a * full).astype(dt).tobytes())
    t0 = datetime.datetime(2026, 12, 5, 22, 41, 10)
    hdr = b"LUCAM-RECORDER" + struct.pack("<7i", 0, SER_ID[kind], le_flag, w, h, depth, len(frames))
    for s in ("Deneb test", "Synthetic camera", "Synthetic 200/2000 SCT"):
        hdr += s.encode().ljust(40, b"\0")
    hdr += struct.pack("<qq", ticks(t0 + datetime.timedelta(hours=9)), ticks(t0))
    assert len(hdr) == 178
    data = b"".join(body)
    if truncate_frames is not None:
        data = data[:int(len(body[0]) * truncate_frames)]
    tail = b""
    if trailer and truncate_frames is None:
        tail = struct.pack(f"<{len(frames)}q", *(ticks(t0) + k * 166_667 for k in range(len(frames))))  # 60 fps
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(hdr + data + tail)


def make_ser():
    d = OUT / "ser"
    S = "SER"
    fr = planet_frames(24)
    upright_note = "Upright TOP; 24 frames of a planet shimmering with the seeing"
    cases = [
        ("mono8.ser", "MONO", 8, 0, False, {}, "Mono 8-bit, with a timestamp trailer", upright_note),
        ("mono16_le_flag0.ser", "MONO", 16, 0, False, {},
         "Mono 16-bit little-endian with LittleEndian = 0: what FireCapture, SharpCap and the others write",
         upright_note + " (the flag is read the way those programs and Siril read it: 0 little-endian)"),
        ("mono16_be_flag1.ser", "MONO", 16, 1, True, {},
         "Mono 16-bit big-endian with LittleEndian = 1 (the flag inverted, as Siril and ser-player read it)",
         upright_note + "; read by the specification's meaning it is noise"),
        ("mono12_le_flag0.ser", "MONO", 12, 0, False, {}, "Mono, PixelDepth 12 (values below 4096) in 16-bit samples",
         upright_note + "; full white at 4095"),
        ("bayer_RGGB8.ser", "RGGB", 8, 0, False, {}, "Bayer RGGB (ColorID 8), 8-bit",
         upright_note + "; debayered, R G B patches red, green, blue"),
        ("bayer_GBRG16.ser", "GBRG", 16, 0, False, {}, "Bayer GBRG (ColorID 10), 16-bit", "As bayer_RGGB8.ser"),
        ("rgb8.ser", "RGB", 8, 0, False, {}, "RGB (ColorID 100), 8-bit, interleaved", "As bayer_RGGB8.ser"),
        ("bgr8.ser", "BGR", 8, 0, False, {}, "BGR (ColorID 101), 8-bit, interleaved", "As bayer_RGGB8.ser"),
        ("rgb16.ser", "RGB", 16, 0, False, {}, "RGB (ColorID 100), 16-bit", "As bayer_RGGB8.ser"),
        ("mono8_no_trailer.ser", "MONO", 8, 0, False, dict(trailer=False), "No timestamp trailer", upright_note),
        ("mono8_truncated.ser", "MONO", 8, 0, False, dict(truncate_frames=20.5),
         "FrameCount 24 but only 20.5 frames in the file (a capture cut short)",
         "20 frames, no crash; the half frame left out or shown as far as it goes"),
    ]
    for name, kind, depth, flag, big, extra, tests, expect in cases:
        p = d / name
        write_ser(p, fr, kind, depth, flag, big_data=big, **extra)
        note(S, p, tests, expect)


# ------------------------------------------------------------------ index
def write_index(big):
    lines = ["# Synthetic astro test files", "",
             "Made by `tools/make_astroset.py`" + (" --big" if big else "") + ". Each picture is drawn upright with",
             "TOP in its top-left corner, and R, G, B patches under it in colour pictures and colour filter arrays.",
             "*Expected* is what a correct reader shows (FITS rows drawn bottom-up unless ROWORDER is TOP-DOWN).", ""]
    section = None
    for sec, f, tests, expect in INDEX:
        if sec != section:
            lines += ["", f"## {sec}", "", "| File | Tests | Expected |", "|---|---|---|"]
            section = sec
        lines.append(f"| `{f}` | {tests} | {expect} |")
    (OUT / "INDEX.md").write_text("\n".join(lines) + "\n", encoding="utf-8")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--big", action="store_true", help="also a 61 MP 16-bit frame (122 MB)")
    args = ap.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    print(f"writing {OUT}")
    make_fits(args.big)
    make_subs()
    make_xisf()
    make_ser()
    write_index(args.big)
    total = sum(p.stat().st_size for p in OUT.rglob("*") if p.is_file())
    print(f"{len(INDEX)} files, {total / 1e6:.0f} MB; see {OUT / 'INDEX.md'}")


if __name__ == "__main__":
    main()
