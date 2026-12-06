// JPEG XL via libjxl (multi-threaded runner, original bit depth preserved), and animation playback with
// libjxl's coalesced (fully composited) frames.
#include "codec/anim.h"
#include "codec/codec.h"

#include <jxl/decode.h>
#include <jxl/thread_parallel_runner.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

namespace deneb {

bool DecodeJxl(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    void* runner = JxlThreadParallelRunnerCreate(nullptr, JxlThreadParallelRunnerDefaultNumWorkerThreads());
    struct Guard {
        JxlDecoder* d;
        void* r;
        ~Guard() { JxlDecoderDestroy(d); JxlThreadParallelRunnerDestroy(r); }
    } guard{dec, runner};
    if (JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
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
        if (st == JXL_DEC_ERROR || st == JXL_DEC_NEED_MORE_INPUT) { err = "JPEG XL: corrupt or truncated file"; return false; }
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
            // Colour of the pixels libjxl will output (for lossy XYB files not necessarily the original space).
            // ICC-only files have no encoded profile and stay unspecified (shown as stored).
            JxlColorEncoding ce{};
            if (JxlDecoderGetColorAsEncodedProfile(dec, JXL_COLOR_PROFILE_TARGET_DATA, &ce) == JXL_DEC_SUCCESS &&
                ce.color_space != JXL_COLOR_SPACE_XYB && ce.color_space != JXL_COLOR_SPACE_UNKNOWN) {
                // JxlPrimaries / JxlTransferFunction use CICP numbers; P3 with a D65 white is Display P3.
                if (ce.color_space == JXL_COLOR_SPACE_GRAY) out.color.primaries = ColorInfo::kBT709;
                else if (ce.primaries == JXL_PRIMARIES_SRGB || ce.primaries == JXL_PRIMARIES_2100) out.color.primaries = uint8_t(ce.primaries);
                else if (ce.primaries == JXL_PRIMARIES_P3)
                    out.color.primaries = ce.white_point == JXL_WHITE_POINT_DCI ? ColorInfo::kDciP3 : ColorInfo::kDisplayP3;
                if (ce.transfer_function != JXL_TRANSFER_FUNCTION_GAMMA && uint32_t(ce.transfer_function) <= 255)
                    out.color.transfer = uint8_t(ce.transfer_function);
                else if (ce.transfer_function == JXL_TRANSFER_FUNCTION_GAMMA && std::fabs(ce.gamma - 1.0 / 2.2) < 0.01)
                    out.color.transfer = 4;  // gamma 2.2
                out.color.matrix = 0;        // RGB
                if (info.intensity_target > 0 && out.color.IsHdr()) out.color.peakNits = info.intensity_target;
            }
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
    out.format = "JPEG XL";
    out.decoder = "libjxl";
    out.details = info.uses_original_profile ? "lossless/original profile" : "XYB (lossy)";
    if (info.have_animation) {
        out.animated = true;  // the frame count is not in the header: known once playback reaches the end
        out.details += ", animated";
    }
    return true;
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
    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    void* threads = JxlThreadParallelRunnerCreate(nullptr, JxlThreadParallelRunnerDefaultNumWorkerThreads());
    struct Guard {
        JxlDecoder* d;
        void* r;
        ~Guard() { JxlDecoderDestroy(d); JxlThreadParallelRunnerDestroy(r); }
    } guard{dec, threads};
    const int priority = GetThreadPriority(GetCurrentThread());
    CallerPriorityRunner runner{threads, GetCurrentThreadId(),
        priority == THREAD_PRIORITY_ERROR_RETURN ? THREAD_PRIORITY_NORMAL : priority};
    // FRAME_PROGRESSION: libjxl pauses once the 1/8-resolution DC of a lossy (VarDCT) frame is decoded.
    if (JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO | JXL_DEC_FRAME_PROGRESSION | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
        JxlDecoderSetParallelRunner(dec, RunAtCallerPriority, &runner) != JXL_DEC_SUCCESS ||
        JxlDecoderSetProgressiveDetail(dec, kDC) != JXL_DEC_SUCCESS) {
        err = "JPEG XL: decoder setup failed";
        return false;
    }
    JxlDecoderSetInput(dec, data, size);
    JxlDecoderCloseInput(dec);
    JxlBasicInfo info{};
    JxlPixelFormat fmt{};
    ThumbSink sink;
    bool dcEnough = false, fromDc = false, haveImage = false;
    for (;;) {
        const JxlDecoderStatus st = JxlDecoderProcessInput(dec);
        if (st == JXL_DEC_ERROR || st == JXL_DEC_NEED_MORE_INPUT) { err = "JPEG XL: corrupt or truncated file"; return false; }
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
            // The DC is 1/8 of the image (and smoother than a box downscale): enough when it is at least twice
            // the thumbnail size, as the JPEG 2000 thumbnails keep. Animations decode their first frame in full.
            dcEnough = !info.have_animation && std::max(info.xsize, info.ysize) / 8 >= 2 * uint64_t(thumbSize);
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
    DropOpaqueAlpha(out);
    if (sink.trackMax) {
        // As RefineBitDepth does for a full decode: 12-bit data in a 16-bit image is shown at 12 bits.
        uint32_t bits = 16;
        while (bits > 10 && sink.maxColor.load() < (1u << (bits - 1))) --bits;
        out.bitDepth = bits;
    }
    out.format = "JPEG XL";
    out.decoder = "libjxl";
    out.details = info.uses_original_profile ? "lossless/original profile" : "XYB (lossy)";
    if (fromDc) out.details += ", thumbnail from the 1/8 DC";
    if (info.have_animation) out.details += ", animated (frame 1)";
    return true;
}

} // namespace deneb
