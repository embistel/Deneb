# Deneb: Formats

**English** | [한국어](formats.ko.md) · [README](../README.md)

## Formats

| Format | Extensions | Decoder |
|---|---|---|
| HTJ2K / JPEG 2000 Part 15 | `.jph` `.jhc` `.j2c` | nvJPEG2000 (GPU) / OpenJPH (CPU, tile-parallel); lossless ones of 1 or 3 components from 2 MP also OpenJPH on every thread with the integrated GPU (Intel, unified memory) inverting the wavelet, with OpenJPH's pixels |
| JPEG 2000 | `.jp2` `.j2k` `.jpc` `.jpx` `.jpf` | nvJPEG2000 / OpenJPEG |
| JPEG XL | `.jxl` | libjxl (Deneb's build carries patches: a faster loop for lossless images, with the same pixels, the integrated GPU taking the last steps, and the 1/8 picture given early); a large lossy image or recompressed JPEG (from 20 to 60 MP, by the CPU's threads) shows its 1/8 picture while the rest is decoded; still 8-bit colour images of 8 MP to 1 gigapixel share the decode with the integrated GPU (Intel, unified memory): a recompressed JPEG's IDCT and colour, with the pixels libjpeg-turbo decodes from the original JPEG, and, on a CPU of 4 threads or fewer, a lossy sRGB image's XYB to sRGB conversion, nearly all within a level of libjxl's (rarely 5, in the dark channel of saturated colours) |
| AVIF | `.avif` `.avifs` | libavif + dav1d (the colour conversion in bands at once, the pixels libavif gives); still 8-bit 4:2:0 images of 2 MP to 16384 px a side without alpha or film grain also on the integrated GPU's hardware AV1 decoder (Windows' AV1 Video Extension), with the same pixels |
| HEIC / HEIF | `.heic` `.heif` `.hif` | libheif + libde265 (DLL); an 8-bit 4:2:0 image without alpha or crop is taken as YCbCr and converted in bands at once with libyuv (chroma interpolated, as libavif does). Such images of 2 MP to 16384 px a side, one HEVC picture or a grid of them, also on the integrated GPU's hardware HEVC decoder (Windows' HEVC Video Extension), put together and turned there, with the same pixels |
| WebP | `.webp` | libwebp (Deneb's build: a picture of a quarter of a megapixel or more decoded on several threads, a lossy one's bitstream read row after row while the other threads reconstruct, loop-filter and convert the rows read, each row a little behind the one above, a lossless one's pixels read while the others transform and convert them in bands of 16 rows; 46 MP on 32 threads: lossy 0.15 s where 1.7.2 took 0.47 s, lossless 0.37 s (0.61), on 4 threads 0.15 s and 0.38 s, on one thread as before; an animation's large frames too; the same pixels and errors) |
| JPEG (8/12-bit, lossless) | `.jpg` `.jpeg` `.jpe` `.jfif` | libjpeg-turbo (EXIF orientation applied, large files decoded in parallel strips; up to 65535 px a side, where libjpeg and Windows stop at 65500); nvJPEG (GPU) for 8-bit photos from 8 MP, progressive from 1 MP, that fit in video memory, except baseline ones with restart markers (faster on the CPU); the integrated GPU's hardware JPEG engine (Intel, unified memory) for baseline 4:2:0, 4:2:2 and gray ones from 2 MP up to 16384 px a side, without restart markers; CMYK (and YCCK) kept as their four inks (see [CMYK](#cmyk)) |
| JPEG-LS | `.jls` | CharLS |
| PNG / APNG | `.png` `.apng` | libspng (16-bit, sBIT: kept as the bit depth when the samples fit in it; scaled to 16 bits, as an HDR capture's are, they are read as 16-bit); a non-interlaced image of 8 or 16 bits a sample (or 8-bit palette, without a tRNS colour key) from 256 KB of rows up has its image data inflated at once by libdeflate and its rows unfiltered on every thread, each row a block behind the one above (46 MP of RGB on 32 threads: 0.14 s where libspng took 0.44 s; on one thread 0.28 s; 321 MP: 0.88 s, was 2.82 s; the same pixels); APNG frames composited by Deneb |
| TIFF / BigTIFF | `.tif` `.tiff` | libtiff (strips/tiles decoded in parallel, uncompressed ones read straight from the file; JPEG tiles shared with nvJPEG and the integrated GPU's JPEG engine where that is faster, JPEG 2000 tiles with nvJPEG2000; every page of a multi-page file; integer samples of 8 to 64 bits, 16/24/32/64-bit floats, complex samples as their amplitude; LERC, and JPEG XL / JPEG 2000 tiles through Deneb's own decoders). GeoTIFF / Cloud Optimized GeoTIFF: overviews and masks are not pages (a large page shows its overview first; one too large for the memory is [read in tiles](#very-large-tiff)), a mask makes pixels transparent, GDAL_NODATA makes samples undefined (NaN; an RGB picture's pixels transparent), extra bands (NIR, SAR VH ...) are not taken for alpha; 8/16-bit CMYK kept as its four inks (see [CMYK](#cmyk)) |
| OpenEXR | `.exr` | tinyexr (Deneb's build: an image's scanline blocks or tiles decoded on every thread, ZIP blocks inflated by libdeflate, a scanline image's rows put straight into the picture as they come; 46 MP of half RGB on 32 threads: ZIP 0.12 s where 1.7.1 took 1.84 s, PIZ 0.16 s (2.06), tiled ZIP 0.19 s (2.13), RLE 0.18 s (1.44), uncompressed 0.19 s (0.95); on one thread ZIP 1.49 s (2.04); the same pixels and errors). A scanline image of half R, G, B (and A), from 2 MP, also with the integrated GPU (Intel, unified memory) turning the halves into floats as the rows come in, with tinyexr's floats: 46 MP uncompressed 186 → 95 ms, ZIP on 4 threads 411 → 311 ms (on 20 threads or more ZIP and PIZ only when a buffer is kept from an earlier decode). A file's layers are its pages (below): Blender's view layers and composite (`ViewLayer.Combined.R` …), a renderer's AOVs (`diffuse.R` …), a second view (`right.R` …); the image's own R, G, B or the render (`Composite.Combined`, then a `Combined`) first. A layer of X, Y, Z (a normal, a vector) shows them as R, G, B, one of Y in gray, and every channel left over is a page of its own in gray (a depth `Z`). Until 1.7.2 only a file with R, G and B or with one channel opened. A file of one channel and a gray page are made gray straight away, without writing RGBA first: 46 MP of one half channel 40 ms where 1.7.2 took 110 (96 through the iGPU), a depth page of a 46 MP layered file 161 ms |
| QOI | `.qoi` | built in (a file whose header says its channels are linear, colorspace 1, is shown as linear light) |
| PNM / PAM / PFM | `.pgm` `.ppm` `.pbm` `.pnm` `.pam` `.pfm` | built in (16-bit, float) |
| BMP | `.bmp` `.dib` | built in (gray palettes stay gray) |
| GIF | `.gif` | built in |
| PSD | `.psd` | RGB: stb_image. Gray (a duotone as its gray) and CMYK, 8/16-bit, raw or RLE: built in, the rows on every thread, CMYK kept as its four inks (see [CMYK](#cmyk)). The ICC profile among the image resources (ID 1039) is used (see [PSD and DDS](#psd-and-dds)) |
| TGA, HDR | `.tga` `.hdr` `.pic` | stb_image |
| FITS | `.fit` `.fits` `.fts` `.fz` | built in (8/16-bit and float, BZERO / BSCALE / BLANK, every image HDU and cube plane a page, Bayer frames debayered, tile-compressed images: RICE_1, GZIP_1, GZIP_2) |
| DICOM | `.dcm` `.dicom` | built in (uncompressed, deflated and RLE pixel data; every frame a page); compressed frames through the decoders above: JPEG, JPEG-LS, JPEG 2000 / HTJ2K, JPEG XL |
| SVG | `.svg` `.svgz` | lunasvg (CPU; drawn to pixels once, text in the installed fonts) |
| Camera RAW | `.dng` `.cr2` `.cr3` `.crw` `.nef` `.nrw` `.arw` `.srf` `.sr2` `.orf` `.ori` `.rw2` `.rwl` `.raf` `.pef` `.ptx` `.srw` `.iiq` `.cap` `.3fr` `.fff` `.mrw` `.mdc` `.x3f` `.mef` `.mos` `.erf` `.dcr` `.kdc` `.k25` `.sti` `.bay` `.ari` | The camera's embedded picture (Settings > Camera RAW > Develop RAW files off, the default); developed: LibRaw (DLL) unpacks, Deneb's shader demosaics Bayer RAW in real time (16-bit sRGB, camera WB, embedded preview first; other sensors developed by LibRaw; WIC fallback) |
| DDS | `.dds` | DirectXTex: legacy bit masks and FourCCs, DX10 headers, BC1 to BC7, 8/16-bit, packed and float formats; the top level of the first face, array item or slice, its blocks or pixels converted in bands on every thread. Half and float colour (BC6H too) is scRGB, shown as HDR. Windows Imaging Component for a file DirectXTex does not read (see [PSD and DDS](#psd-and-dds)) |
| JPEG XR, ICO, … | `.jxr` `.wdp` `.hdp` `.ico` `.cur` | Windows Imaging Component (JPEG XR float, half and fixed-point: scRGB, shown as HDR) |
| Comic books | `.cbz` `.cbr` `.cb7` `.cbt`; `.zip` `.rar` `.7z` `.tar` when opened by name | built in: the archive's directory and what is stored, deflate through libdeflate, LZMA / LZMA2 through liblzma, zstd; compressed RAR through Windows' own archive library (`archiveint.dll`). Every picture in it, of any format in this table, is a page (see [Comic books](#comic-books)) |
| OpenRaster | `.ora` | its merged picture (`mergedimage.png`), not its layers; the small thumbnail in it where a program left that out (early versions of MyPaint) |
| gzip / zstd wrapped | `*.gz` `*.zst` | libdeflate (parallel) / zstd |

Formats are detected from the file signature, not the extension (SVG, which has none, from its root element).

Camera RAW files open through LibRaw (`raw_r.dll`, delay-loaded). With Settings > Camera RAW > Develop RAW files off (the default) a file
opens as the picture the camera embedded in it (JPEG, JPEG XL or bitmap, its longer side 320 px or more and matching the image's
aspect ratio), as the camera rendered it, and its sensor data is not unpacked at all; a file without one is developed
as below. With Develop RAW on, Deneb displays that picture immediately while the sensor data is unpacked (a RAW read
ahead too, so moving to one still developing shows its picture). The option decides whether a RAW is developed as it
comes in: with it off, View > Redevelop RAW develops the RAW on screen (one shown as its embedded picture), and it stays
developed until Deneb closes; turning the option off keeps the RAWs already developed.
Bayer files (nearly every camera) are not demosaiced on the CPU at all. LibRaw only unpacks the mosaic (2 B per
pixel) and hands over the black level, camera white balance, colour matrix and brightness curve; Deneb's Direct3D
pixel shader applies them and demosaics into 16-bit sRGB in real time as it draws, at full resolution from 50% up
and through a half-resolution, already demosaiced mipmap below. So the time to open a file is the time to unpack it
(a 24 MP DNG: about 0.2 s, where a full develop on the CPU took 4 to 5 s), and zooming, panning and adjusting a
24 MP file are as immediate as on any other image. The filter is edge-directed with a colour-difference median
stage, in the manner of AHD: a pixel's red and blue, less its green, are the median of its own estimate and those
of the eight sites around it. Until 1.7.1 its own went in with red and blue the other way round; against seven
cameras' own pictures mosaicked again and demosaiced, giving it its own colours lowered the mean CIE76 error in six by
1–5% (the seventh, a 480 x 320 picture, came out 1% higher) and in strong colours (chroma over 40) by 4–13%, and
left a little more false colour on flat grey (3–8%); in the two files compared, 7% and 19% of a develop's pixels
changed by more than two levels of 8 bits. The values shown under the cursor and in the pixel grid, and what saving, copying,
measuring and `deneb-cli` produce, come from the same filter run on the CPU, so they match what is on screen.
A DNG whose sensor data is cut into tiles, each its own lossless JPEG (of the files tried: the Pixel 8 Pro's, the
iPhone 12 Pro's, the Sigma fp's and the Adobe DNG Converter's), has its tiles unpacked at once on as many CPU
threads as `max-threads` allows, by a patch to LibRaw that gives the same values: on a 32-thread PC `deneb-cli`
decoded a 50 MP phone DNG in 0.17 s, 1.9–2.2 s with its tiles unpacked one after another. A DNG that is one JPEG
with restart markers (the Galaxy S23 Ultra's) is unpacked the same way, an interval between two markers to a
thread: 0.45–0.52 s to decode where it took 1.4–1.7 s.
A compressed NEF (Nikon's lossless or lossy compression) can only be unpacked one code after another, each following
on from the last; a third patch reads those codes from the file's buffer 64 bits at a time, where LibRaw takes them
a byte at a time through its stream, with the same values. On the same PC the unpack of a 45 MP Z 7II file went from
1.17 s to 0.27 s, and of a 24 MP Z 5 file from 0.62 s to 0.14 s (the best of five runs).
Sony's lossless ARW keeps its sensor data in tiles, each its own lossless JPEG, which LibRaw unpacked one after
another; a fourth patch unpacks them at once on all threads with the DNG patch's code, and unpacks on all threads the
rows of Sony's lossy ARW and the 16-row steps of Panasonic's newer RW2 too (each stands on its own). A fifth reads a
PEF's codes from the file's buffer 64 bits at a time, as the third does for a NEF. The values, and the data errors a
damaged file reports, are LibRaw's own: checked on 170 copies cut short or with bytes changed. On a 32-thread laptop
(i9-14900HX) the unpack (the best of five runs) of a 50 MP Sony A1 lossless file went from 0.73 s to 0.04 s, of a
33 MP A7 IV lossless file from 0.44 s to 0.02 s, of an A1 lossy file from 0.16 s to 0.01 s, of a 47 MP Panasonic S1R
file from 0.11 s to 0.01 s and of a 36 MP Pentax K-1 II file from 0.41 s to 0.10 s; `deneb-cli bench` decoded them
(Develop RAW, lens correction on) in 0.10 s where 1.7.1 took 0.84 s, 0.07 s (0.52), 0.07 s (0.25), 0.07 s (0.18) and
0.13 s (0.45), the Sony files reading the camera's smaller preview for the colour match and the lens correction taking
about half the time it did (both below).
A sixth patch unpacks the other compressed formats on all threads. Canon's CR2 (one lossless JPEG; its sRAW and mRAW
hold YCbCr), a lossless DNG that is one JPEG without restart markers (the Ricoh GR III's), Canon's CRW, Pentax's PEF
and Sony's first ARW (the A100's) can only be read one code after another: each
thread reads a piece of the codes from a guessed start, the pieces are joined where they meet the codes read from the
true start (a piece that does not meet them is read again), and the rows are worked out from the codes on all threads.
Olympus's ORF has no break between rows either: one thread finds where each row starts, taking the codes from such
pieces where they have fallen into step, while the other threads decode the rows it has found. The rows of Samsung's
SRW, Phase One's IIQ and Kodak's DCR start at places known from the start, or found by a quick walk over the bits, and
are decoded at once (a row that predicts from the rows above going only as far as they have); Panasonic's older RW2 a
14-pixel block to a thread (each starts afresh and takes 128 bits); Fujifilm's compressed RAF and Canon's CR3 read
their bits straight from the file's buffer, on a thread for each of their strips or colour planes. The values are
LibRaw's own: the 37 files of `tools/fetch_rawset.py` (every compressed format LibRaw unpacks on the CPU that
raw.pixls.us has a file of) give the same pixels, and 34 copies of each, cut short or with bytes changed, the same
pixels and data errors, but for damaged CR3 and RAF copies that LibRaw itself reads differently from run to run (its
threads) or from build to build (untouched LibRaw built with /O1 instead of /O2 reads them as the patched one does), and
the error's place in the file, which a CR3 or RAF read from the buffer no longer moves (Deneb does not use it). On the
same laptop the unpack of a 22 MP 5D Mark III CR2 went from 0.33 s to 0.015 s, of a 5DS R mRAW from 0.77 s to 0.06 s,
of a 24 MP GR III DNG from 0.33 s to 0.02 s (`deneb-cli bench` 0.07 s, 1.7.2 0.36 s),
of a 6 MP 10D CRW from 0.09 s to 0.015 s, of the K-1 II PEF from 0.10 s to 0.02 s, of a 20 MP OM-1 ORF from 0.44 s to
0.04 s (E-M1 III: 0.35 s to 0.09 s), of an 80 MP IQ180 IIQ from 0.54 s to 0.03 s, of a 28 MP NX1 SRW from 0.23 s to
0.03 s, of a 14 MP DCS Pro 14N DCR from 0.08 s to 0.01 s, of a 26 MP X-T3 RAF from 0.16 s to 0.08 s and of a 45 MP R5
CR3 from 0.12 s to 0.08 s (C-RAW 0.13 s to 0.09 s).
The same patch decodes on all threads the tiles of a floating point (deflate) DNG, whose values it then also makes
integers on all threads, of a lossy DNG (JPEG tiles) and of Sony's YCbCr ARW (its M and S sizes: lossless JPEG of 4:2:0
or 4:2:2), each Sony tile from a copy of its bytes followed by the bytes LibRaw's one buffer holds there at that tile
(its bit reader may take them). Nikon's compressed NEF, Samsung's SRW of compression 32772 and Hasselblad's
compressed 3FR go the way of PEF: the codes read in pieces on all threads, the NEF's rows from its first predictions
and through its curve, the 3FR's two codes and two differences a pair of pixels read by a coder of their own (psv 11,
which adds half the change two rows up, by blocks of columns). A lossy NEF that changes tables part way down has its
codes below that row placed instead: there every code with its bits is as long as the others but the longest, which
start with as many ones, so where those start is found on all threads and the true codes are stepped from one to the
next. Each strip of Panasonic's C8 RW2 (GH6, S5 II, G9 II and later), which LibRaw decoded a thread to a strip, is read
in pieces on all threads as well, its rows worked out from each row's first four values. These were tested on files
that `tools/make_rawsynth.py` writes (LibRaw reads its Sony, NEF, SRW and 3FR files back to the pictures they were made
from; its C8 files are random bits in a real RW2's frame, read as unpatched LibRaw reads them) and on the camera files
of `tools/fetch_rawset.py` (a Z 8 lossless and a D850 lossy NEF, a Nikon 1 J5 and a D3400 NEF that change tables
part way down, a G9 II C8 RW2, an A7 IV medium-size ARW and a CFV 3FR): the same pixels, and for 34 damaged copies of each the same pixels and data errors, also for floats that are NaN,
infinite or negative, a JPEG tile larger than a tile or in gray, Sony tiles whose byte counts were cut short (LibRaw
then reads past them), NEF and SRW values the loop reports and C8 strips that end just short of the 64 bits LibRaw
reads at their last code. The unpack of an 8000x6000 floating point DNG went from 0.60 s to 0.06 s, of an
8192x5464 lossy DNG from 0.23 s to 0.05 s, of a 6000x4000 Sony YCbCr ARW from 0.35 s to 0.03 s, of a 45 MP 14-bit
lossless NEF from 0.14 s to 0.02 s (lossy 0.26 s to 0.03 s, with a split 0.13 s to 0.05 s), of a 20 MP SRW from
0.30 s to 0.016 s, of a 51 MP 3FR from 0.55 s to 0.06 s (psv 11: 0.62 s to 0.10 s) and of a 47 MP C8 RW2 of five
strips from 0.15 s to 0.05 s; `deneb-cli bench` took 0.11 s for the floating point DNG where 1.7.2 took 0.64 s, 0.05 s
for the NEF (0.17; lossy 0.06 s, 0.28; with a split 0.08 s, 0.15), 0.05 s for the SRW (0.33), 0.10 s for the 3FR
(0.58; psv 11 0.15 s, 0.64) and 0.18 s for the C8 file (0.26; most of the rest its development and lens correction on
the GPU), and 0.20 s (0.70) and 0.13 s (0.71) for the lossy DNG and the Sony file, which LibRaw develops on the CPU
(below). Of the camera files the unpack of the Z 8's went from 0.15 s to 0.02 s, the D850's from 0.12 s to 0.02 s, the
J5's and the D3400's (21 and 24 MP, 12-bit, split at rows 1555 and 3832) from 0.06 s to 0.02 s and from 0.07 s to
0.016 s, the G9 II's (25 MP) from 0.15 s to 0.03 s, the A7 IV's from 0.22 s to 0.03 s and the CFV's (17 MP) from 0.17 s
to 0.02 s; `deneb-cli bench` took 0.10 s for the Z 8's where 1.7.2 took 0.21 s, 0.06 s (0.15), 0.06 s (0.08),
0.06 s (0.10), 0.09 s (0.20), 0.13 s (0.42) and 0.06 s (0.21).
Fujifilm's X-Trans files are demosaiced on the GPU, by Markesteijn's filter in one pass worked out as LibRaw works
it out (the same values, but beside the lines where LibRaw's 512-pixel tiles meet): a 40 MP X-Trans file took
1.4–1.6 s to open on a 32-thread PC with an RTX 3090, 3.7–4.6 s when LibRaw demosaiced it on those threads, its
embedded preview shown meanwhile. Files with another sensor layout (Fujifilm's SuperCCD, Foveon, a 4-colour CFA,
monochrome or LinearRaw DNG: a phone's, or a converter's already demosaiced), Canon's sRAW / mRAW (stored by the
camera as YCbCr, smaller), Phase One's (a sensor calibrated per row and column), and X-Trans files without a
Direct3D 11 GPU or with Settings > Performance > GPU codec off (`deneb-cli --cpu`), are developed by LibRaw itself with AHD
demosaicing (X-Trans: Markesteijn's, one pass), on as many CPU threads as `max-threads` allows. These and X-Trans
files open as RGB (gray: monochrome), and `Ctrl+5` has no sites to show for them. LibRaw's own steps around the
demosaic (the copy into its image, the black level, the white balance, the colour conversion and the 16-bit picture
through the gamma curve) ran on one thread and took 4 to 11 times as long as the unpack; a seventh patch runs them on
all threads, with the same values (each step works on each value alone; its sums are of whole numbers). On the same
laptop `deneb-cli bench` took 0.16 s for a 5DS R mRAW where 1.7.2 took 1.06 s, 0.07 s for a 5D Mark III sRAW (0.40),
0.20 s for an 8192x5464 lossy DNG (0.70), 0.13 s for a 6000x4000 Sony YCbCr ARW (0.71) and 0.77 s for an X-T3 RAF
with `--cpu` (1.00). The patch also has LibRaw copy an X-Trans mosaic at half size (Deneb's quick picture) two rows a
step, as one thread does: both rows go to one row of the image and some 2x2 squares hold a colour twice, so the value
kept had been whichever thread wrote last, different from run to run.
When the file also holds the camera's own picture at half its size or more (the full-size JPEG of Sony's ARW,
Canon's CR2, Nikon's NEF or Pentax's PEF, a smaller one in Fujifilm's RAF or OM System's ORF; in many DNGs the one
the camera or the converter made; not in the CR3 files tried), that picture is the file's second page:
the title reads `page 1/2` and the status bar's bar of pages has two blocks, `Ctrl+PageDown` shows it (as the camera made it: its picture style, lens
corrections and crop), `Ctrl+PageUp` the RAW again. It is decoded when it is
asked for, not read ahead. A smaller preview is no page: it stands in while the RAW opens, and makes the thumbnails. Explorer thumbnails extract the embedded thumbnail directly and
fall back to a fast half-size 8-bit develop only when a file carries none. Saving writes PNG, TIFF, JPH, JPEG,
WebP, JPEG XL or BMP (`Ctrl+S` never overwrites a RAW) and carries the RAW's own EXIF (see
[Metadata on save](howto.md)).

A camera RAW has its lens's distortion corrected as it opens (View > Lens correction, `Shift+L`; on to start with), by
the correction the camera wrote into the file to straighten its own JPEG: Sony's (`0x7037`), Fujifilm's (`0xF00B` in
the RAF), Nikon Z's (`0x0053` in the makernote), Panasonic's and Leica's (`0x0119` in the RW2 or RWL), Canon's (`0x4015`
in a CR3's CTMD track, when the camera had its distortion correction on) and a DNG's own (its WarpRectilinear opcode, as
phones, drones and converters write it). The picture is magnified to fill the camera's frame, as its JPEG is (a Canon
with an RF lens or a compact's own keeps the picture's size, as its JPEG does, unless the corners would then come from
beyond the sensor). Bayer data is resampled before it is demosaiced, each site from sites of its own colour, so the
shader still demosaics it as it draws; X-Trans pictures and those LibRaw develops are resampled in RGB. This is done
on the GPU, on the Direct3D device of the X-Trans path (made once, after the window's own); an X-Trans picture is
corrected in its develop there, its rows read from the GPU's memory as they are developed (not brought back and sent
up again). On an RTX 3090, once the device was warm, it took 30–140 ms for 20–45 MP of Bayer data, and a 40 MP X-Trans
develop took 130–171 ms with it where it took 84–120 ms without (the first Bayer file 100–130 ms). The demosaic a
Bayer file's correction starts with reads the sites under a group of 32 x 8 once and demosaics each site of the group
once, where each pixel read its own 7x7 window and demosaiced its eight neighbours again (the same values): on an
RTX 4060 Laptop GPU it went from 27–38 ms to 11 ms for 50 MP, and the whole correction from 55 to 29–30 ms for the
47–50 MP Sony and Panasonic files and from 48 to 27 ms for a 45 MP Canon R5 file, most of what is left being the rows
going to the GPU and back. Without a GPU, or
with Settings > Performance > GPU codec off, it is done on the CPU threads: on 32 threads 615 ms for a 26 MP Sony file, 304 ms for the
40 MP X-Trans picture. Measured against the camera's JPEG of the same shot, a Sony a6700 file whose features lay 44 px
from the JPEG's (root mean square; −11% at the corners) came to 1.2 px; the other Sony, Nikon Z and Fujifilm files
tried came within a pixel of it out to 60% of the way to the corners, and 1–18 px from it in the far corners. Of
eleven Panasonic and Leica files (ten bodies; wide zooms and compacts up to 290 px off in the far corners), nine came
within 0.7 px of it at every distance from the centre and the other two within 1.4 and 1.6 px. Of five Canon CR3 files
(an R100 with the RF-S18-45 at 18 mm, an R50 V with the RF28, an M50 with the EF-M18-150 at 18 mm, a PowerShot G7 X
Mark III, an R5 in its 1.6 crop; uncorrected 0.4–82 px off, median, and up to 477 px in the far corners), four came within 0.3–1.3 px
of it (median) and the G7 X Mark III within 2.7 px. Files of other makes (OM System) and Canon's CR2 open uncorrected,
as before; vignetting and colour fringes (lateral chromatic aberration) are not
corrected. This is for RAWs that are developed: with Settings > Camera RAW > Develop RAW files off (the default) a RAW shows the camera's
own picture, which the camera has corrected.

A developed Bayer or X-Trans RAW takes its colour and tone from the camera's own picture (Settings > Camera RAW > Camera
colour; on to start with). LibRaw's develop is neutral, the camera's colour matrix and a plain sRGB curve, so it is
flatter and coloured otherwise than the JPEG the camera made of the same shot with its picture style and tone curve.
Deneb decodes the largest JPEG in the file at 1/8 size, on another thread while the sensor data is unpacked (a
smaller JPEG of the same shape beside it, at least 640 pixels across, in its place: Sony's 1616 x 1080 preview at 1/2,
which was ready before the sensor data was unpacked in the files tried, where the full-size picture took about 90 ms,
longer than the rest of the develop; the develop came out 0.3–0.8 CIE76 apart, median, and as close to the full-size picture), and sets
the flatter half of its blocks (none near black or white, none over a clipped sensor site; mapped through the
lens correction when that is off, as the camera's picture is corrected) against the same areas of the develop (a
Bayer file's mosaic, an X-Trans file's demosaiced picture before its tone curve). A 3 x 3 matrix and one tone curve
for the three channels are fitted on half of those blocks and checked on the other half, and they take the place of
LibRaw's only when they come closer to the picture (a median CIE76 difference 20% and 0.5 lower at least). On a Bayer
file the matrix goes into the shader's colour matrix and the curve becomes its tone table, so drawing costs nothing
more; on an X-Trans file they go into the pass that puts the tone curve on the picture. The info panel's debug part
(`debug_info=1`) says "colour matched to the camera's picture" on its Develop line. On a 32-thread PC the step took 11–28 ms a Bayer file, and an X-Trans
file's tone step took 20–35 ms longer with it; the picture was decoded before the unpack ended in every file tried
but a Sigma fp DNG (87 ms). Against each camera's JPEG (CIEDE2000, median of the flatter half of the 8 px blocks),
twelve cameras went from 3.0–16.7 with LibRaw's colour to 0.7–4.2: a Canon EOS R5 Mark II from 10.2 to 0.7, a Sony
ZV-E10 from 15.4 to 0.8, a Nikon Z 7II from 3.0 to 1.0, a Nikon Z 50 from 12.1 to 2.2, a Fujifilm GFX 50S II from
16.7 to 3.2, a Pixel 8 Pro DNG (whose own picture is tone-mapped region by region) from 9.8 to 4.2; ten X-Trans files
of nine cameras went from 5.3–13.0 to 0.6–2.3 (an X-T5 from 9.4 to 1.3, an X100VI from 9.2 to 1.5, an X-T1 from 13.0
to 0.6). A file whose picture is black and white (a monochrome picture style), has another aspect ratio, is too small
to compare or comes no closer is developed in LibRaw's colour, and the log (`--log`) says why. The RAWs LibRaw
develops itself (X-Trans files too, with Settings > Performance > GPU codec off) keep LibRaw's colour. A camera set to Adobe RGB
embeds its picture in Adobe RGB, whose numbers are then taken as sRGB.

An SVG has no pixels of its own, so Deneb draws it once when it is opened: scaled up to fill a 3840 x 2160 box, or
at its own size when that is larger (up to 8192 px a side). The info panel (`I`) gives the document's size and
the scale it was drawn at (`1000 x 522 at 3.84x`). Zooming in magnifies those pixels; the document is not drawn again.
Where the drawing is transparent the background colour (Settings > View > Background) shows, as a page would, not the
checkerboard that stands for the transparency of a picture; a saved PNG keeps the transparency.
Shapes, gradients, patterns, clip paths, masks, markers, `<use>`, CSS in `<style>` and embedded (`data:`) images
are drawn; filters, animation and scripts are not. Text uses the installed fonts the document names (found through
DirectWrite: per-user fonts and localized family names too), bold and italic faces included, and the font of
Windows' own text when none of them is installed; each run of text is in one font (no per-character fallback), and
the CSS `font` shorthand is not read. No file but the SVG itself is ever opened: an `<image>` that points to a
file or a URL is left out. What an SVG costs goes with the number of its elements, not with its size in pixels: an
icon or a simple chart opens in tens of milliseconds and its thumbnail takes a few, a plot with thousands of marks
takes from a few tenths of a second to seconds, and a drawing cannot be cancelled half way. So an SVG of 256 KB or
more is not prefetched (it is drawn when it is shown), and one over 8 MB gets no Explorer thumbnail. Saving goes to
PNG, TIFF, JPH, JPEG, WebP, JPEG XL or BMP (Deneb does not write SVG, and `Ctrl+S` refuses to overwrite one).

FITS, the astronomers' format, opens with its physical values (BZERO + BSCALE x the stored value). A camera's
16-bit file (BZERO 32768), and any other whose values are whole numbers from 0 to 65535, stays 16-bit; the rest is
float, where a pixel set to BLANK is undefined (NaN): drawn black, read `nan` under the cursor, left out of the
statistics and the histogram. FITS files open with the auto stretch on, the STF (`A`, see [keys](keys.md)), which
brings the faint sky of a linear gray frame up to where it can be seen (a colour picture is not stretched: it opens
with its auto colour, see below); `Ctrl+Shift+A` locks it, so the frames of a series are seen through one stretch and a cloudy or hazy one stands
out (`F7` moves it aside).
Every 2-D image of the file is a page: the image extensions of a multi-extension file (`SCI`, `ERR`, `DQ`, ...) and
each plane of a cube; three planes (NAXIS3 = 3) are one RGB picture. The info panel (`I`) gives BITPIX, the scaling,
the HDU with its EXTNAME and the row order, a `Bayer` line (the pattern, where it came from, debayered or not), and
below the rule, in place of EXIF, what the header says of the observation, a line each when it has the cards: object,
frame type, exposure (with gain and offset, or ISO), filter, camera, sensor (temperature and its set point, pixel size,
binning), telescope (focal length, f-ratio), pointing (OBJCTRA / OBJCTDEC, or RA / DEC in degrees), the plate
solution (WCS: projection, arcseconds per pixel, reference point), when it was taken (DATE-OBS, UTC; the old
DD/MM/YY form too), site, stack (NCOMBINE), focuser, observer and software. The header of the page's HDU comes first,
then the primary one; a `.fits.gz` is read from the start of what it holds. Rows are drawn as the FITS convention has them, the first row at the
bottom (as DS9 and Siril show them), unless the header says `ROWORDER = 'TOP-DOWN'`, as NINA, SharpCap and other
capture programs write. A colour camera's raw frame (BAYERPAT) is debayered (bilinear) and shown in colour. The
colour picture, as a three-plane one, is not stretched: it opens with its auto colour (`T`), an adjustment of R, G
and B curves that takes each colour through its own STF (window and midtones curve from that colour's statistics), so
the sky comes out grey rather than as green as the sensor saw it and the faint detail is lifted. The status bar shows
`Adj Curve (R G B)`; `Ctrl+Z` takes it off (the picture as stored, linear), the tone levels (`H`) and the curves (`C`)
go on from it, and nothing is written to the file or its XMP unless you save or edit further. Adjust > Auto colour on
open (or Settings > Colour, `fits-auto-color` in `Deneb.ini`) turns it off; `T` then gives the same by hand, also of a
selected region by that region's own statistics. To see a series through one adjustment, as `Ctrl+Shift+A` does for gray
frames, press `T` on one frame (its auto colour becomes the quick colour) and `E` (Quick colour apply) on the next. One channel alone (Ctrl+1..3) and the sites (Ctrl+5,
Ctrl+6) are stretched, each colour by its own statistics. The pattern is
placed at the top left of the rows in top-down order and moved by XBAYROFF / YBAYROFF (the rule under which all of
Han Kleijn's reference frames come out right). A
file whose greens are on the other diagonal than its BAYERPAT says (written bottom-up without ROWORDER) is read a
row over, and the info panel says so. Such a frame is seen as a camera RAW is: in colour, and as its sensor sites
with `Ctrl+5` (each in its filter's colour) or `Ctrl+6` (in grey, all through one window: the values as the sensor
took them), from 100% up, the readout giving the site's own value. `Ctrl+Shift+B` picks the pattern in place of
the file's, also for a frame with no BAYERPAT (the info panel says when one looks like a Bayer frame); a grey frame
given one is shown as its sites, `Ctrl+0` showing its colours. A tile-compressed
image (fpack's `.fz`, or a compressed HDU in any FITS file) opens like the others when its tiles are RICE_1, GZIP_1,
GZIP_2 or NOCOMPRESS, floats quantized (with or without the subtractive dither) or kept lossless; the info panel says
which, and only the tiles of the page on screen are unpacked. Tables, random groups and HCOMPRESS_1 or PLIO_1 tiles
are not read; the error says which it is. A `.fits.gz` opens like any gzip-wrapped file. Deneb does not save images as FITS, but it keeps point tags (`D`) in the FITS file itself,
as the FITS way has them rather than in XMP: a REGION binary table (the ASC FITS region convention that DS9, CIAO and
astropy's `regions` read) appended after the HDUs, a `POINT` row per tag at its pixel position (FITS convention:
1-based, X to the right, Y up the rows as stored, so a bottom-up file's top is the high Y) or, for a rectangle, a `BOX`
row with its centre and its full width and height in pixels, each label as `TEXTn` in
that extension's header (`\uXXXX` for what is not ASCII). The pixels and the other HDUs are never touched: a change
cuts the old table off the end and appends the new one, taking the last tag away takes the table away and leaves the
file byte for byte as it was, and `EXTEND = F` becomes `T`. The rating and an adjustment kept aside stay in the
`name.fits.xmp` sidecar, as do the tags of a `.fits.gz`, of a read-only file and of one whose REGION table is
someone else's (other shapes than points and upright boxes, or not the last HDU), which is left as it is. Tags a sidecar held before go
into the file at the next change. Its Explorer thumbnails (`.fit`, `.fits`, `.fts`, `.fz`, `.fits.gz`)
are drawn as the file opens: a gray frame in the auto stretch; a colour picture with its auto colour, each colour's
STF; a Bayer frame binned 2x2 into colour rather than debayered.

DICOM, the files of medical imaging, opens with the values the modality measured: the stored values (Bits Stored of
them, signed when Pixel Representation says so) through Rescale Slope / Intercept, so a CT's are Hounsfield units.
When that turns every value the stored bits can hold into a whole number from 0 to 65535 (most radiographs and
mammograms), the image stays 8- or 16-bit; otherwise (a CT's intercept of -1024, a signed MR) it is float. It opens
through the file's own window, its first Window Center / Width (or a VOI LUT's range), as DICOM viewers show it (the
`Window` tag); a file without one opens at full bit depth as any other image does (a float one over its min..max). `A`
turns the auto stretch on and off, and the colour bar's ends (View > Colour map > Display colour map) set a window by hand,
kept as the frames are paged through; while the stretch is another window, the file's is the faint bracket beside the
bar. The info panel lists the file's windows. MONOCHROME1, and a Presentation LUT Shape of INVERSE, are shown inverted. Colour is RGB: YBR_FULL and YBR_FULL_422 converted, a palette (a segmented one too) looked up. A JPEG frame's
colour follows its markers (JFIF, Adobe, component IDs 1,2,3 or `R`,`G`,`B`), so GDCM's YCbCr written under RGB
shows right; one whose markers say nothing is RGB when the header says RGB, where libjpeg alone would take YCbCr. Read:
Implicit and Explicit VR, little and big endian, Deflated, Encapsulated Uncompressed and Deflated Image Frame data,
RLE (decoded by Deneb, its segments side by side), JPEG baseline, extended and lossless (libjpeg-turbo; nvJPEG where
it takes a `.jpg`), JPEG-LS (CharLS), JPEG 2000 and HTJ2K (nvJPEG2000, OpenJPH, OpenJPEG) and JPEG XL (libjxl).
A multi-frame file's frames are its pages, as a multi-page TIFF's are (below): each frame is decoded on its own,
found through the Basic or Extended Offset Table or by where each codestream starts, and the file is mapped, so a
300 MB tomosynthesis series shows its first frame without being read whole. An Enhanced object's window and rescale
are the frame's own functional groups', else the shared ones. The info panel gives, in place of EXIF, what the
header says of the picture: modality, equipment, body part, study, series, date, exposure, pixel size, windows,
rescale, pixels, encoding and frames; never the patient's name, ID or birth date. Files without pixels (structured
reports, RT plans, a DICOMDIR) are refused with what they are. Not read yet: a whole-slide image's tiles (refused),
video (MPEG-2, H.264, HEVC), 32-bit colour, overlays and the Modality LUT Sequence; a VOI LUT is shown as its range
and SIGMOID as LINEAR. A file without the 128-byte preamble opens when its name ends in `.dcm` or `.dicom`. Its
Explorer thumbnails are drawn as it opens (through its window, else full bit depth), inverted where the file is.

A map (GeoTIFF, or any picture with a world file) is placed on the Earth as GDAL places it: the GeoTIFF keys
(EPSG codes and user-defined projections, ModelTiepoint / PixelScale / ModelTransformation, PixelIsPoint, GCPs), the
`.aux.xml` beside it (GDAL's PAM: its CRS, transform, GCPs and band metadata; ESRI's GeodataXform), and a world file
(`.tfw`, `.tifw`, `.wld`, `.jgw`, `.pgw` ...) with a `.prj`, in GDAL's order: `.aux.xml`, then the file's own keys,
then the world file. The projections are computed by Deneb (no PROJ): the EPSG table of PROJ 9.8's database is built
in (5649 projected and 690 geographic CRSs, deprecated codes included), and Transverse Mercator, UTM, Lambert
conformal (1SP, 2SP, Belgium, Michigan), Albers, equidistant conic, Mercator (A, B, Popular Visualisation), polar and
oblique stereographic, Oblique Mercator (Hotine A / B), Cassini, polyconic, Lambert azimuthal equal area, cylindrical
equal area, azimuthal equidistant, equirectangular, Equal Earth, sinusoidal, Miller, Robinson, Van der Grinten and
orthographic give the longitude and latitude PROJ gives to a fraction of a millimetre (392 files of the test set, `tools/georef_check.py`);
a datum other than WGS 84's is shifted by its Helmert. The status bar gives the latitude and longitude under the
pointer, and with Pixel value on its map coordinates too (`E 324015  N 4158985 m`); a band of physical values (GDAL's
scale, offset and unit) gives the value and the quantity (`8560 = 0.756`). The info panel's map section (the globe)
gives the CRS, projection, datum, pixel size, extent, the four corners and the centre (a link to the map), the area,
the bands and where it all came from. A map stored south up (rows from south to north) is shown north up, as GDAL's
transform would place it, and so is its thumbnail. The measure tools give lengths and areas on the ground: the
profile's line in metres or kilometres along the ellipsoid, the region's rectangle in m², ha or km². A multi-band page
(a Sentinel-2 or Landsat stack, RGB + NIR, SAR VV / VH) opens as the file says, else in natural colour when GDAL's
metadata marks three bands red, green and blue (by colour interpretation or name), else band 1 in grey; `Ctrl+B`
steps through its bands one at a time in grey, and `--bands 4,3,2` composes any three. Not placed: a geocentric
CRS, gnomonic and Laborde projections on the ellipsoid, Krovak, the New Zealand Map Grid, and ERDAS `.aux` files (not
`.aux.xml`).

**Band maths** (View > Bands). NDVI, NDWI, NDMI, MNDWI and NBR are computed from the file's own values where it says
which bands they need: GDAL's colour interpretation, band names, Sentinel-2's band codes, Landsat's file names, and an
RGB file with one more unnamed band, taken as near infrared (NAIP). Where it does not, a message says which bands are
not known, and Band maths (`Alt+B`) takes any formula: `(b4-b1)/(b4+b1)`, with `+ - * / ^`, `sqrt`, `abs`, `ln`, `log10`,
`exp`, `min`, `max`. The result is a float image like any other: its values under the pointer, colour maps, the auto
stretch, nodata left out. Formulas typed are kept in Deneb.ini. A TIFF of **complex samples** (SAR single look complex,
interferograms) opens as its amplitude, and View > Bands shows it in dB (20 log10 of the amplitude), as its phase
(-π..π) or its intensity.

**Elevation** (View > Colour map). *Shaded relief* (`Alt+R`) lights a gray image's values as heights from the upper left
of the screen, 45° high, with the slopes `gdaldem hillshade` takes (Horn's), in the units of the ground: degrees are
turned into metres at each row's latitude, a projection's metres into those on the ground, feet into metres. Alone it is
gray; over a colour map it darkens and lightens the map's colours, and the *Terrain* map (green lowlands, sand, brown,
white) is made for it. *Relief height* draws the heights 1, 2, 5 or 10 times higher, or Auto: a little more the more
ground a screen pixel covers, since slopes flatten as the picture gets smaller. Copy has the relief too; Save keeps the
values. The shader for it is made when it is first switched on, so no other picture, and no first frame, waits for it.

**Saving** a map as TIFF keeps its place: a crop, a turn, a resize or a picked band is written with the CRS and a
transform (ModelPixelScale / Tiepoint, or ModelTransformation when turned) that puts each pixel where it was, with
PixelIsPoint, nodata, and the names, scales and units of the bands written. A file of more than 3.9 GB becomes a BigTIFF. What
is shown is what is written: a band or an index picked goes in alone, and a file with more bands than are shown is
not saved over, only under another name. Rational polynomial coefficients (RPC) are not carried.

### Comic books

A comic book is an archive of pictures: a `.cbz` is a Zip, a `.cbr` a RAR, a `.cb7` a 7z and a `.cbt` a Tar. What an
archive is is told by its signature, so a `.cbr` that is a Zip inside opens too. Deneb opens it as one file of many
pages, one for each picture in it, never unpacked to the disk. Folders inside are laid flat into one row of pages named
`Folder/File1.jpg`: a folder's own pictures first, then its folders one after another, folders and files each in the
order Explorer sorts names in (`Chapter 2` before `Chapter 10`, `9.jpg` before `10.jpg`). Files that are not pictures,
those whose names begin with a dot and macOS' `__MACOSX` copies are passed over. The page on screen is named in the title bar, over the row of
thumbnails and in the info panel; its ICC profile, EXIF, lossless JPEG crop and Save as work as for the picture in a file
of its own. A plain `.zip`, `.rar`, `.7z` or `.tar` opens the same way when it is given to Deneb (dropped on it, or
chosen in Open), but is not taken up when a folder's pictures are gone through.

The first page is on screen before the rest is touched; after it the whole book is decoded in the background, from the
page on screen outwards, as far as the memory for decoded images goes, and the row of thumbnails is filled. Holding `.`
or `,` then riffles through it: see [Pages and frames](keys.md#pages-and-frames). Measured on a Core i5-10400 (12 threads)
with an RTX 4070 Ti, on a book of 240 pages (a 220 MB `.cbz` of 4 MP JPEGs made for the test, in the disk cache): the
directory read in 1.6 ms, the first page painted 54 ms after the start, all 240 decoded 1.9 s after it, and then riffled
through from the second to the last in 4.8 s without waiting for one.

Files compressed together (a solid `.cb7` or `.cbr`) can only be unpacked from the first on, which goes on in the
background from the opening: going far ahead at once waits for it. Not opened: archives that need a password, solid RAR
archives of the older format (RAR 4, which Windows' library does not unpack), archives in several volumes, and 7z or Zip
files compressed with PPMd, Deflate64 or a filter; Deneb then says which it is, and packing the pictures again as a
`.cbz` helps. Names in a Zip without the Unicode mark are read as UTF-8 when they are that, else in the computer's own
code page (CP949 on a Korean Windows). A page cannot be written back into the book: Save asks for a file.

### Very large TIFF

A TIFF is read through a file mapping (on a fixed drive), not copied into memory first. A page of 64 MP or more with
overviews shows the one that fits the screen at once, then the page itself. A page with overviews whose pixels would take
more than 2 GB, and any page whose pixels would take more than a quarter of the computer's memory (at least 2 GB) or more
than half of the memory that is free, is read in tiles: one of its overviews (up to 512 MB) stays in memory, and the strips or tiles under the window are read from the
file as you zoom and pan, the overview shown until they are there. The status bar says `(read in tiles)`. A 100000 × 100000
GeoTIFF opens in about 40 ms; a whole-slide image of 135168 × 75264 shows its first picture in about 0.2 s and takes
1.1 GB of memory, where decoded whole it took 15 s and 43 GB. Without overviews a smaller picture is made of all the
pixels as the file opens, with a progress bar. On such a picture the view, the pointer's value and coordinates, point tags,
brightness, colour, levels and curves work as on any other; Save as, Copy and Crop take a selection, read from the file at
full resolution. What needs every pixel (profiles, region statistics, saving or copying the whole) has the picture decoded
whole first, once, when it does fit in the memory, and is for a cropped part when it does not. Automatic windows, levels
and histograms are of the picture in memory. Save to leaves out a file too large for the memory and says so. Read as an
overview only, as before: old-style JPEG, and compressed strips or tiles of more than 64 MP each.

Overviews are found in three forms: the reduced images GDAL and others write, those a slide scanner pads up to whole tiles
(the padding is not shown), and pages that are the first one halved again and again without a tag saying so (they stay
pages too).

Thumbnails (Explorer's, the browse list's, the page row's) are made of the smallest overview that will do, so that of a
36000 × 36000 map takes 4 ms.

### Large JPEG and HTJ2K with little memory

A JPEG whose pixels would take more than half of the memory that is free (a progressive one: with its coefficients, two
bytes a sample more) is read in tiles as well. As the file opens it is gone through once, on all threads: that gives the
picture at 1/8, which stays in memory, and the places in the file from which the parts are decoded as you zoom and pan. Of a
progressive JPEG the first scans give the picture at 1/8, and the places are found in the background; a part asked for before
that shows once they are there. The pixels are those of the whole decode, and what works on a large TIFF in tiles works
here, the lossless crop too (of a progressive JPEG only when its coefficients fit in the free memory). Measured with Deneb
held to 2 GB: a 24000 × 21000 JPEG (158 MB), which 1.7.9 could not open so, shows its first picture in 0.5 s and takes
0.6 GB; one of 52968 × 65500 (671 MB) 1.2 s and at most 0.9 GB. Decoded whole as before: a JPEG with enough free memory for
it, and those that cannot be read this way (12-bit, lossless, arithmetic coding, a file cut short). With little free memory
fewer neighbouring files are decoded ahead, too.

An HTJ2K file (`.jph`, `.jhc`, `.j2c`) is read in tiles on the same terms. As it opens, its headers give the place of every
code block, and one of the smaller resolutions it holds anyway, 1/8, stays in memory; a part is then made of the code blocks
under it alone, so a file that is one huge tile is read in parts as well as one of many. The pixels are those of the whole
decode. Measured with Deneb held to 2 GB: a 24000 × 21000 RGB file (758 MB, lossless), which 1.7.11 could not open so, shows
its first picture in about 0.4 s and takes 0.6 GB. Decoded whole as before: JPEG 2000 that is not HTJ2K, and HTJ2K with
subsampled or signed components, a palette, or more than 16 bits.

The memory budget (Settings > Performance > Memory for decoded images) is a limit here too: a TIFF, JPEG or HTJ2K file whose pixels alone would take more
than it is read in tiles, however much memory is free.

Animated GIF, APNG, WebP, JPEG XL and AVIF play. Frame 1 opens exactly like a still image (same decode, same
prefetch, same thumbnail); once it is on screen, a background thread decodes the following frames. When the first
loop fits the memory budget (Settings > Performance > Memory for decoded images less what the files around it take; on Auto a quarter of the free
physical memory, at most 1.5 GB), every frame is kept and later loops play without decoding (1080p, 60 frames: about
475 MB; 4K, 30 frames: about 950 MB; freed as soon as you move to another file). Longer animations are decoded a few
frames ahead on every loop. Animated WebP frames are decoded several at a time. When the frames are not all kept, a
second decoder goes through the file once, below normal priority, as soon as the row of frame thumbnails is shown,
and makes every frame's thumbnail without keeping the frames; it goes on when the row hides. On a 32-thread PC, 4K
with 120 frames, the row was full in 4.9 s for a GIF and 8.4 s for a WebP while it played.

Multi-page TIFF, FITS and DICOM files and OpenEXR files of several layers open on their first page, exactly like a single-page file; the title shows the page
(`page 3/12`) and the status bar a bar of the pages (see [Pages and frames](keys.md#pages-and-frames)). The keys of
animation frames work on pages: `.` / `,` (or Ctrl+PageDown / Ctrl+PageUp) go to the next / previous page, with a row
of the pages' thumbnails along the bottom of the window, Ctrl+Home / Ctrl+End to the first / last, and `P` plays them one after another
(at least 0.1 s each, back to the first after the last). Pages may differ in size, bit depth and compression. Each page
is decoded like a file of the folder: the next two pages the way you are going and the one before are decoded ahead,
and a later page maps the file and reads only its own part of it (a stack of several GB is never read whole for each
page). Once the first page is on screen, the other pages are decoded too, at low priority, nearest first and the way
you are going first: all of them when they fit Settings > Performance > Memory for decoded images, else as many around the page on screen as fit,
following it. A DICOM file's frames decoded so go to a GPU decoder free at that moment (nvJPEG2000; for a JPEG frame
the iGPU's JPEG engine from 2 MP, nvJPEG from 8 MP), else to the CPU, so the GPU and the CPU work through them side by
side: on an i9-14900HX laptop with an RTX 4060, the 101 frames of the tomosynthesis series below decoded in the
background in 2.2 s against 2.8 to 2.9 on the CPU alone, opened at launch (the GPU still starting for the first ones),
and in 1.7 s against 2.5 with the GPU already up (`deneb-cli pages`). Smaller frames stay with the CPU, faster for them.
Thousands of small frames read ahead as quickly, a few at a time on each core: the 3597 background frames of a 187 ×
157 ultrasound loop (3600 JPEG frames in 34 MB) in 1.1 s.
Paging through them then decodes nothing; the row of page thumbnails is made from them. On a 32-thread
PC with an RTX 3090, the 104 frames of a 1996 × 2457 JPEG 2000 tomosynthesis series were all decoded 5.1 s after
launch (5.9 s while being paged through), and in four runs of 40 steps 15 ms apart from 3 s on, every frame was
ready. Zoom, ROI and channel stay when the next page has the same size; tone and colour adjustments are kept per page,
except a DICOM file's frames, one series: they share one, so it stays as they are paged through.
Save writes the page on screen (`name_p3.png`); saving over the multi-page file itself is refused, because only that
page would be left. Ctrl+Home / Ctrl+End also go to the first / last frame of an animation.

### CMYK

A CMYK JPEG (Adobe's inverted samples, YCCK included), an 8/16-bit CMYK TIFF (contiguous or planar) or an 8/16-bit
CMYK PSD is kept as its four inks: nothing is converted as it opens. It is drawn through its embedded ICC profile (lcms2, relative colorimetric
with black point compensation, made into a table of 17 steps an ink in 11 to 19 ms the first time and kept for the next
files of that profile) or, with none, through Windows' own SWOP profile (RSWOP.icm, "assumed" in the info panel).
Against lcms2 converting every pixel the colours came within ΔE 0.9 (median 0.0; 16-bit: median 0.2, at most 0.6),
where the plain formula of earlier versions was a median 28.5 off. The channels are C, M, Y and K, each shown alone as
the light it leaves, in gray; the status bar and the digits read ink percentages.
Adjustments work on the light each ink leaves of the paper, so brightening takes ink off. The curve panel has C M Y K
tabs: all four on is the master curve, one or more picks those inks' own curves, and with K shown alone (`Ctrl+4`) the
curve is K's. The colour balance (J, read as C M Y: red up is cyan down) and hue / saturation act on C, M and Y; K goes
with its own curve, the master curve, the levels and the tone, never with the colour. Auto colour (T) is not for CMYK.
A K curve is kept in the XMP (`deneb:CurveBlack`) and by Quick colour; a picture that is not CMYK ignores it.
Saving as TIFF or JPEG keeps the inks and their profile; PNG, WebP and JPH get the RGB the screen shows, as do Copy and
the thumbnails.

### PSD and DDS

A PSD in gray or CMYK now opens; until 1.7.11 only RGB ones did (stb_image reads no other). Gray (a duotone as its gray,
as Adobe's specification allows) and CMYK of 8 or 16 bits a sample, raw or RLE, are read by Deneb itself, the rows on
every thread; RGB stays with stb_image. A gray picture keeps its transparency when the file marks its first extra
channel as that (a negative layer count); other extra channels (masks, spot colours) are not shown, which the info panel
says. CMYK is kept as its four inks and drawn through the CMYK profile among the image resources, else Windows' SWOP
profile ([CMYK](#cmyk)); a gray profile there is used as any file's is. Measured on test files made for it: the samples
of all 13 (8 and 16 bits, raw and RLE, 257 × 131, an extra channel, transparency) equal the values written; gray through
a gamma 2.2 profile within 1 level of lcms2 (mean 0.07); CMYK a mean 0.16 levels from lcms2 converting every pixel, at
most 6, and drawn the same, byte for byte, as a CMYK TIFF of the same inks and profile. A file whose own CMYK profile
differs from Windows' showed that profile's name and colours, as a TIFF with it does. 192 MP of RLE gray decoded in
38 ms on 32 threads (150 on one), 64 MP of RLE CMYK in 67 ms (621). Still not opened: PSB, 32-bit, bitmap, indexed,
Lab and multichannel files, and a merged image stored with ZIP.

A DDS is read by DirectXTex (Microsoft's texture library) and only when it cannot by Windows Imaging Component, which
until 1.7.11 opened BC1 to BC3 but none of the 18 uncompressed and BC6H / BC7 test files below (RGBA 8-bit with legacy
bit masks, DX10 `R8G8B8A8_UNORM_SRGB`, `R16G16B16A16_FLOAT` among them), nor BC4, BC5, signed BC6H or BC7 sRGB. Stored
values are kept as they are (an `_SRGB` format's are sRGB, as an untagged picture's). Half and float formats of three or
four channels, and BC6H, are scRGB (BT.709, linear, 1.0 = 80 cd/m²), as Direct3D's FP16 swap chains and JPEG XR captures
have it, so they are drawn as HDR: on an SDR monitor 1.0 shows as 168 of 255 in a picture
that stays under 203 cd/m² (SDR white), and darker in a brighter one, which is tone-mapped ([How it works](howto.md)). One float channel
(`R16_FLOAT`, `R32_FLOAT`) is data, shown through its window. Measured on test files: bit-mask layouts (RGBA, BGRA and
BGRX 32-bit, RGB 24-bit, luminance, luminance and alpha), DX10 RGBA and BGRA 8-bit sRGB, RGBA 16-bit, half and float
gave the values written exactly, 5:6:5 within one level of bit replication; BC7 and BC6H (unsigned and signed) on random
blocks, every mode among them, the same bits as the GPU's own decode (Direct3D 11); BC4 and BC5 within one level of
Pillow's; BC2 and BC3 the same as Windows Imaging Component's, BC1 within one level (0.17 % of the samples). Half float
through simulated HDR output (`--hdr-display 10000,203`) came within 0.1 % of its values. A cube map shows its first
face (+X), a texture with mips its top level. 8192 × 8192 decoded on 32 threads (4): BC7 0.19 s (0.73), BC6H 0.63 s
(1.74), half float 0.22 s (0.18), BGRA 8-bit 0.27 s (0.27). Premultiplied alpha (`DXT2`, `DXT4`, or the DX10 header's
alpha mode) is shown as stored, which the info panel says. Deneb.exe grew by 203 KB; the first paint of a 20 MB PNG
stayed as it was (medians of 7 launches, 328.8 ms against 328.0).

### Colour without a profile, and gain maps

Files that say what their colours are without an ICC profile are drawn by what they say, through the same colour
management as a profile (lcms2 makes one for them): a PNG's `gAMA` and `cHRM` chunks when it has no `sRGB`, `iCCP` or
`cICP` chunk (a gamma near 2.2 with sRGB's primaries, as almost every PNG with `gAMA` has, stays as it was), and a QOI
file marked linear. A PSD's ICC profile is used as other formats' are. Measured on test files against the values they
stand for (mean error in 8-bit levels, before → after): PNG `gAMA` 1.0 23.6 → 0.1, `gAMA` 1/1.8 6.5 → 0.1, `cHRM`
Adobe RGB 2.5 → 0.05, gray `gAMA` 1.0 at 8 and 16 bits exact; QOI linear 23.6 → 0.1; PSD Display P3 1.8 → 0.0, Adobe RGB
16-bit 2.5 → 0.02. First paint of a 4000 × 3000 PNG stayed within the noise of the build before (medians of 7 launches,
320–325 ms against 323–335).

An OpenEXR file that leaves out `pixelAspectRatio`, `screenWindowCenter` or `screenWindowWidth` (ffmpeg's EXR encoder
writes none of them) opens with OpenEXR's defaults for them, as OpenEXR itself reads it; until now it did not open.

On a monitor with Windows HDR on, colours outside BT.709 (a BT.2020 PQ or HLG file's saturated ones) stay as wide as the
file has them: scRGB below 0, which Windows shows, clipped only outside BT.2020. Until now they were clipped to BT.709
first. On a BT.2020 PQ test pattern the saturated patches came within 1 cd/m² of their values, on an HLG one within
1 % (3 cd/m² at 400); SDR output is unchanged (the same bytes).

**Gain maps.** A JPEG with a gain map (Google's UltraHDR and Adobe's gain map JPEG: the map found through the MPF index
or the GContainer directory, its values in `hdrgm` XMP or an ISO 21496-1 segment) and an AVIF with one (its `tmap`
item, through libavif) open as their SDR picture, as before; the info panel has a `Gain map` line with its stops. On a monitor with Windows
HDR on, the image is decoded again as its HDR rendition once the SDR picture is on screen: that picture made linear
(through its ICC profile when it has one, else its CICP), times the map, as far as the monitor's headroom (its peak over
its SDR white) reaches, with the picture's white at the monitor's SDR white. On an SDR monitor, or with colour
management off, the SDR picture is shown; moving the window there brings it back. Save, Copy (`Ctrl+C`), a conversion by Save to, and the
thumbnails always take the SDR picture (a JPEG saved as a copy of the file keeps its map). Images over 64 MP keep the SDR picture
(the rendition takes 16 bytes a pixel).
Checked on files made for it (none from a camera or phone was at hand), on simulated HDR output (`--hdr-display`, a
full headroom and a headroom of 1.15 stops): AVIF renditions within 0.12 % (99th percentile) of libavif's own
`avifImageApplyGainMap` and within 0.1 % of the ISO 21496-1 formula; with a map of a quarter the size, scaled bilinearly at pixel
centres, within 0.1 % of the formula and 3.7 % of libavif, whose scaling differs near the map's edges. The UltraHDR
JPEGs (MPF with `hdrgm` XMP, MPF with ISO 21496-1, GContainer alone, values written per channel as an `rdf:Seq`, an EXIF turn, a Display P3
profile) came within 0.2 % of the formula. Those JPEGs were written here, so they check Deneb against this reading of
the specifications, not against a phone's files. Saving one while its rendition is shown wrote the SDR picture
(identical pixels).

**The info panel's light.** The peak, the average and the graph ([what each line says](color.md#10-what-the-info-panel-says-of-colours-and-light))
are measured beside the picture while the panel is up, from at most about 2 million pixels; the pictures read ahead get theirs
ahead too, so going through a folder the panel has it with the picture. Checked against every pixel
worked out with other decoders and numpy: scRGB JPEG XR and JPEG XL and PQ AVIF, JPEG XL and PNG screenshots of 3840 × 2160 had the
peak and the average within 0.05 %, HLG JPEG XL and PNG patterns and OpenEXR files the same numbers; PQ and HLG HEIC and AVIF files
made for it were within 0.4 % (the brightest pixel 1.1 %) of ffmpeg's decoding, and a JPEG's and an AVIF's gain map within 0.05 % of
the formula. It took 8 to 16 ms for 8 megapixels on a 32-core Xeon, 15 to 26 ms held to 4 of its processors, and 7 to 9 ms for a PQ
PNG of 177 megapixels. The first picture came up as fast as in 1.8.9, within
the noise (medians with the panel on, 8 to 10 runs each: HDR AVIF 872 ms against 889, HDR PNG 325 against 325, 24-megapixel
JPEG 190 against 183).
