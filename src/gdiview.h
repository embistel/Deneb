#pragma once
// CPU rendering of the current view into a BGRA buffer, used for the very first frame(s) while the
// Direct3D device is still being created on a background thread (driver start-up can take ~0.5 s).
#include "colorprofile.h"
#include "image.h"
#include "renderer.h"

#include <cstdint>
#include <vector>

namespace deneb {

// conv: colour management, as the image shader has it (colorprofile.h), of the picture (not of a channel shown alone
// or a false colour); null: as stored. hdrMonitor: OutputInfo's (an HDR image's first frame on an HDR monitor).
void RenderViewBGRA(const Image& img, const ViewState& v, int width, int height, uint32_t background, std::vector<uint32_t>& out,
                    const ColorConversion* conv = nullptr, bool hdrMonitor = false);

} // namespace deneb
