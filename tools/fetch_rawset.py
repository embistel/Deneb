"""Downloads the compressed camera RAW set into samples/raw/: ten files from raw.pixls.us, one or two for each of the
compressed formats LibRaw unpacks on the CPU (CR3, C-RAW, CR2, Sony's lossless and lossy ARW, ORF, PEF, RW2). Files
already there are kept, and a broken download resumes where it stopped.

    python tools/fetch_rawset.py          all ten, about 434 MB
    python tools/fetch_rawset.py --list   what it would fetch

samples/ is not committed. raw.pixls.us publishes its files under CC0 (public domain). For local testing only.
"""
import argparse
import sys
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "samples" / "raw"
BASE = "https://raw.pixls.us/data/"
UA = "DenebTestSet/0.1 (image viewer test set; python-urllib)"

# folder on raw.pixls.us, file name, what it tries
FILES = [
    ("Canon/EOS R5", "Canon_EOS_R5_RAW_ISO_100_nocrop_nodual.CR3", "CR3 lossless, 45 MP"),
    ("Canon/EOS R5", "Canon_EOS_R5_CRAW_ISO_100_nocrop_nodual.CR3", "CR3 C-RAW (lossy), 45 MP"),
    ("Canon/EOS R6", "Canon_EOS_R6_RAW_ISO_100_nocrop_nodual.CR3", "CR3 lossless, 20 MP"),
    ("Canon/EOS 5DS R", "_DSR2003.CR2", "CR2 (lossless JPEG), 50 MP"),
    ("Sony/ILCE-1", "A1_full_lossless_compressed.ARW", "ARW lossless (JPEG tiles), 50 MP"),
    ("Sony/ILCE-1", "A1_full_compressed.ARW", "ARW compressed (lossy), 50 MP"),
    ("Sony/ILCE-7M4", "ILCE-7M4_DSC06674_FullFrame-LossLess-Compressed-Large.ARW", "ARW lossless, 33 MP"),
    ("Olympus/E-M1MarkIII", "_3160531.ORF", "ORF, 20 MP"),
    ("Pentax/K-1 Mark II", "_K1I9780.PEF", "PEF, 36 MP"),
    ("Panasonic/DC-S1R", "P1000077.RW2", "RW2, 47 MP"),
]


def Name(folder, name):
    # The camera in front, so the files sort by make and say what they are.
    return folder.split("/")[-1].replace(" ", "") + "_" + name


def Fetch(folder, name):
    dst = OUT / Name(folder, name)
    url = BASE + urllib.parse.quote(folder + "/" + name)
    head = urllib.request.urlopen(urllib.request.Request(url, method="HEAD", headers={"User-Agent": UA}), timeout=60)
    size = int(head.headers["Content-Length"])
    have = dst.stat().st_size if dst.exists() else 0
    if have == size:
        print(f"have  {dst.name} ({size / 1e6:.1f} MB)")
        return
    if have > size:
        dst.unlink()
        have = 0
    req = urllib.request.Request(url, headers={"User-Agent": UA, "Range": f"bytes={have}-"} if have else {"User-Agent": UA})
    with urllib.request.urlopen(req, timeout=120) as r, open(dst, "ab" if have else "wb") as f:
        if have and r.status != 206:
            f.truncate(0)
        while True:
            block = r.read(1 << 20)
            if not block:
                break
            f.write(block)
    got = dst.stat().st_size
    print(f"{'got  ' if got == size else 'SHORT'} {dst.name} ({got / 1e6:.1f} of {size / 1e6:.1f} MB)")
    if got != size:
        sys.exit(1)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--list", action="store_true")
    args = ap.parse_args()
    for folder, name, what in FILES:
        if args.list:
            print(f"{Name(folder, name):70} {what}")
        else:
            OUT.mkdir(parents=True, exist_ok=True)
            Fetch(folder, name)


if __name__ == "__main__":
    main()
