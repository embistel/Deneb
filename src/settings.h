#pragma once
// Display preferences kept between runs (window menu > Config, and the matching keys) in Deneb.ini: the one next
// to Deneb.exe when it exists (portable use), otherwise %APPDATA%\Deneb\Deneb.ini.
// Per-image state (zoom, pan, channel, levels, ROI, crop) is never saved.
#include "renderer.h"

#include <cstdint>
#include <string>

namespace deneb {

enum class Background : uint32_t { Dark, Black, Gray, White };

struct Settings {
    ZoomFilter filter = ZoomFilter::CatmullRom;
    bool grid = true;
    bool values = true;
    bool info = false;
    bool statusPanel = true;              // the bottom status panel (Tab)
    Background background = Background::Dark;
    double wheelStep = 0;                 // wheel zoom per notch: 0 = the zoom levels (100, 150, 200, 300% ...), else x factor
    bool gpuDecode = true;                // JPEG 2000 on the GPU (nvJPEG2000) unless other programs keep it busy; off: CPU only
    bool confirmDelete = true;            // Delete asks before moving the file to the Recycle Bin
    bool toolBar = true;                  // the adjust tools' icons at the lower right (Adjust > View adjust tools)
    uint32_t vramBudgetMB = 128;          // video memory one image may keep: larger ones are streamed in tiles (Deneb.ini only)
    uint32_t maxThreads = 0;              // CPU threads Deneb computes on at once; 0 (auto): all but one (Deneb.ini only)

    void Load();                          // a missing file or key keeps the default
    void Save(const wchar_t* key) const;  // one key only: another Deneb window may have changed the others since
};

// [External] editor in Deneb.ini: the program Q opens the image in, as written there (empty: none). Read from the
// file each time, not at start-up, so an edit of it takes effect at once; the file may be ANSI, UTF-8 or UTF-16, so a
// path with non-ASCII letters (a user name) works however it was saved. A file without the key gets it, empty, so
// it can be found there.
std::wstring ExternalEditor();

bool ParseFilter(const std::wstring& name, ZoomFilter& out);  // the .ini names: nearest, linear, catmull-rom, mitchell, lanczos
bool ParseBackground(const std::wstring& name, Background& out);  // dark, black, gray, white
const wchar_t* FilterLabel(ZoomFilter f);                     // menus and toasts
const wchar_t* BackgroundLabel(Background b);
uint32_t BackgroundColor(Background b);                       // 0xFFRRGGBB

} // namespace deneb
