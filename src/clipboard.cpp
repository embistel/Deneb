#include "clipboard.h"

#include "codec/codec.h"

#include <algorithm>
#include <vector>

namespace deneb {

void RenderDisplay8(const Image& img, const ViewState& v, std::vector<uint8_t>& rgb)
{
    rgb.resize(size_t(img.width) * img.height * 3);
    const uint32_t ch = img.channels;
    float inv[4];
    for (int c = 0; c < 4; ++c) {
        float r = v.hi[c] - v.lo[c];
        inv[c] = std::fabs(r) > 1e-20f ? 1.0f / r : 1e20f;
    }
    const float alphaMax = float(img.NominalMax());
    ParallelRange(img.height, 16, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y)
            for (uint32_t x = 0; x < img.width; ++x) {
                float s[4];
                for (uint32_t c = 0; c < 4; ++c) s[c] = c < ch ? float(img.Sample(x, uint32_t(y), c)) : 0;
                float n[4];
                if (ch == 1) { n[0] = n[1] = n[2] = s[0]; n[3] = alphaMax; }
                else if (ch == 2) { n[0] = n[1] = n[2] = s[0]; n[3] = s[1]; }
                else { n[0] = s[0]; n[1] = s[1]; n[2] = s[2]; n[3] = s[3]; }
                for (int c = 0; c < 4; ++c) n[c] = std::clamp((n[c] - v.lo[c]) * inv[c], 0.0f, 1.0f);
                float out[3];
                if (v.channelMode == 0) {
                    const bool alpha = img.srcChannels == 2 || img.srcChannels == 4;
                    for (int c = 0; c < 3; ++c) out[c] = alpha ? n[c] * n[3] + (1 - n[3]) : n[c];  // over white
                } else {
                    out[0] = out[1] = out[2] = n[v.channelMode - 1];
                }
                uint8_t* d = rgb.data() + (y * img.width + x) * 3;
                for (int c = 0; c < 3; ++c) d[c] = uint8_t(out[c] * 255.0f + 0.5f);
            }
    });
}

bool CopyToClipboard(HWND hwnd, const Image& img, const ViewState& v, std::string& err)
{
    std::vector<uint8_t> rgb;
    RenderDisplay8(img, v, rgb);
    const size_t pitch = (size_t(img.width) * 3 + 3) & ~size_t(3);
    const size_t dibBytes = sizeof(BITMAPINFOHEADER) + pitch * img.height;
    HGLOBAL hDib = GlobalAlloc(GMEM_MOVEABLE, dibBytes);
    if (!hDib) { err = "out of memory"; return false; }
    {
        auto* p = static_cast<uint8_t*>(GlobalLock(hDib));
        BITMAPINFOHEADER bih{};
        bih.biSize = sizeof(bih);
        bih.biWidth = LONG(img.width);
        bih.biHeight = LONG(img.height);  // bottom-up
        bih.biPlanes = 1;
        bih.biBitCount = 24;
        bih.biCompression = BI_RGB;
        bih.biSizeImage = DWORD(pitch * img.height);
        std::memcpy(p, &bih, sizeof(bih));
        uint8_t* bits = p + sizeof(bih);
        for (uint32_t y = 0; y < img.height; ++y) {
            const uint8_t* s = rgb.data() + size_t(img.height - 1 - y) * img.width * 3;
            uint8_t* d = bits + size_t(y) * pitch;
            for (uint32_t x = 0; x < img.width; ++x) { d[x * 3] = s[x * 3 + 2]; d[x * 3 + 1] = s[x * 3 + 1]; d[x * 3 + 2] = s[x * 3]; }
            std::memset(d + size_t(img.width) * 3, 0, pitch - size_t(img.width) * 3);
        }
        GlobalUnlock(hDib);
    }
    HGLOBAL hPng = nullptr;
    Buffer png;
    std::string perr;
    if (img.type != PixelType::F32 && EncodePng(img, png, perr)) {
        hPng = GlobalAlloc(GMEM_MOVEABLE, png.size());
        if (hPng) {
            std::memcpy(GlobalLock(hPng), png.data(), png.size());
            GlobalUnlock(hPng);
        }
    }
    if (!OpenClipboard(hwnd)) {
        GlobalFree(hDib);
        if (hPng) GlobalFree(hPng);
        err = "clipboard is busy";
        return false;
    }
    EmptyClipboard();
    SetClipboardData(CF_DIB, hDib);
    if (hPng) SetClipboardData(RegisterClipboardFormatW(L"PNG"), hPng);
    CloseClipboard();
    return true;
}

} // namespace deneb
