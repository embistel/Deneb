#pragma once
// False colour for a gray view (View > Colour map): a gray value after the window, 0..1, becomes a colour of
// matplotlib's viridis or inferno, or of the log helix. Applied to gray images and to one channel shown alone, never
// to RGB. The shader does it on screen (image.hlsl, ColorMap); this is the same for Copy's bitmap and the bar. Both
// read shaders/colormap_table.inc for viridis and inferno.
//
// Log helix: for linear data seen without a stretch (a 16-bit sky frame as the camera gave it). The hue goes once
// round for every doubling of the value, counted from 1/65535 of the window: a star 30% above the sky is a colour a
// third of the way round from the sky's, wherever in the window the sky lies, while noise of a few percent moves it
// little. The lightness rises a little with the value. OKLCH: L 0.44 .. 0.74 over the 16 doublings, C 0.14, less
// where sRGB has no such colour (toward the gray of the same lightness). No table: every step of 16 bits is its own.
#include <cstdint>

namespace deneb {

enum class ColorMap : uint32_t { Gray, Viridis, Inferno, LogHelix };  // ViewState::colorMap; the shader's flag bits 19..20
constexpr uint32_t kColorMapCount = 4;

const wchar_t* ColorMapLabel(ColorMap m);  // "Gray", "Viridis", "Inferno", "Log helix"
// The sRGB-encoded colour of v on m, 0..1: between the 256 entries linearly, as the shader has it (Gray: v, v, v).
void ColorMapRgb(ColorMap m, float v, float rgb[3]);
// Clipping warning (the marks on View > Colour map > Display colour map's bar): the sRGB colour a pixel at or above the
// high mark (high) or at or below the low mark is painted on m, a colour the map itself does not have: red / blue on
// Gray, red / white on Viridis (it starts blue-purple), green / blue on Inferno (it has red and orange), white / black
// on the log helix (every hue, but neither dark nor light).
void ClipColor(ColorMap m, bool high, float rgb[3]);

} // namespace deneb
