"""Downloads the DICOM test files into samples/dicom/<set>/. Files already there with the right bytes are kept.

    python tools/fetch_dicomset.py                 everything below, about 1.8 GB
    python tools/fetch_dicomset.py --list          what it would fetch
    python tools/fetch_dicomset.py --idc           the same without the IDC clinical files (1.2 GB)
    python tools/fetch_dicomset.py --wsi Leica-4 CMU-1-JP2K-33005-v2   these OpenSlide DICOM slides (CC0 ones only)
    python tools/fetch_dicomset.py --all           also what tools/dicom_prune.py took out

tools/dicom_prune.py keeps what a format test needs (1.7 GB) and lists the rest in each set's pruned.txt; this script
does not fetch those again unless --all.

Six GitHub sets (468 MB), Aliza's colour set (30 MB), thirteen clinical files from IDC (1.2 GB: seven full-size
uncompressed, six compressed before publication), two scanner-compressed ultrasound files from NEMA (36 MB)
and the Leica-4 slide (85 MB zipped). The GitHub sets are pinned to a commit and every file is checked against its git
blob SHA; a file whose bytes were already fetched for an earlier set is not fetched again but listed in that set's
duplicates.txt. The other files are checked against the SHA-256 they had when this list was made (OpenSlide's against
its index.json). Each set gets a sha256.txt.

samples/ is not committed: these files come under their own terms (samples/dicom/README.md lists them) and are for
local testing only. tools/dicom_index.py reads them and writes samples/dicom/INDEX.md. GITHUB_TOKEN, when set, is sent
to api.github.com (five listing calls; without it GitHub allows 60 an hour).
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
import sys
import time
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "samples" / "dicom"
UA = "deneb-test-fetch"
ALL = False  # --all: fetch what pruned.txt lists too

# (set, repo, commit, folder in the repo, listing: "tree" = whole tree under the folder, "dir" = the folder's files)
SETS = [
    ("wg04", "robyoung/dicom-test-files", "7f32857aa7961063ef006a57b75cf075c1d09bcf", "data/WG04", "tree"),
    ("pydicom", "pydicom/pydicom", "7b14ec4e51e9092720bfa66f24757007d3bc20ed", "src/pydicom/data/test_files", "tree"),
    ("pydicom-data", "pydicom/pydicom-data", "abc42b90985fb6cf385aa4af766d2c9c94a257a4", "data_store/data", "tree"),
    ("pylibjpeg-data", "pydicom/pylibjpeg-data", "8253566715800a7fc3d4d949abab102c8172bca0", "ljdata/ds", "tree"),
    ("cornerstone", "cornerstonejs/cornerstone3D", "7a6af79837f5eb727e8326e4f4199b2d121bae14",
     "packages/dicomImageLoader/testImages", "dir"),
    # WG04's 20 images transcoded to HTJ2K Lossless RPCL (.4.202) by Chris Hafey's DICOMHTJ2K (MIT)
    ("chafey-htj2k", "chafey/DICOMHTJ2K", "a21b53519255bf1d7849e6bc1660f8a1aeb8d57f", "test/fixtures/htj2k", "tree"),
]
OPENSLIDE = "https://openslide.cs.cmu.edu/download/openslide-testdata/"

# Aliza Medical Imaging's colour test set (one 1920 x 1080 picture in 14 encodings, HTJ2K .201 and .203 among them),
# a Google Drive folder linked from aliza-dicom-viewer.com/download/datasets: file id, SHA-256 as fetched 2026-12-16
ALIZA = {
    "HTJ2K-YBR_ICT.dcm": ("1WInr1RvaHtKHny10ycaQOPNP-kUnr-UU", "3d2794d46a630cc177e748ffd5f3bfa6cab337bd14b4b6eaf317e0e565b41e7f"),
    "HTJ2K-YBR_RCT.dcm": ("1LqAkntqWsySx4pOz0QbY9wspow5CxmI7", "4c2e57e785f258a8ca968e4dcef0ea91f0fa3038f7281940c045878a38325b70"),
    "JPEG2000-RGB.dcm": ("1eUaJYYyQNpAhmlzZyL2s7CRHaSeIa7RC", "8b51d8c1921c7541f9031aef9f5a305dc4e445c2a80159f56d37350d22dd7d98"),
    "JPEG2000-YBR_FULL.dcm": ("1GlVr_pYTYxlEZ2u74UKqepV6jlR7v7i3", "1e777ae15ca24f0705686a4fa7cab8e60d6526ac8c3e6cd284848acbc724c8ec"),
    "JPEG2000-YBR_ICT.dcm": ("1sdyTTlrE9lfARWHbb7A9rVN0BLIp__YD", "09746b254269fbdfcc73e37016b4e549480b78ba114548c58420bd993f97e767"),
    "JPEG2000-YBR_RCT.dcm": ("1YPnylC3HA7zx18zesNDFPCKNx577vwV3", "e01cbd25bee8b9c0131b6067a3ef8d97855aad2f2afb3927904bbb59702c54b5"),
    "JPEGLS-RGB.dcm": ("1cxRN0VAX2Z524njHzdVub8vI5RfhPRDc", "29b593e0a0cbbeeb18d2ea31a1eba1a57a17fbe8f5998ececb1a329f1d2b3830"),
    "losslessJPEG-RGB.dcm": ("12k69m6WAv63M4z17LUUBZM-RWXT1dcyI", "299f1971db90a57388e8ba34e5d807c5740e905455f4bcc3728d6b6a040a6500"),
    "lossyJPEG-YBR_FULL_422.dcm": ("1YXFE1-WODD9HTTB2Yv9njfilj7WZ9Au0", "dabb92173ecfe64cc8861e3a294f5123dfa1f9b6f933c343ee9c00a8259f69f2"),
    "raw-RGB.dcm": ("1H-fy1btfEaeMXryvY5NYoadMfFoZydZD", "21578c919a7d245d4f7e13fc906fc0d9d87bc719a92fb7a8fbd62dd6459df549"),
    "raw-YBR_FULL.dcm": ("1zlyTSDYzVc5YAkM1fXZbRrfFqoOHlk1p", "a4b7059cb781c0161c36d17a986af55af72f21b99ae04c8a588d79419edc1a01"),
    "raw-YBR_FULL_422.dcm": ("1Z0LYTdngC2dsd7n0ZRoVhh7ZMIY11Orm", "16be982a017d3de186d13b0730519e1393ab826eaa290a1ec87d7bd88765f3c8"),
    "RLE-RGB.dcm": ("19tmwhXHyiMUCXYI52gGOX39xzUifogkV", "9686cd43f73e3efea48214ba6c4bc7bb831d6ab3d5ae263cb626e4e58af31ae8"),
    "RLE-YBR_FULL.dcm": ("1-MyH6VpANm5p8JD2yULNQT1pMGLet7Gg", "ee26bf00db061c60ff557e72a386e44d78ebead431cd052c17a6d26a59bfca37"),
}

# Full-size clinical files from NCI Imaging Data Commons (public S3, idc-index v25): folder -> (bucket, crdc_series_uuid,
# collection, licence, what, SHA-256 as fetched 2026-12-16). Each series is one file.
IDC = {
    "mg-ffdm-hologic": ("idc-open-data", "1eace496-619c-4817-9365-1afbabf81ad9", "ea1141", "CC BY 4.0",
        "HOLOGIC, Inc. Selenia Dimensions, 3328 x 4096 MONOCHROME2 12-bit",
        "282d9371c4093c9af7d156f4bbcc3e4ee77ef865e2c16b4f77133048b38ad7af"),
    "mg-projections-hologic": ("idc-open-data", "ae407ed8-64bf-41b8-a2bc-5486713630d8", "ea1141", "CC BY 4.0",
        "HOLOGIC, Inc. Selenia Dimensions, 1664 x 2048 x 15 frames MONOCHROME1 14-bit",
        "84b8562a15614bed9536182ad064c86fc87eaf46988b7324f4be04fc3075d6cd"),
    "mg-tomo-hologic": ("idc-open-data", "43e6c5b8-0beb-440c-81da-86ff2111c659", "ea1141", "CC BY 4.0",
        "HOLOGIC, Inc. Selenia Dimensions, 1890 x 2457 x 61 frames MONOCHROME2 10-bit",
        "0f8feb24e84d2ab0237b78e6bdd471dc311dfbea2b03e30d5d3d8a2687b4ceb0"),
    "mg-film-cbis-ddsm": ("idc-open-data", "dc85d7c0-465c-47e4-a0de-6cb2d4cf432a", "cbis_ddsm", "CC BY 3.0",
        "film scan, 5431 x 6871 MONOCHROME2 16-bit",
        "13630f1c5a59cc1c36bc7def160e459bbc80767dc35642100d56f315a312c0f4"),
    "cr-konica": ("idc-open-data", "56b8477c-4621-42b7-a08a-81fc4a0704fc", "varepop_apollo", "CC BY 4.0",
        "KONICA MINOLTA CS-7, 4892 x 4020 MONOCHROME2 12-bit",
        "e88b69ba68f7f71e588b4da7dc7fdb0eea0151d146934f659f65bfafa0209a97"),
    "dx-carestream": ("idc-open-data", "dd1a4905-a9d2-4248-9bf4-13d204e9ad96", "covid_19_ny_sbu", "CC BY 4.0",
        "CARESTREAM HEALTH DRX-REVOLUTION, 3915 x 3765 MONOCHROME2 12-bit",
        "e02d0718e077cca973ffa86856e504130361e4adfb601d1391af00b164ae8b49"),
    "cr-agfa-mono1": ("idc-open-data", "7672c207-d861-4069-a8d1-e21d9e712a4c", "tcga_blca", "CC BY 3.0",
        "Agfa CR 35, 2320 x 2828 MONOCHROME1 12-bit",
        "e0dcab0f8d79165b95c7d7769419ea4301200e030408be04e26f487028dc7703"),
    "mg-tomo-duke-j2k": ("idc-open-data-cr", "9d8480a7-b96c-47e5-883c-d151e59ee196", "breast_cancer_screening_dbt",
        "CC BY-NC 4.0",
        "HOLOGIC Selenia Dimensions, 1996 x 2457 x 104 frames 10-bit, JPEG 2000 lossless by the curators (GDCM/OpenJPEG)",
        "afac3bc227447e612bd70c761f60c5d64497e6a638d789f7996d8d003ffa5126"),
    # Compressed before publication, with the encoder's trace in the codestream where there is one.
    "cr-ricord-mitra-jpegll": ("idc-open-data-cr", "7562c909-f0e1-4709-931a-929e9336f7bf/5f62349c-0abd-4ba7-bec0-5f33a17d8b91.dcm",
        "midrc_ricord_1c", "CC BY-NC 4.0",
        "CR 3495 x 3995 16-bit, JPEG Lossless SV1 by an Agfa IMPAX archive (MITRA_DICOM_STANDARD)",
        "03618344ed73c50eb8c69384d1bcd08cbad0eca03ea403fac604fa60bfc7b978"),
    "cr-ricord-agfa-jpegll": ("idc-open-data-cr", "78c27c98-10a1-42a0-8a93-76cfc1446e34/3fe62cc5-04cd-473c-9927-ff66815ac267.dcm",
        "midrc_ricord_1c", "CC BY-NC 4.0",
        "Agfa CR 85, 3480 x 4240 MONOCHROME1 15-bit, JPEG Lossless SV1",
        "6dd3352c3e63d528a48aaf2fc5e017dd7a7c7d04d31325c3272005986707826f"),
    "dx-ricord-mitra-jpegll": ("idc-open-data-cr", "8664b259-8f3c-4ff4-8259-2409550c132f/bc31f973-ec92-4c60-9f13-1f35e7d8c709.dcm",
        "midrc_ricord_1c", "CC BY-NC 4.0",
        "DX 3344 x 2800 12-bit, JPEG Lossless SV1 by an Agfa IMPAX archive (MITRA_DICOM_STANDARD)",
        "fd2daf996253de87dae35c1112028393d14351571e46f5c92c17bd478dd793ac"),
    "mr-upenn-kakadu-j2k": ("idc-open-data", "b42ca53e-33b2-4f11-99d0-584d1525c496/2e5092b6-15c8-42ea-a3da-e4a7b348b62a.dcm",
        "upenn_gbm", "CC BY 4.0",
        "Siemens TrioTim MR 1024 x 1024 12-bit, JPEG 2000 lossless by Kakadu 7.5 (RLCP, 12 layers)",
        "1820bb3ca6b63b548d00f2269098dfadf684cff05183cab7b33b277077c800f5"),
    "ct-nlst-jpeg-extended": ("idc-open-data", "f9661d1f-6442-4db9-937d-0fc90c46e04c/49ad929c-f400-4e20-a798-060f9fdcd05f.dcm",
        "nlst", "CC BY 4.0",
        "GE LightSpeed16 CT 512 x 512, lossy 12-bit JPEG Extended from a dcm4che archive",
        "e5f93b13aef1a98ae8447eec51cdc00f3e12798ea4c7af58d23b02c44ceffa20"),
}

# Ultrasound as the scanners wrote it, from NEMA WG12's demonstration sets (slow FTP: a stalled fetch is rerun).
NEMA_FTP = "ftp://medical.nema.org/medical/dicom/DataSets/WG12/"
NEMA_WG12 = {
    "GE-LOGIQE9-4D.dcm": ("EnhancedVolume/GE/4D.dcm",
        "70bcb412027686a17725d27261d4f3b625c85582313f186bd322ea729922a0be",
        "GE LOGIQ E9 enhanced US volume, 3600 frames of 187 x 157, JPEG Baseline by the scanner (Intel IPP)"),
    "HP-jpegloop": ("HP_Agilent/jpegloop",
        "ae219605286c624aeec2f0791cabf96bb376195e0e723b8e9ef3641b7f022a61",
        "HP Sonos cine, 11 frames of 600 x 430 YBR_FULL_422, JPEG Baseline"),
}


def get(url, api=False):
    headers = {"User-Agent": UA}
    if api and os.environ.get("GITHUB_TOKEN"):
        headers["Authorization"] = "Bearer " + os.environ["GITHUB_TOKEN"]
    for attempt in range(4):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers=headers), timeout=300) as r:
                return r.read()
        except Exception:  # noqa: BLE001
            if attempt == 3:
                raise
            time.sleep(2 + 3 * attempt)


def blob_sha(data):
    return hashlib.sha1(b"blob %d\0" % len(data) + data).hexdigest()


def listing(repo, commit, folder, how):
    """[(blob sha, size, path in the repo, path under the folder)]"""
    if how == "tree":
        t = json.loads(get(f"https://api.github.com/repos/{repo}/git/trees/{commit}?recursive=1", api=True))
        if t.get("truncated"):
            raise RuntimeError(f"{repo}: tree listing truncated")
        items = [(e["sha"], e["size"], e["path"]) for e in t["tree"] if e["type"] == "blob"]
    else:
        d = json.loads(get(f"https://api.github.com/repos/{repo}/contents/{folder}?ref={commit}", api=True))
        items = [(e["sha"], e["size"], e["path"]) for e in d if e["type"] == "file"]
    out = []
    for sha, size, path in items:
        if path.startswith(folder + "/"):
            rel = path[len(folder) + 1:]
            if ".." not in rel.split("/"):
                out.append((sha, size, path, rel))
    return sorted(out, key=lambda x: x[3])


def pruned(name):
    """What tools/dicom_prune.py sent to the Recycle Bin from this set (not fetched again unless --all)."""
    p = OUT / name / "pruned.txt"
    if ALL or not p.is_file():
        return set()
    return {ln for ln in p.read_text(encoding="utf-8").splitlines() if ln and not ln.startswith("#")}


def fetch_set(name, repo, commit, rows, seen):
    dest = OUT / name
    todo, dups = [], []
    skip = pruned(name)
    for sha, size, path, rel in rows:
        if sha in seen:
            dups.append(f"{rel}\t= {seen[sha]}")
        else:
            seen[sha] = f"{name}/{rel}"
            if rel not in skip:
                todo.append((sha, size, path, rel))

    def one(row):
        sha, size, path, rel = row
        out = dest / rel
        if out.is_file() and out.stat().st_size == size and blob_sha(data := out.read_bytes()) == sha:
            return rel, hashlib.sha256(data).hexdigest(), size, "kept"
        data = get(f"https://raw.githubusercontent.com/{repo}/{commit}/{path}")
        if len(data) != size or blob_sha(data) != sha:
            raise RuntimeError(f"{path}: not the bytes the commit lists")
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(data)
        return rel, hashlib.sha256(data).hexdigest(), size, "fetched"

    with concurrent.futures.ThreadPoolExecutor(8) as ex:
        done = sorted(ex.map(one, todo))
    dest.mkdir(parents=True, exist_ok=True)
    (dest / "sha256.txt").write_text("".join(f"{h}  {rel}\n" for rel, h, _, _ in done), encoding="utf-8")
    if dups:
        (dest / "duplicates.txt").write_text(
            "# same bytes (git blob SHA) as a file fetched for an earlier set; not fetched again\n"
            + "\n".join(dups) + "\n", encoding="utf-8")
    fetched = sum(1 for *_, what in done if what == "fetched")
    print(f"{name:15} {len(done):4} files {sum(n for _, _, n, _ in done) / 1e6:7.1f} MB  ({fetched} fetched, "
          f"{len(dups)} duplicates skipped)  {repo}@{commit[:10]}")


def fetch_wsi(names, index):
    for name in names:
        e = index.get(f"DICOM/{name}.zip")
        if not e:
            raise SystemExit(f"{name}: not in OpenSlide's DICOM list")
        if e.get("license") != "CC0-1.0":
            raise SystemExit(f"{name}: licence {e.get('license')}, not CC0")
        dest = OUT / "openslide" / name
        sums = OUT / "openslide" / f"{name}.sha256.txt"
        if dest.is_dir() and sums.is_file():
            print(f"{'openslide/' + name:15} kept")
            continue
        dest.mkdir(parents=True, exist_ok=True)
        part = dest.with_name(name + ".zip.part")
        h = hashlib.sha256()
        req = urllib.request.Request(OPENSLIDE + f"DICOM/{name}.zip", headers={"User-Agent": UA})
        with urllib.request.urlopen(req, timeout=300) as r, open(part, "wb") as f:
            while chunk := r.read(1 << 20):
                f.write(chunk)
                h.update(chunk)
        if h.hexdigest() != e["sha256"]:
            part.unlink()
            raise SystemExit(f"{name}: SHA-256 does not match OpenSlide's index")
        lines = []
        with zipfile.ZipFile(part) as z:
            for m in z.infolist():
                if m.is_dir() or "/" in m.filename.replace("\\", "/") or m.filename.startswith(".."):
                    continue  # the slides are flat: files only
                data = z.read(m)
                (dest / m.filename).write_bytes(data)
                lines.append(f"{hashlib.sha256(data).hexdigest()}  {m.filename}\n")
        part.unlink()
        sums.write_text("".join(sorted(lines, key=lambda s: s[66:])), encoding="utf-8")
        print(f"{'openslide/' + name:15} {len(lines):4} files {e['size'] / 1e6:7.1f} MB zipped  (CC0, {e.get('description', '')[:60]})")


def download(url, dest, sha256=None, size=None):
    """url to dest through a .part file, checked against sha256 / size; a dest already right is kept."""
    if dest.is_file() and (size is None or dest.stat().st_size == size) and (
            sha256 is None or hashlib.sha256(dest.read_bytes()).hexdigest() == sha256):
        return "kept"
    dest.parent.mkdir(parents=True, exist_ok=True)
    part = dest.with_name(dest.name + ".part")
    h = hashlib.sha256()
    with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": UA}), timeout=300) as r, \
            open(part, "wb") as f:
        while chunk := r.read(1 << 22):
            f.write(chunk)
            h.update(chunk)
    if (sha256 and h.hexdigest() != sha256) or (size is not None and part.stat().st_size != size):
        part.unlink()
        raise RuntimeError(f"{dest.name}: not the bytes expected")
    part.replace(dest)
    return "fetched"


def fetch_aliza():
    dest = OUT / "aliza-color"
    files = {n: v for n, v in ALIZA.items() if n not in pruned("aliza-color")}
    for name, (fid, sha) in files.items():
        download(f"https://drive.google.com/uc?export=download&id={fid}", dest / name, sha)
    (dest / "sha256.txt").write_text("".join(f"{sha}  {n}\n" for n, (_, sha) in sorted(files.items())), encoding="utf-8")
    print(f"{'aliza-color':15} {len(files):4} files {sum((dest / n).stat().st_size for n in files) / 1e6:7.1f} MB")


def fetch_idc(names):
    import xml.etree.ElementTree as ET
    ns = {"s": "http://s3.amazonaws.com/doc/2006-03-01/"}
    for name in names:
        bucket, uuid, coll, lic, what, sha = IDC[name]
        if uuid.endswith(".dcm"):  # one file of a series
            key, size = uuid, None
        else:
            listing_xml = get(f"https://{bucket}.s3.amazonaws.com/?list-type=2&prefix={uuid}/")
            keys = [(k.find("s:Key", ns).text, int(k.find("s:Size", ns).text))
                    for k in ET.fromstring(listing_xml).findall("s:Contents", ns)]
            keys = [(k, n) for k, n in keys if not k.endswith("/")]  # S3's folder marker
            if len(keys) != 1:
                raise RuntimeError(f"{name}: {len(keys)} files in the series, expected 1")
            key, size = keys[0]
        f = OUT / "idc" / name / key.rsplit("/", 1)[1]
        what_done = download(f"https://{bucket}.s3.amazonaws.com/{key}", f, sha, size)
        (f.parent / "sha256.txt").write_text(f"{sha}  {f.name}\n", encoding="utf-8")
        print(f"{'idc/' + name:28} {f.stat().st_size / 1e6:7.1f} MB  {what_done}  {coll} ({lic}): {what}")


def fetch_nema():
    dest = OUT / "nema-wg12"
    for name, (path, sha, what) in NEMA_WG12.items():
        done = download(NEMA_FTP + path, dest / name, sha)
        print(f"{'nema-wg12/' + name:28} {(dest / name).stat().st_size / 1e6:7.1f} MB  {done}  {what}")
    (dest / "sha256.txt").write_text("".join(f"{sha}  {n}\n" for n, (_, sha, _) in sorted(NEMA_WG12.items())),
                                     encoding="utf-8")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--list", action="store_true", help="print what would be fetched")
    ap.add_argument("--wsi", nargs="*", default=["Leica-4"], help="OpenSlide DICOM slides (default Leica-4)")
    ap.add_argument("--idc", nargs="*", default=list(IDC), help="IDC files (default all; none: --idc)")
    ap.add_argument("--all", action="store_true", help="also what tools/dicom_prune.py removed (pruned.txt)")
    args = ap.parse_args()
    global ALL
    ALL = args.all
    if args.list:
        for name, repo, commit, folder, _ in SETS:
            print(f"{name:15} https://github.com/{repo}/tree/{commit}/{folder}")
        print(f"{'aliza-color':15} {len(ALIZA)} files from Google Drive")
        for name, (bucket, uuid, coll, lic, what, _) in IDC.items():
            print(f"{'idc/' + name:28} s3://{bucket}/{uuid}  {coll} ({lic}): {what}")
        for name, (path, _, what) in NEMA_WG12.items():
            print(f"{'nema-wg12/' + name:28} {NEMA_FTP + path}  {what}")
        index = json.loads(get(OPENSLIDE + "index.json"))
        for k, e in sorted(index.items()):
            if k.startswith("DICOM/"):
                pick = "*" if k[6:-4] in args.wsi else " "
                print(f"{pick} openslide {k[6:-4]:24} {e['size'] / 1e6:8.1f} MB  {e.get('license', ''):12} "
                      f"{e.get('description', '')[:70]}")
        return 0
    seen = {}
    for name, repo, commit, folder, how in SETS:
        fetch_set(name, repo, commit, listing(repo, commit, folder, how), seen)
    fetch_aliza()
    fetch_idc(args.idc)
    fetch_nema()
    if args.wsi:
        fetch_wsi(args.wsi, json.loads(get(OPENSLIDE + "index.json")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
