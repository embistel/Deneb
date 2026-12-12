"""Downloads real astro test files (FITS, XISF) into samples/astro/real/<source>/. Files already there are kept.

    python tools/fetch_astroset.py           about 190 MB
    python tools/fetch_astroset.py --list    what it would fetch

samples/ is not committed: these files come under their own terms (samples/astro/README.md lists them) and are for
local testing only. The synthetic set with known answers is tools/make_astroset.py.
"""
import argparse
import sys
import tarfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "samples" / "astro" / "real"

NASA = "https://fits.gsfc.nasa.gov/samples/"
FATE = "https://fate-suite.ffmpeg.org/fits/"
ASTROPY = "https://raw.githubusercontent.com/astropy/astropy-data/gh-pages/"
ASTROPY_TESTS = "https://raw.githubusercontent.com/astropy/astropy/main/astropy/io/fits/tests/data/"
EXIFTOOL = "https://raw.githubusercontent.com/exiftool/exiftool/master/t/images/"
LIBXISF = "https://gitea.nouspiro.space/nou/libXISF/raw/branch/master/test/"
ARP316 = "https://github.com/mlnoga/dataset-arp316-RGB-bayer/raw/master/"

FILES = (
    [("nasa", NASA + f) for f in (
        "WFPC2u5780205r_c0fx.fits", "WFPC2ASSNu5780205bx.fits", "FOCx38i0101t_c0f.fits", "NICMOSn4hk12010_mos.fits",
        "UITfuv2582gc.fits", "EUVEngc4151imgx.fits", "IUElwp25637mxlo.fits", "DDTSUVDATA.fits", "testkeys.fits",
        "testkeys2.fits")]
    + [("ffmpeg-fate", FATE + f) for f in ("x0cj010ct_d0h.fit", "file008.fits", "tst0006.fits", "tst0005.fits")]
    + [("astropy", ASTROPY + f) for f in (
        "tutorials/FITS-images/HorseHead.fits",
        *(f"tutorials/FITS-images/M13_blue_000{i}.fits" for i in range(1, 6)),
        "tutorials/FITS-images/stacked_M13_blue.fits", "photometry/spitzer_example_image.fits",
        "galactic_center/gc_2mass_k.fits", "tutorials/FITS-cubes/herschel-350.fits.gz",
        "tutorials/FITS-cubes/reduced_TAN_C14.fits")]
    + [("astropy-tests", ASTROPY_TESTS + f) for f in ("comp.fits", "compressed_float_bzero.fits", "compressed_image.fits")]
    + [("exiftool", EXIFTOOL + f) for f in ("FITS.fits", "XISF.xisf")]
    + [("libxisf", LIBXISF + f) for f in (
        "bigendian.xisf", "littleendian.xisf", "test.xisf", "test_lz4.xisf", "subblock-lz4hc-sh.xisf")]
    + [("arp316-bayer", ARP316 + f"CFA/Arp316_Session1_CFA_0000{i}.fit.gz") for i in range(1, 4)]
    + [("arp316-bayer", ARP316 + "Arp316_RGB_4k.jpg")]
    + [("bayer-test-pattern", "https://free-astro.org/download/Bayer_test_pattern_v6.tar.gz")]
)


def fetch(sub, url):
    dest = OUT / sub / url.rsplit("/", 1)[1]
    if dest.exists() and dest.stat().st_size > 0:
        return dest, "kept"
    dest.parent.mkdir(parents=True, exist_ok=True)
    part = dest.with_name(dest.name + ".part")
    req = urllib.request.Request(url, headers={"User-Agent": "deneb-test-fetch"})
    with urllib.request.urlopen(req, timeout=120) as r, open(part, "wb") as f:
        while chunk := r.read(1 << 20):
            f.write(chunk)
    part.replace(dest)
    return dest, "fetched"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--list", action="store_true", help="print what would be fetched")
    args = ap.parse_args()
    if args.list:
        for sub, url in FILES:
            print(f"{sub:20} {url}")
        return 0
    failed = 0
    for sub, url in FILES:
        try:
            dest, what = fetch(sub, url)
            print(f"{what:8} {dest.relative_to(OUT).as_posix():55} {dest.stat().st_size / 1e6:8.2f} MB")
            if dest.name.endswith(".tar.gz"):
                with tarfile.open(dest) as t:
                    t.extractall(dest.parent, filter="data")  # data only: no links, no paths out of the folder
        except Exception as e:  # noqa: BLE001
            failed += 1
            print(f"FAILED   {sub}/{url.rsplit('/', 1)[1]}: {e}")
    total = sum(p.stat().st_size for p in OUT.rglob("*") if p.is_file())
    print(f"{len(FILES) - failed} of {len(FILES)} files, {total / 1e6:.0f} MB in {OUT}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
