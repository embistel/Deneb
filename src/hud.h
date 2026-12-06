#pragma once
// Direct2D / DirectWrite overlay drawn on the swap chain back buffer (status bar, info, ROI, help, toasts).
// Created after the first frame is presented so it never delays the first image.
#include "renderer.h"

#include <d2d1_1.h>
#include <dwrite.h>

#include <string>

namespace deneb {

class Hud {
public:
    bool Init(Renderer& r, float dpiScale);
    bool Ready() const { return ready_; }
    void SetDpiScale(float s);
    bool Begin();
    void End();

    void StatusBar(const std::wstring& left, const std::wstring& right);
    float StatusBarHeight() const { return 26.0f * scale_; }
    // Multi-line text box; anchor: 0 top-left, 1 top-right, 2 centre.
    void Panel(const std::wstring& text, int anchor, bool mono);
    void CenterMessage(const std::wstring& text, bool error);
    void Toast(const std::wstring& text, float alpha);
    void Selection(float x0, float y0, float x1, float y1, const std::wstring& label);
    // HDR (FP16 scRGB) swap chain: colours are sRGB values meant for SDR white, so they are linearised and
    // scaled to the Windows SDR white level (whiteScale = SDR white / 80 cd/m2). 0 = SDR swap chain.
    void SetWhiteScale(float whiteScale) { whiteScale_ = whiteScale; }

private:
    void BindTarget();
    void ReleaseTarget();
    void SetBrush(const D2D1_COLOR_F& c);

    Renderer* renderer_ = nullptr;
    bool ready_ = false;
    float scale_ = 1.0f;
    float whiteScale_ = 0.0f;
    ComPtr<ID2D1Factory1> factory_;
    ComPtr<ID2D1Device> device_;
    ComPtr<ID2D1DeviceContext> dc_;
    ComPtr<ID2D1Bitmap1> target_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<IDWriteTextFormat> ui_, mono_, big_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1StrokeStyle> dash_;
};

} // namespace deneb
