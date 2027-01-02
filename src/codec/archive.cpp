// Archives (archive.h): their directories, and one file of them, or one run of files compressed together, unpacked.
#include "codec/archive.h"

#include <libdeflate.h>
#include <lzma.h>
#include <zstd.h>

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace deneb {

namespace {

constexpr uint64_t kMostFile = uint64_t(4) << 30;       // a larger file in an archive is no picture to unpack into memory
constexpr size_t kMostHeader = size_t(256) << 20;       // a 7z's directory, unpacked
constexpr size_t kPiece = size_t(1) << 20;              // unpacked at once, between two looks at cancel

uint16_t LE16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t LE32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint64_t LE64(const uint8_t* p) { return LE32(p) | uint64_t(LE32(p + 4)) << 32; }

bool Cancelled(const std::atomic<bool>* c) { return c && c->load(std::memory_order_relaxed); }

// n bytes in code page cp as UTF-16; false when they are not all of that code page (strict).
bool FromCodePage(UINT cp, const uint8_t* p, size_t n, bool strict, std::wstring& out)
{
    out.clear();
    if (!n) return true;
    if (n > 0x7FFF) return false;
    const DWORD flags = strict ? MB_ERR_INVALID_CHARS : 0;
    const char* s = reinterpret_cast<const char*>(p);
    const int len = MultiByteToWideChar(cp, flags, s, int(n), nullptr, 0);
    if (len <= 0) return false;
    out.resize(size_t(len));
    return MultiByteToWideChar(cp, flags, s, int(n), out.data(), len) == len;
}

// A name whose archive does not say what it is written in: UTF-8 where it can be that, else the code page of this Windows'
// language (a Korean .zip's CP949), which is what older archivers wrote.
std::wstring LooseName(const uint8_t* p, size_t n)
{
    std::wstring s;
    if (FromCodePage(CP_UTF8, p, n, true, s)) return s;
    static const UINT oem = [] {  // (GetOEMCP says UTF-8 when the program's manifest asks for that)
        DWORD cp = 0;
        GetLocaleInfoEx(LOCALE_NAME_SYSTEM_DEFAULT, LOCALE_IDEFAULTCODEPAGE | LOCALE_RETURN_NUMBER, reinterpret_cast<wchar_t*>(&cp), sizeof(cp) / sizeof(wchar_t));
        return UINT(cp ? cp : 437);
    }();
    FromCodePage(oem, p, n, false, s);
    return s;
}

// Its folders with '/' between, and no "./" or "/" before them.
std::wstring CleanName(std::wstring s)
{
    std::replace(s.begin(), s.end(), L'\\', L'/');
    size_t from = 0;
    for (;;) {
        if (s.compare(from, 2, L"./") == 0) from += 2;
        else if (from < s.size() && s[from] == L'/') ++from;
        else break;
    }
    return s.substr(from);
}

bool InflateRaw(const uint8_t* in, size_t n, uint8_t* out, size_t size)
{
    struct Inflater {
        libdeflate_decompressor* d = libdeflate_alloc_decompressor();
        ~Inflater() { if (d) libdeflate_free_decompressor(d); }
    };
    thread_local Inflater t;
    size_t got = 0;
    return t.d && libdeflate_deflate_decompress(t.d, in, n, out, size, &got) == LIBDEFLATE_SUCCESS && got == size;
}

// A stream of LZMA, LZMA2 or .xz, read on in pieces.
class LzmaReader {
public:
    LzmaReader() = default;
    ~LzmaReader() { lzma_end(&s_); }
    LzmaReader(const LzmaReader&) = delete;
    LzmaReader& operator=(const LzmaReader&) = delete;

    // id: LZMA_FILTER_LZMA1 or LZMA2, with its coder's properties. most: what it unpacks to (a larger dictionary is no use).
    bool Raw(lzma_vli id, const uint8_t* props, size_t propsSize, const uint8_t* in, size_t n, uint64_t most, std::string& err)
    {
        lzma_filter f[2] = {};
        f[0].id = id;
        f[1].id = LZMA_VLI_UNKNOWN;
        if (lzma_properties_decode(&f[0], nullptr, props, propsSize) != LZMA_OK || !f[0].options) {
            err = "its LZMA settings are damaged";
            return false;
        }
        auto* o = static_cast<lzma_options_lzma*>(f[0].options);
        o->dict_size = uint32_t(std::min<uint64_t>(o->dict_size, std::max<uint64_t>(most, 4096)));
        const lzma_ret r = lzma_raw_decoder(&s_, f);
        std::free(f[0].options);
        return Begin(r, in, n, err);
    }
    bool Xz(const uint8_t* in, size_t n, std::string& err) { return Begin(lzma_stream_decoder(&s_, uint64_t(1) << 30, 0), in, n, err); }

    bool Read(uint8_t* out, size_t n, std::string& err, const std::atomic<bool>* cancel)
    {
        while (n) {
            if (Cancelled(cancel)) { err = "cancelled"; return false; }
            const size_t piece = std::min(n, kPiece);
            s_.next_out = out;
            s_.avail_out = piece;
            while (s_.avail_out) {
                const size_t before = s_.avail_out;
                const size_t inBefore = s_.avail_in;
                const lzma_ret r = lzma_code(&s_, LZMA_RUN);
                if (r == LZMA_STREAM_END && !s_.avail_out) break;
                if (r != LZMA_OK || (s_.avail_out == before && s_.avail_in == inBefore)) {
                    err = r == LZMA_MEM_ERROR || r == LZMA_MEMLIMIT_ERROR ? "not enough memory to unpack it" : "its compressed data is damaged";
                    return false;
                }
            }
            out += piece;
            n -= piece;
        }
        return true;
    }
    bool Skip(uint64_t n, std::string& err, const std::atomic<bool>* cancel)
    {
        if (n && scrap_.empty()) scrap_.Resize(kPiece);
        for (; n; n -= std::min<uint64_t>(n, kPiece))
            if (!Read(scrap_.data(), size_t(std::min<uint64_t>(n, kPiece)), err, cancel)) return false;
        return true;
    }

private:
    bool Begin(lzma_ret r, const uint8_t* in, size_t n, std::string& err)
    {
        if (r != LZMA_OK) {
            err = r == LZMA_MEM_ERROR ? "not enough memory to unpack it" : "its LZMA settings are damaged";
            return false;
        }
        s_.next_in = in;
        s_.avail_in = n;
        return true;
    }
    lzma_stream s_ = LZMA_STREAM_INIT;
    Buffer scrap_;
};

bool CopyOut(const uint8_t* data, size_t size, uint64_t at, uint64_t n, Buffer& out, std::string& err)
{
    if (at > size || n > size - at) { err = "the archive is cut short"; return false; }
    out.Resize(size_t(n));
    if (n) std::memcpy(out.data(), data + at, size_t(n));
    return true;
}

// Can this one be unpacked at all: the first thing each Unpack asks.
bool Readable(const std::vector<ArchiveEntry>& entries, size_t i, std::string& err)
{
    if (i >= entries.size()) { err = "no such file in the archive"; return false; }
    if (!entries[i].cannot.empty()) { err = entries[i].cannot; return false; }
    if (entries[i].size > kMostFile) { err = "too large to be unpacked"; return false; }
    return true;
}

// ---------------------------------------------------------------------------------------------- Zip
class ZipArchive final : public Archive {
public:
    const char* Kind() const override { return "Zip"; }

    bool Load(const uint8_t* d, size_t n, std::string& err)
    {
        // The end record: in the last 64 KB (a comment may follow it).
        if (n < 22) { err = "too short to be a Zip file"; return false; }
        size_t end = SIZE_MAX;
        for (size_t p = n - 22 + 1, low = n - 22 > 65535 ? n - 22 - 65535 : 0; p-- > low;)
            if (LE32(d + p) == 0x06054B50u && p + 22 + LE16(d + p + 20) <= n) { end = p; break; }
        if (end == SIZE_MAX) { err = "a Zip file with no directory at its end (cut short?)"; return false; }
        uint64_t count = LE16(d + end + 10), dirSize = LE32(d + end + 12), dirAt = LE32(d + end + 16), dirEnd = end;
        if ((count == 0xFFFF || dirSize == 0xFFFFFFFFu || dirAt == 0xFFFFFFFFu) && end >= 20 && LE32(d + end - 20) == 0x07064B50u) {
            // Zip64: its own end record, where the locator says, or right before that when something precedes the archive
            uint64_t e64 = LE64(d + end - 20 + 8);
            if (e64 > n || n - e64 < 56 || LE32(d + e64) != 0x06064B50u) e64 = end >= 76 ? end - 76 : 0;
            if (n - e64 >= 56 && LE32(d + e64) == 0x06064B50u) {
                count = LE64(d + e64 + 32);
                dirSize = LE64(d + e64 + 40);
                dirAt = LE64(d + e64 + 48);
                dirEnd = e64;
            }
        }
        if (dirSize > dirEnd) { err = "a damaged Zip file"; return false; }
        // Offsets count from the archive's own start, which something may precede (a self-extracting one's program).
        const uint64_t dir = dirEnd - dirSize;
        before_ = dir >= dirAt ? dir - dirAt : 0;
        size_t p = size_t(before_ ? dir : dirAt);
        entries_.reserve(size_t(std::min<uint64_t>(count, dirSize / 46)));
        for (uint64_t i = 0; i < count && p + 46 <= dirEnd && LE32(d + p) == 0x02014B50u; ++i) {
            const uint8_t* h = d + p;
            const uint16_t flags = LE16(h + 8), nameLen = LE16(h + 28), extraLen = LE16(h + 30), commentLen = LE16(h + 32);
            if (p + 46 + size_t(nameLen) + extraLen > dirEnd) break;
            ArchiveEntry e;
            e.method = LE16(h + 10);
            e.packed = LE32(h + 20);
            e.size = LE32(h + 24);
            e.at = LE32(h + 42);
            const uint8_t *name = h + 46, *x = name + nameLen, *xEnd = x + extraLen;
            std::wstring utf8;
            while (xEnd - x >= 4) {
                const uint16_t id = LE16(x), len = LE16(x + 2);
                const uint8_t* v = x + 4;
                if (len > xEnd - v) break;
                if (id == 0x0001) {  // Zip64: those of the three that do not fit above, in this order
                    const uint8_t *q = v, *qEnd = v + len;
                    for (uint64_t* f : {&e.size, &e.packed, &e.at})
                        if (*f == 0xFFFFFFFFu && qEnd - q >= 8) { *f = LE64(q); q += 8; }
                } else if (id == 0x7075 && len > 5 && v[0] == 1 && libdeflate_crc32(0, name, nameLen) == LE32(v + 1)) {
                    FromCodePage(CP_UTF8, v + 5, len - 5, true, utf8);  // Info-ZIP's Unicode name
                }
                x = v + len;
            }
            if (!utf8.empty()) e.name = CleanName(std::move(utf8));
            else if (flags & 0x800) {
                std::wstring s;
                FromCodePage(CP_UTF8, name, nameLen, false, s);
                e.name = CleanName(std::move(s));
            } else {
                e.name = CleanName(LooseName(name, nameLen));
            }
            e.at += before_;
            if (flags & 1) e.cannot = "it needs a password, which Deneb does not ask for";
            else if (e.method != 0 && e.method != 8 && e.method != 14 && e.method != 93 && e.method != 95)
                e.cannot = Format("it is compressed in a way Deneb does not read (Zip method %u%s)", e.method,
                                  e.method == 9 ? ", Deflate64" : e.method == 12 ? ", bzip2" : "");
            e.direct = e.method == 0 && !(flags & 1);
            if (e.direct) e.packed = e.size;
            entries_.push_back(std::move(e));
            p += 46 + size_t(nameLen) + extraLen + commentLen;
        }
        if (entries_.empty() && count) { err = "a damaged Zip file"; return false; }
        return true;
    }

    bool Unpack(const uint8_t* d, size_t n, size_t i, Buffer& out, std::string& err, const std::atomic<bool>* cancel) const override
    {
        if (!Readable(entries_, i, err)) return false;
        const ArchiveEntry& e = entries_[i];
        if (e.at > n || n - e.at < 30 || LE32(d + e.at) != 0x04034B50u) { err = "the archive is damaged"; return false; }
        const uint64_t from = e.at + 30 + LE16(d + e.at + 26) + LE16(d + e.at + 28);
        if (e.method == 0) return CopyOut(d, n, from, e.size, out, err);
        if (from > n || e.packed > n - from) { err = "the archive is cut short"; return false; }
        const uint8_t* in = d + from;
        const size_t packed = size_t(e.packed);
        // (deflate makes at most 1032 bytes of one: a size past that is not to be believed)
        if (e.method == 8 && e.size > e.packed * 1032 + 1032) { err = "the archive is damaged"; return false; }
        out.Resize(size_t(e.size));
        if (!e.size) return true;
        bool ok = false;
        if (e.method == 8) {
            ok = InflateRaw(in, packed, out.data(), out.size());
        } else if (e.method == 93) {
            ok = ZSTD_decompress(out.data(), out.size(), in, packed) == out.size();
        } else {
            LzmaReader r;
            if (e.method == 95) {
                ok = r.Xz(in, packed, err);
            } else {  // LZMA: a version, the size of the properties, those, the data
                const size_t props = packed >= 4 ? LE16(in + 2) : 0;
                ok = props && packed >= 4 + props && r.Raw(LZMA_FILTER_LZMA1, in + 4, props, in + 4 + props, packed - 4 - props, e.size, err);
            }
            ok = ok && r.Read(out.data(), out.size(), err, cancel);
        }
        if (!ok && err.empty()) err = "its compressed data is damaged";
        return ok;
    }
    bool UnpackBlock(const uint8_t*, size_t, int32_t, const std::function<bool(size_t)>&, const std::function<bool(size_t, Buffer&&)>&,
                     std::string& err, const std::atomic<bool>*) const override
    {
        err = "a Zip file has no blocks";
        return false;
    }

    const uint8_t* Direct(const uint8_t* d, size_t n, size_t i) const override
    {
        if (i >= entries_.size() || !entries_[i].direct) return nullptr;
        const ArchiveEntry& e = entries_[i];  // (its place is known by its local header alone, whose names may be others' lengths)
        if (e.at > n || n - e.at < 30 || LE32(d + e.at) != 0x04034B50u) return nullptr;
        const uint64_t from = e.at + 30 + LE16(d + e.at + 26) + LE16(d + e.at + 28);
        return from <= n && e.size <= n - from ? d + from : nullptr;
    }

private:
    uint64_t before_ = 0;
};

// ---------------------------------------------------------------------------------------------- Tar
class TarArchive final : public Archive {
public:
    const char* Kind() const override { return "Tar"; }

    static uint64_t Number(const uint8_t* p, size_t n)
    {
        uint64_t v = 0;
        if (p[0] & 0x80) {  // base 256 (GNU, star)
            for (size_t i = 0; i < n; ++i) v = v << 8 | (i ? p[i] : p[i] & 0x7F);
            return v;
        }
        for (size_t i = 0; i < n && p[i]; ++i)
            if (p[i] >= '0' && p[i] <= '7') v = v * 8 + (p[i] - '0');
        return v;
    }
    static std::string Text(const uint8_t* p, size_t n)
    {
        size_t len = 0;
        while (len < n && p[len]) ++len;
        return {reinterpret_cast<const char*>(p), len};
    }
    static bool IsHeader(const uint8_t* h)
    {
        uint32_t sum = 0;
        for (int i = 0; i < 512; ++i) sum += i >= 148 && i < 156 ? ' ' : h[i];
        return sum == Number(h + 148, 8);
    }

    bool Load(const uint8_t* d, size_t n, std::string& err)
    {
        std::string longName;  // of the next file: a GNU 'L' entry's, or a pax header's path
        for (size_t p = 0; p + 512 <= n;) {
            const uint8_t* h = d + p;
            if (!h[0] && Text(h, 512).empty()) { p += 512; continue; }
            if (!IsHeader(h)) {
                if (entries_.empty()) { err = "a damaged Tar file"; return false; }
                break;
            }
            const uint64_t size = Number(h + 124, 12), at = p + 512;
            const uint8_t type = h[156];
            const bool there = size <= n - at;
            if (type == 'L' || type == 'x') {
                if (!there || size > (1u << 20)) break;
                const std::string body = {reinterpret_cast<const char*>(d + at), size_t(size)};
                if (type == 'L') longName = body.c_str();
                for (size_t q = 0; type == 'x' && q < body.size();) {  // "LEN key=value\n"
                    const size_t len = std::strtoul(body.c_str() + q, nullptr, 10), space = body.find(' ', q);
                    if (!len || len > body.size() - q || space == std::string::npos || space >= q + len) break;
                    if (body.compare(space + 1, 5, "path=") == 0) longName = body.substr(space + 6, q + len - 1 - (space + 6));
                    q += len;
                }
            } else {
                std::string name = Text(h, 100);
                if (!std::memcmp(h + 257, "ustar\0", 6))
                    if (const std::string prefix = Text(h + 345, 155); !prefix.empty()) name = prefix + "/" + name;
                if (!longName.empty()) name.swap(longName);
                longName.clear();
                if (type == '0' || type == 0 || type == '7') {
                    ArchiveEntry e;
                    e.name = CleanName(LooseName(reinterpret_cast<const uint8_t*>(name.data()), name.size()));
                    e.size = e.packed = size;
                    e.at = at;
                    e.direct = true;
                    if (!there) e.cannot = "the archive is cut short";
                    entries_.push_back(std::move(e));
                }
            }
            if (!there) break;
            p = size_t(at + (size + 511) / 512 * 512);
        }
        return true;
    }
    bool Unpack(const uint8_t* d, size_t n, size_t i, Buffer& out, std::string& err, const std::atomic<bool>*) const override
    {
        return Readable(entries_, i, err) && CopyOut(d, n, entries_[i].at, entries_[i].size, out, err);
    }
    bool UnpackBlock(const uint8_t*, size_t, int32_t, const std::function<bool(size_t)>&, const std::function<bool(size_t, Buffer&&)>&,
                     std::string& err, const std::atomic<bool>*) const override
    {
        err = "a Tar file has no blocks";
        return false;
    }
};

// ---------------------------------------------------------------------------------------------- 7z
// Its directory is at the end, as a rule compressed itself; the files lie one after another in "folders", each compressed as
// one run. Read: folders stored, or of a single LZMA or LZMA2 coder, which is what 7-Zip makes of pictures.
class SevenZip final : public Archive {
public:
    const char* Kind() const override { return "7z"; }

    bool Load(const uint8_t* d, size_t n, std::string& err)
    {
        if (n < 32) { err = "too short to be a 7z file"; return false; }
        const uint64_t at = LE64(d + 12), size = LE64(d + 20);
        if (!size) return true;  // empty
        if (at > n - 32 || size > n - 32 - at) { err = "a 7z file with no directory at its end (cut short?)"; return false; }
        const uint8_t* header = d + 32 + at;
        size_t left = size_t(size);
        Buffer unpacked;
        for (int depth = 0;; ++depth) {
            In in{header, header + left};
            const uint64_t id = in.Num();
            if (id == 0x01) {
                if (!ReadHeader(in, err)) return false;
                break;
            }
            if (id != 0x17 || depth > 4) { err = "a damaged 7z file"; return false; }
            std::vector<Folder> folders;
            std::vector<uint64_t> sizes;
            if (!ReadStreams(in, folders, sizes, err)) return false;
            if (folders.empty() || folders[0].size > kMostHeader) { err = "a damaged 7z file"; return false; }
            if (folders[0].encrypted) { err = "it needs a password, which Deneb does not ask for"; return false; }
            Buffer next(size_t(folders[0].size));
            LzmaReader r;
            if (!Reader(d, n, folders[0], r, err)) return false;
            if (folders[0].method == Method::Copy) std::memcpy(next.data(), d + folders[0].at, next.size());
            else if (!r.Read(next.data(), next.size(), err, nullptr)) return false;
            unpacked = std::move(next);
            header = unpacked.data();
            left = unpacked.size();
        }
        for (ArchiveEntry& e : entries_) {
            if (e.block < 0) continue;
            const Folder& f = folders_[size_t(e.block)];
            if (f.encrypted) e.cannot = "it needs a password, which Deneb does not ask for";
            else if (f.method == Method::Other) e.cannot = "it is compressed in a way Deneb does not read (7z " + f.what + ")";
            else if (f.method == Method::Copy) {  // stored: it lies in the file as it is
                e.at += f.at;
                e.block = -1;
                e.direct = true;
            }
        }
        return true;
    }

    bool Unpack(const uint8_t* d, size_t n, size_t i, Buffer& out, std::string& err, const std::atomic<bool>* cancel) const override
    {
        if (!Readable(entries_, i, err)) return false;
        const ArchiveEntry& e = entries_[i];
        if (e.direct || e.block < 0) return CopyOut(d, n, e.at, e.size, out, err);
        LzmaReader r;
        if (!Reader(d, n, folders_[size_t(e.block)], r, err) || !r.Skip(e.at, err, cancel)) return false;
        out.Resize(size_t(e.size));
        return r.Read(out.data(), out.size(), err, cancel);
    }

    bool UnpackBlock(const uint8_t* d, size_t n, int32_t block, const std::function<bool(size_t)>& want,
                     const std::function<bool(size_t, Buffer&&)>& file, std::string& err, const std::atomic<bool>* cancel) const override
    {
        if (block < 0 || size_t(block) >= folders_.size()) { err = "no such block"; return false; }
        LzmaReader r;
        if (!Reader(d, n, folders_[size_t(block)], r, err)) return false;
        uint64_t at = 0;
        for (size_t i = 0; i < entries_.size(); ++i) {  // (in the order they lie in it, as the directory has them)
            const ArchiveEntry& e = entries_[i];
            if (e.block != block || !e.cannot.empty() || e.size > kMostFile || !want(i)) continue;
            if (!r.Skip(e.at - at, err, cancel)) return false;
            Buffer b(size_t(e.size));
            if (!r.Read(b.data(), b.size(), err, cancel)) return false;
            at = e.at + e.size;
            if (!file(i, std::move(b))) return true;
        }
        return true;
    }

private:
    enum class Method : uint8_t { Copy, Lzma, Lzma2, Other };
    struct Folder {
        Method method = Method::Other;
        bool encrypted = false, crc = false;
        std::string what;             // Other: its coders, for the message
        std::vector<uint8_t> props;
        uint64_t streams = 1, outs = 1, mainOut = 0;
        uint64_t at = 0, packed = 0, size = 0;
        uint64_t files = 1;
    };
    // The directory's numbers. Past its end everything is 0 and ok false.
    struct In {
        const uint8_t *p, *e;
        bool ok = true;
        size_t Left() const { return size_t(e - p); }
        uint8_t Byte()
        {
            if (p >= e) { ok = false; return 0; }
            return *p++;
        }
        uint64_t Num()
        {
            const uint8_t first = Byte();
            uint8_t mask = 0x80;
            uint64_t v = 0;
            for (int i = 0; i < 8; ++i, mask >>= 1) {
                if (!(first & mask)) return v | uint64_t(first & (mask - 1)) << 8 * i;
                v |= uint64_t(Byte()) << 8 * i;
            }
            return v;
        }
        void Skip(uint64_t n)
        {
            if (n > Left()) { ok = false; p = e; }
            else p += n;
        }
        // A count of things that take at least a byte each of what is left.
        size_t Count()
        {
            const uint64_t v = Num();
            if (v > Left()) ok = false;
            return ok ? size_t(v) : 0;
        }
        std::vector<bool> Bits(size_t n)
        {
            std::vector<bool> b(n);
            uint8_t v = 0;
            for (size_t i = 0; i < n; ++i) {
                if (!(i & 7)) v = Byte();
                b[i] = (v & (0x80 >> (i & 7))) != 0;
            }
            return b;
        }
        // Checksums: which of n are there, and those (not looked at: a picture says itself when it is damaged).
        std::vector<bool> Digests(size_t n)
        {
            std::vector<bool> there = Byte() ? std::vector<bool>(n, true) : Bits(n);
            Skip(4 * uint64_t(std::count(there.begin(), there.end(), true)));
            return there;
        }
    };

    static bool Reader(const uint8_t* d, size_t n, const Folder& f, LzmaReader& r, std::string& err)
    {
        if (f.at > n || f.packed > n - f.at) { err = "the archive is cut short"; return false; }
        if (f.method == Method::Copy) {
            if (f.size > f.packed) { err = "a damaged 7z file"; return false; }
            return true;
        }
        if (f.method == Method::Other) { err = "compressed in a way Deneb does not read (7z " + f.what + ")"; return false; }
        return r.Raw(f.method == Method::Lzma ? LZMA_FILTER_LZMA1 : LZMA_FILTER_LZMA2, f.props.data(), f.props.size(), d + f.at, size_t(f.packed),
                     f.size, err);
    }

    static bool ReadFolder(In& in, Folder& f)
    {
        const uint64_t coders = in.Num();
        if (!coders || coders > 32) return in.ok = false;
        uint64_t ins = 0, outs = 0;
        for (uint64_t c = 0; c < coders && in.ok; ++c) {
            const uint8_t b = in.Byte();
            uint64_t id = 0;
            for (int i = 0; i < (b & 15); ++i) id = id << 8 | in.Byte();
            uint64_t cIn = 1, cOut = 1;
            if (b & 0x10) { cIn = in.Num(); cOut = in.Num(); }
            if (cIn > 32 || cOut > 32) return in.ok = false;
            ins += cIn;
            outs += cOut;
            std::vector<uint8_t> props;
            if (b & 0x20) {
                const size_t len = in.Count();
                props.assign(in.p, in.p + len);
                in.Skip(len);
            }
            const Method m = id == 0 ? Method::Copy : id == 0x030101 ? Method::Lzma : id == 0x21 ? Method::Lzma2 : Method::Other;
            if (id == 0x06F10701) f.encrypted = true;
            if (coders == 1) {
                f.method = m;
                f.props = std::move(props);
            }
            const char* known = id == 0x030401 ? "PPMd" : id == 0x040202 ? "BZip2" : id == 0x040108 ? "Deflate" : id == 0x040109 ? "Deflate64"
                                : id == 0x03030103 ? "BCJ" : id == 0x0303011B ? "BCJ2" : id == 0x030101 ? "LZMA" : id == 0x21 ? "LZMA2" : id == 3 ? "Delta" : nullptr;
            f.what += (f.what.empty() ? "" : " + ") + (known ? std::string(known) : Format("method %llX", static_cast<unsigned long long>(id)));
        }
        if (!in.ok || !outs || ins + 1 < outs) return in.ok = false;
        std::vector<bool> bound(size_t(outs), false);
        for (uint64_t i = 0; i + 1 < outs; ++i) {
            in.Num();
            const uint64_t o = in.Num();
            if (o >= outs) return in.ok = false;
            bound[size_t(o)] = true;
        }
        f.outs = outs;
        f.mainOut = uint64_t(std::find(bound.begin(), bound.end(), false) - bound.begin());
        f.streams = ins - (outs - 1);
        if (f.streams > 1)
            for (uint64_t i = 0; i < f.streams; ++i) in.Num();
        return in.ok;
    }

    // Where the folders lie and how large they are; sizes: those of the files in them, one after another.
    static bool ReadStreams(In& in, std::vector<Folder>& folders, std::vector<uint64_t>& sizes, std::string& err)
    {
        std::vector<uint64_t> packs;
        uint64_t at = 32;
        bool split = false;
        for (uint64_t id = in.Num(); in.ok && id; id = in.Num()) {
            if (id == 0x06) {  // the packed streams
                at += in.Num();
                const size_t count = in.Count();
                for (uint64_t t = in.Num(); in.ok && t; t = in.Num()) {
                    if (t == 0x09) for (size_t i = 0; i < count; ++i) packs.push_back(in.Num());
                    else if (t == 0x0A) in.Digests(count);
                    else in.ok = false;
                }
            } else if (id == 0x07) {  // the folders
                if (in.Num() != 0x0B) in.ok = false;
                const size_t count = in.Count();
                if (in.Byte()) in.ok = false;  // (kept elsewhere: no archiver does)
                folders.resize(in.ok ? count : 0);
                for (Folder& f : folders)
                    if (!ReadFolder(in, f)) break;
                for (uint64_t t = in.Num(); in.ok && t; t = in.Num()) {
                    if (t == 0x0C) {
                        for (Folder& f : folders)
                            for (uint64_t o = 0; o < f.outs; ++o) {
                                const uint64_t size = in.Num();
                                if (o == f.mainOut) f.size = size;
                            }
                    } else if (t == 0x0A) {
                        const std::vector<bool> there = in.Digests(folders.size());
                        for (size_t i = 0; i < folders.size(); ++i) folders[i].crc = there[i];
                    } else {
                        in.ok = false;
                    }
                }
            } else if (id == 0x08) {  // the files in them
                split = true;
                uint64_t t = in.Num();
                if (t == 0x0D) {
                    uint64_t all = 0;
                    for (Folder& f : folders) {
                        f.files = in.Num();
                        if (f.files > in.Left() || (all += f.files) > in.Left() * 8 + 8) in.ok = false;
                    }
                    t = in.Num();
                }
                for (const Folder& f : folders) {
                    uint64_t rest = f.size;
                    for (uint64_t i = 0; in.ok && i < f.files; ++i) {
                        const uint64_t size = i + 1 < f.files && t == 0x09 ? in.Num() : rest;
                        if (size > rest) in.ok = false;
                        rest -= std::min(rest, size);
                        sizes.push_back(size);
                    }
                }
                if (t == 0x09) t = in.Num();
                size_t digests = 0;
                for (const Folder& f : folders)
                    if (f.files != 1 || !f.crc) digests += size_t(f.files);
                for (; in.ok && t; t = in.Num()) {
                    if (t == 0x0A) in.Digests(digests);
                    else in.ok = false;
                }
            } else {
                in.ok = false;
            }
        }
        if (!split)
            for (const Folder& f : folders) sizes.push_back(f.size);
        size_t pack = 0;
        for (Folder& f : folders) {
            f.at = at;
            for (uint64_t i = 0; i < f.streams && in.ok; ++i, ++pack) {
                if (pack >= packs.size()) { in.ok = false; break; }
                if (!i) f.packed = packs[pack];
                at += packs[pack];
            }
        }
        if (!in.ok) err = "a damaged 7z file";
        return in.ok;
    }

    bool ReadHeader(In& in, std::string& err)
    {
        std::vector<uint64_t> sizes;
        for (uint64_t id = in.Num(); in.ok && id; id = in.Num()) {
            if (id == 0x02) {  // archive properties
                while (in.ok && in.Num()) in.Skip(in.Num());
            } else if (id == 0x03) {
                std::vector<Folder> other;
                std::vector<uint64_t> otherSizes;
                if (!ReadStreams(in, other, otherSizes, err)) return false;
            } else if (id == 0x04) {
                if (!ReadStreams(in, folders_, sizes, err)) return false;
            } else if (id == 0x05) {
                if (!ReadFiles(in, sizes)) break;
            } else {
                in.ok = false;
            }
        }
        if (!in.ok) err = "a damaged 7z file";
        return in.ok;
    }

    bool ReadFiles(In& in, const std::vector<uint64_t>& sizes)
    {
        const size_t count = in.Count();
        std::vector<std::wstring> names(count);
        std::vector<bool> empty(count, false);  // a folder, or a file of no bytes
        for (uint64_t id = in.Num(); in.ok && id; id = in.Num()) {
            const uint64_t size = in.Num();
            if (size > in.Left()) return in.ok = false;
            In part{in.p, in.p + size};
            in.Skip(size);
            if (id == 0x0E) {
                empty = part.Bits(count);
            } else if (id == 0x11 && !part.Byte()) {
                for (std::wstring& s : names)
                    while (part.Left() >= 2) {
                        const wchar_t c = wchar_t(LE16(part.p));
                        part.p += 2;
                        if (!c) break;
                        s += c;
                    }
            }
        }
        size_t stream = 0, folder = 0;
        uint64_t inFolder = 0, at = 0;
        for (size_t i = 0; in.ok && i < count; ++i) {
            if (empty[i]) continue;
            while (folder < folders_.size() && inFolder == folders_[folder].files) {
                ++folder;
                inFolder = at = 0;
            }
            if (folder >= folders_.size() || stream >= sizes.size()) return in.ok = false;
            ArchiveEntry e;
            e.name = CleanName(std::move(names[i]));
            e.size = sizes[stream++];
            e.block = int32_t(folder);
            e.at = at;
            at += e.size;
            ++inFolder;
            entries_.push_back(std::move(e));
        }
        return in.ok;
    }

    std::vector<Folder> folders_;
};

// ---------------------------------------------------------------------------------------------- RAR
// Windows' archive library, %SystemRoot%\System32\archiveint.dll: libarchive, whose C interface it exports.
struct WinArchive {
    struct archive;
    struct archive_entry;
    archive* (*readNew)() = nullptr;
    int (*rar)(archive*) = nullptr;
    int (*rar5)(archive*) = nullptr;
    int (*openMemory)(archive*, const void*, size_t) = nullptr;
    int (*nextHeader)(archive*, archive_entry**) = nullptr;
    int64_t (*readData)(archive*, void*, size_t) = nullptr;
    const char* (*errorText)(archive*) = nullptr;
    int (*readFree)(archive*) = nullptr;
    bool ok = false;

    static const WinArchive& Get()
    {
        static const WinArchive w = [] {
            WinArchive a;
            const HMODULE m = LoadLibraryExW(L"archiveint.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!m) return a;
            const auto take = [&](auto& f, const char* name) {
                f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(reinterpret_cast<void*>(GetProcAddress(m, name)));
                return f != nullptr;
            };
            a.ok = take(a.readNew, "archive_read_new") & take(a.rar, "archive_read_support_format_rar") &
                   take(a.rar5, "archive_read_support_format_rar5") & take(a.openMemory, "archive_read_open_memory") &
                   take(a.nextHeader, "archive_read_next_header") & take(a.readData, "archive_read_data") &
                   take(a.errorText, "archive_error_string") & take(a.readFree, "archive_read_free");
            return a;
        }();
        return w;
    }
};

class RarArchive final : public Archive {
public:
    const char* Kind() const override { return "RAR"; }

    bool Load(const uint8_t* d, size_t n, std::string& err)
    {
        five_ = n > 7 && d[6] == 1;
        return five_ ? Load5(d, n, err) : Load4(d, n, err);
    }

    bool Unpack(const uint8_t* d, size_t n, size_t i, Buffer& out, std::string& err, const std::atomic<bool>* cancel) const override
    {
        if (!Readable(entries_, i, err)) return false;
        const ArchiveEntry& e = entries_[i];
        if (e.direct) return CopyOut(d, n, e.at, e.size, out, err);
        bool got = false;
        return Walk(d, n, [&](size_t k) { return k == i; }, [&](size_t, Buffer&& b) {
            out = std::move(b);
            got = true;
            return false;
        }, err, cancel) && (got || (err = "it is not where the archive says", false));
    }

    bool UnpackBlock(const uint8_t* d, size_t n, int32_t, const std::function<bool(size_t)>& want,
                     const std::function<bool(size_t, Buffer&&)>& file, std::string& err, const std::atomic<bool>* cancel) const override
    {
        return Walk(d, n, [&](size_t i) { return entries_[i].block >= 0 && entries_[i].size <= kMostFile && want(i); }, file, err, cancel);
    }

private:
    // Through the archive as the library reads it, file after file: those wanted unpacked.
    bool Walk(const uint8_t* d, size_t n, const std::function<bool(size_t)>& want, const std::function<bool(size_t, Buffer&&)>& file,
              std::string& err, const std::atomic<bool>* cancel) const
    {
        const WinArchive& w = WinArchive::Get();
        if (!w.ok) { err = "this Windows cannot unpack a compressed RAR file (Windows 10 1903 or later can): pack it again as .cbz"; return false; }
        const std::unique_ptr<WinArchive::archive, int (*)(WinArchive::archive*)> a(w.readNew(), w.readFree);
        const auto fail = [&] {
            const char* text = a ? w.errorText(a.get()) : nullptr;
            err = text && *text ? text : "Windows cannot unpack it";
            return false;
        };
        if (!a || (five_ ? w.rar5 : w.rar)(a.get()) != 0 || w.openMemory(a.get(), d, n) != 0) return fail();
        size_t i = 0;  // (the entries are in the order of their headers)
        for (uint32_t order = 0; i < entries_.size(); ++order) {
            if (Cancelled(cancel)) { err = "cancelled"; return false; }
            WinArchive::archive_entry* entry = nullptr;
            const int r = w.nextHeader(a.get(), &entry);
            if (r == 1) return true;       // ARCHIVE_EOF
            if (r < -20) return fail();    // worse than ARCHIVE_WARN
            while (i < entries_.size() && entries_[i].order < order) ++i;
            if (i >= entries_.size() || entries_[i].order != order || !want(i)) continue;
            Buffer b(size_t(entries_[i].size));
            for (size_t at = 0; at < b.size();) {
                if (Cancelled(cancel)) { err = "cancelled"; return false; }
                const int64_t got = w.readData(a.get(), b.data() + at, std::min(b.size() - at, kPiece));
                if (got < 0) return fail();
                if (!got) { err = "the archive is cut short"; return false; }
                at += size_t(got);
            }
            if (!file(i, std::move(b))) return true;
        }
        return true;
    }

    void Add(ArchiveEntry&& e, bool stored, bool solid, bool password, bool split)
    {
        e.direct = stored;
        if (!stored && solid) e.block = 0;
        if (password) e.cannot = "it needs a password, which Deneb does not ask for";
        else if (split) e.cannot = "it goes on in another part of a RAR set, which Deneb does not read";
        else if (!stored && solid && !five_)
            e.cannot = "Windows cannot unpack a solid RAR 4 archive: pack it again as .cbz";
        entries_.push_back(std::move(e));
    }

    // RAR 1.5 to 4: blocks of a checksum, a type, flags and a size, then what the type has.
    bool Load4(const uint8_t* d, size_t n, std::string& err)
    {
        bool solid = false;
        uint32_t order = 0;
        for (uint64_t p = 7; p + 7 <= n;) {
            const uint8_t* h = d + p;
            const uint8_t type = h[2];
            const uint16_t flags = LE16(h + 3), size = LE16(h + 5);
            if (size < 7 || size > n - p) break;
            uint64_t data = 0;
            if (type == 0x73) {  // the archive's own
                if (flags & 0x0080) { err = "it needs a password, which Deneb does not ask for"; return false; }
                solid = (flags & 0x0008) != 0;
            } else if (type == 0x74 || type == 0x7A) {  // a file, or a service block
                if (size < 32) break;
                ArchiveEntry e;
                e.packed = LE32(h + 7);
                e.size = LE32(h + 11);
                size_t at = 32;
                if (flags & 0x100) {
                    if (size < 40) break;
                    e.packed |= uint64_t(LE32(h + 32)) << 32;
                    e.size |= uint64_t(LE32(h + 36)) << 32;
                    at = 40;
                }
                data = e.packed;
                const uint16_t nameLen = LE16(h + 26);
                if (at + nameLen > size) break;
                if (type == 0x74) {
                    e.order = order++;
                    e.at = p + size;
                    const bool stored = h[25] == 0x30 && e.packed == e.size;
                    if ((flags & 0xE0) != 0xE0) {  // (that is a folder)
                        e.name = CleanName(Name4(h + at, nameLen, (flags & 0x200) != 0));
                        Add(std::move(e), stored, solid, (flags & 4) != 0, (flags & 3) != 0);
                    }
                }
            } else if (type == 0x7B) {
                break;
            } else if (flags & 0x8000) {
                if (size < 11) break;
                data = LE32(h + 7);
            }
            if (data > n - p - size) break;
            p += size + data;
        }
        if (entries_.empty() && !order) { err = "a damaged RAR file"; return false; }
        return true;
    }

    // Its name: in the archiver's code page, then (after a 0) how UTF-16 differs from it; or, with no 0, UTF-8.
    static std::wstring Name4(const uint8_t* p, size_t n, bool unicode)
    {
        size_t plain = 0;
        while (plain < n && p[plain]) ++plain;
        if (!unicode || plain == n || plain + 1 >= n) return LooseName(p, plain);
        const uint8_t *q = p + plain + 1, *end = p + n;
        const wchar_t high = wchar_t(*q++ << 8);
        std::wstring s;
        uint8_t flags = 0;
        for (int bits = 0; q < end; bits -= 2, flags = uint8_t(flags << 2)) {
            if (!bits) {
                flags = *q++;
                bits = 8;
                if (q >= end) break;
            }
            switch (flags >> 6) {
            case 0: s += wchar_t(*q++); break;
            case 1: s += wchar_t(*q++ | high); break;
            case 2:
                if (end - q < 2) return s;
                s += wchar_t(LE16(q));
                q += 2;
                break;
            default: {
                int len = *q++;
                if (len & 0x80) {
                    if (q >= end) return s;
                    const uint8_t add = *q++;
                    for (len = (len & 0x7F) + 2; len > 0 && s.size() < plain; --len) s += wchar_t(uint8_t(p[s.size()] + add) | high);
                } else {
                    for (len += 2; len > 0 && s.size() < plain; --len) s += wchar_t(p[s.size()]);
                }
            }
            }
        }
        return s;
    }

    // RAR 5: blocks of a checksum, a size, a type and flags, in numbers of 7 bits a byte.
    bool Load5(const uint8_t* d, size_t n, std::string& err)
    {
        bool solid = false;
        uint32_t order = 0;
        for (uint64_t p = 8; p + 7 <= n;) {
            Vint v{d + p + 4, d + n};
            const uint64_t size = v.Num();
            if (!v.ok || !size || size > uint64_t(v.e - v.p) || size > (2u << 20)) break;
            const uint8_t* end = v.p + size;
            v.e = end;
            const uint64_t type = v.Num(), flags = v.Num();
            const uint64_t extra = flags & 1 ? v.Num() : 0, data = flags & 2 ? v.Num() : 0;
            const uint64_t from = uint64_t(end - d);
            if (!v.ok || extra > uint64_t(end - v.p) || data > n - from) break;
            if (type == 4) { err = "it needs a password, which Deneb does not ask for"; return false; }
            if (type == 5) break;
            if (type == 1) {
                solid = (v.Num() & 4) != 0;
            } else if (type == 2) {
                const uint64_t file = v.Num();
                ArchiveEntry e;
                e.size = v.Num();
                v.Num();  // attributes
                if (file & 2) v.Skip(4);
                if (file & 4) v.Skip(4);
                const uint64_t how = v.Num();
                v.Num();  // the system it was made on
                const uint64_t len = v.Num();
                if (!v.ok || len > uint64_t(v.e - v.p)) break;
                std::wstring name;
                FromCodePage(CP_UTF8, v.p, size_t(len), false, name);
                e.name = CleanName(std::move(name));
                e.packed = data;
                e.at = from;
                e.order = order++;
                bool password = false;
                for (Vint x{end - extra, end}; x.ok && x.p < x.e;) {  // its extra records: an encryption's is 1
                    const uint64_t rec = x.Num();
                    if (!x.ok || rec > uint64_t(x.e - x.p)) break;
                    Vint r{x.p, x.p + rec};
                    password |= r.Num() == 1;
                    x.p += rec;
                }
                const bool stored = (how >> 7 & 7) == 0 && e.packed == e.size;
                if (!(file & 1) && !(file & 8)) Add(std::move(e), stored, solid, password, (flags & 0x18) != 0);
            }
            p = from + data;
        }
        if (entries_.empty() && !order) { err = "a damaged RAR file"; return false; }
        return true;
    }
    struct Vint {
        const uint8_t *p, *e;
        bool ok = true;
        uint64_t Num()
        {
            uint64_t v = 0;
            for (int shift = 0; shift < 70; shift += 7) {
                if (p >= e) break;
                const uint8_t b = *p++;
                if (shift < 64) v |= uint64_t(b & 0x7F) << shift;
                if (!(b & 0x80)) return v;
            }
            ok = false;
            return 0;
        }
        void Skip(size_t n)
        {
            if (n > size_t(e - p)) { ok = false; p = e; }
            else p += n;
        }
    };

    bool five_ = false;
};

bool IsZip(const uint8_t* d, size_t n) { return n >= 4 && d[0] == 'P' && d[1] == 'K' && ((d[2] == 3 && d[3] == 4) || (d[2] == 5 && d[3] == 6)); }
bool Is7z(const uint8_t* d, size_t n) { return n >= 6 && !std::memcmp(d, "7z\xBC\xAF\x27\x1C", 6); }
bool IsRar(const uint8_t* d, size_t n) { return n >= 8 && !std::memcmp(d, "Rar!\x1A\x07", 6) && (d[6] == 0 || (d[6] == 1 && d[7] == 0)); }
bool IsTar(const uint8_t* d, size_t n) { return n >= 512 && !std::memcmp(d + 257, "ustar", 5); }

template <class T>
std::shared_ptr<Archive> Loaded(const uint8_t* d, size_t n, std::string& err)
{
    auto a = std::make_shared<T>();
    return a->Load(d, n, err) ? a : nullptr;
}

} // namespace

bool Archive::Is(const uint8_t* d, size_t n) { return IsZip(d, n) || Is7z(d, n) || IsRar(d, n) || IsTar(d, n); }

const uint8_t* Archive::Direct(const uint8_t* d, size_t n, size_t i) const
{
    if (i >= entries_.size() || !entries_[i].direct) return nullptr;
    const ArchiveEntry& e = entries_[i];
    return e.at <= n && e.size <= n - e.at ? d + e.at : nullptr;
}

std::shared_ptr<Archive> Archive::Open(const uint8_t* d, size_t n, std::string& err)
{
    std::shared_ptr<Archive> a;
    if (IsZip(d, n)) {
        a = Loaded<ZipArchive>(d, n, err);
    } else if (Is7z(d, n)) {
        a = Loaded<SevenZip>(d, n, err);
    } else if (IsRar(d, n)) {
        a = Loaded<RarArchive>(d, n, err);
    } else if (IsTar(d, n)) {
        a = Loaded<TarArchive>(d, n, err);
    } else {
        err = "not a Zip, 7z, RAR or Tar file";
    }
    return a;
}

} // namespace deneb
