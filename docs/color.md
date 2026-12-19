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

The five icons at the lower right of the window are the colour panels: brightness / contrast (`B`), exposure /
gamma (`X`), highlights / shadows (`H`), R G B, hue and saturation (`J`) and curves (`C`). Point at an icon to see its name and key.
At the top right are the measure tools and the point tags, and under them three buttons that turn the image: rotate
(a click clockwise, a right-click counter-clockwise), flip horizontally and flip vertically, their icons turned and
flipped as the image is.

- **Open** a panel by pressing its key, by clicking its icon, or from the menu's Adjust (the Menu key, or Alt+Space).
- **Use** it by clicking or dragging inside it. The photo follows as you move. A press on the handle (the small
  circle) takes it where it is, so a short drag changes the value a little; a press anywhere else in the panel moves
  the handle to the pointer.
- **One thing at a time**: hold Shift while dragging (each panel below says what it keeps). Pressing or letting go
  of Shift during the drag switches at once.
- **Reset** it with a right-click inside it, which puts that panel back to 0 (in `J` only what a press there would
  take; in `C` a right-click removes the point under the pointer instead).
- **Close** it with the same key, the same icon or `Esc`. Pressing another panel's key opens that panel instead.

Each panel keeps its own values. Config > View adjust tools hides the icon bar; the keys and the menu still open
the panels, where the bar was.

## 2. Brightness and contrast (`B`)

![A night street, brighter and with more contrast: B+18 C+14](images/guide-b.webp)

A square. Up makes the photo brighter and down makes it darker. Right adds contrast and left takes it away. The
centre is 0, and each value goes from −100 to +100.

Here a night street is lifted a little (`B+18`), with a little more contrast (`C+14`) so it does not go flat.
Hold Shift while dragging to change only one of the two: the handle keeps to the row or the column it started on,
whichever way the pointer has gone further.

## 3. Exposure and gamma (`X`)

The same kind of square, for a photo that came out too dark or too light as a whole, as a camera RAW often does.
Right adds exposure and left takes it away, in EV (stops) from −5 to +5: it is worked out in linear light, so +1 EV
doubles the light, as one stop more on the camera would. Up raises the gamma, which brightens the midtones while
black and white stay where they are, and down lowers it; the gamma goes from 0.25 to 4, 1 at the centre. The panel
writes the values in those units (`EV+1.25`, `γ1.41`). Shift keeps to a row or a column as in `B`.

Exposure and gamma come after the curves and before brightness / contrast, so the curves' histogram (`C`) and auto
colour (`T`) still see the file's own values. Less exposure does not bring back what a RAW's brightness curve has
already taken to white: those tones are white in what is decoded.

## 4. Highlights and shadows (`H`)

![The sea less bright and the shaded hill opened up: Hi−30 Sh+45](images/guide-h.webp)

The same kind of square, for the light and the dark tones apart. Right lifts the highlights and left darkens them. Up
lifts the shadows and down deepens them. Black and white stay where they are. Each value goes from −100 to +100,
and Shift keeps to a row or a column as in `B`.

Here the glare on the sea is turned down (`Hi−30`), and the hill in the shade is opened up (`Sh+45`). That is the usual
fix for a photo taken against the light.

## 5. R G B, hue and saturation (`J`)

![A sunny harbour made warmer: R+20 G0 B−20](images/guide-j.webp)

One colour circle for all three. Round it runs a ring of the hues: red at the top, then yellow, green, cyan, blue and
magenta clockwise. Inside the ring is a white circle. `U`, the key of the hue panel of earlier versions, opens it too.

- **R G B**: click or drag inside the circle. Towards a colour of the ring adds that colour, and towards the
  opposite side takes it away. Warmer is towards orange, between red and yellow. Cooler is towards blue. Red, green
  and blue each go from −100 to +100: a channel is +100 on its own colour of the ring.
- **Hue**: press on the ring and drag it round. Every hue turns as far as the pointer goes round, from −180° to 180°.
  The mark across the ring shows the colour red becomes.
- **Saturation**: press on the white circle inside the ring and drag it in or out. Larger is more vivid, smaller is
  grayer, from −100 to +100. While it is away from 0, a dashed circle shows where 0 is.

The ring and the circle light up when the pointer is over them, so you can see which one a press will take. A
right-click on the ring puts the hue back to 0, on the circle the saturation, and anywhere else inside the red, green
and blue.

Here the harbour gets a warmer, late-afternoon light (`R+20 B−20`). With Shift, the handle keeps to one line through
the centre (red–cyan, green–magenta or blue–yellow), so one channel gains what the other two lose.

![The same harbour more vivid: the circle dragged out to saturation +30](images/guide-u.webp)

Here the circle is dragged out (`Sat+30`): the sea and the sky get deeper and the hue stays the same. `J` works on
colour images only: on a gray image use `B`, `H` and `C`.

## 6. Curves (`C`)

![An S-curve over the histogram: darker shadows, brighter highlights](images/guide-c.webp)

A curve drawn over the photo's histogram: one white line for a gray image, and red, green and blue lines for a colour
one. The histogram shows where the photo's values lie.

- **Drag** to add a point, or to move the point under the pointer.
- **Right-click** a point to remove it. Up to 16 points can be used.

A gentle S, as here, darkens the shadows and brightens the highlights: the midtones get more contrast. To edit one
channel's curve, show that channel alone with `Ctrl+1`, `Ctrl+2` or `Ctrl+3`. ``Ctrl+` `` (or `Ctrl+0`) brings the colour
view back.

## 7. Auto colour (`T`), then fine-tune

![A photo with a blue cast, corrected by auto colour](images/guide-t.webp)

For this step a copy of the photo was given a blue cast, as a camera's white balance or a scanner might. One press of
`T` does three things:

1. It takes the darkest colours of the photo to black and the lightest to white.
2. It pulls the midtones that are nearly neutral to gray, which removes the cast.
3. It writes the result as curves.

A sunset or a forest keeps its colours, because only nearly neutral tones are pulled to gray. On a gray image, `T` is
auto contrast.

![The curves auto colour wrote, open in C](images/guide-t-curves.webp)

Open `C` after `T` to see what it did:

- The white curve is the tone. Its ends are the black point and the white point.
- The thin red, green and blue curves are the colour correction.

Drag any curve to refine the result. `T` replaces the curves it adjusts, and `Ctrl+Z` brings the old ones back. `B`,
`H` and `J` still apply on top of the curves.

## 8. Only one part of the photo

![The face alone made warmer inside a selection](images/guide-roi.webp)

1. Right-drag over the part to adjust (or Shift+drag) to select it.
2. Open a panel and adjust. Only the selection changes. Its outline stays on screen while a panel is open, and its
   values are written under it (`RGB +26 −5 −21`).
3. To adjust the whole photo again, press `Esc` to close the panel, then `Esc` again to clear the selection.

A new region starts with the photo's values and curves, so nothing jumps. A photo can have up to 16 adjusted regions;
where two overlap, the one made later wins. To change a region later, select about the same area again, with its
centre inside the region: the panels go on from that region's values, and the region takes the new selection's
outline. `T` and the histogram under `C` use the selection too.

## 9. Undo, start again, keep the result

- **Undo**: each press in a panel is one step. `Ctrl+Z` undoes it and `Ctrl+Y` redoes it. `Esc` while you are still
  dragging takes that drag back.
- **Start again**: `Ctrl+R` (Adjust > Clear all colour adjustments) clears every adjustment of the photo, its curves and regions
  included. `Ctrl+Z` brings them back.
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

The panels can be used in any order. The photo always goes through them in this order: curves, then brightness /
contrast, then highlights / shadows, and last RGB balance, hue and saturation.

---

The photos are CC0 from Wikimedia Commons: "Restaurants, Place du Tertre, Paris 30 September 2019", "Sugarloaf Cable
Car viewed from Rio de Janeiro, Brazil" and "Bourtzi castle harbour Karystos Euboea Greece". The portrait is
AI-generated. The pictures are made by `tools/make_color_guide.py`.
