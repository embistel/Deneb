// A TIFF page too large for the memory, a part at a time (Image::tiles): the strips / tiles under a rectangle are cut out of
// the file as a small TIFF (codec/tiffdir.h) and decoded as any file is, so every format of codec/tiff.cpp reads the same
// pixels either way. The page's own overviews serve the reduced levels; one it does not have is made from the next finer.
#include "codec/codec.h"
#include "codec/tiffdir.h"
#include "util.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <numeric>

namespace deneb {

namespace {

// The file on a handle of its own: the parts are read from it as they are asked for, with nothing of it mapped (a drive
// taken away is then an error, not a fault), and it can be renamed, replaced or deleted meanwhile.
struct SharedFile {
    HANDLE h = INVALID_HANDLE_VALUE;
    uint64_t size = 0;
    ~SharedFile() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    bool Open(const std::wstring& path)
    {
        h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
        LARGE_INTEGER n{};
        if (h == INVALID_HANDLE_VALUE || !GetFileSizeEx(h, &n)) return false;
        size = uint64_t(n.QuadPart);
        return true;
    }
    bool ReadAt(uint64_t at, void* dst, size_t n) const
    {
        uint8_t* d = static_cast<uint8_t*>(dst);
        while (n) {
            OVERLAPPED ov{};
            ov.Offset = DWORD(at);
            ov.OffsetHigh = DWORD(at >> 32);
            DWORD got = 0;
            const DWORD want = DWORD(std::min<size_t>(n, size_t(64) << 20));
            if (!ReadFile(h, d, want, &got, &ov) || !got) return false;
            d += got;
            at += got;
            n -= got;
        }
        return true;
    }
};

constexpr uint64_t kMostSource = uint64_t(64) << 20;  // pixels of a finer level decoded at once to make a reduced one of

uint32_t Halved(uint32_t v, uint32_t shift) { return uint32_t((uint64_t(v) + (uint64_t(1) << shift) - 1) >> shift); }

class TiffTiles final : public TileReader {
public:
    bool Open(const std::wstring& path, const uint8_t* data, size_t size, uint32_t page, uint32_t bands, std::string& why);

    uint32_t Width() const override { return OrientationSwaps(orient_) ? h_ : w_; }
    uint32_t Height() const override { return OrientationSwaps(orient_) ? w_ : h_; }
    std::shared_ptr<Image> Read(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel,
                                Progress* progress) override;
    bool RowsWhole(uint32_t shift) const override { return NativeFor(shift).grid.rowsWhole; }
    std::shared_ptr<Image> Base(uint64_t mostBytes, bool fromCopy, uint32_t& shift, std::string& err, const std::atomic<bool>* cancel,
                                Progress* progress) override;
    void Turn(int orientation) override { orient_ = ComposeOrientation(orient_, orientation); }
    void SetFormat(const Image& of) override
    {
        format_.channels = of.channels;
        format_.srcChannels = of.srcChannels;
        format_.type = of.type;
        format_.bitDepth = of.bitDepth;
        format_.isGray = of.isGray;
        format_.cmyk = of.cmyk;
        format_.color = of.color;
        formatSet_ = true;
    }

private:
    struct Native {  // a level the file has
        TiffLevel level;
        uint32_t shift = 0;
        TiffParts::Grid grid;
    };
    const Native& NativeFor(uint32_t shift) const
    {
        const Native* n = &natives_[0];
        for (const Native& c : natives_)
            if (c.shift <= shift) n = &c;
        return *n;
    }
    ImagePtr ReadNative(const Native& n, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel);
    ImagePtr ReadStored(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel,
                        Progress* progress);
    ImagePtr Fitted(ImagePtr img, std::string& err) const;

    SharedFile file_;
    TiffParts parts_;
    TiffPage page_;
    std::vector<Native> natives_;  // the finest (the page itself) first
    uint32_t w_ = 0, h_ = 0;       // as stored
    uint32_t bands_ = 0;
    int orient_ = 1;
    Image format_;                 // no pixels: what the parts' samples are made
    bool formatSet_ = false;
};

bool TiffTiles::Open(const std::wstring& path, const uint8_t* data, size_t size, uint32_t page, uint32_t bands, std::string& why)
{
    if (!file_.Open(path)) { why = "the file cannot be opened again"; return false; }
    // (what was decoded may have come out of a .gz, or the file may be another by now)
    uint8_t head[4096];
    const size_t n = std::min(size, sizeof(head));
    if (file_.size != size || !file_.ReadAt(0, head, n) || std::memcmp(head, data, n)) { why = "not the file at its path"; return false; }
    if (!parts_.Open([this](uint64_t at, void* dst, size_t k) { return file_.ReadAt(at, dst, k); }, file_.size, why)) return false;
    if (page >= parts_.Pages().size()) { why = "no such page"; return false; }
    page_ = parts_.Pages()[page];
    if (!parts_.CanCut(page_.full, why)) return false;
    w_ = page_.full.w;
    h_ = page_.full.h;
    bands_ = bands;
    orient_ = parts_.Orientation(page_.full.dir);
    natives_.push_back({page_.full, 0, {}});
    // The overviews that are the page halved a number of times (rounded either way: up as GDAL does, or down).
    for (uint32_t s = 1; s < 24 && std::max(Halved(w_, s - 1), Halved(h_, s - 1)) > 1; ++s) {
        const uint32_t lw = Halved(w_, s), lh = Halved(h_, s);
        for (const TiffLevel& l : page_.overviews) {
            std::string no;
            if (l.w > lw + 1 || l.w + 1 < lw || l.h > lh + 1 || l.h + 1 < lh || !l.w || !l.h) continue;
            if (!parts_.SamplesAlike(page_.full.dir, l.dir) || !parts_.CanCut(l, no)) continue;
            natives_.push_back({l, s, {}});
            break;
        }
    }
    for (Native& l : natives_) parts_.GridOf(l.level, l.grid);
    return true;
}

// The part as the image it belongs to has its samples: its channels (a gray one of an RGB page whose picture has no colour,
// an alpha that hides nothing left out), the same type.
ImagePtr TiffTiles::Fitted(ImagePtr img, std::string& err) const
{
    if (!formatSet_) return img;
    const Image& f = format_;
    if (img->type != f.type || (f.cmyk != nullptr) != img->IsCmyk()) {
        err = "TIFF: a part with other samples than the picture";
        return nullptr;
    }
    const uint32_t from = img->channels, to = f.channels;
    const bool dropAlpha = from == 4 && to == 4 && img->srcChannels == 4 && f.srcChannels == 3;
    if (from != to || dropAlpha) {
        auto out = std::make_shared<Image>();
        out->Allocate(img->width, img->height, f.srcChannels, f.type, f.bitDepth);
        const size_t b = BytesPerSample(f.type);
        const float one = 1.0f;
        const uint16_t full = 65535;
        const uint8_t full8 = 255;
        const void* opaque = f.type == PixelType::F32 ? static_cast<const void*>(&one) : f.type == PixelType::U16 ? static_cast<const void*>(&full) : &full8;
        // sample c of the result: which of the part's, -1 opaque
        int pick[4] = {0, 1, 2, 3};
        const bool alphaIn = img->srcChannels == 2 || img->srcChannels == 4;
        if (to == 2) pick[1] = alphaIn ? int(from) - 1 : -1;
        if (to == 4) {
            if (from <= 2) pick[1] = pick[2] = 0;
            pick[3] = alphaIn && f.srcChannels == 4 ? int(from) - 1 : -1;
        }
        ParallelRange(img->height, 64, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1; ++y) {
                const uint8_t* s = img->Row(uint32_t(y));
                uint8_t* d = out->Row(uint32_t(y));
                for (uint32_t x = 0; x < img->width; ++x, s += from * b, d += to * b)
                    for (uint32_t c = 0; c < to; ++c) std::memcpy(d + c * b, pick[c] < 0 ? opaque : s + size_t(pick[c]) * b, b);
            }
        });
        out->decoder = img->decoder;
        out->details = img->details;
        out->format = img->format;
        img = std::move(out);
    }
    img->channels = f.channels;
    img->srcChannels = f.srcChannels;
    img->bitDepth = f.bitDepth;
    img->isGray = f.isGray;
    img->cmyk = f.cmyk;
    img->color = f.color;
    return img;
}

// x, y, w, h of a level of the file, w x h pixels whatever its size rounded to (past its edge the last ones again).
ImagePtr TiffTiles::ReadNative(const Native& n, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel)
{
    uint32_t cx = std::min(x, n.level.w - 1), cy = std::min(y, n.level.h - 1);
    uint32_t cw = std::min(uint32_t(std::min<uint64_t>(uint64_t(x) + w, n.level.w)) - std::min(x, n.level.w), n.level.w - cx);
    uint32_t ch = std::min(uint32_t(std::min<uint64_t>(uint64_t(y) + h, n.level.h)) - std::min(y, n.level.h), n.level.h - cy);
    cw = std::max(cw, 1u);
    ch = std::max(ch, 1u);
    const uint32_t wantX = cx, wantY = cy, wantW = cw, wantH = ch;
    ImagePtr part;
    {
        Buffer tiff;
        if (!parts_.Cut(page_, n.level, cx, cy, cw, ch, tiff, err)) return nullptr;
        if (cancel && *cancel) { err = "cancelled"; return nullptr; }
        DecodeOptions opt;
        opt.part = true;
        opt.cancel = cancel;
        opt.jpegPath = opt.j2kPath = CpuGpu::ForceCpu;
        opt.igpu = false;
        opt.memoryBudget = ~uint64_t(0);
        part = std::make_shared<Image>();
        if (!DecodeTiffPage(tiff.data(), tiff.size(), 0, *part, err, 0, bands_, &opt)) return nullptr;
    }
    if (part->width != cw || part->height != ch) { err = "TIFF: a part of another size than asked for"; return nullptr; }
    if (cx == x && cy == y && cw == w && ch == h) return Fitted(std::move(part), err);
    // cut to what was asked for
    auto out = std::make_shared<Image>();
    out->Shape(w, h, part->srcChannels, part->type, part->bitDepth);
    out->channels = part->channels;
    out->isGray = part->isGray;
    out->cmyk = part->cmyk;
    out->decoder = part->decoder;
    out->details = part->details;
    out->pixels.Resize(out->TotalBytes());
    const size_t pb = part->PixelBytes(), left = size_t(wantX - cx) * pb, n0 = size_t(wantW) * pb;
    ParallelRange(h, 64, [&](size_t y0, size_t y1) {
        for (size_t r = y0; r < y1; ++r) {
            const uint8_t* s = part->Row(wantY - cy + std::min(uint32_t(r), wantH - 1)) + left;
            uint8_t* d = out->Row(uint32_t(r));
            std::memcpy(d, s, n0);
            for (uint32_t c = wantW; c < w; ++c) std::memcpy(d + size_t(c) * pb, d + n0 - pb, pb);
        }
    });
    part.reset();
    return Fitted(std::move(out), err);
}

// x, y, w, h of the page as stored, reduced 2^shift times.
ImagePtr TiffTiles::ReadStored(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel,
                               Progress* progress)
{
    const Native& n = NativeFor(shift);
    if (n.shift == shift) {
        ImagePtr img = ReadNative(n, x, y, w, h, err, cancel);
        if (img && progress) progress->Add(uint64_t(w) * h);
        return img;
    }
    // From a finer level, in blocks of whole strips / tiles of it.
    const uint32_t d = shift - n.shift, f = 1u << d;
    const uint32_t lw = Halved(w_, n.shift), lh = Halved(h_, n.shift);
    const auto stepOf = [&](uint32_t align, uint64_t most) {
        const uint64_t unit = std::lcm<uint64_t>(std::max(align, 1u), f) / f;  // (pixels of the result)
        return uint32_t(std::clamp<uint64_t>(most / (unit * f), 1, (uint64_t(1) << 30) / unit) * unit);
    };
    const uint64_t srcW = std::min<uint64_t>(uint64_t(w) * f, lw);
    const uint32_t stepX = n.grid.rowsWhole || srcW * n.grid.alignY <= kMostSource ? w : stepOf(n.grid.alignX, std::max<uint64_t>(1, kMostSource / std::max(n.grid.alignY, f)));
    const uint32_t stepY = stepOf(n.grid.alignY, std::max<uint64_t>(1, kMostSource / std::max<uint64_t>(1, std::min<uint64_t>(srcW, uint64_t(stepX) * f))));
    ImagePtr out;
    for (uint32_t oy = y; oy < y + h;) {
        const uint32_t ey = uint32_t(std::min<uint64_t>(uint64_t(y) + h, (uint64_t(oy) / stepY + 1) * stepY));
        for (uint32_t ox = x; ox < x + w;) {
            const uint32_t ex = stepX >= w ? x + w : uint32_t(std::min<uint64_t>(uint64_t(x) + w, (uint64_t(ox) / stepX + 1) * stepX));
            if (cancel && *cancel) { err = "cancelled"; return nullptr; }
            const uint32_t sx = uint32_t(std::min<uint64_t>(uint64_t(ox) * f, lw - 1)), sy = uint32_t(std::min<uint64_t>(uint64_t(oy) * f, lh - 1));
            uint32_t sw = uint32_t(std::min<uint64_t>(uint64_t(ex) * f, lw)) - sx, sh = uint32_t(std::min<uint64_t>(uint64_t(ey) * f, lh)) - sy;
            ImagePtr src = ReadNative(n, sx, sy, sw, sh, err, cancel);
            if (!src) return nullptr;
            if (!out) {
                out = std::make_shared<Image>();
                out->Shape(w, h, src->srcChannels, src->type, src->bitDepth);
                out->channels = src->channels;
                out->isGray = src->isGray;
                out->cmyk = src->cmyk;
                out->color = src->color;
                out->decoder = src->decoder;
                out->details = src->details;
                out->pixels.Resize(out->TotalBytes());
            } else if (src->channels != out->channels || src->type != out->type) {
                err = "TIFF: parts with other samples than the others";
                return nullptr;
            }
            // by 4, by 4 ... and by 2, the last into its place
            const size_t pb = src->PixelBytes();
            uint8_t* to = out->Row(oy - y) + size_t(ox - x) * pb;
            Buffer tmp;
            const uint8_t* s = src->pixels.data();
            for (uint32_t left = d; left;) {
                const uint32_t by = left >= 2 ? 4 : 2;
                left -= by == 4 ? 2 : 1;
                const uint32_t dw = (sw + by - 1) / by, dh = (sh + by - 1) / by;
                if (!left) {
                    ReduceBlock(src->type, src->channels, by, s, size_t(sw) * pb, sw, sh, to, out->RowBytes());
                } else {
                    Buffer next{size_t(dw) * dh * pb};
                    ReduceBlock(src->type, src->channels, by, s, size_t(sw) * pb, sw, sh, next.data(), size_t(dw) * pb);
                    tmp = std::move(next);
                    s = tmp.data();
                }
                sw = dw;
                sh = dh;
            }
            if (progress) progress->Add(uint64_t(ex - ox) * (ey - oy));
            ox = ex;
        }
        oy = ey;
    }
    return out;
}

std::shared_ptr<Image> TiffTiles::Read(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel,
                                       Progress* progress)
{
    try {
        const uint32_t lw = Halved(w_, shift), lh = Halved(h_, shift);
        const bool swaps = OrientationSwaps(orient_);
        if (!w || !h || uint64_t(x) + w > (swaps ? lh : lw) || uint64_t(y) + h > (swaps ? lw : lh)) { err = "TIFF: a part outside the image"; return nullptr; }
        // The rectangle as stored: the orientation's corners.
        double ax, ay, bx, by;
        OrientedToImage(orient_, lw, lh, x, y, ax, ay);
        OrientedToImage(orient_, lw, lh, double(x) + w, double(y) + h, bx, by);
        const uint32_t sx = uint32_t(std::lround(std::min(ax, bx))), sy = uint32_t(std::lround(std::min(ay, by)));
        ImagePtr img = ReadStored(shift, sx, sy, swaps ? h : w, swaps ? w : h, err, cancel, progress);
        if (img) ApplyOrientation(*img, orient_);
        return img;
    } catch (const std::bad_alloc&) {
        err = "not enough memory for a part of the picture";
    } catch (const std::exception& ex) {
        err = ex.what();
    }
    return nullptr;
}

std::shared_ptr<Image> TiffTiles::Base(uint64_t mostBytes, bool fromCopy, uint32_t& shift, std::string& err, const std::atomic<bool>* cancel,
                                       Progress* progress)
{
    // The bytes of a pixel: a small part's (its corner's strip or tile).
    uint64_t perPixel = 0;
    {
        const Native& n = natives_.back();
        ImagePtr corner = ReadNative(n, 0, 0, std::min(16u, n.level.w), std::min(16u, n.level.h), err, cancel);
        if (!corner) return nullptr;
        perPixel = corner->PixelBytes();
    }
    uint32_t s = 0;
    while (s < 23 && uint64_t(Halved(w_, s)) * Halved(h_, s) * perPixel > mostBytes) ++s;
    // An overview as it is, up to three halvings smaller than that, unless the level below it would then be made of far more
    // pixels than are shown: else the picture is made of the finer level, all of it read.
    for (const Native& n : natives_)
        if (n.shift >= s && n.shift <= s + 3) {
            const uint32_t finer = n.shift ? NativeFor(n.shift - 1).shift : 0;
            if (n.shift <= finer + 5) s = n.shift;
            break;
        }
    if (fromCopy && (!s || NativeFor(s).shift != s)) { err = "no overview that will do"; return nullptr; }
    shift = s;
    const uint32_t bw = Halved(w_, s), bh = Halved(h_, s);
    if (progress) progress->SetTotal(uint64_t(bw) * bh);
    const double t0 = NowMs();
    ImagePtr img = Read(s, 0, 0, OrientationSwaps(orient_) ? bh : bw, OrientationSwaps(orient_) ? bw : bh, err, cancel, progress);
    if (!img) return nullptr;
    // (what the whole page's decode does with its pixels: no colour, no channels for it)
    if (const uint32_t photo = parts_.Photometric(page_.full.dir); photo <= 1 || photo == 3) CollapseGrayRGB(*img);
    Log("TIFF: %ux%u reduced by %u, %s, in %.1f ms", w_, h_, 1u << s, NativeFor(s).shift == s ? "from its overview" : "made from its pixels", NowMs() - t0);
    return img;
}

}  // namespace

std::shared_ptr<TileReader> OpenTiffTiles(const std::wstring& path, const uint8_t* data, size_t size, uint32_t page, uint32_t bands, std::string& why)
{
    auto t = std::make_shared<TiffTiles>();
    if (!t->Open(path, data, size, page, bands, why)) return nullptr;
    return t;
}

} // namespace deneb
