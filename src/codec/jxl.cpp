// JPEG XL via libjxl (multi-threaded runner, original bit depth preserved), and animation playback with
// libjxl's coalesced (fully composited) frames. A large still image's last steps may go to the integrated GPU
// (codec/jxlgpu.h: a recompressed JPEG's IDCT and colour, a lossy image's XYB to sRGB).
#include "codec/anim.h"
#include "codec/codec.h"
#include "codec/jxlgpu.h"
#include "light.h"

#include <jxl/decode.h>
#include <jxl/deneb_hooks.h>
#include <jxl/thread_parallel_runner.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>  // malloc/free for the block cache
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

namespace deneb {

namespace {
// libjxl's memory for still images and thumbnails, recycled from one decode to the next. A 45 MP lossy
// image takes ~200 MB in a few hundred large blocks (render pipeline and filter buffers of every worker):
// fresh blocks cost page faults on every decode (a third of a thumbnail's DC render) and returning them
// ~20 ms, paid before the image is shown. Between decodes at most kKeepBetween stays kept (the most recently
// freed blocks), and everything goes back to the system after a quiet second, so neither the viewer nor
// the thumbnail host holds anything once the user stops moving between images.
class BlockCache {
public:
    static constexpr size_t kMinBlock = size_t(64) << 10;       // smaller blocks: the heap reuses them anyway
    static constexpr size_t kMaxKept = size_t(384) << 20;       // a 100 MP thumbnail allocates ~380 MB in all
    static constexpr size_t kKeepBetween = size_t(256) << 20;   // a 45 MP one ~200 MB

    JxlMemoryManager manager{this, Alloc, Free};

    // Before a decode: frees the blocks kept longest until no more than kKeepBetween is kept.
    void BeginDecode()
    {
        std::vector<Header*> stale;
        {
            std::lock_guard lk(mu_);
            ++generation_;
            if (keptBytes_ > kKeepBetween) {
                // Both reserves may throw (bad_alloc, caught by the thumbnail callers) before anything changes.
                std::vector<std::multimap<size_t, Kept>::iterator> byAge;
                byAge.reserve(kept_.size());
                stale.reserve(kept_.size());
                for (auto it = kept_.begin(); it != kept_.end(); ++it) byAge.push_back(it);
                std::stable_sort(byAge.begin(), byAge.end(),
                    [](const auto& a, const auto& b) { return a->second.generation < b->second.generation; });
                for (auto it : byAge) {
                    if (keptBytes_ <= kKeepBetween) break;
                    stale.push_back(it->second.block);
                    keptBytes_ -= it->first;
                    kept_.erase(it);
                }
            }
        }
        for (Header* h : stale) std::free(h);
    }

    // After a decode: frees the kept blocks unless another decode starts within a second.
    void ScheduleTrim()
    {
        std::lock_guard lk(mu_);
        if (!timer_) timer_ = CreateThreadpoolTimer(TrimCallback, this, nullptr);
        if (!timer_) return;
        FILETIME due;
        const LONGLONG relative = -10'000'000LL;  // 1 s, in 100 ns units (negative: relative)
        due.dwLowDateTime = DWORD(relative);
        due.dwHighDateTime = DWORD(uint64_t(relative) >> 32);
        SetThreadpoolTimer(timer_, &due, 0, 200);
    }

private:
    struct alignas(16) Header { size_t capacity; };  // keeps malloc's 16-byte alignment for libjxl
    struct Kept {
        Header* block;
        uint32_t generation;  // decode during which it was freed
    };

    // Called by libjxl (also from JxlDecoderDestroy in a destructor): nothing may throw out of them.
    static void* Alloc(void* opaque, size_t size) noexcept
    {
        auto& c = *static_cast<BlockCache*>(opaque);
        if (size >= kMinBlock) {
            std::lock_guard lk(c.mu_);
            // Best fit, at most a quarter larger than asked.
            auto it = c.kept_.lower_bound(size);
            if (it != c.kept_.end() && it->first <= size + size / 4) {
                Header* h = it->second.block;
                c.keptBytes_ -= it->first;
                c.kept_.erase(it);
                return h + 1;
            }
        }
        auto* h = static_cast<Header*>(std::malloc(sizeof(Header) + size));
        if (!h) return nullptr;
        h->capacity = size;
        return h + 1;
    }
    static void Free(void* opaque, void* p) noexcept
    {
        if (!p) return;
        auto& c = *static_cast<BlockCache*>(opaque);
        Header* h = static_cast<Header*>(p) - 1;
        if (h->capacity >= kMinBlock) {
            std::lock_guard lk(c.mu_);
            if (c.keptBytes_ + h->capacity <= kMaxKept) {
                try {
                    c.kept_.emplace(h->capacity, Kept{h, c.generation_});  // allocates a map node
                    c.keptBytes_ += h->capacity;
                    return;
                } catch (...) {
                    // out of memory: free the block instead of keeping it
                }
            }
        }
        std::free(h);
    }
    static void CALLBACK TrimCallback(PTP_CALLBACK_INSTANCE, void* opaque, PTP_TIMER)
    {
        auto& c = *static_cast<BlockCache*>(opaque);
        std::multimap<size_t, Kept> kept;
        {
            std::lock_guard lk(c.mu_);
            kept.swap(c.kept_);
            c.keptBytes_ = 0;
        }
        for (auto& [capacity, k] : kept) std::free(k.block);
    }

    std::mutex mu_;
    std::multimap<size_t, Kept> kept_;  // capacity -> free block
    size_t keptBytes_ = 0;
    uint32_t generation_ = 0;
    PTP_TIMER timer_ = nullptr;
};
// Never destroyed: the trim timer may still fire while the process exits.
BlockCache& JxlMemory()
{
    static BlockCache* cache = new BlockCache;
    return *cache;
}

// A decoder on the recycled memory and a thread runner for one still image or thumbnail. On exit both are
// freed (libjxl's blocks go back into the cache) and the idle trim is re-armed.
struct RecycledDecoder {
    JxlDecoder* dec = nullptr;
    void* runner = nullptr;
    std::atomic<bool> noMemory{false};  // the system had no more to give (libjxl says JXL_DEC_ERROR, as of a broken file)
    RecycledDecoder()
    {
        JxlMemory().BeginDecode();
        const JxlMemoryManager manager{this,
            [](void* self, size_t size) {
                void* p = JxlMemory().manager.alloc(JxlMemory().manager.opaque, size);
                if (!p) static_cast<RecycledDecoder*>(self)->noMemory = true;
                return p;
            },
            [](void*, void* p) { JxlMemory().manager.free(JxlMemory().manager.opaque, p); }};
        dec = JxlDecoderCreate(&manager);
        runner = JxlThreadParallelRunnerCreate(nullptr, MaxThreads());
    }
    ~RecycledDecoder()
    {
        JxlDecoderDestroy(dec);
        JxlThreadParallelRunnerDestroy(runner);
        JxlMemory().ScheduleTrim();
    }
    // Why a decode stopped.
    const char* Error() const { return noMemory ? "not enough memory for its pixels" : "JPEG XL: corrupt or truncated file"; }
    RecycledDecoder(const RecycledDecoder&) = delete;
    RecycledDecoder& operator=(const RecycledDecoder&) = delete;
};
}

uint64_t JxlWholeBytes(const uint8_t* head, size_t size)
{
    const JxlSignature sig = JxlSignatureCheck(head, size);
    if (sig != JXL_SIG_CODESTREAM && sig != JXL_SIG_CONTAINER) return 0;
    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    if (!dec) return 0;
    struct Guard { JxlDecoder* d; ~Guard() { JxlDecoderDestroy(d); } } guard{dec};
    JxlBasicInfo info{};
    if (JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO) != JXL_DEC_SUCCESS || JxlDecoderSetInput(dec, head, size) != JXL_DEC_SUCCESS ||
        JxlDecoderProcessInput(dec) != JXL_DEC_BASIC_INFO || JxlDecoderGetBasicInfo(dec, &info) != JXL_DEC_SUCCESS) return 0;
    const uint32_t ch = info.num_color_channels + (info.alpha_bits > 0 ? 1 : 0);  // (as DecodeJxl stores them)
    return uint64_t(info.xsize) * info.ysize * (ch == 3 ? 4 : ch) * (info.exponent_bits_per_sample > 0 ? 4 : info.bits_per_sample <= 8 ? 1 : 2);
}

void JxlSourceMeta(const uint8_t* data, size_t size, SourceMeta& meta)
{
    // The ICC profile of the pixels libjxl outputs (TARGET_DATA, as DecodeJxl takes them: for a lossy XYB file
    // not necessarily the original space), from the header alone; the EXIF from its box.
    if (meta.wantExif) JxlExif(data, size, meta.exif);
    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    if (!dec) return;
    struct Guard { JxlDecoder* d; ~Guard() { JxlDecoderDestroy(d); } } guard{dec};
    if (JxlDecoderSubscribeEvents(dec, JXL_DEC_COLOR_ENCODING) != JXL_DEC_SUCCESS) return;
    JxlDecoderSetInput(dec, data, size);
    JxlDecoderCloseInput(dec);
    if (JxlDecoderProcessInput(dec) != JXL_DEC_COLOR_ENCODING) return;  // the only event subscribed to
    size_t n = 0;
    if (JxlDecoderGetICCProfileSize(dec, JXL_COLOR_PROFILE_TARGET_DATA, &n) != JXL_DEC_SUCCESS || !n) return;
    meta.icc.Resize(n);
    if (JxlDecoderGetColorAsICCProfile(dec, JXL_COLOR_PROFILE_TARGET_DATA, meta.icc.data(), n) != JXL_DEC_SUCCESS) meta.icc.Clear();
}

void JxlLightTags(const uint8_t* data, size_t size, LightTags& tags)
{
    // The intensity target, and primaries given as numbers, from the header alone.
    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    if (!dec) return;
    struct Guard { JxlDecoder* d; ~Guard() { JxlDecoderDestroy(d); } } guard{dec};
    if (JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING) != JXL_DEC_SUCCESS) return;
    JxlDecoderSetInput(dec, data, size);
    JxlDecoderCloseInput(dec);
    JxlBasicInfo info{};
    if (JxlDecoderProcessInput(dec) != JXL_DEC_BASIC_INFO || JxlDecoderGetBasicInfo(dec, &info) != JXL_DEC_SUCCESS) return;
    tags.intensityTarget = info.intensity_target;
    JxlColorEncoding ce{};
    if (JxlDecoderProcessInput(dec) != JXL_DEC_COLOR_ENCODING ||
        JxlDecoderGetColorAsEncodedProfile(dec, JXL_COLOR_PROFILE_TARGET_DATA, &ce) != JXL_DEC_SUCCESS ||
        ce.color_space != JXL_COLOR_SPACE_RGB || ce.primaries != JXL_PRIMARIES_CUSTOM)
        return;
    tags.ownXy = true;
    const double xy[8] = {ce.primaries_red_xy[0], ce.primaries_red_xy[1], ce.primaries_green_xy[0], ce.primaries_green_xy[1],
                          ce.primaries_blue_xy[0], ce.primaries_blue_xy[1], ce.white_point_xy[0], ce.white_point_xy[1]};
    for (int i = 0; i < 8; ++i) tags.xy[i] = float(xy[i]);
}

namespace {
// The contents of the first box of the given type (a brob box holding one Brotli-compressed is read too). A bare
// codestream has no boxes. Only box events are asked for: no pixels are decoded.
bool JxlBox(const uint8_t* data, size_t size, const char type4[4], std::vector<uint8_t>& box)
{
    static const uint8_t kContainer[12] = {0, 0, 0, 12, 'J', 'X', 'L', ' ', 0x0D, 0x0A, 0x87, 0x0A};
    if (size < 12 || std::memcmp(data, kContainer, 12)) return false;
    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    if (!dec) return false;
    struct Guard { JxlDecoder* d; ~Guard() { JxlDecoderDestroy(d); } } guard{dec};
    if (JxlDecoderSubscribeEvents(dec, JXL_DEC_BOX) != JXL_DEC_SUCCESS) return false;
    JxlDecoderSetDecompressBoxes(dec, JXL_TRUE);  // without Brotli, an uncompressed box is still read
    JxlDecoderSetInput(dec, data, size);
    JxlDecoderCloseInput(dec);
    bool inBox = false;
    const auto finish = [&] {  // the box being read has ended
        if (!inBox) return false;
        inBox = false;
        box.resize(box.size() - JxlDecoderReleaseBoxBuffer(dec));
        return true;
    };
    for (;;) {
        const JxlDecoderStatus st = JxlDecoderProcessInput(dec);
        if (st == JXL_DEC_BOX) {
            if (finish()) return true;
            JxlBoxType type{};
            if (JxlDecoderGetBoxType(dec, type, JXL_TRUE) != JXL_DEC_SUCCESS) return false;
            if (!std::memcmp(type, type4, 4)) {
                box.assign(64 << 10, 0);
                inBox = true;
                if (JxlDecoderSetBoxBuffer(dec, box.data(), box.size()) != JXL_DEC_SUCCESS) return false;
            }
        } else if (st == JXL_DEC_BOX_NEED_MORE_OUTPUT) {
            const size_t filled = box.size() - JxlDecoderReleaseBoxBuffer(dec);
            if (box.size() >= (64u << 20)) return false;
            box.resize(box.size() * 2);
            if (JxlDecoderSetBoxBuffer(dec, box.data() + filled, box.size() - filled) != JXL_DEC_SUCCESS) return false;
        } else {
            return st == JXL_DEC_SUCCESS && finish();  // the end of the file (the box may have been the last)
        }
    }
}
} // namespace

bool JxlExif(const uint8_t* data, size_t size, Buffer& exif)
{
    // The Exif box: a 4-byte offset, then the TIFF structure.
    std::vector<uint8_t> box;
    return JxlBox(data, size, "Exif", box) && TakeExif(box.data(), box.size(), exif);
}

bool JxlXmp(const uint8_t* data, size_t size, std::string& xmp)
{
    std::vector<uint8_t> box;
    if (!JxlBox(data, size, "xml ", box) || box.empty()) return false;
    xmp.assign(reinterpret_cast<const char*>(box.data()), box.size());
    return true;
}

namespace {
// Colour of the pixels libjxl will output (for lossy XYB files not necessarily the original space), at
// JXL_DEC_COLOR_ENCODING. ICC-only files have no encoded profile and stay unspecified (shown as stored).
void ReadColorEncoding(JxlDecoder* dec, const JxlBasicInfo& info, ColorInfo& color)
{
    JxlColorEncoding ce{};
    if (JxlDecoderGetColorAsEncodedProfile(dec, JXL_COLOR_PROFILE_TARGET_DATA, &ce) != JXL_DEC_SUCCESS ||
        ce.color_space == JXL_COLOR_SPACE_XYB || ce.color_space == JXL_COLOR_SPACE_UNKNOWN)
        return;
    // JxlPrimaries / JxlTransferFunction use CICP numbers; P3 with a D65 white is Display P3.
    if (ce.color_space == JXL_COLOR_SPACE_GRAY) color.primaries = ColorInfo::kBT709;
    else if (ce.primaries == JXL_PRIMARIES_SRGB || ce.primaries == JXL_PRIMARIES_2100) color.primaries = uint8_t(ce.primaries);
    else if (ce.primaries == JXL_PRIMARIES_P3)
        color.primaries = ce.white_point == JXL_WHITE_POINT_DCI ? ColorInfo::kDciP3 : ColorInfo::kDisplayP3;
    if (ce.transfer_function != JXL_TRANSFER_FUNCTION_GAMMA && uint32_t(ce.transfer_function) <= 255)
        color.transfer = uint8_t(ce.transfer_function);
    else if (ce.transfer_function == JXL_TRANSFER_FUNCTION_GAMMA && std::fabs(ce.gamma - 1.0 / 2.2) < 0.01)
        color.transfer = 4;  // gamma 2.2
    color.matrix = 0;        // RGB
    if (info.intensity_target > 0 && color.IsHdr()) color.peakNits = info.intensity_target;
}

// ---- the picture at 1/8 of a large image, shown while the rest is decoded

// The sRGB curve at 65536 steps of linear light: the 1/8 picture needs no more (a step at black is 0.05 of an 8-bit code).
const std::vector<float>& SrgbCurve()
{
    static const std::vector<float> curve = [] {
        std::vector<float> t(65536);
        for (size_t i = 0; i < t.size(); ++i) {
            const double v = double(i) / 65535.0;
            t[i] = float(v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055);
        }
        return t;
    }();
    return curve;
}

// A frame's DC (the mean of each 8 x 8 block) as pixels of the type and the colours the whole image will have.
template <typename T>
void DcToPixels(const jxl::DenebDcFrame& f, Image& out)
{
    const float top = float((uint32_t(1) << out.bitDepth) - 1);
    const auto unit = [](float v) { return v > 0.0f ? std::min(v, 1.0f) : 0.0f; };  // (a NaN too gives 0)
    const auto code = [&](float v) { return T(unit(v) * top + 0.5f); };
    const float* curve = f.transform == jxl::DenebDcFrame::kXYB ? SrgbCurve().data() : nullptr;
    const float* m = f.opsin.inverse_matrix;  // (each entry four times)
    const float* cb = f.opsin.biases_cbrt;
    const float* bias = f.opsin.biases;
    const uint32_t ch = out.channels;
    ParallelRange(out.height, 32, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const float* p[3];
            for (int c = 0; c < 3; ++c) p[c] = f.plane[c] + (y >> f.vshift[c]) * f.stride;
            T* o = reinterpret_cast<T*>(out.Row(uint32_t(y)));
            for (uint32_t x = 0; x < out.width; ++x, o += ch) {
                float v[3];
                for (int c = 0; c < 3; ++c) v[c] = p[c][x >> f.hshift[c]] * f.mul[c];
                float rgb[3];
                if (curve) {  // XYB (render_pipeline/stage_xyb.cc)
                    const float g[3] = {v[1] + v[0] - cb[0], v[1] - v[0] - cb[1], v[2] - cb[2]};
                    float l[3];
                    for (int c = 0; c < 3; ++c) l[c] = g[c] * g[c] * g[c] + bias[c];
                    for (int c = 0; c < 3; ++c) {
                        const float lin = m[c * 12] * l[0] + m[c * 12 + 4] * l[1] + m[c * 12 + 8] * l[2];
                        rgb[c] = curve[size_t(unit(lin) * 65535.0f + 0.5f)];
                    }
                } else if (f.transform == jxl::DenebDcFrame::kYCbCr) {  // (stage_ycbcr.cc)
                    const float luma = v[1] + 128.0f / 255;
                    rgb[0] = luma + 1.402f * v[2];
                    rgb[1] = luma - 0.114f * 1.772f / 0.587f * v[0] - 0.299f * 1.402f / 0.587f * v[2];
                    rgb[2] = luma + 1.772f * v[0];
                } else {
                    for (int c = 0; c < 3; ++c) rgb[c] = v[c];
                }
                o[0] = code(rgb[0]);
                if (ch < 3) continue;
                o[1] = code(rgb[1]);
                o[2] = code(rgb[2]);
                o[3] = T(top);
            }
        }
    });
}

// Gives the caller of a decode (DecodeOptions::preview) the 1/8 picture of a large image as soon as libjxl has it, once,
// however many times the file is decoded (again without the GPU).
struct DcPreview {
    const std::function<void(const ImagePtr&)>* give = nullptr;  // null once given
    JxlBasicInfo info{};
    ColorInfo color;
    jxl::DenebDcHooks hooks;

    // The smallest image worth it: one that takes about a quarter of a second and up (on 12 threads of an i5-10400 100 MP
    // take 0.42 s and their 1/8 picture is there after 0.06).
    static uint64_t MinPixels() { return std::clamp<uint64_t>(5'000'000ull * MaxThreads(), 20'000'000, 60'000'000); }

    // At the colour encoding event (info and out as DecodeJxlWith has them by then): the hook set when the image is one.
    void Arm(const JxlBasicInfo& i, const Image& out)
    {
        if (!give || i.have_animation || i.num_extra_channels || out.type == PixelType::F32 || i.bits_per_sample > 16 ||
            uint64_t(i.xsize) * i.ysize < MinPixels())
            return;
        info = i;
        color = out.color;
        hooks.user = this;
        hooks.dc = [](void* user, const jxl::DenebDcFrame& f) { static_cast<DcPreview*>(user)->Show(f); };
        jxl::g_deneb_dc_hooks = &hooks;
    }
    static void Disarm() { jxl::g_deneb_dc_hooks = nullptr; }

    void Show(const jxl::DenebDcFrame& f)
    {
        if (!give) return;
        const auto to = give;
        give = nullptr;
        try {  // (called from inside libjxl)
            const double t0 = NowMs();
            const bool turned = f.orientation >= 5;
            auto pv = std::make_shared<Image>();
            const bool deep = info.bits_per_sample > 8;
            pv->Allocate(uint32_t((f.width + 7) / 8), uint32_t((f.height + 7) / 8), info.num_color_channels, deep ? PixelType::U16 : PixelType::U8,
                         info.bits_per_sample);
            if (deep) DcToPixels<uint16_t>(f, *pv);
            else DcToPixels<uint8_t>(f, *pv);
            if (f.orientation > 1 && f.orientation <= 8) ApplyOrientation(*pv, f.orientation);
            pv->scale = 8;
            pv->fullWidth = uint32_t(turned ? f.height : f.width);
            pv->fullHeight = uint32_t(turned ? f.width : f.height);
            pv->color = color;
            pv->format = "JPEG XL";
            pv->decoder = "libjxl (DC preview)";
            pv->details = info.uses_original_profile ? "lossless" : "lossy";
            pv->decodeMs = NowMs() - t0;
            ComputeStats(*pv);
            (*to)(pv);
        } catch (...) {
            Log("JPEG XL: no 1/8 picture (not enough memory)");
        }
    }
};

// One still image (the first frame), with the GPU's hybrid when gpu is given and active: then a recompressed JPEG's
// coefficients, or a lossy image's planes, go to the GPU when it takes them.
bool DecodeJxlWith(const uint8_t* data, size_t size, Image& out, std::string& err, jxlgpu::Hybrid* gpu, DcPreview* preview = nullptr)
{
    struct Unhook { ~Unhook() { DcPreview::Disarm(); } } unhook;
    RecycledDecoder decoder;
    JxlDecoder* dec = decoder.dec;
    void* runner = decoder.runner;
    const bool hybrid = gpu && gpu->Active();
    const int events = JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FULL_IMAGE | (hybrid ? JXL_DEC_JPEG_RECONSTRUCTION : 0);
    if (!dec || !runner || JxlDecoderSubscribeEvents(dec, events) != JXL_DEC_SUCCESS ||
        JxlDecoderSetParallelRunner(dec, JxlThreadParallelRunner, runner) != JXL_DEC_SUCCESS) {
        err = "JPEG XL: decoder setup failed";
        return false;
    }
    JxlDecoderSetInput(dec, data, size);
    JxlDecoderCloseInput(dec);
    JxlBasicInfo info{};
    JxlPixelFormat fmt{};
    bool haveImage = false;
    for (;;) {
        JxlDecoderStatus st = JxlDecoderProcessInput(dec);
        if (st == JXL_DEC_ERROR || st == JXL_DEC_NEED_MORE_INPUT) { err = decoder.Error(); return false; }
        if (st == JXL_DEC_BASIC_INFO) {
            JxlDecoderGetBasicInfo(dec, &info);
            const bool alpha = info.alpha_bits > 0;
            const uint32_t srcCh = info.num_color_channels + (alpha ? 1 : 0);
            const bool isFloat = info.exponent_bits_per_sample > 0;
            const PixelType type = isFloat ? PixelType::F32 : info.bits_per_sample <= 8 ? PixelType::U8 : PixelType::U16;
            out.Allocate(info.xsize, info.ysize, srcCh, type, isFloat ? 32 : info.bits_per_sample);
            fmt.num_channels = out.channels;
            fmt.data_type = isFloat ? JXL_TYPE_FLOAT : type == PixelType::U8 ? JXL_TYPE_UINT8 : JXL_TYPE_UINT16;
            fmt.endianness = JXL_NATIVE_ENDIAN;
            fmt.align = 0;
        } else if (st == JXL_DEC_COLOR_ENCODING) {
            ReadColorEncoding(dec, info, out.color);
            if (preview) preview->Arm(info, out);
        } else if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            size_t need = 0;
            if (JxlDecoderImageOutBufferSize(dec, &fmt, &need) != JXL_DEC_SUCCESS || need != out.TotalBytes()) {
                err = "JPEG XL: unexpected buffer size";
                return false;
            }
            JxlDecoderSetImageOutBuffer(dec, &fmt, out.pixels.data(), out.TotalBytes());
            if (fmt.data_type != JXL_TYPE_FLOAT) {
                JxlBitDepth bd{JXL_BIT_DEPTH_FROM_CODESTREAM, 0, 0};
                JxlDecoderSetImageOutBitDepth(dec, &bd);
            }
        } else if (st == JXL_DEC_JPEG_RECONSTRUCTION) {
            // A recompressed JPEG: its coefficients to the GPU when it takes them (no JPEG is written), else no buffer
            // and libjxl decodes the pixels.
            size_t n = 0;
            if (uint8_t* sink = gpu->JpegSink(n)) JxlDecoderSetJPEGBuffer(dec, sink, n);
        } else if (st == JXL_DEC_FULL_IMAGE) {
            haveImage = true;
            break;  // first frame is enough
        } else if (st == JXL_DEC_SUCCESS) {
            break;
        }
    }
    if (!haveImage) { err = "JPEG XL: no image"; return false; }
    if (info.num_color_channels == 3 && info.alpha_bits == 0) {
        // libjxl filled the 4th channel with opaque alpha already when asked for 4 channels.
    }
    if (hybrid && !gpu->Finish(out, err)) return false;
    // Float linear BT.709 samples well past SDR white (2.0: past what a lossy file's overshoot of 1.0 reaches) are scRGB,
    // as Special K's HDR captures store them: 1.0 = 80 cd/m², the same picture as the scene's JPEG XR, PQ PNG and
    // AVIF. (Their intensity target is the encoder's default, 255, which says nothing of the scale.) A float image
    // within SDR white keeps 1.0 = white, drawn through its profile as before.
    if (out.type == PixelType::F32 && out.color.IsLinear() && out.color.primaries == ColorInfo::kBT709 && !info.have_animation &&
        AnyColorAtLeast(out, 2.0)) {
        out.color.linearNits = ColorInfo::kScRgbNits;
        out.color.peakNits = 0;
    }
    out.format = "JPEG XL";
    if (out.decoder != jxlgpu::kDecoderName) out.decoder = "libjxl";
    out.details = info.uses_original_profile ? "lossless" : "lossy";  // (in its own colours, or XYB)
    if (info.have_animation) {
        out.animated = true;  // the frame count is not in the header: known once playback reaches the end
        out.details += ", animated";
    }
    return true;
}

// From the header alone: a still 8-bit colour image without alpha of jxlgpu::kMinPixels to MaxPixels(): one whose last
// steps the GPU may take. Not one to be turned or flipped: libjxl does that as it writes the pixels, while the GPU's
// would have to be turned after (a 100 MP recompressed JPEG 866 ms against 411, i5-10400 with UHD 630). A lossy one (XYB) only on few CPU
// threads, unless always is set; a recompressed JPEG keeps its own colours, as a lossless image does (which libjxl
// then decodes alone: nothing is handed out for it).
bool IgpuCandidate(const uint8_t* data, size_t size, bool always, uint32_t& w, uint32_t& h)
{
    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    if (!dec) return false;
    struct Guard { JxlDecoder* d; ~Guard() { JxlDecoderDestroy(d); } } guard{dec};
    if (JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO) != JXL_DEC_SUCCESS ||
        JxlDecoderSetKeepOrientation(dec, JXL_TRUE) != JXL_DEC_SUCCESS)
        return false;
    JxlDecoderSetInput(dec, data, size);
    JxlDecoderCloseInput(dec);
    JxlBasicInfo info{};
    if (JxlDecoderProcessInput(dec) != JXL_DEC_BASIC_INFO || JxlDecoderGetBasicInfo(dec, &info) != JXL_DEC_SUCCESS) return false;
    w = info.xsize;
    h = info.ysize;
    const uint64_t px = uint64_t(w) * h;
    if (info.orientation != JXL_ORIENT_IDENTITY) return false;
    if (!info.uses_original_profile && !always && MaxThreads() > jxlgpu::kLossyThreads) return false;
    return info.num_color_channels == 3 && info.alpha_bits == 0 && info.bits_per_sample <= 8 &&
           info.exponent_bits_per_sample == 0 && !info.have_animation && px >= jxlgpu::kMinPixels && px <= jxlgpu::MaxPixels();
}
} // namespace

bool DecodeJxl(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    return DecodeJxlWith(data, size, out, err, nullptr);
}

bool DecodeJxlSamples(const uint8_t* data, size_t size, uint32_t w, uint32_t h, uint32_t channels, uint32_t bytesPerSample,
                      bool isFloat, uint8_t* out, size_t rowBytes, bool threads, std::string& err)
{
    // The colour channels as the main image (no colour conversion asked for: the stored values), every extra
    // channel (alpha or another band) in a buffer of its own; then interleaved as the TIFF holds them.
    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    void* runner = threads ? JxlThreadParallelRunnerCreate(nullptr, MaxThreads()) : nullptr;
    struct Guard {
        JxlDecoder* d;
        void* r;
        ~Guard() { JxlDecoderDestroy(d); if (r) JxlThreadParallelRunnerDestroy(r); }
    } guard{dec, runner};
    if (!dec || (threads && !runner) || JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
        JxlDecoderSetKeepOrientation(dec, JXL_TRUE) != JXL_DEC_SUCCESS ||
        (runner && JxlDecoderSetParallelRunner(dec, JxlThreadParallelRunner, runner) != JXL_DEC_SUCCESS)) {
        err = "JPEG XL: decoder setup failed";
        return false;
    }
    if (bytesPerSample != 1 && bytesPerSample != 2 && bytesPerSample != 4) { err = "JPEG XL: unsupported sample size"; return false; }
    JxlPixelFormat fmt{};
    fmt.data_type = bytesPerSample == 1 ? JXL_TYPE_UINT8 : bytesPerSample == 2 ? (isFloat ? JXL_TYPE_FLOAT16 : JXL_TYPE_UINT16) : JXL_TYPE_FLOAT;
    fmt.endianness = JXL_NATIVE_ENDIAN;
    JxlPixelFormat one = fmt;
    one.num_channels = 1;
    JxlDecoderSetInput(dec, data, size);
    JxlDecoderCloseInput(dec);
    JxlBasicInfo info{};
    std::vector<uint8_t> colour;
    std::vector<std::vector<uint8_t>> extra;
    for (;;) {
        const JxlDecoderStatus st = JxlDecoderProcessInput(dec);
        if (st == JXL_DEC_ERROR || st == JXL_DEC_NEED_MORE_INPUT) { err = "JPEG XL: corrupt or truncated strip/tile"; return false; }
        if (st == JXL_DEC_BASIC_INFO) {
            JxlDecoderGetBasicInfo(dec, &info);
            if (info.xsize > w || info.ysize > h || !info.xsize || !info.ysize) { err = "JPEG XL: strip/tile of another size"; return false; }
            fmt.num_channels = info.num_color_channels;
            const size_t px = size_t(info.xsize) * info.ysize * bytesPerSample;
            colour.resize(px * fmt.num_channels);
            extra.assign(std::min<uint32_t>(info.num_extra_channels, channels > fmt.num_channels ? channels - fmt.num_channels : 0), {});
            for (auto& e : extra) e.resize(px);
        } else if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            if (JxlDecoderSetImageOutBuffer(dec, &fmt, colour.data(), colour.size()) != JXL_DEC_SUCCESS) { err = "JPEG XL: unexpected buffer size"; return false; }
            for (size_t i = 0; i < extra.size(); ++i)
                if (JxlDecoderSetExtraChannelBuffer(dec, &one, extra[i].data(), extra[i].size(), uint32_t(i)) != JXL_DEC_SUCCESS) {
                    err = "JPEG XL: unexpected extra channel";
                    return false;
                }
            if (!isFloat) {
                JxlBitDepth bd{JXL_BIT_DEPTH_FROM_CODESTREAM, 0, 0};
                JxlDecoderSetImageOutBitDepth(dec, &bd);
            }
        } else if (st == JXL_DEC_FULL_IMAGE) {
            break;
        } else if (st == JXL_DEC_SUCCESS) {
            err = "JPEG XL: no image";
            return false;
        }
    }
    const uint32_t nc = fmt.num_channels, b = bytesPerSample;
    for (uint32_t y = 0; y < info.ysize; ++y) {
        uint8_t* row = out + size_t(y) * rowBytes;
        const uint8_t* m = colour.data() + size_t(y) * info.xsize * nc * b;
        for (uint32_t x = 0; x < info.xsize; ++x) {
            uint8_t* px = row + size_t(x) * channels * b;
            std::memcpy(px, m + size_t(x) * nc * b, size_t(std::min(nc, channels)) * b);
            for (size_t i = 0; i < extra.size(); ++i)
                std::memcpy(px + (nc + i) * b, extra[i].data() + (size_t(y) * info.xsize + x) * b, b);
        }
    }
    return true;
}

bool DecodeJxl(const uint8_t* data, size_t size, Image& out, std::string& err, const DecodeOptions& opt)
{
    DcPreview preview;
    preview.give = opt.preview && *opt.preview ? opt.preview : nullptr;
    if (opt.igpu && opt.jxlPath != CpuGpu::ForceCpu && opt.jxlPath != CpuGpu::ForceGpu) {
        if (opt.jxlPath == CpuGpu::ForceIgpu && jxlgpu::GetState() != jxlgpu::State::Ready) {
            jxlgpu::StartInit();
            jxlgpu::WaitReady(30000);
        }
        uint32_t w = 0, h = 0;
        if (jxlgpu::GetState() == jxlgpu::State::Ready && IgpuCandidate(data, size, opt.jxlPath == CpuGpu::ForceIgpu, w, h)) {
            std::string why;
            {
                // The image on screen waits a moment for a neighbour's decode on the GPU; a neighbour does not wait.
                jxlgpu::Hybrid gpu(w, h, opt.jxlPath == CpuGpu::ForceIgpu ? -1 : opt.gpuWait ? 100 : 0);
                std::string e;
                if (DecodeJxlWith(data, size, out, e, &gpu, &preview)) return true;
                if (!gpu.Engaged()) {  // libjxl's own failure: the file's
                    err = e;
                    return false;
                }
                why = gpu.Why().empty() ? e : gpu.Why();
            }  // (the decoder destroyed first, then the GPU let go)
            Log("JPEG XL: the iGPU's part failed (%s), decoded again by libjxl alone", why.c_str());
            if (!DecodeJxlWith(data, size, out, err, nullptr, &preview)) return false;
            out.decoderWhy = "the iGPU's part failed (" + why + "), libjxl decoded it alone";
            return true;
        }
    }
    return DecodeJxlWith(data, size, out, err, nullptr, &preview);
}

namespace {
class JxlAnimation final : public AnimDecoder {
public:
    ~JxlAnimation() override
    {
        if (dec_) JxlDecoderDestroy(dec_);
        if (runner_) JxlThreadParallelRunnerDestroy(runner_);
    }

    bool Open(const uint8_t* data, size_t size, unsigned threads, std::string& err)
    {
        data_ = data;
        size_ = size;
        dec_ = JxlDecoderCreate(nullptr);
        runner_ = JxlThreadParallelRunnerCreate(nullptr, threads);
        if (!dec_ || !runner_ || JxlDecoderSubscribeEvents(dec_, JXL_DEC_BASIC_INFO | JXL_DEC_FRAME | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
            JxlDecoderSetParallelRunner(dec_, JxlThreadParallelRunner, runner_) != JXL_DEC_SUCCESS) {
            err = "JPEG XL: decoder setup failed";
            return false;
        }
        JxlDecoderSetInput(dec_, data, size);
        JxlDecoderCloseInput(dec_);
        JxlBasicInfo info{};
        for (;;) {
            const JxlDecoderStatus st = JxlDecoderProcessInput(dec_);
            if (st == JXL_DEC_BASIC_INFO) break;
            if (st == JXL_DEC_ERROR || st == JXL_DEC_NEED_MORE_INPUT || st == JXL_DEC_SUCCESS) { err = "JPEG XL: corrupt or truncated file"; return false; }
        }
        JxlDecoderGetBasicInfo(dec_, &info);
        if (!info.have_animation) { err = "JPEG XL: not animated"; return false; }
        // Same layout as the still path.
        const bool isFloat = info.exponent_bits_per_sample > 0;
        width = info.xsize;
        height = info.ysize;
        srcChannels = info.num_color_channels + (info.alpha_bits > 0 ? 1 : 0);
        type = isFloat ? PixelType::F32 : info.bits_per_sample <= 8 ? PixelType::U8 : PixelType::U16;
        bitDepth = isFloat ? 32 : info.bits_per_sample;
        loops = info.animation.num_loops;
        msPerTick_ = info.animation.tps_numerator ? 1000.0 * info.animation.tps_denominator / info.animation.tps_numerator : 0;
        fmt_.num_channels = srcChannels == 3 ? 4 : srcChannels;
        fmt_.data_type = isFloat ? JXL_TYPE_FLOAT : type == PixelType::U8 ? JXL_TYPE_UINT8 : JXL_TYPE_UINT16;
        fmt_.endianness = JXL_NATIVE_ENDIAN;
        fmt_.align = 0;
        return true;
    }

    bool Next(Image& out, double& delayMs, std::string& err) override
    {
        Prepare(out);
        uint32_t ticks = 0;
        for (;;) {
            const JxlDecoderStatus st = JxlDecoderProcessInput(dec_);
            if (st == JXL_DEC_ERROR || st == JXL_DEC_NEED_MORE_INPUT) { err = "JPEG XL: corrupt or truncated frame"; return false; }
            if (st == JXL_DEC_SUCCESS) return false;  // end of the animation
            if (st == JXL_DEC_FRAME) {
                JxlFrameHeader fh{};
                if (JxlDecoderGetFrameHeader(dec_, &fh) == JXL_DEC_SUCCESS) ticks = fh.duration;
            } else if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
                size_t need = 0;
                if (JxlDecoderImageOutBufferSize(dec_, &fmt_, &need) != JXL_DEC_SUCCESS || need != out.TotalBytes()) {
                    err = "JPEG XL: unexpected frame buffer size";
                    return false;
                }
                JxlDecoderSetImageOutBuffer(dec_, &fmt_, out.pixels.data(), out.TotalBytes());
                if (fmt_.data_type != JXL_TYPE_FLOAT) {
                    JxlBitDepth bd{JXL_BIT_DEPTH_FROM_CODESTREAM, 0, 0};
                    JxlDecoderSetImageOutBitDepth(dec_, &bd);
                }
            } else if (st == JXL_DEC_FULL_IMAGE) {
                const double ms = ticks * msPerTick_;
                delayMs = ms > 0 ? ms : 100.0;
                return true;
            }
            // JXL_DEC_BASIC_INFO again after a rewind: nothing to do.
        }
    }

    bool Rewind(std::string&) override
    {
        JxlDecoderRewind(dec_);  // keeps the subscribed events and the runner
        JxlDecoderSetInput(dec_, data_, size_);
        JxlDecoderCloseInput(dec_);
        return true;
    }

private:
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    JxlDecoder* dec_ = nullptr;
    void* runner_ = nullptr;
    JxlPixelFormat fmt_{};
    double msPerTick_ = 0;
};
}

std::unique_ptr<AnimDecoder> OpenJxlAnimation(const uint8_t* data, size_t size, unsigned threads, std::string& err)
{
    auto dec = std::make_unique<JxlAnimation>();
    if (!dec->Open(data, size, threads, err)) return nullptr;
    return dec;
}

namespace {
// Collects a thumbnail from libjxl's pixel callback without a full-size buffer. The sampling grid is the
// one MakeThumbnailBGRA uses (at most ~16x16 samples per thumbnail pixel), so the result looks the same.
struct ThumbSink {
    uint32_t channels = 0, colorChannels = 0;
    uint32_t w = 0, h = 0;
    bool wide = false;      // 16-bit samples
    bool trackMax = false;  // 16-bit image: largest color sample, for the bit depth refinement
    std::vector<int32_t> rowTarget, colTarget;  // source row/column -> thumbnail row/column (-1: not sampled)
    std::vector<uint32_t> sums, counts;
    std::atomic<uint32_t> maxColor{0};

    void Setup(uint32_t srcW, uint32_t srcH, uint32_t thumbW, uint32_t thumbH)
    {
        w = thumbW;
        h = thumbH;
        auto grid = [](std::vector<int32_t>& target, uint32_t src, uint32_t dst) {
            target.assign(src, -1);
            for (uint32_t t = 0; t < dst; ++t) {
                const uint32_t s0 = uint32_t(uint64_t(t) * src / dst);
                const uint32_t s1 = std::max(s0 + 1, uint32_t(uint64_t(t + 1) * src / dst));
                const uint32_t step = std::max(1u, (s1 - s0) / 16);
                for (uint32_t s = s0; s < s1 && s < src; s += step) target[s] = int32_t(t);
            }
        };
        grid(rowTarget, srcH, h);
        grid(colTarget, srcW, w);
        sums.assign(size_t(w) * h * channels, 0);
        counts.assign(size_t(w) * h, 0);
    }
    void Reset()
    {
        std::fill(sums.begin(), sums.end(), 0u);
        std::fill(counts.begin(), counts.end(), 0u);
        maxColor = 0;
    }
};

// Called by libjxl from several threads, each time for a run of pixels in one row.
template <typename T>
void SinkRow(ThumbSink& s, size_t x, size_t y, size_t n, const T* px)
{
    const uint32_t ch = s.channels;
    if (s.trackMax) {
        uint32_t mx = 0;
        for (size_t i = 0; i < n; ++i)
            for (uint32_t c = 0; c < s.colorChannels; ++c) mx = std::max<uint32_t>(mx, px[i * ch + c]);
        uint32_t cur = s.maxColor.load(std::memory_order_relaxed);
        while (mx > cur && !s.maxColor.compare_exchange_weak(cur, mx, std::memory_order_relaxed)) {}
    }
    const int32_t ty = s.rowTarget[y];
    if (ty < 0) return;
    uint32_t sum[4] = {0, 0, 0, 0}, count = 0;
    int32_t tx = -1;
    auto add = [&] {
        if (tx < 0 || !count) return;
        const size_t i = size_t(ty) * s.w + size_t(tx);
        for (uint32_t c = 0; c < ch; ++c) std::atomic_ref<uint32_t>(s.sums[i * ch + c]).fetch_add(sum[c], std::memory_order_relaxed);
        std::atomic_ref<uint32_t>(s.counts[i]).fetch_add(count, std::memory_order_relaxed);
        sum[0] = sum[1] = sum[2] = sum[3] = 0;
        count = 0;
    };
    for (size_t i = 0; i < n; ++i) {
        const int32_t t = s.colTarget[x + i];
        if (t < 0) continue;
        if (t != tx) { add(); tx = t; }
        for (uint32_t c = 0; c < ch; ++c) sum[c] += px[i * ch + c];
        ++count;
    }
    add();
}

void SinkCallback(void* opaque, size_t x, size_t y, size_t n, const void* pixels)
{
    ThumbSink& s = *static_cast<ThumbSink*>(opaque);
    if (s.wide) SinkRow(s, x, y, n, static_cast<const uint16_t*>(pixels));
    else SinkRow(s, x, y, n, static_cast<const uint8_t*>(pixels));
}

// libjxl's thread runner with its workers at the priority of the thread that decodes (new threads start at
// normal). The thumbnail provider decodes at low priority; workers left at normal would outrank the
// decoding thread, which does the serial steps, and slow every thumbnail requested at the same time.
struct CallerPriorityRunner {
    void* runner;
    DWORD caller;
    int priority;
};
struct RunCall {
    const CallerPriorityRunner* r;
    void* opaque;
    JxlParallelRunInit init;
    JxlParallelRunFunction func;
};
JxlParallelRetCode RunCallInit(void* call, size_t threads)
{
    const RunCall& c = *static_cast<RunCall*>(call);
    return c.init(c.opaque, threads);
}
void RunCallFunc(void* call, uint32_t value, size_t thread)
{
    const RunCall& c = *static_cast<RunCall*>(call);
    thread_local int t_priority = THREAD_PRIORITY_NORMAL;  // libjxl's workers live as long as one runner
    if (t_priority != c.r->priority && GetCurrentThreadId() != c.r->caller &&
        SetThreadPriority(GetCurrentThread(), c.r->priority)) t_priority = c.r->priority;
    c.func(c.opaque, value, thread);
}
JxlParallelRetCode RunAtCallerPriority(void* runner, void* opaque, JxlParallelRunInit init, JxlParallelRunFunction func,
    uint32_t start, uint32_t end)
{
    const auto* r = static_cast<const CallerPriorityRunner*>(runner);
    if (r->priority == THREAD_PRIORITY_NORMAL) return JxlThreadParallelRunner(r->runner, opaque, init, func, start, end);
    RunCall call{r, opaque, init, func};
    return JxlThreadParallelRunner(r->runner, &call, RunCallInit, RunCallFunc, start, end);
}
}

bool DecodeJxlThumbnail(const uint8_t* data, size_t size, uint32_t thumbSize, Image& out, std::string& err)
{
    RecycledDecoder decoder;
    JxlDecoder* dec = decoder.dec;
    const int priority = GetThreadPriority(GetCurrentThread());
    CallerPriorityRunner runner{decoder.runner, GetCurrentThreadId(),
        priority == THREAD_PRIORITY_ERROR_RETURN ? THREAD_PRIORITY_NORMAL : priority};
    // FRAME_PROGRESSION: libjxl pauses once the 1/8-resolution DC of a lossy (VarDCT) frame is decoded.
    if (!dec || !decoder.runner ||
        JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FRAME_PROGRESSION | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
        JxlDecoderSetParallelRunner(dec, RunAtCallerPriority, &runner) != JXL_DEC_SUCCESS ||
        JxlDecoderSetProgressiveDetail(dec, kDC) != JXL_DEC_SUCCESS) {
        err = "JPEG XL: decoder setup failed";
        return false;
    }
    // The whole file at once: fed in pieces (to stop reading after the DC), libjxl 0.11 took ~30 ms more per
    // piece, and files from libjxl 0.10+ at default settings spread the DC groups over the whole file.
    JxlDecoderSetInput(dec, data, size);
    JxlDecoderCloseInput(dec);
    JxlBasicInfo info{};
    JxlPixelFormat fmt{};
    ThumbSink sink;
    ColorInfo color;  // (a PQ / HLG thumbnail is tone-mapped as the viewer draws it)
    bool dcEnough = false, fromDc = false, haveImage = false;
    for (;;) {
        const JxlDecoderStatus st = JxlDecoderProcessInput(dec);
        if (st == JXL_DEC_ERROR || st == JXL_DEC_NEED_MORE_INPUT) { err = decoder.Error(); return false; }
        if (st == JXL_DEC_BASIC_INFO) {
            JxlDecoderGetBasicInfo(dec, &info);
            if (info.exponent_bits_per_sample > 0) { err = "JPEG XL: float image"; return false; }  // min/max window needs all pixels
            if (!info.xsize || !info.ysize) { err = "JPEG XL: empty image"; return false; }
            const double scale = std::min(1.0, std::min(double(thumbSize) / info.xsize, double(thumbSize) / info.ysize));
            const uint32_t w = std::max(1u, uint32_t(std::lround(info.xsize * scale)));
            const uint32_t h = std::max(1u, uint32_t(std::lround(info.ysize * scale)));
            sink.colorChannels = info.num_color_channels;
            sink.channels = info.num_color_channels + (info.alpha_bits > 0 ? 1 : 0);
            sink.wide = info.bits_per_sample > 8;
            sink.trackMax = info.bits_per_sample >= 16;
            sink.Setup(info.xsize, info.ysize, w, h);
            fmt.num_channels = sink.channels;
            fmt.data_type = sink.wide ? JXL_TYPE_UINT16 : JXL_TYPE_UINT8;
            fmt.endianness = JXL_NATIVE_ENDIAN;
            fmt.align = 0;
            // The DC is 1/8 of the image (8x8 block means, smoother than a box downscale): enough when it is at
            // least the thumbnail size. Against a full decode that is ~38 dB and ~6% softer at 1.3x, and 5-25%
            // faster (a 12 MP photo at 256 px qualifies). Animations decode their first frame in full.
            dcEnough = !info.have_animation && std::max(info.xsize, info.ysize) / 8 >= uint64_t(thumbSize);
        } else if (st == JXL_DEC_COLOR_ENCODING) {
            ReadColorEncoding(dec, info, color);
        } else if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            if (JxlDecoderSetImageOutCallback(dec, &fmt, SinkCallback, &sink) != JXL_DEC_SUCCESS) {
                err = "JPEG XL: output setup failed";
                return false;
            }
            if (sink.wide) {
                JxlBitDepth bd{JXL_BIT_DEPTH_FROM_CODESTREAM, 0, 0};
                JxlDecoderSetImageOutBitDepth(dec, &bd);
            }
        } else if (st == JXL_DEC_FRAME_PROGRESSION) {
            if (!dcEnough) continue;
            // Renders the upsampled DC through the callback; stop there if every thumbnail pixel got samples.
            if (JxlDecoderFlushImage(dec) == JXL_DEC_SUCCESS &&
                std::find(sink.counts.begin(), sink.counts.end(), 0u) == sink.counts.end()) {
                fromDc = haveImage = true;
                break;
            }
            sink.Reset();  // no usable flush (e.g. a hidden layer): decode in full
        } else if (st == JXL_DEC_FULL_IMAGE) {
            haveImage = true;
            break;  // first frame is enough
        } else if (st == JXL_DEC_SUCCESS) {
            break;
        }
    }
    if (!haveImage || std::find(sink.counts.begin(), sink.counts.end(), 0u) != sink.counts.end()) {
        err = "JPEG XL: no image";
        return false;
    }
    const uint32_t ch = sink.channels;
    out.Allocate(sink.w, sink.h, ch, sink.wide ? PixelType::U16 : PixelType::U8, sink.wide ? info.bits_per_sample : 8);
    const uint32_t opaque = sink.wide ? (1u << std::min(info.bits_per_sample, 16u)) - 1 : 255;
    for (size_t i = 0, n = size_t(sink.w) * sink.h; i < n; ++i) {
        const uint32_t cnt = sink.counts[i];
        for (uint32_t c = 0; c < out.channels; ++c) {
            const uint32_t v = c < ch ? (sink.sums[i * ch + c] + cnt / 2) / cnt : opaque;
            if (sink.wide) reinterpret_cast<uint16_t*>(out.pixels.data())[i * out.channels + c] = uint16_t(v);
            else out.pixels.data()[i * out.channels + c] = uint8_t(v);
        }
    }
    out.color = color;
    DropOpaqueAlpha(out);
    if (sink.trackMax && !out.color.Managed()) {
        // As RefineBitDepth does for a full decode: 12-bit data in a 16-bit image is shown at 12 bits (not a PQ / HLG
        // or BT.2020 picture: its signal is on the full 16-bit scale).
        uint32_t bits = 16;
        while (bits > 10 && sink.maxColor.load() < (1u << (bits - 1))) --bits;
        out.bitDepth = bits;
    }
    out.format = "JPEG XL";
    out.decoder = "libjxl";
    out.details = info.uses_original_profile ? "lossless" : "lossy";
    if (fromDc) out.details += ", thumbnail from the 1/8 DC";
    if (info.have_animation) out.details += ", animated (frame 1)";
    return true;
}

} // namespace deneb
