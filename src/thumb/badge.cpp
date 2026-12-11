#include "thumb/badge.h"

#include "codec/codec.h"
#include "util.h"
#include "xmp.h"

#include <windows.h>
#include <d2d1.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace deneb {

using Microsoft::WRL::ComPtr;

ThumbMarks ReadThumbMarks(const uint8_t* data, size_t size, const std::wstring& name)
{
    ThumbMarks m;
    const FileFormat f = DetectFormat(data, size, ExtensionOf(name));
    if (f == FileFormat::Unknown || f == FileFormat::GZIP || f == FileFormat::ZSTD) return m;
    // EXIF: a TIFF file is the structure itself, JPEG XL keeps it in a box of its own, the rest as Save reads it.
    SourceMeta meta;
    ReadSourceMeta(data, size, name, meta);
    Buffer jxl;
    if (!meta.exif.empty()) m.exif = !DescribeExif(meta.exif.data(), meta.exif.size()).empty();
    else if (f == FileFormat::TIFF) m.exif = !DescribeExif(data, size).empty();
    else if (f == FileFormat::JXL && JxlExif(data, size, jxl)) m.exif = !DescribeExif(jxl.data(), jxl.size()).empty();
    const std::string packet = FindXmpPacket(data, size, name);
    Xmp xmp;
    if (!packet.empty() && xmp.Parse(packet)) m.tags = xmp.Tags().size();
    return m;
}

void DrawThumbBadge(std::vector<uint32_t>& bgra, uint32_t w, uint32_t h, const ThumbMarks& marks)
{
    if ((!marks.exif && marks.tags == 0) || bgra.size() != size_t(w) * h) return;
    const bool plus = marks.tags > 0;
    const float D = std::round(std::max(14.0f, float(std::max(w, h)) * 0.085f));  // the circle's diameter
    const float arm = D * 0.24f, bar = D * 0.14f, gap = D * 0.16f;                  // the "+"
    const float W = plus ? D + gap + 2 * arm : D, margin = std::round(D * 0.3f);
    if (float(h) < D + 2 * margin || float(w) < W + 2 * margin) return;

    ComPtr<ID2D1Factory> d2d;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf()))) return;
    // Drawn by Direct2D on a DIB holding the thumbnail (premultiplied, as Explorer takes it) and copied back.
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = LONG(w);
    bi.bmiHeader.biHeight = -LONG(h);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP dib = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (!dib || !bits) {
        if (dib) DeleteObject(dib);
        if (dc) DeleteDC(dc);
        return;
    }
    std::memcpy(bits, bgra.data(), bgra.size() * 4);
    const HGDIOBJ old = SelectObject(dc, dib);
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    ComPtr<ID2D1DCRenderTarget> rt;
    ComPtr<ID2D1SolidColorBrush> brush;
    const RECT all{0, 0, LONG(w), LONG(h)};
    bool drawn = false;
    if (SUCCEEDED(d2d->CreateDCRenderTarget(&props, &rt)) && SUCCEEDED(rt->BindDC(dc, &all)) &&
        SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &brush))) {
        rt->BeginDraw();
        // The info sign everyone knows: a white disc with a black "i"; point tags in the XMP add a white "+" beside it.
        // Each has a faint dark edge round it, so it shows on a white picture too.
        const float r = D * 0.5f, cx = margin + r, cy = float(h) - margin - r, e = std::max(1.0f, D * 0.06f);
        brush->SetColor(D2D1::ColorF(0, 0, 0, 0.18f));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r + 1.8f * e, r + 1.8f * e), brush.Get());
        brush->SetColor(D2D1::ColorF(0, 0, 0, 0.3f));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r + e, r + e), brush.Get());
        brush->SetColor(D2D1::ColorF(1, 1, 1, 0.96f));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), brush.Get());
        // The "i": a dot over a stem, drawn (crisp at every size, whatever fonts there are).
        const float stem = D * 0.14f;
        brush->SetColor(D2D1::ColorF(0.07f, 0.07f, 0.09f, 1));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy - D * 0.2f), D * 0.085f, D * 0.085f), brush.Get());
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - stem * 0.5f, cy - D * 0.06f, cx + stem * 0.5f, cy + D * 0.27f), stem * 0.3f,
                                                   stem * 0.3f), brush.Get());
        if (plus) {
            const float px = cx + r + gap + arm;
            const auto cross = [&](float grow) {
                const float a = arm + grow, b = bar * 0.5f + grow, k = bar * 0.3f + grow;
                rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(px - a, cy - b, px + a, cy + b), k, k), brush.Get());
                rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(px - b, cy - a, px + b, cy + a), k, k), brush.Get());
            };
            brush->SetColor(D2D1::ColorF(0, 0, 0, 0.18f));
            cross(1.8f * e);
            brush->SetColor(D2D1::ColorF(0, 0, 0, 0.3f));
            cross(e);
            brush->SetColor(D2D1::ColorF(1, 1, 1, 0.96f));
            cross(0);
        }
        drawn = SUCCEEDED(rt->EndDraw());
    }
    GdiFlush();
    if (drawn) std::memcpy(bgra.data(), bits, bgra.size() * 4);
    SelectObject(dc, old);
    DeleteObject(dib);
    DeleteDC(dc);
}

} // namespace deneb
