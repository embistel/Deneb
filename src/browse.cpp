// Quick browsing (App's browse list), Quick colour apply, and the batch jobs on the folder's images.
#include "app.h"

#include "adjustgpu.h"
#include "appshared.h"
#include "codec/codec.h"
#include "dirlist.h"

#include <commctrl.h>
#include <shellapi.h>
#include <shlwapi.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <functional>
#include <unordered_map>

namespace deneb {

namespace {

// [Browse] of deneb_keys.ini: the list's own keys (a keymap of their own, read before the window's).
enum : uint32_t { kBrowseOpen = 1, kBrowseBack, kBrowseSortNext, kBrowseSortPrev, kBrowsePageUp, kBrowsePageDown, kBrowseHome,
                  kBrowseEnd, kBrowseClear };

const wchar_t* const kSortNames[3] = {L"Name", L"Date", L"Size"};  // (A–Z, oldest first, largest first)

// The quick colour's curves in Deneb.ini, one a curve of AdjustSet.
static_assert(sizeof(QuickColorText::curves) / sizeof(QuickColorText::curves[0]) == kCurveCount);

float Smooth(float t)  // 0..1, gently at both ends
{
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

float EaseOut(float t)  // 0..1, quickly first
{
    t = std::clamp(t, 0.0f, 1.0f);
    return 1 - (1 - t) * (1 - t) * (1 - t);
}

std::wstring BytesText(uint64_t n)
{
    wchar_t buf[32];
    if (n >= (1ull << 30)) swprintf(buf, std::size(buf), L"%.2f GB", double(n) / (1ull << 30));
    else if (n >= (1ull << 20)) swprintf(buf, std::size(buf), L"%.1f MB", double(n) / (1ull << 20));
    else if (n >= 1024) swprintf(buf, std::size(buf), L"%.0f KB", double(n) / 1024);
    else swprintf(buf, std::size(buf), L"%llu bytes", static_cast<unsigned long long>(n));
    return buf;
}

std::wstring DateText(uint64_t written)  // FILETIME (UTC) in local time: "2026-12-13 14:05"
{
    if (!written) return {};
    FILETIME ft{DWORD(written), DWORD(written >> 32)};
    SYSTEMTIME utc{}, local{};
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return {};
    wchar_t buf[40];
    swprintf(buf, std::size(buf), L"%04u-%02u-%02u %02u:%02u", local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute);
    return buf;
}

// A colour adjustment in a few words: "B+12 C-5 Curve (R)".
std::wstring ColourSummary(const AdjustSet& set)
{
    std::wstring s = set.base.IsIdentity() ? std::wstring() : AdjustText(set.base);
    const std::wstring curve = CurveText(set.curves);
    if (!curve.empty()) s += (s.empty() ? L"" : L" ") + curve;
    if (!set.rois.empty()) s += (s.empty() ? L"" : L" + ") + std::to_wstring(set.rois.size()) + L" ROI";
    return s;
}

// The same colour edit, as the XMP keeps it: its curve points written to 4 digits, read back close to what they were.
bool SameColour(const AdjustSet& a0, const AdjustSet& b0)
{
    const AdjustSet a = XmpAdjustForm(a0), b = XmpAdjustForm(b0);
    if (!(a.base == b.base) || !(a.rois == b.rois)) return false;
    for (uint32_t c = 0; c < kCurveCount; ++c) {
        const std::vector<CurvePoint>&pa = a.curves[c].points, &pb = b.curves[c].points;
        if (pa.size() != pb.size()) return false;
        for (size_t i = 0; i < pa.size(); ++i)
            if (std::fabs(pa[i].x - pb[i].x) > 1e-3f || std::fabs(pa[i].y - pb[i].y) > 1e-3f) return false;
    }
    return true;
}

// [Quick colour] of Deneb.ini as ParseAdjust and ParseCurve read it.
std::wstring AdjustIni(const Adjust& a) { return AdjustCsv(a); }

std::wstring CurveIni(const Curve& c)
{
    std::wstring s;
    for (const CurvePoint& p : c.points) {
        wchar_t buf[48];
        swprintf(buf, std::size(buf), L"%s%.5g,%.5g", s.empty() ? L"" : L";", double(p.x), double(p.y));
        s += buf;
    }
    return s;
}

bool IsJpegExt(const std::wstring& ext) { return ext == L"jpg" || ext == L"jpeg" || ext == L"jpe" || ext == L"jfif"; }

// The type Batch writes a file of extension ext as (0: none Deneb writes).
unsigned TypeOfExt(const std::wstring& ext)
{
    if (IsJpegExt(ext)) return kBatchJpeg;
    if (ext == L"png") return kBatchPng;
    if (ext == L"tif" || ext == L"tiff") return kBatchTiff;
    if (ext == L"jph") return kBatchJph;
    if (ext == L"webp") return kBatchWebp;
    return 0;
}

const wchar_t* ExtOfType(unsigned type)
{
    switch (type) {
    case kBatchTiff: return L"tif";
    case kBatchJph: return L"jph";
    case kBatchJpeg: return L"jpg";
    case kBatchWebp: return L"webp";
    default: return L"png";
    }
}

const wchar_t* TypeName(unsigned type)
{
    switch (type) {
    case kBatchTiff: return L"TIFF";
    case kBatchJph: return L"JPH";
    case kBatchJpeg: return L"JPEG";
    case kBatchWebp: return L"WebP";
    default: return L"PNG";
    }
}

bool LosslessWebpImage(const Image& img) { return img.format == "WebP" && img.details.rfind("lossless", 0) == 0; }

enum class Outcome { Done, Skipped, Failed };

// img written as path in type (through a temporary file), with meta (ICC, EXIF) and xmp (null: none) inside it, or
// beside it for a .jph. lossless: WebP's.
bool WriteImage(const Image& img, const std::wstring& path, unsigned type, int quality, bool lossless, SourceMeta& meta, const Xmp* xmp,
                std::string& err)
{
    std::unique_ptr<Xmp> stamped;
    if (xmp) {
        stamped = std::make_unique<Xmp>(*xmp);
        stamped->Touch();
    }
    if (type == kBatchTiff) {
        if (stamped) meta.xmp = stamped->Serialize(kXmpPadding);
        return WriteFileSafely(path, err, [&](const std::wstring& tmp) { return EncodeTiff(img, tmp, err, &meta); });
    }
    Buffer data;
    if (type == kBatchJph) {
        std::string via;
        if (!EncodeHostJph(img, data, err, via) ||
            !WriteFileSafely(path, err, [&](const std::wstring& tmp) { return WriteWholeFile(tmp, data.data(), data.size(), err); }))
            return false;
        // The XMP beside it (name.jph.xmp); one there before goes when there is none now.
        if (stamped || HasXmpSidecar(path)) {
            std::string e;
            WriteXmp(path, stamped ? *stamped : Xmp(), e, XmpWrite::Replace);
        }
        return true;
    }
    bool ok = false;
    if (type == kBatchJpeg) ok = EncodeJpeg(img, quality, data, err, &meta);
    else if (type == kBatchWebp) ok = EncodeWebp(img, quality, lossless, data, err, &meta);
    else ok = EncodePng(img, data, err, &meta);
    if (!ok || (stamped && !EmbedXmp(data, stamped.get(), err))) return false;
    return WriteFileSafely(path, err, [&](const std::wstring& tmp) { return WriteWholeFile(tmp, data.data(), data.size(), err); });
}

ImagePtr DecodeForBatch(const std::wstring& path, bool gpuRaw, bool lens, bool cameraColor, std::string& err)
{
    DecodeOptions opt;
    opt.lensCorrection = lens;  // as the viewer shows them
    opt.cameraColor = cameraColor;
    opt.j2kPath = opt.jpegPath = CpuGpu::ForceCpu;  // the GPU decoders are the viewer's
    // An X-Trans RAW developed where the viewer develops it (the GPU unless the GPU codec is off): what Save writes.
    if (!gpuRaw) opt.rawPath = CpuGpu::ForceCpu;
    opt.computeStats = false;
    opt.sourcePath = path;  // (a map's sidecars; and a TIFF too large opens in tiles, refused below, not as an overview)
    ImagePtr img = DecodeFile(path, err, opt);
    if (img && img->tiles) {  // (what is in memory of it is the picture made smaller)
        err = "too large for the memory to write whole: open it and save a part";
        return nullptr;
    }
    return img;
}

bool MoveToRecycleBin(const std::wstring& path)
{
    std::wstring from = path;
    from.push_back(L'\0');
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_WANTNUKEWARNING;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
}

} // namespace

// ---------------------------------------------------------------------------------------------- the browse list
std::vector<KeyCommand> App::BrowseKeyCommands()
{
    return {
        {kBrowseOpen, L"Browse", L"Open the highlighted image", L"Enter"},
        {kBrowseBack, L"Browse", L"Back to the image the list opened on", L"Esc"},
        {kBrowseSortNext, L"Browse", L"Next sort order", L"Right"},
        {kBrowseSortPrev, L"Browse", L"Previous sort order", L"Left"},
        {kBrowsePageUp, L"Browse", L"Page up", L"PageUp"},
        {kBrowsePageDown, L"Browse", L"Page down", L"PageDown"},
        {kBrowseHome, L"Browse", L"First image", L"Home"},
        {kBrowseEnd, L"Browse", L"Last image", L"End"},
        {kBrowseClear, L"Browse", L"Clear colour edit (XMP)", L"R"},
    };
}

void App::LoadBrowseKeys() { browseKeys_.Load(BrowseKeyCommands()); }

// The browse list's part of the quick help (App::DrawHelp): what brings it up is the window's keys, the rest its own.
Hud::HelpGroup App::BrowseHelp()
{
    static const wchar_t* const kEdges[4] = {L"left", L"right", L"top", L"bottom"};
    const auto keys = [&](std::initializer_list<uint32_t> ids) { return HelpKeys(browseKeys_, ids); };
    Hud::HelpGroup g{L"The browse list"};
    g.column = 1;
    HelpAdd(g, BrowseListKeys(), L"Bring it up and go through it; held, faster and faster");
    if (settings_.sliderHover)
        g.rows.push_back({{L"Pointer"}, std::wstring(L"Rest it at the window's ") + kEdges[uint32_t(settings_.fileSlider) & 3] + L" edge: the list comes up"});
    g.rows.push_back({{L"Wheel", L"Drag"}, L"Move through it, over the thumbnails"});
    HelpAdd(g, keys({kBrowsePageUp, kBrowsePageDown}), L"A page back, a page on");
    HelpAdd(g, keys({kBrowseSortPrev, kBrowseSortNext}), L"Sort by name, date or size");
    HelpAdd(g, keys({kBrowseOpen}), L"Open the highlighted one (or double-click it)");
    HelpAdd(g, keys({kBrowseBack}), L"Back to the image you came from");
    g.rows.push_back({{}, L"The file's keys, stars and labels then act on the highlighted one."});
    return g;
}

bool App::BrowseKey(WPARAM vk)
{
    const uint32_t id = browseKeys_.Find(uint32_t(vk), KeyMods());
    if (!id) return false;
    const auto page = [&] {  // as many files as the view shows above (or below) the middle
        const BrowseLayout l = LayOutBrowse();
        return std::max(1, int(l.half / std::max(1.0f, l.cell + l.gap)));
    };
    switch (id) {
    case kBrowseOpen:
        if (!keyRepeat_) BrowseClose(true);
        return true;
    case kBrowseBack:
        if (keyRepeat_) return true;
        // The help, a panel, a selection: Esc closes those first (Cancel), the list after.
        if (helpPage_ || tool_ != Tool::None || hasRoi_ || tagDrag_ >= 0) return false;
        BrowseClose(false);
        return true;
    case kBrowseSortNext:
    case kBrowseSortPrev:
        if (!keyRepeat_) BrowseSort(id == kBrowseSortNext ? 1 : -1);
        return true;
    case kBrowsePageUp: BrowseStep(-1, keyRepeat_, page()); return true;
    case kBrowsePageDown: BrowseStep(+1, keyRepeat_, page()); return true;
    case kBrowseHome: BrowseGo(0, false); return true;
    case kBrowseEnd: BrowseGo(int(files_.size()) - 1, false); return true;
    case kBrowseClear:
        if (!keyRepeat_) ClearXmpColor();
        return true;
    }
    return false;
}

void App::BrowseOpen()
{
    PageRowHide();  // the one list at a time
    if (browse_.on || files_.empty() || currentPath_.empty()) return;
    browse_.on = true;
    browse_.origin = currentPath_;
    browse_.hotRow = -1;
    browse_.held = browse_.autoConfirm = false;
    browse_.keyDown = 0;
    browse_.snapValid = false;
    // (in the order it was last put in, kept in Deneb.ini: the folder's list already is)
    browse_.pos = browse_.view = index_;  // (it comes in where it is: no glide)
    browse_.vel = 0;
    browse_.fling = false;
    browse_.frameAt = NowMs();
    browse_.bumpAt = browse_.sortAt = -1e9;
    browse_.tagLift = 0;
    if (!thumbsStarted_ && shot_.out.empty()) {
        thumbs_.Start(hwnd_, kMsgThumbs);
        thumbsStarted_ = true;
    }
    if (BrowseImageUp()) BrowseShown(shown_);
    SyncThumbs();
    Invalidate();
}

void App::BrowseClose(bool open)
{
    if (!browse_.on) return;
    BrowseCommit();
    browse_.on = false;
    browse_.fling = false;
    slider_.filesHeld = false;
    if (slider_.kind == SliderKind::Files) EndSliderDrag();  // (only lets the mouse go: the list is down)
    browse_.held = browse_.autoConfirm = false;
    browse_.keyDown = 0;
    browse_.snapValid = false;
    browse_.hotRow = -1;
    KillTimer(hwnd_, kTimerBrowseLoad);
    KillTimer(hwnd_, kTimerBrowseConfirm);
    if (!open && !browse_.origin.empty() && _wcsicmp(browse_.origin.c_str(), currentPath_.c_str()) != 0) {
        const int i = FindPath(files_, browse_.origin);
        if (i >= 0) Navigate(i);  // back where the list opened (still cached, as a rule)
        else RequestAround();
    } else {
        RequestAround();
    }
    SyncThumbs();
    Invalidate();
}

void App::BrowseStep(int dir, bool repeat, int rows, bool paced)
{
    if (files_.empty() || currentPath_.empty()) return;
    if (!browse_.on) BrowseOpen();
    if (!browse_.on) return;
    const int n = int(files_.size());
    int step = std::max(1, rows);
    if (!repeat) {
        browse_.pressedAt = NowMs();
    } else if (!paced) {
        // Held: faster and faster (doubling every second and a half past 8, up to 64 a step: a folder of 100 000 files
        // gone through in under a minute), never more than a twentieth of the folder a step.
        const double t = NowMs() - browse_.pressedAt;
        const int speed = t < 700 ? 1 : t < 1600 ? 2 : t < 3000 ? 4 : t < 4500 ? 8 : t < 6000 ? 16 : t < 7500 ? 32 : 64;
        step *= std::min(speed, std::max(1, n / 20));
    }
    const int target = std::clamp(index_ + dir * step, 0, n - 1);
    if (target == index_) {  // an end: the list bumps against it
        const double now = NowMs();
        if (now - browse_.bumpAt > 280) {
            browse_.bumpAt = now;
            browse_.bumpDir = dir;
            InvalidateOverlay();
        }
        if (!repeat) BrowseGo(index_, false);  // it stops there all the same: opened as anywhere else
        return;
    }
    BrowseGo(target, repeat);
}

void App::BrowseGo(int target, bool held)
{
    if (files_.empty()) return;
    if (!browse_.on) BrowseOpen();
    if (!browse_.on) return;
    target = std::clamp(target, 0, int(files_.size()) - 1);
    browse_.held = held;
    // Wherever it stops, its image is opened as with Enter once it has been up 500 ms: from a key, counted from
    // when the key is let go (BrowseKeyUp); from the mouse, at once.
    browse_.autoConfirm = true;
    browse_.keyDown = keyNow_;
    KillTimer(hwnd_, kTimerBrowseConfirm);
    if (target != index_ || !shown_) {
        BrowseCommit();  // the file left: its colour edit into its XMP
        if (held) {
            // What is cached shows on the way; nothing is decoded until the key pauses or is let go.
            Navigate(target, false);
            SetTimer(hwnd_, kTimerBrowseLoad, 150, nullptr);
        } else {
            KillTimer(hwnd_, kTimerBrowseLoad);
            Navigate(target);
        }
    } else {
        Invalidate();
    }
    if (!browse_.keyDown && BrowseImageUp()) SetTimer(hwnd_, kTimerBrowseConfirm, 500, nullptr);
}

bool App::BrowseImageUp() const { return shown_ && !shownIsPreview_ && shown_->path == CurrentSource(); }

void App::BrowseKeyUp(WPARAM vk)
{
    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) return;
    if (browse_.held) {  // a held run ended: its image decoded now
        browse_.held = false;
        KillTimer(hwnd_, kTimerBrowseLoad);
        RequestAround();
    }
    if (!browse_.on || vk != browse_.keyDown) return;
    // The key that moved the highlight let go: its image is opened once it has been up for 500 ms (from now when
    // it is up already, else from when it comes up: BrowseShown).
    browse_.keyDown = 0;
    if (browse_.autoConfirm && BrowseImageUp()) SetTimer(hwnd_, kTimerBrowseConfirm, 500, nullptr);
}

void App::OnBrowseTimer(UINT_PTR id)
{
    KillTimer(hwnd_, id);
    if (id == kTimerBrowseLoad) {
        RequestAround();
        return;
    }
    // (Not up after all: BrowseShown starts it again when it is.) Not while the pointer holds the list: it goes when
    // the pointer leaves it (OnSliderTimer).
    const bool mouse = slider_.filesHeld || browse_.fling || (slider_.drag != SliderDrag::None && slider_.kind == SliderKind::Files);
    if (browse_.on && browse_.autoConfirm && !browse_.keyDown && BrowseImageUp() && !mouse) BrowseClose(true);
}

void App::BrowseShown(const EntryPtr& e)
{
    if (!browse_.on || !e || e->path != CurrentSource()) return;
    if (!browse_.snapValid || _wcsicmp(browse_.snapPath.c_str(), e->path.c_str()) != 0) {
        if (browse_.snapValid) BrowseCommit();  // (a file the highlight left another way: deleted, moved)
        const FileAdjust* fa = AdjustOf(e->path);
        browse_.snapPath = e->path;
        browse_.snap = fa ? fa->set : AdjustSet{};
        browse_.snapValid = true;
        uint32_t page = 0;
        SourceFile(e->path, &page);
        browse_.snapXmp = e->image && page == 0 && e->image->pageCount <= 1 && !e->image->animated;
    }
    if (browse_.autoConfirm && !browse_.keyDown) SetTimer(hwnd_, kTimerBrowseConfirm, 500, nullptr);
}

void App::BrowseCommit()
{
    if (!browse_.snapValid) return;
    const std::wstring source = browse_.snapPath;
    const FileAdjust* fa = AdjustOf(source);
    const AdjustSet now = fa ? fa->set : AdjustSet{};
    if (now == browse_.snap) return;
    browse_.snap = now;  // dealt with
    const std::wstring file = SourceFile(source), name = FileNameOf(file);
    if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) return;  // gone (deleted, moved away)
    const AdjustSet form = XmpAdjustForm(now);
    if (!browse_.snapXmp || !form.rois.empty()) {
        Toast(L"Not kept in the XMP of " + name + (form.rois.empty() ? L": a page or frame of it" : L": adjusted regions") +
              L"  ·  Ctrl+S puts it into the pixels", 2800);
        return;
    }
    if (!XmpWritable(file)) return;
    FileXmp& fx = XmpFor(file);
    if (SameColour(fx.kept, form)) return;
    fx.xmp.SetAdjustment(form);
    fx.Refresh();
    StoreXmp(file);
    Toast(form.Empty() ? L"Colour edit taken out of the XMP of " + name
                       : L"Colour edit kept in the XMP of " + name + L"  ·  " + ColourSummary(form), 1600);
}

bool App::BrowseEditable()
{
    if (!browse_.on || !image_ || currentPath_.empty()) return true;
    if (!Decoding() && _wcsicmp(SourceFile(ShownPath()).c_str(), currentPath_.c_str()) == 0) return true;
    Toast(L"Not yet: " + FileNameOf(currentPath_) + L" is still being read", 1200);
    return false;
}

void App::BrowseSort(int dir)
{
    if (!browse_.on || files_.size() < 2) return;
    SortFiles((browse_.sort + 3 + dir) % 3);
    settings_.browseSort = uint32_t(browse_.sort);  // remembered: the next list, folder and window come in it
    Remember(L"browse-sort");
    browse_.pos = browse_.view = index_;  // the new order comes in (the tag flashes), no glide through it
    browse_.vel = 0;
    browse_.sortAt = NowMs();
    RequestAround();
    SyncThumbs();
    Invalidate();
}

void App::SortFiles(int mode)
{
    browse_.sort = std::clamp(mode, 0, 2);
    if (files_.size() < 2) return;
    struct Key {
        std::wstring path, name;
        uint64_t written = 0, bytes = 0;
    };
    std::vector<Key> keys(files_.size());
    for (size_t i = 0; i < files_.size(); ++i) {
        keys[i].path = files_[i];
        keys[i].name = FileNameOf(files_[i]);
    }
    if (browse_.sort != 0) {
        // One pass over the folder for every file's date and size.
        std::unordered_map<std::wstring, std::pair<uint64_t, uint64_t>> stat;
        const std::wstring dir = DirectoryOf(files_.front());
        WIN32_FIND_DATAW fd{};
        const HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                          FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                stat[ToLower(fd.cFileName)] = {(uint64_t(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime,
                                               (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow};
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        for (Key& k : keys) {
            const auto it = stat.find(ToLower(k.name));
            if (it != stat.end()) {
                k.written = it->second.first;
                k.bytes = it->second.second;
            } else if (WIN32_FILE_ATTRIBUTE_DATA a{}; GetFileAttributesExW(k.path.c_str(), GetFileExInfoStandard, &a)) {
                k.written = (uint64_t(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
                k.bytes = (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
            }
        }
    }
    const int mode2 = browse_.sort;
    std::stable_sort(keys.begin(), keys.end(), [mode2](const Key& a, const Key& b) {
        if (mode2 == 1 && a.written != b.written) return a.written < b.written;
        if (mode2 == 2 && a.bytes != b.bytes) return a.bytes > b.bytes;
        return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0;
    });
    for (size_t i = 0; i < keys.size(); ++i) files_[i] = std::move(keys[i].path);
    ++filesGen_;
    if (!currentPath_.empty()) index_ = std::max(0, FindPath(files_, currentPath_));
    UpdateTitle();  // its place in the folder: [n/N]
}

void App::SyncThumbs()
{
    if (!thumbsStarted_) return;
    const uint32_t px = uint32_t(std::lround(128 * DpiScale()));  // the middle one's square
    // Each change to the folder's list counts (filesGen_): no path compared a frame (a folder of 100 000 files took
    // a millisecond of each one while the list was up). The cheap checks stay as a safety net.
    bool changed = px != thumbPx_ || filesGen_ != thumbGen_ || files_.size() != thumbList_.size();
    if (!changed && index_ >= 0 && size_t(index_) < files_.size()) changed = files_[size_t(index_)] != thumbList_[size_t(index_)];
    if (changed) {
        thumbList_ = files_;
        thumbPx_ = px;
        thumbGen_ = filesGen_;
        thumbs_.SetList(files_, px);
    }
    if (browse_.on) {
        const BrowseLayout l = LayOutBrowse();
        thumbs_.SetFocus(std::max(index_, 0), l.first, l.last);
    } else {
        thumbs_.SetFocus(std::max(index_, 0), -1, -1);
    }
}

void App::OnThumbs()
{
    thumbs_.Ack();
    if (browse_.on || browse_.appear > 0) InvalidateOverlay();
}

bool App::XmpWritable(const std::wstring& file)
{
    if (save_ && (!_wcsicmp(save_->path.c_str(), file.c_str()) || !_wcsicmp(save_->from.c_str(), file.c_str()))) {
        Toast(L"Not changed: the file is being written. Try again when it is done", 2000);
        return false;
    }
    if (batch_ && batch_->kind != BatchKind::Resize && !(batch_->kind == BatchKind::Convert && !batch_->recycle) &&
        std::any_of(batch_->files.begin(), batch_->files.end(), [&](const std::wstring& f) { return !_wcsicmp(f.c_str(), file.c_str()); })) {
        Toast(L"Not changed: a batch job is working on the folder's files. Try again when it is done", 2200);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------- quick colour
const AdjustSet& App::QuickColor()
{
    if (!quickColorRead_) {
        quickColorRead_ = true;
        if (shot_.out.empty()) {  // (shots never read Deneb.ini)
            const QuickColorText q = LoadQuickColor();
            AdjustSet set;
            if (!q.adjust.empty() && !ParseAdjust(q.adjust, set.base)) set.base = Adjust{};
            for (uint32_t c = 0; c < kCurveCount; ++c) {
                Curve curve;
                if (!q.curves[c].empty() && ParseCurve(q.curves[c], curve) && !curve.IsIdentity()) set.curves[c] = curve;
            }
            quickColor_ = set;
        }
    }
    return quickColor_;
}

void App::RememberQuickColor(const AdjustSet& set)
{
    const AdjustSet form = XmpAdjustForm(set);
    if (form.Empty() || !form.rois.empty()) return;
    QuickColor();  // read first: a later first read would put the older one back
    if (form == quickColor_) return;
    quickColor_ = form;
    QuickColorText q;
    if (!form.base.IsIdentity()) q.adjust = AdjustIni(form.base);
    for (uint32_t c = 0; c < kCurveCount; ++c)
        if (!form.curves[c].Empty()) q.curves[c] = CurveIni(form.curves[c]);
    if (LogEnabled()) Log("quick colour -> %s%s%s", WideToUtf8(q.adjust).c_str(), q.adjust.empty() ? "" : " ", WideToUtf8(q.curves[0]).c_str());
    if (shot_.out.empty()) SaveQuickColor(q);
}

void App::NoteColourEdit(const AdjustSet& before, const AdjustSet& after)
{
    AdjustSet was = XmpAdjustForm(before), now = XmpAdjustForm(after);
    was.rois.clear();
    now.rois.clear();
    if (!SameColour(was, now)) RememberQuickColor(now);  // (back to no colour edit at all: the last one stays)
}

void App::QuickColorApply()
{
    const AdjustSet& quick = QuickColor();
    if (quick.Empty()) {
        Toast(L"No quick colour yet: adjust the colour of an image first (B, H, J, U, C, T)", 2600);
        return;
    }
    if (toolDrag_ || currentPath_.empty()) return;
    if (!image_ || Decoding() || !savedOver_.empty()) {
        Toast(L"Not yet: " + FileNameOf(currentPath_) + L" is still being read", 1200);
        return;
    }
    if (!BrowseEditable()) return;
    AdjustSet q = quick;
    if (!image_->IsCmyk()) q.curves[kCurveK] = Curve{};  // K's curve is of CMYK pictures only
    if (q.Empty()) {
        Toast(L"Quick colour is a K curve: of CMYK pictures only", 1600);
        return;
    }
    const std::wstring key = AdjustKey(ShownPath());
    FileAdjust& fa = adjusts_[key];
    if (SameColour(fa.set, q)) {
        Toast(L"Quick colour is on already: " + ColourSummary(q), 1200);
        return;
    }
    const AdjustSet before = fa.set;
    fa.set = q;
    fa.history.Record(before, fa.set);
    cropWasLast_ = false;
    Toast(L"Quick colour: " + ColourSummary(q) + (browse_.on ? L"  ·  kept in its XMP as you move on" : L"  ·  Ctrl+S keeps it"), 2000);
    Invalidate();
}

void App::ClearXmpColor()
{
    if (currentPath_.empty()) return;
    const std::wstring file = browse_.on || !image_ ? currentPath_ : ShownFile(), name = FileNameOf(file);
    if (!XmpWritable(file)) return;
    bool any = false;
    // The session's adjustment of the file (its first page): one undo step.
    if (FileAdjust* fa = AdjustOf(file); fa && !fa->set.Empty()) {
        const AdjustSet before = fa->set;
        fa->set = AdjustSet{};
        fa->history.Record(before, fa->set);
        cropWasLast_ = false;
        any = true;
    }
    FileXmp& fx = XmpFor(file);
    if (!fx.kept.Empty()) {
        fx.xmp.SetAdjustment({});
        fx.Refresh();
        StoreXmp(file);
        any = true;
    }
    if (browse_.snapValid && !_wcsicmp(SourceFile(browse_.snapPath).c_str(), file.c_str())) {
        const FileAdjust* fa = AdjustOf(browse_.snapPath);
        browse_.snap = fa ? fa->set : AdjustSet{};  // nothing left for the list to keep
    }
    Toast(any ? L"Colour edit cleared: " + name + L" (its XMP too)" : L"No colour edit on " + name, 1400);
    Invalidate();
}

// ---------------------------------------------------------------------------------------------- layout and drawing
void App::StepBrowse()
{
    const double now = NowMs();
    // The time this frame moves things on: since the last one while they move (a late frame catches up, up to three
    // refreshes' worth), one refresh when they start (not the pause before: no jump on the first frame).
    const double gap = now - browse_.frameAt;
    browse_.frameAt = now;
    if (browse_.moving && gap > 2 && gap < 40) browse_.period += (gap - browse_.period) * 0.1;
    const double dt = browse_.moving ? std::clamp(gap, 0.0, 3 * browse_.period) : browse_.period;
    browse_.frameDt = dt;
    bool moving = false;
    // Coming in (110 ms) or going out (80 ms).
    if (browse_.on && browse_.appear < 1) {
        browse_.appear = std::min(1.0f, browse_.appear + float(dt / 110.0));
        moving = true;
    } else if (!browse_.on && browse_.appear > 0) {
        browse_.appear = std::max(0.0f, browse_.appear - float(dt / 80.0));
        moving = true;
    }
    browse_.moving = moving;
    // While the list is up, the decoders' threads (every core but one) at the priority of the GPU driver's own: a
    // thread of the driver woken for a frame then goes before them (Windows lifts a woken thread a step), where at
    // ABOVE_NORMAL a gigapixel decode kept it waiting and every frame of the list's motion took two refreshes.
    const int workers = browse_.on || browse_.appear > 0 ? THREAD_PRIORITY_NORMAL : THREAD_PRIORITY_ABOVE_NORMAL;
    if (workers != browse_.workers) {
        SetWorkerPriority(workers);
        browse_.workers = workers;
    }
    if (browse_.appear <= 0 || files_.empty()) {
        if (moving) InvalidateOverlay();
        return;
    }
    const int n = int(files_.size());
    const double goal = std::clamp(index_, 0, n - 1);
    double& p = browse_.pos;
    double& v = browse_.vel;
    if (slider_.drag >= SliderDrag::Strip && slider_.kind == SliderKind::Files) {
        // Held by the mouse (the strip, or the scroll bar's knob): where the pointer put it (SliderMove).
    } else if (browse_.fling) {
        // Let go moving: on at its speed, slowing down (a third of it gone each 130 ms), the file in the middle shown
        // on the way as a held key shows it; at an end, or slow enough, it stops at the nearest file.
        p += v * dt;
        v *= std::exp(-dt / 330.0);
        const bool end = p <= 0 || p >= n - 1;
        p = std::clamp(p, 0.0, double(n - 1));
        const int at = int(std::lround(p));
        if (end || std::fabs(v) < 0.0025) {
            browse_.fling = false;
            v = 0;
            SliderGo(SliderKind::Files, at, false);
        } else if (at != index_) {
            SliderGo(SliderKind::Files, at, true);
        }
        moving = true;
    } else {
        // To the current file on a critically damped spring, solved exactly for the frame: it sets off at once, keeps
        // its speed through the next key's step (no lurch at each one, a held key runs smoothly) and settles with no
        // long tail. From a long way off it covers only the last files of the way.
        p = std::clamp(p, -1.0, double(n));
        if (std::fabs(goal - p) > 8) p = goal - std::copysign(8.0, goal - p);
        constexpr double w = 0.042;  // a ms: 95 % of a step in 110 ms
        const double d0 = p - goal, c = v + w * d0, e = std::exp(-w * dt);
        p = goal + (d0 + c * dt) * e;
        v = (v - w * c * dt) * e;
        if (std::fabs(goal - p) < 0.002 && std::fabs(v) < 0.0004) {
            p = goal;
            v = 0;
        } else {
            moving = true;
        }
    }
    // A bump at an end: out and back in 320 ms.
    double bump = 0;
    if (const double t = now - browse_.bumpAt; t < 320) {
        const double u = t / 50.0;
        bump = browse_.bumpDir * 0.26 * u * std::exp(1 - u);
        moving = true;
    }
    browse_.view = p + bump;
    if (now - browse_.sortAt < 450) moving = true;
    browse_.moving = moving;
    if (moving) InvalidateOverlay();  // the next frame (Render validated this one's), the image as it is
}

App::BrowseLayout App::LayOutBrowse() const
{
    BrowseLayout l;
    const float s = DpiScale(), W = float(std::max(clientW_, 1));
    const Edge edge = settings_.fileSlider;
    const bool across = Across(edge);
    l.cell = std::round(64 * s);
    l.cellMid = std::round(128 * s);
    l.gap = std::round(18 * s);
    l.gapMid = std::round((across ? 24 : 44) * s);  // at the left or right the tag sits in it, over the middle one
    // The thumbnails' axis 34 px in from the edge (the scroll bar between) and the middle one's half.
    l.axis = SliderAxis(edge, std::round(34 * s + l.cellMid / 2));
    const EdgeAxis& a = l.axis;
    l.half = (a.hi - a.lo) / 2;
    const D2D1_POINT_2F c = a.Point(a.mid, a.cross);
    l.cx = c.x;
    l.cy = c.y;
    const float past = l.cellMid / 2 + std::round(18 * s);  // the middle one's far side, and a gap
    float inner = 0;  // the room's inner end
    if (!across) {  // a text column beside the thumbnails, on the window's side
        const float width = std::clamp(W * 0.3f, 180 * s, 320 * s);
        if (edge == Edge::Left) {
            l.textLeft = l.cx + past;
            l.textRight = std::max(l.textLeft, std::min(W - 8 * s, l.textLeft + width));
            inner = l.textRight;
        } else {
            l.textRight = l.cx - past;
            l.textLeft = std::min(l.textRight, std::max(8 * s, l.textRight - width));
            inner = l.textLeft;
        }
    } else {  // the current file's text past the tag, a block centred on it (name, marks and three lines)
        const float width = std::clamp(W * 0.5f, 240 * s, 560 * s);
        l.textLeft = std::round(l.cx - width / 2);
        l.textRight = l.textLeft + width;
        l.textAt = a.cross + a.in * (l.cellMid / 2 + std::round(32 * s));
        inner = l.textAt + a.in * std::round((23 + 18 * 4) * s);
    }
    l.box = a.Rect(a.lo, a.hi, a.edgeAt, inner);
    const int n = int(files_.size());
    if (n == 0) return l;
    l.pos = browse_.on || browse_.appear > 0 ? browse_.view : double(index_);
    // The files on screen: as many as half the view holds each side of the middle, and one more.
    const double reach = 2 + (l.half + l.cellMid) / double(l.cell + l.gap);
    l.first = std::clamp(int(std::floor(l.pos - reach)), 0, n - 1);
    l.last = std::clamp(int(std::ceil(l.pos + reach)), 0, n - 1);
    return l;
}

D2D1_RECT_F App::BrowseCell(const BrowseLayout& l, int i, float* focus, D2D1_RECT_F* row) const
{
    const double d = double(i) - l.pos, a = std::fabs(d);
    const double nearest = l.cellMid / 2 + l.gapMid + l.cell / 2;  // the middle's centre to its neighbours'
    const double off = a <= 1 ? a * nearest : nearest + (a - 1) * (l.cell + l.gap);
    const float f = 1 - Smooth(float(std::min(a, 1.0)));
    const float side = l.cell + (l.cellMid - l.cell) * f;
    const EdgeAxis& ax = l.axis;
    const float along = ax.mid + float(d < 0 ? -off : off);
    if (focus) *focus = f;
    if (row) {  // the square and its text (at the top or bottom: the square, the gaps either side)
        const float h = std::max(side / 2 + l.gap / 2, (l.cell + l.gap) / 2), out = l.cellMid / 2 + std::round(16 * DpiScale());
        const float inner = ax.Across() ? ax.cross + ax.in * (side / 2 + std::round(8 * DpiScale()))
                                        : (ax.edge == Edge::Left ? l.textRight : l.textLeft);
        *row = ax.Rect(along - h, along + h, ax.cross - ax.in * out, inner);
    }
    return ax.Rect(along - side / 2, along + side / 2, ax.cross - side / 2, ax.cross + side / 2);
}

bool App::InBrowseList(int x, int y) const { return BrowseRowAt(x, y) >= 0; }

int App::BrowseRowAt(int x, int y) const
{
    if (!browse_.on || files_.empty()) return -1;
    const BrowseLayout l = LayOutBrowse();
    if (x < l.box.left || x >= l.box.right || y < l.box.top || y >= l.box.bottom) return -1;
    // The one nearest the middle first: at the top or bottom the middle one's square reaches over its neighbours'.
    std::vector<std::pair<double, int>> order;
    for (int i = l.first; i <= l.last; ++i) order.emplace_back(std::fabs(double(i) - l.pos), i);
    std::sort(order.begin(), order.end());
    for (const auto& [dist, i] : order) {
        D2D1_RECT_F r{};
        BrowseCell(l, i, nullptr, &r);
        const float at = l.axis.Along((r.left + r.right) / 2, (r.top + r.bottom) / 2);
        if (std::fabs(at - l.axis.mid) > l.half) continue;  // faded out at the view's edge
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return i;
    }
    return -1;
}

void App::DrawBrowse()
{
    // A batch job: its bar above the status bar.
    if (batch_) {
        const size_t done = batch_->done, total = std::max<size_t>(batch_->files.size(), 1);
        std::wstring now;
        {
            std::lock_guard lk(batch_->m);
            now = batch_->now;
        }
        const double at = double(done) / double(total);
        const std::wstring text = batch_->title + L"  " + std::to_wstring(done) + L" / " + std::to_wstring(batch_->files.size()) +
                                  (batch_->cancel ? L"  ·  stopping…" : now.empty() ? L"" : L"  ·  " + now);
        const float bottom = float(clientH_) - (showStatus_ && !sizing_ ? hud_.StatusBarHeight() : 0.0f);
        hud_.ProgressBar(text, at, at, true, 0, bottom);
    }
    if (browse_.appear <= 0 || files_.empty()) return;
    const BrowseLayout l = LayOutBrowse();
    const int n = int(files_.size());
    const float s = DpiScale();
    const double now = NowMs();
    // Coming in: from the edge, fading in; a new order: the files come in again, a little.
    const float appear = EaseOut(browse_.appear);
    const float sortIn = EaseOut(float((now - browse_.sortAt) / 180.0));
    const EdgeAxis& ax = l.axis;
    const bool across = ax.Across();
    const float slide = ax.in * (-(1 - appear) * 32 * s - (1 - sortIn) * 18 * s);  // toward the edge
    const float slideX = across ? 0.0f : slide, slideY = across ? slide : 0.0f;
    Hud::BrowseView v;
    v.edge = int(ax.edge);
    v.tagBelow = ax.edge == Edge::Top;
    std::vector<std::pair<double, int>> order;  // farthest from the middle first: the current file over its neighbours
    for (int i = l.first; i <= l.last; ++i) order.emplace_back(std::fabs(double(i) - l.pos), i);
    std::sort(order.begin(), order.end(), std::greater<>());
    for (const auto& [dist, i] : order) {
        float focus = 0;
        D2D1_RECT_F cell = BrowseCell(l, i, &focus);
        // Fading out towards the axis' ends.
        const float along = ax.Along((cell.left + cell.right) / 2, (cell.top + cell.bottom) / 2);
        const float edge = 1 - Smooth((std::fabs(along - ax.mid) / std::max(1.0f, l.half) - 0.62f) / 0.38f);
        if (edge <= 0.01f) continue;
        if (i == browse_.hotRow && i != index_) {  // under the pointer: a little larger
            const float g = (cell.right - cell.left) * 0.05f;
            cell = D2D1::RectF(cell.left - g, cell.top - g, cell.right + g, cell.bottom + g);
        }
        cell = D2D1::RectF(cell.left + slideX, cell.top + slideY, cell.right + slideX, cell.bottom + slideY);
        const std::wstring& path = files_[size_t(i)];
        Hud::BrowseItem it;
        it.cell = cell;
        if (across) {  // the text past the tag, centred on the thumbnail (the current file's alone)
            const float w = l.textRight - l.textLeft;
            it.textLeft = std::round(along - w / 2);
            it.textRight = it.textLeft + w;
            it.textAt = l.textAt + slideY;
        } else {
            it.textLeft = l.textLeft + slideX;
            it.textRight = l.textRight + slideX;
        }
        it.alpha = appear * (0.3f + 0.7f * sortIn) * edge;
        it.focus = focus;
        it.origin = !_wcsicmp(path.c_str(), browse_.origin.c_str());
        it.thumb = thumbs_.Get(path);
        it.failed = !it.thumb && thumbs_.Failed(path);
        it.name = across && focus < 0.02f ? std::wstring() : FileNameOf(path);
        // What is known of it: Deneb's copy of its XMP (with this session's changes) first, else what the cache read.
        ThumbFileInfo info;
        const bool haveInfo = thumbs_.Info(path, info);
        const FileXmp* fx = XmpOf(path);
        const int rating = fx ? fx->rating : info.rating;
        const std::wstring& label = fx ? fx->label : info.label;
        const bool kept = fx ? !fx->kept.Empty() : info.colorKept;
        const std::wstring keptText = fx ? ColourSummary(fx->kept) : info.colorText;
        const FileAdjust* fa = AdjustOf(path);
        const bool edited = fa && !SameColour(fa->set, fx ? fx->kept : AdjustSet{}) && (fx || !fa->set.Empty());
        it.marks = rating < 0 ? std::wstring(L"Rejected") : RatingStars(rating);
        if (!label.empty()) it.marks += L"   ● " + label;  // the dot in the label's colour
        if (edited) it.marks += L"   colour edited";
        else if (kept) it.marks += L"   colour (XMP)";
        if (across && focus < 0.02f) it.marks.clear();  // at the top or bottom the current file's text alone
        if (i == index_) {
            if (edited) it.lines.push_back(fa->set.Empty() ? L"Cleared, not kept yet" : ColourSummary(fa->set) + L"  (not kept yet)");
            else if (kept) it.lines.push_back(L"XMP: " + keptText);
            if (haveInfo) it.lines.push_back(DateText(info.written));
            std::wstring what = haveInfo ? BytesText(info.bytes) : std::wstring();
            const auto add = [&what](const std::wstring& t) { what += (what.empty() ? L"" : L" · ") + t; };
            if (image_ && !Decoding() && _wcsicmp(SourceFile(ShownPath()).c_str(), path.c_str()) == 0) {
                add(std::to_wstring(SourceWidth()) + L"×" + std::to_wstring(SourceHeight()));
                add(Utf8ToWide(image_->format));
            } else if (_wcsicmp(path.c_str(), currentPath_.c_str()) == 0) {
                add(L"reading…");
            }
            if (!what.empty()) it.lines.push_back(what);
        }
        v.items.push_back(std::move(it));
    }
    // The tag: the order and the place, just above the current file's picture (following its height).
    v.sort = kSortNames[std::clamp(browse_.sort, 0, 2)];
    v.place = std::to_wstring(std::clamp(index_, 0, n - 1) + 1) + L" / " + std::to_wstring(n);
    // While the mouse holds or flings the strip it can stop between two files: the tag rides on the current one then
    // (eased along, so letting go does not make it jump).
    const bool mouse = browse_.fling || (slider_.drag >= SliderDrag::Strip && slider_.kind == SliderKind::Files);
    float size = l.cellMid, along = 0;
    if (mouse && index_ >= 0 && index_ < n) {
        const D2D1_RECT_F c = BrowseCell(l, index_, nullptr);
        along = ax.Along((c.left + c.right) * 0.5f, (c.top + c.bottom) * 0.5f) - ax.mid;
        size = c.right - c.left;
    }
    browse_.tagAlong += (along - browse_.tagAlong) * float(1 - std::exp(-browse_.frameDt / 35.0));
    if (std::fabs(along - browse_.tagAlong) < 0.5f) browse_.tagAlong = along;
    else InvalidateOverlay();
    float half = size / 3;
    if (index_ >= 0 && index_ < n)
        if (const auto t = thumbs_.Get(files_[size_t(index_)]); t && t->width && t->height)
            half = float(t->height) * std::min(size / float(t->width), size / float(t->height)) / 2;
    half += 3 * s;  // its white box
    if (browse_.tagLift <= 0) browse_.tagLift = half;
    browse_.tagLift += (half - browse_.tagLift) * float(1 - std::exp(-browse_.frameDt / 35.0));
    if (std::fabs(half - browse_.tagLift) < 0.5f) browse_.tagLift = half;
    else InvalidateOverlay();
    // Close over its box (under it at the top edge).
    const D2D1_POINT_2F at = ax.Point(ax.mid + browse_.tagAlong, ax.cross);
    v.tag = v.tagBelow ? D2D1::Point2F(std::round(at.x + slideX), std::round(at.y + slideY + browse_.tagLift - 1 * s))
                       : D2D1::Point2F(std::round(at.x + slideX), std::round(at.y + slideY - browse_.tagLift + 1 * s));
    v.tagAlpha = appear;
    v.tagFlash = 1 - Smooth(float((now - browse_.sortAt) / 450.0));
    hud_.BrowseList(v);
    // The round scroll bar between the thumbnails and the edge: a long folder at a glance, and fast by its knob.
    DrawSliderBar(SliderKind::Files, ax, n, l.pos, 2 * l.half / double(l.cell + l.gap), appear);
}

// ---------------------------------------------------------------------------------------------- batch jobs
void App::StartBatch(BatchKind kind)
{
    if (batch_) {
        Toast(L"A batch job is under way: wait for it, or stop it (Batch > Cancel)", 2200);
        return;
    }
    if (files_.empty() || currentPath_.empty()) return;
    if (save_) {
        Toast(L"A file is being saved: try again when it is done", 1800);
        return;
    }
    if (browse_.on) BrowseCommit();
    auto b = std::make_unique<Batch>();
    b->kind = kind;
    b->files = files_;
    b->quality = int(settings_.saveQuality);
    const std::wstring folder = DirectoryOf(files_.front());
    const std::wstring count = std::to_wstring(b->files.size()) + (b->files.size() == 1 ? L" image" : L" images");
    TASKDIALOGCONFIG tc{sizeof(tc)};
    tc.hwndParent = hwnd_;
    tc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    tc.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    std::wstring content;
    int button = IDCANCEL, radio = 0;
    BOOL verify = FALSE;
    switch (kind) {
    case BatchKind::Convert: {
        const std::wstring q = std::to_wstring(b->quality);
        const std::wstring jpeg = L"JPEG, quality " + q + L" (8-bit)", webp = L"WebP, quality " + q + L" (8-bit)";
        const TASKDIALOG_BUTTON radios[] = {{kBatchPng, L"PNG (lossless)"}, {kBatchTiff, L"TIFF (lossless)"},
                                            {kBatchJph, L"JPH, HTJ2K (lossless)"}, {kBatchJpeg, jpeg.c_str()}, {kBatchWebp, webp.c_str()}};
        const TASKDIALOG_BUTTON buttons[] = {{IDOK, L"Convert"}};
        content = count + L" of " + folder + L".\nEach is written as a new file beside it (name.png, or name (2).png when that is taken), "
                  L"with its ICC profile, EXIF and XMP (a colour edit kept there stays). Files already of that type, and float or HDR "
                  L"images for JPEG and WebP, are left alone.";
        tc.pszWindowTitle = L"Batch convert";
        tc.pszMainInstruction = L"Convert the folder's images to";
        tc.pszContent = content.c_str();
        tc.pRadioButtons = radios;
        tc.cRadioButtons = UINT(std::size(radios));
        tc.nDefaultRadioButton = kBatchPng;
        tc.pButtons = buttons;
        tc.cButtons = UINT(std::size(buttons));
        tc.nDefaultButton = IDOK;
        tc.pszVerificationText = L"Move the originals to the Recycle Bin";
        if (FAILED(TaskDialogIndirect(&tc, &button, &radio, &verify)) || button != IDOK) return;
        b->type = UINT(radio);
        b->recycle = verify != FALSE;
        b->title = std::wstring(L"Converting to ") + TypeName(b->type);
        break;
    }
    case BatchKind::Bake: {
        const TASKDIALOG_BUTTON buttons[] = {{IDOK, L"Put them into the pixels"}};
        content = L"The colour edits kept in the XMP of the " + count + L" of " + folder +
                  L" go into their pixels, and out of their XMP. The files are written over: JPEG and lossy WebP encoded again at "
                  L"quality " + std::to_wstring(b->quality) + L", PNG, TIFF, JPH and lossless WebP stay lossless. Files without "
                  L"one, of other types, of several pages or frames are left alone.";
        tc.pszWindowTitle = L"Batch: XMP colour into the pixels";
        tc.pszMainInstruction = L"Put the XMP colour edits into the pixels?";
        tc.pszContent = content.c_str();
        tc.pButtons = buttons;
        tc.cButtons = UINT(std::size(buttons));
        tc.nDefaultButton = IDCANCEL;
        tc.pszMainIcon = TD_WARNING_ICON;
        if (FAILED(TaskDialogIndirect(&tc, &button, nullptr, nullptr)) || button != IDOK) return;
        b->title = L"Putting XMP colour into the pixels";
        break;
    }
    case BatchKind::Resize: {
        std::wstring text;
        if (!AskBatchSize(hwnd_, count, text)) return;
        BatchSize probe;
        std::wstring norm, why;
        if (!BatchSizeOf(text, 3000, 2000, ResizeFit::Crop, probe, norm, why)) {
            Toast(why.empty() ? L"No size typed" : why, 2200);
            return;
        }
        ResizeFit fit = LoadRecentSizes().fit;
        if (probe.box) {  // a width and a height: how an image of another ratio fits them
            const TASKDIALOG_BUTTON radios[] = {{int(ResizeFit::Crop) + 1, L"Crop to fill (the middle part kept)"},
                                                {int(ResizeFit::Stretch) + 1, L"Stretch (squashed to that ratio)"},
                                                {int(ResizeFit::Inside) + 1, L"Fit inside (the ratio kept, one side smaller)"}};
            const TASKDIALOG_BUTTON buttons[] = {{IDOK, L"Resize"}};
            content = L"Images of another aspect ratio than " + norm + L":";
            tc.pszWindowTitle = L"Batch resize";
            tc.pszMainInstruction = L"How do the images fit the size?";
            tc.pszContent = content.c_str();
            tc.pRadioButtons = radios;
            tc.cRadioButtons = UINT(std::size(radios));
            tc.nDefaultRadioButton = int(fit) + 1;
            tc.pButtons = buttons;
            tc.cButtons = UINT(std::size(buttons));
            tc.nDefaultButton = IDOK;
            if (FAILED(TaskDialogIndirect(&tc, &button, &radio, nullptr)) || button != IDOK) return;
            fit = ResizeFit(std::clamp(radio - 1, 0, 2));
        }
        if (shot_.out.empty()) RememberSize(norm, fit);
        b->size = norm;
        b->fit = fit;
        b->title = L"Resizing to " + norm;
        break;
    }
    case BatchKind::QuickColor: {
        b->set = QuickColor();
        if (b->set.Empty()) {
            Toast(L"No quick colour yet: adjust the colour of an image first (B, H, J, U, C, T)", 2600);
            return;
        }
        const TASKDIALOG_BUTTON buttons[] = {{IDOK, L"Apply to all"}};
        content = L"Quick colour (" + ColourSummary(b->set) + L") goes into the XMP of the " + count + L" of " + folder +
                  L", in place of a colour edit kept there. Their pixels stay as they are.";
        tc.pszWindowTitle = L"Batch quick colour";
        tc.pszMainInstruction = L"Apply quick colour to every image of the folder?";
        tc.pszContent = content.c_str();
        tc.pButtons = buttons;
        tc.cButtons = UINT(std::size(buttons));
        tc.nDefaultButton = IDCANCEL;
        if (FAILED(TaskDialogIndirect(&tc, &button, nullptr, nullptr)) || button != IDOK) return;
        b->title = L"Quick colour";
        break;
    }
    }
    if (xmpWriter_) xmpWriter_->Wait();  // what Deneb was writing, first
    b->gpuRaw = settings_.gpuDecode;
    b->lens = settings_.lensCorrection;
    b->cameraColor = settings_.cameraColor;
    b->notify = hwnd_;
    Batch* job = b.get();
    batch_ = std::move(b);
    Log("batch: %s, %zu files", WideToUtf8(job->title).c_str(), job->files.size());
    job->thread = std::thread([this, job] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
        RunBatch(*job);
        if (com) CoUninitialize();
        job->finished = true;
        PostMessageW(job->notify, kMsgBatch, 0, 0);
    });
    Toast(job->title + L"  ·  " + count + L"  ·  Esc or Batch > Cancel stops it", 2200);
    Invalidate();
}

// On the batch's thread: nothing of the App but the Batch is touched here.
void App::RunBatch(Batch& b)
{
    const auto post = [&] {
        if (!b.posted.exchange(true) && !PostMessageW(b.notify, kMsgBatch, 0, 0)) b.posted = false;
    };
    for (const std::wstring& path : b.files) {
        if (b.cancel) break;
        {
            std::lock_guard lk(b.m);
            b.now = FileNameOf(path);
        }
        post();
        std::string err;
        Outcome out = Outcome::Failed;
        std::wstring made, became;
        try {
            const std::wstring ext = ExtensionOf(path), folder = DirectoryOf(path);
            switch (b.kind) {
            case BatchKind::Convert: {
                const unsigned type = b.type;
                if (TypeOfExt(ext) == type) { out = Outcome::Skipped; break; }
                const ImagePtr img = DecodeForBatch(path, b.gpuRaw, b.lens, b.cameraColor, err);
                if (!img) break;
                const bool lossy = type == kBatchJpeg || type == kBatchWebp;
                if (lossy && (img->type == PixelType::F32 || img->color.IsHdr())) { out = Outcome::Skipped; break; }
                SourceMeta meta;
                ReadSourceMeta(path, meta);
                AddExifSpaceIcc(meta, path);
                meta.orientation = 1;  // (the decoder turned the pixels)
                Xmp xmp;
                const std::string packet = ReadXmpPacket(path);
                const bool hasXmp = !packet.empty() && xmp.Parse(packet);
                if (hasXmp) xmp.DropPixelFields();
                const std::wstring target = FreeFileName(folder, StemOf(path) + L"." + ExtOfType(type));
                if (target.empty()) { err = "no free name"; break; }
                if (!WriteImage(*img, target, type, b.quality, false, meta, hasXmp ? &xmp : nullptr, err)) break;
                made = target;
                if (b.recycle && MoveToRecycleBin(path)) {
                    CarrySidecar(path, L"", false);  // its name.ext.xmp too
                    became = target;
                }
                out = Outcome::Done;
                break;
            }
            case BatchKind::Bake: {
                const unsigned type = TypeOfExt(ext);
                if (!type) { out = Outcome::Skipped; break; }
                Xmp xmp;
                const std::string packet = ReadXmpPacket(path);
                AdjustSet set;
                if (packet.empty() || !xmp.Parse(packet) || !xmp.Adjustment(set) || set.Empty()) { out = Outcome::Skipped; break; }
                const ImagePtr img = DecodeForBatch(path, b.gpuRaw, b.lens, b.cameraColor, err);
                if (!img) break;
                if (img->pageCount > 1 || img->animated) { out = Outcome::Skipped; break; }
                const bool lossless = type == kBatchWebp && LosslessWebpImage(*img);
                ApplyAdjust(*img, set);
                SourceMeta meta;
                ReadSourceMeta(path, meta);
                AddExifSpaceIcc(meta, path);
                meta.orientation = 1;
                xmp.SetAdjustment({});
                xmp.DropPixelFields();
                if (!WriteImage(*img, path, type, b.quality, lossless, meta, &xmp, err)) break;
                out = Outcome::Done;
                break;
            }
            case BatchKind::Resize: {
                const ImagePtr img = DecodeForBatch(path, b.gpuRaw, b.lens, b.cameraColor, err);
                if (!img) break;
                BatchSize size;
                std::wstring norm, why;
                if (!BatchSizeOf(b.size, img->width, img->height, b.fit, size, norm, why)) {
                    err = WideToUtf8(why);
                    break;
                }
                ImagePtr part = img;
                if (size.cropW && size.cropH) part = CropImage(*img, size.cropX, size.cropY, size.cropW, size.cropH);
                ImagePtr sized = part ? ResizeImage(*part, size.width, size.height) : nullptr;
                if (!sized) { err = "could not resize"; break; }
                unsigned type = TypeOfExt(ext);
                if (!type || ((type == kBatchJpeg || type == kBatchWebp) && (sized->type == PixelType::F32 || sized->color.IsHdr())))
                    type = kBatchPng;
                const bool lossless = type == kBatchWebp && LosslessWebpImage(*img);
                SourceMeta meta;
                ReadSourceMeta(path, meta);
                AddExifSpaceIcc(meta, path);
                meta.orientation = 1;
                Xmp xmp;
                const std::string packet = ReadXmpPacket(path);
                const bool hasXmp = !packet.empty() && xmp.Parse(packet);
                if (hasXmp) {
                    xmp.DropPixelFields();
                    if (size.cropW) xmp.MapRegions([](double&, double&, double&, double&) { return false; }, 0, 0);  // cut: tags go
                }
                const std::wstring target = FreeFileName(folder, StemOf(path) + L"_" + std::to_wstring(size.width) + L"x" +
                                                                     std::to_wstring(size.height) + L"." + ExtOfType(type));
                if (target.empty()) { err = "no free name"; break; }
                if (!WriteImage(*sized, target, type, b.quality, lossless, meta, hasXmp ? &xmp : nullptr, err)) break;
                made = target;
                out = Outcome::Done;
                break;
            }
            case BatchKind::QuickColor: {
                Xmp xmp;
                const std::string packet = ReadXmpPacket(path);
                if (!packet.empty()) xmp.Parse(packet);
                AdjustSet now;
                xmp.Adjustment(now);
                if (SameColour(now, b.set)) { out = Outcome::Skipped; break; }
                xmp.SetAdjustment(b.set);
                if (!WriteXmp(path, xmp, err)) break;
                out = Outcome::Done;
                break;
            }
            }
        } catch (const std::exception& e) {
            err = e.what();
            out = Outcome::Failed;
        } catch (...) {
            err = "failed";
            out = Outcome::Failed;
        }
        if (out == Outcome::Failed) Log("batch: %s: %s", WideToUtf8(FileNameOf(path)).c_str(), err.c_str());
        {
            std::lock_guard lk(b.m);
            if (out == Outcome::Done) {
                ++b.ok;
                if (b.kind == BatchKind::Bake || b.kind == BatchKind::QuickColor) b.changed.push_back(path);
                if (!made.empty()) b.made.push_back(made);
                if (!became.empty()) b.gone.emplace_back(path, became);
            } else if (out == Outcome::Skipped) {
                ++b.skipped;
            } else {
                ++b.failed;
                if (b.firstError.empty()) b.firstError = FileNameOf(path) + L": " + Utf8ToWide(err.empty() ? "failed" : err);
            }
        }
        ++b.done;
        post();
    }
}

void App::OnBatch()
{
    if (!batch_) return;
    Batch& b = *batch_;
    b.posted = false;
    std::vector<std::wstring> changed;
    {
        std::lock_guard lk(b.m);
        changed.swap(b.changed);
    }
    bool reload = false;
    for (const std::wstring& f : changed) {
        // Its XMP (and, put into the pixels, its pixels) changed: what Deneb holds of it is read again.
        const std::wstring key = ToLower(f);
        const auto it = xmps_.find(key);
        const AdjustSet oldKept = it != xmps_.end() ? XmpAdjustForm(it->second.kept) : AdjustSet{};
        xmps_.erase(key);
        thumbs_.ForgetInfo(f);
        const bool current = !_wcsicmp(f.c_str(), currentPath_.c_str());
        FileAdjust* fa = AdjustOf(f);
        const bool fromXmp = fa && SameColour(fa->set, oldKept);  // what it shows came from the XMP
        if (b.kind == BatchKind::Bake) {
            thumbs_.Forget(f);
            loader_.Evict(f);
            if (fromXmp) adjusts_.erase(key);
            if (current) reload = true;
        } else if (fromXmp || !fa) {
            if (current && image_ && !_wcsicmp(SourceFile(ShownPath()).c_str(), f.c_str())) {
                FileAdjust& now = adjusts_[key];
                const AdjustSet before = now.set;
                now.set = XmpFor(f).kept;
                if (!image_->IsCmyk()) now.set.curves[kCurveK] = Curve{};  // (as TakeXmp: K's curve is of CMYK only)
                if (!(before == now.set)) now.history.Record(before, now.set);
            } else {
                adjusts_.erase(key);  // the new one is applied when it is shown
            }
        }
        if (browse_.snapValid && !_wcsicmp(SourceFile(browse_.snapPath).c_str(), f.c_str())) {
            const FileAdjust* now = AdjustOf(browse_.snapPath);
            browse_.snap = now ? now->set : AdjustSet{};
        }
    }
    if (reload) Reload();
    if (!b.finished) {
        Invalidate();
        return;
    }
    // Over: the thread ends, the folder is read again when files came or went.
    if (b.thread.joinable()) b.thread.join();
    std::wstring summary = b.title + (b.cancel ? L" stopped: " : L": ") + std::to_wstring(b.ok) + L" done";
    if (b.skipped) summary += L", " + std::to_wstring(b.skipped) + L" left alone";
    if (b.failed) summary += L", " + std::to_wstring(b.failed) + L" failed (" + b.firstError + L")";
    Log("batch over: %s", WideToUtf8(summary).c_str());
    const bool rescan = b.kind == BatchKind::Convert || b.kind == BatchKind::Resize, failed = b.failed > 0;
    std::wstring reopen;
    for (const auto& [from, to] : b.gone)
        if (!_wcsicmp(from.c_str(), currentPath_.c_str())) reopen = to;
    batch_.reset();
    if (!reopen.empty()) OpenPath(reopen);  // the file on screen went to the Recycle Bin: what it became
    else if (rescan && !currentPath_.empty()) StartDirScan(currentPath_);
    Toast(summary, failed ? 5000 : 3200);
    Invalidate();
    if (closeAfterBatch_) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

void App::CancelBatch()
{
    if (!batch_) return;
    batch_->cancel = true;
    Toast(L"Stopping the batch job after the file it is on…", 1500);
    Invalidate();
}

} // namespace deneb
