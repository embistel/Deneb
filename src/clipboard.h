#pragma once
#include "image.h"
#include "renderer.h"

#include <windows.h>
#include <shtypes.h>
#include <string>
#include <vector>

namespace deneb {

// 8-bit RGB rendering of img as displayed (window/level + channel mode), rows top-down, 3 bytes per pixel.
void RenderDisplay8(const Image& img, const ViewState& v, std::vector<uint8_t>& rgb);
// Bottom-up 24-bit BGR DIB pixel rows (4-byte padded) from top-down 8-bit RGB.
void FillDib24(const uint8_t* rgb, uint32_t width, uint32_t height, uint8_t* bits);

// Puts img on the clipboard twice: CF_DIB (what you see, 8-bit) and "PNG" (native values, 8/16-bit, with the
// image's CICP colour and meta's ICC profile, and EXIF when meta has it, as Save writes them).
struct SourceMeta;
bool CopyToClipboard(HWND hwnd, const Image& img, const ViewState& v, std::string& err, const SourceMeta* meta = nullptr);
// Puts 8-bit RGB pixels (rows top-down, 3 bytes a pixel) on the clipboard as a bitmap (CF_DIB) alone: a PNG of them
// would hold nothing more, and encoding one takes seconds for a window of a large monitor.
bool CopyRgbToClipboard(HWND hwnd, const uint8_t* rgb, uint32_t width, uint32_t height, std::string& err);
// Files of one folder as the shell names them: the folder's item list, and each file's own in it (those that are gone
// left out).
struct ShellFiles {
    PIDLIST_ABSOLUTE folder = nullptr;
    std::vector<PITEMID_CHILD> items;
    explicit ShellFiles(const std::vector<std::wstring>& paths);
    ~ShellFiles();
    ShellFiles(const ShellFiles&) = delete;
    ShellFiles& operator=(const ShellFiles&) = delete;
};
// Puts files of one folder on the clipboard as Explorer's Ctrl+C does: CF_HDROP, Shell IDList Array, FileNameW and
// Preferred DropEffect = copy. Pasted into a folder they are copied there; into a mail or a chat, attached.
bool CopyFilesToClipboard(HWND hwnd, const std::vector<std::wstring>& paths, std::string& err);

} // namespace deneb
