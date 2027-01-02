# Deneb

**English** | [한국어](README.ko.md)

**A fast image viewer for Windows that also opens the difficult images**: 12 and 16-bit inspection frames, gigapixel scans and
whole slides, DICOM, FITS, GeoTIFF, camera RAW and HDR, beside every ordinary photo.

Deneb shows a 20 MP JPEG in **0.08 s**, a 1.3-gigapixel one in **1.0 s** ([how it was
measured](https://github.com/embistel/Deneb/blob/main/docs/performance.md)) and a 10-gigapixel slide in about **0.2 s**. Zoomed in, it gives the value of every pixel as stored in the
file. Measuring, marking, adjusting, sorting and converting are all done in one window: the ease of a photo viewer, with the exact
values of an analysis program.

Free and open source (MIT). **[Download](https://github.com/embistel/Deneb/releases)** · **[User manual](https://github.com/embistel/Deneb/blob/main/docs/manual.md)** · [Performance](https://github.com/embistel/Deneb/blob/main/docs/performance.md)

![Zoom from the whole of NASA's 1.3-gigapixel Carina Nebula mosaic down to the pixel values of one star](docs/images/zoom.webp)

*NASA's Carina Nebula mosaic from the Roman Space Telescope, one 45680×28406 JPEG of 1.3 GB, from the whole image down to one star's pixel values. Image: NASA, STScI, Caltech/IPAC.*

## Main uses

| Images | What Deneb provides |
|---|---|
| **Inspection and machine-vision frames**: HTJ2K (`.jph`), `.bmp.gz`, `.pgm`, 8 to 16-bit TIFF and PNG | Pixel grid with the stored values, line profiles with their spectrum, region statistics, a clipping warning set to the exact code, named tags for defects |
| **Very large images**: stitched scans, whole slides, mosaics | Only the tiles in view are read: a slide of 135168×75264 pixels is shown in about 0.2 s and takes 1.1 GB of memory |
| **DICOM series** | First frame in 0.1–0.2 s, the others decoded in the background; real units and the window set in the file |
| **FITS astronomy frames** | Auto stretch on opening, one stretch locked to compare many frames, poor frames sorted out with a single key |
| **Satellite images and elevation** | Coordinates under the pointer, band formulas such as NDVI, shaded relief, lengths and areas on the ground |
| **Photos**: JPEG, RAW, HEIC, AVIF, JPEG XL, HDR | Fast display in the monitor's colours; rating, labelling and moving to a folder with a single key; colour panels; conversion of whole folders |
| **Comic books**: `.cbz`, `.cbr`, `.cb7`, `.cbt` | The whole book decoded ahead, for a quick look through all of it |

![Two whole-slide images of lymph node sections: the first opened from an empty window, zoomed smoothly from the whole slide to the red blood cells in a vessel at 100% and dragged, then the second one chosen in the list of thumbnails on the left and looked over the same way, the size and zoom in the status bar](docs/images/wsi.webp)

*Two whole-slide images (WSI) of lymph node sections, 135168×75264 (10.2 gigapixels, a 1.8 GB TIFF) and 77824×53760 pixels, recorded in real time: only the tiles in view are read from the file, so each shows in about 0.2 s and takes about 1.1 GB of memory, where the first took 43 GB decoded whole (dual Xeon E5-2698 v3, RTX 3090, the files in the disk cache). Images: CAMELYON16, Computational Pathology Group, Radboud University Medical Center (CC0 1.0).*

<sub>Data citation: Litjens, G., Bandi, P., Ehteshami Bejnordi, B., Geessink, O., Balkenhol, M., Bult, P., Halilovic, A., Hermsen, M., van de Loo, R., Vogels, R., Manson, Q. F., Stathonikos, N., Baidoshvili, A., van Diest, P., Wauters, C., van Dijk, M., van der Laak, J. (2018). 1399 H&E-stained sentinel lymph node sections of breast cancer patients: the CAMELYON dataset. GigaScience, 7(6), giy065. https://doi.org/10.1093/gigascience/giy065</sub>

![A 61-frame DICOM breast tomosynthesis series: its frames stepped through on the row of thumbnails and back, then the viridis and inferno colour maps with the colour bar and a curve over the histogram that spreads the dense tissue's values](docs/images/dicom.webp)

*A DICOM breast tomosynthesis series (61 frames of 1890×2457, 10-bit, 566 MB): every frame decoded in the background after the first, so the row of thumbnails steps through them, then a colour map and a curve to bring out the dense tissue. Image: NCI Imaging Data Commons, collection ea1141 (CC BY 4.0).*

<sub>Data citation: Comstock, C., Gatsonis, C., Newstead, G., Snyder, B., Gareen, I., Bergin, J., Rahbar, H., Sung, J., Jacobs, C., Harvey, J., Nicholson, M., Ward, R., Holt, J., Prather, A., Miller, K., Schnall, M., Kuhl, C. (2023). Abbreviated Breast MRI and Digital Tomosynthesis Mammography in Screening Women With Dense Breasts (EA1141) (Version 2) [dataset]. The Cancer Imaging Archive. https://doi.org/10.7937/2bas-hr33</sub>

![Colour on an Art Nouveau portrait with the adjust panels: brightness/contrast (B), tone levels (H), R G B, hue and saturation on one colour circle (J), an S-curve over the histogram (C), auto colour and its curve (T), and the face alone warmed in a selection](docs/images/color.webp)

## Download

**[Releases](https://github.com/embistel/Deneb/releases)** → `DenebSetup-<version>.exe` (installer, no administrator rights) or `Deneb-<version>-portable.zip`.
On a PC with an ARM64 processor (Snapdragon): `DenebSetup-<version>-arm64.exe` or `Deneb-<version>-arm64-portable.zip`.

Windows 10 or 11, x64, with a processor that has AVX2 (Intel since 2013, AMD since 2015) and Direct3D 11. An NVIDIA card or Intel graphics makes
some formats faster; neither is needed. The ARM64 version is for Windows 11 on ARM64; we have not tried it on a PC with a Qualcomm GPU
ourselves ([details](docs/install.md#windows-on-arm64)).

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

Saving is fast too: twelve 20–24 MP photos converted to JPEG in 0.8 s, to PNG in 1.5 s, sooner than the five other viewers compared
([comparison](https://github.com/embistel/Deneb/blob/main/docs/performance.md#compared-with-other-viewers-saving-many-images)). A DICOM series of 61 frames shows its first in 0.1–0.2 s
([comparison](https://github.com/embistel/Deneb/blob/main/docs/performance.md#compared-with-other-viewers-dicom)).

Every result, other PCs, memory, the integrated GPU and how it was all measured: [Performance](https://github.com/embistel/Deneb/blob/main/docs/performance.md).

## Features

**Opening**
- Some 90 file extensions, from JPEG to HTJ2K, EXR and PSD: [Formats](https://github.com/embistel/Deneb/blob/main/docs/formats.md). HTJ2K, JPEG 2000 and JPEG are decoded on an NVIDIA or integrated GPU where that is faster, on every core otherwise.
- Images too large for memory or the graphics card are read in tiles as you zoom and pan.
- The images before and after are decoded ahead, and a browse list gives a quick view of folders with thousands of images.
- Thumbnails in Explorer for the types Windows has none for, and a badge on images with EXIF or tags.

**Window and mouse**
- The pointer at an edge of the window brings up what belongs there: the folder's thumbnails (left), the pages or frames of the file (bottom), the measure and adjust icons (right), the file's details (top). The image stays clear otherwise.
- Continuous frames (`V`): the images before and after joined to the one on screen, above and below or side by side, for line-scan cameras and comic books.
- Fit to the width or the height of the window (`W`), a navigator for zoomed-in images (`Z`), a hidden title bar (`Shift+Tab`), and a window size of your choice.

**Analysis**
- Pixel grid with the stored values, 8 to 16 bits; single channels; the Bayer sites of a RAW or FITS frame.
- Auto stretch, colour maps, a colour bar with a clipping warning, shaded relief.
- Row and column profiles with their spectrum (FFT), statistics and an exact histogram of the view or any region. They stay open beside the colour panels, and the histogram follows the adjustment.
- Point and rectangle tags with names, kept in the file's metadata. The camera's focus points are among them, on photos that record them.

**Colour**
- Colour management for the monitor: colours it cannot show are fitted in rather than clipped. HDR images use full brightness with Windows HDR and are tone-mapped on an ordinary monitor.
- Brightness, exposure, tone levels, colour temperature with an automatic white balance, a colour circle, curves and auto colour, for the image or a region, with sliders for tone and colour if preferred: [step by step](https://github.com/embistel/Deneb/blob/main/docs/color.md).
- Presets that apply the same adjustment to other images.

**Saving and sorting**
- No file is changed until you save. An adjustment can be kept in the XMP, with the pixels untouched, and the first one stays there to go back to.
- A JPEG crop without encoding it again; 16-bit copies to the clipboard; lossless HTJ2K.
- A single key to move, copy, rate or label; batch conversion to another format, size or preset (`F9`).

**Working with other programs**
- `Q` opens the current file in the program you have set, for specialised work such as script-based analysis (ImageJ / Fiji), slide annotation (QuPath) or RAW development (darktable, Lightroom).
- Deneb is not a medical device. For diagnosis, use a certified DICOM viewer.

Every key and setting can be changed. What each of these does and how: [User manual](https://github.com/embistel/Deneb/blob/main/docs/manual.md) and [How it works](https://github.com/embistel/Deneb/blob/main/docs/howto.md).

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

- `U` turns the upscaled view on and off, and below 300 % has it drawn by Detailed first, `G` goes round all the ways to show zoomed-in pixels. *Save as* and *Save to* can enlarge files with it from 150 % up.
- The fine detail is estimated by the network, not information in the image: suitable for photos, paintings, maps and text, not for measuring or
  for medical images. The file's own pixels stay as they are, and DICOM, FITS and 16-bit images are never upscaled.
- It is installed only if you select it in the installer; otherwise none of its files are installed and no menu shows it.

## Documentation

| Document | What is in it |
|---|---|
| **[User manual](https://github.com/embistel/Deneb/blob/main/docs/manual.md)** | Basic use: the window, browsing, zooming, measuring, adjusting, saving, sorting, each kind of image, troubleshooting |
| [Colour adjustment, step by step](https://github.com/embistel/Deneb/blob/main/docs/color.md) | Each colour panel with a picture before and after |
| [Keyboard, mouse and settings](https://github.com/embistel/Deneb/blob/main/docs/keys.md) | Every key and mouse action, the `Deneb.ini` settings, changing keys in `deneb_keys.ini` |
| [Formats](https://github.com/embistel/Deneb/blob/main/docs/formats.md) | Supported formats and their decoders, animation, multi-page TIFF, comic books, DICOM, FITS, GeoTIFF |
| [Installing](https://github.com/embistel/Deneb/blob/main/docs/install.md) | What the installer does, file types, silent install, portable use, uninstalling |
| [Performance](https://github.com/embistel/Deneb/blob/main/docs/performance.md) | Comparisons with other viewers (JPEG, JPEG XL, 1.3 gigapixels, DICOM, saving many images) and measured timings |
| [How it works](https://github.com/embistel/Deneb/blob/main/docs/howto.md) | What each feature does and how: first frame, parallel decoding, tile streaming, GPU codec, HDR, saving and metadata |
| [Building](https://github.com/embistel/Deneb/blob/main/docs/build.md) | Building from source, tools, source layout |

In Deneb, `F1` shows the keys and the mouse over the image, a page a press. The *Keys & help* page of Settings (Alt+Space, `T`) explains everything else and changes the keys.

## Installing

Run `DenebSetup-<version>.exe`. "Install and associate image files" makes Deneb the viewer for the types no other program has, and adds it to
"Open with" for the rest; Windows lets only you change a default another app has. Settings > *File types* changes it later. Without
installing, unpack the portable zip and start `Deneb.exe`.

The executables are not code-signed, so SmartScreen may warn ("More info → Run anyway") and Defender may stop a version that is just out. Check
that the file's SHA-256 is the one on the release page, and please [open an issue](https://github.com/embistel/Deneb/issues) with the name of the detection.

File types, thumbnails, silent install, upgrading and uninstalling: [Installing](https://github.com/embistel/Deneb/blob/main/docs/install.md).

## License

Deneb's source code is under the [MIT License](LICENSE); the license covers Deneb's own code only.

Third-party licenses are collected in `THIRD_PARTY_NOTICES.txt` in the install folder. libheif/libde265 (LGPL-3.0)
and LibRaw (LGPL-2.1/CDDL-1.0) ship as separate, replaceable DLLs, and the nvJPEG2000 and nvJPEG runtimes (`nvjpeg2k_0.dll`, `nvjpeg64_13.dll`) are
redistributed unmodified under NVIDIA's license. AI upscaling, if you choose to install it (`DenebUpscale.dll`), is [WinkyUpscaler 2](https://github.com/zyromay/WinkyUpscaler-2) (the models Fast and Detailed), Copyright 2026 Luca Castelli (zyromay / Winky, [getwinky.me](https://getwinky.me)), under the Apache License 2.0, changed for Deneb: its notice and license are installed with it as `DenebUpscale-LICENSE.txt`. The images in `docs/images` are rendered from synthetic data (`tools/make_demo.py`), CC0 photos from Wikimedia Commons (`adjust.webp`, and the `guide-*.webp` pictures of the colour guide: `tools/make_color_guide.py`), an AI-generated portrait (`Art_Nouveau_goddess.png`, for `color.webp`, `manual-window.webp`, `manual-original.webp`, `manual-histogram.webp` and the guide), a CC0 camera RAW file from [rawdb.dnglab.org](https://rawdb.dnglab.org) (`manual-tags.webp`), a page of Winsor McCay's *Little Nemo in Slumberland* of 3 December 1905 (`manual-comic.webp`, public domain), frames of a line-scan camera supplied by the author (`continuous-scan.webp`), pages of "Craphound" from [*Cory Doctorow's Futuristic Tales of the Here and Now*](https://archive.org/details/CoryDoctorowsFuturisticTalesOfTheHereAndNow) (IDW Publishing, 2008; adapted by Dara Naraghi, art by Paul McCaffrey; [CC BY-NC-SA 3.0 US](https://creativecommons.org/licenses/by-nc-sa/3.0/us/), which goes for the picture `continuous-comic.webp` too), NASA's Carina Nebula mosaic of the Roman Space Telescope (`zoom.webp`: NASA, STScI, Caltech/IPAC; `tools/make_screenshots.py`), two public-domain pictures from Wikimedia Commons (`upscale.webp`: the [Paris map of 1739](https://commons.wikimedia.org/wiki/File:1739_map_of_Paris_by_Michel-%C3%89tienne_Turgot_and_Louis_Bretez.jpg) and the Google Art Project's [The Starry Night](https://commons.wikimedia.org/wiki/File:Van_Gogh_-_Starry_Night_-_Google_Art_Project.jpg); `tools/make_upscale_demo.py`) and a breast tomosynthesis series of the NCI Imaging Data Commons (`dicom.webp`: collection ea1141, CC BY 4.0, [DOI 10.7937/2bas-hr33](https://doi.org/10.7937/2bas-hr33); `tools/make_dicom_demo.py`). `wsi.webp` is a recording of Deneb's window with two slides of the CAMELYON16 data set (Computational Pathology Group, Radboud University Medical Center; CC0 1.0, [DOI 10.1093/gigascience/giy065](https://doi.org/10.1093/gigascience/giy065)).
