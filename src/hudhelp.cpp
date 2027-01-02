// The quick help (F1): Hud::Help. A black box over the window in white and gray alone, its text and keys given by
// App::DrawHelp. Everything here is laid out in units (a pixel at 100% in a window of 1280 x 720), which HelpCanvas puts
// on whole pixels, so the lines stay thin and sharp at any size.
#include "hud.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace deneb {

namespace {

constexpr float kPad = 22;                    // round the content, inside the box
constexpr float kWide = 1200, kTall = 596;    // the content of the drawn pages
constexpr float kMargin = 6;                  // px at 100% between the box and the window
constexpr float kLargest = 1.25f;             // a unit is never more than this many px at 100%, before kShare
constexpr float kShare = 0.894f;              // of the size that has room: four fifths of its area, the image seen round it
constexpr float kSmallest = 0.78f;            // under this the drawings' text cannot be read: the pages as lists
constexpr float kListWide = 660;              // the lists' width, as few units as they are laid out in
constexpr float kHeader = 52;                 // from the content's top to what is under the pages' names
constexpr float kCapH = 19, kRowH = 25, kTitleH = 27;
// The grays: what a key does, text, a key's name, what is not in use; lines the same way.
constexpr float kInk = 0.96f, kText = 0.84f, kDim = 0.60f, kFaint = 0.34f;
constexpr float kLine = 0.46f, kLineFaint = 0.19f;

D2D1_COLOR_F Gray(float g, float a = 1.0f) { return D2D1::ColorF(g, g, g, a); }

const wchar_t* const kPages[3] = {L"Keys & mouse", L"Files", L"Brightness & colour"};

}  // namespace

// Units to pixels, and the pieces the pages are made of.
struct Hud::HelpCanvas {
    Hud& h;
    float s = 1, ox = 0, oy = 0;  // px a unit; the content's top left

    float X(float x) const { return std::round(ox + x * s); }
    float Y(float y) const { return std::round(oy + y * s); }
    float Pen(float w = 1.0f) const { return std::max(1.0f, std::round(w * s)); }
    D2D1_RECT_F R(float x, float y, float w, float ht) const { return D2D1::RectF(X(x), Y(y), X(x + w), Y(y + ht)); }
    IDWriteTextFormat* F(int font) const { return h.helpFonts_[font].Get(); }

    void Box(float x, float y, float w, float ht, float radius, const D2D1_COLOR_F& fill, const D2D1_COLOR_F& line, float width = 1.0f) const
    {
        D2D1_RECT_F r = R(x, y, w, ht);
        const float p = Pen(width), rr = radius * s;
        if (fill.a > 0) {
            h.SetBrush(fill);
            h.dc_->FillRoundedRectangle(D2D1::RoundedRect(r, rr, rr), h.brush_.Get());
        }
        if (line.a > 0) {
            r = D2D1::RectF(r.left + p * 0.5f, r.top + p * 0.5f, r.right - p * 0.5f, r.bottom - p * 0.5f);
            h.SetBrush(line);
            h.dc_->DrawRoundedRectangle(D2D1::RoundedRect(r, rr, rr), h.brush_.Get(), p);
        }
    }
    void Line(float x0, float y0, float x1, float y1, const D2D1_COLOR_F& c, float width = 1.0f, ID2D1StrokeStyle* style = nullptr) const
    {
        const float p = Pen(width), half = std::fmod(p, 2.0f) * 0.5f;  // (an odd width: on the pixels' middles)
        h.SetBrush(c);
        h.dc_->DrawLine(D2D1::Point2F(X(x0) + half, Y(y0) + half), D2D1::Point2F(X(x1) + half, Y(y1) + half), h.brush_.Get(), p, style);
    }
    void Circle(float x, float y, float r, const D2D1_COLOR_F& c, float width = 0, ID2D1StrokeStyle* style = nullptr) const  // width 0: filled
    {
        const D2D1_ELLIPSE e = D2D1::Ellipse(D2D1::Point2F(ox + x * s, oy + y * s), r * s, r * s);
        h.SetBrush(c);
        if (width > 0) h.dc_->DrawEllipse(e, h.brush_.Get(), Pen(width), style);
        else h.dc_->FillEllipse(e, h.brush_.Get());
    }
    void Path(std::initializer_list<D2D1_POINT_2F> pts, const D2D1_COLOR_F& c, float width = 1.0f) const
    {
        std::vector<D2D1_POINT_2F> px;
        for (const D2D1_POINT_2F& p : pts) px.push_back(D2D1::Point2F(ox + p.x * s, oy + p.y * s));
        h.SetBrush(c);
        h.Polyline(px, Pen(width), h.round_.Get());
    }
    void Text(const std::wstring& t, int font, float x, float y, float w, float ht, float gray,
              DWRITE_TEXT_ALIGNMENT across = DWRITE_TEXT_ALIGNMENT_LEADING,
              DWRITE_PARAGRAPH_ALIGNMENT down = DWRITE_PARAGRAPH_ALIGNMENT_CENTER) const
    {
        h.Text(t, F(font), R(x, y, w, ht), across, down, Gray(gray));
    }
    float Width(const std::wstring& t, int font) const { return h.TextSize(t, F(font)).width / s; }
    float Height(const std::wstring& t, int font, float w) const  // wrapped in w
    {
        ComPtr<IDWriteTextLayout> layout;
        DWRITE_TEXT_METRICS m{};
        if (t.empty() || FAILED(h.dwrite_->CreateTextLayout(t.c_str(), UINT32(t.size()), F(font), std::max(1.0f, w * s), 4096, &layout))) return 0;
        layout->GetMetrics(&m);
        return m.height / s;
    }

    float CapWidth(const std::wstring& key) const { return std::max(kCapH, Width(key, kHfCap) + 11); }
    float Cap(const std::wstring& key, float x, float mid) const  // a key, centred on mid; its width
    {
        const float w = CapWidth(key);
        Box(x, mid - kCapH * 0.5f, w, kCapH, 4, Gray(1, 0.10f), Gray(kLine));
        Text(key, kHfCap, x, mid - kCapH * 0.5f, w, kCapH - 1, kInk, DWRITE_TEXT_ALIGNMENT_CENTER);
        return w;
    }
    float CapsWidth(const HelpRow& r) const
    {
        float w = 0;
        for (const std::wstring& k : r.keys) w += CapWidth(k) + (w > 0 ? 4 : 0);
        return w;
    }
    // The text of a group's rows starts in one column, after its widest keys (of w at most half).
    float KeyColumn(const std::vector<HelpRow>& rows, float w) const
    {
        float keys = 0;
        for (const HelpRow& r : rows) keys = std::max(keys, CapsWidth(r));
        return std::min(keys, w * 0.5f) + 10;
    }
    float RowHeight(const HelpRow& r, float w, float keys) const
    {
        const float left = r.keys.empty() ? 0.0f : std::max(keys, CapsWidth(r) + 10);  // (as Row has it; no key: a line of text alone)
        return std::max(kRowH, Height(r.text, kHfText, w - left) + 8);
    }
    void Row(const HelpRow& r, float x, float y, float w, float keys, float ht) const
    {
        float at = x;
        for (const std::wstring& k : r.keys) at += Cap(k, at, y + kRowH * 0.5f) + 4;
        const float left = r.keys.empty() ? x : std::max(x + keys, at + 6);  // (keys wider than their column: after them)
        Text(r.text, kHfText, left, y + 3.5f, x + w - left, ht, kText, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }
    void Title(const std::wstring& t, float x, float y, float w) const
    {
        Text(t, kHfHead, x, y, w, 18, kInk);
        Line(x, y + 20, x + w, y + 20, Gray(kLineFaint));
    }
    float Group(const HelpGroup& g, float x, float y, float w) const  // where it ends
    {
        Title(g.title, x, y, w);
        y += kTitleH;
        const float keys = KeyColumn(g.rows, w);
        for (const HelpRow& r : g.rows) {
            const float ht = RowHeight(r, w, keys);
            Row(r, x, y, w, keys, ht);
            y += ht;
        }
        return y;
    }

    void Header(const HelpView& v, float w) const
    {
        float x = 0;
        for (int i = 0; i < 3; ++i) {  // the pages' names, the one shown white
            const bool on = i + 1 == v.page;
            const float tw = Width(kPages[i], kHfHead) + 22;
            Box(x, 0, tw, 27, 5, on ? Gray(kInk) : Gray(0, 0), on ? Gray(0, 0) : Gray(kLineFaint));
            Text(kPages[i], kHfHead, x, 0, tw, 26, on ? 0.0f : kDim, DWRITE_TEXT_ALIGNMENT_CENTER);
            x += tw + 6;
        }
        // At the right end: what the help's key does next, and what closes it.
        const bool last = v.page == 3;
        float right = w;
        const auto hint = [&](std::initializer_list<const std::wstring*> keys, const wchar_t* text) {
            const float tw = Width(text, kHfSmall);
            right -= tw;
            Text(text, kHfSmall, right, 0, tw + 4, 26, kDim);
            right -= 6;
            for (const std::wstring* k : keys)
                if (!k->empty()) {
                    right -= CapWidth(*k);
                    Cap(*k, right, 13.5f);
                    right -= 4;
                }
            right -= 12;
        };
        if (last) {
            hint({&v.closeKey, &v.nextKey}, L"Close");
        } else {
            if (!v.closeKey.empty()) hint({&v.closeKey}, L"Close");
            if (!v.nextKey.empty()) hint({&v.nextKey}, L"Next page");
        }
        Line(0, 38, w, 38, Gray(kLineFaint));
    }

    // Page 1: the keyboard over the whole width, the mouse and the often used under it.
    void Keyboard(const HelpView& v) const
    {
        float columns = 1, rows = 1;
        for (const HelpKey& k : v.keys) columns = std::max(columns, k.x + k.w), rows = std::max(rows, k.y + k.h);
        constexpr float kGap = 5;
        const float u = (kWide + kGap) / columns;
        for (const HelpKey& k : v.keys) {
            const float x = k.x * u, y = kHeader + k.y * u, w = k.w * u - kGap, ht = k.h * u - kGap;
            const bool used = !k.label.empty();
            if (k.held) Box(x, y, w, ht, 5, Gray(kInk), Gray(0, 0));
            else Box(x, y, w, ht, 5, Gray(1, used ? 0.10f : 0.0f), Gray(used || k.modifier ? kLine : kLineFaint));
            Text(k.name, kHfCap, x + 5, y + 3, w - 7, 15, k.held ? 0.0f : used || k.modifier ? kDim : kFaint);
            // Two lines at the cap's foot; a longer name (a menu item given a key) from its start, as many lines as fit.
            const float line = Height(L"A", kHfLabel, w), room = std::floor((ht - 19) / line) * line;  // (under the key's name)
            const bool fits = Height(k.label, kHfLabel, w - 7) <= room + 0.5f;  // ("Brightness" just goes in on one line)
            Text(k.label, kHfLabel, x + 5, y + ht - 3 - room, w - 7, room, kInk, DWRITE_TEXT_ALIGNMENT_LEADING,
                 fits ? DWRITE_PARAGRAPH_ALIGNMENT_FAR : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        }
        const float top = kHeader + rows * u + 13;
        Mouse(v, 290, top);
        if (v.groups.empty()) return;
        // The often used in two columns, filled downwards.
        const HelpGroup& g = v.groups[0];
        constexpr float kLeft = 640, kColumn = (kWide - kLeft - 24) * 0.5f;
        Title(g.title, kLeft, top, kWide - kLeft);
        const size_t n = std::min<size_t>(g.rows.size(), 8), half = (n + 1) / 2;
        for (int c = 0; c < 2; ++c) {
            const std::vector<HelpRow> part(g.rows.begin() + ptrdiff_t(c ? half : 0), g.rows.begin() + ptrdiff_t(c ? n : half));
            const float x = kLeft + float(c) * (kColumn + 24), keys = KeyColumn(part, kColumn * 1.3f);
            for (size_t i = 0; i < part.size(); ++i) Row(part[i], x, top + kTitleH + float(i) * kRowH, kColumn, keys, kRowH);
        }
    }

    // The mouse, its middle at cx, with a line from each part to what it does.
    void Mouse(const HelpView& v, float cx, float y) const
    {
        constexpr float kW = 76, kH = 122, kButtons = 66;  // the buttons' lower edge
        const float x = cx - kW * 0.5f, axis = std::floor(cx);
        Box(x, y, kW, kH, 37, Gray(1, 0.10f), Gray(kDim), 1.4f);
        Line(x, y + kButtons, x + kW, y + kButtons, Gray(kLine));
        Line(axis, y, axis, y + kButtons, Gray(kLine));
        Box(cx - 7, y + 12, 14, 38, 7, Gray(0.05f), Gray(kInk), 1.4f);
        for (float sy : {72.0f, 88.0f}) Box(x - 4, y + sy, 7, 14, 3, Gray(0.05f), Gray(kDim), 1.2f);
        struct Spot { int gesture; float textY, dotX, dotY; };
        const Spot spots[] = {{kMouseLeft, 22, -22, 22}, {kMouseDouble, 48, -22, 48}, {kMouseSide, 87, -39, 87},
                              {kMouseWheel, 22, 0, 22},  {kMouseMiddle, 42, 0, 42},   {kMouseRight, 62, 22, 58}};
        for (const Spot& p : spots) {
            const HelpRow& r = v.mouse[p.gesture];
            const std::wstring input = r.keys.empty() ? std::wstring() : r.keys[0];
            const bool left = p.gesture <= kMouseSide, used = !r.text.empty();
            const float side = left ? cx - 62 : cx + 62, ty = y + p.textY, iw = Width(input, kHfSmall);
            const std::wstring text = used ? r.text : L"\u2013";
            const float tw = Width(text, kHfText);
            Line(side, ty, cx + p.dotX, y + p.dotY, Gray(kLine));
            Circle(cx + p.dotX, y + p.dotY, 2.4f, Gray(kInk));
            if (left) {
                Text(text, kHfText, side - 6 - tw, ty - 10, tw + 4, 19, used ? kInk : kFaint);
                Text(input, kHfSmall, side - 6 - tw - 9 - iw, ty - 10, iw + 4, 20, kDim);
            } else {
                Text(input, kHfSmall, side + 6, ty - 10, iw + 4, 20, kDim);
                Text(text, kHfText, side + 6 + iw + 9, ty - 10, tw + 4, 19, used ? kInk : kFaint);
            }
        }
    }

    // Page 2's drawing: a window, its picture, the browse list along its edge.
    void ListDrawing(float x, float y, float w, float ht, int edge) const
    {
        Box(x, y, w, ht, 5, Gray(0.05f), Gray(kLine));
        const auto at = [&](float px, float py) { return D2D1::Point2F(x + px * w, y + py * ht); };
        Path({at(0.04f, 0.86f), at(0.34f, 0.42f), at(0.52f, 0.68f), at(0.70f, 0.34f), at(0.96f, 0.86f)}, Gray(0.26f), 1.4f);
        Circle(x + w * 0.50f, y + ht * 0.24f, 11, Gray(0.26f), 1.4f);
        const bool upright = edge <= 1;  // at the left or right
        const float along = upright ? ht : w, step = upright ? 1.0f : 1.35f;
        for (int i : {-2, 2, -1, 1, 0}) {
            const float size = i ? 27.0f : 46.0f, off = i ? (i < 0 ? -1.0f : 1.0f) * (43 + 33 * float(std::abs(i) - 1)) * step : 0.0f;
            const float a = along * 0.5f + off - size * 0.5f;
            const float px = upright ? (edge == 0 ? x + 12 : x + w - 12 - size) : x + a;
            const float py = upright ? y + a : (edge == 2 ? y + 12 : y + ht - 12 - size);
            Box(px, py, size, size, 3, Gray(i ? 0.14f : 0.30f), Gray(i ? kDim : 1.0f), i ? 1.0f : 1.8f);
            if (!upright) continue;
            for (int k = 0; k < (i ? 1 : 3); ++k) {  // its name (the highlighted one's lines) as bars
                const float bw = i ? 34.0f : k == 0 ? 62.0f : k == 1 ? 40.0f : 50.0f;
                const float bx = edge == 0 ? px + size + 9 : px - 9 - bw, by = py + size * 0.5f + (i ? 0.0f : float(k - 1) * 11) - 1.5f;
                Box(bx, by, bw, 3, 1.5f, Gray(i ? 0.42f : k ? 0.55f : kInk), Gray(0, 0));
            }
        }
    }

    // Page 3's drawings, a panel each: what is moved in it.
    void ToolDrawing(int tool, float x, float y, float d) const
    {
        const float mx = x + d * 0.5f, my = y + d * 0.5f;
        const auto at = [&](float px, float py) { return D2D1::Point2F(x + px * d, y + py * d); };
        const auto knob = [&](float px, float py) {
            Circle(x + px * d, y + py * d, 6, Gray(0));
            Circle(x + px * d, y + py * d, 6, Gray(1), 1.8f);
        };
        if (tool != 2) Box(x, y, d, d, 2, Gray(0.05f), Gray(kDim), 1.2f);
        if (tool == 0) {
            Line(mx, y, mx, y + d, Gray(kFaint), 1, h.dash_.Get());
            Line(x, my, x + d, my, Gray(kFaint), 1, h.dash_.Get());
            Line(mx, my, x + d * 0.70f, y + d * 0.32f, Gray(kDim));
            knob(0.70f, 0.32f);
            Text(L"\u2191 brightness", kHfSmall, mx + 5, y + 4, d * 0.5f, 16, kDim);
            Text(L"contrast \u2192", kHfSmall, x, my + 3, d - 6, 16, kDim, DWRITE_TEXT_ALIGNMENT_TRAILING);
        } else if (tool == 1) {
            Path({at(0.03f, 0.97f), at(0.12f, 0.90f), at(0.22f, 0.62f), at(0.32f, 0.54f), at(0.44f, 0.66f), at(0.56f, 0.60f), at(0.68f, 0.74f),
                  at(0.82f, 0.88f), at(0.97f, 0.95f)}, Gray(kFaint), 1.2f);
            Line(x, my, x + d, my, Gray(kFaint), 1, h.dash_.Get());
            const float hx[3] = {0.16f, 0.48f, 0.84f}, hy[3] = {0.40f, 0.50f, 0.28f};
            for (int i = 0; i < 3; ++i) Line(x + hx[i] * d, y + hy[i] * d, x + hx[i] * d, y + d, Gray(kDim), 1, h.dash_.Get());
            for (int i = 0; i < 3; ++i) knob(hx[i], hy[i]);
            const wchar_t* const names[3] = {L"black", L"mid", L"white"};
            for (int i = 0; i < 3; ++i) Text(names[i], kHfSmall, x + hx[i] * d - 25, y + 3, 50, 15, kDim, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else if (tool == 2) {
            const float r = d * 0.5f - 2;
            Circle(mx, my, r, Gray(kDim), 5);
            Circle(mx, my, r * 0.52f, Gray(kDim), 1.2f, h.dash_.Get());
            Line(mx, my, x + d * 0.60f, y + d * 0.36f, Gray(kDim));
            knob(0.60f, 0.36f);
            knob(0.5f + 0.485f * 0.766f, 0.5f - 0.485f * 0.643f);
            Text(L"hue", kHfSmall, mx - 30, y + 9, 60, 16, kDim, DWRITE_TEXT_ALIGNMENT_CENTER);
            Text(L"saturation", kHfSmall, mx - 40, my + r * 0.52f + 1, 80, 15, kDim, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            Path({at(0.02f, 0.98f), at(0.98f, 0.02f)}, Gray(kFaint));
            Path({at(0.01f, 0.99f), at(0.10f, 0.94f), at(0.19f, 0.86f), at(0.28f, 0.74f), at(0.37f, 0.60f), at(0.46f, 0.45f), at(0.55f, 0.33f),
                  at(0.64f, 0.235f), at(0.73f, 0.165f), at(0.82f, 0.105f), at(0.91f, 0.05f), at(0.99f, 0.01f)}, Gray(kInk), 1.6f);
            knob(0.28f, 0.74f);
            knob(0.64f, 0.235f);
        }
    }

    // ... and of the classic ones: their sliders, w wide, in the height of the others.
    void SliderDrawing(int tool, float x, float y, float w, float tall) const
    {
        static const struct Row { const wchar_t* name; float at, zero; } kLight[] = {{L"brightness", 0.2f, 0}, {L"contrast", 0.35f, 0}},
            kTone[] = {{L"exposure", 0.1f, 0}, {L"black", -0.86f, -1}, {L"gamma", 0.15f, 0}, {L"white", 0.8f, 1},
            {L"shadows", 0.45f, 0}, {L"midtones", 0, 0}, {L"highlights", -0.35f, 0}},
            kColor[] = {{L"temperature", 0.18f, 0}, {L"tint", 0, 0}, {L"red", 0.12f, 0}, {L"green", 0, 0}, {L"blue", -0.15f, 0}, {L"hue", 0, 0}, {L"saturation", 0.2f, 0}};
        constexpr float kName = 74;
        const Row* const rows = tool == 0 ? kLight : tool == 1 ? kTone : kColor;
        const int count = tool == 0 ? int(std::size(kLight)) : tool == 1 ? int(std::size(kTone)) : int(std::size(kColor));
        const float pitch = std::min(tall / float(count), 34.0f);
        for (int i = 0; i < count; ++i) {
            const float at = y + pitch * (float(i) + 0.5f);
            const float from = x + kName, to = x + w, mid = (from + to) * 0.5f, half = (to - from) * 0.5f, knob = mid + rows[i].at * half, zero = mid + rows[i].zero * half;
            Text(rows[i].name, kHfSmall, x, at - 8, kName, 16, kDim);
            Line(from, at, to, at, Gray(kLine));
            Line(zero, at - 4, zero, at + 4, Gray(kLine));
            if (knob != zero) Line(zero, at, knob, at, Gray(kInk), 1.8f);
            Circle(knob, at, 6, Gray(0));
            Circle(knob, at, 6, Gray(1), 1.8f);
        }
    }

    void Drawn(const HelpView& v) const
    {
        if (v.page == 1) return Keyboard(v);
        if (v.page == 2) {
            constexpr float kColumns[3] = {0, 385, 815}, kWidths[3] = {330, 380, 385};
            float y[3] = {kHeader, kHeader, kHeader};
            ListDrawing(0, kHeader, kWidths[0], 200, v.edge);
            const float ht = Height(v.intro, kHfText, kWidths[0]);
            Text(v.intro, kHfText, 0, kHeader + 211, kWidths[0], ht + 4, kText, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            y[0] += 211 + ht + 18;
            for (size_t i = 0; i < v.groups.size(); ++i) {
                const int c = std::clamp(v.groups[i].column, 0, 2);
                y[c] = Group(v.groups[i], kColumns[c], y[c], kWidths[c]) + 16;
            }
            return;
        }
        constexpr float kCard = 282, kDraw = 206;
        for (int i = 0; i < 4; ++i) {
            const HelpTool& t = v.tools[i];
            if (t.title.empty()) continue;
            const float x = float(i) * (kCard + 24);
            const float cap = t.key.empty() ? 0.0f : Cap(t.key, x, kHeader + 10) + 9;
            Text(t.title, kHfHead, x + cap, kHeader, kCard - cap, 19, kInk);
            if (v.classic && i < 3) SliderDrawing(i, x, kHeader + 30, kCard - 24, kDraw);
            else ToolDrawing(i, x, kHeader + 30, kDraw);
            Text(t.text, kHfText, x, kHeader + 30 + kDraw + 9, kCard - 10, 72, kText, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        }
        constexpr float kColumn = (kWide - 2 * 36) / 3;
        for (size_t i = 0; i < v.groups.size() && i < 3; ++i) Group(v.groups[i], float(i) * (kColumn + 36), kHeader + kDraw + 132, kColumn);
    }
};

void Hud::Help(const HelpView& v)
{
    const float now[4] = {float(renderer_->Width()), float(renderer_->Height()), scale_, whiteScale_};
    if (!helpBitmap_ || !std::equal(now, now + 4, helpFor_) || !(v == helpShown_)) {
        std::copy(now, now + 4, helpFor_);
        helpShown_ = v;
        helpBitmap_.Reset();
        DrawHelpPage(v);
    }
    if (!helpBitmap_) return;
    const D2D1_SIZE_F size = helpBitmap_->GetSize();
    dc_->DrawBitmap(helpBitmap_.Get(), D2D1::RectF(helpAt_.x, helpAt_.y, helpAt_.x + size.width, helpAt_.y + size.height), 1.0f,
        D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
}

void Hud::DrawHelpPage(const HelpView& v)
{
    const float vw = float(renderer_->Width()), vh = float(renderer_->Height()) - v.bottom;
    const float room = 2 * kMargin * scale_, boxW = kWide + 2 * kPad, boxH = kTall + 2 * kPad;
    const auto fonts = [&](float s) {  // made for the size the box has here, again as that changes
        if (s == helpSize_ && helpFonts_[0]) return true;
        helpSize_ = s;
        static const struct { DWRITE_FONT_WEIGHT weight; float size; bool wrap; } kFonts[kHelpFonts] = {
            {DWRITE_FONT_WEIGHT_SEMI_BOLD, 13, false}, {DWRITE_FONT_WEIGHT_NORMAL, 11, false}, {DWRITE_FONT_WEIGHT_NORMAL, 11.2f, true},
            {DWRITE_FONT_WEIGHT_NORMAL, 13, true}, {DWRITE_FONT_WEIGHT_NORMAL, 12, false}};
        for (int i = 0; i < kHelpFonts; ++i) {
            helpFonts_[i].Reset();
            if (FAILED(dwrite_->CreateTextFormat(L"Segoe UI", nullptr, kFonts[i].weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                    kFonts[i].size * s, L"", &helpFonts_[i])))
                return false;
            helpFonts_[i]->SetWordWrapping(kFonts[i].wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        return true;
    };
    HelpCanvas c{*this};
    const float most = std::min({(vw - room) / boxW, (vh - room) / boxH, kLargest * scale_}), least = kSmallest * scale_;
    const bool drawn = most >= least;
    c.s = std::max(most * kShare, least);
    float w = kWide, ht = kTall;

    // Too small for the drawings: everything as rows, in columns filled downwards, the text made smaller until they fit.
    struct Item { const HelpGroup* title; const HelpRow* row; float height, keys; };
    std::vector<HelpGroup> list;
    std::vector<Item> items;
    const int columns = v.page == 1 ? 3 : 2;
    constexpr float kBetween = 22;
    const auto columnW = [&] { return (w - kBetween * float(columns - 1)) / float(columns); };
    // Goes through the items in columns of height ht, each to put (null: none); false: they do not fit.
    const auto flow = [&](const std::function<void(const Item&, float x, float y)>& put) {
        int at = 0;
        float y = 0;
        for (size_t i = 0; i < items.size(); ++i) {
            if (y > 0 && items[i].title) y += 7;
            const float need = items[i].height + (items[i].title && i + 1 < items.size() ? items[i + 1].height : 0);  // (no title at a foot)
            if (y > 0 && y + need > ht - kHeader) {
                y = 0;
                if (++at >= columns) return false;
            }
            if (put) put(items[i], float(at) * (columnW() + kBetween), kHeader + y);
            y += items[i].height;
        }
        return true;
    };
    if (!drawn) {
        if (v.page == 1) {
            HelpGroup keys{L"Keys"}, mouse{L"Mouse"};
            HelpRow* zoom = nullptr;
            std::wstring from, last;  // the zoom keys' first and the latest
            keys.rows.reserve(v.keys.size());  // (zoom points into it)
            for (const HelpKey& k : v.keys) {
                if (k.label.empty()) continue;
                // Keys of one action on one line, the zoom levels (100% .. 12800%) too.
                const auto same = std::find_if(keys.rows.begin(), keys.rows.end(), [&](const HelpRow& r) { return r.text == k.label; });
                if (k.label.back() == L'%' && zoom && k.name.size() == 1 && last.size() == 1 && k.name[0] == last[0] + 1) {
                    last = k.name;
                    zoom->keys = {from + L" \u2026 " + last};
                    zoom->text = zoom->text.substr(0, zoom->text.find(L' ')) + L" \u2026 " + k.label;
                } else if (same != keys.rows.end()) {
                    same->keys.push_back(k.name);
                } else {
                    keys.rows.push_back({{k.name}, k.label});
                    if (k.label.back() == L'%') zoom = &keys.rows.back(), from = last = k.name;
                }
            }
            for (const HelpRow& r : v.mouse)
                if (!r.text.empty()) mouse.rows.push_back(r);
            list = {std::move(keys), std::move(mouse)};
        } else if (v.page == 3) {
            HelpGroup tools{L"The panels"};
            for (const HelpTool& t : v.tools)
                if (!t.title.empty()) tools.rows.push_back({t.key.empty() ? std::vector<std::wstring>{} : std::vector<std::wstring>{t.key}, t.title + L". " + t.text});
            list.push_back(std::move(tools));
        }
        list.insert(list.end(), v.groups.begin(), v.groups.end());
        const float px = vw - room, py = vh - room;
        c.s = std::min(px / (kListWide + 2 * kPad), scale_);
        for (int tries = 0;; ++tries) {
            if (!fonts(c.s)) return;
            w = px / c.s - 2 * kPad;
            items.clear();
            for (const HelpGroup& g : list) {
                items.push_back({&g, nullptr, kTitleH, 0});
                const float keys = c.KeyColumn(g.rows, columnW());
                for (const HelpRow& r : g.rows) items.push_back({nullptr, &r, c.RowHeight(r, columnW(), keys), keys});
            }
            const float tallest = py / c.s - 2 * kPad;
            for (ht = std::min(tallest, 180.0f); ht < tallest && !flow(nullptr); ht = std::min(tallest, ht + 12)) {}
            if (tries >= 7 || flow(nullptr)) break;
            c.s *= 0.93f;
        }
    }
    if (!fonts(c.s)) return;
    c.ox = std::round((vw - (w + 2 * kPad) * c.s) * 0.5f + kPad * c.s);
    c.oy = std::round((vh - (ht + 2 * kPad) * c.s) * 0.5f + kPad * c.s);
    // Its own bitmap, a pixel or two larger than the box all round, on whole pixels of the window.
    helpAt_ = D2D1::Point2F(std::floor(c.ox - kPad * c.s) - 1, std::floor(c.oy - kPad * c.s) - 1);
    const D2D1_SIZE_U size = D2D1::SizeU(UINT32(std::max(1.0f, std::ceil((w + 2 * kPad) * c.s) + 3)), UINT32(std::max(1.0f, std::ceil((ht + 2 * kPad) * c.s) + 3)));
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(target_->GetPixelFormat().format, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    if (FAILED(dc_->CreateBitmap(size, nullptr, 0, &props, &helpBitmap_))) return;
    c.ox -= helpAt_.x;
    c.oy -= helpAt_.y;
    dc_->SetTarget(helpBitmap_.Get());
    dc_->Clear(D2D1::ColorF(0, 0, 0, 0));
    c.Box(-kPad, -kPad, w + 2 * kPad, ht + 2 * kPad, 8, Gray(0, 0.93f), Gray(1, 0.18f));
    c.Header(v, w);
    if (drawn) c.Drawn(v);
    else
        flow([&](const Item& i, float x, float y) {
            if (i.title) c.Title(i.title->title, x, y, columnW());
            else c.Row(*i.row, x, y, columnW(), i.keys, i.height);
        });
    dc_->SetTarget(target_.Get());
}

}  // namespace deneb
