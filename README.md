# Deneb

**English** | [한국어](README.ko.md)

**A fast GPU image viewer for Windows**, built for machine-vision and inspection images. It opens HTJ2K (`.jph`), the
format most viewers cannot show, along with many other modern and less common formats.

Deneb is about one thing above all: double-click a file and see it immediately. On a Core i9-14900HX laptop, a 20 MP
JPEG is on screen **0.08 s** after launch and a 100 MP JPEG XL **0.27 s**, the fastest of the viewers compared ([comparison](https://github.com/embistel/Deneb/blob/main/docs/performance.md#compared-with-other-viewers-jpeg)),
and a 16384×8192 12-bit HTJ2K image (145 MB) shows a preview at 0.04 s and is decoded in full by 0.13 s.
A 1.3-gigapixel JPEG takes **1.0 s**, where the other viewers take 7.3 s or more ([comparison](https://github.com/embistel/Deneb/blob/main/docs/performance.md#compared-with-other-viewers-13-gigapixel-jpeg)).

![Zoom from the whole of NASA's 1.3-gigapixel Carina Nebula mosaic down to the pixel values of one star](docs/images/zoom.webp)

*NASA's Carina Nebula mosaic from the Roman Space Telescope, one 45680×28406 JPEG of 1.3 GB, from the whole image down to one star's pixel values. Image: NASA, STScI, Caltech/IPAC.*

![Colour on an Art Nouveau portrait with the adjust panels: brightness/contrast (B), tone levels (H), R G B, hue and saturation on one colour circle (J), an S-curve over the histogram (C), auto colour and its curve (T), and the face alone warmed in a selection](docs/images/color.webp)

![A 61-frame DICOM breast tomosynthesis series: its frames stepped through on the row of thumbnails and back, then the viridis and inferno colour maps with the colour bar and a curve over the histogram that spreads the dense tissue's values](docs/images/dicom.webp)

*A DICOM breast tomosynthesis series (61 frames of 1890×2457, 10-bit, 566 MB): every frame decoded in the background after the first, so the row of thumbnails steps through them, then a colour map and a curve to bring out the dense tissue. Image: NCI Imaging Data Commons, collection ea1141 (CC BY 4.0).*

<sub>Data citation: Comstock, C., Gatsonis, C., Newstead, G., Snyder, B., Gareen, I., Bergin, J., Rahbar, H., Sung, J., Jacobs, C., Harvey, J., Nicholson, M., Ward, R., Holt, J., Prather, A., Miller, K., Schnall, M., Kuhl, C. (2023). Abbreviated Breast MRI and Digital Tomosynthesis Mammography in Screening Women With Dense Breasts (EA1141) (Version 2) [dataset]. The Cancer Imaging Archive. https://doi.org/10.7937/2bas-hr33</sub>

![Two whole-slide images of lymph node sections: the first opened from an empty window, zoomed smoothly from the whole slide to the red blood cells in a vessel at 100% and dragged, then the second one chosen in the list of thumbnails on the left and looked over the same way, the size and zoom in the status bar](docs/images/wsi.webp)

*Two whole-slide images (WSI) of lymph node sections, 135168×75264 (10.2 gigapixels, a 1.8 GB TIFF) and 77824×53760 pixels, recorded in real time: only the tiles in view are read from the file, so each shows in about 0.2 s and takes about 1.1 GB of memory, where the first took 43 GB decoded whole (dual Xeon E5-2698 v3, RTX 3090, the files in the disk cache). Images: CAMELYON16, Computational Pathology Group, Radboud University Medical Center (CC0 1.0).*

<sub>Data citation: Litjens, G., Bandi, P., Ehteshami Bejnordi, B., Geessink, O., Balkenhol, M., Bult, P., Halilovic, A., Hermsen, M., van de Loo, R., Vogels, R., Manson, Q. F., Stathonikos, N., Baidoshvili, A., van Diest, P., Wauters, C., van Dijk, M., van der Laak, J. (2018). 1399 H&E-stained sentinel lymph node sections of breast cancer patients: the CAMELYON dataset. GigaScience, 7(6), giy065. https://doi.org/10.1093/gigascience/giy065</sub>

- Windows 10/11 x64, a single executable (codecs statically linked) plus a few delay-loaded DLLs; a test build for Windows 11 on ARM64 is among the [releases](https://github.com/embistel/Deneb/releases) (marked arm64), not tried on a real ARM64 PC yet
- A processor with AVX2: Intel's 4th-generation Core (Haswell, 2013) and later, AMD's Excavator (2015) and Ryzen (some Pentium, Celeron and Atom processors lack it; Deneb and its installer say so and stop)
- Direct3D 11 display with a pixel shader; Direct2D/DirectWrite overlay
- GPU HTJ2K/JPEG 2000 decoding with NVIDIA nvJPEG2000; tile-parallel CPU decoding (OpenJPH) when no GPU is available
- GPU JPEG decoding with NVIDIA nvJPEG where the GPU is faster (photos from 8 MP without restart markers, progressive from 1 MP); parallel strips on the CPU otherwise
- Adjust panels on an icon bar that comes up with the pointer at the window's right edge (Settings > View > Adjust tool icons keeps it there always, or hides it; the keys and the menu open them too), click-and-drag: brightness / contrast (`B`), tone levels (`H`: black, mid and white handles over the histogram as it comes out, the exposure by a drag or the wheel, Auto, an HDR image's headroom), R G B balance, hue and saturation on one colour circle (`J`: a point inside for R G B, the ring turned for the hue, the circle in it widened for the saturation), curves over a GPU histogram (`C`) and auto colour (`T`), computed on the GPU and kept apart from the pixels until saved; AVX2 + multi-threaded CPU fallbacks when no GPU is used. Shift while dragging keeps a panel to one axis
- Measure icons at the top right: a line profile along a row (`L`) or a column (`K`) with a band as wide as you drag, and region statistics with an exact histogram (`N`), min, max, mean and sd computed on all CPU cores
- Colour management: each image's ICC profile (or CICP colour, or the Adobe RGB a camera JPEG's EXIF names, else sRGB) shown in the monitor's colours, through lcms2 on the GPU; an sRGB photo is not oversaturated on a wide-gamut monitor, and colours the monitor cannot show are fitted in rather than clipped
- `Q` (File > Open in external editor) opens the image in your editor (Photoshop, GIMP …), chosen once
- Comic books (`.cbz`, `.cbr`, `.cb7`, `.cbt`) opened as one file of many pages, folders inside laid flat in natural order, the whole book decoded ahead: hold `.` or `,` to riffle through it at up to 60 pages a second
- Explorer thumbnails for `.jph`, `.jp2`, `.jxl`, `.avif`, `.heic`, `.exr`, `.qoi`, `.svg`, camera RAW (`.dng`, `.cr3`, `.nef`, `.arw`, …), DICOM (`.dcm`), comic books (their first page), `*.bmp.gz`, …

## Download

**[Releases](https://github.com/embistel/Deneb/releases)** → `DenebSetup-<version>.exe` (installer) or `Deneb-<version>-portable.zip`.

## Speed

Time from launching each viewer on a JPEG to the **image being visible on screen** (median of 5, lower is better), on one laptop, 18 December 2026:

- Core i9-14900HX (8 P + 16 E cores, 32 threads), 96 GB RAM
- NVIDIA RTX 4060 Laptop GPU + Intel UHD Graphics, 3200×2000 panel at 60 Hz
- Windows 11 Pro, on AC power

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/bench-jpeg-laptop-dark.svg">
  <img src="docs/images/bench-jpeg-laptop-light.svg" alt="JPEG open time on a Core i9-14900HX laptop: Deneb 1.6.10 takes 50 ms for 2 MP, 82 ms for 20 MP and 116 ms for 45 MP, the fastest of the 14 viewers compared" width="100%">
</picture>

| | Deneb 1.6.10 | Next fastest viewer |
|---|---|---|
| 20 MP JPEG | **82 ms** | JPEGView, 148 ms |
| 45 MP progressive JPEG | **124 ms** | Glide, 442 ms |
| 100 MP JPEG XL | **270 ms** | QuickView, 356 ms |
| 1.3-gigapixel JPEG | **0.98 s** | QuickView, 7.27 s |

**Earlier, on a Xeon workstation.** The same test on a dual Xeon E5-2698 v3 workstation (2 × 16 cores, 32 threads) with an RTX 3090 and a 30 Hz monitor (Windows 10, Deneb 1.6.1, up to 15 December 2026), the chart this page showed until now. The other viewers were much slower there: they took 2.0–3.2× as long as Deneb, where on the laptop above they take 1.4–1.9× as long (3.6× for a progressive JPEG). JPEGView, for one, opened the 20 MP photo in 854 ms there and in 148 ms on the laptop; Deneb in 221 and 82 ms.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/bench-jpeg-xeon-dark.svg">
  <img src="docs/images/bench-jpeg-xeon-light.svg" alt="JPEG open time on the dual Xeon E5-2698 v3 workstation: Deneb 1.6.1 takes 150 ms for 2 MP, 221 ms for 20 MP and 313 ms for 45 MP; the other viewers take 475 ms or more for 2 MP" width="100%">
</picture>

**The integrated GPU (1.6.11 and later).** Both benches ran Deneb from before it. Since 1.6.11 the integrated GPU (Intel UHD Graphics on the laptop; the Xeon has none) decodes too, once the first image is on screen. The decode alone, on the laptop on AC power (`deneb-cli bench`):

| Decode alone | Without the integrated GPU | With it |
|---|---|---|
| 45 MP JPEG, baseline 4:2:0 | 61 ms (CPU), 58 ms (nvJPEG) | **41 ms** |
| 100 MP JPEG, baseline 4:2:0 | 104 ms (CPU) | **76 ms** |
| 100 MP JPEG XL, recompressed JPEG | 117 ms | **80 ms** |

Since 1.7.19 the integrated GPU shares the decoding of recompressed JPEGs of up to 1 gigapixel (134 MP before). A lossy JPEG XL is shared only where the CPU computes on 4 threads or fewer: on more, libjxl alone is as fast.

The first image after launch is decoded before the integrated GPU starts, so the times on screen above stay as they are; it helps with the images after it, and it helps less than these numbers in the viewer on this laptop on AC power (see [Performance](https://github.com/embistel/Deneb/blob/main/docs/performance.md#integrated-gpu-1611-and-later)).

Every result, memory, the Xeon tables, DICOM series and how they were measured: [Performance](https://github.com/embistel/Deneb/blob/main/docs/performance.md).

## Highlights

- **Instant first frame**: decoding starts with the process, and the first frame is drawn with GDI while Direct3D and CUDA start up in the background.
- **Parallel JPEG decoding**: a large JPEG is decoded in strips on every core; the 1.3-gigapixel Carina Nebula mosaic in 1.2 s instead of 15 s. On an NVIDIA GPU, photos go through nvJPEG: 24 MP in 50 ms instead of 65, a progressive one in 113 ms instead of 273.
- **Huge images in tiles**: only the tiles on screen go to the GPU; 83 MB of video memory for a 1.3-gigapixel image instead of 5 GB. Of a TIFF over 2 GB with overviews (whole-slide images, large GeoTIFF maps), only the tiles in view are read from the file, too; so are those of a JPEG, HTJ2K or TIFF too large for the memory that is free, or for the memory budget.
- **HTJ2K / JPEG 2000 on the GPU**: nvJPEG2000 (16384×4096 in about 40 ms), or tile-parallel OpenJPH on the CPU; both bit-exact.
- **Pixel values**: zoom in and the pixel grid and each pixel's value (8 to 16 bits, R/G/B) are drawn by the shader; 12/16-bit samples are kept as they are.
- **HDR**: PQ/HLG AVIF, HEIF, JPEG XL and PNG, and scRGB JPEG XR and JPEG XL (HDR game captures), tone-mapped on an SDR monitor, at full brightness with Windows HDR on.
- **Live tone and colour**: four panels from the icon bar or their keys: brightness / contrast (`B`) on a square, tone levels (`H`) on a strip over the histogram (black, gamma and white, shadows, midtone contrast and highlights, the exposure), R G B balance, hue and saturation on one colour circle (`J`) and a curve over the image's histogram (`C`); click or drag and the image follows (Shift: one axis), or press `T` for auto colour. Settings > View > Adjust panel style *Classic* has the tone levels and the colours as sliders instead. An edit can be kept under a name and put on other images (colour presets: `Ctrl+Shift+E` saves, `Shift+E` loads, with the stretch and the colour map of gray ones). The pixels stay untouched until you save. Step by step, with a picture of each panel: [Colour adjustment, step by step](https://github.com/embistel/Deneb/blob/main/docs/color.md).
- **Measure**: a line profile along a row (`L`) or a column (`K`) over the part on screen, with min, max, mean and sd of a band as wide as you drag and the value under the pointer, and its spectrum (FFT) beside it, read bin by bin under the pointer; region statistics of the ROI or the image with a histogram of every code (`N`).
- **ROI copy, crop and save**: a 16-bit PNG on the clipboard, lossless HTJ2K, and a lossless JPEG crop that is never encoded again; the ICC profile, HDR colour and EXIF are kept.
- **Save as in one small dialog, as Rename's**: the name, the type, the JPEG / WebP / JPEG XL quality, the adjustment in the pixels or kept in the XMP, and for Save resized as the size: `800,600` cropped to fill, stretched or fitted inside, `800` on the long side or `50%`; the last ten sizes are remembered. `Ctrl+E` shows the file in Explorer.
- **Many images at once**: select them in the browse list and `F9` saves them all to a folder as another type, size or colour preset, four files at a time on every core. Twelve 20–24 MP photos take 0.8 s as JPEG, 1.5 s as PNG or TIFF and 1.1 s as JPH on a 32-core PC, faster than the five other viewers compared in every type they share ([comparison](https://github.com/embistel/Deneb/blob/main/docs/performance.md#compared-with-other-viewers-saving-many-images)).
- **XMP: stars, labels, point tags and adjustments kept aside**: `Alt+1…5` rates a file (Explorer shows it too), `Alt+6…9` gives it a colour label, `D` pins labelled tags on small spots of a large image (`F3` goes from one to the next), and an adjustment of the whole image can be kept in the XMP with the pixels untouched (by Save, or in a new file by Save as), also as Camera Raw settings written for Lightroom and darktable's Lightroom import (exposure, saturation, the rest as point curves). Written inside JPEG, PNG, WebP and TIFF without re-encoding, beside other formats (a camera RAW's `name.xmp`, the sidecar Lightroom and darktable read; one they already keep gets Deneb's fields only) (a FITS file's point tags go into a REGION table in the file, the FITS way); the info panel shows the XMP after the EXIF, and a FITS header's observation cards (object, exposure, camera, telescope, WCS, ...) where a photo has its EXIF.
- **Rotate and flip**: the view turns instantly at any size, pixel values stay upright; from the keys or buttons at the top right, whose icons turn and flip as the image does. Saved in the file's orientation tag (JPEG, PNG, WebP, TIFF: the pixels as they are, a JPEG not encoded again) or into the pixels, as you choose.
- **Colour maps**: viridis or inferno over a gray image (8 to 16-bit, float) or one channel, in the shader, with 12/16-bit steps kept apart; the log helix shows a linear 16-bit sky frame without a stretch, its stars another hue than the sky wherever the sky lies. For an elevation model (DEM) there are terrain colours and a shaded relief, for satellite images band formulas such as NDVI. A colour bar at the left edge sets a clipping warning with a click, to the unit by dragging.
- **Explorer thumbnails** for `.jph`, `.jxl`, `.exr`, `.qoi`, `.svg`, `*.bmp.gz`, …, for AVIF and HEIC without Windows' Store codecs, and for the JPEGs Windows cannot preview (over 65,500 px a side, 12-bit, lossless); HDR ones tone-mapped
- **Explorer badge** on image files, in every view (small icons and Details too): the info sign (a black **i** on a white disc) for a photo's EXIF, with a white **+** beside it when its XMP has point tags. The installer offers it (Windows asks for administrator rights once); Settings > Files & saving > Explorer badge turns it on or off.
- **Your own keys and settings**: every shortcut and setting can be changed in Settings ... of the window menu (Alt+Space; `deneb_config.exe`, beside Deneb) or in `deneb_keys.ini` / `Deneb.ini`; OK and Apply there change the open Deneb windows at once; a file edited by hand is taken when a window starts.

How each of them works: [How it works](https://github.com/embistel/Deneb/blob/main/docs/howto.md).

<table>
<tr><td><img src="docs/images/overview.png" alt="16K 12-bit HTJ2K image with the info panel"></td>
<td><img src="docs/images/values-12bit.png" alt="12-bit pixel values in the grid"></td></tr>
<tr><td><img src="docs/images/values-rgb.png" alt="RGB pixel values"></td>
<td><img src="docs/images/roi.png" alt="ROI selection"></td></tr>
</table>

![Explorer thumbnails for .bmp.gz, .exr, .jxl, .qoi and .jph](docs/images/explorer-thumbnails.png)

## AI upscaling (optional)

![Two pieces of giant pictures at 400 %, on the left with the Lanczos filter, on the right with AI upscaling: a rider on horseback from the Paris map of 1739, the lines of the engraving smooth instead of jagged, and brush strokes of Van Gogh's The Starry Night with clear edges](docs/images/upscale.webp)

*Deneb at 400 %, on the left with the Lanczos filter, on the right with AI upscaling (Detailed): the Paris map of 1739 (Turgot, Bretez) and Van Gogh's The Starry Night. Images: Wikimedia Commons, Google Art Project (public domain).*

Zoomed in from 150 % up, Deneb can let a neural network draw what is on screen finer: [**WinkyUpscaler 2**](https://github.com/zyromay/WinkyUpscaler-2)
by Luca Castelli (zyromay), the open-source upscaler behind the Windows app [Winky](https://getwinky.me). Deneb runs its two models
on the graphics card with code of its own: Fast from 150 % up, and Detailed, 5 times the work, from 300 % up, where the
screen shows most of the detail it draws. As one looks around, a Full HD view takes Fast about 65 ms at 150 % and Detailed
about 72 ms at 300 % on an RTX 4070 Ti.

- `U` turns the upscaled view on and off, and below 300 % has it drawn by Detailed first, `G` goes round all the ways to show zoomed-in pixels. *Save resized as* and *Save to* can enlarge files with it from 200 % up.
- The fine detail is the network's guess, not something the image holds: good for photos, paintings, maps and text, not for measuring or
  for medical images. The file's own pixels stay as they are, and DICOM, FITS and 16-bit images are never upscaled.
- It is left out unless you tick it in the installer; without it, Deneb is the same fast viewer and shows nothing of it.

## Documentation

| Document | What is in it |
|---|---|
| [How it works](https://github.com/embistel/Deneb/blob/main/docs/howto.md) | What each feature does and how: first frame, parallel decoding, tile streaming, GPU codec, prefetch, zoom filters, rotation, colour maps, HDR, adjustments, saving and metadata |
| [Colour adjustment, step by step](https://github.com/embistel/Deneb/blob/main/docs/color.md) | Each colour panel with a before / after picture: brightness, tone levels, R G B balance, hue and saturation, curves, auto colour, one region only, undo and keeping the result |
| [Keyboard, mouse and settings](https://github.com/embistel/Deneb/blob/main/docs/keys.md) | Every key and mouse action, the `Deneb.ini` settings, changing keys in `deneb_keys.ini` |
| [Formats](https://github.com/embistel/Deneb/blob/main/docs/formats.md) | Supported formats and their decoders, animation, multi-page TIFF, comic books, DICOM |
| [Performance](https://github.com/embistel/Deneb/blob/main/docs/performance.md) | Comparisons with other viewers (JPEG, JPEG XL, 1.3 gigapixels, DICOM, saving many images) and measured timings |
| [Building](https://github.com/embistel/Deneb/blob/main/docs/build.md) | Building from source, tools, source layout |

In Deneb, `F1` shows the quick help over the image, a page a press: the keys and the mouse as they are now, the files, brightness and colour. Everything else, and changing the keys, is on the *Keys & help* page of Settings (Alt+Space, `T`).

## Installing

Run `DenebSetup-<version>.exe` from [Releases](https://github.com/embistel/Deneb/releases).

- Per-user install into `%LOCALAPPDATA%\Programs\Deneb`; no administrator rights needed.
- "Install and associate image files" makes Deneb the default viewer for types no other program has claimed yet
  (`.jph`, `.j2c`, …) and adds it to "Open with" for the rest (`.jpg`, `.png`, …). Windows does not let programs take
  over a default another app already owns; for those, right-click a file → Open with → Choose another app → Deneb → Always,
  or in Windows' Default apps → Set defaults by app → Deneb → Manage, which lists every type Deneb opens. When camera RAW
  files (`.cr2`, `.nef`, `.arw`, `.dng`, …) open in another app, the installer offers to open Default apps at the end.
- To change later which types are Deneb's: Settings ... > *File types* has a tick for every type Deneb opens,
  in groups, with the app a double-click opens it in now. Apply links a ticked type as the installer does, and takes
  Deneb off an unticked one, giving back the default it had before; a later install or `--register` leaves it off.
  A type another app was chosen for, or that Windows asks about, only you can give to Deneb: the page's
  *Default apps* button opens Deneb's page in Windows' Default apps.
- An upgrade ends Explorer's thumbnail host if it still holds the previous `DenebThumb.dll` (it keeps a DLL it loaded
  for as long as it runs), so new thumbnails come from the new version; Explorer starts another host by itself.
- `.gz`: you can choose to have double-clicking a `.gz` open Deneb when no other program owns `.gz` (for `*.bmp.gz`
  frames). Either way, every `.gz` gets an "Open with Deneb" context-menu entry; a `.gz` that is not an image shows an error.
- Explorer thumbnails are installed in both modes. Where another program (or Windows) already has a thumbnail handler for a type, it is kept unless Deneb is the default app for that type; a default set later takes effect the next time Deneb runs. JPEG, PNG and JPEG XR are the exception: Deneb's handler passes each file to Windows' own and makes the thumbnail only when Windows cannot, or when the file is HDR (a PQ / HLG PNG, a float JPEG XR), which Windows shows as its raw signal.
- Uninstall: Settings → Apps → Deneb image viewer, or `Uninstall.exe` in the install folder (`%LOCALAPPDATA%\Programs\Deneb`). It is a small program that only removes Deneb; up to 1.3.1 a full copy named `DenebSetup.exe` stayed there instead, and installing 1.4.0 or later removes it.
- AI upscaling is optional and left out unless you tick *Also install AI upscaling* (about 15 MB more): zoomed in from 150 %
  up, a small neural network draws what is on screen finer (`U`, or `G` step by step), and *Save resized as* and *Save to* can
  enlarge files with it from 200 % up. It takes a fast graphics card. Left
  out, Deneb installs nothing of it and its menus, keys and settings do not show it. To add it or to take it away, run
  the installer again. The Microsoft Store version comes without it.
- Silent install: `DenebSetup-<version>.exe /S` (`/noassoc`: no associations, `/nogz`: leave `.gz` alone, `/upscale`: with AI
  upscaling; `/assoc`, `/gz` and `/noupscale` are their opposites). Without these, the first install associates and leaves
  AI upscaling out, and a later one keeps what is there now, with the desktop shortcut.
- The executables are not code-signed; if SmartScreen warns, choose "More info → Run anyway". Windows knows an unsigned
  program only by its file, so each new version starts without a reputation, and Defender or Smart App Control may stop
  one that is just out. Check that the file's SHA-256 (`Get-FileHash DenebSetup-<version>.exe`) is the one shown on the
  release page, and please [open an issue](https://github.com/embistel/Deneb/issues) with the name of the detection.

Portable use: put `Deneb.exe` and the DLLs in one folder; `Deneb.exe --register` / `--unregister` (associations),
`--register-thumbnails` / `--unregister-thumbnails` (Explorer thumbnails). Run the two that undo it before you delete the
folder. The portable zip comes without AI upscaling.

## License

Deneb's source code is under the [MIT License](LICENSE); the license covers Deneb's own code only.

Third-party licenses are collected in `THIRD_PARTY_NOTICES.txt` in the install folder. libheif/libde265 (LGPL-3.0)
and LibRaw (LGPL-2.1/CDDL-1.0) ship as separate, replaceable DLLs, and the nvJPEG2000 and nvJPEG runtimes (`nvjpeg2k_0.dll`, `nvjpeg64_13.dll`) are
redistributed unmodified under NVIDIA's license. AI upscaling, if you choose to install it (`DenebUpscale.dll`), is [WinkyUpscaler 2](https://github.com/zyromay/WinkyUpscaler-2) (the models Fast and Detailed), Copyright 2026 Luca Castelli (zyromay / Winky, [getwinky.me](https://getwinky.me)), under the Apache License 2.0, changed for Deneb: its notice and license are installed with it as `DenebUpscale-LICENSE.txt`. The images in `docs/images` are rendered from synthetic data (`tools/make_demo.py`), CC0 photos from Wikimedia Commons (`adjust.webp`, and the `guide-*.webp` pictures of the colour guide: `tools/make_color_guide.py`), an AI-generated portrait (`Art_Nouveau_goddess.png`, for `color.webp` and the guide), NASA's Carina Nebula mosaic of the Roman Space Telescope (`zoom.webp`: NASA, STScI, Caltech/IPAC; `tools/make_screenshots.py`), two public-domain pictures from Wikimedia Commons (`upscale.webp`: the [Paris map of 1739](https://commons.wikimedia.org/wiki/File:1739_map_of_Paris_by_Michel-%C3%89tienne_Turgot_and_Louis_Bretez.jpg) and the Google Art Project's [The Starry Night](https://commons.wikimedia.org/wiki/File:Van_Gogh_-_Starry_Night_-_Google_Art_Project.jpg); `tools/make_upscale_demo.py`) and a breast tomosynthesis series of the NCI Imaging Data Commons (`dicom.webp`: collection ea1141, CC BY 4.0, [DOI 10.7937/2bas-hr33](https://doi.org/10.7937/2bas-hr33); `tools/make_dicom_demo.py`). `wsi.webp` is a recording of Deneb's window with two slides of the CAMELYON16 data set (Computational Pathology Group, Radboud University Medical Center; CC0 1.0, [DOI 10.1093/gigascience/giy065](https://doi.org/10.1093/gigascience/giy065)).
