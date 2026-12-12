#pragma once
// Bayer colour filter arrays (one-shot-colour astro cameras): the raw frame is one channel, each site behind a red,
// green or blue filter in a 2x2 pattern, written from its top left ("RGGB": R G on the first row, G B on the second).
#include "image.h"

#include <string>

namespace deneb {

// The four patterns, 1 .. 4 (0: none): RGGB, GRBG, GBRG, BGGR.
const char* BayerName(int i);
// s (any case, blanks around it) as one of the four patterns, upper case; empty when it is none of them.
std::string BayerParse(const std::string& s);
// The pattern seen from column dx, row dy of it (0 or 1 each): BayerShift("RGGB", 0, 1) == "GBRG".
std::string BayerShift(const std::string& p, int dx, int dy);

// Where the two greens of a one-channel image sit in its 2x2 cell, from the medians of the four sites (sampled; the
// two greens see the same light, red and blue do not): +1 at the top left and bottom right (GRBG, GBRG), -1 on the
// other diagonal (RGGB, BGGR), 0 when it cannot tell (no CFA, or the sites too much alike). medians: in site order
// (top left, top right, bottom left, bottom right); may be null.
int BayerGreens(const Image& mono, double* medians = nullptr);

// Bilinear demosaic, in place: a one-channel image whose top left 2x2 cell is in `pattern` order becomes RGB of the
// same sample type (the site's own sample kept, the two others the mean of the nearest ones; borders mirrored).
// False, and the image left as it is, when it is smaller than 2 x 2 or not one channel.
bool Debayer(Image& img, const std::string& pattern);
// 2x2 binning ("superpixel"), in place: each 2x2 cell of a one-channel image in `pattern` order becomes one RGB pixel,
// its red, the mean of its two greens and its blue. Half the width and height (an odd last row or column left out):
// a quarter of the pixels Debayer makes, and nothing interpolated, which a thumbnail needs no more than. False, and
// the image left as it is, as Debayer.
bool BayerBin(Image& img, const std::string& pattern);

} // namespace deneb
