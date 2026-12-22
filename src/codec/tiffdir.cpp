#include "codec/tiffdir.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <numeric>
#include <unordered_set>

namespace deneb {

namespace {

// Bytes in either order.
struct Order {
    bool le = true;
    uint64_t U16(const uint8_t* p) const { return le ? uint64_t(p[0]) | uint64_t(p[1]) << 8 : uint64_t(p[0]) << 8 | p[1]; }
    uint64_t U32(const uint8_t* p) const { return le ? U16(p) | U16(p + 2) << 16 : U16(p) << 16 | U16(p + 2); }
    uint64_t U64(const uint8_t* p) const { return le ? U32(p) | U32(p + 4) << 32 : U32(p) << 32 | U32(p + 4); }
    void Put(uint8_t* p, uint64_t v, int bytes) const
    {
        for (int i = 0; i < bytes; ++i) p[le ? i : bytes - 1 - i] = uint8_t(v >> (8 * i));
    }
};

uint32_t TypeBytes(uint32_t type)
{
    switch (type) {
    case 1: case 2: case 6: case 7: return 1;
    case 3: case 8: return 2;
    case 4: case 9: case 11: case 13: return 4;
    case 5: case 10: case 12: case 16: case 17: case 18: return 8;
    }
    return 0;
}

// The header: byte order, version, the first IFD's place (0: not a TIFF).
uint64_t ReadHeader(const TiffReadAt& read, uint64_t size, Order& o, bool& big)
{
    uint8_t h[16] = {};
    if (size < 16 || !read(0, h, 16) || !((h[0] == 'I' && h[1] == 'I') || (h[0] == 'M' && h[1] == 'M'))) return 0;
    o.le = h[0] == 'I';
    const uint64_t version = o.U16(h + 2);
    big = version == 43;
    if (version != 42 && !big) return 0;
    return big ? o.U64(h + 8) : o.U32(h + 4);
}

// The entries of the IFD at `at`, and the place of the next one; false: not one that can be read.
bool ReadEntries(const TiffReadAt& read, uint64_t size, const Order& o, bool big, uint64_t at, std::vector<uint8_t>& table, uint64_t& count,
                 uint64_t& next)
{
    uint8_t head[8];
    const uint32_t cb = big ? 8 : 2, esz = big ? 20 : 12, nb = big ? 8 : 4;
    if (at < 8 || at >= size || size - at < cb || !read(at, head, cb)) return false;
    count = big ? o.U64(head) : o.U16(head);
    const uint64_t first = at + cb;
    if (count > (size - first) / esz || count > 65535) return false;  // (libtiff gives up on it too)
    table.assign(size_t(count * esz + nb), 0);
    // (the next IFD's place may be cut off: the last one then)
    const size_t have = size_t(std::min<uint64_t>(table.size(), size - first));
    if (!read(first, table.data(), have)) return false;
    const uint8_t* n = table.data() + size_t(count * esz);
    next = have < table.size() ? 0 : big ? o.U64(n) : o.U32(n);
    return true;
}

}  // namespace

std::vector<TiffIfd> ScanTiffIfds(const TiffReadAt& read, uint64_t size)
{
    std::vector<TiffIfd> out;
    Order o;
    bool big = false;
    uint64_t at = ReadHeader(read, size, o, big);
    std::unordered_set<uint64_t> seen;
    std::vector<uint8_t> table;
    while (at >= 8 && at < size && out.size() < 65536 && seen.insert(at).second) {
        uint64_t count = 0, next = 0;
        if (!ReadEntries(read, size, o, big, at, table, count, next)) break;
        TiffIfd f;
        f.dir = uint32_t(out.size());
        f.at = at;
        for (uint64_t i = 0; i < count; ++i) {
            const uint8_t* e = table.data() + size_t(i) * (big ? 20 : 12);
            const uint8_t* value = e + (big ? 12 : 8);
            const uint64_t tag = o.U16(e), type = o.U16(e + 2), cnt = big ? o.U64(e + 4) : o.U32(e + 4);
            // SHORT, LONG or LONG8, one of them: in the entry, left-justified
            const uint64_t scalar = type == 3 ? o.U16(value) : type == 4 ? o.U32(value) : type == 16 && big ? o.U64(value) : 0;
            if (tag == 254) f.nst = uint32_t(scalar);
            else if (tag == 255) f.oldType = uint32_t(scalar);
            else if (tag == 256) f.w = uint32_t(scalar);
            else if (tag == 257) f.h = uint32_t(scalar);
            else if (tag == 322) f.tw = uint32_t(scalar);
            else if (tag == 323) f.th = uint32_t(scalar);
            else if (tag == 42113 && type == 2 && cnt > 0 && cnt < 256) {
                char text[256] = {};
                bool ok = true;
                if (cnt <= (big ? 8u : 4u)) std::memcpy(text, value, size_t(cnt));
                else {
                    const uint64_t p = big ? o.U64(value) : o.U32(value);
                    ok = p < size && cnt <= size - p && read(p, text, size_t(cnt));
                }
                if (ok) f.nodata.assign(text, strnlen(text, size_t(cnt)));
            }
        }
        out.push_back(std::move(f));
        at = next;
    }
    return out;
}

namespace {
// An overview that is not of its page's shape, but is once what fills its last tiles is left out: the page halved a number
// of times (one more than the overview before it, at least), rounded up to whole tiles. Of large pages in tiles of the same
// size alone: a small file's reduced picture of one tile could be anything.
void FindPadding(TiffPage& p, const std::vector<TiffIfd>& ifds)
{
    if (uint64_t(p.full.w) * p.full.h < (uint64_t(64) << 20)) return;
    uint32_t above = 0;
    for (TiffLevel& l : p.overviews) {
        if (TiffLevelFits(p, l)) {
            above = uint32_t(std::max(0l, std::lround(std::log2(double(p.full.w) / l.w))));
            continue;
        }
        const uint32_t tw = ifds[l.dir].tw, th = ifds[l.dir].th;
        if (!tw || !th || tw != ifds[p.full.dir].tw || th != ifds[p.full.dir].th || l.mask >= 0 || l.w % tw || l.h % th) continue;
        for (uint32_t k = above + 1; k < 24; ++k) {
            const uint32_t w = ((p.full.w - 1) >> k) + 1, h = ((p.full.h - 1) >> k) + 1;
            if (l.w < w || l.w - w >= tw || l.h < h || l.h - h >= th) continue;
            l.padW = l.w;
            l.padH = l.h;
            l.w = w;
            l.h = h;
            above = k;
            break;
        }
    }
}
// Pages after a large one that are it halved, and halved again (three times or more, in tiles of the same size), though no tag
// says so: its overviews too. They stay pages: the file has them as such.
void FindUntoldOverviews(std::vector<TiffPage>& pages, const std::vector<TiffIfd>& ifds)
{
    for (size_t i = 0; i < pages.size(); ++i) {
        TiffPage& p = pages[i];
        if (!p.overviews.empty() || uint64_t(p.full.w) * p.full.h < (uint64_t(64) << 20) || !ifds[p.full.dir].tw) continue;
        size_t n = 0;
        for (; i + n + 1 < pages.size() && n < 23; ++n) {
            const TiffLevel& l = pages[i + n + 1].full;
            const uint32_t w = ((p.full.w - 1) >> (n + 1)) + 1, h = ((p.full.h - 1) >> (n + 1)) + 1;
            if (l.w > w || l.w + 1 < w || l.h > h || l.h + 1 < h || ifds[l.dir].tw != ifds[p.full.dir].tw || ifds[l.dir].th != ifds[p.full.dir].th) break;
        }
        if (n < 3) continue;
        for (size_t k = 1; k <= n; ++k) p.overviews.push_back(pages[i + k].full);
        i += n;
    }
}
}  // namespace

std::vector<TiffPage> TiffPagesOf(const std::vector<TiffIfd>& ifds)
{
    std::vector<TiffPage> pages;
    const bool anyPage = std::any_of(ifds.begin(), ifds.end(), [](const TiffIfd& f) { return !f.Reduced() && !f.Mask(); });
    for (const TiffIfd& f : ifds) {
        if (!anyPage || (!f.Reduced() && !f.Mask())) {
            TiffPage p;
            p.full = {f.dir, f.w, f.h};
            p.nodata = f.nodata;
            pages.push_back(std::move(p));
            continue;
        }
        if (pages.empty()) continue;  // a reduced image or a mask before any page: of nothing shown
        TiffPage& p = pages.back();
        if (!f.Mask()) {
            if (uint64_t(f.w) * f.h < uint64_t(p.full.w) * p.full.h) p.overviews.push_back({f.dir, f.w, f.h});
        } else if (!f.Reduced() && f.w == p.full.w && f.h == p.full.h && p.full.mask < 0) {
            p.full.mask = int32_t(f.dir);
        } else {
            for (TiffLevel& l : p.overviews)
                if (l.w == f.w && l.h == f.h && l.mask < 0) { l.mask = int32_t(f.dir); break; }
        }
    }
    for (TiffPage& p : pages) FindPadding(p, ifds);
    FindUntoldOverviews(pages, ifds);
    return pages;
}

bool TiffLevelFits(const TiffPage& p, const TiffLevel& l)
{
    if (!l.w || !l.h || !p.full.w || !p.full.h || l.w > p.full.w || l.h > p.full.h) return false;
    // one side as the other's scale makes it, to a pixel and a half
    const auto by = [&](double s) { return std::fabs(p.full.w / s - l.w) <= 1.5 && std::fabs(p.full.h / s - l.h) <= 1.5; };
    return by(double(p.full.w) / l.w) || by(double(p.full.h) / l.h);
}

const TiffLevel* TiffLevelFor(const TiffPage& p, uint32_t side)
{
    const TiffLevel* best = nullptr;
    for (const TiffLevel& l : p.overviews)
        if (std::max(l.w, l.h) >= side && TiffLevelFits(p, l) && (!best || uint64_t(l.w) * l.h < uint64_t(best->w) * best->h)) best = &l;
    return best;
}

// ---- parts

struct TiffParts::Piece {
    struct Field {
        uint16_t tag, type;
        uint64_t count;
        std::vector<uint8_t> bytes;  // as in the file
    };
    struct Run { uint64_t from; uint64_t n; };  // bytes of the file
    std::vector<Field> fields;
    std::vector<std::vector<Run>> chunks;  // each strip / tile: the runs it is made of (none: left out of a sparse file)
    bool tiled = false;
};

bool TiffParts::Open(TiffReadAt read, uint64_t size, std::string& err, bool serial)
{
    serial_ = serial;
    read_ = std::move(read);
    size_ = size;
    Order o;
    if (!ReadHeader(read_, size_, o, big_)) { err = "TIFF: not a TIFF header"; return false; }
    le_ = o.le;
    ifds_ = ScanTiffIfds(read_, size_);
    pages_ = TiffPagesOf(ifds_);
    if (pages_.empty()) { err = "TIFF: no directory"; return false; }
    return true;
}

bool TiffParts::FirstShape(TiffReadAt read, uint64_t size, Shape& s)
{
    read_ = std::move(read);
    size_ = size;
    Order o;
    const uint64_t at = ReadHeader(read_, size_, o, big_);
    if (!at) return false;
    le_ = o.le;
    TiffIfd first;
    first.at = at;
    ifds_.assign(1, first);
    std::string err;
    const Dir* d = Load(0, err);
    if (!d) return false;
    s = {d->w, d->h, d->spp, d->bps, d->sf, d->photo};
    return true;
}

bool TiffParts::Numbers(const Entry& e, uint64_t first, size_t n, std::vector<uint64_t>& out) const
{
    const uint32_t b = e.type == 3 || e.type == 4 || e.type == 16 ? TypeBytes(e.type) : 0;
    if (!b || first > e.count || n > e.count - first || e.at > size_ || (first + n) > (size_ - e.at) / b) return false;
    std::vector<uint8_t> raw(n * b);
    if (n && !read_(e.at + first * b, raw.data(), raw.size())) return false;
    const Order o{le_};
    out.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* p = raw.data() + i * b;
        out[i] = b == 2 ? o.U16(p) : b == 4 ? o.U32(p) : o.U64(p);
    }
    return true;
}

const TiffParts::Dir* TiffParts::Load(uint32_t dir, std::string& err)
{
    std::lock_guard lk(m_);
    if (const auto it = dirs_.find(dir); it != dirs_.end()) return it->second.get();
    if (dir >= ifds_.size()) { err = "TIFF: no such directory"; return nullptr; }
    const Order o{le_};
    std::vector<uint8_t> table;
    uint64_t count = 0, next = 0;
    const uint64_t at = ifds_[dir].at;
    if (!ReadEntries(read_, size_, o, big_, at, table, count, next)) { err = "TIFF: directory cannot be read"; return nullptr; }
    auto d = std::make_unique<Dir>();
    d->entries.reserve(size_t(count));
    const uint32_t esz = big_ ? 20 : 12, cb = big_ ? 8 : 2, inlineBytes = big_ ? 8 : 4;
    for (uint64_t i = 0; i < count; ++i) {
        const uint8_t* e = table.data() + size_t(i) * esz;
        Entry x;
        x.tag = uint16_t(o.U16(e));
        x.type = uint16_t(o.U16(e + 2));
        x.count = big_ ? o.U64(e + 4) : o.U32(e + 4);
        const uint32_t b = TypeBytes(x.type);
        if (!b || !x.count || x.count > size_ / b) continue;
        const uint32_t valueAt = big_ ? 12 : 8;
        x.at = x.count * b <= inlineBytes ? at + cb + i * esz + valueAt : big_ ? o.U64(e + valueAt) : o.U32(e + valueAt);
        d->entries.push_back(x);
    }
    const auto find = [&](uint16_t tag) -> const Entry* {
        for (const Entry& e : d->entries)
            if (e.tag == tag) return &e;
        return nullptr;
    };
    const auto one = [&](uint16_t tag, uint32_t otherwise) {
        const Entry* e = find(tag);
        std::vector<uint64_t> v;
        return e && Numbers(*e, 0, 1, v) ? uint32_t(v[0]) : otherwise;
    };
    d->w = one(256, 0);
    d->h = one(257, 0);
    d->bps = one(258, 1);
    d->comp = one(259, 1);
    d->photo = one(262, 1);
    d->sf = one(339, 1);
    d->fill = one(266, 1);
    d->orientation = one(274, 1);
    d->spp = one(277, 1);
    d->planar = one(284, 1);
    d->tw = one(322, 0);
    d->th = one(323, 0);
    d->tiled = d->tw && d->th && find(324);
    d->offsets = find(d->tiled ? 324 : 273);
    d->counts = find(d->tiled ? 325 : 279);
    if (!d->tiled) {
        d->tw = d->w;
        d->th = std::min(one(278, d->h), d->h);
    }
    return dirs_.emplace(dir, std::move(d)).first->second.get();
}

int TiffParts::Orientation(uint32_t dir)
{
    std::string err;
    const Dir* d = Load(dir, err);
    return d && d->orientation >= 1 && d->orientation <= 8 ? int(d->orientation) : 1;
}

uint32_t TiffParts::Photometric(uint32_t dir)
{
    std::string err;
    const Dir* d = Load(dir, err);
    return d ? d->photo : 1;
}

bool TiffParts::SamplesAlike(uint32_t a, uint32_t b)
{
    std::string err;
    const Dir *da = Load(a, err), *db = Load(b, err);
    if (!da || !db) return false;
    // (an overview of a palette or of 1-bit pixels may be 8-bit colours or grays: 8 bits a sample here either way)
    if (da->bps <= 8 && db->bps <= 8 && da->sf == 1 && db->sf == 1 && da->spp <= 4 && db->spp <= 4) return true;
    return da->bps == db->bps && da->sf == db->sf && da->spp == db->spp && da->photo == db->photo;
}

bool TiffParts::CanCut(const TiffLevel& l, std::string& why)
{
    for (const int32_t dir : {int32_t(l.dir), l.mask}) {
        if (dir < 0) continue;
        const Dir* d = Load(uint32_t(dir), why);
        if (!d) return false;
        if (!d->w || !d->h || !d->tw || !d->th || !d->offsets || !d->spp || !d->bps) { why = "a directory without its sizes or offsets"; return false; }
        if (d->w != l.DirW() || d->h != l.DirH()) { why = "a mask of another size"; return false; }
        if (d->comp == 6) { why = "old-style JPEG"; return false; }
        if (!d->counts && !d->Window()) { why = "no byte counts"; return false; }
        if (!d->Window() && uint64_t(d->tw) * d->th > kMostChunk) { why = "strips or tiles too large to decode for each part"; return false; }
        const uint64_t across = d->tiled ? (uint64_t(d->w) + d->tw - 1) / d->tw : 1, down = (uint64_t(d->h) + d->th - 1) / d->th;
        if (d->offsets->count < across * down * (d->planar == 2 ? d->spp : 1)) { why = "strips or tiles missing from the directory"; return false; }
    }
    Grid g;
    if (!GridOf(l, g)) { why = "an image and a mask cut differently"; return false; }
    return true;
}

bool TiffParts::GridOf(const TiffLevel& l, Grid& g)
{
    std::string err;
    g = Grid{};
    uint64_t ax = 1, ay = 1;
    for (const int32_t dir : {int32_t(l.dir), l.mask}) {
        if (dir < 0) continue;
        const Dir* d = Load(uint32_t(dir), err);
        if (!d || !d->tw || !d->th) return false;
        if (d->Window()) {
            ax = std::lcm(ax, uint64_t(8));  // (whole bytes, whatever the depth)
            continue;
        }
        if (d->tiled) ax = std::lcm(ax, uint64_t(d->tw));
        else g.rowsWhole = g.stripEnds = true;
        ay = std::lcm(ay, uint64_t(d->th));
        if (ax > 65536 || (ay > 65536 && ay != d->th)) return false;
    }
    g.alignX = uint32_t(ax);
    g.alignY = uint32_t(ay);
    return true;
}

// The directory and the strips / tiles of the rectangle (on d's grid already).
bool TiffParts::Plan(const Dir& d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Piece& out, std::string& err) const
{
    const Order o{le_};
    const auto number = [&](uint16_t tag, uint16_t type, uint64_t v) {
        Piece::Field f{tag, type, 1, std::vector<uint8_t>(TypeBytes(type))};
        o.Put(f.bytes.data(), v, int(f.bytes.size()));
        out.fields.push_back(std::move(f));
    };
    out.tiled = d.tiled;
    for (const Entry& e : d.entries) {
        switch (e.tag) {
        case 254: case 255: case 256: case 257: case 273: case 274: case 278: case 279: case 324: case 325:  // written anew
        case 288: case 289: case 330: case 700: case 33723: case 34377: case 34665: case 34853: case 37724:
        case 33550: case 33922: case 34264: case 34735: case 34736: case 34737: case 42112: case 42113: continue;  // of the whole file
        case 34675:  // (an ICC profile: only inks are read through it)
            if (d.photo != 5) continue;
            break;
        }
        const uint64_t bytes = e.count * TypeBytes(e.type);
        if (bytes > (uint64_t(1) << 20) || e.at > size_ || bytes > size_ - e.at) continue;
        Piece::Field f{e.tag, e.type, e.count, std::vector<uint8_t>(size_t(bytes))};
        if (!read_(e.at, f.bytes.data(), f.bytes.size())) { err = "TIFF: read error"; return false; }
        out.fields.push_back(std::move(f));
    }
    number(256, 4, w);
    number(257, 4, h);
    const uint32_t planes = d.planar == 2 ? d.spp : 1;
    const uint64_t down = (uint64_t(d.h) + d.th - 1) / d.th, across = d.tiled ? (uint64_t(d.w) + d.tw - 1) / d.tw : 1;
    std::vector<uint64_t> off, cnt;
    if (d.Window()) {
        // one strip a plane, made of the rows' parts
        number(278, 4, h);
        const uint64_t bits = uint64_t(d.planar == 2 ? 1 : d.spp) * d.bps, rowBytes = (d.w * bits + 7) / 8, left = x * bits / 8, n = (w * bits + 7) / 8;
        const uint64_t s0 = y / d.th, s1 = (uint64_t(y) + h - 1) / d.th;
        for (uint32_t p = 0; p < planes; ++p) {
            if (!Numbers(*d.offsets, p * down + s0, size_t(s1 - s0 + 1), off)) { err = "TIFF: strip offsets cannot be read"; return false; }
            std::vector<Piece::Run> runs;
            runs.reserve(n == rowBytes ? size_t(s1 - s0 + 1) : h);
            bool none = true, all = true;
            for (uint64_t r = y; r < uint64_t(y) + h; ++r) {
                const uint64_t at = off[size_t(r / d.th - s0)];
                if (!at) { all = false; continue; }  // (a sparse file's)
                none = false;
                const uint64_t from = at + (r % d.th) * rowBytes + left;
                if (from > size_ || n > size_ - from) { err = "TIFF: read error (a strip past the end of the file)"; return false; }
                if (!runs.empty() && runs.back().from + runs.back().n == from) runs.back().n += n;
                else runs.push_back({from, n});
            }
            if (none) runs.clear();
            else if (!all) { err = "TIFF: strips missing beside others"; return false; }
            out.chunks.push_back(std::move(runs));
        }
        return true;
    }
    if (!d.tiled) number(278, 4, d.th);
    const uint64_t c0 = d.tiled ? x / d.tw : 0, c1 = d.tiled ? (uint64_t(x) + w - 1) / d.tw : 0, r0 = y / d.th, r1 = (uint64_t(y) + h - 1) / d.th;
    for (uint32_t p = 0; p < planes; ++p)
        for (uint64_t r = r0; r <= r1; ++r) {
            const uint64_t first = (p * down + r) * across + c0;
            const size_t n = size_t(c1 - c0 + 1);
            if (!Numbers(*d.offsets, first, n, off) || !Numbers(*d.counts, first, n, cnt)) { err = "TIFF: strip / tile offsets cannot be read"; return false; }
            for (size_t i = 0; i < n; ++i) {
                std::vector<Piece::Run> run;
                if (cnt[i]) {
                    if (off[i] > size_ || cnt[i] > size_ - off[i]) { err = "TIFF: read error (a strip or tile past the end of the file)"; return false; }
                    run.push_back({off[i], cnt[i]});
                }
                out.chunks.push_back(std::move(run));
            }
        }
    return true;
}

bool TiffParts::Cut(const TiffPage& page, const TiffLevel& l, uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h, Buffer& tiff, std::string& err,
                    bool asPage)
{
    Grid g;
    if (!w || !h || uint64_t(x) + w > l.w || uint64_t(y) + h > l.h || !GridOf(l, g)) { err = "TIFF: a part outside the image"; return false; }
    // widened to the grid
    const uint32_t x1 = g.rowsWhole ? l.w : x + w;
    x = g.rowsWhole ? 0 : x / g.alignX * g.alignX;
    w = x1 - x;
    const uint32_t y0 = y / g.alignY * g.alignY;
    uint64_t y1 = uint64_t(y) + h;
    if (g.stripEnds) y1 = std::min<uint64_t>(l.h, (y1 + g.alignY - 1) / g.alignY * g.alignY);
    y = y0;
    h = uint32_t(y1 - y0);

    const Order o{le_};
    std::vector<Piece> pieces;
    for (const int32_t dir : {int32_t(l.dir), l.mask}) {
        if (dir < 0) continue;
        const Dir* d = Load(uint32_t(dir), err);
        if (!d) return false;
        Piece p;
        if (!Plan(*d, x, y, w, h, p, err)) return false;
        const auto add = [&](uint16_t tag, uint16_t type, uint64_t count, std::vector<uint8_t> bytes) { p.fields.push_back({tag, type, count, std::move(bytes)}); };
        std::vector<uint8_t> v(4);
        o.Put(v.data(), pieces.empty() ? 0 : 4, 4);
        add(254, 4, 1, v);
        if (pieces.empty() && !page.nodata.empty())
            add(42113, 2, page.nodata.size() + 1, std::vector<uint8_t>(page.nodata.c_str(), page.nodata.c_str() + page.nodata.size() + 1));
        if (pieces.empty() && asPage) {
            const Dir* f = Load(page.full.dir, err);
            if (!f) return false;
            for (const Entry& e : f->entries) {
                static constexpr uint16_t kOfPage[] = {274, 33550, 33922, 34264, 34735, 34736, 34737, 42112};
                const uint64_t bytes = e.count * TypeBytes(e.type);
                if (std::find(std::begin(kOfPage), std::end(kOfPage), e.tag) == std::end(kOfPage) || bytes > (uint64_t(1) << 20) || e.at > size_ ||
                    bytes > size_ - e.at) continue;
                std::vector<uint8_t> value(size_t(bytes), 0);
                if (!read_(e.at, value.data(), value.size())) { err = "TIFF: read error"; return false; }
                add(e.tag, e.type, e.count, std::move(value));
            }
        }
        const size_t n = p.chunks.size();
        add(p.tiled ? 324 : 273, 16, n, std::vector<uint8_t>(n * 8));
        add(p.tiled ? 325 : 279, 16, n, std::vector<uint8_t>(n * 8));
        std::stable_sort(p.fields.begin(), p.fields.end(), [](const Piece::Field& a, const Piece::Field& b) { return a.tag < b.tag; });
        pieces.push_back(std::move(p));
    }
    // The places: the header, each directory with its values, the strips' / tiles' bytes.
    const auto pad = [](uint64_t n) { return (n + 15) & ~uint64_t(15); };
    std::vector<uint64_t> dirAt;
    uint64_t at = 16;
    for (const Piece& p : pieces) {
        dirAt.push_back(at);
        at = pad(at + 8 + p.fields.size() * 20 + 8);
        for (const auto& f : p.fields)
            if (f.bytes.size() > 8) at = pad(at + f.bytes.size());
    }
    struct Copy { uint64_t from, n, to; };
    std::vector<Copy> copies;
    for (Piece& p : pieces) {
        std::vector<uint8_t>* offs = nullptr;
        std::vector<uint8_t>* cnts = nullptr;
        for (auto& f : p.fields) {
            if (f.tag == 324 || f.tag == 273) offs = &f.bytes;
            if (f.tag == 325 || f.tag == 279) cnts = &f.bytes;
        }
        for (size_t c = 0; c < p.chunks.size(); ++c) {
            uint64_t n = 0;
            for (const auto& r : p.chunks[c]) {
                copies.push_back({r.from, r.n, at + n});
                n += r.n;
            }
            o.Put(offs->data() + c * 8, n ? at : 0, 8);
            o.Put(cnts->data() + c * 8, n, 8);
            at = pad(at + n);
        }
        if (at > (uint64_t(4) << 30)) { err = "TIFF: too much of the file for one part"; return false; }
    }
    tiff.Resize(size_t(at));
    uint8_t* t = tiff.data();
    std::memset(t, 0, 16);
    t[0] = t[1] = le_ ? 'I' : 'M';
    o.Put(t + 2, 43, 2);
    o.Put(t + 4, 8, 2);
    o.Put(t + 8, dirAt[0], 8);
    for (size_t i = 0; i < pieces.size(); ++i) {
        const Piece& p = pieces[i];
        uint8_t* e = t + dirAt[i];
        o.Put(e, p.fields.size(), 8);
        e += 8;
        uint64_t values = pad(dirAt[i] + 8 + p.fields.size() * 20 + 8);
        for (const auto& f : p.fields) {
            o.Put(e, f.tag, 2);
            o.Put(e + 2, f.type, 2);
            o.Put(e + 4, f.count, 8);
            std::memset(e + 12, 0, 8);
            if (f.bytes.size() <= 8) std::memcpy(e + 12, f.bytes.data(), f.bytes.size());
            else {
                o.Put(e + 12, values, 8);
                std::memcpy(t + values, f.bytes.data(), f.bytes.size());
                values = pad(values + f.bytes.size());
            }
            e += 20;
        }
        o.Put(e, i + 1 < pieces.size() ? dirAt[i + 1] : 0, 8);
    }
    // The bytes, what lies side by side in the file (a tile row of a Cloud Optimized GeoTIFF: 8 bytes between two) read at
    // once.
    std::sort(copies.begin(), copies.end(), [](const Copy& a, const Copy& b) { return a.from < b.from; });
    constexpr uint64_t kGap = 4096, kMost = uint64_t(4) << 20;
    std::vector<std::pair<size_t, size_t>> groups;
    for (size_t i = 0; i < copies.size();) {
        size_t j = i + 1;
        while (j < copies.size() && copies[j].from >= copies[j - 1].from + copies[j - 1].n && copies[j].from - (copies[j - 1].from + copies[j - 1].n) <= kGap &&
               copies[j].from + copies[j].n - copies[i].from <= kMost)
            ++j;
        groups.emplace_back(i, j);
        i = j;
    }
    std::atomic<bool> ok{true};
    const auto run = [&](size_t a, size_t b) {
        std::vector<uint8_t> buf;
        for (size_t k = a; k < b && ok; ++k) {
            const auto [i, j] = groups[k];
            if (j == i + 1) {
                if (!read_(copies[i].from, t + copies[i].to, size_t(copies[i].n))) ok = false;
                continue;
            }
            const uint64_t from = copies[i].from, end = copies[j - 1].from + copies[j - 1].n;
            buf.resize(size_t(end - from));
            if (!read_(from, buf.data(), buf.size())) { ok = false; continue; }
            for (size_t c = i; c < j; ++c) std::memcpy(t + copies[c].to, buf.data() + (copies[c].from - from), size_t(copies[c].n));
        }
    };
    if (serial_) run(0, groups.size());
    else ParallelRange(groups.size(), std::max<size_t>(1, groups.size() / 64), run);
    if (!ok) err = "TIFF: read error";
    return ok;
}

} // namespace deneb
