// EXIF for the info panel (I): the tags a photo's viewer wants to see (camera, lens, exposure, when, where), read
// from the TIFF structure an EXIF block is and put into words. The file is mapped as for Save's metadata: only the
// pages its headers are on are read.
#include "codec/codec.h"
#include "util.h"

#include <windows.h>

#include <cmath>
#include <cstring>
#include <cwchar>

namespace deneb {

namespace {

struct Tiff {
    const uint8_t* p = nullptr;
    size_t n = 0;
    bool le = true;
    uint16_t U16(size_t o) const { return le ? ReadLE16(p + o) : ReadBE16(p + o); }
    uint32_t U32(size_t o) const { return le ? ReadLE32(p + o) : ReadBE32(p + o); }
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
    return magic == 42 || (raw && (magic == 0x4F52 || magic == 0x5352));
}

size_t TypeSize(uint16_t type)
{
    switch (type) {
    case 1: case 2: case 6: case 7: case 129: return 1;  // BYTE ASCII SBYTE UNDEFINED, Exif 3.0's UTF-8
    case 3: case 8: return 2;                  // SHORT SSHORT
    case 4: case 9: case 11: return 4;         // LONG SLONG FLOAT
    case 5: case 10: case 12: return 8;        // RATIONAL SRATIONAL DOUBLE
    default: return 0;
    }
}

// The entries of the directory at offset o (those whose values lie inside the block), and the offset of the next.
bool ReadIfd(const Tiff& t, uint64_t o, std::vector<Entry>& out, uint32_t* next = nullptr)
{
    out.clear();
    if (o < 8 || o + 2 > t.n) return false;
    const uint16_t count = t.U16(size_t(o));
    if (count == 0 || count > 1000 || o + 2 + uint64_t(count) * 12 > t.n) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t e = size_t(o) + 2 + size_t(i) * 12;
        Entry x;
        x.tag = t.U16(e);
        x.type = t.U16(e + 2);
        x.count = t.U32(e + 4);
        const size_t size = TypeSize(x.type);
        const uint64_t bytes = uint64_t(x.count) * size;
        if (!size || !x.count || bytes > t.n) continue;
        const uint64_t at = bytes <= 4 ? e + 8 : t.U32(e + 8);
        if (at + bytes > t.n) continue;
        x.at = size_t(at);
        out.push_back(x);
    }
    if (next) {
        const size_t after = size_t(o) + 2 + size_t(count) * 12;
        *next = after + 4 <= t.n ? t.U32(after) : 0;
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
    case 4: v = t.U32(o); return true;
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
    uint64_t at = t.U32(4);
    uint32_t next = 0;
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
bool Cr3Dirs(const uint8_t* d, size_t n, Dir& ifd0, Dir& exif, Dir& gps)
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
            Dir* dir = cmt.type == Fourcc("CMT1") ? &ifd0 : cmt.type == Fourcc("CMT2") ? &exif : cmt.type == Fourcc("CMT4") ? &gps : nullptr;
            if (!dir || !OpenTiff(d + cmt.body, cmt.end - cmt.body, dir->t)) continue;
            if (ReadIfd(dir->t, dir->t.U32(4), dir->e)) any = true;
        }
        return any;
    }
    return false;
}

// A camera RAW's own EXIF, as the camera wrote it: in the TIFF structure most RAWs are (NEF, ARW, CR2, DNG, PEF, ORF,
// SRW, 3FR, ...), or in a CR3's CMT boxes. Empty when it has no Exif IFD there (RAF, RW2): then the preview's, which
// LibRaw gives (and makes up when the preview has none).
std::vector<ExifLine> RawExif(const uint8_t* d, size_t n)
{
    Dir ifd0, exif, gps;
    Tiff t;
    if (OpenTiff(d, n, t, true)) {
        if (!ReadDirs(t, 0, ifd0, exif, gps)) return {};
    } else if (!Cr3Dirs(d, n, ifd0, exif, gps)) {
        return {};
    }
    if (exif.e.empty()) return {};
    return Describe(ifd0, exif, gps);
}

}  // namespace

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
    const FileFormat format = DetectFormat(f.data, f.size, ExtensionOf(path));
    // A camera RAW: its own EXIF (every page: the RAW and the camera's picture in it were taken together).
    if (format == FileFormat::RAW) {
        if (std::vector<ExifLine> lines = RawExif(f.data, f.size); !lines.empty()) {
            found = true;
            return lines;
        }
    }
    SourceMeta meta;
    ReadSourceMeta(f.data, f.size, path, meta, page);
    if (!meta.exif.empty()) {
        found = true;
        std::vector<ExifLine> lines = DescribeExif(meta.exif.data(), meta.exif.size(), 0);
        // A RAW's preview with no EXIF of its own gets one LibRaw makes up, which names dcraw as the software.
        if (format == FileFormat::RAW)
            std::erase_if(lines, [](const ExifLine& l) { return l.label == L"Software" && l.value.rfind(L"dcraw", 0) == 0; });
        return lines;
    }
    // A TIFF file is the structure itself (its tags in the page's directory); JPEG XL keeps EXIF in a box, which may
    // be Brotli-compressed (Save does not carry it, so ReadSourceMeta leaves it).
    if (format == FileFormat::TIFF) {
        std::vector<ExifLine> lines = DescribeExif(f.data, f.size, TiffPageDirectory(f.data, f.size, page));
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
        return as(DescribeFits(f.data, f.size, page), ExifLine::Group::Observation);
    }
    // DICOM: what its header says of the picture, never of the patient (the same for a .dcm.gz's first megabyte).
    if (format == FileFormat::DICOM) {
        found = true;
        return as(DescribeDicom(f.data, f.size, page), ExifLine::Group::Medical);
    }
    if (format == FileFormat::GZIP) {
        std::vector<uint8_t> head;
        if (GunzipPrefix(f.data, f.size, size_t(1) << 20, head)) {
            const FileFormat inner = DetectFormat(head.data(), head.size(), L"");
            if (inner == FileFormat::FITS || inner == FileFormat::DICOM) {
                found = true;
                return inner == FileFormat::FITS ? as(DescribeFits(head.data(), head.size(), page), ExifLine::Group::Observation)
                                                 : as(DescribeDicom(head.data(), head.size(), page), ExifLine::Group::Medical);
            }
        }
        return {};
    }
    Buffer exif;
    if (format == FileFormat::JXL && JxlExif(f.data, f.size, exif)) {
        found = true;
        return DescribeExif(exif.data(), exif.size(), 0);
    }
    return {};
}

}  // namespace deneb
