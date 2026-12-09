# Deneb: Formats

**English** | [한국어](formats.ko.md) · [README](../README.md)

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
| TIFF / BigTIFF | `.tif` `.tiff` | libtiff (compressed strips/tiles decoded in parallel; every page of a multi-page file) |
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

Multi-page TIFF files open on their first page, exactly like a single-page file, and the title and the status bar
show the page (`page 3/12`). The keys of animation frames work on pages: `.` / `,` (or Ctrl+PageDown / Ctrl+PageUp)
go to the next / previous page, Ctrl+Home / Ctrl+End to the first / last, and `P` plays them one after another
(at least 0.1 s each, back to the first after the last). Pages may differ in size, bit depth and compression. Each page
is decoded like a file of the folder: the next two pages the way you are going and the one before are decoded ahead,
and a later page maps the file and reads only its own part of it (a stack of several GB is never read whole for each
page). Zoom, ROI and channel stay when the next page has the same size; tone and colour adjustments are kept per page.
Save writes the page on screen (`name_p3.png`); saving over the multi-page file itself is refused, because only that
page would be left. Ctrl+Home / Ctrl+End also go to the first / last frame of an animation.
