// AVIF stills decoded on the integrated GPU.
//
// The primary item's AV1 picture (found here with a small box parser) goes to Windows' AV1 decoder: the AV1 Video
// Extension's Media Foundation transform, given a Direct3D 11 device of the integrated GPU, decodes it in the GPU's
// video block into an NV12 texture. AV1 decoding is exact, so these are dav1d's samples. A compute pass
// (shaders/nv12_cs.hlsl) makes the pixels from them as libavif makes them through libyuv (bilinear chroma, libyuv's
// fixed point), into a default-usage buffer the CPU maps: with a unified memory architecture (D3D11 OPTIONS2) and
// default buffers that map (OPTIONS1) the mapped pointer is the GPU's memory itself, kept mapped while the image lives
// (Buffer::Adopt). The pixels are libavif's, so a save writes them as they are.
//
// What it takes: one 8-bit 4:2:0 AV1 picture (profile 0, no film grain: dav1d applies grain its own way) without alpha,
// crop or layers, up to 16384 pixels a side (what Intel's AV1 decoder takes; the GPU's decoder profile is checked
// for each size). avif.cpp checks what libavif parsed; the stream's sequence header is checked here.
//
// One decode at a time (the decoder is one). The transform is synchronous: a picture in, a picture out, the stream
// flushed before the next. A decode that fails leaves the decoder in a state not known: it is made again. Media
// Foundation and Direct3D are loaded at run time (Windows N editions have no mfplat.dll; the Explorer thumbnail DLL
// links this code without ever starting it).
#include "codec/avifgpu.h"

#include "codec/codec.h"
#include "codec/igpu_device.h"
#include "util.h"

#include <windows.h>
#include <objbase.h>
#include <initguid.h>  // (Media Foundation's and Direct3D's GUIDs defined here, selectany: mfuuid.lib is not linked)
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "nv12_rgba_cs.h"

namespace deneb::avifgpu {

namespace {

using Microsoft::WRL::ComPtr;

std::string HrText(const char* what, HRESULT hr)
{
    return Format("%s failed (0x%08lX)", what, static_cast<unsigned long>(hr));
}

// Nv12CB in nv12_cs.hlsl.
struct Constants {
    uint32_t width, height, cw, ch, pitch, top, rows, pad0;
    int32_t yg, yb, ub, ug, vg, vr;
    uint32_t pad1, pad2;
};
static_assert(sizeof(Constants) == 64, "Nv12CB's layout");

// What a raw view of a buffer reaches at most: 2^27 elements of 4 bytes.
constexpr uint64_t kViewBytes = uint64_t(1) << 29;

// What the decoder's own pictures may hold of the GPU's memory. Its pool has 17 textures, used in turn, each one
// filled (its memory committed) the first time it is used: 17 pictures of 100 MP would be 2.5 GB (measured
// 2026-12-19, the AV1 Video Extension on an Intel UHD). So a decoder about to go past this is let go, off the decode's
// path, and the next decode makes another (1.5 ms, its first picture 7 to 10 ms slower).
constexpr uint64_t kPoolBytes = uint64_t(256) << 20;

// D3D11_DECODER_PROFILE_AV1_VLD_PROFILE0 (d3d11.h, included before initguid.h by igpu_device.h: declared, not defined).
constexpr GUID kAv1Profile0 = {0xb8be4ccb, 0xcf53, 0x46ba, {0x8d, 0x59, 0xd6, 0xb8, 0xa6, 0xda, 0x5d, 0x2a}};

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

// ---- the file: the primary item's bytes, and its AV1 sequence header

uint64_t Be(const uint8_t* p, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n; ++i) v = (v << 8) | p[i];
    return v;
}

constexpr uint32_t Tag(const char (&s)[5])
{
    return (uint32_t(uint8_t(s[0])) << 24) | (uint32_t(uint8_t(s[1])) << 16) | (uint32_t(uint8_t(s[2])) << 8) | uint32_t(uint8_t(s[3]));
}

struct Box {
    uint32_t type;
    size_t body, end;
};

// The boxes in [o, end) (a tail too short for a box header ignored), or false when one runs past end.
bool Boxes(const uint8_t* d, size_t o, size_t end, std::vector<Box>& out)
{
    while (o <= end && end - o >= 8) {
        uint64_t size = Be(d + o, 4);
        const uint32_t type = uint32_t(Be(d + o + 4, 4));
        size_t header = 8;
        if (size == 1) {
            if (end - o < 16) return false;
            size = Be(d + o + 8, 8);
            header = 16;
        } else if (size == 0) {
            size = end - o;
        }
        if (size < header || size > end - o) return false;
        out.push_back({type, o + header, o + size_t(size)});
        o += size_t(size);
    }
    return true;
}

// Big-endian fields of a box, read within it: bad once one runs past its end (0 read then).
struct Fields {
    const uint8_t* d;
    size_t at, end;
    bool bad = false;
    uint64_t U(size_t n)
    {
        if (at > end || end - at < n) {
            bad = true;
            at = end;
            return 0;
        }
        const uint64_t v = Be(d + at, n);
        at += n;
        return v;
    }
};

struct Extent {
    size_t at, size;
};

// The primary item of an AVIF: an AV1 picture's extents in the file (idat's, when stored there). False with err when
// it is something else (a grid) or the boxes are not as they should be.
bool PrimaryExtents(const uint8_t* d, size_t n, std::vector<Extent>& extents, std::string& err)
{
    std::vector<Box> top, inMeta;
    if (!Boxes(d, 0, n, top)) { err = "its boxes run past the file"; return false; }
    const Box* meta = nullptr;
    for (const Box& b : top)
        if (b.type == Tag("meta") && !meta) meta = &b;
    if (!meta || !Boxes(d, meta->body + 4, meta->end, inMeta)) { err = "no meta box"; return false; }  // (a full box)
    const Box *pitm = nullptr, *iinf = nullptr, *iloc = nullptr, *idat = nullptr;
    for (const Box& b : inMeta) {
        if (b.type == Tag("pitm")) pitm = &b;
        else if (b.type == Tag("iinf")) iinf = &b;
        else if (b.type == Tag("iloc")) iloc = &b;
        else if (b.type == Tag("idat")) idat = &b;
    }
    if (!pitm || !iinf || !iloc) { err = "no primary item"; return false; }
    Fields p{d, pitm->body, pitm->end};
    const uint64_t pv = p.U(1);
    p.U(3);
    const uint64_t primary = p.U(pv == 0 ? 2 : 4);
    if (p.bad) { err = "a bad pitm box"; return false; }

    // Its type, from its infe.
    Fields f{d, iinf->body, iinf->end};
    const uint64_t iv = f.U(1);
    f.U(3);
    f.U(iv == 0 ? 2 : 4);
    std::vector<Box> infes;
    if (f.bad || !Boxes(d, f.at, iinf->end, infes)) { err = "a bad iinf box"; return false; }
    uint32_t type = 0;
    for (const Box& e : infes) {
        if (e.type != Tag("infe")) continue;
        Fields q{d, e.body, e.end};
        const uint64_t ev = q.U(1);
        q.U(3);
        if (ev < 2) continue;
        const uint64_t id = q.U(ev == 2 ? 2 : 4);
        q.U(2);  // item_protection_index
        const uint64_t t = q.U(4);
        if (!q.bad && id == primary) type = uint32_t(t);
    }
    if (type != Tag("av01")) { err = "the primary item is not one AV1 picture (a grid?)"; return false; }

    // Its extents, from iloc.
    Fields l{d, iloc->body, iloc->end};
    const uint64_t lv = l.U(1);
    l.U(3);
    const uint64_t sizes = l.U(2);
    const size_t offsetSize = (sizes >> 12) & 15, lengthSize = (sizes >> 8) & 15, baseSize = (sizes >> 4) & 15,
                 indexSize = lv >= 1 ? sizes & 15 : 0;
    auto valid = [](size_t s) { return s == 0 || s == 4 || s == 8; };
    if (lv > 2 || !valid(offsetSize) || !valid(lengthSize) || !valid(baseSize) || !valid(indexSize)) {
        err = "an iloc box of a version or field size not known";
        return false;
    }
    const uint64_t count = l.U(lv < 2 ? 2 : 4);
    bool found = false;
    for (uint64_t i = 0; i < count && !l.bad && !found; ++i) {
        const uint64_t id = l.U(lv < 2 ? 2 : 4);
        uint64_t method = 0;
        if (lv >= 1) method = l.U(2) & 15;
        const uint64_t dataRef = l.U(2), base = l.U(baseSize), ne = l.U(2);
        for (uint64_t e = 0; e < ne && !l.bad; ++e) {
            l.U(indexSize);
            const uint64_t offset = l.U(offsetSize), length = l.U(lengthSize);
            if (id != primary || l.bad) continue;
            found = true;
            if (dataRef != 0 || method > 1 || (method == 1 && !idat)) { err = "an item stored elsewhere"; return false; }
            const size_t from = method == 1 ? idat->body : 0, to = method == 1 ? idat->end : n;
            const uint64_t at = base + offset;
            if (length == 0 || at < base || at > to - from || length > to - from - at) { err = "an extent outside the file"; return false; }
            extents.push_back({from + size_t(at), size_t(length)});
        }
    }
    if (l.bad || !found || extents.empty()) { err = "no location of the primary item"; return false; }
    return true;
}

// Bits of an OBU payload, most significant first: bad once past its end.
struct Bits {
    const uint8_t* p;
    size_t bytes, pos = 0;
    bool bad = false;
    uint32_t U(int n)
    {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) {
            if (pos >= bytes * 8) {
                bad = true;
                return 0;
            }
            v = (v << 1) | ((p[pos >> 3] >> (7 - (pos & 7))) & 1u);
            ++pos;
        }
        return v;
    }
    uint32_t Uvlc()
    {
        int zeros = 0;
        while (!U(1)) {
            if (bad || ++zeros == 32) {
                bad = true;
                return 0;
            }
        }
        return zeros ? (1u << zeros) - 1 + U(zeros) : 0;
    }
};

struct SequenceHeader {
    uint32_t profile = 0, bitDepth = 8, maxWidth = 0, maxHeight = 0;
    bool mono = false, subX = false, subY = false, filmGrain = false;
};

// An AV1 sequence header OBU's payload (the AV1 specification, 5.5; as libavif's obu.c reads it).
bool ParseSequenceHeader(const uint8_t* p, size_t n, SequenceHeader& s)
{
    Bits b{p, n};
    s.profile = b.U(3);
    if (s.profile > 2) return false;
    b.U(1);  // still_picture
    const bool reduced = b.U(1);
    if (reduced) {
        b.U(5);  // seq_level_idx[0]
    } else {
        bool decoderModel = false;
        uint32_t bufferDelayLength = 0;
        if (b.U(1)) {  // timing_info_present_flag
            b.U(32);
            b.U(32);
            if (b.U(1) && b.Uvlc() == 0xFFFFFFFFu) return false;  // equal_picture_interval: num_ticks_per_picture_minus_1
            decoderModel = b.U(1);
            if (decoderModel) {
                bufferDelayLength = b.U(5) + 1;
                b.U(32);
                b.U(10);
            }
        }
        const bool initialDisplayDelay = b.U(1);
        const uint32_t operatingPoints = b.U(5) + 1;
        for (uint32_t i = 0; i < operatingPoints && !b.bad; ++i) {
            b.U(12);  // operating_point_idc
            if (b.U(5) > 7) b.U(1);  // seq_level_idx, seq_tier
            if (decoderModel && b.U(1)) {
                b.U(int(bufferDelayLength));
                b.U(int(bufferDelayLength));
                b.U(1);
            }
            if (initialDisplayDelay && b.U(1)) b.U(4);
        }
    }
    const int widthBits = int(b.U(4)) + 1, heightBits = int(b.U(4)) + 1;
    s.maxWidth = b.U(widthBits) + 1;
    s.maxHeight = b.U(heightBits) + 1;
    if (!reduced && b.U(1)) b.U(7);  // frame_id_numbers_present_flag: its lengths
    b.U(1);                          // use_128x128_superblock
    b.U(2);                          // enable_filter_intra, enable_intra_edge_filter
    if (!reduced) {
        b.U(4);  // enable_interintra_compound, enable_masked_compound, enable_warped_motion, enable_dual_filter
        const bool orderHint = b.U(1);
        if (orderHint) b.U(2);
        const uint32_t forceScreenContent = b.U(1) ? 2 : b.U(1);  // seq_choose_screen_content_tools, else its force
        if (forceScreenContent > 0 && !b.U(1)) b.U(1);            // seq_choose_integer_mv, else its force
        if (orderHint) b.U(3);
    }
    b.U(3);  // enable_superres, enable_cdef, enable_restoration
    // color_config
    const bool high = b.U(1);
    s.bitDepth = s.profile == 2 && high ? (b.U(1) ? 12 : 10) : high ? 10 : 8;
    s.mono = s.profile != 1 && b.U(1);
    uint32_t primaries = 2, transfer = 2, matrix = 2;
    if (b.U(1)) {
        primaries = b.U(8);
        transfer = b.U(8);
        matrix = b.U(8);
    }
    if (s.mono) {
        b.U(1);  // color_range
        s.subX = s.subY = true;
    } else if (primaries == 1 && transfer == 13 && matrix == 0) {  // sRGB, 4:4:4
        s.subX = s.subY = false;
    } else {
        b.U(1);  // color_range
        if (s.profile == 0) {
            s.subX = s.subY = true;
        } else if (s.profile == 1) {
            s.subX = s.subY = false;
        } else if (s.bitDepth == 12) {
            s.subX = b.U(1);
            s.subY = s.subX && b.U(1);
        } else {
            s.subX = true;
            s.subY = false;
        }
        if (s.subX && s.subY) b.U(2);  // chroma_sample_position
    }
    if (!s.mono) b.U(1);  // separate_uv_delta_q
    s.filmGrain = b.U(1);
    return !b.bad;
}

// The sequence header OBU's payload among an item's OBUs, or false.
bool FindSequenceHeader(const uint8_t* d, size_t n, const uint8_t*& payload, size_t& size)
{
    size_t o = 0;
    while (o < n) {
        const uint8_t h = d[o];
        if (h & 0x80) return false;  // obu_forbidden_bit
        const int type = (h >> 3) & 15;
        size_t at = o + 1 + ((h & 4) ? 1 : 0);  // obu_extension_flag
        if (at > n) return false;
        uint64_t len = n - at;
        if (h & 2) {  // obu_has_size_field: leb128
            len = 0;
            for (int i = 0;; ++i) {
                if (at >= n || i == 8) return false;
                const uint8_t c = d[at++];
                len |= uint64_t(c & 0x7F) << (7 * i);
                if (!(c & 0x80)) break;
            }
        }
        if (len > n - at) return false;
        if (type == 1) {  // OBU_SEQUENCE_HEADER
            payload = d + at;
            size = size_t(len);
            return true;
        }
        o = at + size_t(len);
    }
    return false;
}

// ---- the engine

struct Engine {
    igpu::UmaDevice d;
    ComPtr<ID3D11VideoDevice> video;
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11Buffer> constants;
    // The decoder: dropped after a failure, made again.
    ComPtr<IMFTransform> mft;
    std::string mftName;
    UINT w = 0, h = 0;                 // the size it is set up for (0: none)
    bool streamed = false;             // a picture through it since: the stream flushed before the next
    ComPtr<ID3D11Texture2D> bindable;  // when the decoder's texture is not one a shader reads: a copy of it
    std::vector<std::pair<const void*, UINT>> pool;  // the decoder's textures (and slices) a picture filled (compared only)
    uint64_t poolBytes = 0, pictureBytes = 0;  // their memory; the last picture's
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

// ---- learning: the time a million pixels of the image on screen takes on each, for each power state.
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
    Rates rate[2];  // by Decoder
    int asked = 0;  // ForScreen calls with both known
};
std::mutex g_learnM;
Learned g_learned[16];
thread_local bool t_screen = false;  // ForScreen on this thread, its decode not noted yet

int StateIndex(const PowerState& p) { return (p.battery ? 8 : 0) + std::clamp(p.mode, -1, 6) + 1; }

// ---- set-up

bool CreateDecoder(std::string& err)
{
    Engine& e = g_e;
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, MFVideoFormat_AV1};
    IMFActivate** acts = nullptr;
    UINT32 n = 0;
    // (The AV1 Video Extension's transform is synchronous; given a device, it decodes on that GPU's video block.)
    HRESULT hr = g_mf.TEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in, nullptr, &acts, &n);
    if (FAILED(hr) || !n) {
        if (acts) CoTaskMemFree(acts);
        err = "no AV1 decoder in Windows (the AV1 Video Extension, from the Microsoft Store)";
        return false;
    }
    std::string why;
    for (UINT32 i = 0; i < n && !e.mft; ++i) {
        ComPtr<IMFTransform> mft;
        ComPtr<IMFAttributes> a;
        UINT32 aware = 0;
        wchar_t name[256] = {};
        acts[i]->GetString(MFT_FRIENDLY_NAME_Attribute, name, UINT32(std::size(name)), nullptr);
        if (FAILED(hr = acts[i]->ActivateObject(IID_PPV_ARGS(&mft)))) {
            why = HrText("ActivateObject", hr);
            continue;
        }
        if (FAILED(mft->GetAttributes(&a)) || FAILED(a->GetUINT32(MF_SA_D3D11_AWARE, &aware)) || !aware) {
            why = WideToUtf8(name) + " does not decode on a GPU (not Direct3D 11 aware)";
            acts[i]->ShutdownObject();
            continue;
        }
        if (FAILED(hr = mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, ULONG_PTR(e.manager.Get())))) {
            why = HrText("MFT_MESSAGE_SET_D3D_MANAGER", hr);
            acts[i]->ShutdownObject();
            continue;
        }
        // Its textures readable by a shader, so that the pass reads the picture where it was decoded.
        ComPtr<IMFAttributes> oa;
        if (SUCCEEDED(mft->GetOutputStreamAttributes(0, &oa))) oa->SetUINT32(MF_SA_D3D11_BINDFLAGS, D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE);
        e.mft = mft;
        e.mftName = name[0] ? WideToUtf8(name) : "AV1 decoder";
    }
    for (UINT32 i = 0; i < n; ++i) acts[i]->Release();
    CoTaskMemFree(acts);
    if (!e.mft) { err = why.empty() ? "no AV1 decoder that decodes on a GPU" : why; return false; }
    e.w = e.h = 0;
    e.streamed = false;
    e.bindable.Reset();
    return true;
}

void DropDecoder()
{
    Engine& e = g_e;
    if (e.mft) {
        e.mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        e.mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
    }
    e.mft.Reset();
    e.w = e.h = 0;
    e.streamed = false;
    e.bindable.Reset();
    e.pool.clear();
    e.poolBytes = 0;
}

// The decoder let go when one more picture would take its pool past kPoolBytes: flushed and released on a thread of
// its own (7 to 15 ms), the next decode making another.
void RetireDecoderIfFull()
{
    Engine& e = g_e;
    if (!e.mft || e.poolBytes + e.pictureBytes <= kPoolBytes) return;
    ComPtr<IMFTransform> old = std::move(e.mft);
    e.w = e.h = 0;
    e.streamed = false;
    e.bindable.Reset();
    e.pool.clear();
    e.poolBytes = 0;
    std::thread([old = std::move(old)] {
        old->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        old->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
    }).detach();
}

bool CreateEngine(std::string& err)
{
    Engine& e = g_e;
    if (!igpu::CreateUmaDevice(D3D11_CREATE_DEVICE_VIDEO_SUPPORT, e.d, err)) return false;
    // AV1 in its video block: the decoder profile, NV12 out.
    if (FAILED(e.d.device.As(&e.video))) { err = e.d.name + ": no video device"; return false; }
    bool av1 = false;
    for (UINT i = 0, n = e.video->GetVideoDecoderProfileCount(); i < n && !av1; ++i) {
        GUID g{};
        av1 = SUCCEEDED(e.video->GetVideoDecoderProfile(i, &g)) && g == kAv1Profile0;
    }
    BOOL nv12 = FALSE;
    if (av1) e.video->CheckVideoDecoderFormat(&kAv1Profile0, DXGI_FORMAT_NV12, &nv12);
    if (!av1 || !nv12) { err = e.d.name + " does not decode AV1 (no AV1 profile 0 decoder)"; return false; }
    if (!g_mf.Load()) { err = "no Media Foundation (mfplat.dll)"; return false; }
    HRESULT hr;
    if (FAILED(hr = g_mf.Startup(MF_VERSION, MFSTARTUP_LITE))) { err = HrText("MFStartup", hr); return false; }
    UINT token = 0;
    if (FAILED(hr = g_mf.CreateDXGIDeviceManager(&token, &e.manager)) || FAILED(hr = e.manager->ResetDevice(e.d.device.Get(), token))) {
        err = HrText("the DXGI device manager", hr);
        return false;
    }
    if (!CreateDecoder(err)) return false;
    if (FAILED(hr = e.d.device->CreateComputeShader(g_CSNv12Rgba, sizeof g_CSNv12Rgba, nullptr, &e.shader))) {
        err = HrText("CreateComputeShader", hr);
        return false;
    }
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(Constants);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(hr = e.d.device->CreateBuffer(&bd, nullptr, &e.constants))) { err = HrText("CreateBuffer", hr); return false; }
    return true;
}

bool SetOutputNv12(std::string& err)
{
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> t;
        if (FAILED(g_e.mft->GetOutputAvailableType(0, i, &t))) { err = "the AV1 decoder offers no NV12 output"; return false; }
        GUID s{};
        if (SUCCEEDED(t->GetGUID(MF_MT_SUBTYPE, &s)) && s == MFVideoFormat_NV12) {
            const HRESULT hr = g_e.mft->SetOutputType(0, t.Get(), 0);
            if (FAILED(hr)) { err = HrText("SetOutputType", hr); return false; }
            return true;
        }
    }
}

// The decoder set up for w x h (when it is not already), else its last stream flushed: a new one.
bool Configure(UINT w, UINT h, std::string& err)
{
    Engine& e = g_e;
    HRESULT hr;
    if (e.w == w && e.h == h) {
        if (e.streamed) {
            e.mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
            e.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
            e.streamed = false;
        }
        return true;
    }
    // A size the GPU's AV1 decoder takes.
    D3D11_VIDEO_DECODER_DESC vd{kAv1Profile0, w, h, DXGI_FORMAT_NV12};
    UINT configs = 0;
    if (FAILED(e.video->GetVideoDecoderConfigCount(&vd, &configs)) || !configs) {
        err = Format("%ux%u is larger than the GPU's AV1 decoder takes", w, h);
        return false;
    }
    if (e.w) {
        e.mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        e.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    }
    e.w = e.h = 0;
    e.streamed = false;
    e.bindable.Reset();
    ComPtr<IMFMediaType> t;
    if (FAILED(hr = g_mf.CreateMediaType(&t))) { err = HrText("MFCreateMediaType", hr); return false; }
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_AV1);
    t->SetUINT64(MF_MT_FRAME_SIZE, (UINT64(w) << 32) | h);
    t->SetUINT64(MF_MT_FRAME_RATE, (UINT64(30) << 32) | 1);
    t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (FAILED(hr = e.mft->SetInputType(0, t.Get(), 0))) { err = HrText("SetInputType (AV1)", hr); return false; }
    if (!SetOutputNv12(err)) return false;
    if (FAILED(hr = e.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) ||
        FAILED(hr = e.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0))) {
        err = HrText("starting the stream", hr);
        return false;
    }
    e.w = w;
    e.h = h;
    return true;
}

// One decode, under g_decodeM.
bool DecodeLocked(const uint8_t* data, size_t size, UINT w, UINT h, const Yuv& k, Image& out, std::string& err)
{
    Engine& e = g_e;
    if (igpu::TestMode() == "fail") {  // as a decoder that broke: made again, three in a row and the GPU is left alone
        DropDecoder();
        err = "a failure made for a test (DENEB_IGPU_TEST=fail)";
        return false;
    }
    const double t0 = NowMs();
    // The picture: its sequence header one this path takes (in the item's first extent: libavif looks there too).
    std::vector<Extent> extents;
    if (!PrimaryExtents(data, size, extents, err)) return false;
    size_t coded = 2;
    for (const Extent& x : extents) coded += x.size;
    if (coded > 0xFFFFFFFFu) { err = "too large a picture"; return false; }
    const uint8_t* sh = nullptr;
    size_t shSize = 0;
    SequenceHeader seq;
    if (!FindSequenceHeader(data + extents[0].at, extents[0].size, sh, shSize) || !ParseSequenceHeader(sh, shSize, seq)) {
        err = "no AV1 sequence header read";
        return false;
    }
    if (seq.profile != 0 || seq.bitDepth != 8 || seq.mono || !seq.subX || !seq.subY) { err = "not 8-bit 4:2:0 AV1"; return false; }
    if (seq.filmGrain) { err = "film grain (dav1d's is not the GPU's)"; return false; }
    if (seq.maxWidth < w || seq.maxHeight < h) { err = "a sequence header smaller than the picture"; return false; }

    // The pixels' buffer first: whether the GPU's memory budget has room (it holds every image decoded here, and the
    // decoder its pictures).
    const size_t pitch = size_t(w) * 4, bytes = pitch * h;
    if (bytes > 0xFFFFFFFFu) { err = "too large for one GPU buffer"; return false; }
    DXGI_QUERY_VIDEO_MEMORY_INFO mem{};
    if (SUCCEEDED(e.d.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem)) &&
        mem.CurrentUsage + bytes + uint64_t(w) * h * 3 > mem.Budget) {
        err = Format("the GPU's memory budget has no room (%.1f of %.1f GB used)", mem.CurrentUsage / 1e9, mem.Budget / 1e9);
        return false;
    }
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = UINT(bytes);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;  // (writable: the pixels are the image's)
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    ComPtr<ID3D11Buffer> pixels;
    HRESULT hr = e.d.device->CreateBuffer(&bd, nullptr, &pixels);
    if (FAILED(hr)) { err = HrText(Format("CreateBuffer (%.0f MB)", bytes / 1048576.0).c_str(), hr); return false; }

    if (!e.mft && !CreateDecoder(err)) return false;
    auto failed = [&](const char* what, HRESULT r) {
        err = HrText(what, r);
        DropDecoder();  // (in a state not known)
        return false;
    };
    if (!Configure(w, h, err)) {
        DropDecoder();
        return false;
    }
    // Its OBUs after a temporal delimiter, into the decoder's input.
    ComPtr<IMFMediaBuffer> input;
    if (FAILED(hr = g_mf.CreateMemoryBuffer(DWORD(coded), &input))) return failed("MFCreateMemoryBuffer", hr);
    BYTE* p = nullptr;
    if (FAILED(hr = input->Lock(&p, nullptr, nullptr))) return failed("Lock", hr);
    p[0] = 0x12;  // OBU_TEMPORAL_DELIMITER, its size 0
    p[1] = 0x00;
    size_t at = 2;
    for (const Extent& x : extents) {
        std::memcpy(p + at, data + x.at, x.size);
        at += x.size;
    }
    input->Unlock();
    input->SetCurrentLength(DWORD(coded));
    ComPtr<IMFSample> sample;
    if (FAILED(hr = g_mf.CreateSample(&sample)) || FAILED(hr = sample->AddBuffer(input.Get()))) return failed("MFCreateSample", hr);
    sample->SetSampleTime(0);
    sample->SetSampleDuration(333333);
    e.streamed = true;
    if (FAILED(hr = e.mft->ProcessInput(0, sample.Get(), 0))) return failed("ProcessInput", hr);
    ComPtr<IMFSample> decoded;
    bool drained = false;
    for (int tries = 0; tries < 8; ++tries) {
        MFT_OUTPUT_DATA_BUFFER ob{};
        DWORD status = 0;
        hr = e.mft->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {  // its output type for the picture's size: taken again
            if (ob.pSample) ob.pSample->Release();
            e.bindable.Reset();
            if (!SetOutputNv12(err)) {
                DropDecoder();
                return false;
            }
            continue;
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {  // the picture held back: drained out
            if (ob.pSample) ob.pSample->Release();
            if (drained) break;
            if (FAILED(hr = e.mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0))) return failed("MFT_MESSAGE_COMMAND_DRAIN", hr);
            drained = true;
            continue;
        }
        if (FAILED(hr) || !ob.pSample) {
            if (ob.pSample) ob.pSample->Release();
            return failed("ProcessOutput", FAILED(hr) ? hr : E_POINTER);
        }
        decoded.Attach(ob.pSample);
        break;
    }
    if (!decoded) {
        err = "no picture came out of the AV1 decoder";
        DropDecoder();
        return false;
    }
    ComPtr<IMFMediaBuffer> mb;
    ComPtr<IMFDXGIBuffer> dx;
    ComPtr<ID3D11Texture2D> tex;
    UINT slice = 0;
    if (FAILED(hr = decoded->GetBufferByIndex(0, &mb)) || FAILED(hr = mb.As(&dx)) || FAILED(hr = dx->GetResource(IID_PPV_ARGS(&tex)))) {
        err = HrText("the decoded texture (not decoded on the GPU?)", hr);
        DropDecoder();
        return false;
    }
    dx->GetSubresourceIndex(&slice);
    const double tDecoded = NowMs();
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    if (td.Format != DXGI_FORMAT_NV12 || td.Width < w || td.Height < h) {
        err = Format("a decoded texture of %ux%u, format %d", td.Width, td.Height, int(td.Format));
        return false;
    }
    e.pictureBytes = uint64_t(td.Width) * td.Height * 3 / 2;
    if (std::find(e.pool.begin(), e.pool.end(), std::pair<const void*, UINT>(tex.Get(), slice)) == e.pool.end()) {
        e.pool.emplace_back(tex.Get(), slice);
        e.poolBytes += e.pictureBytes;
    }
    if (!(td.BindFlags & D3D11_BIND_SHADER_RESOURCE)) {  // not one a shader reads: copied into one that is
        if (!e.bindable) {
            D3D11_TEXTURE2D_DESC cd = td;
            cd.ArraySize = 1;
            cd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            cd.MiscFlags = 0;
            if (FAILED(hr = e.d.device->CreateTexture2D(&cd, nullptr, &e.bindable))) { err = HrText("CreateTexture2D (NV12)", hr); return false; }
        }
        e.d.context->CopySubresourceRegion(e.bindable.Get(), 0, 0, 0, 0, tex.Get(), slice, nullptr);
        tex = e.bindable;
        slice = 0;
    }
    // Views of its two planes (the view's format picks the plane), of the picture's slice.
    ComPtr<ID3D11ShaderResourceView> luma, chroma;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    sd.Texture2DArray.MipLevels = 1;
    sd.Texture2DArray.FirstArraySlice = slice;
    sd.Texture2DArray.ArraySize = 1;
    sd.Format = DXGI_FORMAT_R8_UINT;
    if (FAILED(hr = e.d.device->CreateShaderResourceView(tex.Get(), &sd, &luma))) { err = HrText("CreateShaderResourceView (Y)", hr); return false; }
    sd.Format = DXGI_FORMAT_R8G8_UINT;
    if (FAILED(hr = e.d.device->CreateShaderResourceView(tex.Get(), &sd, &chroma))) { err = HrText("CreateShaderResourceView (UV)", hr); return false; }

    // In bands a raw view reaches (2^29 bytes), of an even number of rows.
    const UINT band = std::max<UINT>(2, UINT(std::min<uint64_t>(h, kViewBytes / pitch)) & ~1u);
    ID3D11DeviceContext* c = e.d.context.Get();
    c->CSSetShader(e.shader.Get(), nullptr, 0);
    c->CSSetConstantBuffers(0, 1, e.constants.GetAddressOf());
    ID3D11ShaderResourceView* srvs[2] = {luma.Get(), chroma.Get()};
    c->CSSetShaderResources(0, 2, srvs);
    bool passed = true;
    for (UINT top = 0; top < h && passed; top += band) {
        const UINT rows = std::min(band, h - top);
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_TYPELESS;
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.FirstElement = UINT(uint64_t(top) * pitch / 4);
        ud.Buffer.NumElements = UINT(uint64_t(rows) * pitch / 4);
        ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        ComPtr<ID3D11UnorderedAccessView> uav;
        if (FAILED(hr = e.d.device->CreateUnorderedAccessView(pixels.Get(), &ud, &uav))) {
            err = HrText("CreateUnorderedAccessView", hr);
            passed = false;
            break;
        }
        const Constants cb{w, h, (w + 1) / 2, (h + 1) / 2, UINT(pitch), top, rows, 0, k.yg, k.yb, k.ub, k.ug, k.vg, k.vr, 0, 0};
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(hr = c->Map(e.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            err = HrText("Map", hr);
            passed = false;
            break;
        }
        std::memcpy(m.pData, &cb, sizeof cb);
        c->Unmap(e.constants.Get(), 0);
        c->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
        c->Dispatch(((w + 1) / 2 + 31) / 32, ((rows + 1) / 2 + 3) / 4, 1);
    }
    ID3D11UnorderedAccessView* noUav = nullptr;
    ID3D11ShaderResourceView* noSrv[2] = {};
    c->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
    c->CSSetShaderResources(0, 2, noSrv);
    if (!passed) return false;
    // Mapped once the pass is done (Map waits for it, as soon as waiting on a fence did: measured 2026-12-19), and
    // kept so while the image lives.
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(hr = c->Map(pixels.Get(), 0, D3D11_MAP_READ_WRITE, 0, &m)) || !m.pData) { err = HrText("Map", hr); return false; }
    decoded.Reset();  // (the picture back to the decoder)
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
    std::shared_ptr<void> keep(new Mapped{e.d.context, pixels, int64_t(bytes)});
    g_heldBytes += int64_t(bytes);
    out.Shape(w, h, 3, PixelType::U8, 8);
    out.pixels.Adopt(static_cast<uint8_t*>(m.pData), bytes, std::move(keep));
    out.decoder = kDecoderName;
    if (LogEnabled()) {
        e.d.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem);
        Log("iGPU AVIF: %ux%u decoded in %.1f ms, made into pixels in %.1f (%.1f in all); images hold %.0f MB of its buffers, "
            "%.0f MB of the GPU's memory in use", w, h, tDecoded - t0, NowMs() - tDecoded, NowMs() - t0, g_heldBytes.load() / 1048576.0,
            mem.CurrentUsage / 1048576.0);
    }
    return true;
}

void InitThread()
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
            readyMs = NowMs() - t0;
            Log("iGPU AVIF: %s, %s, ready in %.1f ms", g_e.d.name.c_str(), g_e.mftName.c_str(), readyMs);
        } else {
            DropDecoder();
            g_e = Engine{};
        }
    }
    if (SUCCEEDED(co)) CoUninitialize();
    if (ok) {
        Settle(State::Ready, Format("%s, %s: ready in %.0f ms", g_e.d.name.c_str(), g_e.mftName.c_str(), readyMs));
    } else {
        Log("iGPU AVIF: unavailable (%s)", err.c_str());
        Settle(State::Unavailable, err);
    }
}

}  // namespace

void StartInit()
{
    State expected = State::NotStarted;
    if (!g_state.compare_exchange_strong(expected, State::Starting)) return;
    std::thread(InitThread).detach();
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
    text += Format("; a MP in %s: GPU %s, CPU %s", PowerStateName(p).c_str(), ms(Decoder::Gpu).c_str(), ms(Decoder::Cpu).c_str());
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

bool Decode(const uint8_t* data, size_t size, uint32_t width, uint32_t height, const Yuv& k, Image& out, std::string& err, int waitMs)
{
    if (g_state.load() != State::Ready) { err = "the iGPU's AV1 decoder is not ready"; return false; }
    if (waitMs == 0 && g_screen.load() > 0) { err = "the iGPU's AV1 decoder kept for the image on screen"; return false; }
    std::unique_lock lk(g_decodeM, std::defer_lock);
    const bool locked = waitMs < 0 ? (lk.lock(), true) : waitMs == 0 ? lk.try_lock() : lk.try_lock_for(std::chrono::milliseconds(waitMs));
    if (!locked) { err = "the iGPU's AV1 decoder busy with another file"; return false; }
    bool ok = false;
    try {
        ok = DecodeLocked(data, size, width, height, k, out, err);
    } catch (const std::exception& ex) {  // (std::bad_alloc)
        err = ex.what();
    }
    if (!ok) {
        ++g_failed;
        const bool lost = !g_e.mft;
        lk.unlock();
        Log("iGPU AVIF: not decoded (%s)%s", err.c_str(), lost ? ", the decoder made again" : "");
        if (lost) {
            if (++g_failedInRow >= 3) {
                Settle(State::Unavailable, "three decodes in a row failed (" + err + ")");
            } else {
                std::thread([] {
                    std::lock_guard relock(g_decodeM);
                    std::string e2;
                    if (!g_e.mft && !CreateDecoder(e2)) Log("iGPU AVIF: decoder not made again (%s)", e2.c_str());
                }).detach();
            }
        }
        return false;
    }
    RetireDecoderIfFull();  // (its picture released: DecodeLocked's views of it are gone)
    g_failedInRow = 0;
    ++g_decodes;
    return true;
}

Decoder ForScreen(std::string* reason)
{
    // DENEB_SCREEN_AVIF=gpu|cpu: that one always (for measuring them against each other).
    static const int forced = [] {
        wchar_t v[16] = {};
        if (!GetEnvironmentVariableW(L"DENEB_SCREEN_AVIF", v, 16)) return -1;
        return !_wcsicmp(v, L"gpu") ? 0 : !_wcsicmp(v, L"cpu") ? 1 : -1;
    }();
    t_screen = true;
    if (forced >= 0) {
        if (reason) *reason = "DENEB_SCREEN_AVIF";
        return Decoder(forced);
    }
    const PowerState p = CurrentPowerState();
    if (p.mode < 0) {
        if (reason) *reason = "the power state not known";
        return Decoder::Cpu;
    }
    std::lock_guard lk(g_learnM);
    Learned& l = g_learned[StateIndex(p)];
    const Rates &gpu = l.rate[int(Decoder::Gpu)], &cpu = l.rate[int(Decoder::Cpu)];
    Decoder d;
    const char* why;
    if (cpu.n < kNeed || gpu.n < kNeed) {  // the one with fewer decodes noted first, the CPU of equals
        d = gpu.n < cpu.n ? Decoder::Gpu : Decoder::Cpu;
        why = "tried until its time is known";
    } else {
        d = gpu.Median() < cpu.Median() ? Decoder::Gpu : Decoder::Cpu;
        why = "the faster";
        if (++l.asked % kOtherEvery == 0) {  // the other one now and then
            d = d == Decoder::Gpu ? Decoder::Cpu : Decoder::Gpu;
            why = "its time kept up to date";
        }
    }
    if (reason) *reason = std::string(why) + " in " + PowerStateName(p);
    if (LogEnabled()) {
        auto ms = [&](const Rates& r) { return r.n ? Format("%.2f (%d)", r.Median(), r.n) : std::string("?"); };
        Log("iGPU AVIF: the image on screen to %s, %s (ms a MP in %s: GPU %s, CPU %s)", d == Decoder::Gpu ? "the GPU" : "the CPU",
            why, PowerStateName(p).c_str(), ms(gpu).c_str(), ms(cpu).c_str());
    }
    return d;
}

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

} // namespace deneb::avifgpu
