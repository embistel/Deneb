#pragma once
#include "image.h"
#include "renderer.h"

#include <windows.h>
#include <string>

namespace deneb {

// 8-bit RGB rendering of img as displayed (window/level + channel mode), rows top-down, 3 bytes per pixel.
void RenderDisplay8(const Image& img, const ViewState& v, std::vector<uint8_t>& rgb);

// Puts img on the clipboard twice: CF_DIB (what you see, 8-bit) and "PNG" (native values, 8/16-bit).
bool CopyToClipboard(HWND hwnd, const Image& img, const ViewState& v, std::string& err);

} // namespace deneb
