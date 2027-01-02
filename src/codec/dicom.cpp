// DICOM, the files of medical imaging (Part 10 files, with or without their 128-byte preamble and file meta). Deneb
// reads what a viewer needs from the header and decodes one frame of the pixel data with the codec of its transfer
// syntax:
//   native data (Implicit / Explicit VR, little or big endian, Deflated)   read here
//   Encapsulated Uncompressed (.98), Deflated Image Frame (.8.1)          read here
//   RLE Lossless                                                          decoded here, its segments side by side
//   JPEG (baseline, extended, progressive, lossless)                      nvJPEG / libjpeg-turbo (jpeg.cpp)
//   JPEG-LS                                                               CharLS
//   JPEG 2000, HTJ2K                                                      nvJPEG2000 / OpenJPH / OpenJPEG
//   JPEG XL                                                               libjxl
// A multi-frame file's frames are its pages: each is decoded on its own (one fragment or a few of the encapsulated
// data, found through the Basic or Extended Offset Table, or by where each codestream starts). Where the fragments
// are is kept from one frame to the next (a frame is decoded from a fresh mapping of the file: finding them again
// touched every page of the file each time).
//
// Values. The pixels are what the modality measured: the stored values (Bits Stored of them, signed when Pixel
// Representation is 1, as pydicom reads them) through Rescale Slope / Intercept, so a CT's are Hounsfield units. They
// are kept as 8- or 16-bit samples when that rescale turns every value the stored bits can hold into a whole number
// from 0 to 65535, and as float otherwise; that is decided from the header, for every frame of the file alike.
// Colour is RGB: YBR_FULL / YBR_FULL_422 converted as pydicom converts them, a palette looked up (its segmented form
// too). The file's window (the first Window Center / Width, in those units; a VOI LUT's input range when it has
// only that) goes with the image to be shown on the colour bar and in the info panel (Image::windowLo / windowHi;
// the viewer opens it at full bit depth, as any other image); MONOCHROME1's inversion as Image::inverted. An Enhanced object's values are its functional groups': the frame's own, else the
// shared ones.
//
// Not read (refused with a reason): video transfer syntaxes, a whole-slide image's tiles, photometric
// interpretations other than MONOCHROME1/2, RGB, YBR_FULL(_422), YBR_ICT/RCT and PALETTE COLOR. Not applied:
// overlays, Modality LUT Sequence, the VOI LUT's own curve (its range is the window), SIGMOID (as LINEAR).
#include "codec/codec.h"
#include "codec/igpu.h"

#include <windows.h>

#include <libdeflate.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace deneb {

namespace {

constexpr uint32_t Tg(uint32_t g, uint32_t e) { return (g << 16) | e; }
constexpr uint32_t kUndefined = 0xFFFFFFFFu;
constexpr uint32_t kItem = Tg(0xFFFE, 0xE000), kItemEnd = Tg(0xFFFE, 0xE00D), kSeqEnd = Tg(0xFFFE, 0xE0DD);
constexpr int kMaxDepth = 32;  // nested sequences followed (a damaged file could nest without end)

constexpr uint16_t V(char a, char b) { return uint16_t((uint8_t(a) << 8) | uint8_t(b)); }

// VRs whose length takes 4 bytes in Explicit VR (after 2 reserved ones).
bool LongVr(uint16_t vr)
{
    switch (vr) {
    case V('O', 'B'): case V('O', 'D'): case V('O', 'F'): case V('O', 'L'): case V('O', 'V'): case V('O', 'W'):
    case V('S', 'Q'): case V('S', 'V'): case V('U', 'C'): case V('U', 'N'): case V('U', 'R'): case V('U', 'T'):
    case V('U', 'V'):
        return true;
    default:
        return false;
    }
}

bool IsVrChar(uint8_t c) { return c >= 'A' && c <= 'Z'; }

struct Elem {
    uint32_t tag = 0;
    uint16_t vr = 0;    // as written (0: Implicit VR, or an item / delimiter)
    uint32_t len = 0;   // the value's length; kUndefined: items up to a delimiter
    size_t value = 0;   // where the value starts
    size_t end = 0;     // where the element ends (its delimiter included)
};

// A dataset in memory, as its transfer syntax encodes it.
struct Data {
    const uint8_t* d = nullptr;
    size_t n = 0;
    bool le = true, ex = true;
    uint16_t U16(size_t p) const { return le ? ReadLE16(d + p) : ReadBE16(d + p); }
    uint32_t U32(size_t p) const { return le ? ReadLE32(d + p) : ReadBE32(d + p); }
};

// The header of the element at p; p moves to its value. False when it does not fit. An Explicit VR dataset's
// element without letters where its VR goes is read as Implicit VR (files that mix them exist).
bool Header(const Data& s, size_t& p, Elem& e)
{
    if (p > s.n || s.n - p < 8) return false;
    const uint16_t g = s.U16(p), el = s.U16(p + 2);
    e.tag = Tg(g, el);
    e.vr = 0;
    if (g == 0xFFFE) {
        e.len = s.U32(p + 4);
        e.value = p + 8;
    } else if (s.ex && IsVrChar(s.d[p + 4]) && IsVrChar(s.d[p + 5])) {
        e.vr = V(char(s.d[p + 4]), char(s.d[p + 5]));
        if (LongVr(e.vr)) {
            if (s.n - p < 12) return false;
            e.len = s.U32(p + 8);
            e.value = p + 12;
        } else {
            e.len = s.U16(p + 6);
            e.value = p + 8;
        }
    } else {
        e.len = s.U32(p + 4);
        e.value = p + 8;
    }
    p = e.value;
    return true;
}

// Sets e.end: past a value of defined length, or past the items of a sequence (or of encapsulated data) and its
// delimiter. A UN of undefined length holds Implicit VR Little Endian.
bool Skip(const Data& s, Elem& e, int depth)
{
    if (e.len != kUndefined) {
        if (e.len > s.n - e.value) return false;
        e.end = e.value + e.len;
        return true;
    }
    if (depth > kMaxDepth) return false;
    Data in = s;
    if (e.vr == V('U', 'N')) in.le = true, in.ex = false;
    size_t p = e.value;
    for (;;) {
        Elem it;
        if (!Header(in, p, it)) return false;
        if (it.tag == kSeqEnd) {
            e.end = p;
            return true;
        }
        if (it.tag != kItem) return false;
        if (it.len != kUndefined) {
            if (it.len > in.n - it.value) return false;
            p = it.value + it.len;
            continue;
        }
        for (;;) {  // an item of undefined length: its elements, to the Item Delimitation Item
            Elem c;
            if (!Header(in, p, c)) return false;
            if (c.tag == kItemEnd) break;
            if (!Skip(in, c, depth + 1)) return false;
            p = c.end;
        }
    }
}

// The elements of [from, to) (to: an item's end; with untilItemEnd, up to its delimiter instead), one level.
bool Elements(const Data& s, size_t from, size_t to, bool untilItemEnd, std::vector<Elem>& out)
{
    size_t p = from;
    while (untilItemEnd || p < to) {
        Elem e;
        if (!Header(s, p, e)) return false;
        if (e.tag == kItemEnd) return untilItemEnd;
        if (!Skip(s, e, 1)) return false;
        out.push_back(e);
        p = e.end;
    }
    return true;
}

// The elements of item `index` of a sequence (one level: its own sequences are elements of it). False when the
// sequence has no such item.
bool ItemOf(const Data& s, const Elem& seq, uint32_t index, std::vector<Elem>& out)
{
    if (seq.len == 0) return false;
    Data in = s;
    if (seq.vr == V('U', 'N')) in.le = true, in.ex = false;
    const size_t end = seq.len == kUndefined ? in.n : std::min(in.n, seq.value + seq.len);
    size_t p = seq.value;
    for (uint32_t i = 0; p < end; ++i) {
        Elem it;
        if (!Header(in, p, it) || it.tag != kItem) return false;
        const bool want = i == index;
        if (it.len != kUndefined) {
            if (it.len > in.n - it.value) return false;
            if (want) return Elements(in, it.value, it.value + it.len, false, out);
            p = it.value + it.len;
            continue;
        }
        size_t q = it.value;
        for (;;) {
            Elem c;
            if (!Header(in, q, c)) return false;
            if (c.tag == kItemEnd) break;
            if (!Skip(in, c, 1)) return false;
            if (want) out.push_back(c);
            q = c.end;
        }
        if (want) return true;
        p = q;
    }
    return false;
}

const Elem* FindIn(const std::vector<Elem>& v, uint32_t tag)
{
    for (const Elem& e : v)
        if (e.tag == tag) return &e;
    return nullptr;
}

// ---------------------------------------------------------------------------------------------- the file
// The encapsulated pixel data's items: the Basic Offset Table, then the fragments.
struct Fragments {
    std::vector<uint32_t> bot;                     // Basic Offset Table
    std::vector<size_t> fragItem;                  // where each fragment's item starts
    std::vector<std::pair<size_t, size_t>> frags;  // each fragment's bytes: offset, length
    bool truncated = false;                        // the file ends before their delimiter
    size_t size = 0, pixel = 0;                    // the file they are of: its dataset's size, where its pixel data is,
    uint64_t sig = 0;                              // and a fingerprint of its dataset (KeptFragments)
};

struct File {
    Data s;                  // the dataset (after the file meta)
    Buffer inflated;         // a Deflated transfer syntax's dataset, inflated
    std::string ts;          // Transfer Syntax UID ("": the file has no file meta)
    std::string metaSop;     // Media Storage SOP Class UID (a DICOMDIR has no other)
    bool preamble = false, meta = false;
    std::vector<Elem> top;   // the dataset's elements before the pixel data
    bool hasPixel = false, encapsulated = false, truncated = false;
    Elem pixel;
    std::shared_ptr<const Fragments> fr;   // encapsulated pixel data's (ReadFragments)
    bool kept = false;                     // fr is the one kept of a file like it: checked before it is used
    const Elem* Find(uint32_t tag) const { return FindIn(top, tag); }
};

std::string Trimmed(const uint8_t* p, size_t n)
{
    size_t b = 0;
    while (b < n && p[b] == ' ') ++b;
    while (n > b && (p[n - 1] == ' ' || p[n - 1] == 0)) --n;
    return std::string(reinterpret_cast<const char*>(p + b), n - b);
}

std::string Str(const Data& s, const Elem* e)
{
    if (!e || e->len == kUndefined || e->len > s.n - e->value) return {};
    return Trimmed(s.d + e->value, e->len);
}

// A multi-valued string's values (backslash between them), each trimmed.
std::vector<std::string> Split(const std::string& v)
{
    std::vector<std::string> out;
    size_t b = 0;
    for (;;) {
        const size_t k = v.find('\\', b);
        std::string one = v.substr(b, k == std::string::npos ? std::string::npos : k - b);
        while (!one.empty() && (one.back() == ' ' || one.back() == 0)) one.pop_back();
        while (!one.empty() && one.front() == ' ') one.erase(0, 1);
        out.push_back(std::move(one));
        if (k == std::string::npos) return out;
        b = k + 1;
    }
}

// A DS / IS value (index: of a multi-valued one).
bool Decimal(const Data& s, const Elem* e, double& v, size_t index = 0)
{
    const std::vector<std::string> vs = Split(Str(s, e));
    if (index >= vs.size() || vs[index].empty()) return false;
    char* end = nullptr;
    v = std::strtod(vs[index].c_str(), &end);
    return end != vs[index].c_str() && std::isfinite(v);
}

// A US / SS value (binary, 2 bytes each).
bool Short(const Data& s, const Elem* e, uint32_t& v, size_t index = 0)
{
    if (!e || e->len == kUndefined || e->len < 2 * (index + 1) || e->len > s.n - e->value) return false;
    v = s.U16(e->value + 2 * index);
    return true;
}

uint32_t Short(const File& f, uint32_t tag, uint32_t def)
{
    uint32_t v = 0;
    return Short(f.s, f.Find(tag), v) ? v : def;
}

std::string Upper(std::string s)
{
    for (char& c : s) c = char(std::toupper(uint8_t(c)));
    return s;
}

// A fingerprint of n bytes (a word at a time).
uint64_t Fingerprint(const uint8_t* d, size_t n)
{
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, d + i, 8);
        h = (h ^ w) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    for (; i < n; ++i) h = (h ^ d[i]) * 0x100000001B3ull;
    return h;
}

// The fragments of the multi-frame files read last. A file's frames are decoded one by one, each from a fresh mapping
// of it, and walking all its items again for each frame touched every page of the file each time: the 3600 frames of
// a 34 MB ultrasound loop took 2.7 ms a frame for that, against 0.1 to decode its JPEG. A file of the same size whose
// dataset starts and ends (before the pixel data) with the same bytes and whose offset table is the same takes them
// from here; the items a frame is read from are checked against the file first (FragmentsHold).
constexpr size_t kKeptFiles = 4, kKeptFrom = 64;  // (fewer items are walked again in no time)
std::mutex g_keptMutex;
std::shared_ptr<const Fragments> g_kept[kKeptFiles];
size_t g_keptNext = 0;

// The encapsulated pixel data's items: the Basic Offset Table, then the fragments. A file cut short keeps the
// fragments that are whole and what there is of the one it ends in (a decoder shows what it can of that frame).
// keep: those of a file like it read before, when there are.
void ReadFragments(File& f, bool keep = true)
{
    const Data& s = f.s;
    auto fr = std::make_shared<Fragments>();
    f.fr = fr;
    f.kept = false;
    size_t p = f.pixel.value;
    Elem it;
    if (!Header(s, p, it) || it.tag != kItem || it.len == kUndefined || it.len > s.n - it.value) {
        f.truncated = fr->truncated = true;
        return;
    }
    for (uint32_t k = 0; k + 4 <= it.len; k += 4) fr->bot.push_back(ReadLE32(s.d + it.value + k));
    p = it.value + it.len;
    fr->size = s.n;
    fr->pixel = f.pixel.value;
    const size_t head = std::min<size_t>(fr->pixel, 64 << 10), tail = std::min<size_t>(fr->pixel - head, 4 << 10);
    fr->sig = Fingerprint(s.d, head) * 31 + Fingerprint(s.d + fr->pixel - tail, tail);
    const auto same = [&](const Fragments& k) {
        return k.size == fr->size && k.pixel == fr->pixel && k.sig == fr->sig && k.bot == fr->bot;
    };
    if (keep) {
        std::lock_guard lk(g_keptMutex);
        for (const auto& k : g_kept)
            if (k && same(*k)) {
                f.fr = k;
                f.kept = true;
                f.truncated = k->truncated;
                return;
            }
    }
    for (;;) {
        const size_t at = p;
        if (!Header(s, p, it)) { fr->truncated = true; break; }
        if (it.tag == kSeqEnd) break;
        if (it.tag != kItem || it.len == kUndefined) { fr->truncated = true; break; }
        if (it.len > s.n - it.value) {  // the file ends in it: what there is of it (the start of a frame)
            fr->truncated = true;
            if (s.n > it.value) {
                fr->fragItem.push_back(at);
                fr->frags.push_back({it.value, s.n - it.value});
            }
            break;
        }
        fr->fragItem.push_back(at);
        fr->frags.push_back({it.value, it.len});
        p = it.value + it.len;
    }
    f.truncated = fr->truncated;
    if (fr->frags.size() >= kKeptFrom) {
        std::lock_guard lk(g_keptMutex);
        size_t slot = g_keptNext;
        for (size_t k = 0; k < kKeptFiles; ++k)
            if (g_kept[k] && same(*g_kept[k])) slot = k;  // (one that did not hold: replaced)
        if (slot == g_keptNext) g_keptNext = (g_keptNext + 1) % kKeptFiles;
        g_kept[slot] = fr;
    }
}

bool InflateRaw(const uint8_t* p, size_t n, Buffer& out, size_t expect, std::string& err)
{
    libdeflate_decompressor* d = libdeflate_alloc_decompressor();
    if (!d) { err = "DICOM: no inflater"; return false; }
    size_t cap = expect ? expect : std::max<size_t>(n * 4, 1 << 16);
    for (;;) {
        out.Resize(cap);
        size_t got = 0;
        const libdeflate_result r = libdeflate_deflate_decompress(d, p, n, out.data(), cap, &got);
        if (r == LIBDEFLATE_SUCCESS) {
            out.Resize(got);
            libdeflate_free_decompressor(d);
            return true;
        }
        if (r != LIBDEFLATE_INSUFFICIENT_SPACE || expect || cap > (size_t(1) << 32)) {
            libdeflate_free_decompressor(d);
            err = "DICOM: the deflated data is damaged";
            return false;
        }
        cap *= 2;
    }
}

// Reads the file meta and the dataset up to the pixel data (headerOnly: not the pixel data's fragments).
bool Parse(const uint8_t* data, size_t size, File& f, std::string& err, bool headerOnly)
{
    size_t p = 0;
    if (size >= 132 && !std::memcmp(data + 128, "DICM", 4)) {
        p = 132;
        f.preamble = true;
    }
    // The file meta: group 0002, Explicit VR Little Endian.
    const Data meta{data, size, true, true};
    while (size >= 8 && size - p >= 8 && ReadLE16(data + p) == 0x0002) {
        size_t q = p;
        Elem e;
        if (!Header(meta, q, e) || e.len == kUndefined || e.len > size - e.value) break;
        if (e.tag == Tg(0x0002, 0x0010)) f.ts = Str(meta, &e);
        if (e.tag == Tg(0x0002, 0x0002)) f.metaSop = Str(meta, &e);
        f.meta = true;
        p = e.value + e.len;
    }
    f.s.d = data;
    f.s.n = size;
    if (f.ts.empty()) {
        // No transfer syntax: the encoding is told by the first element (its group in one byte order or the
        // other, letters where an explicit VR goes).
        if (size - p < 8) { err = "DICOM: no dataset"; return false; }
        const uint8_t* q = data + p;
        const bool vr = IsVrChar(q[4]) && IsVrChar(q[5]);
        f.s.le = !(ReadLE16(q) > 0xFF && ReadBE16(q) <= 0xFF);
        f.s.ex = vr;
    } else {
        f.s.le = f.ts != "1.2.840.10008.1.2.2";
        f.s.ex = f.ts != "1.2.840.10008.1.2";
        if (f.ts == "1.2.840.10008.1.2.1.99") {  // Deflated Explicit VR Little Endian: the dataset is raw deflate
            if (!InflateRaw(data + p, size - p, f.inflated, 0, err)) return false;
            f.s.d = f.inflated.data();
            f.s.n = f.inflated.size();
            p = 0;
        }
    }
    while (p < f.s.n) {
        Elem e;
        size_t q = p;
        if (!Header(f.s, q, e)) {
            f.truncated = true;  // (bytes left that are not an element: the file ends in one)
            break;
        }
        if (e.tag == Tg(0x7FE0, 0x0010) || e.tag == Tg(0x7FE0, 0x0008) || e.tag == Tg(0x7FE0, 0x0009)) {
            f.pixel = e;
            f.hasPixel = true;
            if (headerOnly) break;
            if (e.len == kUndefined) {
                f.encapsulated = true;
                ReadFragments(f);
            } else if (e.len > f.s.n - e.value) {
                f.truncated = true;
                f.pixel.len = uint32_t(f.s.n - e.value);
            }
            break;  // nothing after the pixels is needed
        }
        if ((e.tag >> 16) == 0xFFFE) break;
        if (!Skip(f.s, e, 0)) {
            f.truncated = true;
            break;  // a damaged element: what came before it stays
        }
        f.top.push_back(e);
        p = e.end;
    }
    if (f.top.empty() && !f.hasPixel && !f.meta) {
        err = "DICOM: no dataset";
        return false;
    }
    if (f.top.empty() && !f.hasPixel) f.truncated = true;  // a file meta and nothing after it
    return true;
}

// ---------------------------------------------------------------------------------------------- transfer syntaxes
enum class Codec : uint8_t { Native, Encapsulated, DeflatedFrames, Rle, Jpeg, JpegLs, J2k, Jxl, Video };

struct TsInfo {
    const char* uid;
    const char* name;
    Codec codec;
    bool lossy;
};

const TsInfo kTs[] = {
    {"1.2.840.10008.1.2", "Implicit VR Little Endian", Codec::Native, false},
    {"1.2.840.10008.1.2.1", "Explicit VR Little Endian", Codec::Native, false},
    {"1.2.840.10008.1.2.1.98", "Encapsulated Uncompressed", Codec::Encapsulated, false},
    {"1.2.840.10008.1.2.1.99", "Deflated Explicit VR Little Endian", Codec::Native, false},
    {"1.2.840.10008.1.2.2", "Explicit VR Big Endian", Codec::Native, false},
    {"1.2.840.10008.1.2.4.50", "JPEG Baseline", Codec::Jpeg, true},
    {"1.2.840.10008.1.2.4.51", "JPEG Extended", Codec::Jpeg, true},
    {"1.2.840.10008.1.2.4.53", "JPEG Spectral Selection", Codec::Jpeg, true},
    {"1.2.840.10008.1.2.4.55", "JPEG Full Progression", Codec::Jpeg, true},
    {"1.2.840.10008.1.2.4.57", "JPEG Lossless", Codec::Jpeg, false},
    {"1.2.840.10008.1.2.4.70", "JPEG Lossless SV1", Codec::Jpeg, false},
    {"1.2.840.10008.1.2.4.80", "JPEG-LS Lossless", Codec::JpegLs, false},
    {"1.2.840.10008.1.2.4.81", "JPEG-LS Near-Lossless", Codec::JpegLs, true},
    {"1.2.840.10008.1.2.4.90", "JPEG 2000 Lossless", Codec::J2k, false},
    {"1.2.840.10008.1.2.4.91", "JPEG 2000", Codec::J2k, true},
    {"1.2.840.10008.1.2.4.92", "JPEG 2000 Part 2 Lossless", Codec::J2k, false},
    {"1.2.840.10008.1.2.4.93", "JPEG 2000 Part 2", Codec::J2k, true},
    {"1.2.840.10008.1.2.4.201", "HTJ2K Lossless", Codec::J2k, false},
    {"1.2.840.10008.1.2.4.202", "HTJ2K Lossless RPCL", Codec::J2k, false},
    {"1.2.840.10008.1.2.4.203", "HTJ2K", Codec::J2k, true},
    {"1.2.840.10008.1.2.4.110", "JPEG XL Lossless", Codec::Jxl, false},
    {"1.2.840.10008.1.2.4.111", "JPEG XL JPEG Recompression", Codec::Jxl, true},
    {"1.2.840.10008.1.2.4.112", "JPEG XL", Codec::Jxl, true},
    {"1.2.840.10008.1.2.5", "RLE Lossless", Codec::Rle, false},
    {"1.2.840.10008.1.2.8.1", "Deflated Image Frame Compression", Codec::DeflatedFrames, false},
};

const TsInfo* FindTs(const std::string& uid)
{
    for (const TsInfo& t : kTs)
        if (uid == t.uid) return &t;
    return nullptr;
}

bool IsVideoTs(const std::string& uid)
{
    // MPEG-2, MPEG-4 AVC/H.264 and HEVC/H.265: 1.2.840.10008.1.2.4.100 .. .108
    const std::string prefix = "1.2.840.10008.1.2.4.1";
    return uid.size() == prefix.size() + 2 && uid.rfind(prefix, 0) == 0 && uid[prefix.size()] == '0';
}

struct SopName {
    const char* uid;
    const char* name;
};
const SopName kSop[] = {
    {"1.2.840.10008.5.1.4.1.1.1", "Computed Radiography"},
    {"1.2.840.10008.5.1.4.1.1.1.1", "Digital X-Ray"},
    {"1.2.840.10008.5.1.4.1.1.1.1.1", "Digital X-Ray (for processing)"},
    {"1.2.840.10008.5.1.4.1.1.1.2", "Digital Mammography"},
    {"1.2.840.10008.5.1.4.1.1.1.2.1", "Digital Mammography (for processing)"},
    {"1.2.840.10008.5.1.4.1.1.1.3", "Intra-oral X-Ray"},
    {"1.2.840.10008.5.1.4.1.1.2", "CT"},
    {"1.2.840.10008.5.1.4.1.1.2.1", "Enhanced CT"},
    {"1.2.840.10008.5.1.4.1.1.3.1", "Ultrasound Multi-frame"},
    {"1.2.840.10008.5.1.4.1.1.4", "MR"},
    {"1.2.840.10008.5.1.4.1.1.4.1", "Enhanced MR"},
    {"1.2.840.10008.5.1.4.1.1.6.1", "Ultrasound"},
    {"1.2.840.10008.5.1.4.1.1.6.2", "Enhanced US Volume"},
    {"1.2.840.10008.5.1.4.1.1.7", "Secondary Capture"},
    {"1.2.840.10008.5.1.4.1.1.7.1", "Multi-frame Single Bit Secondary Capture"},
    {"1.2.840.10008.5.1.4.1.1.7.2", "Multi-frame Grayscale Byte Secondary Capture"},
    {"1.2.840.10008.5.1.4.1.1.7.3", "Multi-frame Grayscale Word Secondary Capture"},
    {"1.2.840.10008.5.1.4.1.1.7.4", "Multi-frame True Color Secondary Capture"},
    {"1.2.840.10008.5.1.4.1.1.12.1", "X-Ray Angiography"},
    {"1.2.840.10008.5.1.4.1.1.12.1.1", "Enhanced X-Ray Angiography"},
    {"1.2.840.10008.5.1.4.1.1.12.2", "X-Ray Radiofluoroscopy"},
    {"1.2.840.10008.5.1.4.1.1.13.1.3", "Breast Tomosynthesis"},
    {"1.2.840.10008.5.1.4.1.1.13.1.4", "Breast Projection X-Ray"},
    {"1.2.840.10008.5.1.4.1.1.13.1.5", "Breast Projection X-Ray (for processing)"},
    {"1.2.840.10008.5.1.4.1.1.20", "Nuclear Medicine"},
    {"1.2.840.10008.5.1.4.1.1.30", "Parametric Map"},
    {"1.2.840.10008.5.1.4.1.1.66.4", "Segmentation"},
    {"1.2.840.10008.5.1.4.1.1.77.1.1", "VL Endoscopic"},
    {"1.2.840.10008.5.1.4.1.1.77.1.2", "VL Microscopic"},
    {"1.2.840.10008.5.1.4.1.1.77.1.4", "VL Photographic"},
    {"1.2.840.10008.5.1.4.1.1.77.1.6", "Whole Slide Microscopy"},
    {"1.2.840.10008.5.1.4.1.1.104.1", "Encapsulated PDF"},
    {"1.2.840.10008.5.1.4.1.1.128", "PET"},
    {"1.2.840.10008.5.1.4.1.1.481.1", "RT Image"},
    {"1.2.840.10008.5.1.4.1.1.481.2", "RT Dose"},
    {"1.2.840.10008.5.1.4.1.1.481.3", "RT Structure Set"},
    {"1.2.840.10008.5.1.4.1.1.481.5", "RT Plan"},
    {"1.2.840.10008.1.3.10", "DICOMDIR"},
};

std::string SopNameOf(const std::string& uid)
{
    for (const SopName& s : kSop)
        if (uid == s.uid) return s.name;
    if (uid.rfind("1.2.840.10008.5.1.4.1.1.88.", 0) == 0) return "Structured Report";
    if (uid.rfind("1.2.840.10008.5.1.4.1.1.9.", 0) == 0) return "Waveform";
    if (uid.rfind("1.2.840.10008.5.1.4.1.1.11.", 0) == 0) return "Presentation State";
    return {};
}

std::string SopOf(const File& f)
{
    std::string sop = Str(f.s, f.Find(Tg(0x0008, 0x0016)));
    return sop.empty() ? f.metaSop : sop;
}

// ---------------------------------------------------------------------------------------------- per-frame values
struct Values {
    std::vector<double> wc, ww;
    std::vector<std::string> names;
    std::string function;    // VOI LUT Function: LINEAR (default), LINEAR_EXACT, SIGMOID
    bool voiLut = false;     // a VOI LUT Sequence (its range: lutFirst .. lutFirst + lutEntries - 1)
    double lutFirst = 0, lutEntries = 0;
    double slope = 1, intercept = 0;
    bool perFrameRescale = false;
    std::string rescaleType;
    double spacing[2] = {0, 0};
    double thickness = 0;
};

void TakeWindow(const Data& s, const std::vector<Elem>& els, Values& v)
{
    const Elem* c = FindIn(els, Tg(0x0028, 0x1050));
    const Elem* w = FindIn(els, Tg(0x0028, 0x1051));
    if (c && w) {
        v.wc.clear();
        v.ww.clear();
        double x = 0, y = 0;
        for (size_t i = 0; Decimal(s, c, x, i) && Decimal(s, w, y, i); ++i) {
            v.wc.push_back(x);
            v.ww.push_back(y);
        }
        v.names = Split(Str(s, FindIn(els, Tg(0x0028, 0x1055))));
    }
    if (const Elem* fn = FindIn(els, Tg(0x0028, 0x1056))) v.function = Upper(Str(s, fn));
}

void TakeRescale(const Data& s, const std::vector<Elem>& els, Values& v, bool perFrame)
{
    double m = 0, b = 0;
    const bool hm = Decimal(s, FindIn(els, Tg(0x0028, 0x1053)), m), hb = Decimal(s, FindIn(els, Tg(0x0028, 0x1052)), b);
    if (hm || hb) {
        v.slope = hm ? m : 1;
        v.intercept = hb ? b : 0;
        if (perFrame) v.perFrameRescale = true;
    }
    if (const Elem* t = FindIn(els, Tg(0x0028, 0x1054))) v.rescaleType = Str(s, t);
}

void TakeMeasures(const Data& s, const std::vector<Elem>& els, Values& v)
{
    double a = 0, b = 0;
    const Elem* sp = FindIn(els, Tg(0x0028, 0x0030));
    if (Decimal(s, sp, a, 0) && Decimal(s, sp, b, 1)) v.spacing[0] = a, v.spacing[1] = b;
    if (Decimal(s, FindIn(els, Tg(0x0018, 0x0050)), a)) v.thickness = a;
}

// A functional group item's window, rescale and pixel measures.
void TakeGroups(const Data& s, const std::vector<Elem>& group, Values& v, bool perFrame)
{
    std::vector<Elem> it;
    if (const Elem* q = FindIn(group, Tg(0x0028, 0x9132)); q && ItemOf(s, *q, 0, it)) TakeWindow(s, it, v);
    it.clear();
    if (const Elem* q = FindIn(group, Tg(0x0028, 0x9145)); q && ItemOf(s, *q, 0, it)) TakeRescale(s, it, v, perFrame);
    it.clear();
    if (const Elem* q = FindIn(group, Tg(0x0028, 0x9110)); q && ItemOf(s, *q, 0, it)) TakeMeasures(s, it, v);
}

Values ValuesOf(const File& f, uint32_t frame)
{
    Values v;
    TakeWindow(f.s, f.top, v);
    TakeRescale(f.s, f.top, v, false);
    TakeMeasures(f.s, f.top, v);
    std::vector<Elem> it;
    if (const Elem* q = f.Find(Tg(0x0028, 0x3010)); q && ItemOf(f.s, *q, 0, it)) {
        // VOI LUT Sequence: LUT Descriptor (entries, first value mapped, bits)
        uint32_t n = 0, first = 0;
        const Elem* d = FindIn(it, Tg(0x0028, 0x3002));
        if (Short(f.s, d, n, 0) && Short(f.s, d, first, 1)) {
            v.voiLut = true;
            v.lutEntries = n ? n : 65536;
            const bool sgn = Short(f, Tg(0x0028, 0x0103), 0) == 1;
            v.lutFirst = (d->vr == V('S', 'S') || (d->vr == 0 && sgn)) ? double(int16_t(first)) : double(first);
        }
    }
    it.clear();
    if (const Elem* q = f.Find(Tg(0x5200, 0x9229)); q && ItemOf(f.s, *q, 0, it)) TakeGroups(f.s, it, v, false);
    it.clear();
    if (const Elem* q = f.Find(Tg(0x5200, 0x9230)); q && ItemOf(f.s, *q, frame, it)) TakeGroups(f.s, it, v, true);
    return v;
}

// ---------------------------------------------------------------------------------------------- pixel layout
enum class Kind : uint8_t { Gray, Rgb, YbrFull, Ybr422, Palette };

struct Layout {
    uint32_t w = 0, h = 0, spp = 1, bitsAlloc = 16, bits = 16, frames = 1;
    bool sgn = false, planar = false, floatData = false, mono1 = false;
    Kind kind = Kind::Gray;
    std::string photometric;
    PixelType out = PixelType::U16;
    uint32_t outBits = 16;
};

bool ReadLayout(const File& f, Layout& L, std::string& err)
{
    L.h = Short(f, Tg(0x0028, 0x0010), 0);
    L.w = Short(f, Tg(0x0028, 0x0011), 0);
    L.spp = Short(f, Tg(0x0028, 0x0002), 1);
    L.bitsAlloc = Short(f, Tg(0x0028, 0x0100), 0);
    L.bits = Short(f, Tg(0x0028, 0x0101), L.bitsAlloc);
    L.sgn = Short(f, Tg(0x0028, 0x0103), 0) == 1;
    L.planar = Short(f, Tg(0x0028, 0x0006), 0) == 1;
    double frames = 1;
    if (Decimal(f.s, f.Find(Tg(0x0028, 0x0008)), frames) && frames >= 1) L.frames = uint32_t(std::min(frames, 4.0e9));
    L.photometric = Upper(Str(f.s, f.Find(Tg(0x0028, 0x0004))));
    L.floatData = f.pixel.tag != Tg(0x7FE0, 0x0010);
    if (L.floatData) {
        L.bitsAlloc = L.bits = f.pixel.tag == Tg(0x7FE0, 0x0008) ? 32 : 64;
        L.spp = 1;
    }
    if (!L.w || !L.h) { err = "DICOM: no image size"; return false; }
    if (L.bits == 0 || L.bits > L.bitsAlloc) L.bits = L.bitsAlloc;
    if (L.bitsAlloc != 1 && L.bitsAlloc != 8 && L.bitsAlloc != 16 && L.bitsAlloc != 32 && L.bitsAlloc != 64) {
        err = Format("DICOM: %u bits allocated", L.bitsAlloc);
        return false;
    }
    if (L.bitsAlloc == 64 && !L.floatData) { err = "DICOM: 64-bit integers"; return false; }
    const std::string& pi = L.photometric;
    if (L.spp == 1) {
        if (pi == "PALETTE COLOR") L.kind = Kind::Palette;
        else if (pi.empty() || pi == "MONOCHROME2" || pi == "MONOCHROME1") L.kind = Kind::Gray;
        else { err = "DICOM: photometric interpretation " + pi + " with one sample"; return false; }
        L.mono1 = pi == "MONOCHROME1";
    } else if (L.spp == 3) {
        if (pi == "YBR_FULL") L.kind = Kind::YbrFull;
        else if (pi == "YBR_FULL_422") L.kind = Kind::Ybr422;
        else if (pi == "RGB" || pi == "YBR_ICT" || pi == "YBR_RCT" || pi.empty()) L.kind = Kind::Rgb;
        else { err = "DICOM: photometric interpretation " + pi + " is not read yet"; return false; }
        if (L.bitsAlloc != 8 && L.bitsAlloc != 16) { err = Format("DICOM: colour of %u bits allocated", L.bitsAlloc); return false; }
    } else {
        err = Format("DICOM: %u samples per pixel", L.spp);
        return false;
    }
    if (L.bitsAlloc == 1 && L.kind != Kind::Gray) { err = "DICOM: 1-bit colour"; return false; }
    return true;
}

// The palette: entries from first (values below it take entry 0, above the last the last one).
struct Palette {
    uint32_t entries = 0;
    int32_t first = 0;
    bool wide = false;  // 16-bit entries (else 8)
    std::vector<uint16_t> lut[3];
};

// PS3.3 C.7.9.2, as pydicom expands it (an indirect segment's offset counts words).
bool ExpandSegmented(const std::vector<uint16_t>& d, size_t from, size_t maxSegments, bool hasLast, double last,
                     std::vector<uint16_t>& lut, int depth)
{
    if (depth > 8) return false;
    size_t o = from, read = 0;
    while (o + 1 < d.size()) {
        const uint16_t op = d[o], len = d[o + 1];
        o += 2;
        if (op == 0) {
            const size_t n = std::min<size_t>(len, d.size() - std::min(d.size(), o));
            lut.insert(lut.end(), d.begin() + ptrdiff_t(o), d.begin() + ptrdiff_t(o + n));
            o += len;
        } else if (op == 1) {
            if (o >= d.size()) return false;
            double y0 = 0;
            if (!lut.empty()) y0 = lut.back();
            else if (hasLast) y0 = last;
            else return false;
            const double y1 = d[o++];
            const double step = len ? (y1 - y0) / len : 0;
            for (uint32_t k = 1; k <= len; ++k) lut.push_back(uint16_t(std::nearbyint(y0 + step * k)));
        } else if (op == 2) {
            if (lut.empty() || o + 1 >= d.size()) return false;
            const size_t at = (size_t(d[o + 1]) << 16) | d[o];
            o += 2;
            if (at >= d.size() || !ExpandSegmented(d, at, len, true, lut.back(), lut, depth + 1)) return false;
        } else {
            return false;
        }
        if (++read == maxSegments) return true;
    }
    return true;
}

bool LoadPalette(const File& f, const Layout& L, Palette& pal, std::string& err)
{
    const Elem* desc = f.Find(Tg(0x0028, 0x1101));
    uint32_t n = 0, first = 0, bits = 0;
    if (!Short(f.s, desc, n, 0) || !Short(f.s, desc, first, 1) || !Short(f.s, desc, bits, 2)) {
        err = "DICOM: a palette without its descriptor";
        return false;
    }
    pal.entries = n ? n : 65536;
    pal.first = (desc->vr == V('S', 'S') || (desc->vr == 0 && L.sgn)) ? int16_t(first) : int32_t(first);
    for (int c = 0; c < 3; ++c) {
        const Elem* e = f.Find(Tg(0x0028, 0x1201 + c));
        if (e && e->len != kUndefined && e->len <= f.s.n - e->value && e->len) {
            const size_t bytes = e->len;
            const uint8_t* p = f.s.d + e->value;
            const double depth = double(bytes) * 8 / pal.entries;
            if (depth == 8) {
                pal.lut[c].assign(p, p + bytes);
            } else if (depth == 16) {
                pal.wide = true;
                pal.lut[c].resize(bytes / 2);
                for (size_t i = 0; i < bytes / 2; ++i) pal.lut[c][i] = f.s.U16(e->value + 2 * i);
            } else {
                err = "DICOM: palette data of an unexpected size";
                return false;
            }
            continue;
        }
        const Elem* sg = f.Find(Tg(0x0028, 0x1221 + c));
        if (!sg || sg->len == kUndefined || sg->len > f.s.n - sg->value) {
            err = "DICOM: a palette without its data";
            return false;
        }
        std::vector<uint16_t> words(sg->len / 2);
        for (size_t i = 0; i < words.size(); ++i) words[i] = f.s.U16(sg->value + 2 * i);
        if (!ExpandSegmented(words, 0, 0, false, 0, pal.lut[c], 0) || pal.lut[c].empty()) {
            err = "DICOM: the segmented palette is damaged";
            return false;
        }
        pal.wide = bits > 8;
        if (!pal.wide)
            for (uint16_t& v : pal.lut[c]) v = uint8_t(v);  // as numpy narrows them
    }
    if (pal.lut[0].size() != pal.lut[1].size() || pal.lut[0].size() != pal.lut[2].size()) {
        err = "DICOM: palette tables of different lengths";
        return false;
    }
    return true;
}

// Picks the samples' type from the header: whole numbers 0..65535 for every value the stored bits can hold, through
// the rescale, stay integers.
void ChooseType(Layout& L, const Values& v, const Palette* pal)
{
    if (L.floatData) { L.out = PixelType::F32; L.outBits = 32; return; }
    if (L.kind == Kind::Palette) {
        L.out = pal && pal->wide ? PixelType::U16 : PixelType::U8;
        L.outBits = pal && pal->wide ? 16 : 8;
        return;
    }
    if (L.kind != Kind::Gray) {
        L.out = L.bits <= 8 ? PixelType::U8 : PixelType::U16;
        L.outBits = std::min(L.bits, 16u);
        return;
    }
    if (L.bitsAlloc == 1) { L.out = PixelType::U8; L.outBits = 1; return; }
    const double lo0 = L.sgn ? -std::ldexp(1.0, int(L.bits) - 1) : 0;
    const double hi0 = L.sgn ? std::ldexp(1.0, int(L.bits) - 1) - 1 : std::ldexp(1.0, int(L.bits)) - 1;
    const bool whole = v.slope > 0 && v.slope == std::floor(v.slope) && v.intercept == std::floor(v.intercept) &&
                       !v.perFrameRescale;
    const double a = lo0 * v.slope + v.intercept, b = hi0 * v.slope + v.intercept;
    if (whole && a >= 0 && b <= 65535) {
        L.out = b <= 255 && L.bitsAlloc == 8 ? PixelType::U8 : PixelType::U16;
        uint32_t n = 1;
        while (n < 16 && std::ldexp(1.0, int(n)) - 1 < b) ++n;
        L.outBits = n;
    } else {
        L.out = PixelType::F32;
        L.outBits = 32;
    }
}

// Stored value -> the modality's (Bits Stored of it, sign-extended when signed: pydicom's reading).
struct GrayMap {
    uint32_t bits = 16;
    bool sgn = false;
    double slope = 1, intercept = 0;
    int64_t islope = 1, iintercept = 0;
    bool identity = true;

    int64_t Stored(uint32_t raw) const
    {
        const uint32_t mask = bits >= 32 ? 0xFFFFFFFFu : (1u << bits) - 1;
        const uint32_t b = raw & mask;
        if (sgn && bits && ((b >> (bits - 1)) & 1)) return int64_t(b) - (int64_t(1) << bits);
        return b;
    }
};

GrayMap MakeGrayMap(const Layout& L, const Values& v)
{
    GrayMap g;
    g.bits = L.bits;
    g.sgn = L.sgn;
    g.slope = v.slope;
    g.intercept = v.intercept;
    g.islope = int64_t(v.slope);
    g.iintercept = int64_t(v.intercept);
    g.identity = v.slope == 1 && v.intercept == 0;
    return g;
}

// Gray samples: raw(i) is the stored bits of pixel i (row-major).
template <class Raw>
void MapGray(const GrayMap& g, PixelType type, Image& out, Raw raw)
{
    const uint32_t w = out.width;
    ParallelRange(out.height, 8, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const size_t base = y * w;
            uint8_t* row = out.Row(uint32_t(y));
            if (type == PixelType::U8) {
                for (uint32_t x = 0; x < w; ++x)
                    row[x] = uint8_t(std::clamp<int64_t>(g.Stored(raw(base + x)) * g.islope + g.iintercept, 0, 255));
            } else if (type == PixelType::U16) {
                uint16_t* d = reinterpret_cast<uint16_t*>(row);
                for (uint32_t x = 0; x < w; ++x)
                    d[x] = uint16_t(std::clamp<int64_t>(g.Stored(raw(base + x)) * g.islope + g.iintercept, 0, 65535));
            } else {
                float* d = reinterpret_cast<float*>(row);
                for (uint32_t x = 0; x < w; ++x) d[x] = float(double(g.Stored(raw(base + x))) * g.slope + g.intercept);
            }
        }
    });
}

// Palette: raw(i) is the index of pixel i.
template <class Raw>
void MapPalette(const GrayMap& g, const Palette& pal, Image& out, Raw raw)
{
    const uint32_t w = out.width;
    const size_t last = pal.lut[0].size() - 1, top = std::min<size_t>(pal.entries - 1, last);
    ParallelRange(out.height, 8, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const size_t base = y * w;
            for (uint32_t x = 0; x < w; ++x) {
                const int64_t s = g.Stored(raw(base + x));
                const size_t k = s < pal.first ? 0 : std::min<size_t>(size_t(s - pal.first), top);
                if (pal.wide) {
                    uint16_t* d = reinterpret_cast<uint16_t*>(out.Row(uint32_t(y))) + size_t(x) * 4;
                    d[0] = pal.lut[0][k]; d[1] = pal.lut[1][k]; d[2] = pal.lut[2][k]; d[3] = 0xFFFF;
                } else {
                    uint8_t* d = out.Row(uint32_t(y)) + size_t(x) * 4;
                    d[0] = uint8_t(pal.lut[0][k]); d[1] = uint8_t(pal.lut[1][k]); d[2] = uint8_t(pal.lut[2][k]); d[3] = 255;
                }
            }
        }
    });
}

// YCbCr (full range) -> RGB as pydicom converts it (float32, rounded half up, clipped).
inline void YbrToRgb(float y, float cb, float cr, float centre, float top, float rgb[3])
{
    cb -= centre;
    cr -= centre;
    rgb[0] = std::clamp(std::floor(y + 1.402f * cr + 0.5f), 0.0f, top);
    rgb[1] = std::clamp(std::floor(y - (0.114f * 1.772f / 0.587f) * cb - (0.299f * 1.402f / 0.587f) * cr + 0.5f), 0.0f, top);
    rgb[2] = std::clamp(std::floor(y + 1.772f * cb + 0.5f), 0.0f, top);
}

// Colour: raw(i, c) is sample c of pixel i. ybr: YBR_FULL values, converted.
template <class Raw>
void MapColor(const Layout& L, bool ybr, Image& out, Raw raw)
{
    const uint32_t w = out.width;
    const bool wide = out.type == PixelType::U16;
    const uint32_t mask = L.bits >= 32 ? 0xFFFFFFFFu : (1u << L.bits) - 1;
    const float top = wide ? float((1u << L.outBits) - 1) : 255.0f, centre = wide ? float(1u << (L.outBits - 1)) : 128.0f;
    const uint16_t alpha = uint16_t(top);
    ParallelRange(out.height, 8, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            const size_t base = y * w;
            uint8_t* row = out.Row(uint32_t(y));
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t v[3] = {raw(base + x, 0) & mask, raw(base + x, 1) & mask, raw(base + x, 2) & mask};
                if (ybr) {
                    float rgb[3];
                    YbrToRgb(float(v[0]), float(v[1]), float(v[2]), centre, top, rgb);
                    v[0] = uint32_t(rgb[0]); v[1] = uint32_t(rgb[1]); v[2] = uint32_t(rgb[2]);
                }
                if (wide) {
                    uint16_t* d = reinterpret_cast<uint16_t*>(row) + size_t(x) * 4;
                    d[0] = uint16_t(v[0]); d[1] = uint16_t(v[1]); d[2] = uint16_t(v[2]); d[3] = alpha;
                } else {
                    uint8_t* d = row + size_t(x) * 4;
                    d[0] = uint8_t(v[0]); d[1] = uint8_t(v[1]); d[2] = uint8_t(v[2]); d[3] = 255;
                }
            }
        }
    });
}

void AllocateOut(const Layout& L, uint32_t w, uint32_t h, Image& out)
{
    const bool color = L.kind != Kind::Gray;
    out.Allocate(w, h, color ? 3 : 1, L.out, L.outBits);
}

// Native samples of one frame (the pixel data's own, a .98 fragment, an inflated .8.1 one or the RLE planes put
// back together): planar as given, little or big endian. bitOffset: a 1-bit frame's first bit. swap8 >= 0: 8-bit
// samples written as big-endian words (OW in Explicit VR Big Endian), their bytes swapped in pairs; swap8 is where
// p is in its pair (1: a frame that starts on an odd byte of the pixel data).
bool ConvertNative(const uint8_t* p, size_t avail, uint64_t bitOffset, const Layout& L, const GrayMap& g,
                   const Palette* pal, bool planar, bool le, Image& out, std::string& err, int swap8 = -1)
{
    const size_t px = size_t(L.w) * L.h;
    if (L.bitsAlloc == 1) {
        if ((bitOffset + px + 7) / 8 > avail) { err = "DICOM: the pixel data ends before this frame does"; return false; }
        AllocateOut(L, L.w, L.h, out);
        MapGray(g, L.out, out, [&](size_t i) { const uint64_t b = bitOffset + i; return uint32_t((p[b >> 3] >> (b & 7)) & 1); });
        return true;
    }
    const size_t bps = L.bitsAlloc / 8;
    const size_t need = L.kind == Kind::Ybr422 ? px * 2 * bps : px * L.spp * bps;
    if (need > avail) { err = "DICOM: the pixel data ends before this frame does"; return false; }
    AllocateOut(L, L.w, L.h, out);
    if (L.floatData) {
        float* d = reinterpret_cast<float*>(out.pixels.data());
        ParallelRange(px, 1 << 16, [&](size_t b, size_t e) {
            for (size_t i = b; i < e; ++i) {
                if (bps == 4) {
                    uint32_t u = le ? ReadLE32(p + i * 4) : ReadBE32(p + i * 4);
                    std::memcpy(d + i, &u, 4);
                } else {
                    uint64_t u = 0;
                    for (int k = 0; k < 8; ++k) u |= uint64_t(p[i * 8 + (le ? k : 7 - k)]) << (8 * k);
                    double v;
                    std::memcpy(&v, &u, 8);
                    d[i] = float(v);
                }
            }
        });
        return true;
    }
    auto sample = [&](size_t at) -> uint32_t {  // at: the sample's index in the frame
        if (bps == 1 && swap8 >= 0) {
            const ptrdiff_t i = ptrdiff_t((at + size_t(swap8)) ^ 1) - swap8;  // (-1: the byte before, in its pair)
            return size_t(i + 1) <= avail ? p[i] : 0;
        }
        if (bps == 1) return p[at];
        if (bps == 2) return le ? ReadLE16(p + at * 2) : ReadBE16(p + at * 2);
        return le ? ReadLE32(p + at * 4) : ReadBE32(p + at * 4);
    };
    if (L.kind == Kind::Gray) {
        if (L.out == PixelType::U16 && bps == 2 && le && g.identity && !g.sgn && g.bits == 16) {
            std::memcpy(out.pixels.data(), p, px * 2);  // as stored
            return true;
        }
        MapGray(g, L.out, out, [&](size_t i) { return sample(i); });
    } else if (L.kind == Kind::Palette) {
        MapPalette(g, *pal, out, [&](size_t i) { return sample(i); });
    } else if (L.kind == Kind::Ybr422) {
        // Each two pixels: Y Y Cb Cr (pydicom's expansion runs over the frame's pixels in order).
        MapColor(L, true, out, [&](size_t i, int c) {
            const size_t pair = (i >> 1) * 4;
            return c == 0 ? sample(pair + (i & 1)) : sample(pair + 1 + size_t(c));
        });
    } else {
        MapColor(L, L.kind == Kind::YbrFull, out, [&](size_t i, int c) {
            return sample(planar ? size_t(c) * px + i : i * 3 + size_t(c));
        });
    }
    return true;
}

// ---------------------------------------------------------------------------------------------- fragments
// Where a codestream starts (a frame of several fragments begins at one).
bool StartsCodestream(const uint8_t* p, size_t n, Codec c)
{
    if (n < 4) return false;
    switch (c) {
    case Codec::Jpeg: case Codec::JpegLs: return p[0] == 0xFF && p[1] == 0xD8;
    case Codec::J2k:
        return (p[0] == 0xFF && p[1] == 0x4F && p[2] == 0xFF && p[3] == 0x51) ||
               (n >= 12 && ReadBE32(p) == 12 && !std::memcmp(p + 4, "jP  ", 4));
    case Codec::Jxl: return (p[0] == 0xFF && p[1] == 0x0A) || (n >= 12 && ReadBE32(p) == 12 && !std::memcmp(p + 4, "JXL ", 4));
    default: return false;
    }
}

// The fragments of frame `frame`: [first, last).
bool FrameFragments(const File& f, uint32_t frames, uint32_t frame, Codec codec, size_t& first, size_t& last,
                    std::string& err)
{
    const Fragments& g = *f.fr;
    const size_t nf = g.frags.size();
    if (!nf) { err = "DICOM: no fragments in the pixel data"; return false; }
    if (frames == 1) { first = 0; last = nf; return true; }
    // Offsets (from the first fragment's item) of each frame: the Extended Offset Table, else the Basic one.
    std::vector<uint64_t> offs;
    if (const Elem* eot = f.Find(Tg(0x7FE0, 0x0001)); eot && eot->len != kUndefined && eot->len / 8 >= frames &&
                                                       eot->len <= f.s.n - eot->value) {
        for (uint32_t i = 0; i < frames; ++i) {
            uint64_t v = 0;
            for (int k = 0; k < 8; ++k) v |= uint64_t(f.s.d[eot->value + i * 8 + size_t(k)]) << (8 * k);
            offs.push_back(v);
        }
    } else if (g.bot.size() >= frames) {
        offs.assign(g.bot.begin(), g.bot.begin() + frames);
    }
    if (!offs.empty()) {
        const size_t base = g.fragItem[0];
        auto index = [&](uint64_t off) -> size_t {
            for (size_t k = 0; k < nf; ++k)
                if (g.fragItem[k] - base == off) return k;
            return SIZE_MAX;
        };
        first = index(offs[frame]);
        last = frame + 1 < frames ? index(offs[frame + 1]) : nf;
        if (first != SIZE_MAX && last != SIZE_MAX && first < last) return true;
        // an offset table that does not fit the fragments: found by the codestreams instead
    }
    if (nf == frames) { first = frame; last = frame + 1; return true; }
    std::vector<size_t> starts;
    for (size_t k = 0; k < nf; ++k)
        if (StartsCodestream(f.s.d + g.frags[k].first, g.frags[k].second, codec)) starts.push_back(k);
    if (!starts.empty() && starts[0] == 0 && frame < starts.size()) {
        first = starts[frame];
        last = frame + 1 < starts.size() ? starts[frame + 1] : nf;
        return true;
    }
    err = Format("DICOM: frame %u is not found among the %zu fragments", frame + 1, nf);
    return false;
}

// Whether the items of fragments [a, b) are in the file where its fragments (kept ones) say.
bool FragmentsHold(const File& f, size_t a, size_t b)
{
    const Fragments& g = *f.fr;
    for (size_t k = a; k < b; ++k) {
        size_t p = g.fragItem[k];
        Elem it;
        if (!Header(f.s, p, it) || it.tag != kItem || it.value != g.frags[k].first) return false;
        const bool cut = g.truncated && k + 1 == g.frags.size() && it.len > f.s.n - it.value;  // (the file ends in it)
        if (it.len != g.frags[k].second && !cut) return false;
    }
    return true;
}

// The bytes of a frame: its fragment, or its fragments joined in tmp.
bool FrameBytes(File& f, uint32_t frames, uint32_t frame, Codec codec, Buffer& tmp, const uint8_t*& p, size_t& n,
                std::string& err)
{
    size_t a = 0, b = 0;
    bool found = FrameFragments(f, frames, frame, codec, a, b, err);
    if (f.kept && !(found && FragmentsHold(f, a, b))) {  // kept fragments this file does not match: its own
        ReadFragments(f, false);
        err.clear();
        found = FrameFragments(f, frames, frame, codec, a, b, err);
    }
    if (!found) return false;
    const Fragments& g = *f.fr;
    if (b - a == 1) {
        p = f.s.d + g.frags[a].first;
        n = g.frags[a].second;
        return true;
    }
    size_t total = 0;
    for (size_t k = a; k < b; ++k) total += g.frags[k].second;
    tmp.Resize(total);
    size_t o = 0;
    for (size_t k = a; k < b; ++k) {
        std::memcpy(tmp.data() + o, f.s.d + g.frags[k].first, g.frags[k].second);
        o += g.frags[k].second;
    }
    p = tmp.data();
    n = total;
    return true;
}

// RLE Lossless: segments (a sample's byte each, most significant first) decoded side by side, put back as native
// little-endian planar samples; 1-bit: one segment, a byte for each pixel (as pydicom reads it; packed bits fill
// only the first eighth). produced: the fewest bytes a segment held (the rest of it is left zero).
bool DecodeRle(const uint8_t* p, size_t n, const Layout& L, Buffer& native, size_t& produced, std::string& err)
{
    const uint32_t bps = std::max(1u, L.bitsAlloc / 8), segs = L.spp * bps;
    if (n < 64) { err = "RLE: no header"; return false; }
    const uint32_t count = ReadLE32(p);
    if (count != segs || count > 15) { err = Format("RLE: %u segments, %u expected", count, segs); return false; }
    uint32_t off[16] = {};
    off[count] = uint32_t(std::min<size_t>(n, 0xFFFFFFFFu));
    for (uint32_t k = 0; k < count; ++k) off[k] = std::min(ReadLE32(p + 4 + 4 * k), off[count]);  // (cut short: empty)
    for (uint32_t k = 0; k < count; ++k)
        if (off[k] < 64 || off[k] > off[k + 1]) { err = "RLE: bad segment offsets"; return false; }
    const size_t px = size_t(L.w) * L.h;  // bytes of a segment
    // A run of PackBits gives at most 64 bytes for each of its 2: a header asking for more than the frame's data can
    // hold is damaged (and its pixels are not allocated).
    if (uint64_t(L.bitsAlloc == 1 ? (px + 7) / 8 : px) * segs > uint64_t(n) * 64 + 4096) {
        err = Format("RLE: %zu bytes cannot hold a %ux%u frame", n, L.w, L.h);
        return false;
    }
    native.Resize(px * segs);
    std::atomic<size_t> fewest{px};
    ParallelFor(segs, [&](size_t k) {
        const uint32_t sample = uint32_t(k) / bps, byte = bps - 1 - uint32_t(k) % bps;  // little-endian byte of it
        uint8_t* d = native.data() + size_t(sample) * px * bps + byte;
        const uint8_t* s = p + off[k];
        const uint8_t* e = p + off[k + 1];
        size_t o = 0;
        while (s < e && o < px) {
            const int c = int8_t(*s++);
            if (c >= 0) {
                const size_t m = std::min({size_t(c) + 1, size_t(e - s), px - o});
                for (size_t i = 0; i < m; ++i) d[(o + i) * bps] = s[i];
                s += m;
                o += m;
            } else if (c != -128) {
                if (s >= e) break;
                const uint8_t v = *s++;
                const size_t m = std::min(size_t(1 - c), px - o);
                for (size_t i = 0; i < m; ++i) d[(o + i) * bps] = v;
                o += m;
            }
        }
        if (o < px) {
            for (size_t now = fewest; o < now && !fewest.compare_exchange_weak(now, o);) {}
            for (; o < px; ++o) d[o * bps] = 0;
        }
    });
    produced = fewest;
    return true;
}

// A frame decoded by a codec, made the modality's values (or RGB).
bool FromCodec(Image& c, const Layout& L, const GrayMap& g, const Palette* pal, bool convertYbr, Image& out,
               std::string& err)
{
    if (!c.width || !c.height || c.pixels.empty()) { err = "DICOM: the codec gave no pixels"; return false; }
    const bool gray = L.kind == Kind::Gray || L.kind == Kind::Palette;
    if (gray != (c.srcChannels <= 2)) {
        err = Format("DICOM: the codestream has %u components, the header %u samples", c.srcChannels, L.spp);
        return false;
    }
    const uint32_t w = c.width, ch = c.channels;
    auto raw = [&](size_t i, uint32_t k) -> uint32_t {
        const uint32_t y = uint32_t(i / w), x = uint32_t(i % w);
        const uint8_t* row = c.Row(y);
        if (c.type == PixelType::U8) return row[size_t(x) * ch + k];
        if (c.type == PixelType::U16) return reinterpret_cast<const uint16_t*>(row)[size_t(x) * ch + k];
        return uint32_t(int32_t(std::lround(reinterpret_cast<const float*>(row)[size_t(x) * ch + k])));
    };
    if (L.kind == Kind::Gray) {
        if (c.type == L.out && c.type != PixelType::F32 && g.identity && !g.sgn && c.bitDepth <= g.bits && ch == 1) {
            const uint32_t bits = std::max(c.bitDepth, 1u);
            out = std::move(c);
            out.bitDepth = std::min(bits, L.outBits);
            return true;
        }
        out.Allocate(c.width, c.height, 1, L.out, L.outBits);
        MapGray(g, L.out, out, [&](size_t i) { return raw(i, 0); });
        return true;
    }
    if (L.kind == Kind::Palette) {
        out.Allocate(c.width, c.height, 3, L.out, L.outBits);
        MapPalette(g, *pal, out, [&](size_t i) { return raw(i, 0); });
        return true;
    }
    if (c.type == L.out && !convertYbr) {
        out = std::move(c);
        return true;
    }
    if (c.type == PixelType::F32) { err = "DICOM: signed colour samples"; return false; }
    out.Allocate(c.width, c.height, 3, L.out, L.outBits);
    Layout lc = L;
    lc.bits = std::max(c.bitDepth, 1u);
    MapColor(lc, convertYbr, out, [&](size_t i, int k) { return raw(i, uint32_t(k)); });
    return true;
}

std::string NumberText(double v)
{
    std::string s = Format("%.6g", v);
    return s;
}

// The file's window (the first one), in the modality's units: [lo, hi] as the levels take it.
void SetWindow(const Values& v, Image& out)
{
    if (!v.wc.empty() && v.ww[0] > 0) {
        const double c = v.wc[0], w = v.ww[0];
        double lo, hi;
        if (v.function == "LINEAR_EXACT") lo = c - w / 2, hi = c + w / 2;
        else lo = c - 0.5 - (w - 1) / 2, hi = c - 0.5 + (w - 1) / 2;  // LINEAR (SIGMOID shown as LINEAR)
        if (hi <= lo) hi = lo + 1;
        out.windowLo = float(lo);
        out.windowHi = float(hi);
        out.windowText = "C " + NumberText(c) + ", W " + NumberText(w);
        if (!v.names.empty() && !v.names[0].empty()) out.windowText += " (" + v.names[0] + ")";
        return;
    }
    if (v.voiLut && v.lutEntries > 1) {
        out.windowLo = float(v.lutFirst);
        out.windowHi = float(v.lutFirst + v.lutEntries - 1);
        out.windowText = "the VOI LUT's range " + NumberText(v.lutFirst) + ".." + NumberText(v.lutFirst + v.lutEntries - 1);
    }
}

}  // namespace

// ---------------------------------------------------------------------------------------------- entry points
bool IsDicomName(const std::wstring& name)
{
    const std::wstring ext = ExtensionOf(name);
    return ext == L"dcm" || ext == L"dicom";
}

bool LooksLikeDicom(const uint8_t* d, size_t n, const std::wstring& ext)
{
    if (n >= 132 && !std::memcmp(d + 128, "DICM", 4)) return true;
    if ((ext != L"dcm" && ext != L"dicom") || n < 8) return false;
    // No preamble: the file meta's group, or a dataset's first group (either byte order).
    const uint16_t g = ReadLE16(d), gb = ReadBE16(d);
    return g == 0x0002 || g == 0x0008 || gb == 0x0008;
}

bool DecodeDicom(const uint8_t* data, size_t size, uint32_t page, Image& out, std::string& err, const DecodeOptions& opt)
{
    File f;
    if (!Parse(data, size, f, err, false)) return false;
    const std::string sop = SopOf(f);
    if (!f.hasPixel && f.truncated) {
        err = "DICOM: the file ends before its pixel data";
        return false;
    }
    if (!f.hasPixel) {
        std::string what = SopNameOf(sop);
        if (what.empty()) what = Str(f.s, f.Find(Tg(0x0008, 0x0060)));
        err = "DICOM: no image in it" + (what.empty() ? std::string() : " (" + what + ")");
        return false;
    }
    if (f.ts.empty()) f.ts = f.s.ex ? (f.s.le ? "1.2.840.10008.1.2.1" : "1.2.840.10008.1.2.2") : "1.2.840.10008.1.2";
    if (IsVideoTs(f.ts)) { err = "DICOM: video (MPEG / H.264 / HEVC) is not read yet"; return false; }
    const TsInfo* ts = FindTs(f.ts);
    if (!ts) { err = "DICOM: transfer syntax " + f.ts + " is not known"; return false; }
    if (f.encapsulated != (ts->codec != Codec::Native)) {
        err = f.encapsulated ? "DICOM: encapsulated pixel data in an uncompressed transfer syntax"
                             : "DICOM: the pixel data is not encapsulated, as " + std::string(ts->name) + " has it";
        return false;
    }
    Layout L;
    if (!ReadLayout(f, L, err)) return false;
    if (sop == "1.2.840.10008.5.1.4.1.1.77.1.6" && L.frames > 1) {
        err = Format("DICOM: a whole slide's tiles (%u) are not put together yet", L.frames);
        return false;
    }
    if (page >= L.frames) { err = Format("DICOM: no frame %u (the file has %u)", page + 1, L.frames); return false; }
    if (opt.maxPixels && uint64_t(L.w) * L.h > opt.maxPixels) {
        err = Format("DICOM: a frame of %ux%u, too large here", L.w, L.h);
        return false;
    }
    const Values v = ValuesOf(f, page);
    Palette pal;
    if (L.kind == Kind::Palette && !LoadPalette(f, L, pal, err)) return false;
    ChooseType(L, v, &pal);
    const GrayMap g = MakeGrayMap(L, v);
    const Palette* pp = L.kind == Kind::Palette ? &pal : nullptr;

    std::string decoder = "Deneb", why, note;
    bool ok = false;
    Buffer tmp, native;
    const uint8_t* fp = nullptr;
    size_t fn = 0;
    switch (ts->codec) {
    case Codec::Native: {
        const uint64_t px = uint64_t(L.w) * L.h;
        if (L.bitsAlloc == 1) {
            ok = ConvertNative(f.s.d + f.pixel.value, f.pixel.len, px * page, L, g, pp, L.planar, f.s.le, out, err);
        } else {
            const uint64_t bytes = (L.kind == Kind::Ybr422 ? px * 2 : px * L.spp) * (L.bitsAlloc / 8);
            const uint64_t at = bytes * page;
            if (at >= f.pixel.len) { err = "DICOM: the pixel data ends before this frame"; return false; }
            // (pydicom's reading: 8-bit samples in OW of a big-endian file are words, their bytes swapped)
            const int swap8 = !f.s.le && L.bitsAlloc == 8 && f.pixel.vr == V('O', 'W') ? int(at & 1) : -1;
            ok = ConvertNative(f.s.d + f.pixel.value + at, size_t(f.pixel.len - at), 0, L, g, pp, L.planar, f.s.le, out, err, swap8);
        }
        break;
    }
    case Codec::Encapsulated:
        if (!FrameBytes(f, L.frames, page, ts->codec, tmp, fp, fn, err)) return false;
        ok = ConvertNative(fp, fn, 0, L, g, pp, L.planar, true, out, err);
        break;
    case Codec::DeflatedFrames: {
        if (!FrameBytes(f, L.frames, page, ts->codec, tmp, fp, fn, err)) return false;
        const uint64_t px = uint64_t(L.w) * L.h;
        const uint64_t bytes = L.bitsAlloc == 1 ? (px + 7) / 8 : (L.kind == Kind::Ybr422 ? px * 2 : px * L.spp) * (L.bitsAlloc / 8);
        if (bytes > uint64_t(fn) * 1032 + 4096) {  // (deflate gives at most 1032 bytes for one)
            err = Format("DICOM: %zu deflated bytes cannot hold a %ux%u frame", fn, L.w, L.h);
            return false;
        }
        if (!InflateRaw(fp, fn, native, size_t(bytes), err)) return false;
        ok = ConvertNative(native.data(), native.size(), 0, L, g, pp, L.planar, true, out, err);
        break;
    }
    case Codec::Rle: {
        if (L.floatData) { err = "DICOM: RLE of float samples"; return false; }
        if (!FrameBytes(f, L.frames, page, ts->codec, tmp, fp, fn, err)) return false;
        size_t produced = 0;
        if (!DecodeRle(fp, fn, L, native, produced, err)) return false;
        Layout lr = L;
        if (lr.kind == Kind::Ybr422) lr.kind = Kind::YbrFull;  // RLE keeps every sample
        const size_t px = size_t(L.w) * L.h;
        bool whole = produced >= px;
        if (L.bitsAlloc == 1) {
            // A byte for each pixel (its low bit), or packed bits when the segment holds only an eighth of that.
            if (whole) lr.bitsAlloc = 8;
            else whole = produced >= (px + 7) / 8;
        }
        ok = ConvertNative(native.data(), native.size(), 0, lr, g, pp, true, true, out, err);
        if (!whole) note = "an RLE segment ends early";
        break;
    }
    default: {
        if (L.floatData) { err = "DICOM: compressed float samples"; return false; }
        if (!FrameBytes(f, L.frames, page, ts->codec, tmp, fp, fn, err)) return false;
        Image c;
        DecodeOptions sub = opt;
        sub.page = 0;
        std::string e;
        if (ts->codec == Codec::Jpeg) {
            // RGB as the header says when the JPEG's markers say nothing (libjpeg and the GPUs would take YCbCr);
            // when they do say, they are followed (GDCM writes YCbCr under RGB, with IDs 1,2,3).
            if (L.kind == Kind::Rgb && L.spp == 3 && DecodeJpegUnmarkedRgb(fp, fn, c, e)) {
                ok = true;
                why = "an RGB-coded JPEG whose markers do not say so, as the header does";
            }
            if (!ok && e.empty() && opt.jpegPath != CpuGpu::ForceCpu)
                ok = DecodeJpegGpu(fp, fn, c, why, opt.gpuWait, JpegPathOf(opt));
            if (!ok && e.empty()) ok = DecodeJpeg(fp, fn, c, e, opt.cancel);
            igpu::ScreenDecodeDone(igpu::Decoder::Cpu, 0, 0);  // (a frame's time not weighed: forgotten)
        } else if (ts->codec == Codec::JpegLs) {
            ok = DecodeJpegLS(fp, fn, c, e);
        } else if (ts->codec == Codec::J2k) {
            ok = DecodeJpeg2000(fp, fn, c, e, sub);
            why = c.decoderWhy;
        } else {
            ok = DecodeJxl(fp, fn, c, e);
        }
        if (!ok) { err = e.empty() ? "DICOM: the frame cannot be decoded" : e; return false; }
        decoder = c.decoder;
        // libjpeg turns YCbCr into RGB itself (as its markers say); the others hand YBR_FULL over as it is.
        const bool convertYbr = ts->codec != Codec::Jpeg && (L.kind == Kind::YbrFull || L.kind == Kind::Ybr422);
        ok = FromCodec(c, L, g, pp, convertYbr, out, err);
        break;
    }
    }
    if (!ok) return false;
    out.format = std::string("DICOM (") + ts->name + ")";
    out.decoder = decoder;
    out.decoderWhy = why;
    std::string det = Str(f.s, f.Find(Tg(0x0008, 0x0060)));
    const auto add = [&](const std::string& s) {
        if (s.empty()) return;
        det += (det.empty() ? "" : ", ") + s;
    };
    add(L.photometric);
    if (L.kind == Kind::Gray && !L.floatData)
        add(Format("%u of %u bits", L.bits, L.bitsAlloc) + (L.sgn ? " signed" : ""));
    if (!g.identity && L.kind == Kind::Gray)  // (a Rescale Type of US: unspecified)
        add("rescaled" + (v.rescaleType.empty() || v.rescaleType == "US" ? std::string() : " to " + v.rescaleType));
    if (f.truncated) add("cut short");
    add(note);
    out.details = det;
    out.page = page;
    out.pageCount = L.frames > 1 ? L.frames : 0;
    out.orientation = 1;
    if (L.kind == Kind::Gray) {
        SetWindow(v, out);
        const std::string shape = Upper(Str(f.s, f.Find(Tg(0x2050, 0x0020))));
        // MONOCHROME1's Presentation LUT Shape is INVERSE where it has one: one inversion, not two.
        out.inverted = L.mono1 || shape == "INVERSE";
    }
    return true;
}

uint64_t DicomDecodedBytes(const uint8_t* data, size_t size)
{
    if (!LooksLikeDicom(data, size, L"")) return 0;  // (a file with the preamble: the others are not sniffed)
    File f;
    std::string err;
    if (!Parse(data, size, f, err, true)) return 0;
    const uint64_t h = Short(f, Tg(0x0028, 0x0010), 0), w = Short(f, Tg(0x0028, 0x0011), 0);
    const uint32_t spp = Short(f, Tg(0x0028, 0x0002), 1), bits = Short(f, Tg(0x0028, 0x0100), 16);
    const std::string pi = Upper(Str(f.s, f.Find(Tg(0x0028, 0x0004))));
    const bool color = spp == 3 || pi == "PALETTE COLOR";
    return w * h * (color ? 4 : 1) * (bits <= 8 ? 1 : bits <= 16 ? 2 : 4);
}

// ---------------------------------------------------------------------------------------------- info panel
namespace {

// Text in the file's Specific Character Set: UTF-8, Latin-1 and the other ISO 8859 parts, Korean (ISO 2022 IR 149,
// its escape sequences dropped), GB18030 / GBK; anything else as Latin-1.
UINT CodePageOf(const std::string& charset)
{
    for (const std::string& c : Split(charset)) {
        const std::string u = Upper(c);
        if (u == "ISO_IR 192") return CP_UTF8;
        if (u.find("IR 149") != std::string::npos) return 949;
        if (u == "GB18030") return 54936;
        if (u == "GBK") return 936;
        if (u.find("IR 101") != std::string::npos) return 28592;
        if (u.find("IR 109") != std::string::npos) return 28593;
        if (u.find("IR 110") != std::string::npos) return 28594;
        if (u.find("IR 144") != std::string::npos) return 28595;
        if (u.find("IR 127") != std::string::npos) return 28596;
        if (u.find("IR 126") != std::string::npos) return 28597;
        if (u.find("IR 138") != std::string::npos) return 28598;
        if (u.find("IR 148") != std::string::npos) return 28599;
        if (u.find("IR 166") != std::string::npos) return 874;
    }
    return 28591;
}

std::wstring Wide(const std::string& s, UINT cp)
{
    if (s.empty()) return {};
    std::string t;
    t.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == 0x1B) {  // ISO 2022 escape sequence: ESC and two or three bytes
            i += (i + 1 < s.size() && s[i + 1] == '$') ? 3 : 2;
            continue;
        }
        t += s[i];
    }
    const int n = MultiByteToWideChar(cp, 0, t.data(), int(t.size()), nullptr, 0);
    if (n <= 0) return std::wstring(t.begin(), t.end());
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(cp, 0, t.data(), int(t.size()), w.data(), n);
    return w;
}

std::wstring Ascii(const std::string& s) { return std::wstring(s.begin(), s.end()); }

std::wstring DateText(const std::string& d, const std::string& t)
{
    if (d.size() < 8) return {};
    std::wstring s = Ascii(d.substr(0, 4) + "-" + d.substr(4, 2) + "-" + d.substr(6, 2));
    if (t.size() >= 4) {
        s += Ascii(" " + t.substr(0, 2) + ":" + t.substr(2, 2));
        if (t.size() >= 6) s += Ascii(":" + t.substr(4, 2));
    }
    return s;
}

std::wstring Num(double v) { return Ascii(Format("%.6g", v)); }

}  // namespace

std::vector<ExifLine> DescribeDicom(const uint8_t* data, size_t size, uint32_t page)
{
    std::vector<ExifLine> out;
    File f;
    std::string err;
    if (!Parse(data, size, f, err, true)) return out;
    const UINT cp = CodePageOf(Str(f.s, f.Find(Tg(0x0008, 0x0005))));
    const auto text = [&](uint32_t tag) { return Wide(Str(f.s, f.Find(tag)), cp); };
    const auto add = [&](const wchar_t* label, const std::wstring& value) {
        if (!value.empty()) out.push_back({label, value});
    };
    const auto join = [](std::initializer_list<std::wstring> parts, const wchar_t* sep) {
        std::wstring s;
        for (const std::wstring& p : parts)
            if (!p.empty()) s += (s.empty() ? L"" : sep) + p;
        return s;
    };
    const Values v = ValuesOf(f, page);
    const std::string sop = SopNameOf(SopOf(f));
    add(L"Modality", join({text(Tg(0x0008, 0x0060)), Ascii(sop)}, L", "));
    add(L"Equipment", join({text(Tg(0x0008, 0x0070)), text(Tg(0x0008, 0x1090))}, L" "));
    add(L"Body part", join({text(Tg(0x0018, 0x0015)), text(Tg(0x0020, 0x0062)).empty() ? text(Tg(0x0020, 0x0060)) : text(Tg(0x0020, 0x0062)),
                            text(Tg(0x0018, 0x5101))}, L", "));
    add(L"Study", text(Tg(0x0008, 0x1030)));
    {
        std::wstring series = text(Tg(0x0008, 0x103E));
        const std::wstring number = text(Tg(0x0020, 0x0011));
        if (!number.empty()) series += (series.empty() ? L"#" : L" #") + number;
        add(L"Series", series);
    }
    {
        std::wstring when;
        const std::string adt = Str(f.s, f.Find(Tg(0x0008, 0x002A)));
        if (adt.size() >= 8) when = DateText(adt.substr(0, 8), adt.size() > 8 ? adt.substr(8) : "");
        const uint32_t pairs[3][2] = {{0x0022, 0x0032}, {0x0023, 0x0033}, {0x0020, 0x0030}};
        for (const auto& pr : pairs)
            if (when.empty()) when = DateText(Str(f.s, f.Find(Tg(0x0008, pr[0]))), Str(f.s, f.Find(Tg(0x0008, pr[1]))));
        add(L"Date", when);
    }
    {
        double kv = 0, mas = 0, ms = 0;
        std::wstring kvs = Decimal(f.s, f.Find(Tg(0x0018, 0x0060)), kv) ? Num(kv) + L" kV" : L"";
        std::wstring mass = Decimal(f.s, f.Find(Tg(0x0018, 0x1152)), mas) ? Num(mas) + L" mAs" : L"";
        std::wstring mss = Decimal(f.s, f.Find(Tg(0x0018, 0x1150)), ms) ? Num(ms) + L" ms" : L"";
        add(L"Exposure", join({kvs, mass, mss}, L", "));
    }
    {
        std::wstring sp;
        if (v.spacing[0] > 0) {
            sp = Num(v.spacing[0]) + L" x " + Num(v.spacing[1]) + L" mm";
        } else {
            double a = 0, b = 0;
            const Elem* e = f.Find(Tg(0x0018, 0x1164));
            if (Decimal(f.s, e, a, 0) && Decimal(f.s, e, b, 1)) sp = Num(a) + L" x " + Num(b) + L" mm (at the detector)";
        }
        add(L"Pixel size", sp);
        if (v.thickness > 0) add(L"Slice thickness", Num(v.thickness) + L" mm");
    }
    {
        std::wstring w;
        for (size_t i = 0; i < v.wc.size(); ++i) {
            std::wstring one = L"C " + Num(v.wc[i]) + L" W " + Num(v.ww[i]);
            if (i < v.names.size() && !v.names[i].empty()) one += L" (" + Wide(v.names[i], cp) + L")";
            w += (w.empty() ? L"" : L"; ") + one;
        }
        if (!v.function.empty() && v.function != "LINEAR") w += L", " + Ascii(v.function);
        if (v.voiLut) w += (w.empty() ? L"" : L"; ") + std::wstring(L"VOI LUT of ") + Num(v.lutEntries) + L" entries";
        add(L"Window", w);
    }
    if (v.slope != 1 || v.intercept != 0)
        add(L"Rescale", L"x " + Num(v.slope) + L" + " + Num(v.intercept) + (v.rescaleType.empty() ? L"" : L" (" + Ascii(v.rescaleType) + L")"));
    {
        const uint32_t ba = Short(f, Tg(0x0028, 0x0100), 0), bs = Short(f, Tg(0x0028, 0x0101), ba);
        std::wstring px = Ascii(Upper(Str(f.s, f.Find(Tg(0x0028, 0x0004)))));
        if (ba) px += (px.empty() ? L"" : L", ") + Ascii(Format("%u of %u bits", bs, ba)) + (Short(f, Tg(0x0028, 0x0103), 0) == 1 ? L" signed" : L"");
        add(L"Pixels", px);
    }
    {
        const std::string ts = f.ts.empty() ? std::string() : f.ts;
        const TsInfo* t = FindTs(ts);
        add(L"Encoding", t ? Ascii(t->name) : Ascii(ts));
    }
    {
        double frames = 1, ms = 0;
        std::wstring fr;
        if (Decimal(f.s, f.Find(Tg(0x0028, 0x0008)), frames) && frames > 1) fr = Num(frames);
        if (!fr.empty() && Decimal(f.s, f.Find(Tg(0x0018, 0x1063)), ms) && ms > 0) fr += L", " + Num(ms) + L" ms each";
        add(L"Frames", fr);
    }
    return out;
}

}  // namespace deneb
