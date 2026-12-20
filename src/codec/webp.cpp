// WebP via libwebp: stills, frame 1 of an animation (still path), and playback (frames decoded in parallel). Deneb's
// libwebp (ports/libwebp) decodes a picture of a quarter of a megapixel or more on the shared pool, through
// webp_run_workers: a lossy one's bitstream read row after row while others reconstruct, filter and convert the rows
// read (a wavefront), a lossless one's pixels read while others transform and convert the rows read; the same pixels.
#include "codec/anim.h"
#include "codec/codec.h"

#include <webp/decode.h>
#include <webp/demux.h>
#include <windows.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace deneb {

namespace {

// libwebp's workers: on the pool, within the calling thread's share of it. The calling thread takes part at the pool's
// priority meanwhile: it may be the one reading the bitstream, which the others wait for. Asked first (worker NULL) how
// many there would be: on one (a thread that runs serially, a limit of one) libwebp decodes row after row as before.
int RunWebpWorkers(int n, void (*worker)(void*), void* ctx)
{
    const size_t workers = ThreadSerial() ? 1 : std::min<size_t>(size_t(std::max(n, 1)), MaxThreads());
    if (!worker) return int(workers);
    const HANDLE self = GetCurrentThread();
    const int priority = GetThreadPriority(self), poolPriority = WorkerPriority();
    const bool raise = workers > 1 && !ThreadSerial() && priority != THREAD_PRIORITY_ERROR_RETURN && priority != poolPriority &&
                       SetThreadPriority(self, poolPriority);
    ParallelFor(workers, [&](size_t) { worker(ctx); });
    if (raise) SetThreadPriority(self, priority);
    return int(workers);
}
const bool kWebpHooked = (webp_run_workers = RunWebpWorkers, true);

}

bool DecodeWebp(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    WebPBitstreamFeatures f{};
    if (WebPGetFeatures(data, size, &f) != VP8_STATUS_OK) { err = "WebP: bad header"; return false; }
    if (!f.has_animation) {
        out.Allocate(uint32_t(f.width), uint32_t(f.height), f.has_alpha ? 4 : 3, PixelType::U8, 8);
        if (!WebPDecodeRGBAInto(data, size, out.pixels.data(), out.TotalBytes(), int(out.RowBytes()))) { err = "WebP: decode failed"; return false; }
        out.details = f.format == 2 ? "lossless" : f.format == 1 ? "lossy" : "mixed";
        // Its EXIF chunk's orientation tag, followed as a JPEG's is.
        if (const int o = WebpOrientation(data, size); o != 1) {
            ApplyOrientation(out, o);
            out.orientation = o;
        }
    } else {
        // Frame 1 on the canvas (it may cover only part of it): what WebPAnimDecoder shows first, decoded directly.
        WebPData wd{data, size};
        WebPDemuxer* demux = WebPDemux(&wd);
        WebPIterator it{};
        if (!demux || !WebPDemuxGetFrame(demux, 1, &it)) {
            if (demux) WebPDemuxDelete(demux);
            err = "WebP: cannot read animation";
            return false;
        }
        struct Guard {
            WebPDemuxer* d;
            WebPIterator* i;
            ~Guard() { WebPDemuxReleaseIterator(i); WebPDemuxDelete(d); }
        } guard{demux, &it};
        const uint32_t cw = WebPDemuxGetI(demux, WEBP_FF_CANVAS_WIDTH), ch = WebPDemuxGetI(demux, WEBP_FF_CANVAS_HEIGHT);
        const uint32_t frames = WebPDemuxGetI(demux, WEBP_FF_FRAME_COUNT);
        WebPBitstreamFeatures ff{};
        if (WebPGetFeatures(it.fragment.bytes, it.fragment.size, &ff) != VP8_STATUS_OK || !cw || !ch ||
            uint64_t(it.x_offset) + uint32_t(it.width) > cw || uint64_t(it.y_offset) + uint32_t(it.height) > ch) {
            err = "WebP: bad animation frame";
            return false;
        }
        const bool covers = it.x_offset == 0 && it.y_offset == 0 && uint32_t(it.width) == cw && uint32_t(it.height) == ch;
        out.Allocate(cw, ch, 4, PixelType::U8, 8);
        if (!covers) std::memset(out.pixels.data(), 0, out.TotalBytes());  // the canvas starts transparent
        uint8_t* dst = out.Row(uint32_t(it.y_offset)) + size_t(it.x_offset) * 4;
        const size_t avail = out.TotalBytes() - size_t(dst - out.pixels.data());
        if (!WebPDecodeRGBAInto(it.fragment.bytes, it.fragment.size, dst, avail, int(out.RowBytes()))) { err = "WebP: decode failed"; return false; }
        if (covers && !ff.has_alpha) out.srcChannels = 3;
        out.details = ff.format == 2 ? "lossless" : ff.format == 1 ? "lossy" : "mixed";
        out.details += Format(", animated, %u frames", frames);
        out.animated = frames > 1;
        out.frameCount = frames;
    }
    out.format = "WebP";
    out.decoder = "libwebp";
    return true;
}

namespace {
// A few threads at normal priority that decode animation frames side by side. Not the shared pool: its workers
// run above normal priority for the open path, and an animation can keep them busy for as long as it plays.
class FrameWorkers {
public:
    explicit FrameWorkers(unsigned n)
    {
        for (unsigned i = 0; i + 1 < n; ++i) threads_.emplace_back([this] { Loop(); });
    }
    ~FrameWorkers()
    {
        {
            std::lock_guard lk(m_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto& t : threads_) t.join();
    }
    // Runs fn(i) for i in [0, n); the calling thread takes part.
    void Run(size_t n, const std::function<void(size_t)>& fn)
    {
        {
            std::lock_guard lk(m_);
            fn_ = &fn;
            n_ = n;
            next_ = done_ = 0;
            ++batch_;
        }
        cv_.notify_all();
        Work();
        std::unique_lock lk(m_);
        doneCv_.wait(lk, [&] { return done_ == n_; });
        fn_ = nullptr;
    }

private:
    void Work()
    {
        for (;;) {
            size_t i;
            const std::function<void(size_t)>* fn;
            {
                std::lock_guard lk(m_);
                if (!fn_ || next_ >= n_) return;
                i = next_++;
                fn = fn_;
            }
            (*fn)(i);
            std::lock_guard lk(m_);
            if (++done_ == n_) doneCv_.notify_all();
        }
    }
    void Loop()
    {
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock lk(m_);
                cv_.wait(lk, [&] { return stop_ || batch_ != seen; });
                if (stop_) return;
                seen = batch_;
            }
            Work();
        }
    }
    std::vector<std::thread> threads_;
    std::mutex m_;
    std::condition_variable cv_, doneCv_;
    const std::function<void(size_t)>* fn_ = nullptr;
    size_t n_ = 0, next_ = 0, done_ = 0;
    uint64_t batch_ = 0;
    bool stop_ = false;
};

// libwebp's WebPAnimDecoder decodes one frame after another on one thread (about 45 ms per 1080p lossy frame,
// too slow for 30 fps). Here a batch of frames is decoded in parallel, each into its own rectangle, and the
// frames are then composited in order with WebPAnimDecoder's rules (anim_decode.c, libwebp 1.6.0): the same
// key frames, blending and disposal, so the frames are pixel-identical.
class WebpAnimation final : public AnimDecoder {
public:
    ~WebpAnimation() override
    {
        workers_.reset();
        if (demux_) WebPDemuxDelete(demux_);
    }

    bool Open(const uint8_t* data, size_t size, unsigned threads, std::string& err)
    {
        const WebPData wd{data, size};
        demux_ = WebPDemux(&wd);
        if (!demux_) { err = "WebP: cannot read animation"; return false; }
        cw_ = WebPDemuxGetI(demux_, WEBP_FF_CANVAS_WIDTH);
        ch_ = WebPDemuxGetI(demux_, WEBP_FF_CANVAS_HEIGHT);
        const uint32_t frames = WebPDemuxGetI(demux_, WEBP_FF_FRAME_COUNT);
        if (!cw_ || !ch_ || !frames) { err = "WebP: cannot read animation"; return false; }
        width = cw_;
        height = ch_;
        frameCount = frames;
        loops = WebPDemuxGetI(demux_, WEBP_FF_LOOP_COUNT);
        srcChannels = 4;
        type = PixelType::U8;
        bitDepth = 8;
        const size_t canvasBytes = size_t(cw_) * ch_ * 4;
        prev_.Resize(canvasBytes);
        // Frames decoded per batch: one per thread (at most 8), within 128 MB of frame buffers.
        batch_ = unsigned(std::clamp<size_t>((size_t(128) << 20) / canvasBytes, 1, std::clamp(threads, 1u, 8u)));
        slots_.resize(batch_);
        if (batch_ > 1) workers_ = std::make_unique<FrameWorkers>(batch_);
        return true;
    }

    bool Next(Image& out, double& delayMs, std::string& err) override
    {
        if (next_ > frameCount) return false;
        if (slotPos_ == slotCount_ && !DecodeBatch(err)) return false;
        Slot& sl = slots_[slotPos_++];
        if (!sl.ok) { err = "WebP: frame decode failed"; return false; }
        const FrameInfo& f = sl.info;
        Prepare(out);
        uint8_t* canvas = out.pixels.data();
        const size_t stride = size_t(cw_) * 4, total = stride * ch_;
        const bool covers = Full(f);
        const bool key = f.num == 1 || ((!f.hasAlpha || f.blend == WEBP_MUX_NO_BLEND) && covers) ||
                         (prevInfo_.dispose == WEBP_MUX_DISPOSE_BACKGROUND && (Full(prevInfo_) || prevWasKey_));
        // Starting canvas: transparent for a key frame, else the previous canvas after its disposal. A frame that
        // covers the canvas overwrites every byte of it (blending reads prev_, not the canvas).
        if (!covers) {
            if (key) std::memset(canvas, 0, total);
            else std::memcpy(canvas, prev_.data(), total);
        }
        for (int y = 0; y < f.h; ++y)
            std::memcpy(canvas + size_t(f.y + y) * stride + size_t(f.x) * 4, sl.px.data() + size_t(y) * f.w * 4, size_t(f.w) * 4);
        if (f.num > 1 && f.blend == WEBP_MUX_BLEND && !key) {
            auto blend = [&](int y, int x0, int n) {
                const size_t o = size_t(y) * cw_ + size_t(x0);
                BlendRow(reinterpret_cast<uint32_t*>(canvas) + o, reinterpret_cast<const uint32_t*>(prev_.data()) + o, n);
            };
            for (int y = f.y; y < f.y + f.h; ++y) {
                if (prevInfo_.dispose == WEBP_MUX_DISPOSE_NONE) {
                    blend(y, f.x, f.w);
                    continue;
                }
                // Previous frame disposed to transparent: inside its rectangle blending with transparent is a no-op.
                const FrameInfo& p = prevInfo_;
                if (y < p.y || y >= p.y + p.h || f.x >= p.x + p.w || f.x + f.w <= p.x) {
                    blend(y, f.x, f.w);
                    continue;
                }
                if (f.x < p.x) blend(y, f.x, p.x - f.x);
                if (f.x + f.w > p.x + p.w) blend(y, p.x + p.w, f.x + f.w - (p.x + p.w));
            }
        }
        std::memcpy(prev_.data(), canvas, total);
        if (f.dispose == WEBP_MUX_DISPOSE_BACKGROUND)
            for (int y = 0; y < f.h; ++y) std::memset(prev_.data() + size_t(f.y + y) * stride + size_t(f.x) * 4, 0, size_t(f.w) * 4);
        prevInfo_ = f;
        prevWasKey_ = key;
        delayMs = ClampLegacyDelay(double(f.duration));
        ++next_;
        return true;
    }

    bool Rewind(std::string&) override
    {
        next_ = 1;
        slotPos_ = slotCount_ = 0;
        prevInfo_ = FrameInfo{};
        prevWasKey_ = false;
        return true;
    }

private:
    struct FrameInfo {
        const uint8_t* bytes = nullptr;
        size_t size = 0;
        int num = 0, x = 0, y = 0, w = 0, h = 0, duration = 0;
        bool hasAlpha = false;
        WebPMuxAnimBlend blend = WEBP_MUX_BLEND;
        WebPMuxAnimDispose dispose = WEBP_MUX_DISPOSE_NONE;
    };
    struct Slot {
        FrameInfo info;
        Buffer px;  // the frame's rectangle, RGBA
        bool ok = false;
    };

    bool Full(const FrameInfo& f) const { return f.w == int(cw_) && f.h == int(ch_); }

    // Blends src over dst (straight alpha) where src is not opaque: BlendPixelRowNonPremult in anim_decode.c.
    static void BlendRow(uint32_t* src, const uint32_t* dst, int n)
    {
        for (int i = 0; i < n; ++i) {
            const uint32_t s = src[i], d = dst[i];
            const uint32_t sa = s >> 24;
            if (sa == 0xFF) continue;
            if (sa == 0) { src[i] = d; continue; }
            const uint32_t da = ((d >> 24) * (256 - sa)) >> 8;
            const uint32_t ba = sa + da;
            const uint32_t scale = (1u << 24) / ba;
            uint32_t r = 0;
            for (int c = 0; c < 24; c += 8) r |= (((((s >> c) & 0xFF) * sa + ((d >> c) & 0xFF) * da) * scale >> 24) & 0xFF) << c;
            src[i] = r | (ba << 24);
        }
    }

    bool DecodeBatch(std::string& err)
    {
        slotPos_ = 0;
        slotCount_ = std::min<uint32_t>(batch_, frameCount - next_ + 1);
        for (uint32_t k = 0; k < slotCount_; ++k) {
            WebPIterator it{};
            if (!WebPDemuxGetFrame(demux_, int(next_ + k), &it)) { err = "WebP: cannot read animation frame"; return false; }
            FrameInfo& f = slots_[k].info;
            f.bytes = it.fragment.bytes;
            f.size = it.fragment.size;
            f.num = it.frame_num;
            f.x = it.x_offset;
            f.y = it.y_offset;
            f.w = it.width;
            f.h = it.height;
            f.duration = it.duration;
            f.hasAlpha = it.has_alpha != 0;
            f.blend = it.blend_method;
            f.dispose = it.dispose_method;
            WebPDemuxReleaseIterator(&it);
            if (f.w <= 0 || f.h <= 0 || f.x < 0 || f.y < 0 || uint64_t(f.x) + uint32_t(f.w) > cw_ || uint64_t(f.y) + uint32_t(f.h) > ch_) {
                err = "WebP: bad animation frame";
                return false;
            }
        }
        auto decode = [this](size_t k) {
            Slot& sl = slots_[k];
            const FrameInfo& f = sl.info;
            sl.px.Resize(size_t(f.w) * f.h * 4);
            WebPDecoderConfig cfg;
            sl.ok = false;
            if (!WebPInitDecoderConfig(&cfg)) return;
            cfg.output.colorspace = MODE_RGBA;  // straight (not premultiplied) alpha, as the still path
            cfg.output.is_external_memory = 1;
            cfg.output.u.RGBA.rgba = sl.px.data();
            cfg.output.u.RGBA.stride = f.w * 4;
            cfg.output.u.RGBA.size = sl.px.size();
            // libwebp's own filter thread, when frames are not decoded side by side (a frame of a quarter of a megapixel
            // or more goes on the pool instead, through webp_run_workers)
            cfg.options.use_threads = batch_ == 1;
            sl.ok = WebPDecode(f.bytes, f.size, &cfg) == VP8_STATUS_OK;
            WebPFreeDecBuffer(&cfg.output);
        };
        if (workers_ && slotCount_ > 1) workers_->Run(slotCount_, decode);
        else for (uint32_t k = 0; k < slotCount_; ++k) decode(k);
        return true;
    }

    WebPDemuxer* demux_ = nullptr;
    uint32_t cw_ = 0, ch_ = 0;
    uint32_t next_ = 1;  // 1-based, as WebPDemuxGetFrame
    Buffer prev_;        // canvas after the previous frame's disposal
    FrameInfo prevInfo_;
    bool prevWasKey_ = false;
    unsigned batch_ = 1;
    std::vector<Slot> slots_;
    uint32_t slotPos_ = 0, slotCount_ = 0;
    std::unique_ptr<FrameWorkers> workers_;
};
}

std::unique_ptr<AnimDecoder> OpenWebpAnimation(const uint8_t* data, size_t size, unsigned threads, std::string& err)
{
    auto dec = std::make_unique<WebpAnimation>();
    if (!dec->Open(data, size, threads, err)) return nullptr;
    return dec;
}

} // namespace deneb
