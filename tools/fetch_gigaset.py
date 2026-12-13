"""Downloads the gigapixel JPEG set into samples/giga/<group>/: 30 single-file JPEGs of 1000 MP and more. Files already
there are kept, and a broken download resumes where it stopped.

    python tools/fetch_gigaset.py              all 30, about 21.5 GB
    python tools/fetch_gigaset.py --list       what it would fetch
    python tools/fetch_gigaset.py space micro  only these groups (space art map earth micro pano) or file names
    python tools/fetch_gigaset.py --jobs 4     four files at a time

samples/ is not committed. The files are public domain or Creative Commons (CC BY, CC BY-SA): each one's author and
license are on its description page (Wikimedia Commons, NASA). Four come straight from ESO and NOIRLab, the same
pixels as their Commons copies. For local testing only.

upload.wikimedia.org answers 429 to clients that send many requests in a short time, and sends a file that is not in
its cache at about 1 MB/s; --jobs fetches a few at once, and a 429 waits for as long as Retry-After asks. NASA's Carina mosaic is linked from build/bench/nasa_orig/carina.jpg
when that copy is there (tools/make_screenshots.py uses it).
"""
import argparse
import concurrent.futures
import os
import shutil
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "samples" / "giga"
LOCAL = {"carina-roman.jpg": ROOT / "build" / "bench" / "nasa_orig" / "carina.jpg"}
UA = "DenebTestSet/0.1 (image viewer test set; python-urllib)"

# group, file name, width, height, bytes, url
FILES = [
    ("space", "virgo-cluster-rubin.jpg", 65535, 34483, 1801024663,
     "https://upload.wikimedia.org/wikipedia/commons/4/4b/Virgo_Cluster_taken_by_Vera_C._Rubin_%2865K%3B_noirlab2521a%29.jpg"),
    ("space", "vst-three-nebulae.jpg", 65500, 24932, 1346225877,
     "https://cdn.eso.org/images/large/eso1719a.jpg"),
    ("space", "running-chicken-vst.jpg", 42057, 37010, 769365797,
     "https://cdn.eso.org/images/large/eso2320a.jpg"),
    ("space", "vela-snr-decam.jpg", 35786, 35881, 495452101,
     "https://storage.noirlab.edu/media/archives/images/large/noirlab2406a.jpg"),
    ("space", "bulge-decam.jpg", 49236, 25199, 798718413,
     "https://storage.noirlab.edu/media/archives/images/large/noirlab2027a.jpg"),
    ("space", "ic348-webb.jpg", 30866, 38204, 300354140,
     "https://upload.wikimedia.org/wikipedia/commons/7/73/Star-forming_region_IC_348_%28NIRCam_image%29_ESA528607.jpg"),
    ("space", "carina-roman.jpg", 45680, 28406, 1297639773,
     "https://assets.science.nasa.gov/content/dam/science/missions/rst/releases/2026/12/STScI-01M9127D0NP9VQR3GVYXKY7AYM.jpg/jcr:content/renditions/100.jpg"),
    ("art", "krafft-leipzig.jpg", 64172, 45559, 1601638689,
     "https://upload.wikimedia.org/wikipedia/commons/f/f4/Declaration_of_victory_after_the_Battle_of_Leipzig%2C_by_Johann_Peter_Krafft.jpg"),
    ("art", "night-watch.jpg", 57813, 48438, 286904468,
     "https://upload.wikimedia.org/wikipedia/commons/5/5a/The_Night_Watch_-_HD.jpg"),
    ("art", "bosch-hermit-saints.jpg", 53039, 39332, 298619972,
     "https://upload.wikimedia.org/wikipedia/commons/f/f8/Hieronymus_Bosch_-_Hermit_Saints_Triptych.jpg"),
    ("art", "dresden-codex.jpg", 65535, 33398, 740091877,
     "https://upload.wikimedia.org/wikipedia/commons/e/ed/Dresden_Codex_-_Full_Merge.jpg"),
    ("art", "zhao-chang-suichao.jpg", 26463, 61816, 583814163,
     "https://upload.wikimedia.org/wikipedia/commons/8/8b/%E5%B2%81%E6%9C%9D%E5%9B%BE%E8%BD%B4.%E5%AE%8B.%E8%B5%B5%E6%98%8C%E7%BB%98.%E7%BB%A2%E6%9C%AC%E8%AE%BE%E8%89%B2.%E5%8F%B0%E5%8C%97%E6%95%85%E5%AE%AB%E5%8D%9A%E7%89%A9%E9%99%A2%E8%97%8F.jpg"),
    ("art", "klimt-death-life.jpg", 42458, 38011, 439935791,
     "https://upload.wikimedia.org/wikipedia/commons/7/7d/Death_and_Life_-_Gustav_Klimt.jpg"),
    ("art", "starry-night.jpg", 44567, 35291, 696195208,
     "https://upload.wikimedia.org/wikipedia/commons/e/ea/Van_Gogh_-_Starry_Night_-_Google_Art_Project.jpg"),
    ("art", "lady-ermine.jpg", 30894, 41545, 107119245,
     "https://upload.wikimedia.org/wikipedia/commons/f/f9/Lady_with_an_Ermine_-_Leonardo_da_Vinci_-_Google_Art_Project.jpg"),
    ("art", "hunters-snow.jpg", 40940, 29761, 302501693,
     "https://upload.wikimedia.org/wikipedia/commons/d/d5/The_Hunters_in_the_Snow.jpg"),
    ("art", "yi-haeung.jpg", 23181, 44120, 287924283,
     "https://upload.wikimedia.org/wikipedia/commons/7/79/Portrait_of_Yi_Haeung_%28National_Museum_of_Korea%29.jpg"),
    ("map", "fra-mauro.jpg", 60351, 60351, 933359955,
     "https://upload.wikimedia.org/wikipedia/commons/9/97/Fra_Mauro_Map_FactumArte.jpg"),
    ("map", "alpen-atlas-1874.jpg", 52073, 59055, 755950701,
     "https://upload.wikimedia.org/wikipedia/commons/2/2e/Atlas_der_Alpenl%C3%A4nder%2C_1874_%2814243013%29.jpg"),
    ("map", "london-1896.jpg", 43797, 42347, 984779617,
     "https://upload.wikimedia.org/wikipedia/commons/6/6a/Composite_London_753_Sheets_1896.jpg"),
    ("map", "hondius-world.jpg", 46498, 30000, 316247671,
     "https://upload.wikimedia.org/wikipedia/commons/0/0d/1907_facsimile_of_the_Hondius%27_1610s_world_map.jpg"),
    ("map", "turgot-paris.jpg", 39973, 32000, 499734557,
     "https://upload.wikimedia.org/wikipedia/commons/8/8d/1739_map_of_Paris_by_Michel-%C3%89tienne_Turgot_and_Louis_Bretez.jpg"),
    ("earth", "caceres-ortho.jpg", 56723, 52716, 417027450,
     "https://upload.wikimedia.org/wikipedia/commons/b/b8/Centro_Hist%C3%B3rico_C%C3%A1ceres_%28Ortofoto%29.jpg"),
    ("earth", "madrid-umbra-sar.jpg", 41014, 41015, 1823624008,
     "https://upload.wikimedia.org/wikipedia/commons/7/7a/16cm_satellite_image_from_Umbra_Lab_Inc_-_Madrid%2C_Spain.jpg"),
    ("earth", "cherbourg-ortho.jpg", 55000, 45000, 643712148,
     "https://upload.wikimedia.org/wikipedia/commons/4/45/Cherbourg_et_sa_rade_BD-ORTHO_50-2022-0360-0370-6960-6965-LA93-0M20-E080.jpg"),
    ("micro", "vaca-muerta-meteorite.jpg", 54948, 45620, 873087973,
     "https://upload.wikimedia.org/wikipedia/commons/d/d1/Up_close_and_personal_with_the_Vaca_Muerta_%28kh9a0003p-cc-8bit%29.jpg"),
    ("micro", "sgi-die.jpg", 47702, 51641, 587346409,
     "https://upload.wikimedia.org/wikipedia/commons/2/21/Sgi_rok_mcmaster_mz_mit20x.jpg"),
    ("micro", "bcm2712-die.jpg", 37024, 27952, 241792040,
     "https://upload.wikimedia.org/wikipedia/commons/3/39/Broadcom_bcm2712-c0_mcmaster_mz_mit20x.jpg"),
    ("micro", "seeds.jpg", 46291, 46291, 895160836,
     "https://upload.wikimedia.org/wikipedia/commons/d/d6/%D0%A0%D0%B0%D0%B7%D0%BD%D0%BE%D0%BE%D0%B1%D1%80%D0%B0%D0%B7%D0%B8%D0%B5_%D1%81%D0%B5%D0%BC%D1%8F%D0%BD_%D0%B2_%D0%BC%D0%B0%D1%81%D1%88%D1%82%D0%B0%D0%B1%D0%B5.jpg"),
    ("pano", "husum-pano.jpg", 64561, 17844, 412616487,
     "https://upload.wikimedia.org/wikipedia/commons/c/c3/2021-01-05-Panorama-Husum.jpg"),
]


def fetch(group, name, size, url, show=True):
    dest = OUT / group / name
    if dest.exists() and dest.stat().st_size == size:
        return "kept"
    dest.parent.mkdir(parents=True, exist_ok=True)
    local = LOCAL.get(name)
    if local and local.exists() and local.stat().st_size == size:
        try:
            os.link(local, dest)
        except OSError:
            shutil.copyfile(local, dest)
        return f"linked from {local.relative_to(ROOT)}"
    part = dest.with_name(dest.name + ".part")
    waits = 0
    while True:
        have = part.stat().st_size if part.exists() else 0
        if have > size:
            part.unlink()
            have = 0
        if have == size:
            break
        headers = {"User-Agent": UA}
        if have:
            headers["Range"] = f"bytes={have}-"
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers=headers), timeout=120) as r:
                if have and r.status != 206:
                    have = 0
                t0, got = time.time(), 0
                with open(part, "ab" if have else "wb") as f:
                    while chunk := r.read(1 << 22):
                        f.write(chunk)
                        got += len(chunk)
                        waits = 0  # data flows: only failures in a row give up
                        if show:
                            rate = got / 1e6 / max(time.time() - t0, 1e-3)
                            print(f"\r  {(have + got) / 1e6:8.0f} / {size / 1e6:.0f} MB  {rate:5.1f} MB/s", end="", flush=True)
                if show:
                    print()
        except urllib.error.HTTPError as e:
            ra = e.headers.get("Retry-After")
            if e.code not in (429, 500, 502, 503, 504) or waits >= 6:
                raise
            wait = int(ra) if ra and ra.isdigit() else 60 * (waits + 1)
            print(f"  {name}: HTTP {e.code}, waiting {wait} s", flush=True)
            time.sleep(wait + 5)
            waits += 1
        except (OSError, urllib.error.URLError) as e:
            if waits >= 6:
                raise
            print(f"\n  {name}: {e}; resuming in 30 s", flush=True)
            time.sleep(30)
            waits += 1
    part.replace(dest)
    return "fetched"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("only", nargs="*", help="groups or file names to fetch (default: all)")
    ap.add_argument("--list", action="store_true", help="print the set and fetch nothing")
    ap.add_argument("--jobs", type=int, default=1, help="files fetched at once (default 1)")
    a = ap.parse_args()
    files = [f for f in FILES if not a.only or f[0] in a.only or f[1] in a.only or f[1][:-4] in a.only]
    if not files:
        sys.exit("nothing matches " + " ".join(a.only))
    total = sum(f[4] for f in files)
    if a.list:
        for g, name, w, h, size, url in files:
            print(f"{g:6} {name:28} {w:>6}x{h:<6} {w * h / 1e6:6.0f} MP {size / 1e6:7.0f} MB  {url}")
        print(f"{len(files)} files, {total / 1e9:.1f} GB")
        return
    done = sum((OUT / g / n).stat().st_size for g, n, *_ in files if (OUT / g / n).exists())
    free = shutil.disk_usage(OUT.parent if OUT.parent.exists() else ROOT).free
    if total - done > free:
        sys.exit(f"needs {(total - done) / 1e9:.1f} GB more, {free / 1e9:.1f} GB free")
    failed = []
    if a.jobs > 1:
        def one(f):
            g, name, w, h, size, url = f
            t0 = time.time()
            how = fetch(g, name, size, url, show=False)
            return f"{how}, {size / 1e6 / max(time.time() - t0, 1e-3):.1f} MB/s" if how == "fetched" else how
        with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
            todo = {ex.submit(one, f): f for f in files}
            for i, fut in enumerate(concurrent.futures.as_completed(todo), 1):
                g, name, w, h, size, url = todo[fut]
                try:
                    print(f"[{i}/{len(files)}] {g}/{name}  {size / 1e6:.0f} MB  {fut.result()}", flush=True)
                except Exception as e:
                    print(f"[{i}/{len(files)}] {g}/{name}  failed: {e}", flush=True)
                    failed.append(name)
    else:
        for i, (g, name, w, h, size, url) in enumerate(files, 1):
            print(f"[{i}/{len(files)}] {g}/{name}  {w}x{h}, {size / 1e6:.0f} MB", flush=True)
            try:
                print("  " + fetch(g, name, size, url), flush=True)
            except Exception as e:
                print(f"  failed: {e}", flush=True)
                failed.append(name)
    if failed:
        sys.exit(f"{len(failed)} not fetched (run again to resume): {' '.join(failed)}")
    print(f"{len(files)} files, {total / 1e9:.1f} GB in {OUT}")


if __name__ == "__main__":
    main()
