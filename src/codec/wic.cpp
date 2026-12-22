// Windows Imaging Component fallback: JPEG XR, DDS (after DirectXTex), ICO/CUR, camera RAW (with the Raw Image
// Extension), HEIF/AVIF through Store codecs, and anything else a WIC codec is installed for.
#include "codec/codec.h"

#include <windows.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

namespace deneb {

using Microsoft::WRL::ComPtr;

namespace {
// The numeric representation of a WIC pixel format: float and fixed point are the formats DecodeWic reads as float.
bool WicFloatFormat(const GUID& format)
{
    const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct CoGuard { HRESULT hr; ~CoGuard() { if (SUCCEEDED(hr)) CoUninitialize(); } } co{hrInit};
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICComponentInfo> ci;
    ComPtr<IWICPixelFormatInfo2> pfi;
    WICPixelFormatNumericRepresentation rep = WICPixelFormatNumericRepresentationUnspecified;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateComponentInfo(format, &ci)) || FAILED(ci.As(&pfi)) || FAILED(pfi->GetNumericRepresentation(&rep)))
        return false;
    return rep == WICPixelFormatNumericRepresentationFloat || rep == WICPixelFormatNumericRepresentationFixed;
}
}  // namespace

bool JxrScRgbHeader(const uint8_t* head, size_t size, size_t& need)
{
    // JPEG XR (ITU-T T.832 annex A): "II" BC 01, the first IFD's offset; its PIXEL_FORMAT entry (BC01) points at the
    // pixel format's GUID, stored as WIC's GUID is in memory.
    need = 0;
    if (size < 8 || head[0] != 'I' || head[1] != 'I' || head[2] != 0xBC) return false;
    const size_t ifd = ReadLE32(head + 4);
    if (ifd + 2 > size) { need = ifd + 2; return false; }
    const size_t n = ReadLE16(head + ifd);
    if (ifd + 2 + n * 12 > size) { need = ifd + 2 + n * 12; return false; }
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* e = head + ifd + 2 + i * 12;
        if (ReadLE16(e) != 0xBC01 || ReadLE32(e + 4) != 16) continue;
        const size_t at = ReadLE32(e + 8);
        if (at + 16 > size) { need = at + 16; return false; }
        GUID format;
        std::memcpy(&format, head + at, 16);
        return WicFloatFormat(format);
    }
    return false;
}

bool DecodeWic(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    if (size > 0xFFFFFFFFu) { err = "WIC: file too large"; return false; }
    const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct CoGuard { HRESULT hr; ~CoGuard() { if (SUCCEEDED(hr)) CoUninitialize(); } } co{hrInit};
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
        err = "WIC: factory unavailable";
        return false;
    }
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(data, UINT(size)));
    ComPtr<IWICBitmapDecoder> decoder;
    if (!stream || FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder))) {
        err = "no decoder for this format";
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) { err = "WIC: no frame"; return false; }
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    WICPixelFormatGUID src{};
    frame->GetPixelFormat(&src);

    // Pick a target that keeps precision: gray8/gray16/RGBA8/RGBA16/RGBA float.
    ComPtr<IWICComponentInfo> ci;
    ComPtr<IWICPixelFormatInfo2> pfi;
    UINT bpp = 32, chans = 4;
    WICPixelFormatNumericRepresentation rep = WICPixelFormatNumericRepresentationUnsignedInteger;
    BOOL alpha = TRUE;
    if (SUCCEEDED(factory->CreateComponentInfo(src, &ci)) && SUCCEEDED(ci.As(&pfi))) {
        pfi->GetBitsPerPixel(&bpp);
        pfi->GetChannelCount(&chans);
        pfi->GetNumericRepresentation(&rep);
        pfi->SupportsTransparency(&alpha);
    }
    const bool isFloat = rep == WICPixelFormatNumericRepresentationFloat || rep == WICPixelFormatNumericRepresentationFixed;
    const UINT perCh = chans ? bpp / chans : 8;
    WICPixelFormatGUID target;
    uint32_t srcCh;
    PixelType type;
    if (chans == 1 && !isFloat && rep != WICPixelFormatNumericRepresentationIndexed) {
        type = perCh > 8 ? PixelType::U16 : PixelType::U8;
        target = perCh > 8 ? GUID_WICPixelFormat16bppGray : GUID_WICPixelFormat8bppGray;
        srcCh = 1;
    } else if (isFloat) {
        type = PixelType::F32;
        target = GUID_WICPixelFormat128bppRGBAFloat;
        srcCh = alpha ? 4 : 3;
    } else if (perCh > 8) {
        type = PixelType::U16;
        target = GUID_WICPixelFormat64bppRGBA;
        srcCh = alpha ? 4 : 3;
    } else {
        type = PixelType::U8;
        target = GUID_WICPixelFormat32bppRGBA;
        srcCh = alpha ? 4 : 3;
    }
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(factory->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), target, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
        err = "WIC: no pixel conversion";
        return false;
    }
    out.Allocate(w, h, srcCh, type, type == PixelType::U16 ? 16 : type == PixelType::U8 ? 8 : 32);
    if (out.RowBytes() > 0xFFFFFFFFu || out.TotalBytes() > 0xFFFFFFFFu) { err = "WIC: image too large"; return false; }
    if (FAILED(conv->CopyPixels(nullptr, UINT(out.RowBytes()), UINT(out.TotalBytes()), out.pixels.data()))) {
        err = "WIC: decode failed";
        return false;
    }
    GUID container{};
    decoder->GetContainerFormat(&container);
    out.format = container == GUID_ContainerFormatWmp ? "JPEG XR" : container == GUID_ContainerFormatDds ? "DDS"
               : container == GUID_ContainerFormatIco ? "ICO" : container == GUID_ContainerFormatHeif ? "HEIF"
               : container == GUID_ContainerFormatAdng ? "DNG" : "WIC image";
    out.decoder = "Windows Imaging Component";
    // JPEG XR's float, half and fixed-point formats are scRGB (WIC: BT.709 primaries, gamma 1.0, 1.0 = 80 cd/m²), as
    // HDR captures (Special K, Windows) store them: drawn as HDR. (A DDS comes here only when DirectXTex did not read
    // it, dds.cpp, which tags its float formats the same way.)
    if (isFloat && container == GUID_ContainerFormatWmp) {
        out.color.primaries = ColorInfo::kBT709;
        out.color.transfer = ColorInfo::kLinear;
        out.color.matrix = 0;
        out.color.linearNits = ColorInfo::kScRgbNits;
    }
    if (srcCh >= 3) CollapseGrayRGB(out);
    return true;
}

} // namespace deneb
