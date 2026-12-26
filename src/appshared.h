#pragma once
// What app.cpp shares with browse.cpp: helpers of its own, defined there.
#include "adjust.h"
#include "hud.h"
#include "keymap.h"
#include "settings.h"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>

namespace deneb {

AdjustSet XmpAdjustForm(const AdjustSet& set);   // as an XMP keeps it: curves that change nothing are none
std::wstring RatingStars(int rating);             // five stars (the HUD draws them gold); rejected in words
// name in folder, or "stem (2).ext" ... when that is taken: never over another file. Empty when none is free.
std::wstring FreeFileName(const std::wstring& folder, const std::wstring& name);
// from copied to to through a temporary file that takes the name once it is whole. go(bytes done, of) says whether to go
// on (false: err "cancelled", nothing left of it).
using CopyGoOn = std::function<bool(uint64_t done, uint64_t total)>;
bool CopyFileWhole(const std::wstring& from, const std::wstring& to, const CopyGoOn& go, std::string& err);
// The same, or moved (on one drive a rename, at once; else copied, then deleted here), its name.ext.xmp with it.
bool SendFileTo(const std::wstring& from, const std::wstring& to, bool move, const CopyGoOn& go, std::string& err);
// What a size typed as Save resized as takes it ("800,600", "800", "800," / ",600", "50%") makes of an image of
// w x h: false (why) when it is no size.
struct BatchSize {
    uint32_t width = 0, height = 0;
    uint32_t cropX = 0, cropY = 0, cropW = 0, cropH = 0;  // the part kept first (0 wide: all of it)
    bool box = false;                                     // a width and a height: the fit decided
};
bool BatchSizeOf(const std::wstring& typed, uint32_t w, uint32_t h, ResizeFit fit, BatchSize& out, std::wstring& norm,
                 std::wstring& why);
// The size of Batch > Resize, asked as Move to asks a folder (the recent sizes listed). false: cancelled.
bool AskBatchSize(HWND owner, const std::wstring& what, std::wstring& text);
// A formula of a file's bands (View > Bands > Band maths): text in, the one shown; false: cancelled.
bool AskFormula(HWND owner, uint32_t bands, std::wstring& text);
// The quick help (App::DrawHelp): the caps of the first keys (each: how many) of commands, three or more alike on one
// cap; and a row of it, left out when there is no key.
std::vector<std::wstring> HelpKeys(const Keymap& keys, std::initializer_list<uint32_t> ids, size_t each = 1);
void HelpAdd(Hud::HelpGroup& g, std::vector<std::wstring> caps, const wchar_t* text);
// The types Copy to and Move to convert to with their Format box: (as Save as numbers them) PNG, TIFF, JPH, JPEG, WebP,
// JPEG XL, BMP.
enum : unsigned { kBatchPng = 1, kBatchTiff, kBatchJph, kBatchJpeg, kBatchWebp, kBatchJxl, kBatchBmp };

} // namespace deneb
