# Deneb

**English** | [한국어](README.ko.md)

**A fast GPU image viewer for Windows**, built for machine-vision and inspection images. It opens HTJ2K (`.jph`), the
format most viewers cannot show, along with many other modern and less common formats.

Deneb is about one thing above all: double-click a file and see it immediately. A 16384×8192 12-bit HTJ2K image
(145 MB) is on screen about **0.2 s** after launch, and so is a 20 MP JPEG: the fastest of the viewers compared ([comparison](#compared-with-other-viewers-jpeg)).
A 1.3-gigapixel JPEG takes **2.3 s**, where the other viewers take 17 s or more ([comparison](#compared-with-other-viewers-13-gigapixel-jpeg)).

![Zoom from the full 16K image down to the pixel values](docs/images/zoom.webp)

![Brightness/contrast (B) and colour balance (N) adjusted live with the mouse](docs/images/adjust.webp)

- Windows 10/11 x64, a single executable (codecs statically linked) plus a few delay-loaded DLLs
- Direct3D 11 display with a pixel shader; Direct2D/DirectWrite overlay
- GPU HTJ2K/JPEG 2000 decoding with NVIDIA nvJPEG2000; tile-parallel CPU decoding (OpenJPH) when no GPU is available
- Brightness / contrast (`B` held + mouse) and colour balance — saturation / temperature (`N` held + mouse), computed on the GPU and kept apart from the pixels until saved; AVX2 + multi-threaded CPU fallbacks when no GPU is used
- Explorer thumbnails for `.jph`, `.jp2`, `.jxl`, `.exr`, `.qoi`, `*.bmp.gz`, …

## Download

**[Releases](https://github.com/embistel/Deneb/releases)** → `DenebSetup-<version>.exe` (installer) or `Deneb-<version>-portable.zip`.

## Compared with other viewers (JPEG)

Time from launching each viewer on a JPEG to the **image being visible on screen**, on the same PC (median, lower is better).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/bench-jpeg-dark.svg">
  <img src="docs/images/bench-jpeg-light.svg" alt="JPEG open time: Deneb 1.2.0 takes 182 ms for 2 MP, 209 ms for 20 MP and 317 ms for 45 MP, the fastest of the viewers compared" width="100%">
</picture>

<details>
<summary>All results (8 files, ms)</summary>

| Viewer | 2 MP | 12 MP | 20 MP | 45 MP | 45 MP progressive | 20 MP 4:4:4 | 20 MP EXIF rotated | 45 MP EXIF thumbnail |
|---|---|---|---|---|---|---|---|---|
| **Deneb 1.2.0** | **182** | **210** | **209** | **317** | **409** | **275** | **279** | **319** |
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
| *Deneb 1.4.2 on i9-14900HX / RTX 4060 (reference)* | *53* | *69* | *84* | *126* | *122* | *114* | *96* | *132* |

</details>

- **Method**: `tools/viewbench` launches the viewer and captures the screen itself with DXGI Desktop Duplication. It times the first frame showing a colour marker placed in the middle of the photo, so window position, size and zoom don't matter.
- **Setup**: Xeon E5-2698 v3, RTX 3090, Windows 10, 3840×2160 monitor at 30 Hz (±33 ms per value). Files were in the disk cache. Every viewer ran with default settings and was started fresh for each run (Glide: see below).
- **Reference row**: Deneb 1.4.2 on a newer PC, a Core i9-14900HX with an RTX 4060 Laptop GPU and a 3200×2000 60 Hz panel (Windows 11, December 2026, 9 runs per file, ±17 ms). The other viewers were not measured on it, so it is not part of the comparison; it shows what the same test gives on current hardware (see *Performance*).
- **First visible frame** counts. Viewers that show an EXIF thumbnail or a low-resolution preview first are timed at that point; Deneb also shows a 1/8 preview first for progressive JPEGs.
- Other viewers ran 8–9 times each; Deneb 1.2.0 ran 3 times in a separate session. Deneb 1.1.0, measured in both sessions, was about 10% slower in the later one, so if anything the comparison favours the other viewers.
- IrfanView 4.76 (64-bit) was added later and ran 5 times. JPEGView, measured again in that session, came within -16% to +8% of the table values.
- QuickView 6.59.2.1 ran 5 times in another later session. JPEGView, measured again there, came within -15% to +15% of the table values.
- Glide 5.2.9 ran 5 times in yet another session. JPEGView, measured again there, came within -14% to -1% of the table values. **Glide 5.2.9** is a fresh start each time with Speed Boost off; **Glide (Speed Boost)** is Glide's default, where a Glide process left running in the background opens the file. Glide stops opening a file if it is terminated while decoding it (crash protection), so unlike the other viewers it was closed with WM_CLOSE after each run. Deneb, measured in the same session, was 2.1–3.2× faster than Glide even with Speed Boost.
- The test photos are made from three CC0 photos from Wikimedia Commons (`tools/make_benchset.py`). The Windows Photos app is left out: started from a script, it brings up the app chooser.

## Compared with other viewers (JPEG XL)

All of them decode JPEG XL on the CPU with libjxl (Glide uses libjxl 0.13). Time from launch to the image being visible on screen (median, ms, lower is better).

| Viewer | 2 MP | 20 MP | 45 MP | 100 MP | 20 MP lossless | 100 MP lossless |
|---|---|---|---|---|---|---|
| **Deneb 1.2.0** | **174** | **284** | **430** | **666** | **545** | **1766** |
| Glide (Speed Boost) | 598 | 712 | 942 | 1577 | 885 | 2338 |
| QuickView 6.59 | 1215 | 1286 | 1527 | 1922 | 1320 | 3500 |
| qView 7.1 | 1388 | 1687 | 1919 | 2553 | 2037 | 5204 |
| Glide 5.2.9 | 2436 | 2438 | 2169 | 2283 | 2241 | 3110 |
| *Deneb 1.4.2 on i9-14900HX / RTX 4060 (reference)* | *63* | *117* | *202* | *371* | *307* | *1241* |

Memory with the 100 MP file open (MB):

| Viewer | Lossy: peak RAM | Lossy: RAM once shown | Lossy: GPU | Lossless: peak RAM | Lossless: RAM once shown | Lossless: GPU |
|---|---|---|---|---|---|---|
| **Deneb 1.2.0** | 858 | 858 | 414 | 1661 | 858 | 406 |
| QuickView 6.59 | 1132 | 508 | 207 | 2102 | 588 | 161 |
| qView 7.1 | 3006 | 830 | – | 4132 | 931 | – |
| Glide 5.2.9 | 1774 | 593 | 67 | 1945 | 581 | 67 |

- **Test files**: 2/20/45/100 MP JXL made from the same CC0 photos as the JPEG set. The 100 MP image (12288×8192) is four photos joined at native resolution. Lossy files use libjxl distance 1.0 at the default effort (the same as cjxl's defaults); the lossless set is a 20 MP and a 100 MP file (`tools/make_jxlset.py`). Each file sits in its own folder, so no viewer can prefetch a neighbour during the measurement.
- **Time**: measured with `tools/viewbench`, as for JPEG, in two sessions (Deneb + qView, Deneb + QuickView), 5 runs each. Deneb's values are the median of its 10 runs across both. Glide ran 5 times in two more sessions (fresh start, Speed Boost), each with Deneb. Deneb came within -10% to +21% of the table values there; comparing values from the same session, Deneb was 1.7–12× faster than a freshly started Glide and 1.5–2.8× faster than Glide with Speed Boost.
- **Memory** (`tools/viewmem.py`, median of 3): peak RAM is the process's peak committed memory (private bytes); RAM once shown is sampled after the image is up (8–12 s after launch); GPU is dedicated GPU memory from the Windows performance counters. qView draws with the CPU and had no GPU memory counters. Glide was measured from a fresh start.
- **Reference row**: Deneb 1.4.2 on the Core i9-14900HX PC described for JPEG above, 9 runs per file. The other viewers were not measured on it, so it is not part of the comparison.
- QuickView and qView take 1.2–1.4 s even at 2 MP, and Glide 2.4 s, mostly program start-up. Deneb keeps the full-resolution image in RAM for pixel-value inspection as well as on the GPU, so once the image is shown it uses more memory than QuickView and Glide.

## Compared with other viewers (1.3-gigapixel JPEG)

The NASA Roman Carina Nebula mosaic: one 45680×28406 JPEG of 1.3 gigapixels (1.3 GB). Time from launch to the image being visible on screen, and memory with it open (median of 3, lower is better).

| Viewer | On screen (s) | Peak RAM (MB) | GPU (MB) |
|---|---|---|---|
| **Deneb 1.4.0** | **2.3** | 6226 | **48** |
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

- **Test file**: the mosaic with `tools/viewbench`'s colour marker drawn in the middle, encoded again as the original is: its quantisation tables, 4:4:4, a restart marker every MCU row, ICC and EXIF kept (1.28 GB).
- **Time**: measured with `tools/viewbench`, as for JPEG; every viewer was started fresh (Glide without Speed Boost). The other viewers and Deneb 1.3.1 ran 3 times in one session, Deneb 1.4.0 3 times in a later one (2.50, 2.34, 2.32 s). A development build with 1.4.0's decoding and tile streaming took 2.30 s in the first session and 2.34 s when measured again later, so the sessions compare.
- **Memory**: read a few seconds after the image is up. Peak RAM is the process's peak committed memory (private bytes), GPU its dedicated GPU memory from the Windows performance counters; – means none was counted.
- Deneb decodes the whole image into RAM (5.2 GB of pixels), so every part of it can be shown at 100% and its pixel values read at once, and keeps only the tiles on screen in video memory (see *Huge images* below). Viewers that stay under 600 MB cannot hold the full-resolution image in their own memory; how they zoom in was not measured.
- ImageGlass showed the image after 1.7 s in one run (21.7 and 27.0 s in the others). JPEGView, XnView MP and nomacs showed no image within 120 s.

## Features

| | |
|---|---|
| Instant first frame | Decoding starts as soon as the process starts, and the first frame is drawn with GDI; the window appears without the open animation. Direct3D and CUDA start up in the background (NVIDIA driver start-up takes 0.5–0.7 s), and Deneb switches to GPU rendering as soon as they are ready. |
| Large JPEG | Baseline JPEGs of 2 MP and more are **decoded in parallel** in up to 12 strips (45 MP: 345 → 126 ms), bit-exact with a one-pass decode. When restart markers (DRI) fall on MCU-row boundaries, the strips are cut at the markers and spread over every core, and no strip re-reads the data above it: the 1.3-gigapixel NASA Carina mosaic decodes in 1.2 s instead of 15 s, a 45 MP photo with a restart every row in 39 ms instead of 124 ms. Progressive JPEGs first show a 1/8 preview made from their DC scans. |
| JPEG 2000 preview | Large JPH/JP2 files are first decoded at reduced resolution (1/8 …), which looks identical at fit-to-window zoom; the full resolution replaces it when ready. |
| Huge images | An image whose textures would take more than the video memory budget (128 MB by default: about 24 MP at 8 bits) is **streamed in tiles**. Only the coarse levels of a reduced pyramid (box-filtered, up to a quarter of the budget) stay on the GPU; the 1024×1024 tiles of the level the zoom needs are uploaded while they are on screen, nearest the centre first, with the coarser picture shown until they arrive, and dropped, least recently used first, beyond the budget. Below 50% zoom every level is a box-filtered average, so nearest-neighbour there samples the averaged level. Full screen at 2560×1440 with the NASA Roman Carina Nebula mosaic (45680×28406, 1.3 gigapixels), Deneb as a whole uses 83 MB of video memory when it opens at fit-to-window and at most about 220 MB while zooming from 800% down to fit and panning (tiles already seen stay cached up to the budget), instead of 5 GB; the upload after decoding takes 0.5 s instead of 2.8 s. The budget is `vram-budget` (MB) in `Deneb.ini`. |
| GPU codec | HTJ2K/JPEG 2000 on the GPU with **nvJPEG2000** once it is warm (16384×4096 8-bit in ~40 ms). Before that, or without an NVIDIA GPU, **tile-parallel OpenJPH** on the CPU. Both are bit-exact. While other programs (an AI job, a game) keep the GPU at 70% or more, decoding goes to whichever of CPU and GPU is less busy (checked every 0.5 s, Deneb's own use left out). With the codec on, a saved `.jph` is encoded by nvJPEG2000 as well; otherwise OpenJPH writes it (same pixels). Turning off Config > GPU codec keeps both on the CPU; started with it off, Deneb never starts CUDA. The display always stays on the GPU. |
| Fast browsing | PageDown/PageUp (also →/←, Space/Backspace) move through the folder. The next 3 images in the direction of travel and the previous one are decoded and uploaded to the GPU ahead of time (LRU within a memory budget). A JPEG or PNG whose pixels would take over a quarter of that budget (about 800 MP with 32 GB of RAM or more, 400 MP with 16 GB) is not decoded ahead but when it is shown: opening the 1.3-gigapixel Carina mosaic beside another one peaks at 6.2 GB of memory instead of 11.7 GB. |
| Zoom | Mouse wheel zooms at the cursor. Below 100% the image is resampled with **Catmull-Rom** by default (Mitchell-Netravali, Lanczos, linear or nearest-neighbour in Config; `S` switches to nearest-neighbour and back); from 100% up it is **nearest-neighbour** while the pixel grid is on; with the grid off (`G`) zooming in is interpolated with the same filter. Keys 1–8 = 100% … 12800%. |
| Pixel values | From a certain zoom on, the pixel grid and the values appear inside each pixel, drawn by the shader (fast regardless of how many are visible). 8-bit: `000`; 12-bit and up: `000` (upper digits) over `.00` (last two digits); colour: three rows R/G/B. Leading zeros are dimmed. |
| Channels | `C` cycles RGB → R → G → B → A. An isolated channel is shown as gray and its values are shown in the grid. |
| Bit depth | 12/16-bit samples are kept as they are. Display uses the real bit depth (`L` for auto min–max levels). |
| HDR | PQ and HLG (BT.2020) AVIF, HEIF, JPEG XL and PNG files are shown according to their colour tags (CICP). On an SDR monitor they are tone-mapped (BT.2390); on a monitor with Windows HDR on, Deneb switches to an FP16 scRGB swap chain and uses the monitor's full brightness. `L` (auto levels) shows the raw signal. SDR images take the same path as before. |
| .gz / .zst | `name.bmp.gz`, `name.jph.gz`, … are decompressed on the fly. Multi-member gzip (as written by Luciora) is inflated member-parallel (2.1 s in Python → 18 ms). |
| ROI | Right-drag (or Shift+drag) to select → `Ctrl+C` copies it to the clipboard (the bitmap as shown + a **16-bit PNG with the original values**), `Ctrl+X` crops the view, `Ctrl+S` saves PNG/TIFF/**JPH (lossless HTJ2K)**, and a JPEG also as JPEG (below). |
| Metadata on save | PNG and TIFF keep the source's **ICC profile** (from JPEG, PNG, TIFF, WebP, AVIF, HEIF, JPEG XL and JPEG 2000 files) when it fits the pixels: a CMYK JPEG's profile, or an RGB profile on an image Deneb found to be gray, is left out. PNG also keeps the **CICP colour** of AVIF/HEIF/JPEG XL/PNG files (`cICP`: HDR PQ/HLG, BT.2020, Display P3, sRGB), so a saved HDR crop opens as HDR again; the 10/12-bit samples of such a tagged image are then scaled to the full 16 bits, as the PNG and CICP specifications read samples (untagged 10–16-bit data keep their values, with `sBIT`, as before). PNG gets the **EXIF** of JPEG, PNG, WebP, AVIF and HEIF files with orientation 1 (the pixels are saved as shown), the pixel dimensions of what was saved, and no thumbnail. The PNG `Ctrl+C` puts on the clipboard carries the same, without the EXIF. Not carried: XMP; CICP in TIFF and JPH (TIFF has no standard place for it, and JPH keeps its sRGB/gray colour box); the metadata of `.gz`/`.zst` files (never decompressed again for this). It is read from the file's headers when saving, never while opening. |
| Lossless JPEG crop | For a JPEG, `Ctrl+S` offers (and selects) **JPEG - lossless crop**: the DCT blocks of the region are copied into a new JPEG (TurboJPEG's transform, as `jpegtran -crop`), never decoded and compressed again. The crop has the source's own coefficients, so it shows the same pixels (with chroma subsampling, the outermost 1–2 px rows and columns can differ slightly: the colour upsampling there no longer sees the pixels outside). EXIF, ICC, XMP and comments are kept but the Multi-Picture Format index of the images a phone appends after the JPEG (an HDR gain map, a depth map), which are not in the crop; the EXIF thumbnail of the whole image is dropped and the pixel dimensions are updated; the orientation tag stays, so the crop shows as the region did. JPEG blocks are 8 or 16 px, so the crop's stored top and left edges move out to that grid; the toast gives the region saved. Progressive, arithmetic-coded and 12-bit files stay so, and restart markers are kept. Saving over the open file goes through a temporary file and reloads it. Tone and colour adjustments cannot go into the blocks: an adjusted JPEG, and a lossless (SOF3) JPEG, is saved as PNG/TIFF/JPH. |
| Tone & colour | Hold `B` + mouse for brightness (up/down) and contrast (left/right), or `N` + mouse for colour temperature (up warm / down cool) and saturation (right vivid / left to B&W), both −100…+100, live with no dialog. With a ROI it adjusts that region (up to 16 per image, outlined while adjusting), without one the whole image. The pixels stay untouched: values are kept per file for the session and applied by the image shader, so zooming and pixel values are unaffected (`B` and `N` preserve each other's values). `Ctrl+Z` / `Ctrl+Y` undo / redo, `Ctrl+R` clears everything (undoable). Save and copy bake the values in with a compute shader (or an AVX2 + multi-threaded CPU fallback, bit-identical); a saved `.jph` is then encoded by nvJPEG2000 **straight from the GPU buffers**, without a host round-trip. Saving over the open file reloads it so nothing is applied twice. |
| Explorer thumbnails | `DenebThumb.dll` (IThumbnailProvider) adds thumbnails for formats Windows cannot preview. JPEG 2000 thumbnails use a reduced-resolution decode; `.gz` files are checked before they are inflated, so non-image archives are skipped quickly. |

<table>
<tr><td><img src="docs/images/overview.png" alt="16K 12-bit HTJ2K image with the info panel"></td>
<td><img src="docs/images/values-12bit.png" alt="12-bit pixel values in the grid"></td></tr>
<tr><td><img src="docs/images/values-rgb.png" alt="RGB pixel values"></td>
<td><img src="docs/images/roi.png" alt="ROI selection"></td></tr>
</table>

![Explorer thumbnails for .bmp.gz, .exr, .jxl, .qoi and .jph](docs/images/explorer-thumbnails.png)

## Formats

| Format | Extensions | Decoder |
|---|---|---|
| HTJ2K / JPEG 2000 Part 15 | `.jph` `.jhc` `.j2c` | nvJPEG2000 (GPU) / OpenJPH (CPU, tile-parallel) |
| JPEG 2000 | `.jp2` `.j2k` `.jpc` `.jpx` `.jpf` | nvJPEG2000 / OpenJPEG |
| JPEG XL | `.jxl` | libjxl |
| AVIF | `.avif` `.avifs` | libavif + dav1d |
| HEIC / HEIF | `.heic` `.heif` `.hif` | libheif + libde265 (DLL) |
| WebP | `.webp` | libwebp |
| JPEG (8/12-bit, lossless) | `.jpg` `.jpeg` `.jfif` | libjpeg-turbo (EXIF orientation applied, large files decoded in parallel strips) |
| JPEG-LS | `.jls` | CharLS |
| PNG / APNG | `.png` | libspng (16-bit, sBIT); APNG frames composited by Deneb |
| TIFF / BigTIFF | `.tif` `.tiff` | libtiff (compressed strips/tiles decoded in parallel) |
| OpenEXR | `.exr` | tinyexr |
| QOI | `.qoi` | built in |
| PNM / PAM / PFM | `.pgm` `.ppm` `.pbm` `.pnm` `.pam` `.pfm` | built in (16-bit, float) |
| BMP | `.bmp` `.dib` | built in (gray palettes stay gray) |
| GIF | `.gif` | built in |
| TGA, PSD, HDR | | stb_image |
| JPEG XR, DDS, ICO, camera RAW, … | `.jxr` `.wdp` `.dds` `.dng` `.cr2` … | Windows Imaging Component |
| gzip / zstd wrapped | `*.gz` `*.zst` | libdeflate (parallel) / zstd |

Formats are detected from the file signature, not the extension.

Animated GIF, APNG, WebP, JPEG XL and AVIF play. Frame 1 opens exactly like a still image (same decode, same
prefetch, same thumbnail); once it is on screen, a background thread decodes the following frames. When the first
loop fits the memory budget (a quarter of the free physical memory, at most 1.5 GB), every frame is kept and later
loops play without decoding (1080p, 60 frames: about 475 MB; 4K, 30 frames: about 950 MB; freed as soon as you move
to another file). Longer animations are decoded a few frames ahead on every loop. Animated WebP frames are decoded
several at a time.

## Keyboard and mouse

| Key | Action |
|---|---|
| PageDown / → / Space | Next image |
| PageUp / ← / Backspace | Previous image |
| Home / End | First / last |
| Wheel / Ctrl+Wheel / Shift+Wheel | Zoom (step: Config > Wheel zoom) / fine zoom / previous-next |
| Middle click | 100% ↔ fit |
| Left drag | Pan |
| Right drag, Shift+drag | Select ROI (`Ctrl+A` all) |
| F / 0 / 1…8 / + − | Fit / reset zoom (as opened, at most 100%) / 100%…12800% / zoom in-out |
| C, Shift+C / Ctrl+0…4 | Cycle channels / composite·R·G·B·A |
| L | Levels: full bit depth ↔ auto (min–max) |
| G / V / S | Pixel grid (off: zooming in is smooth too) / pixel values / zoom filter: smooth ↔ nearest-neighbour |
| P / . / , | Animation: pause·play / next frame / previous frame |
| Ctrl+C / Ctrl+X / Ctrl+Z / Ctrl+S | Copy ROI / crop / undo (crop or adjustment) / save. Copy and save include tone and colour adjustments |
| B (held) + mouse | Brightness (up/down) and contrast (left/right): of the ROI when there is one, else of the image. A thin white square about half the window size stands in the middle with the cursor at its centre: the ruler along its bottom edge is the contrast, the one along its left edge the brightness, and the values sit at the cursor. Release `B` to keep them; Esc while held cancels the movement |
| N (held) + mouse | Colour balance — colour temperature (up warm / down cool) and saturation (right vivid / left desaturated to B&W), using the same square and rulers (`T` left, `S` bottom; RGB images). Release `N` to keep; Esc while held cancels |
| Ctrl+Y / Ctrl+R | Redo / clear every tone and colour adjustment of the image |
| Ctrl+Shift+C | Copy file path |
| Ctrl+O, drop a file / F5 | Open / reload |
| Delete | Move the file to the Recycle Bin and show the next one. Asks first; tick "Don't ask me again" to stop asking (Config > Ask before deleting turns it back on). |
| I / Tab / F1 | Info panel / status panel at the bottom (remembered) / help |
| F11, Enter, double-click | Full screen |
| Esc | Clear ROI → leave full screen → quit |
| Alt+Space, title-bar icon | Window menu: View (fit, reset zoom, 100%, full screen), Config (zoom filter, wheel zoom step, pixel grid, pixel values, info panel, status panel, background, GPU codec, ask before deleting), help, About. Every item shows its key, and the keys can be changed (see Customizing keys below). |

The wheel zoom step is the zoom levels (100, 150, 200, 300% …) by default; ×2, ×1.25 or ×1.1 per notch can be chosen instead, or any factor from 1.01 to 4 written as `wheel-zoom` in `Deneb.ini`. Precision touchpad scrolling and pinching zoom smoothly, in proportion, at the same rate. Ctrl+wheel is always ×1.1.

Settings changed in Config, or with the same keys, are saved at once in `%APPDATA%\Deneb\Deneb.ini`; a `Deneb.ini` next to `Deneb.exe` is used instead when there is one (portable use). Zoom, channel, levels and ROI are not saved. `vram-budget` (16–65536 MB, default 128) is only set in `Deneb.ini`: the video memory one image may keep before it is streamed in tiles (the tiles on screen are always kept). `max-threads` (1–1024, default `auto`) is too: the most CPU threads Deneb decodes on at once, its own and those of the codec libraries; `auto` leaves one hardware thread free for other programs (31 of 32).

### Customizing keys

Every key in the window menu, and the other keys too, can be changed in **`deneb_keys.ini`**. It is created on the first launch next to `Deneb.ini`: `%APPDATA%\Deneb\deneb_keys.ini`, or next to `Deneb.exe` when `Deneb.ini` or `deneb_keys.ini` is there (portable use). Open it in Notepad, edit, and restart Deneb. Delete the file to get the defaults back; a line you delete is added again with its default key.

```ini
[View]
Fit to window=F
Full screen=F11, Enter

[Config]
Pixel grid=G

[Instance]
Next image=PageDown, Right, Space
Save=^S
```

- A **section** is a menu: `[View]`, `[Config]`, `[Config/Background]` (a submenu of Config), `[Menu]` (Help and About). **`[Instance]`** holds the keys that are in no menu: moving between images, zoom steps, channels, copy, save and so on.
- A **line** is `item name = key, key ...`. The item name is the menu text as it is written in the file. Give several keys separated by commas; leave the value empty for no key.
- Put **`^`** (Ctrl), **`+`** (Shift) or **`!`** (Alt) in front of a key, no spaces: `^S` is Ctrl+S, `^+C` Ctrl+Shift+C, `+C` Shift+C, `!Enter` Alt+Enter.
- A key given to two items goes to the one that comes first in the file; the other gets nothing. The menu shows the first key of an item.
- The mouse, the wheel and holding `B` / `N` to adjust stay as they are, and the F1 help lists the default keys.

**Key names** are written out in full, as below. A letter or a digit is itself (`G`, `5`).

| Key | Write | Key | Write |
|---|---|---|---|
| Page Down / Page Up | `PageDown` / `PageUp` | Arrows | `Left` `Right` `Up` `Down` |
| Home / End | `Home` / `End` | Insert / Delete | `Insert` / `Delete` |
| Enter / Space | `Enter` / `Space` | Backspace / Tab | `Backspace` / `Tab` |
| Esc | `Esc` | F1 – F24 | `F1` … `F24` |
| Numpad 0 – 9 | `Numpad0` … `Numpad9` | Numpad + / − | `NumpadPlus` / `NumpadMinus` |
| + / − (main keys) | `Plus` / `Minus` | , . / | `Comma` `Period` `Slash` |

## Installing

Run `DenebSetup-<version>.exe` from [Releases](https://github.com/embistel/Deneb/releases).

- Per-user install into `%LOCALAPPDATA%\Programs\Deneb`; no administrator rights needed.
- "Install and associate image files" makes Deneb the default viewer for types no other program has claimed yet
  (`.jph`, `.j2c`, …) and adds it to "Open with" for the rest (`.jpg`, `.png`, …). Windows does not let programs take
  over a default another app already owns; for those, right-click a file → Open with → Choose another app → Deneb → Always.
- `.gz`: you can choose to have double-clicking a `.gz` open Deneb when no other program owns `.gz` (for `*.bmp.gz`
  frames). Either way, every `.gz` gets an "Open with Deneb" context-menu entry; a `.gz` that is not an image shows an error.
- Explorer thumbnails are installed in both modes. Where another program (or Windows) already has a thumbnail handler for a type, it is kept unless Deneb is the default app for that type; a default set later takes effect the next time Deneb runs.
- Uninstall: Settings → Apps → Deneb image viewer, or `Uninstall.exe` in the install folder (`%LOCALAPPDATA%\Programs\Deneb`). It is the installer without the files it installs; up to 1.3.1 a full copy named `DenebSetup.exe` stayed there instead, and installing 1.4.0 or later removes it.
- Silent install: `DenebSetup-<version>.exe /S` (`/noassoc`: no associations, `/nogz`: leave `.gz` alone).
- The executables are not code-signed; if SmartScreen warns, choose "More info → Run anyway".

Portable use: put `Deneb.exe` and the DLLs in one folder; `Deneb.exe --register` / `--unregister` (associations),
`--register-thumbnails` / `--unregister-thumbnails` (Explorer thumbnails).

## Performance (measured)

Measured on two PCs:

- **Xeon / RTX 3090**: Xeon E5-2698 v3 (16 cores, 2014), RTX 3090, Windows 10, 3840×2160 monitor at 30 Hz. These are the values published so far (on-screen JPEG times with Deneb 1.2.0).
- **i9-14900HX / RTX 4060**: Core i9-14900HX (8 P + 16 E cores, 2024), RTX 4060 Laptop GPU (the 3200×2000 60 Hz panel is driven by the Intel iGPU), 96 GB, Windows 11, on AC power with the Balanced power plan. Deneb 1.4.2 built from this repository, measured in December 2026.

– means the file was not measured on that PC: the Luciora frames of 1204×32843 are only on the Xeon; the 16384×4096 inspection frame is a real frame only on the i9-14900HX / RTX 4060 PC.

Time to first frame (process created → image painted in the window; i9-14900HX / RTX 4060: median of 7 from `Deneb.exe --log`, each file alone in its folder):

| File | Xeon / RTX 3090 | i9-14900HX / RTX 4060 | Notes |
|---|---|---|---|
| `.jph` 16384×8192 12-bit, 8 tiles, 145 MB | 160–210 ms | 42 ms | 1/8 preview; full resolution at ~430 ms on the Xeon, decoded at 133 ms on the i9-14900HX / RTX 4060 |
| Luciora frame `.jph` 1204×32843 8-bit, 9 tiles | 120 ms | – | 1/32 preview |
| Luciora frame `.bmp.gz` 1204×32843 (151 gzip members) | 156 ms | – | parallel inflate 15 ms + BMP 9 ms |
| Inspection frame `.jph` 16384×4096 8-bit, 4 tiles | – | 28 ms | 1/8 preview; full resolution decoded at 84 ms |
| `.jpg` 1920×1080 | 135 ms | 22 ms | |

JPEG open to **image actually on screen** (`tools/viewbench.py`: screen capture detects a colour marker in the image centre; medians. Xeon: Deneb 1.2.0, 30 Hz monitor, so ±33 ms. i9-14900HX / RTX 4060: Deneb 1.4.2, 60 Hz panel, so ±17 ms, 9 runs per file):

| File | Xeon / RTX 3090 | i9-14900HX / RTX 4060 | Notes |
|---|---|---|---|
| 1920×1080 (2 MP) | 182 ms | 53 ms | |
| 6000×3375 (20 MP) | 209 ms | 84 ms | 4:4:4: 275 / 114 ms |
| 8256×5504 (45 MP) | 317 ms | 126 ms | |
| 8256×5504 (45 MP) progressive | 409 ms | 122 ms | 1/8 preview; full resolution about 0.9 s later on the Xeon |

JPEG XL, measured the same way:

| File | Xeon / RTX 3090 | i9-14900HX / RTX 4060 |
|---|---|---|
| 2 MP | 174 ms | 63 ms |
| 20 MP | 284 ms | 117 ms |
| 45 MP | 430 ms | 202 ms |
| 100 MP | 666 ms | 371 ms |
| 20 MP lossless | 545 ms | 307 ms |
| 100 MP lossless | 1766 ms | 1241 ms |

Decoding only (warm, `deneb-cli bench`, best run):

| File | PC | OpenJPH, 1 thread | OpenJPH, tile-parallel | nvJPEG2000 |
|---|---|---|---|---|
| 16384×8192 12-bit JPH (8 tiles) | Xeon / RTX 3090 | – | 244 ms | 143 ms |
| | i9-14900HX / RTX 4060 | 575 ms | 118 ms | 99 ms |
| 16384×4096 8-bit JPH (4 tiles) | Xeon / RTX 3090 | 563 ms | 208 ms | 40 ms |
| | i9-14900HX / RTX 4060 | 247 ms | 73 ms | 39 ms |
| 1204×32843 8-bit JPH (9 tiles) | Xeon / RTX 3090 | 268 ms | 58 ms | 28 ms |

On the i9-14900HX / RTX 4060 the 16384×8192 image is `tools/make_demo.py`'s wafer and the 16384×4096 one `tools/corpus.py`'s synthetic frame, both written by `deneb-mkjph`; a real 16384×4096 inspection frame took 230 / 74 / 39 ms. "1 thread" there is `deneb-cli` pinned to one P-core. On the i9-14900HX / RTX 4060, tile-parallel OpenJPH comes within 1.2–1.9× of nvJPEG2000, where it was 1.7–5× slower on the Xeon.

Fast browsing on the Xeon (real 40 MP frames as `.bmp.gz`/`.jph` plus 67 MP frames, 27 PageDowns at 40 ms intervals): 20 cache
hits shown instantly, the other 7 on screen 23–32 ms after the key; 1.4 GB working set, within the cache budget.

## Building

Requires Visual Studio 2022 (C++), vcpkg and, optionally, CUDA 13 + the nvJPEG2000 SDK.

```powershell
$env:VCPKG_ROOT = "D:\Dev\vcpkg"   # your vcpkg clone
$env:DENEB_NVJPEG2K_ROOT = "D:\Dev\nvjpeg2k-0.12.0\libnvjpeg_2k-windows-x86_64-0.12.0.58_cuda13-archive"   # optional
.\build.cmd
```

Outputs go to `build\release\`: `Deneb.exe`, `DenebThumb.dll`, `deneb-cli.exe`, `deneb-mkjph.exe`,
`DenebSetup-<version>.exe`. Dependencies are built by vcpkg from `vcpkg.json` (manifest) and
`triplets/x64-windows-deneb.cmake` (static libraries + static CRT; only libheif/libde265 are DLLs). Without
nvJPEG2000, JPEG 2000 is decoded on the CPU only.

## Tools

| Tool | Purpose |
|---|---|
| `deneb-cli info/hash/bench/selftest/dump/encode/meta/thumb/shellthumb` | Headless decoding, pixel SHA-256, benchmarks (`--cpu`/`--gpu`), the ICC profile and EXIF Save carries (`meta`), thumbnails (own path / through Explorer) |
| `deneb-cli frames <file> [outdir] [--loops N]` | Animation check: every composited frame (PNG), delays, decode times, frame 1 vs the still, loop 2 vs loop 1, peak memory |
| `deneb-cli adjust <in> <out> [--brightness B] [--contrast C] [--roi x0,y0,x1,y1:B,C]… [--crop x,y,w,h] [--cpu\|--gpu]` | Brightness / contrast of the viewer without its window: the same compute shader, a `.jph` written straight from the GPU buffers; `--cpu` is the reference implementation |
| `deneb-cli jpegcrop <in.jpg> <out.jpg> x,y,w,h` | The lossless JPEG crop Save writes (region in pixels as shown, EXIF orientation applied); prints the region kept |
| `deneb-mkjph <input> <output.jph>` | Writes JPH with nvJPEG2000 using the same settings as Luciora (reversible 5/3, 64×64 code blocks, RPCL, 4096 tiles) |
| `python tools/corpus.py --real <frame.bmp.gz> [--gpu]` | Builds a test corpus and compares every decoder pixel by pixel with Pillow/OpenCV or the lossless source (49 files, all identical) |
| `python tools/make_demo.py`, `tools/make_screenshots.py` | Synthetic demo images and the README screenshots, rendered through the real GPU path |
| `Deneb.exe <file> --shot out.png [--zoom N --at x,y --channel c --roi x0,y0,x1,y1]` | Capture of a view rendered by the real GPU path |
| `Deneb.exe --log` | Start-up timeline in `%TEMP%\deneb.log` |

## Layout

```
src/main.cpp        entry point (command line, registration)   src/app.*        window, input, navigation, ROI, start-up
src/renderer.*      D3D11 swap chain, tiled textures           src/shaders/     NN display, levels, channels, grid, values
src/hud.*           D2D/DirectWrite overlay                    src/gdiview.*    first frame (GDI) before D3D is ready
src/loader.*        decode threads, prefetch, cache            src/codec/       format detection, decoders and encoders
src/player.*        animation playback (decode thread, frame queue, first-loop cache, frame clock)
src/thumb/          Explorer thumbnail provider (DLL)          installer/       DenebSetup (per-user installer)
tools/              corpus check, demo images, screenshots, icon, nvJPEG2000 JPH writer, viewer benchmark (viewbench)
```

## License

Deneb's source code is under the [MIT License](LICENSE); the license covers Deneb's own code only.

Third-party licenses are collected in `THIRD_PARTY_NOTICES.txt` in the install folder. libheif/libde265 (LGPL-3.0)
ship as separate, replaceable DLLs, and the nvJPEG2000 runtime (`nvjpeg2k_0.dll`) is redistributed unmodified under
NVIDIA's license. The images in `docs/images` are rendered from synthetic data (`tools/make_demo.py`) and a CC0 photo from Wikimedia Commons (`adjust.webp`).
