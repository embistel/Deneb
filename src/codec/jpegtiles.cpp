// A JPEG too large for the memory, a part at a time (Image::tiles). A JPEG has no tiles: its blocks are one run of bits, each
// where the one before it ends. One walk through them notes where every 32nd MCU starts, and takes the mean of every block
// (its DC coefficient), which is the picture at 1/8. A part is then read from the noted place before it: its blocks are
// coded again as a small JPEG of their own, with an MCU more on every side for the chroma upsampling, which TurboJPEG
// decodes: the pixels are those of the whole file's decode.
//
// The walk goes on many threads at once: each starts somewhere in the bits, not knowing where a code begins. Huffman codes
// fall into step by themselves after some blocks, so the thread before it, going on past its own stretch, soon comes to an MCU
// that both start at the same bit: from there on the later one was right, but for what it counted from.
//
// A progressive JPEG has the coefficients spread over scans of the whole picture. Its first scan alone gives the picture at
// 1/8; the places in the others are noted on threads of their own while that is shown, the scans of a component side by side,
// a row of blocks of each at a time (what a refining scan holds depends on what those before it gave), so that never more than
// a row of coefficients is in memory. A part that is asked for before they got there waits.
#include "cmyk.h"
#include "codec/codec.h"
#include "codec/jpegscan.h"
#include "codec/sharedfile.h"
#include "util.h"

#include <windows.h>
#include <turbojpeg.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace deneb {

using namespace jpegscan;

namespace {

constexpr uint32_t kStride = 32;     // MCUs (blocks, in a progressive scan of one component) from one noted place to the next
constexpr uint32_t kSyncMcus = 4096; // MCU starts a stretch keeps for the one before it to meet
constexpr uint32_t kBandRows = 256;  // rows of the full picture decoded at once (on one thread)
constexpr uint32_t kBaseShift = 3;   // the picture in memory: a pixel a block

uint32_t Halved(uint32_t v, uint32_t shift) { return uint32_t((uint64_t(v) + (uint64_t(1) << shift) - 1) >> shift); }

struct Component {
    int id = 0, h = 1, v = 1;
    int q0 = 1;                    // the DC coefficient's quantisation step
    uint32_t bw = 0, bh = 0;       // its blocks, as a scan of it alone has them
    uint32_t pw = 0, ph = 0;       // with those that fill the last MCUs
};

struct Scan {
    int n = 0;                     // its components
    int comp[4] = {};              // which of the frame's
    std::shared_ptr<const HuffDecode> dc[4], ac[4];
    int ss = 0, se = 63, ah = 0, al = 0;
    uint32_t ri = 0;               // restart interval (0: none)
    size_t start = 0, end = 0;     // its data in the file
};

struct Layout {
    uint32_t w = 0, h = 0;
    bool progressive = false;
    int nc = 0;
    Component comp[4];
    uint32_t mw = 8, mh = 8;       // an MCU in pixels
    uint32_t perRow = 0, rows = 0; // MCUs
    int blocks = 0;                // in an MCU
    int blockComp[10] = {};        // which component each of them is of, and where in it
    int blockX[10] = {}, blockY[10] = {};
    std::vector<Scan> scans;
    std::vector<uint8_t> head;     // of a part: SOI, JFIF and Adobe markers, quantisation tables, the frame header
    size_t sofAt = 0;              // the frame header in it
    std::vector<uint8_t> sos;      // the scan header
};

// dcOnly: of a progressive JPEG, no further than the scans that first give every component's DC.
bool ParseLayout(const uint8_t* d, size_t size, bool dcOnly, Layout& L, std::string& why)
{
    int without = 0;  // components without a DC scan yet, a bit each
    HuffSpec spec[2][4];
    int q0[4] = {};
    uint32_t ri = 0;
    int hmax = 1, vmax = 1;
    L.head = {0xFF, 0xD8};
    size_t p = 2;
    for (;;) {
        if (p + 4 > size) {
            if (!L.scans.empty()) break;  // (no EOI)
            why = "headers not as expected";
            return false;
        }
        if (d[p] != 0xFF) { why = "headers not as expected"; return false; }
        const uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }
        if (m == 0xD9) break;
        const size_t len = ReadBE16(d + p + 2);
        if (len < 2 || p + 2 + len > size) { why = "a header segment runs past the file"; return false; }
        const uint8_t* s = d + p + 4;
        const size_t n = len - 2;
        if (m == 0xC0 || m == 0xC1 || m == 0xC2) {  // baseline, extended sequential or progressive, Huffman
            if (L.nc || n < 6 || s[0] != 8) { why = "not an 8-bit frame"; return false; }
            L.progressive = m == 0xC2;
            L.h = ReadBE16(s + 1);
            L.w = ReadBE16(s + 3);
            L.nc = s[5];
            without = (1 << L.nc) - 1;
            if (!L.h || !L.w || L.nc < 1 || L.nc > 4 || n < size_t(6 + 3 * L.nc)) { why = "frame header not as expected"; return false; }
            for (int c = 0; c < L.nc; ++c) {
                Component& k = L.comp[c];
                k.id = s[6 + 3 * c];
                k.h = s[7 + 3 * c] >> 4;
                k.v = s[7 + 3 * c] & 15;
                if (k.h < 1 || k.h > 4 || k.v < 1 || k.v > 4 || s[8 + 3 * c] > 3) { why = "frame header not as expected"; return false; }
                k.q0 = s[8 + 3 * c];  // (its table, until all are read)
            }
            L.sofAt = L.head.size();
            L.head.insert(L.head.end(), d + p, d + p + 2 + len);
            if (L.progressive) L.head[L.sofAt + 1] = 0xC1;  // (a part is coded as one scan)
            if (L.nc == 1) L.comp[0].h = L.comp[0].v = 1;   // (one component: its factors say nothing)
            for (int c = 0; c < L.nc; ++c) hmax = std::max(hmax, L.comp[c].h), vmax = std::max(vmax, L.comp[c].v);
            L.mw = 8u * uint32_t(hmax);
            L.mh = 8u * uint32_t(vmax);
            L.perRow = (L.w + L.mw - 1) / L.mw;
            L.rows = (L.h + L.mh - 1) / L.mh;
            for (int c = 0; c < L.nc; ++c) {
                Component& k = L.comp[c];
                k.bw = ((L.w * uint32_t(k.h) + uint32_t(hmax) - 1) / uint32_t(hmax) + 7) / 8;
                k.bh = ((L.h * uint32_t(k.v) + uint32_t(vmax) - 1) / uint32_t(vmax) + 7) / 8;
                k.pw = L.perRow * uint32_t(k.h);
                k.ph = L.rows * uint32_t(k.v);
            }
        } else if (m == 0xC4) {
            for (size_t q = 0; q < n;) {
                if (q + 17 > n) { why = "Huffman table not as expected"; return false; }
                const int cls = s[q] >> 4, id = s[q] & 15;
                if (cls > 1 || id > 3) { why = "Huffman table not as expected"; return false; }
                HuffSpec& h = spec[cls][id];
                int total = 0;
                for (int i = 0; i < 16; ++i) total += h.counts[i] = s[q + 1 + i];
                if (total > 256 || q + 17 + size_t(total) > n) { why = "Huffman table not as expected"; return false; }
                std::memcpy(h.values, s + q + 17, size_t(total));
                h.n = total;
                h.defined = true;
                q += 17 + size_t(total);
            }
        } else if (m == 0xDB) {
            if (!L.scans.empty()) { why = "quantisation tables between the scans"; return false; }
            for (size_t q = 0; q < n;) {
                const int wide = s[q] >> 4, id = s[q] & 15;
                if (wide > 1 || id > 3 || q + 1 + 64 * size_t(wide + 1) > n) { why = "quantisation table not as expected"; return false; }
                q0[id] = wide ? ReadBE16(s + q + 1) : s[q + 1];
                q += 1 + 64 * size_t(wide + 1);
            }
            L.head.insert(L.head.end(), d + p, d + p + 2 + len);
        } else if (m == 0xDD) {
            if (n < 2) { why = "restart interval not as expected"; return false; }
            ri = ReadBE16(s);
        } else if (m == 0xE0 || m == 0xEE) {  // JFIF, Adobe: what the components are
            if (L.scans.empty()) L.head.insert(L.head.end(), d + p, d + p + 2 + len);
        } else if ((m >= 0xE1 && m <= 0xEF) || m == 0xFE) {
        } else if (m == 0xDA) {
            if (!L.nc || n < 1) { why = "a scan before the frame header"; return false; }
            Scan k;
            k.n = s[0];
            if (k.n < 1 || k.n > L.nc || n != size_t(4 + 2 * k.n)) { why = "scan header not as expected"; return false; }
            k.ss = s[1 + 2 * k.n];
            k.se = s[2 + 2 * k.n];
            k.ah = s[3 + 2 * k.n] >> 4;
            k.al = s[3 + 2 * k.n] & 15;
            k.ri = ri;
            k.start = p + 2 + len;
            k.end = size;
            if (L.progressive ? k.ss > k.se || k.se > 63 || (!k.ss && k.se) || (k.ss && k.n != 1) || k.al > 13 || (k.ah && k.ah != k.al + 1)
                              : k.n != L.nc || k.ss || k.se != 63 || k.ah || k.al) {
                why = "scans not as expected";
                return false;
            }
            for (int i = 0; i < k.n; ++i) {
                const int td = s[2 + 2 * i] >> 4, ta = s[2 + 2 * i] & 15;
                int c = 0;
                while (c < L.nc && L.comp[c].id != s[1 + 2 * i]) ++c;
                if (c == L.nc || td > 3 || ta > 3) { why = "a scan refers to what is not there"; return false; }
                k.comp[i] = c;
                const bool wantDc = !k.ss && !k.ah, wantAc = k.se > 0;
                for (int cls = 0; cls < 2; ++cls) {
                    if (!(cls ? wantAc : wantDc)) continue;
                    const HuffSpec& h = spec[cls][cls ? ta : td];
                    auto t = std::make_shared<HuffDecode>();
                    if (!h.defined || !MakeDecode(h, *t)) { why = "Huffman table not valid"; return false; }
                    (cls ? k.ac : k.dc)[i] = std::move(t);
                }
            }
            if (!L.progressive) {
                L.scans.push_back(std::move(k));
                break;
            }
            if (!k.ss)
                for (int i = 0; i < k.n; ++i) without &= ~(1 << k.comp[i]);
            if (dcOnly && !without) {
                L.scans.push_back(std::move(k));
                break;
            }
            // The next marker that is not a restart.
            size_t at = k.start;
            for (;; ++at) {
                const void* f = at < size ? std::memchr(d + at, 0xFF, size - at) : nullptr;
                if (!f) { at = size; break; }
                at = size_t(static_cast<const uint8_t*>(f) - d);
                if (at + 1 >= size) { at = size; break; }
                if (d[at + 1] == 0 || (d[at + 1] >= 0xD0 && d[at + 1] <= 0xD7)) ++at;
                else if (d[at + 1] != 0xFF) break;
            }
            k.end = at;
            L.scans.push_back(std::move(k));
            p = at;
            continue;
        } else {
            why = Format("marker %02X", m);
            return false;
        }
        p += 2 + len;
    }
    if (L.scans.empty()) { why = "no scan"; return false; }
    for (int c = 0; c < L.nc; ++c) {
        L.comp[c].q0 = q0[L.comp[c].q0];
        if (!L.comp[c].q0) { why = "no quantisation table"; return false; }
    }
    // An MCU's blocks, the components in the order of the scan (a progressive one's parts: of the frame).
    L.sos = {0xFF, 0xDA, 0, uint8_t(6 + 2 * L.nc), uint8_t(L.nc)};
    for (int i = 0; i < L.nc; ++i) {
        const int c = L.progressive ? i : L.scans[0].comp[i];
        for (int y = 0; y < L.comp[c].v; ++y)
            for (int x = 0; x < L.comp[c].h; ++x) {
                if (L.blocks >= 10) { why = "too many blocks in an MCU"; return false; }
                L.blockComp[L.blocks] = c;
                L.blockX[L.blocks] = x;
                L.blockY[L.blocks++] = y;
            }
        L.sos.insert(L.sos.end(), {uint8_t(L.comp[c].id), 0x00});
    }
    L.sos.insert(L.sos.end(), {0, 63, 0});
    return true;
}

// One table for each class with a code for every symbol an 8-bit JPEG has: the parts are coded with those (short codes for
// short runs of small values, as pictures have them).
struct PartTables {
    HuffEncode dc, ac;
    std::vector<uint8_t> dht;
    PartTables()
    {
        uint64_t n[256] = {};
        for (int s = 0; s <= 11; ++s) n[s] = uint64_t(1) << (11 - s);
        Make(n, 0x00, dc);
        std::memset(n, 0, sizeof(n));
        n[0x00] = uint64_t(1) << 26;
        n[0xF0] = uint64_t(1) << 14;
        for (int r = 0; r < 16; ++r)
            for (int s = 1; s <= 10; ++s) n[r << 4 | s] = uint64_t(1) << std::max(4, 28 - 2 * s - r);
        Make(n, 0x10, ac);
        const size_t len = dht.size() + 2;
        dht.insert(dht.begin(), {0xFF, 0xC4, uint8_t(len >> 8), uint8_t(len)});
    }
    static const PartTables& Get()
    {
        static const PartTables t;
        return t;
    }

private:
    void Make(const uint64_t* n, uint8_t cls, HuffEncode& e)
    {
        HuffSpec s;
        OptimalTable(n, s);
        MakeEncode(s, e);
        dht.push_back(cls);
        dht.insert(dht.end(), s.counts, s.counts + 16);
        dht.insert(dht.end(), s.values, s.values + s.n);
    }
};

// Where the next bit is in the data: its byte << 3 | which of its bits. The same for every reader that comes to it.
uint64_t BitAt(const BitReader& br)
{
    const int left = br.bits - 8 * br.zeros;
    if (left <= 0) return uint64_t(br.pos) << 3;
    const int bytes = (left + 7) / 8;
    size_t p = br.pos;
    for (int i = 0; i < bytes; ++i) p -= p >= 2 && !br.d[p - 1] && br.d[p - 2] == 0xFF ? 2 : 1;
    return uint64_t(p) << 3 | uint64_t(bytes * 8 - left);
}

void GoTo(BitReader& br, uint64_t at)
{
    br.pos = size_t(at >> 3);
    br.acc = 0;
    br.bits = br.zeros = 0;
    if (at & 7) {
        br.Fill();
        br.Take(int(at & 7));
    }
}

struct Place {              // where an MCU starts (past the restart marker before it)
    uint64_t at = 0;
    uint32_t mcu = 0;
    int16_t pred[4] = {};   // the components' DC before it
};

// A stretch of the scan's data, walked on its own.
struct Stretch {
    BitReader br;
    size_t to = 0;               // it ends with the first MCU that starts here or later ...
    uint64_t most = ~uint64_t(0);  // ... or after so many
    int pred[4] = {};
    uint32_t toGo = 0, nextRst = 0;
    uint64_t n = 0;              // MCUs so far
    std::vector<int16_t> dc;     // their blocks' DC, as counted here
    std::vector<Place> places;   // each kStride-th (mcu: counted here)
    std::vector<uint64_t> starts;  // of the first kSyncMcus
    bool over = false;           // came to the end of the data
    // Once it is known where it is in the picture:
    bool used = false;
    uint64_t first = 0;          // the first MCU that is right
    int64_t base = 0;            // the picture's MCU its first one is
    int off[4] = {};             // to be added to its DC
};

class Walk {
public:
    Walk(const Layout& L, const uint8_t* d, size_t size) : L_(L), s_(L.scans[0]), d_(d), size_(size)
    {
        for (int b = 0; b < L.blocks; ++b)
            for (int i = 0; i < s_.n; ++i)
                if (s_.comp[i] == L.blockComp[b]) dc_[b] = s_.dc[i].get(), ac_[b] = s_.ac[i].get();
    }
    bool Run(std::vector<Place>& places, uint64_t& end, std::vector<uint8_t> planes[4], std::string& why, const std::atomic<bool>* cancel, Progress* progress);

private:
    void Begin(Stretch& s, size_t at, size_t to) const
    {
        s.br = BitReader();
        s.br.d = d_;
        s.br.pos = at;
        s.br.end = s_.end;
        s.to = to;
        std::memset(s.pred, 0, sizeof(s.pred));
        s.n = 0;
        s.dc.clear();
        s.places.clear();
        s.starts.clear();
        s.over = false;
    }
    bool Step(Stretch& s, uint64_t at) const;
    bool Go(Stretch& s, const std::atomic<bool>* cancel, Progress* progress) const;
    bool Plain(std::vector<Stretch>& st, uint64_t total, std::string& why, const std::atomic<bool>* cancel, Progress* progress) const;
    bool Restarts(std::vector<Stretch>& st, uint64_t total, std::string& why, const std::atomic<bool>* cancel, Progress* progress) const;

    const Layout& L_;
    const Scan& s_;
    const uint8_t* const d_;
    const size_t size_;
    const HuffDecode* dc_[10] = {};
    const HuffDecode* ac_[10] = {};
};

// The MCU that starts at at. False: no code there. At the end of the data: s.over.
bool Walk::Step(Stretch& s, uint64_t at) const
{
    if (s.n % kStride == 0) {
        Place p;
        p.at = at;
        p.mcu = uint32_t(s.n);
        for (int c = 0; c < 4; ++c) p.pred[c] = int16_t(s.pred[c]);
        s.places.push_back(p);
    }
    int16_t v[10];
    bool whole = true;
    for (int b = 0; b < L_.blocks && whole; ++b) {
        int& pred = s.pred[L_.blockComp[b]];
        whole = DecodeBlock(s.br, *dc_[b], *ac_[b], pred, nullptr);
        v[b] = int16_t(pred);
    }
    if (!whole && !s.br.zeros) return false;
    if (!whole || (s.br.zeros && s.br.Overrun())) {  // (the bits ran out in it)
        s.over = true;
        if (s.n % kStride == 0) s.places.pop_back();
        return true;
    }
    s.dc.insert(s.dc.end(), v, v + L_.blocks);
    ++s.n;
    return true;
}

bool Walk::Go(Stretch& s, const std::atomic<bool>* cancel, Progress* progress) const
{
    size_t told = s.br.pos;
    while (s.n < s.most && !s.over) {
        if (s_.ri) {
            if (!s.toGo) {
                if (!s.br.Restart(int(s.nextRst))) return false;
                s.nextRst = (s.nextRst + 1) & 7;
                s.toGo = s_.ri;
                std::memset(s.pred, 0, sizeof(s.pred));
            }
            --s.toGo;
        }
        uint64_t at = 0;
        if (s.br.pos >= s.to || s.n < kSyncMcus || s.n % kStride == 0) {
            at = BitAt(s.br);
            if ((at >> 3) >= s.to) break;
            if (s.n < kSyncMcus && !s_.ri) s.starts.push_back(at);
        }
        if (!Step(s, at)) return false;
        if (s.n % 4096 == 0) {
            if (cancel && *cancel) return false;
            if (progress) progress->Add(s.br.pos - told);
            told = s.br.pos;
        }
    }
    return true;
}

bool Walk::Plain(std::vector<Stretch>& st, uint64_t total, std::string& why, const std::atomic<bool>* cancel, Progress* progress) const
{
    const size_t bytes = s_.end - s_.start;
    const size_t count = std::clamp<size_t>(bytes >> 20, 1, size_t(MaxThreads()) * 2);
    st.resize(count);
    std::atomic<bool> bad{false};
    ParallelFor(count, [&](size_t i) {
        const auto edge = [&](size_t k) {
            size_t at = s_.start + size_t(double(bytes) * double(k) / double(count));
            if (k && k < count && at > s_.start && d_[at - 1] == 0xFF) ++at;  // (not between a 0xFF and its stuffed zero)
            return k == count ? s_.end : at;
        };
        try {
            size_t at = edge(i);
            const size_t to = edge(i + 1);
            st[i].dc.reserve(size_t(double(total) * L_.blocks / double(count) * 1.2) + 4096);
            for (;;) {
                Begin(st[i], at, to);
                if (Go(st[i], cancel, progress)) break;
                if (!i || (cancel && *cancel)) { bad = true; break; }
                // Not a code: it had not fallen into step yet (or the data is broken: then the one before finds out).
                at = std::max(at + 1, size_t(BitAt(st[i].br) >> 3) + 1);
                if (at >= to) { Begin(st[i], to, to); break; }
                if (d_[at - 1] == 0xFF) ++at;
            }
        } catch (...) {
            bad = true;
        }
    });
    if (bad) { why = cancel && *cancel ? "cancelled" : "the data does not decode as it should"; return false; }
    // Each goes on until it meets the next.
    Stretch* a = &st[0];
    a->used = true;
    int met = 0;
    for (size_t i = 1; i < count; ++i) {
        if (uint64_t(a->base + int64_t(a->n)) >= total || a->over) break;
        Stretch& b = st[i];
        size_t j = 0;
        bool found = false;
        while (!a->over) {
            const uint64_t at = BitAt(a->br);
            while (j < b.starts.size() && b.starts[j] < at) ++j;
            if (j == b.starts.size()) break;
            if (b.starts[j] == at) { found = true; break; }
            if (!Step(*a, at)) { why = "the data does not decode as it should"; return false; }
        }
        if (!found) {  // never in step: walked through by the one before it
            a->to = std::max(a->to, b.to);
            if (!Go(*a, cancel, nullptr)) { why = cancel && *cancel ? "cancelled" : "the data does not decode as it should"; return false; }
            continue;
        }
        ++met;
        b.used = true;
        b.first = j;
        b.base = a->base + int64_t(a->n) - int64_t(j);
        int16_t before[4] = {};  // its own count of the DC before that MCU
        if (j)
            for (int k = 0; k < L_.blocks; ++k) before[L_.blockComp[k]] = b.dc[(j - 1) * size_t(L_.blocks) + size_t(k)];
        for (int c = 0; c < 4; ++c) b.off[c] = int16_t(a->pred[c] + a->off[c]) - before[c];
        if (j % kStride) {  // (its next place is further on)
            Place p;
            p.at = b.starts[j];
            p.mcu = uint32_t(j);
            std::copy(before, before + 4, p.pred);
            b.places.insert(std::upper_bound(b.places.begin(), b.places.end(), p, [](const Place& x, const Place& y) { return x.mcu < y.mcu; }), p);
        }
        a = &b;
    }
    Log("jpeg walk: %zu stretches, %d met the one before", count, met);
    return true;
}

bool Walk::Restarts(std::vector<Stretch>& st, uint64_t total, std::string& why, const std::atomic<bool>* cancel, Progress* progress) const
{
    std::vector<size_t> starts{s_.start};  // of the restart intervals
    for (size_t at = s_.start; at + 1 < s_.end;) {
        const void* f = std::memchr(d_ + at, 0xFF, s_.end - at);
        if (!f) break;
        at = size_t(static_cast<const uint8_t*>(f) - d_);
        if (at + 1 >= s_.end) break;
        const uint8_t m = d_[at + 1];
        if (m >= 0xD0 && m <= 0xD7) {
            if (m != 0xD0 + ((starts.size() - 1) & 7)) { why = "restart markers not as expected"; return false; }
            starts.push_back(at + 2);
        } else if (m && m != 0xFF) {
            break;
        }
        at += m == 0xFF ? 1 : 2;
    }
    const uint64_t intervals = (total + s_.ri - 1) / s_.ri;
    if (starts.size() < intervals) { why = "fewer restart intervals than the picture needs"; return false; }
    const size_t count = size_t(std::min<uint64_t>(intervals, uint64_t(MaxThreads()) * 4));
    st.resize(count);
    std::atomic<bool> bad{false};
    ParallelFor(count, [&](size_t i) {
        try {
            Stretch& s = st[i];
            const uint64_t q0 = intervals * i / count, q1 = intervals * (i + 1) / count;
            Begin(s, starts[size_t(q0)], s_.end);
            s.base = int64_t(q0 * s_.ri);
            s.most = std::min(total, q1 * s_.ri) - uint64_t(s.base);
            s.toGo = s_.ri;
            s.nextRst = uint32_t(q0 & 7);
            s.used = true;
            s.dc.reserve(size_t(s.most) * size_t(L_.blocks));
            if (!Go(s, cancel, progress) || s.n != s.most) bad = true;
        } catch (...) {
            bad = true;
        }
    });
    if (bad) { why = cancel && *cancel ? "cancelled" : "the data does not decode as it should"; return false; }
    return true;
}

uint8_t Mean(int dc, int q0) { return uint8_t(std::clamp(((dc * q0 + 4) >> 3) + 128, 0, 255)); }

bool Walk::Run(std::vector<Place>& places, uint64_t& end, std::vector<uint8_t> planes[4], std::string& why, const std::atomic<bool>* cancel, Progress* progress)
{
    const uint64_t total = uint64_t(L_.perRow) * L_.rows;
    std::vector<Stretch> st;
    if (progress) progress->SetTotal(s_.end - s_.start);
    if (!(s_.ri ? Restarts(st, total, why, cancel, progress) : Plain(st, total, why, cancel, progress))) return false;
    // What each has of the picture: up to where the next one used begins.
    std::vector<Stretch*> used;
    for (Stretch& s : st)
        if (s.used) used.push_back(&s);
    const auto lastOf = [&](size_t i) { return i + 1 < used.size() ? uint64_t(used[i + 1]->base + int64_t(used[i + 1]->first)) : total; };
    if (uint64_t(used.back()->base + int64_t(used.back()->n)) < total) { why = "the data ends before the picture does"; return false; }
    end = std::min<uint64_t>(size_, uint64_t(used.back()->br.pos) + 2);
    for (int c = 0; c < L_.nc; ++c) planes[c].resize(size_t(L_.comp[c].pw) * L_.comp[c].ph);
    ParallelFor(used.size(), [&](size_t i) {
        Stretch& s = *used[i];
        const uint64_t g1 = lastOf(i);
        uint64_t g = uint64_t(s.base + int64_t(s.first));
        uint32_t x = uint32_t(g % L_.perRow), y = uint32_t(g / L_.perRow);
        const int16_t* v = s.dc.data() + size_t(s.first) * size_t(L_.blocks);
        for (; g < g1; ++g, v += L_.blocks) {
            for (int b = 0; b < L_.blocks; ++b) {
                const int c = L_.blockComp[b];
                const Component& k = L_.comp[c];
                planes[c][size_t(y * uint32_t(k.v) + uint32_t(L_.blockY[b])) * k.pw + x * uint32_t(k.h) + uint32_t(L_.blockX[b])] =
                    Mean(int16_t(v[b] + s.off[c]), k.q0);
            }
            if (++x == L_.perRow) x = 0, ++y;
        }
    });
    size_t n = 0;
    for (const Stretch* s : used) n += s->places.size();
    places.clear();
    places.reserve(n);
    for (size_t i = 0; i < used.size(); ++i) {
        const Stretch& s = *used[i];
        const uint64_t g1 = lastOf(i);
        for (const Place& p : s.places) {
            if (p.mcu < s.first || uint64_t(s.base + p.mcu) >= g1) continue;
            Place q = p;
            q.mcu = uint32_t(s.base + p.mcu);
            for (int c = 0; c < 4; ++c) q.pred[c] = int16_t(p.pred[c] + s.off[c]);
            places.push_back(q);
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------- progressive scans
inline void Need(BitReader& br, int n) { if (br.bits < n) br.Fill(); }

// A block's coefficients (in zigzag order) from a scan that gives some of them first ...
inline bool AcFirst(BitReader& br, const Scan& s, uint32_t& eob, int16_t* k)
{
    if (eob) { --eob; return true; }
    for (int i = s.ss; i <= s.se;) {
        Need(br, 32);
        const int rs = DecodeSymbol(br, *s.ac[0]);
        if (rs < 0) return false;
        const int r = rs >> 4, sz = rs & 15;
        if (sz) {
            i += r;
            if (i > s.se) return false;
            k[i++] = int16_t(Extend(br.Take(sz), sz) * (1 << s.al));
        } else if (r == 15) {
            i += 16;
        } else {
            eob = (1u << r) - 1;
            if (r) eob += uint32_t(br.Take(r));
            break;
        }
    }
    return true;
}

// ... and from one that gives them a bit more (JPEG G.1.2.3, as libjpeg reads it).
inline bool AcRefine(BitReader& br, const Scan& s, uint32_t& eob, int16_t* k)
{
    const int16_t up = int16_t(1 << s.al), down = int16_t(-(1 << s.al));
    const auto more = [&](int16_t& v) {
        Need(br, 1);
        if (br.Take(1) && !(v & up)) v = int16_t(v + (v >= 0 ? up : down));
    };
    int i = s.ss;
    if (!eob) {
        for (; i <= s.se; ++i) {
            Need(br, 32);
            const int rs = DecodeSymbol(br, *s.ac[0]);
            if (rs < 0) return false;
            int r = rs >> 4;
            int16_t v = 0;
            if (rs & 15) {
                v = br.Take(1) ? up : down;
            } else if (r != 15) {
                eob = 1u << r;
                if (r) eob += uint32_t(br.Take(r));
                break;
            }
            for (; i <= s.se; ++i) {  // past r coefficients that are still zero, those that are not refined on the way
                if (k[i]) more(k[i]);
                else if (--r < 0) break;
            }
            if (v && i <= s.se) k[i] = v;
        }
    }
    if (eob) {
        for (; i <= s.se; ++i)
            if (k[i]) more(k[i]);
        --eob;
    }
    return true;
}

// Those of a row of its blocks, and the row's end.
size_t PlacesInRow(const Component& k) { return (k.bw + kStride - 1) / kStride + 1; }

// Every kStride-th block of each row of a scan of one component.
struct ScanPlaces {
    std::vector<uint64_t> at;   // and, after those of a row, where the row ends
    std::vector<uint16_t> eob;  // blocks (this one the first) that the end-of-block run it is in still covers
};

// The blocks [b0, b1) of row by, br and eob being at b0. note: places are kept, from b0 = 0.
bool AcRow(BitReader& br, const Scan& s, uint32_t bw, uint32_t by, uint32_t b0, uint32_t b1, uint32_t& eob, int16_t* coef, ScanPlaces* note, size_t perRow)
{
    for (uint32_t x = b0; x < b1; ++x, coef += 64) {
        const uint64_t g = uint64_t(by) * bw + x;
        if (s.ri && g && g % s.ri == 0 && (note || x != b0)) {
            if (!br.Restart(int((g / s.ri - 1) & 7))) return false;
            eob = 0;
        }
        if (note && x % kStride == 0) {
            note->at[size_t(by) * perRow + x / kStride] = BitAt(br);
            note->eob[size_t(by) * perRow + x / kStride] = uint16_t(eob);
        }
        if (!(s.ah ? AcRefine(br, s, eob, coef) : AcFirst(br, s, eob, coef))) return false;
    }
    if (note) note->at[size_t(by) * perRow + perRow - 1] = BitAt(br);
    return !(br.zeros && br.Overrun());
}

// ---------------------------------------------------------------------------------------------- the reader
enum class Kind { Gray, Ycc, Rgb, Cmyk, Ycck };

class JpegTiles final : public TileReader {
public:
    ~JpegTiles() override
    {
        stop_ = true;
        for (std::thread& t : threads_) t.join();
    }
    bool Open(const std::wstring& path, const uint8_t* data, size_t size, std::string& why, const std::atomic<bool>* cancel, Progress* progress);
    ImagePtr Preview(const uint8_t* data, size_t size, std::string& why, const std::atomic<bool>* cancel);  // of a progressive one, without the file

    uint32_t Width() const override { return OrientationSwaps(orient_) ? L_.h : L_.w; }
    uint32_t Height() const override { return OrientationSwaps(orient_) ? L_.w : L_.h; }
    uint64_t WholeBytes() const override { return whole_; }
    std::shared_ptr<Image> Read(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel,
                                Progress* progress) override;
    bool RowsWhole(uint32_t) const override { return false; }
    std::shared_ptr<Image> Base(uint64_t mostBytes, bool fromCopy, uint32_t& shift, std::string& err, const std::atomic<bool>* cancel,
                                Progress* progress) override;
    void Turn(int orientation) override { orient_ = ComposeOrientation(orient_, orientation); }
    void SetFormat(const Image& of) override
    {
        cmyk_ = of.cmyk;
        color_ = of.color;
    }

private:
    bool Headers(const uint8_t* data, size_t size, bool dcOnly, std::string& why);
    bool WalkDc(const uint8_t* d, std::vector<uint8_t> planes[4], std::string& why, const std::atomic<bool>* cancel, Progress* progress);
    void NoteScans(int c, const std::shared_ptr<const Buffer>& file);
    bool MakeBase(std::vector<uint8_t> planes[4], std::string& why);
    ImagePtr ReadStored(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel, Progress* progress);
    bool Part(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* dst, size_t pitch, std::string& err, const std::atomic<bool>* cancel) const;
    bool CodeRows(uint32_t cx0, uint32_t cx1, uint32_t cy0, uint32_t cy1, BitWriter& w, std::string& err) const;
    bool CodeProgressiveRows(uint32_t cx0, uint32_t cx1, uint32_t cy0, uint32_t cy1, BitWriter& w, std::string& err, const std::atomic<bool>* cancel) const;
    bool CodeRow(const RowBlocks& rb, bool last, uint32_t row, BitWriter& w) const;
    std::shared_ptr<Image> Shaped(uint32_t w, uint32_t h) const;
    int PixelFormat() const { return kind_ == Kind::Gray ? TJPF_GRAY : kind_ == Kind::Cmyk || kind_ == Kind::Ycck ? TJPF_CMYK : TJPF_RGBA; }

    SharedFile file_;
    Layout L_;
    Kind kind_ = Kind::Ycc;
    int subsamp_ = 0;
    int orient_ = 1;
    uint64_t whole_ = 0;
    std::shared_ptr<const CmykTable> cmyk_;
    ColorInfo color_;
    ImagePtr base_;
    // One scan:
    std::vector<Place> places_;
    uint64_t end_ = 0;  // of its data in the file
    // Progressive:
    std::vector<int16_t> dc_[4];                // every block's DC
    std::vector<const Scan*> acScans_[4];       // the others, by component
    std::vector<ScanPlaces> acPlaces_[4];
    std::vector<std::thread> threads_;          // noting their places
    std::atomic<bool> stop_{false};
    mutable std::mutex m_;
    mutable std::condition_variable cv_;
    uint32_t noted_[4] = {};                    // under m_: rows of blocks done
    bool broken_ = false;                       // under m_: they do not decode
};

bool JpegTiles::Headers(const uint8_t* data, size_t size, bool dcOnly, std::string& why)
{
    tjhandle tj = tj3Init(TJINIT_DECOMPRESS);
    if (!tj) { why = "TurboJPEG init failed"; return false; }
    const bool ok = tj3DecompressHeader(tj, data, size) == 0 && tj3Get(tj, TJPARAM_PRECISION) == 8 && tj3Get(tj, TJPARAM_LOSSLESS) != 1;
    const int cs = tj3Get(tj, TJPARAM_COLORSPACE);
    subsamp_ = tj3Get(tj, TJPARAM_SUBSAMP);
    tj3Destroy(tj);
    if (!ok) { why = "not 8-bit and lossy"; return false; }
    if (subsamp_ < 0) { why = "chroma subsampling of an unusual kind"; return false; }
    kind_ = cs == TJCS_GRAY ? Kind::Gray : cs == TJCS_RGB ? Kind::Rgb : cs == TJCS_CMYK ? Kind::Cmyk : cs == TJCS_YCCK ? Kind::Ycck : Kind::Ycc;
    if ((kind_ == Kind::Rgb || kind_ == Kind::Cmyk) && subsamp_ != TJSAMP_444) { why = "chroma subsampling of an unusual kind"; return false; }
    if (!ParseLayout(data, size, dcOnly, L_, why)) return false;
    if (kind_ == Kind::Cmyk || kind_ == Kind::Ycck) {  // (as DecodeJpeg)
        SourceMeta meta;
        ReadSourceMeta(data, size, L"cmyk.jpg", meta);
        cmyk_ = CmykTable::For(meta.icc.data(), meta.icc.size());
    }
    orient_ = JpegOrientation(data, size);
    return true;
}

ImagePtr JpegTiles::Preview(const uint8_t* data, size_t size, std::string& why, const std::atomic<bool>* cancel)
{
    std::vector<uint8_t> planes[4];
    if (!Headers(data, size, true, why)) return nullptr;
    if (!L_.progressive || kind_ == Kind::Cmyk || kind_ == Kind::Ycck) { why = "not a progressive JPEG of colours"; return nullptr; }
    uint32_t shift = 0;
    return WalkDc(data, planes, why, cancel, nullptr) && MakeBase(planes, why) ? Base(~uint64_t(0), true, shift, why, nullptr, nullptr) : nullptr;
}

bool JpegTiles::Open(const std::wstring& path, const uint8_t* data, size_t size, std::string& why, const std::atomic<bool>* cancel, Progress* progress)
{
    const double t0 = NowMs();
    if (!file_.Open(path)) { why = "the file cannot be opened again"; return false; }
    // (what was decoded may have come out of a .gz, or the file may be another by now)
    uint8_t head[4096];
    const size_t n = std::min(size, sizeof(head));
    if (file_.size != size || !file_.ReadAt(0, head, n) || std::memcmp(head, data, n)) { why = "not the file at its path"; return false; }
    if (!Headers(data, size, false, why)) return false;
    whole_ = JpegWholeBytes(data, size);
    const double tParsed = NowMs();
    std::vector<uint8_t> planes[4];
    if (L_.progressive) {
        if (!WalkDc(data, planes, why, cancel, progress)) return false;
    } else {
        Walk walk(L_, data, size);
        if (!walk.Run(places_, end_, planes, why, cancel, progress)) return false;
    }
    const double tWalked = NowMs();
    if (!MakeBase(planes, why)) return false;
    Log("jpeg in tiles: %ux%u%s, headers %.1f ms, %s in %.1f ms, 1/8 of it in %.1f ms, %zu places (%.1f MB)", L_.w, L_.h, L_.progressive ? " progressive" : "",
        tParsed - t0, L_.progressive ? "DC scans" : "walked", tWalked - tParsed, NowMs() - tWalked, places_.size(), double(places_.size() * sizeof(Place)) / 1048576.0);
    if (L_.progressive) {
        // The places in the other scans, noted meanwhile: the file is kept in memory for as long as that takes.
        try {
            const auto file = std::make_shared<Buffer>(size);
            std::memcpy(file->data(), data, size);
            for (int c = 0; c < L_.nc; ++c) threads_.emplace_back([this, c, file] { NoteScans(c, file); });
        } catch (const std::bad_alloc&) {  // (the picture at 1/8 is there all the same)
            broken_ = true;
        }
    }
    return true;
}

// The DC scans of a progressive JPEG: every block's mean.
bool JpegTiles::WalkDc(const uint8_t* d, std::vector<uint8_t> planes[4], std::string& why, const std::atomic<bool>* cancel, Progress* progress)
{
    for (int c = 0; c < L_.nc; ++c) dc_[c].resize(size_t(L_.comp[c].pw) * L_.comp[c].ph);
    bool have[4] = {};
    uint64_t bytes = 0;
    for (const Scan& s : L_.scans) bytes += s.ss ? 0 : s.end - s.start;
    if (progress) progress->SetTotal(bytes);
    for (const Scan& s : L_.scans) {
        if (s.ss) {
            const int c = s.comp[0];
            acScans_[c].push_back(&s);
            continue;
        }
        // Its MCUs: the frame's, or one component's blocks.
        const bool alone = s.n == 1;
        const uint32_t cols = alone ? L_.comp[s.comp[0]].bw : L_.perRow, rows = alone ? L_.comp[s.comp[0]].bh : L_.rows;
        BitReader br;
        br.d = d;
        br.pos = s.start;
        br.end = s.end;
        int pred[4] = {};
        uint32_t toGo = s.ri, rst = 0;
        size_t told = br.pos;
        for (int i = 0; i < s.n; ++i) {
            if (!s.ah == have[s.comp[i]]) { why = "scans not as expected"; return false; }
            have[s.comp[i]] = true;
        }
        for (uint32_t y = 0; y < rows; ++y) {
            if (cancel && *cancel) { why = "cancelled"; return false; }
            for (uint32_t x = 0; x < cols; ++x) {
                if (s.ri) {
                    if (!toGo) {
                        if (!br.Restart(int(rst))) { why = "restart markers not as expected"; return false; }
                        rst = (rst + 1) & 7;
                        toGo = s.ri;
                        std::memset(pred, 0, sizeof(pred));
                    }
                    --toGo;
                }
                for (int i = 0; i < s.n; ++i) {
                    const Component& k = L_.comp[s.comp[i]];
                    const uint32_t kh = alone ? 1 : uint32_t(k.h), kv = alone ? 1 : uint32_t(k.v);
                    for (uint32_t v = 0; v < kv; ++v)
                        for (uint32_t h = 0; h < kh; ++h) {
                            int16_t& dc = dc_[s.comp[i]][size_t(y * kv + v) * k.pw + x * kh + h];
                            Need(br, 32);
                            if (s.ah) {
                                if (br.Take(1)) dc = int16_t(dc | (1 << s.al));
                                continue;
                            }
                            const int sz = DecodeSymbol(br, *s.dc[i]);
                            if (sz < 0 || sz > 11) { why = "the data does not decode as it should"; return false; }
                            if (sz) pred[i] += Extend(br.Take(sz), sz);
                            dc = int16_t(pred[i] * (1 << s.al));
                        }
                }
            }
            if (br.zeros && br.Overrun()) { why = "the data ends before the picture does"; return false; }
            if (progress) progress->Add(br.pos - told);
            told = br.pos;
        }
    }
    for (int c = 0; c < L_.nc; ++c) {
        const Component& k = L_.comp[c];
        if (!have[c]) { why = "a component without a DC scan"; return false; }
        planes[c].resize(dc_[c].size());
        ParallelRange(k.ph, 64, [&](size_t y0, size_t y1) {
            for (size_t i = y0 * k.pw; i < y1 * k.pw; ++i) planes[c][i] = Mean(dc_[c][i], k.q0);
        });
        const size_t perRow = PlacesInRow(k);
        acPlaces_[c].resize(acScans_[c].size());
        for (ScanPlaces& p : acPlaces_[c]) {
            p.at.resize(perRow * k.bh);
            p.eob.resize(perRow * k.bh);
        }
    }
    return true;
}

// On a thread of its own: where the blocks of component c are in each of its scans.
void JpegTiles::NoteScans(int c, const std::shared_ptr<const Buffer>& file)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const double t0 = NowMs();
    const Component& k = L_.comp[c];
    const size_t perRow = PlacesInRow(k);
    std::vector<BitReader> br(acScans_[c].size());
    std::vector<uint32_t> eob(br.size());
    for (size_t i = 0; i < br.size(); ++i) {
        br[i].d = file->data();
        br[i].pos = acScans_[c][i]->start;
        br[i].end = acScans_[c][i]->end;
    }
    bool ok = true;
    try {
        std::vector<int16_t> coef(size_t(k.bw) * 64);
        for (uint32_t y = 0; y < k.bh && ok; ++y) {
            if (stop_) return;
            std::fill(coef.begin(), coef.end(), int16_t(0));
            for (size_t i = 0; i < br.size() && ok; ++i) ok = AcRow(br[i], *acScans_[c][i], k.bw, y, 0, k.bw, eob[i], coef.data(), &acPlaces_[c][i], perRow);
            if (ok && (y % 16 == 15 || y + 1 == k.bh)) {
                {
                    std::lock_guard lk(m_);
                    noted_[c] = y + 1;
                }
                cv_.notify_all();
            }
        }
    } catch (...) {
        ok = false;
    }
    if (!ok) {
        {
            std::lock_guard lk(m_);
            broken_ = true;
        }
        cv_.notify_all();
    }
    Log("jpeg in tiles: component %d, places in %zu scans %s in %.1f ms", c, br.size(), ok ? "noted" : "not noted (they do not decode)", NowMs() - t0);
}

std::shared_ptr<Image> JpegTiles::Shaped(uint32_t w, uint32_t h) const
{
    auto img = std::make_shared<Image>();
    img->Allocate(w, h, kind_ == Kind::Gray ? 1 : 3, PixelType::U8, 8);
    img->cmyk = cmyk_;
    img->color = color_;
    img->format = "JPEG";
    img->decoder = "libjpeg-turbo";
    return img;
}

// The picture at 1/8 from its blocks' means.
bool JpegTiles::MakeBase(std::vector<uint8_t> planes[4], std::string& why)
{
    const uint32_t w = Halved(L_.w, kBaseShift), h = Halved(L_.h, kBaseShift);
    ImagePtr img = Shaped(w, h);
    if (kind_ == Kind::Gray) {
        for (uint32_t y = 0; y < h; ++y) std::memcpy(img->Row(y), planes[0].data() + size_t(y) * L_.comp[0].pw, w);
    } else if (kind_ == Kind::Rgb || kind_ == Kind::Cmyk) {
        const int nc = kind_ == Kind::Rgb ? 3 : 4;
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t* d = img->Row(y);
            const uint8_t* s[4] = {};
            for (int c = 0; c < nc; ++c) s[c] = planes[c].data() + size_t(y) * L_.comp[c].pw;
            for (uint32_t x = 0; x < w; ++x, d += 4)
                for (int c = 0; c < 4; ++c) d[c] = c < nc ? s[c][x] : 255;
        }
    } else {
        const unsigned char* from[3] = {planes[0].data(), planes[1].data(), planes[2].data()};
        int strides[3] = {int(L_.comp[0].pw), int(L_.comp[1].pw), int(L_.comp[2].pw)};
        tjhandle tj = tj3Init(TJINIT_DECOMPRESS);
        const bool ok = tj && tj3Set(tj, TJPARAM_SUBSAMP, subsamp_) == 0 &&
                        tj3DecodeYUVPlanes8(tj, from, strides, img->pixels.data(), int(w), int(img->RowBytes()), int(h), TJPF_RGBA) == 0;
        if (!ok) why = std::string("the picture at 1/8: ") + (tj ? tj3GetErrorStr(tj) : "TurboJPEG init failed");
        if (tj) tj3Destroy(tj);
        if (!ok) return false;
        if (kind_ == Kind::Ycck)  // (the inks as TurboJPEG gives them: C = 255 - R ..., K as it is)
            for (uint32_t y = 0; y < h; ++y) {
                uint8_t* d = img->Row(y);
                const uint8_t* k = planes[3].data() + size_t(y) * L_.comp[3].pw;
                for (uint32_t x = 0; x < w; ++x, d += 4) d[0] = 255 - d[0], d[1] = 255 - d[1], d[2] = 255 - d[2], d[3] = k[x];
            }
    }
    if (kind_ == Kind::Cmyk || kind_ == Kind::Ycck) InvertCmykSamples(*img);  // (stored inverted, as Adobe writes them)
    base_ = std::move(img);
    return true;
}

bool JpegTiles::CodeRow(const RowBlocks& rb, bool last, uint32_t row, BitWriter& w) const
{
    const PartTables& t = PartTables::Get();
    int lastDc[4] = {};
    w.Reserve(rb.dc.size() * 32 + rb.ac.size() * 8 + 64);
    for (size_t i = 0, n = rb.dc.size(); i < n; ++i)
        if (!CodeBlock<true>(rb, i, lastDc[L_.blockComp[i % size_t(L_.blocks)]], 0, 0, nullptr, &t.dc, &t.ac, &w)) return false;
    w.Pad();
    if (!last) w.Marker(uint8_t(0xD0 + (row & 7)));
    return true;
}

// The blocks of MCUs [cx0, cx1) x [cy0, cy1) coded again, a restart interval a row.
bool JpegTiles::CodeRows(uint32_t cx0, uint32_t cx1, uint32_t cy0, uint32_t cy1, BitWriter& w, std::string& err) const
{
    const Scan& s = L_.scans[0];
    const auto from = [&](uint64_t mcu) {  // the last place at or before it
        return std::upper_bound(places_.begin(), places_.end(), mcu, [](uint64_t m, const Place& p) { return m < p.mcu; }) - 1;
    };
    const auto upTo = [&](uint64_t mcu) {  // the end of the data of the MCUs before it (a little more)
        const auto it = std::lower_bound(places_.begin(), places_.end(), mcu, [](const Place& p, uint64_t m) { return p.mcu < m; });
        return it == places_.end() ? end_ : std::min<uint64_t>(end_, (it->at >> 3) + 2);
    };
    const uint64_t begin = from(uint64_t(cy0) * L_.perRow + cx0)->at >> 3, end = upTo(uint64_t(cy1 - 1) * L_.perRow + cx1);
    Buffer data(size_t(end - begin));
    if (!file_.ReadAt(begin, data.data(), data.size())) { err = "the file cannot be read"; return false; }
    const HuffDecode *dct[10] = {}, *act[10] = {};
    for (int b = 0; b < L_.blocks; ++b)
        for (int i = 0; i < s.n; ++i)
            if (s.comp[i] == L_.blockComp[b]) dct[b] = s.dc[i].get(), act[b] = s.ac[i].get();
    RowBlocks rb;
    for (uint32_t y = cy0; y < cy1; ++y) {
        const uint64_t g0 = uint64_t(y) * L_.perRow + cx0, g1 = g0 + (cx1 - cx0);
        const Place& p = *from(g0);
        BitReader br;
        br.d = data.data();
        br.end = data.size();
        GoTo(br, p.at - (begin << 3));
        int pred[4];
        for (int c = 0; c < 4; ++c) pred[c] = p.pred[c];
        rb.Clear();
        for (uint64_t g = p.mcu; g < g1; ++g) {
            if (s.ri && g % s.ri == 0 && g != p.mcu) {
                if (!br.Restart(int((g / s.ri - 1) & 7))) { err = "the data does not decode as it did"; return false; }
                std::memset(pred, 0, sizeof(pred));
            }
            for (int b = 0; b < L_.blocks; ++b)
                if (!DecodeBlock(br, *dct[b], *act[b], pred[L_.blockComp[b]], g >= g0 ? &rb : nullptr)) { err = "the data does not decode as it did"; return false; }
        }
        if (!CodeRow(rb, y + 1 == cy1, y - cy0, w)) { err = "coefficients out of range"; return false; }
    }
    return true;
}

bool JpegTiles::CodeProgressiveRows(uint32_t cx0, uint32_t cx1, uint32_t cy0, uint32_t cy1, BitWriter& w, std::string& err, const std::atomic<bool>* cancel) const
{
    {   // the places in those rows
        std::unique_lock lk(m_);
        const auto there = [&] {
            for (int c = 0; c < L_.nc; ++c)
                if (noted_[c] < std::min(L_.comp[c].bh, cy1 * uint32_t(L_.comp[c].v))) return false;
            return true;
        };
        while (!there()) {
            if (broken_) { err = "the scans do not decode as they should"; return false; }
            if (stop_ || (cancel && *cancel)) { err = "cancelled"; return false; }
            cv_.wait_for(lk, std::chrono::milliseconds(20));
        }
    }
    // The region's blocks of each component: from the place before its left edge.
    std::vector<int16_t> coef[4];
    uint32_t left[4] = {}, wide[4] = {};
    for (int c = 0; c < L_.nc; ++c) {
        const Component& k = L_.comp[c];
        const uint32_t kv = uint32_t(k.v), kh = uint32_t(k.h);
        const uint32_t y0 = cy0 * kv, y1 = std::min(k.bh, cy1 * kv), x0 = cx0 * kh / kStride * kStride, x1 = std::min(k.bw, cx1 * kh);
        left[c] = x0;
        wide[c] = cx1 * kh - x0;
        coef[c].assign(size_t(wide[c]) * (cy1 - cy0) * kv * 64, 0);
        const size_t perRow = PlacesInRow(k);
        for (size_t i = 0; i < acScans_[c].size(); ++i) {
            const Scan& s = *acScans_[c][i];
            const ScanPlaces& p = acPlaces_[c][i];
            const uint64_t begin = p.at[y0 * perRow + x0 / kStride] >> 3;
            const uint64_t end = std::min<uint64_t>(s.end, (p.at[size_t(y1 - 1) * perRow + (x1 + kStride - 1) / kStride] >> 3) + 2);
            Buffer data(size_t(end - begin));
            if (!file_.ReadAt(begin, data.data(), data.size())) { err = "the file cannot be read"; return false; }
            for (uint32_t y = y0; y < y1; ++y) {
                const size_t at = size_t(y) * perRow + x0 / kStride;
                BitReader br;
                br.d = data.data();
                br.end = data.size();
                GoTo(br, p.at[at] - (begin << 3));
                uint32_t eob = p.eob[at];
                if (!AcRow(br, s, k.bw, y, x0, x1, eob, coef[c].data() + size_t(y - y0) * wide[c] * 64, nullptr, perRow)) {
                    err = "the scans do not decode as they did";
                    return false;
                }
            }
        }
    }
    RowBlocks rb;
    for (uint32_t y = cy0; y < cy1; ++y) {
        rb.Clear();
        for (uint32_t x = cx0; x < cx1; ++x)
            for (int b = 0; b < L_.blocks; ++b) {
                const int c = L_.blockComp[b];
                const Component& k = L_.comp[c];
                const uint32_t bx = x * uint32_t(k.h) + uint32_t(L_.blockX[b]), by = y * uint32_t(k.v) + uint32_t(L_.blockY[b]);
                rb.dc.push_back(dc_[c][size_t(by) * k.pw + bx]);
                rb.first.push_back(uint32_t(rb.ac.size()));
                const int16_t* v = coef[c].data() + (size_t(by - cy0 * uint32_t(k.v)) * wide[c] + (bx - left[c])) * 64;
                for (int i = 1; i < 64; ++i)
                    if (v[i]) rb.ac.push_back(uint32_t(i) << 16 | uint16_t(v[i]));
            }
        if (!CodeRow(rb, y + 1 == cy1, y - cy0, w)) { err = "coefficients out of range"; return false; }
    }
    return true;
}

// The pixels (x, y, w, h) of the picture as stored, at full size.
bool JpegTiles::Part(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* dst, size_t pitch, std::string& err, const std::atomic<bool>* cancel) const
{
    // An MCU more on every side where the chroma is made larger from its neighbours.
    const uint32_t mx = L_.mw > 8 || L_.mh > 8 ? 1 : 0;
    const uint32_t cx0 = x / L_.mw - std::min(x / L_.mw, mx), cy0 = y / L_.mh - std::min(y / L_.mh, mx);
    const uint32_t cx1 = std::min(L_.perRow, (x + w + L_.mw - 1) / L_.mw + mx), cy1 = std::min(L_.rows, (y + h + L_.mh - 1) / L_.mh + mx);
    const uint32_t pw = std::min(L_.w - cx0 * L_.mw, (cx1 - cx0) * L_.mw), ph = std::min(L_.h - cy0 * L_.mh, (cy1 - cy0) * L_.mh);
    const PartTables& t = PartTables::Get();
    std::vector<uint8_t> head = L_.head;
    head[L_.sofAt + 5] = uint8_t(ph >> 8);
    head[L_.sofAt + 6] = uint8_t(ph);
    head[L_.sofAt + 7] = uint8_t(pw >> 8);
    head[L_.sofAt + 8] = uint8_t(pw);
    head.insert(head.end(), t.dht.begin(), t.dht.end());
    head.insert(head.end(), {0xFF, 0xDD, 0x00, 0x04, uint8_t((cx1 - cx0) >> 8), uint8_t(cx1 - cx0)});
    head.insert(head.end(), L_.sos.begin(), L_.sos.end());
    BitWriter jpeg;
    jpeg.Reserve(head.size() + 2);
    std::memcpy(jpeg.mem.get(), head.data(), head.size());
    jpeg.n = head.size();
    if (!(L_.progressive ? CodeProgressiveRows(cx0, cx1, cy0, cy1, jpeg, err, cancel) : CodeRows(cx0, cx1, cy0, cy1, jpeg, err))) return false;
    jpeg.Marker(0xD9);
    if (cancel && *cancel) { err = "cancelled"; return false; }
    const int pf = PixelFormat();
    const size_t pb = kind_ == Kind::Gray ? 1 : 4;
    Buffer px(size_t(pw) * ph * pb);
    tjhandle tj = tj3Init(TJINIT_DECOMPRESS);
    const bool ok = tj && tj3DecompressHeader(tj, jpeg.mem.get(), jpeg.n) == 0 && uint32_t(tj3Get(tj, TJPARAM_JPEGWIDTH)) == pw &&
                    uint32_t(tj3Get(tj, TJPARAM_JPEGHEIGHT)) == ph && tj3Decompress8(tj, jpeg.mem.get(), jpeg.n, px.data(), int(pw * pb), pf) == 0;
    if (!ok) err = std::string("a part: ") + (tj ? tj3GetErrorStr(tj) : "TurboJPEG init failed");
    if (tj) tj3Destroy(tj);
    if (!ok) return false;
    const size_t left = size_t(x - cx0 * L_.mw) * pb, top = y - cy0 * L_.mh;
    const bool inks = kind_ == Kind::Cmyk || kind_ == Kind::Ycck;
    for (uint32_t r = 0; r < h; ++r) {
        const uint8_t* s = px.data() + (top + r) * size_t(pw) * pb + left;
        uint8_t* t = dst + size_t(r) * pitch;
        if (inks) for (size_t i = 0; i < size_t(w) * pb; ++i) t[i] = uint8_t(~s[i]);  // (stored inverted, as Adobe writes them)
        else std::memcpy(t, s, size_t(w) * pb);
    }
    return true;
}

// x, y, w, h of the picture as stored, reduced 2^shift times: the mean of its pixels, as a whole picture is reduced.
ImagePtr JpegTiles::ReadStored(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel,
                               Progress* progress)
{
    ImagePtr out = Shaped(w, h);
    const size_t pb = out->PixelBytes();
    const uint32_t step = std::max(1u, kBandRows >> shift), bands = (h + step - 1) / step;
    std::atomic<bool> bad{false};
    std::mutex m;
    const auto fail = [&](const std::string& e) {
        std::lock_guard lk(m);
        if (!bad.exchange(true)) err = e;
    };
    ParallelFor(bands, [&](size_t i) {
        if (bad) return;
        try {
            std::string e;
            const uint32_t r0 = uint32_t(i) * step, rows = std::min(step, h - r0);
            const uint32_t sx = x << shift, sy = (y + r0) << shift;
            uint32_t sw = uint32_t(std::min<uint64_t>(uint64_t(w) << shift, L_.w - sx)), sh = uint32_t(std::min<uint64_t>(uint64_t(rows) << shift, L_.h - sy));
            if (cancel && *cancel) { fail("cancelled"); return; }
            if (!shift) {
                if (!Part(sx, sy, sw, sh, out->Row(r0), out->RowBytes(), e, cancel)) fail(e);
            } else {
                Buffer px(size_t(sw) * sh * pb);
                if (!Part(sx, sy, sw, sh, px.data(), size_t(sw) * pb, e, cancel)) { fail(e); return; }
                for (uint32_t left = shift; left;) {  // by 4, by 4 ... and by 2, the last into its place
                    const uint32_t by = left >= 2 ? 4 : 2;
                    left -= by == 4 ? 2 : 1;
                    const uint32_t dw = (sw + by - 1) / by, dh = (sh + by - 1) / by;
                    if (!left) {
                        ReduceBlock(out->type, out->channels, by, px.data(), size_t(sw) * pb, sw, sh, out->Row(r0), out->RowBytes(), false);
                    } else {
                        Buffer next(size_t(dw) * dh * pb);
                        ReduceBlock(out->type, out->channels, by, px.data(), size_t(sw) * pb, sw, sh, next.data(), size_t(dw) * pb, false);
                        px = std::move(next);
                    }
                    sw = dw;
                    sh = dh;
                }
            }
            if (progress) progress->Add(uint64_t(rows) * w);
        } catch (const std::bad_alloc&) {
            fail("not enough memory for a part of the picture");
        }
    });
    return bad ? nullptr : out;
}

std::shared_ptr<Image> JpegTiles::Read(uint32_t shift, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::string& err, const std::atomic<bool>* cancel,
                                       Progress* progress)
{
    try {
        const uint32_t lw = Halved(L_.w, shift), lh = Halved(L_.h, shift);
        const bool swaps = OrientationSwaps(orient_);
        if (!w || !h || uint64_t(x) + w > (swaps ? lh : lw) || uint64_t(y) + h > (swaps ? lw : lh)) { err = "JPEG: a part outside the image"; return nullptr; }
        // The rectangle as stored: the orientation's corners.
        double ax, ay, bx, by;
        OrientedToImage(orient_, lw, lh, x, y, ax, ay);
        OrientedToImage(orient_, lw, lh, double(x) + w, double(y) + h, bx, by);
        const uint32_t sx = uint32_t(std::lround(std::min(ax, bx))), sy = uint32_t(std::lround(std::min(ay, by)));
        ImagePtr img = ReadStored(shift, sx, sy, swaps ? h : w, swaps ? w : h, err, cancel, progress);
        if (img) ApplyOrientation(*img, orient_);
        else err = "JPEG: " + err;
        return img;
    } catch (const std::bad_alloc&) {
        err = "not enough memory for a part of the picture";
    } catch (const std::exception& ex) {
        err = ex.what();
    }
    return nullptr;
}

std::shared_ptr<Image> JpegTiles::Base(uint64_t mostBytes, bool, uint32_t& shift, std::string& err, const std::atomic<bool>* cancel, Progress* progress)
{
    shift = kBaseShift;
    if (base_) {
        ImagePtr img = std::move(base_);
        ApplyOrientation(*img, orient_);
        return img;
    }
    const uint32_t w = Halved(L_.w, shift), h = Halved(L_.h, shift);
    if (uint64_t(w) * h * 4 > mostBytes) { err = "too large"; return nullptr; }
    return Read(shift, 0, 0, OrientationSwaps(orient_) ? h : w, OrientationSwaps(orient_) ? w : h, err, cancel, progress);
}

}  // namespace

uint64_t JpegWholeBytes(const uint8_t* d, size_t size)
{
    for (size_t p = 2; p + 10 < size && d[p] == 0xFF;) {
        const uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }
        if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7) || m == 0x01) { p += 2; continue; }
        if (m == 0xDA || m == 0xD9) return 0;
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            const uint64_t px = uint64_t(ReadBE16(d + p + 5)) * ReadBE16(d + p + 7);
            const int nc = d[p + 9];
            uint64_t bytes = px * (nc == 1 ? 1 : 4) * (d[p + 4] > 8 ? 2 : 1);
            if (m == 0xC2 || m == 0xC6 || m == 0xCA || m == 0xCE) {  // progressive: all of its coefficients too, 16 bits each
                int hmax = 1, vmax = 1, all = 0;
                for (int c = 0; c < nc && p + 12 + 3 * size_t(c) < size; ++c) {
                    const int h = d[p + 11 + 3 * size_t(c)] >> 4, v = d[p + 11 + 3 * size_t(c)] & 15;
                    hmax = std::max(hmax, h);
                    vmax = std::max(vmax, v);
                    all += h * v;
                }
                bytes += nc == 1 ? px * 2 : px * 2 * uint64_t(all) / uint64_t(hmax * vmax);
            }
            return bytes;
        }
        p += 2 + size_t(ReadBE16(d + p + 2));
    }
    return 0;
}

std::shared_ptr<TileReader> OpenJpegTiles(const std::wstring& path, const uint8_t* data, size_t size, std::string& why, const std::atomic<bool>* cancel,
                                          Progress* progress)
{
    auto t = std::make_shared<JpegTiles>();
    if (!t->Open(path, data, size, why, cancel, progress)) return nullptr;
    return t;
}

bool DecodeJpegDc(const uint8_t* data, size_t size, Image& out, std::string& why, const std::atomic<bool>* cancel)
{
    JpegTiles t;
    ImagePtr img = t.Preview(data, size, why, cancel);
    if (!img) return false;
    out = std::move(*img);
    out.scale = double(1u << kBaseShift);
    out.fullWidth = t.Width();
    out.fullHeight = t.Height();
    out.orientation = JpegOrientation(data, size);
    out.decoder = "Deneb (DC preview)";
    return true;
}

bool DecodeJpegInTiles(const uint8_t* data, size_t size, const DecodeOptions& opt, Image& out, std::string& why)
{
    std::shared_ptr<TileReader> tiles = OpenJpegTiles(opt.sourcePath, data, size, why, opt.cancel, opt.progress);
    if (!tiles) return false;
    uint32_t shift = 0;
    ImagePtr base = tiles->Base(~uint64_t(0), true, shift, why, opt.cancel, opt.progress);
    if (!base) return false;
    out = std::move(*base);
    out.fullWidth = tiles->Width();
    out.fullHeight = tiles->Height();
    out.scale = double(uint64_t(1) << shift);
    out.orientation = JpegOrientation(data, size);
    out.details = Format("1/%u of %ux%u in memory, tiles from the file", 1u << shift, tiles->Width(), tiles->Height());
    out.tiles = std::move(tiles);
    return true;
}

} // namespace deneb
