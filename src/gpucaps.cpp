// deneb-cli gpucaps: what this PC offers Deneb's GPU paths, printed for a report from a PC the developer does not have
// (the first Windows on ARM64 device, a GPU whose integrated path stays off). It reads and measures, and changes nothing.
//
// For each GPU: its ids, its Direct3D 11 features (igpu.cpp's CreateUmaDevice takes one with unified memory whose default
// buffers map), whether such a buffer really maps and how fast the CPU reads it (memory the driver maps uncached reads at a
// few hundred MB/s, and an image left in it would be slow to save), and the video decoders codec/avifgpu.cpp and
// codec/heifgpu.cpp look for. Then Media Foundation's decoders: for JPEG the GPU driver's own (igpu.cpp), for HEVC and AV1
// Windows' (from the Microsoft Store), which work on the GPU's video block.
#include "gpucaps.h"

#include "arch.h"
#include "util.h"

#include <windows.h>
#include <initguid.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace deneb {

namespace {

using Microsoft::WRL::ComPtr;

const char* YesNo(bool b) { return b ? "yes" : "no"; }

std::string GuidText(const GUID& g)
{
    return Format("%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", g.Data1, g.Data2, g.Data3, g.Data4[0], g.Data4[1], g.Data4[2],
                  g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
}

// A video subtype: the four letters of its code, or the number.
std::string SubtypeText(const GUID& g)
{
    const char c[4] = {char(g.Data1), char(g.Data1 >> 8), char(g.Data1 >> 16), char(g.Data1 >> 24)};
    if (std::all_of(c, c + 4, [](char x) { return x > 32 && x < 127; })) return std::string(c, 4);
    return Format("%lu", g.Data1);
}

const char* MachineText(USHORT m)
{
    switch (m) {
    case IMAGE_FILE_MACHINE_AMD64: return "x64";
    case IMAGE_FILE_MACHINE_ARM64: return "ARM64";
    case IMAGE_FILE_MACHINE_I386: return "x86";
    default: return "?";
    }
}

void PrintSystem()
{
    OSVERSIONINFOW v{sizeof v};
    using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    if (auto get = reinterpret_cast<RtlGetVersion>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))) get(&v);
    USHORT process = 0, native = 0;
    using IsWow64Process2 = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
    if (auto is = reinterpret_cast<IsWow64Process2>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process2")))
        is(GetCurrentProcess(), &process, &native);
    wchar_t cpu[256] = L"";
    DWORD bytes = sizeof cpu;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", RRF_RT_REG_SZ, nullptr,
                 cpu, &bytes);
    MEMORYSTATUSEX mem{sizeof mem};
    GlobalMemoryStatusEx(&mem);
    printf("Windows %lu.%lu.%lu on %s; this program: %s, %s kernels\n", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber,
           MachineText(native), DENEB_NEON ? "ARM64" : "x64", DENEB_NEON ? "NEON" : "AVX2");
    printf("CPU: %s, %lu logical processors, %.1f GB of memory\n", WideToUtf8(cpu).c_str(), GetActiveProcessorCount(ALL_PROCESSOR_GROUPS),
           mem.ullTotalPhys / 1073741824.0);
    // The kinds of core there are (Snapdragon X: one or two), by how fast Windows takes them to be.
    DWORD need = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &need);
    std::vector<uint8_t> info(need);
    int kinds[256] = {};
    if (need && GetLogicalProcessorInformationEx(RelationProcessorCore, reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(info.data()), &need))
        for (DWORD at = 0; at < need;) {
            const auto* p = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(info.data() + at);
            ++kinds[p->Processor.EfficiencyClass];
            at += p->Size;
        }
    printf("cores:");
    for (int i = 255; i >= 0; --i)
        if (kinds[i]) printf(" %d of class %d", kinds[i], i);
    printf("\n");
}

// A default-usage buffer made and mapped as the integrated GPU's paths do, and how fast the CPU reads it.
void PrintMapping(ID3D11Device* dev, ID3D11DeviceContext* ctx)
{
    constexpr UINT kBytes = 64u << 20;
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = kBytes;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    ComPtr<ID3D11Buffer> b;
    HRESULT hr = dev->CreateBuffer(&bd, nullptr, &b);
    if (FAILED(hr)) { printf("  a default buffer for the CPU: CreateBuffer failed (0x%08lX)\n", hr); return; }
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(hr = ctx->Map(b.Get(), 0, D3D11_MAP_READ_WRITE, 0, &m)) || !m.pData) {
        printf("  a default buffer for the CPU: Map failed (0x%08lX)\n", hr);
        return;
    }
    std::vector<uint8_t> own(kBytes, 1), other(kBytes, 2);
    auto rate = [&](void* to, const void* from) {
        double best = 1e30;
        for (int i = 0; i < 5; ++i) {
            const double t = NowMs();
            std::memcpy(to, from, kBytes);
            best = std::min(best, NowMs() - t);
        }
        return kBytes / 1e6 / best;
    };
    const double write = rate(m.pData, own.data()), read = rate(own.data(), m.pData), plain = rate(own.data(), other.data());
    printf("  a default buffer mapped: written at %.1f GB/s, read at %.1f GB/s (own memory: %.1f)\n", write, read, plain);
    ctx->Unmap(b.Get(), 0);
}

void PrintVideo(ID3D11Device* dev)
{
    ComPtr<ID3D11VideoDevice> video;
    if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&video)))) { printf("  video decoding: none\n"); return; }
    struct { const GUID* id; const char* name; } known[] = {
        {&D3D11_DECODER_PROFILE_H264_VLD_NOFGT, "H.264"},
        {&D3D11_DECODER_PROFILE_HEVC_VLD_MAIN, "HEVC Main (HEIC)"},
        {&D3D11_DECODER_PROFILE_HEVC_VLD_MAIN10, "HEVC Main 10"},
        {&D3D11_DECODER_PROFILE_VP9_VLD_PROFILE0, "VP9"},
        {&D3D11_DECODER_PROFILE_AV1_VLD_PROFILE0, "AV1 Main (AVIF)"},
        {&D3D11_DECODER_PROFILE_AV1_VLD_PROFILE1, "AV1 High"},
    };
    const UINT n = video->GetVideoDecoderProfileCount();
    printf("  video decoder profiles: %u\n", n);
    for (UINT i = 0; i < n; ++i) {
        GUID g{};
        if (FAILED(video->GetVideoDecoderProfile(i, &g))) continue;
        std::string name = GuidText(g);
        for (const auto& k : known)
            if (*k.id == g) name = k.name;
        BOOL nv12 = FALSE, p010 = FALSE;
        video->CheckVideoDecoderFormat(&g, DXGI_FORMAT_NV12, &nv12);
        video->CheckVideoDecoderFormat(&g, DXGI_FORMAT_P010, &p010);
        printf("    %s:%s%s", name.c_str(), nv12 ? " NV12" : "", p010 ? " P010" : "");
        UINT largest = 0;  // of these squares
        for (UINT size : {2048u, 4096u, 8192u, 16384u}) {
            const D3D11_VIDEO_DECODER_DESC d{g, size, size, nv12 ? DXGI_FORMAT_NV12 : DXGI_FORMAT_P010};
            UINT c = 0;
            if (SUCCEEDED(video->GetVideoDecoderConfigCount(&d, &c)) && c) largest = size;
        }
        printf(largest ? "; %u x %u at least\n" : "; not 2048 x 2048\n", largest, largest);
    }
}

void PrintAdapter(PFN_D3D11_CREATE_DEVICE createDevice, IDXGIAdapter1* a, UINT index)
{
    DXGI_ADAPTER_DESC1 d{};
    if (FAILED(a->GetDesc1(&d))) return;
    LARGE_INTEGER umd{};
    const HRESULT driver = a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd);
    printf("\nGPU %u: %s\n", index, WideToUtf8(d.Description).c_str());
    printf("  vendor 0x%04X, device 0x%04X, revision %u, id %08lX:%08lX%s\n", d.VendorId, d.DeviceId, d.Revision, d.AdapterLuid.HighPart,
           d.AdapterLuid.LowPart, d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE ? ", software" : "");
    if (SUCCEEDED(driver))
        printf("  driver %u.%u.%u.%u\n", HIWORD(umd.HighPart), LOWORD(umd.HighPart), HIWORD(umd.LowPart), LOWORD(umd.LowPart));
    printf("  memory: %.1f GB of its own, %.1f GB shared\n", d.DedicatedVideoMemory / 1073741824.0, d.SharedSystemMemory / 1073741824.0);
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL level{};
    HRESULT hr = E_FAIL;
    for (UINT flags : {UINT(D3D11_CREATE_DEVICE_VIDEO_SUPPORT), 0u})
        if (FAILED(hr)) hr = createDevice(a, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, UINT(std::size(levels)), D3D11_SDK_VERSION, &dev, &level, &ctx);
    if (FAILED(hr)) { printf("  D3D11CreateDevice failed (0x%08lX)\n", hr); return; }
    D3D11_FEATURE_DATA_D3D11_OPTIONS o0{};
    D3D11_FEATURE_DATA_D3D11_OPTIONS1 o1{};
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 o2{};
    D3D11_FEATURE_DATA_ARCHITECTURE_INFO arch{};
    D3D11_FEATURE_DATA_DOUBLES doubles{};
    D3D11_FEATURE_DATA_SHADER_MIN_PRECISION_SUPPORT minp{};
    dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &o0, sizeof o0);
    dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS1, &o1, sizeof o1);
    dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &o2, sizeof o2);
    dev->CheckFeatureSupport(D3D11_FEATURE_ARCHITECTURE_INFO, &arch, sizeof arch);
    dev->CheckFeatureSupport(D3D11_FEATURE_DOUBLES, &doubles, sizeof doubles);
    dev->CheckFeatureSupport(D3D11_FEATURE_SHADER_MIN_PRECISION_SUPPORT, &minp, sizeof minp);
    printf("  Direct3D 11 feature level %u_%u; tile based: %s; doubles in shaders: %s\n", UINT(level) >> 12, UINT(level) >> 8 & 15,
           YesNo(arch.TileBasedDeferredRenderer), YesNo(doubles.DoublePrecisionFloatShaderOps));
    printf("  unified memory: %s; default buffers map: %s   (the integrated GPU's paths need both)\n", YesNo(o2.UnifiedMemoryArchitecture),
           YesNo(o1.MapOnDefaultBuffers));
    printf("  maps without overwrite, constants: %s, views: %s; partial constant buffers: %s; min precision: compute %u, pixel %u\n",
           YesNo(o0.MapNoOverwriteOnDynamicConstantBuffer), YesNo(o0.MapNoOverwriteOnDynamicBufferSRV), YesNo(o0.ConstantBufferPartialUpdate),
           minp.AllOtherShaderStagesMinPrecision, minp.PixelShaderMinPrecision);
    struct { DXGI_FORMAT f; const char* name; } formats[] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM, "RGBA8"}, {DXGI_FORMAT_R16G16B16A16_UNORM, "RGBA16"}, {DXGI_FORMAT_R16G16B16A16_FLOAT, "RGBA16F"},
        {DXGI_FORMAT_R32G32B32A32_FLOAT, "RGBA32F"}, {DXGI_FORMAT_R16_UNORM, "R16"}, {DXGI_FORMAT_R32_FLOAT, "R32F"},
        {DXGI_FORMAT_NV12, "NV12"}, {DXGI_FORMAT_P010, "P010"}, {DXGI_FORMAT_YUY2, "YUY2"},
    };
    printf("  formats (t: a texture shaders read, f: filtered, r: drawn to, u: written by a compute shader, d: decoded to):");
    for (const auto& f : formats) {
        UINT s = 0;
        dev->CheckFormatSupport(f.f, &s);
        printf(" %s=%s%s%s%s%s", f.name, s & D3D11_FORMAT_SUPPORT_SHADER_LOAD ? "t" : "", s & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE ? "f" : "",
               s & D3D11_FORMAT_SUPPORT_RENDER_TARGET ? "r" : "", s & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW ? "u" : "",
               s & D3D11_FORMAT_SUPPORT_DECODER_OUTPUT ? "d" : "");
    }
    printf("\n");
    if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && o1.MapOnDefaultBuffers) PrintMapping(dev.Get(), ctx.Get());
    PrintVideo(dev.Get());
}

void PrintTransforms()
{
    HMODULE m = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto startup = m ? reinterpret_cast<decltype(&::MFStartup)>(GetProcAddress(m, "MFStartup")) : nullptr;
    auto shutdown = m ? reinterpret_cast<decltype(&::MFShutdown)>(GetProcAddress(m, "MFShutdown")) : nullptr;
    auto enumerate = m ? reinterpret_cast<decltype(&::MFTEnumEx)>(GetProcAddress(m, "MFTEnumEx")) : nullptr;
    if (!startup || !shutdown || !enumerate || FAILED(startup(MF_VERSION, MFSTARTUP_LITE))) {
        printf("\nMedia Foundation: none (a Windows N edition without the media feature pack)\n");
        return;
    }
    printf("\nDecoders of Media Foundation\n");
    for (const GUID& sub : {MFVideoFormat_MJPG, MFVideoFormat_HEVC, MFVideoFormat_AV1}) {
        const UINT32 kind = sub == MFVideoFormat_MJPG ? MFT_ENUM_FLAG_HARDWARE : MFT_ENUM_FLAG_SYNCMFT;  // (as the codecs ask)
        MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, sub};
        IMFActivate** acts = nullptr;
        UINT32 count = 0;
        const HRESULT hr = enumerate(MFT_CATEGORY_VIDEO_DECODER, kind | MFT_ENUM_FLAG_SORTANDFILTER, &in, nullptr, &acts, &count);
        printf("  %s: %s\n", SubtypeText(sub).c_str(), FAILED(hr) ? Format("MFTEnumEx failed (0x%08lX)", hr).c_str() : Format("%u", count).c_str());
        if (FAILED(hr)) continue;
        for (UINT32 i = 0; i < count; ++i) {
            auto text = [&](const GUID& key) {
                WCHAR* s = nullptr;
                UINT32 len = 0;
                std::string r = SUCCEEDED(acts[i]->GetAllocatedString(key, &s, &len)) ? WideToUtf8(s) : std::string("-");
                CoTaskMemFree(s);
                return r;
            };
            UINT64 luid = 0;
            const bool has = SUCCEEDED(acts[i]->GetUINT64(MFT_ENUM_ADAPTER_LUID, &luid));
            printf("    %s; vendor %s; %s; id %s\n", text(MFT_FRIENDLY_NAME_Attribute).c_str(), text(MFT_ENUM_HARDWARE_VENDOR_ID_Attribute).c_str(),
                   text(MFT_ENUM_HARDWARE_URL_Attribute).c_str(), has ? Format("%08X:%08X", UINT(luid >> 32), UINT(luid)).c_str() : "not given");
            UINT8* blob = nullptr;
            UINT32 size = 0;
            if (SUCCEEDED(acts[i]->GetAllocatedBlob(MFT_OUTPUT_TYPES_Attributes, &blob, &size))) {
                const auto* t = reinterpret_cast<const MFT_REGISTER_TYPE_INFO*>(blob);
                printf("      gives:");
                for (UINT32 k = 0; k < size / sizeof *t; ++k) printf(" %s", SubtypeText(t[k].guidSubtype).c_str());
                printf("\n");
                CoTaskMemFree(blob);
            }
            acts[i]->Release();
        }
        CoTaskMemFree(acts);
    }
    shutdown();
}

} // namespace

int PrintGpuCaps()
{
    PrintSystem();
    HMODULE dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE d3d = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using CreateFactory = HRESULT(WINAPI*)(REFIID, void**);
    auto createFactory = dxgi ? reinterpret_cast<CreateFactory>(GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
    auto createDevice = d3d ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(d3d, "D3D11CreateDevice")) : nullptr;
    ComPtr<IDXGIFactory6> factory;
    if (!createFactory || !createDevice || FAILED(createFactory(IID_PPV_ARGS(&factory)))) { printf("no Direct3D 11\n"); return 1; }
    printf("GPUs from the one that draws the least power (the integrated GPU's paths take the first that has what they need)\n");
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_MINIMUM_POWER, IID_PPV_ARGS(&a))); ++i)
        PrintAdapter(createDevice, a.Get(), i);
    PrintTransforms();
    return 0;
}

} // namespace deneb
