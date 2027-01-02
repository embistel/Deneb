// XMP (xmp.h). The packet is held as a pugixml document. Properties are matched by their namespace URI, whatever
// prefix a file binds it to, in any rdf:Description, as an attribute or an element (a simple value, an rdf:Alt /
// Seq / Bag, or a struct). What Deneb writes goes where the property already was, else into the first
// description, with the file's own prefix for its namespace when it has one. Everything else in the packet is
// kept as it is.
#include "xmp.h"

#include "codec/codec.h"
#include "util.h"

#include <pugixml.hpp>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <zlib.h>

#include <algorithm>
#include <iterator>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace deneb {

namespace {

constexpr const char* kNsRdf = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
constexpr const char* kNsMeta = "adobe:ns:meta/";
constexpr const char* kNsXmp = "http://ns.adobe.com/xap/1.0/";
constexpr const char* kNsDc = "http://purl.org/dc/elements/1.1/";
constexpr const char* kNsMsPhoto = "http://ns.microsoft.com/photo/1.0/";
constexpr const char* kNsPhotoshop = "http://ns.adobe.com/photoshop/1.0/";
constexpr const char* kNsIptc = "http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/";
constexpr const char* kNsLr = "http://ns.adobe.com/lightroom/1.0/";
constexpr const char* kNsMwgRs = "http://www.metadataworkinggroup.com/schemas/regions/";
constexpr const char* kNsArea = "http://ns.adobe.com/xmp/sType/Area#";
constexpr const char* kNsDim = "http://ns.adobe.com/xap/1.0/sType/Dimensions#";
constexpr const char* kNsDeneb = "https://github.com/embistel/Deneb/ns/1.0/";
constexpr const char* kNsTiff = "http://ns.adobe.com/tiff/1.0/";
constexpr const char* kNsExif = "http://ns.adobe.com/exif/1.0/";
constexpr const char* kNsXmpMM = "http://ns.adobe.com/xap/1.0/mm/";
constexpr const char* kNsStEvt = "http://ns.adobe.com/xap/1.0/sType/ResourceEvent#";
constexpr const char* kNsStRef = "http://ns.adobe.com/xap/1.0/sType/ResourceRef#";
constexpr const char* kNsCrs = "http://ns.adobe.com/camera-raw-settings/1.0/";
constexpr const char* kNsIptcExt = "http://iptc.org/std/Iptc4xmpExt/2008-02-29/";
constexpr const char* kNsDarktable = "http://darktable.sf.net/";

constexpr char kJpegXmpId[] = "http://ns.adobe.com/xap/1.0/";  // and its NUL: 29 bytes before the packet
constexpr size_t kJpegXmpIdSize = sizeof(kJpegXmpId);
constexpr char kPngXmpKeyword[] = "XML:com.adobe.xmp";
constexpr uint8_t kJp2XmpUuid[16] = {0xBE, 0x7A, 0xCF, 0xCB, 0x97, 0xA9, 0x42, 0xE8, 0x9C, 0x71, 0x99, 0x94, 0x91, 0xE3, 0xAF, 0xAC};
constexpr size_t kNewPadding = kXmpPadding;

// ---------------------------------------------------------------------------------------------- the model
std::string_view LocalOf(const char* qname)
{
    const char* c = std::strchr(qname, ':');
    return c ? std::string_view(c + 1) : std::string_view(qname);
}
std::string_view PrefixOf(const char* qname)
{
    const char* c = std::strchr(qname, ':');
    return c ? std::string_view(qname, size_t(c - qname)) : std::string_view();
}
// The namespace prefix is bound to at n (its own declarations, then its ancestors'); "" when it is not bound.
const char* UriOf(pugi::xml_node n, std::string_view prefix)
{
    const std::string attr = prefix.empty() ? std::string("xmlns") : "xmlns:" + std::string(prefix);
    for (; n; n = n.parent())
        if (const pugi::xml_attribute a = n.attribute(attr.c_str())) return a.value();
    return "";
}
bool Is(pugi::xml_node e, const char* uri, std::string_view local)
{
    return e.type() == pugi::node_element && LocalOf(e.name()) == local && !std::strcmp(UriOf(e, PrefixOf(e.name())), uri);
}
// An attribute of element at (attributes without a prefix are in no namespace).
bool Is(pugi::xml_attribute a, pugi::xml_node at, const char* uri, std::string_view local)
{
    const std::string_view p = PrefixOf(a.name());
    return !p.empty() && p != "xmlns" && LocalOf(a.name()) == local && !std::strcmp(UriOf(at, p), uri);
}
pugi::xml_node FindRdf(pugi::xml_node n)
{
    for (pugi::xml_node c : n.children()) {
        if (Is(c, kNsRdf, "RDF")) return c;
        if (const pugi::xml_node r = FindRdf(c)) return r;
    }
    return {};
}
std::string Trim(std::string s)
{
    const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
// The values of a property element: its rdf:Alt (the x-default item first), rdf:Seq or rdf:Bag items, an
// rdf:resource, or its text.
std::vector<std::string> ValuesOf(pugi::xml_node e)
{
    std::vector<std::string> out;
    for (const pugi::xml_node c : e.children()) {
        const bool alt = Is(c, kNsRdf, "Alt");
        if (!alt && !Is(c, kNsRdf, "Seq") && !Is(c, kNsRdf, "Bag")) continue;
        for (const pugi::xml_node li : c.children()) {
            if (!Is(li, kNsRdf, "li")) continue;
            std::string v = Trim(li.text().get());
            if (v.empty()) continue;
            if (alt && !std::strcmp(li.attribute("xml:lang").value(), "x-default")) out.insert(out.begin(), std::move(v));
            else out.push_back(std::move(v));
        }
        return out;
    }
    for (const pugi::xml_attribute a : e.attributes())
        if (Is(a, e, kNsRdf, "resource")) return {Trim(a.value())};
    if (std::string v = Trim(e.text().get()); !v.empty()) out.push_back(std::move(v));
    return out;
}
// Where a property is: the description, and its attribute or element.
struct Found {
    pugi::xml_node desc, elem;
    pugi::xml_attribute attr;
    explicit operator bool() const { return elem || attr; }
};
Found FindProp(pugi::xml_node rdf, const char* uri, std::string_view local)
{
    for (const pugi::xml_node d : rdf.children()) {
        if (!Is(d, kNsRdf, "Description")) continue;
        for (const pugi::xml_attribute a : d.attributes())
            if (Is(a, d, uri, local)) return {d, {}, a};
        for (const pugi::xml_node c : d.children())
            if (Is(c, uri, local)) return {d, c, {}};
    }
    return {};
}
std::vector<std::string> Get(pugi::xml_node rdf, const char* uri, std::string_view local)
{
    Found f = FindProp(rdf, uri, local);
    if (f.attr) {
        std::string v = Trim(f.attr.value());
        return v.empty() ? std::vector<std::string>{} : std::vector<std::string>{std::move(v)};
    }
    return f.elem ? ValuesOf(f.elem) : std::vector<std::string>{};
}
std::string Get1(pugi::xml_node rdf, const char* uri, std::string_view local)
{
    std::vector<std::string> v = Get(rdf, uri, local);
    return v.empty() ? std::string() : std::move(v.front());
}
void RemoveProp(pugi::xml_node rdf, const char* uri, std::string_view local)
{
    while (Found f = FindProp(rdf, uri, local)) {
        if (f.attr) f.desc.remove_attribute(f.attr);
        else f.desc.remove_child(f.elem);
    }
}
// The prefix to write uri's properties with at desc: the one the packet binds to it there already, else
// `preferred`, declared on desc (numbered when that prefix is bound to another namespace).
std::string PrefixFor(pugi::xml_node desc, const char* uri, const char* preferred)
{
    for (pugi::xml_node n = desc; n; n = n.parent())
        for (const pugi::xml_attribute a : n.attributes()) {
            const std::string_view name = a.name();
            if (name.substr(0, 6) == "xmlns:" && !std::strcmp(a.value(), uri)) return std::string(name.substr(6));
        }
    std::string p = preferred;
    for (int i = 2; *UriOf(desc, p); ++i) p = preferred + std::to_string(i);
    desc.append_attribute(("xmlns:" + p).c_str()) = uri;
    return p;
}
std::string RdfPrefix(pugi::xml_node rdf)
{
    const std::string_view p = PrefixOf(rdf.name());
    return p.empty() ? std::string() : std::string(p) + ":";
}
pugi::xml_node FirstDesc(pugi::xml_node rdf)
{
    for (const pugi::xml_node d : rdf.children())
        if (Is(d, kNsRdf, "Description")) return d;
    pugi::xml_node d = rdf.append_child((RdfPrefix(rdf) + "Description").c_str());
    d.append_attribute((RdfPrefix(rdf) + "about").c_str()) = "";
    return d;
}
void SetSimple(pugi::xml_node rdf, const char* uri, const char* preferred, const char* local, const std::string& value)
{
    RemoveProp(rdf, uri, local);
    pugi::xml_node d = FirstDesc(rdf);
    d.append_attribute((PrefixFor(d, uri, preferred) + ":" + local).c_str()) = value.c_str();
}
// A field of struct s set to v: where it is (an attribute or an element), else a new attribute.
void SetField(pugi::xml_node s, const char* uri, const char* preferred, const char* local, const std::string& v);
// A struct's fields are on the element itself (rdf:parseType="Resource", or as attributes) or on an
// rdf:Description inside it.
pugi::xml_node StructOf(pugi::xml_node e)
{
    for (const pugi::xml_node c : e.children())
        if (Is(c, kNsRdf, "Description")) return c;
    return e;
}
std::string Field(pugi::xml_node s, const char* uri, std::string_view local)
{
    for (const pugi::xml_attribute a : s.attributes())
        if (Is(a, s, uri, local)) return Trim(a.value());
    for (const pugi::xml_node c : s.children())
        if (Is(c, uri, local)) {
            std::vector<std::string> v = ValuesOf(c);
            return v.empty() ? std::string() : std::move(v.front());
        }
    return {};
}
pugi::xml_node Child(pugi::xml_node e, const char* uri, std::string_view local)
{
    for (const pugi::xml_node c : e.children())
        if (Is(c, uri, local)) return c;
    return {};
}
void SetField(pugi::xml_node s, const char* uri, const char* preferred, const char* local, const std::string& v)
{
    for (pugi::xml_attribute a : s.attributes())
        if (Is(a, s, uri, local)) {
            a.set_value(v.c_str());
            return;
        }
    for (pugi::xml_node c : s.children())
        if (Is(c, uri, local)) {
            c.text().set(v.c_str());
            return;
        }
    s.append_attribute((PrefixFor(s, uri, preferred) + ":" + local).c_str()) = v.c_str();
}

void DropField(pugi::xml_node s, const char* uri, const char* local)
{
    for (pugi::xml_attribute a = s.first_attribute(); a;) {
        const pugi::xml_attribute next = a.next_attribute();
        if (Is(a, s, uri, local)) s.remove_attribute(a);
        a = next;
    }
    for (pugi::xml_node c = s.first_child(); c;) {
        const pugi::xml_node next = c.next_sibling();
        if (Is(c, uri, local)) s.remove_child(c);
        c = next;
    }
}

// The items of an array property (its rdf:Bag or rdf:Seq).
std::vector<pugi::xml_node> ItemsOf(pugi::xml_node e)
{
    std::vector<pugi::xml_node> out;
    for (const pugi::xml_node c : e.children())
        if (Is(c, kNsRdf, "Bag") || Is(c, kNsRdf, "Seq"))
            for (const pugi::xml_node li : c.children())
                if (Is(li, kNsRdf, "li")) out.push_back(li);
    return out;
}
// The items of the RegionList of mwg-rs:Regions, as structs.
std::vector<pugi::xml_node> RegionItems(pugi::xml_node regions)
{
    return ItemsOf(Child(StructOf(regions), kNsMwgRs, "RegionList"));
}
// A region's area: x, y (its centre), w, h (0: a point), normalised; false when it has none in those units.
bool AreaOf(pugi::xml_node li, double& x, double& y, double& w, double& h)
{
    const pugi::xml_node area = Child(StructOf(li), kNsMwgRs, "Area");
    if (!area) return false;
    const pugi::xml_node s = StructOf(area);
    const std::string unit = Field(s, kNsArea, "unit");
    if (!unit.empty() && unit != "normalized") return false;
    const std::string sx = Field(s, kNsArea, "x"), sy = Field(s, kNsArea, "y");
    if (sx.empty() || sy.empty()) return false;
    x = std::atof(sx.c_str());
    y = std::atof(sy.c_str());
    w = std::atof(Field(s, kNsArea, "w").c_str());
    h = std::atof(Field(s, kNsArea, "h").c_str());
    if (!std::isfinite(w) || !(w > 0)) w = 0;
    if (!std::isfinite(h) || !(h > 0)) h = 0;
    return std::isfinite(x) && std::isfinite(y);
}
// An area cut to the image; false when none of it is on it.
bool CutArea(double& x, double& y, double& w, double& h)
{
    const double x0 = std::clamp(x - w / 2, 0.0, 1.0), x1 = std::clamp(x + w / 2, 0.0, 1.0);
    const double y0 = std::clamp(y - h / 2, 0.0, 1.0), y1 = std::clamp(y + h / 2, 0.0, 1.0);
    if (!(x1 > x0) || !(y1 > y0)) return false;
    if (x0 != x - w / 2 || x1 != x + w / 2) x = (x0 + x1) / 2, w = x1 - x0;
    if (y0 != y - h / 2 || y1 != y + h / 2) y = (y0 + y1) / 2, h = y1 - y0;
    return true;
}
// An area another program found: it says what it is of (mwg-rs:Type: Face, Pet, Focus, BarCode).
bool OfOthers(pugi::xml_node li, double w, double h) { return (w > 0 || h > 0) && !Field(StructOf(li), kNsMwgRs, "Type").empty(); }
// The tag a region is: a point, or an area without a Type (cut to the image); false when it is none (see Tags).
bool TagOf(pugi::xml_node li, XmpTag& t)
{
    double x, y, w = 0, h = 0;
    if (!AreaOf(li, x, y, w, h) || OfOthers(li, w, h)) return false;
    if (!(w > 0) != !(h > 0) || std::atof(Field(StructOf(Child(StructOf(li), kNsMwgRs, "Area")), kNsArea, "d").c_str()) > 0) return false;  // a circle
    t = {};
    t.label = Utf8ToWide(Field(StructOf(li), kNsMwgRs, "Name"));
    if (w > 0) {
        if (!CutArea(x, y, w, h)) return false;
        t.w = w, t.h = h;
    }
    t.x = std::clamp(x, 0.0, 1.0);
    t.y = std::clamp(y, 0.0, 1.0);
    return true;
}
std::string Number(double v, int decimals)
{
    char b[64];
    std::snprintf(b, sizeof(b), "%.*f", decimals, v);
    std::string s = b;
    if (s.find('.') != std::string::npos) {
        while (s.back() == '0') s.pop_back();
        if (s.back() == '.') s.pop_back();
    }
    return s == "-0" ? "0" : s;
}
// A region's place changed, and the size of the image its regions are of (when they say it).
void PutArea(pugi::xml_node li, double x, double y, double w, double h)
{
    const pugi::xml_node area = StructOf(Child(StructOf(li), kNsMwgRs, "Area"));
    SetField(area, kNsArea, "stArea", "x", Number(x, 9));
    SetField(area, kNsArea, "stArea", "y", Number(y, 9));
    if (w > 0 || !Field(area, kNsArea, "w").empty()) SetField(area, kNsArea, "stArea", "w", Number(w, 9));
    if (h > 0 || !Field(area, kNsArea, "h").empty()) SetField(area, kNsArea, "stArea", "h", Number(h, 9));
}
void SetRegionDims(pugi::xml_node regions, uint32_t w, uint32_t h)
{
    const pugi::xml_node dims = Child(StructOf(regions), kNsMwgRs, "AppliedToDimensions");
    if (!dims) return;
    SetField(StructOf(dims), kNsDim, "stDim", "w", std::to_string(w));
    SetField(StructOf(dims), kNsDim, "stDim", "h", std::to_string(h));
}
// "2024-05-01T12:34:56+09:00" as "2024-05-01 12:34:56 +09:00".
std::wstring DateText(const std::string& s)
{
    std::string t = s;
    const size_t tpos = t.find('T');
    if (tpos != std::string::npos) t[tpos] = ' ';
    const size_t zone = t.find_first_of("+-Z", tpos == std::string::npos ? 10 : tpos);
    if (zone != std::string::npos && zone > 10) t.insert(zone, " ");
    return Utf8ToWide(t);
}
std::string Join(const std::vector<std::string>& v, const char* sep)
{
    std::string s;
    for (const std::string& x : v) s += (s.empty() ? "" : sep) + x;
    return s;
}
void JoinTo(std::wstring& s, const std::wstring& part, const wchar_t* sep = L"   ")
{
    if (part.empty()) return;
    if (!s.empty()) s += sep;
    s += part;
}
bool IsTrue(const std::string& v) { return !_stricmp(v.c_str(), "True") || v == "1"; }

// What the edit history (xmpMM:History, as Photoshop, Lightroom and Bridge keep it) says: its actions in the order
// they first come, a count when there are several, "(metadata only)" when every change it records is to the metadata
// (a rating or keywords written, the pixels not saved again), then the last event's date and program.
std::wstring HistoryText(pugi::xml_node rdf)
{
    const Found f = FindProp(rdf, kNsXmpMM, "History");
    if (!f.elem) return {};
    std::vector<std::pair<std::string, int>> actions;
    std::string when, agent;
    bool changes = false, content = false;
    for (const pugi::xml_node li : ItemsOf(f.elem)) {
        const pugi::xml_node s = StructOf(li);
        const std::string action = Field(s, kNsStEvt, "action");
        if (action.empty()) continue;
        const auto a = std::find_if(actions.begin(), actions.end(), [&](const auto& x) { return x.first == action; });
        if (a == actions.end()) actions.push_back({action, 1});
        else ++a->second;
        // The last event that says when or with what (Photoshop's "converted" and "derived" say neither).
        if (std::string w = Field(s, kNsStEvt, "when"), sw = Field(s, kNsStEvt, "softwareAgent"); !w.empty() || !sw.empty()) {
            when = std::move(w);
            agent = std::move(sw);
        }
        // stEvt:changed: the parts changed, ";"-separated ("/" the whole, "/metadata" ...). The actions that make
        // the image anew change it whatever they say.
        static const char* const kRemade[] = {"converted", "cropped", "derived", "edited", "filtered", "produced", "resized"};
        for (const char* r : kRemade)
            if (action == r) content = true;
        std::string changed = Field(s, kNsStEvt, "changed");
        for (size_t at = 0; at <= changed.size();) {
            size_t end = changed.find(';', at);
            if (end == std::string::npos) end = changed.size();
            const std::string part = Trim(changed.substr(at, end - at));
            if (!part.empty()) {
                changes = true;
                if (part != "/metadata") content = true;
            }
            at = end + 1;
        }
    }
    if (actions.empty()) return {};
    std::wstring text;
    for (const auto& [action, n] : actions) JoinTo(text, Utf8ToWide(action) + (n > 1 ? L" " + std::to_wstring(n) + L"×" : L""), L", ");
    if (changes && !content) text += L" (metadata only)";  // before the program's name, which may be long
    std::wstring last = when.empty() ? std::wstring() : DateText(when);
    JoinTo(last, Utf8ToWide(agent), L", ");
    if (!last.empty()) JoinTo(text, L"last " + last);
    return text;
}

// xmpMM:DerivedFrom: the file this one was made from (its name, when the reference keeps its path).
std::wstring DerivedText(pugi::xml_node rdf)
{
    const Found f = FindProp(rdf, kNsXmpMM, "DerivedFrom");
    if (!f) return {};
    const std::string path = f.elem ? Field(StructOf(f.elem), kNsStRef, "filePath") : std::string();
    return L"from " + (path.empty() ? std::wstring(L"another document") : FileNameOf(Utf8ToWide(path)));
}

// ---------------------------------------------------------------------------------------------- Camera Raw settings
// What Deneb writes of its adjustment as Camera Raw settings (crs:) is its own while the packet's crs: properties
// are exactly those: deneb:CameraRaw holds a sum of them. Any other (Lightroom's develop settings, or Deneb's
// changed there since) are another program's, never touched.
enum class CrsOwner { None, Deneb, Other };

// Every crs: property of the packet, a line each ("name=value", a list's items "|"-joined), sorted.
std::string CrsText(pugi::xml_node rdf)
{
    std::vector<std::string> lines;
    for (const pugi::xml_node d : rdf.children()) {
        if (!Is(d, kNsRdf, "Description")) continue;
        for (const pugi::xml_attribute a : d.attributes())
            if (Is(a, d, kNsCrs, LocalOf(a.name()))) lines.push_back(std::string(LocalOf(a.name())) + "=" + Trim(a.value()));
        for (const pugi::xml_node c : d.children())
            if (Is(c, kNsCrs, LocalOf(c.name()))) lines.push_back(std::string(LocalOf(c.name())) + "=" + Join(ValuesOf(c), "|"));
    }
    std::sort(lines.begin(), lines.end());
    return Join(lines, "\n");
}

std::string Sum(const std::string& s)  // FNV-1a, 64 bits, in hex
{
    uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    char b[24];
    std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(h));
    return b;
}

CrsOwner CrsOwnerOf(pugi::xml_node rdf)
{
    const std::string text = CrsText(rdf);
    if (text.empty()) return CrsOwner::None;
    return Get1(rdf, kNsDeneb, "CameraRaw") == Sum(text) ? CrsOwner::Deneb : CrsOwner::Other;
}

void RemoveCrs(pugi::xml_node rdf)
{
    for (pugi::xml_node d : rdf.children()) {
        if (!Is(d, kNsRdf, "Description")) continue;
        for (pugi::xml_attribute a = d.first_attribute(); a;) {
            const pugi::xml_attribute next = a.next_attribute();
            if (Is(a, d, kNsCrs, LocalOf(a.name()))) d.remove_attribute(a);
            a = next;
        }
        for (pugi::xml_node c = d.first_child(); c;) {
            const pugi::xml_node next = c.next_sibling();
            if (Is(c, kNsCrs, LocalOf(c.name()))) d.remove_child(c);
            c = next;
        }
    }
}

// The second derivatives of the natural cubic spline through x, y (at least two points).
std::vector<double> SplineSecond(const std::vector<double>& x, const std::vector<double>& y)
{
    const size_t n = x.size();
    std::vector<double> m(n, 0.0), u(n, 0.0);
    for (size_t i = 1; i + 1 < n; ++i) {
        const double sig = (x[i] - x[i - 1]) / (x[i + 1] - x[i - 1]), p = sig * m[i - 1] + 2.0;
        m[i] = (sig - 1.0) / p;
        const double d = (y[i + 1] - y[i]) / (x[i + 1] - x[i]) - (y[i] - y[i - 1]) / (x[i] - x[i - 1]);
        u[i] = (6.0 * d / (x[i + 1] - x[i - 1]) - sig * u[i - 1]) / p;
    }
    for (size_t i = n - 1; i-- > 1;) m[i] = m[i] * m[i + 1] + u[i];
    m[0] = m[n - 1] = 0.0;
    return m;
}

double SplineAt(const std::vector<double>& x, const std::vector<double>& y, const std::vector<double>& m, double v)
{
    size_t k = 0;
    while (k + 2 < x.size() && v > x[k + 1]) ++k;
    const double h = x[k + 1] - x[k], a = (x[k + 1] - v) / h, b = (v - x[k]) / h;
    const double r = a * y[k] + b * y[k + 1] + ((a * a * a - a) * m[k] + (b * b * b - b) * m[k + 1]) * h * h / 6.0;
    return std::clamp(r, 0.0, 1.0);
}

using CurvePoints255 = std::vector<std::pair<int, int>>;

// A channel's tone (f: 256 values at the inputs 0..255, 0..1) as points of 0..255, at most kMaxCurvePoints: the
// ends, then the input where a curve through the points so far is farthest from it, until it is within a level
// everywhere. Both curves are checked: the monotone cubic Deneb draws its own with, and a natural cubic spline, as
// other programs may draw a point curve (a curve close for both stays close for what lies between).
CurvePoints255 FitCurve(const std::vector<double>& f)
{
    const auto want = [&](int i) { return std::clamp(f[size_t(i)], 0.0, 1.0) * 255.0; };
    const auto level = [&](int i) { return std::clamp(int(std::lround(want(i))), 0, 255); };
    std::vector<int> at = {0, 255};
    for (;;) {
        Curve c;
        std::vector<double> x, y;
        for (const int i : at) {
            c.points.push_back({float(i / 255.0), float(level(i) / 255.0)});
            x.push_back(i / 255.0);
            y.push_back(level(i) / 255.0);
        }
        const std::vector<double> m = SplineSecond(x, y);
        double worst = 0;
        int where = -1;
        for (int i = 1; i < 255; ++i) {
            if (std::binary_search(at.begin(), at.end(), i)) continue;
            const double e = std::max(std::fabs(c.At(i / 255.0) * 255.0 - want(i)), std::fabs(SplineAt(x, y, m, i / 255.0) * 255.0 - want(i)));
            if (e > worst) {
                worst = e;
                where = i;
            }
        }
        if (worst <= 1.0 || where < 0 || at.size() >= kMaxCurvePoints) break;
        at.insert(std::upper_bound(at.begin(), at.end(), where), where);
    }
    CurvePoints255 out;
    for (const int i : at) out.push_back({i, level(i)});
    return out;
}

// The adjustment's Camera Raw settings in place of Deneb's earlier ones (Xmp::SetAdjustment); none when another
// program's are there.
void WriteCameraRaw(pugi::xml_node rdf, const AdjustSet& set)
{
    if (CrsOwnerOf(rdf) == CrsOwner::Other) {
        RemoveProp(rdf, kNsDeneb, "CameraRaw");
        return;
    }
    RemoveCrs(rdf);
    RemoveProp(rdf, kNsDeneb, "CameraRaw");
    if (set.Empty()) return;
    std::vector<double> tone[3];
    ChannelTones(set, 255, tone);
    bool identity[3], same = true;
    for (int c = 0; c < 3; ++c) {
        identity[c] = true;
        for (int i = 0; i <= 255; ++i) {
            const double v = std::clamp(tone[c][size_t(i)], 0.0, 1.0) * 255.0;
            if (std::fabs(v - i) >= 0.5) identity[c] = false;
            if (c && std::fabs(v - std::clamp(tone[0][size_t(i)], 0.0, 1.0) * 255.0) >= 0.5) same = false;
        }
    }
    const bool curves = !identity[0] || !identity[1] || !identity[2];
    const int sat = set.base.saturation;
    if (!curves && !sat) return;  // the hue alone: nothing Camera Raw has
    pugi::xml_node d = FirstDesc(rdf);
    const std::string p = PrefixFor(d, kNsCrs, "crs") + ":", r = RdfPrefix(rdf);
    const auto attr = [&](const char* name, const std::string& v) { d.append_attribute((p + name).c_str()) = v.c_str(); };
    char b[32];
    attr("ProcessVersion", "11.0");
    if (sat) {
        std::snprintf(b, sizeof(b), "%+d", sat);
        attr("Saturation", b);
    }
    if (curves) attr("ToneCurveName2012", "Custom");
    attr("HasSettings", "True");
    attr("AlreadyApplied", "False");
    const auto seq = [&](const char* name, const CurvePoints255& points) {
        pugi::xml_node s = d.append_child((p + name).c_str()).append_child((r + "Seq").c_str());
        for (const auto& [x, y] : points) s.append_child((r + "li").c_str()).text() = (std::to_string(x) + ", " + std::to_string(y)).c_str();
    };
    if (curves) {
        // The same for R, G and B: the master curve alone (darktable takes no other). Else the channels' own.
        static const CurvePoints255 kLinear = {{0, 0}, {255, 255}};
        seq("ToneCurvePV2012", same ? FitCurve(tone[0]) : kLinear);
        if (!same) {
            static const char* const kNames[3] = {"ToneCurvePV2012Red", "ToneCurvePV2012Green", "ToneCurvePV2012Blue"};
            for (int c = 0; c < 3; ++c) seq(kNames[c], identity[c] ? kLinear : FitCurve(tone[c]));
        }
    }
    SetSimple(rdf, kNsDeneb, "deneb", "CameraRaw", Sum(CrsText(rdf)));
}

// Camera Raw / Lightroom develop settings (crs:): the version, a crop, and whether they are already in the pixels (an
// exported or rendered image) or only kept in the XMP (a raw file's sidecar, or settings other programs do not see).
// Not Deneb's own (its adjustment, shown as that).
std::wstring DevelopText(pugi::xml_node rdf)
{
    if (CrsOwnerOf(rdf) == CrsOwner::Deneb) return {};
    const bool settings = IsTrue(Get1(rdf, kNsCrs, "HasSettings")), applied = IsTrue(Get1(rdf, kNsCrs, "AlreadyApplied"));
    if (!settings && !applied) return {};
    std::wstring text = L"Camera Raw";
    if (const std::string v = Get1(rdf, kNsCrs, "Version"); !v.empty()) text += L" " + Utf8ToWide(v);
    if (IsTrue(Get1(rdf, kNsCrs, "HasCrop"))) text += L", cropped";
    JoinTo(text, applied ? L"applied to the pixels" : L"in XMP, the pixels unchanged");
    return text;
}

// IPTC's digital source type (Iptc4xmpExt:DigitalSourceType): how the image was made, a code of IPTC's list in
// words ("compositeWithTrainedAlgorithmicMedia" -> "composite with trained algorithmic media"), the AI ones said so.
std::wstring OriginText(pugi::xml_node rdf)
{
    std::string code = Get1(rdf, kNsIptcExt, "DigitalSourceType");
    while (!code.empty() && code.back() == '/') code.pop_back();
    code = code.substr(code.find_last_of('/') + 1);
    if (code.empty()) return {};
    std::string words;
    for (const char c : code) {
        if (c >= 'A' && c <= 'Z') {
            if (!words.empty()) words += ' ';
            words += char(c - 'A' + 'a');
        } else {
            words += c;
        }
    }
    std::wstring text = Utf8ToWide(words);
    if (code.rfind("trainedAlgorithmic", 0) == 0) text += L" (AI generated)";
    else if (code.find("TrainedAlgorithmic") != std::string::npos) text += L" (AI edited)";
    return text;
}

std::string CurvePoints(const Curve& c)
{
    std::string s;
    for (const CurvePoint& p : c.points) s += (s.empty() ? "" : ";") + Number(p.x, 4) + "," + Number(p.y, 4);
    return s;
}
// Deneb's adjustment fields: written when not their default, a missing one is its default. scale 1: an integer as
// it is; else a decimal, the value over scale (the levels' places: "0.85" for 8500 of kLevelsUnit).
struct AdjustField {
    const char* name;
    int Adjust::*member;
    int lo, hi, def, scale;
};
constexpr AdjustField kAdjustFields[] = {
    {"Brightness", &Adjust::brightness, -100, 100, 0, 1},
    {"Contrast", &Adjust::contrast, -100, 100, 0, 1},
    {"ContrastPivot", &Adjust::pivot, 0, kLevelsUnit - 1, 0, kLevelsUnit},
    {"ToneBlackPoint", &Adjust::black, 0, kLevelsMaxWhite - kLevelsGap, 0, kLevelsUnit},
    {"ToneBlackShadow", &Adjust::shadow, -100, 100, 0, 1},
    {"ToneMidRatio", &Adjust::mid, kMidMin, kMidMax, 500, 1000},
    {"ToneMidContrast", &Adjust::midContrast, -100, 100, 0, 1},
    {"ToneWhitePoint", &Adjust::white, kLevelsGap, kLevelsMaxWhite, kLevelsUnit, kLevelsUnit},
    {"ToneWhiteHighlight", &Adjust::highlight, -100, 100, 0, 1},
    {"Red", &Adjust::red, kBalanceMin, kBalanceMax, 0, 1},
    {"Green", &Adjust::green, kBalanceMin, kBalanceMax, 0, 1},
    {"Blue", &Adjust::blue, kBalanceMin, kBalanceMax, 0, 1},
    {"Hue", &Adjust::hue, -180, 180, 0, 1},
    {"Saturation", &Adjust::saturation, -100, 100, 0, 1},
};
// Fields of 1.7 and earlier: read and made levels (LevelsFromLight, LevelsFromExposure), taken out when written.
constexpr const char* kOldAdjustFields[] = {"Highlights", "Shadows", "Exposure", "Gamma"};
// (CurveBlack: a CMYK picture's K)
constexpr const char* kCurveNames[kCurveCount] = {"Curve", "CurveRed", "CurveGreen", "CurveBlue", "CurveBlack"};

struct StringWriter final : pugi::xml_writer {
    std::string s;
    void write(const void* data, size_t size) override { s.append(static_cast<const char*>(data), size); }
};
std::string Padding(size_t n)
{
    std::string s(n, ' ');
    for (size_t i = 99; i < n; i += 100) s[i] = '\n';
    if (n) s[n - 1] = '\n';
    return s;
}
constexpr char kPacketBegin[] = "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n";
constexpr char kPacketEnd[] = "<?xpacket end=\"w\"?>";

void NewDocument(pugi::xml_document& doc)
{
    doc.reset();
    pugi::xml_node meta = doc.append_child("x:xmpmeta");
    meta.append_attribute("xmlns:x") = kNsMeta;
    meta.append_attribute("x:xmptk") = "Deneb";
    pugi::xml_node rdf = meta.append_child("rdf:RDF");
    rdf.append_attribute("xmlns:rdf") = kNsRdf;
    pugi::xml_node d = rdf.append_child("rdf:Description");
    d.append_attribute("rdf:about") = "";
}
} // namespace

Xmp::Xmp() : doc_(std::make_unique<pugi::xml_document>()) { NewDocument(*doc_); }
Xmp::Xmp(const Xmp& o) : doc_(std::make_unique<pugi::xml_document>()) { doc_->reset(*o.doc_); }
Xmp& Xmp::operator=(const Xmp& o)
{
    if (this != &o) doc_->reset(*o.doc_);
    return *this;
}
Xmp::~Xmp() = default;

bool Xmp::Parse(const std::string& packet)
{
    pugi::xml_document parsed;
    if (packet.empty() || !parsed.load_buffer(packet.data(), packet.size(), pugi::parse_default, pugi::encoding_auto)) {
        NewDocument(*doc_);
        return false;
    }
    pugi::xml_node rdf = FindRdf(parsed);
    if (!rdf) {
        NewDocument(*doc_);
        return false;
    }
    // Always held as x:xmpmeta round rdf:RDF (a packet may be the RDF alone).
    pugi::xml_node meta = rdf.parent();
    if (meta && meta.type() == pugi::node_element && (Is(meta, kNsMeta, "xmpmeta") || Is(meta, kNsMeta, "xapmeta"))) {
        doc_->reset();
        pugi::xml_node copy = doc_->append_copy(meta);
        // The namespaces declared above x:xmpmeta (rare) go onto it.
        for (pugi::xml_node up = meta.parent(); up && up.type() == pugi::node_element; up = up.parent())
            for (const pugi::xml_attribute a : up.attributes())
                if (!std::strncmp(a.name(), "xmlns", 5) && !copy.attribute(a.name())) copy.append_attribute(a.name()) = a.value();
    } else {
        NewDocument(*doc_);
        pugi::xml_node m = doc_->first_child();
        m.remove_child(m.first_child());
        pugi::xml_node copy = m.append_copy(rdf);
        for (pugi::xml_node up = rdf.parent(); up && up.type() == pugi::node_element; up = up.parent())
            for (const pugi::xml_attribute a : up.attributes())
                if (!std::strncmp(a.name(), "xmlns", 5) && !copy.attribute(a.name())) copy.append_attribute(a.name()) = a.value();
    }
    return true;
}

std::string Xmp::Serialize(size_t padding) const
{
    StringWriter w;
    doc_->first_child().print(w, " ", pugi::format_indent | pugi::format_no_declaration, pugi::encoding_utf8);
    return kPacketBegin + w.s + Padding(padding) + kPacketEnd;
}

std::string Xmp::SerializeTo(size_t size) const
{
    const std::string bare = Serialize(0);
    if (bare.size() > size) return {};
    StringWriter w;
    doc_->first_child().print(w, " ", pugi::format_indent | pugi::format_no_declaration, pugi::encoding_utf8);
    return kPacketBegin + w.s + Padding(size - bare.size()) + kPacketEnd;
}

int Xmp::Rating() const
{
    pugi::xml_node rdf = FindRdf(*doc_);
    std::string s = Get1(rdf, kNsXmp, "Rating");
    if (!s.empty()) return std::clamp(int(std::lround(std::atof(s.c_str()))), -1, 5);
    s = Get1(rdf, kNsMsPhoto, "Rating");  // Windows' percent: 1, 25, 50, 75, 99
    if (s.empty()) return 0;
    const int p = std::atoi(s.c_str());
    return p <= 0 ? 0 : p < 13 ? 1 : p < 38 ? 2 : p < 63 ? 3 : p < 88 ? 4 : 5;
}

void Xmp::SetRating(int stars)
{
    pugi::xml_node rdf = FindRdf(*doc_);
    stars = std::clamp(stars, -1, 5);
    if (stars == 0) {  // xmp:Rating 0 where there was one (xmp.h)
        if (const std::string had = Get1(rdf, kNsXmp, "Rating"); !had.empty() && had != "0")
            SetSimple(rdf, kNsXmp, "xmp", "Rating", "0");
        RemoveProp(rdf, kNsMsPhoto, "Rating");
        return;
    }
    SetSimple(rdf, kNsXmp, "xmp", "Rating", std::to_string(stars));
    static const int kPercent[6] = {0, 1, 25, 50, 75, 99};
    if (stars > 0) SetSimple(rdf, kNsMsPhoto, "MicrosoftPhoto", "Rating", std::to_string(kPercent[stars]));
    else RemoveProp(rdf, kNsMsPhoto, "Rating");
}

namespace {
// darktable's colour label numbers, 0..4.
constexpr const wchar_t* kDarktableLabels[5] = {L"Red", L"Yellow", L"Green", L"Blue", L"Purple"};
// A sidecar darktable keeps (it writes its xmp_version into each).
bool DarktableSidecar(pugi::xml_node rdf) { return bool(FindProp(rdf, kNsDarktable, "xmp_version")); }
// An array property: an rdf:Seq of values (none: the property removed).
void SetSeq(pugi::xml_node rdf, const char* uri, const char* preferred, const char* local, const std::vector<std::string>& values)
{
    RemoveProp(rdf, uri, local);
    if (values.empty()) return;
    pugi::xml_node d = FirstDesc(rdf);
    const std::string name = PrefixFor(d, uri, preferred) + ":" + local, r = RdfPrefix(rdf);
    pugi::xml_node seq = d.append_child(name.c_str()).append_child((r + "Seq").c_str());
    for (const std::string& v : values) seq.append_child((r + "li").c_str()).text() = v.c_str();
}
} // namespace

std::wstring Xmp::Label() const
{
    pugi::xml_node rdf = FindRdf(*doc_);
    if (DarktableSidecar(rdf)) {
        int first = -1;
        for (const std::string& v : Get(rdf, kNsDarktable, "colorlabels"))
            if (const int i = std::atoi(v.c_str()); i >= 0 && i < 5 && (first < 0 || i < first)) first = i;
        return first < 0 ? std::wstring() : kDarktableLabels[first];
    }
    return Utf8ToWide(Get1(rdf, kNsXmp, "Label"));
}

void Xmp::SetLabel(const std::wstring& label)
{
    pugi::xml_node rdf = FindRdf(*doc_);
    if (DarktableSidecar(rdf)) {
        const auto it = std::find(std::begin(kDarktableLabels), std::end(kDarktableLabels), label);
        if (it != std::end(kDarktableLabels)) {
            SetSeq(rdf, kNsDarktable, "darktable", "colorlabels", {std::to_string(it - std::begin(kDarktableLabels))});
            RemoveProp(rdf, kNsXmp, "Label");
            return;
        }
        RemoveProp(rdf, kNsDarktable, "colorlabels");  // none, or a name darktable has no colour for (kept below)
    }
    if (label.empty()) RemoveProp(rdf, kNsXmp, "Label");
    else SetSimple(rdf, kNsXmp, "xmp", "Label", WideToUtf8(label));
}

std::vector<XmpLine> Xmp::Describe() const
{
    pugi::xml_node rdf = FindRdf(*doc_);
    std::vector<XmpLine> out;
    if (!rdf) return out;
    const auto add = [&](const wchar_t* label, const std::string& v) {
        if (!v.empty()) out.push_back({label, Utf8ToWide(v)});
    };
    add(L"Label", WideToUtf8(Label()));
    add(L"Title", Get1(rdf, kNsDc, "title"));
    add(L"Caption", Get1(rdf, kNsDc, "description"));
    std::vector<std::string> keys = Get(rdf, kNsDc, "subject");
    if (keys.empty()) {
        keys = Get(rdf, kNsLr, "hierarchicalSubject");
        for (std::string& k : keys) std::replace(k.begin(), k.end(), '|', '/');
    }
    add(L"Keywords", Join(keys, ", "));
    add(L"Creator", Join(Get(rdf, kNsDc, "creator"), ", "));
    add(L"Rights", Get1(rdf, kNsDc, "rights"));
    std::vector<std::string> where;
    for (const auto& [uri, name] : {std::pair{kNsIptc, "Location"}, {kNsPhotoshop, "City"}, {kNsPhotoshop, "State"}, {kNsPhotoshop, "Country"}})
        if (std::string v = Get1(rdf, uri, name); !v.empty() && std::find(where.begin(), where.end(), v) == where.end()) where.push_back(v);
    add(L"Location", Join(where, ", "));
    std::string created = Get1(rdf, kNsXmp, "CreateDate");
    if (created.empty()) created = Get1(rdf, kNsPhotoshop, "DateCreated");
    if (!created.empty()) out.push_back({L"Created", DateText(created)});
    if (const std::string modified = Get1(rdf, kNsXmp, "ModifyDate"); !modified.empty() && modified != created)
        out.push_back({L"Modified", DateText(modified)});
    add(L"Program", Get1(rdf, kNsXmp, "CreatorTool"));
    // What tells of editing: the edit history, the file it was made from, raw develop settings, how it was made.
    const auto addText = [&](const wchar_t* label, const std::wstring& v) {
        if (!v.empty()) out.push_back({label, v});
    };
    addText(L"History", HistoryText(rdf));
    addText(L"Derived", DerivedText(rdf));
    addText(L"Develop", DevelopText(rdf));
    addText(L"Origin", OriginText(rdf));
    // Other programs' named regions (faces, pets, ...): the rest are Deneb's tags, shown apart.
    if (Found f = FindProp(rdf, kNsMwgRs, "Regions"); f.elem) {
        std::vector<std::string> names;
        for (const pugi::xml_node li : RegionItems(f.elem)) {
            if (XmpTag t; TagOf(li, t)) continue;
            if (std::string n = Field(StructOf(li), kNsMwgRs, "Name"); !n.empty()) names.push_back(std::move(n));
        }
        add(L"Regions", Join(names, ", "));
    }
    return out;
}

bool Xmp::Empty() const
{
    pugi::xml_node rdf = FindRdf(*doc_);
    for (const pugi::xml_node d : rdf.children()) {
        if (!Is(d, kNsRdf, "Description")) continue;
        for (const pugi::xml_attribute a : d.attributes())
            if (std::strncmp(a.name(), "xmlns", 5) && !Is(a, d, kNsRdf, "about")) return false;
        for (const pugi::xml_node c : d.children())
            if (c.type() == pugi::node_element) return false;
    }
    return true;
}

bool Xmp::Bare() const
{
    Xmp copy(*this);
    RemoveProp(FindRdf(*copy.doc_), kNsXmp, "MetadataDate");
    return copy.Empty();
}

void Xmp::MapRegions(const std::function<bool(double& x, double& y, double& w, double& h)>& map, uint32_t w, uint32_t h)
{
    pugi::xml_node rdf = FindRdf(*doc_);
    Found f = FindProp(rdf, kNsMwgRs, "Regions");
    if (!f.elem) return;
    for (pugi::xml_node li : RegionItems(f.elem)) {
        double x, y, rw = 0, rh = 0;
        if (!AreaOf(li, x, y, rw, rh) || !map(x, y, rw, rh)) {
            li.parent().remove_child(li);
            continue;
        }
        PutArea(li, x, y, rw, rh);
    }
    if (RegionItems(f.elem).empty()) {
        RemoveProp(rdf, kNsMwgRs, "Regions");
        return;
    }
    SetRegionDims(f.elem, w, h);
}

void Xmp::DropPixelFields()
{
    pugi::xml_node rdf = FindRdf(*doc_);
    for (const char* name : {"Orientation", "ImageWidth", "ImageLength"}) RemoveProp(rdf, kNsTiff, name);
    for (const char* name : {"PixelXDimension", "PixelYDimension"}) RemoveProp(rdf, kNsExif, name);
}

namespace {
// An adjustment from its fields (value: a field's text by its name, empty where there is none).
AdjustSet AdjustFrom(const std::function<std::string(const char*)>& value)
{
    AdjustSet out;
    for (const AdjustField& f : kAdjustFields)
        if (const std::string v = value(f.name); !v.empty())
            out.base.*f.member = std::clamp(f.scale == 1 ? std::atoi(v.c_str()) : int(std::lround(std::atof(v.c_str()) * f.scale)), f.lo, f.hi);
    out.base.black = std::min(out.base.black, out.base.white - kLevelsGap);
    int old[4] = {};
    for (int i = 0; i < 4; ++i)
        if (const std::string v = value(kOldAdjustFields[i]); !v.empty()) old[i] = std::clamp(std::atoi(v.c_str()), -100, 100);
    if (!out.base.HasLevels()) {  // an earlier version's light, exposure and gamma (none beside levels of this one)
        LevelsFromLight(out.base, old[0], old[1]);
        LevelsFromExposure(out.base, old[2], old[3]);
    }
    for (uint32_t c = 0; c < kCurveCount; ++c)
        if (const std::string v = value(kCurveNames[c]); !v.empty()) {
            Curve curve;
            if (ParseCurve(Utf8ToWide(v), curve) && !curve.IsIdentity()) out.curves[c] = curve;
        }
    return out;
}
// Its fields for put: each name with its text, empty where it says nothing.
void AdjustTo(const AdjustSet& set, const std::function<void(const char*, const std::string&)>& put)
{
    for (const AdjustField& f : kAdjustFields) {
        const int v = set.base.*f.member;
        put(f.name, v == f.def ? std::string() : f.scale == 1 ? std::to_string(v) : Number(double(v) / f.scale, 4));
    }
    for (uint32_t c = 0; c < kCurveCount; ++c)
        put(kCurveNames[c], set.curves[c].Empty() || set.curves[c].IsIdentity() ? std::string() : CurvePoints(set.curves[c]));
}
} // namespace

bool Xmp::Adjustment(AdjustSet& out) const
{
    const pugi::xml_node rdf = FindRdf(*doc_);
    out = rdf ? AdjustFrom([&](const char* name) { return Get1(rdf, kNsDeneb, name); }) : AdjustSet{};
    return !out.Empty();
}

bool Xmp::Original(AdjustSet& out) const
{
    const pugi::xml_node rdf = FindRdf(*doc_);
    const Found f = rdf ? FindProp(rdf, kNsDeneb, "Original") : Found{};
    const pugi::xml_node s = f.elem ? StructOf(f.elem) : pugi::xml_node();
    out = s ? AdjustFrom([&](const char* name) { return Field(s, kNsDeneb, name); }) : AdjustSet{};
    return !out.Empty();
}

void Xmp::SetOriginal(const AdjustSet& set)
{
    pugi::xml_node rdf = FindRdf(*doc_);
    RemoveProp(rdf, kNsDeneb, "Original");
    bool any = false;
    AdjustTo(set, [&](const char*, const std::string& v) { any |= !v.empty(); });
    if (!any) return;
    pugi::xml_node d = FirstDesc(rdf);
    const std::string p = PrefixFor(d, kNsDeneb, "deneb") + ":";
    pugi::xml_node s = d.append_child((p + "Original").c_str());
    s.append_attribute((RdfPrefix(rdf) + "parseType").c_str()) = "Resource";
    AdjustTo(set, [&](const char* name, const std::string& v) {
        if (!v.empty()) s.append_child((p + name).c_str()).text() = v.c_str();
    });
    AdjustSet now, original;  // (both read back: as they are written)
    if (Adjustment(now) && Original(original) && now == original) RemoveProp(rdf, kNsDeneb, "Original");
}

void Xmp::SetAdjustment(const AdjustSet& set, bool cameraRaw)
{
    pugi::xml_node rdf = FindRdf(*doc_);
    AdjustTo(set, [&](const char* name, const std::string& v) {
        if (v.empty()) RemoveProp(rdf, kNsDeneb, name);
        else SetSimple(rdf, kNsDeneb, "deneb", name, v);
    });
    for (const char* name : kOldAdjustFields) RemoveProp(rdf, kNsDeneb, name);
    AdjustSet now, original;
    if (Original(original) && Adjustment(now) && now == original) RemoveProp(rdf, kNsDeneb, "Original");
    AdjustSet whole = cameraRaw ? set : AdjustSet{};
    whole.rois.clear();  // the XMP keeps the whole image's
    WriteCameraRaw(rdf, whole);
}

bool Xmp::DenebCameraRaw() const { return CrsOwnerOf(FindRdf(*doc_)) == CrsOwner::Deneb; }

namespace {
// The regions' AppliedToDimensions; false when there are none.
bool RegionDims(pugi::xml_node rdf, uint32_t& w, uint32_t& h)
{
    const Found f = FindProp(rdf, kNsMwgRs, "Regions");
    const pugi::xml_node dims = f.elem ? Child(StructOf(f.elem), kNsMwgRs, "AppliedToDimensions") : pugi::xml_node();
    if (!dims) return false;
    w = uint32_t(std::max(0, std::atoi(Field(StructOf(dims), kNsDim, "w").c_str())));
    h = uint32_t(std::max(0, std::atoi(Field(StructOf(dims), kNsDim, "h").c_str())));
    return w && h;
}
} // namespace

void Xmp::TakeOwnFields(const Xmp& from)
{
    pugi::xml_node rdf = FindRdf(*doc_);
    const pugi::xml_node src = FindRdf(*from.doc_);
    struct Simple { const char* uri; const char* prefix; const char* name; };
    for (const Simple& s : {Simple{kNsXmp, "xmp", "Rating"}, Simple{kNsMsPhoto, "MicrosoftPhoto", "Rating"}}) {
        const std::string v = Get1(src, s.uri, s.name), had = Get1(rdf, s.uri, s.name);
        if (!v.empty()) {
            if (had != v) SetSimple(rdf, s.uri, s.prefix, s.name, v);
        } else if (s.uri == kNsXmp && !had.empty()) {  // none: 0 where it had one (SetRating)
            if (had != "0") SetSimple(rdf, s.uri, s.prefix, s.name, "0");
        } else {
            RemoveProp(rdf, s.uri, s.name);
        }
    }
    if (const std::wstring label = from.Label(); label != Label()) SetLabel(label);  // (darktable's other labels stay)
    AdjustSet set;
    from.Adjustment(set);
    SetAdjustment(set);
    from.Original(set);
    SetOriginal(set);
    if (const std::vector<XmpTag> tags = from.Tags(); tags != Tags()) {
        uint32_t w = 0, h = 0;
        if (!RegionDims(src, w, h)) RegionDims(rdf, w, h);
        SetTags(tags, w, h);
    }
}

void Xmp::FillOwnFields(const Xmp& older)
{
    // (An original without an adjustment is one taken off, not one another program left out.)
    AdjustSet set;
    if (!Adjustment(set) && !Original(set)) {
        if (older.Adjustment(set)) SetAdjustment(set);
        if (older.Original(set)) SetOriginal(set);
    }
    if (Tags().empty())
        if (const std::vector<XmpTag> tags = older.Tags(); !tags.empty()) {
            uint32_t w = 0, h = 0;
            RegionDims(FindRdf(*older.doc_), w, h);
            SetTags(tags, w, h);
        }
}

std::vector<XmpTag> Xmp::Tags() const
{
    std::vector<XmpTag> out;
    pugi::xml_node rdf = FindRdf(*doc_);
    Found f = rdf ? FindProp(rdf, kNsMwgRs, "Regions") : Found{};
    if (!f.elem) return out;
    for (const pugi::xml_node li : RegionItems(f.elem))
        if (XmpTag t; TagOf(li, t)) out.push_back(std::move(t));
    return out;
}

namespace {
// How the image as stored, which an area of another program is of, is turned to be the one shown (w x h): 1 not at
// all, 0 not known. orientation: as the file says (1: it does not, or there is no turn).
int AreaTurn(pugi::xml_node li, uint32_t dimW, uint32_t dimH, int orientation, uint32_t w, uint32_t h)
{
    // Lightroom gives the turn with the area (radians, -pi / 2: orientation 6), and the size as shown.
    const std::string rotation = Field(StructOf(li), kNsMwgRs, "Rotation");
    const auto like = [&](double a, double b) { return std::abs(a / b * h / w - 1) < 0.02; };
    if (orientation > 1) {
        if (rotation.empty() && dimW && dimH && orientation >= 5 && like(dimW, dimH) && !like(dimH, dimW)) return 1;  // as shown
        return orientation;
    }
    if (const double r = std::atof(rotation.c_str()); std::abs(r) > 0.1)
        return std::abs(std::abs(r) - 1.5708) < 0.1 ? (r < 0 ? 6 : 8) : std::abs(std::abs(r) - 3.1416) < 0.1 ? 3 : 0;
    return dimW && dimH && !like(dimW, dimH) ? 0 : 1;
}
// Orientation o of a w x h image, its sizes normalised: an area's place as stored to the one shown, and back.
void TurnArea(int o, bool back, double& x, double& y, double& w, double& h)
{
    double nx = x, ny = y;
    (back ? OrientedToImage : ImageToOriented)(o, 1, 1, x, y, nx, ny);
    x = nx, y = ny;
    if (OrientationSwaps(o)) std::swap(w, h);
}
} // namespace

std::vector<XmpArea> Xmp::Areas(int orientation, uint32_t w, uint32_t h) const
{
    std::vector<XmpArea> out;
    const pugi::xml_node rdf = FindRdf(*doc_);
    const Found f = rdf ? FindProp(rdf, kNsMwgRs, "Regions") : Found{};
    if (!f.elem || !w || !h) return out;
    uint32_t dimW = 0, dimH = 0;
    if (!RegionDims(rdf, dimW, dimH)) dimW = dimH = 0;
    for (const pugi::xml_node li : RegionItems(f.elem)) {
        XmpArea a;
        if (!AreaOf(li, a.x, a.y, a.w, a.h) || !(a.w > 0) || !(a.h > 0) || !OfOthers(li, a.w, a.h)) continue;
        a.type = Utf8ToWide(Field(StructOf(li), kNsMwgRs, "Type"));
        const int turn = AreaTurn(li, dimW, dimH, orientation, w, h);
        if (!turn || a.type == L"Focus" || !CutArea(a.x, a.y, a.w, a.h)) continue;
        TurnArea(turn, false, a.x, a.y, a.w, a.h);
        a.name = Utf8ToWide(Field(StructOf(li), kNsMwgRs, "Name"));
        out.push_back(std::move(a));
    }
    return out;
}

void Xmp::AreasAsShown(int orientation, uint32_t w, uint32_t h)
{
    const pugi::xml_node rdf = FindRdf(*doc_);
    const Found f = rdf ? FindProp(rdf, kNsMwgRs, "Regions") : Found{};
    if (!f.elem || !w || !h) return;
    uint32_t dimW = 0, dimH = 0;
    if (!RegionDims(rdf, dimW, dimH)) dimW = dimH = 0;
    bool any = false;
    for (const pugi::xml_node li : RegionItems(f.elem)) {
        double x, y, rw = 0, rh = 0;
        if (!AreaOf(li, x, y, rw, rh) || !OfOthers(li, rw, rh)) continue;
        const int turn = AreaTurn(li, dimW, dimH, orientation, w, h);
        any = true;
        if (turn > 1) {
            TurnArea(turn, false, x, y, rw, rh);
            PutArea(li, x, y, rw, rh);
        }
        if (turn) DropField(StructOf(li), kNsMwgRs, "Rotation");
    }
    if (any) SetRegionDims(f.elem, w, h);
}

void Xmp::AreasAsStored(int orientation)
{
    const pugi::xml_node rdf = FindRdf(*doc_);
    const Found f = rdf ? FindProp(rdf, kNsMwgRs, "Regions") : Found{};
    if (!f.elem || orientation <= 1) return;
    bool any = false;
    for (const pugi::xml_node li : RegionItems(f.elem)) {
        double x, y, rw = 0, rh = 0;
        if (!AreaOf(li, x, y, rw, rh) || !OfOthers(li, rw, rh)) continue;
        TurnArea(orientation, true, x, y, rw, rh);
        PutArea(li, x, y, rw, rh);
        any = true;
    }
    uint32_t w = 0, h = 0;
    if (any && OrientationSwaps(orientation) && RegionDims(rdf, w, h)) SetRegionDims(f.elem, h, w);  // (the image as stored, as they are)
}

void Xmp::SetTags(const std::vector<XmpTag>& tags, uint32_t w, uint32_t h)
{
    pugi::xml_node rdf = FindRdf(*doc_);
    Found f = FindProp(rdf, kNsMwgRs, "Regions");
    // The regions that are no tags stay, copied in front of them.
    std::vector<pugi::xml_node> keep, had;
    std::vector<XmpTag> was;
    bool others = false;
    if (f.elem)
        for (const pugi::xml_node li : RegionItems(f.elem)) {
            double x, y, rw = 0, rh = 0;
            others |= AreaOf(li, x, y, rw, rh) && OfOthers(li, rw, rh);
            if (XmpTag t; TagOf(li, t)) had.push_back(li), was.push_back(std::move(t));
            else keep.push_back(li);
        }
    // The region each tag had: the one of the same place and label; then, the label or the place changed, the one with
    // the other still; then the one left over when a single tag is too (it was moved, and has no label).
    std::vector<size_t> from(tags.size(), SIZE_MAX);
    std::vector<char> taken(was.size(), 0);
    const auto same = [](const XmpTag& a, const XmpTag& b) {
        return std::abs(a.x - b.x) < 2e-9 && std::abs(a.y - b.y) < 2e-9 && std::abs(a.w - b.w) < 2e-9 && std::abs(a.h - b.h) < 2e-9;
    };
    size_t left = tags.size(), over = had.size();
    for (int pass = 0; pass < 4; ++pass) {
        if (pass == 3 && (left != 1 || over != 1)) break;
        for (size_t i = 0; i < tags.size(); ++i)
            for (size_t k = 0; k < was.size() && from[i] == SIZE_MAX; ++k) {
                const bool place = same(tags[i], was[k]), label = tags[i].label == was[k].label;
                if (taken[k] || tags[i].IsArea() != was[k].IsArea() ||
                    !(pass == 0 ? place && label : pass == 1 ? place : pass == 2 ? label && !tags[i].label.empty() : true))
                    continue;
                from[i] = k;
                taken[k] = 1;
                --left, --over;
            }
    }
    uint32_t dimW = w, dimH = h;
    if (others && !RegionDims(rdf, dimW, dimH)) dimW = dimH = 0;  // what the others' areas are of, as it was: none said, none now
    pugi::xml_node d = f ? f.desc : FirstDesc(rdf);
    if (tags.empty() && keep.empty()) {
        RemoveProp(rdf, kNsMwgRs, "Regions");
        return;
    }
    const std::string mwg = PrefixFor(d, kNsMwgRs, "mwg-rs") + ":", area = PrefixFor(d, kNsArea, "stArea") + ":",
                      dim = PrefixFor(d, kNsDim, "stDim") + ":", r = RdfPrefix(rdf);
    pugi::xml_node regions = f.elem ? d.insert_child_before((mwg + "Regions").c_str(), f.elem) : d.append_child((mwg + "Regions").c_str());
    regions.append_attribute((r + "parseType").c_str()) = "Resource";
    if (dimW && dimH) {
        pugi::xml_node applied = regions.append_child((mwg + "AppliedToDimensions").c_str());
        applied.append_attribute((dim + "w").c_str()) = dimW;
        applied.append_attribute((dim + "h").c_str()) = dimH;
        applied.append_attribute((dim + "unit").c_str()) = "pixel";
    }
    pugi::xml_node bag = regions.append_child((mwg + "RegionList").c_str()).append_child((r + "Bag").c_str());
    for (const pugi::xml_node li : keep) bag.append_copy(li);
    for (size_t i = 0; i < tags.size(); ++i) {
        const XmpTag& t = tags[i];
        if (from[i] != SIZE_MAX) {  // its own region, with what has changed
            const XmpTag& old = was[from[i]];
            pugi::xml_node li = bag.append_copy(had[from[i]]);
            if (!same(t, old)) PutArea(li, t.x, t.y, t.w, t.h);
            if (t.label != old.label) {
                if (t.label.empty()) DropField(StructOf(li), kNsMwgRs, "Name");
                else SetField(StructOf(li), kNsMwgRs, "mwg-rs", "Name", WideToUtf8(t.label));
            }
            continue;
        }
        pugi::xml_node li = bag.append_child((r + "li").c_str());
        li.append_attribute((r + "parseType").c_str()) = "Resource";
        if (!t.label.empty()) li.append_child((mwg + "Name").c_str()).text() = WideToUtf8(t.label).c_str();
        pugi::xml_node a = li.append_child((mwg + "Area").c_str());
        a.append_attribute((area + "x").c_str()) = Number(t.x, 9).c_str();
        a.append_attribute((area + "y").c_str()) = Number(t.y, 9).c_str();
        if (t.IsArea()) {
            a.append_attribute((area + "w").c_str()) = Number(t.w, 9).c_str();
            a.append_attribute((area + "h").c_str()) = Number(t.h, 9).c_str();
        }
        a.append_attribute((area + "unit").c_str()) = "normalized";
    }
    if (f.elem) d.remove_child(f.elem);
}

void Xmp::Touch()
{
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char stamp[40], zone[8];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &local);
    std::strftime(zone, sizeof(zone), "%z", &local);  // +0900
    std::string z = zone;
    if (z.size() == 5) z.insert(3, ":");
    SetSimple(FindRdf(*doc_), kNsXmp, "xmp", "MetadataDate", std::string(stamp) + z);
    if (pugi::xml_node meta = doc_->first_child(); Is(meta, kNsMeta, "xmpmeta")) {
        const std::string tk = std::string(PrefixOf(meta.name())) + ":xmptk";
        if (!meta.attribute(tk.c_str())) meta.append_attribute(tk.c_str());
        meta.attribute(tk.c_str()) = "Deneb";
    }
}

// ---------------------------------------------------------------------------------------------- in the files
namespace {

// Where a file's packet is. at / size: its bytes, when they are stored as they are (else packet holds it);
// unitAt / unitEnd: what holds it (a JPEG segment, a PNG chunk with its CRC, a WebP chunk with its pad byte).
struct Spot {
    bool found = false, inPlace = false;
    size_t at = 0, size = 0, unitAt = 0, unitEnd = 0;
    std::string packet;
};

void JpegSpot(const uint8_t* d, size_t n, Spot& s)
{
    for (size_t p = 2; p + 4 <= n && d[p] == 0xFF;) {
        const uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }  // fill bytes
        if (m == 0xDA || m == 0xD9) break;
        const size_t seg = 2 + size_t(ReadBE16(d + p + 2));
        if (seg < 4 || p + seg > n) break;
        if (m == 0xE1 && seg >= 4 + kJpegXmpIdSize && !std::memcmp(d + p + 4, kJpegXmpId, kJpegXmpIdSize)) {
            s = {true, true, p + 4 + kJpegXmpIdSize, seg - 4 - kJpegXmpIdSize, p, p + seg, {}};
            return;
        }
        p += seg;
    }
}

void PngSpot(const uint8_t* d, size_t n, Spot& s)
{
    if (n < 8 || std::memcmp(d, "\x89PNG\r\n\x1a\n", 8)) return;
    for (size_t p = 8; p + 12 <= n;) {
        const size_t len = ReadBE32(d + p);
        if (len > n - p - 12) break;
        const uint8_t* type = d + p + 4;
        const uint8_t* data = d + p + 8;
        if (!std::memcmp(type, "IEND", 4)) break;
        if (!std::memcmp(type, "iTXt", 4) && len > sizeof(kPngXmpKeyword) + 3 && !std::memcmp(data, kPngXmpKeyword, sizeof(kPngXmpKeyword))) {
            // keyword NUL, compression flag, method, language NUL, translated keyword NUL, text
            size_t q = sizeof(kPngXmpKeyword);
            const bool compressed = data[q] != 0;
            q += 2;
            const uint8_t* lang = static_cast<const uint8_t*>(std::memchr(data + q, 0, len - q));
            if (!lang) break;
            q = size_t(lang - data) + 1;
            const uint8_t* trans = q < len ? static_cast<const uint8_t*>(std::memchr(data + q, 0, len - q)) : nullptr;
            if (!trans) break;
            q = size_t(trans - data) + 1;
            s.found = true;
            s.unitAt = p;
            s.unitEnd = p + 12 + len;
            if (!compressed) {
                s.inPlace = true;
                s.at = p + 8 + q;
                s.size = len - q;
            } else {
                uLongf out = uLongf(std::max<size_t>(len * 8, 4096));
                for (int tries = 0; tries < 6; ++tries, out *= 4) {
                    s.packet.resize(out);
                    const int r = uncompress(reinterpret_cast<Bytef*>(s.packet.data()), &out, data + q, uLong(len - q));
                    if (r == Z_OK) { s.packet.resize(out); break; }
                    if (r != Z_BUF_ERROR) { s.packet.clear(); break; }
                }
            }
            return;
        }
        p += 12 + len;
    }
}

void WebpSpot(const uint8_t* d, size_t n, Spot& s)
{
    if (n < 12 || std::memcmp(d, "RIFF", 4) || std::memcmp(d + 8, "WEBP", 4)) return;
    for (size_t p = 12; p + 8 <= n;) {
        const size_t len = ReadLE32(d + p + 4);
        if (len > n - p - 8) break;
        if (!std::memcmp(d + p, "XMP ", 4)) {
            s = {true, true, p + 8, len, p, p + 8 + len + (len & 1), {}};
            return;
        }
        p += 8 + len + (len & 1);
    }
}

// TIFF: tag 700 (XMLPacket) of the first directory. raw: also the camera RAWs on TIFF's structure with a magic of
// their own (Olympus "RO" / "RS", Panasonic "U").
void TiffSpot(const uint8_t* d, size_t n, Spot& s, bool raw = false)
{
    if (n < 16) return;
    const bool le = d[0] == 'I';
    const auto u16 = [&](size_t o) { return le ? ReadLE16(d + o) : ReadBE16(d + o); };
    const auto u32 = [&](size_t o) { return le ? ReadLE32(d + o) : ReadBE32(d + o); };
    const auto u64 = [&](size_t o) { return le ? (uint64_t(ReadLE32(d + o + 4)) << 32) | ReadLE32(d + o) : (uint64_t(ReadBE32(d + o)) << 32) | ReadBE32(d + o + 4); };
    const uint16_t magic = u16(2);
    const bool big = magic == 43;
    if (magic != 42 && !big && !(raw && le && (magic == 0x4F52 || magic == 0x5352 || magic == 0x0055))) return;
    const uint64_t ifd = big ? u64(8) : u32(4);
    const size_t entry = big ? 20 : 12, inlineBytes = big ? 8 : 4;
    if (ifd + (big ? 8 : 2) > n) return;
    const uint64_t count = big ? u64(size_t(ifd)) : u16(size_t(ifd));
    const size_t first = size_t(ifd) + (big ? 8 : 2);
    for (uint64_t i = 0; i < count && first + (i + 1) * entry <= n; ++i) {
        const size_t e = first + size_t(i) * entry;
        if (u16(e) != 700) continue;
        const uint16_t type = u16(e + 2);
        if (type != 1 && type != 7 && type != 2) return;  // BYTE, UNDEFINED (ASCII seen too)
        const uint64_t bytes = big ? u64(e + 4) : u32(e + 4);
        const uint64_t at = bytes <= inlineBytes ? e + (big ? 12 : 8) : (big ? u64(e + 12) : u32(e + 8));
        if (at > n || bytes > n - at) return;
        s.found = true;
        s.inPlace = bytes > inlineBytes;
        s.at = size_t(at);
        s.size = size_t(bytes);
        return;
    }
}

// JPEG 2000 (JP2 / JPH): a top-level uuid box with XMP's UUID.
void Jp2Spot(const uint8_t* d, size_t n, Spot& s)
{
    for (size_t q = 0; q + 8 <= n;) {
        uint64_t len = ReadBE32(d + q);
        size_t hdr = 8;
        if (len == 1) {
            if (q + 16 > n) return;
            len = (uint64_t(ReadBE32(d + q + 8)) << 32) | ReadBE32(d + q + 12);
            hdr = 16;
        } else if (len == 0) {
            len = n - q;
        }
        if (len < hdr || len > n - q) return;
        if (!std::memcmp(d + q + 4, "uuid", 4) && len >= hdr + 16 && !std::memcmp(d + q + hdr, kJp2XmpUuid, 16)) {
            s.found = true;
            s.packet.assign(reinterpret_cast<const char*>(d + q + hdr + 16), size_t(len - hdr - 16));
            return;
        }
        q += size_t(len);
    }
}

Spot FindSpot(const uint8_t* d, size_t n, FileFormat f)
{
    Spot s;
    switch (f) {
    case FileFormat::JPEG: JpegSpot(d, n, s); break;
    case FileFormat::PNG: PngSpot(d, n, s); break;
    case FileFormat::WEBP: WebpSpot(d, n, s); break;
    case FileFormat::TIFF: TiffSpot(d, n, s); break;
    case FileFormat::J2KBox: Jp2Spot(d, n, s); break;
    case FileFormat::AVIF: s.found = AvifXmp(d, n, s.packet); break;
    case FileFormat::HEIF: s.found = HeifXmp(d, n, s.packet); break;
    case FileFormat::JXL: s.found = JxlXmp(d, n, s.packet); break;
    default: break;
    }
    return s;
}

std::string PacketOf(const uint8_t* d, const Spot& s)
{
    if (!s.found) return {};
    return s.inPlace || s.packet.empty() ? std::string(reinterpret_cast<const char*>(d + s.at), s.size) : s.packet;
}

// A camera RAW's own packet (only read: Deneb never writes into a RAW): tag 700 of the first directory of the
// TIFF-like ones (CR2, NEF, ARW, DNG, PEF, ORF, RW2, ...), a top-level XMP uuid box of CR3 (ISO BMFF, as JPEG 2000
// keeps it).
std::string RawPacket(const uint8_t* d, size_t n)
{
    Spot s;
    if (n >= 16 && (d[0] == 'I' || d[0] == 'M') && d[1] == d[0]) TiffSpot(d, n, s, true);
    else if (n >= 16 && !std::memcmp(d + 4, "ftyp", 4)) Jp2Spot(d, n, s);
    return PacketOf(d, s);
}

// ---------------------------------------------------------------------------------------------- sidecars
// path with ".xmp" in place of its extension (name.xmp); empty when it has none.
std::wstring StemSidecar(const std::wstring& path)
{
    const size_t dot = path.find_last_of(L'.'), slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return {};
    return path.substr(0, dot) + L".xmp";
}

// Whether another file beside path has its name with another extension (sidecars left out) and is what want says.
template <class F>
bool Beside(const std::wstring& path, F want)
{
    const std::wstring dir = DirectoryOf(path), stem = StemOf(path), self = FileNameOf(path);
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileExW(((dir.empty() ? std::wstring() : dir + L"\\") + stem + L".*").c_str(), FindExInfoBasic, &fd,
                                      FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool hit = false;
    do {
        const std::wstring name = fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!_wcsicmp(name.c_str(), self.c_str()) || _wcsicmp(StemOf(name).c_str(), stem.c_str()) || ExtensionOf(name) == L"xmp") continue;
        hit = want(name);
    } while (!hit && FindNextFileW(h, &fd));
    FindClose(h);
    return hit;
}
bool RawBeside(const std::wstring& path) { return Beside(path, [](const std::wstring& name) { return IsRawFileName(name); }); }
bool AnyBeside(const std::wstring& path) { return Beside(path, [](const std::wstring&) { return true; }); }

uint64_t WrittenAt(const std::wstring& path)  // FILETIME of its last write; 0: no such file
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    return std::max<uint64_t>(1, (uint64_t(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime);
}

bool WriteText(const std::wstring& path, const std::string& s, std::string& err)
{
    return WriteFileSafely(path, err, [&](const std::wstring& tmp) { return WriteWholeFile(tmp, s.data(), s.size(), err); });
}

// xmp into path's sidecars: Deneb's own fields into each there (Update), or the whole of it (Replace); a new one
// when there is none.
bool WriteSidecars(const std::wstring& path, const Xmp& xmp, XmpWrite how, std::string& err)
{
    const std::vector<std::wstring> there = XmpSidecarsOf(path);
    if (there.empty()) return WriteText(XmpSidecarOf(path), xmp.Serialize(0), err);
    bool ok = true;
    for (const std::wstring& side : there) {
        std::string s;
        Buffer b;
        std::string e;
        Xmp now;
        if (how == XmpWrite::Update && ReadWholeFile(side, b, e) && now.Parse(std::string(reinterpret_cast<const char*>(b.data()), b.size()))) {
            now.TakeOwnFields(xmp);
            now.Touch();
            s = now.Serialize(0);
        } else {
            s = xmp.Serialize(0);  // unreadable as XMP: written anew
        }
        if (!WriteText(side, s, e)) {
            ok = false;
            err = e;
        }
    }
    return ok;
}

} // namespace

std::vector<std::wstring> XmpSidecarsOf(const std::wstring& path)
{
    std::vector<std::pair<uint64_t, std::wstring>> there;
    const std::wstring own = path + L".xmp", stem = StemSidecar(path);
    if (const uint64_t t = WrittenAt(own)) there.push_back({t, own});
    if (!stem.empty())
        if (const uint64_t t = WrittenAt(stem); t && (IsRawFileName(path) || !RawBeside(path))) there.push_back({t, stem});
    std::stable_sort(there.begin(), there.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::wstring> out;
    for (auto& [t, name] : there) out.push_back(std::move(name));
    return out;
}

std::wstring XmpSidecarOf(const std::wstring& path)
{
    const std::vector<std::wstring> there = XmpSidecarsOf(path);
    if (!there.empty()) return there.front();
    const std::wstring stem = StemSidecar(path);
    return IsRawFileName(path) && !stem.empty() ? stem : path + L".xmp";
}

bool HasXmpSidecar(const std::wstring& path) { return !XmpSidecarsOf(path).empty(); }

bool ReadXmpSidecar(const std::wstring& path, std::string& out, std::wstring* from)
{
    const std::vector<std::wstring> names = XmpSidecarsOf(path);
    for (size_t i = 0; i < names.size(); ++i) {
        Buffer b;
        std::string err;
        if (!ReadWholeFile(names[i], b, err)) continue;
        out.assign(reinterpret_cast<const char*>(b.data()), b.size());
        if (from) *from = names[i];
        // The other (older) sidecar's adjustment and point tags where this one has none.
        Xmp x;
        if (i + 1 < names.size() && x.Parse(out)) {
            AdjustSet set;
            if (x.Adjustment(set) && !x.Tags().empty()) return true;
            const std::string before = x.Serialize(0);
            for (size_t j = i + 1; j < names.size(); ++j) {
                Buffer ob;
                Xmp older;
                if (ReadWholeFile(names[j], ob, err) && older.Parse(std::string(reinterpret_cast<const char*>(ob.data()), ob.size())))
                    x.FillOwnFields(older);
            }
            if (std::string after = x.Serialize(0); after != before) out = std::move(after);
        }
        return true;
    }
    return false;
}

namespace {

bool WriteAt(const std::wstring& path, uint64_t at, const void* data, size_t n, std::string& err)
{
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "cannot open the file for writing";
        return false;
    }
    LARGE_INTEGER pos;
    pos.QuadPart = LONGLONG(at);
    DWORD wrote = 0;
    const bool ok = SetFilePointerEx(h, pos, nullptr, FILE_BEGIN) && WriteFile(h, data, DWORD(n), &wrote, nullptr) && wrote == n;
    CloseHandle(h);
    if (!ok) err = "cannot write the file";
    return ok;
}

// A piece of the file written again: bytes of the file as it is (from, size), or new bytes.
struct Piece {
    size_t from = 0, size = 0;
    std::string bytes;
    bool own = false;
};
Piece Keep(size_t from, size_t to) { return {from, to - from, {}, false}; }
Piece Own(std::string s) { Piece p; p.size = s.size(); p.bytes = std::move(s); p.own = true; return p; }

bool WritePieces(const std::wstring& path, size_t expectSize, const std::vector<Piece>& pieces, std::string& err)
{
    return WriteFileSafely(path, err, [&](const std::wstring& tmp) {
        MappedFile f(path);  // closed again before the file is replaced
        if (!f.data || f.size != expectSize) {
            err = "the file changed while it was being written";
            return false;
        }
        const HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            err = "cannot create the temporary file";
            return false;
        }
        bool ok = true;
        for (const Piece& p : pieces) {
            const uint8_t* src = p.own ? reinterpret_cast<const uint8_t*>(p.bytes.data()) : f.data + p.from;
            for (size_t done = 0; ok && done < p.size;) {
                const DWORD chunk = DWORD(std::min<size_t>(p.size - done, size_t(64) << 20));
                DWORD wrote = 0;
                ok = WriteFile(h, src + done, chunk, &wrote, nullptr) && wrote == chunk;
                done += chunk;
            }
        }
        CloseHandle(h);
        if (!ok) err = "cannot write the temporary file";
        return ok;
    });
}

std::string BE32(uint32_t v) { return {char(v >> 24), char(v >> 16), char(v >> 8), char(v)}; }
std::string LE32(uint32_t v) { return {char(v), char(v >> 8), char(v >> 16), char(v >> 24)}; }

// The pieces of a JPEG, PNG or WebP file (d, n) with packet as its XMP in place of what it had (null: without
// XMP); false (err) when it cannot be.
bool JpegPieces(const uint8_t* d, size_t n, const Spot& s, const std::string* packet, std::vector<Piece>& pieces, std::string& err)
{
    std::string seg;
    if (packet) {
        if (2 + kJpegXmpIdSize + packet->size() > 65535) {
            err = "the XMP is larger than a JPEG segment holds (64 KB)";
            return false;
        }
        const size_t len = 2 + kJpegXmpIdSize + packet->size();
        seg = {char(0xFF), char(0xE1), char(len >> 8), char(len)};
        seg.append(kJpegXmpId, kJpegXmpIdSize);
        seg += *packet;
    }
    size_t at = 2, after = 2;
    if (s.found) {
        at = s.unitAt;
        after = s.unitEnd;
    } else {  // after the leading APP0 (JFIF) and APP1 (Exif) segments
        for (size_t p = 2; p + 4 <= n && d[p] == 0xFF;) {
            const uint8_t m = d[p + 1];
            const size_t segLen = 2 + size_t(ReadBE16(d + p + 2));
            if (p + segLen > n || !(m == 0xE0 || (m == 0xE1 && segLen >= 10 && !std::memcmp(d + p + 4, "Exif\0\0", 6)))) break;
            p += segLen;
            at = after = p;
        }
    }
    pieces = {Keep(0, at), Own(std::move(seg)), Keep(after, n)};
    return true;
}

bool PngPieces(const uint8_t* d, size_t n, const Spot& s, const std::string* packet, std::vector<Piece>& pieces, std::string& err)
{
    std::string chunk;
    if (packet) {
        std::string data(kPngXmpKeyword, sizeof(kPngXmpKeyword));  // keyword and its NUL
        data += std::string("\0\0\0\0", 4);                        // not compressed, method, no language, no translation
        data += *packet;
        chunk = BE32(uint32_t(data.size())) + "iTXt" + data;
        chunk += BE32(uint32_t(crc32(0, reinterpret_cast<const Bytef*>(chunk.data() + 4), uInt(chunk.size() - 4))));
    }
    size_t at = 0, after = 0;
    if (s.found) {
        at = s.unitAt;
        after = s.unitEnd;
    } else {  // before the first IDAT
        for (size_t p = 8; p + 12 <= n;) {
            const size_t len = ReadBE32(d + p);
            if (!std::memcmp(d + p + 4, "IDAT", 4) || !std::memcmp(d + p + 4, "IEND", 4) || len > n - p - 12) {
                at = after = p;
                break;
            }
            p += 12 + len;
        }
        if (!at) {
            err = "not a PNG file Deneb can write into";
            return false;
        }
    }
    pieces = {Keep(0, at), Own(std::move(chunk)), Keep(after, n)};
    return true;
}

bool WebpPieces(const uint8_t* d, size_t n, const std::string* packet, std::vector<Piece>& pieces, std::string& err)
{
    struct Chunk { size_t at, total; };
    std::vector<Chunk> chunks;
    size_t vp8x = SIZE_MAX, image = SIZE_MAX;
    for (size_t p = 12; p + 8 <= n;) {
        const size_t len = ReadLE32(d + p + 4);
        if (len > n - p - 8) break;
        const size_t total = 8 + len + (len & 1);
        if (!std::memcmp(d + p, "VP8X", 4)) vp8x = chunks.size();
        if ((!std::memcmp(d + p, "VP8 ", 4) || !std::memcmp(d + p, "VP8L", 4)) && image == SIZE_MAX) image = chunks.size();
        if (std::memcmp(d + p, "XMP ", 4)) chunks.push_back({p, std::min(total, n - p)});
        p += total;
    }
    pieces.clear();
    pieces.push_back(Own(""));  // the RIFF header, once the size is known
    if (vp8x == SIZE_MAX && packet) {
        // A simple file: VP8X first, with the canvas the bitstream gives (and the alpha a lossless one says it has).
        if (image == SIZE_MAX) {
            err = "not a WebP file Deneb can write into";
            return false;
        }
        const uint8_t* b = d + chunks[image].at + 8;
        const size_t blen = chunks[image].total - 8;
        uint32_t w = 0, h = 0, flags = 0x04;
        if (!std::memcmp(d + chunks[image].at, "VP8 ", 4) && blen >= 10 && b[3] == 0x9D && b[4] == 0x01 && b[5] == 0x2A) {
            w = ReadLE16(b + 6) & 0x3FFF;
            h = ReadLE16(b + 8) & 0x3FFF;
        } else if (blen >= 5 && b[0] == 0x2F) {
            const uint32_t bits = ReadLE32(b + 1);
            w = (bits & 0x3FFF) + 1;
            h = ((bits >> 14) & 0x3FFF) + 1;
            if ((bits >> 28) & 1) flags |= 0x10;
        }
        if (!w || !h) {
            err = "not a WebP file Deneb can write into";
            return false;
        }
        std::string x = "VP8X" + LE32(10) + std::string(1, char(flags)) + std::string(3, '\0');
        x += {char((w - 1) & 0xFF), char(((w - 1) >> 8) & 0xFF), char(((w - 1) >> 16) & 0xFF)};
        x += {char((h - 1) & 0xFF), char(((h - 1) >> 8) & 0xFF), char(((h - 1) >> 16) & 0xFF)};
        pieces.push_back(Own(std::move(x)));
    }
    for (size_t i = 0; i < chunks.size(); ++i) {
        if (i == vp8x) {
            std::string x(reinterpret_cast<const char*>(d + chunks[i].at), chunks[i].total);
            if (x.size() > 8) x[8] = char(packet ? uint8_t(x[8]) | 0x04 : uint8_t(x[8]) & ~0x04);  // the XMP flag
            pieces.push_back(Own(std::move(x)));
        } else {
            pieces.push_back(Keep(chunks[i].at, chunks[i].at + chunks[i].total));
        }
    }
    if (packet) {
        std::string chunk = "XMP " + LE32(uint32_t(packet->size())) + *packet;
        if (packet->size() & 1) chunk += '\0';
        pieces.push_back(Own(std::move(chunk)));
    }
    size_t total = 0;
    for (const Piece& p : pieces) total += p.size;
    pieces[0] = Own("RIFF" + LE32(uint32_t(total + 12 - 8)) + "WEBP");
    return true;
}

bool XmpPieces(FileFormat f, const uint8_t* d, size_t n, const Spot& s, const std::string* packet, std::vector<Piece>& pieces, std::string& err)
{
    switch (f) {
    case FileFormat::JPEG: return JpegPieces(d, n, s, packet, pieces, err);
    case FileFormat::PNG: return PngPieces(d, n, s, packet, pieces, err);
    case FileFormat::WEBP: return WebpPieces(d, n, packet, pieces, err);
    default: err = "not a JPEG, PNG or WebP file"; return false;
    }
}

// A new packet: with room to change it in place later (a JPEG's segment holds at most 64 KB).
std::string NewPacket(const Xmp& xmp, FileFormat f)
{
    std::string packet = xmp.Serialize(kNewPadding);
    if (f == FileFormat::JPEG && 2 + kJpegXmpIdSize + packet.size() > 65535) packet = xmp.Serialize(0);
    return packet;
}

FileFormat FormatOf(const std::wstring& path)
{
    MappedFile f(path);
    return f.data ? DetectFormat(f.data, f.size, ExtensionOf(path)) : FileFormat::Unknown;
}

} // namespace

bool EmbedXmp(Buffer& file, const Xmp* xmp, std::string& err)
{
    const FileFormat f = DetectFormat(file.data(), file.size(), L"");
    if (f != FileFormat::JPEG && f != FileFormat::PNG && f != FileFormat::WEBP) {
        err = "not a JPEG, PNG or WebP file";
        return false;
    }
    const Spot s = FindSpot(file.data(), file.size(), f);
    if (!xmp && !s.found) return true;
    std::string packet;
    if (xmp) {
        Xmp stamped = *xmp;
        stamped.Touch();
        packet = NewPacket(stamped, f);
    }
    std::vector<Piece> pieces;
    if (!XmpPieces(f, file.data(), file.size(), s, xmp ? &packet : nullptr, pieces, err)) return false;
    size_t total = 0;
    for (const Piece& p : pieces) total += p.size;
    Buffer out(total);
    size_t at = 0;
    for (const Piece& p : pieces) {
        if (p.size) std::memcpy(out.data() + at, p.own ? reinterpret_cast<const uint8_t*>(p.bytes.data()) : file.data() + p.from, p.size);
        at += p.size;
    }
    file = std::move(out);
    return true;
}

std::string FindXmpPacket(const uint8_t* data, size_t size, const std::wstring& name)
{
    if (!data || !size) return {};
    return PacketOf(data, FindSpot(data, size, DetectFormat(data, size, ExtensionOf(name))));
}

// A file that keeps its XMP inside, with a sidecar as well: Deneb writes into both, and the file's own packet stays
// the one read, with the newer sidecar's rating and label (its adjustment and point tags are Deneb's, in the file too).
bool TakeNewerSidecar(const std::wstring& path, std::string& packet, std::wstring* from)
{
    const std::vector<std::wstring> there = XmpSidecarsOf(path);
    if (there.empty() || WrittenAt(there.front()) <= WrittenAt(path)) return false;
    std::string side;
    std::wstring name;
    if (!ReadXmpSidecar(path, side, &name)) return false;
    Xmp own, newer;
    if (!own.Parse(packet) || !newer.Parse(side)) return false;
    const std::string before = own.Serialize(0);
    own.SetRating(newer.Rating());  // with MicrosoftPhoto:Rating, which other programs' sidecars leave out
    if (const std::wstring label = newer.Label(); label != own.Label()) own.SetLabel(label);
    if (std::string after = own.Serialize(0); after != before) packet = std::move(after);
    if (from) *from = name;
    return true;
}

std::string XmpOfFile(const uint8_t* data, size_t size, const std::wstring& path, const std::wstring& name, std::wstring* sidecar,
                      bool* sidecarLater)
{
    if (sidecar) sidecar->clear();
    if (sidecarLater) *sidecarLater = false;
    const bool raw = data && size && DetectFormat(data, size, ExtensionOf(name)) == FileFormat::RAW;
    std::string p;
    if (!raw && (p = FindXmpPacket(data, size, name), !p.empty())) {
        if (sidecarLater) *sidecarLater = true;
        else TakeNewerSidecar(path, p, sidecar);
        return p;
    }
    if (ReadXmpSidecar(path, p, sidecar)) return p;
    return raw ? RawPacket(data, size) : std::string();
}

std::string ReadXmpPacket(const std::wstring& path, bool* sidecar)
{
    MappedFile f(path);
    std::wstring side;
    std::string p = XmpOfFile(f.data, f.size, path, path, &side);
    if (sidecar) *sidecar = !side.empty();
    if (f.data && (!side.empty() || p.empty())) TakeFitsTags(f.data, f.size, p);
    return p;
}

void TakeFitsTags(const uint8_t* data, size_t size, std::string& packet)
{
    std::vector<FitsTag> fits;
    uint32_t w = 0, h = 0;
    if (!ReadFitsTags(data, size, fits, w, h)) return;
    Xmp xmp;
    if (!packet.empty()) xmp.Parse(packet);
    std::vector<XmpTag> tags;
    for (FitsTag& t : fits) tags.push_back({t.x, t.y, std::move(t.label), t.w, t.h});
    xmp.SetTags(tags, w, h);
    packet = xmp.Serialize(0);
}

void CarrySidecar(const std::wstring& from, const std::wstring& to, bool copy)
{
    for (const std::wstring& side : XmpSidecarsOf(from)) {
        const bool stem = _wcsicmp(side.c_str(), (from + L".xmp").c_str()) != 0;  // name.xmp
        // name.xmp read by another file too: another RAW of that name; for a file that is no RAW, any other.
        const bool shared = stem && (IsRawFileName(from) ? RawBeside(from) : AnyBeside(from));
        if (to.empty()) {  // to the Recycle Bin with its file
            if (shared) continue;
            std::wstring list = side + L'\0';  // double NUL ended
            SHFILEOPSTRUCTW op{};
            op.wFunc = FO_DELETE;
            op.pFrom = list.c_str();
            op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
            SHFileOperationW(&op);
            continue;
        }
        const std::wstring toStem = StemSidecar(to);
        const std::wstring target = stem && !toStem.empty() ? toStem : to + L".xmp";
        if (copy || shared) CopyFileW(side.c_str(), target.c_str(), FALSE);
        else MoveFileExW(side.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED);
    }
}

bool XmpInsideFile(const std::wstring& path)
{
    const std::wstring e = ExtensionOf(path);
    return e == L"jpg" || e == L"jpeg" || e == L"jpe" || e == L"jfif" || e == L"png" || e == L"webp" || e == L"tif" || e == L"tiff";
}

XmpWriter::XmpWriter(Done done) : done_(std::move(done)), thread_([this] { Run(); }) {}

XmpWriter::~XmpWriter()
{
    {
        std::lock_guard lk(m_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void XmpWriter::Put(const std::wstring& path, const Xmp& xmp)
{
    {
        std::lock_guard lk(m_);
        queue_.insert_or_assign(ToLower(path), std::pair{path, xmp});
    }
    cv_.notify_all();
}

bool XmpWriter::Pending(const std::wstring& path) const
{
    const std::wstring key = ToLower(path);
    std::lock_guard lk(m_);
    return busy_ == key || queue_.count(key);
}

void XmpWriter::Wait(const std::wstring& path)
{
    const std::wstring key = ToLower(path);
    std::unique_lock lk(m_);
    idle_.wait(lk, [&] { return key.empty() ? queue_.empty() && busy_.empty() : busy_ != key && !queue_.count(key); });
}

void XmpWriter::Run()
{
    std::unique_lock lk(m_);
    for (;;) {
        cv_.wait(lk, [&] { return stop_ || !queue_.empty(); });
        if (queue_.empty()) return;  // stopping, and everything is written
        auto node = queue_.extract(queue_.begin());
        busy_ = node.key();
        lk.unlock();
        std::string err;
        bool ok = false;
        try {
            ok = WriteXmp(node.mapped().first, node.mapped().second, err);
        } catch (...) {
            err = "out of memory";
        }
        // Explorer asks again what the file's badge is (an overlay of DenebThumb.dll): a sidecar's change leaves the
        // file itself untouched, so it would not know.
        if (ok) SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, node.mapped().first.c_str(), nullptr);
        if (done_) done_(node.mapped().first, ok, err);
        lk.lock();
        busy_.clear();
        idle_.notify_all();
    }
}

namespace {
bool IsFitsName(const std::wstring& path)
{
    const std::wstring e = ExtensionOf(path);
    return e == L"fit" || e == L"fits" || e == L"fts" || e == L"fz";
}

// xmp into the file's own packet: the whole of it, or (ownOnly) Deneb's own fields, the rest of that packet kept.
bool WriteInside(const std::wstring& path, FileFormat format, const Xmp& given, bool ownOnly, std::string& err)
{
    Xmp xmp = given;
    Spot s;
    size_t n = 0;
    std::string inPlace;
    uint32_t crc = 0;
    std::vector<Piece> pieces;  // a new copy of the file: written once this mapping is closed (a file still mapped
    {                           // is not replaced: Windows leaves it beside, as name~RF....TMP)
        MappedFile f(path);
        if (!f.data) {
            err = "cannot open the file";
            return false;
        }
        n = f.size;
        if (ownOnly) {
            Xmp own;
            if (const std::string p = FindXmpPacket(f.data, f.size, path); p.empty() || !own.Parse(p)) own = Xmp();
            own.TakeOwnFields(given);
            own.SetRating(given.Rating());
            own.Touch();
            xmp = own;
        }
        s = FindSpot(f.data, f.size, format);
        if (s.found && s.inPlace) inPlace = xmp.SerializeTo(s.size);
        if (!inPlace.empty() && format == FileFormat::PNG) {  // the chunk's CRC: its type and data, with the new text
            crc = uint32_t(crc32(0, f.data + s.unitAt + 4, uInt(s.at - s.unitAt - 4)));
            crc = uint32_t(crc32(crc, reinterpret_cast<const Bytef*>(inPlace.data()), uInt(inPlace.size())));
        }
        if (inPlace.empty() && format != FileFormat::TIFF) {
            const std::string packet = NewPacket(xmp, format);
            if (!XmpPieces(format, f.data, f.size, s, &packet, pieces, err)) return false;
        }
    }
    if (!pieces.empty()) return WritePieces(path, n, pieces, err);
    if (inPlace.empty()) return TiffWriteXmp(path, xmp.Serialize(kNewPadding), err);  // a new first directory
    if (!WriteAt(path, s.at, inPlace.data(), inPlace.size(), err)) return false;
    if (format == FileFormat::PNG) {
        const std::string c = BE32(crc);
        return WriteAt(path, s.unitEnd - 4, c.data(), 4, err);
    }
    (void)n;
    return true;
}
} // namespace

bool WriteXmp(const std::wstring& path, const Xmp& xmpIn, std::string& err, XmpWrite how)
{
    Xmp xmp = xmpIn;
    xmp.Touch();
    if (IsFitsName(path)) {
        // The point tags into the file's REGION table; what else there is (a rating, an adjustment, ...) into the
        // sidecar, which is not made for nothing.
        std::vector<FitsTag> tags;
        for (XmpTag& t : xmp.Tags()) tags.push_back({t.x, t.y, std::move(t.label), t.w, t.h});
        uint32_t w = 0, h = 0;
        const FitsTagsWrite r = WriteFitsTags(path, tags, w, h, err);
        if (r == FitsTagsWrite::Failed) return false;
        if (r == FitsTagsWrite::Written) {
            xmp.SetTags({}, w, h);
            if (xmp.Bare() && !HasXmpSidecar(path)) return true;
            return WriteSidecars(path, xmp, how, err);
        }
        err.clear();
    }
    const FileFormat format = XmpInsideFile(path) ? FormatOf(path) : FileFormat::Unknown;
    if (format != FileFormat::JPEG && format != FileFormat::PNG && format != FileFormat::WEBP && format != FileFormat::TIFF)
        return WriteSidecars(path, xmp, how, err);
    // A sidecar beside it is another program's (darktable and LightCraft never write into a JPEG and keep its rating
    // and label there): Deneb's own fields go into each as well, and (Update) into the file's own packet rather than
    // the one given, which is the sidecar's when the file has none.
    if (!HasXmpSidecar(path)) return WriteInside(path, format, xmp, false, err);
    return WriteInside(path, format, xmp, how == XmpWrite::Update, err) && WriteSidecars(path, xmp, XmpWrite::Update, err);
}

} // namespace deneb
