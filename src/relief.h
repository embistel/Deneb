#pragma once
// Shaded relief (View > Colour map > Shaded relief) of a gray image whose values are heights, lit from the upper left of
// the screen (a map with north up: from the north west, 315 degrees) at 45 degrees, as gdaldem hillshade is: the slope
// of each pixel by Horn's 3x3 sums, the light on it. Alone it is drawn gray; under a colour map it darkens and lightens
// the map's colours. The shader does it on screen (image.hlsl with DENEB_IMAGE_RELIEF, made when it is first switched
// on: no other picture, and no first frame, has anything to do with it); this is what it needs, and the same for Copy.
#include "image.h"

#include <cstdint>

namespace deneb {

struct ViewState;

// What a pixel is on the ground, and a sample as a height.
struct ReliefGround {
    double metresX = 1, metresY = 1;  // a pixel at full resolution (a geographic CRS: along the equator)
    double lat0 = 0, dlat = 0;        // a geographic CRS: the latitude (radians) of the top edge, its change a row; dlat 0: none
    double height = 1;                // metres of a unit of the samples
    bool located = false;             // false: no ground known: in pixels, a tenth of the picture's side high
};
ReliefGround ReliefGroundOf(const Image& img, const ViewState& v);

// How many times higher than they are the heights are drawn. factor 0, Auto: as they are close up, more the more ground
// a pixel of the screen covers (its slopes are averages of ever more of them, which flattens the picture): Esri's
// "adjusted" scaling, 1 + 0.024 x metres^0.664 (30 m: 1.2, 1 km: 3.4). zoom: screen pixels a pixel of the image.
double ReliefExaggeration(const ReliefGround& g, float factor, double zoom);

// The constants of the shader (b3).
struct alignas(16) ReliefConstants {
    float light[4];   // toward the light, in the image's axes: right, down, up; w: 1 / its up part (a flat pixel's light)
    float slope[4];   // of a difference of 1 between neighbouring pixels: across, down; the latitude of row 0, its change a row
    uint32_t on;      // the relief (0: the terrain map alone)
    uint32_t channel; // the channel that holds the heights
    float pad[2];
};
// step: pixels of the image to a pixel of the grid drawn (a reduced level).
ReliefConstants MakeReliefConstants(const Image& img, const ViewState& v, double step);

// The light on row y of img (0 none .. 1 full; below 0: no value there), as the shader has it at 100%.
void ReliefRow(const Image& img, const ReliefConstants& r, uint32_t y, float* light);
// A colour (sRGB-encoded) of a colour map under light: a flat pixel's as it is.
void ReliefColor(const ReliefConstants& r, float light, float rgb[3]);

} // namespace deneb
