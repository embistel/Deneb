// APNG playback. libspng has no APNG support, so Deneb parses the chunks itself: each frame becomes a small
// in-memory PNG (IHDR with the frame's size, the file's PLTE/tRNS, the frame's data as IDAT) that libspng decodes,
// and the result is blended onto the canvas with the frame's blend and dispose operations.
#include "codec/anim.h"
#include "codec/codec.h"

#include <spng.h>
#include <zlib.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace deneb {

namespace {

constexpr uint8_t kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
enum : uint8_t { kDisposeNone = 0, kDisposeBackground = 1, kDisposePrevious = 2 };
enum : uint8_t { kBlendSource = 0, kBlendOver = 1 };

struct ApngFrame {
    uint32_t w = 0, h = 0, x = 0, y = 0;
    uint16_t delayNum = 0, delayDen = 0;
    uint8_t dispose = 0, blend = 0;
    std::vector<std::pair<size_t, size_t>> data;  // payload ranges (IDAT, or fdAT after its sequence number)
};

void PutBE32(uint8_t* p, uint32_t v)
{
    p[0] = uint8_t(v >> 24);
    p[1] = uint8_t(v >> 16);
    p[2] = uint8_t(v >> 8);
    p[3] = uint8_t(v);
}

template <typename T, uint32_t Max>
void BlendOver(T* dst, const T* src)
{
    const uint32_t sa = src[3];
    if (sa == Max) { std::memcpy(dst, src, 4 * sizeof(T)); return; }
    if (sa == 0) return;
    const uint32_t da = dst[3];
    if (da == 0) { std::memcpy(dst, src, 4 * sizeof(T)); return; }
    // Non-premultiplied "over", as in the APNG reference implementation.
    const uint64_t u = uint64_t(sa) * Max, v = uint64_t(Max - sa) * da, al = u + v;
    for (int c = 0; c < 3; ++c) dst[c] = T((src[c] * u + dst[c] * v) / al);
    dst[3] = T(al / Max);
}

class ApngAnimation final : public AnimDecoder {
public:
    bool Open(const uint8_t* d, size_t n, std::string& err)
    {
        d_ = d;
        n_ = n;
        if (n < 8 + 25 || std::memcmp(d, kSignature, 8) != 0) { err = "PNG: bad signature"; return false; }
        bool haveIhdr = false, haveActl = false, seenIdat = false, idatIsFrame = false;
        uint32_t plays = 0;
        for (size_t pos = 8; pos + 12 <= n;) {
            const uint32_t len = ReadBE32(d + pos);
            if (len > n - pos - 12) break;  // truncated: use what came before
            const uint8_t* type = d + pos + 4;
            const size_t body = pos + 8;
            if (!std::memcmp(type, "IHDR", 4) && len == 13) {
                std::memcpy(ihdr_, d + body, 13);
                haveIhdr = true;
            } else if (!std::memcmp(type, "acTL", 4) && len >= 8) {
                plays = ReadBE32(d + body + 4);
                haveActl = true;
            } else if ((!std::memcmp(type, "PLTE", 4) || !std::memcmp(type, "tRNS", 4)) && !seenIdat) {
                extra_.emplace_back(pos, size_t(len) + 12);
            } else if (!std::memcmp(type, "fcTL", 4) && len >= 26) {
                ApngFrame f;
                const uint8_t* b = d + body;
                f.w = ReadBE32(b + 4);
                f.h = ReadBE32(b + 8);
                f.x = ReadBE32(b + 12);
                f.y = ReadBE32(b + 16);
                f.delayNum = ReadBE16(b + 20);
                f.delayDen = ReadBE16(b + 22);
                f.dispose = b[24];
                f.blend = b[25];
                if (!seenIdat && frames_.empty()) idatIsFrame = true;
                frames_.push_back(std::move(f));
            } else if (!std::memcmp(type, "IDAT", 4)) {
                seenIdat = true;
                if (idatIsFrame && frames_.size() == 1) frames_[0].data.emplace_back(body, len);
            } else if (!std::memcmp(type, "fdAT", 4) && len > 4 && !frames_.empty() && seenIdat) {
                frames_.back().data.emplace_back(body + 4, len - 4);
            } else if (!std::memcmp(type, "IEND", 4)) {
                break;
            }
            pos += size_t(len) + 12;
        }
        if (!haveIhdr) { err = "PNG: no IHDR"; return false; }
        if (!haveActl) { err = "PNG: not animated"; return false; }
        width = ReadBE32(ihdr_);
        height = ReadBE32(ihdr_ + 4);
        if (!width || !height || width > (1u << 16) * 4 || height > (1u << 16) * 4) { err = "PNG: bad size"; return false; }
        // Frames outside the canvas or without data are invalid; keep the ones that can be shown.
        std::erase_if(frames_, [&](const ApngFrame& f) {
            return f.data.empty() || !f.w || !f.h || uint64_t(f.x) + f.w > width || uint64_t(f.y) + f.h > height;
        });
        if (frames_.empty()) { err = "APNG: no valid frames"; return false; }
        if (idatIsFrame && frames_[0].data.empty()) idatIsFrame = false;
        firstIsStill = idatIsFrame;
        frameCount = uint32_t(frames_.size());
        loops = plays;
        const bool wide = ihdr_[8] == 16;
        type = wide ? PixelType::U16 : PixelType::U8;
        bitDepth = wide ? 16 : 8;
        srcChannels = 4;
        std::string e;
        return Rewind(e);
    }

    bool Next(Image& out, double& delayMs, std::string& err) override
    {
        if (next_ >= frames_.size()) return false;
        const ApngFrame& f = frames_[next_];
        const size_t ps = type == PixelType::U16 ? 8 : 4;
        // Dispose of the previous frame.
        if (next_ > 0) {
            const ApngFrame& p = frames_[next_ - 1];
            const uint8_t dispose = next_ - 1 == 0 && p.dispose == kDisposePrevious ? kDisposeBackground : p.dispose;
            if (dispose == kDisposeBackground) {
                for (uint32_t y = 0; y < p.h; ++y) std::memset(Pixel(p.x, p.y + y), 0, size_t(p.w) * ps);
            } else if (dispose == kDisposePrevious && !saved_.empty()) {
                for (uint32_t y = 0; y < p.h; ++y) std::memcpy(Pixel(p.x, p.y + y), saved_.data() + size_t(y) * p.w * ps, size_t(p.w) * ps);
            }
        }
        saved_.clear();
        if (f.dispose == kDisposePrevious && next_ > 0) {
            saved_.resize(size_t(f.w) * f.h * ps);
            for (uint32_t y = 0; y < f.h; ++y) std::memcpy(saved_.data() + size_t(y) * f.w * ps, Pixel(f.x, f.y + y), size_t(f.w) * ps);
        }
        if (!DecodeFrame(f, err)) return false;
        const bool over = f.blend == kBlendOver;
        for (uint32_t y = 0; y < f.h; ++y) {
            uint8_t* dst = Pixel(f.x, f.y + y);
            const uint8_t* src = pix_.data() + size_t(y) * f.w * ps;
            if (!over) { std::memcpy(dst, src, size_t(f.w) * ps); continue; }
            for (uint32_t x = 0; x < f.w; ++x) {
                if (ps == 8) BlendOver<uint16_t, 65535>(reinterpret_cast<uint16_t*>(dst) + x * 4, reinterpret_cast<const uint16_t*>(src) + x * 4);
                else BlendOver<uint8_t, 255>(dst + x * 4, src + x * 4);
            }
        }
        Prepare(out);
        std::memcpy(out.pixels.data(), canvas_.data(), canvas_.size());
        delayMs = ClampLegacyDelay(f.delayDen ? f.delayNum * 1000.0 / f.delayDen : f.delayNum * 10.0);
        ++next_;
        return true;
    }

    bool Rewind(std::string&) override
    {
        canvas_.assign(size_t(width) * height * (type == PixelType::U16 ? 8 : 4), 0);
        saved_.clear();
        next_ = 0;
        return true;
    }

private:
    uint8_t* Pixel(uint32_t x, uint32_t y) { return canvas_.data() + (size_t(y) * width + x) * (type == PixelType::U16 ? 8 : 4); }

    void AppendChunk(size_t& p, const char* type, const uint8_t* body, size_t len)
    {
        PutBE32(png_.data() + p, uint32_t(len));
        std::memcpy(png_.data() + p + 4, type, 4);
        if (len) std::memcpy(png_.data() + p + 8, body, len);
        const uint32_t crc = uint32_t(crc32(crc32(0, png_.data() + p + 4, 4), body, uInt(len)));
        PutBE32(png_.data() + p + 8 + len, crc);
        p += len + 12;
    }

    // The frame as a standalone PNG, decoded to RGBA (8 or 16 bits) into pix_.
    bool DecodeFrame(const ApngFrame& f, std::string& err)
    {
        size_t total = 8 + 25 + 12;
        for (auto [pos, len] : extra_) total += len;
        for (auto [pos, len] : f.data) total += len + 12;
        png_.Resize(total);
        std::memcpy(png_.data(), kSignature, 8);
        size_t p = 8;
        uint8_t ihdr[13];
        std::memcpy(ihdr, ihdr_, 13);
        PutBE32(ihdr, f.w);
        PutBE32(ihdr + 4, f.h);
        AppendChunk(p, "IHDR", ihdr, 13);
        for (auto [pos, len] : extra_) {
            std::memcpy(png_.data() + p, d_ + pos, len);
            p += len;
        }
        for (auto [pos, len] : f.data) AppendChunk(p, "IDAT", d_ + pos, len);
        AppendChunk(p, "IEND", nullptr, 0);

        spng_ctx* ctx = spng_ctx_new(0);
        if (!ctx) { err = "APNG: out of memory"; return false; }
        struct Guard { spng_ctx* c; ~Guard() { spng_ctx_free(c); } } guard{ctx};
        spng_set_crc_action(ctx, SPNG_CRC_USE, SPNG_CRC_USE);
        spng_set_image_limits(ctx, 1u << 30, 1u << 30);
        spng_set_chunk_limits(ctx, 1u << 30, 1u << 30);
        spng_set_png_buffer(ctx, png_.data(), p);
        const int fmt = type == PixelType::U16 ? SPNG_FMT_RGBA16 : SPNG_FMT_RGBA8;
        size_t need = 0;
        int r = spng_decoded_image_size(ctx, fmt, &need);
        if (!r && need != size_t(f.w) * f.h * (type == PixelType::U16 ? 8 : 4)) r = SPNG_EINTERNAL;
        if (!r) {
            pix_.Resize(need);
            r = spng_decode_image(ctx, pix_.data(), need, fmt, SPNG_DECODE_TRNS);
        }
        if (r) { err = std::string("APNG frame: ") + spng_strerror(r); return false; }
        return true;
    }

    const uint8_t* d_ = nullptr;
    size_t n_ = 0;
    uint8_t ihdr_[13] = {};
    std::vector<std::pair<size_t, size_t>> extra_;  // whole PLTE/tRNS chunks, copied into every frame
    std::vector<ApngFrame> frames_;
    std::vector<uint8_t> canvas_, saved_;
    Buffer png_, pix_;
    size_t next_ = 0;
};

} // namespace

std::unique_ptr<AnimDecoder> OpenApngAnimation(const uint8_t* data, size_t size, std::string& err)
{
    auto dec = std::make_unique<ApngAnimation>();
    if (!dec->Open(data, size, err)) return nullptr;
    return dec;
}

} // namespace deneb
