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
//
// Terrain: heights as an atlas has them, from green lowlands over sand and brown to white (shaders/terrain_table.inc);
// made for shaded relief over it (relief.h).
//
// Each map can be varied within its own idea, to see the data better without changing to another map (the bar
// dragged sideways with the right button: MapShape). Gray: a gamma. Viridis, a walk through the hues: how far it
// walks, its first and last hue moved apart or together about its middle one (each colour keeps its lightness, so
// the map still rises evenly). Inferno, a gray made yellow: a gamma of where along it a value falls, its middle
// colours moved toward the dark or the light end. Log helix: how far the hue turns for each doubling.
#include <cstdint>
#include <string>

namespace deneb {

// ViewState::colorMap; the shader's flag bits 19..20, but Terrain: bit 31, of the shader made for it (relief.hlsl).
enum class ColorMap : uint32_t { Gray, Viridis, Inferno, LogHelix, Terrain };
constexpr uint32_t kColorMapCount = 5;

const wchar_t* ColorMapLabel(ColorMap m);  // "Gray", "Viridis", "Inferno", "Log helix", "Terrain"

// A map's variation, shape -1..1 (0: the map as it is; ViewState::mapShape, one for each map), as the shader takes it
// (image.hlsl gMapShape): only the one of m differs from 1. Gray, Inferno and Terrain: v^exponent, the gamma 4^shape (lighter
// to the right); Viridis: its hues' distances from the middle one times spread, 1 + shape (to 1.6 on the right,
// one hue at the left end); Log helix: turns of the hue a doubling, 4^shape.
struct MapShape {
    float exponent = 1, spread = 1, turns = 1;
    float hueMiddle = 0;  // Viridis: the hue (OKLCH, radians 0..2pi) its middle has, the one the others spread from
};
MapShape MapShapeOf(ColorMap m, float shape);
// What a variation is, as the toast says it while the bar is dragged: "gamma 1.74", "hue span 260°", "1.50 turns a
// doubling" (0: "as it is").
std::wstring MapShapeText(ColorMap m, float shape);

// The sRGB-encoded colour of v on m, 0..1: between the 256 entries linearly, as the shader has it (Gray: v, v, v),
// varied by shape.
void ColorMapRgb(ColorMap m, float v, float rgb[3], float shape = 0);
// Clipping warning (the marks on View > Colour map > Display colour map's bar): the sRGB colour a pixel at or above the
// high mark (high) or at or below the low mark is painted on m, a colour the map itself does not have: red / blue on
// Gray and Terrain, red / white on Viridis (it starts blue-purple), green / blue on Inferno (it has red and orange), white / black
// on the log helix (every hue, but neither dark nor light).
void ClipColor(ColorMap m, bool high, float rgb[3]);

} // namespace deneb
