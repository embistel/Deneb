// gzip (member-parallel) and zstd decompression into memory.
#include "codec/codec.h"

#include <libdeflate.h>
#include <zlib.h>
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

#include <algorithm>
#include <atomic>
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
    // Candidate member starts: "1F 8B 08" with reserved flag bits clear. Every real member start matches;
    // a match inside compressed data is a false positive that the verification below rejects.
    std::vector<size_t> starts{0};
    for (const uint8_t* p = data + 18; p + 10 <= data + size;) {
        p = static_cast<const uint8_t*>(std::memchr(p, 0x1F, size_t(data + size - p) - 9));
        if (!p) break;
        if (p[1] == 0x8B && p[2] == 0x08 && (p[3] & 0xE0) == 0) starts.push_back(size_t(p - data));
        ++p;
    }
    // Plan: segment i = [starts[i], starts[i+1]) holds one member whose ISIZE is the 4 bytes before the end.
    const size_t n = starts.size();
    std::vector<size_t> outOff(n + 1, 0);
    bool plausible = true;
    for (size_t i = 0; i < n; ++i) {
        size_t end = i + 1 < n ? starts[i + 1] : size;
        if (end - starts[i] < 18) { plausible = false; break; }
        uint32_t isize = ReadLE32(data + end - 4);
        outOff[i + 1] = outOff[i] + isize;
    }
    if (plausible && outOff[n] > (size_t(1) << 34)) plausible = false;
    if (!plausible) return GunzipSequential(data, size, out, err, 0, members);

    Buffer buf(outOff[n]);
    std::atomic<bool> ok{true};
    auto decodeSegment = [&](size_t i) {
        if (!ok.load(std::memory_order_relaxed)) return;
        size_t end = i + 1 < n ? starts[i + 1] : size;
        size_t inUsed = 0, outUsed = 0;
        libdeflate_result r = libdeflate_gzip_decompress_ex(ThreadInflater(), data + starts[i], end - starts[i],
            buf.data() + outOff[i], outOff[i + 1] - outOff[i], &inUsed, &outUsed);
        if (r != LIBDEFLATE_SUCCESS || inUsed != end - starts[i] || outUsed != outOff[i + 1] - outOff[i]) ok = false;
    };
    if (n == 1) decodeSegment(0);
    else ParallelFor(n, decodeSegment);
    if (!ok) return GunzipSequential(data, size, out, err, outOff[n], members);
    out = std::move(buf);
    if (members) *members = int(n);
    return true;
}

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
    out.assign(want, 0);
    z_stream z{};
    if (inflateInit2(&z, -MAX_WBITS) != Z_OK) return false;
    z.next_in = const_cast<uint8_t*>(data + p);
    z.avail_in = uInt(std::min<size_t>(size - p, 0x40000000));
    z.next_out = out.data();
    z.avail_out = uInt(want);
    int r = Z_OK;
    while (z.avail_out > 0 && r == Z_OK) r = inflate(&z, Z_NO_FLUSH);
    const size_t got = want - z.avail_out;
    inflateEnd(&z);
    out.resize(got);
    return got > 0;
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
