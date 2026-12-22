// DDS through DirectXTex: legacy headers by their FourCC or bit masks, DX10 headers, BC1 to BC7, float and packed
// formats. The top level of the first face, array item or slice is shown. DirectXTex reads the file; its block decoding
// and pixel conversion run here in bands of rows on every thread, straight into the picture. A file it does not read
// goes on to WIC (codec.cpp). Stored values are kept as they are (an _SRGB format's are sRGB-encoded, as an untagged
// picture's are); a float format of three or four channels is linear light in BT.709 primaries with 1.0 = 80 cd/m²
// (scRGB, as Direct3D's FP16 swap chains and JPEG XR captures have it), drawn as HDR; one float channel stays data,
// shown through its window.
#include "codec/codec.h"

#include "arch.h"

#include <DirectXTex.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>

namespace deneb {

namespace {
// Formats of one channel: shown in gray (a BC4 height map, a depth buffer), not as red.
bool OneChannel(DXGI_FORMAT f)
{
    switch (f) {
    case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_SNORM: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_SNORM:
    case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM:
        return true;
    default:
        return false;
    }
}

// For the info panel: the common formats by name, others by their DXGI number.
std::string DxgiName(DXGI_FORMAT f)
{
    const bool srgb = DirectX::IsSRGB(f);
    const char* n = nullptr;
    switch (DirectX::MakeLinear(f)) {
    case DXGI_FORMAT_BC1_UNORM: n = "BC1"; break;
    case DXGI_FORMAT_BC2_UNORM: n = "BC2"; break;
    case DXGI_FORMAT_BC3_UNORM: n = "BC3"; break;
    case DXGI_FORMAT_BC4_UNORM: n = "BC4"; break;
    case DXGI_FORMAT_BC4_SNORM: n = "BC4 (signed)"; break;
    case DXGI_FORMAT_BC5_UNORM: n = "BC5"; break;
    case DXGI_FORMAT_BC5_SNORM: n = "BC5 (signed)"; break;
    case DXGI_FORMAT_BC6H_UF16: n = "BC6H (unsigned)"; break;
    case DXGI_FORMAT_BC6H_SF16: n = "BC6H (signed)"; break;
    case DXGI_FORMAT_BC7_UNORM: n = "BC7"; break;
    case DXGI_FORMAT_R8G8B8A8_UNORM: n = "RGBA 8-bit"; break;
    case DXGI_FORMAT_B8G8R8A8_UNORM: n = "BGRA 8-bit"; break;
    case DXGI_FORMAT_B8G8R8X8_UNORM: n = "BGRX 8-bit"; break;
    case DXGI_FORMAT_R16G16B16A16_UNORM: n = "RGBA 16-bit"; break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: n = "RGBA half float"; break;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: n = "RGBA float"; break;
    case DXGI_FORMAT_R32G32B32_FLOAT: n = "RGB float"; break;
    case DXGI_FORMAT_R11G11B10_FLOAT: n = "R11G11B10 float"; break;
    case DXGI_FORMAT_R9G9B9E5_SHAREDEXP: n = "RGB9E5 float"; break;
    case DXGI_FORMAT_R10G10B10A2_UNORM: n = "RGB10A2"; break;
    case DXGI_FORMAT_B5G6R5_UNORM: n = "B5G6R5"; break;
    case DXGI_FORMAT_B5G5R5A1_UNORM: n = "B5G5R5A1"; break;
    case DXGI_FORMAT_B4G4R4A4_UNORM: n = "B4G4R4A4"; break;
    case DXGI_FORMAT_R8G8_UNORM: n = "RG 8-bit"; break;
    case DXGI_FORMAT_R16G16_UNORM: n = "RG 16-bit"; break;
    case DXGI_FORMAT_R8_UNORM: n = "R 8-bit"; break;
    case DXGI_FORMAT_R16_UNORM: n = "R 16-bit"; break;
    case DXGI_FORMAT_R16_FLOAT: n = "R half float"; break;
    case DXGI_FORMAT_R32_FLOAT: n = "R float"; break;
    case DXGI_FORMAT_A8_UNORM: n = "A 8-bit"; break;
    default: break;
    }
    std::string s = n ? n : Format("DXGI format %d", int(f));
    return srgb ? s + " sRGB" : s;
}

// A legacy header's format by its bit masks, as the file has it (DirectXTex widens some as it reads them: 24-bit RGB
// and luminance come as RGBA 8-bit); empty for a FourCC or DX10 one, which DxgiName tells.
std::string LegacyName(const DirectX::DDSMetaData& pf)
{
    enum : uint32_t { kAlphaPixels = 0x1, kAlpha = 0x2, kFourCC = 0x4, kPal8 = 0x20, kRgb = 0x40, kYuv = 0x200,
                      kLuminance = 0x20000, kBumpDuDv = 0x80000 };
    if (pf.flags & kFourCC) return {};
    auto bits = [](uint32_t m) { return unsigned(std::popcount(m)); };
    const bool a = (pf.flags & kAlphaPixels) && pf.ABitMask;
    const unsigned n = pf.RGBBitCount;
    if (pf.flags & kLuminance) return a ? Format("luminance + alpha %u-bit", n) : Format("luminance %u-bit", n);
    if (pf.flags & kRgb)
        return a ? Format("RGBA %u-bit (%u:%u:%u:%u)", n, bits(pf.RBitMask), bits(pf.GBitMask), bits(pf.BBitMask), bits(pf.ABitMask))
                 : Format("RGB %u-bit (%u:%u:%u)", n, bits(pf.RBitMask), bits(pf.GBitMask), bits(pf.BBitMask));
    if (pf.flags & kAlpha) return Format("alpha %u-bit", n);
    if (pf.flags & kPal8) return "8-bit palette";
    if (pf.flags & kBumpDuDv) return Format("signed (bump) %u-bit", n);
    if (pf.flags & kYuv) return Format("YUV %u-bit", n);
    return {};
}

constexpr uint32_t FourCC(char a, char b, char c, char d)
{
    return uint32_t(uint8_t(a)) | uint32_t(uint8_t(b)) << 8 | uint32_t(uint8_t(c)) << 16 | uint32_t(uint8_t(d)) << 24;
}

// Whether DirectXTex takes the file's bytes as they are (no legacy conversion): a DX10 header's format, or the FourCC
// of a block format or of Direct3D 9's 16-bit and float ones. Then the top level of the first item is read where it lies.
bool BytesAsTheyAre(const DirectX::DDSMetaData& pf)
{
    if (pf.IsDX10()) return true;
    if (!(pf.flags & 0x4)) return false;  // (bit masks: some are widened as DirectXTex reads them)
    switch (pf.fourCC) {
    case FourCC('D', 'X', 'T', '1'): case FourCC('D', 'X', 'T', '2'): case FourCC('D', 'X', 'T', '3'):
    case FourCC('D', 'X', 'T', '4'): case FourCC('D', 'X', 'T', '5'): case FourCC('A', 'T', 'I', '1'):
    case FourCC('A', 'T', 'I', '2'): case FourCC('B', 'C', '4', 'U'): case FourCC('B', 'C', '4', 'S'):
    case FourCC('B', 'C', '5', 'U'): case FourCC('B', 'C', '5', 'S'):
    case 36: case 110: case 111: case 112: case 113: case 114: case 115: case 116:  // (D3DFMT_A16B16G16R16 ...)
        return true;
    default:
        return false;
    }
}

// Half floats to floats (F16C, every AVX2 processor has it; NEON's own on ARM64): IEEE, infinities and NaNs kept.
void HalfToFloat(const uint8_t* s, float* o, size_t n)
{
    size_t i = 0;
    for (; i + 8 <= n; i += 8) _mm256_storeu_ps(o + i, _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(s + i * 2))));
    for (; i < n; ++i) o[i] = _mm_cvtss_f32(_mm_cvtph_ps(_mm_cvtsi32_si128(ReadLE16(s + i * 2))));
}
}  // namespace

bool DecodeDds(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    if (size < 128 || std::memcmp(data, "DDS ", 4)) { err = "DDS: bad header"; return false; }
    // DDS_HEADER's dwMipMapCount, when its dwFlags say it is there (DDSD_MIPMAPCOUNT)
    const uint32_t mips = (ReadLE32(data + 8) & 0x20000) ? std::max<uint32_t>(1, ReadLE32(data + 28)) : 1;
    DirectX::TexMetadata meta{};
    DirectX::DDSMetaData pf{};
    // Only the top level is read: the smaller ones are not copied. Luminance formats come as gray in RGB (made one
    // channel again by CollapseGrayRGB), a luminance-alpha one keeping its alpha.
    const auto flags = DirectX::DDS_FLAGS_IGNORE_MIPS | DirectX::DDS_FLAGS_EXPAND_LUMINANCE | DirectX::DDS_FLAGS_PERMISSIVE |
                       DirectX::DDS_FLAGS_ALLOW_LARGE_FILES;
    HRESULT hr = DirectX::GetMetadataFromDDSMemoryEx(data, size, flags, meta, &pf);
    if (FAILED(hr)) { err = Format("DDS: DirectXTex cannot read it (0x%08X)", unsigned(hr)); return false; }
    // The top level where it lies in the file, right after the header (and the DX10 one), when its bytes are taken as
    // they are; else DirectXTex reads (and widens) it into memory of its own.
    DirectX::ScratchImage file;
    DirectX::Image inPlace{};
    const DirectX::Image* top = nullptr;
    const size_t offset = 128 + (pf.IsDX10() ? 20 : 0);
    size_t rowPitch = 0, slicePitch = 0;
    if (BytesAsTheyAre(pf) && SUCCEEDED(DirectX::ComputePitch(meta.format, meta.width, meta.height, rowPitch, slicePitch)) &&
        offset <= size && slicePitch <= size - offset) {
        inPlace = {meta.width, meta.height, meta.format, rowPitch, slicePitch, const_cast<uint8_t*>(data + offset)};
        top = &inPlace;
    } else {
        hr = DirectX::LoadFromDDSMemoryEx(data, size, flags, &meta, &pf, file);
        if (FAILED(hr)) { err = Format("DDS: DirectXTex cannot read it (0x%08X)", unsigned(hr)); return false; }
        top = file.GetImage(0, 0, 0);
    }
    if (!top || !top->width || !top->height || top->width > 0xFFFFFFFFu || top->height > 0xFFFFFFFFu) {
        err = "DDS: no image";
        return false;
    }
    // The stored values as they are: an _SRGB format read as its plain twin, so nothing is linearised; a typeless one
    // as its UNORM twin (float where there is none: BC6H, 32 bits a channel).
    DXGI_FORMAT src = DirectX::MakeLinear(top->format);
    if (DirectX::IsTypeless(src, false)) src = DirectX::MakeTypelessUNORM(src);
    if (DirectX::IsTypeless(src, false)) src = DirectX::MakeTypelessFLOAT(src);
    const bool compressed = DirectX::IsCompressed(src);
    const bool bc6 = src == DXGI_FORMAT_BC6H_UF16 || src == DXGI_FORMAT_BC6H_SF16;
    const bool isFloat = bc6 || DirectX::FormatDataType(src) == DirectX::FORMAT_TYPE_FLOAT;
    const bool one = OneChannel(src);
    const bool deep = !isFloat && !compressed && DirectX::BitsPerColor(src) > 8;
    const DXGI_FORMAT target = isFloat ? (one ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT)
                             : deep ? (one ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R16G16B16A16_UNORM)
                                    : (one ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM);
    const PixelType type = isFloat ? PixelType::F32 : deep ? PixelType::U16 : PixelType::U8;
    const uint32_t w = uint32_t(top->width), h = uint32_t(top->height);
    out.Allocate(w, h, one ? 1 : DirectX::HasAlpha(src) ? 4 : 3, type, isFloat ? 32 : deep ? 16 : 8);
    const size_t outRow = out.RowBytes();

    // Bands of 64 rows (whole rows of 4 x 4 blocks), each converted on its own and copied into place.
    const size_t blockRows = compressed ? 4 : 1, band = 64;
    std::atomic<HRESULT> failed{S_OK};
    ParallelRange((h + band - 1) / band, 1, [&](size_t b0, size_t b1) {
        for (size_t b = b0; b < b1 && SUCCEEDED(failed.load(std::memory_order_relaxed)); ++b) {
            const size_t y0 = b * band, rows = std::min<size_t>(band, h - y0);
            const size_t pitchRows = (rows + blockRows - 1) / blockRows;
            uint8_t* const at = top->pixels + (y0 / blockRows) * top->rowPitch;
            if (src == target) {
                for (size_t y = 0; y < rows; ++y) std::memcpy(out.Row(uint32_t(y0 + y)), at + y * top->rowPitch, outRow);
                continue;
            }
            // The two common ones DirectXTex would take through floats: BGRA (X: opaque) and half floats.
            if ((src == DXGI_FORMAT_B8G8R8A8_UNORM || src == DXGI_FORMAT_B8G8R8X8_UNORM) && target == DXGI_FORMAT_R8G8B8A8_UNORM) {
                const uint32_t opaque = src == DXGI_FORMAT_B8G8R8X8_UNORM ? 0xFF000000u : 0;
                for (size_t y = 0; y < rows; ++y) {
                    const uint8_t* sp = at + y * top->rowPitch;
                    uint32_t* o = reinterpret_cast<uint32_t*>(out.Row(uint32_t(y0 + y)));
                    for (uint32_t x = 0; x < w; ++x) {
                        const uint32_t v = ReadLE32(sp + size_t(x) * 4);
                        o[x] = (v & 0xFF00FF00u) | ((v >> 16) & 0xFFu) | ((v & 0xFFu) << 16) | opaque;
                    }
                }
                continue;
            }
            if (src == DXGI_FORMAT_R16G16B16A16_FLOAT && target == DXGI_FORMAT_R32G32B32A32_FLOAT) {
                for (size_t y = 0; y < rows; ++y)
                    HalfToFloat(at + y * top->rowPitch, reinterpret_cast<float*>(out.Row(uint32_t(y0 + y))), size_t(w) * 4);
                continue;
            }
            const DirectX::Image part{top->width, rows, src, top->rowPitch, top->rowPitch * pitchRows, at};
            DirectX::ScratchImage conv;
            const HRESULT r = compressed ? DirectX::Decompress(part, target, conv)
                                         : DirectX::Convert(part, target, DirectX::TEX_FILTER_FORCE_NON_WIC,
                                                            DirectX::TEX_THRESHOLD_DEFAULT, conv);
            const DirectX::Image* c = SUCCEEDED(r) ? conv.GetImage(0, 0, 0) : nullptr;
            if (!c) {
                failed = FAILED(r) ? r : E_FAIL;
                return;
            }
            for (size_t y = 0; y < rows; ++y) std::memcpy(out.Row(uint32_t(y0 + y)), c->pixels + y * c->rowPitch, outRow);
        }
    });
    if (FAILED(failed.load())) {
        err = Format("DDS: %s not converted (0x%08X)", DxgiName(top->format).c_str(), unsigned(failed.load()));
        return false;
    }
    if (isFloat && !one) {
        out.color.primaries = ColorInfo::kBT709;
        out.color.transfer = ColorInfo::kLinear;
        out.color.matrix = 0;
        out.color.linearNits = ColorInfo::kScRgbNits;
    }
    if (out.srcChannels >= 3) CollapseGrayRGB(out);
    std::string det = LegacyName(pf);
    if (det.empty()) det = DxgiName(top->format);
    if (meta.IsCubemap()) det += Format(", cube map (face 1 of %zu)", meta.arraySize);
    else if (meta.IsVolumemap()) det += Format(", volume (slice 1 of %zu)", meta.depth);
    else if (meta.arraySize > 1) det += Format(", array (item 1 of %zu)", meta.arraySize);
    if (mips > 1) det += Format(", %u mip levels", mips);
    if (meta.IsPMAlpha()) det += ", premultiplied alpha";
    out.format = "DDS";
    out.details = det;
    out.decoder = "DirectXTex";
    return true;
}

} // namespace deneb
