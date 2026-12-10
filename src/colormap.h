#pragma once
// False colour for a gray view (View > Colour map): a gray value after the window, 0..1, becomes a colour of
// matplotlib's viridis or inferno. Applied to gray images and to one channel shown alone, never to RGB. The shader
// does it on screen (image.hlsl, ColorMap); this is the same for Copy's bitmap. Both read
// shaders/colormap_table.inc.
#include <cstdint>

namespace deneb {

enum class ColorMap : uint32_t { Gray, Viridis, Inferno };  // ViewState::colorMap; the shader's flag bits 19..20
constexpr uint32_t kColorMapCount = 3;

const wchar_t* ColorMapLabel(ColorMap m);  // "Gray", "Viridis", "Inferno"
// The sRGB-encoded colour of v on m, 0..1: between the 256 entries linearly, as the shader has it (Gray: v, v, v).
void ColorMapRgb(ColorMap m, float v, float rgb[3]);
// Clipping warning (the marks on View > Colour map > Display colour map's bar): the sRGB colour a pixel at or above the
// high mark (high) or at or below the low mark is painted on m, a colour the map itself does not have: red / blue on
// Gray, red / white on Viridis (it starts blue-purple), green / blue on Inferno (it has red and orange).
void ClipColor(ColorMap m, bool high, float rgb[3]);

} // namespace deneb
