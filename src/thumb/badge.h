#pragma once
// Explorer's badge for a file (DenebThumb.dll's icon overlays, deneb-cli marks): what it carries besides its pixels.
// Explorer draws the overlay over the file's icon or thumbnail at the size of the view, so it shows in every view,
// Details and small icons included (res/overlay_info.ico, res/overlay_info_plus.ico; tools/make_overlay_icons.py).
#include <cstddef>
#include <string>

namespace deneb {

struct ThumbMarks {
    bool exif = false;  // EXIF with something to show (what the info panel lists: camera, exposure, date taken, ...)
    size_t tags = 0;    // point tags in its XMP (in the file, else in its sidecar)
};

// What the file at path carries, from its headers and its XMP sidecar (the file is mapped: only the pages the
// headers are on are read).
ThumbMarks ReadFileMarks(const std::wstring& path);

enum class OverlayMark { None, Info, InfoPlus };  // nothing; the info sign (EXIF); with a "+" (point tags)

// The overlay Explorer shows on path: InfoPlus when its XMP has point tags (with EXIF or without), Info for EXIF
// alone. Remembered per file (its size and time, and its sidecar's), so the two overlays and Explorer's repeated
// asking read a file once. Folders, files Deneb does not open, files on network drives and cloud files not on
// this computer (placeholders: reading them would download them) get None without being read.
OverlayMark FileOverlay(const wchar_t* path);

} // namespace deneb
