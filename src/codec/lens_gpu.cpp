// The lens distortion correction on the GPU (shaders/lens_cs.hlsl), on the device X-Trans files are developed on
// (xtrans_gpu.cpp RunOnRawGpu), a band of output rows at a time: the rows of the picture the band reads are uploaded,
// the band is worked out and read back while the next is (two readback buffers). The picture is written to a new
// buffer: later bands read rows an earlier one has done.

#include "codec/lens.h"
#include "codec/lens_gpu.h"

#include "codec/xtrans_gpu.h"
#include "image.h"
#include "util.h"

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "lens_demosaic_cs.h"
#include "lens_remosaic_cs.h"
#include "lens_warpring_cs.h"
#include "lens_warprgb_cs.h"

namespace deneb {

namespace {

using Microsoft::WRL::ComPtr;

// LensCB in lens_cs.hlsl.
struct alignas(16) Constants {
    int32_t width, height, bandTop, bandRows;
    int32_t srcTop, srcRows, upTop, upRows;
    uint32_t pattern, pad0[3];
    float black[4];
    float scale[4];
    float cx, cy, radius, k;
    float kt0, kt1, tableStep, pad1;
};
static_assert(sizeof(Constants) == 112, "LensCB's layout");
static_assert(kLensTable == 512, "kTableLast in lens_cs.hlsl");

enum Pass { kDemosaic, kRemosaic, kWarpRgb, kWarpRing, kPasses };

// Made on the RAW device the first time, again if that device is made again. Under RunOnRawGpu's lock.
struct Shaders {
    ComPtr<ID3D11Device> device;  // (held: a new device is never at the old one's address)
    ComPtr<ID3D11ComputeShader> cs[kPasses];
    ComPtr<ID3D11Buffer> constants;
};
Shaders g_shaders;

std::string HrText(const char* what, HRESULT hr)
{
    char buf[96];
    std::snprintf(buf, sizeof buf, "%s failed (0x%08lX)", what, static_cast<unsigned long>(hr));
    return buf;
}

bool EnsureShaders(ID3D11Device* dev, std::string& err)
{
    if (g_shaders.device.Get() == dev) return true;
    g_shaders = Shaders{};
    const struct { const BYTE* code; size_t size; } code[kPasses] = {
        {g_CSLensDemosaic, sizeof g_CSLensDemosaic}, {g_CSLensRemosaic, sizeof g_CSLensRemosaic},
        {g_CSLensWarpRgb, sizeof g_CSLensWarpRgb}, {g_CSLensWarpRing, sizeof g_CSLensWarpRing}};
    HRESULT hr;
    Shaders s;
    for (int i = 0; i < kPasses; ++i)
        if (FAILED(hr = dev->CreateComputeShader(code[i].code, code[i].size, nullptr, &s.cs[i]))) {
            err = HrText("CreateComputeShader", hr);
            return false;
        }
    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(Constants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(hr = dev->CreateBuffer(&cb, nullptr, &s.constants))) { err = HrText("CreateBuffer", hr); return false; }
    s.device = dev;
    g_shaders = std::move(s);
    return true;
}

// The bands: output rows [y0, y1), the rows their taps read [srcTop, srcBottom) and, for a mosaic, the rows of
// sensor values their demosaic reads [upTop, upBottom) (the window's 3 rows more, 4 for good measure).
struct Band {
    uint32_t y0, y1, srcTop, srcBottom, upTop, upBottom;
};

std::vector<Band> PlanBands(const LensWarp& warp, uint32_t w, uint32_t h, uint32_t rows, bool mosaic)
{
    std::vector<Band> bands;
    for (uint32_t y0 = 0; y0 < h; y0 += rows) {
        Band b{};
        b.y0 = y0;
        b.y1 = std::min(h, y0 + rows);
        warp.SourceRows(w, h, b.y0, b.y1, b.srcTop, b.srcBottom);
        b.upTop = mosaic ? (b.srcTop > 4 ? b.srcTop - 4 : 0) : b.srcTop;
        b.upBottom = mosaic ? std::min(h, b.srcBottom + 4) : b.srcBottom;
        bands.push_back(b);
    }
    return bands;
}

HRESULT UploadBuffer(ID3D11Device* dev, size_t bytes, ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11ShaderResourceView>& srv)
{
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = UINT((bytes + 15) & ~size_t(15));
    d.Usage = D3D11_USAGE_DYNAMIC;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    HRESULT hr = dev->CreateBuffer(&d, nullptr, &buf);
    if (FAILED(hr)) return hr;
    D3D11_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = DXGI_FORMAT_R32_TYPELESS;
    v.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    v.BufferEx.NumElements = d.ByteWidth / 4;
    v.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    return dev->CreateShaderResourceView(buf.Get(), &v, &srv);
}

HRESULT TypedOutput(ID3D11Device* dev, DXGI_FORMAT format, UINT bytesPer, UINT count, ComPtr<ID3D11Buffer>& buf,
                    ComPtr<ID3D11UnorderedAccessView>& uav, ComPtr<ID3D11Buffer> staging[2])
{
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = (bytesPer * count + 15) & ~15u;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    HRESULT hr = dev->CreateBuffer(&d, nullptr, &buf);
    if (FAILED(hr)) return hr;
    D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = format;
    u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    u.Buffer.NumElements = count;
    if (FAILED(hr = dev->CreateUnorderedAccessView(buf.Get(), &u, &uav))) return hr;
    D3D11_BUFFER_DESC s{};
    s.ByteWidth = d.ByteWidth;
    s.Usage = D3D11_USAGE_STAGING;
    s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (int i = 0; i < 2; ++i)
        if (FAILED(hr = dev->CreateBuffer(&s, nullptr, &staging[i]))) return hr;
    return S_OK;
}

// LensWarp::ratio as a Buffer<float>.
HRESULT TableView(ID3D11Device* dev, const LensWarp& warp, ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11ShaderResourceView>& srv)
{
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = UINT(warp.ratio.size() * sizeof(float));
    d.Usage = D3D11_USAGE_IMMUTABLE;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA init{warp.ratio.data(), 0, 0};
    D3D11_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = DXGI_FORMAT_R32_FLOAT;
    v.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    v.Buffer.NumElements = UINT(warp.ratio.size());
    HRESULT hr = dev->CreateBuffer(&d, &init, &buf);
    return FAILED(hr) ? hr : dev->CreateShaderResourceView(buf.Get(), &v, &srv);
}

Constants WarpConstants(const LensWarp& warp, uint32_t w, uint32_t h)
{
    Constants c{};
    c.width = int32_t(w);
    c.height = int32_t(h);
    c.cx = warp.cx;
    c.cy = warp.cy;
    c.radius = warp.radius;
    c.k = warp.scale / warp.radius;
    c.kt0 = warp.kt0;
    c.kt1 = warp.kt1;
    c.tableStep = float(kLensTable - 1) / warp.tableMax;
    return c;
}

bool Dispatch(ID3D11DeviceContext* ctx, Pass pass, const Constants& c, uint32_t w, uint32_t ny, HRESULT& hr)
{
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(hr = ctx->Map(g_shaders.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
    std::memcpy(m.pData, &c, sizeof c);
    ctx->Unmap(g_shaders.constants.Get(), 0);
    ctx->CSSetShader(g_shaders.cs[pass].Get(), nullptr, 0);
    if (pass == kDemosaic) ctx->Dispatch((w + 31) / 32, (ny + 7) / 8, 1);  // groups of 32 x 8 sites (lens_cs.hlsl)
    else ctx->Dispatch((w + 15) / 16, (ny + 15) / 16, 1);
    return true;
}

// Rows [y0, y1) of src (rowBytes each) into a mapped buffer, on every thread.
void CopyRows(uint8_t* dst, const uint8_t* src, size_t rowBytes, uint32_t y0, uint32_t y1)
{
    const size_t bytes = size_t(y1 - y0) * rowBytes;
    const uint8_t* from = src + size_t(y0) * rowBytes;
    ParallelRange(bytes / 65536 + 1, 4, [&](size_t b0, size_t b1) {
        const size_t a = b0 * 65536, b = std::min(bytes, b1 * 65536);
        if (b > a) std::memcpy(dst + a, from + a, b - a);
    });
}

// mosaic: img is a RAW Bayer mosaic (CSDemosaic + CSRemosaic); else RGBA16 (CSWarpRgb).
bool Run(ID3D11Device* dev, ID3D11DeviceContext* ctx, const LensWarp& warp, Image& img, bool mosaic,
         const std::atomic<bool>* cancel, std::string& err)
{
    if (!EnsureShaders(dev, err)) return false;
    const uint32_t w = img.width, h = img.height;
    const size_t px = mosaic ? 2 : 8;  // bytes per pixel of img
    if (img.RowBytes() != size_t(w) * px || img.pixels.size() < img.TotalBytes()) { err = "unexpected row size"; return false; }

    // Bands of up to 256 rows, fewer while the rows a band reads would pass 96 MB in one buffer (128 MB is the
    // most any GPU must allow).
    uint32_t rows = 256;
    std::vector<Band> bands;
    size_t srcMax = 0, upMax = 0;
    for (;;) {
        bands = PlanBands(warp, w, h, rows, mosaic);
        srcMax = upMax = 0;
        for (const Band& b : bands) {
            srcMax = std::max<size_t>(srcMax, b.srcBottom - b.srcTop);
            upMax = std::max<size_t>(upMax, b.upBottom - b.upTop);
        }
        const size_t largest = std::max(srcMax * w * 8, upMax * w * px);
        if (largest <= (96u << 20) || rows <= 16) break;
        rows /= 2;
    }
    if (std::max(srcMax * w * 8, upMax * w * px) > (120u << 20)) { err = "too large for the GPU"; return false; }

    HRESULT hr;
    ComPtr<ID3D11Buffer> upBuf, tableBuf, scratchBuf, outBuf, staging[2];
    ComPtr<ID3D11ShaderResourceView> upSrv, tableSrv;
    ComPtr<ID3D11UnorderedAccessView> scratchUav, outUav;
    if (FAILED(hr = UploadBuffer(dev, upMax * w * px, upBuf, upSrv))) { err = HrText("the upload buffer", hr); return false; }
    if (FAILED(hr = TableView(dev, warp, tableBuf, tableSrv))) { err = HrText("the lens table", hr); return false; }
    if (mosaic) {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = UINT(srcMax * w * 8);
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        d.StructureByteStride = 8;
        D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_UNKNOWN;
        u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = UINT(srcMax * w);
        if (FAILED(hr = dev->CreateBuffer(&d, nullptr, &scratchBuf)) ||
            FAILED(hr = dev->CreateUnorderedAccessView(scratchBuf.Get(), &u, &scratchUav))) {
            err = HrText("the scratch buffer", hr);
            return false;
        }
    }
    if (FAILED(hr = TypedOutput(dev, mosaic ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R16G16B16A16_UINT, UINT(px), rows * w,
                                outBuf, outUav, staging))) {
        err = HrText("the output buffers", hr);
        return false;
    }

    Constants c = WarpConstants(warp, w, h);
    if (mosaic) {
        const RawBayer& b = *img.raw;
        c.pattern = b.pattern;
        for (int i = 0; i < 4; ++i) {
            c.black[i] = b.black[i];
            c.scale[i] = b.scale[i];
        }
    }
    auto dispatch = [&](Pass pass, uint32_t ny) { return Dispatch(ctx, pass, c, w, ny, hr); };

    Buffer dst(img.TotalBytes());
    const size_t rowBytes = img.RowBytes();
    auto readBack = [&](const Band& b, int slot) -> bool {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(hr = ctx->Map(staging[slot].Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        CopyRows(dst.data() + size_t(b.y0) * rowBytes, static_cast<const uint8_t*>(m.pData), rowBytes, 0, b.y1 - b.y0);
        ctx->Unmap(staging[slot].Get(), 0);
        return true;
    };

    const double t0 = NowMs();
    ID3D11Buffer* cbs[] = {g_shaders.constants.Get()};
    ctx->CSSetConstantBuffers(0, 1, cbs);
    ID3D11ShaderResourceView* srvs[] = {upSrv.Get(), tableSrv.Get()};
    ctx->CSSetShaderResources(0, 2, srvs);
    ID3D11UnorderedAccessView* uavs[] = {scratchUav.Get(), mosaic ? outUav.Get() : nullptr, mosaic ? nullptr : outUav.Get()};
    ctx->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
    for (size_t i = 0; i < bands.size(); ++i) {
        if (cancel && cancel->load(std::memory_order_relaxed)) { err = "cancelled"; return false; }
        const Band& b = bands[i];
        {
            D3D11_MAPPED_SUBRESOURCE m{};
            if (FAILED(hr = ctx->Map(upBuf.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { err = HrText("the upload", hr); return false; }
            CopyRows(static_cast<uint8_t*>(m.pData), img.pixels.data(), rowBytes, b.upTop, b.upBottom);
            ctx->Unmap(upBuf.Get(), 0);
        }
        c.bandTop = int32_t(b.y0);
        c.bandRows = int32_t(b.y1 - b.y0);
        c.srcTop = int32_t(b.srcTop);
        c.srcRows = int32_t(b.srcBottom - b.srcTop);
        c.upTop = int32_t(b.upTop);
        c.upRows = int32_t(b.upBottom - b.upTop);
        const bool ok = mosaic ? dispatch(kDemosaic, b.srcBottom - b.srcTop) && dispatch(kRemosaic, b.y1 - b.y0)
                               : dispatch(kWarpRgb, b.y1 - b.y0);
        if (!ok) { err = HrText("Map", hr); return false; }
        ctx->CopyResource(staging[i & 1].Get(), outBuf.Get());
        ctx->Flush();
        if (i > 0 && !readBack(bands[i - 1], int((i - 1) & 1))) { err = HrText("reading back", hr); return false; }
    }
    if (!readBack(bands.back(), int((bands.size() - 1) & 1))) { err = HrText("reading back", hr); return false; }
    ctx->ClearState();
    img.pixels = std::move(dst);
    Log("raw: lens corrected on the GPU in %.0f ms (%s, %zu bands of %u rows, reading %zu rows at most)", NowMs() - t0,
        warp.source, bands.size(), rows, srcMax);
    return true;
}

}  // namespace

bool RemosaicLensGpu(const LensWarp& warp, Image& img, const std::atomic<bool>* cancel, std::string& err)
{
    if (!img.IsRawBayer() || warp.Empty()) { err = "nothing to correct"; return false; }
    return RunOnRawGpu(cancel, [&](ID3D11Device* dev, ID3D11DeviceContext* ctx, std::string& e) {
        return Run(dev, ctx, warp, img, true, cancel, e);
    }, err);
}

bool WarpRgbLensGpu(const LensWarp& warp, Image& img, const std::atomic<bool>* cancel, std::string& err)
{
    if (img.IsRawBayer() || img.type != PixelType::U16 || img.channels != 4 || warp.Empty()) {
        err = "nothing to correct";
        return false;
    }
    return RunOnRawGpu(cancel, [&](ID3D11Device* dev, ID3D11DeviceContext* ctx, std::string& e) {
        return Run(dev, ctx, warp, img, false, cancel, e);
    }, err);
}

// ---- In the X-Trans develop --------------------------------------------------------------------------------------

namespace {

// Whether, the picture developed `step` rows at a time and each band worked out as soon as the rows it reads are
// developed, a ring of `ring` rows still holds them then, and the develop's next rows overwrite none a band still to
// come reads.
bool RingHolds(const std::vector<Band>& bands, uint32_t h, uint32_t step, uint32_t ring)
{
    size_t next = 0;
    for (uint32_t done = std::min(h, step);; done = std::min(h, done + step)) {
        for (; next < bands.size() && (bands[next].srcBottom <= done || done >= h); ++next)
            if (uint64_t(bands[next].srcTop) + ring < done) return false;
        if (done >= h) return true;
        for (size_t i = next; i < bands.size(); ++i)  // rows [done, done + step) go where [done - ring, + step) were
            if (uint64_t(bands[i].srcTop) + ring < uint64_t(done) + step) return false;
    }
}

}  // namespace

struct LensRing::State {
    const LensWarp* warp = nullptr;
    uint32_t w = 0, h = 0;
    uint32_t rows = 0;  // a band's
    uint32_t ring = 0;  // the ring's
    std::vector<Band> bands;
    size_t next = 0;  // the next band to work out
    ComPtr<ID3D11Buffer> tableBuf, outBuf, staging[2];
    ComPtr<ID3D11ShaderResourceView> tableSrv;
    ComPtr<ID3D11UnorderedAccessView> outUav;
    Constants c{};

    bool ReadBack(ID3D11DeviceContext* ctx, size_t i, Image& out, HRESULT& hr)
    {
        const Band& b = bands[i];
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(hr = ctx->Map(staging[i & 1].Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        CopyRows(out.Row(b.y0), static_cast<const uint8_t*>(m.pData), out.RowBytes(), 0, b.y1 - b.y0);
        ctx->Unmap(staging[i & 1].Get(), 0);
        return true;
    }
};

LensRing::LensRing() = default;
LensRing::~LensRing() = default;

bool LensRing::Plan(const LensWarp& warp, uint32_t w, uint32_t h, uint32_t step, std::string& why)
{
    s_.reset();
    if (warp.Empty() || !w || !h || !step) { why = "nothing to correct"; return false; }
    // The bands as Run makes them (so the same pixels): up to 256 rows, fewer while the ring would pass 96 MB.
    for (uint32_t rows = 256;; rows /= 2) {
        std::vector<Band> bands = PlanBands(warp, w, h, rows, false);
        uint32_t srcMax = 0;
        for (const Band& b : bands) srcMax = std::max(srcMax, b.srcBottom - b.srcTop);
        const uint32_t ring = (std::min(h, srcMax + step) + step - 1) / step * step;
        if (uint64_t(ring) * w * 8 > (96u << 20)) {
            if (rows > 16) continue;
            why = Format("a ring of %u rows would pass 96 MB", ring);
            return false;
        }
        if (!RingHolds(bands, h, step, ring)) {
            why = Format("a ring of %u rows would not hold the rows its bands read", ring);
            return false;
        }
        s_ = std::make_unique<State>();
        s_->warp = &warp;
        s_->w = w;
        s_->h = h;
        s_->rows = rows;
        s_->ring = ring;
        s_->bands = std::move(bands);
        return true;
    }
}

uint32_t LensRing::Rows() const { return s_ ? s_->ring : 0; }
uint32_t LensRing::BandRows() const { return s_ ? s_->rows : 0; }
size_t LensRing::Bands() const { return s_ ? s_->bands.size() : 0; }

bool LensRing::Make(ID3D11Device* dev, std::string& err)
{
    if (!s_) { err = "not planned"; return false; }
    State& s = *s_;
    if (!EnsureShaders(dev, err)) return false;
    HRESULT hr;
    if (FAILED(hr = TableView(dev, *s.warp, s.tableBuf, s.tableSrv))) { err = HrText("the lens table", hr); return false; }
    if (FAILED(hr = TypedOutput(dev, DXGI_FORMAT_R16G16B16A16_UINT, 8, s.rows * s.w, s.outBuf, s.outUav, s.staging))) {
        err = HrText("the output buffers", hr);
        return false;
    }
    s.c = WarpConstants(*s.warp, s.w, s.h);
    s.c.upRows = int32_t(s.ring);
    return true;
}

bool LensRing::Advance(ID3D11DeviceContext* ctx, ID3D11UnorderedAccessView* ring, uint32_t developed, Image& out,
                       std::string& err)
{
    State& s = *s_;
    HRESULT hr = S_OK;
    bool bound = false;
    for (; s.next < s.bands.size() && (s.bands[s.next].srcBottom <= developed || developed >= s.h); ++s.next) {
        if (!bound) {  // all at once: the ring is never bound twice
            ID3D11Buffer* cbs[] = {g_shaders.constants.Get()};
            ctx->CSSetConstantBuffers(0, 1, cbs);
            ID3D11UnorderedAccessView* uavs[4] = {ring, nullptr, s.outUav.Get(), nullptr};
            ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            ID3D11ShaderResourceView* srvs[3] = {nullptr, s.tableSrv.Get(), nullptr};
            ctx->CSSetShaderResources(0, 3, srvs);
            bound = true;
        }
        const Band& b = s.bands[s.next];
        s.c.bandTop = int32_t(b.y0);
        s.c.bandRows = int32_t(b.y1 - b.y0);
        s.c.srcTop = int32_t(b.srcTop);
        s.c.srcRows = int32_t(b.srcBottom - b.srcTop);
        if (!Dispatch(ctx, kWarpRing, s.c, s.w, b.y1 - b.y0, hr)) { err = HrText("Map", hr); return false; }
        ctx->CopyResource(s.staging[s.next & 1].Get(), s.outBuf.Get());
        ctx->Flush();
        if (s.next > 0 && !s.ReadBack(ctx, s.next - 1, out, hr)) { err = HrText("reading back", hr); return false; }
    }
    return true;
}

bool LensRing::Finish(ID3D11DeviceContext* ctx, Image& out, std::string& err)
{
    State& s = *s_;
    if (s.next != s.bands.size() || s.bands.empty()) { err = "bands left"; return false; }
    HRESULT hr = S_OK;
    if (!s.ReadBack(ctx, s.bands.size() - 1, out, hr)) { err = HrText("reading back", hr); return false; }
    return true;
}

}  // namespace deneb
