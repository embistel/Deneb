// Colour presets (Adjust > Colour presets, Shift+E): the colour edit of the image on screen and, of a gray view, how its
// values are shown (the stretch, the colour map, the shaded relief), kept under a name and put on other images, on screen
// or as Save to (F9) writes them. The files are settings.h's (ColorPresetText); here is what one holds of the image on
// screen, what of it goes on another, and the menu. They are not called profiles: that is the monitor's ICC profile here, and the graphs along a row and a column.
#include "app.h"
#include "appshared.h"
#include "colormap.h"
#include "geo.h"
#include "relief.h"
#include "stretch.h"
#include "util.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <iterator>
#include <type_traits>

namespace deneb {

namespace {

const wchar_t* const kStretchNames[] = {L"full", L"min-max", L"stf"};                                // App::Stretching
const wchar_t* const kMapNames[] = {L"gray", L"viridis", L"inferno", L"helix", L"terrain"};         // ColorMap, as --colormap
const wchar_t* const kTypeNames[] = {L"8-bit", L"16-bit", L"float"};                                // PixelType
static_assert(std::size(kMapNames) == kColorMapCount);

std::wstring Num(double v)
{
    wchar_t t[32];
    swprintf(t, std::size(t), L"%.9g", v);  // (a float read back is the same one)
    return t;
}

// The numbers of a text, separated by commas or semicolons; false when it is not made of count finite ones.
bool Numbers(const std::wstring& text, double* out, int count)
{
    const wchar_t* p = text.c_str();
    for (int i = 0; i < count; ++i) {
        wchar_t* end = nullptr;
        out[i] = std::wcstod(p, &end);
        if (end == p || !std::isfinite(out[i])) return false;
        for (p = end; *p == L' '; ++p) {}
        if (i + 1 < count && *p != L',' && *p != L';') return false;
        if (i + 1 < count) ++p;
    }
    return *p == 0;
}

std::vector<std::wstring> Words(const std::wstring& text)
{
    std::vector<std::wstring> out(1);
    for (const wchar_t c : text) {
        if (c == L',') out.emplace_back();
        else if (c != L' ') out.back() += c;
    }
    return out;
}

// The menu's own text of a name: its ampersands are letters.
std::wstring MenuLetters(const std::wstring& name)
{
    std::wstring s;
    for (const wchar_t c : name) s += c == L'&' ? std::wstring(L"&&") : std::wstring(1, c);
    return s;
}

std::wstring Quoted(const std::wstring& name) { return L"\u201C" + name + L"\u201D"; }

}  // namespace

// What a preset of the image on screen has: the whole image's colour edit (a region's is of this one image), and of a
// gray view its stretch, the colour map and the relief, neutral or not: put on another image it looks as this one does.
App::ColorPreset App::ColorPresetNow() const
{
    ColorPreset p;
    if (!image_) return p;
    if (const FileAdjust* fa = AdjustOf(ShownPath())) {
        p.set = XmpAdjustForm(fa->set);
        p.set.rois.clear();
    }
    if (GrayView()) {
        p.mapped = true;
        p.map = std::min(view_.colorMap, kColorMapCount - 1);
        p.shape = view_.MapShapeNow();
        p.relief = view_.relief;
        p.reliefFactor = view_.reliefFactor;
    }
    if (StretchView()) {
        p.stretched = true;
        p.stretch = StretchMode();
        p.window = lockApplied_;  // set by hand, or locked: the values themselves
        if (p.window) {
            p.lock = lock_;
            if (p.lock.inverted)  // (kept as of an image that is not)
                for (int c = 0; c < 3; ++c) std::swap(p.lock.lo[c], p.lock.hi[c]);
            p.lock.inverted = false;
        }
    }
    return p;
}

ColorPresetText App::ColorPresetToText(const ColorPreset& p)
{
    ColorPresetText t;
    if (!p.set.base.IsIdentity()) t.colour.adjust = AdjustCsv(p.set.base);
    for (uint32_t c = 0; c < kCurveCount; ++c)
        if (!p.set.curves[c].Empty()) t.colour.curves[c] = CurveIni(p.set.curves[c]);
    if (p.stretched) {
        t.stretch = p.window ? L"window" : kStretchNames[size_t(p.stretch)];
        if (p.window) {
            for (int c = 0; c < 4; ++c) t.window += (c ? L";" : L"") + Num(p.lock.lo[c]) + L"," + Num(p.lock.hi[c]);
            for (int c = 0; c < 3; ++c) t.midtones += (c ? L"," : L"") + Num(p.lock.mid[c]);
            t.of = std::wstring(kTypeNames[size_t(p.lock.type)]) + L"," + Num(p.lock.nominal) + (p.lock.gray ? L",gray" : L",colour");
            t.transform = p.lock.colorManage ? L"on" : L"off";
        }
    }
    if (p.mapped) {
        t.map = kMapNames[p.map];
        if (p.shape != 0) t.shape = Num(p.shape);
        t.relief = !p.relief ? L"off" : p.reliefFactor > 0 ? Num(p.reliefFactor) : L"auto";
    }
    return t;
}

// A part that cannot be read is as one that is not there.
App::ColorPreset App::ColorPresetOf(const ColorPresetText& t)
{
    ColorPreset p;
    if (!t.colour.adjust.empty() && !ParseAdjust(t.colour.adjust, p.set.base)) p.set.base = Adjust{};
    for (uint32_t c = 0; c < kCurveCount; ++c) {
        Curve curve;
        if (!t.colour.curves[c].empty() && ParseCurve(t.colour.curves[c], curve) && !curve.IsIdentity()) p.set.curves[c] = curve;
    }
    for (size_t i = 0; i < std::size(kStretchNames); ++i)
        if (!_wcsicmp(t.stretch.c_str(), kStretchNames[i])) {
            p.stretched = true;
            p.stretch = Stretching(i);
        }
    if (!_wcsicmp(t.stretch.c_str(), L"window")) {
        double w[8], mid[3] = {0.5, 0.5, 0.5}, nominal = 0;
        const std::vector<std::wstring> of = Words(t.of);
        bool ok = Numbers(t.window, w, 8) && (t.midtones.empty() || Numbers(t.midtones, mid, 3)) && of.size() == 3 && Numbers(of[1], &nominal, 1);
        for (int c = 0; ok && c < 4; ++c) ok = w[c * 2] != w[c * 2 + 1];
        for (int c = 0; ok && c < 3; ++c) ok = mid[c] > 0 && mid[c] < 1;
        size_t type = 0;
        while (ok && type < std::size(kTypeNames) && _wcsicmp(of[0].c_str(), kTypeNames[type])) ++type;
        if (ok && type < std::size(kTypeNames)) {
            p.stretched = p.window = true;
            for (int c = 0; c < 4; ++c) {
                p.lock.lo[c] = float(w[c * 2]);
                p.lock.hi[c] = float(w[c * 2 + 1]);
            }
            for (int c = 0; c < 3; ++c) p.lock.mid[c] = float(mid[c]);
            p.lock.type = PixelType(type);
            p.lock.nominal = nominal;
            p.lock.stf = mid[0] != 0.5 || mid[1] != 0.5 || mid[2] != 0.5;
            p.lock.gray = !_wcsicmp(of[2].c_str(), L"gray");
            p.lock.colorManage = !_wcsicmp(t.transform.c_str(), L"on");
        }
    }
    for (uint32_t m = 0; m < kColorMapCount; ++m)
        if (!_wcsicmp(t.map.c_str(), kMapNames[m])) {
            p.mapped = true;
            p.map = m;
        }
    if (p.mapped) {
        double v = 0;
        if (Numbers(t.shape, &v, 1)) p.shape = float(std::clamp(v, -1.0, 1.0));
        p.relief = !t.relief.empty() && _wcsicmp(t.relief.c_str(), L"off") != 0;
        if (p.relief && Numbers(t.relief, &v, 1)) p.reliefFactor = float(std::clamp(v, 0.0, 1000.0));
    }
    return p;
}

// In a few words: "B+12 C-5 Curve \u00B7 STF \u00B7 Viridis"; what is neutral is said only when nothing else is there.
std::wstring App::ColorPresetSummary(const ColorPreset& p)
{
    std::wstring s = ColourSummary(p.set);
    const auto add = [&](const std::wstring& t) { s += (s.empty() ? L"" : L" \u00B7 ") + t; };
    if (p.window) {
        wchar_t t[64];
        swprintf(t, std::size(t), L"window %.6g..%.6g", double(p.lock.lo[0]), double(p.lock.hi[0]));
        add(t);
    } else if (p.stretched && p.stretch != Stretching::Full) {
        add(p.stretch == Stretching::Stf ? L"STF" : L"min..max");
    }
    if (p.mapped && (p.map || p.shape != 0)) add(ColorMapLabel(ColorMap(p.map)) + std::wstring(p.shape != 0 ? L" varied" : L""));
    if (p.relief) add(L"relief");
    return !s.empty() ? s : p.stretched ? L"no colour edit, full bit depth" : L"no colour edit";
}

// The image on screen looks as p has it already: of what p has and the image can take.
bool App::ColorPresetOn(const ColorPreset& p, const ColorPreset& now) const
{
    AdjustSet set = p.set;
    if (!image_ || !image_->IsCmyk()) set.curves[kCurveK] = Curve{};
    if (!SameColour(set, now.set)) return false;
    const ColorPresetText a = ColorPresetToText(p), b = ColorPresetToText(now);
    const bool stretch = p.stretched && now.stretched, map = p.mapped && now.mapped;
    if (stretch && (a.stretch != b.stretch || a.window != b.window || a.midtones != b.midtones || a.of != b.of)) return false;
    if (map && (a.map != b.map || a.shape != b.shape || a.relief != b.relief)) return false;
    return stretch || map || !set.Empty();
}

// p on the image on screen: the colour edit as one undo step (its regions stay: a preset says nothing of them), the rest as
// its own commands set it, for the images after this one too. left: what does not go on this image. True: the colour
// edit changed.
bool App::PutColorPreset(const ColorPreset& p, std::wstring& left)
{
    const auto leave = [&](const std::wstring& t) { left += (left.empty() ? L"" : L"; ") + t; };
    if (!image_->IsCmyk() && !p.set.curves[kCurveK].Empty()) leave(L"its K curve (CMYK pictures only)");
    const std::wstring key = AdjustKey(ShownPath());
    const FileAdjust* had = AdjustOf(ShownPath());
    const AdjustSet before = had ? had->set : AdjustSet{};
    const AdjustSet q = PresetColour(p, before, image_->IsCmyk(), (p.stretched && StretchView()) || (p.mapped && GrayView()));
    const bool changed = !SameColour(before, q);
    if (changed) {
        FileAdjust& fa = adjusts_[key];
        fa.set = q;
        fa.history.Record(before, fa.set);
        cropWasLast_ = false;
        NoteColourEdit(before, q);  // E's from now on
    }
    if (p.mapped && GrayView()) {
        view_.colorMap = p.map;
        view_.mapShape[p.map] = p.shape;
        view_.relief = p.relief;
        if (p.relief) view_.reliefFactor = p.reliefFactor;
    }
    if (p.stretched && StretchView()) {
        if (!p.window) {
            lock_.on = lock_.byHand = false;
            StretchOn() = p.stretch != Stretching::Full;
            // (for this window, as the colour map is: which one A turns on stays what Settings has)
            if (p.stretch != Stretching::Full) settings_.stretchStf = p.stretch == Stretching::Stf;
        } else if (p.lock.type == image_->type && p.lock.nominal == image_->NominalMax() && p.lock.gray == image_->isGray) {
            lock_ = p.lock;
            lock_.on = lock_.byHand = true;  // as the bar's ends dragged there: A goes back to the auto stretch
        } else {
            leave(std::wstring(L"its window, of ") + (p.lock.type == PixelType::F32 ? L"float" : kTypeNames[size_t(p.lock.type)]) +
                  (p.lock.gray ? L" gray images" : L" colour images"));
        }
    } else if (p.HasLook()) {
        leave(L"its stretch and colour map (gray images, or one channel: Ctrl+1..4)");
    }
    if (StretchView()) FitStretch();
    Invalidate();
    return changed;
}

AdjustSet App::PresetColour(const ColorPreset& p, const AdjustSet& own, bool cmyk, bool looks)
{
    AdjustSet q = p.set;
    if (!cmyk) q.curves[kCurveK] = Curve{};
    // (a preset of a gray view alone, a stretch say, has nothing for a colour image: its colours stay)
    if (q.Empty() && (p.stretched || p.mapped) && !looks) return own;
    q.rois = own.rois;
    return q;
}

bool App::PresetLookOn(const ColorPreset& p, Image& img, PresetLook& look, bool& left)
{
    look = {};
    left = false;
    if (!p.HasLook()) return false;
    if (img.srcChannels > 2) {
        left = true;
        return false;
    }
    ComputeStats(img);
    if (p.mapped) {
        look.map = p.map;
        look.shape = p.shape;
        look.relief = p.relief;
        look.reliefFactor = p.reliefFactor;
    }
    const bool window = p.window && p.lock.type == img.type && p.lock.nominal == img.NominalMax() && p.lock.gray == img.isGray;
    left = p.window && !window;
    const bool own = p.stretched && !p.window;  // else as such an image opens
    Stretching mode = own ? p.stretch : AstroImage(img) ? Stretching::Stf : Stretching::Full;
    if (mode == Stretching::Stf && look.map == uint32_t(ColorMap::LogHelix)) mode = Stretching::Full;  // (as ShownStretch)
    if (window) {
        look.lo = p.lock.lo[0];
        look.hi = p.lock.hi[0];
        look.mid = p.lock.mid[0];
        look.signal = p.lock.colorManage;
    } else if (mode == Stretching::Stf) {
        const Stretch st = AutoStretch(img, MeasureStretch(img), false);
        look.lo = st.lo[0];
        look.hi = st.hi[0];
        look.mid = st.mid[0];
        look.signal = false;
    } else {
        const bool fileWindow = mode == Stretching::Full && img.UsesFileWindow();
        const bool outside = img.type == PixelType::F32 && !img.color.Managed() && (img.minV[0] < 0 || img.maxV[0] > 1);
        if (fileWindow) {
            look.lo = img.windowLo;
            look.hi = img.windowHi;
        } else if (mode == Stretching::MinMax || outside) {
            look.lo = img.minV[0];
            look.hi = img.maxV[0];
            if (look.hi <= look.lo) look.hi = look.lo + (img.type == PixelType::F32 ? 1e-6f : 1.0f);
        } else {
            look.lo = 0;
            look.hi = float(img.NominalMax());
        }
        look.signal = mode == Stretching::Full;
    }
    if (img.inverted) std::swap(look.lo, look.hi);
    return look.Drawn() || window || (own && mode != Stretching::Full);
}

namespace {

// A row of a gray image (with alpha: ch 2) through a look. table: the colour of each value of an integer image, three
// floats each; colour: the same worked out (of a float one). light: the relief's on the row (null: none).
template <typename T, typename Out, typename Colour>
void LookRow(const T* src, uint32_t width, uint32_t ch, const float* table, const Colour& colour, float alphaScale, uint32_t map, float shape,
             const ReliefConstants& relief, const float* light, Out* dst, uint32_t dstCh)
{
    constexpr float kMost = float(Out(~Out(0)));
    const auto code = [](float v) { return Out(std::clamp(v, 0.0f, 1.0f) * kMost + 0.5f); };
    for (uint32_t x = 0; x < width; ++x, src += ch, dst += dstCh) {
        float c[3];
        if constexpr (std::is_integral_v<T>) std::copy_n(table + size_t(src[0]) * 3, 3, c);
        else colour(src[0], c);
        if (light) {
            if (light[x] < 0) c[0] = c[1] = c[2] = 0;  // no value there
            else if (relief.on && !map) ColorMapRgb(ColorMap::Gray, light[x], c, shape);  // the relief alone
            else if (relief.on) ReliefColor(relief, light[x], c);
        }
        dst[0] = code(c[0]);
        if (dstCh > 2) {
            dst[1] = code(c[1]);
            dst[2] = code(c[2]);
        }
        if (dstCh == 2 || dstCh == 4) dst[dstCh - 1] = ch == 2 ? code(float(src[1]) * alphaScale) : Out(~Out(0));
    }
}

}  // namespace

ImagePtr App::PutPresetLook(const ImagePtr& img, const PresetLook& look, const AdjustSet& set)
{
    const uint32_t w = img->width, h = img->height;
    // The relief is of the file's own values, as the shader has it, whatever the colour edit makes of them.
    ReliefConstants relief{};
    ImagePtr heights;
    if (look.relief || look.map == uint32_t(ColorMap::Terrain)) {
        ViewState v;
        v.lo[0] = look.lo;
        v.hi[0] = look.hi;
        v.relief = look.relief;
        v.reliefFactor = look.reliefFactor;
        v.zoom = 1;
        relief = MakeReliefConstants(*img, v, 1);
        heights = set.Empty() ? img : CropImage(*img, 0, 0, w, h);
        if (!heights) return nullptr;
    }
    if (!set.Empty()) ApplyAdjust(*img, set);
    const bool rgb = look.map != 0, alpha = img->srcChannels == 2;
    const PixelType type = rgb || img->type == PixelType::U8 ? PixelType::U8 : PixelType::U16;
    auto out = std::make_shared<Image>();
    out->Allocate(w, h, rgb ? (alpha ? 4 : 3) : (alpha ? 2 : 1), type, type == PixelType::U8 ? 8 : 16);
    if (look.signal && !look.Drawn()) out->color = img->color;
    if (img->geo) {
        GeoRef g = img->geo->WithoutUnits();
        if (rgb) g.bands.clear();  // (red, green and blue are none of the file's)
        out->geo = std::make_shared<const GeoRef>(std::move(g));
    }
    const float range = look.hi - look.lo, inv = std::fabs(range) > 1e-20f ? 1.0f / range : 1e20f;
    const auto colour = [&](float v, float c[3]) {
        const float f = (v - look.lo) * inv;
        float n = f > 0 ? (f < 1 ? f : 1.0f) : 0.0f;  // (NaN: 0)
        if (look.mid != 0.5f) n = float(Mtf(look.mid, n));
        if (look.map || look.shape != 0) ColorMapRgb(ColorMap(look.map), n, c, look.shape);
        else c[0] = c[1] = c[2] = n;
    };
    std::vector<float> table;
    if (img->type != PixelType::F32) {
        table.resize(size_t(img->type == PixelType::U8 ? 256 : 65536) * 3);
        ParallelRange(table.size() / 3, 1024, [&](size_t from, size_t to) {
            for (size_t i = from; i < to; ++i) colour(float(i), &table[i * 3]);
        });
    }
    const float alphaScale = 1.0f / float(img->NominalMax());
    ParallelRange(h, 16, [&](size_t y0, size_t y1) {
        std::vector<float> lit(heights ? w : 0);
        for (size_t y = y0; y < y1; ++y) {
            if (heights) ReliefRow(*heights, relief, uint32_t(y), lit.data());
            const auto row = [&](auto* src, auto* dst) {
                LookRow(src, w, img->channels, table.data(), colour, alphaScale, look.map, look.shape, relief, heights ? lit.data() : nullptr, dst, out->channels);
            };
            const uint8_t* s = img->Row(uint32_t(y));
            uint8_t* d = out->Row(uint32_t(y));
            const auto to = [&](auto* src) {
                if (type == PixelType::U8) row(src, d);
                else row(src, reinterpret_cast<uint16_t*>(d));
            };
            if (img->type == PixelType::U8) to(s);
            else if (img->type == PixelType::U16) to(reinterpret_cast<const uint16_t*>(s));
            else to(reinterpret_cast<const float*>(s));
        }
    });
    return out;
}

void App::LoadPreset(const std::wstring& name)
{
    if (toolDrag_ || currentPath_.empty()) return;
    if (!image_ || Decoding() || !savedOver_.empty()) {
        Toast(L"Not yet: " + FileNameOf(currentPath_) + L" is still being read", 1200);
        return;
    }
    if (!BrowseEditable()) return;
    ColorPresetText text;
    if (!LoadColorPreset(ColorPresetPath(name), text)) {
        Toast(L"The colour preset " + Quoted(name) + L" cannot be read", 2200);
        return;
    }
    const ColorPreset p = ColorPresetOf(text);
    presetLast_ = name;
    if (ColorPresetOn(p, ColorPresetNow())) {
        Toast(L"Preset " + Quoted(name) + L" is on already: " + ColorPresetSummary(p), 1500);
        return;
    }
    std::wstring left;
    const bool changed = PutColorPreset(p, left);
    Log("colour preset \"%s\": %s%s%s", WideToUtf8(name).c_str(), WideToUtf8(ColorPresetSummary(p)).c_str(), left.empty() ? "" : "; not here: ",
        WideToUtf8(left).c_str());
    std::wstring t = L"Preset " + Quoted(name) + L": " + ColorPresetSummary(p);
    if (!left.empty()) t += L"  \u00B7  not here: " + left;
    else if (changed) t += browse_.on ? L"  \u00B7  the colours kept in its XMP as you move on" : L"  \u00B7  Ctrl+S keeps the colours";
    Toast(t, left.empty() ? 2000 : 3200);
}

void App::SavePreset()
{
    if (toolDrag_ || currentPath_.empty()) return;
    if (!image_ || Decoding() || !savedOver_.empty()) {
        Toast(L"Not yet: " + FileNameOf(currentPath_) + L" is still being read", 1200);
        return;
    }
    if (!BrowseEditable()) return;
    const ColorPreset p = ColorPresetNow();  // (as it is now: the dialog's loop runs the window's messages)
    const FileAdjust* fa = AdjustOf(ShownPath());
    const size_t regions = fa ? fa->set.rois.size() : 0;
    if (p.set.Empty() && !p.HasLook()) {
        Toast(regions ? L"Nothing for a preset: the regions' colours are of this image alone"
              : GrayView() ? L"Nothing for a preset yet: no colour edit, stretch or colour map on this image"
                           : L"Nothing for a preset yet: adjust the colours of the image first (B, H, J, C, T)", 2600);
        return;
    }
    std::wstring name = presetLast_;
    if (!AskPresetName(hwnd_, ColorPresetSummary(p), ColorPresetNames(), name)) return;
    const std::wstring path = ColorPresetPath(name);
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES &&
        MessageBoxW(hwnd_, (L"There is a colour preset " + Quoted(name) + L" already.\n\nReplace it?").c_str(), L"Deneb", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    std::string err;
    if (!SaveColorPreset(path, ColorPresetToText(p), err)) {
        Toast(L"Preset not saved: " + Utf8ToWide(err), 3000);
        return;
    }
    presetLast_ = name;
    Log("colour preset \"%s\" saved: %s", WideToUtf8(name).c_str(), WideToUtf8(ColorPresetSummary(p)).c_str());
    Toast(L"Preset " + Quoted(name) + L" saved: " + ColorPresetSummary(p) + (regions ? L"  \u00B7  without the regions' own colours" : L""), 2200);
}

void App::DeletePreset(const std::wstring& name)
{
    if (MessageBoxW(hwnd_, (L"Delete the colour preset " + Quoted(name) + L"?\n\nIts file goes to the Recycle Bin. Images it is on stay as they are.").c_str(),
                    L"Deneb", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    const bool gone = MoveToRecycleBin(ColorPresetPath(name));
    if (gone && presetLast_ == name) presetLast_.clear();
    Toast((gone ? L"Preset deleted: " : L"Preset not deleted: ") + name, gone ? 1500 : 2500);
}

void App::OpenPresetFolder()
{
    const std::wstring folder = ColorPresetFolder();
    CreateDirectoryW(DirectoryOf(folder).c_str(), nullptr);
    CreateDirectoryW(folder.c_str(), nullptr);
    if (INT_PTR(ShellExecuteW(hwnd_, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) Toast(L"Cannot open " + folder, 2500);
}

// Adjust > Colour presets, made anew each time a menu with it opens: the presets there are, the first nine with their
// number as the letter to press, the one the image is as ticked, and what each has in the column of the keys.
void App::SyncPresetMenu(HMENU menu, const PresetMenuIds& ids)
{
    while (GetMenuItemCount(menu) > 0)
        if (!DeleteMenu(menu, 0, MF_BYPOSITION)) break;  // (with the submenu it opens)
    presetNames_ = ColorPresetNames();
    const size_t shown = std::min(presetNames_.size(), size_t(kPresetItems));
    const ColorPreset now = ColorPresetNow();
    for (size_t i = 0; i < shown; ++i) {
        ColorPresetText text;
        const bool ok = LoadColorPreset(ColorPresetPath(presetNames_[i]), text);
        const ColorPreset p = ColorPresetOf(text);
        std::wstring what = ok ? ColorPresetSummary(p) : L"cannot be read";
        if (what.size() > 48) what = what.substr(0, 47) + L"\u2026";
        AppendMenuW(menu, MF_STRING | (image_ && ok ? 0 : MF_GRAYED) | (image_ && ok && ColorPresetOn(p, now) ? MF_CHECKED : 0),
                    ids.load + 16 * UINT(i), ((i < 9 ? L"&" + std::to_wstring(i + 1) + L"  " : L"") + MenuLetters(presetNames_[i]) + L"\t" + what).c_str());
    }
    if (!shown) AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"No colour presets yet");
    if (shown < presetNames_.size())
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, (L"\u2026 and " + std::to_wstring(presetNames_.size() - shown) + L" more in their folder").c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (image_ ? 0 : MF_GRAYED), ids.save, keymap_.MenuText(ids.save).c_str());
    if (shown) {
        const HMENU del = CreatePopupMenu();
        for (size_t i = 0; i < shown; ++i) AppendMenuW(del, MF_STRING, ids.del + 16 * UINT(i), (MenuLetters(presetNames_[i]) + L" ...").c_str());
        AppendMenuW(menu, MF_POPUP, UINT_PTR(del), L"&Delete");
    }
    AppendMenuW(menu, MF_STRING, ids.folder, L"Open their &folder");
}

} // namespace deneb
