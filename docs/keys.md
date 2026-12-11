# Deneb: Keyboard, mouse and settings

**English** | [한국어](keys.ko.md) · [README](../README.md)

## Keyboard and mouse

| Key | Action |
|---|---|
| PageDown / → / Space | Next image |
| PageUp / ← / Backspace | Previous image |
| Home / End | First / last |
| Wheel / Ctrl+Wheel / Shift+Wheel | Zoom (step: Config > Wheel zoom) / fine zoom / previous-next |
| Middle click | 100% ↔ fit |
| Left drag | Pan |
| ↑ / ↓ | Scroll the image up / down (15% of the window's height) |
| Right drag, Shift+drag | Select ROI (`Ctrl+A` all) |
| Click / drag / right-click on the colour bar | Clipping warning mark (View > Colour map > Display colour map): upper half at or above, lower half at or below; held, one value a pixel; right-click clears |
| F / 0 / 1…8 / + − | Fit / reset zoom (as opened, at most 100%) / 100%…12800% / zoom in-out |
| R / Shift+R / M / Shift+M | Rotate clockwise / counter-clockwise, flip horizontal / vertical. Only the view turns: pixel coordinates, the ROI and adjusted regions stay those of the file. Copy writes the image as shown; Save and Save as ask whether the turn goes into the file's orientation tag (the pixels as they are) or into its pixels. Remembered for each file until Deneb closes. They are also the three buttons at the top right, under the measure icons: rotate (a click clockwise, a right-click counter-clockwise), flip horizontal, flip vertical. Their icons show the image as shown (its file's tag, then the view's turn): the rotate icon turned as many quarters, a flip icon's solid triangle on the other side when flipped. A flip seen turned a quarter is the other flip, so a quarter turn of a flipped image moves the flip to the other icon. Pointing at them says what is in the file's tag and what is not saved |
| Alt+0…4 | Channel: composite·R·G·B·A (a channel alone is shown as gray) |
| A | Levels: full bit depth ↔ auto (min–max) |
| G / V / S | Pixel grid (off: zooming in is smooth too) / pixel values / zoom filter: smooth ↔ nearest-neighbour |
| P | Play / pause: an animation, or the pages of a multi-page TIFF (one every 0.1 s) |
| . / , and Ctrl+PageDown / Ctrl+PageUp | Next / previous frame of an animation or page of a multi-page TIFF (pauses playing) |
| Ctrl+Home / Ctrl+End | First / last frame or page |
| Ctrl+C / Ctrl+X / Ctrl+Z | Copy ROI / crop / undo (crop or adjustment). Copy includes curves, tone and colour adjustments and the rotation |
| Ctrl+S | Save: the crop, curves, tone and colour adjustments and rotation go into the open file itself, after a dialog in parts as Save as's: at the top the file (an icon, its name, size and folder), then the question with what was done (*Save the changes into this file?*), then with a turn or flip, **Rotation / flip**: *Keep in the orientation tag* (the default, for a JPEG, PNG, WebP or TIFF: the pixels stay as they are and only the tag changes, EXIF's in a JPEG, PNG or WebP, the TIFF's own; Deneb and other programs follow it in a JPEG, some programs do not read it in the others) or *Turn the pixels*, then with an adjustment on, **Colour adjustment**: *Keep in the XMP* (the default, for an adjustment of the whole image with no ROI or crop: the pixels stay as they are and Deneb applies it again each time the file opens, while other programs show the original; `Ctrl+R` then `Ctrl+S` takes it out of the XMP) or *Apply to the pixels*, then **OK** / **Cancel**. While pixels would be written Cancel is the default button (Enter alone changes nothing); with the tag and the XMP, OK. Save as opens instead when nothing has changed, a ROI is selected, the TIFF has several pages, or the file cannot be written in place. Deneb writes PNG, TIFF, JPH, JPEG and WebP: a JPEG only cropped (and turned by its tag) keeps its own blocks, one adjusted or turned in its pixels is encoded again at the quality of Save as, and so is a WebP (lossless if it was); the dialog says which. A 12-bit or lossless JPEG goes to Save as, unless only its tag and XMP change |
| Ctrl+Shift+S | Save as: the ROI or the image under another name, in the folder of the file on screen, with no file browser. The dialog shows at the top, as Save's, an icon and the file's name, the size of what is saved and the folder, a line each; then it asks, one part under the other, **File name** (as Rename does: the part before the extension selected; a name already there gets a number, `photo_2.jpg`), then with a turn or flip, **Rotation / flip**: *Keep in the orientation tag* (the default: the pixels not turned, the new file's tag turns them; JPH has none, so its pixels are turned) or *Turn the pixels*, then with an adjustment on, **Colour adjustment**: *Keep in the XMP* (the default: the pixels as the file has them, the adjustment in the new file's XMP as Save's **Keep in the XMP** does, applied again each time Deneb opens it, while other programs show the original; for an adjustment of the whole image, not one of a ROI) or *Apply to the pixels* (the choice is remembered as `save-as-xmp`), then **Format** (PNG, TIFF, JPH, JPEG or WebP: the file's own first when Deneb writes it, else PNG, TIFF for float; an extension typed picks it, and another format changes the extension) and **Quality** (JPEG and WebP, 8-bit: 90 by default, remembered as `save-quality`; WebP also *Lossless*, first for a lossless WebP), then **Save** and **Cancel**. The line under the format says what is written: a copy of the file when nothing changes its pixels and the format is its own (nothing encoded again; a turn set in its orientation tag), a JPEG's own blocks cut without loss when they can be, else the format and its quality; and a file of that name already there, which Save asks before replacing. The turn is included, in the tag or the pixels; a JPEG lays transparency over white. The photo's EXIF, colour profile and XMP go along (its point tags moved with the crop, turn or resize, those cut off left out). Float and HDR images are not saved as JPEG or WebP |
| Ctrl+1…5 / Ctrl+0 | Rate the file 1 to 5 stars / take the rating off (File > Rating, where *Rejected* is too). A click on a star in the info panel does the same (on the star it has: off). Written into the file's XMP at once, in the background: inside a JPEG, PNG, WebP or TIFF without touching its pixels (`xmp:Rating`, and the `MicrosoftPhoto:Rating` Explorer shows), else in `name.ext.xmp` beside it. The stars show in the info panel and the status bar |
| Ctrl+Shift+R | Save resized as (File > Save resized as ...): Save as's dialog with the size between the name and the rest: the ROI or the image at another size, with the size in the name (`photo_800x600.jpg`, following the size as long as the name ends with it). The **Size** box comes up with the size last used, and the others in its list: at first common sizes and `75%`, `50%`, `25%`, then the ones used, newest first, up to 10 (`[Resize]` in `Deneb.ini`, below). Type `800,600` for a width and a height (`800x600` or `800 600` too), `800` for the long side, `800,` or `,600` for one side (the other follows the image), or `50%` for a scale. When `800,600` has another aspect ratio than the image, the options under the box choose: **Crop to fill** (the default: the middle of the image, cut to that ratio, makes exactly 800×600), **Stretch** (the whole image squashed to 800×600) or **Fit inside** (the ratio kept, inside 800×600: one side smaller). Under them a picture shows the image and what the size makes of it, side by side: the parts cut off hatched, a circle in the middle squashed when stretched, the box of Fit inside dashed round the result; then a line with the size and what is cut off. Save waits for a size and a name. Lanczos-3, transparency weighted; the image on screen does not change |
| B / H / J / U / C | Adjust panels. They also open from the icon bar at the lower right (point at an icon for its name and key) and from Alt+Space > Adjust; Adjust > View adjust tools hides the bar (remembered), and the keys and the menu still open the panels, where the bar was. The same key, its icon or Esc closes the panel; another key or icon goes straight to that panel. The panel stands just left of the bar, straight on the image: white lines with a faint dark edge, no box. A click or drag in it sets the values under the pointer (a press on the handle takes it where it is) and the image follows; a right-click puts this panel's values back to 0. One press is one undo step, and Esc while dragging takes that drag back. Shift held while dragging keeps the handle on one line through where the press found it: in B and H across or up, whichever the pointer has gone further; in J along the spoke (red–cyan, green–magenta or blue–yellow) it has gone furthest along, so one channel gains what the other two lose; in U round the circle (the hue turns, the saturation stays) or out along the radius (the saturation changes, the hue stays), whichever the pointer is nearer. Pressing or letting go of Shift during the drag switches at once. Of the ROI when there is one (a new region starts as a copy of the image's curves and adjustment), else of the image; its outline shows while a panel is open. Step by step: [Adjusting tone and colour](adjust.md) |
| B | Brightness / contrast: a square, contrast along its bottom ruler, brightness along its left one, 0 at the centre and ±100 at an edge |
| H | Highlights / shadows: the same square, highlights along the bottom, shadows along the left. Highlights lift (+) or darken (−) the light tones, shadows lift (+) or deepen (−) the dark ones; black and white stay where they are |
| J | RGB balance (RGB images): a hexagon with red, green and blue at every other corner and their opposites (cyan, magenta, yellow) across from them. One click sets the three channel gains at once: toward a corner adds that colour, toward the opposite one takes it away; a channel is +100 at its own corner and −100 at the opposite one, and a line in its colour runs from the centre that far toward the one or the other. A warmer picture is toward orange (between red and yellow), a cooler one toward blue |
| U | Hue / saturation (RGB images): a colour wheel. The angle from the top turns every hue by as many degrees (the handle sits on the colour red becomes); the distance from the centre is the saturation, 0 on the dashed middle circle, +100 at the rim (vivid) and −100 at the centre (gray). A mark across the rim shows the angle, a solid circle through the handle the saturation |
| C | Curves, over the histogram of what is adjusted (gray: one white line; RGB: red, green and blue). A drag adds a point (or takes the one under the cursor) and moves it, a right-click removes a point (an end goes back to its corner). In the composite view the curve acts on R, G and B together; with one channel shown alone (`Alt+1…3`) it is that channel's own curve. Not of the alpha channel (`Alt+0` for the composite) |
| L / K | Line profile along a row (`L`) or a column (`K`). Their icons are at the top right of the window (the adjust ones at the lower right), and Alt+Space > Measure opens them too; the same key, the icon or Esc closes the tool. A click on the image puts the line there; held and dragged up or down (`K`: sideways), the band widens to as many rows (columns) each side, up to 511: at most 1023 in all, so even a gigapixel image follows the drag, and the graph and the numbers are of the whole band: at each position the mean of its rows, with a light envelope of their lowest and highest, and below the graph min, max, mean and sd (population) of every pixel in it. The graph runs along the window's edge away from the line (`L`: bottom or top, `K`: right or left) over the part of the image on screen; zoomed out, a point of the graph is a screen column (row) and the envelope shows everything it covers. The pointer reads the value at its position along the line (RGB: R, G and B; a channel shown alone: that channel). While the tool is open a left drag is the line, not a pan |
| N | Region statistics of the ROI, else of the whole image: the size, min, max, mean and sd (population) of each channel, and a histogram with a bin for every code (8 or 16-bit; float: 4096 bins over its range), shown a column per bin when they fit and else a column per group of bins. The pointer over the histogram reads that column's range and counts. While it is open a left drag draws the ROI (right drag and Shift+drag too) |
| D / F3 / Shift+F3 | Point tags: marks on small spots of a large image, each with a short label, kept in its XMP as MWG point regions (as Lightroom and digiKam keep areas). Each tag is a small solid triangle pointing down at the spot with its number and label just above it, no box round them, only a faint dark halo that keeps them readable on light and dark parts alike (at the window's top edge the text goes below the spot and the triangle points up). Its icon, a tag, is the last of the measure icons; Alt+Space > Measure > Point tags opens it too. While it is open a click on the image puts a tag there and asks for its label (Enter; Esc leaves it without one); a tag dragged (by its text or triangle) moves, a double-click relabels it, a right-click (or Delete for the selected one) removes it. The panel lists the tags with their pixel positions: a click on one zooms to 100% (or keeps a closer zoom) with it in the middle. F3 / Shift+F3 go to the next / previous tag, open or not. With the tool closed the tags show faintly; Shift+D (View > Show point tags, remembered as `point-tags`) hides or shows them then, while the tool open (its icon, D) always shows them. Of the first page of a multi-page file |
| T | Auto colour of the ROI when there is one, else of the whole image (a gray image: auto contrast). The darkest and lightest colours become black and white and near-neutral midtones are pulled to gray, so a colour cast goes while a strongly coloured scene keeps its colours. The result is curves: the tone part as the RGB curve (`C` shows it ready to edit, its ends the black and white points) and the colour part as the R, G and B curves under it (drawn thin; `Alt+1…3` + `C` to edit one), in place of that target's curves; the other panels still apply after them. One undo step; pressing it again reports no change |
| Ctrl+Y / Ctrl+R | Redo / clear every curve, tone and colour adjustment of the image |
| Ctrl+Shift+C | Copy file path |
| Ctrl+E | Show in Explorer (File > Show in Explorer): the file's folder opens in Explorer with the file selected |
| Ctrl+O, drop a file / F5 | Open / reload |
| Q | Open the file on screen in your image editor (Photoshop, GIMP …), set in `Deneb.ini` (below). It gets the file as it is on disk: a crop, adjustment or turn not saved yet is not in it, and the toast says so. With no editor set, nothing happens |
| F2 | Rename the file, in its folder (File > Rename ...). The name comes up with the part before the extension selected; Enter renames, Esc leaves it. Another file of that name is never replaced, and a name with `\ / : * ? " < > |` is refused. The image stays on screen as it is (nothing is read again), with its adjustments and turn, and takes its place in the folder's order under the new name. A `name.ext.xmp` beside it is renamed with it |
| Delete | Move the file to the Recycle Bin (with its `name.ext.xmp`, when it has one) and show the next one. Asks first; tick "Don't ask me again" to stop asking (Config > Ask before deleting turns it back on). |
| F7 / F8 | Move / copy the file to a folder (File > Move to ..., Copy to ...). A small dialog comes up with the folder last used for it, ready for Enter, and the recent ones in its list (`[Recent folders]` in `Deneb.ini`, below). The folder button (`Alt+B`) picks another one in Windows' folder picker, or a path can be typed or pasted; Esc or the X closes the dialog. one without a drive is taken from the image's folder (`_reject` is the folder next to the image). A folder that is not there yet is created after asking. Another file of that name there is never replaced: the file comes in as `name (2).jpg`. After a move the next image comes up, as after Delete; after a copy the image stays. On the same drive a move is a rename, done at once. To another drive the file is copied in the background, and only once the copy is whole is the file here deleted: the bar shows after 0.3 s, and `Esc` cancels with nothing changed. The file goes as it is on disk: a crop, adjustment or turn not saved yet is not in it. A `name.ext.xmp` beside it goes along (a copy gets a copy) |
| Shift+F7 / Shift+F8 | Move / copy the file to the folder F7 / F8 used last, without asking (File > Move to the last folder, which names it). With no folder yet, or when it is gone, the dialog comes up |
| I / Tab / F1 or `/` | Info panel / status panel at the bottom (remembered) / help. The info panel gives the image (folder, file name, size, format, decoder), then below a rule the photo's EXIF: camera, lens, exposure (shutter, aperture, ISO, focal length, bias, flash), mode, when it was taken, GPS position, orientation, software, artist and copyright, from JPEG, PNG, WebP, AVIF, HEIF, TIFF and JPEG XL files (`EXIF none` in the upper part when the file has none). Below another rule the XMP: the rating as stars (a click on one sets it), the colour label, title, caption, keywords, creator, rights, location, dates, program and named regions, the point tags, and an adjustment kept in it; `Sidecar` names the `.xmp` file when it came from one. With `debug_info=1` in `Deneb.ini`, a third part below another rule gives how Deneb handles it: colour (and HDR tone mapping), bytes, value range, timing, GPU, display window, cache and startup. |
| F11, Enter, double-click | Full screen |
| Esc | Cancel a save under way (the file stays as it was) → close the help → close the adjust or measure panel → clear the ROI → leave full screen → quit |
| Ctrl+W | Close the window (quit) |
| Alt+Space, title-bar icon | Window menu: File (load, reload, rename, move to, copy to, show in Explorer, rating, save, save as, save resized as), View (fit, reset zoom, 100%, full screen, rotate, flip, the Colour map submenu: gray / viridis / inferno, display colour map: the bar and the clipping warning, and show point tags), Adjust (the five panels, auto colour, clear adjustments, view adjust tools: the icon bar on or off, measure icons included), Measure (horizontal profile, vertical profile, region statistics, point tags), Config (zoom filter, wheel zoom step, pixel grid, pixel values, info panel, status panel, background, GPU codec, ask before deleting, Explorer badge: the EXIF / point-tag icon overlay, which asks for administrator rights), help, About. Every item shows its key, and the keys can be changed (see Customizing keys below). |

The wheel zoom step is the zoom levels (100, 150, 200, 300% …) by default; ×2, ×1.25 or ×1.1 per notch can be chosen instead, or any factor from 1.01 to 4 written as `wheel-zoom` in `Deneb.ini`. Precision touchpad scrolling and pinching zoom smoothly, in proportion, at the same rate. Ctrl+wheel is always ×1.1.

Settings changed in Config, or with the same keys, are saved at once in `%APPDATA%\Deneb\Deneb.ini`; a `Deneb.ini` next to `Deneb.exe` is used instead when there is one (portable use). Zoom, channel, levels and ROI are not saved. `vram-budget` (16–65536 MB, default 128) is only set in `Deneb.ini`: the video memory one image may keep before it is streamed in tiles (the tiles on screen are always kept). `max-threads` (1–1024, default `auto`) is too: the most CPU threads Deneb decodes on at once, its own and those of the codec libraries; `auto` leaves one hardware thread free for other programs (31 of 32). `debug_info` (`0` or `1`, default `0`) is too: `1` adds the info panel's debug part (colour, bytes, value range, timing, GPU, display window, cache, startup); Deneb reads it when it starts.

Every setting under `[View]` in `Deneb.ini` (`on` / `off` can also be written `1` / `0`, `true` / `false` or `yes` / `no`; a value that cannot be read keeps the default):

| Key | Values (the default first) | Set in Deneb with |
|---|---|---|
| `filter` | `catmull-rom`, `mitchell`, `lanczos`, `linear`, `nearest` | Config > Zoom filter (`S`: nearest-neighbour and back) |
| `grid` / `values` | `on`, `off` | Config > Pixel grid (`G`) / Pixel values (`V`) |
| `info` | `off`, `on` | Config > Info panel (`I`) |
| `status-panel` | `on`, `off` | Config > Status panel (`Tab`) |
| `background` | `dark`, `black`, `gray`, `white` | Config > Background |
| `wheel-zoom` | `levels`, or a factor per notch from 1.01 to 4 | Config > Wheel zoom |
| `gpu-decode` | `on`, `off` | Config > GPU codec |
| `confirm-delete` | `on`, `off` | Config > Ask before deleting |
| `tool-bar` | `on`, `off` | Adjust > View adjust tools |
| `point-tags` | `on`, `off` | View > Show point tags (Shift+D); the tag tool shows them either way |
| `save-quality` | `90`, or 1–100 | Save as > Quality (JPEG / WebP) |
| `save-as-xmp` | `on`, `off` | Save as > Colour adjustment: *Keep in the XMP* (`on`) or *Apply to the pixels* |
| `vram-budget` | `128`, or 16–65536 (MB) | `Deneb.ini` only |
| `max-threads` | `auto`, or 1–1024 | `Deneb.ini` only |

The editor `Q` opens images in is set in `Deneb.ini` too, under `[External]`: a new `Deneb.ini` has the key, empty; in an older one add it, or press `Q` once and it appears. Give the full path of the program; environment variables such as `%LOCALAPPDATA%` are expanded. Put it in quotes when arguments follow: `%1` in them stands for the file, else the file comes last. The program starts in the image's folder, and an edit of the file takes effect at the next `Q`, no restart needed. A path with non-ASCII letters works whether Notepad saved the file as UTF-8, ANSI or Unicode.

```ini
[External]
editor=C:\Program Files\GIMP 3\bin\gimp-3.exe
; or: editor="C:\Program Files\Adobe\Adobe Photoshop 2025\Photoshop.exe"
; or, with arguments: editor="C:\Tools\editor.exe" --open "%1"
```

The folders F7 and F8 sent files to are kept under `[Recent folders]`, newest first. `history` is how many (default 10, 1–100); `last-move` and `last-copy` are where Shift+F7 and Shift+F8 send a file. Deneb writes the section each time a file is moved or copied, and reads it from the file each time, so several Deneb windows share the list. A folder with non-ASCII letters (Korean, say) makes the file Unicode (UTF-16) the first time one is written there; Notepad opens it as before.

```ini
[Recent folders]
history=10
last-move=D:\Photos\_reject
last-copy=E:\Backup\best
1=D:\Photos\_reject
2=E:\Backup\best
```

The sizes of Save resized as (`Ctrl+Shift+R`) are kept under `[Resize]`, newest first: `history` is how many (default 10, 1–100), `fit` the option last chosen (`crop`, `stretch` or `inside`). With no size there yet the list starts with the common ones; a size used goes to the front, and when the list is full the oldest one goes, a preset too. Delete the numbered lines to get the presets back.

```ini
[Resize]
history=10
fit=crop
1=1920,1080
2=50%
3=800,600
```

### Customizing keys

Every key in the window menu, and the other keys too, can be changed in **`deneb_keys.ini`**. It is created on the first launch next to `Deneb.ini`: `%APPDATA%\Deneb\deneb_keys.ini`, or next to `Deneb.exe` when `Deneb.ini` or `deneb_keys.ini` is there (portable use). Open it in Notepad, edit, and restart Deneb. Delete the file to get the defaults back; a line you delete is added again with its default key.

```ini
[File]
Save=^S

[View]
Fit to window=F
Full screen=F11, Enter

[Config]
Pixel grid=G

[Instance]
Next image=PageDown, Right, Space
```

- A **section** is a menu: `[File]`, `[View]`, `[View/Colour map]` (a submenu of View), `[Adjust]`, `[Measure]`, `[Config]`, `[Config/Background]` (a submenu of Config), `[Menu]` (Help and About). **`[Instance]`** holds the keys that are in no menu: moving between images, zoom steps, channels, copy, crop and so on. Open, Reload and Save were `[Instance]` items before the File menu: their keys move to `[File]` (as Load ..., Reload and Save) on the first launch, and Auto colour and Clear adjustments move to `[Adjust]` the same way, the colour map items from `[View]` to `[View/Colour map]`. `C` / `Shift+C` cycled the channels before `C` became the curve: those two lines (Next / Previous channel) go on the first launch, and a Help line still holding the old default `F1, H, Slash` becomes `F1, Slash`; Levels still on its old default `L` goes to `A`, as `L` is now the horizontal profile (keys you changed yourself stay).
- A **line** is `item name = key, key ...`. The item name is the menu text as it is written in the file. Give several keys separated by commas; leave the value empty for no key.
- Put **`^`** (Ctrl), **`+`** (Shift) or **`!`** (Alt) in front of a key, no spaces: `^S` is Ctrl+S, `^+C` Ctrl+Shift+C, `+C` Shift+C, `!Enter` Alt+Enter.
- A key given to two items goes to the one that comes first in the file; the other gets nothing. The menu shows the first key of an item.
- The mouse and the wheel stay as they are, and the F1 help lists the default keys.

**Key names** are written out in full, as below. A letter or a digit is itself (`G`, `5`).

| Key | Write | Key | Write |
|---|---|---|---|
| Page Down / Page Up | `PageDown` / `PageUp` | Arrows | `Left` `Right` `Up` `Down` |
| Home / End | `Home` / `End` | Insert / Delete | `Insert` / `Delete` |
| Enter / Space | `Enter` / `Space` | Backspace / Tab | `Backspace` / `Tab` |
| Esc | `Esc` | F1 – F24 | `F1` … `F24` |
| Numpad 0 – 9 | `Numpad0` … `Numpad9` | Numpad + / − | `NumpadPlus` / `NumpadMinus` |
| + / − (main keys) | `Plus` / `Minus` | , . / | `Comma` `Period` `Slash` |
