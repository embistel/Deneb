"""Downloads the compressed camera RAW set into samples/raw/: 37 files from raw.pixls.us, one or more for each of the
compressed formats LibRaw unpacks on the CPU (CR3, C-RAW, CR2 with its mRAW and sRAW, Sony's lossless, lossy, medium
size and first ARW, ORF, PEF, RW2 with C8, C6 and before, NEF lossless, lossy and lossy with a split (its tables
changed part way down), SRW in its three compressions, IIQ, 3FR, Kodak's DCR and KDC, CRW, RAF, lossless DNG). Files
already there are kept, and a broken download resumes where it stopped.

    python tools/fetch_rawset.py          all 37, about 1.3 GB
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
    ("Canon/EOS 5DS R", "_DSR2003.CR2", "CR2 mRAW (lossless JPEG of YCbCr), 6480x4320 of the 50 MP"),
    ("Sony/ILCE-1", "A1_full_lossless_compressed.ARW", "ARW lossless (JPEG tiles), 50 MP"),
    ("Sony/ILCE-1", "A1_full_compressed.ARW", "ARW compressed (lossy), 50 MP"),
    ("Sony/ILCE-7M4", "ILCE-7M4_DSC06674_FullFrame-LossLess-Compressed-Large.ARW", "ARW lossless, 33 MP"),
    ("Olympus/E-M1MarkIII", "_3160531.ORF", "ORF, 20 MP"),
    ("Pentax/K-1 Mark II", "_K1I9780.PEF", "PEF, 36 MP"),
    ("Panasonic/DC-S1R", "P1000077.RW2", "RW2, 47 MP"),
    # the other compressed formats LibRaw unpacks one code after another
    ("Canon/EOS 5D Mark III", "5G4A9394.CR2", "CR2, 22 MP"),
    ("Canon/EOS 5D Mark III", "5G4A9395.CR2", "CR2 mRAW (lossless JPEG of YCbCr)"),
    ("Canon/EOS 5D Mark III", "5G4A9396.CR2", "CR2 sRAW (lossless JPEG of YCbCr)"),
    ("OM System/OM-1", "OM_Systems_OM1_RAW_Image_20mpx_P1010025.ORF", "ORF, 20 MP"),
    ("OM System/OM-1", "OM_Systems_OM1_RAW_image_HiRes_50mpx_P1010026.ORF", "ORF high res, 50 MP"),
    ("Panasonic/DMC-GH4", "P1010607.RW2", "RW2 before C6, 16 MP"),
    ("Samsung/NX300", "nx300.SRW", "SRW (32770), 20 MP"),
    ("Samsung/NX100", "RAW_SAMSUNG_NX100.SRW", "SRW (32772), 15 MP"),
    ("Samsung/NX1", "2016-07-23-142101_sam_9364.srw", "SRW (32773), 28 MP"),
    ("Phase One/IQ180", "230214_9561.IIQ", "IIQ, 80 MP"),
    ("Phase One/IQ180", "230214_9564.IIQ", "IIQ, 80 MP, smaller"),
    ("Phase One/P45+", "CF125839.IIQ", "IIQ, 39 MP"),
    ("Hasselblad/X1D", "B9999910.3FR", "3FR, 50 MP"),
    ("Kodak/DCS Pro 14N", "D4C50031.DCR", "DCR, 14 MP"),
    ("Kodak/DCS760C", "86L57188.DCR", "DCR, 6 MP"),
    ("Kodak/EasyShare Z981", "100_1548.KDC", "KDC, 14 MP"),
    ("Canon/EOS 10D", "CRW_7673.CRW", "CRW, 6 MP"),
    ("Sony/DSLR-A100", "_DSC0258.ARW", "ARW version 1, 10 MP"),
    ("Fujifilm/X-T3", "AFXT2721.RAF", "RAF, 26 MP"),
    # formats first tested on files that tools/make_rawsynth.py writes
    ("Nikon/Z 8", "Nikon_Z8_raw_14_bit_lossless_compression.NEF", "NEF lossless, 45 MP"),
    ("Nikon/D850", "Nikon-D850-14bit-compressed.NEF", "NEF lossy, 45 MP"),
    ("Nikon/1 J5", "20151027-10431071-NIKON_1_J5.nef", "NEF lossy 12-bit with a split, 21 MP"),
    ("Nikon/D3400", "DSC_0330_bad.NEF", "NEF lossy 12-bit with a split, 24 MP"),
    ("Panasonic/DC-G9M2", "P1000019.RW2", "RW2 C8, 25 MP"),
    ("Sony/ILCE-7M4", "ILCE-7M4_DSC06675_FullFrame-LossLess-Compressed-Medium.ARW", "ARW lossless medium size (YCbCr)"),
    ("Hasselblad/CFV", "RAW_HASSELBLAD_CFV.3FR", "3FR, 16 MP"),
    ("Ricoh/GR III", "R0000357.DNG", "DNG lossless, 24 MP"),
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
