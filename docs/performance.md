# Deneb: Performance

**English** | [한국어](performance.ko.md) · [README](../README.md)

## Compared with other viewers (JPEG)

Time from launching each viewer on a JPEG to the **image being visible on screen**, on the same PC (median, lower is better): a Core i9-14900HX laptop, 18 December 2026. The earlier comparison on a Xeon workstation is [below](#earlier-on-a-xeon-workstation-jpeg).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/bench-jpeg-laptop-dark.svg">
  <img src="images/bench-jpeg-laptop-light.svg" alt="JPEG open time on a Core i9-14900HX laptop: Deneb 1.6.10 takes 50 ms for 2 MP, 82 ms for 20 MP and 116 ms for 45 MP, the fastest of the 14 viewers compared" width="100%">
</picture>

<details>
<summary>All results (8 files, ms)</summary>

| Viewer | 2 MP | 12 MP | 20 MP | 45 MP | 45 MP progressive | 20 MP 4:4:4 | 20 MP EXIF rotated | 45 MP EXIF thumbnail |
|---|---|---|---|---|---|---|---|---|
| **Deneb 1.6.10** | **50** | **72** | **82** | **116** | **124** | **112** | **98** | **120** |
| JPEGView 1.3.46 | 147 | 121 | 148 | 227 | 466 | 174 | 137 | 228 |
| IrfanView 4.76 | 143 | 160 | 156 | 253 | 495 | 198 | 247 | 250 |
| QuickView 6.59 | 84 | 136 | 187 | 246 | 492 | 211 | 186 | 244 |
| Imagine 2.8.3 | 165 | 191 | 190 | 199 | 801 | 201 | 240 | 226 |
| HoneyView 5.53 | 203 | 207 | 208 | 242 | 724 | 252 | 212 | 246 |
| XnView MP 1.12.4 | 179 | 218 | 249 | 337 | 575 | 278 | 290 | 338 |
| qView 7.1 | 204 | 228 | 275 | 426 | 656 | 303 | 296 | 426 |
| nomacs 3.22.5 | 172 | 251 | 299 | 434 | 665 | 325 | 320 | 440 |
| Windows Photo Viewer | 264 | 267 | 313 | 450 | 976 | 350 | 435 | 450 |
| Glide (Speed Boost) | 306 | 318 | 318 | 351 | 576 | 338 | 326 | 351 |
| Glide 5.2.10 | 322 | 348 | 332 | 353 | 442 | 330 | 336 | 343 |
| FastStone 8.5 | 145 | 272 | 342 | 379 | 1084 | 414 | 468 | 378 |
| ImageGlass 10.0.6 | 242 | 312 | 416 | 591 | 1052 | 437 | 275 | 569 |

</details>

- **Method**: `tools/viewbench` launches the viewer and captures the screen itself with DXGI Desktop Duplication. It times the first frame showing a colour marker placed in the middle of the photo, so window position, size and zoom don't matter.
- **Setup**: Core i9-14900HX (8 P + 16 E cores, 32 threads), NVIDIA RTX 4060 Laptop GPU and Intel UHD Graphics, 96 GB, Windows 11 Pro, on AC power with the Balanced power plan; the 3200×2000 panel at 60 Hz (±17 ms per value), driven by the Intel GPU. Files were in the disk cache. Every viewer was a portable copy with its default settings (first-run questions answered beforehand), started fresh for each run except Glide (Speed Boost).
- **Runs**: 5 per viewer and file, all in one session, the order of the viewers turned round each round so that heat and background work fell on all of them alike.
- **First visible frame** counts. Viewers that show an EXIF thumbnail or a low-resolution preview first are timed at that point; Deneb also shows a 1/8 preview first for progressive JPEGs.
- **Deneb 1.6.10** is the installed release from before the integrated GPU (1.6.11, 1.7.0), which starts the integrated GPU once the first image is on screen: the first image after launch is decoded as in 1.6.10.
- **Glide 5.2.10** is a fresh start each time with Speed Boost off; **Glide (Speed Boost)** is Glide's default, where a Glide process left running in the background opens the file. Glide stops opening a file if it is terminated while decoding it (crash protection), so unlike the other viewers it was closed with WM_CLOSE after each run.
- Deneb showed every file first: 1.4–1.9× sooner than the next fastest viewer, 3.6× for the progressive JPEG. On the Xeon below it was 2.0–3.2×: the other viewers gained more from the newer PC (JPEGView opened the 20 MP file in 148 ms against 854 ms there, Deneb in 82 against 221 ms).
- The test photos are made from three CC0 photos from Wikimedia Commons (`tools/make_benchset.py`). The Windows Photos app is left out: started from a script, it brings up the app chooser.

### Earlier, on a Xeon workstation (JPEG)

The same test on a dual Xeon E5-2698 v3 workstation (2 × 16 cores, 32 threads) with an RTX 3090 and a 30 Hz monitor (Windows 10, Deneb 1.6.1), the chart shown here until 18 December 2026. The other viewers took 2.0–3.2× as long as Deneb there, against 1.4–1.9× on the laptop.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/bench-jpeg-xeon-dark.svg">
  <img src="images/bench-jpeg-xeon-light.svg" alt="JPEG open time on the Xeon: Deneb 1.6.1 takes 150 ms for 2 MP, 221 ms for 20 MP and 313 ms for 45 MP, the fastest of the viewers compared" width="100%">
</picture>

<details>
<summary>All results on the Xeon (8 files, ms)</summary>

| Viewer | 2 MP | 12 MP | 20 MP | 45 MP | 45 MP progressive | 20 MP 4:4:4 | 20 MP EXIF rotated | 45 MP EXIF thumbnail |
|---|---|---|---|---|---|---|---|---|
| **Deneb 1.6.1** | **150** | **214** | **221** | **313** | **409** | **284** | **271** | **316** |
| Glide (Speed Boost) | 506 | 550 | 599 | 735 | 982 | 638 | 776 | 640 |
| IrfanView 4.76 | 475 | 666 | 743 | 975 | 1899 | 814 | 1335 | 925 |
| JPEGView 1.3.46 | 477 | 707 | 854 | 1066 | 1595 | 958 | 775 | 1077 |
| HoneyView 5.53 | 737 | 879 | 894 | 1035 | 1896 | 1062 | 942 | 840 |
| Imagine 2.6.5 | 912 | 1036 | 1146 | 1274 | 2460 | 1192 | 1391 | 1209 |
| FastStone 8.0 | 664 | 1076 | 1259 | 1307 | 3003 | 1514 | 1843 | 1328 |
| QuickView 6.59 | 1104 | 1208 | 1300 | 1849 | 2563 | 1211 | 1330 | 1799 |
| XnView MP 1.12.3 | 1217 | 1337 | 1452 | 1622 | 2157 | 1581 | 1427 | 1663 |
| qView 7.1 | 1108 | 1375 | 1539 | 2017 | 2429 | 1589 | 1705 | 1860 |
| nomacs 3.22.5 | 1208 | 1452 | 1592 | 2021 | 2551 | 1695 | 1565 | 1927 |
| ImageGlass 10.0.6 | 1681 | 1613 | 1765 | 1714 | 1678 | 1809 | 1727 | 1561 |
| Glide 5.2.9 | 1970 | 1934 | 1962 | 1873 | 2023 | 2306 | 2251 | 1874 |
| Windows Photo Viewer | 2121 | 2310 | 2381 | 2773 | 3952 | 2481 | 2874 | 2853 |

- **Setup**: 2 × Xeon E5-2698 v3 (2 × 16 cores, 32 threads), RTX 3090, Windows 10, 3840×2160 monitor at 30 Hz (±33 ms per value). Measured the same way, files in the disk cache, every viewer with default settings and started fresh for each run (Glide: see below), in several sessions up to 15 December 2026.
- Other viewers ran 8–9 times each; Deneb 1.6.1 ran 9 times in a later session (15 December 2026). JPEGView, measured again 5 times in that session, came within -13% to +5% of the table values. Deneb 1.2.0, in the table until then, had taken 182, 210, 209, 317, 409, 275, 279 and 319 ms: 1.6.1 showed the 2 MP file about one 30 Hz frame sooner and came within a frame of it on the others.
- IrfanView 4.76 (64-bit) was added later and ran 5 times. JPEGView, measured again in that session, came within -16% to +8% of the table values.
- QuickView 6.59.2.1 ran 5 times in another later session. JPEGView, measured again there, came within -15% to +15% of the table values.
- Glide 5.2.9 ran 5 times in yet another session. JPEGView, measured again there, came within -14% to -1% of the table values. **Glide 5.2.9** is a fresh start each time with Speed Boost off; **Glide (Speed Boost)** is Glide's default, where a Glide process left running in the background opens the file. Glide stops opening a file if it is terminated while decoding it (crash protection), so unlike the other viewers it was closed with WM_CLOSE after each run. Deneb, measured in the same session, was 2.1–3.2× faster than Glide even with Speed Boost.

</details>

## Compared with other viewers (JPEG XL)

Time from launch to the whole picture being visible on screen (median of 5, ms, lower is better): Deneb 1.7.19, 30 December 2026, on the [Xeon workstation](#performance-measured) (2 × Xeon E5-2698 v3, RTX 3090, Windows 10). Deneb showed every file first, 2.4–3.1× sooner than the next fastest viewer measured beside it. The laptop's results, with Deneb 1.6.10, are [below](#earlier-on-the-core-i9-laptop-jpeg-xl).

| Viewer | 2 MP | 20 MP | 45 MP | 100 MP | 20 MP lossless | 100 MP lossless | 148 MP lossless map |
|---|---|---|---|---|---|---|---|
| **Deneb 1.7.19** | **179** | **278** | **386** | **574** ¹ | **317** | **712** | **1045** |
| Glide (Speed Boost) | 577 | 721 | 920 | 1578 | 916 | 2274 | 2800 |
| QuickView 6.59 | 1068 | 1212 | 1512 | 1816 | 1206 | 3545 ² | 4534 ² |
| nomacs 3.22.5 | 1147 | 1312 | 1570 | 1845 | 1708 | 3576 | 4634 |
| JPEGView 1.3.46 | 443 | 874 | 1286 | 2112 | 1117 | 3249 | 4469 |
| XnView MP 1.12.3 | 1169 | 1383 | 1707 | 2116 | 1544 | 3034 | 3848 |
| Glide 5.2.9 | 1713 | 1768 | 1911 | 2185 | 1817 | 2977 | 3516 |
| qView 7.1 | 1076 | 1346 | 1770 | 2305 | 1742 | 4349 | 5868 |
| Photonaut 1.0.1 | 2653 | 2757 | 2809 | 2807 | 2784 | 5348 | 6482 |
| Photonaut (already running) | 1639 | 1677 | 2109 | 2863 | 2241 | 5445 | 6612 |
| ImageGlass 10.0.6 | 1704 | 2577 | 4009 | 7146 | 2670 | 7849 | 9843 |

¹ A picture at 1/8 size shows from 252 ms on. ² A coarse picture shows from 2546 ms (100 MP) and 2584 ms (map) on.

A very large lossy file or recompressed JPEG is shown at 1/8 size first, on this PC (32 threads) from 60 MP on ([Formats](formats.md)). Larger files in Deneb 1.7.19 (ms, on screen: median of 9):

| Image | 1/8 picture on screen | Whole picture on screen | Decode alone |
|---|---|---|---|
| 100 MP, recompressed JPEG | **214** | 475 | 194 |
| 400 MP, recompressed JPEG | **281** | 1046 | 641 |
| 400 MP, lossy | **345** | 1350 | 1036 |

The decode alone (`deneb-cli bench`, file reading included, best of 20) takes 32, 76, 132 and 278 ms for the lossy files of the first table and 158, 565 and 890 ms for the lossless ones. This PC has no integrated GPU; what one adds is [below](#integrated-gpu-1611-and-later).

<details>
<summary>Memory with the 100 MP files open (MB)</summary>

| Viewer | Lossy: peak RAM | Lossy: RAM once shown | Lossy: GPU | Lossless: peak RAM | Lossless: RAM once shown | Lossless: GPU |
|---|---|---|---|---|---|---|
| **Deneb 1.7.19** | 911 | 549 | 86 | 1665 | 558 | 86 |
| Photonaut 1.0.1 | 936 | 563 | 576 | 1757 | 675 | 576 |
| QuickView 6.59 | 1131 | 536 | 452 | 2103 | 620 | 256 |
| qView 7.1 | 3020 | 844 | – | 3020 | 946 | – |
| Glide 5.2.9 | 1755 | 574 | 67 | 1943 | 690 | 67 |

`tools/viewmem.py`, median of 3, the same day. Peak RAM is the process's peak committed memory (private bytes), RAM once shown is taken about 11 s after launch, GPU is dedicated GPU memory. qView draws with the CPU and had no GPU memory counters. Deneb keeps the full-resolution image in RAM for pixel-value inspection (see *Huge images* in [How it works](howto.md)).

</details>

<details>
<summary>How it was measured</summary>

- **Test files**: made from the same CC0 photos as the JPEG set (`tools/make_jxlset.py`), each in its own folder. The 100 MP image (12288×8192) is four photos joined, the 400 MP one (24576×16384) is that image four times, the map a drawn one of 14000×10570. Lossy files use libjxl distance 1.0 at the default effort; the recompressed ones were JPEGs of quality 92, 4:2:0. HoneyView 5.53 and FastStone 8.0 did not open JPEG XL and are left out.
- **Time**: `tools/viewbench.py`, as for JPEG, on a 30 Hz monitor (±33 ms), the files already in Windows' file cache, Deneb as a portable copy. Glide with Speed Boost, ImageGlass and the larger files ran in sessions of their own on the same day, beside Deneb 1.7.19, which came within -10% to +6% of the table values there.
- **What counted as visible**: the screen at that moment was kept for every run and checked. Where a coarse picture came first, the table has the time of the whole one (`--settle`). ImageGlass was measured without its stretched thumbnail (`EnableImagePreview`) and its update window (`AutoUpdate`), which would lie over the image.
- **Photonaut 1.0.1** is a Microsoft Store app and can only be opened through its file type, which adds to a launch: 0.29–0.34 s for Deneb 1.7.13 opened that way on 24 December 2026, which was then 3.4–6.0× sooner than Photonaut. It also kept only about 16 cores busy while it decoded, so this 32-core PC makes it look slower than one with 16 cores or fewer would.

</details>

### Earlier, on the Core i9 laptop (JPEG XL)

The same photos on the laptop of the JPEG comparison, 18 December 2026, Deneb 1.6.10 (median of 5, ms). Photonaut was not measured there. HoneyView, Imagine (the edition used, not Imagine Full), IrfanView without its plugins and Windows Photo Viewer did not open these files and are left out.

| Viewer | 2 MP | 20 MP | 45 MP | 100 MP | 20 MP lossless | 100 MP lossless |
|---|---|---|---|---|---|---|
| **Deneb 1.6.10** | **66** | **103** | **170** | **270** | **219** | **819** |
| QuickView 6.59 | 85 | 235 | 229 | 356 | 336 | 1264 |
| nomacs 3.22.5 | 177 | 248 | 321 | 480 | 438 | 1347 |
| Glide 5.2.10 | 323 | 392 | 399 | 519 | 424 | 1083 |
| Glide (Speed Boost) | 299 | 330 | 418 | 594 | 454 | 1147 |
| XnView MP 1.12.4 | 204 | 281 | 403 | 641 | 406 | 1193 |
| JPEGView 1.3.46 | 173 | 198 | 339 | 657 | 329 | 1211 |
| qView 7.1 | 204 | 252 | 389 | 674 | 450 | 1510 |
| FastStone 8.5 | 403 | 563 | 681 | 956 | 888 | 2457 |
| ImageGlass 10.0.6 | 315 | 695 | 1204 | 2294 | 950 | 3509 |

- **Time**: the same test files, measured as for JPEG, on the same day, 5 runs per viewer and file in one session. Deneb 1.6.10 decodes JPEG XL with libjxl on the CPU. It showed every file first, 1.3–1.9× sooner than the next fastest viewer.
- **ImageGlass** shows its gallery thumbnail, stretched over the window, while it decodes (its image preview, on by default). In the first measurement that preview came up after 0.2 s once a file had been opened before, and it was taken for the image in 1 to 3 of the 5 runs of every file. So ImageGlass was measured again on 19 December 2026 with its thumbnail cache emptied before each run: its times above are for the whole image, as on a first open, and the screen of every run was checked at the moment it counted. Deneb 1.6.11, measured beside it in that session, came within +3% to +14% of the table values.
- **The integrated GPU**: a development build with it (the code released in 1.6.11 and 1.7.0), measured beside 1.6.10 in another session, came within -9% to +10% of it on every file (60 to 826 ms): the first file after launch is decoded by libjxl alone, and the integrated GPU takes part from the next one (see [How it works](howto.md)).

## Compared with other viewers (1.3-gigapixel JPEG)

The NASA Roman Carina Nebula mosaic: one 45680×28406 JPEG of 1.3 gigapixels (1.3 GB). Time from launch to the image being visible on screen, and memory with it open, on the laptop above (median of 3, lower is better).

| Viewer | On screen (s) | Peak RAM (MB) | RAM once shown (MB) | GPU, dedicated (MB) | GPU, shared (MB) |
|---|---|---|---|---|---|
| **Deneb 1.6.10** | **0.98** | 6225 | 5909 | 160 | 206 |
| QuickView 6.59 | 7.27 | 134 | 132 | 0 | 243 |
| Imagine 2.8.3 | 7.35 | 3728 | 3727 | – | – |
| Glide (Speed Boost) | 7.88 | | | | |
| Glide 5.2.10 | 8.61 | 487 | 464 | 0 | 304 |
| HoneyView 5.53 | 9.52 | 159 | 159 | – | – |
| XnView MP 1.12.4 | 11.19 | 3744 | 3742 | – | – |
| IrfanView 4.76 | 11.46 | 4948 | 3737 | – | – |
| Windows Photo Viewer | 14.42 | 252 | 228 | 0 | 131 |
| qView 7.1 | 16.71 | 9953 | 9953 | – | – |
| FastStone 8.5 | 17.19 | 268 | 108 | – | – |
| ImageGlass 10.0.6 | 20.47 | 8315 | 8302 | 0 | 6216 |
| JPEGView 1.3.46, nomacs 3.22.5 | did not show it | | | | |

- **Test file**: the mosaic with `tools/viewbench`'s colour marker drawn in the middle, encoded again as the original is: its quantisation tables, 4:4:4, a restart marker every MCU row, ICC and EXIF kept (1.28 GB).
- **Time**: measured as for JPEG, 3 runs per viewer in one session on 18 December 2026; every viewer was started fresh except Glide (Speed Boost). Deneb took 0.98, 1.00 and 0.98 s, 7.4× sooner than the next fastest viewer. JPEGView and nomacs showed no image within 120 s in any run.
- **Memory** (`tools/viewmem.py`, median of 3): read a few seconds after the image is up. Peak RAM is the process's peak committed memory (private bytes) and RAM once shown its private bytes then; GPU memory, dedicated and shared, is the Windows performance counters' *GPU Process Memory*. – means no counter was found for the process; Glide with Speed Boost was not measured.
- Deneb decodes the whole image into RAM (5.2 GB of pixels), so every part of it can be shown at 100% and its pixel values read at once, and keeps only the tiles on screen in video memory (see *Huge images* in [How it works](howto.md)). Viewers that stay under 600 MB cannot hold the full-resolution image in their own memory; how they zoom in was not measured.

### Earlier, on a Xeon workstation (1.3-gigapixel JPEG)

<details>
<summary>2 × Xeon E5-2698 v3 / RTX 3090, Deneb 1.6.1 (s, MB)</summary>

| Viewer | On screen (s) | Peak RAM (MB) | GPU (MB) |
|---|---|---|---|
| **Deneb 1.6.1** | **2.2** | 6225 | 290 |
| QuickView 6.59 | 17.1 | 106 | 166 |
| Glide 5.2.9 | 17.4 | 504 | 172 |
| Deneb 1.3.1 | 18.4 | 19997 | 5163 |
| Imagine 2.6.5 | 19.0 | 3730 | – |
| ImageGlass 10.0.6 | 21.7 | 2437 | 136 |
| HoneyView 5.53 | 24.9 | 173 | – |
| IrfanView 4.76 | 25.6 | 4949 | – |
| Windows Photo Viewer | 28.8 | 212 | 119 |
| FastStone 8.0 | 35.1 | 259 | – |
| qView 7.1 | 42.9 | 9941 | – |
| JPEGView 1.3.46, XnView MP 1.12.3, nomacs 3.22.5 | did not show it | | |

- **Time**: measured with `tools/viewbench`, as for JPEG; every viewer was started fresh (Glide without Speed Boost). The other viewers and Deneb 1.3.1 ran 3 times in one session; Deneb 1.6.1 ran 3 times in the later session of the JPEG table's Deneb row (2.18, 2.19, 2.17 s), where no other viewer was measured again on this file. Deneb 1.4.0 had taken 2.3 s in another session (2.50, 2.34, 2.32 s), and a development build with its decoding and tile streaming 2.30 s in the first one.
- **Memory**: read a few seconds after the image is up. Peak RAM is the process's peak committed memory (private bytes), GPU its dedicated GPU memory from the Windows performance counters; – means none was counted. Deneb's 290 MB is mostly CUDA with the nvJPEG and nvJPEG 2000 decoders, which Deneb starts since 1.6.0 when it opens a JPEG; this file is decoded on the CPU in strips (restart markers), so they go unused here. With `gpu-decode` off it was 61 MB (median of 3), against 48 MB for Deneb 1.4.0.
- ImageGlass showed the image after 1.7 s in one run (21.7 and 27.0 s in the others). JPEGView, XnView MP and nomacs showed no image within 120 s.

</details>

## Compared with other viewers (DICOM)

Two breast tomosynthesis series from the NCI Imaging Data Commons, as a modality writes them: time to the first frame on screen, and until every frame is decoded (lower is better).

| Viewer | Uncompressed, 61 frames: first frame | Every frame | JPEG 2000, 104 frames: first frame | Every frame |
|---|---|---|---|---|
| **Deneb 1.6.6** | **0.10–0.12 s** | **0.52 s** | **0.15–0.19 s** | **5.1 s** |
| Deneb 1.6.5 | 0.11–0.13 s | – (two frames ahead) | 0.16–0.18 s | – (two frames ahead) |
| RadiAnt 2026.1 (trial) | ~1.1 s | not measured | ~1.5 s | ~79 s |
| MicroDicom 2026.6 (portable) | ~9–11 s | ~10–13 s | ~9–11 s | ~80 s |

Frames not ready (shown when decoded) when stepped through with `.`, 40 steps from the first frame:

| Stepped | Uncompressed: 1.6.5 | 1.6.6 | JPEG 2000: 1.6.5 | 1.6.6 |
|---|---|---|---|---|
| From 0.4 s after launch, every 15 ms | 40 | **0** | 40 | 35 |
| From 3 s, every 15 ms | 0 | 0 | 38 | **0** |
| From 3 s, every 100 ms | 0 | 0 | 0 | 0 |

- **Test files**: a Hologic Selenia Dimensions tomosynthesis, 61 frames of 1890×2457, 10-bit, uncompressed (566 MB; collection ea1141, CC BY 4.0), and a Duke tomosynthesis, 104 frames of 1996×2457, JPEG 2000 lossless (295 MB; collection breast_cancer_screening_dbt, CC BY-NC 4.0). Both in the disk cache.
- **Deneb**: started fresh on the file, timed by its own log (`--log`): the first frame painted and the last frame decoded, from the start of the process (the range over 2–7 runs). In 1.6.6 every frame is decoded in the background once the first is on screen, within Settings > Performance > Memory for decoded images (12 GB here, the default on this PC); 1.6.5 decoded two frames ahead of the one shown. While being stepped through, the JPEG 2000 series was all decoded 5.9 s after launch. The steps were sent as key presses; a frame not decoded when its key came counts as not ready, in 4 runs of 1.6.6 at 3 s and 15 ms (all 0).
- **RadiAnt**: its trial shows a start screen on every launch, so the file was handed to a RadiAnt already running (it opens it in a window of its own, as a drop does): its own start-up is not counted. Timed by capturing that window (PrintWindow) until the image showed; every frame decoded, when its CPU use stopped. It decoded the JPEG 2000 frames on one core.
- **MicroDicom**: started fresh on the file; it shows a start screen of 7–8 s each time, then the study (7.4–8.2 s), then the image. Timed as RadiAnt, from launch; the window captures slow it a little. It too decodes every frame on opening, on one core for JPEG 2000 (78–92 s of CPU).
- **Memory**: Deneb keeps every decoded frame (about 1.2 GB of private bytes for the uncompressed series and 1.6 GB for the JPEG 2000 one, after stepping through them); MicroDicom's working set was 585 MB and 1 GB.
- **4 cores**: on the same PC limited to 4 cores (affinity) with `max-threads=4`, stepping the JPEG 2000 series every 100 ms from 3 s found 0 of 30 frames not ready in both 1.6.5 and 1.6.6; every 15 ms from 5 s, 28 of 30 in 1.6.5 and 18–19 in 1.6.6.
- **Setup**: 2 × Xeon E5-2698 v3, RTX 3090, Windows 10 (17 December 2026; RadiAnt and MicroDicom the day before). MicroDicom's first-run questions (default viewer, registration) were answered before the runs.

## Compared with other viewers (saving many images)

Twelve photos of 20–24 MP (24-bit BMP, 829 MB) selected and saved into a folder as another type: from the click on Save or Convert to the last file written (s, lower is better). Deneb 1.7.20, 30 December 2026, on the [Xeon workstation](#performance-measured) (32 cores, RTX 3090, Windows 10).

| Viewer | JPEG 90 | PNG | TIFF | WebP 90 | JPEG XL 90 | JPH (HTJ2K, lossless) |
|---|---|---|---|---|---|---|
| **Deneb 1.7.20** | **0.79** | **1.45** | **1.46** | **9.08** | **5.28** | **1.14** |
| XnView MP 1.12.3, many at once ¹ | 1.43 | 41.2 | 3.04 | 27.5 | 17.8 | – |
| nomacs 3.22.5 | 2.91 | 11.1 | 2.19 | 13.8 | 16.8 | – |
| IrfanView 4.76 | 4.97 | 110 ² | 13.2 | – | – | – |
| FastStone 8.5 | 6.62 | 20.0 | 16.1 | 39.9 | – | – |
| HoneyView 5.53 | 7.18 | 134 ² | – | 150 ² | – | – |
| XnView MP 1.12.3, as it comes | 10.7 | over 240 ³ | 25.3 | 129 ² | 41.8 | – |

¹ Its option to use several threads turned on, up to 32, and the question about files that already exist turned off: while that is on, XnView MP saves one file at a time. It comes with the threads off and the question on. ² One run; the others are medians of 3. ³ Stopped at 240 s with 8 of the 12 files done. – The viewer does not save this type as installed here.

Deneb finished first with every type, 1.5–7.7× sooner than the next fastest viewer: 1.8× for JPEG (XnView MP with its threads on), 7.7× for PNG, 1.5× for TIFF and WebP, 3.2× for JPEG XL (nomacs). nomacs does not compress its TIFFs, so it writes 829 MB where Deneb writes 364. Memory in use at the most: 2.1 GB for Deneb, 2.0 for FastStone, 6 for nomacs and for XnView MP with many files at once, under 1 GB for those that save one after another.

The same with every viewer kept to 8 threads (4 cores), nearer to an ordinary PC:

| Viewer | JPEG 90 | PNG | TIFF |
|---|---|---|---|
| **Deneb 1.7.20** | **1.59** | **4.17** | **4.25** |
| XnView MP 1.12.3, many at once ¹ | 1.87 | 59.7 ² | 4.43 |
| nomacs 3.22.5 | 3.53 | 15.5 | 2.12 |
| IrfanView 4.76 | 5.00 | not measured | 12.5 |
| FastStone 8.5 | 6.91 | 21.6 | 15.2 |

Medians of 3 (XnView MP's PNG: one run). Here nomacs's uncompressed TIFFs are done sooner than Deneb's compressed ones, and XnView MP comes close with JPEG and TIFF. Deneb had `max-threads=8` set, the rest as it comes.

<details>
<summary>The files that came out</summary>

| Total, MB | JPEG 90 | PNG | TIFF | WebP 90 | JPEG XL 90 | JPH |
|---|---|---|---|---|---|---|
| **Deneb 1.7.20** | 80 | 356 | 364 | 57 | 51 | 255 |
| XnView MP 1.12.3 | 80 | 356 | 405 | 55 | 51 | – |
| nomacs 3.22.5 | 67 | 366 | 829 | 55 | 51 | – |
| IrfanView 4.76 | 72 | 366 | 401 | – | – | – |
| FastStone 8.5 | 72 | 511 | 401 | 56 | – | – |
| HoneyView 5.53 | 81 | 398 | – | 56 | – | – |

One photo of each was decoded again and compared with the original (`batchbench.py check`): PNG, TIFF and JPH hold the same pixels. JPEG: Deneb, HoneyView and XnView MP keep the full colour resolution (4:4:4) at quality 90, PSNR 45.9 dB; IrfanView, FastStone and nomacs halve it (4:2:0), 45.3 dB. With WebP and JPEG XL, Deneb uses a faster setting of the same encoders: 41.2 dB against 41.5–42.0 dB (WebP), 41.6 against 42.0 dB (JPEG XL). Its WebP files are 1–3% larger, its JPEG XL ones as large.

</details>

<details>
<summary>How it was measured</summary>

- **Time**: `tools/batchbench.py` works every viewer and watches the output folder from outside, the same for all: the time ends when the last file has its final size. It starts at the click on Convert or Save. IrfanView and nomacs were run by their command lines (`/convert`, `--batch`), so theirs starts at the launch and holds the program's start.
- **Settings**: quality 90 for JPEG, WebP and JPEG XL, set in XnView MP and IrfanView, where it comes at another value or is a command-line option; JPEG XL lossy in XnView MP, where it comes lossless; LZW for IrfanView's TIFF. The rest as each viewer comes, its own choice of speed against size included: XnView MP's PNG level is 9, the slowest. That is why the sizes are listed.
- **Test files**: made from the same CC0 photos as the JPEG set, on a SATA SSD, in Windows' file cache. The output went to the same drive.
- **Viewers**: portable copies with fresh settings; IrfanView the installed one with a settings folder of its own. JPEGView, qView, QuickView and Glide convert no folder of images and are left out.
- **Deneb**: *Save to* (`F9`) with all files of the folder selected, four at a time (Settings > Performance > Files saved at once), its normal setting. JPEG XL 90 uses the graphics card for one step, JPH the NVIDIA card (nvJPEG2000).

</details>

## Integrated GPU (1.6.11 and later)

The viewer comparisons on the laptop above ran Deneb 1.6.10, from before the integrated GPU work; the Xeon's CPUs have no integrated GPU. Since 1.6.11 an integrated GPU that shares the PC's memory (Intel UHD Graphics on the laptop) decodes too: its hardware JPEG engine takes baseline JPEGs, and it takes the last steps of JPEG XL images from 8 MP while the CPU decodes the rest ([Formats](formats.md)). It starts once the first image is on screen.

JPEG, the decode alone (`deneb-cli bench` on the i9-14900HX laptop, on AC power in the Best performance power mode, median of 5 after a first run; back to back / each after 1.5 s of rest):

| JPEG, 4:2:0 q92 | CPU strips | nvJPEG | Integrated GPU's JPEG engine |
|---|---|---|---|
| 12 MP | 17.4 / 20.6 ms | 17.3 / 23 ms | **12.1** / 18.8 ms |
| 24 MP | 32.7 / 34.2 | 31.7 / 35.6 | **21.9** / 34.5 |
| 45 MP | 61.3 / 64.1 | 58.2 / 139.3 | **40.5** / 62.6 |
| 100 MP | 103.8 / 105.7 | 131.8 / 143.8 | **75.6** / 124.1 |
| 179 MP | 162.5 / 166.2 | 215.9 / 231.8 | **132.5** / 181.9 |

JPEG XL, the decode alone (`deneb-cli bench` on the same laptop, on AC power, 32 threads, best run):

| JPEG XL | libjxl alone | With the integrated GPU |
|---|---|---|
| 8 MP, recompressed JPEG | 17.9 ms | 15.0 ms |
| 24 MP, recompressed JPEG | 38.1 | 30.5 |
| 45 MP, recompressed JPEG | 64.8 | 45.0 |
| 100 MP, recompressed JPEG | 117.0 | **79.7** |
| 8 MP, lossy | 27.1 | 25.3 |
| 24 MP, lossy | 54.8 | 49.2 |
| 45 MP, lossy | 94.4 | 76.3 |
| 100 MP, lossy | 190.8 | **145.4** |

JPEG XL in 1.7.19, on a smaller desktop: `deneb-cli bench` on an i5-10400 (6 cores, 12 threads, DDR4-2666) with UHD Graphics 630, the routes as the viewer picks them, best of 9 (from 148 MP best of 4; reading the file and Deneb's statistics included), one photo tiled to size. The last column is when the picture at 1/8 is ready, which the viewer shows meanwhile:

| JPEG XL | Deneb 1.7.13 | 1.7.19 | 1/8 picture |
|---|---|---|---|
| 24 MP, recompressed JPEG | 90 ms | **74** ms | — |
| 100 MP, recompressed JPEG | 354 | **250** | 39 ms |
| 400 MP, recompressed JPEG | 1566 | **1015** | 112 |
| 24 MP, lossy | 151 | **107** | — |
| 100 MP, lossy | 600 | **449** | 68 |
| 400 MP, lossy | 2270 | **1983** | 221 |

A recompressed JPEG is shared with the integrated GPU up to 1 gigapixel (134 MP before). A lossy image is shared on 4 CPU threads or fewer only: libjxl, faster since 1.7.13, is quicker alone on more (not measured again on the laptop above).

AVIF, Deneb 1.7.1: the CPU path converts the colours straight into the image in bands at once, and the integrated GPU's hardware AV1 decoder (Windows' AV1 Video Extension) takes 8-bit 4:2:0 stills of 2 MP and up. The decode alone (`deneb-cli bench` on the same laptop, on AC power, best of 8; fewer threads with `--threads`):

| AVIF, 8-bit 4:2:0 | Deneb 1.7.0 | CPU, 32 threads | CPU, 4 threads | Integrated GPU |
|---|---|---|---|---|
| 12 MP | 91 ms | 38.2 ms | 52.9 ms | **30.9** ms |
| 20 MP | 122 | 46.8 | 74.7 | **45.4** |
| 45 MP | 236 | 102.4 | 167.1 | **95.5** |
| 100 MP | 474 | **173.2** | 376.1 | 227.0 |
| 144 MP | — | **214.6** | 480.4 | 296.5 |

HEIC, Deneb 1.7.1: the CPU path takes libheif's YCbCr and converts it in bands at once, as AVIF's does, and the integrated GPU's hardware HEVC decoder (Windows' HEVC Video Extension) takes 8-bit 4:2:0 images of 2 MP and up, one picture or a grid of them. The decode alone (`deneb-cli bench` on the same laptop, on AC power, best of 10; fewer threads with `--threads`). The grids were written by Windows' own HEIF encoder (512-pixel tiles, as an iPhone writes them); the last file is a single 12 MP picture (made with Windows' HEVC encoder):

| HEIC, 8-bit 4:2:0 | CPU, 32 threads | CPU, 8 threads | CPU, 4 threads | Integrated GPU |
|---|---|---|---|---|
| 12 MP, 54 tiles | 39.4 ms | 70.1 ms | 122.9 ms | **36.7** ms |
| 20 MP, 84 tiles | 58.4 | 110.2 | 195.0 | **47.6** |
| 45 MP, 187 tiles | 99.7 | 207.4 | 352.3 | **91.0** |
| 100 MP, 384 tiles | **206.4** | 454.6 | 806.2 | 219.8 |
| 12 MP, one picture | 348.3 | 350.3 | 352.6 | **27.4** |

HTJ2K, Deneb 1.7.1: lossless HTJ2K of 1 or 3 components from 2 MP is shared with the integrated GPU where nvJPEG2000 is not up. OpenJPH decodes the code blocks on every thread straight into memory the GPU reads; the GPU inverts the wavelet and the colour transform as they come in. `deneb-cli bench` on the same laptop, on AC power, best of 8 (reading the file and Deneb's statistics included; the integrated GPU's buffers kept from the run before), fewer threads with `--threads`:

| HTJ2K, lossless | OpenJPH | nvJPEG2000 (RTX 4060) | With the integrated GPU | OpenJPH, 4 threads | With the integrated GPU, 4 threads |
|---|---|---|---|---|---|
| 67 MP gray 8-bit, 1 tile | 188.6 ms | 36.0 ms | **28.6** ms | 196.5 ms | 54.7 ms |
| 67 MP gray 8-bit, 4 tiles | 59.5 | 33.9 | **27.7** | 68.7 | 53.7 |
| 134 MP gray 12-bit, 8 tiles | 90.2 | 93.7 | **57.7** | 158.3 | 115.7 |
| 50 MP RGB 8-bit, 1 tile | 506.2 | 75.1 | **67.7** | 484.1 | 116.2 |
| 50 MP RGB 8-bit, 4 tiles | 179.5 | 73.0 | **57.4** | 200.3 | 114.5 |
| 96 MP RGB 8-bit, 1 tile | 913.9 | 137.8 | **117.4** | 954.4 | 211.5 |

OpenEXR, Deneb 1.7.2: a scanline image of half R, G, B (and A) or of one half channel, from 2 MP, is shared with the integrated GPU. tinyexr decodes the blocks on every thread and writes their halves straight into memory the GPU reads; the GPU turns each stripe of rows into floats as soon as its blocks are in, into memory the image keeps. `deneb-cli bench` on the same laptop, on AC power, best of 8 (reading the file included; the integrated GPU's buffers kept from the run before, `--igpu` forcing it), fewer threads with `--threads`:

| OpenEXR, half | tinyexr | With the integrated GPU | tinyexr, 4 threads | With the integrated GPU, 4 threads |
|---|---|---|---|---|
| 46 MP RGB, uncompressed | 185.5 ms | **94.6** ms | 291.0 ms | **223.4** ms |
| 46 MP RGB, RLE | 182.7 | **96.5** | 406.5 | **304.1** |
| 46 MP RGB, ZIPS (a row a block) | 182.3 | **87.1** | 408.5 | **309.8** |
| 46 MP RGB, ZIP | 121.4 | **110.3** ¹ | 411.2 | **310.6** |
| 46 MP RGB, PIZ | 156.0 | **146.8** ¹ | 532.7 | **430.4** |
| 6 MP RGBA, ZIP | 27.7 | **22.5** ¹ | 69.0 | **53.9** |
| 6 MP RGB, PIZ | 34.9 | **31.5** ¹ | 79.9 | **66.2** |
| 2 MP gray, ZIP | 7.8 | **6.6** ¹ | 12.7 | **9.7** |

¹ With the pixels' buffer kept from an earlier decode; on 20 threads or more (28 for PIZ) Deneb leaves these to tinyexr alone unless one is (below).

- **In the viewer** it gains less. The first image after launch is decoded before the integrated GPU starts, so the times on screen in the comparisons above stay as they are (a build with it came within -9% to +10% of 1.6.10 on the JPEG XL files). Jumping with End to a 45 MP JPEG in a folder of 60 (after 2.5 s of rest, 3 runs) took 120–128 ms from the key to the screen with the JPEG engine, 116–118 ms with nvJPEG and 116–129 ms on the CPU: on this laptop on AC power the three are alike, the integrated GPU clocking down when it rests (the right-hand numbers above). Stepped through every 120 ms, every image was shown from the cache, the JPEG engine, nvJPEG and the CPU reading ahead at the same time. The 100 MP lossy JPEG XL decoded in 174–178 ms in the viewer with the integrated GPU ready, against 205–213 ms with libjxl alone.
- **Pixels**: a recompressed JPEG XL comes out exactly as the original JPEG decodes with libjpeg-turbo. The JPEG engine differs from libjpeg-turbo by 3 levels at most (0.02 on average), a lossy JPEG XL from libjxl by 1 level in nearly all samples (in the 100 MP test file 3.2% of the samples differ, 0.004% by 3 to 5). Saving and copying decode the file again on the CPU.
- **AVIF**: on 32 threads the CPU path is 2.3 to 2.7 times as fast as 1.7.0, and faster than the integrated GPU from 100 MP; with 4 threads (the i9's fast cores standing in for a smaller CPU) the integrated GPU is 1.6 to 1.75 times as fast at every size. It takes little CPU time (under 16 ms for the decode of 100 MP), so the CPU and the integrated GPU decoding two 100 MP files at once hardly slow each other: 9.4 images a second against 5.5 on the CPU alone (6.8 against 2.6 with 4 threads). In the viewer the two take turns with the neighbours read ahead. Both give libavif's pixels.
- **HEIC**: on 32 threads the CPU path is 2.0 to 2.5 times as fast as 1.7.0 on the grids and 1.1 times on the single picture (the two run back to back), 1.7.0's colour conversion having been libheif's own, on one thread. The integrated GPU is about as fast as all 32 threads (7 to 23% faster up to 45 MP, 6% slower at 100 MP), 1.9 to 2.3 times as fast as 8 and 3.3 to 4.1 times as fast as 4. libde265 decodes a grid's tiles side by side but a single picture on one thread, whatever the CPU: there the integrated GPU is 13 times as fast. Its decoding runs in the GPU's video block; the CPU only hands it the pictures. Each picture is put in its place in the image once the next one is out: put in place at once, the GPU waits for each decode and the decoder for it, and 100 MP took 300 ms instead of 220. The two paths give the same pixels, bit for bit, on 25 test files (grids and single pictures, every irot and imir, odd sizes, BT.601, BT.709 and BT.2020 at full and limited range); matrices libyuv has no constants for (GBR, YCgCo) stay with libheif. Both differ from 1.7.0: the chroma is interpolated instead of repeated, and limited range is scaled exactly (libheif's 8-bit factors are about 0.4% off). That brings them closer to Windows' own decoder: a mean difference of 0.84 to 1.82 levels against 0.92 to 1.91 on the three grids compared.
- **HTJ2K**: with the integrated GPU it is 1.6 to 7.8 times as fast as OpenJPH alone on 32 threads and 1.3 to 4.5 times on 4, most where the file is one tile (OpenJPH gives each tile one thread). On this laptop it was also 1.1 to 1.6 times as fast as nvJPEG2000 on the RTX 4060, but it keeps every CPU thread busy with the code blocks where nvJPEG2000 leaves the CPU free, so nvJPEG2000 keeps the files when it is up. The first decode in a process takes about twice as long (58 to 226 ms above), its buffers still to be made; they are kept 15 s for the next. The pixels are OpenJPH's on all 33 of the 49 HTJ2K test files and DICOM frames compared that it took (the others, lossy or small ones among them, went to OpenJPH).
- **OpenEXR**: with the integrated GPU an uncompressed, RLE or one-row ZIP image decodes 1.9 to 2.1 times as fast as with tinyexr alone on 32 threads, 1.3 times on 4 and 1.25 to 1.35 on one; ZIP and PIZ 1.06 to 1.23 times on 32 threads and 1.2 to 1.3 on 4. The pixels' buffer the GPU writes becomes the image's, so a new one is usually made, and its memory is cleared before the GPU can write it: tens of ms for 46 MP, where tinyexr alone has its threads clear their pages as they write them. With a new buffer 46 MP of ZIP decoded in about 98 ms against 116–119 with tinyexr alone on 16 threads, but in 98–102 against 92–94 on 24; PIZ in 125 against 139–149 on 24, and alike on 32. So on 20 threads or more (28 for PIZ) Deneb leaves a ZIP or PIZ image to tinyexr alone unless a buffer is kept from an earlier decode; uncompressed, RLE and one-row ZIP images always go to the GPU. The first decode in a new process, its stripes' buffers to be made as well, took 135–159 ms for those three 46 MP files against 187–194 with tinyexr alone. The pixels are tinyexr's, bit for bit, on all 303 OpenEXR test files compared at 32, 3 and 1 threads (60 of them through the GPU, 21 damaged ones among these). A tinyexr bug turned up on the way: an uncompressed block's halves read as halves were read past the block's end when it was short; they are now checked as they are when read as floats.
- Not measured: the JPEG engine on battery, and PCs with a larger integrated GPU or fewer cores. How each piece was built and measured: [roadmap](dev/roadmap.md) (Korean).

## Performance (measured)

Measured on two PCs:

- **Xeon / RTX 3090**: 2 × Xeon E5-2698 v3 (2 × 16 cores, 32 threads, 2014), RTX 3090, Windows 10, 3840×2160 monitor at 30 Hz. The viewer comparisons up to 17 December 2026 were measured on it (on-screen JPEG times with Deneb 1.6.1), and the JPEG XL one of 30 December 2026 (Deneb 1.7.19).
- **i9-14900HX / RTX 4060**: Core i9-14900HX (8 P + 16 E cores, 32 threads, 2024), RTX 4060 Laptop GPU (the 3200×2000 60 Hz panel is driven by the Intel iGPU), 96 GB, Windows 11, on AC power with the Balanced power plan. Deneb 1.4.2 built from this repository, measured in December 2026; the viewer comparisons above (Deneb 1.6.10) on 18 December 2026.

– means the file was not measured on that PC: the Luciora frames of 1204×32843 are only on the Xeon; the 16384×4096 inspection frame is a real frame only on the i9-14900HX / RTX 4060 PC.

Time to first frame (process created → image painted in the window; i9-14900HX / RTX 4060: median of 7 from `Deneb.exe --log`, each file alone in its folder):

| File | Xeon / RTX 3090 | i9-14900HX / RTX 4060 | Notes |
|---|---|---|---|
| `.jph` 16384×8192 12-bit, 8 tiles, 145 MB | 160–210 ms | 42 ms | 1/8 preview; full resolution at ~430 ms on the Xeon, decoded at 133 ms on the i9-14900HX / RTX 4060 |
| Luciora frame `.jph` 1204×32843 8-bit, 9 tiles | 120 ms | – | 1/32 preview |
| Luciora frame `.bmp.gz` 1204×32843 (151 gzip members) | 156 ms | – | parallel inflate 15 ms + BMP 9 ms |
| Inspection frame `.jph` 16384×4096 8-bit, 4 tiles | – | 28 ms | 1/8 preview; full resolution decoded at 84 ms |
| `.jpg` 1920×1080 | 135 ms | 22 ms | |

JPEG open to **image actually on screen** (`tools/viewbench.py`: screen capture detects a colour marker in the image centre; medians. Xeon: Deneb 1.6.1, 30 Hz monitor, so ±33 ms, 9 runs per file. i9-14900HX / RTX 4060: Deneb 1.4.2, 60 Hz panel, so ±17 ms, 9 runs per file):

| File | Xeon / RTX 3090 | i9-14900HX / RTX 4060 | Notes |
|---|---|---|---|
| 1920×1080 (2 MP) | 150 ms | 53 ms | |
| 6000×3375 (20 MP) | 221 ms | 84 ms | 4:4:4: 284 / 114 ms |
| 8256×5504 (45 MP) | 313 ms | 126 ms | |
| 8256×5504 (45 MP) progressive | 409 ms | 122 ms | 1/8 preview; full resolution about 0.9 s later on the Xeon |

JPEG XL, measured the same way (to the whole picture; Xeon: Deneb 1.7.19, 5 runs per file):

| File | Xeon / RTX 3090 | i9-14900HX / RTX 4060 |
|---|---|---|
| 2 MP | 179 ms | 63 ms |
| 20 MP | 278 ms | 117 ms |
| 45 MP | 386 ms | 202 ms |
| 100 MP | 574 ms (1/8 picture 252 ms) | 371 ms |
| 20 MP lossless | 317 ms | 307 ms |
| 100 MP lossless | 712 ms | 1241 ms |

Decoding only (warm, `deneb-cli bench`, best run):

| File | PC | OpenJPH, 1 thread | OpenJPH, tile-parallel | nvJPEG2000 |
|---|---|---|---|---|
| 16384×8192 12-bit JPH (8 tiles) | Xeon / RTX 3090 | – | 244 ms | 143 ms |
| | i9-14900HX / RTX 4060 | 575 ms | 118 ms | 99 ms |
| 16384×4096 8-bit JPH (4 tiles) | Xeon / RTX 3090 | 563 ms | 208 ms | 40 ms |
| | i9-14900HX / RTX 4060 | 247 ms | 73 ms | 39 ms |
| 1204×32843 8-bit JPH (9 tiles) | Xeon / RTX 3090 | 268 ms | 58 ms | 28 ms |

On the i9-14900HX / RTX 4060 the 16384×8192 image is `tools/make_demo.py`'s wafer and the 16384×4096 one `tools/corpus.py`'s synthetic frame, both written by `deneb-mkjph`; a real 16384×4096 inspection frame took 230 / 74 / 39 ms. "1 thread" there is `deneb-cli` pinned to one P-core. On the i9-14900HX / RTX 4060, tile-parallel OpenJPH comes within 1.2–1.9× of nvJPEG2000, where it was 1.7–5× slower on the Xeon.

JPEG on the GPU (nvJPEG, GPU-assisted Huffman decoding) against the CPU's strips (libjpeg-turbo), in the viewer: the
image opened with End in a folder, not read ahead (i9-14900HX / RTX 4060 Laptop, Deneb 1.5.17, the decode alone):

| JPEG (4:2:0, q92) | CPU strips | nvJPEG |
|---|---|---|
| 6 MP | 17 ms | 18 ms (stays on the CPU) |
| 12 MP | 34 ms | 27 ms |
| 24 MP | 65 ms | 50 ms |
| 24 MP progressive | 273 ms | 113 ms |
| 48 MP | 120 ms | 92 ms |
| 100 MP | 251 ms | 184 ms |
| 300 MP (20470×14881) | 700 ms | 517 ms |

nvJPEG's hardware JPEG engine is not on the RTX 4060; the Huffman decoding runs on the CPU, one thread per image,
and the rest on the GPU. The decode takes about 11 bytes of video memory a pixel at 4:2:0 and 16 at 4:4:4 (300 MP
3.4 GB, 522 MP 5.8 GB), so a gigapixel JPEG (11 GB and more) stays with the CPU's strips.

A baseline JPEG with restart markers stays on the CPU at every size: each core decodes its own strip from a marker,
with nothing to repeat. Restart markers alone, the same files (the decode alone; nvJPEG measured outside the viewer):

| JPEG with restart markers | CPU, 32 threads | CPU, 8 threads | CPU, 4 cores | nvJPEG |
|---|---|---|---|---|
| 24 MP, 4:2:0 | 11 ms | 29 ms | 41 ms | 40 ms |
| 100 MP, 4:2:0 | 45 ms | 114 ms | 164 ms | 176 ms |
| 256 MP, 4:4:4 (saved by Deneb) | 88 ms | 235 ms | 326 ms | 511 ms |
| 393 MP, 4:4:4 (saved by Deneb) | 121 ms | 325 ms | 448 ms | 719 ms |

"8 threads" and "4 cores" are `deneb-cli` held to 4 P-cores with and without their second threads.

A JPEG without restart markers is cut into strips that each decode again the Huffman data of the rows above them, and
the strips are sized for cores of one speed. Deneb starts from one strip per physical core of the fastest kind (12 at
most) and learns from there (below): on a hybrid CPU the P-cores, not their second threads or the E-cores, where a
strip would hold up the rest. It used to take every thread but one, up to 12. Measured with `deneb-cli bench --cpu` on
the i9-14900HX (on AC power), held by affinity to the cores of smaller CPUs; camera-sized JPEGs, q95 4:2:2 at 4 bits a
pixel, the decode alone:

| CPU (held to) | 45 MP: strips, before → now | CPU time per decode | 24 MP |
|---|---|---|---|
| 8 P + 16 E cores (the whole i9-14900HX) | 131 ms (12) → 111 ms (8) | 1.46 → 0.99 s | 69 → 59 ms |
| 6 P + 8 E | 136 ms (12) → 111 ms (6) | 1.51 → 0.76 s | 72 → 58 ms |
| 2 P + 8 E | 153 ms (11) → 131 ms (2) | 1.48 → 0.43 s | 86 → 68 ms |
| 4 cores with their second threads | 167 ms (7) → 118 ms (4) | 0.98 → 0.59 s | 90 → 64 ms |

On 2 P + 8 E, 3, 4 and 6 strips took 137, 137 and 140 ms: the E-cores' strips finish last.

The CPU time is what a laptop on battery pays in clock speed: its cores share a lower power limit, so fewer strips are
best there, and how many depends on the Windows power mode. 45 MP on the whole i9-14900HX, unplugged (the decode alone,
median of 10):

| Power mode, on battery | Best | 4 strips | 8 strips | 12 strips |
|---|---|---|---|---|
| Best power efficiency | 4 (3 as fast) | 170 ms | 201 ms | 223 ms |
| Balanced | 4 (5 as fast) | 118 ms | 131 ms | 155 ms |
| Best performance | 5 | 117 ms (5: 114) | 124 ms | 150 ms |

Those limits are set by the laptop's maker and the power mode, and no specification gives them, so the viewer learns the
count for each power state (on AC or battery, and the power mode): a state not seen yet starts at the count above, on
battery at half of it. Some decodes try the counts next to the best one (best ± a quarter of it), each weighed against
the decodes just before and after it, so a CPU warming up or another program's load falls on both; with four such pairs
for each neighbour, a smaller count takes over when it is at most 1% slower (less CPU time; steps down add up to 1% at
most) and a larger one when it is 3% faster. Then the state is settled, and one decode in eight tries a neighbour. Only
decodes that ran alone count (not while the next image is read ahead: the rest of the process takes under a sixth of
their CPU cycles). What it learned is kept in `Deneb.ini` (`[Tuning]`, [keys](keys.md)) for this CPU.
`deneb-cli tune <file.jpg>...` runs the same learning and prints each decode; `DENEB_JPEG_THREADS` still fixes the count.
On the same PC on AC, over the 45 and 24 MP files, it settled at 5 or 6 for the whole CPU (5 to 8 within 1.5%), 6 held to
6 P + 8 E (fastest: 6), 2 held to 2 P + 8 E (2) and 4 or, in another run, 3 held to 4 cores with their second threads
(4: 118 ms, 3: 122 ms). Unplugged, in Balanced, it settled at 4 for the whole CPU (4 and 5 equally fast, 117 ms; 8
strips 131 ms), went from 3 to 4 held to 6 P + 8 E (fastest: 4) and kept 2 held to 2 P + 8 E (2). In Best performance
it kept 4, where 5 is 2% faster on the 45 MP file (115 against 117 ms; 8 strips 125 ms): its trials, on the 24 MP
file, found 5 no faster.

Fast browsing on the Xeon (real 40 MP frames as `.bmp.gz`/`.jph` plus 67 MP frames, 27 PageDowns at 40 ms intervals): 20 cache
hits shown instantly, the other 7 on screen 23–32 ms after the key; 1.4 GB working set, within the cache budget.

Lossless JPEG crop (`deneb-cli jpegcrop`, the crop alone, the file already read; i9-14900HX / RTX 4060, Deneb 1.5.9): 38000×27000 out of the 39029×27727 (1082 MP) Carina JPEG, 1 GB written. TurboJPEG's transform on one thread took 27.0 s; Deneb's own crop on 32 threads takes 2.5 s, the same pixels (checked against TurboJPEG's crop with Deneb's decoder and with Windows' own). Save as in the viewer, reading and writing the gigabyte included, takes 3.0 s.
