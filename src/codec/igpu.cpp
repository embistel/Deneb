// JPEG decoding on the integrated GPU's hardware JPEG engine.
//
// The engine is the MJPEG decoder of the GPU's video block, which its driver offers as a Media Foundation transform
// (Intel's "Hardware M-JPEG Decoder MFT"), found by the GPU's vendor id. It works asynchronously: it asks for input
// and says it has output by events, and decodes into a YUY2 texture of the Direct3D 11 device it is given. A compute
// pass (shaders/yuy2_cs.hlsl) makes the pixels from that texture as libjpeg-turbo makes them from the same samples,
// into a default-usage buffer the CPU maps. With a unified memory architecture (D3D11 OPTIONS2) and default buffers
// that map (OPTIONS1) the mapped pointer is the GPU's memory itself: the image keeps the buffer mapped while it lives
// (Buffer::Adopt), and no pixel is copied. The CPU only hands the file over and waits: free for the next file.
//
// The engine's IDCT is not libjpeg-turbo's: its pixels are within 3 levels of libjpeg-turbo's (mean 0.025, 63 dB, on
// 24 to 100 MP photos, 4:2:0 and 4:2:2), so pixels written out are decoded again on the CPU (App::PixelsForOutput), as
// nvJPEG's are. What the engine takes is jpeg.cpp's JpegIgpuWhyNot.
//
// One decode at a time (the engine is one). The first after a size change sets the decoder up again (0.1 to 45 ms).
// A decode that times out or fails leaves the decoder in a state not known: it is made again, on a thread of its own.
// Media Foundation and Direct3D are loaded at run time: Windows N editions have no mfplat.dll, and the Explorer
// thumbnail DLL links this code without ever starting it.
#include "codec/igpu.h"

#include "codec/codec.h"
#include "codec/igpu_device.h"
#include "util.h"

#include <windows.h>
#include <objbase.h>
#include <initguid.h>  // (Media Foundation's GUIDs defined here: mfuuid.lib is not linked)
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <turbojpeg.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "yuy2_gray_cs.h"
#include "yuy2_rgba_cs.h"

namespace deneb::igpu {

namespace {

using Microsoft::WRL::ComPtr;

std::string HrText(const char* what, HRESULT hr)
{
    return Format("%s failed (0x%08lX)", what, static_cast<unsigned long>(hr));
}

// Yuy2CB in yuy2_cs.hlsl.
struct Constants {
    uint32_t width, rows, pairs, pitch, v2, crows, top, stride, bytes, pad[3];
};
static_assert(sizeof(Constants) == 48, "Yuy2CB's layout");

// What a raw view of a buffer reaches at most: 2^27 elements of 4 bytes.
constexpr uint64_t kViewBytes = uint64_t(1) << 29;

// Media Foundation's functions, from mfplat.dll.
struct Mf {
    decltype(&::MFStartup) Startup = nullptr;
    decltype(&::MFCreateDXGIDeviceManager) CreateDXGIDeviceManager = nullptr;
    decltype(&::MFTEnumEx) TEnumEx = nullptr;
    decltype(&::MFCreateMediaType) CreateMediaType = nullptr;
    decltype(&::MFCreateMemoryBuffer) CreateMemoryBuffer = nullptr;
    decltype(&::MFCreateSample) CreateSample = nullptr;
    bool Load()
    {
        HMODULE m = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return false;
        Startup = reinterpret_cast<decltype(Startup)>(GetProcAddress(m, "MFStartup"));
        CreateDXGIDeviceManager = reinterpret_cast<decltype(CreateDXGIDeviceManager)>(GetProcAddress(m, "MFCreateDXGIDeviceManager"));
        TEnumEx = reinterpret_cast<decltype(TEnumEx)>(GetProcAddress(m, "MFTEnumEx"));
        CreateMediaType = reinterpret_cast<decltype(CreateMediaType)>(GetProcAddress(m, "MFCreateMediaType"));
        CreateMemoryBuffer = reinterpret_cast<decltype(CreateMemoryBuffer)>(GetProcAddress(m, "MFCreateMemoryBuffer"));
        CreateSample = reinterpret_cast<decltype(CreateSample)>(GetProcAddress(m, "MFCreateSample"));
        return Startup && CreateDXGIDeviceManager && TEnumEx && CreateMediaType && CreateMemoryBuffer && CreateSample;
    }
};
Mf g_mf;

// The decoder's events, taken as they come (IMFMediaEventGenerator::BeginGetEvent again after each): how many inputs
// it has asked for and outputs it has said it has, not answered yet, and an error it reported.
class Pump final : public IMFAsyncCallback {
public:
    explicit Pump(IMFMediaEventGenerator* gen) : gen_(gen) {}
    HRESULT Start() { return gen_->BeginGetEvent(this, nullptr); }

    STDMETHODIMP QueryInterface(REFIID iid, void** p) override
    {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFAsyncCallback)) {
            *p = static_cast<IMFAsyncCallback*>(this);
            AddRef();
            return S_OK;
        }
        *p = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    STDMETHODIMP_(ULONG) Release() override
    {
        const ULONG r = --ref_;
        if (!r) delete this;
        return r;
    }
    STDMETHODIMP GetParameters(DWORD*, DWORD*) override { return E_NOTIMPL; }
    STDMETHODIMP Invoke(IMFAsyncResult* result) override
    {
        ComPtr<IMFMediaEvent> e;
        const HRESULT hr = gen_->EndGetEvent(result, &e);
        MediaEventType type = MEUnknown;
        HRESULT status = S_OK;
        if (SUCCEEDED(hr)) {
            e->GetType(&type);
            e->GetStatus(&status);
        }
        bool again = SUCCEEDED(hr);
        {
            std::lock_guard lk(m_);
            if (FAILED(hr)) {
                stopped_ = true;  // (MF_E_SHUTDOWN: the decoder dropped)
                if (hr != MF_E_SHUTDOWN && SUCCEEDED(error_)) error_ = hr;
            } else if (type == METransformNeedInput) {
                ++need_;
            } else if (type == METransformHaveOutput) {
                ++have_;
            } else if (type == MEError || FAILED(status)) {
                if (SUCCEEDED(error_)) error_ = FAILED(status) ? status : E_FAIL;
            }
        }
        cv_.notify_all();
        if (again && FAILED(gen_->BeginGetEvent(this, nullptr))) {
            std::lock_guard lk(m_);
            stopped_ = true;
            cv_.notify_all();
        }
        return S_OK;
    }

    // Takes an input request (output false) or an output (true) as soon as there is one, until deadline (NowMs).
    // S_OK, the decoder's error, or HRESULT_FROM_WIN32(ERROR_TIMEOUT).
    HRESULT Take(bool output, double deadline)
    {
        std::unique_lock lk(m_);
        for (;;) {
            if (FAILED(error_)) return error_;
            int& n = output ? have_ : need_;
            if (n > 0) {
                --n;
                return S_OK;
            }
            if (stopped_) return MF_E_SHUTDOWN;
            const double left = deadline - NowMs();
            if (left <= 0) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            cv_.wait_for(lk, std::chrono::microseconds(int64_t(left * 1000) + 1));
        }
    }
    // An input request (when wanted; output false) or an output, whichever there is first; S_OK or as Take.
    HRESULT TakeEither(bool input, bool& output, double deadline)
    {
        std::unique_lock lk(m_);
        for (;;) {
            if (FAILED(error_)) return error_;
            if (input && need_ > 0) { --need_; output = false; return S_OK; }
            if (have_ > 0) { --have_; output = true; return S_OK; }
            if (stopped_) return MF_E_SHUTDOWN;
            const double left = deadline - NowMs();
            if (left <= 0) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            cv_.wait_for(lk, std::chrono::microseconds(int64_t(left * 1000) + 1));
        }
    }
    // Set up again (a new size): the requests of before are void; it asks again.
    void Reset()
    {
        std::lock_guard lk(m_);
        need_ = have_ = 0;
    }

private:
    std::atomic<ULONG> ref_{1};
    ComPtr<IMFMediaEventGenerator> gen_;
    std::mutex m_;
    std::condition_variable cv_;
    int need_ = 0, have_ = 0;
    HRESULT error_ = S_OK;
    bool stopped_ = false;
};

struct Engine {
    ComPtr<IDXGIAdapter3> adapter;
    std::string gpuName;
    UINT vendor = 0;
    LUID luid{};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;  // multithread protected
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<ID3D11ComputeShader> rgba, gray;
    ComPtr<ID3D11Buffer> constants;
    // The decoder: dropped after a failure, made again.
    ComPtr<IMFTransform> mft;
    ComPtr<Pump> pump;
    std::string mftName;
    UINT w = 0, h = 0;                 // the size it is set up for (0: none)
    ComPtr<IMFMediaBuffer> input;      // the file's bytes for it, kept for the next file
    DWORD inputMax = 0;
    ComPtr<ID3D11Buffer> tiles;        // Tiles: a batch's pixels, mapped between calls
    UINT tilesBytes = 0;
    bool tilesMapped = false;
    ComPtr<ID3D11Texture2D> bindable;  // when the decoder's texture is not one a shader reads: a copy of it
};

std::atomic<State> g_state{State::NotStarted};
std::mutex g_stateM;
std::condition_variable g_stateCv;
std::string g_status;  // under g_stateM

std::timed_mutex g_decodeM;  // one decode at a time; g_e's decoder under it
Engine g_e;                  // made by the start thread, then under g_decodeM
std::atomic<int> g_decodes{0}, g_failed{0}, g_failedInRow{0};
std::atomic<int64_t> g_heldBytes{0};  // pixels images hold in the GPU's buffers now
std::atomic<int> g_screen{0};         // ScreenClaims held
thread_local ScreenClaim* t_claim = nullptr;

void Settle(State s, const std::string& status)
{
    {
        std::lock_guard lk(g_stateM);
        g_status = status;
        g_state.store(s);
    }
    g_stateCv.notify_all();
}

// ---- learning: time a million pixels of the image on screen on each decoder, for each power state.
constexpr int kKeep = 8, kNeed = 3, kOtherEvery = 8;
struct Rates {
    float v[kKeep] = {};
    int n = 0, at = 0;
    double last = 0;  // NowMs of the last
    void Add(double x)
    {
        v[at] = float(x);
        at = (at + 1) % kKeep;
        n = std::min(n + 1, kKeep);
        last = NowMs();
    }
    double Median() const
    {
        float s[kKeep];
        std::copy(v, v + n, s);
        std::sort(s, s + n);
        return n % 2 ? s[n / 2] : 0.5 * (double(s[n / 2 - 1]) + s[n / 2]);
    }
};
struct Learned {
    Rates rate[3];  // by Decoder
    int asked = 0;  // ForScreen calls with every one known
};
std::mutex g_learnM;
Learned g_learned[16];
thread_local bool t_screen = false;  // ScreenDecodeBegins on this thread, not done yet

int StateIndex(const PowerState& p) { return (p.battery ? 8 : 0) + std::clamp(p.mode, -1, 6) + 1; }

// ---- set-up

bool CreateDecoder(std::string& err)
{
    Engine& e = g_e;
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, MFVideoFormat_MJPG};
    IMFActivate** acts = nullptr;
    UINT32 count = 0;
    HRESULT hr = g_mf.TEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in,
                              nullptr, &acts, &count);
    if (FAILED(hr)) { err = HrText("MFTEnumEx", hr); return false; }
    // The vendor as a device's name has it: four hexadecimal digits, or on ARM64 four letters. (Qualcomm's GPU is an ACPI
    // device: Direct3D gives its vendor id as the bytes of "QCOM", 0x4D4F4351.)
    wchar_t vendor[16];
    if (e.vendor > 0xFFFF)
        swprintf(vendor, 16, L"VEN_%c%c%c%c", wchar_t(e.vendor & 255), wchar_t(e.vendor >> 8 & 255), wchar_t(e.vendor >> 16 & 255),
                 wchar_t(e.vendor >> 24));
    else swprintf(vendor, 16, L"VEN_%04X", e.vendor);
    ComPtr<IMFTransform> mft;
    std::string name;
    for (UINT32 i = 0; i < count; ++i) {
        WCHAR* v = nullptr;
        UINT32 len = 0;
        bool ours = SUCCEEDED(acts[i]->GetAllocatedString(MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, &v, &len)) &&
                    _wcsicmp(v, vendor) == 0;
        CoTaskMemFree(v);
        UINT64 luid = 0;  // (an MFT for each adapter says which: that decides, whatever it calls its vendor)
        if (SUCCEEDED(acts[i]->GetUINT64(MFT_ENUM_ADAPTER_LUID, &luid)))
            ours = luid == ((uint64_t(uint32_t(e.luid.HighPart)) << 32) | e.luid.LowPart);
        if (ours && !mft && SUCCEEDED(acts[i]->ActivateObject(IID_PPV_ARGS(&mft)))) {
            WCHAR* n = nullptr;
            if (SUCCEEDED(acts[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &n, &len))) name = WideToUtf8(n);
            CoTaskMemFree(n);
        }
        acts[i]->Release();
    }
    CoTaskMemFree(acts);
    if (!mft) { err = "no hardware JPEG decoder for this GPU"; return false; }
    ComPtr<IMFAttributes> attrs;
    if (FAILED(hr = mft->GetAttributes(&attrs))) { err = HrText("GetAttributes", hr); return false; }
    UINT32 async = 0;
    if (FAILED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &async)) || !async) { err = "the JPEG decoder is not asynchronous"; return false; }
    attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
    if (FAILED(hr = mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(e.manager.Get())))) {
        err = HrText("MFT_MESSAGE_SET_D3D_MANAGER", hr);
        return false;
    }
    // Its textures readable by a shader as they are (else each is copied first).
    ComPtr<IMFAttributes> out;
    if (SUCCEEDED(mft->GetOutputStreamAttributes(0, &out)))
        out->SetUINT32(MF_SA_D3D11_BINDFLAGS, D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE);
    ComPtr<IMFMediaEventGenerator> gen;
    if (FAILED(hr = mft.As(&gen))) { err = HrText("IMFMediaEventGenerator", hr); return false; }
    ComPtr<Pump> pump;
    pump.Attach(new Pump(gen.Get()));
    if (FAILED(hr = pump->Start())) { err = HrText("BeginGetEvent", hr); return false; }
    e.mft = mft;
    e.pump = pump;
    e.mftName = name;
    e.w = e.h = 0;
    return true;
}

void DropDecoder()
{
    Engine& e = g_e;
    if (e.mft) {
        ComPtr<IMFShutdown> shut;
        if (SUCCEEDED(e.mft.As(&shut))) shut->Shutdown();  // (its pending event request ends: the pump goes)
    }
    e.mft.Reset();
    e.pump.Reset();
    e.w = e.h = 0;
    e.bindable.Reset();
}

bool CreateEngine(std::string& err)
{
    Engine& e = g_e;
    if (!g_mf.Load()) { err = "no Media Foundation (mfplat.dll)"; return false; }
    UmaDevice d;
    if (!CreateUmaDevice(D3D11_CREATE_DEVICE_VIDEO_SUPPORT, d, err)) return false;
    e.adapter = d.adapter;
    e.device = d.device;
    e.context = d.context;  // (the decoder's threads, the decoding thread and the images' releases share it)
    e.gpuName = d.name;
    e.vendor = d.vendor;
    e.luid = d.luid;
    HRESULT hr;
    if (FAILED(hr = g_mf.Startup(MF_VERSION, MFSTARTUP_LITE))) { err = HrText("MFStartup", hr); return false; }
    UINT token = 0;
    if (FAILED(hr = g_mf.CreateDXGIDeviceManager(&token, &e.manager)) || FAILED(hr = e.manager->ResetDevice(e.device.Get(), token))) {
        err = HrText("MFCreateDXGIDeviceManager", hr);
        return false;
    }
    if (FAILED(hr = e.device->CreateComputeShader(g_CSYuy2Rgba, sizeof g_CSYuy2Rgba, nullptr, &e.rgba)) ||
        FAILED(hr = e.device->CreateComputeShader(g_CSYuy2Gray, sizeof g_CSYuy2Gray, nullptr, &e.gray))) {
        err = HrText("CreateComputeShader", hr);
        return false;
    }
    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(Constants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(hr = e.device->CreateBuffer(&cb, nullptr, &e.constants))) { err = HrText("CreateBuffer", hr); return false; }
    return CreateDecoder(err);
}

// The decoder's output as YUY2, the one the shaders read: the first Intel's offers. One without it (NV12 alone would
// halve the colour of a 4:2:2 file) is not used.
HRESULT SetOutput(std::string& err)
{
    Engine& e = g_e;
    std::string offered;
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> t;
        HRESULT hr = e.mft->GetOutputAvailableType(0, i, &t);
        if (hr == MF_E_NO_MORE_TYPES) break;
        GUID g{};
        if (SUCCEEDED(hr)) hr = t->GetGUID(MF_MT_SUBTYPE, &g);
        if (SUCCEEDED(hr) && g == MFVideoFormat_YUY2) hr = e.mft->SetOutputType(0, t.Get(), 0);
        else if (SUCCEEDED(hr)) {
            const char c[4] = {char(g.Data1), char(g.Data1 >> 8), char(g.Data1 >> 16), char(g.Data1 >> 24)};
            const bool letters = std::all_of(c, c + 4, [](char x) { return x > 32 && x < 127; });
            offered += (offered.empty() ? "" : ", ") + (letters ? std::string(c, 4) : Format("%lu", g.Data1));
            continue;
        }
        if (FAILED(hr)) err = HrText("SetOutputType", hr);
        return hr;
    }
    err = "the JPEG decoder's output is not YUY2 (" + (offered.empty() ? std::string("none offered") : offered) + ")";
    return MF_E_INVALIDMEDIATYPE;
}

// The decoder set up for frames of w x h: its input type MJPEG of that size, its output YUY2.
bool Configure(UINT w, UINT h, std::string& err)
{
    Engine& e = g_e;
    if (e.w == w && e.h == h) return true;
    const double t0 = NowMs();
    if (e.w) {
        e.mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        e.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    }
    e.w = e.h = 0;
    e.bindable.Reset();
    e.pump->Reset();
    ComPtr<IMFMediaType> it;
    HRESULT hr = g_mf.CreateMediaType(&it);
    if (FAILED(hr)) { err = HrText("MFCreateMediaType", hr); return false; }
    it->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    it->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_MJPG);
    MFSetAttributeSize(it.Get(), MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(it.Get(), MF_MT_FRAME_RATE, 30, 1);
    it->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (FAILED(hr = e.mft->SetInputType(0, it.Get(), 0))) { err = HrText("SetInputType", hr); return false; }
    if (FAILED(SetOutput(err))) return false;
    if (FAILED(hr = e.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) ||
        FAILED(hr = e.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0))) {
        err = HrText("MFT_MESSAGE_NOTIFY_START_OF_STREAM", hr);
        return false;
    }
    e.w = w;
    e.h = h;
    Log("iGPU JPEG: decoder set up for %ux%u in %.1f ms", w, h, NowMs() - t0);
    return true;
}

// The JPEG's size and kind from its frame header (the caller checked it is one the engine takes).
bool FrameOf(const uint8_t* d, size_t n, UINT& w, UINT& h, bool& gray, bool& v2)
{
    size_t p = 2;
    while (p + 4 <= n) {
        if (d[p] != 0xFF) return false;
        const uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }  // (fill bytes)
        if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7) || m == 0x01) { p += 2; continue; }
        const size_t len = (size_t(d[p + 2]) << 8) | d[p + 3];
        if (m == 0xC0 || m == 0xC1) {
            if (p + 2 + len > n || len < 11) return false;
            h = (UINT(d[p + 5]) << 8) | d[p + 6];
            w = (UINT(d[p + 7]) << 8) | d[p + 8];
            const unsigned nf = d[p + 9];
            if (len < 8 + 3 * nf || (nf != 1 && nf != 3)) return false;
            gray = nf == 1;
            v2 = !gray && (d[p + 11] & 15) == 2;
            return w && h;
        }
        if (m == 0xDA || m == 0xD9) return false;  // a scan before any frame
        p += 2 + len;
    }
    return false;
}

// One decode, under g_decodeM: the decoder's texture made into out's pixels.
bool DecodeLocked(const uint8_t* data, size_t size, Image& out, std::string& err, double& engineMs)
{
    Engine& e = g_e;
    if (TestMode() == "fail") {  // as a decoder that broke: made again, three in a row and the engine is left alone
        DropDecoder();
        err = "a failure made for a test (DENEB_IGPU_TEST=fail)";
        return false;
    }
    UINT w = 0, h = 0;
    bool gray = false, v2 = false;
    if (!FrameOf(data, size, w, h, gray, v2)) { err = "no baseline frame header"; return false; }
    if (size > 0xFFFFFFFFu) { err = "file too large"; return false; }
    const double t0 = NowMs();
    // The pixels' buffer first: whether the GPU's memory budget has room (it holds every image decoded here).
    const size_t rowBytes = size_t(w) * (gray ? 1 : 4), bytes = rowBytes * h, alloc = (bytes + 3) & ~size_t(3);
    if (alloc > 0xFFFFFFFFu) { err = "too large for one GPU buffer"; return false; }
    DXGI_QUERY_VIDEO_MEMORY_INFO mem{};
    if (SUCCEEDED(e.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem)) &&
        mem.CurrentUsage + alloc + (uint64_t(w) * h * 2) > mem.Budget) {
        err = Format("the GPU's memory budget has no room (%.1f of %.1f GB used)", mem.CurrentUsage / 1e9, mem.Budget / 1e9);
        return false;
    }
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = UINT(alloc);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;  // (writable: the pixels are the image's)
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    ComPtr<ID3D11Buffer> pixels;
    HRESULT hr = e.device->CreateBuffer(&bd, nullptr, &pixels);
    if (FAILED(hr)) { err = HrText(Format("CreateBuffer (%.0f MB)", alloc / 1048576.0).c_str(), hr); return false; }

    if (!e.mft && !CreateDecoder(err)) return false;
    if (!Configure(w, h, err)) return false;  // (set up from the start the next time)
    // The file in: into the decoder's input buffer (kept from the last file when it is large enough).
    if (!e.input || e.inputMax < size) {
        e.input.Reset();
        if (FAILED(hr = g_mf.CreateMemoryBuffer(DWORD(size), &e.input))) { err = HrText("MFCreateMemoryBuffer", hr); return false; }
        e.inputMax = DWORD(size);
    }
    BYTE* p = nullptr;
    if (FAILED(hr = e.input->Lock(&p, nullptr, nullptr))) { err = HrText("Lock", hr); return false; }
    std::memcpy(p, data, size);
    e.input->Unlock();
    e.input->SetCurrentLength(DWORD(size));
    ComPtr<IMFSample> sample;
    if (FAILED(hr = g_mf.CreateSample(&sample)) || FAILED(hr = sample->AddBuffer(e.input.Get()))) {
        err = HrText("MFCreateSample", hr);
        return false;
    }
    sample->SetSampleTime(0);
    // As long as the slowest decode measured takes, twenty times over (179 MP: about 100 ms).
    const double deadline = NowMs() + 2000 + 10 * (double(w) * h / 1e6);
    auto failed = [&](const char* what, HRESULT r) {
        err = r == HRESULT_FROM_WIN32(ERROR_TIMEOUT) ? Format("the JPEG engine did not answer (%s)", what) : HrText(what, r);
        DropDecoder();  // (in a state not known)
        return false;
    };
    for (;;) {
        if (FAILED(hr = e.pump->Take(false, deadline))) return failed("input", hr);
        hr = e.mft->ProcessInput(0, sample.Get(), 0);
        if (hr == MF_E_NOTACCEPTING) continue;  // a request from before it was set up again
        if (FAILED(hr)) return failed("ProcessInput", hr);
        break;
    }
    ComPtr<IMFSample> decoded;
    for (;;) {
        if (FAILED(hr = e.pump->Take(true, deadline))) return failed("output", hr);
        MFT_OUTPUT_DATA_BUFFER ob{};
        DWORD status = 0;
        hr = e.mft->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {  // a new output type (its textures for a new size): taken, and the
            if (std::string why; FAILED(hr = SetOutput(why))) return failed("SetOutputType", hr);  // output comes with the next event
            e.bindable.Reset();
            if (ob.pSample) ob.pSample->Release();
            continue;
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) continue;
        if (FAILED(hr) || !ob.pSample) {
            if (ob.pSample) ob.pSample->Release();
            return failed("ProcessOutput", FAILED(hr) ? hr : E_POINTER);
        }
        decoded.Attach(ob.pSample);
        break;
    }
    ComPtr<IMFMediaBuffer> mb;
    ComPtr<IMFDXGIBuffer> dx;
    ComPtr<ID3D11Texture2D> tex;
    UINT sub = 0;
    if (FAILED(hr = decoded->GetBufferByIndex(0, &mb)) || FAILED(hr = mb.As(&dx)) || FAILED(hr = dx->GetResource(IID_PPV_ARGS(&tex)))) {
        err = HrText("the decoded texture", hr);
        return false;
    }
    dx->GetSubresourceIndex(&sub);
    const double tDecoded = NowMs();
    engineMs = tDecoded - t0;

    // The texture as R8G8B8A8_UINT: a texel two pixels.
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    if (td.Width < w || td.Height < h) { err = Format("a decoded texture of %ux%u", td.Width, td.Height); return false; }
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_R8G8B8A8_UINT;
    if (td.ArraySize > 1) {
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        sd.Texture2DArray.MipLevels = 1;
        sd.Texture2DArray.FirstArraySlice = sub;
        sd.Texture2DArray.ArraySize = 1;
    } else {
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
    }
    ComPtr<ID3D11ShaderResourceView> srv;
    if (!(td.BindFlags & D3D11_BIND_SHADER_RESOURCE) || FAILED(e.device->CreateShaderResourceView(tex.Get(), &sd, &srv))) {
        if (!e.bindable) {
            D3D11_TEXTURE2D_DESC cd = td;
            cd.ArraySize = 1;
            cd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            cd.MiscFlags = 0;
            if (FAILED(hr = e.device->CreateTexture2D(&cd, nullptr, &e.bindable))) { err = HrText("CreateTexture2D", hr); return false; }
        }
        e.context->CopySubresourceRegion(e.bindable.Get(), 0, 0, 0, 0, tex.Get(), sub, nullptr);
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        if (FAILED(hr = e.device->CreateShaderResourceView(e.bindable.Get(), &sd, &srv))) {
            err = HrText("CreateShaderResourceView", hr);
            return false;
        }
    }

    // In bands a raw view reaches (2^29 bytes), whole rows of four (a gray band then starts on a 4-byte boundary).
    const UINT pairs = (w + 1) / 2;
    const UINT bandRows = std::max<UINT>(4, UINT(std::min<uint64_t>(h, kViewBytes / rowBytes)) & ~3u);
    ID3D11DeviceContext* c = e.context.Get();
    c->CSSetShader(gray ? e.gray.Get() : e.rgba.Get(), nullptr, 0);
    c->CSSetConstantBuffers(0, 1, e.constants.GetAddressOf());
    c->CSSetShaderResources(0, 1, srv.GetAddressOf());
    bool passed = true;
    for (UINT top = 0; top < h && passed; top += bandRows) {
        const UINT rows = std::min(bandRows, h - top);
        const uint64_t first = uint64_t(top) * rowBytes, bandBytes = uint64_t(rows) * rowBytes;
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_TYPELESS;
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.FirstElement = UINT(first / 4);
        ud.Buffer.NumElements = UINT((bandBytes + 3) / 4);
        ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        ComPtr<ID3D11UnorderedAccessView> uav;
        if (FAILED(hr = e.device->CreateUnorderedAccessView(pixels.Get(), &ud, &uav))) {
            err = HrText("CreateUnorderedAccessView", hr);
            passed = false;
            break;
        }
        const UINT words = UINT((bandBytes + 3) / 4), across = std::min<UINT>((words + 63) / 64, 32768);
        Constants k{w, rows, pairs, UINT(rowBytes), v2 ? 1u : 0u, (h + 1) / 2, top, across * 64, UINT(bandBytes), {}};
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(hr = c->Map(e.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            err = HrText("Map", hr);
            passed = false;
            break;
        }
        std::memcpy(m.pData, &k, sizeof k);
        c->Unmap(e.constants.Get(), 0);
        c->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
        if (gray) c->Dispatch(across, (words + across * 64 - 1) / (across * 64), 1);
        else c->Dispatch((pairs + 63) / 64, (rows + 3) / 4, 1);
    }
    ID3D11UnorderedAccessView* noUav = nullptr;
    ID3D11ShaderResourceView* noSrv = nullptr;
    c->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    c->CSSetShaderResources(0, 1, &noSrv);
    if (!passed) return false;
    // Mapped once the pass is done (Map waits for it), and kept so while the image lives.
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(hr = c->Map(pixels.Get(), 0, D3D11_MAP_READ_WRITE, 0, &m)) || !m.pData) { err = HrText("Map", hr); return false; }
    decoded.Reset();  // (the texture back to the decoder)
    struct Mapped {
        ComPtr<ID3D11DeviceContext> context;
        ComPtr<ID3D11Buffer> buffer;
        int64_t bytes;
        ~Mapped()
        {
            context->Unmap(buffer.Get(), 0);
            g_heldBytes -= bytes;
        }
    };
    std::shared_ptr<void> keep(new Mapped{e.context, pixels, int64_t(alloc)});  // (made in place: no copy to unmap it)
    g_heldBytes += int64_t(alloc);
    out.Shape(w, h, gray ? 1 : 3, PixelType::U8, 8);
    out.pixels.Adopt(static_cast<uint8_t*>(m.pData), bytes, std::move(keep));
    out.decoder = kDecoderName;
    Log("iGPU JPEG: %ux%u %s decoded in %.1f ms, made into pixels in %.1f (%.1f in all); images hold %.0f MB of its buffers",
        w, h, gray ? "gray" : v2 ? "4:2:0" : "4:2:2", engineMs, NowMs() - tDecoded, NowMs() - t0, g_heldBytes.load() / 1048576.0);
    return true;
}

// Tiles::Decode, under g_decodeM. Up to all of the batch on its way through the decoder at once: each frame's shader pass
// is queued as it comes out, and the CPU waits once, for the batch's pixels.
const uint8_t* DecodeTiles(const uint8_t* const* data, const size_t* sizes, uint32_t count, UINT w, UINT h, bool gray, bool v2,
                           std::string& err)
{
    Engine& e = g_e;
    ID3D11DeviceContext* c = e.context.Get();
    if (TestMode() == "fail") { err = "a failure made for a test (DENEB_IGPU_TEST=fail)"; return nullptr; }
    const UINT rowBytes = w * (gray ? 1 : 4), tileBytes = rowBytes * h, all = tileBytes * count;
    HRESULT hr = S_OK;
    if (e.tilesMapped) c->Unmap(e.tiles.Get(), 0);
    e.tilesMapped = false;
    if (e.tilesBytes < all) {
        e.tiles.Reset();
        e.tilesBytes = 0;
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = all;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        if (FAILED(hr = e.device->CreateBuffer(&bd, nullptr, &e.tiles))) { err = HrText("CreateBuffer", hr); return nullptr; }
        e.tilesBytes = all;
    }
    if (!e.mft && !CreateDecoder(err)) return nullptr;
    if (!Configure(w, h, err)) return nullptr;
    const double deadline = NowMs() + 1000;  // (a batch takes 20 ms)
    const auto failed = [&](const char* what, HRESULT r) {
        err = r == HRESULT_FROM_WIN32(ERROR_TIMEOUT) ? Format("the JPEG engine did not answer (%s)", what) : HrText(what, r);
        DropDecoder();  // (in a state not known)
        return nullptr;
    };
    const UINT pairs = (w + 1) / 2;
    uint32_t sent = 0, got = 0;
    ComPtr<IMFSample> waiting;  // the next input, made
    while (got < count) {
        bool output = false;
        if (FAILED(hr = e.pump->TakeEither(sent < count, output, deadline))) return failed("a tile", hr);
        if (!output) {
            if (!waiting) {
                ComPtr<IMFMediaBuffer> mb;
                BYTE* p = nullptr;
                if (FAILED(hr = g_mf.CreateMemoryBuffer(DWORD(sizes[sent]), &mb)) || FAILED(hr = mb->Lock(&p, nullptr, nullptr)))
                    return failed("MFCreateMemoryBuffer", hr);
                std::memcpy(p, data[sent], sizes[sent]);
                mb->Unlock();
                mb->SetCurrentLength(DWORD(sizes[sent]));
                if (FAILED(hr = g_mf.CreateSample(&waiting)) || FAILED(hr = waiting->AddBuffer(mb.Get()))) return failed("MFCreateSample", hr);
                waiting->SetSampleTime(LONGLONG(sent) * 333333);
                waiting->SetSampleDuration(333333);
            }
            hr = e.mft->ProcessInput(0, waiting.Get(), 0);
            if (hr == MF_E_NOTACCEPTING) continue;  // (a request from before it was set up again)
            if (FAILED(hr)) return failed("ProcessInput", hr);
            waiting.Reset();
            ++sent;
            continue;
        }
        MFT_OUTPUT_DATA_BUFFER ob{};
        DWORD status = 0;
        hr = e.mft->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        ComPtr<IMFSample> decoded;
        decoded.Attach(ob.pSample);
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            ComPtr<IMFMediaType> ot;
            if (FAILED(hr = e.mft->GetOutputAvailableType(0, 0, &ot)) || FAILED(hr = e.mft->SetOutputType(0, ot.Get(), 0)))
                return failed("SetOutputType", hr);
            e.bindable.Reset();
            continue;
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) continue;
        if (FAILED(hr) || !decoded) return failed("ProcessOutput", FAILED(hr) ? hr : E_POINTER);
        // The frames come in the order they went in. (Not by their sample times: after a new size the first two outputs
        // both had the first input's, and every tile landed one place off.) One left out would be missed at the end.
        const uint32_t tile = got;
        ComPtr<IMFMediaBuffer> mb;
        ComPtr<IMFDXGIBuffer> dx;
        ComPtr<ID3D11Texture2D> tex;
        UINT sub = 0;
        if (FAILED(hr = decoded->GetBufferByIndex(0, &mb)) || FAILED(hr = mb.As(&dx)) || FAILED(hr = dx->GetResource(IID_PPV_ARGS(&tex))))
            return failed("the decoded texture", hr);
        dx->GetSubresourceIndex(&sub);
        D3D11_TEXTURE2D_DESC td{};
        tex->GetDesc(&td);
        if (td.Width < w || td.Height < h || !(td.BindFlags & D3D11_BIND_SHADER_RESOURCE)) return failed("the decoded texture", E_UNEXPECTED);
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R8G8B8A8_UINT;
        if (td.ArraySize > 1) {
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            sd.Texture2DArray.MipLevels = 1;
            sd.Texture2DArray.FirstArraySlice = sub;
            sd.Texture2DArray.ArraySize = 1;
        } else {
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sd.Texture2D.MipLevels = 1;
        }
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<ID3D11UnorderedAccessView> uav;
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_TYPELESS;
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.FirstElement = tile * (tileBytes / 4);
        ud.Buffer.NumElements = tileBytes / 4;
        ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        if (FAILED(hr = e.device->CreateShaderResourceView(tex.Get(), &sd, &srv)) ||
            FAILED(hr = e.device->CreateUnorderedAccessView(e.tiles.Get(), &ud, &uav)))
            return failed("a tile's views", hr);
        const UINT words = tileBytes / 4, across = std::min<UINT>((words + 63) / 64, 32768);
        Constants k{w, h, pairs, rowBytes, v2 ? 1u : 0u, (h + 1) / 2, 0, across * 64, tileBytes, {}};
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(hr = c->Map(e.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return failed("Map", hr);
        std::memcpy(m.pData, &k, sizeof k);
        c->Unmap(e.constants.Get(), 0);
        c->CSSetShader(gray ? e.gray.Get() : e.rgba.Get(), nullptr, 0);
        c->CSSetConstantBuffers(0, 1, e.constants.GetAddressOf());
        c->CSSetShaderResources(0, 1, srv.GetAddressOf());
        c->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
        if (gray) c->Dispatch(across, (words + across * 64 - 1) / (across * 64), 1);
        else c->Dispatch((pairs + 63) / 64, (h + 3) / 4, 1);
        ID3D11UnorderedAccessView* noUav = nullptr;
        ID3D11ShaderResourceView* noSrv = nullptr;
        c->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
        c->CSSetShaderResources(0, 1, &noSrv);
        ++got;
    }
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(hr = c->Map(e.tiles.Get(), 0, D3D11_MAP_READ, 0, &m)) || !m.pData) return failed("Map", hr);
    e.tilesMapped = true;
    return static_cast<const uint8_t*>(m.pData);
}

// One decode before the first one asked for, which would take long: of file, the photo the viewer opened with, when
// the engine takes it (the decoder then set up for the size of its neighbours, mostly the same), else of a 256x256
// JPEG made here.
void WarmUp(const std::wstring& file)
{
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    const bool readable = !file.empty() && GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &fa) && !fa.nFileSizeHigh &&
                       fa.nFileSizeLow <= (64u << 20);  // (larger: not one the engine takes, past 16384 pixels)
    if (readable) {
        Buffer data;
        std::string err;
        if (ReadWholeFile(file, data, err) && JpegIgpuWhyNot(data.data(), data.size()).empty()) {
            Image img;
            double ms = 0;
            const double t0 = NowMs();
            const bool ok = DecodeLocked(data.data(), data.size(), img, err, ms);
            Log("iGPU JPEG: warm-up decode of %s %s in %.1f ms%s%s", WideToUtf8(FileNameOf(file)).c_str(), ok ? "done" : "failed",
                NowMs() - t0, ok ? "" : ": ", err.c_str());
            if (ok) return;
        }
    }
    constexpr int kSide = 256;
    std::vector<uint8_t> rgb(size_t(kSide) * kSide * 3);
    for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = uint8_t((i * 7) ^ (i >> 9));
    tjhandle tj = tj3Init(TJINIT_COMPRESS);
    if (!tj) return;
    unsigned char* jpeg = nullptr;
    size_t n = 0;
    tj3Set(tj, TJPARAM_SUBSAMP, TJSAMP_420);
    tj3Set(tj, TJPARAM_QUALITY, 90);
    if (tj3Compress8(tj, rgb.data(), kSide, 0, kSide, TJPF_RGB, &jpeg, &n) == 0) {
        Image img;
        std::string err;
        double ms = 0;
        const double t0 = NowMs();
        const bool ok = DecodeLocked(jpeg, n, img, err, ms);
        Log("iGPU JPEG: warm-up decode %s in %.1f ms%s%s", ok ? "done" : "failed", NowMs() - t0, ok ? "" : ": ", err.c_str());
    }
    tj3Free(jpeg);
    tj3Destroy(tj);
}

void InitThread(const std::wstring& warmFile)
{
    const double t0 = NowMs();
    // The process's multithreaded apartment kept for good: the decoder is called from the loader's threads.
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CO_MTA_USAGE_COOKIE cookie{};
    CoIncrementMTAUsage(&cookie);
    std::string err;
    bool ok;
    double readyMs = 0;
    {
        std::lock_guard lk(g_decodeM);
        ok = CreateEngine(err);
        if (ok) {
            const double tWarm = NowMs();
            WarmUp(warmFile);
            readyMs = NowMs() - t0;
            DXGI_QUERY_VIDEO_MEMORY_INFO mem{};
            g_e.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem);
            Log("iGPU JPEG: %s, %s, ready in %.1f ms (warm-up %.1f); its memory budget %.1f GB", g_e.gpuName.c_str(),
                g_e.mftName.c_str(), readyMs, NowMs() - tWarm, mem.Budget / 1e9);
        } else {
            DropDecoder();
            g_e = Engine{};
        }
    }
    if (SUCCEEDED(co)) CoUninitialize();
    if (ok) {
        Settle(State::Ready, Format("%s, its JPEG engine (%s): ready in %.0f ms", g_e.gpuName.c_str(), g_e.mftName.c_str(), readyMs));
    } else {
        Log("iGPU JPEG: unavailable (%s)", err.c_str());
        Settle(State::Unavailable, err);
    }
}

}  // namespace

const std::string& TestMode()
{
    static const std::string mode = [] {
        wchar_t v[16] = {};
        if (!GetEnvironmentVariableW(L"DENEB_IGPU_TEST", v, 16)) return std::string();
        const std::string s = WideToUtf8(v);
        if (s != "none" && s != "fail" && s != "warp") return std::string();
        Log("iGPU: DENEB_IGPU_TEST=%s", s.c_str());
        return s;
    }();
    return mode;
}

bool CreateUmaDevice(UINT flags, UmaDevice& out, std::string& err)
{
    if (TestMode() == "none") {
        err = "no integrated GPU with unified memory (DENEB_IGPU_TEST=none)";
        return false;
    }
    HMODULE dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE d3d = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using CreateFactory = HRESULT(WINAPI*)(REFIID, void**);
    auto createFactory = dxgi ? reinterpret_cast<CreateFactory>(GetProcAddress(dxgi, "CreateDXGIFactory1")) : nullptr;
    auto createDevice = d3d ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(d3d, "D3D11CreateDevice")) : nullptr;
    if (!createFactory || !createDevice) { err = "no Direct3D 11"; return false; }
    ComPtr<IDXGIFactory6> factory;
    HRESULT hr = createFactory(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) { err = HrText("CreateDXGIFactory1 (IDXGIFactory6)", hr); return false; }
    // The GPUs from the one that draws the least power: the integrated one first. The first with unified memory
    // whose default buffers the CPU can map.
    std::string seen;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> a;
        if (factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_MINIMUM_POWER, IID_PPV_ARGS(&a)) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 d{};
        if (!a || FAILED(a->GetDesc1(&d))) continue;
        // (Windows' own renderer is the CPU; where it is the only display adapter it does not call itself software)
        const bool software = (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || (d.VendorId == 0x1414 && d.DeviceId == 0x8C);
        if (software != (TestMode() == "warp")) continue;
        const std::string name = WideToUtf8(d.Description);
        ComPtr<ID3D11Device> dev;
        ComPtr<ID3D11DeviceContext> ctx;
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        hr = createDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, UINT(std::size(levels)), D3D11_SDK_VERSION,
                          &dev, nullptr, &ctx);
        if (FAILED(hr)) {
            seen += (seen.empty() ? "" : "; ") + name + ": " + HrText("D3D11CreateDevice", hr);
            continue;
        }
        D3D11_FEATURE_DATA_D3D11_OPTIONS1 o1{};
        D3D11_FEATURE_DATA_D3D11_OPTIONS2 o2{};
        const bool uma = SUCCEEDED(dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &o2, sizeof o2)) && o2.UnifiedMemoryArchitecture;
        const bool map = SUCCEEDED(dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS1, &o1, sizeof o1)) && o1.MapOnDefaultBuffers;
        if (!uma || !map) {
            seen += (seen.empty() ? "" : "; ") + name + (uma ? ": its buffers do not map" : ": memory of its own");
            continue;
        }
        if (FAILED(a.As(&out.adapter))) continue;
        ComPtr<ID3D11Multithread> mt;
        if (SUCCEEDED(ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);
        out.device = dev;
        out.context = ctx;
        out.name = name;
        out.vendor = d.VendorId;
        out.luid = d.AdapterLuid;
        return true;
    }
    err = seen.empty() ? "no GPU" : "no integrated GPU with unified memory (" + seen + ")";
    return false;
}

void StartInit(const std::wstring& warmFile)
{
    State expected = State::NotStarted;
    if (!g_state.compare_exchange_strong(expected, State::Starting)) return;
    std::thread(InitThread, warmFile).detach();
}

State GetState() { return g_state.load(); }

bool WaitReady(int ms)
{
    std::unique_lock lk(g_stateM);
    g_stateCv.wait_for(lk, std::chrono::milliseconds(ms), [] {
        const State s = g_state.load();
        return s == State::Ready || s == State::Unavailable;
    });
    return g_state.load() == State::Ready;
}

std::string StatusText()
{
    const State s = g_state.load();
    std::string text;
    {
        std::lock_guard lk(g_stateM);
        text = s == State::NotStarted ? "not started" : s == State::Starting ? "starting" : s == State::Unavailable ? "unavailable: " + g_status : g_status;
    }
    if (s != State::Ready) return text;
    text += Format("; %d decoded, %d failed, %.0f MB of images held", g_decodes.load(), g_failed.load(), g_heldBytes.load() / 1048576.0);
    const PowerState p = CurrentPowerState();
    std::lock_guard lk(g_learnM);
    const Learned& l = g_learned[StateIndex(p)];
    auto ms = [&](Decoder d) {
        const Rates& r = l.rate[int(d)];
        return r.n ? Format("%.2f ms (%d)", r.Median(), r.n) : std::string("-");
    };
    text += Format("; a MP in %s: engine %s, nvJPEG %s, CPU %s", PowerStateName(p).c_str(), ms(Decoder::Engine).c_str(),
                   ms(Decoder::Nvjpeg).c_str(), ms(Decoder::Cpu).c_str());
    return text;
}

ScreenClaim::ScreenClaim(bool on) : on_(on)
{
    if (!on_) return;
    ++g_screen;
    t_claim = this;
}

ScreenClaim::~ScreenClaim() { Release(); }

void ScreenClaim::Release()
{
    if (!on_) return;
    on_ = false;
    --g_screen;
    if (t_claim == this) t_claim = nullptr;
}

void Unclaim()
{
    if (t_claim) t_claim->Release();
}

bool Decode(const uint8_t* data, size_t size, Image& out, std::string& err, int waitMs)
{
    if (g_state.load() != State::Ready) { err = "the iGPU's JPEG engine is not ready"; return false; }
    if (waitMs == 0 && g_screen.load() > 0) { err = "the iGPU's JPEG engine kept for the image on screen"; return false; }
    std::unique_lock lk(g_decodeM, std::defer_lock);
    const bool locked = waitMs < 0 ? (lk.lock(), true) : waitMs == 0 ? lk.try_lock() : lk.try_lock_for(std::chrono::milliseconds(waitMs));
    if (!locked) { err = "the iGPU's JPEG engine busy with another file"; return false; }
    const double t0 = NowMs();
    double engineMs = 0;
    bool ok = false;
    try {
        ok = DecodeLocked(data, size, out, err, engineMs);
    } catch (const std::exception& ex) {  // (std::bad_alloc)
        err = ex.what();
    }
    if (!ok) {
        ++g_failed;
        const bool lost = !g_e.mft;
        lk.unlock();
        Log("iGPU JPEG: not decoded (%s)%s", err.c_str(), lost ? ", the decoder made again" : "");
        if (lost) {
            if (++g_failedInRow >= 3) {
                Settle(State::Unavailable, "three decodes in a row failed (" + err + ")");
            } else {
                std::thread([] {
                    std::lock_guard relock(g_decodeM);
                    std::string e2;
                    if (!g_e.mft && !CreateDecoder(e2)) Log("iGPU JPEG: decoder not made again (%s)", e2.c_str());
                }).detach();
            }
        }
        return false;
    }
    g_failedInRow = 0;
    ++g_decodes;
    return true;
}

Tiles::Tiles(uint32_t w, uint32_t h, bool gray, bool v2) : w_(w), h_(h), gray_(gray), v2_(v2)
{
    // (whole groups of four bytes, and a raw view's 16-byte start, for each tile)
    if (g_state.load() != State::Ready || g_screen.load() > 0 || !w || !h || w > 16384 || h > 16384 || (w & 15) || (h & 1)) return;
    ok_ = g_decodeM.try_lock();
}

Tiles::~Tiles()
{
    if (!ok_) return;
    Engine& e = g_e;
    if (e.tilesMapped) e.context->Unmap(e.tiles.Get(), 0);
    e.tilesMapped = false;
    const bool lost = !e.mft;
    g_decodeM.unlock();
    if (lost) {
        std::thread([] {
            std::lock_guard relock(g_decodeM);
            std::string e2;
            if (!g_e.mft && !CreateDecoder(e2)) Log("iGPU JPEG: decoder not made again (%s)", e2.c_str());
        }).detach();
    }
}

const uint8_t* Tiles::Decode(const uint8_t* const* data, const size_t* sizes, uint32_t count, std::string& err)
{
    if (!ok_ || !count) { err = "the iGPU's JPEG engine is not available"; return nullptr; }
    if (uint64_t(w_) * h_ * (gray_ ? 1 : 4) * count > (uint64_t(1) << 28)) { err = "too many tiles at once"; return nullptr; }
    const uint8_t* px = DecodeTiles(data, sizes, count, w_, h_, gray_, v2_, err);
    if (!px) {
        ++g_failed;
        Log("iGPU JPEG: tiles not decoded (%s)", err.c_str());
        if (++g_failedInRow >= 3) Settle(State::Unavailable, "three decodes in a row failed (" + err + ")");
        return nullptr;
    }
    g_failedInRow = 0;
    g_decodes += int(count);
    return px;
}

Decoder ForScreen(bool nvjpeg, std::string* reason)
{
    // DENEB_SCREEN_JPEG=engine|nvjpeg|cpu: that one always (for measuring them against each other).
    static const int forced = [] {
        wchar_t v[16] = {};
        if (!GetEnvironmentVariableW(L"DENEB_SCREEN_JPEG", v, 16)) return -1;
        return !_wcsicmp(v, L"engine") ? 0 : !_wcsicmp(v, L"nvjpeg") ? 1 : !_wcsicmp(v, L"cpu") ? 2 : -1;
    }();
    if (forced >= 0 && (forced != 1 || nvjpeg)) {
        if (reason) *reason = "DENEB_SCREEN_JPEG";
        return Decoder(forced);
    }
    const Decoder before = nvjpeg ? Decoder::Engine : Decoder::Cpu;
    const PowerState p = CurrentPowerState();
    if (p.mode < 0) {
        if (reason) *reason = "the power state not known";
        return before;
    }
    std::lock_guard lk(g_learnM);
    Learned& l = g_learned[StateIndex(p)];
    const bool allowed[3] = {true, nvjpeg, true};
    // One not known yet first (the fewest decodes noted; of equals, the one before learning, then in order).
    int order[3] = {int(before), 0, 0}, unknown = -1;
    for (int i = 0, k = 1; i < 3; ++i)
        if (i != int(before)) order[k++] = i;
    for (const int i : order)
        if (allowed[i] && l.rate[i].n < kNeed && (unknown < 0 || l.rate[i].n < l.rate[unknown].n)) unknown = i;
    Decoder d = before;
    const char* why = "tried until its time is known";
    if (unknown >= 0) {
        d = Decoder(unknown);
    } else {
        int best = -1;
        for (int i = 0; i < 3; ++i)
            if (allowed[i] && (best < 0 || l.rate[i].Median() < l.rate[best].Median())) best = i;
        d = Decoder(best);
        why = "the fastest";
        if (++l.asked % kOtherEvery == 0) {  // another one now and then: the one noted longest ago
            int other = -1;
            for (int i = 0; i < 3; ++i)
                if (allowed[i] && i != best && (other < 0 || l.rate[i].last < l.rate[other].last)) other = i;
            if (other >= 0) {
                d = Decoder(other);
                why = "its time kept up to date";
            }
        }
    }
    if (reason) *reason = std::string(why) + " in " + PowerStateName(p);
    if (LogEnabled()) {
        auto ms = [&](int i) { return !allowed[i] ? std::string("-") : l.rate[i].n ? Format("%.2f (%d)", l.rate[i].Median(), l.rate[i].n) : std::string("?"); };
        static const char* const kNames[3] = {"the engine", "nvJPEG", "the CPU"};
        Log("iGPU JPEG: the image on screen to %s, %s (ms a MP in %s: engine %s, nvJPEG %s, CPU %s)", kNames[int(d)], why,
            PowerStateName(p).c_str(), ms(0).c_str(), ms(1).c_str(), ms(2).c_str());
    }
    return d;
}

void ScreenDecodeBegins() { t_screen = true; }

void ScreenDecodeDone(Decoder d, double ms, double mpix)
{
    if (!t_screen) return;
    t_screen = false;
    if (g_state.load() != State::Ready || mpix < 1 || ms <= 0) return;
    const PowerState p = CurrentPowerState();
    if (p.mode < 0) return;
    std::lock_guard lk(g_learnM);
    g_learned[StateIndex(p)].rate[int(d)].Add(ms / mpix);
}

} // namespace deneb::igpu
