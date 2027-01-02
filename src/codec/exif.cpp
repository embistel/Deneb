// EXIF for the info panel (I): the tags a photo's viewer wants to see (camera, lens, exposure, when, where), read
// from the TIFF structure an EXIF block is and put into words. The file is mapped as for Save's metadata: only the
// pages its headers are on are read.
// And for Save: the EXIF block made of a camera RAW's or a TIFF file's own directories, and the directories of a block
// put into a TIFF file.
#include "codec/comic.h"
#include "codec/codec.h"
#include "codec/lens.h"
#include "adjust.h"
#include "util.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace deneb {

namespace {

struct Tiff {
    const uint8_t* p = nullptr;
    size_t n = 0;
    bool le = true;
    bool big = false;  // BigTIFF: 8-byte counts and offsets
    uint16_t U16(size_t o) const { return le ? ReadLE16(p + o) : ReadBE16(p + o); }
    uint32_t U32(size_t o) const { return le ? ReadLE32(p + o) : ReadBE32(p + o); }
    uint64_t U64(size_t o) const { return le ? U32(o) | uint64_t(U32(o + 4)) << 32 : uint64_t(U32(o)) << 32 | U32(o + 4); }
    uint64_t First() const { return big ? (n >= 16 ? U64(8) : 0) : U32(4); }  // the first directory
};

struct Entry {
    uint16_t tag = 0, type = 0;
    uint32_t count = 0;
    size_t at = 0;  // where the value's bytes are (in the entry, or at its offset), all of them inside the block
};

// The TIFF structure at p: its byte order. raw: Olympus ORF's own magic numbers too ("RO", "SR"), whose directories
// are TIFF's. (Panasonic's RW2, 0x55, is left to its preview's EXIF, which has the software as well.)
bool OpenTiff(const uint8_t* p, size_t n, Tiff& t, bool raw = false)
{
    if (!p || n < 8) return false;
    if (p[0] == 'I' && p[1] == 'I') t.le = true;
    else if (p[0] == 'M' && p[1] == 'M') t.le = false;
    else return false;
    t.p = p;
    t.n = n;
    const uint16_t magic = t.U16(2);
    t.big = magic == 43 && n >= 16 && t.U16(4) == 8;
    return t.big || magic == 42 || (raw && (magic == 0x4F52 || magic == 0x5352));
}

size_t TypeSize(uint16_t type)
{
    switch (type) {
    case 1: case 2: case 6: case 7: case 129: return 1;  // BYTE ASCII SBYTE UNDEFINED, Exif 3.0's UTF-8
    case 3: case 8: return 2;                  // SHORT SSHORT
    case 4: case 9: case 11: case 13: return 4;  // LONG SLONG FLOAT IFD
    case 5: case 10: case 12: return 8;        // RATIONAL SRATIONAL DOUBLE
    case 16: case 17: case 18: return 8;       // BigTIFF's LONG8 SLONG8 IFD8
    default: return 0;
    }
}

// The entries of the directory at offset o (those whose values lie inside the block), and the offset of the next.
bool ReadIfd(const Tiff& t, uint64_t o, std::vector<Entry>& out, uint64_t* next = nullptr)
{
    out.clear();
    const size_t head = t.big ? 8 : 2, each = t.big ? 20 : 12, field = t.big ? 8 : 4;  // the count, an entry, its value
    if (o < 8 || o > t.n || t.n - o < head) return false;
    const uint64_t count = t.big ? t.U64(size_t(o)) : t.U16(size_t(o));
    if (count == 0 || count > 1000 || o + head + count * each > t.n) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t e = size_t(o) + head + size_t(i) * each;
        Entry x;
        x.tag = t.U16(e);
        x.type = t.U16(e + 2);
        const uint64_t many = t.big ? t.U64(e + 4) : t.U32(e + 4);
        if (many > UINT32_MAX) continue;
        x.count = uint32_t(many);
        const size_t size = TypeSize(x.type);
        const uint64_t bytes = uint64_t(x.count) * size;
        if (!size || !x.count || bytes > t.n) continue;
        const size_t value = e + each - field;
        const uint64_t at = bytes <= field ? value : t.big ? t.U64(value) : t.U32(value);
        if (at > t.n || bytes > t.n - at) continue;
        x.at = size_t(at);
        out.push_back(x);
    }
    if (next) {
        const size_t after = size_t(o) + head + size_t(count) * each;
        *next = after + field > t.n ? 0 : t.big ? t.U64(after) : t.U32(after);
    }
    return true;
}

// A directory's entries and the TIFF structure their offsets are in (a CR3 keeps IFD0, the Exif IFD and the GPS IFD
// in a TIFF structure each).
struct Dir {
    Tiff t;
    std::vector<Entry> e;
};

const Entry* Find(const std::vector<Entry>& ifd, uint16_t tag)
{
    for (const Entry& e : ifd)
        if (e.tag == tag) return &e;
    return nullptr;
}

const Entry* Find(const Dir& d, uint16_t tag) { return Find(d.e, tag); }

// Value i of a numeric entry (integers, rationals, floats) as a double; false when it has none or a zero denominator.
bool Number(const Tiff& t, const Entry* e, uint32_t i, double& v)
{
    if (!e || i >= e->count) return false;
    const size_t o = e->at + size_t(i) * TypeSize(e->type);
    switch (e->type) {
    case 1: case 7: v = t.p[o]; return true;
    case 6: v = int8_t(t.p[o]); return true;
    case 3: v = t.U16(o); return true;
    case 8: v = int16_t(t.U16(o)); return true;
    case 4: case 13: v = t.U32(o); return true;
    case 16: case 18: v = double(t.U64(o)); return true;
    case 9: v = int32_t(t.U32(o)); return true;
    case 5: {
        const uint32_t den = t.U32(o + 4);
        if (!den) return false;
        v = double(t.U32(o)) / den;
        return true;
    }
    case 10: {
        const int32_t den = int32_t(t.U32(o + 4));
        if (!den) return false;
        v = double(int32_t(t.U32(o))) / den;
        return true;
    }
    default: return false;
    }
}

bool Number(const Dir& d, uint16_t tag, double& v) { return Number(d.t, Find(d, tag), 0, v); }

// An ASCII, UTF-8 (Exif 3.0) or UNDEFINED value as text: up to its first NUL, spaces round it gone. UTF-8 when it is
// valid UTF-8 (as newer cameras and editors write it), else Latin-1; control characters become spaces.
std::wstring Text(const Dir& d, uint16_t tag)
{
    const Entry* e = Find(d, tag);
    if (!e || (e->type != 2 && e->type != 7 && e->type != 1 && e->type != 129)) return {};
    const char* s = reinterpret_cast<const char*>(d.t.p + e->at);
    const size_t len = strnlen(s, e->count);
    std::wstring w;
    if (len) {
        const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, int(len), nullptr, 0);
        if (n > 0) {
            w.resize(size_t(n));
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, int(len), w.data(), n);
        } else {
            for (size_t i = 0; i < len; ++i) w.push_back(wchar_t(uint8_t(s[i])));
        }
    }
    for (wchar_t& c : w)
        if (c < 0x20 || c == 0x7F) c = L' ';
    const size_t a = w.find_first_not_of(L' '), b = w.find_last_not_of(L' ');
    w = a == std::wstring::npos ? std::wstring() : w.substr(a, b - a + 1);
    if (w.size() > 160) w = w.substr(0, 159) + L"…";
    return w;
}

std::wstring Fmt(const wchar_t* f, double v)
{
    wchar_t buf[64];
    swprintf(buf, 64, f, v);
    return buf;
}

// 2.0 -> "2", 2.5 -> "2.5", 2.83 -> "2.8"
std::wstring Short(double v, int digits = 1)
{
    std::wstring s = Fmt(digits == 1 ? L"%.1f" : L"%.2f", v);
    while (s.find(L'.') != std::wstring::npos && (s.back() == L'0' || s.back() == L'.')) {
        const bool dot = s.back() == L'.';
        s.pop_back();
        if (dot) break;
    }
    return s;
}

std::wstring ExposureTime(double s)
{
    if (s <= 0) return {};
    if (s < 0.5) {
        const double inv = 1 / s;
        if (std::abs(inv - std::round(inv)) < 0.05 * inv || inv >= 10) return L"1/" + Fmt(L"%.0f", inv) + L" s";
        return Short(s, 2) + L" s";
    }
    return Short(s) + L" s";
}

// "2024:05:03 14:22:31" -> "2024-05-03 14:22:31"
std::wstring DateText(std::wstring d)
{
    if (d.size() >= 10 && d[4] == L':' && d[7] == L':') d[4] = d[7] = L'-';
    return d;
}

void Add(std::vector<ExifLine>& out, ExifLine::Group group, const wchar_t* label, const std::wstring& value)
{
    if (value.empty()) return;
    ExifLine l;
    l.label = label;
    l.value = value;
    l.group = group;
    out.push_back(std::move(l));
}

void Join(std::wstring& s, const std::wstring& part, const wchar_t* sep = L"   ")
{
    if (part.empty()) return;
    if (!s.empty()) s += sep;
    s += part;
}

// IFD0 (or the page's own directory in a TIFF file), then the Exif and GPS directories it points to, all in t.
bool ReadDirs(const Tiff& t, uint32_t page, Dir& ifd0, Dir& exif, Dir& gps)
{
    ifd0.t = exif.t = gps.t = t;
    uint64_t at = t.First(), next = 0;
    for (uint32_t i = 0;; ++i) {
        if (!ReadIfd(t, at, ifd0.e, &next)) return false;
        if (i == page) break;
        if (!next || next <= at) return false;  // no such page (or a loop)
        at = next;
    }
    double v = 0;
    if (Number(ifd0, 0x8769, v)) ReadIfd(t, uint64_t(v), exif.e);
    if (Number(ifd0, 0x8825, v)) ReadIfd(t, uint64_t(v), gps.e);
    return true;
}

std::vector<ExifLine> Describe(const Dir& ifd0, const Dir& exif, const Dir& gps)
{
    using G = ExifLine::Group;
    std::vector<ExifLine> out;
    double v = 0;

    // Camera: the model, after the make unless the model already starts with it ("Canon" + "Canon EOS R5").
    const std::wstring make = Text(ifd0, 0x010F), model = Text(ifd0, 0x0110);
    std::wstring camera = model;
    if (!make.empty()) {
        const std::wstring firstWord = make.substr(0, make.find(L' '));
        if (model.empty()) camera = make;
        else if (_wcsnicmp(model.c_str(), firstWord.c_str(), firstWord.size()) != 0) camera = make + L" " + model;
    }
    Add(out, G::Camera, L"Camera", camera);
    std::wstring lens = Text(exif, 0xA434);
    if (lens.empty()) lens = Text(exif, 0xA433);
    Add(out, G::Camera, L"Lens", lens);

    // How it was shot, an item a line: time, aperture, ISO, bias, focal length (and its 35 mm equivalent), flash, then
    // the exposure program (Exposure), the metering and the white balance.
    if (Number(exif, 0x829A, v)) Add(out, G::Camera, L"Shutter", ExposureTime(v));
    else if (Number(exif, 0x9201, v) && std::abs(v) < 40) Add(out, G::Camera, L"Shutter", ExposureTime(std::exp2(-v)));  // APEX
    if (Number(exif, 0x829D, v) && v > 0) Add(out, G::Camera, L"Aperture", L"f/" + Short(v));
    else if (Number(exif, 0x9202, v) && v >= 0 && v < 40) Add(out, G::Camera, L"Aperture", L"f/" + Short(std::sqrt(std::exp2(v))));
    if (Number(exif, 0x8827, v) && v > 0) Add(out, G::Camera, L"ISO", Fmt(L"%.0f", v));
    if (Number(exif, 0x9204, v) && std::abs(v) < 100)
        Add(out, G::Camera, L"Bias", std::abs(v) < 0.005 ? std::wstring(L"0 EV") : (v > 0 ? L"+" : L"") + Short(v, 2) + L" EV");
    double focal = 0, eq = 0;
    if (Number(exif, 0x920A, focal) && focal > 0) {
        std::wstring f = Short(focal) + L" mm";
        if (Number(exif, 0xA405, eq) && eq > 0 && std::abs(eq - focal) >= 0.5) f += L" (35 mm: " + Fmt(L"%.0f", eq) + L" mm)";
        Add(out, G::Camera, L"Focal", f);
    }
    if (Number(exif, 0x9209, v)) {  // fired (bit 0), the mode (bits 3-4: on, off, auto), none (bit 5), red-eye (bit 6)
        const uint32_t f = uint32_t(v), how = f >> 3 & 3;
        std::wstring flash = f & 0x20 ? L"no flash function"
                             : f & 1  ? std::wstring(how == 3 ? L"auto, " : how == 1 ? L"on, " : L"") + L"fired"
                                      : std::wstring(how == 3 ? L"auto, " : how == 2 ? L"off, " : L"") + L"did not fire";
        if (f & 0x40 && !(f & 0x20)) flash += L", red-eye reduction";
        Add(out, G::Camera, L"Flash", flash);
    }
    static const wchar_t* const kProgram[] = {nullptr, L"manual", L"normal program", L"aperture priority", L"shutter priority",
                                              L"creative program", L"action program", L"portrait mode", L"landscape mode"};
    if (Number(exif, 0x8822, v) && v >= 1 && v <= 8) Add(out, G::Camera, L"Exposure", kProgram[int(v)]);  // XMP's Program: the software
    static const wchar_t* const kMetering[] = {nullptr, L"average", L"centre-weighted average", L"spot", L"multi-spot",
                                               L"pattern", L"partial"};
    if (Number(exif, 0x9207, v) && v >= 1 && v <= 6) Add(out, G::Camera, L"Metering", kMetering[int(v)]);
    if (Number(exif, 0xA403, v) && (v == 0 || v == 1)) Add(out, G::Camera, L"White bal", v == 0 ? L"auto" : L"manual");

    // When: the original date with its UTC offset, else the file's own date. The file's date is when a program last
    // wrote it: one other than the original (a camera writes the two alike) says it was written again since.
    const std::wstring original = Text(exif, 0x9003), written = Text(ifd0, 0x0132);
    if (!original.empty()) {
        std::wstring taken = DateText(original);
        Join(taken, Text(exif, 0x9011), L" ");
        Add(out, G::Image, L"Taken", taken);
        if (!written.empty() && written != original) {
            std::wstring modified = DateText(written);
            Join(modified, Text(exif, 0x9010), L" ");
            Add(out, G::Image, L"Modified", modified);
        }
    } else {
        Add(out, G::Image, L"Date", DateText(written));
    }

    // Where: latitude and longitude in degrees (from degrees, minutes, seconds), and the altitude; a click on it shows
    // the place on Google Maps (the Maps URLs form, signed degrees).
    double d[3] = {}, e[3] = {};
    const Entry* lat = Find(gps, 0x0002);
    const Entry* lon = Find(gps, 0x0004);
    if (lat && lon && lat->count >= 3 && lon->count >= 3 && Number(gps.t, lat, 0, d[0]) && Number(gps.t, lat, 1, d[1]) &&
        Number(gps.t, lat, 2, d[2]) && Number(gps.t, lon, 0, e[0]) && Number(gps.t, lon, 1, e[1]) && Number(gps.t, lon, 2, e[2])) {
        const double la = d[0] + d[1] / 60 + d[2] / 3600, lo = e[0] + e[1] / 60 + e[2] / 3600;
        const bool south = Text(gps, 0x0001) == L"S", west = Text(gps, 0x0003) == L"W";
        wchar_t buf[128];
        swprintf(buf, std::size(buf), L"%.6f° %c  %.6f° %c", la, south ? L'S' : L'N', lo, west ? L'W' : L'E');
        std::wstring where = buf;
        double alt = 0;
        if (Number(gps, 0x0006, alt)) {
            double below = 0;
            Number(gps, 0x0005, below);
            Join(where, Fmt(L"%.0f", below == 1 ? -alt : alt) + L" m");
        }
        if (!(la == 0 && lo == 0) && la <= 90 && lo <= 180) {
            Add(out, G::Place, L"GPS", where);
            swprintf(buf, std::size(buf), L"https://www.google.com/maps/search/?api=1&query=%.6f%%2C%.6f", south ? -la : la, west ? -lo : lo);
            out.back().link = buf;
        }
    }

    if (Number(ifd0, 0x0112, v) && v >= 2 && v <= 8) {
        static const wchar_t* const kOrient[] = {L"mirror horizontal", L"rotate 180°", L"mirror vertical",
                                                 L"mirror horizontal, rotate 270° CW", L"rotate 90° CW",
                                                 L"mirror horizontal, rotate 90° CW", L"rotate 270° CW"};
        Add(out, G::Image, L"Orient", Fmt(L"%.0f", v) + L": " + kOrient[int(v) - 2]);
    }
    Add(out, G::Image, L"Software", Text(ifd0, 0x0131));
    // Edited: Exif 3.0's own record of it (the image editor, the editor, the RAW developer, the metadata editor).
    std::wstring edited = Text(exif, 0xA43B);
    if (const std::wstring who = Text(exif, 0xA438); !who.empty()) Join(edited, L"by " + who);
    if (const std::wstring raw = Text(exif, 0xA43A); !raw.empty()) Join(edited, L"RAW: " + raw);
    if (const std::wstring meta = Text(exif, 0xA43C); !meta.empty()) Join(edited, L"metadata: " + meta);
    Add(out, G::Image, L"Edited", edited);
    Add(out, G::Image, L"Artist", Text(ifd0, 0x013B));
    Add(out, G::Image, L"Copyright", Text(ifd0, 0x8298));
    Add(out, G::Image, L"Caption", Text(ifd0, 0x010E));
    return out;
}

// ISO BMFF boxes (a CR3): the next box in [at, end), its body and end.
struct Box {
    uint32_t type = 0;
    size_t body = 0, end = 0;
};

bool NextBox(const uint8_t* d, size_t at, size_t end, Box& b)
{
    if (at > end || end - at < 8) return false;
    uint64_t size = ReadBE32(d + at);
    size_t header = 8;
    if (size == 1) {
        if (end - at < 16) return false;
        size = uint64_t(ReadBE32(d + at + 8)) << 32 | ReadBE32(d + at + 12);
        header = 16;
    } else if (size == 0) {
        size = end - at;
    }
    if (size < header || size > end - at) return false;
    b.type = ReadBE32(d + at + 4);
    b.body = at + header;
    b.end = at + size_t(size);
    return true;
}

constexpr uint32_t Fourcc(const char (&s)[5])
{
    return uint32_t(uint8_t(s[0])) << 24 | uint32_t(uint8_t(s[1])) << 16 | uint32_t(uint8_t(s[2])) << 8 | uint8_t(s[3]);
}

// A Canon CR3's own EXIF: its moov box holds Canon's uuid box, and that CMT1 (IFD0), CMT2 (the Exif IFD), CMT3 (the
// makernote) and CMT4 (the GPS IFD), each a TIFF structure of its own.
bool Cr3Dirs(const uint8_t* d, size_t n, Dir& ifd0, Dir& exif, Dir& gps, Tiff* maker)
{
    static const uint8_t kCanon[16] = {0x85, 0xC0, 0xB6, 0x87, 0x82, 0x0F, 0x11, 0xE0, 0x81, 0x11, 0xF4, 0xCE, 0x46, 0x2B, 0x6A, 0x48};
    if (n < 16 || ReadBE32(d + 4) != Fourcc("ftyp") || ReadBE32(d + 8) != Fourcc("crx ")) return false;
    Box moov, box;
    size_t at = 0;
    for (int i = 0;; ++i, at = moov.end) {
        if (i >= 64 || !NextBox(d, at, n, moov)) return false;
        if (moov.type == Fourcc("moov")) break;
    }
    at = moov.body;
    for (int i = 0; i < 64 && NextBox(d, at, moov.end, box); ++i, at = box.end) {
        if (box.type != Fourcc("uuid") || box.end - box.body < 16 || std::memcmp(d + box.body, kCanon, 16) != 0) continue;
        bool any = false;
        Box cmt;
        for (size_t c = box.body + 16; NextBox(d, c, box.end, cmt); c = cmt.end) {
            if (maker && cmt.type == Fourcc("CMT3") && !OpenTiff(d + cmt.body, cmt.end - cmt.body, *maker)) *maker = {};
            Dir* dir = cmt.type == Fourcc("CMT1") ? &ifd0 : cmt.type == Fourcc("CMT2") ? &exif : cmt.type == Fourcc("CMT4") ? &gps : nullptr;
            if (!dir || !OpenTiff(d + cmt.body, cmt.end - cmt.body, dir->t)) continue;
            if (ReadIfd(dir->t, dir->t.U32(4), dir->e)) any = true;
        }
        return any;
    }
    return false;
}

// A camera RAW's own EXIF, as the camera wrote it: in the TIFF structure most RAWs are (NEF, ARW, CR2, DNG, PEF, ORF,
// SRW, 3FR, ...), or in a CR3's CMT boxes. False when it has no Exif IFD there (RAF, RW2): then the preview's, which
// LibRaw gives (and makes up when the preview has none). maker: a CR3's makernote (else it is in the Exif IFD).
bool RawDirs(const uint8_t* d, size_t n, Dir& ifd0, Dir& exif, Dir& gps, Tiff* maker = nullptr)
{
    Tiff t;
    if (OpenTiff(d, n, t, true)) {
        if (!ReadDirs(t, 0, ifd0, exif, gps)) return false;
    } else if (!Cr3Dirs(d, n, ifd0, exif, gps, maker)) {
        return false;
    }
    return !exif.e.empty();
}

std::vector<ExifLine> RawExif(const uint8_t* d, size_t n)
{
    Dir ifd0, exif, gps;
    return RawDirs(d, n, ifd0, exif, gps) ? Describe(ifd0, exif, gps) : std::vector<ExifLine>{};
}

// ---- EXIF written by Save where it is no block copied as it is
// An entry of a directory to be written. field: v is an entry's own value field, copied from the file it goes back to.
struct Item {
    uint16_t tag = 0, type = 0;
    uint32_t count = 0;
    std::vector<uint8_t> v;
    bool field = false;
    uint64_t many = 0;  // the count of a field item (a BigTIFF's has 8 bytes)
};

// What of a file's directories is EXIF: IFD0's tags that say something of the photo (none of those that say how the
// pixels are stored), the Exif, Interoperability and GPS IFDs, the makernote.
struct ExifParts {
    bool le = true;
    std::vector<Item> ifd0, exif, interop, gps;
    std::vector<uint8_t> maker;
    uint64_t makerAt = 0;  // where it was: most makernotes' offsets count from the start of the TIFF structure
    bool bare = false;  // a camera whose makernote is a directory with nothing before it (Canon; Sony, in its RAWs)
};

void SwapUnits(std::vector<uint8_t>& v, uint16_t type)
{
    const size_t unit = type == 5 || type == 10 ? 4 : TypeSize(type);  // a rational is two numbers
    if (unit < 2) return;
    for (size_t i = 0; i + unit <= v.size(); i += unit) std::reverse(v.begin() + ptrdiff_t(i), v.begin() + ptrdiff_t(i + unit));
}

Item TakeItem(const Tiff& t, const Entry& e, bool le)
{
    Item i{e.tag, e.type, e.count};
    i.v.assign(t.p + e.at, t.p + e.at + size_t(e.count) * TypeSize(e.type));
    if (t.le != le) SwapUnits(i.v, i.type);
    return i;
}

bool Plain(const Entry& e) { return e.type <= 12 || e.type == 129; }  // a type a classic TIFF, so an EXIF block, may hold

ExifParts PartsOf(const Dir& ifd0, const Dir& exif, const Dir& gps)
{
    ExifParts p;
    p.le = ifd0.t.le;
    // In all no more than a photo's EXIF ever is (a maker's note may be a whole RAW's data, a broken file's entries may
    // each say they are the whole file).
    size_t room = size_t(16) << 20;
    const auto take = [&](std::vector<Item>& to, const Tiff& t, const Entry& e) {
        const size_t bytes = size_t(e.count) * TypeSize(e.type);
        if (!Plain(e) || bytes > room) return;
        room -= bytes;
        to.push_back(TakeItem(t, e, p.le));
    };
    static const uint16_t kPhoto[] = {0x010E, 0x010F, 0x0110, 0x0112, 0x011A, 0x011B, 0x0128, 0x0131, 0x0132, 0x013B, 0x013C, 0x4746,
                                      0x4749, 0x8298, 0x9C9B, 0x9C9C, 0x9C9D, 0x9C9E, 0x9C9F};
    // Older RAWs have these in IFD0 (TIFF/EP): the Exif IFD's, when it does not have them.
    static const uint16_t kShot[] = {0x829A, 0x829D, 0x8822, 0x8827, 0x9003, 0x9004, 0x9201, 0x9202, 0x9203, 0x9204, 0x9205, 0x9206,
                                     0x9207, 0x9208, 0x9209, 0x920A};
    const auto in = [](const auto& list, uint16_t tag) { return std::find(std::begin(list), std::end(list), tag) != std::end(list); };
    for (const Entry& e : ifd0.e) {
        if (in(kPhoto, e.tag)) take(p.ifd0, ifd0.t, e);
        else if (in(kShot, e.tag) && !Find(exif, e.tag)) take(p.exif, ifd0.t, e);
    }
    const std::wstring make = Text(ifd0, 0x010F);
    p.bare = _wcsnicmp(make.c_str(), L"Canon", 5) == 0 || _wcsnicmp(make.c_str(), L"SONY", 4) == 0;
    for (const Entry& e : exif.e) {
        if (e.tag == 0x927C) {
            const size_t bytes = size_t(e.count) * TypeSize(e.type);
            if (exif.t.le != p.le || bytes > room) continue;
            room -= bytes;
            p.maker.assign(exif.t.p + e.at, exif.t.p + e.at + bytes);
            p.makerAt = e.at;
        } else if (e.tag == 0xA005) {
            double v = 0;
            Dir interop;
            interop.t = exif.t;
            if (Number(exif, 0xA005, v) && v > 0 && ReadIfd(exif.t, uint64_t(v), interop.e))
                for (const Entry& x : interop.e) take(p.interop, interop.t, x);
        } else if (e.tag != 0xEA1C && e.tag != 0xEA1D) {  // (those: padding, and where a makernote was once)
            take(p.exif, exif.t, e);
        }
    }
    for (const Entry& e : gps.e) take(p.gps, gps.t, e);
    return p;
}

// The directory in a makernote whose offsets count from the start of the TIFF structure, as Canon, Sony and Panasonic
// write them: where it starts. -1: the offsets count from the makernote itself, which may go anywhere. -2: neither is
// known, so that moved it would point at the wrong bytes: it is left out.
int MakerDirectory(const std::vector<uint8_t>& m, bool bare)
{
    const auto starts = [&](const char* s, size_t n) { return m.size() > n && !std::memcmp(m.data(), s, n); };
    if (starts("Nikon\0\2", 7) || starts("FUJIFILM", 8) || starts("OLYMPUS\0", 8) || starts("OM SYSTEM\0", 10) ||
        starts("PENTAX \0", 8) || starts("Apple iOS\0", 10))
        return -1;
    if (starts("SONY DSC \0\0\0", 12) || starts("SONY CAM \0\0\0", 12) || starts("Panasonic\0\0\0", 12)) return 12;
    return bare ? 0 : -2;
}

// The makernote m, which was at `was`, made right at `now`: its directory's offsets into itself moved along. False
// when its directory is not as expected.
bool MoveMaker(std::vector<uint8_t>& m, int dir, uint64_t was, uint64_t now, bool le)
{
    if (dir < 0) return dir == -1;
    if (now + m.size() > UINT32_MAX) return false;
    const auto u16 = [&](size_t o) { return le ? ReadLE16(m.data() + o) : ReadBE16(m.data() + o); };
    const auto u32 = [&](size_t o) { return le ? ReadLE32(m.data() + o) : ReadBE32(m.data() + o); };
    const auto put = [&](size_t o, uint32_t v) {
        for (int i = 0; i < 4; ++i) m[o + size_t(le ? i : 3 - i)] = uint8_t(v >> (8 * i));
    };
    const size_t at = size_t(dir);
    if (at + 2 > m.size()) return false;
    const size_t count = u16(at);
    if (!count || count > 1000 || at + 2 + count * 12 > m.size()) return false;
    // Canon's may end with a TIFF header whose offset says where the camera wrote it (0 in some CR3s): its offsets
    // count from there, also when a program has moved it since without a word to them.
    const size_t end = m.size() - 8;
    const bool foot = dir == 0 && m.size() > 8 && (!std::memcmp(m.data() + end, "II*\0", 4) || !std::memcmp(m.data() + end, "MM\0*", 4));
    if (foot && u32(end + 4)) was = u32(end + 4);
    size_t inside = 0, outside = 0;
    std::vector<size_t> move;
    for (size_t i = 0; i < count; ++i) {
        const size_t e = at + 2 + i * 12, size = TypeSize(u16(e + 2));
        const uint64_t bytes = uint64_t(u32(e + 4)) * size, o = u32(e + 8);
        if (!size || bytes <= 4) continue;
        if (o >= was && o + bytes <= was + m.size()) {
            ++inside;
            move.push_back(e + 8);
        } else {
            ++outside;  // (a preview elsewhere in the file: gone with it, as from any copy of the EXIF)
        }
    }
    if (outside > inside) return false;
    for (size_t o : move) put(o, uint32_t(u32(o) - was + now));
    if (foot) put(end + 4, uint32_t(now));
    return true;
}

// Directories written one after the other, each with its values behind it, from offset base of the file on.
struct IfdWriter {
    bool le = true, big = false;
    uint64_t base = 0;
    std::vector<uint8_t> b;

    void Put(size_t o, uint64_t v, int bytes)
    {
        for (int i = 0; i < bytes; ++i) b[o + size_t(le ? i : bytes - 1 - i)] = uint8_t(v >> (8 * i));
    }
    // The directory of items (values in byte order itemsLe) and where it starts; at: where each item's value field is
    // in b. The makernote among them (maker: its MakerDirectory) is made right for its new place.
    uint64_t Add(std::vector<Item>& items, bool itemsLe, uint64_t next, std::vector<std::pair<uint16_t, size_t>>& at, int maker = -1, uint64_t makerAt = 0)
    {
        std::stable_sort(items.begin(), items.end(), [](const Item& x, const Item& y) { return x.tag < y.tag; });
        if (b.size() & 1) b.push_back(0);
        const size_t head = big ? 8 : 2, each = big ? 20 : 12, field = big ? 8 : 4, start = b.size();
        b.resize(start + head + items.size() * each + field);
        Put(start, items.size(), int(head));
        for (size_t i = 0; i < items.size(); ++i) {
            Item& x = items[i];
            const size_t e = start + head + i * each, value = e + each - field;
            Put(e, x.tag, 2);
            Put(e + 2, x.type, 2);
            Put(e + 4, x.field ? x.many : x.count, big ? 8 : 4);
            at.push_back({x.tag, value});
            if (!x.field && itemsLe != le) SwapUnits(x.v, x.type);
            if (x.v.size() <= field) {
                std::copy(x.v.begin(), x.v.end(), b.begin() + ptrdiff_t(value));
                continue;
            }
            if (b.size() & 1) b.push_back(0);
            const uint64_t to = base + b.size();
            if (x.tag == 0x927C) MoveMaker(x.v, maker, makerAt, to, le);  // (WriteParts has seen that it can)
            Put(value, to, int(field));
            b.insert(b.end(), x.v.begin(), x.v.end());
        }
        Put(start + head + items.size() * each, next, int(field));
        return base + start;
    }
};

// IFD0 (more: entries it has beside the photo's) with the Exif, Interoperability and GPS IFDs behind it; where it is.
uint64_t WriteParts(IfdWriter& w, ExifParts& p, std::vector<Item> more, uint64_t next)
{
    const auto pointer = [&](uint16_t tag) { return w.big ? Item{tag, 18, 1, std::vector<uint8_t>(8)} : Item{tag, 4, 1, std::vector<uint8_t>(4)}; };
    // A makernote that cannot be moved, or that a program reading it in the other byte order would misread: left out.
    int maker = MakerDirectory(p.maker, p.bare);
    if (!p.maker.empty() && maker != -2 && (maker == -1 || (w.le == p.le && w.base < UINT32_MAX / 2))) {
        std::vector<uint8_t> probe = p.maker;
        if (MoveMaker(probe, maker, p.makerAt, p.makerAt, p.le)) p.exif.push_back({0x927C, 7, uint32_t(p.maker.size()), p.maker});
    }
    if (!p.interop.empty()) p.exif.push_back(pointer(0xA005));
    std::vector<Item> ifd0 = std::move(more);  // (in the file's byte order already: written as they are)
    for (Item& i : p.ifd0) {
        if (w.le != p.le) SwapUnits(i.v, i.type);
        ifd0.push_back(std::move(i));
    }
    if (!p.exif.empty()) ifd0.push_back(pointer(0x8769));
    if (!p.gps.empty()) ifd0.push_back(pointer(0x8825));
    std::vector<std::pair<uint16_t, size_t>> at, inExif, rest;
    const auto point = [&](const std::vector<std::pair<uint16_t, size_t>>& in, uint16_t tag, uint64_t to) {
        for (const auto& [t, o] : in)
            if (t == tag) w.Put(o, to, w.big ? 8 : 4);
    };
    const uint64_t first = w.Add(ifd0, w.le, next, at);
    if (!p.exif.empty()) point(at, 0x8769, w.Add(p.exif, p.le, 0, inExif, maker, p.makerAt));
    if (!p.interop.empty()) point(inExif, 0xA005, w.Add(p.interop, p.le, 0, rest));
    if (!p.gps.empty()) point(at, 0x8825, w.Add(p.gps, p.le, 0, rest));
    return first;
}

// An EXIF block of p's own byte order.
void BlockOf(ExifParts& p, Buffer& out)
{
    IfdWriter w;
    w.le = p.le;
    w.b.resize(8);
    w.b[0] = w.b[1] = p.le ? 'I' : 'M';
    w.Put(2, 42, 2);
    w.Put(4, WriteParts(w, p, {}, 0), 4);
    out.Resize(w.b.size());
    std::memcpy(out.data(), w.b.data(), w.b.size());
}

void SetShort(std::vector<Item>& items, uint16_t tag, uint16_t v, bool le)
{
    std::erase_if(items, [&](const Item& i) { return i.tag == tag; });
    items.push_back({tag, 3, 1, le ? std::vector<uint8_t>{uint8_t(v), uint8_t(v >> 8)} : std::vector<uint8_t>{uint8_t(v >> 8), uint8_t(v)}});
}

// A developed RAW is sRGB, whatever the camera was set to write its JPEGs in; its rating is the XMP's to say.
void AsDeveloped(ExifParts& p)
{
    SetShort(p.exif, 0xA001, 1, p.le);
    p.interop.clear();
    std::erase_if(p.ifd0, [](const Item& i) {
        return i.tag == 0x4746 || i.tag == 0x4749 || (i.tag == 0x0131 && i.v.size() > 5 && !std::memcmp(i.v.data(), "dcraw", 5));
    });
}

}  // namespace

bool RawOwnExif(const uint8_t* data, size_t size, Buffer& exif)
{
    Dir ifd0, exifDir, gps;
    Tiff maker;
    if (!RawDirs(data, size, ifd0, exifDir, gps, &maker)) return false;
    ExifParts p = PartsOf(ifd0, exifDir, gps);
    if (maker.n > 8 && maker.le == p.le && maker.U32(4) == 8) {  // a CR3's: the directory after the header of its own structure
        p.maker.assign(maker.p + 8, maker.p + maker.n);
        p.makerAt = 8;
    }
    AsDeveloped(p);
    BlockOf(p, exif);
    return true;
}

void RawDevelopedExif(Buffer& exif)
{
    Tiff t;
    Dir ifd0, exifDir, gps;
    if (exif.empty() || !OpenTiff(exif.data(), exif.size(), t) || !ReadDirs(t, 0, ifd0, exifDir, gps)) return;
    ExifParts p = PartsOf(ifd0, exifDir, gps);
    AsDeveloped(p);
    Buffer out;
    BlockOf(p, out);
    exif = std::move(out);
}

bool TiffOwnExif(const uint8_t* data, size_t size, uint32_t directory, Buffer& exif)
{
    Tiff t;
    Dir ifd0, exifDir, gps;
    if (!OpenTiff(data, size, t) || !ReadDirs(t, directory, ifd0, exifDir, gps)) return false;
    // A photo's or a scanner's: a TIFF of another program's has its own words in these tags (ImageJ's, OME's).
    if (exifDir.e.empty() && gps.e.empty() && !Find(ifd0, 0x010F) && !Find(ifd0, 0x0110)) return false;
    ExifParts p = PartsOf(ifd0, exifDir, gps);
    BlockOf(p, exif);
    return true;
}

bool FitExif(Buffer& exif, size_t most)
{
    if (exif.size() <= most) return true;
    Tiff t;
    Dir ifd0, exifDir, gps;
    if (!OpenTiff(exif.data(), exif.size(), t) || !ReadDirs(t, 0, ifd0, exifDir, gps)) return false;
    // Written again it loses the thumbnail and the padding; then the makernote goes, then the longest value, and the next.
    std::vector<uint16_t> without;
    for (int drop = 0; drop < 16; ++drop) {
        ExifParts p = PartsOf(ifd0, exifDir, gps);
        if (drop) p.maker.clear();
        size_t longest = 0;
        uint16_t tag = 0;
        for (std::vector<Item>* items : {&p.ifd0, &p.exif}) {
            std::erase_if(*items, [&](const Item& i) { return std::find(without.begin(), without.end(), i.tag) != without.end(); });
            for (const Item& i : *items)
                if (i.v.size() > longest) {
                    longest = i.v.size();
                    tag = i.tag;
                }
        }
        Buffer out;
        BlockOf(p, out);
        if (out.size() <= most) {
            exif = std::move(out);
            return true;
        }
        if (drop) without.push_back(tag);
    }
    return false;
}

bool AddTiffExif(const std::wstring& path, const Buffer& exif, std::string& err)
{
    Tiff t;
    Dir ifd0, exifDir, gps;
    if (!OpenTiff(exif.data(), exif.size(), t) || !ReadDirs(t, 0, ifd0, exifDir, gps)) return true;  // (none that can be read)
    ExifParts p = PartsOf(ifd0, exifDir, gps);
    std::erase_if(p.ifd0, [](const Item& i) { return i.tag == 0x0112; });  // the file has its own, or needs none
    struct File {
        HANDLE h;
        ~File() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
        bool At(uint64_t o, void* data, DWORD n, bool write) const
        {
            LARGE_INTEGER to;
            to.QuadPart = LONGLONG(o);
            DWORD done = 0;
            return SetFilePointerEx(h, to, nullptr, FILE_BEGIN) && (write ? WriteFile(h, data, n, &done, nullptr) : ReadFile(h, data, n, &done, nullptr)) && done == n;
        }
    } f{CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    const auto fail = [&] {
        err = "TIFF: its EXIF could not be written";
        return false;
    };
    LARGE_INTEGER size{};
    uint8_t head[16] = {};
    Tiff file;
    if (f.h == INVALID_HANDLE_VALUE || !GetFileSizeEx(f.h, &size) || !f.At(0, head, 16, false) || !OpenTiff(head, sizeof(head), file)) return fail();
    // Its one directory, as libtiff has just written it: written again behind everything, with the photo's tags.
    const size_t many = file.big ? 8 : 2, each = file.big ? 20 : 12, field = file.big ? 8 : 4;
    const uint64_t was = file.First();
    uint8_t c[8] = {};
    if (!f.At(was, c, DWORD(many), false)) return fail();
    Tiff ct{c, sizeof(c), file.le};
    const uint64_t count = file.big ? ct.U64(0) : ct.U16(0);
    if (!count || count > 1000) return fail();
    std::vector<uint8_t> dir(size_t(count) * each + field);
    if (!f.At(was + many, dir.data(), DWORD(dir.size()), false)) return fail();
    Tiff dt{dir.data(), dir.size(), file.le};
    std::vector<Item> has;
    for (size_t i = 0; i < count; ++i) {
        const size_t e = i * each;
        Item x{dt.U16(e), dt.U16(e + 2)};
        x.many = file.big ? dt.U64(e + 4) : dt.U32(e + 4);
        x.v.assign(dir.begin() + ptrdiff_t(e + each - field), dir.begin() + ptrdiff_t(e + each));
        x.field = true;
        std::erase_if(p.ifd0, [&](const Item& mine) { return mine.tag == x.tag; });
        has.push_back(std::move(x));
    }
    const uint64_t next = file.big ? dt.U64(size_t(count) * each) : dt.U32(size_t(count) * each);
    IfdWriter w;
    w.le = file.le;
    w.big = file.big;
    w.base = uint64_t(size.QuadPart) + (size.QuadPart & 1);
    const uint64_t first = WriteParts(w, p, std::move(has), next);
    if (!file.big && w.base + w.b.size() > UINT32_MAX) return true;  // (no room behind 4 GB: without it)
    uint8_t zero = 0;
    if ((size.QuadPart & 1) && !f.At(uint64_t(size.QuadPart), &zero, 1, true)) return fail();
    if (!f.At(w.base, w.b.data(), DWORD(w.b.size()), true)) return fail();
    IfdWriter header;
    header.le = file.le;
    header.b.resize(field);
    header.Put(0, first, int(field));
    return f.At(file.big ? 8 : 4, header.b.data(), DWORD(field), true) || fail();
}

Image::ExifSpace ExifColorSpace(const uint8_t* tiff, size_t n)
{
    using S = Image::ExifSpace;
    Tiff t;
    Dir ifd0, exif, gps;
    double v = 0;
    if (!OpenTiff(tiff, n, t) || !ReadDirs(t, 0, ifd0, exif, gps) || !Number(exif, 0xA001, v)) return S::None;
    if (v == 1) return S::Srgb;
    if (v == 2) return S::AdobeRgb;  // not the standard's value, but some cameras' Adobe RGB
    if (v != 0xFFFF) return S::None;
    // Uncalibrated: DCF's interoperability index says which file it is ("R98" the basic sRGB one, "R03" Adobe RGB).
    Dir interop;
    interop.t = t;
    if (Number(exif, 0xA005, v) && ReadIfd(t, uint64_t(v), interop.e) && Text(interop, 0x0001) == L"R03") return S::AdobeRgb;
    return S::None;
}

// ---- Where the camera focused
namespace {

// What a file records of it, of the picture as it is stored (before the orientation tag turns it): x right and y down.
struct AfRecord {
    struct Area {
        double x, y, w, h;  // the centre and the size (0: not recorded), in the frame's units
        bool sharp;
    };
    double w = 0, h = 0;  // the frame
    double shape = 0;     // width over height of the picture, where the frame has another (0: the frame's)
    std::vector<Area> areas;
};

enum class Maker { None, Canon, Nikon, Sony, Fujifilm, Panasonic, Olympus, Apple };

// The makernote's directory, and the structure its offsets count in: the EXIF's, or one of its own. cr3: a CR3's, in a
// box of its own.
Maker OpenMaker(const Dir& ifd0, const Dir& exif, const Tiff& cr3, Dir& m)
{
    if (cr3.p) {
        m.t = cr3;
        return ReadIfd(m.t, m.t.First(), m.e) ? Maker::Canon : Maker::None;
    }
    const Entry* e = Find(exif, 0x927C);
    if (!e || e->count < 18) return Maker::None;
    const uint8_t* p = exif.t.p + e->at;
    const size_t rest = exif.t.n - e->at;
    const auto starts = [&](const char* s, size_t n) { return !std::memcmp(p, s, n); };
    const auto own = [&](bool le, uint64_t dir, Maker maker) {
        m.t = {};
        m.t.p = p;
        m.t.n = rest;
        m.t.le = le;
        return ReadIfd(m.t, dir, m.e) ? maker : Maker::None;
    };
    const auto shared = [&](size_t head, Maker maker) {
        m.t = exif.t;
        m.t.big = false;
        return ReadIfd(m.t, e->at + head, m.e) ? maker : Maker::None;
    };
    if (starts("Nikon\0\2", 7)) return OpenTiff(p + 10, rest - 10, m.t) && ReadIfd(m.t, m.t.First(), m.e) ? Maker::Nikon : Maker::None;
    if (starts("FUJIFILM", 8)) return own(true, ReadLE32(p + 8), Maker::Fujifilm);
    if (starts("OLYMPUS\0", 8)) return own(p[8] == 'I', 12, Maker::Olympus);
    if (starts("OM SYSTEM\0", 10)) return own(p[12] == 'I', 16, Maker::Olympus);
    if (starts("Panasonic\0\0\0", 12)) return shared(12, Maker::Panasonic);
    if (starts("Apple iOS\0", 10)) return own(p[12] == 'I', 14, Maker::Apple);
    if (starts("SONY DSC \0\0\0", 12) || starts("SONY CAM \0\0\0", 12)) return shared(12, Maker::Sony);
    const std::wstring make = Text(ifd0, 0x010F);
    if (make.rfind(L"Canon", 0) == 0) return shared(0, Maker::Canon);
    if (make.rfind(L"SONY", 0) == 0) return shared(0, Maker::Sony);
    return Maker::None;
}

// Canon's AFInfo2 (0x0026, in some models 0x003C) and the AFInfo before it (0x0012): 16-bit numbers one after another,
// the count of points, the picture's size, the frame (in a compact camera not of the picture's shape: 100 x 100, 1536 x 230),
// then a list a field (their sizes, of AFInfo one size for all; x; y; a bit a point for those in focus, and an EOS's for
// those chosen). A point's place is its centre from the frame's: y up in an EOS, down in the others.
void CanonFocus(const Dir& m, bool eos, AfRecord& f)
{
    for (const uint16_t tag : {uint16_t(0x0026), uint16_t(0x003C), uint16_t(0x0012)}) {
        const Entry* e = Find(m, tag);
        if (!e) continue;
        const size_t count = size_t(e->count) * TypeSize(e->type) / 2;
        const auto at = [&](size_t i) { return m.t.U16(e->at + i * 2); };
        const bool old = tag == 0x0012;
        if (count < 12) continue;
        if (!old && at(1) == 0) return;  // focused by hand
        const size_t n = at(old ? 0 : 2), words = (n + 15) / 16, sizes = 8, xs = old ? 8 : sizes + 2 * n, ys = xs + n, sharp = ys + n;
        if (!n || n > 5000 || sharp + words > count) continue;
        const double pw = at(old ? 2 : 4), ph = at(old ? 3 : 5);
        if (!(pw > 0 && ph > 0)) continue;
        f.shape = pw / ph;
        f.w = at(old ? 4 : 6);
        f.h = at(old ? 5 : 7);
        if (f.w < 100 || f.h < 100) f.w = pw, f.h = ph;  // (an EOS 5D's AF frame is none)
        const size_t chosen = sharp + words;
        for (int pass = 0; pass < (eos && chosen + words <= count ? 2 : 1) && f.areas.empty(); ++pass)
            for (size_t i = 0; i < n; ++i) {
                if (!(at((pass ? chosen : sharp) + i / 16) >> (i % 16) & 1)) continue;
                const double w = at(old ? 6 : sizes + i), h = at(old ? 7 : sizes + n + i);
                const double x = int16_t(at(xs + i)), y = int16_t(at(ys + i));
                if (w > 0 && h > 0) f.areas.push_back({f.w / 2 + x, f.h / 2 + (eos ? -y : y), w, h, pass == 0});
            }
        if (!f.areas.empty()) return;
    }
}

// Nikon's AFInfo2 (0x00B7), by its version: the frame, the area's centre and its size, 16 bits each. They are of contrast
// detection (live view) in the DSLRs, whose viewfinder's points are only numbers; a Z says whether it gives them.
void NikonFocus(const Dir& m, AfRecord& f)
{
    const Entry* e = Find(m, 0x00B7);
    if (!e || TypeSize(e->type) != 1 || e->count < 30) return;
    if (Text(m, 0x0007).rfind(L"M", 0) == 0) return;  // (MANUAL, MF: by hand)
    const uint8_t* b = m.t.p + e->at;
    int version = 0;
    for (int i = 0; i < 4; ++i) {
        if (b[i] < '0' || b[i] > '9') return;
        version = version * 10 + (b[i] - '0');
    }
    size_t at = 0, sharp = 0;  // where the six numbers are, and the byte that says it is in focus (0: none)
    bool given = false;
    if (version == 100) at = 16, sharp = 28, given = b[4] != 0;
    else if (version == 101) at = 70, sharp = 82, given = b[4] != 0;
    else if (version >= 300 && version < 400) at = 42, given = b[7] == 1;
    else if (version >= 400 && version < 500) at = 62, sharp = 74, given = b[7] == 1;
    if (!given || e->count < std::max(at + 12, sharp + 1)) return;
    const auto value = [&](size_t i) { return double(m.t.U16(e->at + at + i * 2)); };
    f.w = value(0);
    f.h = value(1);
    if (value(2) > 0 && value(3) > 0) f.areas.push_back({value(2), value(3), value(4), value(5), !sharp || b[sharp] != 0});
}

// Sony: the frame and the spot in it (FocusLocation, 0x2027), and the size of the frame drawn round it (0x2037, when its
// third number is not 0).
void SonyFocus(const Dir& m, AfRecord& f)
{
    const Entry* e = Find(m, 0x2027);
    double mode = -1;
    if (!e || size_t(e->count) * TypeSize(e->type) < 8 || (Number(m, 0x201B, mode) && mode == 0)) return;  // (0: by hand)
    const auto value = [&](const Entry* of, size_t i) { return double(m.t.U16(of->at + i * 2)); };
    f.w = value(e, 0);
    f.h = value(e, 1);
    const Entry* s = Find(m, 0x2037);
    const bool sized = s && size_t(s->count) * TypeSize(s->type) >= 6 && value(s, 2) != 0;
    if (value(e, 2) > 0 && value(e, 3) > 0) f.areas.push_back({value(e, 2), value(e, 3), sized ? value(s, 0) : 0, sized ? value(s, 1) : 0, true});
}

// Olympus and OM System: in the camera settings (0x2020), an OM's target (0x030A: the frame, then the area's corner and size),
// else the areas it looked at (0x0304: each two corners, a byte a number) and the point it found (0x0305: two corners, or the
// centre twice, as parts): a subject it followed is elsewhere than its one area. Those parts are of the sensor's 4:3, whatever
// shape the picture was taken in.
void OlympusFocus(const Dir& m, AfRecord& f)
{
    const Entry* c = Find(m, 0x2020);
    Dir s;
    s.t = m.t;
    double v = 0;
    if (!c || !ReadIfd(s.t, c->type == 4 || c->type == 13 ? m.t.U32(c->at) : c->at, s.e)) return;
    if (Number(s, 0x0301, v) && v == 10) return;  // by hand
    if (const Entry* t = Find(s, 0x030A); t && size_t(t->count) * TypeSize(t->type) >= 12) {
        const auto value = [&](size_t i) { return double(s.t.U16(t->at + i * 2)); };
        if (value(0) > 0 && value(1) > 0 && value(4) > 0 && value(5) > 0) {
            f.w = value(0);
            f.h = value(1);
            f.areas.push_back({value(2) + value(4) / 2, value(3) + value(5) / 2, value(4), value(5), true});
            return;
        }
    }
    f.w = 4;
    f.h = 3;
    if (const Entry* areas = Find(s, 0x0304); areas && areas->type == 4)
        for (uint32_t i = 0; i < std::min(areas->count, 64u); ++i) {
            const uint32_t a = s.t.U32(areas->at + size_t(i) * 4);
            const double x0 = a >> 24, y0 = a >> 16 & 255, x1 = a >> 8 & 255, y1 = a & 255;
            if (x1 > x0 && y1 > y0) f.areas.push_back({(x0 + x1) / 510 * f.w, (y0 + y1) / 510 * f.h, (x1 - x0) / 255 * f.w, (y1 - y0) / 255 * f.h, true});
        }
    double p[4];
    const Entry* point = Find(s, 0x0305);
    if (f.areas.size() > 1 || !Number(s.t, point, 1, p[0]) || !Number(s.t, point, 2, p[1]) || !Number(s.t, point, 3, p[2]) || !Number(s.t, point, 4, p[3]) ||
        !(p[0] > 0 && p[1] > 0))
        return;
    if (f.areas.empty()) f.areas.push_back({0, 0, std::abs(p[2] - p[0]) * f.w, std::abs(p[3] - p[1]) * f.h, true});
    f.areas[0].x = (p[0] + p[2]) / 2 * f.w;
    f.areas[0].y = (p[1] + p[3]) / 2 * f.h;
}

std::shared_ptr<const FocusPoints> FocusOf(const Dir& ifd0, const Dir& exif, const Tiff& cr3)
{
    AfRecord f;
    // The picture's size as EXIF has it: the frame of what is recorded in its pixels or as parts of it. Cameras store it lying
    // down, with a tag that turns it; one that stands has been turned since, and the spot was not.
    double pw = 0, ph = 0, v = 0;
    if (!Number(exif, 0xA002, pw) || !Number(exif, 0xA003, ph) || pw < ph) pw = ph = 0;
    const auto picture = [&] { f.w = pw; f.h = ph; };
    Dir m;
    switch (OpenMaker(ifd0, exif, cr3, m)) {
    case Maker::Canon: CanonFocus(m, Text(ifd0, 0x0110).find(L"EOS") != std::wstring::npos, f); break;
    case Maker::Nikon: NikonFocus(m, f); break;
    case Maker::Sony: SonyFocus(m, f); break;
    case Maker::Fujifilm: {  // the pixel (0x1023); by hand: 0x1021 is 1
        double x = 0, y = 0;
        const Entry* e = Find(m, 0x1023);
        picture();
        if (!(Number(m, 0x1021, v) && v == 1) && Number(m.t, e, 0, x) && Number(m.t, e, 1, y) && x > 0 && y > 0) f.areas.push_back({x, y, 0, 0, true});
        break;
    }
    case Maker::Panasonic: {  // the centre (0x004D) and the size (0x00DE) as parts of the picture, far over 1 where there is none
        double x = 0, y = 0, w = 0, h = 0;
        const Entry* e = Find(m, 0x004D);
        const Entry* s = Find(m, 0x00DE);
        picture();
        if (Number(m, 0x0007, v) && v == 2) break;  // by hand
        if (!Number(m.t, e, 0, x) || !Number(m.t, e, 1, y) || !(x > 0 && y > 0 && x < 1 && y < 1)) break;
        if (!Number(m.t, s, 0, w) || !Number(m.t, s, 1, h) || w > 1 || h > 1) w = h = 0;
        f.areas.push_back({x * pw, y * ph, w * pw, h * ph, true});
        break;
    }
    case Maker::Olympus: OlympusFocus(m, f); break;
    case Maker::Apple: case Maker::None: break;
    }
    // EXIF's own: the subject's area (a point, a circle or a rectangle, by how many numbers it has) or its place.
    if (f.areas.empty()) {
        const Entry* e = Find(exif, 0x9214);
        if (!e || e->count < 2 || e->count > 4) e = Find(exif, 0xA214);
        double a[4] = {};
        uint32_t n = 0;
        while (n < 4 && Number(exif.t, e, n, a[n])) ++n;
        picture();
        f.shape = 0;
        if (n >= 2 && a[0] > 0 && a[1] > 0) f.areas.push_back({a[0], a[1], n >= 3 ? a[2] : 0, n == 4 ? a[3] : n == 3 ? a[2] : 0, true});
    }
    if (f.areas.empty() || !(f.w > 0 && f.h > 0)) return nullptr;
    // As the picture is shown: turned by its orientation tag.
    int o = Number(ifd0, 0x0112, v) && v >= 1 && v <= 8 ? int(v) : 1;
    auto out = std::make_shared<FocusPoints>();
    const double shape = f.shape > 0 ? f.shape : f.w / f.h;
    out->aspect = float(OrientationSwaps(o) ? 1 / shape : shape);
    for (const AfRecord::Area& a : f.areas) {
        double x = a.x / f.w, y = a.y / f.h, w = a.w / f.w, h = a.h / f.h;
        if (!(x >= 0 && y >= 0 && x <= 1 && y <= 1 && w <= 1 && h <= 1)) continue;  // not of this picture
        if (o == 2 || o == 3) x = 1 - x;
        if (o == 3 || o == 4) y = 1 - y;
        if (OrientationSwaps(o)) {  // the axes trade places (5); then across (6), both (7), down (8)
            std::swap(x, y);
            std::swap(w, h);
            if (o == 6 || o == 7) x = 1 - x;
            if (o == 7 || o == 8) y = 1 - y;
        }
        out->points.push_back({float(x), float(y), float(w), float(h), a.sharp});
    }
    return out->points.empty() ? nullptr : out;
}

// The camera's picture in a RAW that keeps its EXIF there alone: Fujifilm's RAF (where its header says), Panasonic's RW2
// (IFD0's tag 0x002E).
bool PictureInRaw(const uint8_t* d, size_t n, const uint8_t*& jpeg, size_t& size)
{
    uint64_t at = 0, bytes = 0;
    if (n > 92 && !std::memcmp(d, "FUJIFILMCCD-RAW ", 16)) {
        at = ReadBE32(d + 84);
        bytes = ReadBE32(d + 88);
    } else if (n > 8 && d[0] == 'I' && d[1] == 'I' && ReadLE16(d + 2) == 0x55) {
        Tiff t;
        t.p = d;
        t.n = n;
        Dir ifd0;
        ifd0.t = t;
        if (!ReadIfd(t, t.First(), ifd0.e)) return false;
        const Entry* e = Find(ifd0, 0x002E);
        if (!e || TypeSize(e->type) != 1) return false;
        at = e->at;
        bytes = e->count;
    }
    if (bytes < 4 || at > n || bytes > n - at || d[at] != 0xFF || d[at + 1] != 0xD8) return false;
    jpeg = d + at;
    size = size_t(bytes);
    return true;
}

// Canon's ColorData (0x4001): 16-bit numbers, laid out by the camera's generation, which their count tells (as ExifTool
// lists them). Among them the balance as shot: four multipliers and the temperature after them. Checked on files of six of
// the counts (1313, 1816, 1820, 3656, 3778, 4528): the multipliers are those LibRaw develops with.
int CanonKelvin(const Dir& m)
{
    const Entry* e = Find(m, 0x4001);
    if (!e || TypeSize(e->type) != 2) return 0;
    struct Layout { uint16_t count, levels; };
    static constexpr Layout kLayouts[] = {
        {582, 25}, {653, 34}, {796, 63}, {674, 63}, {692, 63}, {702, 63}, {1227, 63}, {1250, 63}, {1251, 63}, {1337, 63}, {1338, 63}, {1346, 63},
        {1273, 63}, {1275, 63}, {1312, 63}, {1313, 63}, {1316, 63}, {1506, 63}, {1353, 63}, {1560, 63}, {1592, 63}, {1602, 63},
        {1816, 71}, {1820, 71}, {1824, 71}, {2024, 85}, {3656, 85}, {3778, 105}, {3973, 105}, {3447, 105}, {4528, 105}};
    size_t levels = 0, kelvin = 0;
    for (const Layout& l : kLayouts)
        if (l.count == e->count) kelvin = (levels = l.levels) + 4;
    const auto at = [&](size_t i) { return int(m.t.U16(e->at + i * 2)); };
    if (e->count == 5120 && (int16_t(at(0)) == -3 || int16_t(at(0)) == -4)) kelvin = (levels = 71) + (int16_t(at(0)) == -3 ? 4 : 7);
    if (!levels) return 0;
    for (size_t i = 0; i < 4; ++i)
        if (!at(levels + i)) return 0;
    return at(kelvin);
}

// The camera's own number for the light it balanced its picture for; 0: none there. Most of Sony's, Fujifilm's and
// Olympus' automatic balances leave it 0.
int MakerKelvin(Maker maker, const Dir& m)
{
    double v = 0;
    switch (maker) {
    case Maker::Canon: v = CanonKelvin(m); break;
    case Maker::Nikon:  // of the automatic balance alone (0x0005: "AUTO", "AUTO1", ...)
        if (Text(m, 0x0005).find(L"AUTO") == std::wstring::npos || !Number(m, 0x004F, v)) v = 0;
        break;
    case Maker::Sony: if (!Number(m, 0xB021, v)) v = 0; break;
    case Maker::Fujifilm: if (!Number(m, 0x1005, v)) v = 0; break;
    case Maker::Panasonic: if (!Number(m, 0x0044, v)) v = 0; break;
    case Maker::Apple: if (!Number(m, 0x002D, v)) v = 0; break;
    case Maker::Olympus: {
        const Entry* c = Find(m, 0x2020);
        Dir s;
        s.t = m.t;
        if (!c || !ReadIfd(s.t, c->type == 4 || c->type == 13 ? m.t.U32(c->at) : c->at, s.e) || !Number(s, 0x0501, v)) v = 0;
        break;
    }
    case Maker::None: break;
    }
    return v >= kAsShotMin && v <= kAsShotMax ? int(v) : 0;
}

// The EXIF directories of a picture's file, whatever holds them, given to f (with a CR3's makernote, which is in a box of
// its own): what it makes of them, or nothing. exif: the file's EXIF block as ReadSourceMeta found it.
template <class F>
auto WithDirs(const uint8_t* data, size_t size, const std::wstring& name, uint32_t page, const Buffer& exif, F f)
{
    using R = decltype(f(Dir{}, Dir{}, Tiff{}));
    const FileFormat format = DetectFormat(data, size, ExtensionOf(name));
    Tiff t, cr3;
    Dir ifd0, exifDir, gps;
    const auto block = [&](const Buffer& b) { return OpenTiff(b.data(), b.size(), t) && ReadDirs(t, 0, ifd0, exifDir, gps) ? f(ifd0, exifDir, cr3) : R{}; };
    if (format == FileFormat::RAW) {
        if (RawDirs(data, size, ifd0, exifDir, gps, &cr3)) return f(ifd0, exifDir, cr3);
        const uint8_t* jpeg = nullptr;
        size_t n = 0;
        if (!PictureInRaw(data, size, jpeg, n)) return R{};
        SourceMeta meta;
        ReadSourceMeta(jpeg, n, L"picture.jpg", meta);
        cr3 = {};
        return block(meta.exif);
    }
    if (format == FileFormat::TIFF)
        return OpenTiff(data, size, t) && ReadDirs(t, TiffPageDirectory(data, size, page), ifd0, exifDir, gps) ? f(ifd0, exifDir, cr3) : R{};
    if (Buffer own; format == FileFormat::JXL && exif.empty()) return JxlExif(data, size, own) ? block(own) : R{};
    return block(exif);
}

}  // namespace

void FitFocusPoints(uint8_t* tiff, size_t n, bool reframed, double sx, double sy)
{
    Tiff t;
    Dir ifd0, exif, gps, m;
    if (!OpenTiff(tiff, n, t) || !ReadDirs(t, 0, ifd0, exif, gps)) return;
    const auto put = [&](const Dir& d, const Entry& e, uint32_t i, uint16_t v) {
        uint8_t* p = const_cast<uint8_t*>(d.t.p) + e.at + size_t(i) * 2;  // (in tiff, which is the caller's to write)
        p[d.t.le ? 0 : 1] = uint8_t(v);
        p[d.t.le ? 1 : 0] = uint8_t(v >> 8);
    };
    // What is in the picture's pixels (16 bits each, x first): scaled, a circle's diameter as its x.
    const auto fit = [&](const Dir& d, uint16_t tag) {
        const Entry* e = Find(d, tag);
        if (!e || e->type != 3 || e->count > 4) return;
        for (uint32_t i = 0; i < e->count; ++i)
            put(d, *e, i, reframed ? uint16_t(0) : uint16_t(std::clamp(std::lround(d.t.U16(e->at + size_t(i) * 2) * (i & 1 ? sy : sx)), 0L, 65535L)));
    };
    const auto clear = [&](const Dir& d, uint16_t tag, size_t from = 0) {
        const Entry* e = Find(d, tag);
        const size_t bytes = e ? size_t(e->count) * TypeSize(e->type) : 0;
        if (bytes > from) std::memset(const_cast<uint8_t*>(d.t.p) + e->at + from, 0, bytes - from);
    };
    fit(exif, 0x9214);
    fit(exif, 0xA214);
    const Maker maker = OpenMaker(ifd0, exif, {}, m);
    if (maker == Maker::Fujifilm) fit(m, 0x1023);
    if (!reframed) return;  // (the others' have a frame of their own)
    switch (maker) {
    case Maker::Canon:
        for (const uint16_t tag : {uint16_t(0x0026), uint16_t(0x003C), uint16_t(0x0012)}) clear(m, tag);
        break;
    case Maker::Nikon: clear(m, 0x00B7, 4); break;  // (its version stays)
    case Maker::Sony: clear(m, 0x2027); break;
    case Maker::Panasonic: clear(m, 0x004D); break;
    case Maker::Olympus: {
        const Entry* c = Find(m, 0x2020);
        Dir s;
        s.t = m.t;
        if (c && ReadIfd(s.t, c->type == 4 || c->type == 13 ? m.t.U32(c->at) : c->at, s.e))
            for (const uint16_t tag : {uint16_t(0x0304), uint16_t(0x0305), uint16_t(0x030A)}) clear(s, tag);
        break;
    }
    default: break;
    }
}

std::shared_ptr<const FocusPoints> ReadFocusPoints(const uint8_t* data, size_t size, const std::wstring& name, uint32_t page, const Buffer& exif)
{
    return WithDirs(data, size, name, page, exif, FocusOf);
}

AsShotLight ReadAsShotLight(const std::wstring& path, uint32_t page)
{
    MappedFile f(path);
    if (!f.data) return {};
    if (DetectFormat(f.data, f.size, ExtensionOf(path)) == FileFormat::COMIC) {  // a picture in an archive: that one's
        ComicPage p;
        std::string err;
        return ReadComicPage(f.data, f.size, path, page, p, err) ? ReadAsShotLight(p.data, p.size, p.name, 0) : AsShotLight{};
    }
    return ReadAsShotLight(f.data, f.size, path, page);
}

AsShotLight ReadAsShotLight(const uint8_t* data, size_t size, const std::wstring& name, uint32_t page)
{
    const bool raw = DetectFormat(data, size, ExtensionOf(name)) == FileFormat::RAW;
    SourceMeta meta;
    if (!raw) ReadSourceMeta(data, size, name, meta, page);
    const int kelvin = WithDirs(data, size, name, page, meta.exif, [&](const Dir& ifd0, const Dir& exif, const Tiff& cr3) {
        Dir m;
        const Maker maker = OpenMaker(ifd0, exif, cr3, m);
        if (const int k = MakerKelvin(maker, m)) return k;
        for (uint16_t record = 7; cr3.p && record <= 9; ++record) {  // a CR3's ColorData is in its timed metadata
            const uint8_t* tiff = nullptr;
            size_t n = 0;
            if (Cr3TimedMakernote(data, size, record, tiff, n) && OpenTiff(tiff, n, m.t) && ReadIfd(m.t, m.t.First(), m.e))
                if (const int k = MakerKelvin(Maker::Canon, m)) return k;
        }
        return 0;
    });
    if (kelvin) return {kelvin, "the camera"};
    return raw ? RawAsShotLight(data, size) : AsShotLight{};
}

std::vector<ExifLine> DescribeExif(const uint8_t* tiff, size_t n, uint32_t page)
{
    Tiff t;
    Dir ifd0, exif, gps;
    if (!OpenTiff(tiff, n, t) || !ReadDirs(t, page, ifd0, exif, gps)) return {};
    return Describe(ifd0, exif, gps);
}

std::vector<ExifLine> ReadExifLines(const std::wstring& path, uint32_t page, bool& found)
{
    found = false;
    MappedFile f(path);
    if (!f.data) return {};
    if (DetectFormat(f.data, f.size, ExtensionOf(path)) == FileFormat::COMIC) {  // a picture in an archive: that one's
        ComicPage p;
        std::string err;
        return ReadComicPage(f.data, f.size, path, page, p, err) ? ReadExifLines(p.data, p.size, p.name, 0, found) : std::vector<ExifLine>();
    }
    return ReadExifLines(f.data, f.size, path, page, found);
}

std::vector<ExifLine> ReadExifLines(const uint8_t* data, size_t size, const std::wstring& name, uint32_t page, bool& found)
{
    found = false;
    const FileFormat format = DetectFormat(data, size, ExtensionOf(name));
    // A camera RAW: its own EXIF (every page: the RAW and the camera's picture in it were taken together).
    if (format == FileFormat::RAW) {
        if (std::vector<ExifLine> lines = RawExif(data, size); !lines.empty()) {
            found = true;
            return lines;
        }
    }
    SourceMeta meta;
    meta.wantExif = format != FileFormat::TIFF;  // (a TIFF file's: from its page's directory itself, below)
    ReadSourceMeta(data, size, name, meta, page);
    if (!meta.exif.empty()) {
        found = true;
        std::vector<ExifLine> lines = DescribeExif(meta.exif.data(), meta.exif.size(), 0);
        // A RAW's preview with no EXIF of its own gets one LibRaw makes up, which names dcraw as the software.
        if (format == FileFormat::RAW)
            std::erase_if(lines, [](const ExifLine& l) { return l.label == L"Software" && l.value.rfind(L"dcraw", 0) == 0; });
        return lines;
    }
    // A TIFF file is the structure itself (its tags in the page's directory).
    if (format == FileFormat::TIFF) {
        std::vector<ExifLine> lines = DescribeExif(data, size, TiffPageDirectory(data, size, page));
        found = !lines.empty();
        return lines;
    }
    const auto as = [](std::vector<ExifLine> lines, ExifLine::Group group) {
        for (ExifLine& l : lines) l.group = group;
        return lines;
    };
    // FITS: what its header says of the observation (found: it is FITS, even with none of those cards). Of a .fits.gz,
    // the headers in its first megabyte.
    if (format == FileFormat::FITS) {
        found = true;
        return as(DescribeFits(data, size, page), ExifLine::Group::Observation);
    }
    // DICOM: what its header says of the picture, never of the patient (the same for a .dcm.gz's first megabyte).
    if (format == FileFormat::DICOM) {
        found = true;
        return as(DescribeDicom(data, size, page), ExifLine::Group::Medical);
    }
    if (format == FileFormat::GZIP) {
        std::vector<uint8_t> head;
        if (GunzipPrefix(data, size, size_t(1) << 20, head)) {
            const FileFormat inner = DetectFormat(head.data(), head.size(), L"");
            if (inner == FileFormat::FITS || inner == FileFormat::DICOM) {
                found = true;
                return inner == FileFormat::FITS ? as(DescribeFits(head.data(), head.size(), page), ExifLine::Group::Observation)
                                                 : as(DescribeDicom(head.data(), head.size(), page), ExifLine::Group::Medical);
            }
        }
        return {};
    }
    return {};
}

}  // namespace deneb
