#include "codec/xtrans_gpu.h"

#include "arch.h"
#include "codec/lens_gpu.h"
#include "image.h"
#include "util.h"

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "xtrans_derive_cs.h"
#include "xtrans_final_cs.h"
#include "xtrans_green_cs.h"
#include "xtrans_greenblock_cs.h"
#include "xtrans_homogeneity_cs.h"
#include "xtrans_redblue_cs.h"
#include "xtrans_scale_cs.h"
#include "xtrans_solitary_cs.h"

namespace deneb {

namespace {

using Microsoft::WRL::ComPtr;

// XTransCB in xtrans_cs.hlsl.
struct alignas(16) Constants {
    int32_t width, height, scratchTop, scratchRows;
    int32_t range[4];
    int32_t sgRow, sgCol, hasPattern, outTop;
    uint32_t rawPitch, rawLeft, pad[2];
    uint32_t cfa[36];
    int32_t hex[72][2];
    uint32_t black[36];
    int32_t pattern[36];
    float scale[4];
    float xyz[3][4];
    float cam[3][4];
};
static_assert(sizeof(Constants) == 1184, "XTransCB's layout");

enum Pass { kScale, kGreen, kSolitary, kRedBlue, kGreenBlock, kDerive, kHomogeneity, kFinal, kPasses };

// The device of its own (the renderer's is used on its thread), made the first time an X-Trans file is developed and
// kept; one file at a time on it.
struct Gpu {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11ComputeShader> cs[kPasses];
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11ShaderResourceView> cbrt;
};

std::mutex g_mutex;
std::unique_ptr<Gpu> g_gpu;  // under g_mutex; dropped when the device is lost, made again the next time
bool g_noGpu = false;        // no Direct3D 11 hardware device: LibRaw develops

// HoldXTransGpu .. ReleaseXTransGpu: no device is made meanwhile.
std::mutex g_gateMutex;
std::condition_variable g_gateCv;
bool g_held = false;

// false: cancelled while it waited.
bool WaitGate(const std::atomic<bool>* cancel)
{
    std::unique_lock<std::mutex> lock(g_gateMutex);
    while (g_held) {
        if (cancel && cancel->load()) return false;
        g_gateCv.wait_for(lock, std::chrono::milliseconds(50));
    }
    return true;
}

// Scratch rows above and below a band: the rows of green, red and blue its pixels are worked out from.
constexpr int kHalo = 12;

// LibRaw's cube-root table for CIELab, as its cielab() makes it.
const float* CbrtTable()
{
    // As LibRaw::cielab fills it: in single precision, one entry at a time (not vectorized, which could round the
    // cube root differently), the linear part's product and sum apart (not fused).
    static const std::vector<float> table = [] {
        std::vector<float> t(65536);
#pragma loop(no_vector)
        for (int i = 0; i < 65536; ++i) {
            const float r = float(i) / 65535.0f;
            if (r > 0.008856f) {
#if DENEB_NEON
                // x64's table (as ports/libraw/arm64-cbrt.patch): powf's last bit is another one here in 49 entries
                t[size_t(i)] = i == 21289 ? 0x1.5ff694p-1f : float(std::pow(double(r), double(1.f / 3.0f)));
#else
                t[size_t(i)] = powf(r, 1.f / 3.0f);
#endif
            } else {
                volatile float a = 7.787f * r;
                t[size_t(i)] = a + 16.f / 116.0f;
            }
        }
        return t;
    }();
    return table.data();
}

std::string HrText(const char* what, HRESULT hr)
{
    char buf[96];
    std::snprintf(buf, sizeof buf, "%s failed (0x%08lX)", what, static_cast<unsigned long>(hr));
    return buf;
}

bool CreateGpu(Gpu& g, std::string& err)
{
    HMODULE d3d = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto create = d3d ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(d3d, "D3D11CreateDevice")) : nullptr;
    if (!create) { err = "no d3d11.dll"; return false; }
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, UINT(std::size(levels)), D3D11_SDK_VERSION,
                        &g.device, nullptr, &g.context);
    if (hr == E_INVALIDARG)  // a runtime without 11_1
        hr = create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels + 1, 1, D3D11_SDK_VERSION, &g.device, nullptr,
                    &g.context);
    if (FAILED(hr)) { err = HrText("D3D11CreateDevice", hr); return false; }

    const struct { const BYTE* code; size_t size; } shaders[kPasses] = {
        {g_CSScale, sizeof g_CSScale},         {g_CSGreen, sizeof g_CSGreen},
        {g_CSSolitary, sizeof g_CSSolitary},   {g_CSRedBlue, sizeof g_CSRedBlue},
        {g_CSGreenBlock, sizeof g_CSGreenBlock}, {g_CSDerive, sizeof g_CSDerive},
        {g_CSHomogeneity, sizeof g_CSHomogeneity}, {g_CSFinal, sizeof g_CSFinal}};
    for (int i = 0; i < kPasses; ++i)
        if (FAILED(hr = g.device->CreateComputeShader(shaders[i].code, shaders[i].size, nullptr, &g.cs[i]))) {
            err = HrText("CreateComputeShader", hr);
            return false;
        }

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(Constants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(hr = g.device->CreateBuffer(&cb, nullptr, &g.constants))) { err = HrText("CreateBuffer", hr); return false; }

    D3D11_BUFFER_DESC tb{};
    tb.ByteWidth = 65536 * sizeof(float);
    tb.Usage = D3D11_USAGE_IMMUTABLE;
    tb.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA init{CbrtTable(), 0, 0};
    ComPtr<ID3D11Buffer> table;
    if (FAILED(hr = g.device->CreateBuffer(&tb, &init, &table))) { err = HrText("CreateBuffer", hr); return false; }
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = DXGI_FORMAT_R32_FLOAT;
    sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    sv.Buffer.NumElements = 65536;
    if (FAILED(hr = g.device->CreateShaderResourceView(table.Get(), &sv, &g.cbrt))) {
        err = HrText("CreateShaderResourceView", hr);
        return false;
    }
    return true;
}

HRESULT StructuredBuffer(ID3D11Device* dev, UINT stride, UINT count, ComPtr<ID3D11Buffer>& buf,
                         ComPtr<ID3D11UnorderedAccessView>& uav)
{
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = stride * count;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    d.StructureByteStride = stride;
    HRESULT hr = dev->CreateBuffer(&d, nullptr, &buf);
    if (FAILED(hr)) return hr;
    D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_UNKNOWN;
    u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    u.Buffer.NumElements = count;
    return dev->CreateUnorderedAccessView(buf.Get(), &u, &uav);
}

bool Develop(Gpu& g, const XTransJob& job, Image& out, std::string& err, bool& lensDone)
{
    lensDone = false;
    ID3D11Device* dev = g.device.Get();
    ID3D11DeviceContext* ctx = g.context.Get();
    const int w = int(job.width), h = int(job.height);
    HRESULT hr;

    // The sensor's values: the rows of LibRaw's buffer as they are, copied by every thread into a buffer the GPU reads
    // once (handing them to CreateBuffer or a texture took several times as long). Then the scaled mosaic made from them.
    const size_t rawBytes = size_t(job.rawPitch) * job.height;
    D3D11_BUFFER_DESC rd{};
    rd.ByteWidth = UINT((rawBytes + 3) & ~size_t(3));
    rd.Usage = D3D11_USAGE_DYNAMIC;
    rd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    rd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    rd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    D3D11_SHADER_RESOURCE_VIEW_DESC rv{};
    rv.Format = DXGI_FORMAT_R32_TYPELESS;
    rv.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    rv.BufferEx.NumElements = rd.ByteWidth / 4;
    rv.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    ComPtr<ID3D11Buffer> rawBuf;
    ComPtr<ID3D11Texture2D> mosTex;
    ComPtr<ID3D11ShaderResourceView> rawSrv, mosSrv;
    ComPtr<ID3D11UnorderedAccessView> mosUav;
    if (FAILED(hr = dev->CreateBuffer(&rd, nullptr, &rawBuf)) ||
        FAILED(hr = dev->CreateShaderResourceView(rawBuf.Get(), &rv, &rawSrv))) {
        err = HrText("the sensor's buffer", hr);
        return false;
    }
    {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(hr = ctx->Map(rawBuf.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            err = HrText("the sensor's buffer", hr);
            return false;
        }
        auto* dst = static_cast<uint8_t*>(m.pData);
        const auto* src = reinterpret_cast<const uint8_t*>(job.rawRows);
        ParallelRange(rawBytes / 65536 + 1, 4, [&](size_t b0, size_t b1) {
            const size_t from = b0 * 65536, to = std::min(rawBytes, b1 * 65536);
            if (to > from) std::memcpy(dst + from, src + from, to - from);
        });
        ctx->Unmap(rawBuf.Get(), 0);
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = job.width;
    td.Height = job.height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16_UINT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (FAILED(hr = dev->CreateTexture2D(&td, nullptr, &mosTex)) ||
        FAILED(hr = dev->CreateShaderResourceView(mosTex.Get(), nullptr, &mosSrv)) ||
        FAILED(hr = dev->CreateUnorderedAccessView(mosTex.Get(), nullptr, &mosUav))) {
        err = HrText("the mosaic's texture", hr);
        return false;
    }

    // Bands of rows: the scratch of four directions within about 96 MB, the largest one buffer may be on any GPU
    // (128 MB at least).
    const int bandRows = std::clamp(int((96u << 20) / (32u * job.width)) - 2 * kHalo, 16, 256);
    const int scratchRows = bandRows + 2 * kHalo;
    const UINT scratch = UINT(scratchRows) * job.width, band = UINT(bandRows) * job.width;

    // The lens correction in the develop, when it fits (lens_gpu.h): the output rows are then a ring it reads, and
    // only the corrected rows come back.
    LensRing ring;
    bool fused = false;
    if (job.lens) {
        std::string why;
        fused = ring.Plan(*job.lens, job.width, job.height, uint32_t(bandRows), why) && ring.Make(dev, why);
        if (!fused) Log("raw: lens correction not in the X-Trans develop: %s", why.c_str());
    }
    const UINT outRows = fused ? ring.Rows() : UINT(bandRows);

    ComPtr<ID3D11Buffer> rgbBuf, drvBuf, homoBuf, outBuf, staging[2];
    ComPtr<ID3D11UnorderedAccessView> rgbUav, drvUav, homoUav, outUav;
    if (FAILED(hr = StructuredBuffer(dev, 8, 4 * scratch, rgbBuf, rgbUav)) ||
        FAILED(hr = StructuredBuffer(dev, 16, scratch, drvBuf, drvUav)) ||
        FAILED(hr = StructuredBuffer(dev, 4, scratch, homoBuf, homoUav)) ||
        FAILED(hr = StructuredBuffer(dev, 8, outRows * job.width, outBuf, outUav))) {
        err = HrText("the scratch buffers", hr);
        return false;
    }
    D3D11_BUFFER_DESC sd{};
    sd.ByteWidth = 8 * band;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!fused)
        for (auto& s : staging)
            if (FAILED(hr = dev->CreateBuffer(&sd, nullptr, &s))) { err = HrText("the readback buffers", hr); return false; }

    Constants c{};
    c.width = w;
    c.height = h;
    c.scratchRows = scratchRows;
    c.sgRow = job.sgRow;
    c.sgCol = job.sgCol;
    c.hasPattern = job.hasPattern ? 1 : 0;
    c.rawPitch = job.rawPitch;
    c.rawLeft = job.rawLeft;
    for (int r = 0; r < 6; ++r)
        for (int col = 0; col < 6; ++col) {
            c.cfa[r * 6 + col] = job.cfa[r][col];
            c.black[r * 6 + col] = job.black[r][col];
            c.pattern[r * 6 + col] = job.pattern[r][col];
        }
    for (int i = 0; i < 72; ++i) {
        c.hex[i][0] = job.hex[i / 24][i / 8 % 3][i % 8][0];
        c.hex[i][1] = job.hex[i / 24][i / 8 % 3][i % 8][1];
    }
    for (int i = 0; i < 4; ++i) c.scale[i] = job.scale[i];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            c.xyz[i][j] = job.xyzCam[i][j];
            c.cam[i][j] = job.rgbCam[i][j];
        }

    // One pass over [x0, x1) x [y0, y1) (CSSolitary: every third pixel of it each way).
    auto run = [&](Pass pass, int x0, int y0, int x1, int y1) -> bool {
        if (x1 <= x0 || y1 <= y0) return true;
        c.range[0] = x0;
        c.range[1] = y0;
        c.range[2] = x1;
        c.range[3] = y1;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(hr = ctx->Map(g.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
        std::memcpy(m.pData, &c, sizeof c);
        ctx->Unmap(g.constants.Get(), 0);
        const int step = pass == kSolitary ? 3 : 1;
        const UINT nx = UINT((x1 - x0 + step - 1) / step), ny = UINT((y1 - y0 + step - 1) / step);
        ctx->CSSetShader(g.cs[pass].Get(), nullptr, 0);
        ctx->Dispatch((nx + 15) / 16, (ny + 15) / 16, 1);
        return true;
    };

    const double t0 = NowMs();
    ID3D11Buffer* cbs[] = {g.constants.Get()};
    ctx->CSSetConstantBuffers(0, 1, cbs);
    ID3D11ShaderResourceView* scaleSrv[] = {rawSrv.Get()};
    ID3D11UnorderedAccessView* scaleUav[] = {mosUav.Get()};
    ctx->CSSetShaderResources(0, 1, scaleSrv);
    ctx->CSSetUnorderedAccessViews(0, 1, scaleUav, nullptr);
    if (!run(kScale, 0, 0, w, h)) { err = HrText("Map", hr); return false; }
    ID3D11UnorderedAccessView* none[4] = {};
    ctx->CSSetUnorderedAccessViews(0, 4, none, nullptr);
    // The develop's state (again after each step of the lens correction, which binds its own).
    auto bind = [&] {
        ctx->CSSetConstantBuffers(0, 1, cbs);
        ID3D11ShaderResourceView* srvs[] = {nullptr, mosSrv.Get(), g.cbrt.Get()};
        ctx->CSSetShaderResources(0, 3, srvs);
        ID3D11UnorderedAccessView* uavs[] = {rgbUav.Get(), drvUav.Get(), homoUav.Get(), outUav.Get()};
        ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
    };
    bind();

    out.Allocate(job.width, job.height, 3, PixelType::U16, 16);
    if (out.RowBytes() != size_t(job.width) * 8u) { err = "unexpected row size"; return false; }

    // The first solitary green at or below row (or column) 5 (LibRaw's first tile starts at 3).
    const int solRow0 = (3 - job.sgRow + 4) / 3 * 3 + job.sgRow, solCol0 = (3 - job.sgCol + 4) / 3 * 3 + job.sgCol;
    auto readBack = [&](int b) -> bool {
        const int y0 = b * bandRows, y1 = std::min(h, y0 + bandRows);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(hr = ctx->Map(staging[b & 1].Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        const auto* src = static_cast<const uint8_t*>(m.pData);
        uint8_t* dst = out.Row(uint32_t(y0));
        const size_t rowBytes = out.RowBytes();
        ParallelRange(size_t(y1 - y0), 16, [&](size_t r0, size_t r1) {
            std::memcpy(dst + r0 * rowBytes, src + r0 * rowBytes, (r1 - r0) * rowBytes);
        });
        ctx->Unmap(staging[b & 1].Get(), 0);
        return true;
    };

    const int bands = (h + bandRows - 1) / bandRows;
    for (int b = 0; b < bands; ++b) {
        if (job.cancel && job.cancel->load(std::memory_order_relaxed)) { err = "cancelled"; return false; }
        const int y0 = b * bandRows, y1 = std::min(h, y0 + bandRows);
        c.scratchTop = std::max(0, y0 - kHalo);
        c.outTop = fused ? y0 - y0 % int(outRows) : y0;  // the ring: row y at y % outRows (a multiple of bandRows)
        // Each pass over the rows the next needs (see xtrans_cs.hlsl), within the rows LibRaw works each step on.
        int solTop = std::max(solRow0, y0 - 10);
        solTop += ((job.sgRow - solTop) % 3 + 3) % 3;
        if (!run(kGreen, 3, std::max(3, y0 - kHalo), w - 3, std::min(h - 3, y1 + kHalo)) ||
            !run(kSolitary, solCol0, solTop, w - 5, std::min(h - 5, y1 + 10)) ||
            !run(kRedBlue, 6, std::max(6, y0 - 9), w - 6, std::min(h - 6, y1 + 9)) ||
            !run(kGreenBlock, 5, std::max(5, y0 - 7), w - 5, std::min(h - 5, y1 + 7)) ||
            !run(kDerive, 6, std::max(6, y0 - 4), w - 6, std::min(h - 6, y1 + 4)) ||
            !run(kHomogeneity, 7, std::max(7, y0 - 2), w - 7, std::min(h - 7, y1 + 2)) ||
            !run(kFinal, 0, y0, w, y1)) {
            err = HrText("Map", hr);
            return false;
        }
        if (fused) {
            if (!ring.Advance(ctx, outUav.Get(), uint32_t(y1), out, err)) return false;
            bind();
            continue;
        }
        ctx->CopyResource(staging[b & 1].Get(), outBuf.Get());
        ctx->Flush();
        if (b > 0 && !readBack(b - 1)) { err = HrText("reading back", hr); return false; }
    }
    if (fused ? !ring.Finish(ctx, out, err) : !readBack(bands - 1)) {
        if (!fused) err = HrText("reading back", hr);
        return false;
    }
    ctx->ClearState();
    lensDone = fused;
    if (fused)
        Log("raw: X-Trans developed and lens corrected on the GPU in %.0f ms (%d bands of %d rows; the lens's %zu of %u, "
            "a ring of %u rows)", NowMs() - t0, bands, bandRows, ring.Bands(), ring.BandRows(), ring.Rows());
    else
        Log("raw: X-Trans developed on the GPU in %.0f ms (%d bands of %d rows)", NowMs() - t0, bands, bandRows);
    return true;
}

// Under g_mutex.
bool EnsureGpu(std::string& err)
{
    if (g_gpu) return true;
    if (g_noGpu) { err = "no Direct3D 11 GPU"; return false; }
    auto g = std::make_unique<Gpu>();
    const double t0 = NowMs();
    if (!CreateGpu(*g, err)) {
        g_noGpu = true;
        Log("raw: no GPU for X-Trans files: %s", err.c_str());
        return false;
    }
    Log("raw: X-Trans GPU device made in %.0f ms", NowMs() - t0);
    g_gpu = std::move(g);
    return true;
}

}  // namespace

void HoldXTransGpu()
{
    std::lock_guard<std::mutex> lock(g_gateMutex);
    g_held = true;
}

void ReleaseXTransGpu()
{
    {
        std::lock_guard<std::mutex> lock(g_gateMutex);
        g_held = false;
    }
    g_gateCv.notify_all();
}

void PrepareXTransGpu()
{
    // Once: the device then stays (made again in DevelopXTransGpu if it is lost).
    static std::atomic<bool> started{false};
    if (started.exchange(true)) return;
    std::thread([] {
        WaitGate(nullptr);
        std::lock_guard<std::mutex> lock(g_mutex);
        std::string err;
        EnsureGpu(err);
    }).detach();
}

bool DevelopXTransGpu(const XTransJob& job, Image& out, std::string& err, bool* lensDone)
{
    bool fused = false;
    if (!WaitGate(job.cancel)) {
        err = "cancelled";
        return false;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!EnsureGpu(err)) return false;
    if (Develop(*g_gpu, job, out, err, fused)) {
        if (lensDone) *lensDone = fused;
        return true;
    }
    g_gpu->context->ClearState();
    if (g_gpu->device->GetDeviceRemovedReason() != S_OK) g_gpu.reset();
    return false;
}

bool RunOnRawGpu(const std::atomic<bool>* cancel,
                 const std::function<bool(ID3D11Device*, ID3D11DeviceContext*, std::string&)>& fn, std::string& err)
{
    if (!WaitGate(cancel)) {
        err = "cancelled";
        return false;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!EnsureGpu(err)) return false;
    if (fn(g_gpu->device.Get(), g_gpu->context.Get(), err)) return true;
    g_gpu->context->ClearState();
    if (g_gpu->device->GetDeviceRemovedReason() != S_OK) g_gpu.reset();
    return false;
}

}  // namespace deneb
