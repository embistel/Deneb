#pragma once
// The Huffman coding of a JPEG's scan, block by block: read (BitReader, DecodeBlock) and written again (BitWriter, CodeBlock).
// For the lossless crop (codec/jpegcrop.cpp) and for a JPEG read in tiles (codec/jpegtiles.cpp).
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace deneb::jpegscan {

constexpr int kFastBits = 9;

struct HuffSpec {        // a table as DHT gives it: how many codes of each length, the values in code order
    uint8_t counts[16] = {};
    uint8_t values[256] = {};
    int n = 0;
    bool defined = false;
};

struct HuffDecode {
    uint16_t fast[1 << kFastBits];  // (length << 8) | value of the code the next kFastBits bits start with; 0: longer
    int32_t maxcode[17];            // the largest code of each length (-1: none)
    int32_t offset[17];             // a code's value is values[code + offset[length]]
    uint8_t values[256];
};

struct HuffEncode {
    uint32_t code[256];
    uint8_t size[256];              // 0: the value has no code
};

inline bool MakeDecode(const HuffSpec& s, HuffDecode& t)
{
    std::memset(t.fast, 0, sizeof(t.fast));
    int code = 0, k = 0;
    for (int len = 1; len <= 16; ++len) {
        t.offset[len] = k - code;
        const int n = s.counts[len - 1];
        for (int i = 0; i < n; ++i, ++k, ++code)
            if (len <= kFastBits)
                for (int j = 0, shift = kFastBits - len; j < (1 << shift); ++j) t.fast[(code << shift) | j] = uint16_t((len << 8) | s.values[k]);
        t.maxcode[len] = n ? code - 1 : -1;
        if (code >= (1 << len)) return false;  // more codes than fit, or one of all ones (libjpeg refuses both)
        code <<= 1;
    }
    std::memcpy(t.values, s.values, sizeof(t.values));
    return true;
}

inline void MakeEncode(const HuffSpec& s, HuffEncode& e)
{
    std::memset(e.size, 0, sizeof(e.size));
    int code = 0, k = 0;
    for (int len = 1; len <= 16; ++len) {
        for (int i = 0; i < s.counts[len - 1]; ++i, ++k, ++code) {
            e.code[s.values[k]] = uint32_t(code);
            e.size[s.values[k]] = uint8_t(len);
        }
        code <<= 1;
    }
}

// Code lengths for the counts of each value, at most 16 bits (JPEG Annex K.2, as libjpeg's jpeg_gen_optimal_table):
// a value 256 that is never coded takes the all-ones code, which JPEG forbids.
inline bool OptimalTable(const uint64_t* counts, HuffSpec& s)
{
    uint64_t freq[257];
    std::memcpy(freq, counts, 256 * sizeof(uint64_t));
    freq[256] = 1;
    int codesize[257] = {}, others[257];
    std::fill(std::begin(others), std::end(others), -1);
    for (;;) {
        int c1 = -1, c2 = -1;
        uint64_t v = ~uint64_t(0);
        for (int i = 0; i <= 256; ++i)  // the least frequent (on a tie, the larger value) ...
            if (freq[i] && freq[i] <= v) { v = freq[i]; c1 = i; }
        v = ~uint64_t(0);
        for (int i = 0; i <= 256; ++i)  // ... and the next
            if (freq[i] && freq[i] <= v && i != c1) { v = freq[i]; c2 = i; }
        if (c2 < 0) break;
        freq[c1] += freq[c2];
        freq[c2] = 0;
        ++codesize[c1];
        while (others[c1] >= 0) { c1 = others[c1]; ++codesize[c1]; }
        others[c1] = c2;
        ++codesize[c2];
        while (others[c2] >= 0) { c2 = others[c2]; ++codesize[c2]; }
    }
    int bits[33] = {};
    for (int i = 0; i <= 256; ++i)
        if (codesize[i]) {
            if (codesize[i] > 32) return false;
            ++bits[codesize[i]];
        }
    for (int i = 32; i > 16; --i)  // longer than 16: a pair of them moves up, a shorter code makes room
        while (bits[i] > 0) {
            int j = i - 2;
            while (bits[j] == 0) --j;
            bits[i] -= 2;
            ++bits[i - 1];
            bits[j + 1] += 2;
            --bits[j];
        }
    int i = 16;
    while (bits[i] == 0) --i;
    --bits[i];  // value 256's code
    s.n = 0;
    for (int len = 1; len <= 16; ++len) s.counts[len - 1] = uint8_t(bits[len]);
    for (int len = 1; len <= 32; ++len)
        for (int j = 0; j < 256; ++j)
            if (codesize[j] == len) s.values[s.n++] = uint8_t(j);
    s.defined = true;
    return true;
}

// The scan's entropy-coded bits, markers left where they are: past one (or the end) the bits are zeros, counted.
struct BitReader {
    const uint8_t* d = nullptr;
    size_t pos = 0, end = 0;
    uint64_t acc = 0;  // the next bits, from the top
    int bits = 0;      // how many there are
    int zeros = 0;     // bytes of zeros put in past a marker or the end
    void Fill()
    {
        while (bits <= 56) {
            if (pos + 8 <= end) {  // eight bytes with no 0xFF: as many as fit, at once
                uint64_t w;
                std::memcpy(&w, d + pos, 8);
                w = _byteswap_uint64(w);
                if (!(((~w) - 0x0101010101010101ull) & w & 0x8080808080808080ull)) {
                    const int take = (64 - bits) >> 3;
                    const uint64_t add = take >= 8 ? w : (w >> (64 - 8 * take)) << (64 - 8 * take);
                    acc |= add >> bits;
                    bits += 8 * take;
                    pos += size_t(take);
                    return;
                }
            }
            uint64_t c = 0;
            if (pos < end) {
                c = d[pos];
                if (c == 0xFF) {
                    if (pos + 1 < end && d[pos + 1] == 0) pos += 2;  // a stuffed 0xFF
                    else { c = 0; ++zeros; }                         // a marker (or fill bytes before one): stays
                } else {
                    ++pos;
                }
            } else {
                ++zeros;
            }
            acc |= c << (56 - bits);
            bits += 8;
        }
    }
    int Take(int n)  // 1..16 bits
    {
        const int v = int(acc >> (64 - n));
        acc <<= n;
        bits -= n;
        return v;
    }
    bool Overrun() const { return bits < 8 * zeros; }  // bits past the data were taken as if they were data
    // The restart marker RSTn the interval just decoded must end at: no more than its padding (7 bits) left before it.
    bool Restart(int n)
    {
        const int left = bits - 8 * zeros;
        if (left < 0 || left > 7) return false;
        size_t p = pos;
        while (p + 1 < end && d[p] == 0xFF && d[p + 1] == 0xFF) ++p;
        if (p + 1 >= end || d[p] != 0xFF || d[p + 1] != 0xD0 + n) return false;
        pos = p + 2;
        acc = 0;
        bits = zeros = 0;
        return true;
    }
};

inline int DecodeSymbol(BitReader& br, const HuffDecode& t)  // br holds 16 bits or more
{
    const uint16_t f = t.fast[br.acc >> (64 - kFastBits)];
    if (f) {
        br.acc <<= f >> 8;
        br.bits -= f >> 8;
        return f & 0xFF;
    }
    for (int len = kFastBits + 1; len <= 16; ++len) {
        const int32_t code = int32_t(br.acc >> (64 - len));
        if (code <= t.maxcode[len]) {
            br.acc <<= len;
            br.bits -= len;
            return t.values[code + t.offset[len]];
        }
    }
    return -1;
}

inline int Extend(int v, int s) { return v < (1 << (s - 1)) ? v - (1 << s) + 1 : v; }

// The blocks of the region in one MCU row: absolute DC, and the nonzero AC coefficients as (zigzag index << 16) | value.
struct RowBlocks {
    std::vector<int32_t> dc;
    std::vector<uint32_t> first;  // a block's first entry in ac
    std::vector<uint32_t> ac;
    void Clear() { dc.clear(); first.clear(); ac.clear(); }
};

// One block: its DC difference added to pred, its AC coefficients; kept in keep when not null.
inline bool DecodeBlock(BitReader& br, const HuffDecode& dct, const HuffDecode& act, int& pred, RowBlocks* keep)
{
    if (br.bits < 32) br.Fill();
    const int s = DecodeSymbol(br, dct);
    if (s < 0 || s > 11) return false;
    if (s) pred += Extend(br.Take(s), s);
    if (keep) {
        keep->dc.push_back(pred);
        keep->first.push_back(uint32_t(keep->ac.size()));
    }
    for (int k = 1; k < 64;) {
        if (br.bits < 32) br.Fill();
        const int rs = DecodeSymbol(br, act);
        if (rs < 0) return false;
        const int r = rs >> 4, sz = rs & 15;
        if (sz) {
            k += r;
            if (k > 63) return false;
            const int v = Extend(br.Take(sz), sz);
            if (keep) keep->ac.push_back((uint32_t(k) << 16) | uint16_t(int16_t(v)));
            ++k;
        } else if (r == 15) {
            k += 16;  // sixteen zeros
        } else {
            break;    // end of block
        }
    }
    return true;
}

// The crop's entropy-coded data, stuffed, into memory that grows as needed.
struct BitWriter {
    std::unique_ptr<uint8_t[]> mem;
    size_t n = 0, cap = 0;
    uint64_t acc = 0;  // the bits not out yet: the low `bits` of acc
    int bits = 0;
    void Reserve(size_t more)
    {
        if (n + more <= cap) return;
        const size_t want = std::max(n + more, cap + cap / 2 + (size_t(1) << 16));
        std::unique_ptr<uint8_t[]> m(new uint8_t[want]);
        if (n) std::memcpy(m.get(), mem.get(), n);
        mem = std::move(m);
        cap = want;
    }
    void Drain()
    {
        while (bits >= 8) {
            const uint8_t b = uint8_t(acc >> (bits - 8));
            mem[n++] = b;
            if (b == 0xFF) mem[n++] = 0;
            bits -= 8;
        }
    }
    void Put(uint32_t code, int size)
    {
        acc = (acc << size) | code;
        bits += size;
        if (bits >= 32) Drain();
    }
    void Pad()  // to a whole byte, with ones
    {
        if (bits & 7) Put((1u << (8 - (bits & 7))) - 1, 8 - (bits & 7));
        Drain();
    }
    void Marker(uint8_t m)
    {
        Reserve(2);
        mem[n++] = 0xFF;
        mem[n++] = m;
    }
};

struct Counts {  // how often each value of each table is coded: [slot][value]
    uint64_t dc[4][256] = {};
    uint64_t ac[4][256] = {};
};

// One block coded (Code) or its symbols counted.
template <bool Code>
inline bool CodeBlock(const RowBlocks& rb, size_t i, int& last, int dcSlot, int acSlot, Counts* counts, const HuffEncode* dce,
                      const HuffEncode* ace, BitWriter* w)
{
    const int dcv = rb.dc[i], diff = dcv - last;
    last = dcv;
    const int dn = std::bit_width(unsigned(diff < 0 ? -diff : diff));
    if (dn > 11) return false;
    if constexpr (Code) {
        if (!dce->size[dn]) return false;
        w->Put(dce->code[dn], dce->size[dn]);
        if (dn) w->Put(uint32_t(diff < 0 ? diff - 1 : diff) & ((1u << dn) - 1), dn);
    } else {
        ++counts->dc[dcSlot][dn];
    }
    const uint32_t a0 = rb.first[i], a1 = i + 1 < rb.first.size() ? rb.first[i + 1] : uint32_t(rb.ac.size());
    int k = 0;  // the last coefficient coded
    for (uint32_t j = a0; j < a1; ++j) {
        const int z = int(rb.ac[j] >> 16), v = int16_t(rb.ac[j] & 0xFFFF);
        int r = z - k - 1;
        for (; r > 15; r -= 16) {
            if constexpr (Code) {
                if (!ace->size[0xF0]) return false;
                w->Put(ace->code[0xF0], ace->size[0xF0]);
            } else {
                ++counts->ac[acSlot][0xF0];
            }
        }
        const int s = std::bit_width(unsigned(v < 0 ? -v : v));
        if (s > 10) return false;
        const int sym = (r << 4) | s;
        if constexpr (Code) {
            if (!ace->size[sym]) return false;
            w->Put(ace->code[sym], ace->size[sym]);
            w->Put(uint32_t(v < 0 ? v - 1 : v) & ((1u << s) - 1), s);
        } else {
            ++counts->ac[acSlot][sym];
        }
        k = z;
    }
    if (k < 63) {  // end of block
        if constexpr (Code) {
            if (!ace->size[0]) return false;
            w->Put(ace->code[0], ace->size[0]);
        } else {
            ++counts->ac[acSlot][0];
        }
    }
    return true;
}

} // namespace deneb::jpegscan
