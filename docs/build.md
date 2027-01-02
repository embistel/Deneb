# Deneb: Building

**English** | [한국어](build.ko.md) · [README](../README.md)

## Building

Requires Visual Studio 2022 (C++), vcpkg and, optionally, CUDA 13 + the nvJPEG2000 SDK (nvJPEG, part of the CUDA
Toolkit, then decodes JPEG on the GPU as well).

```powershell
$env:VCPKG_ROOT = "D:\Dev\vcpkg"   # your vcpkg clone
$env:DENEB_NVJPEG2K_ROOT = "D:\Dev\nvjpeg2k-0.12.0\libnvjpeg_2k-windows-x86_64-0.12.0.58_cuda13-archive"   # optional
.\build.cmd
```

Outputs go to `build\release\`: `Deneb.exe`, `DenebThumb.dll`, `DenebUpscale.dll`, `deneb-cli.exe`, `deneb-mkjph.exe`,
`DenebSetup-<version>.exe`. Dependencies are built by vcpkg from `vcpkg.json` (manifest) and
`triplets/x64-windows-deneb.cmake` (static libraries + static CRT; only libheif/libde265 and LibRaw are DLLs). Without
nvJPEG2000, JPEG 2000 and JPEG are decoded on the CPU only. `DenebUpscale.dll` (`src\upscale\`) holds all there is to
upscaling, the weights of its two networks among it (`tools\make_upscale_weights.py` makes `res\upscale_fast.bin` and `res\upscale_detailed.bin` of the published ones): `Deneb.exe` neither links it nor needs it, and loads it when a view is first
upscaled or an image is enlarged with it for a file. It is an option of the installer, unticked: without the DLL beside it Deneb shows nothing of upscaling
(`UpscalerInstalled`, `src\settings.cpp`), so move it away to see that Deneb. The Store package has none, and a portable zip is
Deneb without it as well; whoever adds the DLL adds `res\DenebUpscale-LICENSE.txt` too, the notice and licence of the networks
(WinkyUpscaler 2, Apache License 2.0). Its CUDA kernels take a CUDA Toolkit from 12.8 on; without one it upscales with Direct3D only. LibRaw is built from the overlay port in `ports\libraw`:
with OpenMP, the X-Trans demosaic's tiles reading a copy of the mosaic, the tiles (or restart intervals) of a
lossless DNG and of Sony's lossless ARW decoded on all threads, the rows of Sony's lossy ARW and of Panasonic's C6
RW2 too, a compressed NEF's or PEF's codes read from the file's buffer 64 bits at a time, and the formats whose codes
follow on one from the last (CR2, CRW, PEF, NEF, Sony's first ARW, ORF, Samsung's SRW 32772, Hasselblad's compressed
3FR, each strip of Panasonic's C8 RW2, a lossless DNG that is one JPEG without restart markers) decoded on all threads
at once, pieces read from guessed starts and joined where
they meet the true decode (`internal/deneb_codes.h` in the patch; a lossy NEF's codes past its split placed by where its
longest codes start), the rows of SRW, IIQ, DCR and Panasonic's older RW2 on all threads, RAF and
CR3 read straight from the buffer, the tiles of floating point and lossy DNGs and of Sony's YCbCr ARW (M and S sizes)
on all threads, and the steps of LibRaw's own development (the copy into its image, black level, white balance, colour
conversion, the picture through the gamma curve) on all threads (`*.patch` there).
libdeflate is built from `ports\libdeflate`: `libdeflate_deflate_compress_part` compresses a part of a stream that goes on,
so that a PNG's image data is compressed on every thread.
tinyexr is built from `ports\tinyexr`: its threads on, run on Deneb's thread pool, ZIP blocks inflated by libdeflate,
a scanline image's rows handed over as they are decoded, and an uncompressed block's halves checked against its data
when they are read as halves (for the integrated GPU) as they are when read as floats.
libwebp is built from `ports\libwebp`: a picture of a quarter of a megapixel or more is decoded on Deneb's thread pool
(`webp_run_workers`), a lossy one's bitstream read row after row while other threads reconstruct, loop-filter and
convert the rows read, a lossless one's pixels read while others transform and convert them
(`whole-picture-workers.patch`).
DirectXTex is built from `ports\directxtex` without OpenMP (`BC_USE_OPENMP=OFF`): it would run only the BC6H / BC7
compression Deneb does not use, and `Deneb.exe` and `DenebThumb.dll` would load vcomp140.dll at start.
libjxl is built from `ports\libjxl` with five patches of Deneb's: frames handed to the integrated GPU
(`deneb-igpu-hooks.patch`), a faster loop for lossless images (`deneb-fast-modular.patch`), the 1/8 picture of a large
image given while the rest is decoded (`deneb-dc-preview.patch`), less work and more of it side by side in a lossy encode
(`deneb-fast-encode.patch`) and the search for its block transforms done on the graphics card
(`deneb-encode-hooks.patch`). It is compiled by Visual
Studio's clang-cl if the part *C++ Clang Compiler for Windows* is installed: the same pixels, a lossy image in about 0.6 of
the time. Without that part Visual C++ compiles it and the build says so. After installing the part, change the port's
`port-version`, or vcpkg takes the library it has.
A file changed in `ports` or
`triplets` has the next `build.cmd` configure the build folder again, and vcpkg with it.

Build through `build.cmd` rather than `cmake --build` straight from a console: it switches the console to UTF-8
while it runs (and back after), so a Visual Studio in another language than English writes its include notes in the
same code page CMake used for the build folder, and editing a header rebuilds every source that includes it. A
build folder made before that is configured again once, and every source compiled once more.

## Windows on ARM64

```powershell
.\build.cmd arm64        # on an x64 PC; "arm64 clean" and "arm64 msix" as above
```

builds the same files for ARM64 into `build\release-arm64\` (`DenebSetup-<version>-arm64.exe`; with `portable` after it
`Deneb-<version>-arm64-portable.zip` too), libraries in a folder of their own (`build\vcpkg_installed_arm64`). Visual Studio needs two more parts: *MSVC v143 - VS 2022 C++ ARM64/ARM64EC
build tools* and *C++ Clang Compiler for Windows*. Deneb itself is compiled by Visual C++; the codecs whose NEON code
Visual C++ does not build (libyuv, dav1d, Highway and libjxl) or that Clang does better by, by clang-cl
(`triplets/arm64-windows-deneb.cmake`), and the `arm64-*.patch` files under `ports\` turn on what a library leaves out
there. The installer's packing program runs on the PC that builds and is built first (`build\host`).

- **SIMD**: the kernels are written once, in AVX2 intrinsics; `src/avx2neon.h` gives those as NEON with the same
  results to the bit, and the kernels NEON does better its own way (pixels taken apart and put together, PNG's filters,
  table look-ups) have a second form under `#if DENEB_NEON`. No product and sum are fused, so the pixels are the x64
  build's. [tools/simdtest](../tools/simdtest/README.md) compares the two.
- **Saving**: the encoders' kernels are NEON too: the PNG filters and the choice between them, TIFF's prediction, the
  fourth channel taken away, 16-bit samples turned round, and OpenJPH's block encoder (`ports\openjph\arm64-neon.patch`
  gives its AVX2 form as pairs of NEON registers; without it an ARM64 build has OpenJPH's plain C++). The files are the
  x64 build's to the byte, apart from some JPEG XL ones, whose encoder decides in floating point.
- **GPU**: drawing, the adjustments, camera RAW and the integrated GPU's paths are Direct3D 11, which Qualcomm's Adreno
  driver has itself; there is no other backend. The integrated GPU's paths ask for unified memory whose buffers map, its
  JPEG engine for a hardware decoder whose output is YUY2. `deneb-cli gpucaps` prints what a PC has. CUDA (nvJPEG,
  nvJPEG2000, the upscaler's kernels) is x64 alone; `DenebUpscale.dll` runs its networks as compute shaders there.
- **Testing**: `python tools/armtest/make_kit.py` puts everything a test on an ARM64 PC needs into one folder: copy it
  there and start `run.cmd`. It compares the kernels and a set of files with the x64 build's pixels, tries the
  integrated GPU's paths, saves pictures of every kind as every type and compares the files, takes times, and packs a
  report.

## Tools

| Tool | Purpose |
|---|---|
| `deneb-cli info/hash/bench/selftest/dump/encode/meta/thumb/shellthumb` | Headless decoding, pixel SHA-256 (`--pages`: every page of a multi-page TIFF), benchmarks (`--cpu`/`--gpu`; `--lens off`: a camera RAW without its lens correction; `--camera-color off`: in LibRaw's colour), the ICC profile and EXIF Save carries (`meta`), thumbnails (own path / through Explorer); `selftest` also checks the orientation arithmetic of rotate / flip |
| `deneb-cli light <files> [--bins] [--headroom STOPS]` | What the info panel says of a picture's range, colours and light, measured and declared, with the time the reading took (`--bins`: the exact numbers and the graph's counts, 8 a stop from 10 stops under SDR white; `--headroom`: a gain map's HDR picture, as on a display that much brighter than SDR white) |
| `deneb-cli pages <file> [--workers N] [--limit N] [--with-igpu] [--with-gpu] [--no-gates] [--free-gpu] [--first K] [--rounds R]` | Every page of a multi-page file (a DICOM file's frames) decoded once by decoders side by side, each taking the next page when free: N threads on the CPU (default 3, the loader's; `--limit`: each decode on N threads at most), a thread feeding the iGPU's JPEG engine, one feeding nvJPEG / nvJPEG2000 (`--no-gates`: JPEGs of any size, for measuring; `--free-gpu`: the CPU threads take a GPU decoder when it is free, as the viewer's background pages do); each round's wall time and pages/s, and each decoder's share |
| `deneb-cli gpucaps` | What this PC offers the GPU paths, for a report from a PC the developer does not have: each GPU's ids and Direct3D 11 features (unified memory, buffers that map), how fast the CPU reads and writes a mapped one, its video decoders, and Media Foundation's JPEG, HEVC and AV1 decoders. It changes nothing |
| `deneb-cli frames <file> [outdir] [--loops N]` | Animation check: every composited frame (PNG), delays, decode times, frame 1 vs the still, loop 2 vs loop 1, peak memory |
| `deneb-cli adjust <in> <out> [--brightness B] [--contrast C] [--pivot P] [--black BP] [--shadow SH] [--mid R] [--mid-contrast MC] [--white WP] [--highlight HL] [--red R] [--green G] [--blue B] [--hue DEG] [--saturation S] [--kelvin K[,TINT]] [--auto-wb] [--temperature T] [--curve x,y;x,y;…] [--curve-r\|-g\|-b x,y;…] [--roi x0,y0,x1,y1:B,C[,R,G,B,HUE,SAT[,P,BP,SH,R,MC,WP,HL]]]… [--roi-curve x0,y0,x1,y1:m\|r\|g\|b:x,y;…]… [--auto] [--roi-auto x0,y0,x1,y1]… [--crop x,y,w,h] [--cpu\|--gpu]` | The viewer's curves and adjust panels without its window (curve points 0..1; the tone levels' black and white points `BP`, `WP` in 1/10000 of white (`WP` up to 40000 for an HDR image), the mid's place `R` between them in 1/1000 (80–920), `SH`, `MC`, `HL` −100…100; `--pivot P` the contrast's middle tone in 1/10000, 0 for 0.5; 1.7.1's `--highlights`, `--shadows`, `--exposure`, `--gamma` and nine- or eleven-value regions are taken as levels; `--kelvin K[,TINT]` sets red, green and blue to a colour temperature (2500–50000) and its tint (−100…100), and prints them; `--temperature T` is `--red T --green 2T/15 --blue -T`, and four region values `B,C,S,T` are saturation and temperature as before): the same compute shader, a `.jph` written straight from the GPU buffers; `--cpu` is the reference implementation, bit-identical |
| `deneb-cli color <files> [--display <icc>] [--display-colors windows\|edid\|srgb\|display-p3\|adobe-rgb] [--out-of-gamut fit\|clip] [--cpu out.png] [--at x,y]… [--table]` | Colour management as Deneb has it on screen: the monitor's profile (or `--display`), each image's profile, the conversion (matrix or table) and its largest error against lcms2 itself, and colours before and after (`--at`, default the centre, then fixed ones); how far its colours lie beyond the monitor's; `--cpu` writes the picture as the first frame, drawn on the CPU, has it; `--table` makes lcms2's table for every pair, as for a profile of tables |
| `deneb-cli jpegcrop <in.jpg> <out.jpg> x,y,w,h [--orient N]` | The lossless JPEG crop Save writes (region in pixels as shown, EXIF orientation applied; `--orient`: a view turned as EXIF orientation N, written into the tag); prints the region kept |
| `deneb-mkjph <input> <output.jph>` | Writes JPH with nvJPEG2000 using the same settings as Luciora (reversible 5/3, 64×64 code blocks, RPCL, 4096 tiles) |
| `python tools/corpus.py --real <frame.bmp.gz> [--gpu]` | Builds a test corpus and compares every decoder pixel by pixel with Pillow/OpenCV or the lossless source (49 files, all identical) |
| `python tools/make_demo.py`, `tools/make_screenshots.py`, `tools/make_upscale_demo.py` | Synthetic demo images and the README screenshots, rendered through the real GPU path |
| `Deneb.exe <file> --shot out.png [--zoom N --at x,y --channel c --roi x0,y0,x1,y1 --page N --orient N --colormap gray\|viridis\|inferno\|helix\|terrain --relief auto\|N --colormap-shape S --preset <file> --color-bar --clip-high V --clip-low V --tool b\|h\|j\|u\|c --tool-hover b\|h\|j\|u\|c\|r\|m --status-panel on\|off --status-style bar\|island --navigator on\|off\|top-left\|top-right\|bottom-left\|bottom-right --continuous off\|below\|right\|above\|left --copy-view --fit-width --title-bar on\|off --fit-upscale on\|off --adjust-style pads\|classic --tool-bar off --tool-bar-edge left\|right\|top\|bottom --file-slider left\|right\|top\|bottom --frame-slider left\|right\|top\|bottom --display-profile <icc> --display-colors windows\|srgb\|display-p3\|adobe-rgb --out-of-gamut fit\|clip --color-management on\|off --stretch full\|minmax\|stf --bayer off\|file\|rggb\|grbg\|gbrg\|bggr --bands b\|r,g,b\|ndvi\|"formula"\|db\|phase\|intensity --fits-auto-color on\|off --help-overlay 1\|2\|3]` | Capture of a view rendered by the real GPU path; a file that cannot be opened ends it with exit code 1 and the reason on the standard error (`--levels`: the `A` mode; `--channel`: 0–4 as `Ctrl+0`…`4`, 5 / 6 the Bayer sites of `Ctrl+5` / `Ctrl+6`; `--bayer`: View > Bayer pattern, `off` a Bayer FITS frame left raw, in grey; `--bands`: a multi-band TIFF's band b in grey, or bands r, g, b as a colour composite (`Ctrl+B` steps through them one by one); `--fits-auto-color`: Settings > Colour > Open with auto colour, `off` a colour FITS picture as stored (linear); `--display-profile`: colour-managed for a monitor of that ICC profile, else for sRGB; `--orient`: turned / flipped as EXIF orientation 1–8, 6 being `R`; `--colormap`: View > Colour map; `--preset`: a colour preset's file (Adjust > Colour presets) on the image; `--colormap-shape`: that map varied, -1..1, as the colour bar right-dragged; `--color-bar`: View > Colour map > Display colour map; `--clip-high` / `--clip-low`: its clipping warning marks; `--tool`: that panel open (an adjust panel, a measure one, or one of each, as `N+B`), `none` the icon bar alone; `--tool-hover`: the pointer on that icon, `r` / `m` the rotate and flip buttons; `--tool-bar off`: the panel without the icons, as with Settings > View > Adjust tool icons off); `--tool-bar-edge`, `--file-slider`, `--frame-slider`: Settings > View > Layout, the edge of the tool icons (the colour bar opposite), the browse list and the row of pages; shot mode does not read `Deneb.ini`, so without them the defaults (right, left, bottom)) |
| `Deneb.exe --log` | Start-up timeline in `%TEMP%\deneb.log` |

## Layout

```
src/main.cpp        entry point (command line, registration)   src/app.*        window, input, navigation, ROI, start-up
src/renderer.*      D3D11 swap chain, tiled textures           src/shaders/     NN display, levels, channels, grid, values
src/hud.*           D2D/DirectWrite overlay                    src/gdiview.*    first frame (GDI) before D3D is ready
src/hudhelp.cpp     the quick help's three pages (F1)          src/config/     Settings (deneb_config); guide.h: its help page
src/loader.*        decode threads, prefetch, cache            src/codec/       format detection, decoders and encoders
src/player.*        animation playback (decode thread, frame queue, first-loop cache, frame clock)
src/thumb/          Explorer thumbnail provider (DLL)          installer/       DenebSetup (per-user installer)
tools/              corpus check, demo images, screenshots, icon, nvJPEG2000 JPH writer, viewer benchmarks (viewbench, batchbench)
```
