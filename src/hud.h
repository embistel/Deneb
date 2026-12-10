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
    // Multi-line text box; anchor: 0 top-left, 1 top-right, 2 centre. Returns the box drawn.
    D2D1_RECT_F Panel(const std::wstring& text, int anchor, bool mono);
    void CenterMessage(const std::wstring& text, bool error);
    void Toast(const std::wstring& text, float alpha);
    void Selection(float x0, float y0, float x1, float y1, const std::wstring& label);
    // While B (brightness/contrast) or N (saturation/temperature) is held: a thin white square (half the window's
    // smaller side, the cursor started at its centre). Its bottom edge is the X ruler (xTag: C or S), its left edge
    // the Y ruler (yTag: B or T): white hairlines and ticks in the HUD's font, the value on each ruler under the
    // cursor. xStart/yStart: the values when the key went down; they sit at the centre of the rulers, so nothing jumps.
    void AdjustOverlay(const RECT& square, int xValue, int yValue, int xStart, int yStart, wchar_t xTag, wchar_t yTag);
    // An adjusted region: thin outline and a tag with its values. current: the one being adjusted.
    void AdjustRegion(float x0, float y0, float x1, float y1, const std::wstring& label, bool current);
    // While C is held: the curve being edited, in the square of B/N over a light veil (the image stays in view).
    // Under it the histogram of the image as line graphs (bins: 256 gray or R, then G, then B; planes: which to
    // draw, bit 0 gray / R, bit 1 G, bit 2 B), each scaled to its own tallest bin between the ends: a feel for
    // where the values lie. Then the diagonal, the curve in rgb through its points (hot: the one under the cursor
    // or dragged, filled), the title at the top left and value at the bottom right.
    struct CurveView {
        const uint32_t* bins = nullptr;
        uint32_t planes = 1;
        const Curve* curve = nullptr;  // null or empty: the diagonal
        const Curve* channels[3] = {};  // the composite view: the R, G and B curves under it, thin (null or empty: none)
        float rgb[3] = {1, 1, 1};
        int hot = -1;
        std::wstring title, value;
    };
    void CurveOverlay(const RECT& square, const CurveView& v);
    // View > Display colour map: map (ColorMap, colormap.h) as a vertical bar, its low end at the bottom; top and
    // bottom: the values of its ends, written above and below it. A mark (clipping warning) is a white arrow at
    // arrowY pointing at the bar from its right, then a chip of its colour and its label, centred on labelY.
    struct BarMark { bool on = false; float arrowY = 0, labelY = 0; float rgb[3] = {}; std::wstring label; };
    void ColorBar(const D2D1_RECT_F& bar, uint32_t map, const std::wstring& top, const std::wstring& bottom, const BarMark marks[2]);
    // HDR (FP16 scRGB) swap chain: colours are sRGB values meant for SDR white, so they are linearised and
    // scaled to the Windows SDR white level (whiteScale = SDR white / 80 cd/m2). 0 = SDR swap chain.
    void SetWhiteScale(float whiteScale) { whiteScale_ = whiteScale; }

private:
    void BindTarget();
    void ReleaseTarget();
    void SetBrush(const D2D1_COLOR_F& c);
    // A line of text straight over the image, without a box: a dark edge under it keeps it readable on anything.
    void Ink(const std::wstring& text, IDWriteTextFormat* fmt, const D2D1_RECT_F& box, DWRITE_TEXT_ALIGNMENT align,
             DWRITE_PARAGRAPH_ALIGNMENT paragraph, const D2D1_COLOR_F& colour);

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
