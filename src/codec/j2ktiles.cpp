// An HTJ2K picture too large for the memory, a part at a time (Image::tiles). Where each code block lies in the file is noted
// once, from the packet headers; a part then takes the code blocks under it alone, of the resolutions it needs, read from the
// file and decoded by OpenJPH's block decoder (ojph_deneb.h), and their wavelet inverted here over the part and the few samples
// around it that its pixels depend on. So a file of one huge tile is read in parts as one of many tiles is, and the wavelet's
// own resolutions are the picture reduced 2, 4, 8 ... times. The pixels are those of the whole decode (codec/jpeg2000.cpp),
// bit for bit: the arithmetic is OpenJPH's, in its order (deneb-cli tiles compares them).
#include "codec/codec.h"
#include "codec/j2kstream.h"
#include "codec/sharedfile.h"
#include "util.h"

#include <openjph/ojph_codestream.h>
#include <openjph/ojph_deneb.h>
#include <openjph/ojph_file.h>
#include <openjph/ojph_params.h>

#include <immintrin.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

// A multiplication and an addition stay two roundings, as in OpenJPH's kernels.
#if defined(_MSC_VER) && !defined(__clang__)
#pragma fp_contract(off)
#else
#pragma STDC FP_CONTRACT OFF
#endif

namespace deneb {

namespace {

namespace od = ojph::deneb;

constexpr uint32_t kBaseShift = 3;                      // the picture kept in memory: at 1/8, or smaller
constexpr uint64_t kMostBase = uint64_t(512) << 20;     // ... and of no more bytes than this
constexpr uint32_t kCellW = 4096, kCellH = 1024;        // a part is put together of cells of at most this
constexpr uint64_t kSmallCell = uint64_t(1200) * 1200;  // pixels of one that is one of the viewer's tiles
constexpr uint64_t kWorking = uint64_t(256) << 20;      // most memory the cells made side by side take
constexpr uint64_t kMostSource = uint64_t(16) << 20;    // pixels of the coarsest resolution read at once to reduce further
constexpr size_t kRunBytes = 256 << 10, kRunGap = 16 << 10;  // code blocks read at once: near each other in the file
constexpr size_t kMostSpare = 48 << 20;                 // work memory kept for the next part: of a cell of up to this
constexpr size_t kPad = 64;                             // the block decoder reads a few bytes around a block's own
constexpr uint64_t kOwned = uint64_t(1) << 63;          // a block's bytes are not in the file as they lie: in Tile::owned

uint32_t Halved(uint32_t v, uint32_t shift) { return uint32_t((uint64_t(v) + (uint64_t(1) << shift) - 1) >> shift); }

// A code block: where its bytes are in the file, and where it goes in its subband.
struct Coded {
    uint64_t at = 0;
    uint32_t len[2] = {0, 0};
    uint32_t x = 0, y = 0;
    uint16_t w = 0, h = 0;
    uint8_t passes = 0, msbs = 0;  // passes 0: all zero
};

struct Tile {
    od::layout l;                    // without its blocks
    std::vector<Coded> blocks;       // as l.blocks were
    std::vector<uint32_t> cols;      // by band: its blocks in a row
    std::vector<uint8_t> owned;
};

struct Rect {
    uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    uint32_t W() const { return x1 - x0; }
    uint32_t H() const { return y1 - y0; }
    bool Empty() const { return x1 <= x0 || y1 <= y0; }
};

// A codestream (or one of its tiles as a codestream of its own) for OpenJPH to read the headers of: the code blocks' bytes are
// handed out where they lie, never touched.
class HeaderInfile final : public ojph::infile_base {
public:
    HeaderInfile(const TileStream& t, const uint8_t* base)
    {
        for (const auto& sg : t.segs) {
            parts_.push_back({sg.owned ? t.owned.data() + sg.off : base + sg.off, sg.n, total_, sg.owned});
            total_ += sg.n;
        }
    }
    const ojph::ui8* deneb_direct(size_t size, size_t, size_t) override
    {
        if (pos_ >= total_) return nullptr;
        const Part& p = At();
        const size_t in = pos_ - p.start;
        if (p.owned || p.n - in < size) return nullptr;
        pos_ += size;
        return p.p + in;
    }
    size_t read(void* dst, size_t size) override
    {
        size_t done = 0;
        while (done < size && pos_ < total_) {
            const Part& p = At();
            const size_t in = pos_ - p.start, k = std::min(size - done, p.n - in);
            std::memcpy(static_cast<uint8_t*>(dst) + done, p.p + in, k);
            done += k;
            pos_ += k;
        }
        return done;
    }
    int seek(ojph::si64 offset, enum infile_base::seek origin) override
    {
        const ojph::si64 np = offset + (origin == OJPH_SEEK_SET ? 0 : origin == OJPH_SEEK_CUR ? ojph::si64(pos_) : ojph::si64(total_));
        if (np < 0 || np > ojph::si64(total_)) return -1;
        pos_ = size_t(np);
        return 0;
    }
    ojph::si64 tell() override { return ojph::si64(pos_); }
    bool eof() override { return pos_ >= total_; }

private:
    struct Part {
        const uint8_t* p;
        size_t n, start;
        bool owned;
    };
    const Part& At()
    {
        while (at_ && pos_ < parts_[at_].start) --at_;
        while (at_ + 1 < parts_.size() && pos_ >= parts_[at_ + 1].start) ++at_;
        return parts_[at_];
    }
    std::vector<Part> parts_;
    size_t total_ = 0, pos_ = 0, at_ = 0;
};

ojph::ui32* Scratch()
{
    struct S {
        ojph::ui32* p = nullptr;
        ~S() { _aligned_free(p); }
    };
    thread_local S s;
    if (!s.p) s.p = static_cast<ojph::ui32*>(_aligned_malloc(od::scratch_elements() * sizeof(ojph::ui32), 64));
    if (!s.p) throw std::bad_alloc();
    return s.p;
}

// ---- the wavelet, synthesis (OpenJPH's gen_rev_* and gen_irv_*: its vector kernels give the same)

// One lifting step on n samples: d by its neighbours s and t.
void Lift(const od::lifting& st, int32_t* d, const int32_t* s, const int32_t* t, uint32_t n)
{
    const int32_t a = st.a, b = st.b;
    const int e = int(st.e);
    if (a == 1) for (uint32_t i = 0; i < n; ++i) d[i] -= (b + s[i] + t[i]) >> e;
    else if (a == -1 && b == 1 && e == 1) for (uint32_t i = 0; i < n; ++i) d[i] += (s[i] + t[i]) >> 1;
    else for (uint32_t i = 0; i < n; ++i) d[i] -= (b + a * (s[i] + t[i])) >> e;
}
void Lift(const od::lifting& st, float* d, const float* s, const float* t, uint32_t n)
{
    const float a = st.fa;
    for (uint32_t i = 0; i < n; ++i) d[i] -= a * (s[i] + t[i]);
}
void Gain(int32_t*, float, uint32_t) {}
void Gain(float* d, float k, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i) d[i] *= k;
}
int32_t HalfOf(int32_t v) { return v >> 1; }
float HalfOf(float v) { return v * 0.5f; }

// A row of w samples from x0 on of its low-pass and its high-pass ones (both changed, one sample beyond each end too). single:
// the row has no other samples.
template <class T> void Horizontal(const od::comp& c, T* dst, T* low, T* high, uint32_t x0, uint32_t w, bool single)
{
    if (single) {
        *dst = x0 & 1 ? HalfOf(*high) : *low;
        return;
    }
    bool even = !(x0 & 1);
    uint32_t nl = (w + (even ? 1 : 0)) >> 1, nh = w - nl;
    Gain(low, c.K, nl);
    Gain(high, 1.0f / c.K, nh);
    T *aug = low, *oth = high;
    bool ev = even;
    for (const od::lifting& st : c.steps) {
        oth[-1] = oth[0];
        oth[nh] = oth[nh - 1];
        const T* sp = oth + (ev ? 0 : 1);
        Lift(st, aug, sp - 1, sp, nl);
        std::swap(aug, oth);
        std::swap(nl, nh);
        ev = !ev;
    }
    uint32_t i = 0;
    if (!even) {
        dst[0] = high[0];
        ++high;
        i = 1;
    }
    for (; i + 1 < w; i += 2) {
        dst[i] = *low++;
        dst[i + 1] = *high++;
    }
    if (i < w) dst[i] = *low;
}

// The columns c0 .. c1 of h rows from y0 on, in place, each step a row behind the one before it: every row passes the cache once.
template <class T> void Vertical(const od::comp& c, T* rows, size_t pitch, uint32_t c0, uint32_t c1, uint32_t y0, uint32_t h, bool single)
{
    const uint32_t n = c1 - c0;
    const auto row = [&](uint32_t i) { return rows + size_t(i) * pitch + c0; };
    if (single) {
        if (y0 & 1)
            for (uint32_t i = 0; i < n; ++i) row(0)[i] = HalfOf(row(0)[i]);
        return;
    }
    const float K = c.K, inv = 1.0f / c.K;
    const uint32_t steps = uint32_t(c.steps.size());
    uint32_t scaled = 0;
    for (uint32_t t = 0; t < h + steps; ++t) {
        for (; scaled < h && scaled <= t + 1; ++scaled) Gain(row(scaled), (y0 + scaled) & 1 ? inv : K, n);
        for (uint32_t j = 0; j < steps && j <= t; ++j) {
            const uint32_t i = t - j;
            if (i >= h || ((y0 + i + j) & 1)) continue;
            Lift(c.steps[j], row(i), row(i ? i - 1 : 1), row(i + 1 < h ? i + 1 : i - 1), n);
        }
    }
}

// ---- colour and samples (OpenJPH's *_rct_backward, *_ict_backward, *_irv_convert_to_integer)

void InverseRct(int32_t* a, int32_t* b, int32_t* c, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i) {
        const int32_t y = a[i], cb = b[i], cr = c[i], g = y - ((cb + cr) >> 2);
        a[i] = cr + g;
        b[i] = g;
        c[i] = cb + g;
    }
}
void InverseIct(float* a, float* b, float* c, uint32_t n)
{
    constexpr float kR = 0.299f, kG = 0.587f, kB = 0.114f;
    constexpr float cb2g = float(2.0 * double(kB) * (1.0 - double(kB)) / double(kG)), cr2g = float(2.0 * double(kR) * (1.0 - double(kR)) / double(kG));
    constexpr float cb2b = float(2.0 * (1.0 - double(kB))), cr2r = float(2.0 * (1.0 - double(kR)));
    for (uint32_t i = 0; i < n; ++i) {
        const float y = a[i], cb = b[i], cr = c[i];
        const float g = y - cr2g * cr;
        a[i] = y + cr2r * cr;
        b[i] = g - cb2g * cb;
        c[i] = y + cb2b * cb;
    }
}
void ToSamples(int32_t* d, uint32_t n, uint32_t bits)
{
    const int32_t half = int32_t(1u << (bits - 1));
    for (uint32_t i = 0; i < n; ++i) d[i] += half;
}
// (in place: the samples are integers after it. n up to a multiple of 8 is written)
void ToSamples(float* d, uint32_t n, uint32_t bits)
{
    const float lim = float(1u << (bits - 1));
    const __m256 mul = _mm256_set1_ps(float(uint64_t(1) << bits)), lo = _mm256_set1_ps(-lim), hi = _mm256_set1_ps(lim), top = _mm256_set1_ps(lim - 1);
    const __m256i half = _mm256_set1_epi32(int32_t(1u << (bits - 1)));
    for (uint32_t i = 0; i < n; i += 8) {
        __m256 t = _mm256_max_ps(_mm256_mul_ps(_mm256_loadu_ps(d + i), mul), lo);
        t = _mm256_blendv_ps(top, t, _mm256_cmp_ps(t, hi, _CMP_LT_OQ));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(d + i), _mm256_add_epi32(_mm256_cvtps_epi32(t), half));
    }
}

// Calls fn(i) for i below n: one after another, or on the pool.
template <class F> void Each(bool serial, size_t n, const F& fn)
{
    if (serial) for (size_t i = 0; i < n; ++i) fn(i);
    else ParallelFor(n, fn);
}

class J2kTiles final : public TileReader {
public:
    bool Open(const std::wstring& path, const uint8_t* data, size_t size, std::string& why, const std::atomic<bool>* cancel);

    uint32_t Width() const override { return OrientationSwaps(orient_) ? h_ : w_; }
    uint32_t Height() const override { return OrientationSwaps(orient_) ? w_ : h_; }
    std::shared_ptr<Image> Read(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel,
                                Progress* progress) override;
    bool RowsWhole(uint32_t) const override { return false; }
    std::shared_ptr<Image> Base(uint64_t mostBytes, bool fromCopy, uint32_t& shift, std::string& err, const std::atomic<bool>* cancel,
                                Progress* progress) override;
    void Turn(int orientation) override { orient_ = ComposeOrientation(orient_, orientation); }
    void SetFormat(const Image& of) override
    {
        srcChannels_ = of.srcChannels;  // (an alpha that hides nothing: left out)
        channels_ = of.channels;
        bitDepth_ = of.bitDepth;
        gray_ = of.isGray;
        color_ = of.color;
    }

private:
    struct Cell {
        size_t tile;
        Rect r;  // of the resolution, in its own coordinates
    };
    bool Describe(const TileStream& s, const uint8_t* cs, size_t csSize, Tile& t, std::string& why) const;
    std::shared_ptr<Image> Shaped(uint32_t w, uint32_t h) const;
    ImagePtr ReadLevel(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel, Progress* progress) const;
    ImagePtr ReadStored(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel, Progress* progress) const;
    template <class T> bool Decode(const Cell& cell, uint32_t res, uint8_t* dst, size_t pitch, bool serial, const std::atomic<bool>* cancel, std::string& err) const;

    // The memory a part is put together in, kept for the next: its fresh pages would cost as much as the arithmetic done in it.
    struct Work {
        const J2kTiles& t;
        Buffer mem;
        Work(const J2kTiles& of, size_t bytes) : t(of)
        {
            {
                std::lock_guard lk(t.spareM_);
                if (!t.spare_.empty()) {
                    mem = std::move(t.spare_.back());
                    t.spare_.pop_back();
                }
            }
            mem.Resize(bytes);
        }
        ~Work()
        {
            if (mem.size() > kMostSpare) return;
            std::lock_guard lk(t.spareM_);
            if (t.spare_.size() < t.spares_) t.spare_.push_back(std::move(mem));
        }
    };
    mutable std::mutex spareM_;
    mutable std::vector<Buffer> spare_;
    size_t spares_ = 1;  // ... so many: one for each GB that was free, at most as many as TileFetcher reads at once

    SharedFile file_;
    uint64_t csAt_ = 0;                 // the codestream in the file
    std::vector<Tile> tiles_;
    uint32_t w_ = 0, h_ = 0, xo_ = 0, yo_ = 0, levels_ = 0, prec_ = 8;
    bool reversible_ = true;
    PixelType type_ = PixelType::U8;
    uint32_t srcChannels_ = 1, channels_ = 1, bitDepth_ = 8;
    bool gray_ = true;
    ColorInfo color_;
    int orient_ = 1;
};

// What the headers say already: whether its parts can be read.
bool HeadersAllow(const J2kInfo& info, std::string& why)
{
    if (!info.ht) { why = "not HTJ2K"; return false; }
    if (info.palette) { why = "a palette"; return false; }
    if (!info.nc || info.nc > 16) { why = "too many components"; return false; }
    for (uint32_t c = 0; c < info.nc; ++c) {
        if (info.dx[c] != 1 || info.dy[c] != 1) { why = "subsampled components"; return false; }
        if (info.sgnd[c] || info.prec[c] > 16) { why = "signed samples, or of more than 16 bits"; return false; }
    }
    // (else a resolution's pixels are not the picture's 2^n x 2^n blocks from its corner on)
    if (info.levels < 0 || info.levels > 32 || info.xo % (uint64_t(1) << info.levels) || info.yo % (uint64_t(1) << info.levels)) { why = "an image offset"; return false; }
    return true;
}

bool J2kTiles::Describe(const TileStream& s, const uint8_t* cs, size_t csSize, Tile& t, std::string& why) const
{
    HeaderInfile in(s, cs);
    ojph::codestream code;
    code.read_headers(&in);
    code.set_planar(false);
    code.create();
    if (!od::describe(code, t.l, why)) return false;
    t.blocks.resize(t.l.blocks.size());
    for (size_t i = 0; i < t.blocks.size(); ++i) {
        const od::block& b = t.l.blocks[i];
        Coded& c = t.blocks[i];
        c.x = b.x;
        c.y = b.y;
        c.w = uint16_t(b.w);
        c.h = uint16_t(b.h);
        if (!b.data) continue;
        c.len[0] = b.pass_length[0];
        c.len[1] = b.pass_length[1];
        c.passes = uint8_t(b.num_passes);
        c.msbs = uint8_t(b.missing_msbs);
        const size_t n = size_t(c.len[0]) + c.len[1];
        const uintptr_t p = uintptr_t(b.data), lo = uintptr_t(cs);
        if (p >= lo && p - lo <= csSize && n <= csSize - (p - lo)) {
            c.at = csAt_ + (p - lo);
        } else {  // OpenJPH's own copy, gone with the codestream
            c.at = kOwned | t.owned.size();
            t.owned.insert(t.owned.end(), b.data, b.data + n);
        }
    }
    t.cols.resize(t.l.bands.size());
    for (size_t k = 0; k < t.cols.size(); ++k) {
        const od::band& b = t.l.bands[k];
        uint32_t n = 0;
        while (n < b.num_blocks && t.blocks[b.first_block + n].y == t.blocks[b.first_block].y) ++n;
        t.cols[k] = n;
    }
    std::vector<od::block>().swap(t.l.blocks);
    code.close();
    return true;
}

bool J2kTiles::Open(const std::wstring& path, const uint8_t* data, size_t size, std::string& why, const std::atomic<bool>* cancel)
{
    const double t0 = NowMs();
    spares_ = size_t(std::clamp<uint64_t>(FreeMemory() >> 30, 1, 6));
    if (!file_.Open(path)) { why = "the file cannot be opened again"; return false; }
    // (what was decoded may have come out of a .gz, or the file may be another by now)
    uint8_t head[4096];
    const size_t n = std::min(size, sizeof(head));
    if (file_.size != size || !file_.ReadAt(0, head, n) || std::memcmp(head, data, n)) { why = "not the file at its path"; return false; }
    J2kInfo info;
    if (!ParseJ2k(data, size, info, why) || !HeadersAllow(info, why)) return false;
    csAt_ = uint64_t(info.cs - data);
    w_ = info.width;
    h_ = info.height;
    xo_ = info.xo;
    yo_ = info.yo;
    levels_ = uint32_t(info.levels);
    reversible_ = info.reversible;
    prec_ = 0;
    for (uint32_t c = 0; c < info.nc; ++c) prec_ = std::max(prec_, info.prec[c]);
    type_ = J2kPixelType(prec_, false);
    Image shape;
    shape.Shape(w_, h_, std::min(info.nc, 4u), type_, prec_);
    SetFormat(shape);

    std::vector<TileStream> streams;
    if (uint64_t(info.tilesX) * info.tilesY > 1) {
        if (!SplitTiles(info.cs, info.csSize, streams)) { why = "its tiles cannot be told apart"; return false; }
    } else {
        streams.resize(1);
        streams[0].segs.push_back({false, 0, info.csSize});
    }
    tiles_.resize(streams.size());
    std::atomic<bool> bad{false};
    std::mutex m;
    ParallelFor(streams.size(), [&](size_t i) {
        if (bad) return;
        std::string e;
        bool ok = false;
        try {
            Tile& t = tiles_[i];
            if (cancel && *cancel) {
                e = "cancelled";
            } else if (Describe(streams[i], info.cs, info.csSize, t, e)) {
                ok = t.l.tiles.size() == 1 && t.l.comps.size() == info.nc;
                for (const od::comp& c : t.l.comps) {
                    ok = ok && c.decomps == levels_ && c.reversible == reversible_ && !c.is_signed && !c.nlt_type3 && !c.downsampled &&
                         c.levels.size() == size_t(levels_) + 1 && (!levels_ || (c.steps.size() >= 1 && c.steps.size() <= 8)) && c.bit_depth <= 16;
                    for (size_t r = 1; ok && r < c.levels.size(); ++r) ok = c.levels[r].horz && c.levels[r].vert;
                }
                for (const od::band& b : t.l.bands) ok = ok && !b.wide && b.reversible == reversible_;
                if (!ok) e = "coded in an unusual way";
            }
        } catch (const std::exception& ex) {
            e = std::string("OpenJPH: ") + ex.what();
        } catch (...) {
            e = "OpenJPH: its headers cannot be read";
        }
        if (ok) return;
        std::lock_guard lk(m);
        if (!bad.exchange(true)) why = e;
    });
    if (bad) return false;
    size_t blocks = 0;
    for (const Tile& t : tiles_) blocks += t.blocks.size();
    Log("jpeg 2000 in tiles: %ux%u, %zu tiles, %u levels, %zu code blocks noted (%.1f MB) in %.1f ms", w_, h_, tiles_.size(), levels_, blocks,
        blocks * sizeof(Coded) / 1048576.0, NowMs() - t0);
    return true;
}

std::shared_ptr<Image> J2kTiles::Shaped(uint32_t w, uint32_t h) const
{
    auto out = std::make_shared<Image>();
    out->Shape(w, h, srcChannels_, type_, bitDepth_);
    out->channels = channels_;
    out->isGray = gray_;
    out->color = color_;
    out->decoder = "OpenJPH (CPU)";
    out->pixels.Resize(out->TotalBytes());
    return out;
}

// The pixels of a cell of one tile at a resolution, to dst (T: int32_t for a lossless codestream, float for a lossy one).
template <class T>
bool J2kTiles::Decode(const Cell& cell, uint32_t res, uint8_t* dst, size_t pitch, bool serial, const std::atomic<bool>* cancel, std::string& err) const
{
    const Tile& t = tiles_[cell.tile];
    const od::tile& tl = t.l.tiles[0];
    const uint32_t nc = std::min(srcChannels_, uint32_t(t.l.comps.size()));

    // Each resolution from the wanted one down: the samples needed of it, and those the wavelet is inverted over for them (so
    // many more on each side as there are lifting steps: what lies at the edge of that comes out wrong, and is not used).
    struct Level {
        Rect want, over;             // of the resolution
        Rect band[3];                // of its HL, LH, HH
        size_t at[3] = {}, out = 0;  // in a component's samples: its bands, the resolution
        size_t pb[3] = {}, po = 0;   // rows apart
        uint32_t w = 0, h = 0;       // the resolution's own size
    };
    std::vector<Level> lv(size_t(res) + 1);
    size_t samples = 0;
    const auto place = [&](uint32_t w, uint32_t h, size_t& at, size_t& p) {  // (8 samples free on each side of a row)
        p = (size_t(w) + 16 + 7) & ~size_t(7);
        at = samples + 8;
        samples += p * h;
    };
    const od::comp& c0 = t.l.comps[0];
    Rect want = cell.r;
    for (uint32_t r = res + 1; r-- > 0;) {
        Level& l = lv[r];
        const od::level& ol = c0.levels[r];
        l.want = l.over = want;
        l.w = ol.w;
        l.h = ol.h;
        if (r) {
            const uint32_t m = uint32_t(c0.steps.size());
            l.over.x0 = std::max(ol.x0, want.x0 - std::min(want.x0, m));
            l.over.y0 = std::max(ol.y0, want.y0 - std::min(want.y0, m));
            l.over.x1 = std::min(ol.x0 + ol.w, want.x1 + m);
            l.over.y1 = std::min(ol.y0 + ol.h, want.y1 + m);
            const Rect& o = l.over;
            const uint32_t lx0 = (o.x0 + 1) / 2, lx1 = (o.x1 + 1) / 2, ly0 = (o.y0 + 1) / 2, ly1 = (o.y1 + 1) / 2;
            const uint32_t hx0 = o.x0 / 2, hx1 = o.x1 / 2, hy0 = o.y0 / 2, hy1 = o.y1 / 2;
            l.band[0] = {hx0, ly0, hx1, ly1};
            l.band[1] = {lx0, hy0, lx1, hy1};
            l.band[2] = {hx0, hy0, hx1, hy1};
            for (int b = 0; b < 3; ++b) place(l.band[b].W(), l.band[b].H(), l.at[b], l.pb[b]);
            want = {lx0, ly0, lx1, ly1};
        }
        place(l.over.W(), l.over.H(), l.out, l.po);
    }
    static_assert(sizeof(T) == 4);
    Work work(*this, samples * nc * sizeof(T));
    T* const all = reinterpret_cast<T*>(work.mem.data());

    // The code blocks under those, in the order of the file.
    struct Item {
        const Coded* b;
        T* to;                      // the band's samples in memory
        uint32_t band, bx, by;      // ... and where they start in it
        uint32_t bw, bh, pitch;
    };
    std::vector<Item> items;
    for (uint32_t c = 0; c < nc; ++c) {
        const od::comp& oc = t.l.comps[c];
        for (uint32_t r = 0; r <= res; ++r) {
            const Level& l = lv[r];
            for (int k = r ? 0 : 2; k < 3; ++k) {
                const Rect& w = r ? l.band[k] : l.over;
                const uint32_t bi = oc.levels[r].band[r ? k + 1 : 0];
                if (w.Empty()) continue;
                if (bi == ~0u) { err = "a subband is missing"; return false; }
                const od::band& b = t.l.bands[bi];
                const Coded* first = t.blocks.data() + b.first_block;
                const uint32_t cols = t.cols[bi], rows = cols ? b.num_blocks / cols : 0;
                if (w.x0 < b.x0 || w.y0 < b.y0 || w.x1 > b.x0 + b.w || w.y1 > b.y0 + b.h || !cols) { err = "a subband of another size"; return false; }
                const uint32_t x0 = w.x0 - b.x0, y0 = w.y0 - b.y0, x1 = w.x1 - b.x0, y1 = w.y1 - b.y0;
                uint32_t i0 = 0, j0 = 0;
                while (i0 + 1 < cols && first[i0 + 1].x <= x0) ++i0;
                while (j0 + 1 < rows && first[size_t(j0 + 1) * cols].y <= y0) ++j0;
                T* to = all + samples * c + (r ? l.at[k] : l.out);
                const size_t p = r ? l.pb[k] : l.po;
                for (uint32_t j = j0; j < rows && first[size_t(j) * cols].y < y1; ++j)
                    for (uint32_t i = i0; i < cols && first[i].x < x1; ++i)
                        items.push_back({first + size_t(j) * cols + i, to, bi, x0, y0, x1 - x0, y1 - y0, uint32_t(p)});
            }
        }
    }
    const auto place0 = [](const Item& i) { return i.b->passes ? i.b->at : 0; };
    std::sort(items.begin(), items.end(), [&](const Item& a, const Item& b) { return place0(a) < place0(b); });
    std::vector<size_t> runs{0};
    {
        uint64_t start = 0, end = 0;
        for (size_t i = 0; i < items.size(); ++i) {
            const uint64_t at = place0(items[i]), n = items[i].b->passes ? uint64_t(items[i].b->len[0]) + items[i].b->len[1] : 0;
            const bool apart = i > runs.back() && (at > end + kRunGap || at + n > start + kRunBytes || i - runs.back() >= 256 || ((at ^ start) & kOwned));
            if (apart) runs.push_back(i);
            if (apart || i == runs.back()) start = end = at;
            end = std::max(end, at + n);
        }
        if (!items.empty()) runs.push_back(items.size());
    }

    std::atomic<bool> bad{false};
    std::mutex m;
    const auto fail = [&](const char* e) {
        std::lock_guard lk(m);
        if (!bad.exchange(true)) err = e;
    };
    Each(serial, runs.size() - 1, [&](size_t k) {
        if (bad) return;
        if (cancel && *cancel) { fail("cancelled"); return; }
        try {
            ojph::ui32* scratch = Scratch();
            const size_t i0 = runs[k], i1 = runs[k + 1];
            const uint64_t from = place0(items[i0]);
            uint64_t to = from;
            for (size_t i = i0; i < i1; ++i) to = std::max(to, place0(items[i]) + (items[i].b->passes ? uint64_t(items[i].b->len[0]) + items[i].b->len[1] : 0));
            Buffer bytes(size_t(to - from) + 2 * kPad);
            std::memset(bytes.data(), 0, kPad);
            std::memset(bytes.data() + kPad + size_t(to - from), 0, kPad);
            if (from & kOwned) std::memcpy(bytes.data() + kPad, t.owned.data() + size_t(from & ~kOwned), size_t(to - from));
            else if (to > from && !file_.ReadAt(from, bytes.data() + kPad, size_t(to - from))) { fail("the file cannot be read"); return; }
            T part[4096];  // (a code block has no more)
            for (size_t i = i0; i < i1; ++i) {
                const Item& it = items[i];
                od::block b;
                b.data = it.b->passes ? bytes.data() + kPad + size_t(it.b->at - from) : nullptr;
                b.pass_length[0] = it.b->len[0];
                b.pass_length[1] = it.b->len[1];
                b.num_passes = it.b->passes;
                b.missing_msbs = it.b->msbs;
                b.w = it.b->w;
                b.h = it.b->h;
                b.band = it.band;
                const uint32_t x = it.b->x, y = it.b->y;
                if (x >= it.bx && y >= it.by && x + b.w <= it.bx + it.bw && y + b.h <= it.by + it.bh) {
                    od::decode(t.l, b, it.to + size_t(y - it.by) * it.pitch + (x - it.bx), it.pitch, scratch);
                    continue;
                }
                if (size_t(b.w) * b.h > std::size(part)) { fail("a code block of an unusual size"); return; }
                od::decode(t.l, b, part, b.w, scratch);
                const uint32_t cx0 = std::max(x, it.bx), cy0 = std::max(y, it.by), cx1 = std::min(x + b.w, it.bx + it.bw), cy1 = std::min(y + b.h, it.by + it.bh);
                for (uint32_t r = cy0; r < cy1; ++r)
                    std::memcpy(it.to + size_t(r - it.by) * it.pitch + (cx0 - it.bx), part + size_t(r - y) * b.w + (cx0 - x), size_t(cx1 - cx0) * sizeof(T));
            }
        } catch (const std::bad_alloc&) {
            fail("not enough memory for a part of the picture");
        }
    });
    if (bad) return false;

    // The wavelet, a resolution after another: rows, then columns. A small cell's components side by side, each on one thread:
    // several cells are read at a time then (TileFetcher), and would only wait for each other at the end of every step.
    const bool apart = !serial && uint64_t(cell.r.W()) * cell.r.H() <= kSmallCell;
    const auto wavelet = [&](uint32_t c0, uint32_t n, bool alone) {
        for (uint32_t r = 1; r <= res; ++r) {
            const Level &l = lv[r], &below = lv[r - 1];
            const uint32_t w = l.over.W(), h = l.over.H();
            if (!w || !h) continue;
            constexpr uint32_t kRows = 128, kCols = 512;
            const uint32_t rowParts = (h + kRows - 1) / kRows, colParts = (w + kCols - 1) / kCols;
            Each(alone, size_t(rowParts) * n, [&](size_t k) {
                const uint32_t c = c0 + uint32_t(k % n), i0 = uint32_t(k / n) * kRows, i1 = std::min(h, i0 + kRows);
                T* s = all + samples * c;
                for (uint32_t i = i0; i < i1; ++i) {
                    const uint32_t y = l.over.y0 + i;
                    T *low, *high;
                    if (y & 1) {
                        low = s + l.at[1] + size_t(y / 2 - l.band[1].y0) * l.pb[1];
                        high = s + l.at[2] + size_t(y / 2 - l.band[2].y0) * l.pb[2];
                    } else {
                        low = s + below.out + size_t(y / 2 - below.over.y0) * below.po + (below.want.x0 - below.over.x0);
                        high = s + l.at[0] + size_t(y / 2 - l.band[0].y0) * l.pb[0];
                    }
                    Horizontal(t.l.comps[c], s + l.out + size_t(i) * l.po, low, high, l.over.x0, w, l.w == 1);
                }
            });
            if (cancel && *cancel) return;
            Each(alone, size_t(colParts) * n, [&](size_t k) {
                const uint32_t c = c0 + uint32_t(k % n), x0 = uint32_t(k / n) * kCols;
                Vertical(t.l.comps[c], all + samples * c + l.out, l.po, x0, std::min(w, x0 + kCols), l.over.y0, h, l.h == 1);
            });
            if (cancel && *cancel) return;
        }
    };
    if (apart) ParallelFor(nc, [&](size_t c) { wavelet(uint32_t(c), 1, true); });
    else wavelet(0, nc, serial);
    if (cancel && *cancel) { err = "cancelled"; return false; }

    const Level& top = lv[res];
    const uint32_t w = cell.r.W(), h = cell.r.H(), ch = channels_;
    constexpr uint32_t kRows = 256;
    Each(serial, (h + kRows - 1) / kRows, [&](size_t k) {
        for (uint32_t i = uint32_t(k) * kRows; i < std::min(h, uint32_t(k + 1) * kRows); ++i) {
            const size_t at = top.out + size_t(cell.r.y0 - top.over.y0 + i) * top.po + (cell.r.x0 - top.over.x0);
            const int32_t* v[4] = {};
            T* s[4] = {};
            for (uint32_t c = 0; c < nc; ++c) s[c] = all + samples * c + at;
            if (tl.colour_transform && nc >= 3) {
                if constexpr (std::is_same_v<T, float>) InverseIct(s[0], s[1], s[2], w);
                else InverseRct(s[0], s[1], s[2], w);
            }
            for (uint32_t c = 0; c < nc; ++c) {
                ToSamples(s[c], w, t.l.comps[c].bit_depth);
                v[c] = reinterpret_cast<const int32_t*>(s[c]);
            }
            uint8_t* row = dst + size_t(i) * pitch;
            const auto u8 = [](int32_t x) { return uint32_t(std::min(std::max(x, 0), 255)); };
            const auto u16 = [](int32_t x) { return uint16_t(std::min(std::max(x, 0), 65535)); };
            if (type_ == PixelType::U8) {
                if (ch == 4 && nc == 3) {
                    uint32_t* d = reinterpret_cast<uint32_t*>(row);
                    const int32_t *a = v[0], *b = v[1], *c = v[2];
                    for (uint32_t x = 0; x < w; ++x) d[x] = u8(a[x]) | u8(b[x]) << 8 | u8(c[x]) << 16 | 0xFF000000u;
                } else {
                    for (uint32_t c = 0; c < nc; ++c)
                        for (uint32_t x = 0; x < w; ++x) row[size_t(x) * ch + c] = uint8_t(u8(v[c][x]));
                }
            } else {
                uint16_t* d = reinterpret_cast<uint16_t*>(row);
                for (uint32_t c = 0; c < nc; ++c)
                    for (uint32_t x = 0; x < w; ++x) d[size_t(x) * ch + c] = u16(v[c][x]);
                if (ch == 4 && nc == 3) {
                    const uint16_t opaque = uint16_t((1u << prec_) - 1);
                    for (uint32_t x = 0; x < w; ++x) d[size_t(x) * 4 + 3] = opaque;
                }
            }
        }
    });
    return true;
}

// x, y, w, h of one of the codestream's own resolutions.
ImagePtr J2kTiles::ReadLevel(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel,
                             Progress* progress) const
{
    ImagePtr out = Shaped(w, h);
    const uint32_t res = levels_ - shift;
    const uint32_t gx = (xo_ >> shift) + x, gy = (yo_ >> shift) + y;  // in the resolution's own coordinates
    std::vector<Cell> cells;
    uint64_t most = 0;  // pixels of the largest
    for (size_t i = 0; i < tiles_.size(); ++i) {
        const od::level& l = tiles_[i].l.comps[0].levels[res];
        const Rect r{std::max(gx, l.x0), std::max(gy, l.y0), std::min(gx + w, l.x0 + l.w), std::min(gy + h, l.y0 + l.h)};
        if (r.Empty()) continue;
        for (uint32_t cy = r.y0; cy < r.y1;) {
            const uint32_t ey = uint32_t(std::min<uint64_t>(r.y1, (uint64_t(cy) / kCellH + 1) * kCellH));
            for (uint32_t cx = r.x0; cx < r.x1;) {
                const uint32_t ex = uint32_t(std::min<uint64_t>(r.x1, (uint64_t(cx) / kCellW + 1) * kCellW));
                cells.push_back({i, {cx, cy, ex, ey}});
                most = std::max(most, uint64_t(ex - cx) * (ey - cy));
                cx = ex;
            }
            cy = ey;
        }
    }
    const auto one = [&](const Cell& c, bool serial, std::string& e) {
        uint8_t* dst = out->Row(c.r.y0 - gy) + size_t(c.r.x0 - gx) * out->PixelBytes();
        const bool ok = reversible_ ? Decode<int32_t>(c, res, dst, out->RowBytes(), serial, cancel, e) : Decode<float>(c, res, dst, out->RowBytes(), serial, cancel, e);
        if (ok && progress) progress->Add(uint64_t(c.r.W()) * c.r.H());
        return ok;
    };
    // Many small ones side by side, each on one thread, as many as the memory for them allows; large ones one after another,
    // each on all.
    const uint64_t bytes = std::max<uint64_t>(1, most * 4 * srcChannels_ * 5 / 2);
    const size_t beside = size_t(std::min<uint64_t>({uint64_t(cells.size()), kWorking / bytes, uint64_t(MaxThreads())}));
    if (cells.size() < 2 || beside < std::min<size_t>(4, MaxThreads())) {
        for (const Cell& c : cells)
            if (!one(c, false, err)) return nullptr;
        return out;
    }
    std::atomic<bool> bad{false};
    std::mutex m;
    ChunkQueue queue(cells.size(), 1);
    ParallelFor(beside, [&](size_t) {
        size_t b, e;
        while (!bad && queue.Take(b, e)) {
            std::string why;
            bool ok = false;
            try {
                ok = one(cells[b], true, why);
            } catch (const std::bad_alloc&) {
                why = "not enough memory for a part of the picture";
            }
            if (ok) continue;
            std::lock_guard lk(m);
            if (!bad.exchange(true)) err = why;
        }
    });
    return bad ? nullptr : out;
}

// x, y, w, h of the picture as stored, reduced 2^shift times.
ImagePtr J2kTiles::ReadStored(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel,
                              Progress* progress) const
{
    if (shift <= levels_) return ReadLevel(shift, x, y, w, h, err, cancel, progress);
    // Smaller than its coarsest resolution: the mean of that one's pixels, some rows at a time.
    const uint32_t d = shift - levels_, lw = Halved(w_, levels_), lh = Halved(h_, levels_);
    ImagePtr out = Shaped(w, h);
    const size_t pb = out->PixelBytes();
    const uint32_t step = uint32_t(std::clamp<uint64_t>(kMostSource / std::max<uint64_t>(1, uint64_t(w) << 2 * d), 1, h));
    for (uint32_t r0 = 0; r0 < h; r0 += step) {
        const uint32_t rows = std::min(step, h - r0), sx = x << d, sy = (y + r0) << d;
        uint32_t sw = uint32_t(std::min<uint64_t>(uint64_t(w) << d, lw - sx)), sh = uint32_t(std::min<uint64_t>(uint64_t(rows) << d, lh - sy));
        ImagePtr src = ReadLevel(levels_, sx, sy, sw, sh, err, cancel, nullptr);
        if (!src) return nullptr;
        Buffer px = std::move(src->pixels);
        for (uint32_t left = d; left;) {  // by 4, by 4 ... and by 2, the last into its place
            const uint32_t by = left >= 2 ? 4 : 2;
            left -= by == 4 ? 2 : 1;
            const uint32_t dw = (sw + by - 1) / by, dh = (sh + by - 1) / by;
            if (!left) {
                ReduceBlock(out->type, out->channels, by, px.data(), size_t(sw) * pb, sw, sh, out->Row(r0), out->RowBytes());
            } else {
                Buffer next(size_t(dw) * dh * pb);
                ReduceBlock(out->type, out->channels, by, px.data(), size_t(sw) * pb, sw, sh, next.data(), size_t(dw) * pb);
                px = std::move(next);
            }
            sw = dw;
            sh = dh;
        }
        if (progress) progress->Add(uint64_t(rows) * w);
    }
    return out;
}

std::shared_ptr<Image> J2kTiles::Read(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel,
                                      Progress* progress)
{
    try {
        const uint32_t lw = Halved(w_, shift), lh = Halved(h_, shift);
        const bool swaps = OrientationSwaps(orient_);
        if (!w || !h || uint64_t(x) + w > (swaps ? lh : lw) || uint64_t(y) + h > (swaps ? lw : lh)) { err = "JPEG 2000: a part outside the image"; return nullptr; }
        // The rectangle as stored: the orientation's corners.
        double ax, ay, bx, by;
        OrientedToImage(orient_, lw, lh, x, y, ax, ay);
        OrientedToImage(orient_, lw, lh, double(x) + w, double(y) + h, bx, by);
        const uint32_t sx = uint32_t(std::lround(std::min(ax, bx))), sy = uint32_t(std::lround(std::min(ay, by)));
        ImagePtr img = ReadStored(shift, sx, sy, swaps ? h : w, swaps ? w : h, err, cancel, progress);
        if (img) ApplyOrientation(*img, orient_);
        else err = "JPEG 2000: " + err;
        return img;
    } catch (const std::bad_alloc&) {
        err = "not enough memory for a part of the picture";
    } catch (const std::exception& ex) {
        err = ex.what();
    }
    return nullptr;
}

std::shared_ptr<Image> J2kTiles::Base(uint64_t mostBytes, bool, uint32_t& shift, std::string& err, const std::atomic<bool>* cancel, Progress* progress)
{
    const uint64_t perPixel = uint64_t(channels_) * BytesPerSample(type_);
    shift = kBaseShift;
    while (shift < 23 && uint64_t(Halved(w_, shift)) * Halved(h_, shift) * perPixel > mostBytes) ++shift;
    const uint32_t bw = Halved(w_, shift), bh = Halved(h_, shift);
    if (progress) progress->SetTotal(uint64_t(bw) * bh);
    const double t0 = NowMs();
    ImagePtr img = Read(shift, 0, 0, OrientationSwaps(orient_) ? bh : bw, OrientationSwaps(orient_) ? bw : bh, err, cancel, progress);
    if (img) Log("jpeg 2000 in tiles: %ux%u at 1/%u in %.1f ms", w_, h_, 1u << shift, NowMs() - t0);
    return img;
}

}  // namespace

uint64_t Jpeg2000WholeBytes(const uint8_t* data, size_t size)
{
    J2kInfo info;
    std::string err;
    if (!ParseJ2k(data, size, info, err, true)) return 0;
    uint32_t prec = 0;
    bool sgnd = false;
    for (uint32_t c = 0; c < std::min(info.nc, 16u); ++c) {
        prec = std::max(prec, info.prec[c]);
        sgnd |= info.sgnd[c];
    }
    return uint64_t(info.width) * info.height * (info.nc == 3 ? 4 : std::min(info.nc, 4u)) * BytesPerSample(J2kPixelType(prec, sgnd));
}

bool Jpeg2000HasParts(const uint8_t* data, size_t size, std::string& why)
{
    J2kInfo info;
    return ParseJ2k(data, size, info, why) && HeadersAllow(info, why);
}

std::shared_ptr<TileReader> OpenJpeg2000Tiles(const std::wstring& path, const uint8_t* data, size_t size, std::string& why, const std::atomic<bool>* cancel)
{
    auto t = std::make_shared<J2kTiles>();
    if (!t->Open(path, data, size, why, cancel)) return nullptr;
    return t;
}

bool DecodeJpeg2000InTiles(const uint8_t* data, size_t size, const DecodeOptions& opt, Image& out, std::string& why)
{
    std::shared_ptr<TileReader> tiles = OpenJpeg2000Tiles(opt.sourcePath, data, size, why, opt.cancel);
    if (!tiles) return false;
    // (up to 512 MB of it, as of a TIFF page, or a quarter of what the whole picture may take)
    uint64_t most = std::min(kMostBase, FreeMemory() / 8);
    most = std::min(most, BudgetFor(Jpeg2000WholeBytes(data, size), opt.viewBudget) / 4);
    uint32_t shift = 0;
    ImagePtr base = tiles->Base(std::max(most, uint64_t(32) << 20), true, shift, why, opt.cancel, opt.progress);
    if (!base) return false;
    J2kInfo info;
    if (!ParseJ2k(data, size, info, why)) return false;
    out = std::move(*base);
    out.fullWidth = tiles->Width();
    out.fullHeight = tiles->Height();
    out.scale = double(uint64_t(1) << shift);
    out.format = J2kFormatName(info);
    out.details = J2kDescribe(info) + Format(", 1/%u of %ux%u in memory, tiles from the file", 1u << shift, tiles->Width(), tiles->Height());
    out.tiles = std::move(tiles);
    return true;
}

} // namespace deneb
