// SVG via lunasvg (parser, layout) and plutovg (its rasterizer), on the CPU.
//
// An SVG has no pixels of its own, so the size is picked here (DecodeSvg in codec.h): the document is drawn once,
// and zooming in the viewer magnifies those pixels.
//
// What a document can reach: its own bytes and the installed fonts, nothing else. lunasvg is built from
// ports/lunasvg, where an <image> opens no file; scripts, external style sheets and fonts by URL are things it
// never follows.
#include "codec/codec.h"

#include <lunasvg.h>

#include <windows.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace deneb {

namespace {

using Microsoft::WRL::ComPtr;

const double kBoxW = 3840, kBoxH = 2160;  // documents are drawn up to this: the pixels of a 4K screen
const double kMaxSide = 8192;             // a document larger than the box keeps its own size, up to this

// ---------------------------------------------------------------- fonts
// lunasvg finds a font by the exact family name in a list it is given. Its own scan of C:\Windows\Fonts is not
// built (50-80 ms the first time; it knows neither per-user fonts nor localized family names). Instead the families
// a document names are asked of DirectWrite, each once per process, and the files of the installed ones are handed
// over mapped: nothing is read but the tables and glyphs that get used.
struct FontBook {
    std::mutex m;
    bool asked = false;
    IDWriteFontCollection* installed = nullptr;  // null when DirectWrite cannot be had
    std::wstring fallback;                       // the family behind "" and sans-serif (empty: none could be had)
    std::unordered_set<std::string> seen;        // family names looked up so far, installed or not
    std::map<std::pair<std::wstring, uint32_t>, std::pair<const void*, size_t>> faces;  // (file, face) -> its view
};

FontBook& Book()
{
    static FontBook book;
    return book;
}

IDWriteFontCollection* Installed(FontBook& b)
{
    if (b.asked) return b.installed;
    b.asked = true;
    // dwrite.dll by hand: no import, so nothing of it loads with the viewer, the CLI or Explorer's thumbnail host
    // until a document with text is opened. The factory is kept for the life of the process.
    using Create = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
    const HMODULE dll = LoadLibraryExW(L"dwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const Create create = dll ? reinterpret_cast<Create>(GetProcAddress(dll, "DWriteCreateFactory")) : nullptr;
    IDWriteFactory* factory = nullptr;
    if (create && SUCCEEDED(create(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&factory))))
        factory->GetSystemFontCollection(&b.installed, FALSE);
    return b.installed;
}

// The file, and the face in it, of the font DirectWrite picks from a family for a weight and a style.
bool FaceOf(IDWriteFontFamily* family, bool bold, bool italic, std::wstring& path, uint32_t& index)
{
    ComPtr<IDWriteFont> font;
    ComPtr<IDWriteFontFace> face;
    ComPtr<IDWriteFontFile> file;
    ComPtr<IDWriteFontFileLoader> loader;
    ComPtr<IDWriteLocalFontFileLoader> local;
    UINT32 files = 1, keySize = 0, length = 0;
    const void* key = nullptr;
    if (FAILED(family->GetFirstMatchingFont(bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, &font)) ||
        FAILED(font->CreateFontFace(&face)) || FAILED(face->GetFiles(&files, &file)) || files != 1 ||
        FAILED(file->GetReferenceKey(&key, &keySize)) || FAILED(file->GetLoader(&loader)) || FAILED(loader.As(&local)) ||
        FAILED(local->GetFilePathLengthFromKey(key, keySize, &length)))
        return false;
    path.resize(length);
    if (FAILED(local->GetFilePathFromKey(key, keySize, path.data(), length + 1))) return false;
    index = face->GetIndex();
    return true;
}

// lunasvg opens face 0 of a file and no other. For a later face of a collection (.ttc: Gulim / Dotum, MS Gothic /
// MS PGothic, ...) the face's table directory is copied to the start of a copy-on-write view of the file, which
// makes the view read as that font alone: its tables stay where they are (their offsets count from the start of
// the file). One page becomes private; nothing is written to the file and nothing more is read.
bool SelectFace(uint8_t* d, size_t n, uint32_t index)
{
    if (n < 16 || std::memcmp(d, "ttcf", 4) != 0) return false;
    const size_t count = ReadBE32(d + 8);
    if (index >= count || 12 + 4 * count > n) return false;
    const size_t at = ReadBE32(d + 12 + 4 * size_t(index));
    if (at + 12 > n) return false;
    const size_t tables = ReadBE16(d + at + 4), bytes = 12 + 16 * tables;
    if (at + bytes > n) return false;
    for (size_t i = 0; i < tables; ++i)
        if (ReadBE32(d + at + 12 + 16 * i + 8) < bytes) return false;  // a table where the directory would go
    std::memmove(d, d + at, bytes);
    return true;
}

// A face of a font file, mapped for the rest of the process's life (null when it cannot be).
const void* MapFace(FontBook& b, const std::wstring& path, uint32_t index, size_t& size)
{
    const auto [it, fresh] = b.faces.try_emplace({path, index});
    if (!fresh) {
        size = it->second.second;
        return it->second.first;
    }
    void* view = nullptr;
    LARGE_INTEGER bytes{};
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        if (GetFileSizeEx(file, &bytes) && bytes.QuadPart >= 16 && bytes.QuadPart < (LONGLONG(1) << 31)) {
            if (const HANDLE map = CreateFileMappingW(file, nullptr, index ? PAGE_WRITECOPY : PAGE_READONLY, 0, 0, nullptr)) {
                view = MapViewOfFile(map, index ? FILE_MAP_COPY : FILE_MAP_READ, 0, 0, 0);
                CloseHandle(map);
            }
        }
        CloseHandle(file);
    }
    if (view && index && !SelectFace(static_cast<uint8_t*>(view), size_t(bytes.QuadPart), index)) {
        UnmapViewOfFile(view);
        view = nullptr;
    }
    size = view ? size_t(bytes.QuadPart) : 0;
    it->second = {view, size};
    return view;
}

// Gives lunasvg the faces of an installed family (regular, bold, italic, bold italic) under the name `as`, the one
// it will ask for. False when the family is not installed.
bool AddFamily(FontBook& b, const std::string& as, const wchar_t* name)
{
    IDWriteFontCollection* installed = Installed(b);
    UINT32 at = 0;
    BOOL exists = FALSE;
    ComPtr<IDWriteFontFamily> family;
    if (!installed || FAILED(installed->FindFamilyName(name, &at, &exists)) || !exists || FAILED(installed->GetFontFamily(at, &family)))
        return false;
    std::wstring regular;
    uint32_t regularIndex = 0;
    bool any = false;
    for (int v = 0; v < 4; ++v) {
        const bool bold = v & 1, italic = v & 2;
        std::wstring path;
        uint32_t index = 0;
        if (!FaceOf(family.Get(), bold, italic, path, index)) continue;
        if (v == 0) {
            regular = path;
            regularIndex = index;
        } else if (path == regular && index == regularIndex) {
            continue;  // the family has no such face: lunasvg takes the nearest of those it was given
        }
        size_t size = 0;
        if (const void* data = MapFace(b, path, index, size))
            any |= lunasvg_add_font_face_from_data(as.c_str(), bold, italic, data, size, nullptr, nullptr);
    }
    return any;
}

std::string_view Trim(std::string_view s)
{
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && space(s.front())) s.remove_prefix(1);
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    return s;
}

// The family names in the font-family lists of a document, each once, read from its text wherever they are written
// (an attribute, a style attribute, a style sheet) and split as lunasvg splits them. The reading is loose on
// purpose: a name it misses is drawn in the fallback font, and a string that is no family is simply not installed.
void FamiliesOf(std::string_view doc, std::vector<std::string>& names)
{
    static constexpr std::string_view kKey = "font-family";
    const size_t npos = std::string_view::npos;
    std::string_view last;
    for (size_t p = doc.find(kKey); p != npos && names.size() < 64; p = doc.find(kKey, p + kKey.size())) {
        size_t q = p + kKey.size();
        const auto skipSpace = [&] { while (q < doc.size() && (doc[q] == ' ' || doc[q] == '\t' || doc[q] == '\r' || doc[q] == '\n')) ++q; };
        skipSpace();
        if (q >= doc.size() || (doc[q] != ':' && doc[q] != '=')) continue;
        const bool attribute = doc[q++] == '=';
        skipSpace();
        // The value: an attribute's runs to its closing quote, a declaration's to ; or } (or the end of the tag).
        size_t end = npos;
        if (attribute) {
            if (q >= doc.size() || (doc[q] != '"' && doc[q] != '\'')) continue;
            const char quote = doc[q++];
            end = doc.find(quote, q);
        } else {
            end = doc.find_first_of(";}<>", q);
        }
        const std::string_view value = doc.substr(q, std::min(end == npos ? doc.size() - q : end - q, size_t(512)));
        if (value == last) continue;  // thousands of text elements usually say the same thing
        last = value;
        static constexpr std::pair<std::string_view, char> kEntities[] = {{"&quot;", '"'}, {"&apos;", '\''}, {"&amp;", '&'}};
        std::string list(value);
        for (const auto& [entity, ch] : kEntities)
            for (size_t at = list.find(entity); at != std::string::npos; at = list.find(entity, at + 1)) list.replace(at, entity.size(), 1, ch);
        for (size_t a = 0; a < list.size();) {
            const size_t comma = std::min(list.find(',', a), list.size());
            std::string_view item = Trim(std::string_view(list).substr(a, comma - a));
            a = comma + 1;
            bool ended = false;  // the value ended inside this item: the closing quote of a style attribute
            if (!item.empty() && (item.front() == '"' || item.front() == '\'')) {
                const size_t close = item.find(item.front(), 1);
                ended = close == npos || close + 1 < item.size();
                item = close == npos ? std::string_view() : item.substr(1, close - 1);
            } else if (const size_t quote = item.find_first_of("\"'"); quote != npos) {
                item = item.substr(0, quote);
                ended = true;
            }
            item = Trim(item.substr(0, item.find('!')));  // !important
            if (!item.empty() && item.size() <= 64 && std::find(names.begin(), names.end(), item) == names.end())
                names.emplace_back(item);
            if (ended) break;
        }
    }
}

// Before a document with text is laid out: the fallback font (once), and the families the document names that
// were not looked up yet.
void PrepareFonts(std::string_view doc)
{
    if (doc.find("<text") == std::string_view::npos) return;  // no text: no font is looked up, dwrite.dll is not loaded
    std::vector<std::string> names;
    FamiliesOf(doc, names);
    FontBook& b = Book();
    std::lock_guard lock(b.m);
    if (b.seen.insert(std::string()).second) {
        // lunasvg asks for the family "" when a list names nothing it was given (or there is no list). That is the
        // font of Windows' own text: it has the letters of the user's language (Segoe UI, Malgun Gothic, ...).
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        const bool known = SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0) != 0;
        for (const wchar_t* family : {known ? metrics.lfMessageFont.lfFaceName : L"", L"Segoe UI", L"Arial"}) {
            if (!*family || !AddFamily(b, "", family)) continue;
            b.fallback = family;
            break;
        }
    }
    for (const std::string& name : names) {
        if (!b.seen.insert(name).second) continue;
        // The generic names are given a family here, each of them: left to lunasvg, sans-serif would mean Arial,
        // but only once some document of this process has named Arial, and Arial has no Hangul or kana.
        const wchar_t* generic = name == "serif" ? L"Times New Roman" : name == "monospace" ? L"Consolas" :
                                 name == "cursive" ? L"Comic Sans MS" : name == "fantasy" ? L"Impact" :
                                 name == "sans-serif" || name == "system-ui" ? b.fallback.c_str() : nullptr;
        if (generic && !*generic) continue;
        AddFamily(b, name, generic ? generic : Utf8ToWide(name).c_str());
    }
}

// plutovg's pixels (BGRA bytes, colour multiplied by alpha) to Deneb's (RGBA, straight alpha), in place.
void ToStraightRgba(Image& img)
{
    static const std::array<uint32_t, 256> kInverse = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t a = 1; a < 256; ++a) t[a] = ((255u << 16) + a / 2) / a;
        return t;
    }();
    ParallelRange(img.height, 64, [&](size_t y0, size_t y1) {
        for (size_t y = y0; y < y1; ++y) {
            uint8_t* p = img.Row(uint32_t(y));
            for (uint32_t x = 0; x < img.width; ++x, p += 4) {
                const uint32_t a = p[3];
                if (a == 255) {
                    std::swap(p[0], p[2]);
                } else if (a == 0) {
                    p[0] = p[1] = p[2] = 0;
                } else {
                    const uint32_t k = kInverse[a];
                    const uint32_t b = std::min(255u, (p[0] * k + 0x8000) >> 16), g = std::min(255u, (p[1] * k + 0x8000) >> 16),
                                   r = std::min(255u, (p[2] * k + 0x8000) >> 16);
                    p[0] = uint8_t(r);
                    p[1] = uint8_t(g);
                    p[2] = uint8_t(b);
                }
            }
        }
    });
}

} // namespace

bool LooksLikeSvg(const uint8_t* d, size_t n)
{
    n = std::min<size_t>(n, 64 << 10);
    size_t p = n >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF ? 3 : 0;  // UTF-8 byte order mark
    const auto at = [&](std::string_view s) { return p + s.size() <= n && std::memcmp(d + p, s.data(), s.size()) == 0; };
    const auto skipPast = [&](std::string_view s) {
        for (; p + s.size() <= n; ++p)
            if (std::memcmp(d + p, s.data(), s.size()) == 0) { p += s.size(); return true; }
        return false;
    };
    // The prolog: an XML declaration, comments, processing instructions and a DOCTYPE may come before the root.
    for (;;) {
        while (p < n && (d[p] == ' ' || d[p] == '\t' || d[p] == '\r' || d[p] == '\n')) ++p;
        if (p >= n || d[p] != '<') return false;
        if (at("<?")) {
            if (!skipPast("?>")) return false;
        } else if (at("<!--")) {
            if (!skipPast("-->")) return false;
        } else if (at("<!")) {  // DOCTYPE, with an internal subset ([...]) or without
            for (p += 2; p < n && d[p] != '>' && d[p] != '['; ++p) {}
            if (p < n && d[p] == '[' && !skipPast("]")) return false;
            if (!skipPast(">")) return false;
        } else {
            return at("<svg") && p + 4 < n && (d[p + 4] == ' ' || d[p + 4] == '\t' || d[p + 4] == '\r' || d[p + 4] == '\n' || d[p + 4] == '>' || d[p + 4] == '/');
        }
    }
}

bool DecodeSvg(const uint8_t* data, size_t size, uint32_t fit, Image& out, std::string& err, const std::atomic<bool>* cancel)
{
    const auto cancelled = [&] {
        if (!cancel || !cancel->load()) return false;
        err = "SVG: cancelled";
        return true;
    };
    try {
        std::string_view text(reinterpret_cast<const char*>(data), size);
        if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);  // a byte order mark, which lunasvg takes for content
        PrepareFonts(text);
        if (cancelled()) return false;
        const std::unique_ptr<lunasvg::Document> doc = lunasvg::Document::loadFromData(text.data(), text.size());
        if (!doc) { err = "SVG: the document cannot be read"; return false; }
        if (cancelled()) return false;
        doc->updateLayout();
        if (cancelled()) return false;

        // The document's own size (width / height, or its viewBox); one that gives neither is as large as what it draws.
        double x = 0, y = 0, w = doc->width(), h = doc->height();
        if (!(w > 0 && h > 0)) {
            const lunasvg::Box box = doc->boundingBox();
            x = box.x, y = box.y, w = box.w, h = box.h;
        }
        if (!(w > 0 && h > 0) || !std::isfinite(w) || !std::isfinite(h) || !std::isfinite(x) || !std::isfinite(y)) {
            err = "SVG: the document has no size";
            return false;
        }
        double scale = fit ? std::min(fit / w, fit / h) : std::min(kBoxW / w, kBoxH / h);
        if (!fit && scale < 1) scale = std::min(1.0, kMaxSide / std::max(w, h));
        const double limit = fit ? fit : kMaxSide;
        const uint32_t pw = uint32_t(std::clamp(std::round(w * scale), 1.0, limit)), ph = uint32_t(std::clamp(std::round(h * scale), 1.0, limit));

        out.Allocate(pw, ph, 4, PixelType::U8, 8);
        std::memset(out.pixels.data(), 0, out.TotalBytes());
        lunasvg::Bitmap target(out.pixels.data(), int(pw), int(ph), int(out.RowBytes()));
        doc->render(target, lunasvg::Matrix(float(scale), 0, 0, float(scale), float(-x * scale), float(-y * scale)));
        ToStraightRgba(out);
        out.alphaOnBackground = true;
        out.decoder = "lunasvg";
        out.details = Format("%.6g x %.6g at %.3gx", w, h, scale);
        return true;
    } catch (const std::bad_alloc&) {
        err = "SVG: out of memory";
    } catch (const std::exception& e) {
        err = std::string("SVG: ") + e.what();
    }
    return false;
}

} // namespace deneb
