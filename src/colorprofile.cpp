#include "colorprofile.h"

#include "color.h"
#include "codec/codec.h"
#include "settings.h"

#include <windows.h>
#include <dxgi1_6.h>
#include <icm.h>
#include <lcms2.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace deneb {

namespace {

uint64_t Fnv64(const uint8_t* p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

std::string IccKey(const Buffer& icc) { return Format("icc %016llx %zu", static_cast<unsigned long long>(Fnv64(icc.data(), icc.size())), icc.size()); }

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

// The header says an ICC profile of a device (or colour space) whose colours are RGB (rgb) or gray (gray).
bool IccHeaderIs(const uint8_t* p, size_t n, bool rgb, bool gray)
{
    if (n < 132 || std::memcmp(p + 36, "acsp", 4) != 0 || Be32(p) > n + 4096) return false;
    const uint32_t cls = Be32(p + 12), space = Be32(p + 16);
    const bool device = cls == cmsSigDisplayClass || cls == cmsSigInputClass || cls == cmsSigOutputClass || cls == cmsSigColorSpaceClass;
    return device && ((rgb && space == cmsSigRgbData) || (gray && space == cmsSigGrayData));
}

// A profile lcms2 does not take is not used: its calls stay silent (no message box, nothing on stderr).
void QuietLcms()
{
    static const bool once = [] {
        cmsSetLogErrorHandler([](cmsContext, cmsUInt32Number, const char*) {});
        return true;
    }();
    (void)once;
}

cmsToneCurve* TransferCurve(uint8_t transfer)
{
    switch (transfer) {
    case 1: case 6: case 14: case 15: {  // BT.709 / BT.601 / BT.2020: the inverse of their OETF
        const double p[5] = {1 / 0.45, 1 / 1.099, 0.099 / 1.099, 1 / 4.5, 0.081};
        return cmsBuildParametricToneCurve(nullptr, 4, p);
    }
    case 7: {  // SMPTE 240M
        const double p[5] = {1 / 0.45, 1 / 1.1115, 0.1115 / 1.1115, 1 / 4.0, 0.0913};
        return cmsBuildParametricToneCurve(nullptr, 4, p);
    }
    case 4: return cmsBuildGamma(nullptr, 2.2);
    case 5: return cmsBuildGamma(nullptr, 2.8);
    case 17: return cmsBuildGamma(nullptr, 2.6);
    default: {  // 13 sRGB
        const double p[5] = {2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045};
        return cmsBuildParametricToneCurve(nullptr, 4, p);
    }
    }
}

bool KnownTransfer(uint8_t t) { return t == 1 || t == 4 || t == 5 || t == 6 || t == 7 || t == 13 || t == 14 || t == 15 || t == 17; }

// CICP primaries (xy of R, G, B and white); false for primaries not known here.
bool CicpPrimaries(uint8_t p, cmsCIExyYTRIPLE& rgb, cmsCIExyY& white)
{
    white = {0.3127, 0.3290, 1.0};  // D65
    switch (p) {
    case 1: rgb = {{0.64, 0.33, 1}, {0.30, 0.60, 1}, {0.15, 0.06, 1}}; return true;
    case 4: rgb = {{0.67, 0.33, 1}, {0.21, 0.71, 1}, {0.14, 0.08, 1}}; white = {0.310, 0.316, 1.0}; return true;
    case 5: rgb = {{0.64, 0.33, 1}, {0.29, 0.60, 1}, {0.15, 0.06, 1}}; return true;
    case 6: case 7: rgb = {{0.630, 0.340, 1}, {0.310, 0.595, 1}, {0.155, 0.070, 1}}; return true;
    case 9: rgb = {{0.708, 0.292, 1}, {0.170, 0.797, 1}, {0.131, 0.046, 1}}; return true;
    case 11: rgb = {{0.680, 0.320, 1}, {0.265, 0.690, 1}, {0.150, 0.060, 1}}; white = {0.314, 0.351, 1.0}; return true;
    case 12: rgb = {{0.680, 0.320, 1}, {0.265, 0.690, 1}, {0.150, 0.060, 1}}; return true;
    case 22: rgb = {{0.630, 0.340, 1}, {0.295, 0.605, 1}, {0.155, 0.077, 1}}; return true;
    default: return false;
    }
}

// A camera JPEG's Adobe RGB, its EXIF's word for it (ImageProfile): the profile is made with the conversion, beside
// the first frame, not when the image is shown.
const char* const kAdobeRgbKey = "exif adobe rgb";
const char* const kDisplayP3Key = "cicp 12 13";  // a Display P3 image's by its CICP code points (ImageProfile)

// Adobe RGB (1998): its primaries, D65 white, gamma 563/256. Version 2, which every reader takes, and named as a
// compatible one, not Adobe's own.
cmsHPROFILE AdobeRgbProfile()
{
    const cmsCIExyY white = {0.3127, 0.3290, 1.0};
    const cmsCIExyYTRIPLE rgb = {{0.64, 0.33, 1.0}, {0.21, 0.71, 1.0}, {0.15, 0.06, 1.0}};
    cmsToneCurve* gamma = cmsBuildGamma(nullptr, 563.0 / 256.0);
    if (!gamma) return nullptr;
    cmsToneCurve* curves[3] = {gamma, gamma, gamma};
    cmsHPROFILE h = cmsCreateRGBProfile(&white, &rgb, curves);
    cmsFreeToneCurve(gamma);
    if (h) {
        cmsSetProfileVersion(h, 2.1);
        if (cmsMLU* name = cmsMLUalloc(nullptr, 1)) {
            cmsMLUsetASCII(name, "en", "US", "Adobe RGB (1998) compatible");
            cmsWriteTag(h, cmsSigProfileDescriptionTag, name);
            cmsMLUfree(name);
        }
    }
    return h;
}

cmsHPROFILE OpenProfile(const ColorProfile& p)
{
    if (!p.icc.empty()) return cmsOpenProfileFromMem(p.icc.data(), cmsUInt32Number(p.icc.size()));
    if (p.key == kAdobeRgbKey) return AdobeRgbProfile();
    if (p.IsSrgb()) return cmsCreate_sRGBProfile();
    cmsCIExyYTRIPLE rgb;
    cmsCIExyY white;
    if (!CicpPrimaries(p.primaries, rgb, white)) return cmsCreate_sRGBProfile();
    cmsToneCurve* curve = TransferCurve(p.transfer);
    cmsToneCurve* curves[3] = {curve, curve, curve};
    cmsHPROFILE h = cmsCreateRGBProfile(&white, &rgb, curves);
    cmsFreeToneCurve(curve);
    return h;
}

// libjxl names the ICC profiles it writes by their fields: "RGB_D65_SRG_Rel_SRG" is colour space, white, primaries,
// intent and curve (a gray one has no primaries). Said in words, as the CICP colours are: "sRGB", "Display P3",
// "BT.2020, PQ", "sRGB, linear", "Gray, sRGB curve". Any other name stays as it is.
std::wstring ReadableProfileName(const std::wstring& name)
{
    std::vector<std::wstring> f;
    for (size_t at = 0;;) {
        const size_t end = name.find(L'_', at);
        f.push_back(name.substr(at, end == std::wstring::npos ? end : end - at));
        if (end == std::wstring::npos) break;
        at = end + 1;
    }
    const bool gray = f.size() == 4 && f[0] == L"Gra";
    if (!gray && !(f.size() == 5 && f[0] == L"RGB")) return name;
    const std::wstring& white = f[1];
    const std::wstring& intent = f[f.size() - 2];
    const std::wstring& tf = f.back();
    const std::wstring prim = gray ? L"" : f[2];
    if (intent != L"Per" && intent != L"Rel" && intent != L"Sat" && intent != L"Abs") return name;
    std::wstring space, own;  // own: the curve the space has of itself (left unsaid)
    if (gray) space = L"Gray";
    else if (prim == L"SRG") space = L"sRGB", own = L"SRG";
    else if (prim == L"202") space = L"BT.2020", own = L"709";
    else if (prim == L"DCI") space = white == L"DCI" ? L"DCI-P3" : L"Display P3", own = white == L"DCI" ? L"DCI" : L"SRG";
    else return name;
    if (white != L"D65" && !(prim == L"DCI" && white == L"DCI")) {
        if (white == L"EER") space += L", white E";
        else if (white == L"DCI") space += L", DCI white";
        else return name;
    }
    if (tf == own) return space;
    if (tf == L"SRG") return space + L", sRGB curve";
    if (tf == L"Lin") return space + L", linear";
    if (tf == L"709") return space + L", BT.709 curve";
    if (tf == L"PeQ") return space + L", PQ";
    if (tf == L"HLG") return space + L", HLG";
    if (tf == L"DCI") return space + L", gamma 2.6";
    if (tf.size() > 1 && tf[0] == L'g') {
        const double g = _wtof(tf.c_str() + 1);
        if (g > 0) return space + L", gamma " + Utf8ToWide(Format("%.3g", 1.0 / g));
    }
    return name;
}

std::wstring ProfileDescription(cmsHPROFILE h)
{
    wchar_t buf[256] = {};
    if (!h || !cmsGetProfileInfo(h, cmsInfoDescription, "en", "US", buf, std::size(buf))) return {};
    std::wstring s(buf);
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\0')) s.pop_back();
    return s;
}

// The DisplayConfig path of the monitor whose GDI name is device (\\.\DISPLAY1).
bool FindPath(const std::wstring& device, DISPLAYCONFIG_PATH_INFO& found)
{
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) return false;
    for (UINT32 i = 0; i < np; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof(src);
        src.header.adapterId = paths[i].sourceInfo.adapterId;
        src.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) == ERROR_SUCCESS && _wcsicmp(src.viewGdiDeviceName, device.c_str()) == 0) {
            found = paths[i];
            return true;
        }
    }
    return false;
}

// "HDR", "Auto colour management" (wide colour gamut on an SDR monitor), or empty for plain SDR. support: what the
// monitor can do and what is turned on, for the info panel ("8-bit   ACM off   HDR not supported").
std::wstring AdvancedColorMode(const DISPLAYCONFIG_PATH_INFO& path, std::wstring& support)
{
    // on: active; enabled: turned on in Settings but not active (ACM while HDR is on, or held off by policy).
    const auto state = [](const wchar_t* what, bool supported, bool on, bool enabled) {
        return std::wstring(what) + (!supported ? L" not supported" : on ? L" on" : enabled ? L" on, not active" : L" off");
    };
    wchar_t bits[32] = {};
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 info2{};
    info2.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2;
    info2.header.size = sizeof(info2);
    info2.header.adapterId = path.targetInfo.adapterId;
    info2.header.id = path.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&info2.header) == ERROR_SUCCESS) {
        const auto mode = info2.activeColorMode;
        if (info2.bitsPerColorChannel) swprintf(bits, std::size(bits), L"%u-bit   ", info2.bitsPerColorChannel);
        support = bits + state(L"ACM", info2.wideColorSupported, mode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_WCG, info2.wideColorUserEnabled) +
                  L"   " + state(L"HDR", info2.highDynamicRangeSupported, mode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR, info2.highDynamicRangeUserEnabled) +
                  (info2.advancedColorLimitedByPolicy ? L"   (limited by policy)" : L"");
        if (mode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR) return L"HDR";
        if (mode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_WCG) return L"Auto colour management";
        return {};
    }
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO info{};  // before Windows 11 24H2, which tells HDR from ACM less well
    info.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
    info.header.size = sizeof(info);
    info.header.adapterId = path.targetInfo.adapterId;
    info.header.id = path.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&info.header) != ERROR_SUCCESS) return {};
    if (info.bitsPerColorChannel) swprintf(bits, std::size(bits), L"%u-bit   ", info.bitsPerColorChannel);
    const bool acm = info.advancedColorEnabled && info.wideColorEnforced, hdr = info.advancedColorEnabled && !info.wideColorEnforced;
    support = bits + (acm ? std::wstring(L"ACM on") : state(L"HDR", info.advancedColorSupported, hdr, false)) +
              (info.advancedColorForceDisabled ? L"   (off by policy)" : L"");
    if (!info.advancedColorEnabled) return {};
    return acm ? L"Auto colour management" : L"HDR";
}

// The profile Windows gives the monitor in SDR: per user when the user chose so for it, else the system's
// (ColorProfileGetDisplayDefault, Windows 10 1809 on); GetICMProfile of the monitor's DC before that.
std::wstring WindowsDisplayProfile(const std::wstring& device, const DISPLAYCONFIG_PATH_INFO* path)
{
    std::wstring name;
    if (path) {
        using UserScopeFn = HRESULT(WINAPI*)(LUID, UINT32, WCS_PROFILE_MANAGEMENT_SCOPE*);
        using DefaultFn = HRESULT(WINAPI*)(WCS_PROFILE_MANAGEMENT_SCOPE, LUID, UINT32, COLORPROFILETYPE, COLORPROFILESUBTYPE, LPWSTR*);
        if (HMODULE mscms = LoadLibraryExW(L"mscms.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            const auto userScope = reinterpret_cast<UserScopeFn>(GetProcAddress(mscms, "ColorProfileGetDisplayUserScope"));
            const auto getDefault = reinterpret_cast<DefaultFn>(GetProcAddress(mscms, "ColorProfileGetDisplayDefault"));
            if (userScope && getDefault) {
                WCS_PROFILE_MANAGEMENT_SCOPE scope = WCS_PROFILE_MANAGEMENT_SCOPE_SYSTEM_WIDE;
                if (FAILED(userScope(path->targetInfo.adapterId, path->sourceInfo.id, &scope))) scope = WCS_PROFILE_MANAGEMENT_SCOPE_SYSTEM_WIDE;
                for (const COLORPROFILESUBTYPE sub : {CPST_STANDARD_DISPLAY_COLOR_MODE, CPST_NONE}) {
                    LPWSTR got = nullptr;
                    if (SUCCEEDED(getDefault(scope, path->targetInfo.adapterId, path->sourceInfo.id, CPT_ICC, sub, &got)) && got) {
                        name = got;
                        LocalFree(got);
                        if (!name.empty()) break;
                    }
                }
            }
            FreeLibrary(mscms);
        }
    }
    if (name.empty()) {
        if (HDC dc = CreateDCW(L"DISPLAY", device.c_str(), nullptr, nullptr)) {
            wchar_t buf[MAX_PATH * 2] = {};
            DWORD n = DWORD(std::size(buf));
            if (GetICMProfileW(dc, &n, buf)) name = buf;
            DeleteDC(dc);
        }
    }
    if (!name.empty() && name.find(L'\\') == std::wstring::npos) {  // a name in the colour folder
        wchar_t sys[MAX_PATH];
        const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
        name = std::wstring(sys, n) + L"\\spool\\drivers\\color\\" + name;
    }
    return name;
}

// Reads path into d as the target: an RGB display (or colour space) profile lcms2 takes; else d stays sRGB with a
// note why.
// The area of a matrix / TRC profile's primaries in CIE xy (its colorant tags, adapted to D50), 0 when it has none.
double PrimariesArea(cmsHPROFILE h)
{
    double x[3], y[3];
    const cmsTagSignature tags[3] = {cmsSigRedColorantTag, cmsSigGreenColorantTag, cmsSigBlueColorantTag};
    for (int i = 0; i < 3; ++i) {
        const auto* c = static_cast<const cmsCIEXYZ*>(cmsReadTag(h, tags[i]));
        const double sum = c ? c->X + c->Y + c->Z : 0;
        if (sum <= 0) return 0;
        x[i] = c->X / sum;
        y[i] = c->Y / sum;
    }
    return 0.5 * std::fabs((x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]));
}

void UseProfile(DisplayColor& d, Buffer bytes)
{
    cmsHPROFILE h = cmsOpenProfileFromMem(bytes.data(), cmsUInt32Number(bytes.size()));
    d.name = ProfileDescription(h);
    const bool rgb = h && cmsGetColorSpace(h) == cmsSigRgbData;
    if (rgb) {
        static const double srgbArea = [] {
            cmsHPROFILE s = cmsCreate_sRGBProfile();
            const double a = PrimariesArea(s);
            cmsCloseProfile(s);
            return a;
        }();
        if (srgbArea > 0) d.gamut = PrimariesArea(h) / srgbArea;
    }
    const cmsProfileClassSignature cls = h ? cmsGetDeviceClass(h) : cmsProfileClassSignature(0);
    const bool display = cls == cmsSigDisplayClass || cls == cmsSigColorSpaceClass || cls == cmsSigOutputClass;
    // A profile whose RGB it cannot reach (a link, an abstract one, or a CLUT lcms2 cannot invert) is no target.
    const bool usable = rgb && display && cmsIsIntentSupported(h, INTENT_RELATIVE_COLORIMETRIC, LCMS_USED_AS_OUTPUT);
    if (h) cmsCloseProfile(h);
    if (!h) d.note = L"not an ICC profile";
    else if (!usable) d.note = L"not an RGB display profile";
    else {
        d.icc = std::move(bytes);
        d.key = IccKey(d.icc);
    }
}

void UseProfileFile(DisplayColor& d, const std::wstring& path)
{
    d.path = path;
    Buffer bytes;
    std::string err;
    if (ReadWholeFile(path, bytes, err)) UseProfile(d, std::move(bytes));
    else d.note = L"cannot be read";
}

// Red, green, blue and white as DXGI has them (CIE xy); false when they cannot be a monitor's.
bool PrimariesOf(const float p[4][2], cmsCIExyYTRIPLE& rgb, cmsCIExyY& white)
{
    const auto xy = [](const float c[2]) { return cmsCIExyY{c[0], c[1], 1.0}; };
    rgb = {xy(p[0]), xy(p[1]), xy(p[2])};
    white = xy(p[3]);
    // Red to the right, green on top, blue at the lower left, the white between them: else the EDID is made up.
    const double area = 0.5 * ((rgb.Green.x - rgb.Red.x) * (rgb.Blue.y - rgb.Red.y) - (rgb.Blue.x - rgb.Red.x) * (rgb.Green.y - rgb.Red.y));
    return area > 0.05 && rgb.Blue.y > 0 && rgb.Red.x > 0.5 && rgb.Green.y > 0.45 && std::fabs(white.x - 0.3127) < 0.05 &&
           std::fabs(white.y - 0.329) < 0.05;
}

// The primaries and white the monitor itself names in its EDID, as DXGI hands them on; false when it names none that can be.
bool MonitorPrimaries(void* monitor, cmsCIExyYTRIPLE& rgb, cmsCIExyY& white)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    // Loaded here, not linked: DenebThumb.dll and the tools hold this library too, and have no use for it.
    const HMODULE dxgi = monitor ? LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) : nullptr;
    const auto create = dxgi ? reinterpret_cast<HRESULT(WINAPI*)(REFIID, void**)>(GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
    if (!create || FAILED(create(IID_PPV_ARGS(&factory)))) return false;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++i) {
        ComPtr<IDXGIOutput> out;
        for (UINT j = 0; adapter->EnumOutputs(j, out.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++j) {
            ComPtr<IDXGIOutput6> out6;
            DXGI_OUTPUT_DESC1 desc{};
            if (FAILED(out.As(&out6)) || FAILED(out6->GetDesc1(&desc)) || desc.Monitor != monitor) continue;
            const float xy[4][2] = {{desc.RedPrimary[0], desc.RedPrimary[1]}, {desc.GreenPrimary[0], desc.GreenPrimary[1]},
                                    {desc.BluePrimary[0], desc.BluePrimary[1]}, {desc.WhitePoint[0], desc.WhitePoint[1]}};
            return PrimariesOf(xy, rgb, white);
        }
    }
    return false;
}

// A profile of primaries and white with sRGB's tone curve.
cmsHPROFILE ProfileOf(const cmsCIExyYTRIPLE& rgb, const cmsCIExyY& white)
{
    cmsToneCurve* curve = TransferCurve(13);
    cmsToneCurve* curves[3] = {curve, curve, curve};
    const cmsHPROFILE h = cmsCreateRGBProfile(&white, &rgb, curves);
    cmsFreeToneCurve(curve);
    return h;
}

// h (closed) as the target; false when it could not be written out.
bool UseMade(DisplayColor& d, cmsHPROFILE h)
{
    cmsUInt32Number size = 0;
    Buffer bytes;
    bool made = h && cmsSaveProfileToMem(h, nullptr, &size);
    if (made) {
        bytes.Resize(size);
        made = cmsSaveProfileToMem(h, bytes.data(), &size);
    }
    if (h) cmsCloseProfile(h);
    if (made) UseProfile(d, std::move(bytes));
    return made;
}

// d as a monitor of those colours shows them: sRGB's tone curve, as an sRGB picture on it keeps its tones that way (Adobe
// RGB: its own 2.2, which monitors have in that mode).
void UseColors(DisplayColor& d, MonitorColors colors, void* monitor)
{
    if (colors == MonitorColors::Srgb) {
        d.name = L"sRGB";
        d.gamut = 1;
        return;
    }
    cmsHPROFILE h = nullptr;
    if (colors == MonitorColors::AdobeRgb) {
        h = AdobeRgbProfile();
    } else {
        cmsCIExyYTRIPLE rgb;
        cmsCIExyY white;
        if (colors == MonitorColors::DisplayP3) {
            CicpPrimaries(12, rgb, white);
        } else if (!MonitorPrimaries(monitor, rgb, white)) {
            d.name = L"the monitor's own";
            d.note = L"it does not say which";
            return;
        }
        h = ProfileOf(rgb, white);
    }
    if (!UseMade(d, h)) return;
    d.name = colors == MonitorColors::DisplayP3 ? L"Display P3" : colors == MonitorColors::AdobeRgb ? L"Adobe RGB (1998)" : L"the monitor's own (EDID)";
    // (The same as an image of these colours without an ICC profile: that one is drawn as stored.)
    if (colors == MonitorColors::DisplayP3) d.key = kDisplayP3Key;
    else if (colors == MonitorColors::AdobeRgb) d.key = kAdobeRgbKey;
}

// Tetrahedral interpolation in the table (RGB floats) at (x, y, z), each 0..kNodes - 1.
inline void Tetra(const float* t, float x, float y, float z, float out[3])
{
    constexpr uint32_t N = ColorConversion::kNodes;
    x = std::clamp(x, 0.0f, float(N - 1));
    y = std::clamp(y, 0.0f, float(N - 1));
    z = std::clamp(z, 0.0f, float(N - 1));
    const uint32_t ix = std::min(uint32_t(x), N - 2), iy = std::min(uint32_t(y), N - 2), iz = std::min(uint32_t(z), N - 2);
    const float fx = x - float(ix), fy = y - float(iy), fz = z - float(iz);
    const auto at = [&](uint32_t dx, uint32_t dy, uint32_t dz) { return t + (((iz + dz) * N + (iy + dy)) * N + (ix + dx)) * 3; };
    const float* c000 = at(0, 0, 0);
    const float* c111 = at(1, 1, 1);
    const float *a, *b;
    float w0, w1, w2;  // weights of c000 -> a, a -> b, b -> c111
    if (fx >= fy) {
        if (fy >= fz) { a = at(1, 0, 0); b = at(1, 1, 0); w0 = fx; w1 = fy; w2 = fz; }
        else if (fx >= fz) { a = at(1, 0, 0); b = at(1, 0, 1); w0 = fx; w1 = fz; w2 = fy; }
        else { a = at(0, 0, 1); b = at(1, 0, 1); w0 = fz; w1 = fx; w2 = fy; }
    } else {
        if (fx >= fz) { a = at(0, 1, 0); b = at(1, 1, 0); w0 = fy; w1 = fx; w2 = fz; }
        else if (fy >= fz) { a = at(0, 1, 0); b = at(0, 1, 1); w0 = fy; w1 = fz; w2 = fx; }
        else { a = at(0, 0, 1); b = at(0, 1, 1); w0 = fz; w1 = fy; w2 = fx; }
    }
    for (int c = 0; c < 3; ++c) out[c] = c000[c] + w0 * (a[c] - c000[c]) + w1 * (b[c] - a[c]) + w2 * (c111[c] - b[c]);
}

// A curve of kCurve entries at v (0..1), linearly between entries.
inline float CurveAt(const std::vector<float>& t, float v)
{
    const float x = std::clamp(v, 0.0f, 1.0f) * float(ColorConversion::kCurve - 1);
    const uint32_t i = std::min(uint32_t(x), ColorConversion::kCurve - 2);
    return t[i] + (x - float(i)) * (t[i + 1] - t[i]);
}

// The matrix from one matrix / TRC profile's linear RGB to another's (gray: its gray on each channel, the identity),
// from their colorants; false when a colorant tag is missing.
bool ColorantMatrix(cmsHPROFILE in, cmsHPROFILE out, bool gray, double m[3][3])
{
    const auto colorants = [](cmsHPROFILE h, double a[3][3]) {
        const cmsTagSignature sig[3] = {cmsSigRedColorantTag, cmsSigGreenColorantTag, cmsSigBlueColorantTag};
        for (int c = 0; c < 3; ++c) {
            const auto* xyz = static_cast<const cmsCIEXYZ*>(cmsReadTag(h, sig[c]));
            if (!xyz) return false;
            a[0][c] = xyz->X;
            a[1][c] = xyz->Y;
            a[2][c] = xyz->Z;
        }
        return true;
    };
    double s[3][3], d[3][3];
    if (gray) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) m[r][c] = r == c ? 1.0 : 0.0;
        return colorants(out, d);
    }
    if (!colorants(in, s) || !colorants(out, d)) return false;
    // d^-1 (cofactors over the determinant), then d^-1 s.
    const double det = d[0][0] * (d[1][1] * d[2][2] - d[1][2] * d[2][1]) - d[0][1] * (d[1][0] * d[2][2] - d[1][2] * d[2][0]) +
                       d[0][2] * (d[1][0] * d[2][1] - d[1][1] * d[2][0]);
    if (std::fabs(det) < 1e-9) return false;
    double inv[3][3];
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            const int r1 = (c + 1) % 3, r2 = (c + 2) % 3, c1 = (r + 1) % 3, c2 = (r + 2) % 3;
            inv[r][c] = (d[r1][c1] * d[r2][c2] - d[r1][c2] * d[r2][c1]) / det;
        }
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) m[r][c] = inv[r][0] * s[0][c] + inv[r][1] * s[1][c] + inv[r][2] * s[2][c];
    return true;
}

} // namespace

// The tone curves of a matrix / TRC profile (gray: its one curve three times), else none: the shaping of that side
// is then left out (values as they are).
struct ToneCurves {
    const cmsToneCurve* fwd[3] = {};  // value -> linear light (owned by the profile)
    cmsToneCurve* rev[3] = {};        // linear light -> value
    explicit ToneCurves(cmsHPROFILE h)
    {
        if (!h || !cmsIsMatrixShaper(h)) return;
        const bool gray = cmsGetColorSpace(h) == cmsSigGrayData;
        const cmsTagSignature sig[3] = {gray ? cmsSigGrayTRCTag : cmsSigRedTRCTag, gray ? cmsSigGrayTRCTag : cmsSigGreenTRCTag,
                                        gray ? cmsSigGrayTRCTag : cmsSigBlueTRCTag};
        for (int c = 0; c < 3; ++c) {
            fwd[c] = static_cast<const cmsToneCurve*>(cmsReadTag(h, sig[c]));
            rev[c] = fwd[c] ? cmsReverseToneCurve(fwd[c]) : nullptr;
            if (!rev[c]) {
                Clear();
                return;
            }
        }
    }
    ~ToneCurves() { Clear(); }
    void Clear()
    {
        for (int c = 0; c < 3; ++c) {
            if (rev[c]) cmsFreeToneCurve(rev[c]);
            rev[c] = nullptr;
            fwd[c] = nullptr;
        }
    }
    bool On() const { return fwd[0] != nullptr; }
    // Shaped (the square root of linear light, signed) of a value; and back.
    float Shaped(int c, float v) const
    {
        if (!On()) return v;
        const float y = cmsEvalToneCurveFloat(fwd[c], std::fabs(v));
        return std::copysign(std::sqrt(std::max(y, 0.0f)), v);
    }
    float Value(int c, float u) const
    {
        if (!On()) return u;
        return std::copysign(cmsEvalToneCurveFloat(rev[c], u * u), u);
    }
};

// conv against lcms2 (xf) on the gray ramp, then random 8-bit colours: the largest difference in 8-bit steps (mean:
// the mean one).
static double Worst(cmsHTRANSFORM xf, bool gray, const ColorConversion& conv, int samples, double* mean)
{
    uint32_t seed = 12345;
    const auto rnd = [&] {
        seed = seed * 1664525u + 1013904223u;
        return float(seed >> 8) / float(1 << 24);
    };
    double worst = 0, sum = 0;
    for (int i = 0; i < samples; ++i) {
        float v[3] = {std::round(rnd() * 255) / 255, std::round(rnd() * 255) / 255, std::round(rnd() * 255) / 255};
        if (i < 256) v[0] = v[1] = v[2] = float(i) / 255;  // the gray ramp first: dark tones are where tables fail
        if (gray) v[1] = v[2] = v[0];
        float exact[3], got[3];
        cmsDoTransform(xf, v, exact, 1);
        conv.Apply(v, got);
        for (int c = 0; c < 3; ++c) {
            const double d = std::fabs(double(std::clamp(exact[c], 0.0f, 1.0f)) - got[c]) * 255.0;
            worst = std::max(worst, d);
            sum += d;
        }
    }
    if (mean) *mean = sum / (samples * 3.0);
    return worst;
}


std::wstring IccDescription(const uint8_t* icc, size_t size)
{
    QuietLcms();
    if (!icc || size < 132) return {};
    cmsHPROFILE h = cmsOpenProfileFromMem(icc, cmsUInt32Number(size));
    std::wstring s = ProfileDescription(h);
    if (h) cmsCloseProfile(h);
    return s;
}

// The Adobe RGB profile as ICC bytes, made once, for a file saved from such a JPEG (AddExifSpaceIcc).
static const std::vector<uint8_t>& AdobeRgbIcc()
{
    static const std::vector<uint8_t> icc = [] {
        QuietLcms();
        std::vector<uint8_t> bytes;
        cmsHPROFILE h = AdobeRgbProfile();
        cmsUInt32Number n = 0;
        if (h && cmsSaveProfileToMem(h, nullptr, &n) && n) {
            bytes.resize(n);
            if (!cmsSaveProfileToMem(h, bytes.data(), &n)) bytes.clear();
        }
        if (h) cmsCloseProfile(h);
        // A fixed creation date (2026-12-17) in place of the clock's: a file saved twice is the same.
        static const uint8_t kDate[12] = {0x07, 0xEA, 0, 12, 0, 17, 0, 0, 0, 0, 0, 0};
        if (bytes.size() >= 128) std::memcpy(bytes.data() + 24, kDate, sizeof kDate);
        return bytes;
    }();
    return icc;
}

void AddExifSpaceIcc(SourceMeta& meta, const std::wstring& file)
{
    const std::wstring ext = ExtensionOf(file);
    if (!meta.icc.empty() || meta.exif.empty() || !(ext == L"jpg" || ext == L"jpeg" || ext == L"jpe" || ext == L"jfif")) return;
    if (ExifColorSpace(meta.exif.data(), meta.exif.size()) != Image::ExifSpace::AdobeRgb) return;
    const std::vector<uint8_t>& icc = AdobeRgbIcc();
    meta.icc.Resize(icc.size());
    if (!icc.empty()) std::memcpy(meta.icc.data(), icc.data(), icc.size());
}

ColorProfile ImageProfile(const Image& img, bool wideManaged)
{
    QuietLcms();
    ColorProfile p;
    p.key = "srgb";
    p.name = L"sRGB";
    p.from = L"assumed";
    const ColorInfo& c = img.color;
    if (c.Managed()) {  // tone-mapped / converted by the shader first (color.h): to sRGB, or to BT.2020 for a wide monitor
        p.from = L"after the HDR / BT.2020 transform";
        if (wideManaged) {
            p.primaries = 9;
            p.transfer = 13;
            p.key = "cicp 9 13";
            p.name = L"BT.2020 (sRGB curve)";
        }
        return p;
    }
    // PNG: cICP goes before iCCP. Elsewhere an ICC profile and a tag that both say something agree (JPEG XL), or
    // the profile is what the file means (AVIF / HEIF with both).
    const bool cicp = c.Tagged() && !c.IsLinear() && KnownTransfer(c.transfer);
    cmsCIExyYTRIPLE rgb;
    cmsCIExyY white;
    const bool cicpKnown = cicp && CicpPrimaries(c.primaries, rgb, white);
    if (!(cicpKnown && img.format == "PNG") && IccHeaderIs(img.icc.data(), img.icc.size(), true, img.isGray)) {
        cmsHPROFILE h = cmsOpenProfileFromMem(img.icc.data(), cmsUInt32Number(img.icc.size()));
        const bool ok = h && cmsIsIntentSupported(h, INTENT_RELATIVE_COLORIMETRIC, LCMS_USED_AS_INPUT);
        std::wstring name = ProfileDescription(h);
        if (h) cmsCloseProfile(h);
        if (ok) {
            p.icc.Resize(img.icc.size());
            std::memcpy(p.icc.data(), img.icc.data(), img.icc.size());
            p.key = IccKey(p.icc);
            p.name = name.empty() ? L"(no description)" : ReadableProfileName(name);
            p.from = L"ICC profile";
            return p;
        }
    }
    if (cicpKnown) {
        p.from = L"CICP tag";
        if (c.primaries == 1 && c.transfer == 13) return p;  // sRGB itself
        p.primaries = c.primaries;
        p.transfer = c.transfer;
        p.key = Format("cicp %u %u", c.primaries, c.transfer);
        ColorInfo shown = c;
        shown.peakNits = 0;
        p.name = Utf8ToWide(ColorDescription(shown));
        return p;
    }
    // A camera JPEG with no profile: the colour space its EXIF names. Only named here: OpenProfile makes it.
    if (img.exifSpace == Image::ExifSpace::AdobeRgb && !img.isGray) {
        p.key = kAdobeRgbKey;
        p.name = L"Adobe RGB (1998)";
        p.from = L"EXIF colour space";
        return p;
    }
    if (img.exifSpace == Image::ExifSpace::Srgb) p.from = L"EXIF colour space";
    if (c.IsLinear() || img.type == PixelType::F32) p.from = L"assumed (data shown through its window)";
    return p;
}

DisplayColor DisplayColorFromFile(const std::wstring& path, MonitorColors colors)
{
    QuietLcms();
    DisplayColor d;
    d.key = "srgb";
    d.mode = L"file";
    if (!path.empty()) UseProfileFile(d, path);
    else if (colors != MonitorColors::Windows) UseColors(d, colors, nullptr);
    return d;
}

DisplayColor QueryDisplayColor(void* monitor, const std::wstring& overridePath, MonitorColors colors)
{
    QuietLcms();
    DisplayColor d;
    d.key = "srgb";
    d.mode = L"SDR";
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!monitor || !GetMonitorInfoW(static_cast<HMONITOR>(monitor), &mi)) return d;
    d.device = mi.szDevice;
    DISPLAYCONFIG_PATH_INFO path{};
    const bool havePath = FindPath(d.device, path);
    if (havePath) {
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        target.header.size = sizeof(target);
        target.header.adapterId = path.targetInfo.adapterId;
        target.header.id = path.targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS) d.monitor = target.monitorFriendlyDeviceName;
    }
    if (havePath) {
        const std::wstring advanced = AdvancedColorMode(path, d.support);
        if (!advanced.empty()) {
            d.mode = advanced;
            d.windowsManages = true;
        }
    }
    if (overridePath.empty() && colors != MonitorColors::Windows) {
        UseColors(d, colors, monitor);
    } else {
        const std::wstring file = !overridePath.empty() ? overridePath : WindowsDisplayProfile(d.device, havePath ? &path : nullptr);
        if (file.empty()) return d;
        UseProfileFile(d, file);
    }
    if (d.windowsManages) {  // Windows converts the sRGB frame to the monitor itself: converting here would do it twice
        d.icc.Clear();
        d.key = "srgb";
    }
    return d;
}

DisplayColor WideDisplayColor(const float xy[4][2], MonitorColors colors)
{
    QuietLcms();
    DisplayColor d;
    if (colors == MonitorColors::Srgb) return d;
    if (colors == MonitorColors::DisplayP3 || colors == MonitorColors::AdobeRgb) {
        UseColors(d, colors, nullptr);
    } else {
        cmsCIExyYTRIPLE rgb;
        cmsCIExyY white;
        const bool named = PrimariesOf(xy, rgb, white);
        if (!named) CicpPrimaries(9, rgb, white);
        UseMade(d, ProfileOf(rgb, white));
        d.name = named ? L"the monitor's own" : L"BT.2020 (the monitor does not say)";
    }
    cmsHPROFILE from = d.icc.empty() ? nullptr : cmsOpenProfileFromMem(d.icc.data(), cmsUInt32Number(d.icc.size())), to = cmsCreate_sRGBProfile();
    double m[3][3];
    const bool ok = from && to && d.gamut >= 1.05 && ColorantMatrix(from, to, false, m);
    if (from) cmsCloseProfile(from);
    if (to) cmsCloseProfile(to);
    if (!ok) {
        d.key.clear();
        return d;
    }
    // White to white exactly: the profiles' rounding (16 bits) would tint it by a hair.
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) d.toScRgb[r][c] = float(m[r][c] / (m[r][0] + m[r][1] + m[r][2]));
    d.scRgb = true;
    d.key = "scrgb " + d.key;  // (not the same conversion as to a monitor of these colours Deneb converts for itself)
    return d;
}

std::shared_ptr<const ColorConversion> ColorConversion::Make(const ColorProfile& src, const DisplayColor& dst, std::string& err)
{
    QuietLcms();
    err.clear();
    if (src.key == dst.key && !dst.scRgb) return nullptr;
    const double t0 = NowMs();
    cmsHPROFILE in = OpenProfile(src);
    cmsHPROFILE out = dst.icc.empty() ? cmsCreate_sRGBProfile() : cmsOpenProfileFromMem(dst.icc.data(), cmsUInt32Number(dst.icc.size()));
    if (!in || !out) {
        if (in) cmsCloseProfile(in);
        if (out) cmsCloseProfile(out);
        err = !in ? "the image's profile cannot be read" : "the display profile cannot be read";
        return nullptr;
    }
    const bool gray = cmsGetColorSpace(in) == cmsSigGrayData;
    // Relative colorimetric with black point compensation, as image editors show a picture on a monitor: white is
    // the monitor's white, colours outside its gamut are clipped, the image's black lands on the monitor's.
    cmsHTRANSFORM xf = cmsCreateTransform(in, gray ? TYPE_GRAY_FLT : TYPE_RGB_FLT, out, TYPE_RGB_FLT, INTENT_RELATIVE_COLORIMETRIC,
                                          cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_NOCACHE);
    if (!xf) {
        cmsCloseProfile(in);
        cmsCloseProfile(out);
        err = "lcms2 cannot convert between the two profiles";
        return nullptr;
    }
    // The same as stored: every colour of a 17-node grid within three quarters of an 8-bit step of itself (the gray
    // axis of a gray image). Two encodings of one colour space differ by about that much: Windows' own "sRGB Color
    // Space Profile.icm", the profile of most monitors, is 0.37 step from lcms2's sRGB on the grid and 0.52 at worst
    // over every 8-bit colour, where 0.04% of them would move by one step. Converting would change nothing one could
    // see, and an untagged or sRGB image is drawn as stored, as it was without colour management.
    if (!dst.scRgb) {
        constexpr uint32_t G = 17;
        std::vector<float> a, b(size_t(G) * G * G * 3);
        a.reserve(b.size());
        for (uint32_t z = 0; z < G; ++z)
            for (uint32_t y = 0; y < G; ++y)
                for (uint32_t x = 0; x < G; ++x) {
                    if (gray) a.push_back(float(x) / (G - 1));
                    else for (uint32_t v : {x, y, z}) a.push_back(float(v) / (G - 1));
                }
        const size_t n = gray ? a.size() : a.size() / 3;
        cmsDoTransform(xf, a.data(), b.data(), cmsUInt32Number(n));
        double worst = 0;
        for (size_t i = 0; i < n; ++i)
            for (int c = 0; c < 3; ++c) worst = std::max(worst, double(std::fabs(std::clamp(b[i * 3 + c], 0.0f, 1.0f) - a[gray ? i : i * 3 + c])));
        if (worst * 255.0 < 0.75) {
            cmsDeleteTransform(xf);
            cmsCloseProfile(in);
            cmsCloseProfile(out);
            return nullptr;
        }
    }
    auto conv = std::make_shared<ColorConversion>();
    double m[3][3] = {};
    bool haveMatrix = false;
    {
        const ToneCurves inTrc(in), outTrc(out);
        if (!forceTable && inTrc.On() && outTrc.On() && (haveMatrix = ColorantMatrix(in, out, gray, m))) {
            conv->FillMatrix(inTrc, outTrc, m);
            conv->matrix = true;
            // As lcms2 has it, or the table after all (a profile whose black point is not its curves' zero).
            if (Worst(xf, gray, *conv, 4096, nullptr) >= 0.5) {
                conv->FillTable(xf, gray);
                conv->matrix = false;
            }
        } else {
            conv->FillTable(xf, gray);
        }
    }
    {
        static const float kRgb[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, kGray[3] = {64 / 255.0f, 128 / 255.0f, 192 / 255.0f};
        float out3[9];
        cmsDoTransform(xf, gray ? kGray : kRgb, out3, 3);
        for (int i = 0; i < 9; ++i) {
            conv->sample[i / 3][i % 3] = std::clamp(out3[i], 0.0f, 1.0f);
            conv->clipped |= out3[i] < -0.002f || out3[i] > 1.002f;
        }
        // lcms2 may clip on its way: the matrix between the two linear spaces says it whatever it returns (a primary
        // goes to its column, which lies beyond 0..1 when the monitor cannot show that primary).
        if (haveMatrix && !gray)
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c) conv->clipped |= m[r][c] < -0.002 || m[r][c] > 1.002;
    }
    if (conv->matrix && !gray) {
        const cmsTagSignature tags[3] = {cmsSigRedColorantTag, cmsSigGreenColorantTag, cmsSigBlueColorantTag};
        double y[3], sum = 0;
        for (int c = 0; c < 3; ++c) {
            const auto* xyz = static_cast<const cmsCIEXYZ*>(cmsReadTag(out, tags[c]));
            sum += y[c] = xyz ? std::max(xyz->Y, 0.0) : 0;
        }
        if (sum > 0)
            for (int c = 0; c < 3; ++c) conv->luma[c] = float(y[c] / sum);
        // The most saturated and brightest colours there are: red, yellow, green, cyan, blue, magenta.
        for (int k = 1; k < 7; ++k) {
            const float s[3] = {float(k & 1), float(k >> 1 & 1), float(k >> 2 & 1)};
            float v[3], light = 0;
            for (int r = 0; r < 3; ++r) light += conv->luma[r] * (v[r] = float(m[r][0] * s[0] + m[r][1] * s[1] + m[r][2] * s[2]));
            const float hi = std::max({v[0], v[1], v[2]}), lo = std::min({v[0], v[1], v[2]}), a = (light + hi) / 2;
            if (a > 0) conv->most.low = std::max(conv->most.low, (a - lo) / a);
            conv->most.high = std::max(conv->most.high, hi);
        }
        if (conv->most.low <= GamutReach::kLeast) conv->most.low = 1;
        if (conv->most.high <= GamutReach::kLeast) conv->most.high = 1;
    }
    static std::atomic<uint64_t> made{0};
    conv->id = ++made;
    cmsDeleteTransform(xf);
    cmsCloseProfile(in);
    cmsCloseProfile(out);
    // For the GPU: RGBA floats.
    conv->shapeTex_.resize(size_t(kCurve) * 4);
    conv->unshapeTex_.resize(size_t(kCurve) * 4);
    for (uint32_t i = 0; i < kCurve; ++i)
        for (int c = 0; c < 4; ++c) {
            conv->shapeTex_[size_t(i) * 4 + c] = c < 3 ? conv->shape_[c][i] : 1.0f;
            conv->unshapeTex_[size_t(i) * 4 + c] = c < 3 ? conv->unshape_[c][i] : 1.0f;
        }
    const size_t count = conv->table_.size() / 3;
    conv->tableTex_.resize(count * 4);
    for (size_t i = 0; i < count; ++i)
        for (int c = 0; c < 4; ++c) conv->tableTex_[i * 4 + c] = c < 3 ? conv->table_[i * 3 + c] : 1.0f;
    conv->key = src.key + "|" + dst.key;
    conv->buildMs = NowMs() - t0;
    return conv;
}

// Two matrix / TRC profiles: in linear light, one is a matrix of the other (both white points on the PCS's D50).
// Curve in: each channel's tone curve (value -> linear); table: the matrix, which its nodes hold exactly (any affine
// function is interpolated exactly, so no colour between them is off); curve out: the monitor's curves back, looked
// up by the square root of linear light (fine steps where a gamma curve is steep).
void ColorConversion::FillMatrix(const ToneCurves& in, const ToneCurves& out, const double m[3][3])
{
    for (int c = 0; c < 3; ++c) {
        shape_[c].resize(kCurve);
        unshape_[c].resize(kCurve);
        shape8_[c].resize(256);
        for (uint32_t i = 0; i < kCurve; ++i) {
            const float v = float(i) / (kCurve - 1);
            shape_[c][i] = std::clamp(cmsEvalToneCurveFloat(in.fwd[c], v), 0.0f, 1.0f);
            unshape_[c][i] = std::clamp(cmsEvalToneCurveFloat(out.rev[c], v * v), 0.0f, 1.0f);
        }
        for (uint32_t i = 0; i < 256; ++i) shape8_[c][i] = std::clamp(cmsEvalToneCurveFloat(in.fwd[c], float(i) / 255), 0.0f, 1.0f);
    }
    constexpr uint32_t N = kNodes;
    table_.resize(size_t(N) * N * N * 3);
    for (uint32_t b = 0, i = 0; b < N; ++b)
        for (uint32_t g = 0; g < N; ++g)
            for (uint32_t r = 0; r < N; ++r, ++i) {
                const double v[3] = {double(r) / (N - 1), double(g) / (N - 1), double(b) / (N - 1)};
                for (int c = 0; c < 3; ++c) table_[size_t(i) * 3 + c] = float(m[c][0] * v[0] + m[c][1] * v[1] + m[c][2] * v[2]);
            }
}

// Any other pair: the table holds lcms2's conversion of the values themselves (as lcms2 interpolates its own
// tables), the curves are none (in) and the square (out, the inverse of the square root the shader takes).
void ColorConversion::FillTable(void* xf, bool gray)
{
    for (int c = 0; c < 3; ++c) {
        shape_[c].resize(kCurve);
        unshape_[c].resize(kCurve);
        shape8_[c].resize(256);
        for (uint32_t i = 0; i < kCurve; ++i) {
            const float v = float(i) / (kCurve - 1);
            shape_[c][i] = v;
            unshape_[c][i] = v * v;
        }
        for (uint32_t i = 0; i < 256; ++i) shape8_[c][i] = float(i) / 255;
    }
    constexpr uint32_t N = kNodes;
    const size_t count = size_t(N) * N * N;
    std::vector<float> input(count * (gray ? 1 : 3));
    table_.resize(count * 3);
    for (uint32_t b = 0, i = 0; b < N; ++b)
        for (uint32_t g = 0; g < N; ++g)
            for (uint32_t r = 0; r < N; ++r, ++i) {
                const float v[3] = {float(r) / (N - 1), float(g) / (N - 1), float(b) / (N - 1)};
                if (gray) input[i] = (v[0] + v[1] + v[2]) / 3;
                else std::memcpy(&input[size_t(i) * 3], v, sizeof(v));
            }
    // In slices across the pool (cmsFLAGS_NOCACHE: one transform is safe on several threads at once).
    ParallelRange(count, 4096, [&](size_t from, size_t to) {
        cmsDoTransform(xf, input.data() + from * (gray ? 1 : 3), table_.data() + from * 3, cmsUInt32Number(to - from));
    });
    for (float& v : table_) v = std::clamp(v, 0.0f, 1.0f);
}

void ColorConversion::Run(const float shaped[3], float out[3], const GamutFit& fit) const
{
    constexpr float k = float(kNodes - 1);
    float t[3];
    Tetra(table_.data(), shaped[0] * k, shaped[1] * k, shaped[2] * k, t);
    if (fit.On())
        FitGamut(t, std::max(luma[0] * t[0] + luma[1] * t[1] + luma[2] * t[2], 0.0f), std::min({shaped[0], shaped[1], shaped[2]}),
                 std::max({shaped[0], shaped[1], shaped[2]}), fit);
    for (int c = 0; c < 3; ++c) out[c] = CurveAt(unshape_[c], std::sqrt(std::clamp(t[c], 0.0f, 1.0f)));
}

void ColorConversion::Apply(const float in[3], float out[3]) const
{
    float s[3];
    for (int c = 0; c < 3; ++c) s[c] = CurveAt(shape_[c], in[c]);
    Run(s, out);
}

GamutFit ColorConversion::FitOf(const Image& img) const
{
    if (!most.On() || !GamutFitOn() || img.pixels.empty() || img.srcChannels <= 2 || img.IsRawBayer() || img.IsCmyk()) return {};
    const ColorTransform t = MakeColorTransform(img, OutputInfo{}, true);  // (off for an SDR image: its values are the profile's)
    const double samples = t.Active() ? 16384 : 65536;  // (the transform's pow() for each)
    const uint32_t step = std::max(1u, uint32_t(std::ceil(std::sqrt(double(img.width) * img.height / samples))));
    const uint32_t rows = (img.height + step - 1) / step;
    const float inv = 1.0f / float(img.NominalMax());
    std::vector<GamutReach> part((size_t(rows) + 15) / 16);
    std::atomic<size_t> count{0};
    ParallelRange(part.size(), 1, [&](size_t p0, size_t p1) {
        for (size_t p = p0; p < p1; ++p) {
            size_t n = 0;
            for (uint32_t r = uint32_t(p) * 16; r < std::min(rows, uint32_t(p + 1) * 16); ++r)
                for (uint32_t x = uint32_t(uint64_t(r) * 3 % step); x < img.width; x += step, ++n) {
                    float v[3], s[3], c[3];
                    for (uint32_t i = 0; i < 3; ++i) v[i] = float(img.Sample(x, r * step, i)) * inv;
                    if (t.Active()) {
                        const float in[3] = {v[0], v[1], v[2]};
                        ApplyColorTransform(t, in, v);
                    }
                    for (int i = 0; i < 3; ++i) s[i] = CurveAt(shape_[i], std::isfinite(v[i]) ? v[i] : 0.0f);
                    Tetra(table_.data(), s[0] * float(kNodes - 1), s[1] * float(kNodes - 1), s[2] * float(kNodes - 1), c);
                    part[p].Add(c, std::max(luma[0] * c[0] + luma[1] * c[1] + luma[2] * c[2], 0.0f), std::max({s[0], s[1], s[2]}));
                }
            count += n;
        }
    });
    for (size_t p = 1; p < part.size(); ++p) part[0].Merge(part[p]);
    return part.empty() ? GamutFit{} : part[0].Fit(count);
}

void ColorConversion::ApplyBGRA(uint32_t* px, size_t n, const GamutFit& fit) const
{
    for (size_t i = 0; i < n; ++i) {
        const uint32_t p = px[i];
        const float s[3] = {shape8_[0][(p >> 16) & 0xFF], shape8_[1][(p >> 8) & 0xFF], shape8_[2][p & 0xFF]};
        float o[3];
        Run(s, o, fit);
        const auto q = [](float v) { return uint32_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        px[i] = (p & 0xFF000000u) | q(o[0]) << 16 | q(o[1]) << 8 | q(o[2]);
    }
}

void ColorConversion::Check(const ColorProfile& src, const DisplayColor& dst, const ColorConversion& conv, int samples, double& worst,
                            double& mean)
{
    worst = mean = 0;
    cmsHPROFILE in = OpenProfile(src);
    cmsHPROFILE out = dst.icc.empty() ? cmsCreate_sRGBProfile() : cmsOpenProfileFromMem(dst.icc.data(), cmsUInt32Number(dst.icc.size()));
    const bool gray = in && cmsGetColorSpace(in) == cmsSigGrayData;
    cmsHTRANSFORM xf = in && out ? cmsCreateTransform(in, gray ? TYPE_GRAY_FLT : TYPE_RGB_FLT, out, TYPE_RGB_FLT, INTENT_RELATIVE_COLORIMETRIC,
                                                       cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_NOCACHE)
                                 : nullptr;
    if (in) cmsCloseProfile(in);
    if (out) cmsCloseProfile(out);
    if (!xf) return;
    worst = Worst(xf, gray, conv, samples, &mean);
    cmsDeleteTransform(xf);
}

} // namespace deneb
