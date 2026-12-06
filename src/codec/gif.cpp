// GIF: Deneb's own decoder (LZW + compositing the way browsers do it), used for frame 1 on the still path and
// for every frame during playback. The canvas starts transparent (the background colour is ignored, as browsers
// do); disposal 2 clears a frame's rectangle to transparent, disposal 3 restores what was under it.
#include "codec/anim.h"
#include "codec/codec.h"

#include <algorithm>
#include <vector>

namespace deneb {

namespace {

struct GifFrame {
    uint32_t x = 0, y = 0, w = 0, h = 0;
    bool interlaced = false;
    const uint8_t* palette = nullptr;  // RGB triplets
    uint32_t paletteSize = 0;
    int transparent = -1;
    uint32_t disposal = 0;
    uint32_t delayCs = 0;              // centiseconds
    int minCodeSize = 0;
};

// Block reader over the whole file (nothing is copied but the LZW data of the frame being decoded).
class GifStream {
public:
    bool Open(const uint8_t* d, size_t n, std::string& err)
    {
        if (n < 13 || std::memcmp(d, "GIF8", 4) != 0 || (d[4] != '7' && d[4] != '9') || d[5] != 'a') {
            err = "GIF: bad header";
            return false;
        }
        d_ = d;
        n_ = n;
        screenW = ReadLE16(d + 6);
        screenH = ReadLE16(d + 8);
        const uint8_t flags = d[10];
        size_t pos = 13;
        if (flags & 0x80) {
            gctSize_ = 2u << (flags & 7);
            if (pos + 3 * size_t(gctSize_) > n) { err = "GIF: truncated color table"; return false; }
            gct_ = d + pos;
            pos += 3 * size_t(gctSize_);
        }
        start_ = pos_ = pos;
        return true;
    }

    // Reads up to the next image descriptor (extensions before it apply to it): 1 = frame, the stream left at
    // its LZW data; 0 = trailer or end of data; -1 = unknown block (corrupt).
    int NextFrame(GifFrame& f)
    {
        uint32_t disposal = 0, delay = 0;
        int transparent = -1;
        while (pos_ < n_) {
            const uint8_t b = d_[pos_++];
            if (b == 0x3B) return 0;
            if (b == 0x00) continue;  // stray padding some encoders leave between blocks
            if (b == 0x21) {
                if (pos_ >= n_) return 0;
                const uint8_t label = d_[pos_++];
                if (label == 0xF9 && pos_ + 5 <= n_ && d_[pos_] >= 4) {
                    const uint8_t* g = d_ + pos_ + 1;
                    disposal = (g[0] >> 2) & 7;
                    delay = ReadLE16(g + 1);
                    transparent = (g[0] & 1) ? g[3] : -1;
                } else if (label == 0xFF && pos_ + 12 <= n_ && d_[pos_] == 11 &&
                           (!std::memcmp(d_ + pos_ + 1, "NETSCAPE2.0", 11) || !std::memcmp(d_ + pos_ + 1, "ANIMEXTS1.0", 11))) {
                    const size_t p = pos_ + 12;
                    if (p + 4 <= n_ && d_[p] >= 3 && d_[p + 1] == 1) loops = ReadLE16(d_ + p + 2);
                }
                if (!ReadData(nullptr)) return 0;
                continue;
            }
            if (b != 0x2C) return -1;
            if (pos_ + 9 > n_) return 0;
            f.x = ReadLE16(d_ + pos_);
            f.y = ReadLE16(d_ + pos_ + 2);
            f.w = ReadLE16(d_ + pos_ + 4);
            f.h = ReadLE16(d_ + pos_ + 6);
            const uint8_t flags = d_[pos_ + 8];
            pos_ += 9;
            f.interlaced = (flags & 0x40) != 0;
            if (flags & 0x80) {
                f.paletteSize = 2u << (flags & 7);
                if (pos_ + 3 * size_t(f.paletteSize) > n_) return 0;
                f.palette = d_ + pos_;
                pos_ += 3 * size_t(f.paletteSize);
            } else {
                f.palette = gct_;
                f.paletteSize = gctSize_;
            }
            if (pos_ >= n_) return 0;
            f.minCodeSize = d_[pos_++];
            f.disposal = disposal;
            f.delayCs = delay;
            f.transparent = transparent;
            return 1;
        }
        return 0;
    }

    // Consumes sub-blocks up to the terminator, appending their payload to out when given. False when the data
    // ends first (what was there is still appended).
    bool ReadData(std::vector<uint8_t>* out)
    {
        while (pos_ < n_) {
            const size_t len = d_[pos_++];
            if (len == 0) return true;
            const size_t avail = std::min(len, n_ - pos_);
            if (out) out->insert(out->end(), d_ + pos_, d_ + pos_ + avail);
            pos_ += avail;
            if (avail < len) return false;
        }
        return false;
    }

    void Rewind() { pos_ = start_; }

    uint32_t screenW = 0, screenH = 0;
    int loops = -1;  // NETSCAPE2.0 loop count, -1 when absent

private:
    const uint8_t* d_ = nullptr;
    size_t n_ = 0, pos_ = 0, start_ = 0;
    const uint8_t* gct_ = nullptr;
    uint32_t gctSize_ = 0;
};

// GIF-flavoured LZW (variable code size 3..12 bits, LSB first, deferred clear). Returns the number of indices
// written; a corrupt or truncated stream stops early.
size_t Lzw(const uint8_t* src, size_t srcLen, int minCode, uint8_t* out, size_t count)
{
    if (minCode < 1 || minCode > 11 || !count) return 0;
    uint16_t prefix[4096];
    uint8_t suffix[4096], first[4096];
    uint16_t length[4096];
    const uint32_t clear = 1u << minCode, eoi = clear + 1;
    for (uint32_t i = 0; i < clear; ++i) {
        prefix[i] = 0;
        suffix[i] = first[i] = uint8_t(i);
        length[i] = 1;
    }
    uint32_t codeSize = uint32_t(minCode) + 1, mask = (1u << codeSize) - 1, next = clear + 2;
    int old = -1;
    uint64_t bits = 0;
    uint32_t nbits = 0;
    size_t sp = 0, op = 0;
    for (;;) {
        while (nbits < codeSize) {
            if (sp >= srcLen) return op;
            bits |= uint64_t(src[sp++]) << nbits;
            nbits += 8;
        }
        const uint32_t code = uint32_t(bits) & mask;
        bits >>= codeSize;
        nbits -= codeSize;
        if (code == clear) {
            codeSize = uint32_t(minCode) + 1;
            mask = (1u << codeSize) - 1;
            next = clear + 2;
            old = -1;
            continue;
        }
        if (code == eoi) return op;
        if (old < 0) {
            if (code >= clear) return op;  // corrupt: first code after a clear must be a root
            out[op++] = suffix[code];
            if (op >= count) return op;
            old = int(code);
            continue;
        }
        if (code > next || (code == next && next >= 4096)) return op;  // corrupt
        if (next < 4096) {
            prefix[next] = uint16_t(old);
            suffix[next] = code < next ? first[code] : first[old];
            first[next] = first[old];
            length[next] = uint16_t(length[old] + 1);
            ++next;
            if (next > mask && codeSize < 12) {
                ++codeSize;
                mask = (1u << codeSize) - 1;
            }
        }
        // Write the string of `code` backwards from its end.
        const size_t len = length[code];
        size_t p = op + len;
        uint32_t c = code;
        while (p > op) {
            --p;
            if (p < count) out[p] = suffix[c];
            c = prefix[c];
        }
        op += len;
        if (op >= count) return count;
        old = int(code);
    }
}

// Composites frames onto an RGBA8 canvas.
class GifCompositor {
public:
    void Reset(uint32_t w, uint32_t h)
    {
        cw_ = w;
        ch_ = h;
        havePrev_ = false;
    }

    // Applies the previous frame's disposal, then draws f (`decoded` of its w*h indices are valid).
    void Draw(uint8_t* canvas, const GifFrame& f, const uint8_t* idx, size_t decoded)
    {
        if (havePrev_) {
            const uint32_t x0 = std::min(prev_.x, cw_), x1 = uint32_t(std::min<uint64_t>(uint64_t(prev_.x) + prev_.w, cw_));
            const uint32_t y0 = std::min(prev_.y, ch_), y1 = uint32_t(std::min<uint64_t>(uint64_t(prev_.y) + prev_.h, ch_));
            if (prev_.disposal == 2) {
                for (uint32_t y = y0; y < y1; ++y) std::memset(canvas + (size_t(y) * cw_ + x0) * 4, 0, size_t(x1 - x0) * 4);
            } else if (prev_.disposal == 3 && !saved_.empty()) {
                for (uint32_t y = y0; y < y1; ++y)
                    std::memcpy(canvas + (size_t(y) * cw_ + x0) * 4, saved_.data() + size_t(y - y0) * (x1 - x0) * 4, size_t(x1 - x0) * 4);
            }
        }
        const uint32_t x0 = std::min(f.x, cw_), x1 = uint32_t(std::min<uint64_t>(uint64_t(f.x) + f.w, cw_));
        const uint32_t y0 = std::min(f.y, ch_), y1 = uint32_t(std::min<uint64_t>(uint64_t(f.y) + f.h, ch_));
        saved_.clear();
        if (f.disposal == 3) {
            saved_.resize(size_t(x1 - x0) * (y1 - y0) * 4);
            for (uint32_t y = y0; y < y1; ++y)
                std::memcpy(saved_.data() + size_t(y - y0) * (x1 - x0) * 4, canvas + (size_t(y) * cw_ + x0) * 4, size_t(x1 - x0) * 4);
        }
        prev_ = f;
        havePrev_ = true;
        if (x1 <= x0 || !f.w || !f.h) return;

        static const uint8_t kGrayPalette[768] = {};  // no color table at all: black (never seen in practice)
        const uint8_t* pal = f.palette ? f.palette : kGrayPalette;
        const uint32_t palSize = f.palette ? f.paletteSize : 256;
        const uint32_t cols = x1 - x0;
        uint32_t pass = 0, step = f.interlaced ? 8 : 1, ry = 0;  // interlace: rows 0+8k, 4+8k, 2+4k, 1+2k
        for (uint32_t r = 0; r < f.h; ++r) {
            if (size_t(r) * f.w >= decoded) break;
            const uint32_t cy = f.y + ry;
            if (cy >= y0 && cy < y1) {
                const uint8_t* src = idx + size_t(r) * f.w;
                const uint32_t n = uint32_t(std::min<size_t>(cols, decoded - size_t(r) * f.w));
                uint8_t* dst = canvas + (size_t(cy) * cw_ + x0) * 4;
                for (uint32_t x = 0; x < n; ++x) {
                    const uint32_t v = src[x];
                    if (int(v) == f.transparent || v >= palSize) continue;
                    const uint8_t* p = pal + 3 * v;
                    dst[x * 4 + 0] = p[0];
                    dst[x * 4 + 1] = p[1];
                    dst[x * 4 + 2] = p[2];
                    dst[x * 4 + 3] = 255;
                }
            }
            ry += step;
            while (f.interlaced && ry >= f.h && pass < 3) {
                ++pass;
                ry = pass == 1 ? 4 : pass == 2 ? 2 : 1;
                step = pass == 1 ? 8 : pass == 2 ? 4 : 2;
            }
        }
    }

private:
    uint32_t cw_ = 0, ch_ = 0;
    GifFrame prev_;
    bool havePrev_ = false;
    std::vector<uint8_t> saved_;
};

// The canvas is the logical screen, enlarged to the first frame when that is bigger (as browsers do).
void CanvasSize(const GifStream& s, const GifFrame& first, uint32_t& w, uint32_t& h)
{
    w = std::max<uint32_t>(s.screenW, first.x + first.w);
    h = std::max<uint32_t>(s.screenH, first.y + first.h);
}

// Decodes the LZW data of the frame the stream is at into idx; returns the number of valid indices.
size_t DecodeFrameData(GifStream& s, const GifFrame& f, std::vector<uint8_t>& data, Buffer& idx)
{
    data.clear();
    s.ReadData(&data);
    const size_t count = size_t(f.w) * f.h;
    idx.Resize(count);
    return count ? Lzw(data.data(), data.size(), f.minCodeSize, idx.data(), count) : 0;
}

class GifAnimation final : public AnimDecoder {
public:
    bool Open(const uint8_t* d, size_t n, std::string& err)
    {
        if (!s_.Open(d, n, err)) return false;
        GifFrame f;
        if (s_.NextFrame(f) != 1) { err = "GIF: no image"; return false; }
        CanvasSize(s_, f, width, height);
        if (!width || !height) { err = "GIF: empty image"; return false; }
        uint32_t frames = 1;
        for (s_.ReadData(nullptr); s_.NextFrame(f) == 1; s_.ReadData(nullptr)) ++frames;
        frameCount = frames;
        loops = s_.loops < 0 ? 1 : s_.loops == 0 ? 0 : uint32_t(s_.loops) + 1;
        srcChannels = 4;
        type = PixelType::U8;
        bitDepth = 8;
        std::string e;
        return Rewind(e);
    }

    bool Next(Image& out, double& delayMs, std::string& err) override
    {
        GifFrame f;
        const int r = s_.NextFrame(f);
        if (r != 1) {
            if (r < 0 && !index_) err = "GIF: corrupt stream";
            return false;
        }
        const size_t decoded = DecodeFrameData(s_, f, data_, idx_);
        comp_.Draw(canvas_.data(), f, idx_.data(), decoded);
        Prepare(out);
        std::memcpy(out.pixels.data(), canvas_.data(), canvas_.size());
        delayMs = ClampLegacyDelay(f.delayCs * 10.0);
        ++index_;
        return true;
    }

    bool Rewind(std::string&) override
    {
        s_.Rewind();
        canvas_.assign(size_t(width) * height * 4, 0);
        comp_.Reset(width, height);
        index_ = 0;
        return true;
    }

private:
    GifStream s_;
    GifCompositor comp_;
    std::vector<uint8_t> canvas_, data_;
    Buffer idx_;
    uint32_t index_ = 0;
};

} // namespace

bool DecodeGif(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    GifStream s;
    if (!s.Open(data, size, err)) return false;
    GifFrame f;
    if (s.NextFrame(f) != 1) { err = "GIF: no image"; return false; }
    uint32_t w = 0, h = 0;
    CanvasSize(s, f, w, h);
    if (!w || !h) { err = "GIF: empty image"; return false; }
    std::vector<uint8_t> lzw;
    Buffer idx;
    const size_t decoded = DecodeFrameData(s, f, lzw, idx);
    if (!decoded && f.w && f.h) { err = "GIF: corrupt image data"; return false; }
    out.Allocate(w, h, 4, PixelType::U8, 8);
    std::memset(out.pixels.data(), 0, out.TotalBytes());
    GifCompositor comp;
    comp.Reset(w, h);
    comp.Draw(out.pixels.data(), f, idx.data(), decoded);
    // More image descriptors = an animation (skipping their data is cheap: sub-block lengths only).
    uint32_t frames = 1;
    for (GifFrame g; s.NextFrame(g) == 1; s.ReadData(nullptr)) ++frames;
    if (frames > 1) {
        out.animated = true;
        out.frameCount = frames;
        out.details = Format("animated, %u frames", frames);
    }
    if (decoded < size_t(f.w) * f.h) out.details += out.details.empty() ? "truncated" : ", truncated";
    CollapseGrayRGB(out);
    out.format = "GIF";
    out.decoder = "Deneb";
    return true;
}

std::unique_ptr<AnimDecoder> OpenGifAnimation(const uint8_t* data, size_t size, std::string& err)
{
    auto dec = std::make_unique<GifAnimation>();
    if (!dec->Open(data, size, err)) return nullptr;
    return dec;
}

} // namespace deneb
