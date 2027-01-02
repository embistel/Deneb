// What Deneb does, by topic: the text of the settings window's Keys & help page. (F1 in Deneb is the short of it,
// three pages over the image: App::DrawHelp.) config.cpp includes this once, after its settings' Ids.
//
// A row with a section is an item of deneb_keys.ini, named as Deneb.exe --list-keys names it; its keys are drawn beside
// it from the file, so the text never says them. A row without one is something the mouse does that no key is given for.
// An item of Deneb's that has no row here is listed after the topics, under its menu, and deneb_config --check-guide
// names it.
//
// The text: what it does, in a line or two, as the user sees it. Other actions by their names (the keys can be changed).

struct GuideTopic {
    const wchar_t* title;
    const wchar_t* chip;   // its name in the list of topics at the top of the page
    const wchar_t* intro;  // under the title (nullptr: none)
    Id settings[3];        // settings that belong to it, linked beside the title (kIdCount: none)
};

enum Topic : int {
    kTopFolder, kTopList, kTopZoom, kTopWindow, kTopTurn, kTopPixels, kTopStretch, kTopBands, kTopFrames, kTopSelect, kTopAdjust,
    kTopRaw, kTopMeasure, kTopTags, kTopRating, kTopFiles, kTopSave, kTopSettings, kTopicCount
};

// In the order of Topic.
const GuideTopic kTopics[kTopicCount] = {
    {L"Moving through a folder", L"Folder",
     L"The images around the one on screen are read ahead, so they open at once.", {kLoopFolder, kResizeOnNext, kIdCount}},
    {L"In the browse list", L"Browse list",
     L"These count only while the folder's thumbnails are up. Rating, labels, Delete, moving, copying and colour edits then act on "
     L"the highlighted file; a colour edit is written into its XMP as the highlight moves on.", {kFileEdge, kSliderHover, kThumbSpacing}},
    {L"Zoom and pan", L"Zoom & pan",
     L"A smooth zoom rests a moment at 100 %, where one image pixel is one screen pixel.", {kWheel, kFilter, kZoomIn}},
    {L"Window, panels and menus", L"Window & panels", nullptr, {kToolBar, kInfoHover, kFullScreen}},
    {L"Turning the image", L"Turn & flip",
     L"Only the view turns, and it is remembered until Deneb closes. Save asks whether the turn goes into the file.",
     {kIdCount, kIdCount, kIdCount}},
    {L"Pixels and channels", L"Pixels & channels", nullptr, {kZoomIn, kSmooth, kUpscale}},
    {L"Gray images: stretch and colour map", L"Stretch & colour map",
     L"For an image with one value a pixel: a gray one, or one channel of a colour one. Shown only, never saved.",
     {kAutoStretch, kIdCount, kIdCount}},
    {L"Bands (GeoTIFF, satellite, radar)", L"Bands", L"For a TIFF with more bands than red, green and blue. For this window only.",
     {kIdCount, kIdCount, kIdCount}},
    {L"Animations and pages", L"Frames & pages", L"The frames of an animation, or the pages of a TIFF, FITS or DICOM file.",
     {kFrameEdge, kSliderHover, kThumbSpacing}},
    {L"Selecting, copying, cropping", L"Select & copy", nullptr, {kRButton, kIdCount, kIdCount}},
    {L"Adjusting colour", L"Adjust colour",
     L"On the selected region when there is one, else on the whole image. The file stays as it is until you save.",
     {kAdjustStyle, kLevelsClip, kFitsColor}},
    {L"Camera RAW", L"Camera RAW", nullptr, {kRawDevelop, kCameraColor, kLens}},
    {L"Measuring", L"Measure", L"Always the values in the file, whatever the stretch or the colour map shows.", {kIdCount, kIdCount, kIdCount}},
    {L"Point tags", L"Point tags", L"Numbered marks with a short label, on spots of an image or as rectangles, kept in the file's XMP.", {kPointTags, kIdCount, kIdCount}},
    {L"Rating and colour label", L"Rating & label", L"Written into the file's XMP at once, where Lightroom and Bridge read them.",
     {kIdCount, kIdCount, kIdCount}},
    {L"Files", L"Files", nullptr, {kConfirmDelete, kEditor, kIdCount}},
    {L"Saving", L"Save", nullptr, {kQuality, kSaveXmp, kIdCount}},
    {L"Settings on a key", L"Settings on a key", L"No keys as they come. Give one to a setting you change often.",
     {kIdCount, kIdCount, kIdCount}},
};

struct GuideRow {
    int topic;
    const wchar_t* section;          // of deneb_keys.ini (nullptr: the mouse's, no key)
    const wchar_t* name;             // the item's name there
    const wchar_t* title;            // as the page has it (nullptr: name)
    const wchar_t* about;            // what it does (nullptr: the title says it)
    const wchar_t* hands = nullptr;  // what the mouse does for it, always, a comma between
};

// In the order of the page: a topic's rows together.
const GuideRow kGuide[] = {
    {kTopFolder, L"Instance", L"Next image", nullptr, nullptr, L"Forward button"},
    {kTopFolder, L"Instance", L"Previous image", nullptr, nullptr, L"Back button"},
    {kTopFolder, L"Instance", L"First image", nullptr, nullptr},
    {kTopFolder, L"Instance", L"Last image", nullptr, nullptr},
    {kTopFolder, L"Instance", L"Browse: next image", L"Browse list: next image",
     L"Brings up the folder's thumbnails and moves on one. Held, it runs faster and faster; the image it stops at opens "
     L"after half a second, unless another key is pressed first."},
    {kTopFolder, L"Instance", L"Browse: previous image", L"Browse list: previous image", nullptr},
    {kTopFolder, nullptr, nullptr, L"Browse list with the mouse",
     L"Click one to show it, turn the wheel over them, drag them, or drag the round scroll bar to go through a long folder fast. A "
     L"double-click shows one and closes the list.",
     L"Rest at the slider's edge"},

    {kTopList, L"Browse", L"Open the highlighted image", nullptr, nullptr, L"Double-click"},
    {kTopList, L"Browse", L"Back to the image the list opened on", nullptr, L"The images selected stay selected."},
    {kTopList, L"Browse", L"Select", L"Select an image, or take it off",
     L"Move to, Copy to, Save to, Delete, Copy the file and Show in Explorer then work on all selected images while the list is up (Save to with it closed too). "
     L"The list goes as it does without a selection. The selection is the folder's: it stays while the list is closed and is shown again when the list comes back.",
     L"Ctrl+click"},
    {kTopList, L"Browse", L"Select up to here", nullptr, L"All from the image selected last to this one.", L"Shift+click"},
    {kTopList, L"Browse", L"Select all images", nullptr, L"Again takes them all off."},
    {kTopList, L"Browse", L"Clear the selection", nullptr, L"All of it, at once, with the list closed too. Another folder opened clears it too."},
    {kTopList, L"Browse", L"Next sort order", nullptr,
     L"By name, by date (oldest first) or by size (largest first). Remembered, and Next and Previous image follow it too."},
    {kTopList, L"Browse", L"Previous sort order", nullptr, nullptr},
    {kTopList, L"Browse", L"Page up", L"A page back", nullptr},
    {kTopList, L"Browse", L"Page down", L"A page on", nullptr},
    {kTopList, L"Browse", L"First image", nullptr, nullptr},
    {kTopList, L"Browse", L"Last image", nullptr, nullptr},
    {kTopList, L"Browse", L"Clear colour edit (XMP)", L"Clear the colour edit",
     L"Takes the highlighted file's colour edit out of its XMP. Its pixels were never changed. The original stays there; once more takes that out too."},

    {kTopZoom, L"Instance", L"Zoom in", nullptr, L"The wheel zooms at the pointer. A key goes to the next zoom level; held, it zooms smoothly.",
     L"Touchpad pinch"},
    {kTopZoom, L"Instance", L"Zoom out", nullptr, nullptr},
    {kTopZoom, L"Instance", L"Fine zoom in", nullptr, L"By ×1.1 a step."},
    {kTopZoom, L"Instance", L"Fine zoom out", nullptr, nullptr},
    {kTopZoom, nullptr, nullptr, L"100 % and back", L"To 100 % at the pointer; again, back to the whole image.", L"Middle click"},
    {kTopZoom, L"View", L"Fit to window", nullptr, L"The whole image, as large as the window allows."},
    {kTopZoom, L"View", L"Fit to width", nullptr,
     L"A wide image to the window's width, a high one to its height, and the images and pages after it by their own shapes. With "
     L"continuous frames every one as wide as the window, from its top, to read on downwards; side by side, as high as the window."},
    {kTopZoom, L"View", L"Reset zoom", nullptr, L"The whole image, and never above 100 %."},
    {kTopZoom, L"View", L"Navigator", nullptr,
     L"Zoomed in past the window, the whole image small in a corner: press or drag there to go about it."},
    {kTopZoom, L"View", L"Continuous frames", nullptr,
     L"The images before and after joined to this one, as the frames of a line-scan camera or the pages of a comic book."},
    {kTopZoom, L"View", L"100%", L"Zoom 100 %", nullptr},
    {kTopZoom, L"Instance", L"Zoom 200%", L"Zoom 200 %", nullptr},
    {kTopZoom, L"Instance", L"Zoom 400%", L"Zoom 400 %", nullptr},
    {kTopZoom, L"Instance", L"Zoom 800%", L"Zoom 800 %", nullptr},
    {kTopZoom, L"Instance", L"Zoom 1600%", L"Zoom 1600 %", nullptr},
    {kTopZoom, L"Instance", L"Zoom 3200%", L"Zoom 3200 %", nullptr},
    {kTopZoom, L"Instance", L"Zoom 6400%", L"Zoom 6400 %", nullptr},
    {kTopZoom, L"Instance", L"Zoom 12800%", L"Zoom 12800 %", nullptr},
    {kTopZoom, L"Instance", L"Panning", L"Pan with the mouse", L"Drag the image, or hold the key and just move the mouse.", L"Left drag"},
    {kTopZoom, L"Instance", L"Pan up", nullptr, L"Held, the four go faster the longer. Two at once go diagonally."},
    {kTopZoom, L"Instance", L"Pan down", nullptr, nullptr},
    {kTopZoom, L"Instance", L"Pan left", nullptr, nullptr},
    {kTopZoom, L"Instance", L"Pan right", nullptr, nullptr},
    {kTopZoom, L"Instance", L"Scroll up", nullptr, L"By a step of 15 % of the window's height."},
    {kTopZoom, L"Instance", L"Scroll down", nullptr, nullptr},
    {kTopZoom, L"Instance", L"Controllers: fine speed", L"3D mouse and joystick: fine speed", L"A quarter of the speed; again, full speed."},

    {kTopWindow, L"View", L"Full screen", nullptr, nullptr, L"Double-click"},
    {kTopWindow, L"View", L"Fit window to image", nullptr, L"The window takes the image's size as it is shown now, up to the screen's."},
    {kTopWindow, L"View", L"Title bar", nullptr,
     L"Hidden, the image has the whole window; the pointer at its top brings up the title and the buttons."},
    {kTopWindow, L"View", L"Status panel", nullptr, L"The bar at the bottom: the file, its size and format, the zoom."},
    {kTopWindow, L"View", L"Info panel", nullptr,
     L"The file, its colours, how bright an HDR picture is, then camera, lens, date and XMP. A click on the GPS line opens the map."},
    {kTopWindow, nullptr, nullptr, L"Tool icons with the mouse",
     L"The icons come up at their edge of the window, the right one unless Layout has another: click one to open its tool.", L"Rest at the icons' edge"},
    {kTopWindow, nullptr, nullptr, L"File information with the mouse",
     L"What the info panel has comes up at the edge the icons and the two sliders leave free, the top as Deneb comes.", L"Rest at the top edge"},
    {kTopWindow, L"Instance", L"PopupMenu", L"Menu at the pointer", L"File, View, Adjust and Measure."},
    {kTopWindow, nullptr, nullptr, L"Window menu", L"The same menus, and Settings, Help and About.", L"Alt+Space, Title-bar icon"},
    {kTopWindow, L"Menu", L"Help", L"Quick help",
     L"Over the image, a page a press: the keys and the mouse as they are now, the files, brightness and colour; then off."},
    {kTopWindow, L"Config", L"Settings ...", L"Settings", L"This window."},
    {kTopWindow, L"Config", L"Reload config", nullptr, L"Reads Deneb.ini and deneb_keys.ini again, after you edited them by hand. In no menu: give it a key."},
    {kTopWindow, L"Menu", L"About Deneb", nullptr, nullptr},
    {kTopWindow, L"Instance", L"Cancel: clear selection, leave full screen, quit", L"Cancel, then close",
     L"One thing each time: a save under way, the open panel, the selection, a job on many files, full screen, and at last Deneb itself."},
    {kTopWindow, L"Instance", L"Close window", nullptr, nullptr},

    {kTopTurn, L"View", L"Rotate clockwise", nullptr, nullptr, L"Rotate icon"},
    {kTopTurn, L"View", L"Rotate counter-clockwise", nullptr, nullptr, L"Right-click the icon"},
    {kTopTurn, L"View", L"Flip horizontal", nullptr, nullptr, L"Flip icon"},
    {kTopTurn, L"View", L"Flip vertical", nullptr, nullptr, L"Right-click the icon"},

    {kTopPixels, L"View/Zoomed in", L"Next step", L"From pixels to smooth",
     L"How the image looks zoomed in, a step finer: from the bare pixels with grid and values to the finest picture of them, and round again."},
    {kTopPixels, L"View/Zoomed in", L"Previous step", L"From smooth to pixels", L"The same steps the other way."},
    {kTopPixels, L"View/Zoomed in", L"Upscaled", L"Upscaled, and back",
     L"Straight to the finest: from 200 % up a small neural network draws what is on screen. On screen only."},
    {kTopPixels, L"Config/Zoom filter", L"Nearest neighbour", L"Smooth or hard pixels",
     L"Between smooth and the pixels as they are: zoomed in the step above, zoomed out your zoom filter."},
    {kTopPixels, L"Instance", L"Channel composite", L"All channels", L"The colour image again."},
    {kTopPixels, L"Instance", L"Channel red", L"Red alone", L"One channel alone is shown as a gray image."},
    {kTopPixels, L"Instance", L"Channel green", L"Green alone", nullptr},
    {kTopPixels, L"Instance", L"Channel blue", L"Blue alone", nullptr},
    {kTopPixels, L"Instance", L"Channel alpha", L"Alpha alone", nullptr},
    {kTopPixels, L"Instance", L"Channel CFA (Bayer sites in colour)", L"Bayer sites in colour",
     L"A camera RAW or a colour camera's FITS as its sensor sites, each in its filter's colour, from 100 % up."},
    {kTopPixels, L"Instance", L"Channel Bayer sites in grey", L"Bayer sites in gray", L"The same sites as the sensor took them, before white balance."},
    {kTopPixels, L"Instance", L"Next Bayer pattern", nullptr,
     L"For a FITS frame that names the wrong pattern, or none: RGGB, GRBG, GBRG, BGGR, then the file's own."},

    {kTopStretch, L"View/Colour map", L"Auto stretch", nullptr,
     L"Spreads the image's own values over the screen, on or off. Off: the file's full range, or a DICOM file's own window."},
    {kTopStretch, L"View/Colour map", L"Auto: STF (astronomy)", L"Auto stretch as STF", L"The background dark, the faint detail lifted."},
    {kTopStretch, L"View/Colour map", L"Auto: min..max", L"Auto stretch as min .. max", L"The darkest value black, the lightest white."},
    {kTopStretch, L"View/Colour map", L"Lock stretch", nullptr, L"Keeps this stretch for the next images, so a series is seen through one."},
    {kTopStretch, L"View/Colour map", L"Display colour map", L"Colour bar", L"The bar of the colour map, with the values at its two ends."},
    {kTopStretch, nullptr, nullptr, L"Stretch by hand",
     L"Up or down, with Shift in fine steps. Kept for the next images until Auto stretch is pressed.", L"Drag the bar's end values"},
    {kTopStretch, nullptr, nullptr, L"Clipping warning",
     L"In the upper half it marks the pixels at or above that value, in the lower half those at or below. A right-click clears it.",
     L"Click the bar, Drag on the bar"},
    {kTopStretch, L"Controllers", L"Colour map: vary right", L"Vary the colour map: right", L"Lighter, wider or faster turning, each map in its own way. Two quick right-clicks put it back.",
     L"Right-drag on the bar"},
    {kTopStretch, L"Controllers", L"Colour map: vary left", L"Vary the colour map: left", nullptr},
    {kTopStretch, L"View/Colour map", L"Gray", L"Colour map: Gray", nullptr},
    {kTopStretch, L"View/Colour map", L"Viridis", L"Colour map: Viridis", L"Blue to yellow, even to the eye."},
    {kTopStretch, L"View/Colour map", L"Inferno", L"Colour map: Inferno", L"Black through red to yellow, even to the eye."},
    {kTopStretch, L"View/Colour map", L"Log helix", L"Colour map: Log helix", L"The hue turns with each doubling, for values that span a wide range."},
    {kTopStretch, L"View/Colour map", L"Terrain", L"Colour map: Terrain", L"For heights, as an atlas has them: green lowlands, brown, white."},
    {kTopStretch, L"View/Colour map", L"Shaded relief", nullptr, L"The values as heights, lit from the upper left."},
    {kTopStretch, L"View/Relief height", L"Auto", L"Relief height: Auto", nullptr},
    {kTopStretch, L"View/Relief height", L"1× (as they are)", L"Relief height: 1×", nullptr},
    {kTopStretch, L"View/Relief height", L"2×", L"Relief height: 2×", nullptr},
    {kTopStretch, L"View/Relief height", L"5×", L"Relief height: 5×", nullptr},
    {kTopStretch, L"View/Relief height", L"10×", L"Relief height: 10×", nullptr},

    {kTopBands, L"Instance", L"Next band (multi-band TIFF)", L"Next band", L"Each band in gray, then the file's own colours again."},
    {kTopBands, L"View/Bands", L"Band maths ...", L"Band maths", L"A formula of the bands, such as (b4-b1)/(b4+b1). The ones used before are listed."},
    {kTopBands, L"View/Bands", L"The file's own bands", nullptr, nullptr},
    {kTopBands, L"View/Bands", L"NDVI (vegetation)", nullptr, nullptr},
    {kTopBands, L"View/Bands", L"NDWI (open water)", nullptr, nullptr},
    {kTopBands, L"View/Bands", L"NDMI (moisture)", nullptr, nullptr},
    {kTopBands, L"View/Bands", L"MNDWI (water; snow, as NDSI)", nullptr, nullptr},
    {kTopBands, L"View/Bands", L"NBR (burnt ground)", nullptr, nullptr},
    {kTopBands, L"View/Bands", L"Complex: amplitude", nullptr, L"For a picture of complex values, as radar has them."},
    {kTopBands, L"View/Bands", L"Complex: dB", nullptr, nullptr},
    {kTopBands, L"View/Bands", L"Complex: phase", nullptr, nullptr},
    {kTopBands, L"View/Bands", L"Complex: intensity", nullptr, nullptr},

    {kTopFrames, L"Instance", L"Pause animation", L"Play or pause", L"An animation, or the pages of a multi-page TIFF one after another."},
    {kTopFrames, L"Instance", L"Next frame", L"Next frame or page",
     L"Pauses, and brings up the row of thumbnails. A camera RAW's second page is the camera's own picture."},
    {kTopFrames, L"Instance", L"Previous frame", L"Previous frame or page", nullptr},
    {kTopFrames, L"Instance", L"Next page", nullptr, L"The same as Next frame or page, on other keys."},
    {kTopFrames, L"Instance", L"Previous page", nullptr, nullptr},
    {kTopFrames, L"Instance", L"First frame", L"First frame or page", nullptr},
    {kTopFrames, L"Instance", L"Last frame", L"Last frame or page", nullptr},
    {kTopFrames, nullptr, nullptr, L"Row of thumbnails with the mouse",
     L"Click one to show it, drag the row, turn the wheel over it, or drag the round scroll bar. An animation waits while the pointer "
     L"is on the row; a click on the middle one pauses it, and plays it again.", L"Rest at the slider's edge"},

    {kTopSelect, nullptr, nullptr, L"Select a region",
     L"To copy, crop, adjust, measure or save that part alone. With Ctrl it is the left button's (a profile's line or a rectangle tag "
     L"while that tool is open).",
     L"Right drag, Ctrl+drag, Shift+drag"},
    {kTopSelect, L"Instance", L"Select all", nullptr, nullptr},
    {kTopSelect, L"Instance", L"Copy", nullptr, L"The region or the whole image, at its own pixels, adjusted and turned as shown; in 16 bits for a program that takes them."},
    {kTopSelect, L"Instance", L"Copy view", nullptr, L"The part of the image the window shows, as it looks, without the panels."},
    {kTopSelect, L"Instance", L"Crop to selection", nullptr, L"The file is cropped only when you save."},
    {kTopSelect, L"Instance", L"Undo", nullptr, L"The last crop or colour adjustment."},
    {kTopSelect, L"Instance", L"Redo", nullptr, nullptr},

    {kTopAdjust, L"Adjust", L"Brightness / Contrast", nullptr, L"A square: contrast across, brightness up and down."},
    {kTopAdjust, L"Adjust", L"Tone levels", nullptr,
     L"Three handles over the histogram. Across they set black, the gamma and white; up and down the shadows, the midtone contrast and "
     L"the highlights. Auto sets black and white for you."},
    {kTopAdjust, nullptr, nullptr, L"Tone levels: exposure", L"Black and white together. The wheel goes by a third of an EV.",
     L"Drag beside the handles, Wheel over it"},
    {kTopAdjust, nullptr, nullptr, L"Colour temperature",
     L"In the colour circle, or its own slider in the classic style. It sets red, green and blue together along the colours of light, "
     L"and shows the temperature they make, from the camera's own (As shot) where the file has it, else from 6500K. "
     L"Higher is warmer. With Ctrl ten steps. "
     L"Auto WB in the panel finds it from the parts of the picture that are nearly gray.",
     L"Wheel over the colour circle"},
    {kTopAdjust, nullptr, nullptr, L"Tone levels: type the values", nullptr, L"Middle click a handle"},
    {kTopAdjust, nullptr, nullptr, L"Classic sliders: a step", L"Brightness, tone levels and colour, with Adjust panel style on Classic. With Ctrl ten steps. Exposure moves black and white with "
     L"it, temperature and tint red, green and blue. A click on a "
     L"slider's number asks for it.", L"Wheel over a slider"},
    {kTopAdjust, L"Adjust", L"RGB / Hue / Saturation", nullptr,
     L"One circle: red, green and blue inside, the hue on the ring, the saturation on the smaller circle dragged in or out."},
    {kTopAdjust, L"Adjust", L"Curves", nullptr,
     L"Drag to add or move a point, right-click to take one out. With one channel shown alone, it is that channel's curve."},
    {kTopAdjust, nullptr, nullptr, L"In an open panel",
     L"The value under the pointer is set at once. Shift keeps to one direction, and Esc while dragging takes the drag back. "
     L"The panel's own key, its icon or Esc closes it.",
     L"Click, Drag"},
    {kTopAdjust, nullptr, nullptr, L"Put a value back", L"The panel's values to 0; on a handle or a ring, that one alone.", L"Right-click in the panel"},
    {kTopAdjust, L"Instance", L"Reset the open panel", nullptr, L"All its values."},
    {kTopAdjust, L"Adjust", L"Auto colour", nullptr,
     L"Takes out a colour cast and spreads the tones; for a gray image, the contrast. The result is curves, ready to edit."},
    {kTopAdjust, L"Adjust", L"Quick colour apply", nullptr, L"The colour edit you made last, on this image."},
    {kTopAdjust, L"Adjust", L"Colour presets", nullptr,
     L"A menu of the colour edits you saved under a name. 1 to 9 put one of the first nine on the image. One of a gray image has its "
     L"stretch, colour map and relief too."},
    {kTopAdjust, L"Adjust", L"Save as colour preset ...", L"Save a colour preset", L"The colours of the image on screen, under a name you type."},
    {kTopAdjust, L"Instance", L"Without colour adjustments", L"Look at it without the adjustments",
     L"While the key is held. Let go, they are back; nothing of them changes."},
    {kTopAdjust, L"Adjust", L"Original / none / current", L"The original, none, and back to yours",
     L"The original is the adjustment the file came with, or the first one you kept in it. It stays in the XMP beside yours. The panels "
     L"have the three as buttons and mark where the original stood."},
    {kTopAdjust, L"Adjust", L"Clear all colour adjustments", nullptr, nullptr},
    {kTopAdjust, L"Adjust", L"Clear colour edit in the XMP", nullptr,
     L"The one kept in the file. Its pixels were never changed. The original stays there; once more takes that out too."},
    {kTopAdjust, L"Adjust", L"Auto colour on open (colour FITS)", nullptr, L"The setting of that name, on or off."},
    {kTopAdjust, L"Controllers", L"Hue clockwise", nullptr, L"With the colour circle open. With the tone levels open it turns the curve."},
    {kTopAdjust, L"Controllers", L"Hue counter-clockwise", nullptr, nullptr},
    {kTopAdjust, L"Controllers", L"Saturation up", nullptr, L"With the colour circle open. With the tone levels open it draws both ends in."},
    {kTopAdjust, L"Controllers", L"Saturation down", nullptr, nullptr},

    {kTopRaw, L"View", L"Lens correction (camera RAW)", L"Lens correction", L"The lens's distortion straightened, or the picture as the lens drew it."},
    {kTopRaw, L"View", L"Redevelop RAW", L"Develop this RAW", L"This one file from its sensor data, when RAWs open as the camera's own picture."},

    {kTopMeasure, L"Measure", L"Horizontal profile", nullptr,
     L"A graph of the values along a row. Ctrl+click puts the line there, Ctrl+drag up or down widens it to a band. The pointer reads "
     L"the values, and the spectrum is beside the graph."},
    {kTopMeasure, L"Measure", L"Vertical profile", nullptr, L"The same along a column."},
    {kTopMeasure, L"Measure", L"Region statistics", nullptr,
     L"Size, min, max, mean, deviation and histogram of what the window shows, or of the selected region. It stays beside an adjust "
     L"panel, and its histogram follows the adjustment. A click on it: from 0 to white, or from the smallest value to the largest."},

    {kTopTags, L"Measure", L"Point tags", L"Tag tool",
     L"While it is open: click to put a tag, Ctrl+drag for a rectangle. Drag to move it, a rectangle by its name; its sides and "
     L"corners size it. Double-click to change the label, right-click or Delete to take it off. A click in the list goes there. "
     L"AF, the first, is where the camera focused: a label makes it a tag."},
    {kTopTags, L"Instance", L"Next point tag", nullptr, L"In the middle of the window, at 100 % or more."},
    {kTopTags, L"Instance", L"Previous point tag", nullptr, nullptr},
    {kTopTags, L"View", L"Show point tags and focus points", nullptr,
     L"While the tag tool is closed; the tool always shows them. AF and its green frames are where the camera focused, on photos that record it."},

    {kTopRating, L"File/Rating", L"No rating", nullptr, nullptr},
    {kTopRating, L"File/Rating", L"1 star", nullptr, L"Or click a star in the info panel; the one it has takes the rating off.", L"Click a star"},
    {kTopRating, L"File/Rating", L"2 stars", nullptr, nullptr},
    {kTopRating, L"File/Rating", L"3 stars", nullptr, nullptr},
    {kTopRating, L"File/Rating", L"4 stars", nullptr, nullptr},
    {kTopRating, L"File/Rating", L"5 stars", nullptr, nullptr},
    {kTopRating, L"File/Rating", L"Rejected", nullptr, nullptr},
    {kTopRating, L"File/Label", L"Red", L"Label: red", L"The label it has already takes it off."},
    {kTopRating, L"File/Label", L"Yellow", L"Label: yellow", nullptr},
    {kTopRating, L"File/Label", L"Green", L"Label: green", nullptr},
    {kTopRating, L"File/Label", L"Blue", L"Label: blue", nullptr},
    {kTopRating, L"File/Label", L"Purple", L"Label: purple", nullptr},
    {kTopRating, L"File/Label", L"No label", nullptr, nullptr},

    {kTopFiles, L"File", L"Load ...", L"Open a file", nullptr, L"Drop a file"},
    {kTopFiles, L"File", L"Reload", nullptr, L"Reads the file on screen again."},
    {kTopFiles, L"File", L"Rename ...", L"Rename", L"Never over another file."},
    {kTopFiles, L"File", L"Move to ...", L"Move to a folder",
     L"The next image comes up. In the dialog 1 to 9 send the file to that slot's folder at once, and Ctrl+1 to 9 pin the folder in the box to a slot."},
    {kTopFiles, L"File", L"Copy to ...", L"Copy to a folder", L"The same dialog; the image stays. The file as it is: to convert it, or more, is Save to."},
    {kTopFiles, L"File", L"Move to the last folder", nullptr, L"Without asking."},
    {kTopFiles, L"File", L"Copy to the last folder", nullptr, nullptr},
    {kTopFiles, L"Instance", L"Delete file", nullptr, L"To the Recycle Bin; the next image comes up."},
    {kTopFiles, L"File", L"Copy file to the clipboard", L"Copy the file", L"To paste into a folder, a mail or a chat. As it is on disk, without changes not saved."},
    {kTopFiles, L"Instance", L"Copy path", L"Copy the file's path", nullptr},
    {kTopFiles, L"File", L"Show in Explorer", nullptr, L"With images selected in the browse list, Explorer selects all of them."},
    {kTopFiles, L"File", L"Open in external editor", nullptr, L"The program you chose, or it asks the first time. The file as it is on disk."},

    {kTopSave, L"File", L"Save", nullptr, L"The crop, the turn and the colour adjustments into the open file. Asks first."},
    {kTopSave, L"File", L"Save as ...", L"Save as",
     L"The region or the image under another name, as PNG, TIFF, JPH, JPEG, WebP, JPEG XL or BMP, in its own size or another one. "
     L"A JPEG that is only cropped loses nothing. The format is the one saved last. Size: type the width, the height or the percentage "
     L"and the others follow; a click on the chain between width and height lets each have its own number, and the dialog has crop, "
     L"stretch and fit inside for that. The list has the sizes used before. Use upscale enlarges by the AI upscaler from 150% up, where "
     L"it is installed."},
    {kTopSave, L"File", L"Save to ...", L"Save to a folder",
     L"The images selected in the browse list (with the list closed too: the dialog's first line names how many), or the one on screen, "
     L"each saved to a folder as a new file: its colour edit, the one kept in its XMP or made with the list closed, into the pixels (and "
     L"out of the XMP), in a size, as a type chosen in the dialog. A colour preset chosen there goes on all of them, in place of "
     L"their own colour edits. The originals stay. The list goes along with the job; Esc stops it."},

    {kTopSettings, L"Config/Background", L"Dark", L"Background: Dark", nullptr},
    {kTopSettings, L"Config/Background", L"Black", L"Background: Black", nullptr},
    {kTopSettings, L"Config/Background", L"Gray", L"Background: Gray", nullptr},
    {kTopSettings, L"Config/Background", L"White", L"Background: White", nullptr},
    {kTopSettings, L"Config/Zoom filter", L"Catmull-Rom (sharp)", L"Zoom filter: Catmull-Rom", nullptr},
    {kTopSettings, L"Config/Zoom filter", L"Mitchell-Netravali (soft)", L"Zoom filter: Mitchell", nullptr},
    {kTopSettings, L"Config/Zoom filter", L"Lanczos (sharpest)", L"Zoom filter: Lanczos", nullptr},
    {kTopSettings, L"Config/Zoom filter", L"Bicubic (crisp)", L"Zoom filter: Bicubic", nullptr},
    {kTopSettings, L"Config/Zoom filter", L"Linear", L"Zoom filter: Linear", nullptr},
    {kTopSettings, L"View/Next frame", L"Below", L"Next frame: Below", nullptr},
    {kTopSettings, L"View/Next frame", L"Right", L"Next frame: Right", nullptr},
    {kTopSettings, L"View/Next frame", L"Above", L"Next frame: Above", nullptr},
    {kTopSettings, L"View/Next frame", L"Left", L"Next frame: Left", nullptr},
    {kTopSettings, L"View/Zoomed in", L"Grid and values", L"Zoomed in: Grid and values", nullptr},
    {kTopSettings, L"View/Zoomed in", L"Grid", L"Zoomed in: Grid", nullptr},
    {kTopSettings, L"View/Zoomed in", L"Nearest neighbour", L"Zoomed in: Nearest neighbour", nullptr},
    {kTopSettings, L"View/Zoomed in", L"Linear", L"Zoomed in: Linear", nullptr},
    {kTopSettings, L"View/Zoomed in", L"Smooth", L"Zoomed in: Smooth", nullptr},
    {kTopSettings, L"View/Zoomed in", L"Smooth: Mitchell-Netravali (soft)", L"Smooth filter: Mitchell", nullptr},
    {kTopSettings, L"View/Zoomed in", L"Smooth: Catmull-Rom (sharp)", L"Smooth filter: Catmull-Rom", nullptr},
    {kTopSettings, L"View/Zoomed in", L"Smooth: Bicubic (crisp)", L"Smooth filter: Bicubic", nullptr},
    {kTopSettings, L"View/Zoomed in", L"Smooth: Lanczos (sharpest)", L"Smooth filter: Lanczos", nullptr},
    {kTopSettings, L"Config/Layout/Icon bar", L"Left", L"Icon bar: Left", nullptr},
    {kTopSettings, L"Config/Layout/Icon bar", L"Right", L"Icon bar: Right", nullptr},
    {kTopSettings, L"Config/Layout/Icon bar", L"Top", L"Icon bar: Top", nullptr},
    {kTopSettings, L"Config/Layout/Icon bar", L"Bottom", L"Icon bar: Bottom", nullptr},
    {kTopSettings, L"Config/Layout/File slider", L"Left", L"File slider: Left", nullptr},
    {kTopSettings, L"Config/Layout/File slider", L"Right", L"File slider: Right", nullptr},
    {kTopSettings, L"Config/Layout/File slider", L"Top", L"File slider: Top", nullptr},
    {kTopSettings, L"Config/Layout/File slider", L"Bottom", L"File slider: Bottom", nullptr},
    {kTopSettings, L"Config/Layout/Frame slider", L"Left", L"Frame slider: Left", nullptr},
    {kTopSettings, L"Config/Layout/Frame slider", L"Right", L"Frame slider: Right", nullptr},
    {kTopSettings, L"Config/Layout/Frame slider", L"Top", L"Frame slider: Top", nullptr},
    {kTopSettings, L"Config/Layout/Frame slider", L"Bottom", L"Frame slider: Bottom", nullptr},
    {kTopSettings, L"Config/Layout", L"Sliders at the pointer (rest it at their edge)", L"Sliders at the pointer", nullptr},
    {kTopSettings, L"Config", L"View adjust tools", L"Adjust tool icons", nullptr},
    {kTopSettings, L"Config", L"Remember window position", nullptr, nullptr},
    {kTopSettings, L"Config", L"Enlarge small images to the window", nullptr, nullptr},
    {kTopSettings, L"Config", L"Resize window to image on Next / Previous", L"Fit the window on Next / Previous", nullptr},
    {kTopSettings, L"Config", L"3D mouse", L"Use a 3D mouse", nullptr},
    {kTopSettings, L"Config", L"Joystick / gamepad", L"Use a joystick or gamepad", nullptr},
    {kTopSettings, L"Config", L"Colour management (the monitor's profile)", L"Colour management", nullptr},
    {kTopSettings, L"Config", L"GPU codec (JPEG 2000 decode + save)", L"GPU codec", nullptr},
    {kTopSettings, L"Config", L"Develop RAW (off: the camera's embedded picture)", L"Develop RAW files", nullptr},
    {kTopSettings, L"Config", L"Camera colour for RAW (matched to its own picture)", L"Camera colour", nullptr},
    {kTopSettings, L"Config", L"Ask before deleting", nullptr, nullptr},
    {kTopSettings, L"Config", L"Choose external editor ...", L"Choose the external editor", nullptr},
    {kTopSettings, L"Config/Bayer pattern", L"From the file", L"Bayer pattern: from the file", L"For FITS frames, and for this window only."},
    {kTopSettings, L"Config/Bayer pattern", L"RGGB", L"Bayer pattern: RGGB", nullptr},
    {kTopSettings, L"Config/Bayer pattern", L"GRBG", L"Bayer pattern: GRBG", nullptr},
    {kTopSettings, L"Config/Bayer pattern", L"GBRG", L"Bayer pattern: GBRG", nullptr},
    {kTopSettings, L"Config/Bayer pattern", L"BGGR", L"Bayer pattern: BGGR", nullptr},
    {kTopSettings, L"Config", L"Explorer badge (EXIF, point tags)", L"Explorer badge",
     L"On or off at once. Windows asks for administrator rights."},
};
