// gzip (member-parallel) and zstd decompression into memory.
#include "codec/codec.h"

#include <libdeflate.h>
#include <zlib.h>
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace deneb {

namespace {
struct Inflater {
    libdeflate_decompressor* d = libdeflate_alloc_decompressor();
    ~Inflater() { if (d) libdeflate_free_decompressor(d); }
};
libdeflate_decompressor* ThreadInflater()
{
    thread_local Inflater t;
    return t.d;
}

// Plain sequential member-by-member inflate (always correct; used when the parallel plan fails).
bool GunzipSequential(const uint8_t* data, size_t size, Buffer& out, std::string& err, size_t sizeHint, int* members)
{
    libdeflate_decompressor* d = ThreadInflater();
    size_t cap = std::max<size_t>(sizeHint, size * 4 + 4096);
    Buffer buf(cap);
    size_t inPos = 0, outPos = 0;
    int count = 0;
    while (inPos + 18 <= size) {
        if (data[inPos] != 0x1F || data[inPos + 1] != 0x8B) break;  // trailing garbage / padding
        size_t inUsed = 0, outUsed = 0;
        libdeflate_result r = libdeflate_gzip_decompress_ex(d, data + inPos, size - inPos, buf.data() + outPos,
            cap - outPos, &inUsed, &outUsed);
        if (r == LIBDEFLATE_INSUFFICIENT_SPACE) {
            size_t ncap = cap * 2;
            Buffer nb(ncap);
            std::memcpy(nb.data(), buf.data(), outPos);
            buf = std::move(nb);
            cap = ncap;
            continue;
        }
        if (r != LIBDEFLATE_SUCCESS) {
            if (count > 0) break;  // keep what decoded; trailing junk after valid members
            err = "gzip: corrupt data";
            return false;
        }
        inPos += inUsed;
        outPos += outUsed;
        ++count;
    }
    if (count == 0) { err = "gzip: no valid member"; return false; }
    buf.Resize(outPos);
    out = std::move(buf);
    if (members) *members = count;
    return true;
}
}

bool Gunzip(const uint8_t* data, size_t size, Buffer& out, std::string& err, int* members)
{
    if (size < 18) { err = "gzip: file too small"; return false; }
    // Candidate member starts: "1F 8B 08" with the reserved flag bits clear. Every member starts so, and so does
    // compressed data now and then (once in 2^27 bytes: about a quarter of 40 MB files). A candidate whose whole
    // 10-byte header repeats the first member's is taken as a member: Luciora's nvCOMP writes 1F 8B 08 00 00000000
    // 00 FF before each one, and a false start repeats that with odds of 2^-56 more. The other candidates are tried
    // only inside a segment that fails (a member from another writer), all of them when no header repeats.
    struct Candidate { size_t at; bool repeated, tried; };
    std::vector<Candidate> cand{{0, true, true}};
    for (const uint8_t* p = data + 18; p + 10 <= data + size;) {
        p = static_cast<const uint8_t*>(std::memchr(p, 0x1F, size_t(data + size - p) - 9));
        if (!p) break;
        if (p[1] == 0x8B && p[2] == 0x08 && (p[3] & 0xE0) == 0)
            cand.push_back({size_t(p - data), std::memcmp(p, data, 10) == 0, false});
        ++p;
    }
    const bool anyRepeated = std::any_of(cand.begin() + 1, cand.end(), [](const Candidate& c) { return c.repeated; });
    std::vector<size_t> plan;  // indices into cand, in file order
    for (size_t k = 0; k < cand.size(); ++k)
        if (cand[k].repeated || !anyRepeated) {
            cand[k].tried = true;
            plan.push_back(k);
        }

    // Each round inflates segment i = [start i, start i+1) as one member, checked whole: its deflate stream ends
    // there and its CRC32 and ISIZE match. A segment the last round inflated whole is copied, not inflated again.
    Buffer prev;
    std::vector<size_t> prevAt, prevEnd, prevOff;  // the last round's segments that inflated whole
    for (int round = 0; round < 6; ++round) {
        const size_t n = plan.size();
        auto at = [&](size_t i) { return cand[plan[i]].at; };
        auto end = [&](size_t i) { return i + 1 < n ? at(i + 1) : size; };
        std::vector<uint8_t> failed(n, 0);
        std::vector<size_t> outOff(n + 1, 0);
        for (size_t i = 0; i < n; ++i) {
            // ISIZE, the member's output size, is its last 4 bytes. Deflate cannot pass 1032:1, so a larger one
            // (the bytes before a false start) fails the segment without inflating it.
            const size_t in = end(i) - at(i);
            const size_t isize = in < 18 ? 0 : ReadLE32(data + end(i) - 4);
            if (in < 18 || isize > in * 1032 + 1024) failed[i] = 1;
            outOff[i + 1] = outOff[i] + (failed[i] ? 0 : isize);
        }
        if (outOff[n] > (size_t(1) << 34)) break;
        Buffer buf(outOff[n]);
        auto inflateSegment = [&](size_t i) {
            if (failed[i]) return;
            const size_t want = outOff[i + 1] - outOff[i];
            const size_t j = size_t(std::lower_bound(prevAt.begin(), prevAt.end(), at(i)) - prevAt.begin());
            if (j < prevAt.size() && prevAt[j] == at(i) && prevEnd[j] == end(i)) {
                std::memcpy(buf.data() + outOff[i], prev.data() + prevOff[j], want);
                return;
            }
            size_t inUsed = 0, outUsed = 0;
            const libdeflate_result r = libdeflate_gzip_decompress_ex(ThreadInflater(), data + at(i), end(i) - at(i),
                buf.data() + outOff[i], want, &inUsed, &outUsed);
            if (r != LIBDEFLATE_SUCCESS || inUsed != end(i) - at(i) || outUsed != want) failed[i] = 1;
        };
        if (n == 1) inflateSegment(0);
        else ParallelFor(n, inflateSegment);
        if (std::find(failed.begin(), failed.end(), uint8_t(1)) == failed.end()) {
            out = std::move(buf);
            if (members) *members = int(n);
            return true;
        }
        // The next plan. A false start fails the segment it begins and the one before it: it is dropped, a repeated
        // header only when nothing else changes (stored, uncompressed data holding a copy of one). A failed segment
        // may hold a member from another writer: the candidates inside it not yet tried are added. Nothing to change
        // (a corrupt member, bytes after the last one): inflated in order instead.
        std::vector<size_t> next;
        bool changed = false;
        for (int pass = 0; pass < 2 && !changed; ++pass) {
            next.clear();
            for (size_t i = 0; i < n; ++i) {
                if (i > 0 && failed[i] && failed[i - 1] && (pass == 1 || !cand[plan[i]].repeated)) {
                    changed = true;
                    continue;
                }
                next.push_back(plan[i]);
                if (failed[i])
                    for (size_t k = plan[i] + 1; k < cand.size() && cand[k].at < end(i); ++k)
                        if (!cand[k].tried) {
                            cand[k].tried = true;
                            next.push_back(k);
                            changed = true;
                        }
            }
        }
        if (!changed) break;
        std::sort(next.begin(), next.end());
        prevAt.clear();
        prevEnd.clear();
        prevOff.clear();
        for (size_t i = 0; i < n; ++i)
            if (!failed[i]) {
                prevAt.push_back(at(i));
                prevEnd.push_back(end(i));
                prevOff.push_back(outOff[i]);
            }
        prev = std::move(buf);
        plan = std::move(next);
    }
    return GunzipSequential(data, size, out, err, 0, members);
}

namespace {
// The first `want` bytes of a deflate stream (windowBits: negative raw, positive with the zlib wrapper).
bool InflatePrefixWith(const uint8_t* data, size_t size, size_t want, std::vector<uint8_t>& out, int windowBits)
{
    out.assign(want, 0);
    z_stream z{};
    if (inflateInit2(&z, windowBits) != Z_OK) return false;
    z.next_in = const_cast<uint8_t*>(data);
    z.avail_in = uInt(std::min<size_t>(size, 0x40000000));
    z.next_out = out.data();
    z.avail_out = uInt(want);
    int r = Z_OK;
    while (z.avail_out > 0 && r == Z_OK) r = inflate(&z, Z_NO_FLUSH);
    const size_t got = want - z.avail_out;
    inflateEnd(&z);
    out.resize(got);
    return got > 0;
}
} // namespace

bool GunzipPrefix(const uint8_t* data, size_t size, size_t want, std::vector<uint8_t>& out)
{
    // The gzip member's header (RFC 1952) is read here and its deflate stream inflated raw: Deneb's zlib is built
    // without the gzip wrapper.
    out.clear();
    if (size < 18 || data[0] != 0x1F || data[1] != 0x8B || data[2] != 8) return false;
    const uint8_t flags = data[3];
    size_t p = 10;
    if (flags & 4) {  // FEXTRA
        if (p + 2 > size) return false;
        p += 2 + (data[p] | data[p + 1] << 8);
    }
    for (const uint8_t bit : {uint8_t(8), uint8_t(16)})  // FNAME, FCOMMENT: zero-terminated
        if (flags & bit) {
            while (p < size && data[p]) ++p;
            ++p;
        }
    if (flags & 2) p += 2;  // FHCRC
    if (p >= size) return false;
    return InflatePrefixWith(data + p, size - p, want, out, -MAX_WBITS);
}

bool ZlibPrefix(const uint8_t* data, size_t size, size_t want, std::vector<uint8_t>& out)
{
    out.clear();
    return size >= 2 && InflatePrefixWith(data, size, want, out, MAX_WBITS);
}

bool InflateInto(const uint8_t* data, size_t size, uint8_t* out, size_t cap, size_t& n)
{
    n = 0;
    if (size < 2) return false;
    libdeflate_decompressor* d = ThreadInflater();
    if (!d) return false;
    size_t in = 0;
    libdeflate_result r;
    if (data[0] == 0x1F && data[1] == 0x8B) r = libdeflate_gzip_decompress_ex(d, data, size, out, cap, &in, &n);
    else if ((data[0] & 0x0F) == 8 && ((data[0] << 8) | data[1]) % 31 == 0)
        r = libdeflate_zlib_decompress_ex(d, data, size, out, cap, &in, &n);
    else r = libdeflate_deflate_decompress_ex(d, data, size, out, cap, &in, &n);
    return r == LIBDEFLATE_SUCCESS;
}

bool Unzstd(const uint8_t* data, size_t size, Buffer& out, std::string& err)
{
    unsigned long long total = ZSTD_findDecompressedSize(data, size);
    if (total != ZSTD_CONTENTSIZE_ERROR && total != ZSTD_CONTENTSIZE_UNKNOWN && total < (1ull << 34)) {
        out.Resize(size_t(total));
        size_t r = ZSTD_decompress(out.data(), out.size(), data, size);
        if (ZSTD_isError(r)) { err = std::string("zstd: ") + ZSTD_getErrorName(r); return false; }
        out.Resize(r);
        return true;
    }
    // Unknown size: stream.
    ZSTD_DCtx* dctx = ZSTD_createDCtx();
    size_t cap = size * 4 + 65536, pos = 0;
    Buffer buf(cap);
    ZSTD_inBuffer in{data, size, 0};
    while (in.pos < in.size) {
        if (pos == cap) {
            Buffer nb(cap * 2);
            std::memcpy(nb.data(), buf.data(), pos);
            buf = std::move(nb);
            cap *= 2;
        }
        ZSTD_outBuffer o{buf.data() + pos, cap - pos, 0};
        size_t r = ZSTD_decompressStream(dctx, &o, &in);
        if (ZSTD_isError(r)) { ZSTD_freeDCtx(dctx); err = std::string("zstd: ") + ZSTD_getErrorName(r); return false; }
        pos += o.pos;
        if (r == 0 && in.pos == in.size) break;
    }
    ZSTD_freeDCtx(dctx);
    buf.Resize(pos);
    out = std::move(buf);
    return true;
}

} // namespace deneb
