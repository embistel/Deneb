# Deneb: User manual

**English** | [한국어](manual.ko.md) · [README](../README.md)

This manual follows the order of work: opening, zooming, measuring, adjusting, saving, sorting. It describes the main functions and
the default keys. Full details are in the reference pages: [Keyboard, mouse and settings](keys.md), [Formats](formats.md),
[Colour adjustment, step by step](color.md) and [How it works](howto.md).

**Contents**

1. [Quick start](#1-quick-start)
2. [The window](#2-the-window)
3. [Opening files and moving through a folder](#3-opening-files-and-moving-through-a-folder)
4. [Zoom, pan and turn](#4-zoom-pan-and-turn)
5. [Pixels, values and channels](#5-pixels-values-and-channels)
6. [Gray images: stretch and colour maps](#6-gray-images-stretch-and-colour-maps)
7. [Measuring and marking](#7-measuring-and-marking)
8. [Adjusting brightness and colour](#8-adjusting-brightness-and-colour)
9. [Selecting, copying, cropping](#9-selecting-copying-cropping)
10. [Saving](#10-saving)
11. [Sorting, rating and working on many files](#11-sorting-rating-and-working-on-many-files)
12. [By kind of image](#12-by-kind-of-image): [inspection frames](#inspection-and-machine-vision-frames) ·
    [very large images and slides](#very-large-images-and-whole-slide-images) · [DICOM](#dicom) · [FITS](#fits-astronomy) ·
    [maps and elevation](#maps-satellite-images-and-elevation) · [camera RAW](#camera-raw) · [HDR](#hdr) ·
    [comic books](#comic-books) · [animations and pages](#animations-and-files-of-many-pages)
13. [AI upscaling (optional)](#13-ai-upscaling-optional)
14. [Settings, keys and portable use](#14-settings-keys-and-portable-use)
15. [Deneb in Explorer](#15-deneb-in-explorer)
16. [Troubleshooting](#16-troubleshooting)
17. [Key summary](#17-key-summary)

## 1. Quick start

1. **Install**: run `DenebSetup-<version>.exe` from [Releases](https://github.com/embistel/Deneb/releases) and choose *Install and
   associate image files*. It needs no administrator rights. (Without installing: unpack the portable zip and drop images on
   `Deneb.exe`.)
2. **Open** an image: double-click it, or drop it on the window.
3. **Look closer**: turn the wheel. It zooms at the pointer. Drag to move. From 800 % up every pixel has its grid, and its value as
   soon as there is room for it.
4. **Go on**: `→` and `←` step through the folder. `↓` brings up its thumbnails.
5. **Get help**: `F1` shows the keys over the image, a page a press. `Esc` closes it.

![Quick help: the keyboard and the mouse with what they do](images/quickhelp-1.png)

Two things to know from the start:

- **Deneb changes no file until you save.** Turning, cropping and colours are kept beside the pixels. When Deneb closes, what you
  have not saved is gone. (Two exceptions, both in the file's metadata and never in its pixels: a rating, label or point tag is
  written at once, and so is a colour edit made while the browse list is open, as you move on.)
- **`Esc` goes back one step at a time**: it closes the adjust panel, clears the selection, closes the measure panel, leaves full screen, and at last closes Deneb.

## 2. The window

![The Deneb window with its parts numbered](images/manual-window.webp)

| | Part | What it is for |
|---|---|---|
| 1 | Info panel (`I`) | The file, its size and type, its colours and, for HDR, its brightness, the camera and exposure, GPS, rating, XMP. For DICOM, FITS and maps, what their headers say |
| 2 | Measure icons | Row profile (`L`), column profile (`K`), region statistics (`N`), point tags (`D`) |
| 3 | Turn icons | Rotate and flip. A right-click turns the other way |
| 4 | Adjust icons | Brightness / contrast (`B`), tone levels (`H`), colour circle (`J`), curves (`C`) |
| 5 | Status panel (`Tab`) | Place in the folder, name, size, format, decoder and time, adjustments, selection, zoom |
| 6 | Left edge | The folder's thumbnails |
| 7 | Bottom edge | In a file of many pages or frames, the row of them |
| 8 | Top edge | What the info panel has, without keeping it open |

**The icons (2 to 4) and the parts at the edges (6 to 8) come up when the pointer rests at their edge of the window**, the icons at the
right edge, and go again when it leaves. The icons stay while a tool is open. The last 16 pixels before an edge count as the edge, and as
many past it. Above the taskbar, push the pointer to the very end of the screen.

![What comes up at the edges: the thumbnails at the left, the icons at the right, the file's details at the top, the pages at the bottom](images/edges.webp)

*Pictures: Pieter Bruegel the Elder, The Hunters in the Snow; Winsor McCay, Little Nemo in Slumberland (both in the public domain).*

Settings > View > *Adjust tool icons* keeps the icons on the image (*Always*) or hides them (*Never*). *Layout*, on the same page, sets the
edge each part uses and whether the pointer brings it up.

The menu opens with the `Menu` key (at the pointer) or `Alt+Space`. It holds File, View, Adjust and Measure; `Alt+Space` has
Settings, Help and About as well. To open the menu with the right mouse button, change Settings > Mouse & window > *Right button*;
Ctrl+drag then selects a region.

Each file you double-click opens a window of its own, so two images can stand side by side.

## 3. Opening files and moving through a folder

| To | Do |
|---|---|
| Open a file | Double-click it, drop it on the window, or `Ctrl+O` |
| Next / previous image | `→` / `←`, `PageDown` / `PageUp`, the mouse's side buttons, `Shift`+wheel |
| First / last image | `Home` / `End` |
| Go round at the ends | Settings > Mouse & window > *Loop through the folder* |
| Read the file again | `F5` |

The images next to the one on screen are decoded ahead, so they appear as soon as you press the key.

**The browse list** gives a quick view of a folder with many images. `↑` or `↓` brings it up, or the pointer resting at the window's left edge.

- Hold `↓` and it gradually speeds up. On release, the image it stops at opens after half a second.
- `←` / `→` sort by name, date or size while the list is open. The order is remembered, and Next / Previous follow it.
- `Enter` opens the highlighted image at once. `Esc` goes back to the one you came from.
- With the mouse: drag the thumbnails, turn the wheel over them, or drag the round scroll bar. A click opens an image and the list stays;
  a double-click opens it and closes the list.
- `Space` selects images, to work on many at once ([chapter 11](#11-sorting-rating-and-working-on-many-files)).

![Quick help: files and the browse list](images/quickhelp-2.png)

## 4. Zoom, pan and turn

| To | Do |
|---|---|
| Zoom at the pointer | Wheel, touchpad pinch, `+` / `−`. `Ctrl`+wheel in fine steps |
| 100 % and back to the whole image (or to what `W` fitted) | Middle click |
| A fixed zoom | `1` 100 %, `2` 200 %, `3` 400 %, `4` 800 % … `8` 12800 % |
| Fit the image to the window | `F`; `0`: as it opened (whole, never above 100 %) |
| Fit the image to the width or the height of the window | `W`. A wide image fits to the width, a high one to the height; the next page and the next file fit by their own shapes. With [continuous frames](#continuous-frames) the direction of the strip decides |
| Fit the window to the image | `Shift+F` |
| Pan | Left drag; `Space` held; `Shift+W A S D` held |
| See which part is on screen | `Z`: the navigator, the whole image small in a corner. Click or drag in it to move |
| Join the images before and after to this one | `V`: [continuous frames](#continuous-frames) |
| Full screen | `F11`, `Enter` or a double-click |
| Hide the title bar | `Shift+Tab`. It comes back while the pointer is at the top of the window |
| Enlarge small images to the window | Settings > Mouse & window > *Enlarge small images to the window* |
| Rotate | `R` clockwise, `Shift+R` counter-clockwise |
| Flip | `M` horizontally, `Shift+M` vertically |

A turn is of the view alone, and Deneb remembers it for each file until it closes. When you save, Deneb asks whether it goes into the
file's orientation tag (the pixels stay as they are) or into the pixels.

A SpaceMouse pans and zooms as it is plugged in. A joystick or gamepad does too once you turn it on in Settings > *3D mouse & joystick*.

### Continuous frames

`V` joins the images before and after to the one on screen. It is made for line-scan cameras, whose files go on where the one before ends,
and serves the pages of a comic book as well.

![One frame of a line-scan camera alone in the window, and the same frame after V: the frames before and after it joined above and below, each with its file name at the left](images/continuous-scan.webp)

*Left: one frame of a line-scan camera, 16384 × 4096 pixels. Right: the same frame after `V`. The pattern goes on across the files.*

- The next frame is below and the one before above, both centred. View > *Next frame joined at* or Settings > View puts the next one at the right,
  above or at the left, for frames side by side.

  ![Pages 54 to 56 of a comic book side by side, each with its file name at the top](images/continuous-comic.webp)

  *A comic book with the next page at the right.*

- Two frames either way are shown in full. Zoomed out further, thumbnails take the place of the ones beyond, a little darker the further away.
- A short line and the file's name mark the beginning of each frame.
- Drag along the strip, or hold `Shift+W A S D`. The frame in the middle of the window is the one the title, the panels, the tools and saving are
  for. A click on another frame selects that one.
- With auto stretch (`A`) the whole strip has one stretch and keeps it as you go along, so that the brightness of the frames can be compared. `A`
  twice fits it to the frame in the middle.
- `W` fits every frame to the window across the strip, to go along it without choosing a zoom: as wide as the window with the next frame below or
  above, as high as the window with the next frame at the right or the left.
- `Ctrl+Shift+C` copies the strip as the window shows it, for a defect that lies across two frames.
- The pages of a file are joined in the same way, and the frames of an animation while it is paused.

## 5. Pixels, values and channels

![A 12-bit image at 4000 %: every pixel with its value](images/values-12bit.png)

**How a zoomed-in image looks** goes in steps with `G` (and back with `Shift+G`): grid and values, grid, hard pixels, linear, smooth,
and upscaled if you installed that. `S` switches between smooth and hard pixels.

**Reading values.** At high zoom each pixel shows its own value, as the file has it. A 12 or 16-bit value is on two lines, so
`034` over `.55` is 3455; colour has a line each for red, green and blue. To follow the pointer at any zoom, turn on Settings > View >
*Value under the pointer*: the status panel then gives the position and the value.

**One channel alone.** `Ctrl+1` red, `Ctrl+2` green, `Ctrl+3` blue, `Ctrl+4` alpha (or K of a CMYK picture), and `` Ctrl+` `` or `Ctrl+0`
for all of them again. One channel is shown as a gray image, so everything in the next chapter works on it.

**Bayer sites.** For a camera RAW that Deneb has developed, or a colour camera's FITS frame, `Ctrl+5` shows the sensor's own sites in their
filter's colour, and `Ctrl+6` the same in gray, from 100 % up.

## 6. Gray images: stretch and colour maps

These change how the values are shown, never the values. They work on gray images and on one channel shown alone. Nothing here is saved
with the file (a [colour preset](keys.md#colour-presets) can keep it).

![Viridis over a gray image, the colour bar at the left, everything from 3300 up marked red](images/manual-colormap.webp)

| To | Do |
|---|---|
| Lift faint detail | `A`: auto stretch on or off. View > Colour map chooses which: *STF*, made for linear data such as astronomy, or *min..max* |
| See a series through one stretch | `Ctrl+Shift+A` locks it for the next images, so a darker or hazier frame looks so |
| Show values as colours | View > Colour map: Viridis, Inferno, Log helix (for a very wide range), Terrain (for heights) |
| See the scale | View > Colour map > *Display colour map*: the bar with the values at its ends |
| Set the range by hand | Drag the values at the bar's ends (`Shift`: fine). `A` goes back to auto |
| Mark what is too bright or too dark | Click the bar: its upper half marks everything at or above that value, its lower half at or below. Keep the button down to set it to the unit. A right-click takes the mark off |
| Bend the colour map itself | Drag sideways on the bar with the right button; two quick right-clicks put it back |

The gold tags at the right of the status panel say what is on: `Stretch`, `Min..max`, `Window` (a DICOM file's own), `Manual`, `Lock`,
`Inverted`. With none of them you see the full range the file can hold.

## 7. Measuring and marking

Measurements always use the values in the file, whatever the stretch, colour map or adjustment shows.

### Line profile (`L` along a row, `K` along a column)

![A row profile across a wafer image, with its spectrum](images/manual-profile.webp)

1. Press `L`. The line starts at the middle of the window; hold `Ctrl` and click where it should be.
2. Keep the button down and drag up or down to widen it into a band. The graph is then the mean of its rows, with a light envelope from
   their lowest to their highest value: noise goes down, a step or a stripe stands out.
3. Move the pointer along the graph to read the value there. Below it are min, max, mean and standard deviation of the whole band.
4. The small graph beside it is the spectrum (FFT). Point at a peak and it gives the period in pixels, which tells you the pitch of a
   pattern or the source of a stripe.

The profile covers the part of the image on screen, so zoom and pan to choose where it begins and ends.

### Region statistics (`N`)

![Statistics and histogram of a selected region](images/manual-stats.webp)

Press `N` for the size, min, max, mean, standard deviation and histogram of what the window shows. For one part only, hold `Ctrl` and
drag a rectangle (or drag with the right button). A plain drag moves the image, as always.

- While the image moves, the numbers come from a part of the pixels (*1 in N*). When it is still, every pixel is counted and they are exact.
- Point at the histogram to read how many pixels have a value. Click it to change its range: from 0 to white, or from the smallest value
  to the largest.
- The panel stays open while you adjust (`B`, `H`, `J`, `C`). The histogram then follows the adjustment, with the file's own behind it,
  faint. The table keeps the file's values.

![The region statistics beside the tone levels: the histogram follows the exposure, the file's own is faint behind it](images/manual-histogram.webp)

### Point tags (`D`)

Tags are numbered marks with a short label, for defects, cells, stars or places to come back to. A tag is a point or a rectangle.

- Press `D`, click a spot, type a label, `Enter`.
- For a rectangle, hold `Ctrl` and drag, then type its label.
- Drag a tag to move it (a rectangle by its name), double-click it to change its label, right-click it to remove it.
- Drag a side or a corner of a rectangle to change its size.
- `F3` and `Shift+F3` go from tag to tag, with the tool open or closed. A click in the list goes to that one, a double-click changes
  its label.

They are written into the file's XMP at once, the pixels untouched (into a `.xmp` file beside it for formats that cannot hold it, into a
region table for FITS). `Ctrl+Shift+D` hides them.

Rectangles marked by other programs, such as the faces of Lightroom and digiKam, appear in light blue while the tool is open. Deneb shows
them and does not change them.

### Where the camera focused: the tag `AF`

On a photo whose camera recorded where it focused, that place is the first tag of the list, `AF`, with a green frame on every focus
point.

![The tag tool on a camera RAW photo: green frames where the camera focused, a rectangle tag, a point tag, and the list with AF at its head](images/manual-tags.webp)

- `F3` or a click on its row goes there at 100 %, to judge the sharpness.
- Double-click `AF` and type a label to keep the place as an ordinary tag in the file's XMP. It takes the place of `AF` in the list.
- `AF` itself is the camera's record: it cannot be moved or removed. `Ctrl+Shift+D` hides it with the other tags.

A white frame is a spot the camera was told to focus on without the file saying that it did ("not confirmed" in the list).

Canon, Sony, Fujifilm, Panasonic, Olympus and OM System cameras, the Nikon Z series and iPhones record the place. Most Nikon DSLRs
record only the name of the viewfinder's point, and many phones nothing; there is no frame then, nor on a photo focused by hand or
cropped.

## 8. Adjusting brightness and colour

| Panel | Key | In short |
|---|---|---|
| Brightness / contrast | `B` | One point in a square: up is brighter, right is more contrast |
| Tone levels | `H` | Three handles over the histogram: black, midtones, white. Up and down: shadows, midtone contrast, highlights. A drag beside them or the wheel: exposure |
| Colour circle | `J` | The point: red, green, blue balance. The wheel: colour temperature. The ring: hue. The circle inside: saturation |
| Curves | `C` | Drag to add a point, right-click to remove it. With one channel shown alone, that channel's curve |
| Auto colour | `T` | Takes out a colour cast and spreads the tones. The result is curves you can edit |

![Quick help: the four colour panels](images/quickhelp-3.png)

- Drag and the image follows. `Shift` keeps to one direction. A right-click puts the value back to 0.
- **Only a part**: select it first (right drag), then adjust. An image can have up to 16 such regions.
- **Compare**: hold `` ` `` (left of `1`) to see the image without its adjustments.
- **Undo** `Ctrl+Z`, **redo** `Ctrl+Y`, **clear all** `Ctrl+R`.
- **Back to the original**: the adjustment a file came with, or the first one you saved with *Keep in the XMP*, stays in the file however
  often you change it. **None**, **Original** and **Current** below each panel, or ``Shift+` ``, switch between them. A thin line with a dark
  glow in the panel, or a small pointer above a slider, shows where the original stood.
- **The same on another image**: `E` puts on your last edit. `Ctrl+Shift+E` saves an edit under a name, and `Shift+E` applies it to any
  image at any later time.
- For sliders, set Settings > View > *Adjust panel style* to Classic. `B` then has brightness and contrast, `H` exposure, black,
  gamma, white, shadows, midtones and highlights, and `J` temperature, tint, red, green, blue, hue and saturation.
- **Colour temperature** sets red, green and blue together. It starts at the temperature the camera used (*As shot*) where the file
  has it, else at 6500 K. A higher number is warmer, a lower one cooler. **Auto WB** in the panel of `J` finds the temperature and the tint from the parts of the photo that are nearly gray.
  [How it works](color.md#4-r-g-b-hue-and-saturation-j)

![An adjust panel as a pad and as sliders, with the original's place marked and the buttons None, Original and Current below](images/manual-original.webp)

*The original in the panel of `H`: a thin line in the pad (left), pointers above the sliders (right).*

Each panel with pictures from before and after: [Colour adjustment, step by step](color.md).

## 9. Selecting, copying, cropping

| To | Do |
|---|---|
| Select a region (ROI) | Right drag, or `Ctrl`+drag (while a line profile or the tag tool is open, `Ctrl`+drag is theirs). `Ctrl+A`: all. `Esc`: clear |
| Copy it, or the whole image | `Ctrl+C`: at the image's own pixels, adjusted and turned as shown, and as a 16-bit PNG for programs that take one |
| Copy what the window shows | `Ctrl+Shift+C`: at this zoom, with the colour map, grid and values, without the panels |
| Crop | `Ctrl+X`. `Ctrl+Z` takes it back; the file is cropped only when you save |
| Copy the file itself | `Alt+C`, to paste into a folder, a mail or a chat |
| Copy its path | `Ctrl+Alt+C` |
| Show it in Explorer | `Ctrl+E` |
| Open it in another program | `Q`. The first time it asks which one; Settings > Files & saving changes it later |

`Alt+C` and `Q` hand over the file as it is on disk. Save first if your changes should go along.

## 10. Saving

| Key | What it does |
|---|---|
| `Ctrl+S` | **Save** into the open file. It always asks first and says what will be written |
| `Ctrl+Shift+S` | **Save as**: the region or the image under a new name, in the same folder, in its own size or another one. `Ctrl+Shift+R` opens it too |
| `F9` | **Save to** a folder: one or many images as new files, converted, resized, with a colour preset |

Deneb writes PNG, TIFF, JPH (HTJ2K), JPEG, WebP, JPEG XL and BMP. EXIF, colour profile and XMP go along, except into a BMP.

**Another size** goes in the *Size* box of *Save as*: width × height ( % ). Type in one field and the other two follow. A click on the chain
between width and height unlinks them (it becomes an ×), and each takes its own number; for another shape than the image's the dialog has
crop, stretch and fit inside. The list has the sizes you used before.

**The format** is the one you last saved with in *Save as*.

**Where your changes go** is the question the dialog asks:

| You have | Left as it comes | The other choice |
|---|---|---|
| A turn or flip | *Keep in the orientation tag*: the pixels stay as they are | *Turn the pixels*: for programs that do not read the tag |
| A colour adjustment | *Keep in the XMP*: the pixels stay as they are, Deneb shows it adjusted and you can change it later. **Other programs show it without the adjustment** | *Apply to the pixels*: every program shows it, and it cannot be taken back |

Choose *Apply to the pixels* for an image you will send to someone else. An adjustment of a selected region always goes into the pixels.

**Choosing a format**

| For | Choose |
|---|---|
| A photo to send | JPEG at 90 |
| A smaller photo, 10 to 16 bits, or HDR | JPEG XL |
| Measured data of 8 to 16 bits, small and exact | JPH, always lossless in Deneb |
| Exact pixels for any program | PNG; TIFF for float, CMYK and maps |

**A JPEG only cropped loses nothing.** Its compressed blocks are copied, not encoded again. The edges move out to the next block of 8 or
16 pixels, and the message says which region was saved.

A save runs in the background with a bar at the bottom. `Esc` cancels it, and the file is then as it was.

## 11. Sorting, rating and working on many files

**One key per image** sorts the images of a folder:

| To | Do |
|---|---|
| Move the image to a folder, and see the next one | `F7`: in the dialog `1`–`9` send it to a folder slot at once |
| Copy it there | `F8` |
| The same folder again, without asking | `Shift+F7` / `Shift+F8` |
| Delete it (Recycle Bin) | `Delete` |
| Rename it | `F2` |
| Give it stars | `Alt+1` … `Alt+5`, `Alt+0` for none. Explorer and Lightroom read them |
| Give it a colour label | `Alt+6` red, `Alt+7` yellow, `Alt+8` green, `Alt+9` blue |

A folder you type as `_reject` is made beside the image. A file already there is never replaced: the new one becomes `name (2).jpg`.

**Many at once**

1. Open the browse list (`↓`) and select: `Space` for one, `Shift+Space` up to here, `Ctrl+A` for all; or `Ctrl+click` and `Shift+click`.
2. Press the key: `F7`, `F8`, `F9`, `Delete` or `Alt+C`. All but `F9` need the list to be open.
3. The list shows green for done, gray for left alone, red for failed. `Esc` stops it.

**Converting a folder** (`F9`): choose the folder, then what you need of *Size*, *Colour preset* and *Format*. The originals stay as they
are. Up to four files are made at a time.

> **Example: a folder of photos as small JPEGs.** `↓`, `Ctrl+A`, `F9`. Type `small` as the folder, `2048` as the size, choose JPEG, and press
> OK. The new files are in `small`, beside the originals.

## 12. By kind of image

### Inspection and machine-vision frames

- `.jph`, `.j2c`, `.bmp.gz`, `.pgm`, 16-bit TIFF and PNG open by double-click, and 12 and 16-bit values stay as they are.
- The usual order of work: `4` or the wheel to the spot, read the values, `N` for noise and mean of a region, `L` for an edge or a stripe, `D` to
  mark a defect.
- To check saturation, show the colour bar and click near its top: every pixel at or above that value turns red.
- Frames of a line-scan camera: `V` joins them into one strip ([continuous frames](#continuous-frames)).
- To keep frames small and exact, `F9` with Format JPH.

### Very large images and whole-slide images

- Open them as any other. Images too large for the graphics card, and TIFFs too large for memory, are read in tiles as you zoom
  and pan. The status panel then says `(read in tiles)`.
- Pyramidal TIFFs (from slide scanners, or made by GDAL) open fastest: Deneb uses the smaller pictures they hold. A slide of 135168 × 75264
  pixels is there in about 0.2 s and takes about 1.1 GB of memory.
- To keep part of a slide at full resolution: select it, then `Ctrl+Shift+S`.
- Profiles and statistics of the whole image need every pixel in memory. If it does not fit, crop first (`Ctrl+X`).
- Slides in a scanner's own format: `.svs` and `.ndpi` build on TIFF and may open when dropped on the window, but that has not been
  tested. MIRAX and DICOM whole-slide files are not read.

### DICOM

- The file opens through its own window (center / width) with real units: Hounsfield units for CT.
- The frames of a series in one file are its pages: `.` and `,` step, `P` plays. All of them are decoded in the background.
- To change the window, show the colour bar (View > Colour map > *Display colour map*) and drag its ends. It is kept for all frames.
- `I` shows modality, body part, date, exposure, pixel size and more. The patient's name, ID and birth date are never shown.
- **Deneb is not a medical device. Do not use it for diagnosis.** Overlays and video are not read, and there is no PACS connection.

### FITS (astronomy)

- A linear gray frame opens stretched (STF), a colour frame with its auto colour, so the faint parts are visible at once. `A` shows a
  gray frame as stored; `Ctrl+Z` does so for a colour one.
- **Sorting a night's frames**: `Ctrl+Shift+A` on a good one locks the stretch. Go through the rest with `→`: a cloudy or hazy frame stands
  out. `F7` moves it to `_reject`, and `Shift+F7` does it for the next ones without asking.
- Wrong colours, or a gray checkerboard? `Ctrl+Shift+B` steps through the Bayer patterns.
- Every image extension and cube plane is a page (`.` and `,`). `I` shows object, exposure, telescope and plate solution.

### Maps, satellite images and elevation

- A GeoTIFF, or an image with a world file, gives latitude and longitude under the pointer, and lengths and areas on the ground in the
  profile and the statistics.
- **Bands**: `Ctrl+B` steps through them. View > Bands has NDVI, NDWI, NBR and others; `Alt+B` takes your own formula, such as
  `(b4-b1)/(b4+b1)`.
- **Elevation**: `Alt+R` for shaded relief, View > Colour map > *Terrain* for heights in colour. The two go together.
- A crop saved as TIFF keeps its place on the map.

### Camera RAW

- A RAW opens as the picture the camera put in it: at once, and looking as it did on the camera.
- To develop the sensor data instead, View > *Redevelop RAW* for this one, or Settings > Camera RAW > *Develop RAW files* for all. You then
  have the full bit depth for adjusting. Colour is matched to the camera's picture, and the lens corrected where the file says how.
- `Ctrl+S` never writes into a RAW. An adjustment, rating or label goes into `name.xmp`, where Lightroom and darktable look for it.
- Deneb is for viewing, sorting and small corrections. For noise reduction, masks and lens profiles, press `Q` for your RAW developer.

### HDR

- HDR AVIF, HEIC, JPEG XL, PNG and JPEG XR are toned down to an ordinary monitor by themselves.
- With HDR switched on in Windows' display settings, they use the monitor's full brightness, as do JPEGs with a gain map (Ultra HDR).
- The info panel (`I`) says how bright the picture is, measured from its pixels and as the file declares it, with a graph
  ([what each line says](color.md#10-what-the-info-panel-says-of-colours-and-light)).
- An EXR opens as the numbers in it, without that. Set its range with the tone levels (`H`), whose white point can go past 1.0.

### Comic books

![A comic book with its row of pages](images/manual-comic.webp)

- `.cbz`, `.cbr`, `.cb7` and `.cbt` open as one file of many pages. A plain `.zip`, `.rar`, `.7z` or `.tar` of pictures does too, dropped on
  the window or chosen with `Ctrl+O`.
- `.` and `,` turn the page. **Held down**, they run through the book at up to 60 pages a second, for a quick look at all of it; release to stop.
- `V` joins the pages into one strip, all equally wide ([continuous frames](#continuous-frames)). `W` then makes each page as wide as the window, to read
  on downwards by dragging or with `Shift+S`; `F` shows the whole page again.
- View > *Next frame joined at* > *Right* puts the pages side by side; `W` then makes each page as high as the window.
- `←` and `→` go to the next book in the folder, as with any file.
- The next page keeps your zoom, and a colour adjustment holds for the whole book.
- Archives with a password or in several volumes do not open. Pack the pictures again as `.cbz`.

### Animations and files of many pages

- GIF, APNG, WebP, AVIF and JPEG XL animations play by themselves. `P` or `/` pauses.
- `.` and `,` go a frame or page on or back, `Ctrl+Home` / `Ctrl+End` to the first or last. This is the same for multi-page TIFF, FITS,
  DICOM, the layers of an EXR and comic books.
- The pointer at the bottom edge brings up the row of thumbnails: turn the wheel over it, drag it, or click one. An animation waits
  meanwhile; a click on the one in the middle pauses it or plays it again.

## 13. AI upscaling (optional)

From 150 % up, a neural network can draw what is on screen finer. It is there only if you ticked *Also install AI upscaling* in the
installer; to add it later, run the installer again. It needs a fast graphics card.

- `U` turns it on and off. Settings > View has whether it also works by itself, and how far.
- *Save as* and *Save to* can use it for sizes of 150 % and more: tick *Use upscale (150 % and up)* in the dialog.
- **The fine detail is estimated by the network.** It suits photos, paintings, maps and lettering. Never measure on it. DICOM, FITS and
  16-bit images are left as they are.

## 14. Settings, keys and portable use

![Settings, the Keys & help page](images/help.png)

**Settings** (`Alt+Space`, then `T`) says in a line what each setting does; click it for more. *Search settings and help* (`Ctrl+F`) finds
anything by a word. OK and Apply reach the Deneb windows that are open at once.

| You want | Settings page |
|---|---|
| A menu on the right button, the wheel to step through images, the size and position of new windows | Mouse & window |
| Another background, zoom filter, panel style, or place for the icons and thumbnails | View |
| Less memory or fewer CPU threads used | Performance |
| Other keys | Keys & help: click an action, *Add an input*, press the key |
| Which files open in Deneb | File types |

The settings are in `%APPDATA%\Deneb`: `Deneb.ini` and `deneb_keys.ini`, both plain text. **Portable use**: put a `Deneb.ini` next to
`Deneb.exe` (an empty one will do), and everything stays in that folder.

## 15. Deneb in Explorer

- **Thumbnails** for `.jph`, `.jxl`, `.avif`, `.heic`, `.exr`, `.svg`, camera RAW, DICOM, FITS, comic books and more come with the installer.
  Where another program already makes them for a type, it goes on doing so unless Deneb is that type's default app.
- **Badge**: an **i** on images with EXIF, a **+** on those with point tags. The installer offers it, and Settings > Files & saving >
  *Explorer badge* changes it. It needs administrator rights once, and signing out and in to show. The Microsoft Store version has no badge.
- **Default app**: Settings > *File types* has a tick for every type. Windows lets only you change a type another app has: right-click a
  file > Open with > Choose another app > Deneb > Always.
- **From the portable zip**: `Deneb.exe --register` and `--register-thumbnails` do the same, `--unregister` and
  `--unregister-thumbnails` undo it. Run those two before you delete the folder.

## 16. Troubleshooting

| What you see | Why, and what to do |
|---|---|
| Double-clicking opens another program | Windows keeps the default you chose: see [Default app](#15-deneb-in-explorer) |
| The adjustments are gone after closing Deneb | They are kept only when saved: `Ctrl+S` |
| Another program shows the picture without the adjustment | It was kept in the XMP. Save again with *Apply to the pixels* |
| The image is almost black | Linear or 12-bit data in a 16-bit file fills little of the range. Gray: `A`. Colour: `T`, or `H` and *Auto* |
| Colours differ from another viewer | Deneb converts to your monitor's profile; many viewers do not. Settings > Colour > *Colour management* turns it off to compare |
| Colours look too strong everywhere | Windows has no profile for your wide-gamut monitor. Settings > Colour > *Monitor colours* > *What the monitor says* ([more](color.md#9-the-colours-of-your-monitor)) |
| There are no icons at the right | They come up with the pointer at the right edge ([chapter 2](#2-the-window)). Settings > View > *Adjust tool icons* > *Always* keeps them there |
| Squares and numbers appear when zoomed in | That is the first step of `G`. Press `S` for smooth |
| The right button selects instead of opening a menu | Settings > Mouse & window > *Right button*, or use the `Menu` key |
| `U` opens the colour circle | AI upscaling is not installed ([chapter 13](#13-ai-upscaling-optional)) |
| A RAW looks like the camera's JPEG | Deneb shows the JPEG the camera stored in the RAW. View > *Redevelop RAW* develops the sensor data |
| Deneb uses a lot of memory | It keeps images decoded ahead. Settings > Performance > *Memory for decoded images* sets the limit |
| Explorer shows no thumbnails for a type | Another program has them for that type: make Deneb its default app and start Deneb once |
| SmartScreen or Defender stops the installer | Deneb is not code-signed. Compare the file's SHA-256 with the one on the release page, and please [open an issue](https://github.com/embistel/Deneb/issues) with the name it gives |
| A key does something else | It was changed: `F1` shows the keys as they are now. Without `deneb_keys.ini`, Deneb starts with the default ones |
| A file does not open | The message says why. If it should open, [open an issue](https://github.com/embistel/Deneb/issues) with the file, or how it was made |

`Deneb.exe --log <image>` writes what Deneb does as it starts to `%TEMP%\deneb.log`, which helps with a report.

## 17. Key summary

These are the keys as they come. `F1` in Deneb shows yours, and [Keyboard, mouse and settings](keys.md) has all of them.

| Look | | Work | |
|---|---|---|---|
| `→` `←` | Next, previous image | `Ctrl+O` | Open |
| `↑` `↓` | Browse list | `Ctrl+S` | Save |
| `.` `,` | Next, previous page or frame | `Ctrl+Shift+S` `Ctrl+Shift+R` | Save as |
| `P` | Play, pause | `F9` | Save to a folder |
| Wheel, `+` `−` | Zoom | `F7` `F8` | Move, copy to a folder |
| `1` … `8` | 100 % … 12800 % | `F2` `Delete` | Rename, delete |
| `F` `W` `0` | Fit, fit to width or height, reset zoom | `Alt+0` … `Alt+5` | Stars |
| `F11` | Full screen | `Alt+6` … `Alt+9` | Colour label |
| `R` `M` | Rotate, flip | Right drag | Select a region |
| `G` `S` | Look of zoomed-in pixels | `Ctrl+C` `Ctrl+X` | Copy, crop |
| `Ctrl+0` … `Ctrl+4` | All channels, one channel | `Ctrl+Z` `Ctrl+Y` | Undo, redo |
| `A` | Auto stretch (gray) | `B` `H` `J` `C` | Colour panels |
| `L` `K` `N` | Profiles, statistics | `T` `E` | Auto colour, last edit again |
| `D` `F3` | Point tags, next tag | `Q` | Your image editor |
| `I` `Tab` | Info panel, status panel | `Alt+C` | Copy the file |
| `Z` `V` `Shift+Tab` | Navigator, continuous frames, title bar | `Esc` | One step back, then close |
| `F1` | Help |  | |
