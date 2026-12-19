// HEIC stills decoded on the integrated GPU.
//
// The image's HEVC pictures (a grid's tiles, or the one picture), found here with a small box parser (their items'
// extents in iloc, their hvcC in ipco and ipma), go one after another to Windows' HEVC decoder: the HEVC Video
// Extension's Media Foundation transform, given a Direct3D 11 device of the integrated GPU, decodes each in the GPU's
// video block into an NV12 texture. HEVC decoding is exact, so these are libde265's samples. A compute pass
// (shaders/heic_cs.hlsl, CSPaste) puts each picture into the image's planes once the next one is out, as libheif puts
// a grid together; a second pass (CSRgba) makes the pixels from them as codec/yuv420.h makes them on the CPU, each
// written where the image's irot and imir put it, into a default-usage buffer the CPU maps: with a unified memory
// architecture (D3D11 OPTIONS2) and default buffers that map (OPTIONS1) the mapped pointer is the GPU's memory itself,
// kept mapped while the image lives (Buffer::Adopt).
//
// The matrix: the colr box's (codec/heif.cpp reads it), else the stream's own, from its sequence parameter set's VUI
// (read here, as libde265 reads it: unspecified and limited range when it says nothing), as libheif settles it.
//
// What it takes: 8-bit 4:2:0 HEVC pictures of even size (a grid's tiles all of one size), decoded at their top left,
// up to 16384 pixels a side for the image (its planes are textures). One decode at a time (the decoder is one). The
// transform is synchronous: pictures in, pictures out, the stream flushed before the next image. A decode that fails
// leaves the decoder in a state not known: it is made again. Media Foundation and Direct3D are loaded at run time
// (Windows N editions have no mfplat.dll; the Explorer thumbnail DLL links this code without ever starting it).
#include "codec/heifgpu.h"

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
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "heic_paste_cs.h"
#include "heic_rgba_cs.h"

namespace deneb::heifgpu {

namespace {

using Microsoft::WRL::ComPtr;

std::string HrText(const char* what, HRESULT hr)
{
    return Format("%s failed (0x%08lX)", what, static_cast<unsigned long>(hr));
}

// PasteCB and RgbaCB in heic_cs.hlsl.
struct PasteConstants {
    uint32_t x0, y0, w, h, pad[4];
};
static_assert(sizeof(PasteConstants) == 32, "PasteCB's layout");
struct RgbaConstants {
    uint32_t width, height, cw, ch, pitch, top, rows, orient;
    int32_t yg, yb, ub, ug, vg, vr;
    uint32_t pad0, pad1;
};
static_assert(sizeof(RgbaConstants) == 64, "RgbaCB's layout");

// What a raw view of a buffer reaches at most: 2^27 elements of 4 bytes.
constexpr uint64_t kViewBytes = uint64_t(1) << 29;

// What the decoder's own pictures may hold of the GPU's memory: its pool of textures, used in turn, each one filled
// the first time it is used (as the AV1 decoder's, codec/avifgpu.cpp). A grid's tiles are small; one large picture
// is not: a decoder about to go past this is let go, off the decode's path, and the next decode makes another.
constexpr uint64_t kPoolBytes = uint64_t(256) << 20;

// The image's planes are kept for the next image this long (new textures of 100 MP cost about as much as a decode).
constexpr double kPlanesIdleMs = 15000;

// D3D11_DECODER_PROFILE_HEVC_VLD_MAIN (d3d11.h, included before initguid.h by igpu_device.h: declared, not defined).
constexpr GUID kHevcMain = {0x5b11d51b, 0x2f4c, 0x4452, {0xbc, 0xc3, 0x09, 0xf2, 0xa1, 0x16, 0x0c, 0xc0}};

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

// ---- the file: the pictures' items, their extents and their hvcC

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

// The file's items as this decode needs them: each one's extents (iloc), and its hvcC (ipco, by ipma).
struct Items {
    std::map<uint32_t, std::vector<Extent>> extents;
    std::map<uint32_t, Box> hvcC;  // (the property box)
};

bool ReadItems(const uint8_t* d, size_t n, Items& items, std::string& err)
{
    std::vector<Box> top, inMeta;
    if (!Boxes(d, 0, n, top)) { err = "its boxes run past the file"; return false; }
    const Box* meta = nullptr;
    for (const Box& b : top)
        if (b.type == Tag("meta") && !meta) meta = &b;
    if (!meta || !Boxes(d, meta->body + 4, meta->end, inMeta)) { err = "no meta box"; return false; }  // (a full box)
    const Box *iloc = nullptr, *idat = nullptr, *iprp = nullptr;
    for (const Box& b : inMeta) {
        if (b.type == Tag("iloc")) iloc = &b;
        else if (b.type == Tag("idat")) idat = &b;
        else if (b.type == Tag("iprp")) iprp = &b;
    }
    if (!iloc || !iprp) { err = "no iloc or iprp box"; return false; }

    // Extents, from iloc.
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
    for (uint64_t i = 0; i < count && !l.bad; ++i) {
        const uint32_t id = uint32_t(l.U(lv < 2 ? 2 : 4));
        uint64_t method = 0;
        if (lv >= 1) method = l.U(2) & 15;
        const uint64_t dataRef = l.U(2), base = l.U(baseSize), ne = l.U(2);
        std::vector<Extent> ext;
        bool usable = dataRef == 0 && method <= 1 && (method == 0 || idat);
        for (uint64_t e = 0; e < ne && !l.bad; ++e) {
            l.U(indexSize);
            const uint64_t offset = l.U(offsetSize), length = l.U(lengthSize);
            if (!usable || l.bad) continue;
            const size_t from = method == 1 ? idat->body : 0, to = method == 1 ? idat->end : n;
            const uint64_t at = base + offset;
            if (length == 0 || at < base || at > to - from || length > to - from - at) {
                usable = false;
                continue;
            }
            ext.push_back({from + size_t(at), size_t(length)});
        }
        if (usable && !ext.empty()) items.extents[id] = std::move(ext);
    }
    if (l.bad) { err = "a bad iloc box"; return false; }

    // Properties: ipco's boxes, and each item's (ipma, 1-based indices into them).
    std::vector<Box> inIprp, props;
    if (!Boxes(d, iprp->body, iprp->end, inIprp)) { err = "a bad iprp box"; return false; }
    const Box* ipco = nullptr;
    for (const Box& b : inIprp)
        if (b.type == Tag("ipco") && !ipco) ipco = &b;
    if (!ipco || !Boxes(d, ipco->body, ipco->end, props)) { err = "no ipco box"; return false; }
    for (const Box& b : inIprp) {
        if (b.type != Tag("ipma")) continue;
        Fields m{d, b.body, b.end};
        const uint64_t mv = m.U(1), flags = m.U(3), entries = m.U(4);
        for (uint64_t i = 0; i < entries && !m.bad; ++i) {
            const uint32_t id = uint32_t(m.U(mv < 1 ? 2 : 4));
            const uint64_t na = m.U(1);
            for (uint64_t a = 0; a < na && !m.bad; ++a) {
                const uint64_t v = (flags & 1) ? m.U(2) & 0x7FFF : m.U(1) & 0x7F;
                if (v >= 1 && v <= props.size() && props[v - 1].type == Tag("hvcC")) items.hvcC[id] = props[v - 1];
            }
        }
        if (m.bad) { err = "a bad ipma box"; return false; }
    }
    return true;
}

// ---- the stream: hvcC's parameter sets, and what the sequence parameter set says

struct Hvcc {
    std::vector<uint8_t> annexB;  // its NAL units (VPS, SPS, PPS, SEI), each after a start code
    size_t lengthSize = 4;        // the bytes before each NAL unit of a picture
    const uint8_t* sps = nullptr;  // the first SPS NAL unit (in the file)
    size_t spsSize = 0;
};

bool ReadHvcc(const uint8_t* d, const Box& b, Hvcc& h)
{
    Fields f{d, b.body, b.end};
    f.U(21);  // configurationVersion ... avgFrameRate
    h.lengthSize = size_t(f.U(1) & 3) + 1;
    const uint64_t arrays = f.U(1);
    if (f.bad || h.lengthSize == 3) return false;
    for (uint64_t a = 0; a < arrays && !f.bad; ++a) {
        const uint64_t type = f.U(1) & 0x3F, nalus = f.U(2);
        for (uint64_t i = 0; i < nalus && !f.bad; ++i) {
            const size_t len = size_t(f.U(2));
            if (f.bad || f.end - f.at < len) return false;
            const uint8_t* p = d + f.at;
            static const uint8_t kStart[4] = {0, 0, 0, 1};
            h.annexB.insert(h.annexB.end(), kStart, kStart + 4);
            h.annexB.insert(h.annexB.end(), p, p + len);
            if (type == 33 && !h.sps) {
                h.sps = p;
                h.spsSize = len;
            }
            f.at += len;
        }
    }
    return !f.bad && h.sps;
}

// Bits of a NAL unit's payload (emulation prevention bytes taken out), most significant first: bad once past its end.
struct Bits {
    std::vector<uint8_t> b;
    size_t pos = 0;
    bool bad = false;
    Bits(const uint8_t* p, size_t n)
    {
        b.reserve(n);
        for (size_t i = 0, zeros = 0; i < n; ++i) {
            if (zeros >= 2 && p[i] == 3) {
                zeros = 0;
                continue;
            }
            zeros = p[i] == 0 ? zeros + 1 : 0;
            b.push_back(p[i]);
        }
    }
    uint32_t U(int n)
    {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) {
            if (pos >= b.size() * 8) {
                bad = true;
                return 0;
            }
            v = (v << 1) | ((b[pos >> 3] >> (7 - (pos & 7))) & 1);
            ++pos;
        }
        return v;
    }
    uint32_t Ue()
    {
        int zeros = 0;
        while (!bad && U(1) == 0) {
            if (++zeros > 31) {
                bad = true;
                return 0;
            }
        }
        if (bad) return 0;
        return uint32_t((uint64_t(1) << zeros) - 1 + U(zeros));
    }
    int32_t Se()
    {
        const uint32_t k = Ue();
        return (k & 1) ? int32_t((k + 1) / 2) : -int32_t(k / 2);
    }
    void Skip(size_t n)
    {
        pos += n;
        if (pos > b.size() * 8) bad = true;
    }
};

struct Sps {
    uint32_t chroma = 0, width = 0, height = 0, bitDepthY = 0, bitDepthC = 0;
    uint32_t cropLeft = 0, cropRight = 0, cropTop = 0, cropBottom = 0;  // the conformance window, in luma samples
    uint32_t matrix = 2;                                                // VUI: unspecified when absent (libde265's)
    bool fullRange = false;
};

void SkipProfileTierLevel(Bits& r, uint32_t maxSubLayersMinus1)
{
    r.Skip(88);  // general profile space ... general_inbld / reserved
    r.Skip(8);   // general_level_idc
    bool profile[8] = {}, level[8] = {};
    for (uint32_t i = 0; i < maxSubLayersMinus1; ++i) {
        profile[i] = r.U(1) != 0;
        level[i] = r.U(1) != 0;
    }
    if (maxSubLayersMinus1 > 0)
        for (uint32_t i = maxSubLayersMinus1; i < 8; ++i) r.Skip(2);
    for (uint32_t i = 0; i < maxSubLayersMinus1; ++i) {
        if (profile[i]) r.Skip(88);
        if (level[i]) r.Skip(8);
    }
}

// H.265 7.3.2.2, up to the VUI's colour description: false when it cannot be read this far.
bool ReadSps(const uint8_t* p, size_t n, Sps& s)
{
    if (n < 3 || ((p[0] >> 1) & 0x3F) != 33) return false;
    Bits r(p + 2, n - 2);
    r.Skip(4);  // sps_video_parameter_set_id
    const uint32_t maxSub = r.U(3);
    r.Skip(1);
    if (maxSub > 6) return false;
    SkipProfileTierLevel(r, maxSub);
    r.Ue();  // sps_seq_parameter_set_id
    s.chroma = r.Ue();
    if (s.chroma == 3) r.Skip(1);
    s.width = r.Ue();
    s.height = r.Ue();
    if (r.U(1)) {  // conformance window, in chroma units
        const uint32_t sw = s.chroma == 1 || s.chroma == 2 ? 2 : 1, sh = s.chroma == 1 ? 2 : 1;
        s.cropLeft = r.Ue() * sw;
        s.cropRight = r.Ue() * sw;
        s.cropTop = r.Ue() * sh;
        s.cropBottom = r.Ue() * sh;
    }
    s.bitDepthY = r.Ue() + 8;
    s.bitDepthC = r.Ue() + 8;
    const uint32_t log2PocLsb = r.Ue() + 4;
    if (log2PocLsb > 16) return false;
    const bool ordering = r.U(1) != 0;
    for (uint32_t i = ordering ? 0 : maxSub; i <= maxSub; ++i) {
        r.Ue();
        r.Ue();
        r.Ue();
    }
    for (int i = 0; i < 6; ++i) r.Ue();  // coding and transform block sizes, transform hierarchy depths
    if (r.U(1) && r.U(1)) {              // scaling_list_enabled_flag, sps_scaling_list_data_present_flag
        for (int size = 0; size < 4; ++size)
            for (int m = 0; m < 6; m += size == 3 ? 3 : 1) {
                if (!r.U(1)) {
                    r.Ue();
                } else {
                    const int coefs = std::min(64, 1 << (4 + (size << 1)));
                    if (size > 1) r.Se();
                    for (int i = 0; i < coefs && !r.bad; ++i) r.Se();
                }
            }
    }
    r.Skip(2);    // amp_enabled_flag, sample_adaptive_offset_enabled_flag
    if (r.U(1)) {  // pcm_enabled_flag
        r.Skip(8);
        r.Ue();
        r.Ue();
        r.Skip(1);
    }
    const uint32_t sets = r.Ue();
    if (sets > 64) return false;
    std::vector<uint32_t> deltaPocs(sets);
    for (uint32_t i = 0; i < sets && !r.bad; ++i) {
        if (i != 0 && r.U(1)) {  // inter_ref_pic_set_prediction_flag: from set i - 1
            r.Skip(1);
            r.Ue();
            uint32_t count = 0;
            for (uint32_t j = 0; j <= deltaPocs[i - 1] && !r.bad; ++j) {
                const bool used = r.U(1) != 0;
                const bool use = used || r.U(1) != 0;
                count += use ? 1 : 0;
            }
            deltaPocs[i] = count;
        } else {
            const uint32_t neg = r.Ue(), pos = r.Ue();
            if (neg > 16 || pos > 16) return false;
            for (uint32_t j = 0; j < neg + pos && !r.bad; ++j) {
                r.Ue();
                r.Skip(1);
            }
            deltaPocs[i] = neg + pos;
        }
    }
    if (r.U(1)) {  // long_term_ref_pics_present_flag
        const uint32_t lt = r.Ue();
        if (lt > 32) return false;
        for (uint32_t i = 0; i < lt; ++i) r.Skip(log2PocLsb + 1);
    }
    r.Skip(2);    // sps_temporal_mvp_enabled_flag, strong_intra_smoothing_enabled_flag
    if (r.U(1)) {  // vui_parameters_present_flag
        if (r.U(1) && r.U(8) == 255) r.Skip(32);  // aspect ratio, an extended SAR
        if (r.U(1)) r.Skip(1);                     // overscan
        if (r.U(1)) {                              // video_signal_type_present_flag
            r.Skip(3);
            s.fullRange = r.U(1) != 0;
            if (r.U(1)) {
                r.Skip(16);
                s.matrix = r.U(8);
            }
        }
    }
    return !r.bad;
}

// ---- the engine

struct Engine {
    igpu::UmaDevice d;
    ComPtr<ID3D11VideoDevice> video;
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<ID3D11ComputeShader> paste, rgba;
    ComPtr<ID3D11Buffer> pasteCb, rgbaCb;
    // The decoder: dropped after a failure, made again.
    ComPtr<IMFTransform> mft;
    std::string mftName;
    UINT w = 0, h = 0;                 // the picture size it is set up for (0: none)
    bool streamed = false;             // a picture through it since: the stream flushed before the next
    ComPtr<ID3D11Texture2D> bindable;  // when the decoder's texture is not one a shader reads: a copy of it
    std::vector<std::pair<const void*, UINT>> pool;  // the decoder's textures (and slices) a picture filled (compared only)
    uint64_t poolBytes = 0, pictureBytes = 0;  // their memory; the last picture's
    // The image's planes, kept for the next image a while.
    ComPtr<ID3D11Texture2D> planeY, planeUV;
    ComPtr<ID3D11ShaderResourceView> srvY, srvUV;
    ComPtr<ID3D11UnorderedAccessView> uavY, uavUV;
    UINT planeW = 0, planeH = 0;
    double planesUsed = 0;  // NowMs of their last use
};

std::atomic<State> g_state{State::NotStarted};
std::mutex g_stateM;
std::condition_variable g_stateCv;
std::string g_status;  // under g_stateM

std::timed_mutex g_decodeM;  // one decode at a time; g_e's decoder and planes under it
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
    void Add(double x)
    {
        v[at] = float(x);
        at = (at + 1) % kKeep;
        n = std::min(n + 1, kKeep);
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
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, MFVideoFormat_HEVC};
    IMFActivate** acts = nullptr;
    UINT32 n = 0;
    // (The HEVC Video Extension's transform is synchronous; given a device, it decodes on that GPU's video block.)
    HRESULT hr = g_mf.TEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in, nullptr, &acts, &n);
    if (FAILED(hr) || !n) {
        if (acts) CoTaskMemFree(acts);
        err = "no HEVC decoder in Windows (the HEVC Video Extension, from the Microsoft Store or the PC's maker)";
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
        // Its textures readable by a shader, so that the paste reads each picture where it was decoded.
        ComPtr<IMFAttributes> oa;
        if (SUCCEEDED(mft->GetOutputStreamAttributes(0, &oa))) oa->SetUINT32(MF_SA_D3D11_BINDFLAGS, D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE);
        e.mft = mft;
        e.mftName = name[0] ? WideToUtf8(name) : "HEVC decoder";
    }
    for (UINT32 i = 0; i < n; ++i) acts[i]->Release();
    CoTaskMemFree(acts);
    if (!e.mft) { err = why.empty() ? "no HEVC decoder that decodes on a GPU" : why; return false; }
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
// its own, the next decode making another.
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

void DropPlanes()
{
    Engine& e = g_e;
    e.srvY.Reset();
    e.srvUV.Reset();
    e.uavY.Reset();
    e.uavUV.Reset();
    e.planeY.Reset();
    e.planeUV.Reset();
    e.planeW = e.planeH = 0;
}

// The planes dropped once they have not been used for kPlanesIdleMs, checked every few seconds.
void PlanesTrimmer()
{
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        std::unique_lock lk(g_decodeM, std::try_to_lock);
        if (lk && g_e.planeY && NowMs() - g_e.planesUsed > kPlanesIdleMs) DropPlanes();
    }
}

// Planes of at least w x h (kept ones when they are large enough).
bool Planes(UINT w, UINT h, std::string& err)
{
    Engine& e = g_e;
    e.planesUsed = NowMs();
    if (e.planeY && e.planeW >= w && e.planeH >= h) return true;
    DropPlanes();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8_UINT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    HRESULT hr = e.d.device->CreateTexture2D(&td, nullptr, &e.planeY);
    if (SUCCEEDED(hr)) {
        td.Width = (w + 1) / 2;
        td.Height = (h + 1) / 2;
        td.Format = DXGI_FORMAT_R8G8_UINT;
        hr = e.d.device->CreateTexture2D(&td, nullptr, &e.planeUV);
    }
    if (SUCCEEDED(hr)) hr = e.d.device->CreateShaderResourceView(e.planeY.Get(), nullptr, &e.srvY);
    if (SUCCEEDED(hr)) hr = e.d.device->CreateShaderResourceView(e.planeUV.Get(), nullptr, &e.srvUV);
    if (SUCCEEDED(hr)) hr = e.d.device->CreateUnorderedAccessView(e.planeY.Get(), nullptr, &e.uavY);
    if (SUCCEEDED(hr)) hr = e.d.device->CreateUnorderedAccessView(e.planeUV.Get(), nullptr, &e.uavUV);
    if (FAILED(hr)) {
        DropPlanes();
        err = HrText(Format("the image's planes (%ux%u)", w, h).c_str(), hr);
        return false;
    }
    e.planeW = w;
    e.planeH = h;
    return true;
}

bool CreateEngine(std::string& err)
{
    Engine& e = g_e;
    if (!igpu::CreateUmaDevice(D3D11_CREATE_DEVICE_VIDEO_SUPPORT, e.d, err)) return false;
    // HEVC Main in its video block, NV12 out.
    if (FAILED(e.d.device.As(&e.video))) { err = e.d.name + ": no video device"; return false; }
    bool hevc = false;
    for (UINT i = 0, n = e.video->GetVideoDecoderProfileCount(); i < n && !hevc; ++i) {
        GUID g{};
        hevc = SUCCEEDED(e.video->GetVideoDecoderProfile(i, &g)) && g == kHevcMain;
    }
    BOOL nv12 = FALSE;
    if (hevc) e.video->CheckVideoDecoderFormat(&kHevcMain, DXGI_FORMAT_NV12, &nv12);
    if (!hevc || !nv12) { err = e.d.name + " does not decode HEVC (no HEVC Main decoder)"; return false; }
    if (!g_mf.Load()) { err = "no Media Foundation (mfplat.dll)"; return false; }
    HRESULT hr;
    if (FAILED(hr = g_mf.Startup(MF_VERSION, MFSTARTUP_LITE))) { err = HrText("MFStartup", hr); return false; }
    UINT token = 0;
    if (FAILED(hr = g_mf.CreateDXGIDeviceManager(&token, &e.manager)) || FAILED(hr = e.manager->ResetDevice(e.d.device.Get(), token))) {
        err = HrText("the DXGI device manager", hr);
        return false;
    }
    if (!CreateDecoder(err)) return false;
    if (FAILED(hr = e.d.device->CreateComputeShader(g_CSHeicPaste, sizeof g_CSHeicPaste, nullptr, &e.paste)) ||
        FAILED(hr = e.d.device->CreateComputeShader(g_CSHeicRgba, sizeof g_CSHeicRgba, nullptr, &e.rgba))) {
        err = HrText("CreateComputeShader", hr);
        return false;
    }
    D3D11_BUFFER_DESC bd{};
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bd.ByteWidth = sizeof(PasteConstants);
    if (FAILED(hr = e.d.device->CreateBuffer(&bd, nullptr, &e.pasteCb))) { err = HrText("CreateBuffer", hr); return false; }
    bd.ByteWidth = sizeof(RgbaConstants);
    if (FAILED(hr = e.d.device->CreateBuffer(&bd, nullptr, &e.rgbaCb))) { err = HrText("CreateBuffer", hr); return false; }
    return true;
}

bool SetOutputNv12(std::string& err)
{
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> t;
        if (FAILED(g_e.mft->GetOutputAvailableType(0, i, &t))) { err = "the HEVC decoder offers no NV12 output"; return false; }
        GUID s{};
        if (SUCCEEDED(t->GetGUID(MF_MT_SUBTYPE, &s)) && s == MFVideoFormat_NV12) {
            const HRESULT hr = g_e.mft->SetOutputType(0, t.Get(), 0);
            if (FAILED(hr)) { err = HrText("SetOutputType", hr); return false; }
            return true;
        }
    }
}

// The decoder set up for pictures of w x h (when it is not already), else its last stream flushed: a new one.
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
    // A size the GPU's HEVC decoder takes.
    D3D11_VIDEO_DECODER_DESC vd{kHevcMain, w, h, DXGI_FORMAT_NV12};
    UINT configs = 0;
    if (FAILED(e.video->GetVideoDecoderConfigCount(&vd, &configs)) || !configs) {
        err = Format("pictures of %ux%u are larger than the GPU's HEVC decoder takes", w, h);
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
    t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_HEVC);
    t->SetUINT64(MF_MT_FRAME_SIZE, (UINT64(w) << 32) | h);
    t->SetUINT64(MF_MT_FRAME_RATE, (UINT64(30) << 32) | 1);
    t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (FAILED(hr = e.mft->SetInputType(0, t.Get(), 0))) { err = HrText("SetInputType (HEVC)", hr); return false; }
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

template <class T>
bool SetConstants(ID3D11Buffer* cb, const T& v, std::string& err)
{
    D3D11_MAPPED_SUBRESOURCE m{};
    const HRESULT hr = g_e.d.context->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    if (FAILED(hr)) { err = HrText("Map", hr); return false; }
    std::memcpy(m.pData, &v, sizeof v);
    g_e.d.context->Unmap(cb, 0);
    return true;
}

// A decoded picture (sample) put into the image's planes at tile t's place.
bool Paste(IMFSample* sample, const Picture& p, uint32_t t, std::string& err)
{
    Engine& e = g_e;
    ComPtr<IMFMediaBuffer> mb;
    ComPtr<IMFDXGIBuffer> dx;
    ComPtr<ID3D11Texture2D> tex;
    UINT slice = 0;
    HRESULT hr;
    if (FAILED(hr = sample->GetBufferByIndex(0, &mb)) || FAILED(hr = mb.As(&dx)) || FAILED(hr = dx->GetResource(IID_PPV_ARGS(&tex)))) {
        err = HrText("the decoded texture (not decoded on the GPU?)", hr);
        return false;
    }
    dx->GetSubresourceIndex(&slice);
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    if (td.Format != DXGI_FORMAT_NV12 || td.Width < p.tileW || td.Height < p.tileH) {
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
    const uint32_t x0 = (t % p.cols) * p.tileW, y0 = (t / p.cols) * p.tileH;
    const PasteConstants cb{x0, y0, std::min(p.tileW, p.width - x0), std::min(p.tileH, p.height - y0), {}};
    if (!SetConstants(e.pasteCb.Get(), cb, err)) return false;
    ID3D11DeviceContext* c = e.d.context.Get();
    ID3D11ShaderResourceView* srvs[2] = {luma.Get(), chroma.Get()};
    c->CSSetShaderResources(0, 2, srvs);
    c->Dispatch((cb.w + 31) / 32, (cb.h + 15) / 16, 1);  // (a thread 2 x 2 pixels: 16 x 8 threads a group)
    ID3D11ShaderResourceView* noSrv[2] = {};
    c->CSSetShaderResources(0, 2, noSrv);
    return true;
}

// One decode, under g_decodeM.
bool DecodeLocked(const uint8_t* data, size_t size, const Picture& p, Image& out, std::string& err)
{
    Engine& e = g_e;
    if (igpu::TestMode() == "fail") {  // as a decoder that broke: made again, three in a row and the GPU is left alone
        DropDecoder();
        err = "a failure made for a test (DENEB_IGPU_TEST=fail)";
        return false;
    }
    const double t0 = NowMs();
    const uint32_t n = p.cols * p.rows;
    if (n == 0 || p.items.size() != n || p.tileW == 0 || p.tileH == 0 || (p.tileW & 1) || (p.tileH & 1) || p.width == 0 ||
        p.height == 0 || p.width > p.cols * p.tileW || p.height > p.rows * p.tileH || p.width > kMaxSide || p.height > kMaxSide) {
        err = "a grid this path does not put together";
        return false;
    }
    // The pictures: their extents, one hvcC for all, and what its SPS says.
    Items items;
    if (!ReadItems(data, size, items, err)) return false;
    const Box* hvcBox = nullptr;
    size_t coded = 0;
    for (uint32_t id : p.items) {
        const auto x = items.extents.find(id);
        const auto c = items.hvcC.find(id);
        if (x == items.extents.end() || c == items.hvcC.end()) { err = Format("item %u has no data or no hvcC", id); return false; }
        if (!hvcBox) {
            hvcBox = &c->second;
        } else if (c->second.end - c->second.body != hvcBox->end - hvcBox->body ||
                   std::memcmp(data + c->second.body, data + hvcBox->body, hvcBox->end - hvcBox->body) != 0) {
            err = "pictures of different parameter sets";
            return false;
        }
        size_t bytes = 0;
        for (const Extent& ex : x->second) bytes += ex.size;
        coded += bytes;
    }
    Hvcc hvcc;
    Sps sps;
    if (!ReadHvcc(data, *hvcBox, hvcc) || !ReadSps(hvcc.sps, hvcc.spsSize, sps)) { err = "no HEVC sequence parameter set read"; return false; }
    if (sps.chroma != 1 || sps.bitDepthY != 8 || sps.bitDepthC != 8) { err = "not 8-bit 4:2:0 HEVC"; return false; }
    if (sps.cropLeft || sps.cropTop || sps.width - std::min(sps.width, sps.cropRight) != p.tileW ||
        sps.height - std::min(sps.height, sps.cropBottom) != p.tileH) {
        err = Format("HEVC pictures of %ux%u (window %u,%u,%u,%u) for tiles of %ux%u", sps.width, sps.height, sps.cropLeft,
                     sps.cropRight, sps.cropTop, sps.cropBottom, p.tileW, p.tileH);
        return false;
    }
    const uint32_t matrix = p.matrix >= 0 ? uint32_t(p.matrix) : sps.matrix;
    const bool full = p.matrix >= 0 ? p.fullRange : sps.fullRange;
    YuvFixed k{};
    if (!LibyuvConstants(matrix, full, &k)) { err = Format("matrix %u, which libyuv has no constants for", matrix); return false; }

    // The pixels' buffer first: whether the GPU's memory budget has room (it holds every image decoded here, the
    // planes, and the decoder its pictures).
    const bool swap = p.orientation >= 5;
    const uint32_t ow = swap ? p.height : p.width, oh = swap ? p.width : p.height;
    const size_t pitch = size_t(ow) * 4, bytes = pitch * oh;
    if (bytes > 0xFFFFFFFFu) { err = "too large for one GPU buffer"; return false; }
    const bool newPlanes = !(e.planeY && e.planeW >= p.width && e.planeH >= p.height);
    DXGI_QUERY_VIDEO_MEMORY_INFO mem{};
    if (SUCCEEDED(e.d.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem)) &&
        mem.CurrentUsage + bytes + (newPlanes ? uint64_t(p.width) * p.height * 3 / 2 : 0) + uint64_t(p.tileW) * p.tileH * 3 > mem.Budget) {
        DropPlanes();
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
    if (!Planes(p.width, p.height, err)) return false;

    if (!e.mft && !CreateDecoder(err)) return false;
    auto failed = [&](const char* what, HRESULT r) {
        err = HrText(what, r);
        DropDecoder();  // (in a state not known)
        return false;
    };
    if (!Configure(p.tileW, p.tileH, err)) {
        DropDecoder();
        return false;
    }
    ID3D11DeviceContext* c = e.d.context.Get();
    c->CSSetShader(e.paste.Get(), nullptr, 0);
    c->CSSetConstantBuffers(0, 1, e.pasteCb.GetAddressOf());
    ID3D11UnorderedAccessView* planeUavs[2] = {e.uavY.Get(), e.uavUV.Get()};
    c->CSSetUnorderedAccessViews(0, 2, planeUavs, nullptr);

    // Each picture in as Annex B (the parameter sets before the first), each one out pasted once the next one is out:
    // a pass that reads a picture the moment its decode ends waits for it, and the decoder for the pass (100 MP, 384
    // pictures: 300 ms against 220 a picture later; the same pictures alone in 171).
    std::vector<bool> pasted(n, false);
    uint32_t next = 0, got = 0;
    bool drained = false;
    e.streamed = true;
    constexpr size_t kLag = 1;  // (a decoder lets its caller hold one picture; more would take its pool)
    std::deque<std::pair<ComPtr<IMFSample>, uint32_t>> held;  // pictures out, not pasted yet
    auto pasteHeld = [&](size_t keep) {
        while (held.size() > keep) {
            if (!Paste(held.front().first.Get(), p, held.front().second, err)) {
                DropDecoder();
                return false;
            }
            held.pop_front();
        }
        return true;
    };
    auto takeOutput = [&](bool& more) {  // more: an output came (or the stream changed): ask again
        more = false;
        MFT_OUTPUT_DATA_BUFFER ob{};
        DWORD status = 0;
        hr = e.mft->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {  // its output type for the pictures' size: taken again
            if (ob.pSample) ob.pSample->Release();
            e.bindable.Reset();
            if (!SetOutputNv12(err)) {
                DropDecoder();
                return false;
            }
            more = true;
            return true;
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            if (ob.pSample) ob.pSample->Release();
            return true;
        }
        if (FAILED(hr) || !ob.pSample) {
            if (ob.pSample) ob.pSample->Release();
            return failed("ProcessOutput", FAILED(hr) ? hr : E_POINTER);
        }
        ComPtr<IMFSample> s;
        s.Attach(ob.pSample);
        LONGLONG time = 0;
        s->GetSampleTime(&time);
        const uint32_t t = uint32_t(std::clamp<LONGLONG>((time + 166666) / 333333, 0, LONGLONG(n) - 1));
        if (pasted[t]) { err = Format("picture %u came out twice", t); DropDecoder(); return false; }
        held.emplace_back(std::move(s), t);
        pasted[t] = true;
        ++got;
        more = true;
        return pasteHeld(kLag);
    };
    std::vector<uint8_t> scratch;
    int stuck = 0;
    while (got < n) {
        for (bool more = true; more && got < n;)
            if (!takeOutput(more)) return false;
        if (got >= n) break;
        if (next < n) {
            const auto& ext = items.extents[p.items[next]];
            size_t inBytes = next == 0 ? hvcc.annexB.size() : 0;
            // Each NAL unit's length field becomes a 4-byte start code: as many bytes, or one or two more.
            for (const Extent& x : ext) inBytes += x.size + x.size / std::max<size_t>(1, hvcc.lengthSize + 1) * 4 + 8;
            ComPtr<IMFMediaBuffer> input;
            if (FAILED(hr = g_mf.CreateMemoryBuffer(DWORD(inBytes), &input))) return failed("MFCreateMemoryBuffer", hr);
            BYTE* q = nullptr;
            if (FAILED(hr = input->Lock(&q, nullptr, nullptr))) return failed("Lock", hr);
            size_t at = 0;
            if (next == 0) {
                std::memcpy(q, hvcc.annexB.data(), hvcc.annexB.size());
                at = hvcc.annexB.size();
            }
            // The item's bytes (its extents joined), its NAL units each after a start code.
            const uint8_t* src = data + ext[0].at;
            size_t srcSize = ext[0].size;
            if (ext.size() > 1) {
                scratch.clear();
                for (const Extent& x : ext) scratch.insert(scratch.end(), data + x.at, data + x.at + x.size);
                src = scratch.data();
                srcSize = scratch.size();
            }
            bool bad = false;
            for (size_t o = 0; o < srcSize;) {
                if (srcSize - o < hvcc.lengthSize) { bad = true; break; }
                const size_t len = size_t(Be(src + o, hvcc.lengthSize));
                o += hvcc.lengthSize;
                if (len == 0 || len > srcSize - o || at + 4 + len > inBytes) { bad = true; break; }
                q[at] = 0;
                q[at + 1] = 0;
                q[at + 2] = 0;
                q[at + 3] = 1;
                std::memcpy(q + at + 4, src + o, len);
                at += 4 + len;
                o += len;
            }
            input->Unlock();
            if (bad) { err = Format("picture %u's NAL units run past its data", next); return false; }
            input->SetCurrentLength(DWORD(at));
            ComPtr<IMFSample> sample;
            if (FAILED(hr = g_mf.CreateSample(&sample)) || FAILED(hr = sample->AddBuffer(input.Get()))) return failed("MFCreateSample", hr);
            sample->SetSampleTime(LONGLONG(next) * 333333);
            sample->SetSampleDuration(333333);
            sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
            hr = e.mft->ProcessInput(0, sample.Get(), 0);
            if (hr == MF_E_NOTACCEPTING) {  // (outputs first; one held back given up, should the decoder want it)
                if (held.empty() && ++stuck > 1000) return failed("ProcessInput (not accepting)", hr);
                if (!pasteHeld(held.empty() ? 0 : held.size() - 1)) return false;
                continue;
            }
            stuck = 0;
            if (FAILED(hr)) return failed("ProcessInput", hr);
            ++next;
        } else if (!drained) {  // the pictures held back: drained out
            if (FAILED(hr = e.mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0))) return failed("MFT_MESSAGE_COMMAND_DRAIN", hr);
            drained = true;
        } else {
            err = Format("%u of %u pictures came out of the HEVC decoder", got, n);
            DropDecoder();
            return false;
        }
    }
    if (!pasteHeld(0)) return false;
    ID3D11UnorderedAccessView* noUav[2] = {};
    c->CSSetUnorderedAccessViews(0, 2, noUav, nullptr);
    const double tDecoded = NowMs();

    // The pixels, in bands a raw view reaches (2^29 bytes) of the turned image.
    const UINT band = std::max<UINT>(1, UINT(std::min<uint64_t>(oh, kViewBytes / pitch)));
    c->CSSetShader(e.rgba.Get(), nullptr, 0);
    c->CSSetConstantBuffers(0, 1, e.rgbaCb.GetAddressOf());
    ID3D11ShaderResourceView* srvs[2] = {e.srvY.Get(), e.srvUV.Get()};
    c->CSSetShaderResources(0, 2, srvs);
    bool passed = true;
    for (UINT top = 0; top < oh && passed; top += band) {
        const UINT rows = std::min(band, oh - top);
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
        const RgbaConstants cb{p.width, p.height, (p.width + 1) / 2, (p.height + 1) / 2, UINT(pitch), top, rows,
                               uint32_t(std::clamp(p.orientation, 1, 8)), k.yg, k.yb, k.ub, k.ug, k.vg, k.vr, 0, 0};
        if (!SetConstants(e.rgbaCb.Get(), cb, err)) {
            passed = false;
            break;
        }
        c->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
        c->Dispatch(((p.width + 1) / 2 + 31) / 32, ((p.height + 1) / 2 + 3) / 4, 1);
    }
    ID3D11UnorderedAccessView* noUav1 = nullptr;
    ID3D11ShaderResourceView* noSrv[2] = {};
    c->CSSetUnorderedAccessViews(0, 1, &noUav1, nullptr);
    c->CSSetShaderResources(0, 2, noSrv);
    if (!passed) return false;
    // Mapped once the pass is done (Map waits for it), and kept so while the image lives.
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(hr = c->Map(pixels.Get(), 0, D3D11_MAP_READ_WRITE, 0, &m)) || !m.pData) { err = HrText("Map", hr); return false; }
    e.planesUsed = NowMs();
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
    out.Shape(ow, oh, 3, PixelType::U8, 8);
    out.pixels.Adopt(static_cast<uint8_t*>(m.pData), bytes, std::move(keep));
    out.decoder = kDecoderName;
    if (LogEnabled()) {
        e.d.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem);
        Log("iGPU HEIC: %ux%u (%u pictures of %ux%u, %.1f MB) decoded and put together in %.1f ms, made into pixels in %.1f "
            "(%.1f in all%s); images hold %.0f MB of its buffers, %.0f MB of the GPU's memory in use",
            p.width, p.height, n, p.tileW, p.tileH, coded / 1048576.0, tDecoded - t0, NowMs() - tDecoded, NowMs() - t0,
            newPlanes ? ", new planes" : "", g_heldBytes.load() / 1048576.0, mem.CurrentUsage / 1048576.0);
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
            Log("iGPU HEIC: %s, %s, ready in %.1f ms", g_e.d.name.c_str(), g_e.mftName.c_str(), readyMs);
        } else {
            DropDecoder();
            g_e = Engine{};
        }
    }
    if (SUCCEEDED(co)) CoUninitialize();
    if (ok) {
        std::thread(PlanesTrimmer).detach();
        Settle(State::Ready, Format("%s, %s: ready in %.0f ms", g_e.d.name.c_str(), g_e.mftName.c_str(), readyMs));
    } else {
        Log("iGPU HEIC: unavailable (%s)", err.c_str());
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

bool Decode(const uint8_t* data, size_t size, const Picture& p, Image& out, std::string& err, int waitMs)
{
    if (g_state.load() != State::Ready) { err = "the iGPU's HEVC decoder is not ready"; return false; }
    if (waitMs == 0 && g_screen.load() > 0) { err = "the iGPU's HEVC decoder kept for the image on screen"; return false; }
    std::unique_lock lk(g_decodeM, std::defer_lock);
    const bool locked = waitMs < 0 ? (lk.lock(), true) : waitMs == 0 ? lk.try_lock() : lk.try_lock_for(std::chrono::milliseconds(waitMs));
    if (!locked) { err = "the iGPU's HEVC decoder busy with another file"; return false; }
    bool ok = false;
    try {
        ok = DecodeLocked(data, size, p, out, err);
    } catch (const std::exception& ex) {  // (std::bad_alloc)
        err = ex.what();
    }
    if (!ok) {
        ++g_failed;
        const bool lost = !g_e.mft;
        lk.unlock();
        Log("iGPU HEIC: not decoded (%s)%s", err.c_str(), lost ? ", the decoder made again" : "");
        if (lost) {
            if (++g_failedInRow >= 3) {
                Settle(State::Unavailable, "three decodes in a row failed (" + err + ")");
            } else {
                std::thread([] {
                    std::lock_guard relock(g_decodeM);
                    std::string e2;
                    if (!g_e.mft && !CreateDecoder(e2)) Log("iGPU HEIC: decoder not made again (%s)", e2.c_str());
                }).detach();
            }
        }
        return false;
    }
    RetireDecoderIfFull();  // (its pictures released: the pastes' views of them are gone)
    g_failedInRow = 0;
    ++g_decodes;
    return true;
}

Decoder ForScreen(std::string* reason)
{
    // DENEB_SCREEN_HEIC=gpu|cpu: that one always (for measuring them against each other).
    static const int forced = [] {
        wchar_t v[16] = {};
        if (!GetEnvironmentVariableW(L"DENEB_SCREEN_HEIC", v, 16)) return -1;
        return !_wcsicmp(v, L"gpu") ? 0 : !_wcsicmp(v, L"cpu") ? 1 : -1;
    }();
    t_screen = true;
    if (forced >= 0) {
        if (reason) *reason = "DENEB_SCREEN_HEIC";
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
        Log("iGPU HEIC: the image on screen to %s, %s (ms a MP in %s: GPU %s, CPU %s)", d == Decoder::Gpu ? "the GPU" : "the CPU",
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

} // namespace deneb::heifgpu
