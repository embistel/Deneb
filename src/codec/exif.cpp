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

const Entry* Find(const std::vector<Entry>& ifd, uint16_t tag)
{
    for (const Entry& e : ifd)
        if (e.tag == tag) return &e;
    return nullptr;
}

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

bool Number(const Tiff& t, const std::vector<Entry>& ifd, uint16_t tag, double& v) { return Number(t, Find(ifd, tag), 0, v); }

// An ASCII, UTF-8 (Exif 3.0) or UNDEFINED value as text: up to its first NUL, spaces round it gone. UTF-8 when it is
// valid UTF-8 (as newer cameras and editors write it), else Latin-1; control characters become spaces.
std::wstring Text(const Tiff& t, const std::vector<Entry>& ifd, uint16_t tag)
{
    const Entry* e = Find(ifd, tag);
    if (!e || (e->type != 2 && e->type != 7 && e->type != 1 && e->type != 129)) return {};
    const char* s = reinterpret_cast<const char*>(t.p + e->at);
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

void Add(std::vector<ExifLine>& out, const wchar_t* label, const std::wstring& value)
{
    if (!value.empty()) out.push_back({label, value});
}

void Join(std::wstring& s, const std::wstring& part, const wchar_t* sep = L"   ")
{
    if (part.empty()) return;
    if (!s.empty()) s += sep;
    s += part;
}

std::vector<ExifLine> Describe(const Tiff& t, uint32_t page)
{
    std::vector<ExifLine> out;
    // IFD0 (or the page's own directory in a TIFF file), then the Exif and GPS directories it points to.
    std::vector<Entry> ifd0, exif, gps;
    uint64_t at = t.U32(4);
    uint32_t next = 0;
    for (uint32_t i = 0;; ++i) {
        if (!ReadIfd(t, at, ifd0, &next)) return out;
        if (i == page) break;
        if (!next || next <= at) return out;  // no such page (or a loop)
        at = next;
    }
    double v = 0;
    if (Number(t, ifd0, 0x8769, v)) ReadIfd(t, uint64_t(v), exif);
    if (Number(t, ifd0, 0x8825, v)) ReadIfd(t, uint64_t(v), gps);

    // Camera: the model, after the make unless the model already starts with it ("Canon" + "Canon EOS R5").
    const std::wstring make = Text(t, ifd0, 0x010F), model = Text(t, ifd0, 0x0110);
    std::wstring camera = model;
    if (!make.empty()) {
        const std::wstring firstWord = make.substr(0, make.find(L' '));
        if (model.empty()) camera = make;
        else if (_wcsnicmp(model.c_str(), firstWord.c_str(), firstWord.size()) != 0) camera = make + L" " + model;
    }
    Add(out, L"Camera", camera);
    std::wstring lens = Text(t, exif, 0xA434);
    if (lens.empty()) lens = Text(t, exif, 0xA433);
    Add(out, L"Lens", lens);

    // Exposure: time, aperture, ISO, focal length (and its 35 mm equivalent), bias, flash.
    std::wstring exposure;
    if (Number(t, exif, 0x829A, v)) exposure = ExposureTime(v);
    else if (Number(t, exif, 0x9201, v) && std::abs(v) < 40) exposure = ExposureTime(std::exp2(-v));  // APEX
    if (Number(t, exif, 0x829D, v) && v > 0) Join(exposure, L"f/" + Short(v));
    else if (Number(t, exif, 0x9202, v) && v >= 0 && v < 40) Join(exposure, L"f/" + Short(std::sqrt(std::exp2(v))));
    if (Number(t, exif, 0x8827, v) && v > 0) Join(exposure, L"ISO " + Fmt(L"%.0f", v));
    double focal = 0, eq = 0;
    if (Number(t, exif, 0x920A, focal) && focal > 0) {
        std::wstring f = Short(focal) + L" mm";
        if (Number(t, exif, 0xA405, eq) && eq > 0 && std::abs(eq - focal) >= 0.5) f += L" (35 mm: " + Fmt(L"%.0f", eq) + L" mm)";
        Join(exposure, f);
    }
    if (Number(t, exif, 0x9204, v) && std::abs(v) >= 0.005) Join(exposure, (v > 0 ? L"+" : L"") + Short(v, 2) + L" EV");
    if (Number(t, exif, 0x9209, v)) Join(exposure, (uint32_t(v) & 1) ? L"flash fired" : L"no flash");
    Add(out, L"Exposure", exposure);

    // How: the exposure program, the metering, the white balance.
    std::wstring mode;
    static const wchar_t* const kProgram[] = {nullptr, L"manual", L"program", L"aperture priority", L"shutter priority",
                                              L"creative program", L"action program", L"portrait mode", L"landscape mode"};
    if (Number(t, exif, 0x8822, v) && v >= 1 && v <= 8) Join(mode, kProgram[int(v)], L", ");
    static const wchar_t* const kMetering[] = {nullptr, L"average metering", L"centre-weighted metering", L"spot metering",
                                               L"multi-spot metering", L"pattern metering", L"partial metering"};
    if (Number(t, exif, 0x9207, v) && v >= 1 && v <= 6) Join(mode, kMetering[int(v)], L", ");
    if (Number(t, exif, 0xA403, v) && (v == 0 || v == 1)) Join(mode, v == 0 ? L"auto white balance" : L"manual white balance", L", ");
    Add(out, L"Mode", mode);

    // When: the original date with its UTC offset, else the file's own date. The file's date is when a program last
    // wrote it: one other than the original (a camera writes the two alike) says it was written again since.
    const std::wstring original = Text(t, exif, 0x9003), written = Text(t, ifd0, 0x0132);
    if (!original.empty()) {
        std::wstring taken = DateText(original);
        Join(taken, Text(t, exif, 0x9011), L" ");
        Add(out, L"Taken", taken);
        if (!written.empty() && written != original) {
            std::wstring modified = DateText(written);
            Join(modified, Text(t, exif, 0x9010), L" ");
            Add(out, L"Modified", modified);
        }
    } else {
        Add(out, L"Date", DateText(written));
    }

    // Where: latitude and longitude in degrees (from degrees, minutes, seconds), and the altitude.
    double d[3] = {}, e[3] = {};
    const Entry* lat = Find(gps, 0x0002);
    const Entry* lon = Find(gps, 0x0004);
    if (lat && lon && lat->count >= 3 && lon->count >= 3 && Number(t, lat, 0, d[0]) && Number(t, lat, 1, d[1]) && Number(t, lat, 2, d[2]) &&
        Number(t, lon, 0, e[0]) && Number(t, lon, 1, e[1]) && Number(t, lon, 2, e[2])) {
        const double la = d[0] + d[1] / 60 + d[2] / 3600, lo = e[0] + e[1] / 60 + e[2] / 3600;
        const std::wstring ns = Text(t, gps, 0x0001), ew = Text(t, gps, 0x0003);
        wchar_t buf[96];
        swprintf(buf, 96, L"%.6f° %c  %.6f° %c", la, ns == L"S" ? L'S' : L'N', lo, ew == L"W" ? L'W' : L'E');
        std::wstring where = buf;
        double alt = 0;
        if (Number(t, gps, 0x0006, alt)) {
            double below = 0;
            Number(t, gps, 0x0005, below);
            Join(where, Fmt(L"%.0f", below == 1 ? -alt : alt) + L" m");
        }
        if (!(la == 0 && lo == 0)) Add(out, L"GPS", where);
    }

    if (Number(t, ifd0, 0x0112, v) && v >= 2 && v <= 8) {
        static const wchar_t* const kOrient[] = {L"mirror horizontal", L"rotate 180°", L"mirror vertical",
                                                 L"mirror horizontal, rotate 270° CW", L"rotate 90° CW",
                                                 L"mirror horizontal, rotate 90° CW", L"rotate 270° CW"};
        Add(out, L"Orient", Fmt(L"%.0f", v) + L": " + kOrient[int(v) - 2]);
    }
    Add(out, L"Software", Text(t, ifd0, 0x0131));
    // Edited: Exif 3.0's own record of it (the image editor, the editor, the RAW developer, the metadata editor).
    std::wstring edited = Text(t, exif, 0xA43B);
    if (const std::wstring who = Text(t, exif, 0xA438); !who.empty()) Join(edited, L"by " + who);
    if (const std::wstring raw = Text(t, exif, 0xA43A); !raw.empty()) Join(edited, L"RAW: " + raw);
    if (const std::wstring meta = Text(t, exif, 0xA43C); !meta.empty()) Join(edited, L"metadata: " + meta);
    Add(out, L"Edited", edited);
    Add(out, L"Artist", Text(t, ifd0, 0x013B));
    Add(out, L"Copyright", Text(t, ifd0, 0x8298));
    Add(out, L"Caption", Text(t, ifd0, 0x010E));
    return out;
}

}  // namespace

std::vector<ExifLine> DescribeExif(const uint8_t* tiff, size_t n, uint32_t page)
{
    if (!tiff || n < 8) return {};
    Tiff t;
    t.p = tiff;
    t.n = n;
    if (tiff[0] == 'I' && tiff[1] == 'I' && tiff[2] == 42 && tiff[3] == 0) t.le = true;
    else if (tiff[0] == 'M' && tiff[1] == 'M' && tiff[2] == 0 && tiff[3] == 42) t.le = false;
    else return {};
    return Describe(t, page);
}

std::vector<ExifLine> ReadExifLines(const std::wstring& path, uint32_t page, bool& found)
{
    found = false;
    SourceMeta meta;
    ReadSourceMeta(path, meta, page);
    if (!meta.exif.empty()) {
        found = true;
        return DescribeExif(meta.exif.data(), meta.exif.size(), 0);
    }
    // A TIFF file is the structure itself (its tags in the page's directory); JPEG XL keeps EXIF in a box, which may
    // be Brotli-compressed (Save does not carry it, so ReadSourceMeta leaves it).
    MappedFile f(path);
    if (!f.data) return {};
    const FileFormat format = DetectFormat(f.data, f.size, ExtensionOf(path));
    if (format == FileFormat::TIFF) {
        std::vector<ExifLine> lines = DescribeExif(f.data, f.size, page);
        found = !lines.empty();
        return lines;
    }
    // FITS: what its header says of the observation (found: it is FITS, even with none of those cards). Of a .fits.gz,
    // the headers in its first megabyte.
    if (format == FileFormat::FITS) {
        found = true;
        return DescribeFits(f.data, f.size, page);
    }
    // DICOM: what its header says of the picture, never of the patient (the same for a .dcm.gz's first megabyte).
    if (format == FileFormat::DICOM) {
        found = true;
        return DescribeDicom(f.data, f.size, page);
    }
    if (format == FileFormat::GZIP) {
        std::vector<uint8_t> head;
        if (GunzipPrefix(f.data, f.size, size_t(1) << 20, head)) {
            const FileFormat inner = DetectFormat(head.data(), head.size(), L"");
            if (inner == FileFormat::FITS || inner == FileFormat::DICOM) {
                found = true;
                return inner == FileFormat::FITS ? DescribeFits(head.data(), head.size(), page) : DescribeDicom(head.data(), head.size(), page);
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
