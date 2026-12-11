# Deneb: Adjusting tone and colour

**English** | [한국어](adjust.ko.md) · [README](../README.md)

Deneb adjusts the picture without touching the file: the values are kept beside the pixels, applied live on the GPU,
and written only when you save or copy. This page is the workflow. Each panel is described in full in
[Keyboard, mouse and settings](keys.md#keyboard-and-mouse), and how it is computed in [How it works](howto.md). Each
panel with a before / after picture: [Colour adjustment, step by step](color.md).

![Colour on an Art Nouveau portrait with the adjust panels](images/color.webp)

## In short

1. Open a panel: press its key (`B`, `H`, `J`, `U` or `C`), click its icon on the bar at the lower right (point at
   an icon for its name and key), or choose it in Alt+Space > Adjust.
2. Click or drag inside the panel. The value under the pointer applies at once and the image follows.
3. Right-click inside the panel to put that panel's values back to 0 (in `C` a right-click removes the point under
   the pointer instead).
4. Close it with the same key, the same icon or `Esc`. Another key or icon goes straight to that panel.
5. Keep the result with `Ctrl+S` (into the file, after a question), `Ctrl+Shift+S` (a new file) or `Ctrl+C`
   (clipboard).

## The panels

| Panel | Key | In the panel | Values |
|---|---|---|---|
| Brightness / contrast | `B` | A square: up is brighter, right is more contrast. | −100 … +100 each, 0 at the centre |
| Highlights / shadows | `H` | The same square: right lifts the light tones (left darkens them), up lifts the dark tones (down deepens them). Black and white stay where they are. | −100 … +100 each |
| RGB balance | `J` | A hexagon: towards a colour's corner adds that colour, towards the opposite corner takes it away. Warmer is towards orange, between red and yellow; cooler is towards blue. | red, green, blue −100 … +100 |
| Hue / saturation | `U` | A colour wheel: the angle from the top turns every hue; the distance from the centre is the saturation (dashed circle: as it is, rim: vivid, centre: gray). | hue −180 … 180°, saturation −100 … +100 |
| Curves | `C` | A curve over the histogram: drag to add a point or move one, right-click a point to remove it. | up to 16 points |

- A press on the handle (the small circle) takes it where it is, so a short drag changes the value a little; a press
  anywhere else in the panel moves the handle to the pointer.
- Hold Shift while dragging to change one thing at a time. In `B` and `H` the handle keeps to the row or the column
  it started on, whichever way the pointer has gone further. In `J` it keeps to one line through the centre of the
  hexagon (red–cyan, green–magenta or blue–yellow), so one channel gains what the other two lose. In `U` it goes
  round the circle (the hue turns, the saturation stays) or out along the radius (the saturation changes, the hue
  stays), whichever is nearer the pointer. Pressing or letting go of Shift during the drag switches at once.
- `J` and `U` work on colour images. On a gray image use `B`, `H` and `C`.
- The panels can be used in any order and each keeps its own values. The image goes through them as curves, then
  brightness / contrast, highlights / shadows, and last RGB balance, hue and saturation.
- What is applied shows in the status panel at the bottom (`Adj B+12 C-5 · 2 ROI`) and in the info panel (`I`).
- Adjust > View adjust tools hides the icon bar. The keys and the menu still open the panels, where the bar was.

## Auto colour, then fine-tune

Press `T`. Deneb takes the darkest and the lightest colours of the image to black and white, pulls midtones that are
nearly neutral to gray, and writes the result as curves: a colour cast goes, while a sunset or a forest keeps its
colours. On a gray image it is auto contrast.

Open `C` to see what it did. The white curve is the tone: its ends are the black and white points. The thin red,
green and blue curves under it are the colour correction. Drag the white curve to refine the result. To change one
channel's curve, show that channel alone with `Ctrl+1`, `Ctrl+2` or `Ctrl+3`: the panel then edits that channel's
curve. `Ctrl+0` brings the colour view back.

`T` replaces the curves of what it adjusts (`Ctrl+Z` brings the old ones back). The other panels still apply after
the curves, so `B`, `H`, `J` and `U` can be used on top of it.

## Only part of the image

1. Select the part: right-drag over it (or Shift+drag).
2. Open a panel and adjust: only the selection changes. A new region starts with the image's values and curves, so
   nothing jumps; its outline shows while a panel is open.
3. To adjust the whole image again, clear the selection: `Esc` closes the panel, and `Esc` again clears the
   selection.

An image can have up to 16 adjusted regions; where two overlap, the one made later wins. To change a region later,
select about the same area again (with its centre inside the region): the panels go on from that region's values,
and the region takes the new selection's outline.
`T` and the histogram under `C` use the selection too.

## Undo and start again

- Each press in a panel is one undo step: `Ctrl+Z` undoes it and `Ctrl+Y` redoes it.
- `Esc` while you are still dragging takes that drag back.
- `Ctrl+R` (Adjust > Clear adjustments) clears every adjustment of the image, its curves and regions included.
  `Ctrl+Z` brings them back.

## Keeping the result

The adjustments belong to the file while Deneb is open: go to other images and back and they are still there. When
Deneb closes, they are gone unless you saved them.

- `Ctrl+S` writes them into the open file itself. It asks first (Save, Save as ... or Cancel; Enter alone cancels).
  An adjusted JPEG cannot be written as a JPEG, so it goes to Save as.
- `Ctrl+Shift+S` saves the image as PNG, TIFF or JPH with the adjustments in.
- `Ctrl+C` copies the image as adjusted.
- With a selection, `Ctrl+S`, `Ctrl+Shift+S` and `Ctrl+C` take only the selected part. Press `Esc` (twice while a
  panel is open) to clear the selection and keep the whole image.
- `Q` (your image editor) gets the file as it is on disk, without adjustments not saved yet.
- For many files at once, `deneb-cli adjust` takes the same values on the command line ([Building](build.md)).
