#include "hud.h"

#include <algorithm>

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

void Hud::Panel(const std::wstring& text, int anchor, bool mono)
{
    IDWriteTextFormat* fmt = mono ? mono_.Get() : ui_.Get();
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    ComPtr<IDWriteTextLayout> layout;
    const float vw = float(renderer_->Width()), vh = float(renderer_->Height());
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), UINT32(text.size()), fmt, vw, vh, &layout))) return;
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
