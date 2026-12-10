#include "hud.h"

#include "colormap.h"

#include <algorithm>
#include <cmath>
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
    const float dashes[] = {4.0f, 3.0f};
    factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                                    D2D1_LINE_JOIN_MITER, 10.0f, D2D1_DASH_STYLE_CUSTOM, 0.0f),
        dashes, 2, &dash_);
    r.onBeforeResize = [this] { ReleaseTarget(); };
    r.onAfterResize = [this] { BindTarget(); };
    BindTarget();
    ready_ = target_ != nullptr;
    return ready_;
}

void Hud::SetDpiScale(float s)
{
    scale_ = s;
    if (!dwrite_) return;
    ui_.Reset();
    mono_.Reset();
    big_.Reset();
    dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 13.0f * s, L"", &ui_);
    dwrite_->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 13.0f * s, L"", &mono_);
    dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_LIGHT, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 18.0f * s, L"", &big_);
    for (IDWriteTextFormat* f : {ui_.Get(), mono_.Get(), big_.Get()})
        if (f) f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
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

void Hud::SetBrush(const D2D1_COLOR_F& c)
{
    if (whiteScale_ <= 0) { brush_->SetColor(c); return; }
    brush_->SetColor(D2D1::ColorF(SrgbToLinear(c.r) * whiteScale_, SrgbToLinear(c.g) * whiteScale_, SrgbToLinear(c.b) * whiteScale_, c.a));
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

void Hud::StatusBar(const std::wstring& left, const std::wstring& right)
{
    const float w = float(renderer_->Width()), h = float(renderer_->Height()), bh = StatusBarHeight();
    SetBrush(D2D1::ColorF(0.05f, 0.05f, 0.06f, 0.78f));
    dc_->FillRectangle(D2D1::RectF(0, h - bh, w, h), brush_.Get());
    SetBrush(D2D1::ColorF(0.86f, 0.88f, 0.92f, 1.0f));
    const float pad = 8.0f * scale_;
    ui_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    ui_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    dc_->DrawText(left.c_str(), UINT32(left.size()), ui_.Get(), D2D1::RectF(pad, h - bh, w - pad, h), brush_.Get(),
        D2D1_DRAW_TEXT_OPTIONS_CLIP);
    mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    mono_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    SetBrush(D2D1::ColorF(1.0f, 0.86f, 0.45f, 1.0f));
    dc_->DrawText(right.c_str(), UINT32(right.size()), mono_.Get(), D2D1::RectF(pad, h - bh, w - pad, h), brush_.Get(),
        D2D1_DRAW_TEXT_OPTIONS_CLIP);
    mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
}

D2D1_RECT_F Hud::Panel(const std::wstring& text, int anchor, bool mono)
{
    IDWriteTextFormat* fmt = mono ? mono_.Get() : ui_.Get();
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    ComPtr<IDWriteTextLayout> layout;
    const float vw = float(renderer_->Width()), vh = float(renderer_->Height());
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), UINT32(text.size()), fmt, vw, vh, &layout))) return D2D1::RectF(0, 0, 0, 0);
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    const float pad = 10.0f * scale_, margin = 10.0f * scale_;
    const float bw = m.width + 2 * pad, bh = m.height + 2 * pad;
    float x = margin, y = margin;
    if (anchor == 1) x = vw - bw - margin;
    if (anchor == 2) { x = (vw - bw) * 0.5f; y = (vh - bh) * 0.5f; }
    SetBrush(D2D1::ColorF(0.04f, 0.045f, 0.055f, 0.86f));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + bw, y + bh), 6 * scale_, 6 * scale_), brush_.Get());
    SetBrush(D2D1::ColorF(0.9f, 0.92f, 0.95f, 1.0f));
    dc_->DrawTextLayout(D2D1::Point2F(x + pad, y + pad), layout.Get(), brush_.Get());
    return D2D1::RectF(x, y, x + bw, y + bh);
}

void Hud::ColorBar(const D2D1_RECT_F& bar, uint32_t map, const std::wstring& top, const std::wstring& bottom, const BarMark marks[2])
{
    const float s = scale_, w = bar.right - bar.left, h = bar.bottom - bar.top;
    if (w <= 0 || h <= 0) return;
    const ColorMap m = map < kColorMapCount ? ColorMap(map) : ColorMap::Gray;
    // A dark frame, then the map a row at a time (a solid colour each: SetBrush makes it right on an HDR swap chain).
    SetBrush(D2D1::ColorF(0.04f, 0.045f, 0.055f, 0.8f));
    dc_->FillRectangle(D2D1::RectF(bar.left - 2 * s, bar.top - 2 * s, bar.right + 2 * s, bar.bottom + 2 * s), brush_.Get());
    for (float y = bar.top; y < bar.bottom; y += 1.0f) {
        float rgb[3];
        ColorMapRgb(m, (bar.bottom - y - 0.5f) / h, rgb);
        SetBrush(D2D1::ColorF(rgb[0], rgb[1], rgb[2], 1.0f));
        dc_->FillRectangle(D2D1::RectF(bar.left, y, bar.right, std::min(y + 1.0f, bar.bottom)), brush_.Get());
    }
    SetBrush(D2D1::ColorF(1, 1, 1, 0.45f));
    dc_->DrawRectangle(D2D1::RectF(bar.left - 0.5f, bar.top - 0.5f, bar.right + 0.5f, bar.bottom + 0.5f), brush_.Get(), 1.0f);
    const D2D1_COLOR_F ink(0.9f, 0.92f, 0.95f, 1.0f);
    const float lh = 18 * s, lw = 160 * s;
    Ink(top, mono_.Get(), D2D1::RectF(bar.left - 2 * s, bar.top - 3 * s - lh, bar.left + lw, bar.top - 3 * s), DWRITE_TEXT_ALIGNMENT_LEADING,
        DWRITE_PARAGRAPH_ALIGNMENT_FAR, ink);
    Ink(bottom, mono_.Get(), D2D1::RectF(bar.left - 2 * s, bar.bottom + 3 * s, bar.left + lw, bar.bottom + 3 * s + lh), DWRITE_TEXT_ALIGNMENT_LEADING,
        DWRITE_PARAGRAPH_ALIGNMENT_NEAR, ink);
    for (int i = 0; i < 2; ++i) {
        const BarMark& k = marks[i];
        if (!k.on) continue;
        // The arrow: its tip on the bar's right edge, at the mark's value.
        const float tip = bar.right + 1 * s, back = tip + 8 * s, ay = k.arrowY;
        ComPtr<ID2D1PathGeometry> arrow;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(factory_->CreatePathGeometry(&arrow)) && SUCCEEDED(arrow->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(tip, ay), D2D1_FIGURE_BEGIN_FILLED);
            const D2D1_POINT_2F rest[] = {D2D1::Point2F(back, ay - 5.5f * s), D2D1::Point2F(back, ay + 5.5f * s)};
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
        const float chip = 11 * s, x0 = back + 3 * s, boxH = std::max(chip, tm.height) + 4 * s;
        const float by = k.labelY - boxH / 2, bx1 = x0 + 3 * s + chip + 5 * s + tm.width + 5 * s;
        if (std::fabs(k.labelY - ay) > 1) {
            SetBrush(D2D1::ColorF(1, 1, 1, 0.8f));
            dc_->DrawLine(D2D1::Point2F(back, ay), D2D1::Point2F(x0, k.labelY), brush_.Get(), 1.0f);
        }
        SetBrush(D2D1::ColorF(0.04f, 0.045f, 0.055f, 0.86f));
        dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, by, bx1, by + boxH), 3 * s, 3 * s), brush_.Get());
        const float cx = x0 + 3 * s, cy = k.labelY - chip / 2;
        SetBrush(D2D1::ColorF(k.rgb[0], k.rgb[1], k.rgb[2], 1.0f));
        dc_->FillRectangle(D2D1::RectF(cx, cy, cx + chip, cy + chip), brush_.Get());
        SetBrush(D2D1::ColorF(1, 1, 1, 0.6f));
        dc_->DrawRectangle(D2D1::RectF(cx - 0.5f, cy - 0.5f, cx + chip + 0.5f, cy + chip + 0.5f), brush_.Get(), 1.0f);
        SetBrush(ink);
        dc_->DrawTextLayout(D2D1::Point2F(cx + chip + 5 * s, k.labelY - tm.height / 2), layout.Get(), brush_.Get());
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

void Hud::Toast(const std::wstring& text, float alpha)
{
    const float vw = float(renderer_->Width());
    ComPtr<IDWriteTextLayout> layout;
    ui_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    ui_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), UINT32(text.size()), ui_.Get(), vw, 200, &layout))) return;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    const float pad = 10 * scale_;
    const float x = (vw - m.width) * 0.5f, y = 18 * scale_;
    SetBrush(D2D1::ColorF(0.10f, 0.32f, 0.55f, 0.92f * alpha));
    dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x - pad, y - pad * 0.6f, x + m.width + pad, y + m.height + pad * 0.6f),
                                  6 * scale_, 6 * scale_), brush_.Get());
    SetBrush(D2D1::ColorF(1, 1, 1, alpha));
    dc_->DrawTextLayout(D2D1::Point2F(x, y), layout.Get(), brush_.Get());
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

void Hud::AdjustOverlay(const RECT& square, int xValue, int yValue, int xStart, int yStart, wchar_t xTag, wchar_t yTag)
{
    const float s = scale_;
    const float l = float(square.left), t = float(square.top), r = float(square.right), b = float(square.bottom);
    const float cx = (l + r) * 0.5f, cy = (t + b) * 0.5f, half = (r - l) * 0.5f;  // 100 steps from the centre to an edge
    // Where a value lies on its ruler: the centre is the value the key went down with.
    auto atX = [cx, half, x0 = xStart](int v) { return cx + float(v - x0) / 100.0f * half; };
    auto atY = [cy, half, y0 = yStart](int v) { return cy - float(v - y0) / 100.0f * half; };
    auto snap = [](float p) { return std::floor(p) + 0.5f; };  // a hairline on one pixel column / row
    const float textH = 17.0f * s, tick = 10.0f * s, minor = 5.0f * s, gap = 4.0f * s, labelW = 34.0f * s, valueW = 44.0f * s;
    const D2D1_COLOR_F ink(1, 1, 1, 1), soft(1, 1, 1, 0.8f), guide(1, 1, 1, 0.4f);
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

    // The square, and a guide from each ruler towards the cursor's position: they stop short of the values.
    SetBrush(ink);
    dc_->DrawRectangle(D2D1::RectF(l + 0.5f, t + 0.5f, r - 0.5f, b - 0.5f), brush_.Get(), 1.0f);
    SetBrush(guide);
    dc_->DrawLine(D2D1::Point2F(mx, t + 1.0f), D2D1::Point2F(mx, valueTop - gap), brush_.Get(), 1.0f);
    dc_->DrawLine(D2D1::Point2F(valueLeft + valueW + gap, my), D2D1::Point2F(r - 1.0f, my), brush_.Get(), 1.0f);

    // The rulers: a tick every 10, its number every 50; what lies beyond the square is out of this gesture's reach.
    SetBrush(soft);
    for (int v = -100; v <= 100; v += 10) {
        const bool major = v % 50 == 0;
        const float x = atX(v), y = atY(v);
        if (x >= l && x <= r) {
            const float px = snap(x);
            dc_->DrawLine(D2D1::Point2F(px, b - 1.0f), D2D1::Point2F(px, b - 1.0f - (major ? tick : minor)), brush_.Get(), 1.0f);
            if (major) {
                const D2D1_RECT_F box = D2D1::RectF(px - labelW * 0.5f, numberTop, px + labelW * 0.5f, numberTop + textH);
                if (!meets(box, yBox)) Ink(SignedText(v), mono_.Get(), box, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, soft);
            }
        }
        if (y >= t && y <= b) {
            const float py = snap(y);
            dc_->DrawLine(D2D1::Point2F(l + 1.0f, py), D2D1::Point2F(l + 1.0f + (major ? tick : minor), py), brush_.Get(), 1.0f);
            if (major) {
                // Inside the square (the top one would else sit on the top edge).
                const float top = std::max(t + gap, std::min(py - textH * 0.5f, b - gap - textH));
                const D2D1_RECT_F box = D2D1::RectF(numberLeft, top, numberLeft + labelW, top + textH);
                if (!meets(box, xBox)) Ink(SignedText(v), mono_.Get(), box, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, soft);
            }
        }
    }

    // The values, and on each ruler the mark the cursor lines up with (two pixels, on whole pixels).
    SetBrush(ink);
    dc_->DrawLine(D2D1::Point2F(mx + 0.5f, b - 1.0f), D2D1::Point2F(mx + 0.5f, b - 1.0f - tick - minor), brush_.Get(), 2.0f);
    dc_->DrawLine(D2D1::Point2F(l + 1.0f, my + 0.5f), D2D1::Point2F(l + 1.0f + tick + minor, my + 0.5f), brush_.Get(), 2.0f);
    Ink(std::wstring(1, xTag) + SignedText(xValue), mono_.Get(), xBox, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, ink);
    Ink(std::wstring(1, yTag) + SignedText(yValue), mono_.Get(), yBox, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, ink);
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
        if (SUCCEEDED(sink->Close())) dc_->DrawGeometry(path.Get(), brush_.Get(), width);
    };

    // The veil, the square, its quarters and the diagonal.
    SetBrush(D2D1::ColorF(0, 0, 0, 0.42f));
    dc_->FillRectangle(D2D1::RectF(l, t, r, b), brush_.Get());
    SetBrush(D2D1::ColorF(1, 1, 1, 0.16f));
    for (int k = 1; k < 4; ++k) {
        const float px = std::floor(X(k / 4.0)) + 0.5f, py = std::floor(Y(k / 4.0)) + 0.5f;
        dc_->DrawLine(D2D1::Point2F(px, t + 1.0f), D2D1::Point2F(px, b - 1.0f), brush_.Get(), 1.0f);
        dc_->DrawLine(D2D1::Point2F(l + 1.0f, py), D2D1::Point2F(r - 1.0f, py), brush_.Get(), 1.0f);
    }
    SetBrush(D2D1::ColorF(1, 1, 1, 0.35f));
    dc_->DrawLine(D2D1::Point2F(X(0), Y(0)), D2D1::Point2F(X(1), Y(1)), brush_.Get(), 1.0f, dash_.Get());
    SetBrush(D2D1::ColorF(1, 1, 1, 1));
    dc_->DrawRectangle(D2D1::RectF(l + 0.5f, t + 0.5f, r - 0.5f, b - 0.5f), brush_.Get(), 1.0f);

    // The histogram: one line per plane, its tallest bin between the ends (black and white are often piled up)
    // near the top; a bin above that is cut off there. The bins between the ends are smoothed a little (1 2 3 2 1):
    // the comb of a stretched 8-bit image, or of a ramp, says nothing about where the values lie.
    if (v.bins) {
        static const D2D1_COLOR_F kPlane[3] = {D2D1::ColorF(1.0f, 0.36f, 0.36f, 0.85f), D2D1::ColorF(0.36f, 1.0f, 0.36f, 0.85f),
                                               D2D1::ColorF(0.45f, 0.62f, 1.0f, 0.9f)};
        const bool gray = v.planes == 1;
        for (uint32_t p = 0; p < 3; ++p) {
            if (!(v.planes & (1u << p))) continue;
            const uint32_t* raw = v.bins + p * 256;
            double h[256];
            h[0] = raw[0];
            h[255] = raw[255];
            for (int i = 1; i < 255; ++i) {
                static const double kW[5] = {1, 2, 3, 2, 1};
                double sum = 0, weight = 0;
                for (int k = -2; k <= 2; ++k)
                    if (i + k >= 1 && i + k <= 254) {
                        sum += kW[k + 2] * raw[i + k];
                        weight += kW[k + 2];
                    }
                h[i] = sum / weight;
            }
            double most = 0;
            for (int i = 1; i < 255; ++i) most = std::max(most, h[i]);
            if (most <= 0) most = std::max(h[0], h[255]);
            if (most <= 0) continue;
            std::vector<D2D1_POINT_2F> pts(256);
            for (int i = 0; i < 256; ++i) pts[size_t(i)] = D2D1::Point2F(X((i + 0.5) / 256.0), Y(std::min(1.0, h[i] / most) * 0.9));
            SetBrush(gray ? D2D1::ColorF(1, 1, 1, 0.7f) : kPlane[p]);
            stroke(pts, 1.0f);
        }
    }

    const int columns = std::max(2, int(span) + 1);
    // The channel curves (auto colour leaves its colour part there): thin lines of their colour, no points.
    for (uint32_t c = 0; c < 3; ++c) {
        const Curve* k = v.channels[c];
        if (!k || k->Empty()) continue;
        static const D2D1_COLOR_F kLine[3] = {D2D1::ColorF(1.0f, 0.45f, 0.45f, 0.8f), D2D1::ColorF(0.45f, 1.0f, 0.45f, 0.8f),
                                              D2D1::ColorF(0.55f, 0.7f, 1.0f, 0.85f)};
        std::vector<D2D1_POINT_2F> line;
        line.reserve(size_t(columns));
        for (int i = 0; i < columns; ++i) {
            const double u = double(i) / (columns - 1);
            line.push_back(D2D1::Point2F(X(u), Y(k->At(u))));
        }
        SetBrush(D2D1::ColorF(0, 0, 0, 0.45f));
        stroke(line, 2.5f * s);
        SetBrush(kLine[c]);
        stroke(line, 1.0f * s);
    }

    // The curve: a dark line under a coloured one, so it stands out from the histogram and the image.
    std::vector<D2D1_POINT_2F> pts;
    pts.reserve(size_t(columns));
    for (int i = 0; i < columns; ++i) {
        const double u = double(i) / (columns - 1);
        pts.push_back(D2D1::Point2F(X(u), Y(v.curve ? v.curve->At(u) : u)));
    }
    SetBrush(D2D1::ColorF(0, 0, 0, 0.6f));
    stroke(pts, 4.0f * s);
    const D2D1_COLOR_F ink(v.rgb[0], v.rgb[1], v.rgb[2], 1.0f);
    SetBrush(ink);
    stroke(pts, 2.0f * s);
    {
        static const std::vector<CurvePoint> kEnds = {{0, 0}, {1, 1}};  // a curve not made yet: its ends
        const std::vector<CurvePoint>& points = v.curve && !v.curve->Empty() ? v.curve->points : kEnds;
        const float half = 4.0f * s;
        for (size_t i = 0; i < points.size(); ++i) {
            const CurvePoint& p = points[i];
            const D2D1_RECT_F box = D2D1::RectF(X(p.x) - half, Y(p.y) - half, X(p.x) + half, Y(p.y) + half);
            SetBrush(int(i) == v.hot ? ink : D2D1::ColorF(0, 0, 0, 0.8f));
            dc_->FillRectangle(box, brush_.Get());
            SetBrush(ink);
            dc_->DrawRectangle(box, brush_.Get(), 1.5f * s);
        }
    }

    const float gap = 6.0f * s, textH = 18.0f * s;
    const D2D1_COLOR_F white(1, 1, 1, 1);
    if (!v.title.empty())
        Ink(v.title, ui_.Get(), D2D1::RectF(l + gap, t + gap, r - gap, t + gap + textH), DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, ink);
    if (!v.value.empty())
        Ink(v.value, mono_.Get(), D2D1::RectF(l + gap, b - gap - textH, r - gap, b - gap), DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_FAR, white);
}

void Hud::AdjustRegion(float x0, float y0, float x1, float y1, const std::wstring& label, bool current)
{
    const D2D1_COLOR_F accent(0.45f, 0.85f, 1.0f, current ? 0.95f : 0.55f);
    SetBrush(accent);
    dc_->DrawRectangle(D2D1::RectF(x0 + 0.5f, y0 + 0.5f, x1 - 0.5f, y1 - 0.5f), brush_.Get(), current ? 1.5f : 1.0f);
    if (label.empty()) return;
    mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    mono_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    ComPtr<IDWriteTextLayout> layout;
    const float vw = float(renderer_->Width()), vh = float(renderer_->Height());
    if (FAILED(dwrite_->CreateTextLayout(label.c_str(), UINT32(label.size()), mono_.Get(), vw, 100, &layout))) return;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    // Under the lower-left corner (the selection's own label sits over the upper-left one), or above the region.
    const float lx = std::clamp(x0 + 3.0f, 2.0f, std::max(2.0f, vw - m.width - 10));
    const float ly = std::clamp(y1 + m.height + 6 <= vh ? y1 + 4 : y0 - m.height - 5, 2.0f, std::max(2.0f, vh - m.height - 6));
    SetBrush(D2D1::ColorF(0.04f, 0.05f, 0.06f, 0.85f));
    dc_->FillRectangle(D2D1::RectF(lx - 4, ly - 2, lx + m.width + 4, ly + m.height + 2), brush_.Get());
    SetBrush(accent);
    dc_->DrawTextLayout(D2D1::Point2F(lx, ly), layout.Get(), brush_.Get());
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

} // namespace deneb
