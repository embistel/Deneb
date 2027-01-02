# Deneb: Colour adjustment, step by step

**English** | [한국어](color.ko.md) · [README](../README.md)

This page goes through Deneb's colour tools one at a time, with a picture of each. Every picture is Deneb itself.
Where a step changes the whole photo, the left part shows the photo before the step and the right part shows it after,
with the panel still open. The status panel at the bottom lists what is applied (`Adj B+18 C+14`, with `· 2 ROI`
when regions are adjusted), and so does the info panel (`I`).

Deneb never touches the file while you adjust. The values are kept beside the pixels and applied live on the GPU.
They are written into an image only when you save or copy it. Every key is listed in
[Keyboard, mouse and settings](keys.md), and how each step is computed in [How it works](howto.md).

## 1. Find the panels

![The icons at the right edge, the pointer on the brightness / contrast icon](images/guide-bar.webp)

The four icons at the lower right of the window are the colour panels: brightness / contrast (`B`), tone
levels (`H`), R G B, hue and saturation (`J`) and curves (`C`). Point at an icon to see its name and key.
At the top right are the measure tools and the point tags, and under them two buttons that turn the image: rotate
(a click clockwise, a right-click counter-clockwise) and flip (a click horizontally, a right-click vertically), their
icons turned and flipped as the image is.

- **Open** a panel by pressing its key, by clicking its icon, or from the menu's Adjust (the Menu key, or Alt+Space).
- **Use** it by clicking or dragging inside it. The photo follows as you move. A press on the handle (the small
  circle) takes it where it is, so a short drag changes the value a little; a press anywhere else in the panel moves
  the handle to the pointer.
- **One thing at a time**: hold Shift while dragging (each panel below says what it keeps). Pressing or letting go
  of Shift during the drag switches at once.
- **Reset** it with a right-click inside it, which puts that panel back to 0 (in `J` only what a press there would
  take, in `H` a handle's two values when on one; in `C` a right-click removes the point under the pointer
  instead).
- **Close** it with the same key, the same icon or `Esc`. Pressing another panel's key opens that panel instead.
- **Keep the histogram beside it**: a measure tool stays open beside a colour panel. With the region statistics (`N`) the
  histogram follows the adjustment, with the file's own behind it, faint.

Each panel keeps its own values. The icons come up when the pointer rests at the right edge of the window, and stay while a
panel is open. Settings > View > Adjust tool icons keeps them there always, or hides them for good.

**Sliders instead**: with Settings > View > Adjust panel style on *Classic*, `B` opens sliders for brightness and
contrast, `H` for exposure, black, gamma, white, shadows, midtones and highlights, and `J` for temperature, tint, red,
green, blue, hue and saturation. `C` stays as it is. Two sets of sliders are linked: exposure moves black and white with it,
and temperature and tint move red, green and blue; the other way round as well.
The values are the same ones, so what this page says about them holds there too ([mouse and keys](keys.md)).

## 2. Brightness and contrast (`B`)

![A night street, brighter and with more contrast: B+18 C+14](images/guide-b.webp)

A square. Up makes the photo brighter and down makes it darker. Right adds contrast and left takes it away. The
centre is 0, and each value goes from −100 to +100. The contrast turns about the photo's middle tone (after the
tone levels), so its overall brightness stays.

Here a night street is lifted a little (`B+18`), with a little more contrast (`C+14`) so it does not go flat.
Hold Shift while dragging to change only one of the two: the handle keeps to the row or the column it started on,
whichever way the pointer has gone further.

## 3. Tone levels (`H`)

![The sea less bright and the shaded hill opened up: shadows +45, highlights −30](images/guide-h.webp)

A square as large as `B`'s, with the photo's histogram behind it edge to edge, for its tones as a whole: where black and white are, how bright the
midtones are, and the light and the dark tones apart. It has three handles:

- **Black** (`[`, left) and **white** (`]`, right): across, the black point and the white point. Tones darker than the black
  point become black, tones lighter than the white point white. Up lifts the shadows (black) or the highlights
  (white), down deepens them, and black and white stay where they are.
- **Mid** (between them): across, the gamma: left brightens the midtones, right darkens them. Up gives the midtones
  more contrast (an S-curve), down less. It keeps its place between black and white when they move.

Up is always brighter or more contrast, and the dashed line is 0. As on `B`'s square, rulers run along the bottom
(0 to 1) and up the left side (−100 to +100), and each handle shows its values: where it is across (the mid as its
gamma) in a row over the bottom ruler, with a mark on the ruler, and its height inside the bracket (`[ Sh+20`,
`Hi−15 ]`; the mid's `Mc` over it). Right of the title, what the levels apply: the gamma and the exposure in EV.
The bold line is the tone curve the three handles make, drawn as `C` draws its curve (each tone across, what it
becomes up the square): it starts at the black point, ends at the white point, rises at the dark end as the black
handle goes up and bends at the bright end with the white one. The faint line is the histogram as the handles take
it, the filled one as it comes out, so you see what each move does to it (`B` shows there too). A red bar at the right and a blue one at the left grow with how much ends up
white or black, with the share at the top.

- **Exposure**: drag where there is no handle. Black and white move together (left brightens, right darkens), and the EV
  right of the title changes with them. The wheel over the strip steps it by a third of an EV. Below 0 EV the white
  point lies past 1.0, and the photo's white comes out gray.
- **Auto**: puts black and white where 0.1 % of the photo is darker and lighter (0.2 % or 0.5 % in Settings > Colour,
  or a right-click on Auto).
- **Exact values**: press the middle button on a handle and type its two values, as `0.02, 15` (the white point also
  as an EV, `+0.5EV`).
- **Back to 0**: double-click a handle for its two values, or an empty part of the strip for all of them.

Shift keeps a handle (or the exposure) across or up, whichever way the pointer goes first. An HDR or linear float
image whose values go past 1.0 gets a shaded zone past 1.0, with a tick for each EV, so its white point can go
there.

Here the glare on the sea is turned down (highlights −30) and the hill in the shade is opened up (shadows +45). That
is the usual fix for a photo taken against the light. Tone levels come after the curves and before brightness /
contrast, so the curves' histogram (`C`) and auto colour (`T`) still see the file's own values. Less exposure does
not bring back what a RAW's brightness curve has already taken to white: those tones are white in what is decoded.

Tone levels are an adjustment, kept with the file like the others. `A`'s auto stretch (View > Colour map) is not:
it only spreads the values over the screen, gray or a colour map, the way an astronomical frame is looked at, and
comes after every adjustment (see [keys](keys.md)). Like the colour map, it is for a gray image or one channel shown
alone; a colour picture is never stretched, and its tone is the tone levels' and the curves'.

## 4. R G B, hue and saturation (`J`)

![A sunny harbour made warmer: R+20 G0 B−20](images/guide-j.webp)

One colour circle for all three. Round it runs a ring of the hues: red at the top, then yellow, green, cyan, blue and
magenta clockwise. Inside the ring is a white circle. `U`, the key of the hue panel of earlier versions, opens it too.

- **R G B**: click or drag inside the circle. Towards a colour of the ring adds that colour, and towards the
  opposite side takes it away. Warmer is towards orange, between red and yellow. Cooler is towards blue. Red, green
  and blue each go from −100 to +100: a channel is +100 on its own colour of the ring.
- **Colour temperature**: turn the wheel over the circle. Up is warmer, a step of 50 K (larger steps above 7000 K),
  ten with Ctrl. Right of the title stands the temperature and the tint that red, green and blue make now, and under them the
  temperature the camera used (`As shot`), where the file has it. See below.
- **Auto WB** (automatic white balance): finds the light the photo looks to have been taken in and sets the temperature and
  the tint for it. See below.
- **Hue**: press on the ring and drag it round. Every hue turns as far as the pointer goes round, from −180° to 180°.
  The mark across the ring shows the colour red becomes.
- **Saturation**: press on the white circle inside the ring and drag it in or out. Larger is more vivid, smaller is
  grayer, from −100 to +100. While it is away from 0, a dashed circle shows where 0 is.

The ring and the circle light up when the pointer is over them, so you can see which one a press will take. A
right-click on the ring puts the hue back to 0, on the circle the saturation, and anywhere else inside the red, green
and blue.

Here the harbour gets a warmer, late-afternoon light (`R+20 B−20`). With Shift, the handle keeps to one line through
the centre (red–cyan, green–magenta or blue–yellow), so one channel gains what the other two lose.

**Temperature and tint.** They are not stored beside red, green and blue. They are those three, read as the light the
photo was taken in. Setting a temperature works out the three gains that turn that light into neutral white, and moving
red, green or blue by hand changes the temperature shown. The file keeps red, green and blue only.

- **The number starts at the camera's.** A photo taken at 5150 K opens with `5150K` and `As shot` under it. That is the photo as it
  is: the camera's white balance, already in its pixels. Two notches up it reads `5250K`, `As shot 5150K`. In the classic style
  *As shot* stands beside the Auto WB button.
- **Without a number in the file, 6500 K** is the photo as it is, and nothing is said of *As shot*. The adjustment is the same either
  way; only the number differs. So the same adjustment reads differently on photos taken in different light.
- **Which files have it**: JPEG, HEIC and the like keep the camera's number in its own part of the metadata: Canon, Nikon (with
  automatic white balance), Panasonic and iPhone. Sony, Fujifilm and Olympus write it mostly when it was set in K by hand, and
  editors often drop that part. Of nearly every RAW that has no number, Deneb works it out from the camera's white balance
  values. Such a number is rounded to 50 K and can differ from another program's by some hundred K.
- A copy that was changed in another program and kept the camera's metadata still starts at the camera's number.
- A photo that is too orange needs a lower number, one that is too blue a higher one.
- **Tint** goes across the temperature: positive adds magenta, negative adds green. It takes out the green of fluorescent lamps.
  With the circle, drag the point off the temperature line.
- The line through the circle, from blue to orange, is where the temperatures without a tint lie. It is a curve: at 4000 K
  red goes to −69, green to −18 and blue to +91 (counted from 6500 K). Moving only red and blue by the same amount would leave a green cast.
- From 2500 K to 50000 K. Where the number starts at the camera's, the ends are as strong as these two are from 6500 K: a photo
  taken at 5150 K goes from 2270 K to about 16500 K. Low temperatures need more than ±100 of a channel; the number then shows the real value, and the
  slider or the handle stands at its end. An image in linear light (a linear float TIFF, EXR or FITS) needs stronger gains
  for the same light, so it stops at about 3400 K.

**How Auto WB decides.** It looks for the light under which as much as possible of the photo's bright area turns out nearly
gray: a wall, paper, clouds, snow, a road.

- A photo with little of that, such as one full of leaves, is corrected only part of the way, and the message says so.
- It can be wrong where something large and bright has a pale colour of its own, such as a cream or light blue wall. Go on from
  there with the wheel, or take it back with `Ctrl+Z`.
- Lamplight is made neutral too. To keep some of its warmth, turn the wheel up a little afterwards.
- With a selection it looks at the selection and changes only that.
- It goes by the photo as the curves, the tone levels and the brightness leave it, and hue and saturation stay as they are. Press
  it again after changing one of those.
- It replaces red, green and blue only. Auto colour (`T`) is another thing: it stretches each channel with a curve, which changes
  the contrast as well.
- A CMYK image has no such button: its values are inks, not light.

![The same harbour more vivid: the circle dragged out to saturation +30](images/guide-u.webp)

Here the circle is dragged out (`Sat+30`): the sea and the sky get deeper and the hue stays the same. `J` works on
colour images only: on a gray image use `B`, `H` and `C`.

## 5. Curves (`C`)

![An S-curve over the histogram: darker shadows, brighter highlights](images/guide-c.webp)

A curve drawn over the photo's histogram: one white line for a gray image, and red, green and blue lines for a colour
one. The histogram shows where the photo's values lie.

- **Drag** to add a point, or to move the point under the pointer.
- **Right-click** a point to remove it. Up to 16 points can be used.

A gentle S, as here, darkens the shadows and brightens the highlights: the midtones get more contrast. To edit one
channel's curve, show that channel alone with `Ctrl+1`, `Ctrl+2` or `Ctrl+3`. ``Ctrl+` `` (or `Ctrl+0`) brings the colour
view back.

## 6. Auto colour (`T`), then fine-tune

![A photo with a blue cast, corrected by auto colour](images/guide-t.webp)

For this step a copy of the photo was given a blue cast, as a camera's white balance or a scanner might. One press of
`T` does three things:

1. It takes the darkest colours of the photo to black and the lightest to white.
2. It pulls the midtones that are nearly neutral to gray, which removes the cast.
3. It writes the result as curves.

A sunset or a forest keeps its colours, because only nearly neutral tones are pulled to gray. On a gray image, `T` is
auto contrast.

A colour FITS picture (a debayered frame, or three planes) holds linear values: dark, its sky often green, its few
bright stars far above everything else. There `T` works another way. It takes each colour through its own STF, the
window and midtones curve an astronomy program shows linear data with, fitted to that colour's statistics. It writes
these as the red, green and blue curves, so each colour's sky background comes out the same gray and the faint detail
is lifted. Such a picture opens with this already, as a gray frame opens stretched (Settings > Colour > Open with auto colour);
`Ctrl+Z` shows it as stored. `H` then sets the black point and the contrast on the spread-out values.

![The curves auto colour wrote, open in C](images/guide-t-curves.webp)

Open `C` after `T` to see what it did:

- The white curve is the tone. Its ends are the black point and the white point.
- The thin red, green and blue curves are the colour correction.

Drag any curve to refine the result. `T` replaces the curves it adjusts, and `Ctrl+Z` brings the old ones back. `B`,
`H` and `J` still apply on top of the curves.

## 7. Only one part of the photo

![The face alone made warmer inside a selection](images/guide-roi.webp)

1. Right-drag over the part to adjust (or Ctrl+drag) to select it.
2. Open a panel and adjust. Only the selection changes. Its outline stays on screen while a panel is open, and its
   values are written under it (`RGB +26 −5 −21`).
3. To adjust the whole photo again, press `Esc` to close the panel, then `Esc` again to clear the selection.

A new region starts with the photo's values and curves, so nothing jumps. A photo can have up to 16 adjusted regions;
where two overlap, the one made later wins. To change a region later, select about the same area again, with its
centre inside the region: the panels go on from that region's values, and the region takes the new selection's
outline. `T` and the histogram under `C` use the selection too.

## 8. Compare, undo, start again, keep the result

- **Compare**: hold `` ` `` (the key left of `1`) to see the photo without its adjustments. Let go, and they are back.
- **Undo**: each press in a panel is one step. `Ctrl+Z` undoes it and `Ctrl+Y` redoes it. `Esc` while you are still
  dragging takes that drag back.
- **Go back to the original**: a photo that already had an adjustment in its XMP when you opened it keeps that one as its
  *original*; for any other photo it is the first one you save with *Keep in the XMP*. Adjust and save as often as you like:
  the original stays in the XMP beside the latest. The buttons **None**, **Original** and **Current** below each panel, or
  ``Shift+` ``, switch between the three, and a thin line with a soft dark glow in the panel shows where the original stood
  (on a slider, a small pointer above the line). `Ctrl+S` with the original on makes it the photo's adjustment again.
- **Start again**: `Ctrl+R` (Adjust > Clear all colour adjustments) clears every adjustment of the photo, its curves and regions
  included. `Ctrl+Z` brings them back. The original in the XMP stays there, also when you save.
- **The same look on other photos**: `E` puts your last edit on the photo on screen. To keep an edit for later, press
  `Ctrl+Shift+E` (Adjust > Colour presets > Save as colour preset ...) and give it a name; `Shift+E` and its number
  put it on another photo ([what a preset holds](keys.md#colour-presets)). For many photos at once, select them in the
  browse list and press `F9` (File > Save to ...): the preset chosen under *Colour preset* goes into new files in the
  folder you give.
- **Keep the result**: the adjustments stay with the file while Deneb is open, even when you go to other images and
  back. When Deneb closes they are gone unless you keep them:
  - `Ctrl+S` writes them into the file itself, after asking: kept in its XMP (the pixels as they are) or put into
    the pixels.
  - `Ctrl+Shift+S` saves a new file with them, in its XMP or its pixels.
  - `Ctrl+C` copies the photo as adjusted.
- **With a selection**, `Ctrl+S`, `Ctrl+Shift+S` and `Ctrl+C` take only the selected part (`Ctrl+S` then goes to
  Save as, which writes the region; only an adjustment of the whole photo can be kept in the XMP). Press `Esc`
  (twice while a panel is open) to clear the selection and keep the whole photo.
- **Your image editor** (`Q`) gets the file as it is on disk, without the adjustments not saved yet.
- **Many files at once**: `deneb-cli adjust` takes the same values on the command line ([Building](build.md)).

The panels can be used in any order. The photo always goes through them in this order: curves, then tone levels,
then brightness / contrast, and last RGB balance, hue and saturation.

## 9. The colours of your monitor

The steps above change the photo. This one is about showing it right, and Deneb does it by itself.

- **Two profiles**: the photo's says what its numbers mean (sRGB, Display P3, Adobe RGB ...), and it is inside the file. The
  monitor's says which colours the screen makes: an `.icc` or `.icm` file (the same thing under two names) that Windows
  keeps. Deneb converts from the one to the other. The info panel (`I`) names the
  photo's, and with its debug lines (Settings > View) the monitor's too, and what is done.
- **You need to do nothing** when Windows has the right profile for the monitor, from its maker's driver or from a calibration.
- **Colours look too strong?** A wide-gamut monitor Windows has no profile for. Choose *What the monitor says* in Settings >
  Colour > Monitor colours, or the mode the monitor is set to in its own menu (sRGB, Display P3, Adobe RGB).
- **You have an `.icc` or `.icm` file**: give it to Windows (Settings > Display > Color profile), so that every program uses
  it, or to Deneb alone in Settings > Colour > Monitor profile.

![Rows of colours getting stronger to the right, clipped on the left picture and fitted on the right one](images/gamut-fit.webp)

A phone's photo or an HDR one can hold colours the monitor cannot show. Cut off at the edge (left), strong colours run
together into one flat patch and change their hue. Deneb brings them in softly instead (right): the shades stay, for a
little less strength. It measures each picture first and does no more than that one needs, so a photo whose colours all fit
is not touched. Settings > Colour > *Colours beyond the monitor* > *Clip* gives the left one.

With HDR or Auto colour management on in Windows, Windows converts the colours, and there is no profile to choose. A Display P3
or Adobe RGB photo still shows its own colours, as far as the monitor has them. If such photos look too pale or too strong
there, the monitor describes itself wrongly: name its colours in Monitor colours.

## 10. What the info panel says of colours and light

The part of the info panel (`I`) below the half-filled disc says what the file's numbers mean, and for an HDR picture how
bright it is.

| Line | What it says | Where it comes from |
|---|---|---|
| `Range` | SDR or HDR, and the curve from the file's numbers to light: the sRGB curve, a gamma, PQ, HLG, or linear light. scRGB counts 1.0 as 80 nits. OpenEXR, Radiance and PFM files give no scale; Deneb takes 1.0 as white | The file |
| `Colour` | The colour profile by name and what named it (ICC profile, CICP tag, EXIF, or `no profile`), then its primaries (BT.709, which are sRGB's too, P3, Adobe RGB, BT.2020 ...) and its white point | The file |
| `Gain map` | How many stops brighter a JPEG's or AVIF's gain map makes the picture on an HDR display, and how many of them are used here | The file |
| `Measured` | The peak, the average, and how much of the picture is brighter than SDR white | **The pixels** |
| `Declared` | `MaxCLL` and `MaxFALL` (the brightest pixel and the average, as the program that wrote the file gave them), the mastering display, JPEG XL's intensity target | The file |

**`Measured` and `Declared` are kept apart** because they need not agree. What a file declares is a note by the program that
wrote it, and nothing checks it: a picture edited later can still carry the old one. An AVIF screenshot of a game here declares
1197 nits and has a pixel of 1482.

How the light is counted:

- **A pixel's light** is that of its brightest channel, in the picture's own primaries, as `MaxCLL` counts it (in BT.2020 for the
  HDR picture Deneb makes with the gain map of a file that has an ICC profile). A nit is 1 cd/m².
- **The peak** is what 99.99 % of the pixels stay under, so a few stray pixels do not set it. When the brightest pixel is well
  above it, it is given too.
- **SDR white** is 203 nits (BT.2408), and **a stop** is twice the light: +2 stops is 812 nits.
- **HLG** has no fixed brightness of its own; it follows the display. Deneb counts it for one of 1000 nits, the format's
  reference.
- At most about 2 million pixels, spread evenly over the picture, are measured, and the picture never waits for it. In a larger
  picture a small light can be missed, and the numbers can be off a little.

**The graph** shows how the light is spread, from 10 stops below SDR white on the left: grey up to SDR white, gold above it. The
height is the square root of the number of pixels, so that small highlights can be seen. The white line is the measured peak, the
blue one what the file declares.

An SDR picture has `Range` and `Colour` alone. A CMYK one has the profile of its inks. FITS, DICOM and other measured data have
none of this. All of it is about the file, not about your monitor: what an SDR monitor shows of an HDR picture is toned down
first, as the status panel says (`HDR PQ, tone-mapped`).

---

The photos are CC0 from Wikimedia Commons: "Restaurants, Place du Tertre, Paris 30 September 2019", "Sugarloaf Cable
Car viewed from Rio de Janeiro, Brazil" and "Bourtzi castle harbour Karystos Euboea Greece". The portrait is
AI-generated. The pictures are made by `tools/make_color_guide.py`; the colour rows are drawn by Deneb too.
