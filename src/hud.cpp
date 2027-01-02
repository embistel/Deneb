#include "hud.h"

#include "color.h"
#include "colormap.h"
#include "light.h"
#include "measure.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <vector>

namespace deneb {

bool Hud::Init(Renderer& r, float dpiScale)
{
    renderer_ = &r;
    scale_ = dpiScale;
    D2D1_FACTORY_OPTIONS opts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &opts,
            reinterpret_cast<void**>(factory_.GetAddressOf()))))
        return false;
    ComPtr<IDXGIDevice> dxgi;
    if (FAILED(r.Device()->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(factory_->CreateDevice(dxgi.Get(), &device_)) ||
        FAILED(device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc_)))
        return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()))))
        return false;
    SetDpiScale(scale_);
    dc_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush_);
    dc_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &starOn_);
    dc_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &starOff_);
    dc_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &label_);
    const float dashes[] = {4.0f, 3.0f};
    factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                                    D2D1_LINE_JOIN_MITER, 10.0f, D2D1_DASH_STYLE_CUSTOM, 0.0f),
        dashes, 2, &dash_);
    factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                    D2D1_LINE_JOIN_ROUND),
        nullptr, 0, &round_);
    r.onBeforeResize = [this] { ReleaseTarget(); };
    r.onAfterResize = [this] { BindTarget(); };
    BindTarget();
    ready_ = target_ != nullptr;
    return ready_;
}

void Hud::SetDpiScale(float s)
{
    scale_ = s;
    monoCell_ = 0.0f;
    islandWidth_ = 0.0f;
    if (!dwrite_) return;
    ui_.Reset();
    uiTrim_.Reset();
    ellipsis_.Reset();
    mono_.Reset();
    big_.Reset();
    badge_.Reset();
    small_.Reset();
    smallEllipsis_.Reset();
    markTexts_.clear();
    dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 13.0f * s, L"", &ui_);
    dwrite_->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 13.0f * s, L"", &mono_);
    dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_LIGHT, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 18.0f * s, L"", &big_);
    dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 13.0f * s, L"", &uiTrim_);
    dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 10.0f * s, L"", &badge_);
    dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 11.0f * s, L"", &small_);
    for (IDWriteTextFormat* f : {ui_.Get(), mono_.Get(), big_.Get(), uiTrim_.Get(), badge_.Get(), small_.Get()})
        if (f) f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    if (small_ && SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(small_.Get(), &smallEllipsis_))) {
        const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        small_->SetTrimming(&trim, smallEllipsis_.Get());
    }
    if (uiTrim_ && SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(uiTrim_.Get(), &ellipsis_))) {
        const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        uiTrim_->SetTrimming(&trim, ellipsis_.Get());
    }
}

void Hud::BindTarget()
{
    if (!dc_ || !renderer_->SwapChain()) return;
    ComPtr<IDXGISurface> surface;
    if (FAILED(renderer_->SwapChain()->GetBuffer(0, IID_PPV_ARGS(&surface)))) return;
    DXGI_SURFACE_DESC sd{};
    surface->GetDesc(&sd);  // B8G8R8A8 (SDR) or R16G16B16A16_FLOAT (HDR scRGB)
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(sd.Format, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
    dc_->CreateBitmapFromDxgiSurface(surface.Get(), &bp, &target_);
    dc_->SetTarget(target_.Get());
}

D2D1_COLOR_F Hud::Shade(const D2D1_COLOR_F& c) const
{
    if (whiteScale_ <= 0) return D2D1::ColorF(c.r, c.g, c.b, c.a * dim_);
    return D2D1::ColorF(SrgbToLinear(c.r) * whiteScale_, SrgbToLinear(c.g) * whiteScale_, SrgbToLinear(c.b) * whiteScale_, c.a * dim_);
}

void Hud::SetBrush(const D2D1_COLOR_F& c)
{
    brush_->SetColor(Shade(c));
}

void Hud::PaintStars(IDWriteTextLayout* layout, const std::wstring& text, float alpha)
{
    if (!starOn_ || text.find_first_of(L"\u2605\u2606\u25CF") == std::wstring::npos) return;
    // The label's dot: the colours Lightroom and Bridge give their labels.
    static const struct { const wchar_t* name; D2D1_COLOR_F c; } kLabels[] = {
        {L"Red", {0.93f, 0.27f, 0.27f, 1}}, {L"Yellow", {0.98f, 0.82f, 0.2f, 1}}, {L"Green", {0.3f, 0.78f, 0.35f, 1}},
        {L"Blue", {0.3f, 0.55f, 0.98f, 1}}, {L"Purple", {0.7f, 0.42f, 0.9f, 1}}};
    for (size_t at = text.find(L'\u25CF'); at != std::wstring::npos; at = text.find(L'\u25CF', at + 1))
        for (const auto& l : kLabels)
            if (text.compare(at + 2, wcslen(l.name), l.name) == 0) {
                label_->SetColor(Shade(D2D1::ColorF(l.c.r, l.c.g, l.c.b, alpha)));
                layout->SetDrawingEffect(label_.Get(), DWRITE_TEXT_RANGE{UINT32(at), 1});
            }
    TintStars(text, alpha);
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != kStarOn && text[i] != kStarOff) continue;
        const DWRITE_TEXT_RANGE r{UINT32(i), 1};
        layout->SetDrawingEffect(text[i] == kStarOn ? starOn_.Get() : starOff_.Get(), r);
        float size = 0;
        if (SUCCEEDED(layout->GetFontSize(UINT32(i), &size)) && size > 0) layout->SetFontSize(size * 1.2f, r);
    }
}

// The brushes PaintStars gave a layout's stars and label dot, at alpha: what a layout made before needs to be drawn again.
void Hud::TintStars(const std::wstring& text, float alpha)
{
    if (!starOn_ || text.find_first_of(L"\u2605\u2606\u25CF") == std::wstring::npos) return;
    static const struct { const wchar_t* name; D2D1_COLOR_F c; } kLabels[] = {
        {L"Red", {0.93f, 0.27f, 0.27f, 1}}, {L"Yellow", {0.98f, 0.82f, 0.2f, 1}}, {L"Green", {0.3f, 0.78f, 0.35f, 1}},
        {L"Blue", {0.3f, 0.55f, 0.98f, 1}}, {L"Purple", {0.7f, 0.42f, 0.9f, 1}}};
    for (size_t at = text.find(L'\u25CF'); at != std::wstring::npos; at = text.find(L'\u25CF', at + 1))
        for (const auto& l : kLabels)
            if (text.compare(at + 2, wcslen(l.name), l.name) == 0) label_->SetColor(Shade(D2D1::ColorF(l.c.r, l.c.g, l.c.b, alpha)));
    starOn_->SetColor(Shade(D2D1::ColorF(1.0f, 0.77f, 0.18f, alpha)));
    starOff_->SetColor(Shade(D2D1::ColorF(0.9f, 0.92f, 0.95f, 0.45f * alpha)));
}

void Hud::StarRects(IDWriteTextLayout* layout, const std::wstring& text, D2D1_POINT_2F origin, std::vector<D2D1_RECT_F>& out)
{
    out.clear();
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != kStarOn && text[i] != kStarOff) continue;
        float px = 0, py = 0;
        DWRITE_HIT_TEST_METRICS hit{};
        if (SUCCEEDED(layout->HitTestTextPosition(UINT32(i), FALSE, &px, &py, &hit)))
            out.push_back(D2D1::RectF(origin.x + hit.left, origin.y + hit.top, origin.x + hit.left + hit.width, origin.y + hit.top + hit.height));
    }
}

void Hud::ReleaseTarget()
{
    if (dc_) dc_->SetTarget(nullptr);
    target_.Reset();
}

bool Hud::Begin()
{
    if (!ready_ || !target_) return false;
    dc_->BeginDraw();
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    return true;
}

void Hud::End()
{
    if (dc_->EndDraw() == D2DERR_RECREATE_TARGET) {
        ReleaseTarget();
        BindTarget();
    }
}

float Hud::ChannelIcon(ShownChannel c, float x, float midY)
{
    const D2D1_COLOR_F white = D2D1::ColorF(0.86f, 0.88f, 0.92f, 1.0f);  // the status bar's text
    const float side = std::round(14.0f * scale_), top = std::round(midY - side * 0.5f);
    if (c == ShownChannel::Cfa || c == ShownChannel::Sites) {  // four sites, as a Bayer quad; in grey, two of them dim
        const float gap = std::max(1.0f, std::round(1.5f * scale_)), cell = (side - gap) * 0.5f;
        for (int i = 0; i < 4; ++i) {
            const float cx = x + float(i & 1) * (cell + gap), cy = top + float(i >> 1) * (cell + gap);
            SetBrush(c == ShownChannel::Sites && (i == 0 || i == 3) ? D2D1::ColorF(white.r, white.g, white.b, 0.45f) : white);
            dc_->FillRectangle(D2D1::RectF(cx, cy, cx + cell, cy + cell), brush_.Get());
        }
        return side;
    }
    static const wchar_t* const kText[] = {L"", L"RGB", L"R", L"G", L"B", L"A", L"", L"", L"CMYK", L"C", L"M", L"Y", L"K"};
    const std::wstring text = kText[int(c)];
    const float tw = std::round(std::max(side, TextSize(text, badge_.Get()).width + 6.0f * scale_));
    const D2D1_RECT_F box = D2D1::RectF(x, top, x + tw, top + side);
    SetBrush(white);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(box, 2.5f * scale_, 2.5f * scale_), brush_.Get());
    SetBrush(D2D1::ColorF(0.05f, 0.05f, 0.06f, 1.0f));  // the bar's own dark
    badge_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    badge_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    dc_->DrawText(text.c_str(), UINT32(text.size()), badge_.Get(), box, brush_.Get());
    return tw;
}

float Hud::PageStrip(const StatusStrip& st, float x, float midY, float maxWidth)
{
    if (!st.show || st.count == 1) return 0.0f;
    const float s = scale_;
    const float side = std::round(14.0f * s), top = std::round(midY - side * 0.5f), gap = std::max(1.0f, std::round(2.0f * s));
    const float base = 8 * side + 7 * gap, radius = 2.5f * s;
    float width = base;
    const D2D1_COLOR_F ink = D2D1::ColorF(0.86f, 0.88f, 0.92f, 1.0f);  // the status bar's text, as the channel icon
    const auto block = [&](float l, float r, bool lit, const std::wstring& label) {
        const D2D1_RECT_F b = D2D1::RectF(std::round(l), top, std::max(std::round(l) + 1.0f, std::round(r)), top + side);
        const float rr = std::min(radius, (b.right - b.left) * 0.5f);  // a block split down to 2 px
        SetBrush(lit ? ink : D2D1::ColorF(ink.r, ink.g, ink.b, 0.22f));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(b, rr, rr), brush_.Get());
        if (label.empty()) return;
        SetBrush(lit ? D2D1::ColorF(0.05f, 0.05f, 0.06f, 1.0f) : D2D1::ColorF(ink.r, ink.g, ink.b, 0.9f));
        badge_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);  // TextSize leaves it leading
        badge_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        dc_->DrawText(label.c_str(), UINT32(label.size()), badge_.Get(), b, brush_.Get());
    };
    const uint32_t n = st.count, i = n ? std::min(st.index, n - 1) : st.index;
    if (n >= 2 && n <= 4) {  // [ 1 ][ 2 ][ 3 ]
        const float bw = (width - float(n - 1) * gap) / float(n);
        for (uint32_t k = 0; k < n; ++k) block(x + float(k) * (bw + gap), x + float(k) * (bw + gap) + bw, k == i, std::to_wstring(k + 1));
        return width;
    }
    const std::wstring label = std::to_wstring(i + 1), total = n ? std::to_wstring(n) : std::wstring();
    // The numbered block is as wide as the count's digits (the current one's while not counted), so a growing bar keeps
    // its width from frame 99 to frame 100.
    const float totalW = n ? TextSize(total, badge_.Get()).width : 0.0f;
    float cw = std::round(std::max(side, (n ? totalW : TextSize(label, badge_.Get()).width) + 6.0f * s));
    if (n >= 5 && n <= 8) {  // [][][3][][]: the current one no narrower than the others
        cw = std::max(cw, std::floor((width - float(n - 1) * gap) / float(n)));
        const float ow = (width - cw - float(n - 1) * gap) / float(n - 1);
        float l = x;
        for (uint32_t k = 0; k < n; ++k) {
            const float bw = k == i ? cw : ow;
            block(l, l + bw, k == i, k == i ? label : std::wstring());
            l += bw + gap;
        }
        return width;
    }
    x = std::round(x);
    const float tick = std::max(1.0f, std::round(s)), pitch = 2.0f * tick;
    const float ow = n ? (base - cw - float(n - 1) * tick) / float(n - 1) : 0.0f;
    if (ow >= pitch) {
        // [][][15][][]  20: from nine on, the others split the eight blocks' length, a 1 px gap apart (at 100 %),
        // down to 2 px each (narrower ones would come out 1 or 2 px wide at random).
        float l = x;
        for (uint32_t k = 0; k < n; ++k) {
            const float bw = k == i ? cw : ow;
            block(l, l + bw, k == i, k == i ? label : std::wstring());
            l += bw + tick;
        }
    } else {
        // |||[15]||||  120: a 1 px tick and a 1 px gap for each of the others, the numbered block where the current one
        // lies. The bar keeps the eight blocks' length while that is more than they need (the rest left empty, so the
        // count stays where it was), and grows by 2 px for each one past it, up to maxWidth. Past that, and while the
        // frames are not counted (the current one at the end, and the text after the bar would creep on every frame
        // if it grew), the ticks are spread evenly, as many as fit a tick and a gap apart.
        const float th = std::round(side * 0.6f), ty = std::round(midY - th * 0.5f);
        const double natural = n ? double(n - 1) * pitch + cw : 0.0;  // n may be anything a header says (2^31 + 1)
        const float limit = std::max(base, std::round(maxWidth));
        const bool exact = n && natural <= limit;
        if (n) width = float(std::clamp(natural, double(base), double(limit)));
        SetBrush(D2D1::ColorF(ink.r, ink.g, ink.b, 0.45f));
        const auto tickAt = [&](float tx) { dc_->FillRectangle(D2D1::RectF(tx, ty, tx + tick, ty + th), brush_.Get()); };
        float at;
        if (exact) {  // tick, gap, tick, gap, [block], gap, tick, gap, tick
            at = x + float(i) * pitch;
            for (uint32_t k = 0; k < i; ++k) tickAt(x + float(k) * pitch);
            for (uint32_t k = i + 1; k < n; ++k) tickAt(at + cw + tick + float(k - i - 1) * pitch);
        } else {
            at = std::round(x + (width - cw) * (n ? float(i) / float(n - 1) : 1.0f));
            const auto ticks = [&](float a, float b, uint32_t m) {
                if (m == 0 || b - a < tick) return;
                const uint32_t t = std::min<uint32_t>(m, std::max<uint32_t>(1, uint32_t((b - a) / pitch)));
                for (uint32_t k = 0; k < t; ++k) tickAt(std::round(a + (float(k) + 0.5f) * (b - a) / float(t) - tick * 0.5f));
            };
            ticks(x, at - gap, i);
            if (n) ticks(at + cw + gap, x + width, n - 1 - i);
        }
        block(at, at + cw, true, label);
    }
    if (!n) return width;
    const float tw = std::round(totalW), tl = x + width + 4.0f * s;
    SetBrush(D2D1::ColorF(ink.r, ink.g, ink.b, 0.6f));
    badge_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    dc_->DrawText(total.c_str(), UINT32(total.size()), badge_.Get(), D2D1::RectF(tl, top, tl + tw + 2.0f * s, top + side), brush_.Get());
    return width + 4.0f * s + tw;
}

float Hud::LensIcon(bool corrected, float x, float midY)
{
    const float s = scale_, side = std::round(14.0f * s), top = std::round(midY - side * 0.5f), l = std::round(x);
    const D2D1_COLOR_F ink = D2D1::ColorF(0.86f, 0.88f, 0.92f, 1.0f);  // the status bar's text, as the page strip
    const D2D1_RECT_F box = D2D1::RectF(l, top, l + side, top + side);
    SetBrush(corrected ? ink : D2D1::ColorF(ink.r, ink.g, ink.b, 0.22f));  // lit or faint, as a page block
    dc_->FillRoundedRectangle(D2D1::RoundedRect(box, 2.5f * s, 2.5f * s), brush_.Get());
    // A lens seen from the front: a ring and its centre.
    const D2D1_POINT_2F c = D2D1::Point2F(l + side * 0.5f, top + side * 0.5f);
    const float ring = side * 0.32f, stroke = std::max(1.0f, 1.4f * s), dot = side * 0.12f;
    SetBrush(corrected ? D2D1::ColorF(0.05f, 0.05f, 0.06f, 1.0f) : D2D1::ColorF(ink.r, ink.g, ink.b, 0.9f));
    dc_->DrawEllipse(D2D1::Ellipse(c, ring, ring), brush_.Get(), stroke);
    dc_->FillEllipse(D2D1::Ellipse(c, dot, dot), brush_.Get());
    return side;
}

float Hud::StatusIcons(ShownChannel c, const StatusStrip& strip, int lens, float x, float midY, float maxStrip)
{
    if (c != ShownChannel::None && badge_) x += ChannelIcon(c, x, midY) + 7.0f * scale_;
    if (badge_) {
        const float sw = PageStrip(strip, x, midY, maxStrip);
        if (sw > 0) x += sw + 9.0f * scale_;
    }
    if (lens >= 0) x += LensIcon(lens > 0, x, midY) + 7.0f * scale_;
    return x;
}

namespace {
const D2D1_COLOR_F kStatusDark = {0.05f, 0.05f, 0.06f, 0.78f};  // what the status panel is drawn on
const D2D1_COLOR_F kStatusInk = {0.86f, 0.88f, 0.92f, 1.0f};    // its text, as the channel icon
const D2D1_COLOR_F kStatusGold = {1.0f, 0.86f, 0.45f, 1.0f};    // its right text, and the tags
}

float Hud::TagsWidth(const std::vector<std::wstring>& tags, std::vector<float>& each)
{
    float width = 0.0f;
    if (!badge_) return width;
    for (const std::wstring& t : tags) {
        each.push_back(std::round(std::max(std::round(14.0f * scale_), TextSize(t, badge_.Get()).width + 8.0f * scale_)));
        width += each.back() + (each.size() > 1 ? std::round(3.0f * scale_) : 0.0f);
    }
    return width;
}

void Hud::DrawTags(const std::vector<std::wstring>& tags, const std::vector<float>& each, float x, float midY)
{
    if (each.empty()) return;
    const float side = std::round(14.0f * scale_), top = std::round(midY - side * 0.5f);
    x = std::round(x);
    badge_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);  // TextSize leaves it leading
    badge_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    for (size_t i = 0; i < each.size(); ++i) {
        const D2D1_RECT_F box = D2D1::RectF(x, top, x + each[i], top + side);
        SetBrush(kStatusGold);
        dc_->FillRoundedRectangle(D2D1::RoundedRect(box, 2.5f * scale_, 2.5f * scale_), brush_.Get());
        SetBrush(D2D1::ColorF(0.05f, 0.05f, 0.06f, 1.0f));  // the bar's own dark, as the channel icon's
        dc_->DrawText(tags[i].c_str(), UINT32(tags[i].size()), badge_.Get(), box, brush_.Get());
        x += each[i] + std::round(3.0f * scale_);
    }
    badge_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
}

void Hud::StatusBar(const std::wstring& left, const std::wstring& right, ShownChannel channel, const StatusStrip& strip, int lens,
                    const std::vector<std::wstring>& tags)
{
    const float w = float(renderer_->Width()), h = float(renderer_->Height()), bh = StatusBarHeight();
    SetBrush(kStatusDark);
    dc_->FillRectangle(D2D1::RectF(0, h - bh, w, h), brush_.Get());
    const float pad = 8.0f * scale_;
    // The tags at the right end, laid out first: the right text ends a gap short of them.
    std::vector<float> tagW;
    const float tagsW = TagsWidth(tags, tagW);
    const float rightEnd = w - pad - (tagsW > 0 ? tagsW + 7.0f * scale_ : 0.0f);
    // Where the two meet, the right one (the pixel under the pointer) wins: the left one stops a gap short of it.
    const float leftEnd = std::max(pad, rightEnd - (right.empty() ? 0.0f : TextSize(right, mono_.Get()).width + 2 * pad));
    // The strip at most a third of the window: not of the room the text leaves, which changes as the pointer moves.
    const float textX = StatusIcons(channel, strip, lens, pad, h - bh * 0.5f, std::round(w / 3.0f));
    SetBrush(kStatusInk);
    ui_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    ui_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    ComPtr<IDWriteTextLayout> layout;  // a layout, for the rating's stars in gold
    if (SUCCEEDED(dwrite_->CreateTextLayout(left.c_str(), UINT32(left.size()), ui_.Get(), std::max(w - 2 * pad, 1.0f), bh, &layout))) {
        layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        PaintStars(layout.Get(), left);
        dc_->PushAxisAlignedClip(D2D1::RectF(textX, h - bh, std::max(textX, leftEnd), h), D2D1_ANTIALIAS_MODE_ALIASED);
        dc_->DrawTextLayout(D2D1::Point2F(textX, h - bh), layout.Get(), brush_.Get());
        dc_->PopAxisAlignedClip();
    }
    mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    mono_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    SetBrush(kStatusGold);
    dc_->DrawText(right.c_str(), UINT32(right.size()), mono_.Get(), D2D1::RectF(pad, h - bh, std::max(pad, rightEnd), h), brush_.Get(),
        D2D1_DRAW_TEXT_OPTIONS_CLIP);
    mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    DrawTags(tags, tagW, w - pad - tagsW, h - bh * 0.5f);
}

void Hud::StatusIsland(const std::wstring& key, const std::wstring& name, const std::wstring& tail, const std::wstring& right,
                       ShownChannel channel, const StatusStrip& strip, int lens, const std::vector<std::wstring>& tags)
{
    const float s = scale_, w = float(renderer_->Width()), bottom = float(renderer_->Height()) - IslandMargin();
    const float bh = std::round(StatusBarHeight()), top = bottom - bh, midY = top + bh * 0.5f;
    const float pad = std::round(11.0f * s), gap = std::round(16.0f * s);
    // What it says, measured: the icons drawn in nothing first.
    const float keep = dim_;
    dim_ = 0.0f;
    const float icons = StatusIcons(channel, strip, lens, 0.0f, midY, 0.0f);  // the strip at its shortest
    dim_ = keep;
    // A layout's width, and its baseline below top when it is centred in the pill.
    const auto measure = [&](IDWriteTextLayout* l, float& baseline) {
        DWRITE_TEXT_METRICS m{};
        DWRITE_LINE_METRICS line{};
        UINT32 lines = 0;
        l->GetMetrics(&m);
        l->GetLineMetrics(&line, 1, &lines);
        baseline = (bh - m.height) * 0.5f + line.baseline;
        return std::ceil(m.widthIncludingTrailingWhitespace);
    };
    ComPtr<IDWriteTextLayout> named, after;  // after: a layout, for the rating's stars in gold
    float nameW = 0.0f, tailW = 0.0f, nameBase = 0.0f, tailBase = 0.0f;
    if (!name.empty() && SUCCEEDED(dwrite_->CreateTextLayout(name.c_str(), UINT32(name.size()), uiTrim_.Get(), 4096.0f, bh, &named)))
        nameW = measure(named.Get(), nameBase) + 1.0f;  // (a pixel more: no "..." for a name that fits)
    ui_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    ui_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (!tail.empty() && SUCCEEDED(dwrite_->CreateTextLayout(tail.c_str(), UINT32(tail.size()), ui_.Get(), 4096.0f, bh, &after))) {
        PaintStars(after.Get(), tail);  // before it is measured
        tailW = measure(after.Get(), tailBase);
    }
    std::vector<float> tagW;
    const float tagsW = TagsWidth(tags, tagW), rightW = std::ceil(TextSize(right, mono_.Get()).width);
    const float rest = 2 * pad + icons + tailW + (right.empty() ? 0.0f : gap + rightW) + (tagsW > 0 ? tagsW + 7.0f * s : 0.0f);
    // As wide as that, up to 60 % of the window (or 420 px, in a narrow one): a long name is cut. Past that only for the
    // rest, with some of the name.
    const float most = std::min(w - 2 * IslandMargin(), std::max({0.6f * w, 420.0f * s, rest + std::min(nameW, 120.0f * s)}));
    if (key != islandKey_) {
        islandKey_ = key;
        islandWidth_ = 0.0f;
    }
    islandWidth_ = std::min(std::max(islandWidth_, rest + nameW), most);
    if (islandWidth_ < bh) return;  // a window with no room for any of it
    const float x0 = std::round((w - islandWidth_) * 0.5f), x1 = x0 + std::round(islandWidth_), r = bh * 0.5f;
    SetBrush(kStatusDark);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, top, x1, bottom), r, r), brush_.Get());
    // A window too narrow for the rest too: the right text wins, as in the bar, and is itself cut at the icons.
    dc_->PushAxisAlignedClip(D2D1::RectF(x0 + pad * 0.5f, top, x1 - pad * 0.5f, bottom), D2D1_ANTIALIAS_MODE_ALIASED);
    const float textX = StatusIcons(channel, strip, lens, x0 + pad, midY, 0.0f);
    const float rightEnd = x1 - pad - (tagsW > 0 ? tagsW + 7.0f * s : 0.0f);
    const float leftEnd = right.empty() ? rightEnd : rightEnd - rightW - gap;
    const float nameEnd = std::min(textX + nameW, leftEnd - tailW);
    if (nameEnd > textX)
        Text(name, uiTrim_.Get(), D2D1::RectF(textX, top, nameEnd, bottom), DWRITE_TEXT_ALIGNMENT_LEADING,
             DWRITE_PARAGRAPH_ALIGNMENT_CENTER, kStatusInk);
    if (after && std::max(textX, nameEnd) + tailW <= leftEnd + 1.0f) {
        // On the name's baseline: the stars are larger than the text, and centred they would sit lower.
        const float drop = named ? std::round(nameBase - tailBase) : 0.0f;
        SetBrush(kStatusInk);
        dc_->DrawTextLayout(D2D1::Point2F(std::max(textX, nameEnd), top + drop), after.Get(), brush_.Get());
    }
    if (rightEnd > textX) {
        mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        mono_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        SetBrush(kStatusGold);
        dc_->DrawText(right.c_str(), UINT32(right.size()), mono_.Get(), D2D1::RectF(textX, top, rightEnd, bottom), brush_.Get(),
            D2D1_DRAW_TEXT_OPTIONS_CLIP);
        mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    DrawTags(tags, tagW, x1 - pad - tagsW, midY);
    dc_->PopAxisAlignedClip();
}

D2D1_RECT_F Hud::Panel(const std::wstring& textIn, int anchor, bool mono, const PanelPlace* place, const LightCurve* graph)
{
    IDWriteTextFormat* fmt = mono ? mono_.Get() : ui_.Get();
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    // Rule lines: laid out as a line of spaces (the room the rule gets), their places and icons kept. An icon at a
    // line's start: two spaces, its place kept. Links and bold: the marker a space, the rest of its line the range.
    std::wstring text = textIn;
    struct Rule {
        UINT32 at;
        wchar_t icon;
    };
    std::vector<Rule> rules, heads;
    std::vector<DWRITE_TEXT_RANGE> links, bolds;
    size_t graphAt = std::wstring::npos;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find(L'\n', at), text.size());
        if (text[at] == kPanelGraph) {
            graphAt = at;
            text[at] = L' ';
        } else if (text[at] == kPanelRule && (end == at + 1 || end == at + 2)) {
            rules.push_back({UINT32(at), end == at + 2 ? text[at + 1] : L'\0'});
            text[at] = L' ';
            if (end == at + 2) text[at + 1] = L' ';
        } else {
            if (text[at] == kPanelIcon && end >= at + 3) {
                if (text[at + 1] != kIconNone) heads.push_back({UINT32(at), text[at + 1]});
                text[at] = text[at + 1] = L' ';
            }
            if (const size_t k = text.find(kPanelBold, at); k < end) {
                text[k] = L' ';
                if (end > k + 1) bolds.push_back({UINT32(k + 1), UINT32(end - k - 1)});
            }
            if (const size_t k = text.find(kPanelLink, at); k < end) {
                text[k] = L' ';
                if (end > k + 1) links.push_back({UINT32(k + 1), UINT32(end - k - 1)});
            }
        }
        at = end + 1;
    }
    ComPtr<IDWriteTextLayout> layout;
    const float vw = float(renderer_->Width()), vh = float(renderer_->Height());
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), UINT32(text.size()), fmt, vw, vh, &layout))) return D2D1::RectF(0, 0, 0, 0);
    PaintStars(layout.Get(), text);  // before it is measured
    if (!links.empty() && !link_) dc_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &link_);
    if (link_) link_->SetColor(Shade(D2D1::ColorF(0.55f, 0.76f, 1.0f, 1.0f)));
    for (const DWRITE_TEXT_RANGE& r : links) {
        layout->SetUnderline(TRUE, r);
        if (link_) layout->SetDrawingEffect(link_.Get(), r);
    }
    for (const DWRITE_TEXT_RANGE& r : bolds) layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, r);
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    const float pad = 10.0f * scale_, margin = 10.0f * scale_;
    const float bw = m.width + 2 * pad, bh = m.height + 2 * pad;
    float x = margin + leftInset_, y = margin + (anchor == 2 ? 0.0f : topInset_);
    if (anchor == 1) x = vw - bw - margin;
    if (anchor == 2) { x = (vw - bw) * 0.5f; y = (vh - bh) * 0.5f; }
    if (place) {
        const bool across = place->edge >= 2;
        const float size = across ? bw : bh, at = std::round(std::max(place->lo, std::min(place->along - size * 0.5f, place->hi - size)));
        const float off = std::round(place->edge == 1 ? place->from - bw : place->edge == 3 ? place->from - bh : place->from);
        x = across ? at : off;
        y = across ? off : at;
    }
    SetBrush(D2D1::ColorF(0.04f, 0.045f, 0.055f, 0.86f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + bw, y + bh), 6 * scale_, 6 * scale_), brush_.Get());
    SetBrush(D2D1::ColorF(0.9f, 0.92f, 0.95f, 1.0f));
    StarRects(layout.Get(), text, D2D1::Point2F(x + pad, y + pad), stars_);
    links_.clear();
    for (const DWRITE_TEXT_RANGE& r : links) {  // the box round the link's text (its first line: a line never wraps)
        DWRITE_HIT_TEST_METRICS hit[4]{};
        UINT32 count = 0;
        if (FAILED(layout->HitTestTextRange(r.startPosition, r.length, 0, 0, hit, UINT32(std::size(hit)), &count)) || !count) {
            links_.push_back(D2D1::RectF(0, 0, 0, 0));  // kept, so the others stay in order
            continue;
        }
        links_.push_back(D2D1::RectF(x + pad + hit[0].left, y + pad + hit[0].top, x + pad + hit[0].left + hit[0].width,
                                     y + pad + hit[0].top + hit[0].height));
    }
    dc_->DrawTextLayout(D2D1::Point2F(x + pad, y + pad), layout.Get(), brush_.Get());
    for (const Rule& head : heads) {  // in the line's first two cells, centred on its height
        float x0 = 0, x2 = 0, py = 0;
        DWRITE_HIT_TEST_METRICS hit{}, hit2{};
        if (FAILED(layout->HitTestTextPosition(head.at, FALSE, &x0, &py, &hit)) ||
            FAILED(layout->HitTestTextPosition(head.at + 2, FALSE, &x2, &py, &hit2)))
            continue;
        const float room = x2 - x0, side = std::round(std::min(hit.height * 0.86f, room));
        const float left = std::round(x + pad + x0 + (room - side) * 0.5f), top = std::round(y + pad + hit.top + (hit.height - side) * 0.5f);
        PanelIcon(head.icon, D2D1::RectF(left, top, left + side, top + side));
    }
    for (const Rule& rule : rules) {
        float px = 0, py = 0;
        DWRITE_HIT_TEST_METRICS hit{};
        if (FAILED(layout->HitTestTextPosition(rule.at, FALSE, &px, &py, &hit))) continue;
        const float ry = std::floor(y + pad + hit.top + hit.height * 0.5f) + 0.5f;  // on a pixel row
        float left = x + pad;
        if (rule.icon) {  // the section's icon at the left end, the rule after it
            const float side = std::round(hit.height * 0.86f), top = std::round(ry - side * 0.5f);
            PanelIcon(rule.icon, D2D1::RectF(left, top, left + side, top + side));
            left += side + std::round(6.0f * scale_);
        }
        SetBrush(D2D1::ColorF(0.9f, 0.92f, 0.95f, 0.35f));
        dc_->DrawLine(D2D1::Point2F(left, ry), D2D1::Point2F(x + bw - pad, ry), brush_.Get(), 1.0f * scale_);
    }
    if (graph && graphAt != std::wstring::npos) {
        float px = 0, py = 0;
        DWRITE_HIT_TEST_METRICS hit{};
        if (SUCCEEDED(layout->HitTestTextPosition(UINT32(graphAt), FALSE, &px, &py, &hit))) {
            // As wide as the text, up to some 72 characters: in a wide panel (a long path) it is no wider than it needs to be.
            if (monoCell_ <= 0.0f) monoCell_ = TextSize(L"0000000000", mono_.Get()).width / 10.0f;
            const float w = std::min(m.width, 72 * monoCell_), top = std::round(y + pad + hit.top);
            LightGraph(*graph, D2D1::RectF(std::round(x + pad), top, std::round(x + pad + w), std::round(top + hit.height * kGraphLines)));
        }
    }
    return D2D1::RectF(x, y, x + bw, y + bh);
}

void Hud::LightGraph(const LightCurve& g, const D2D1_RECT_F& box)
{
    const float s = scale_, line = std::round(14.0f * s), w = box.right - box.left;
    const float top = box.top + line + std::round(2 * s), bottom = box.bottom - line;
    if (w < 60 * s || bottom - top < 12 * s || g.heights.size() < 2 || !(g.last > g.first) || !small_) return;
    const D2D1_COLOR_F ink(0.9f, 0.92f, 0.95f, 0.8f), faint(0.9f, 0.92f, 0.95f, 0.22f);
    const D2D1_COLOR_F gray(0.9f, 0.92f, 0.95f, 0.75f), gold(0.725f, 0.525f, 0.102f, 1.0f), blue(0.298f, 0.608f, 0.91f, 1.0f);
    const auto at = [&](float stops) { return box.left + std::clamp((stops - g.first) / (g.last - g.first), 0.0f, 1.0f) * w; };
    // The stops over SDR white, and SDR white itself, each with its name below; of many every other one, as far as they fit.
    const float stop = w / (g.last - g.first);
    const int every = std::max(1, int(std::ceil(26 * s / stop)));
    const auto label = [&](const std::wstring& t, float x, float y) {
        const float tw = TextSize(t, small_.Get()).width + 1, left = std::clamp(x - tw * 0.5f, box.left, std::max(box.left, box.right - tw));
        Text(t, small_.Get(), D2D1::RectF(left, y, left + tw + 2, y + line), DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, ink);
    };
    for (int k = 0; float(k) <= g.last + 0.01f; k += every) {
        const float x = std::floor(at(float(k))) + 0.5f;
        SetBrush(k ? faint : D2D1::ColorF(0.9f, 0.92f, 0.95f, 0.55f));
        dc_->DrawLine(D2D1::Point2F(x, top), D2D1::Point2F(x, bottom), brush_.Get(), 1.0f * s, dash_.Get());
        label(k ? L"+" + std::to_wstring(k) : g.white, x, bottom);
    }
    for (int k = -4; float(k) > g.first + 0.5f; k -= 4) label(L"\u2212" + std::to_wstring(-k), at(float(k)), bottom);
    // The pixels: a bin's height over its middle, from the darkest of them to the brightest.
    const size_t n = g.heights.size();
    size_t from = 0, to = n;
    while (from < n && g.heights[from] <= 0) ++from;
    while (to > from && g.heights[to - 1] <= 0) --to;
    const float room = bottom - top;
    const auto middle = [&](size_t i) { return box.left + (float(i) + 0.5f) / float(n) * w; };
    std::vector<D2D1_POINT_2F> pts;
    pts.reserve(to - from + 2);
    pts.push_back(D2D1::Point2F(from ? middle(from - 1) : box.left, bottom));
    for (size_t i = from; i < to; ++i) pts.push_back(D2D1::Point2F(middle(i), bottom - g.heights[i] * room));
    pts.push_back(D2D1::Point2F(to < n ? middle(to) : box.right, bottom));
    ComPtr<ID2D1PathGeometry> area;
    ComPtr<ID2D1GeometrySink> sink;
    if (SUCCEEDED(factory_->CreatePathGeometry(&area)) && SUCCEEDED(area->Open(&sink))) {
        sink->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLines(pts.data() + 1, UINT32(pts.size() - 1));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (SUCCEEDED(sink->Close())) {
            const float white = std::floor(at(0));
            const std::pair<D2D1_RECT_F, D2D1_COLOR_F> parts[] = {{D2D1::RectF(box.left, top - 2, white, bottom), gray},
                                                                  {D2D1::RectF(white, top - 2, box.right, bottom), gold}};
            for (const auto& [clip, colour] : parts) {
                dc_->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);
                SetBrush(D2D1::ColorF(colour.r, colour.g, colour.b, colour.a * 0.5f));
                dc_->FillGeometry(area.Get(), brush_.Get());
                SetBrush(colour);
                Polyline(std::vector<D2D1_POINT_2F>(pts.begin() + 1, pts.end() - 1), 1.5f * s, round_.Get());
                dc_->PopAxisAlignedClip();
            }
        }
    }
    SetBrush(D2D1::ColorF(0.9f, 0.92f, 0.95f, 0.35f));
    dc_->DrawLine(D2D1::Point2F(box.left, bottom + 0.5f), D2D1::Point2F(box.right, bottom + 0.5f), brush_.Get(), 1.0f);
    // The two peaks. Their names side by side where the lines are near each other, the left one's ending at its line.
    const auto upright = [&](float x, const D2D1_COLOR_F& c) {
        SetBrush(c);
        dc_->DrawLine(D2D1::Point2F(x, top - 2 * s), D2D1::Point2F(x, bottom), brush_.Get(), 1.5f * s);
    };
    const std::wstring peak = L"peak";
    const float xp = std::round(at(g.peak)), xd = std::round(at(g.declared));
    if (g.hasDeclared) upright(xd, blue);
    upright(xp, D2D1::ColorF(1, 1, 1, 0.95f));
    if (!g.hasDeclared) {
        label(peak, xp, box.top);
        return;
    }
    const float wp = TextSize(peak, small_.Get()).width, wd = TextSize(g.declaredName, small_.Get()).width, gap = 6 * s;
    if (std::fabs(xp - xd) > (wp + wd) * 0.5f + gap) {
        label(peak, xp, box.top);
        label(g.declaredName, xd, box.top);
        return;
    }
    const bool first = xp <= xd;  // the peak on the left
    const float wl = first ? wp : wd, wr = first ? wd : wp;
    const float right = std::min(std::max(xp, xd) + 2 * s, box.right - wr), left = std::min(std::min(xp, xd) - 2 * s - wl, right - gap - wl);
    label(first ? peak : g.declaredName, left + wl * 0.5f, box.top);
    label(first ? g.declaredName : peak, right + wr * 0.5f, box.top);
}

int Hud::PanelColumns()
{
    if (!mono_) return 0;
    if (monoCell_ <= 0.0f) monoCell_ = TextSize(L"0000000000", mono_.Get()).width / 10.0f;
    if (monoCell_ <= 0.0f) return 0;
    const float room = float(renderer_->Width()) - leftInset_ - 2 * (10.0f + 10.0f) * scale_;  // Panel's margin and padding
    return std::max(0, int(room / monoCell_));
}

void Hud::PanelIcon(wchar_t icon, const D2D1_RECT_F& box)
{
    const float s = scale_, cx = (box.left + box.right) * 0.5f, cy = (box.top + box.bottom) * 0.5f, h = (box.right - box.left) * 0.5f;
    const float stroke = 1.25f * s;
    const auto at = [&](float u, float v) { return D2D1::Point2F(cx + u * h, cy + v * h); };  // -1..1 across the square
    const auto path = [&](std::initializer_list<D2D1_POINT_2F> pts, bool closed) {
        ComPtr<ID2D1PathGeometry> g;
        ComPtr<ID2D1GeometrySink> sink;
        if (pts.size() < 2 || FAILED(factory_->CreatePathGeometry(&g)) || FAILED(g->Open(&sink))) return ComPtr<ID2D1PathGeometry>();
        sink->BeginFigure(*pts.begin(), closed ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddLines(pts.begin() + 1, UINT32(pts.size() - 1));
        sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
        if (FAILED(sink->Close())) return ComPtr<ID2D1PathGeometry>();
        return g;
    };
    SetBrush(D2D1::ColorF(0.9f, 0.92f, 0.95f, 0.8f));  // brighter than the rule, fainter than the text
    switch (icon) {
    case kRuleCamera: {  // a body, the viewfinder's hump on top, the lens
        const D2D1_POINT_2F a = at(-1.0f, -0.42f), b = at(1.0f, 0.8f);
        dc_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(a.x, a.y, b.x, b.y), 0.24f * h, 0.24f * h), brush_.Get(), stroke);
        if (const auto hump = path({at(-0.46f, -0.42f), at(-0.28f, -0.8f), at(0.28f, -0.8f), at(0.46f, -0.42f)}, true))
            dc_->FillGeometry(hump.Get(), brush_.Get());
        dc_->DrawEllipse(D2D1::Ellipse(at(0, 0.19f), 0.36f * h, 0.36f * h), brush_.Get(), stroke);
        break;
    }
    case kRuleImage: {  // a picture: a frame, the sun, hills
        const D2D1_POINT_2F a = at(-1.0f, -0.78f), b = at(1.0f, 0.78f);
        dc_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(a.x, a.y, b.x, b.y), 0.2f * h, 0.2f * h), brush_.Get(), stroke);
        dc_->FillEllipse(D2D1::Ellipse(at(-0.42f, -0.3f), 0.17f * h, 0.17f * h), brush_.Get());
        if (const auto hills = path({at(-0.8f, 0.62f), at(-0.22f, 0.0f), at(0.12f, 0.34f), at(0.42f, 0.08f), at(0.8f, 0.62f)}, true))
            dc_->FillGeometry(hills.Get(), brush_.Get());
        break;
    }
    case kRulePlace: {  // a map pin: a round head drawn down to a point, a dot in the head
        const D2D1_POINT_2F c = at(0, -0.28f), tip = at(0, 1.0f);
        const float r = 0.62f * h;
        // Where the sides leave the head: tangents from the tip (the angle from straight down, cos = r / distance).
        const float dist = tip.y - c.y, ca = r / dist, sa = std::sqrt(std::max(0.0f, 1 - ca * ca));
        ComPtr<ID2D1PathGeometry> pin;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(factory_->CreatePathGeometry(&pin)) && SUCCEEDED(pin->Open(&sink))) {
            sink->BeginFigure(tip, D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddLine(D2D1::Point2F(c.x - r * sa, c.y + r * ca));
            sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(c.x + r * sa, c.y + r * ca), D2D1::SizeF(r, r), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                          D2D1_ARC_SIZE_LARGE));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            if (SUCCEEDED(sink->Close())) dc_->DrawGeometry(pin.Get(), brush_.Get(), stroke, round_.Get());
        }
        dc_->FillEllipse(D2D1::Ellipse(c, 0.2f * h, 0.2f * h), brush_.Get());
        break;
    }
    case kRuleMap: {  // a globe: its outline, a meridian's ellipse, the equator and two parallels (a map's place on the earth)
        dc_->DrawEllipse(D2D1::Ellipse(at(0, 0), 0.92f * h, 0.92f * h), brush_.Get(), stroke);
        dc_->DrawEllipse(D2D1::Ellipse(at(0, 0), 0.4f * h, 0.92f * h), brush_.Get(), stroke);
        dc_->DrawLine(at(-0.92f, 0), at(0.92f, 0), brush_.Get(), stroke);
        dc_->DrawLine(at(-0.78f, -0.48f), at(0.78f, -0.48f), brush_.Get(), stroke * 0.8f);
        dc_->DrawLine(at(-0.78f, 0.48f), at(0.78f, 0.48f), brush_.Get(), stroke * 0.8f);
        break;
    }
    case kRuleObservation:  // a four-pointed sparkle (a star in a FITS frame)
        if (const auto star = path({at(0, -1), at(0.2f, -0.2f), at(1, 0), at(0.2f, 0.2f), at(0, 1), at(-0.2f, 0.2f), at(-1, 0), at(-0.2f, -0.2f)}, true))
            dc_->FillGeometry(star.Get(), brush_.Get());
        break;
    case kRuleMedical:  // a heartbeat's trace
        if (const auto trace = path({at(-1, 0.12f), at(-0.42f, 0.12f), at(-0.22f, -0.86f), at(0.04f, 0.86f), at(0.24f, 0.12f), at(1, 0.12f)}, false))
            dc_->DrawGeometry(trace.Get(), brush_.Get(), stroke, round_.Get());
        break;
    case kRuleTags: {  // a tag, its point to the upper left and a hole by it (the point tags' icon)
        const float k = 0.98f, d = 0.70710678f, shift = 0.205f * k;
        const auto tag = [&](float u, float v) { return at(-shift + k * d * (u - v), -shift + k * d * (u + v)); };
        if (const auto outline = path({tag(-1, 0), tag(-0.42f, -0.58f), tag(1, -0.58f), tag(1, 0.58f), tag(-0.42f, 0.58f)}, true))
            dc_->DrawGeometry(outline.Get(), brush_.Get(), stroke, round_.Get());
        dc_->FillEllipse(D2D1::Ellipse(tag(-0.36f, 0), 0.16f * h, 0.16f * h), brush_.Get());
        break;
    }
    case kIconFile:  // a page, its upper right corner folded down
        if (const auto page = path({at(-0.72f, -1), at(0.3f, -1), at(0.72f, -0.58f), at(0.72f, 1), at(-0.72f, 1)}, true))
            dc_->DrawGeometry(page.Get(), brush_.Get(), stroke, round_.Get());
        if (const auto fold = path({at(0.3f, -1), at(0.3f, -0.58f), at(0.72f, -0.58f)}, false))
            dc_->DrawGeometry(fold.Get(), brush_.Get(), stroke, round_.Get());
        break;
    case kIconFolder:  // a folder: its tab at the upper left, the front's edge across
        if (const auto folder = path({at(-1, -0.74f), at(-0.32f, -0.74f), at(-0.12f, -0.5f), at(1, -0.5f), at(1, 0.78f), at(-1, 0.78f)}, true))
            dc_->DrawGeometry(folder.Get(), brush_.Get(), stroke, round_.Get());
        dc_->DrawLine(at(-1, -0.2f), at(1, -0.2f), brush_.Get(), stroke);
        break;
    case kRuleLight: {  // a disc, its right half filled: from dark to light
        const float r = 0.84f * h;
        dc_->DrawEllipse(D2D1::Ellipse(at(0, 0), r, r), brush_.Get(), stroke);
        ComPtr<ID2D1PathGeometry> half;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(factory_->CreatePathGeometry(&half)) && SUCCEEDED(half->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(cx, cy - r), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx, cy + r), D2D1::SizeF(r, r), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            if (SUCCEEDED(sink->Close())) dc_->FillGeometry(half.Get(), brush_.Get());
        }
        break;
    }
    case kRuleDebug:  // a gear: a ring and eight teeth
        dc_->DrawEllipse(D2D1::Ellipse(at(0, 0), 0.5f * h, 0.5f * h), brush_.Get(), 1.5f * s);
        for (int t = 0; t < 8; ++t) {
            const float a = float(t) * 0.78539816f, u = std::cos(a), v = std::sin(a);
            dc_->DrawLine(at(0.52f * u, 0.52f * v), at(0.95f * u, 0.95f * v), brush_.Get(), 1.9f * s);
        }
        break;
    default: break;
    }
}

// The colour map's bar at edge (0 left, 1 right, 2 top, 3 bottom): up it from the low end (its bottom, or its left
// end along the top or bottom). The file's window runs along its outer side; the marks point at it from the inner one.
void Hud::ColorBar(const D2D1_RECT_F& bar, uint32_t map, const BarEnd ends[2], const BarSpan& span, const BarMark marks[2], int edge,
                   float shape)
{
    const float s = scale_, w = bar.right - bar.left, h = bar.bottom - bar.top;
    if (w <= 0 || h <= 0) return;
    const bool across = edge >= 2;
    const ColorMap m = map < kColorMapCount ? ColorMap(map) : ColorMap::Gray;
    // A dark frame, then the map a row (column) at a time (a solid colour each: SetBrush makes it right on an HDR swap chain).
    SetBrush(D2D1::ColorF(0.04f, 0.045f, 0.055f, 0.8f));
    dc_->FillRectangle(D2D1::RectF(bar.left - 2 * s, bar.top - 2 * s, bar.right + 2 * s, bar.bottom + 2 * s), brush_.Get());
    if (across) {
        for (float x = bar.left; x < bar.right; x += 1.0f) {
            float rgb[3];
            ColorMapRgb(m, (x - bar.left + 0.5f) / w, rgb, shape);
            SetBrush(D2D1::ColorF(rgb[0], rgb[1], rgb[2], 1.0f));
            dc_->FillRectangle(D2D1::RectF(x, bar.top, std::min(x + 1.0f, bar.right), bar.bottom), brush_.Get());
        }
    } else {
        for (float y = bar.top; y < bar.bottom; y += 1.0f) {
            float rgb[3];
            ColorMapRgb(m, (bar.bottom - y - 0.5f) / h, rgb, shape);
            SetBrush(D2D1::ColorF(rgb[0], rgb[1], rgb[2], 1.0f));
            dc_->FillRectangle(D2D1::RectF(bar.left, y, bar.right, std::min(y + 1.0f, bar.bottom)), brush_.Get());
        }
    }
    SetBrush(D2D1::ColorF(1, 1, 1, 0.45f));
    dc_->DrawRectangle(D2D1::RectF(bar.left - 0.5f, bar.top - 0.5f, bar.right + 0.5f, bar.bottom + 0.5f), brush_.Get(), 1.0f);
    const D2D1_COLOR_F ink(0.9f, 0.92f, 0.95f, 1.0f);
    const float lh = 18 * s, lw = 160 * s;
    // A point at along (y, or x across) and over (x, or y across): the bar's two directions.
    auto at = [&](float along, float over) { return across ? D2D1::Point2F(along, over) : D2D1::Point2F(over, along); };
    // The bar's sides: outer (towards the window's edge) and inner, and which way is inwards.
    const float in = edge == 0 || edge == 2 ? 1.0f : -1.0f;
    const float outer = across ? (in > 0 ? bar.top : bar.bottom) : (in > 0 ? bar.left : bar.right);
    const float inner = across ? (in > 0 ? bar.bottom : bar.top) : (in > 0 ? bar.right : bar.left);
    if (span.on) {  // the file's window: a thin line down the bar's outer side, a tick in towards it at an end on the bar
        const float o = outer - in * 5 * s, o2 = outer - in * 2 * s;
        SetBrush(D2D1::ColorF(1, 1, 1, 0.5f));
        dc_->DrawLine(at(span.top, o), at(span.bottom, o), brush_.Get(), 1.5f * s);
        if (span.topTick) dc_->DrawLine(at(span.top, o), at(span.top, o2), brush_.Get(), 1.5f * s);
        if (span.bottomTick) dc_->DrawLine(at(span.bottom, o), at(span.bottom, o2), brush_.Get(), 1.5f * s);
    }
    for (int i = 0; i < 2; ++i) {
        const BarEnd& e = ends[i];
        if (e.tab) {  // a dark box round the value: it can be dragged (lit: the mouse is over it or holds it)
            const D2D1_ROUNDED_RECT box = D2D1::RoundedRect(e.rect, 3 * s, 3 * s);
            SetBrush(e.lit ? D2D1::ColorF(0.2f, 0.215f, 0.25f, 0.95f) : D2D1::ColorF(0.04f, 0.045f, 0.055f, 0.8f));
            dc_->FillRoundedRectangle(box, brush_.Get());
            SetBrush(D2D1::ColorF(1, 1, 1, e.lit ? 0.85f : 0.3f));
            dc_->DrawRoundedRectangle(box, brush_.Get(), 1.0f);
            Ink(e.text, mono_.Get(), D2D1::RectF(e.rect.left + 4 * s, e.rect.top, e.rect.left + lw, e.rect.bottom), DWRITE_TEXT_ALIGNMENT_LEADING,
                DWRITE_PARAGRAPH_ALIGNMENT_CENTER, e.lit ? D2D1::ColorF(1, 1, 1, 1) : ink);
        } else if (across) {  // either side of it: the low end's left, the high end's right
            const float cy = (bar.top + bar.bottom) / 2;
            if (i) Ink(e.text, mono_.Get(), D2D1::RectF(bar.right + 5 * s, cy - lh / 2, bar.right + 5 * s + lw, cy + lh / 2),
                       DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, ink);
            else Ink(e.text, mono_.Get(), D2D1::RectF(bar.left - 5 * s - lw, cy - lh / 2, bar.left - 5 * s, cy + lh / 2),
                     DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, ink);
        } else {
            // Above (the high end) or below it, from the window's edge: at the right edge right-aligned to the bar.
            const D2D1_RECT_F r = i ? D2D1::RectF(0, bar.top - 3 * s - lh, 0, bar.top - 3 * s) : D2D1::RectF(0, bar.bottom + 3 * s, 0, bar.bottom + 3 * s + lh);
            const float x0 = edge == 1 ? bar.right + 2 * s - lw : bar.left - 2 * s;
            Ink(e.text, mono_.Get(), D2D1::RectF(x0, r.top, x0 + lw, r.bottom), edge == 1 ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING,
                i ? DWRITE_PARAGRAPH_ALIGNMENT_FAR : DWRITE_PARAGRAPH_ALIGNMENT_NEAR, ink);
        }
    }
    for (int i = 0; i < 2; ++i) {
        const BarMark& k = marks[i];
        if (!k.on) continue;
        // The arrow: its tip on the bar's inner side, at the mark's value.
        const float tip = inner + in * 1 * s, back = tip + in * 8 * s, ay = k.arrowY;
        ComPtr<ID2D1PathGeometry> arrow;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(factory_->CreatePathGeometry(&arrow)) && SUCCEEDED(arrow->Open(&sink))) {
            sink->BeginFigure(at(ay, tip), D2D1_FIGURE_BEGIN_FILLED);
            const D2D1_POINT_2F rest[] = {at(ay - 5.5f * s, back), at(ay + 5.5f * s, back)};
            sink->AddLines(rest, 2);
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            SetBrush(D2D1::ColorF(1, 1, 1, 1));
            dc_->FillGeometry(arrow.Get(), brush_.Get());
            SetBrush(D2D1::ColorF(0, 0, 0, 0.8f));
            dc_->DrawGeometry(arrow.Get(), brush_.Get(), 1.0f);
        }
        // The label: on a dark box, a chip of the warning colour and the value. Joined to the arrow when they are apart.
        mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        mono_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dwrite_->CreateTextLayout(k.label.c_str(), UINT32(k.label.size()), mono_.Get(), 400 * s, 100 * s, &layout))) continue;
        DWRITE_TEXT_METRICS tm{};
        layout->GetMetrics(&tm);
        const float chip = 11 * s, boxH = std::max(chip, tm.height) + 4 * s, boxW = 3 * s + chip + 5 * s + tm.width + 5 * s;
        D2D1_RECT_F box{};
        D2D1_POINT_2F joint{};  // where the line from the arrow meets the box
        if (across) {
            box.left = k.labelY - boxW / 2;
            box.top = in > 0 ? back + 3 * s : back - 3 * s - boxH;
            joint = D2D1::Point2F(k.labelY, in > 0 ? box.top : box.top + boxH);
        } else {
            box.left = in > 0 ? back + 3 * s : back - 3 * s - boxW;
            box.top = k.labelY - boxH / 2;
            joint = D2D1::Point2F(in > 0 ? box.left : box.left + boxW, k.labelY);
        }
        box.right = box.left + boxW;
        box.bottom = box.top + boxH;
        if (std::fabs(k.labelY - ay) > 1) {
            SetBrush(D2D1::ColorF(1, 1, 1, 0.8f));
            dc_->DrawLine(at(ay, back), joint, brush_.Get(), 1.0f);
        }
        SetBrush(D2D1::ColorF(0.04f, 0.045f, 0.055f, 0.86f));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(box, 3 * s, 3 * s), brush_.Get());
        const float mid = (box.top + box.bottom) / 2, cx = box.left + 3 * s, cy = mid - chip / 2;
        SetBrush(D2D1::ColorF(k.rgb[0], k.rgb[1], k.rgb[2], 1.0f));
        dc_->FillRectangle(D2D1::RectF(cx, cy, cx + chip, cy + chip), brush_.Get());
        SetBrush(D2D1::ColorF(1, 1, 1, 0.6f));
        dc_->DrawRectangle(D2D1::RectF(cx - 0.5f, cy - 0.5f, cx + chip + 0.5f, cy + chip + 0.5f), brush_.Get(), 1.0f);
        SetBrush(ink);
        dc_->DrawTextLayout(D2D1::Point2F(cx + chip + 5 * s, mid - tm.height / 2), layout.Get(), brush_.Get());
    }
}

void Hud::CenterMessage(const std::wstring& text, bool error)
{
    const float vw = float(renderer_->Width()), vh = float(renderer_->Height());
    big_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    big_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), UINT32(text.size()), big_.Get(), vw, vh, &layout))) return;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    const float pad = 14 * scale_;
    D2D1_RECT_F box = D2D1::RectF(m.left - pad, m.top - pad, m.left + m.width + pad, m.top + m.height + pad);
    SetBrush(D2D1::ColorF(0.04f, 0.045f, 0.055f, 0.85f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(box, 8 * scale_, 8 * scale_), brush_.Get());
    SetBrush(error ? D2D1::ColorF(1.0f, 0.55f, 0.5f, 1.0f) : D2D1::ColorF(0.92f, 0.94f, 0.97f, 1.0f));
    dc_->DrawTextLayout(D2D1::Point2F(0, 0), layout.Get(), brush_.Get());
}

void Hud::Toast(const std::wstring& text, float alpha, float below)
{
    const float vw = float(renderer_->Width());
    ComPtr<IDWriteTextLayout> layout;
    ui_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    ui_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), UINT32(text.size()), ui_.Get(), vw, 200, &layout))) return;
    PaintStars(layout.Get(), text, alpha);  // before it is measured: larger stars widen the line
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    // Beside the browse list when it fits there, else in the middle of the window.
    const float pad = 10 * scale_;
    const float right = (vw - leftInset_ - m.width) * 0.5f;
    const bool beside = leftInset_ > 0 && right >= pad * 2;
    const float x = beside ? leftInset_ + right : (vw - m.width) * 0.5f, y = std::max(18 * scale_ + topInset_, below > 0 ? below + 16 * scale_ : 0.0f);
    SetBrush(D2D1::ColorF(0.10f, 0.32f, 0.55f, 0.92f * alpha));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x - pad, y - pad * 0.6f, x + m.width + pad, y + m.height + pad * 0.6f),
                                  6 * scale_, 6 * scale_), brush_.Get());
    SetBrush(D2D1::ColorF(1, 1, 1, alpha));
    dc_->DrawTextLayout(D2D1::Point2F(x, y), layout.Get(), brush_.Get());
}

void Hud::ProgressBar(const std::wstring& text, double at, double upTo, bool known, double seconds, float bottom)
{
    const float vw = float(renderer_->Width()), s = scale_;
    const float w = std::round(std::min(480 * s, vw - 24 * s)), pad = 12 * s, barH = 6 * s, gap = 9 * s;
    if (w < 120 * s) return;
    ui_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    ui_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), UINT32(text.size()), ui_.Get(), w - 2 * pad, 200 * s, &layout))) return;
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);  // one line, cut with an ellipsis when it is too long
    ComPtr<IDWriteInlineObject> ellipsis;
    if (SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(ui_.Get(), &ellipsis))) {
        const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        layout->SetTrimming(&trim, ellipsis.Get());
    }
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    const float h = pad + m.height + gap + barH + pad;
    const float x0 = std::round((vw - w) * 0.5f), y1 = std::round(bottom - 14 * s), y0 = y1 - h;
    SetBrush(D2D1::ColorF(0.04f, 0.045f, 0.055f, 0.88f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y0, x0 + w, y1), 8 * s, 8 * s), brush_.Get());
    SetBrush(D2D1::ColorF(0.92f, 0.94f, 0.97f, 1.0f));
    dc_->DrawTextLayout(D2D1::Point2F(x0 + pad, y0 + pad), layout.Get(), brush_.Get());
    const float bx0 = x0 + pad, bx1 = x0 + w - pad, by1 = y1 - pad, by0 = by1 - barH, r = barH * 0.5f;
    const auto X = [&](double f) { return bx0 + float(std::clamp(f, 0.0, 1.0)) * (bx1 - bx0); };
    const auto bar = [&](float a, float b) { dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(a, by0, std::max(b, a + barH), by1), r, r), brush_.Get()); };
    SetBrush(D2D1::ColorF(1, 1, 1, 0.16f));
    bar(bx0, bx1);
    SetBrush(D2D1::ColorF(0.33f, 0.64f, 1.0f, 1.0f));
    if (at > 0.002) bar(bx0, X(at));
    if (!known) {  // a segment of a third of [at, upTo), eased to and fro across it
        const double span = std::max(0.03, upTo - at), seg = span / 3;
        const double t = std::fmod(seconds / 1.4, 2.0), u = t < 1 ? t : 2 - t, e = u * u * (3 - 2 * u);
        const double a = at + (span - seg) * e;
        SetBrush(D2D1::ColorF(0.33f, 0.64f, 1.0f, 0.7f));
        bar(X(a), X(a + seg));
    }
}

void Hud::Ink(const std::wstring& text, IDWriteTextFormat* fmt, const D2D1_RECT_F& box, DWRITE_TEXT_ALIGNMENT align,
              DWRITE_PARAGRAPH_ALIGNMENT paragraph, const D2D1_COLOR_F& colour)
{
    fmt->SetTextAlignment(align);
    fmt->SetParagraphAlignment(paragraph);
    const float e = scale_;
    SetBrush(D2D1::ColorF(0, 0, 0, 0.75f));
    dc_->DrawText(text.c_str(), UINT32(text.size()), fmt, D2D1::RectF(box.left + e, box.top + e, box.right + e, box.bottom + e), brush_.Get(),
        D2D1_DRAW_TEXT_OPTIONS_CLIP);
    SetBrush(colour);
    dc_->DrawText(text.c_str(), UINT32(text.size()), fmt, box, brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

namespace {
constexpr float kGlowWidth = 1.5f;      // px each side of a stroke, at 100%
constexpr float kGlowAlpha = 0.5f;      // times the stroke's alpha
constexpr float kTextGlowAlpha = 0.3f;  // each of the eight copies of the text round it
const D2D1_COLOR_F kFaded = D2D1::ColorF(1, 1, 1, 0.6f);  // Faded's white
}  // namespace

void Hud::Glowing(const std::function<void()>& draw)
{
    glow_ = true;
    draw();
    glow_ = false;
    draw();
}

void Hud::Pen(const D2D1_COLOR_F& c, float glow)
{
    SetBrush(glow_ ? D2D1::ColorF(0, 0, 0, std::min(1.0f, kGlowAlpha * glow * c.a)) : c);
}

float Hud::W(float width) const
{
    return glow_ ? width + 2.0f * kGlowWidth * scale_ : width;
}

// A dashed line's glow is solid: round dashes this short, the glows of two dashes meet across the gap anyway.
void Hud::Line(D2D1_POINT_2F a, D2D1_POINT_2F b, float width, ID2D1StrokeStyle* style)
{
    dc_->DrawLine(a, b, brush_.Get(), W(width), glow_ ? nullptr : style);
}

void Hud::Ring(const D2D1_ELLIPSE& e, float width, ID2D1StrokeStyle* style)
{
    dc_->DrawEllipse(e, brush_.Get(), W(width), glow_ ? nullptr : style);
}

void Hud::Disc(D2D1_POINT_2F c, float rx, float ry)
{
    const float e = glow_ ? kGlowWidth * scale_ : 0.0f;
    dc_->FillEllipse(D2D1::Ellipse(c, rx + e, ry + e), brush_.Get());
}

void Hud::Fill(ID2D1Geometry* g)
{
    if (glow_) dc_->DrawGeometry(g, brush_.Get(), W(0.0f));
    dc_->FillGeometry(g, brush_.Get());
}

void Hud::Polyline(const std::vector<D2D1_POINT_2F>& pts, float width, ID2D1StrokeStyle* style)
{
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (pts.size() < 2 || FAILED(factory_->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return;
    sink->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLines(pts.data() + 1, UINT32(pts.size() - 1));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (SUCCEEDED(sink->Close())) dc_->DrawGeometry(path.Get(), brush_.Get(), W(width), style);
}

D2D1_SIZE_F Hud::TextSize(const std::wstring& text, IDWriteTextFormat* fmt)
{
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    ComPtr<IDWriteTextLayout> layout;
    if (text.empty() || FAILED(dwrite_->CreateTextLayout(text.c_str(), UINT32(text.size()), fmt, 4096, 4096, &layout))) return D2D1::SizeF(0, 0);
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    return D2D1::SizeF(m.widthIncludingTrailingWhitespace, m.height);
}

void Hud::Text(const std::wstring& text, IDWriteTextFormat* fmt, const D2D1_RECT_F& box, DWRITE_TEXT_ALIGNMENT align,
               DWRITE_PARAGRAPH_ALIGNMENT paragraph, const D2D1_COLOR_F& colour)
{
    if (text.empty()) return;
    fmt->SetTextAlignment(align);
    fmt->SetParagraphAlignment(paragraph);
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), UINT32(text.size()), fmt, std::max(1.0f, box.right - box.left),
            std::max(1.0f, box.bottom - box.top), &layout)))
        return;
    if (!glow_) {
        SetBrush(colour);
        dc_->DrawTextLayout(D2D1::Point2F(box.left, box.top), layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        return;
    }
    // The halo: the text eight times round its place, faint and dark.
    SetBrush(D2D1::ColorF(0, 0, 0, kTextGlowAlpha * colour.a));
    const float e = 1.2f * scale_, d = e * 0.7071f;
    const D2D1_POINT_2F around[8] = {{e, 0}, {-e, 0}, {0, e}, {0, -e}, {d, d}, {-d, d}, {d, -d}, {-d, -d}};
    for (const D2D1_POINT_2F& o : around)
        dc_->DrawTextLayout(D2D1::Point2F(box.left + o.x, box.top + o.y), layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void Hud::Handle(float x, float y)
{
    Pen(D2D1::ColorF(1, 1, 1, 1), 1.4f);
    Ring(D2D1::Ellipse(D2D1::Point2F(x, y), 6.5f * scale_, 6.5f * scale_), 2.0f * scale_);
}

void Hud::AdjustOverlay(const RECT& square, int xValue, int yValue, const wchar_t* xTag, const wchar_t* yTag,
                        std::wstring (*xText)(int), std::wstring (*yText)(int), const POINT* was)
{
    if (!xText) xText = SignedText;
    if (!yText) yText = SignedText;
    const float s = scale_;
    const float l = float(square.left), t = float(square.top), r = float(square.right), b = float(square.bottom);
    const float cx = (l + r) * 0.5f, cy = (t + b) * 0.5f, half = (r - l) * 0.5f;  // 0 at the centre, 100 at an edge
    auto atX = [cx, half](int v) { return cx + float(v) / 100.0f * half; };
    auto atY = [cy, half](int v) { return cy - float(v) / 100.0f * half; };
    auto snap = [](float p) { return std::floor(p) + 0.5f; };  // a hairline on one pixel column / row
    const float textH = 17.0f * s, tick = 10.0f * s, minor = 5.0f * s, gap = 4.0f * s, labelW = 34.0f * s;
    const std::wstring xShown = xTag + xText(xValue), yShown = yTag + yText(yValue);
    // 44 px holds "C+100"; a longer value ("EV+1.25") widens its box by the mono font's 8.5 px a character.
    const float valueW = std::max(44.0f, 8.5f * float(std::max(xShown.size(), yShown.size()))) * s;
    const D2D1_COLOR_F ink(1, 1, 1, 1), soft(1, 1, 1, 0.95f), guide(1, 1, 1, 0.6f);
    const float mx = snap(atX(xValue)), my = snap(atY(yValue));
    // Both values sit at the corner of the cursor, inside the square: X one line above its ruler's numbers, Y one
    // column right of its ruler's numbers.
    const float numberTop = b - 1.0f - tick - gap - textH;
    const float valueTop = numberTop - gap - textH;
    const float numberLeft = l + 1.0f + tick + gap;
    const float valueLeft = numberLeft + labelW + gap;
    D2D1_RECT_F xBox = D2D1::RectF(std::max(l + gap, std::min(mx - valueW * 0.5f, r - gap - valueW)), valueTop, 0, valueTop + textH);
    xBox.right = xBox.left + valueW;
    D2D1_RECT_F yBox = D2D1::RectF(valueLeft, std::max(t + gap, std::min(my - textH * 0.5f, b - gap - textH)), valueLeft + valueW, 0);
    yBox.bottom = yBox.top + textH;
    const auto meets = [](const D2D1_RECT_F& a, const D2D1_RECT_F& q) {
        return a.left < q.right && q.left < a.right && a.top < q.bottom && q.top < a.bottom;
    };

    Glowing([&] {
        if (was) {  // the original's: a cross from side to side, a dot where the two meet
            const float ox = snap(atX(was->x)), oy = snap(atY(was->y));
            Faded(kFaded, 1.0f, [&](float w) {
                dc_->DrawLine(D2D1::Point2F(l + 2.0f, oy), D2D1::Point2F(r - 2.0f, oy), brush_.Get(), w);
                dc_->DrawLine(D2D1::Point2F(ox, t + 2.0f), D2D1::Point2F(ox, b - 2.0f), brush_.Get(), w);
            });
            if (!glow_) dc_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ox, oy), 3.5f * s, 3.5f * s), brush_.Get());
        }
        // The square (two pixels, on whole pixels), and a guide from each ruler towards the cursor's position: they
        // stop short of the values.
        Pen(ink);
        dc_->DrawRectangle(D2D1::RectF(l + 1.0f, t + 1.0f, r - 1.0f, b - 1.0f), brush_.Get(), W(2.0f));
        Pen(guide);
        Line(D2D1::Point2F(mx, t + 1.0f), D2D1::Point2F(mx, valueTop - gap), 1.0f);
        Line(D2D1::Point2F(valueLeft + valueW + gap, my), D2D1::Point2F(r - 1.0f, my), 1.0f);

        // The rulers: a tick every 10, its number every 50 (not at the corners: X's at its ends would stick out of
        // the square, and the lower left corner is X's numbers' row).
        for (int v = -100; v <= 100; v += 10) {
            const bool major = v % 50 == 0;
            const float x = atX(v), y = atY(v);
            if (x >= l && x <= r) {
                const float px = snap(x);
                Pen(soft);
                Line(D2D1::Point2F(px, b - 2.0f), D2D1::Point2F(px, b - 2.0f - (major ? tick : minor)), 1.0f);
                if (major && v != -100 && v != 100) {
                    const D2D1_RECT_F box = D2D1::RectF(px - labelW * 0.5f, numberTop, px + labelW * 0.5f, numberTop + textH);
                    if (!meets(box, yBox)) Text(xText(v), mono_.Get(), box, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, soft);
                }
            }
            if (y >= t && y <= b) {
                const float py = snap(y);
                Pen(soft);
                Line(D2D1::Point2F(l + 2.0f, py), D2D1::Point2F(l + 2.0f + (major ? tick : minor), py), 1.0f);
                if (major && v != -100) {
                    // Inside the square (the top one would else sit on the top edge).
                    const float top = std::max(t + gap, std::min(py - textH * 0.5f, b - gap - textH));
                    const D2D1_RECT_F box = D2D1::RectF(numberLeft, top, numberLeft + labelW, top + textH);
                    if (!meets(box, xBox)) Text(yText(v), mono_.Get(), box, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, soft);
                }
            }
        }

        // The values, and on each ruler the mark the cursor lines up with (two pixels, on whole pixels).
        Pen(ink);
        Line(D2D1::Point2F(mx + 0.5f, b - 2.0f), D2D1::Point2F(mx + 0.5f, b - 2.0f - tick - minor), 2.0f);
        Line(D2D1::Point2F(l + 2.0f, my + 0.5f), D2D1::Point2F(l + 2.0f + tick + minor, my + 0.5f), 2.0f);
        Text(xShown, mono_.Get(), xBox, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, ink);
        Text(yShown, mono_.Get(), yBox, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, ink);
        Handle(atX(xValue), atY(yValue));
    });
}

void Hud::CurveOverlay(const RECT& square, const CurveView& v)
{
    const float s = scale_;
    const float l = float(square.left), t = float(square.top), r = float(square.right), b = float(square.bottom);
    const float span = r - l - 1.0f;  // input 0 on the first pixel column, 1 on the last; the same up the rows
    const auto X = [&](double u) { return l + 0.5f + float(u) * span; };
    const auto Y = [&](double u) { return b - 0.5f - float(u) * span; };
    const auto stroke = [&](const std::vector<D2D1_POINT_2F>& pts, float width) {
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        if (pts.size() < 2 || FAILED(factory_->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return;
        sink->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddLines(pts.data() + 1, UINT32(pts.size() - 1));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        if (SUCCEEDED(sink->Close())) dc_->DrawGeometry(path.Get(), brush_.Get(), W(width));
    };

    // The histogram: one line per plane, all to one scale (as the region statistics draw theirs: HistogramScale), the tallest
    // bin between the ends near the top; a bin above that is cut off there.
    std::vector<D2D1_POINT_2F> hist[4];
    if (v.bins) {
        std::vector<double> h[4];
        double most = 0;
        for (uint32_t p = 0; p < 4; ++p)
            if (v.planes & (1u << p))
                most = std::max(most, HistogramScale(std::vector<double>(v.bins + p * 256, v.bins + (p + 1) * 256), true, true, h[p]));
        for (uint32_t p = 0; p < 4 && most > 0; ++p) {
            if (h[p].empty()) continue;
            hist[p].resize(256);
            for (int i = 0; i < 256; ++i) hist[p][size_t(i)] = D2D1::Point2F(X((i + 0.5) / 256.0), Y(std::min(1.0, h[p][size_t(i)] / most) * 0.9));
        }
    }
    // The channel curves (auto colour leaves its colour part there), and the curve.
    const int columns = std::max(2, int(span) + 1);
    std::vector<D2D1_POINT_2F> channel[4], pts;
    for (uint32_t c = 0; c < 4; ++c) {
        const Curve* k = v.channels[c];
        if (!k || k->Empty()) continue;
        channel[c].reserve(size_t(columns));
        for (int i = 0; i < columns; ++i) {
            const double u = double(i) / (columns - 1);
            channel[c].push_back(D2D1::Point2F(X(u), Y(k->At(u))));
        }
    }
    pts.reserve(size_t(columns));
    for (int i = 0; i < columns; ++i) {
        const double u = double(i) / (columns - 1);
        pts.push_back(D2D1::Point2F(X(u), Y(v.curve ? v.curve->At(u) : u)));
    }
    const D2D1_COLOR_F ink(v.rgb[0], v.rgb[1], v.rgb[2], 1.0f);
    std::vector<D2D1_POINT_2F> was[5];  // the original's: the channels' under its curve
    for (uint32_t c = 0; c < 5; ++c) {
        const Curve* k = c < 4 ? v.wasChannels[c] : v.was;
        if (!k) continue;
        was[c].reserve(size_t(columns));
        for (int i = 0; i < columns; ++i) {
            const double u = double(i) / (columns - 1);
            was[c].push_back(D2D1::Point2F(X(u), Y(k->Empty() ? u : k->At(u))));
        }
    }

    Glowing([&] {
        // The square, its quarters and the diagonal.
        Pen(D2D1::ColorF(1, 1, 1, 0.3f));
        for (int k = 1; k < 4; ++k) {
            const float px = std::floor(X(k / 4.0)) + 0.5f, py = std::floor(Y(k / 4.0)) + 0.5f;
            Line(D2D1::Point2F(px, t + 1.0f), D2D1::Point2F(px, b - 1.0f), 1.0f);
            Line(D2D1::Point2F(l + 1.0f, py), D2D1::Point2F(r - 1.0f, py), 1.0f);
        }
        Pen(D2D1::ColorF(1, 1, 1, 0.55f));
        Line(D2D1::Point2F(X(0), Y(0)), D2D1::Point2F(X(1), Y(1)), 1.0f, dash_.Get());
        Pen(D2D1::ColorF(1, 1, 1, 1));
        dc_->DrawRectangle(D2D1::RectF(l + 1.0f, t + 1.0f, r - 1.0f, b - 1.0f), brush_.Get(), W(2.0f));

        // A channel's colours: strong when it is picked (or the whole of RGB is), pale (grayed, faint) when it is not.
        // (the fourth: a CMYK picture's K, light gray on the dark square; RGB has none)
        static const D2D1_COLOR_F kRgbPlane[4] = {D2D1::ColorF(1.0f, 0.28f, 0.28f, 0.95f), D2D1::ColorF(0.3f, 1.0f, 0.3f, 0.95f),
                                                  D2D1::ColorF(0.4f, 0.58f, 1.0f, 0.95f), D2D1::ColorF(0.8f, 0.8f, 0.8f, 0.95f)};
        static const D2D1_COLOR_F kRgbLine[4] = {D2D1::ColorF(1.0f, 0.3f, 0.3f, 0.95f), D2D1::ColorF(0.3f, 1.0f, 0.3f, 0.95f),
                                                 D2D1::ColorF(0.42f, 0.6f, 1.0f, 0.95f), D2D1::ColorF(0.8f, 0.8f, 0.8f, 0.95f)};
        static const D2D1_COLOR_F kInk[4] = {D2D1::ColorF(0.2f, 0.85f, 1.0f, 0.95f), D2D1::ColorF(1.0f, 0.35f, 0.85f, 0.95f),
                                             D2D1::ColorF(1.0f, 0.92f, 0.25f, 0.95f), D2D1::ColorF(0.8f, 0.8f, 0.8f, 0.95f)};
        const D2D1_COLOR_F* kPlane = v.cmyk ? kInk : kRgbPlane;
        const D2D1_COLOR_F* kLine = v.cmyk ? kInk : kRgbLine;
        const auto pale = [](const D2D1_COLOR_F& c) {
            const float g = 0.62f, k = 0.78f;  // toward gray, and fainter
            return D2D1::ColorF(c.r + (g - c.r) * k, c.g + (g - c.g) * k, c.b + (g - c.b) * k, 0.5f);
        };
        const auto picked = [&](uint32_t c) { return (v.mask >> c & 1u) != 0; };
        const auto lit = [&](uint32_t c) { return (v.hover >> c & 1u) != 0; };
        for (uint32_t p = 0; p < 4; ++p) {
            if (hist[p].empty()) continue;
            if (lit(p)) {  // the hovered channel: the area under its histogram filled, its line thicker
                ComPtr<ID2D1PathGeometry> area;
                ComPtr<ID2D1GeometrySink> sink;
                if (!glow_ && SUCCEEDED(factory_->CreatePathGeometry(&area)) && SUCCEEDED(area->Open(&sink))) {
                    sink->BeginFigure(D2D1::Point2F(hist[p].front().x, Y(0)), D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLines(hist[p].data(), UINT32(hist[p].size()));
                    sink->AddLine(D2D1::Point2F(hist[p].back().x, Y(0)));
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    if (SUCCEEDED(sink->Close())) {
                        SetBrush(D2D1::ColorF(kPlane[p].r, kPlane[p].g, kPlane[p].b, 0.28f));
                        dc_->FillGeometry(area.Get(), brush_.Get());
                    }
                }
            }
            const bool strong = v.planes == 1 || picked(p);
            Pen(v.planes == 1 ? D2D1::ColorF(1, 1, 1, 0.85f) : strong ? kPlane[p] : pale(kPlane[p]), 0.7f);
            stroke(hist[p], (lit(p) ? 2.4f : strong ? 1.5f : 1.0f) * s);
        }
        for (uint32_t c = 0; c < 5; ++c) {
            if (was[c].empty()) continue;
            Faded(c < 4 ? D2D1::ColorF(kLine[c].r, kLine[c].g, kLine[c].b, 0.5f) : kFaded, 1.2f * s, [&](float w) { stroke(was[c], w); });
        }
        for (uint32_t c = 0; c < 4; ++c) {
            if (channel[c].empty()) continue;
            const bool strong = !v.sub || picked(c);
            Pen(strong ? kLine[c] : pale(kLine[c]));
            stroke(channel[c], (lit(c) ? 3.0f : v.sub && strong ? 2.2f : 1.0f) * s);
        }
        const D2D1_COLOR_F masterInk = v.sub ? D2D1::ColorF(1, 1, 1, 0.45f) : ink;
        if (!v.sub || (v.curve && !v.curve->Empty())) {
            Pen(masterInk, 1.3f);
            stroke(pts, (v.sub ? 1.0f : 2.0f) * s);
        }
        if (v.foot) FootShapes(*v.foot);  // over the frame's glow, under the points
        static const std::vector<CurvePoint> kEnds = {{0, 0}, {1, 1}};  // a curve not made yet: its ends
        const float half = 4.0f * s;
        const auto isHot = [&](const CurvePoint& p) { return v.hotX >= 0 && std::fabs(p.x - v.hotX) < 0.004f && std::fabs(p.y - v.hotY) < 0.004f; };
        if (!v.sub) {
            const std::vector<CurvePoint>& points = v.curve && !v.curve->Empty() ? v.curve->points : kEnds;
            for (size_t i = 0; i < points.size(); ++i) {
                const CurvePoint& p = points[i];
                const D2D1_RECT_F box = D2D1::RectF(X(p.x) - half, Y(p.y) - half, X(p.x) + half, Y(p.y) + half);
                if (!glow_) {  // hot: the one under the cursor or dragged, filled
                    SetBrush(isHot(p) ? ink : D2D1::ColorF(0, 0, 0, 0.55f));
                    dc_->FillRectangle(box, brush_.Get());
                }
                Pen(ink, 1.3f);
                dc_->DrawRectangle(box, brush_.Get(), W(1.5f * s));
            }
        } else {
            // The picked channels' points: where two or three have one at the same place, one marker in the mix of
            // their colours (R + B magenta, R + G yellow, G + B cyan, all three white).
            struct Marker {
                CurvePoint at;
                uint32_t channels;
            };
            std::vector<Marker> markers;
            for (uint32_t c = 0; c < 4; ++c) {
                if (!picked(c)) continue;
                const Curve* k = v.channels[c];
                const std::vector<CurvePoint>& points = k && !k->Empty() ? k->points : kEnds;
                for (const CurvePoint& p : points) {
                    bool merged = false;
                    for (Marker& m : markers)
                        if (std::fabs(m.at.x - p.x) < 0.004f && std::fabs(m.at.y - p.y) < 0.004f) {
                            m.channels |= 1u << c;
                            merged = true;
                            break;
                        }
                    if (!merged) markers.push_back({p, 1u << c});
                }
            }
            for (const Marker& m : markers) {
                const auto mix = [&](uint32_t bit) { return 0.25f + 0.75f * ((m.channels & bit) != 0 ? 1.0f : 0.0f); };
                // CMY: the inks' colours (C cyan, C + M blue, ...), all three white as RGB's; K's alone light gray,
                // K's with others theirs
                const uint32_t cmy = m.channels & 7u;
                const auto ink = [&](uint32_t bit) { return cmy == 7 || (cmy & bit) == 0 ? 1.0f : 0.25f; };
                const D2D1_COLOR_F mixed = !v.cmyk ? D2D1::ColorF(mix(1), mix(2), mix(4), 1.0f)
                                           : cmy == 0 ? D2D1::ColorF(0.8f, 0.8f, 0.8f, 1.0f)
                                                      : D2D1::ColorF(ink(1), ink(2), ink(4), 1.0f);
                const D2D1_RECT_F box = D2D1::RectF(X(m.at.x) - half, Y(m.at.y) - half, X(m.at.x) + half, Y(m.at.y) + half);
                if (!glow_) {
                    SetBrush(isHot(m.at) ? mixed : D2D1::ColorF(0, 0, 0, 0.55f));
                    dc_->FillRectangle(box, brush_.Get());
                }
                Pen(mixed, 1.3f);
                dc_->DrawRectangle(box, brush_.Get(), W(1.5f * s));
            }
        }
        const float gap = 6.0f * s, textH = 18.0f * s;
        Text(v.title, ui_.Get(), D2D1::RectF(l + gap, t + gap, r - gap, t + gap + textH), DWRITE_TEXT_ALIGNMENT_LEADING,
             DWRITE_PARAGRAPH_ALIGNMENT_NEAR, ink);
        Text(v.value, mono_.Get(), D2D1::RectF(l + gap, b - gap - textH, r - gap, b - gap), DWRITE_TEXT_ALIGNMENT_TRAILING,
             DWRITE_PARAGRAPH_ALIGNMENT_FAR, D2D1::ColorF(1, 1, 1, 1));
    });
}

namespace {
D2D1_POINT_2F Around(float cx, float cy, float r, float deg);  // below
}

void Hud::PanelFoot(const PanelFootView& v)
{
    Glowing([&] { FootShapes(v); });
}

// The tabs hang from the square's frame, the white line 2 px wide (not scaled) the overlays draw along its last two
// rows: a tab starts on the row under it, so the frame is its top, and its glow leaves the top out. The tabs come
// after the frame's line (in its pass or after it): their white and their fills cover the frame's glow under the line.
void Hud::FootShapes(const PanelFootView& v)
{
    const float s = scale_, frame = 2.0f;
    const D2D1_COLOR_F white(1, 1, 1, 1);
    // The reset tab: white, as the frame, the arrow on it dark and bold; gray when there is nothing to reset, on pale
    // blue under the cursor.
    {
        const D2D1_RECT_F& r = v.reset;
        if (glow_) {
            const float e = kGlowWidth * s;
            SetBrush(D2D1::ColorF(0, 0, 0, kGlowAlpha));
            dc_->FillRectangle(D2D1::RectF(r.left - e, v.framed ? r.top : r.top - e, r.right + e, r.bottom + e), brush_.Get());
        } else {
            SetBrush(v.resetHot ? D2D1::ColorF(0.78f, 0.92f, 1.0f) : white);
            dc_->FillRectangle(r, brush_.Get());
            // Nearly a full circle, counter-clockwise, with its arrow head at the top.
            const float cx = (r.left + r.right) * 0.5f, cy = (r.top + r.bottom) * 0.5f, R = (r.right - r.left) * 0.26f;
            SetBrush(v.resetHot ? D2D1::ColorF(0, 0, 0) : v.resetActive ? D2D1::ColorF(0.1f, 0.1f, 0.1f) : D2D1::ColorF(0.6f, 0.6f, 0.6f));
            const float from = 25.0f, to = 325.0f;  // clockwise from the top: from the upper right round to the upper left
            ComPtr<ID2D1PathGeometry> arc;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(factory_->CreatePathGeometry(&arc)) && SUCCEEDED(arc->Open(&sink))) {
                sink->BeginFigure(Around(cx, cy, R, from), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddArc(D2D1::ArcSegment(Around(cx, cy, R, to), D2D1::SizeF(R, R), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                              D2D1_ARC_SIZE_LARGE));
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                if (SUCCEEDED(sink->Close())) dc_->DrawGeometry(arc.Get(), brush_.Get(), 2.4f * s, round_.Get());
            }
            // The head at the arc's end (angle `to`), pointing the way the arc runs there (clockwise).
            const float turn = to * 3.14159265f / 180.0f;
            const D2D1_POINT_2F end = Around(cx, cy, R, to);
            const float tx = std::cos(turn), ty = std::sin(turn), nx = std::sin(turn), ny = -std::cos(turn);
            const float h = R * 0.95f, w = R * 0.62f;
            if (const ComPtr<ID2D1PathGeometry> head = Triangle(D2D1::Point2F(end.x + tx * h, end.y + ty * h),
                                                                D2D1::Point2F(end.x + nx * w, end.y + ny * w),
                                                                D2D1::Point2F(end.x - nx * w, end.y - ny * w)))
                dc_->FillGeometry(head.Get(), brush_.Get());
        }
    }
    // A tab with a word: dark, its sides and bottom the frame's line (its top too where no frame is), lighter under the cursor.
    const auto word = [&](const D2D1_RECT_F& r, const wchar_t* name, bool hot, bool active) {
        if (r.right <= r.left) return;
        if (!glow_) {
            SetBrush(hot ? D2D1::ColorF(0.4f, 0.4f, 0.4f, 0.85f) : D2D1::ColorF(0.1f, 0.1f, 0.1f, 0.78f));
            dc_->FillRectangle(r, brush_.Get());
        }
        Pen(white);
        Polyline({D2D1::Point2F(r.left + 1, r.top), D2D1::Point2F(r.left + 1, r.bottom - 1), D2D1::Point2F(r.right - 1, r.bottom - 1),
                  D2D1::Point2F(r.right - 1, r.top)},
                 frame);
        if (!v.framed) Line(D2D1::Point2F(r.left, r.top + 1), D2D1::Point2F(r.right, r.top + 1), frame);
        Text(name, ui_.Get(), r, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, D2D1::ColorF(1, 1, 1, active ? 1.0f : 0.5f));
    };
    if (v.autoTab) word(v.autoCell, v.autoName, v.autoHot, true);
    word(v.presets, L"Presets", v.presetsHot, true);
    int first = 3, last = -1;  // of the three, those there are
    for (int i = 0; i < 3; ++i)
        if (v.state[i].right > v.state[i].left) {
            first = std::min(first, i);
            last = i;
        }
    if (last >= first) {
        static const wchar_t* const kState[3] = {L"None", L"Original", L"Current"};
        const float top = v.state[first].top, bottom = v.state[first].bottom, left = v.state[first].left, right = v.state[last].right;
        if (!glow_)
            for (int i = first; i <= last; ++i) {
                const bool hot = v.stateHot == i;
                SetBrush(i == v.stateOn ? (hot ? D2D1::ColorF(0.78f, 0.92f, 1.0f) : white) : hot ? D2D1::ColorF(0.4f, 0.4f, 0.4f, 0.85f) : D2D1::ColorF(0.1f, 0.1f, 0.1f, 0.78f));
                dc_->FillRectangle(v.state[i], brush_.Get());
            }
        Pen(white);
        Polyline({D2D1::Point2F(left + 1, top), D2D1::Point2F(left + 1, bottom - 1), D2D1::Point2F(right - 1, bottom - 1), D2D1::Point2F(right - 1, top)}, frame);
        if (!v.framed) Line(D2D1::Point2F(left, top + 1), D2D1::Point2F(right, top + 1), frame);
        for (int i = first + 1; i <= last; ++i) Line(D2D1::Point2F(v.state[i].left, top), D2D1::Point2F(v.state[i].left, bottom - 1), frame);
        for (int i = first; i <= last; ++i) {
            const bool on = i == v.stateOn;
            if (on && glow_) continue;  // (dark on white: no glow)
            Text(kState[i], ui_.Get(), v.state[i], DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                 on ? D2D1::ColorF(0.05f, 0.05f, 0.05f) : D2D1::ColorF(1, 1, 1, v.stateCan >> i & 1u ? 1.0f : 0.45f));
        }
    }
    if (!v.channels) return;
    // The R G B tabs: one row, their sides and bottom the frame's line, each filled: on, with its channel's colour;
    // off, dark with the letter gray. The one under the cursor lighter. A CMYK picture's: C M Y and K (gray).
    static const wchar_t* const kLetter[2][4] = {{L"R", L"G", L"B", L""}, {L"C", L"M", L"Y", L"K"}};
    static const D2D1_COLOR_F kChannel[2][4] = {
        {D2D1::ColorF(0.9f, 0.22f, 0.22f), D2D1::ColorF(0.2f, 0.72f, 0.27f), D2D1::ColorF(0.3f, 0.47f, 0.95f), D2D1::ColorF(0.5f, 0.5f, 0.5f)},
        {D2D1::ColorF(0.0f, 0.6f, 0.8f), D2D1::ColorF(0.82f, 0.12f, 0.55f), D2D1::ColorF(0.78f, 0.68f, 0.0f), D2D1::ColorF(0.5f, 0.5f, 0.5f)}};
    const int count = std::clamp(v.count, 1, 4);
    if (!glow_)
        for (int c = 0; c < count; ++c) {
            const bool on = (v.mask >> c & 1u) != 0, hot = v.hot == c;
            const D2D1_COLOR_F k = kChannel[v.cmyk][c];
            SetBrush(on ? D2D1::ColorF(k.r, k.g, k.b, hot ? 1.0f : 0.82f)
                        : hot ? D2D1::ColorF(0.4f, 0.4f, 0.4f, 0.85f) : D2D1::ColorF(0.1f, 0.1f, 0.1f, 0.78f));
            dc_->FillRectangle(v.cell[c], brush_.Get());
        }
    const float top = v.cell[0].top, bottom = v.cell[0].bottom, left = v.cell[0].left, right = v.cell[count - 1].right;
    Pen(white);
    Polyline({D2D1::Point2F(left + 1, top), D2D1::Point2F(left + 1, bottom - 1), D2D1::Point2F(right - 1, bottom - 1),
              D2D1::Point2F(right - 1, top)},
             frame);
    for (int c = 1; c < count; ++c) Line(D2D1::Point2F(v.cell[c].left, top), D2D1::Point2F(v.cell[c].left, bottom - 1), frame);
    for (int c = 0; c < count; ++c) {
        const bool on = (v.mask >> c & 1u) != 0, hot = v.hot == c;
        Text(kLetter[v.cmyk][c], mono_.Get(), v.cell[c], DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
             on || hot ? white : D2D1::ColorF(0.72f, 0.72f, 0.72f, 0.85f));
    }
}

void Hud::LevelsStrip(const LevelsView& v)
{
    const float s = scale_;
    const D2D1_RECT_F& f = v.frame;
    const float l = f.left, t = f.top, r = f.right, b = f.bottom;
    const D2D1_COLOR_F ink(1, 1, 1, 1), soft(1, 1, 1, 0.95f);
    const bool zone = v.one < v.right - 1.0f;
    const auto snap = [](float p) { return std::floor(p) + 0.5f; };  // a hairline on one pixel column / row
    // The output histogram's area, closed down to the frame's bottom.
    ComPtr<ID2D1PathGeometry> area;
    if (v.output.size() >= 2) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(factory_->CreatePathGeometry(&area)) && SUCCEEDED(area->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(v.output.front().x, v.bottom), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLines(v.output.data(), UINT32(v.output.size()));
            sink->AddLine(D2D1::Point2F(v.output.back().x, v.bottom));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            if (FAILED(sink->Close())) area.Reset();
        }
    }
    // A filled box with its glow round it (in the glow pass, wider).
    const auto box = [&](const D2D1_RECT_F& q) {
        const float e = glow_ ? kGlowWidth * s : 0.0f;
        dc_->FillRectangle(D2D1::RectF(q.left - e, q.top - e, q.right + e, q.bottom + e), brush_.Get());
    };
    const auto meets = [](const D2D1_RECT_F& a, const D2D1_RECT_F& q) {
        return a.left < q.right && q.left < a.right && a.top < q.bottom && q.top < a.bottom;
    };
    // B's rulers and rows (AdjustOverlay): the bottom ruler's numbers over its ticks, the handles' values over them;
    // the left ruler's numbers right of its ticks.
    const float textH = 17.0f * s, tick = 10.0f * s, minor = 5.0f * s, gap = 4.0f * s, labelW = 34.0f * s;
    const float numberTop = b - 1.0f - tick - gap - textH, valueTop = numberTop - gap - textH;
    const float numberLeft = l + 1.0f + tick + gap, labelRight = (zone ? v.one : r) - gap;
    const auto atX = [&](double x) { return float(v.left + (v.one - v.left) * x); };      // 0..1
    const auto atY = [&](int h) { return v.mid - float(h) / 100.0f * (v.mid - v.top); };  // -100..100
    // The handles' shapes: the black and white points as brackets standing on their value, open to the inside.
    const auto bracket = [&](int i, bool lit) {
        const D2D1_POINT_2F h = v.handle[i];
        const float half = (lit ? 11.5f : 10.0f) * s, arm = (lit ? 7.0f : 6.0f) * s, dir = i == 0 ? 1.0f : -1.0f;
        const float x = snap(h.x);
        return std::array<D2D1_POINT_2F, 4>{D2D1::Point2F(x + dir * arm, h.y - half), D2D1::Point2F(x, h.y - half),
                                            D2D1::Point2F(x, h.y + half), D2D1::Point2F(x + dir * arm, h.y + half)};
    };
    // The mono font's width of a text.
    const auto wide = [&](const std::wstring& text) {
        ComPtr<IDWriteTextLayout> layout;
        DWRITE_TEXT_METRICS m{};
        if (FAILED(dwrite_->CreateTextLayout(text.c_str(), UINT32(text.size()), mono_.Get(), 1000.0f * s, 100.0f * s, &layout)) ||
            FAILED(layout->GetMetrics(&m)))
            return 7.2f * s * float(text.size());
        return m.widthIncludingTrailingWhitespace;
    };
    // The values' boxes, laid out once: the positions in a row, left to right and kept apart; the black and white
    // points' heights inside their brackets (the ['s right of it, the ]'s left), the mid's over it. A height that
    // has no room inside its bracket (the other bracket, the mid or a value in the way) goes over its handle as the
    // mid's does, or under it: the nearest place to the handle there that is clear, none on another.
    D2D1_RECT_F xBox[3], yBox[3];
    bool inside[3] = {};
    {
        float next = numberLeft;
        for (int i = 0; i < 3; ++i) {
            const float w = std::max(44.0f, 8.5f * float(v.xText[i].size())) * s;
            const float x = std::max(next, v.handle[i].x - w * 0.5f);
            xBox[i] = D2D1::RectF(x, valueTop, x + w, valueTop + textH);
            next = xBox[i].right + 2.0f * s;
        }
        float last = r - gap;
        for (int i = 2; i >= 0; --i) {
            const float over = std::max(0.0f, xBox[i].right - last);
            xBox[i].left -= over;
            xBox[i].right -= over;
            last = xBox[i].left - 2.0f * s;
        }
        // What is in the way: the row's values, the bottom ruler and its numbers, the handles (lit, a little round
        // them), the heights placed so far.
        const float arm = 7.0f * s, half = 11.5f * s, R = 8.0f * s + 2.0f * s;
        std::vector<D2D1_RECT_F> taken(std::begin(xBox), std::end(xBox));
        taken.push_back(D2D1::RectF(l, numberTop, r, b));
        const D2D1_POINT_2F m = v.handle[1];
        taken.push_back(D2D1::RectF(m.x - R, m.y - R, m.x + R, m.y + R));
        for (const int i : {0, 2}) {
            const float x = snap(v.handle[i].x), y = v.handle[i].y;
            taken.push_back(i == 0 ? D2D1::RectF(x - 2.0f * s, y - half, x + arm + 2.0f * s, y + half)
                                   : D2D1::RectF(x - arm - 2.0f * s, y - half, x + 2.0f * s, y + half));
        }
        const auto clear = [&](const D2D1_RECT_F& q) {
            if (q.left < numberLeft || q.right > r - gap || q.top < t + gap || q.bottom > b - gap) return false;
            for (const D2D1_RECT_F& p : taken)
                if (meets(q, p)) return false;
            return true;
        };
        D2D1_RECT_F in[3]{};
        for (const int i : {0, 2}) {
            const float x = snap(v.handle[i].x), y = v.handle[i].y, w = wide(v.yText[i]) + 2.0f * s;
            const float from = i == 0 ? std::max(x + arm + 3.0f * s, numberLeft) : x - arm - 3.0f * s - w;
            in[i] = D2D1::RectF(from, y - textH * 0.5f, from + w, y + textH * 0.5f);
            inside[i] = clear(in[i]);
        }
        if (inside[0] && inside[2] && meets(in[0], in[2])) inside[0] = inside[2] = false;
        for (const int i : {0, 2})
            if (inside[i]) taken.push_back(yBox[i] = in[i]);
        for (const int i : {1, 0, 2}) {
            if (inside[i]) continue;
            const D2D1_POINT_2F h = v.handle[i];
            const float w = wide(v.yText[i]) + 6.0f * s, reach = 13.0f * s;
            const float x = std::clamp(h.x - w * 0.5f, numberLeft, std::max(numberLeft, r - gap - w));
            const D2D1_RECT_F over = D2D1::RectF(x, h.y - reach - textH, x + w, h.y - reach);
            const D2D1_RECT_F under = D2D1::RectF(x, h.y + reach, x + w, h.y + reach + textH);
            D2D1_RECT_F q = over.top >= t + gap ? over : under;  // nowhere clear: over it all the same
            bool found = false;
            for (int k = 0; k <= 40 && !found; ++k)
                for (const float dx : {3.0f * s * float(k), -3.0f * s * float(k)})
                    for (const D2D1_RECT_F& c : {over, under}) {
                        const D2D1_RECT_F moved = D2D1::RectF(c.left + dx, c.top, c.right + dx, c.bottom);
                        if (!found && clear(moved)) {
                            q = moved;
                            found = true;
                        }
                    }
            taken.push_back(yBox[i] = q);
        }
    }
    // A dashed line, across or down, stopping short of the heights it would run through (as B's lines stop short of
    // its values).
    const auto dashed = [&](D2D1_POINT_2F p0, D2D1_POINT_2F p1) {
        const bool across = p0.y == p1.y;
        std::vector<std::pair<float, float>> cuts;
        for (const D2D1_RECT_F& q : yBox)
            if (across ? q.top < p0.y && p0.y < q.bottom : q.left < p0.x && p0.x < q.right)
                cuts.push_back(across ? std::pair{q.left - gap, q.right + gap} : std::pair{q.top - gap, q.bottom + gap});
        std::sort(cuts.begin(), cuts.end());
        const auto piece = [&](float a, float z) {
            if (z - a > 1.0f)
                Line(across ? D2D1::Point2F(a, p0.y) : D2D1::Point2F(p0.x, a), across ? D2D1::Point2F(z, p0.y) : D2D1::Point2F(p0.x, z), 1.0f,
                     dash_.Get());
        };
        float from = across ? p0.x : p0.y;
        const float to = across ? p1.x : p1.y;
        for (const auto& [a, z] : cuts) {
            if (a > from) piece(from, std::min(a, to));
            from = std::max(from, z);
        }
        if (from < to) piece(from, to);
    };
    Glowing([&] {
        if (!glow_) {
            if (zone) {  // past 1.0: shaded
                SetBrush(D2D1::ColorF(1, 1, 1, 0.13f));
                dc_->FillRectangle(D2D1::RectF(v.one, t + 2.0f, r - 2.0f, b - 2.0f), brush_.Get());
            }
            if (area) {
                SetBrush(D2D1::ColorF(1, 1, 1, 0.2f));
                dc_->FillGeometry(area.Get(), brush_.Get());
            }
        }
        if (v.input.size() >= 2) {
            Pen(D2D1::ColorF(1, 1, 1, 0.45f), 0.5f);
            Polyline(v.input, 1.0f * s);
        }
        if (v.output.size() >= 2) {
            Pen(D2D1::ColorF(1, 1, 1, 0.8f), 0.6f);
            Polyline(v.output, 1.3f * s);
        }
        // The heights' 0, dashed, from past the left ruler; 1.0 and the headroom's EV ticks.
        Pen(D2D1::ColorF(1, 1, 1, 0.5f));
        dashed(D2D1::Point2F(l + 2.0f + tick, v.mid), D2D1::Point2F(r - 2.0f, v.mid));
        if (zone) {
            const float x1 = snap(v.one);
            Pen(D2D1::ColorF(1, 1, 1, 0.6f));
            Line(D2D1::Point2F(x1, t + 2.0f), D2D1::Point2F(x1, b - 2.0f), 1.0f);
            for (const auto& [x, label] : v.ticks) {
                const float px = snap(x);
                Pen(D2D1::ColorF(1, 1, 1, 0.6f));
                Line(D2D1::Point2F(px, b - 2.0f), D2D1::Point2F(px, b - 2.0f - 8.0f * s), 1.0f);
                Line(D2D1::Point2F(px, t + 2.0f), D2D1::Point2F(px, t + 2.0f + 5.0f * s), 1.0f);
                if (!label.empty()) {  // under the tick at the top, kept inside the frame
                    const float lw = 48 * s, lx = std::min(px - lw * 0.5f, r - 3.0f * s - lw);
                    Text(label, mono_.Get(), D2D1::RectF(lx, t + 6 * s, lx + lw, t + 6 * s + textH),
                         lx < px - lw * 0.5f ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                         D2D1::ColorF(1, 1, 1, 0.75f));
                }
            }
        }
        // The frame, the foot hanging from it.
        Pen(ink);
        dc_->DrawRectangle(D2D1::RectF(l + 1.0f, t + 1.0f, r - 1.0f, b - 1.0f), brush_.Get(), W(2.0f));
        if (v.foot) FootShapes(*v.foot);
        // The rulers: along the bottom 0..1, a tick every 0.05 and its number every 0.25 (not at the ends, under the
        // brackets); up the left side the heights, a tick every 10 and its number every 50 (not 0, where the black
        // point's bracket stands, nor -100, the bottom ruler's corner).
        for (int k = 0; k <= 20; ++k) {
            const bool major = k % 5 == 0;
            const float px = snap(atX(k / 20.0));
            Pen(soft);
            Line(D2D1::Point2F(px, b - 2.0f), D2D1::Point2F(px, b - 2.0f - (major ? tick : minor)), 1.0f);
            if (major && k != 0 && k != 20) {
                const D2D1_RECT_F q = D2D1::RectF(px - labelW * 0.5f, numberTop, px + labelW * 0.5f, numberTop + textH);
                Text(k == 10 ? L"0.5" : k == 5 ? L"0.25" : L"0.75", mono_.Get(), q, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, soft);
            }
        }
        for (int h = -100; h <= 100; h += 10) {
            const bool major = h % 50 == 0;
            const float py = snap(atY(h));
            Pen(soft);
            Line(D2D1::Point2F(l + 2.0f, py), D2D1::Point2F(l + 2.0f + (major ? tick : minor), py), 1.0f);
            if (major && h != 0 && h != -100) {
                const float top = std::max(t + gap, std::min(py - textH * 0.5f, b - gap - textH));
                const D2D1_RECT_F q = D2D1::RectF(numberLeft, top, numberLeft + labelW, top + textH);
                bool free = true;
                for (int i = 0; i < 3; ++i) free = free && !meets(q, xBox[i]) && !meets(q, yBox[i]);
                if (free) Text(h > 0 ? L"+" + std::to_wstring(h) : L"\u2212" + std::to_wstring(-h), mono_.Get(), q,
                               DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, soft);
            }
        }
        // The tone curve the handles make, as the curves' square draws its own, over the original's.
        if (v.was.size() >= 2) Faded(kFaded, 1.2f * s, [&](float w) { Polyline(v.was, w); });
        if (v.curve.size() >= 2) {
            Pen(ink, 1.3f);
            Polyline(v.curve, 2.0f * s);
        }
        // What is clipped at each end: a bar up from the bottom at the edge, its share at the top (blue left, past the
        // left ruler's numbers; red right, before the headroom).
        const float plotH = v.bottom - v.top, barW = 4.0f * s;
        if (v.clipHigh > 0) {
            const float h = std::max(2.0f * s, v.clipHigh * plotH), e = r - 3.0f;
            Pen(D2D1::ColorF(1.0f, 0.3f, 0.25f, 1));
            box(D2D1::RectF(e - barW, v.bottom - h, e, v.bottom));
            Text(v.clipHighText, mono_.Get(), D2D1::RectF(labelRight - 64 * s, t + gap, labelRight, t + gap + textH),
                 DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, D2D1::ColorF(1.0f, 0.45f, 0.4f, 1));
        }
        if (v.clipLow > 0) {
            const float h = std::max(2.0f * s, v.clipLow * plotH), e = l + 3.0f;
            Pen(D2D1::ColorF(0.35f, 0.55f, 1.0f, 1));
            box(D2D1::RectF(e, v.bottom - h, e + barW, v.bottom));
            const float x = numberLeft + labelW + gap;
            Text(v.clipLowText, mono_.Get(), D2D1::RectF(x, t + gap, x + 64 * s, t + gap + textH),
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, D2D1::ColorF(0.5f, 0.68f, 1.0f, 1));
        }
        // Each handle's guide down towards its values (stopping short of them, as B's), and its mark on the bottom
        // ruler, as B's cursor has (two pixels, on whole pixels).
        for (int i = 0; i < 3; ++i) {
            const D2D1_POINT_2F h = v.handle[i];
            const float px = snap(h.x), from = h.y + (i == 1 ? 8.0f : 12.0f) * s, to = valueTop - gap;
            if (to - from > 4.0f * s) {
                Pen(D2D1::ColorF(1, 1, 1, 0.45f));
                dashed(D2D1::Point2F(px, from), D2D1::Point2F(px, to));
            }
            Pen(ink);
            Line(D2D1::Point2F(px + 0.5f, b - 2.0f), D2D1::Point2F(px + 0.5f, v.markerTop), 2.0f);
        }
        // The handles, the mid on top (it sits between).
        for (const int i : {0, 2, 1}) {
            const D2D1_POINT_2F h = v.handle[i];
            const bool lit = i == v.hot || i == v.active || v.active == 3;
            if (i == 1) {
                const float R = (lit ? 8.0f : 6.5f) * s;
                Pen(D2D1::ColorF(0.55f, 0.55f, 0.57f));
                Disc(h, R, R);
                Pen(ink, 1.4f);
                Ring(D2D1::Ellipse(h, R, R), (lit ? 2.6f : 2.0f) * s);
                continue;
            }
            const auto p = bracket(i, lit);
            Pen(ink, 1.4f);
            Polyline(std::vector<D2D1_POINT_2F>(p.begin(), p.end()), (lit ? 3.4f : 2.8f) * s);
        }
        // The values (those over or under a handle fading in as the first time's arrows there fade out).
        const float shown = std::clamp(1.0f - v.hint * 1.2f, 0.0f, 1.0f);
        for (int i = 0; i < 3; ++i) {
            Text(v.xText[i], mono_.Get(), xBox[i], DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, ink);
            if (inside[i])
                Text(v.yText[i], mono_.Get(), yBox[i], i == 0 ? DWRITE_TEXT_ALIGNMENT_LEADING : DWRITE_TEXT_ALIGNMENT_TRAILING,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, ink);
            else if (shown > 0)
                Text(v.yText[i], mono_.Get(), yBox[i], DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, D2D1::ColorF(1, 1, 1, shown));
        }
        // What the levels apply, in the title's row right of it: the gamma and the exposure, lit while they are set.
        // The exposure at the right end; the gamma before it while there is room.
        if (!v.evText.empty()) {
            const D2D1_RECT_F& q = v.readout;
            const D2D1_COLOR_F plain(1, 1, 1, 0.92f), lit(0.78f, 0.92f, 1.0f, 1.0f);
            const float ew = wide(v.evText), gw = wide(v.gammaText), sep = 12.0f * s;
            if (q.right - ew - 2.0f * s >= q.left)
                Text(v.evText, mono_.Get(), D2D1::RectF(q.right - ew - 2.0f * s, q.top, q.right, q.bottom), DWRITE_TEXT_ALIGNMENT_TRAILING,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, v.evLit ? lit : plain);
            if (q.right - ew - sep - gw >= q.left)
                Text(v.gammaText, mono_.Get(), D2D1::RectF(q.left, q.top, q.right - ew - sep, q.bottom), DWRITE_TEXT_ALIGNMENT_TRAILING,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, v.gammaLit ? lit : plain);
        }
        if (v.hint > 0) {  // which way each handle goes: up and down
            Pen(D2D1::ColorF(1, 1, 1, v.hint));
            const float a = 4.5f * s, d = 17.0f * s;
            for (int i = 0; i < 3; ++i) {
                const D2D1_POINT_2F h = v.handle[i];
                if (const ComPtr<ID2D1PathGeometry> up = Triangle(D2D1::Point2F(h.x, h.y - d - a), D2D1::Point2F(h.x + a, h.y - d + a * 0.4f),
                                                                  D2D1::Point2F(h.x - a, h.y - d + a * 0.4f)))
                    Fill(up.Get());
                if (const ComPtr<ID2D1PathGeometry> down = Triangle(D2D1::Point2F(h.x, h.y + d + a), D2D1::Point2F(h.x - a, h.y + d - a * 0.4f),
                                                                    D2D1::Point2F(h.x + a, h.y + d - a * 0.4f)))
                    Fill(down.Get());
            }
        }
    });
}

void Hud::AdjustRegion(float x0, float y0, float x1, float y1, const std::wstring& label, bool current)
{
    const D2D1_COLOR_F accent(0.45f, 0.85f, 1.0f, current ? 0.95f : 0.6f);
    const float vw = float(renderer_->Width()), vh = float(renderer_->Height());
    D2D1_RECT_F tag{};
    if (!label.empty()) {
        mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        mono_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dwrite_->CreateTextLayout(label.c_str(), UINT32(label.size()), mono_.Get(), vw, 100, &layout))) return;
        DWRITE_TEXT_METRICS m{};
        layout->GetMetrics(&m);
        // Under the lower-left corner (the selection's own label sits over the upper-left one), or above the region.
        const float lx = std::clamp(x0 + 3.0f, 2.0f, std::max(2.0f, vw - m.width - 10));
        const float ly = std::clamp(y1 + m.height + 6 <= vh ? y1 + 4 : y0 - m.height - 5, 2.0f, std::max(2.0f, vh - m.height - 6));
        tag = D2D1::RectF(lx, ly, lx + m.width + 2, ly + m.height + 2);
    }
    Glowing([&] {
        Pen(accent);
        dc_->DrawRectangle(D2D1::RectF(x0 + 0.5f, y0 + 0.5f, x1 - 0.5f, y1 - 0.5f), brush_.Get(), W(current ? 1.5f : 1.0f));
        Text(label, mono_.Get(), tag, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, accent);
    });
}

void Hud::Navigator(const D2D1_RECT_F& map, const D2D1_RECT_F& seen, bool hot)
{
    // Outside what is on screen: darker.
    SetBrush(D2D1::ColorF(0, 0, 0, 0.45f));
    dc_->FillRectangle(D2D1::RectF(map.left, map.top, map.right, seen.top), brush_.Get());
    dc_->FillRectangle(D2D1::RectF(map.left, seen.bottom, map.right, map.bottom), brush_.Get());
    dc_->FillRectangle(D2D1::RectF(map.left, seen.top, seen.left, seen.bottom), brush_.Get());
    dc_->FillRectangle(D2D1::RectF(seen.right, seen.top, map.right, seen.bottom), brush_.Get());
    // The frame: a light line with a dark one outside it, to be seen on any picture.
    const float line = std::max(1.0f, std::round(scale_)), half = line * 0.5f;
    const auto frame = [&](const D2D1_RECT_F& r, float out) {
        dc_->DrawRectangle(D2D1::RectF(r.left - out, r.top - out, r.right + out, r.bottom + out), brush_.Get(), line);
    };
    SetBrush(D2D1::ColorF(0, 0, 0, 0.7f));
    frame(map, line + half);
    SetBrush(D2D1::ColorF(0.62f, 0.65f, 0.70f, 0.95f));
    frame(map, half);
    SetBrush(D2D1::ColorF(0, 0, 0, 0.8f));
    frame(seen, half);
    frame(seen, -line - half);
    SetBrush(hot ? D2D1::ColorF(1.0f, 0.93f, 0.55f, 1.0f) : D2D1::ColorF(1.0f, 0.85f, 0.2f, 1.0f));  // the selection's yellow
    frame(seen, -half);
}

void Hud::StripPicture(const D2D1_RECT_F& box, const Thumb* thumb, int orientation, bool failed, float dim)
{
    ID2D1Bitmap1* bmp = thumb ? ThumbBitmap(*thumb) : nullptr;
    if (bmp) {
        // The thumbnail's pixels to the window's, by three of its corners.
        const double tw = thumb->width, th = thumb->height;
        const bool swaps = OrientationSwaps(orientation);
        const double sx = (box.right - box.left) / (swaps ? th : tw), sy = (box.bottom - box.top) / (swaps ? tw : th);
        double x0, y0, x1, y1, x2, y2;
        ImageToOriented(orientation, tw, th, 0, 0, x0, y0);
        ImageToOriented(orientation, tw, th, 1, 0, x1, y1);
        ImageToOriented(orientation, tw, th, 0, 1, x2, y2);
        dc_->SetTransform(D2D1::Matrix3x2F(float((x1 - x0) * sx), float((y1 - y0) * sy), float((x2 - x0) * sx), float((y2 - y0) * sy),
                                           float(box.left + x0 * sx), float(box.top + y0 * sy)));
        const D2D1_RECT_F all = D2D1::RectF(0, 0, float(tw), float(th));
        dc_->DrawBitmap(bmp, &all, dim_, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
        dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    } else {
        SetBrush(D2D1::ColorF(0.16f, 0.17f, 0.19f, 1.0f));
        dc_->FillRectangle(box, brush_.Get());
        if (failed && std::min(box.right - box.left, box.bottom - box.top) > 24 * scale_) {
            big_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            big_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            SetBrush(D2D1::ColorF(1, 1, 1, 0.45f));
            dc_->DrawText(L"?", 1, big_.Get(), box, brush_.Get());
        }
    }
    if (dim > 0) {
        SetBrush(D2D1::ColorF(0, 0, 0, dim));
        dc_->FillRectangle(box, brush_.Get());
    }
}

void Hud::StripMark(const D2D1_RECT_F& box, const std::wstring& name, bool across, bool current)
{
    const float s = scale_, vw = float(renderer_->Width()), vh = float(renderer_->Height()), line = std::max(1.0f, std::round(s));
    // At the frame's corner, or where that is out of the window at the edge it went out by, along the line; the line itself is
    // seen only with the frame's beginning.
    const float x = across ? box.left : std::max(box.left, 0.0f), y = across ? std::max(box.top, 0.0f) : box.top;
    const float wide = std::min(box.right, vw) - std::max(x, 0.0f), high = std::min(box.bottom, vh) - std::max(y, 0.0f);
    if ((across ? box.left < -line || box.right - box.left < 4 * s : box.top < -line || box.bottom - box.top < 4 * s) || wide <= 0 || high <= 0) return;
    const float textH = 15 * s, pad = 5 * s;
    const bool text = !name.empty() && (across ? box.right - box.left > 46 * s && high > 2 * textH : box.bottom - box.top > 2.6f * textH && wide > 46 * s);
    float width = 0;
    IDWriteTextLayout* layout = nullptr;
    if (text) {
        if (markTexts_.size() > 500) markTexts_.clear();
        MarkText& t = markTexts_[name];
        if (!t.layout) {
            small_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            small_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            DWRITE_TEXT_METRICS m{};
            if (SUCCEEDED(dwrite_->CreateTextLayout(name.c_str(), UINT32(name.size()), small_.Get(), 4096, textH + 2 * s, &t.layout)) &&
                SUCCEEDED(t.layout->GetMetrics(&m)))
                t.width = m.widthIncludingTrailingWhitespace;
        }
        layout = t.layout.Get();
        width = std::min(std::ceil(t.width) + 2, std::min(wide, vw) - 2 * pad);
        if (layout && layout->GetMaxWidth() != width) layout->SetMaxWidth(width);  // (cut short with "..." in a narrow frame)
    }
    const float a = current ? 0.95f : 0.62f;
    const float length = across ? std::min(high, text ? textH + 2 * pad : 14 * s) : std::min(wide, text ? std::max(width + 2 * pad, 44 * s) : 30 * s);
    const auto bar = [&](float from, float to, const D2D1_COLOR_F& c) {  // `from` to `to` px into the frame, along its edge
        SetBrush(c);
        dc_->FillRectangle(across ? D2D1::RectF(x + from, y, x + to, y + length) : D2D1::RectF(x, y + from, x + length, y + to), brush_.Get());
    };
    const D2D1_POINT_2F at = D2D1::Point2F(x + pad, y + (across ? 0 : line) + s);
    if (layout) {
        // A dark glow round the letters, close and dense to far and faint, under the line: it has to hold white letters on a
        // comic page's white margin too, where the halo of the measure tools' numbers (Text) is too thin.
        constexpr struct { float r, alpha, turn; } kRings[] = {{1.0f, 0.38f, 0.0f}, {2.2f, 0.18f, 0.3927f}, {3.6f, 0.09f, 0.0f}};
        for (const auto& ring : kRings) {
            SetBrush(D2D1::ColorF(0, 0, 0, ring.alpha * (current ? 1.0f : 0.9f)));
            for (int i = 0; i < 8; ++i) {
                const float turn = ring.turn + float(i) * 0.7854f;
                dc_->DrawTextLayout(D2D1::Point2F(at.x + ring.r * s * std::cos(turn), at.y + ring.r * s * std::sin(turn)), layout, brush_.Get());
            }
        }
    }
    bar(line, 2 * line, D2D1::ColorF(0, 0, 0, 0.45f * a));
    bar(-line, 0, D2D1::ColorF(0, 0, 0, 0.45f * a));
    bar(0, line, D2D1::ColorF(1, 1, 1, a));
    if (!layout) return;
    SetBrush(D2D1::ColorF(1, 1, 1, current ? 0.97f : 0.82f));
    dc_->DrawTextLayout(at, layout, brush_.Get());
}

void Hud::TitleStrip(const TitleStripView& v)
{
    SetBrush(D2D1::ColorF(0.04f, 0.045f, 0.055f, 0.86f));
    dc_->FillRectangle(v.bar, brush_.Get());
    const float left = v.bar.left + 12 * scale_, right = v.buttons[0].left - 8 * scale_, high = v.bar.bottom - v.bar.top;
    if (right > left) {
        ui_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        ui_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        ComPtr<IDWriteTextLayout> layout;
        if (SUCCEEDED(dwrite_->CreateTextLayout(v.title.c_str(), UINT32(v.title.size()), ui_.Get(), right - left, high, &layout))) {
            layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            ComPtr<IDWriteInlineObject> dots;
            const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            if (SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(ui_.Get(), &dots))) layout->SetTrimming(&trim, dots.Get());
            SetBrush(D2D1::ColorF(0.9f, 0.92f, 0.95f, 1.0f));
            dc_->DrawTextLayout(D2D1::Point2F(left, v.bar.top), layout.Get(), brush_.Get());
        }
        ui_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }
    const float line = std::max(1.0f, std::round(scale_));
    for (int i = 0; i < 3; ++i) {
        const D2D1_RECT_F& b = v.buttons[i];
        if (i == v.hot) {
            const float held = v.down ? 0.7f : 1.0f;
            SetBrush(i == 2 ? D2D1::ColorF(0.77f, 0.17f, 0.11f, held) : D2D1::ColorF(1, 1, 1, 0.16f * held));  // (Windows' red)
            dc_->FillRectangle(b, brush_.Get());
        }
        SetBrush(D2D1::ColorF(0.95f, 0.96f, 0.98f, 1.0f));
        // Lines a pixel wide on whole pixels, 10 px across as Windows' own.
        const float side = std::round(10 * scale_), x = std::round((b.left + b.right - side) * 0.5f) + line * 0.5f,
                    y = std::round((b.top + b.bottom - side) * 0.5f) + line * 0.5f, end = side - line;
        if (i == 0) {
            const float mid = y + std::round(end * 0.5f);
            dc_->DrawLine(D2D1::Point2F(x, mid), D2D1::Point2F(x + end, mid), brush_.Get(), line);
        } else if (i == 1 && !v.maximized) {
            dc_->DrawRectangle(D2D1::RectF(x, y, x + end, y + end), brush_.Get(), line);
        } else if (i == 1) {
            const float back = std::round(2 * scale_);
            dc_->DrawRectangle(D2D1::RectF(x, y + back, x + end - back, y + end), brush_.Get(), line);
            dc_->DrawLine(D2D1::Point2F(x + back, y), D2D1::Point2F(x + end + line * 0.5f, y), brush_.Get(), line);
            dc_->DrawLine(D2D1::Point2F(x + end, y), D2D1::Point2F(x + end, y + end - back), brush_.Get(), line);
        } else {
            dc_->DrawLine(D2D1::Point2F(x, y), D2D1::Point2F(x + end, y + end), brush_.Get(), line);
            dc_->DrawLine(D2D1::Point2F(x + end, y), D2D1::Point2F(x, y + end), brush_.Get(), line);
        }
    }
}

void Hud::Selection(float x0, float y0, float x1, float y1, const std::wstring& label)
{
    const float vw = float(renderer_->Width()), vh = float(renderer_->Height());
    // Dim outside the selection.
    SetBrush(D2D1::ColorF(0, 0, 0, 0.35f));
    dc_->FillRectangle(D2D1::RectF(0, 0, vw, std::max(0.0f, y0)), brush_.Get());
    dc_->FillRectangle(D2D1::RectF(0, std::min(vh, y1), vw, vh), brush_.Get());
    dc_->FillRectangle(D2D1::RectF(0, y0, std::max(0.0f, x0), y1), brush_.Get());
    dc_->FillRectangle(D2D1::RectF(std::min(vw, x1), y0, vw, y1), brush_.Get());
    const D2D1_RECT_F r = D2D1::RectF(x0 + 0.5f, y0 + 0.5f, x1 - 0.5f, y1 - 0.5f);
    SetBrush(D2D1::ColorF(0, 0, 0, 0.9f));
    dc_->DrawRectangle(r, brush_.Get(), 1.0f);
    SetBrush(D2D1::ColorF(1.0f, 0.85f, 0.2f, 1.0f));
    dc_->DrawRectangle(r, brush_.Get(), 1.0f, dash_.Get());
    if (!label.empty()) {
        ComPtr<IDWriteTextLayout> layout;
        mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        mono_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        if (SUCCEEDED(dwrite_->CreateTextLayout(label.c_str(), UINT32(label.size()), mono_.Get(), vw, 100, &layout))) {
            DWRITE_TEXT_METRICS m{};
            layout->GetMetrics(&m);
            float lx = std::clamp(x0, 2.0f, std::max(2.0f, vw - m.width - 8));
            float ly = y0 - m.height - 6 * scale_;
            if (ly < 2) ly = std::min(vh - m.height - 4, y1 + 4 * scale_);
            SetBrush(D2D1::ColorF(0.05f, 0.05f, 0.05f, 0.85f));
            dc_->FillRectangle(D2D1::RectF(lx - 4, ly - 2, lx + m.width + 4, ly + m.height + 2), brush_.Get());
            SetBrush(D2D1::ColorF(1.0f, 0.85f, 0.2f, 1.0f));
            dc_->DrawTextLayout(D2D1::Point2F(lx, ly), layout.Get(), brush_.Get());
        }
    }
}

namespace {
// Fully saturated hue deg (0 red, 120 green, 240 blue): the colours of the hue ring and of its letters.
void HueRgb(float deg, float rgb[3])
{
    const float h = std::fmod(std::fmod(deg, 360.0f) + 360.0f, 360.0f) / 60.0f;
    const float x = 1.0f - std::fabs(std::fmod(h, 2.0f) - 1.0f);
    const int k = int(h) % 6;
    const float table[6][3] = {{1, x, 0}, {x, 1, 0}, {0, 1, x}, {0, x, 1}, {x, 0, 1}, {1, 0, x}};
    std::copy(table[k], table[k] + 3, rgb);
}

D2D1_POINT_2F Around(float cx, float cy, float r, float deg)  // deg clockwise from the top
{
    const float a = deg * 3.14159265f / 180.0f;
    return D2D1::Point2F(cx + r * std::sin(a), cy - r * std::cos(a));
}
}  // namespace

// The icons are white, as the glyphs of a menu: colour only where it is what the tool is about (the colour tool's
// hue ring), and that inside a white circle, so it keeps the look of the others.
void Hud::Icon(int i, const D2D1_RECT_F& box, float alpha, int state)
{
    const float s = scale_;
    const float cx = (box.left + box.right) * 0.5f, cy = (box.top + box.bottom) * 0.5f, r = (box.right - box.left) * 0.34f;
    const D2D1_COLOR_F ink(1, 1, 1, alpha);
    switch (i) {
    case 0:  // brightness / contrast: a sun
        Pen(ink);
        Disc(D2D1::Point2F(cx, cy), r * 0.42f, r * 0.42f);
        for (int k = 0; k < 8; ++k) Line(Around(cx, cy, r * 0.64f, 45.0f * k), Around(cx, cy, r * 1.0f, 45.0f * k), 2.0f * s);
        break;
    case 1: {  // the tone levels: a white ball lit from the upper left, its dark side and its shadow on the ground
        const float R = r * 0.66f;
        const D2D1_POINT_2F c = D2D1::Point2F(cx - r * 0.1f, cy - r * 0.22f);
        Pen(D2D1::ColorF(0.62f, 0.63f, 0.66f, alpha * 0.9f));
        Disc(D2D1::Point2F(cx + r * 0.25f, cy + r * 0.8f), r * 0.75f, r * 0.16f);
        Pen(ink);
        Disc(c, R, R);
        if (!glow_) {  // the dark side: the ball less a ball moved towards the light
            ComPtr<ID2D1EllipseGeometry> ball, lit;
            ComPtr<ID2D1PathGeometry> side;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(factory_->CreateEllipseGeometry(D2D1::Ellipse(c, R, R), &ball)) &&
                SUCCEEDED(factory_->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(c.x - R * 0.42f, c.y - R * 0.42f), R * 1.05f, R * 1.05f), &lit)) &&
                SUCCEEDED(factory_->CreatePathGeometry(&side)) && SUCCEEDED(side->Open(&sink)) &&
                SUCCEEDED(ball->CombineWithGeometry(lit.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get())) && SUCCEEDED(sink->Close())) {
                SetBrush(D2D1::ColorF(0.3f, 0.31f, 0.34f, alpha));
                dc_->FillGeometry(side.Get(), brush_.Get());
            }
        }
        break;
    }
    case 2:  // R G B, hue and saturation: a ring of the hues in a circle
        Pen(ink);
        Ring(D2D1::Ellipse(D2D1::Point2F(cx, cy), r * 0.98f, r * 0.98f), 1.6f * s);
        if (glow_) {
            Ring(D2D1::Ellipse(D2D1::Point2F(cx, cy), r * 0.6f, r * 0.6f), 3.4f * s);
            break;
        }
        for (int k = 0; k < 24; ++k) {
            float c[3];
            HueRgb(15.0f * k, c);
            SetBrush(D2D1::ColorF(c[0], c[1], c[2], alpha));
            dc_->DrawLine(Around(cx, cy, r * 0.6f, 15.0f * k - 8.0f), Around(cx, cy, r * 0.6f, 15.0f * k + 8.0f), brush_.Get(), 3.4f * s);
        }
        break;
    case 4:    // horizontal profile: a jagged graph over the line it is of
    case 5: {  // vertical profile: the same, standing
        const bool up = i == 5;
        const auto at = [&](float u, float w) {  // u along the line (-1..1), w across it (-1 top / left .. 1)
            return up ? D2D1::Point2F(cx + w * r, cy + u * r) : D2D1::Point2F(cx + u * r, cy + w * r);
        };
        Pen(D2D1::ColorF(1, 1, 1, alpha * 0.7f));
        Line(at(-1.05f, 0.72f), at(1.05f, 0.72f), 1.6f * s);
        static const float kGraph[7][2] = {{-1, 0.25f}, {-0.62f, -0.05f}, {-0.3f, 0.3f}, {0, -0.75f}, {0.3f, 0.12f}, {0.62f, -0.28f}, {1, 0.18f}};
        std::vector<D2D1_POINT_2F> pts;
        for (const auto& g : kGraph) pts.push_back(at(g[0], g[1]));
        Pen(ink);
        Polyline(pts, 2.0f * s);
        break;
    }
    case 6: {  // region statistics: histogram bars in a dashed frame
        Pen(D2D1::ColorF(1, 1, 1, alpha * 0.7f));
        dc_->DrawRectangle(D2D1::RectF(cx - r, cy - r, cx + r, cy + r), brush_.Get(), W(1.3f * s), glow_ ? nullptr : dash_.Get());
        static const float kBars[4] = {0.35f, 0.9f, 0.6f, 0.25f};
        const float bw = r * 0.34f, base = cy + r * 0.72f;
        Pen(ink);
        for (int k = 0; k < 4; ++k) {
            const float x0 = cx - r * 0.72f + float(k) * (bw + r * 0.08f), top = base - kBars[k] * r * 1.35f;
            const float e = glow_ ? kGlowWidth * s : 0.0f;
            dc_->FillRectangle(D2D1::RectF(x0 - e, top - e, x0 + bw + e, base + e), brush_.Get());
        }
        break;
    }
    case 7: {  // point tags: a tag, its point to the upper left and a hole by it
        // Along the tag u (-1 the point .. 1 its end), across it v; turned 45 degrees and moved so that it is centred.
        const float k = r * 0.98f, shift = 0.205f * k;
        const auto at = [&](float u, float v) {
            const float d = 0.70710678f;
            return D2D1::Point2F(cx - shift + k * d * (u - v), cy - shift + k * d * (u + v));
        };
        const D2D1_POINT_2F outline[5] = {at(-1, 0), at(-0.42f, -0.58f), at(1, -0.58f), at(1, 0.58f), at(-0.42f, 0.58f)};
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(factory_->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) break;
        sink->BeginFigure(outline[0], D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddLines(outline + 1, 4);
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (FAILED(sink->Close())) break;
        Pen(ink);
        dc_->DrawGeometry(path.Get(), brush_.Get(), W(2.0f * s), round_.Get());
        Disc(at(-0.36f, 0), k * 0.17f, k * 0.17f);
        break;
    }
    case 8: {  // rotate: a picture (a frame, the sun, hills) and a clockwise arrow round its corner, all turned by state quarters
        D2D1_MATRIX_3X2_F keep;
        dc_->GetTransform(&keep);
        dc_->SetTransform(D2D1::Matrix3x2F::Rotation(90.0f * float(state & 3), D2D1::Point2F(cx, cy)) * keep);
        const auto put = [&](float x, float y) {  // x right, y down, -1..1; left of the arrow, a little lower
            return D2D1::Point2F(cx - r * 0.12f + x * r * 0.92f, cy + r * 0.12f + y * r * 0.92f);
        };
        Pen(ink);
        dc_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(put(-0.8f, 0).x, put(0, -0.6f).y, put(0.8f, 0).x, put(0, 0.6f).y), 1.5f * s, 1.5f * s),
                                  brush_.Get(), W(1.6f * s));
        Disc(put(-0.4f, -0.22f), r * 0.13f, r * 0.13f);
        const float hills[5][2] = {{-0.62f, 0.42f}, {-0.2f, -0.02f}, {0.08f, 0.24f}, {0.32f, 0.04f}, {0.62f, 0.42f}};
        std::vector<D2D1_POINT_2F> pts;
        for (const auto& h : hills) pts.push_back(put(h[0], h[1]));
        Polyline(pts, 1.6f * s);
        // The arrow: a quarter of a circle at the upper right, outside the picture's corners.
        const float R = r * 1.12f, from = 16.0f, to = 66.0f;
        ComPtr<ID2D1PathGeometry> arc;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(factory_->CreatePathGeometry(&arc)) && SUCCEEDED(arc->Open(&sink))) {
            sink->BeginFigure(Around(cx, cy, R, from), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddArc(D2D1::ArcSegment(Around(cx, cy, R, to), D2D1::SizeF(R, R), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            if (SUCCEEDED(sink->Close())) dc_->DrawGeometry(arc.Get(), brush_.Get(), W(1.6f * s), round_.Get());
        }
        const float turn = to * 3.14159265f / 180.0f;
        const D2D1_POINT_2F end = Around(cx, cy, R, to);
        const float tx = std::cos(turn), ty = std::sin(turn), nx = std::sin(turn), ny = -std::cos(turn);  // along, outwards
        const float h = r * 0.34f, w = r * 0.26f;
        if (const ComPtr<ID2D1PathGeometry> head = Triangle(D2D1::Point2F(end.x + tx * h, end.y + ty * h),
                                                            D2D1::Point2F(end.x + nx * w, end.y + ny * w),
                                                            D2D1::Point2F(end.x - nx * w, end.y - ny * w)))
            Fill(head.Get());
        dc_->SetTransform(keep);
        break;
    }
    case 9: {  // flip: a solid triangle and its outline mirrored across an upright dashed line, the solid one at the
               // left; state 1, flipped horizontally: on the right; 2, flipped vertically: lying, the solid one below
        const bool down = state == 2;
        const float side = state ? -1.0f : 1.0f;
        const auto at = [&](float u, float w) {
            u *= side;
            return down ? D2D1::Point2F(cx + w * r, cy + u * r) : D2D1::Point2F(cx + u * r, cy + w * r);
        };
        Pen(ink);
        if (const ComPtr<ID2D1PathGeometry> t = Triangle(at(-0.2f, -0.78f), at(-0.2f, 0.78f), at(-0.98f, 0.78f))) Fill(t.Get());
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(factory_->CreatePathGeometry(&path)) && SUCCEEDED(path->Open(&sink))) {
            sink->BeginFigure(at(0.2f, -0.78f), D2D1_FIGURE_BEGIN_HOLLOW);
            const D2D1_POINT_2F rest[2] = {at(0.2f, 0.78f), at(0.98f, 0.78f)};
            sink->AddLines(rest, 2);
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            if (SUCCEEDED(sink->Close())) dc_->DrawGeometry(path.Get(), brush_.Get(), W(1.6f * s), round_.Get());
        }
        Pen(D2D1::ColorF(1, 1, 1, alpha * 0.7f));
        Line(at(0, -1.05f), at(0, 1.05f), 1.3f * s, dash_.Get());
        break;
    }
    default: {  // curves: an S in a rounded square, as the colour tool's ring is in a circle, the tones under it shaded
        const float k = r * 0.9f;  // the square's half
        Pen(ink);
        dc_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - k, cy - k, cx + k, cy + k), r * 0.26f, r * 0.26f), brush_.Get(), W(1.6f * s));
        // u right, v up, 0..1 inside the square; the S a smoothstep, flat at both ends, a little in from the sides.
        const auto at = [&](float u, float v) { return D2D1::Point2F(cx - k + 2 * k * u, cy + k - 2 * k * v); };
        const float in = 0.12f;
        std::vector<D2D1_POINT_2F> pts;
        for (int j = 0; j <= 32; ++j) {
            const float t = j / 32.0f;
            pts.push_back(at(in + (1 - 2 * in) * t, 0.16f + 0.68f * t * t * (3 - 2 * t)));
        }
        ComPtr<ID2D1PathGeometry> curve, under;
        ComPtr<ID2D1GeometrySink> sink;
        if (!glow_ && SUCCEEDED(factory_->CreatePathGeometry(&under)) && SUCCEEDED(under->Open(&sink))) {
            sink->BeginFigure(at(in, 0.06f), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLines(pts.data(), UINT32(pts.size()));
            sink->AddLine(at(1 - in, 0.06f));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            if (SUCCEEDED(sink->Close())) {
                SetBrush(D2D1::ColorF(0.62f, 0.63f, 0.66f, alpha * 0.35f));
                dc_->FillGeometry(under.Get(), brush_.Get());
            }
        }
        if (FAILED(factory_->CreatePathGeometry(&curve)) || FAILED(curve->Open(&sink))) break;
        sink->BeginFigure(pts[0], D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddLines(pts.data() + 1, UINT32(pts.size() - 1));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        if (FAILED(sink->Close())) break;
        Pen(ink);
        dc_->DrawGeometry(curve.Get(), brush_.Get(), W(2.4f * s), round_.Get());
        break;
    }
    }
}

void Hud::ToolBar(const ToolBarView& v)
{
    const float s = scale_;
    Glowing([&] {
        for (int i = 0; i < kIcons; ++i) {
            const D2D1_RECT_F& b = v.icons[i];
            const float keep = dim_;
            dim_ *= v.dim[i] ? 0.35f : 1.0f;
            const bool lit = v.open[i] || i == v.hot;
            if (lit) {  // the open tool: a thin frame round its icon; the one under the cursor: a fainter one
                Pen(D2D1::ColorF(1, 1, 1, v.open[i] ? 1.0f : 0.5f));
                dc_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b.left + 1.0f, b.top + 1.0f, b.right - 1.0f, b.bottom - 1.0f), 6 * s, 6 * s),
                    brush_.Get(), W(1.5f * s));
            }
            Icon(i, b, lit ? 1.0f : 0.92f, i == 8 ? v.quarter : i == 9 ? (v.flipH ? 1 : v.flipV ? 2 : 0) : 0);
            dim_ = keep;
        }
        if (v.hot >= 0 && v.hot < kIcons && !v.tip.empty()) {  // the label, beside the icon on the window's side
            const D2D1_RECT_F& b = v.icons[v.hot];
            const float cx = (b.left + b.right) * 0.5f, cy = (b.top + b.bottom) * 0.5f, h = 20 * s;
            if (v.edge == 0) {  // the left edge: right of the bar
                const float left = v.bar.right + 6 * s, vw = float(renderer_->Width());
                Text(v.tip, ui_.Get(), D2D1::RectF(left, cy - h * 0.5f, std::max(vw, left + 600 * s), cy + h * 0.5f), DWRITE_TEXT_ALIGNMENT_LEADING,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, D2D1::ColorF(1, 1, 1, 1));
            } else if (v.edge >= 2) {  // the top or bottom edge: under (over) the bar, kept inside the window
                const float tw = TextSize(v.tip, ui_.Get()).width + 8 * s, vw = float(renderer_->Width());
                const float left = std::clamp(cx - tw * 0.5f, 4 * s, std::max(4 * s, vw - 4 * s - tw));
                const float top = v.edge == 2 ? v.bar.bottom + 4 * s : v.bar.top - 4 * s - h;
                Text(v.tip, ui_.Get(), D2D1::RectF(left, top, left + tw, top + h), DWRITE_TEXT_ALIGNMENT_CENTER,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, D2D1::ColorF(1, 1, 1, 1));
            } else {  // the right edge: left of the bar
                const float right = v.bar.left - 6 * s;
                Text(v.tip, ui_.Get(), D2D1::RectF(std::min(0.0f, right - 600 * s), cy - h * 0.5f, right, cy + h * 0.5f), DWRITE_TEXT_ALIGNMENT_TRAILING,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, D2D1::ColorF(1, 1, 1, 1));
            }
        }
    });
}

ComPtr<ID2D1PathGeometry> Hud::Triangle(D2D1_POINT_2F a, D2D1_POINT_2F b, D2D1_POINT_2F c)
{
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(factory_->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return nullptr;
    sink->BeginFigure(a, D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(b);
    sink->AddLine(c);
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return nullptr;
    return path;
}

D2D1_RECT_F Hud::TagMarker(float x, float y, const std::wstring& name, const std::wstring& label, int state, bool faint, const D2D1_RECT_F* avoid, bool ofCamera)
{
    const float s = scale_, a = faint ? 0.8f : 1.0f;
    const D2D1_COLOR_F c = state == 2 ? D2D1::ColorF(1.0f, 0.9f, 0.3f, a) : state == 1 ? D2D1::ColorF(1, 1, 1, a) : ofCamera ? D2D1::ColorF(0.35f, 1.0f, 0.4f, a) : D2D1::ColorF(1.0f, 0.66f, 0.1f, a);
    const std::wstring text = name + (label.empty() ? L"" : L"  " + label);
    const float vw = float(renderer_->Width());
    const float tailH = (state == 2 ? 10 : 8) * s, half = (state == 2 ? 6 : 5) * s, gap = 1 * s, space = 1 * s, edge = 3 * s;
    const D2D1_SIZE_F size = TextSize(text, uiTrim_.Get());
    const float textW = std::min(size.width, 280 * s) + 2 * s, textH = std::ceil(size.height);
    // The text above the spot; below it when there is no room above.
    const bool up = y - gap - tailH - space - textH < 0;
    const D2D1_POINT_2F tip = D2D1::Point2F(x, up ? y + gap : y - gap);
    const float baseY = up ? tip.y + tailH : tip.y - tailH;
    const float top = up ? baseY + space : baseY - space - textH;
    // Centred on the spot, moved into the window, and left of the panel when it would run into it.
    float left = x - textW / 2;
    float limit = vw - edge;
    if (avoid && x < avoid->left && top < avoid->bottom && top + textH > avoid->top) limit = std::min(limit, avoid->left - edge);
    left = std::max(edge, std::min(left, limit - textW));
    const D2D1_RECT_F box = D2D1::RectF(left, top, left + textW, top + textH);
    const ComPtr<ID2D1PathGeometry> triangle = Triangle(D2D1::Point2F(x - half, baseY), tip, D2D1::Point2F(x + half, baseY));
    Glowing([&] {
        Pen(c);
        if (triangle) Fill(triangle.Get());
        Text(text, uiTrim_.Get(), box, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, c);
    });
    return D2D1::RectF(std::min(box.left, x - half), std::min(box.top, tip.y), std::max(box.right, x + half), std::max(box.bottom, tip.y));
}

D2D1_RECT_F Hud::TagFrame(const float r[4], const std::wstring& name, const std::wstring& label, int state, bool faint,
                          const D2D1_RECT_F* avoid, bool handles, bool ofOthers)
{
    const float s = scale_, a = faint ? 0.8f : 1.0f, vw = float(renderer_->Width()), vh = float(renderer_->Height());
    const D2D1_COLOR_F c = state == 2 ? D2D1::ColorF(1.0f, 0.9f, 0.3f, a) : state == 1 ? D2D1::ColorF(1, 1, 1, a)
                           : ofOthers ? D2D1::ColorF(0.5f, 0.8f, 1.0f, a) : D2D1::ColorF(1.0f, 0.66f, 0.1f, a);
    // (Sides far outside the window are put just outside it.)
    const float x0 = std::max(r[0], -20 * s), y0 = std::max(r[1], -20 * s), x1 = std::min(r[2], vw + 20 * s), y1 = std::min(r[3], vh + 20 * s);
    const float line = 1.5f * s, half = line / 2, gap = 2 * s, edge = 3 * s;
    const std::wstring text = name + (label.empty() ? L"" : L"  " + label);
    const D2D1_SIZE_F size = TextSize(text, uiTrim_.Get());
    const float textW = std::min(size.width, 280 * s) + 2 * s, textH = std::ceil(size.height);
    // The text above the frame; inside its top when there is no room there. None when the window is all inside it.
    float top = y0 - gap - textH;
    if (top < 0) top = std::max(y0, 0.0f) + gap;
    float limit = vw - edge;
    if (avoid && x0 < avoid->left && top < avoid->bottom && top + textH > avoid->top) limit = std::min(limit, avoid->left - edge);
    const float left = std::max(edge, std::min(x0 - half, limit - textW));
    const bool named = r[0] > 0 || r[1] > 0 || r[2] < vw || r[3] < vh;
    const D2D1_RECT_F box = named ? D2D1::RectF(left, top, left + textW, top + textH) : D2D1::RectF(0, 0, 0, 0);
    Glowing([&] {
        Pen(c);
        Line(D2D1::Point2F(x0 - half, y0), D2D1::Point2F(x1 + half, y0), line);
        Line(D2D1::Point2F(x0 - half, y1), D2D1::Point2F(x1 + half, y1), line);
        Line(D2D1::Point2F(x0, y0), D2D1::Point2F(x0, y1), line);
        Line(D2D1::Point2F(x1, y0), D2D1::Point2F(x1, y1), line);
        if (handles && x1 - x0 >= 20 * s && y1 - y0 >= 20 * s)
            for (int i = 0; i < 4; ++i) {
                const float x = i & 1 ? x1 : x0, y = i & 2 ? y1 : y0;
                Line(D2D1::Point2F(x - 3 * s, y), D2D1::Point2F(x + 3 * s, y), 6 * s);
            }
        if (named) Text(text, uiTrim_.Get(), box, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, c);
    });
    return box;
}

void Hud::FocusFrame(float x0, float y0, float x1, float y1, bool sharp, int state)
{
    const float s = scale_, arm = std::clamp(std::min(x1 - x0, y1 - y0) * 0.3f, 4 * s, 16 * s);
    Glowing([&] {
        Pen(state == 2 ? D2D1::ColorF(1.0f, 0.9f, 0.3f, 1) : state == 1 ? D2D1::ColorF(1, 1, 1, 1)
            : sharp ? D2D1::ColorF(0.35f, 1.0f, 0.4f, 0.95f) : D2D1::ColorF(1, 1, 1, 0.7f));
        for (int i = 0; i < 4; ++i) {  // an L at each corner
            const float x = i & 1 ? x1 : x0, y = i & 2 ? y1 : y0, dx = i & 1 ? -arm : arm, dy = i & 2 ? -arm : arm;
            const float half = 0.75f * s * (dx < 0 ? -1.0f : 1.0f);  // the first line begins at the second's outer side
            Line(D2D1::Point2F(x - half, y), D2D1::Point2F(x + dx, y), 1.5f * s);
            Line(D2D1::Point2F(x, y), D2D1::Point2F(x, y + dy), 1.5f * s);
        }
    });
}

void Hud::TagList(const TagListView& v)
{
    const float s = scale_;
    ToolPanel(v.box, v.title);
    const float left = v.box.left + 10 * s, right = v.box.right - 10 * s;
    // The position column, when the labels keep room enough beside it (a narrow panel: the labels alone).
    const float whereW = 104 * s;
    const bool where = right - whereW - 4 * s - (left + 28 * s) >= 90 * s;
    const float labelRight = where ? right - whereW - 4 * s : right;
    Glowing([&] {
        const int count = int(v.labels.size());
        for (int i = v.first; i < count; ++i) {
            const float top = v.listTop + float(i - v.first) * v.rowH;
            if (top + v.rowH > v.hintTop) break;
            const bool selected = i == v.selected, hot = i == v.hot;
            if ((selected || hot) && !glow_) {
                SetBrush(D2D1::ColorF(1, 1, 1, selected ? 0.16f : 0.08f));
                dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(left - 4 * s, top, right + 4 * s, top + v.rowH), 4 * s, 4 * s), brush_.Get());
            }
            const D2D1_COLOR_F ink = selected ? D2D1::ColorF(1.0f, 0.9f, 0.3f, 1) : D2D1::ColorF(1, 1, 1, 0.95f);
            const D2D1_COLOR_F faint(1, 1, 1, 0.55f);
            Text(v.names[size_t(i)], mono_.Get(), D2D1::RectF(left, top, left + 26 * s, top + v.rowH), DWRITE_TEXT_ALIGNMENT_LEADING,
                 DWRITE_PARAGRAPH_ALIGNMENT_CENTER, ink);
            const std::wstring& label = v.labels[size_t(i)];
            Text(label.empty() ? L"(no label)" : label, uiTrim_.Get(), D2D1::RectF(left + 28 * s, top, labelRight, top + v.rowH),
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, label.empty() ? faint : ink);
            if (where)
                Text(v.where[size_t(i)], mono_.Get(), D2D1::RectF(right - whereW, top, right, top + v.rowH), DWRITE_TEXT_ALIGNMENT_TRAILING,
                     DWRITE_PARAGRAPH_ALIGNMENT_CENTER, faint);
        }
        if (v.first > 0 || (count > v.first && v.listTop + float(count - v.first) * v.rowH > v.hintTop)) {
            const int shown = std::max(1, int((v.hintTop - v.listTop) / v.rowH));
            Text(std::to_wstring(v.first + 1) + L"\u2013" + std::to_wstring(std::min(count, v.first + shown)) + L" of " + std::to_wstring(count),
                 ui_.Get(), D2D1::RectF(left, v.box.top, right, v.box.top + 24 * s), DWRITE_TEXT_ALIGNMENT_TRAILING,
                 DWRITE_PARAGRAPH_ALIGNMENT_CENTER, D2D1::ColorF(1, 1, 1, 0.55f));
        }
        if (count == 0)
            Text(L"No tags yet: click a spot of the image", ui_.Get(), D2D1::RectF(left, v.listTop, right, v.listTop + v.rowH),
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, D2D1::ColorF(1, 1, 1, 0.7f));
        Text(v.hint, ui_.Get(), D2D1::RectF(left, v.hintTop, right, v.box.bottom), DWRITE_TEXT_ALIGNMENT_LEADING,
             DWRITE_PARAGRAPH_ALIGNMENT_FAR, D2D1::ColorF(1, 1, 1, 0.6f));
    });
}

float Hud::ToolPanel(const D2D1_RECT_F& box, const std::wstring& title)
{
    const float s = scale_, left = box.left + 10 * s, right = box.right - 10 * s;
    Glowing([&] {
        Text(title, ui_.Get(), D2D1::RectF(left, box.top, right, box.top + 24 * s), DWRITE_TEXT_ALIGNMENT_LEADING,
             DWRITE_PARAGRAPH_ALIGNMENT_CENTER, D2D1::ColorF(1, 1, 1, 1));
    });
    ComPtr<IDWriteTextLayout> layout;
    DWRITE_TEXT_METRICS m{};
    if (FAILED(dwrite_->CreateTextLayout(title.c_str(), UINT32(title.size()), ui_.Get(), std::max(right - left, 1.0f), 24 * s, &layout)) ||
        FAILED(layout->GetMetrics(&m)))
        return right;
    return std::min(right, left + m.widthIncludingTrailingWhitespace);
}

void Hud::Faded(const D2D1_COLOR_F& c, float width, const std::function<void(float)>& draw)
{
    if (glow_) return;
    SoftGlow(width, 1.3f, draw);
    SetBrush(c);
    draw(width);
}

void Hud::SoftGlow(float width, float alpha, const std::function<void(float)>& draw)
{
    static const float kLayers[][2] = {{2.5f, 0.24f}, {5.5f, 0.15f}, {9.5f, 0.10f}, {15.0f, 0.06f}};  // px more at 100%, alpha
    for (const auto& l : kLayers) {
        SetBrush(D2D1::ColorF(0, 0, 0, l[1] * alpha));
        draw(width + l[0] * scale_);
    }
}

// Along a slider's line: what the picture turns into there. The balance from the colour's opposite through gray, the hue
// what red becomes, the saturation from gray to the colours in full, the temperature from blue to orange.
ComPtr<ID2D1LinearGradientBrush> Hud::SliderBrush(SliderInk ink, float left, float right, float alpha)
{
    static const float kInk[6][3] = {{1.0f, 0.30f, 0.28f}, {0.32f, 0.90f, 0.38f}, {0.36f, 0.55f, 1.0f},
                                     {0.25f, 0.85f, 0.92f}, {0.95f, 0.38f, 0.90f}, {0.98f, 0.86f, 0.25f}};
    static const float kWarm[3] = {1.0f, 0.62f, 0.20f};
    constexpr int kStops = 13;
    D2D1_GRADIENT_STOP stops[kStops];
    for (int i = 0; i < kStops; ++i) {
        const float t = float(i) / float(kStops - 1);
        float c[3];
        if (ink == SliderInk::Hue) {
            HueRgb(360.0f * t - 180.0f, c);
        } else if (ink == SliderInk::Saturation) {
            HueRgb(330.0f * t - 30.0f, c);
            for (float& x : c) x = 0.72f + (x - 0.72f) * t;
        } else {
            const int k = int(ink) - int(SliderInk::Red);
            const float* end = ink == SliderInk::Temperature ? (t < 0.5f ? kInk[2] : kWarm) : kInk[t < 0.5f ? (k + 3) % 6 : k];
            for (int j = 0; j < 3; ++j) c[j] = 0.86f + (end[j] - 0.86f) * std::fabs(2.0f * t - 1.0f);
        }
        stops[i] = {t, Shade(D2D1::ColorF(c[0], c[1], c[2], alpha))};
    }
    ComPtr<ID2D1GradientStopCollection> ramp;
    ComPtr<ID2D1LinearGradientBrush> brush;
    if (SUCCEEDED(dc_->CreateGradientStopCollection(stops, kStops, &ramp)))
        dc_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({left, 0}, {right, 0}), ramp.Get(), &brush);
    return brush;
}

void Hud::Sliders(const SlidersView& v)
{
    const float s = scale_, mid = (v.trackLeft + v.trackRight) * 0.5f, half = (v.trackRight - v.trackLeft) * 0.5f;
    // Text on the same soft dark glow as the lines: it lies along the text's middle, as long as the text is.
    const auto text = [&](const std::wstring& t, IDWriteTextFormat* fmt, const D2D1_RECT_F& r, DWRITE_TEXT_ALIGNMENT align, float alpha) {
        const float w = std::min(TextSize(t, fmt).width, r.right - r.left), end = 3.0f * s, y = (r.top + r.bottom) * 0.5f + 0.5f * s;
        const float left = align == DWRITE_TEXT_ALIGNMENT_LEADING ? r.left : align == DWRITE_TEXT_ALIGNMENT_CENTER ? (r.left + r.right - w) * 0.5f : r.right - w;
        if (glow_)
            SoftGlow(7.0f * s, 1.2f, [&](float width) {
                dc_->DrawLine({left + end, y}, {std::max(left + end + 0.1f, left + w - end), y}, brush_.Get(), width, round_.Get());
            });
        Text(t, fmt, r, align, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, D2D1::ColorF(1, 1, 1, alpha));
    };
    Glowing([&] {
        if (!v.note.empty() && TextSize(v.note, ui_.Get()).width <= v.noteBox.right - v.noteBox.left)
            text(v.note, ui_.Get(), v.noteBox, DWRITE_TEXT_ALIGNMENT_TRAILING, 0.8f);
        for (const SliderRow& row : v.rows) {
            const float zero = mid + std::clamp(row.zero, -1.0f, 1.0f) * half;
            const float x = mid + std::clamp(row.at, -1.0f, 1.0f) * half, y = row.y;
            const float knob = (row.held ? 7.0f : row.hot ? 6.5f : 5.5f) * s, ring = 1.6f * s, line = (row.hot ? 2.0f : 1.5f) * s;
            const float tick = 3.5f * s, before = x - knob, after = x + knob;  // the line stops at the ring, which is empty
            const auto along = [&](ID2D1Brush* brush, float from, float to, float width) {
                const float a = std::max(from, v.trackLeft), b = std::min(to, v.trackRight);
                if (std::min(b, before) > a) dc_->DrawLine({a, y}, {std::min(b, before), y}, brush, width, round_.Get());
                if (b > std::max(a, after)) dc_->DrawLine({std::max(a, after), y}, {b, y}, brush, width, round_.Get());
            };
            const bool tickSeen = std::fabs(x - zero) > knob + 1.0f * s;
            // The original's: a small pointer down at its place on the line, clear of the ring there.
            ComPtr<ID2D1PathGeometry> mark;
            if (row.marked) {
                const float q = mid + std::clamp(row.was, -1.0f, 1.0f) * half, tip = y - 3.0f * s - (std::fabs(x - q) < knob + 4.0f * s ? knob - 1.0f * s : 0.0f);
                mark = Triangle(D2D1::Point2F(q, tip), D2D1::Point2F(q - 4.5f * s, tip - 7.0f * s), D2D1::Point2F(q + 4.5f * s, tip - 7.0f * s));
            }
            if (glow_) {
                const float strong = row.hot ? 1.25f : 1.0f;
                if (mark) SoftGlow(1.0f * s, 1.0f, [&](float w) { dc_->DrawGeometry(mark.Get(), brush_.Get(), w); });
                SoftGlow(line, strong, [&](float w) { along(brush_.Get(), v.trackLeft, v.trackRight, w); });
                SoftGlow(ring, strong, [&](float w) { dc_->DrawEllipse(D2D1::Ellipse({x, y}, knob, knob), brush_.Get(), w); });
            } else {
                if (row.ink == SliderInk::Plain) {
                    SetBrush(D2D1::ColorF(1, 1, 1, row.hot ? 0.75f : 0.55f));
                    along(brush_.Get(), v.trackLeft, v.trackRight, line);
                    if (row.set) {  // from 0 to the value
                        SetBrush(D2D1::ColorF(1, 1, 1, 0.95f));
                        along(brush_.Get(), std::min(zero, x), std::max(zero, x), line + 0.7f * s);
                    }
                } else if (const ComPtr<ID2D1LinearGradientBrush> b = SliderBrush(row.ink, v.trackLeft, v.trackRight, row.hot ? 1.0f : 0.8f)) {
                    along(b.Get(), v.trackLeft, v.trackRight, line + 0.4f * s);
                }
                if (tickSeen) {  // 0
                    SetBrush(D2D1::ColorF(1, 1, 1, 0.6f));
                    dc_->DrawLine({zero, y - tick}, {zero, y + tick}, brush_.Get(), std::max(1.0f, s));
                }
                if (mark) {
                    SetBrush(D2D1::ColorF(1, 1, 1, 0.9f));
                    dc_->FillGeometry(mark.Get(), brush_.Get());
                }
                SetBrush(D2D1::ColorF(1, 1, 1, row.hot || row.set ? 1.0f : 0.85f));
                dc_->DrawEllipse(D2D1::Ellipse({x, y}, knob, knob), brush_.Get(), ring);
            }
            const float top = y - v.rowH * 0.5f, bottom = y + v.rowH * 0.5f;
            text(row.label, ui_.Get(), D2D1::RectF(v.labelLeft, top, v.trackLeft - 8 * s, bottom), DWRITE_TEXT_ALIGNMENT_LEADING,
                 row.hot || row.set ? 1.0f : 0.86f);
            text(row.value, mono_.Get(), D2D1::RectF(v.valueLeft, top, v.valueRight, bottom), DWRITE_TEXT_ALIGNMENT_TRAILING,
                 row.set || row.valueHot ? 1.0f : 0.7f);
            if (row.valueHot) {  // a click types it
                Pen(D2D1::ColorF(1, 1, 1, 0.8f));
                Line({v.valueLeft + 4 * s, y + 9 * s}, {v.valueRight, y + 9 * s}, std::max(1.0f, s));
            }
        }
    });
}

void Hud::ColorWheel(const RECT& square, const ColorWheelView& v)
{
    const float s = scale_;
    const float cx = (square.left + square.right) * 0.5f, cy = (square.top + square.bottom) * 0.5f, rad = WheelRadius(square, s);
    const D2D1_POINT_2F c = D2D1::Point2F(cx, cy);
    static const wchar_t* const kLetter[6] = {L"R", L"Y", L"G", L"C", L"B", L"M"};
    static const D2D1_COLOR_F kChannel[3] = {D2D1::ColorF(1.0f, 0.28f, 0.28f), D2D1::ColorF(0.3f, 0.95f, 0.35f), D2D1::ColorF(0.35f, 0.55f, 1.0f)};
    const int amount[3] = {v.r, v.g, v.b};
    const bool ringHot = v.hot == 2, satHot = v.hot == 3;
    const float box = 16 * s, ring = (ringHot ? 7.0f : 4.0f) * s, level = SaturationRadius(rad, v.sat), zero = SaturationRadius(rad, 0);
    const std::wstring rgbText = v.cmyk ? L"C" + SignedText(-v.r) + L" M" + SignedText(-v.g) + L" Y" + SignedText(-v.b)
                                        : L"R" + SignedText(v.r) + L" G" + SignedText(v.g) + L" B" + SignedText(v.b);
    const std::wstring hueText = L"Hue" + SignedText(v.hue) + L"\u00B0", satText = L"Sat" + SignedText(v.sat);
    const float l = float(square.left), t = float(square.top), r = float(square.right), b = float(square.bottom);
    Glowing([&] {
        // Faint, the spokes from the centre to the six colours (the lines the channels' amounts run along).
        Pen(D2D1::ColorF(1, 1, 1, 0.22f));
        for (int k = 0; k < 6; ++k) Line(c, Around(cx, cy, rad - ring * 0.5f, 60.0f * k), 1.0f * s);
        // The temperatures' line across the circle, in the colours it goes through.
        if (const size_t n = v.daylight.size(); n > 1) {
            for (size_t i = 1; i < n; ++i) {
                const float u = 2.0f * float(i) / float(n - 1) - 1.0f, deep = std::min(1.0f, std::fabs(u) * 1.2f);
                Pen(u < 0 ? D2D1::ColorF(0.9f - 0.45f * deep, 0.9f - 0.25f * deep, 0.9f + 0.1f * deep, 0.75f)
                          : D2D1::ColorF(0.9f + 0.1f * deep, 0.9f - 0.22f * deep, 0.9f - 0.6f * deep, 0.75f));
                Line(v.daylight[i - 1], v.daylight[i], 1.6f * s);
            }
        }
        // The ring of the hues, red at the top; what is at the top turns into what is under the hue's mark. Lit (wider,
        // edged in white) while it is under the pointer or turned.
        if (glow_) {
            Pen(D2D1::ColorF(1, 1, 1, 1));
            Ring(D2D1::Ellipse(c, rad, rad), ring);
        } else {
            const int steps = 90;
            for (int k = 0; k < steps; ++k) {
                float rgb[3];
                const float a = 360.0f * k / steps;
                HueRgb(a, rgb);
                SetBrush(D2D1::ColorF(rgb[0], rgb[1], rgb[2], 1.0f));
                dc_->DrawLine(Around(cx, cy, rad, a - 2.4f), Around(cx, cy, rad, a + 2.4f), brush_.Get(), ring);
            }
        }
        if (ringHot) {
            Pen(D2D1::ColorF(1, 1, 1, 0.9f));
            Ring(D2D1::Ellipse(c, rad - ring * 0.5f - 0.8f * s, rad - ring * 0.5f - 0.8f * s), 1.0f * s);
            Ring(D2D1::Ellipse(c, rad + ring * 0.5f + 0.8f * s, rad + ring * 0.5f + 0.8f * s), 1.0f * s);
        }
        for (int k = 0; k < 6; ++k) {
            float rgb[3];
            HueRgb(60.0f * k, rgb);
            const D2D1_POINT_2F at = Around(cx, cy, rad + 12 * s, 60.0f * k);
            Text(kLetter[k], mono_.Get(), D2D1::RectF(at.x - box * 0.5f, at.y - box * 0.5f, at.x + box * 0.5f, at.y + box * 0.5f),
                 DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                 D2D1::ColorF(rgb[0] * 0.5f + 0.5f, rgb[1] * 0.5f + 0.5f, rgb[2] * 0.5f + 0.5f, 1.0f));
        }
        const float tick = ring * 0.5f + 4.0f * s;
        // The original's, under each: the hue's mark, the saturation circle, the way from the centre to the handle.
        if (v.wasHue)
            Faded(D2D1::ColorF(1, 1, 1, 0.75f), 1.2f * s, [&](float w) {
                dc_->DrawLine(Around(cx, cy, rad - tick, float(v.hueWas)), Around(cx, cy, rad + tick, float(v.hueWas)), brush_.Get(), w);
            });
        if (v.wasSat) {
            const float q = SaturationRadius(rad, v.satWas);
            Faded(kFaded, 1.2f * s, [&](float w) { dc_->DrawEllipse(D2D1::Ellipse(c, q, q), brush_.Get(), w); });
        }
        if (v.wasPoint) {
            const D2D1_POINT_2F p = D2D1::Point2F(v.wasX, v.wasY);
            Faded(kFaded, 1.2f * s, [&](float w) { dc_->DrawLine(c, p, brush_.Get(), w, round_.Get()); });
            if (!glow_) dc_->FillEllipse(D2D1::Ellipse(p, 3.5f * s, 3.5f * s), brush_.Get());
        }
        Pen(D2D1::ColorF(1, 1, 1, 1));
        Line(Around(cx, cy, rad - tick, float(v.hue)), Around(cx, cy, rad + tick, float(v.hue)), (ringHot ? 3.0f : 2.0f) * s);
        // The saturation circle, always there (a press on it takes it); dashed where 0 is while it is elsewhere. Lit
        // while it is under the pointer or dragged.
        if (v.sat != 0) {
            Pen(D2D1::ColorF(1, 1, 1, 0.5f));
            Ring(D2D1::Ellipse(c, zero, zero), 1.0f * s, dash_.Get());
        }
        Pen(D2D1::ColorF(1, 1, 1, satHot ? 1.0f : 0.85f));
        Ring(D2D1::Ellipse(c, level, level), (satHot ? 2.6f : 1.4f) * s);
        // Each channel's amount, from the centre: toward its own colour when it is added, toward the opposite one when
        // it is taken away, the whole way to the ring at 100 (where the handle falls square on that spoke).
        for (int k = 0; k < 3; ++k) {
            if (amount[k] == 0) continue;
            const D2D1_POINT_2F e = Around(cx, cy, rad * float(std::clamp(amount[k], -100, 100)) / 100.0f, 120.0f * k);
            Pen(kChannel[k]);
            Line(c, e, 3.0f * s);
            Disc(e, 3.0f * s, 3.0f * s);
        }
        Pen(D2D1::ColorF(0.6f, 0.6f, 0.6f, 1.0f));
        Disc(c, 2.5f * s, 2.5f * s);
        Handle(v.hx, v.hy);
        const D2D1_COLOR_F white(1, 1, 1, 1);
        Text(hueText, mono_.Get(), D2D1::RectF(l + 4 * s, t, r, t + 18 * s), DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, white);
        Text(satText, mono_.Get(), D2D1::RectF(l, b - 18 * s, r, b), DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_FAR, white);
        Text(rgbText, mono_.Get(), D2D1::RectF(l + 4 * s, b - 18 * s, r, b), DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_FAR, white);
        if (!v.balance.empty() && TextSize(v.balance, mono_.Get()).width <= v.readout.right - v.readout.left) {
            Text(v.balance, mono_.Get(), v.readout, DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                 v.balanceLit ? D2D1::ColorF(0.78f, 0.92f, 1.0f, 1.0f) : D2D1::ColorF(1, 1, 1, 0.92f));
            if (!v.asShot.empty() && TextSize(v.asShot, mono_.Get()).width <= v.readout.right - cx - box)  // (clear of the ring's R)
                Text(v.asShot, mono_.Get(), D2D1::RectF(cx, t, v.readout.right, t + 18 * s), DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                     D2D1::ColorF(1, 1, 1, 0.8f));
        }
    });
}

void Hud::Profile(const ProfileView& v)
{
    const float s = scale_, vw = float(renderer_->Width()), vh = float(renderer_->Height());
    const D2D1_RECT_F& b = v.band;
    const float gap = 6 * s, textH = 17 * s;
    const D2D1_COLOR_F white(1, 1, 1, 1), accent(0.45f, 0.85f, 1.0f, 0.95f);
    // The title and the statistics: beside the graph toward the window's middle, at its start.
    const std::wstring text = v.table.empty() ? v.title : v.title + L"\n" + v.table;
    const D2D1_SIZE_F size = TextSize(text, mono_.Get());
    // Text is kept inside the window: a box that would cross an edge is moved in, over the graph if it must.
    const float edge = 2 * s;
    const auto inside = [&](float at, float extent, float limit) { return std::max(edge, std::min(at, limit - edge - extent)); };
    D2D1_RECT_F box;
    if (!v.vertical) {
        const bool atBottom = (b.top + b.bottom) * 0.5f > vh * 0.5f;
        const float top = inside(atBottom ? b.top - gap - size.height : b.bottom + gap, size.height + 2 * s, vh);
        const float left = inside(b.left, size.width + 4 * s, vw);
        box = D2D1::RectF(left, top, left + size.width + 4 * s, top + size.height + 2 * s);
    } else {
        const bool atRight = (b.left + b.right) * 0.5f > vw * 0.5f;
        const float left = inside(atRight ? b.left - gap - size.width - 4 * s : b.right + gap, size.width + 4 * s, vw);
        box = D2D1::RectF(left, b.top, left + size.width + 4 * s, b.top + size.height + 2 * s);
    }
    // The readout: in the graph (g) by the pointer's line, on the side that has room; on one line when it fits there,
    // else the pixel and each value on a line of their own. Whatever the graph's size, it stays in the window whole.
    struct Readout {
        D2D1_RECT_F box{};
        DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING;
        std::wstring text;
    };
    const auto place = [&](const D2D1_RECT_F& g, float cursorAt, const std::wstring& line, const std::wstring& lines) {
        Readout r;
        r.text = line;
        if (line.empty()) return r;
        const float lo = std::max(g.left, 0.0f) + edge, hi = std::min(g.right, vw) - edge;  // across the graph, in the window
        D2D1_SIZE_F one = TextSize(line, mono_.Get());
        one.width += 4 * s;
        D2D1_SIZE_F stacked = lines.empty() ? one : TextSize(lines, mono_.Get());
        if (!lines.empty()) stacked.width += 4 * s;
        if (!v.vertical) {
            const auto fits = [&](float w) { return cursorAt + gap + w <= hi || cursorAt - gap - w >= lo; };
            const bool single = fits(one.width) || lines.empty();
            const D2D1_SIZE_F sz = single ? one : stacked;
            if (!single) r.text = lines;
            float left;
            if (cursorAt + gap + sz.width <= hi) {
                left = cursorAt + gap;
            } else if (cursorAt - gap - sz.width >= lo) {
                left = cursorAt - gap - sz.width;
                r.align = DWRITE_TEXT_ALIGNMENT_TRAILING;
            } else {  // no room on either side: as near the line as the window lets it be
                left = inside(cursorAt + gap, sz.width, vw);
            }
            const float top = inside(g.top + 2 * s, sz.height, vh);
            r.box = D2D1::RectF(left, top, left + sz.width, top + sz.height);
        } else {
            const bool single = one.width <= hi - lo || lines.empty();
            const D2D1_SIZE_F sz = single ? one : stacked;
            if (!single) r.text = lines;
            // Wider than the graph: it reaches over the image, away from the window's edge the graph is at.
            const bool atRight = (g.left + g.right) * 0.5f > vw * 0.5f;
            const float left = inside(sz.width <= hi - lo || !atRight ? lo : hi - sz.width, sz.width, vw);
            const bool above = cursorAt - 2 * s - sz.height >= g.top;
            const float top = inside(above ? cursorAt - 2 * s - sz.height : cursorAt + 2 * s, sz.height, vh);
            r.box = D2D1::RectF(left, top, left + sz.width, top + sz.height);
            if (!single && atRight && sz.width > hi - lo) r.align = DWRITE_TEXT_ALIGNMENT_TRAILING;
        }
        return r;
    };
    const Readout readout = v.cursor ? place(b, v.cursorAt, v.readout, v.readoutStacked) : Readout{};
    const Readout fftReadout = v.fft && v.fftCursor ? place(v.fftBox, v.fftCursorAt, v.fftReadout, v.fftReadoutStacked) : Readout{};
    // A graph of many values over a busy image: a faint shade under it (the adjust panels have none).
    SetBrush(D2D1::ColorF(0.02f, 0.025f, 0.03f, 0.5f));
    dc_->FillRectangle(b, brush_.Get());
    if (v.fft) dc_->FillRectangle(v.fftBox, brush_.Get());
    Glowing([&] {
        if (v.line) {  // on the image: the line, and its band's edges dashed when it is wider than a pixel
            const auto seg = [&](float across, float width, ID2D1StrokeStyle* style) {
                if (v.vertical) Line(D2D1::Point2F(across, v.from), D2D1::Point2F(across, v.to), width, style);
                else Line(D2D1::Point2F(v.from, across), D2D1::Point2F(v.to, across), width, style);
            };
            Pen(accent);
            seg(v.lineAt, 1.5f * s, nullptr);
            if (v.edge1 - v.edge0 > 1.5f) {
                Pen(D2D1::ColorF(accent.r, accent.g, accent.b, 0.8f));
                seg(v.edge0, 1.0f, dash_.Get());
                seg(v.edge1, 1.0f, dash_.Get());
            }
        }
        // The graph's frame, faint; its spread (thin, no glow), its mean.
        Pen(D2D1::ColorF(1, 1, 1, 0.5f), 0.6f);
        dc_->DrawRectangle(D2D1::RectF(b.left + 0.5f, b.top + 0.5f, b.right - 0.5f, b.bottom - 0.5f), brush_.Get(), W(1.0f));
        if (!glow_)
            for (uint32_t p = 0; p < v.planes; ++p) {
                SetBrush(D2D1::ColorF(v.ink[p].r, v.ink[p].g, v.ink[p].b, 0.35f));
                for (size_t k = 0; k + 1 < v.spread[p].size(); k += 2)
                    dc_->DrawLine(v.spread[p][k], v.spread[p][k + 1], brush_.Get(), 1.0f);
            }
        for (uint32_t p = 0; p < v.planes; ++p) {
            Pen(v.ink[p], 0.8f);
            Polyline(v.mean[p], 1.5f * s);
        }
        const float in = 3 * s;
        if (!v.vertical) {
            Text(v.hiText, mono_.Get(), D2D1::RectF(b.left + in, b.top + in, b.right - in, b.top + in + textH), DWRITE_TEXT_ALIGNMENT_LEADING,
                 DWRITE_PARAGRAPH_ALIGNMENT_NEAR, white);
            Text(v.loText, mono_.Get(), D2D1::RectF(b.left + in, b.bottom - in - textH, b.right - in, b.bottom - in), DWRITE_TEXT_ALIGNMENT_LEADING,
                 DWRITE_PARAGRAPH_ALIGNMENT_FAR, white);
        } else {
            Text(v.loText, mono_.Get(), D2D1::RectF(b.left + in, b.bottom - in - textH, b.right - in, b.bottom - in), DWRITE_TEXT_ALIGNMENT_LEADING,
                 DWRITE_PARAGRAPH_ALIGNMENT_FAR, white);
            Text(v.hiText, mono_.Get(), D2D1::RectF(b.left + in, b.bottom - in - 2 * textH, b.right - in, b.bottom - in - textH),
                 DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_FAR, white);
        }
        if (v.cursor) {  // the pointer's place, a dot on each line, the values there
            Pen(D2D1::ColorF(1, 1, 1, 0.75f));
            const float at = std::floor(v.cursorAt) + 0.5f;
            if (v.vertical) Line(D2D1::Point2F(b.left + 1, at), D2D1::Point2F(b.right - 1, at), 1.0f);
            else Line(D2D1::Point2F(at, b.top + 1), D2D1::Point2F(at, b.bottom - 1), 1.0f);
            for (uint32_t p = 0; p < v.planes; ++p) {
                Pen(v.ink[p], 1.2f);
                Disc(v.dots[p], 3.0f * s, 3.0f * s);
            }
            Text(readout.text, mono_.Get(), readout.box, readout.align, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, white);
        }
        if (v.fft) {  // the spectrum: its frame, a line a plane, the values of its ends, its title; the bin under the pointer
            const D2D1_RECT_F& f = v.fftBox;
            Pen(D2D1::ColorF(1, 1, 1, 0.5f), 0.6f);
            dc_->DrawRectangle(D2D1::RectF(f.left + 0.5f, f.top + 0.5f, f.right - 0.5f, f.bottom - 0.5f), brush_.Get(), W(1.0f));
            for (uint32_t p = 0; p < v.planes; ++p) {  // round joins: a mitre at each sharp turn of a noisy one would spike out
                Pen(v.ink[p], 0.8f);
                Polyline(v.fftLine[p], 1.2f * s, round_.Get());
            }
            const auto label = [&](const std::wstring& t, bool atTop, bool right) {
                const D2D1_RECT_F r = atTop ? D2D1::RectF(f.left + in, f.top + in, f.right - in, f.top + in + textH)
                                            : D2D1::RectF(f.left + in, f.bottom - in - textH, f.right - in, f.bottom - in);
                Text(t, mono_.Get(), r, right ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING,
                     atTop ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_FAR, white);
            };
            if (!v.vertical) {  // amplitude up the left edge, frequency to the right; the title at the top right
                label(v.fftHiText, true, false);
                label(v.fftLoText, false, false);
                label(v.fftEndText, false, true);
                if (!v.fftCursor) label(v.fftTitle, true, true);
            } else {  // amplitude along the top edge, frequency down; the title at the bottom right
                label(v.fftLoText, true, false);
                label(v.fftHiText, true, true);
                label(v.fftEndText, false, false);
                if (!v.fftCursor) label(v.fftTitle, false, true);
            }
            if (v.fftCursor) {
                Pen(D2D1::ColorF(1, 1, 1, 0.75f));
                const float at = std::floor(v.fftCursorAt) + 0.5f;
                if (v.vertical) Line(D2D1::Point2F(f.left + 1, at), D2D1::Point2F(f.right - 1, at), 1.0f);
                else Line(D2D1::Point2F(at, f.top + 1), D2D1::Point2F(at, f.bottom - 1), 1.0f);
                for (uint32_t p = 0; p < v.planes; ++p) {
                    Pen(v.ink[p], 1.2f);
                    Disc(v.fftDots[p], 3.0f * s, 3.0f * s);
                }
                Text(fftReadout.text, mono_.Get(), fftReadout.box, fftReadout.align, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, white);
            }
        }
        Text(text, mono_.Get(), box, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, white);
    });
}

void Hud::RegionPanel(const RegionView& v)
{
    const float s = scale_;
    const D2D1_RECT_F& h = v.hist;
    const float textH = 17 * s, gap = 4 * s;
    const D2D1_COLOR_F white(1, 1, 1, 1);
    // One plane alone: filled under its line.
    ComPtr<ID2D1PathGeometry> area;
    if (v.planes == 1 && v.tops[0].size() >= 2) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(factory_->CreatePathGeometry(&area)) && SUCCEEDED(area->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(v.tops[0].front().x, h.bottom - 1), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLines(v.tops[0].data(), UINT32(v.tops[0].size()));
            sink->AddLine(D2D1::Point2F(v.tops[0].back().x, h.bottom - 1));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            if (FAILED(sink->Close())) area.Reset();
        } else {
            area.Reset();
        }
    }
    Glowing([&] {
        Pen(white);
        dc_->DrawRectangle(D2D1::RectF(h.left + 1.0f, h.top + 1.0f, h.right - 1.0f, h.bottom - 1.0f), brush_.Get(), W(1.5f));
        if (area && !glow_) {
            SetBrush(D2D1::ColorF(v.ink[0].r, v.ink[0].g, v.ink[0].b, 0.3f));
            dc_->FillGeometry(area.Get(), brush_.Get());
        }
        for (uint32_t p = 0; p < v.planes; ++p)
            if (v.was[p].size() >= 2) {
                Pen(D2D1::ColorF(v.ink[p].r, v.ink[p].g, v.ink[p].b, 0.38f), 0.3f);
                Polyline(v.was[p], 1.0f * s);
            }
        for (uint32_t p = 0; p < v.planes; ++p) {
            Pen(v.ink[p], 0.7f);
            Polyline(v.tops[p], 1.3f * s);
        }
        if (v.cursorX >= 0) {
            Pen(D2D1::ColorF(1, 1, 1, 0.75f));
            const float at = std::floor(v.cursorX) + 0.5f;
            Line(D2D1::Point2F(at, h.top + 2), D2D1::Point2F(at, h.bottom - 2), 1.0f);
            Text(v.readout, mono_.Get(), D2D1::RectF(h.left + gap, h.top + gap, h.right - gap, h.top + gap + textH), DWRITE_TEXT_ALIGNMENT_TRAILING,
                 DWRITE_PARAGRAPH_ALIGNMENT_NEAR, white);
        }
        Text(v.loText, mono_.Get(), D2D1::RectF(h.left, h.bottom + 2, h.right, h.bottom + 2 + textH), DWRITE_TEXT_ALIGNMENT_LEADING,
             DWRITE_PARAGRAPH_ALIGNMENT_NEAR, white);
        Text(v.hiText, mono_.Get(), D2D1::RectF(h.left, h.bottom + 2, h.right, h.bottom + 2 + textH), DWRITE_TEXT_ALIGNMENT_TRAILING,
             DWRITE_PARAGRAPH_ALIGNMENT_NEAR, white);
        Text(v.note, mono_.Get(), D2D1::RectF(h.left, h.bottom + 2, h.right, h.bottom + 2 + textH), DWRITE_TEXT_ALIGNMENT_CENTER,
             DWRITE_PARAGRAPH_ALIGNMENT_NEAR, white);
        Text(v.table, mono_.Get(), v.text, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, white);
    });
}

// ---------------------------------------------------------------------------------------------- browse list
namespace {

uint16_t HalfOf(float f)  // float to IEEE half, rounded; tiny values to 0
{
    uint32_t x;
    memcpy(&x, &f, 4);
    const uint32_t sign = (x >> 16) & 0x8000u;
    const int e = int((x >> 23) & 0xFF) - 127 + 15;
    if (e <= 0) return uint16_t(sign);
    if (e >= 31) return uint16_t(sign | 0x7C00u);
    return uint16_t(sign | ((uint32_t(e) << 10) + (((x & 0x7FFFFFu) + 0x1000u) >> 13)));
}

} // namespace

ID2D1Bitmap1* Hud::ThumbBitmap(const Thumb& t)
{
    if (thumbWhite_ != whiteScale_) {
        thumbBitmaps_.clear();
        thumbWhite_ = whiteScale_;
    }
    auto it = thumbBitmaps_.find(t.serial);
    if (it != thumbBitmaps_.end()) return it->second.Get();
    if (thumbBitmaps_.size() > 400) thumbBitmaps_.clear();
    if (!t.width || !t.height || t.bgra.size() < size_t(t.width) * t.height) return nullptr;
    ComPtr<ID2D1Bitmap1> bmp;
    const D2D1_SIZE_U size = D2D1::SizeU(t.width, t.height);
    if (whiteScale_ <= 0) {
        const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        dc_->CreateBitmap(size, t.bgra.data(), t.width * 4, &bp, &bmp);
    } else {
        // An HDR swap chain: linear light, SDR white at whiteScale (as Shade does colours), half floats.
        float lin[256];
        for (int i = 0; i < 256; ++i) lin[i] = SrgbToLinear(float(i) / 255.0f) * whiteScale_;
        std::vector<uint16_t> px(size_t(t.width) * t.height * 4);
        for (size_t i = 0; i < size_t(t.width) * t.height; ++i) {
            const uint32_t p = t.bgra[i], a = p >> 24;
            uint16_t* q = &px[i * 4];
            if (!a) {
                q[0] = q[1] = q[2] = q[3] = 0;
                continue;
            }
            const float af = float(a) / 255.0f;
            const auto chan = [&](uint32_t v) { return HalfOf(lin[std::min(255u, (v * 255 + a / 2) / a)] * af); };
            q[0] = chan((p >> 16) & 0xFF);
            q[1] = chan((p >> 8) & 0xFF);
            q[2] = chan(p & 0xFF);
            q[3] = HalfOf(af);
        }
        const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, D2D1_ALPHA_MODE_PREMULTIPLIED));
        dc_->CreateBitmap(size, px.data(), t.width * 8, &bp, &bmp);
    }
    if (!bmp) return nullptr;
    return (thumbBitmaps_[t.serial] = bmp).Get();
}

void Hud::SliderBar(const SliderBarView& v)
{
    const float s = scale_, a = std::clamp(v.alpha, 0.0f, 1.0f);
    if (a <= 0.01f) return;
    const auto pill = [](const D2D1_RECT_F& r) {
        const float rad = std::max(0.0f, std::min(r.right - r.left, r.bottom - r.top) * 0.5f);
        return D2D1::RoundedRect(r, rad, rad);
    };
    // A dark halo round the track (it floats over any image), the track faintly light in it, the knob bright.
    const float g = 1.5f * s;
    SetBrush(D2D1::ColorF(0.03f, 0.035f, 0.045f, (v.hot ? 0.6f : 0.42f) * a));
    dc_->FillRoundedRectangle(pill(D2D1::RectF(v.track.left - g, v.track.top - g, v.track.right + g, v.track.bottom + g)), brush_.Get());
    SetBrush(D2D1::ColorF(1, 1, 1, (v.hot ? 0.17f : 0.1f) * a));
    dc_->FillRoundedRectangle(pill(v.track), brush_.Get());
    SetBrush(D2D1::ColorF(0, 0, 0, 0.5f * a));
    dc_->FillRoundedRectangle(pill(D2D1::RectF(v.knob.left - 1, v.knob.top - 1, v.knob.right + 1, v.knob.bottom + 1)), brush_.Get());
    SetBrush(D2D1::ColorF(1, 1, 1, (v.held ? 0.96f : v.hot ? 0.82f : 0.58f) * a));
    dc_->FillRoundedRectangle(pill(v.knob), brush_.Get());
    if (v.label.empty()) return;
    const D2D1_SIZE_F t = TextSize(v.label, ui_.Get());
    const float w = std::ceil(t.width) + 14 * s, h = std::max(std::ceil(t.height), 16 * s) + 6 * s;
    D2D1_RECT_F box;
    const D2D1_POINT_2F p = v.labelAt;
    switch (v.labelSide) {
    case 1: box = D2D1::RectF(p.x - w, p.y - h * 0.5f, p.x, p.y + h * 0.5f); break;          // right edge: to its left
    case 2: box = D2D1::RectF(p.x - w * 0.5f, p.y, p.x + w * 0.5f, p.y + h); break;          // top: below it
    case 3: box = D2D1::RectF(p.x - w * 0.5f, p.y - h, p.x + w * 0.5f, p.y); break;          // bottom: above it
    default: box = D2D1::RectF(p.x, p.y - h * 0.5f, p.x + w, p.y + h * 0.5f); break;         // left: to its right
    }
    // Inside the window.
    const float vw = float(renderer_->Width()), vh = float(renderer_->Height());
    const float dx = box.left < 2 ? 2 - box.left : box.right > vw - 2 ? vw - 2 - box.right : 0.0f;
    const float dy = box.top < 2 ? 2 - box.top : box.bottom > vh - 2 ? vh - 2 - box.bottom : 0.0f;
    box = D2D1::RectF(box.left + dx, box.top + dy, box.right + dx, box.bottom + dy);
    SetBrush(D2D1::ColorF(0.04f, 0.045f, 0.055f, 0.88f * a));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(box, 4 * s, 4 * s), brush_.Get());
    SetBrush(D2D1::ColorF(1, 1, 1, 0.35f * a));
    dc_->DrawRoundedRectangle(D2D1::RoundedRect(box, 4 * s, 4 * s), brush_.Get(), 1.0f);
    Text(v.label, ui_.Get(), box, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, D2D1::ColorF(1, 1, 1, a));
}

void Hud::BrowseList(const BrowseView& v)
{
    const float s = scale_;
    // The lines' layouts are kept while they are drawn (a list running by makes a few new ones a frame, not two for
    // each line of each file: that took milliseconds a frame); those not drawn for a few frames go.
    ++lineFrame_;
    // A line of text straight over the image: a dark halo round it, stars in gold, cut with an ellipsis. size: the
    // font's (0: the HUD's). glow: a wider, softer halo of that colour in place of the plain one.
    DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING;  // the lines' (set for each item)
    const auto line = [&](const std::wstring& text, const D2D1_RECT_F& box, const D2D1_COLOR_F& c, float size, bool bold,
                          const D2D1_COLOR_F* glow = nullptr) {
        if (text.empty() || box.right - box.left < 4 || box.bottom - box.top < 2 || c.a <= 0.01f) return;
        // The key: the text and what shapes it (sizes to a sixteenth of a pixel, the format: a new one at a new DPI).
        std::wstring key = text;
        key += L'\x1';
        for (const float q : {box.right - box.left, box.bottom - box.top, size})
            key += std::to_wstring(std::lround(q * 16)) + L',';
        key += std::to_wstring(int(bold) * 4 + int(align)) + L',' + std::to_wstring(uintptr_t(ui_.Get()));
        LineLayouts& kept = lines_[key];
        kept.used = lineFrame_;
        ui_->SetTextAlignment(align);
        ui_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        const auto make = [&](bool paint) {
            ComPtr<IDWriteTextLayout> layout;
            if (FAILED(dwrite_->CreateTextLayout(text.c_str(), UINT32(text.size()), ui_.Get(), box.right - box.left,
                                                 box.bottom - box.top, &layout)))
                return layout;
            const DWRITE_TEXT_RANGE all{0, UINT32(text.size())};
            if (size > 0) layout->SetFontSize(size, all);
            if (bold) layout->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, all);
            if (ellipsis_) {
                const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                layout->SetTrimming(&trim, ellipsis_.Get());
            }
            if (paint) {
                PaintStars(layout.Get(), text, c.a);
            } else {  // the halo's: the stars as large as PaintStars makes them, not coloured
                for (size_t i = 0; i < text.size(); ++i) {
                    float at = 0;
                    if ((text[i] == kStarOn || text[i] == kStarOff) && SUCCEEDED(layout->GetFontSize(UINT32(i), &at)) && at > 0)
                        layout->SetFontSize(at * 1.2f, DWRITE_TEXT_RANGE{UINT32(i), 1});
                }
            }
            return layout;
        };
        if (!kept.halo || !kept.ink) {
            kept.halo = make(false);
            kept.ink = make(true);
        } else {
            TintStars(text, c.a);  // (the brushes its stars were given)
        }
        const ComPtr<IDWriteTextLayout> halo = kept.halo, ink = kept.ink;
        if (!halo || !ink) return;
        dc_->PushAxisAlignedClip(D2D1::RectF(box.left - 3 * s, box.top - 3 * s, box.right + 3 * s, box.bottom + 3 * s),
                                 D2D1_ANTIALIAS_MODE_ALIASED);
        const auto ring = [&](float e, const D2D1_COLOR_F& col) {
            SetBrush(col);
            const float d = e * 0.7071f;
            const D2D1_POINT_2F around[8] = {{e, 0}, {-e, 0}, {0, e}, {0, -e}, {d, d}, {-d, d}, {d, -d}, {-d, -d}};
            for (const D2D1_POINT_2F& o : around) dc_->DrawTextLayout(D2D1::Point2F(box.left + o.x, box.top + o.y), halo.Get(), brush_.Get());
        };
        if (glow) {
            ring(2.6f * s, D2D1::ColorF(glow->r, glow->g, glow->b, glow->a * 0.35f * c.a));
            ring(1.4f * s, D2D1::ColorF(glow->r, glow->g, glow->b, glow->a * c.a));
        } else {
            ring(1.2f * s, D2D1::ColorF(0, 0, 0, 0.32f * c.a));
        }
        SetBrush(c);
        dc_->DrawTextLayout(D2D1::Point2F(box.left, box.top), ink.Get(), brush_.Get());
        dc_->PopAxisAlignedClip();
    };
    // The picture in its cell: the thumbnail fitted in it; a 3:2 box while it is not made.
    const auto picture = [](const BrowseItem& it) {
        const D2D1_RECT_F& c = it.cell;
        const float cw = c.right - c.left, ch = c.bottom - c.top;
        const bool made = it.thumb && it.thumb->width && it.thumb->height;
        const float tw = made ? float(it.thumb->width) : 3.0f, th = made ? float(it.thumb->height) : 2.0f;
        const float k = std::min(cw / tw, ch / th), pw = tw * k, ph = made ? th * k : std::round(th * k);
        const float px = c.left + (cw - pw) * 0.5f, py = c.top + (ch - ph) * 0.5f;
        return D2D1::RectF(px, py, px + pw, py + ph);
    };
    // Towards the strip's two ends the thumbnails (their glow and text too) fade away, not cut off by the window's edge:
    // all of them on a layer, only as large as they need, with a gradient as its mask.
    const bool across = v.edge >= 2;
    const float len = across ? v.clip.right - v.clip.left : v.clip.bottom - v.clip.top, fade = std::min(120 * s, len * 0.2f);
    if (!ends_ || endsLen_ != len || endsFade_ != fade) {
        ends_.Reset();
        const float t = len > 0 ? fade / len : 0;
        const D2D1_GRADIENT_STOP stops[] = {{0, {0, 0, 0, 0}},          {t * 0.35f, {0, 0, 0, 0.5f}},     {t * 0.7f, {0, 0, 0, 0.88f}},
                                            {t, {0, 0, 0, 1}},          {1 - t, {0, 0, 0, 1}},            {1 - t * 0.7f, {0, 0, 0, 0.88f}},
                                            {1 - t * 0.35f, {0, 0, 0, 0.5f}}, {1, {0, 0, 0, 0}}};
        ComPtr<ID2D1GradientStopCollection> ramp;
        if (fade >= 1 && SUCCEEDED(dc_->CreateGradientStopCollection(stops, UINT32(std::size(stops)), &ramp)))
            dc_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({}, {}), ramp.Get(), &ends_);
        endsLen_ = len;
        endsFade_ = fade;
    }
    const bool layer = ends_ && !v.items.empty();
    if (layer) {
        const float out = 24 * s;  // the glow round a thumbnail, the origin's dot
        D2D1_RECT_F room = D2D1::RectF(v.clip.right, v.clip.bottom, v.clip.left, v.clip.top);
        for (const BrowseItem& it : v.items) {
            const bool text = it.textRight > it.textLeft;
            room.left = std::min(room.left, (text ? std::min(it.cell.left, it.textLeft) : it.cell.left) - out);
            room.right = std::max(room.right, (text ? std::max(it.cell.right, it.textRight) : it.cell.right) + out);
            room.top = std::min(room.top, it.cell.top - out);
            room.bottom = std::max(room.bottom, it.cell.bottom + out);
            if (text && v.edge == 2) room.bottom = std::max(room.bottom, it.textAt + 120 * s);  // (its lines past the thumbnail)
            if (text && v.edge == 3) room.top = std::min(room.top, it.textAt - 120 * s);
        }
        room = D2D1::RectF(std::max(room.left, v.clip.left), std::max(room.top, v.clip.top), std::min(room.right, v.clip.right),
                           std::min(room.bottom, v.clip.bottom));
        ends_->SetStartPoint(D2D1::Point2F(v.clip.left, v.clip.top));
        ends_->SetEndPoint(across ? D2D1::Point2F(v.clip.right, v.clip.top) : D2D1::Point2F(v.clip.left, v.clip.bottom));
        dc_->PushLayer(D2D1::LayerParameters1(room, nullptr, D2D1_ANTIALIAS_MODE_ALIASED, D2D1::IdentityMatrix(), 1, ends_.Get()), nullptr);
    } else {
        dc_->PushAxisAlignedClip(v.clip, D2D1_ANTIALIAS_MODE_ALIASED);
    }
    // The dark glows first, under every picture (thumbnails close together stand in one another's): rounded layers round
    // the white box, darker towards it.
    for (const BrowseItem& it : v.items) {
        const float a = std::clamp(it.alpha, 0.0f, 1.0f), f = std::clamp(it.focus, 0.0f, 1.0f);
        if (a <= 0.01f) continue;
        const D2D1_RECT_F pic = picture(it);
        const float fw = (1.5f + 1.5f * f) * s, step = (1.8f + 1.0f * f) * s;
        SetBrush(D2D1::ColorF(0, 0, 0, 0.075f * a));
        for (int k = 7; k >= 1; --k) {
            const float g = step * float(k), o = fw + g;
            dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pic.left - o, pic.top - o, pic.right + o, pic.bottom + o), g, g),
                                      brush_.Get());
        }
    }
    for (const BrowseItem& it : v.items) {
        const float a = std::clamp(it.alpha, 0.0f, 1.0f), f = std::clamp(it.focus, 0.0f, 1.0f);
        if (a <= 0.01f) continue;
        const D2D1_RECT_F& c = it.cell;
        const D2D1_RECT_F pic = picture(it);
        const float fw = (1.5f + 1.5f * f) * s;  // the white box round it
        const D2D1_RECT_F box = D2D1::RectF(pic.left - fw, pic.top - fw, pic.right + fw, pic.bottom + fw);
        ID2D1Bitmap1* bmp = it.thumb ? ThumbBitmap(*it.thumb) : nullptr;
        if (bmp) {
            dc_->DrawBitmap(bmp, &pic, a * dim_, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
        } else {
            SetBrush(D2D1::ColorF(0.10f, 0.11f, 0.13f, 0.85f * a));
            dc_->FillRectangle(pic, brush_.Get());
            if (it.failed) {
                big_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                big_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                SetBrush(D2D1::ColorF(1, 1, 1, 0.45f * a));
                dc_->DrawText(L"?", 1, big_.Get(), pic, brush_.Get());
            }
        }
        // Picked (blue), or what a batch job made of it: the frame, and the picture's top-left corner with a black sign in it,
        // in one colour.
        using Mark = BrowseItem::Mark;
        const D2D1_COLOR_F tint = it.mark == Mark::Picked    ? D2D1::ColorF(0.33f, 0.64f, 1.0f, a)
                                  : it.mark == Mark::Done    ? D2D1::ColorF(0.27f, 0.78f, 0.44f, a)
                                  : it.mark == Mark::Failed  ? D2D1::ColorF(0.98f, 0.38f, 0.35f, a)
                                  : it.mark == Mark::Skipped ? D2D1::ColorF(0.66f, 0.69f, 0.74f, a) : D2D1::ColorF(1, 1, 1, 0.97f * a);
        SetBrush(tint);
        dc_->DrawRectangle(D2D1::RectF(pic.left - fw * 0.5f, pic.top - fw * 0.5f, pic.right + fw * 0.5f, pic.bottom + fw * 0.5f),
                           brush_.Get(), fw);
        if (it.mark != Mark::None) {
            const float leg = std::min({(21.0f + 11.0f * f) * s, pic.right - pic.left, pic.bottom - pic.top});
            const D2D1_POINT_2F right = D2D1::Point2F(pic.left + leg, pic.top), down = D2D1::Point2F(pic.left, pic.top + leg);
            ComPtr<ID2D1PathGeometry> corner;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(factory_->CreatePathGeometry(&corner)) && SUCCEEDED(corner->Open(&sink))) {
                sink->BeginFigure(D2D1::Point2F(pic.left, pic.top), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(right);
                sink->AddLine(down);
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                if (SUCCEEDED(sink->Close())) dc_->FillGeometry(corner.Get(), brush_.Get());
            }
            SetBrush(D2D1::ColorF(0, 0, 0, 0.35f * a));  // its edge, on a picture of the same colour
            dc_->DrawLine(right, down, brush_.Get(), 1.0f * s);
            const float cx = pic.left + leg * 0.31f, cy = pic.top + leg * 0.31f, u = leg * 0.2f, w = leg * 0.085f;
            const auto stroke = [&](float x0, float y0, float x1, float y1) {
                dc_->DrawLine(D2D1::Point2F(cx + x0 * u, cy + y0 * u), D2D1::Point2F(cx + x1 * u, cy + y1 * u), brush_.Get(), w);
            };
            SetBrush(D2D1::ColorF(0, 0, 0, a));
            if (it.mark == Mark::Skipped) {  // left alone: a dash
                stroke(-0.9f, 0, 0.9f, 0);
            } else if (it.mark == Mark::Failed) {  // an exclamation mark
                stroke(0, -1.1f, 0, 0.3f);
                stroke(0, 0.68f, 0, 1.1f);
            } else {  // a tick
                stroke(-1.0f, 0.02f, -0.28f, 0.74f);
                stroke(-0.42f, 0.74f, 1.0f, -0.74f);
            }
        }
        if (it.sign) {  // a dark disc with the triangle, or the two bars
            const float mx = (c.left + c.right) * 0.5f, my = (c.top + c.bottom) * 0.5f, r = std::min(17 * s, std::min(pic.right - pic.left, pic.bottom - pic.top) * 0.36f);
            SetBrush(D2D1::ColorF(0, 0, 0, 0.55f * a));
            dc_->FillEllipse(D2D1::Ellipse({mx, my}, r, r), brush_.Get());
            SetBrush(D2D1::ColorF(1, 1, 1, 0.96f * a));
            if (it.sign == 1) {
                if (const auto play = Triangle({mx - r * 0.32f, my - r * 0.5f}, {mx - r * 0.32f, my + r * 0.5f}, {mx + r * 0.55f, my})) dc_->FillGeometry(play.Get(), brush_.Get());
            } else {
                for (const float at : {-0.27f, 0.27f}) dc_->FillRectangle(D2D1::RectF(mx + (at - 0.13f) * r, my - r * 0.44f, mx + (at + 0.13f) * r, my + r * 0.44f), brush_.Get());
            }
        }
        if (it.origin) {  // where Esc goes back to: a gold dot beside the box, on the edge's side
            const float mx = (c.left + c.right) * 0.5f, my = (c.top + c.bottom) * 0.5f;
            const D2D1_POINT_2F at = v.edge == 1 ? D2D1::Point2F(box.right + 10 * s, my)
                                     : v.edge == 2 ? D2D1::Point2F(mx, box.top - 10 * s)
                                     : v.edge == 3 ? D2D1::Point2F(mx, box.bottom + 10 * s)
                                                   : D2D1::Point2F(box.left - 10 * s, my);
            SetBrush(D2D1::ColorF(0, 0, 0, 0.5f * a));
            dc_->FillEllipse(D2D1::Ellipse(at, 4.5f * s, 4.5f * s), brush_.Get());
            SetBrush(D2D1::ColorF(1.0f, 0.8f, 0.35f, a));
            dc_->FillEllipse(D2D1::Ellipse(at, 3 * s, 3 * s), brush_.Get());
        }
        // The text beside it: the name, the marks, the current file's lines (coming in as it comes to the middle). At
        // the right edge it hugs the thumbnail from the left; at the top or bottom edge it is the current file's alone,
        // centred past the tag (its top at textAt, or its bottom).
        const float nameH = (20 + 3 * f) * s, lh = 18 * s;
        float total = nameH + (it.marks.empty() ? 0 : lh);
        for (size_t i = 0; i < it.lines.size(); ++i) total += lh * f;
        align = v.edge == 1 ? DWRITE_TEXT_ALIGNMENT_TRAILING : v.edge >= 2 ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING;
        float y = v.edge == 2 ? std::round(it.textAt) : v.edge == 3 ? std::round(it.textAt - total)
                                                                  : std::round((c.top + c.bottom) * 0.5f - total * 0.5f);
        const float ta = v.edge >= 2 ? a * f : a;  // at the top or bottom: the middle one's, fading as it leaves
        line(it.name, D2D1::RectF(it.textLeft, y, it.textRight, y + nameH), D2D1::ColorF(1, 1, 1, ta), (13.0f + 2.0f * f) * s, f > 0.5f);
        y += nameH;
        if (!it.marks.empty()) {
            line(it.marks, D2D1::RectF(it.textLeft, y, it.textRight, y + lh), D2D1::ColorF(0.92f, 0.94f, 0.97f, 0.9f * ta), 0, false);
            y += lh;
        }
        for (const std::wstring& l : it.lines) {
            line(l, D2D1::RectF(it.textLeft, y, it.textRight, y + lh), D2D1::ColorF(0.88f, 0.91f, 0.95f, 0.85f * a * f), 0, false);
            y += lh * f;
        }
    }
    if (layer) dc_->PopLayer();
    else dc_->PopAxisAlignedClip();
    // The tag just over the middle thumbnail, white words in a dark glow: the order, and dimmer, the place in the
    // folder. When the order changed the word comes in larger and its glow lights up, settling as tagFlash runs out.
    if (!v.sort.empty() && v.tagAlpha > 0.01f) {
        const float a = std::clamp(v.tagAlpha, 0.0f, 1.0f), fl = std::clamp(v.tagFlash, 0.0f, 1.0f);
        const float sortSize = 14.5f * s * (1 + 0.14f * fl), placeSize = 12 * s, gap = v.place.empty() ? 0 : 8 * s;
        const auto width = [&](const std::wstring& t, float size, bool bold) {
            ComPtr<IDWriteTextLayout> layout;
            DWRITE_TEXT_METRICS m{};
            if (t.empty() || FAILED(dwrite_->CreateTextLayout(t.c_str(), UINT32(t.size()), ui_.Get(), 4096, 256, &layout))) return 0.0f;
            const DWRITE_TEXT_RANGE all{0, UINT32(t.size())};
            layout->SetFontSize(size, all);
            if (bold) layout->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, all);
            return SUCCEEDED(layout->GetMetrics(&m)) ? m.widthIncludingTrailingWhitespace : 0.0f;
        };
        const float ws = width(v.sort, sortSize, true), wp = width(v.place, placeSize, false);
        // Over the middle of it, but inside the window, clear of the scroll bar (a large folder's numbers are long).
        const float w = ws + gap + wp, in = 20 * s, most = std::max(in, float(renderer_->Width()) - in - w);
        const float h = std::round(22 * s * (1 + 0.14f * fl)), left = std::round(std::clamp(v.tag.x - w * 0.5f, in, most));
        const float top = v.tagBelow ? v.tag.y : v.tag.y - h;
        const D2D1_COLOR_F glow = D2D1::ColorF(0.16f * fl, 0.45f * fl, 0.80f * fl, 0.42f + 0.33f * fl);
        align = DWRITE_TEXT_ALIGNMENT_LEADING;
        line(v.sort, D2D1::RectF(left, top, left + ws + 2, top + h), D2D1::ColorF(1, 1, 1, a), sortSize, true, &glow);
        if (!v.place.empty()) {
            const float x = left + ws + gap;
            line(v.place, D2D1::RectF(x, top, x + wp + 2, top + h), D2D1::ColorF(1, 1, 1, 0.72f * a), placeSize, false, &glow);
        }
    }
    if (lines_.size() > 256)
        for (auto it = lines_.begin(); it != lines_.end();) it = it->second.used + 3 < lineFrame_ ? lines_.erase(it) : std::next(it);
}

} // namespace deneb
