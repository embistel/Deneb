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
    return std::isfinite(x) && std::isfinite(y);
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

// Camera Raw / Lightroom develop settings (crs:): the version, a crop, and whether they are already in the pixels (an
// exported or rendered image) or only kept in the XMP (a raw file's sidecar, or settings other programs do not see).
std::wstring DevelopText(pugi::xml_node rdf)
{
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
struct AdjustField {
    const char* name;
    int Adjust::*member;
    int lo, hi;
};
constexpr AdjustField kAdjustFields[] = {
    {"Brightness", &Adjust::brightness, -100, 100}, {"Contrast", &Adjust::contrast, -100, 100},
    {"Highlights", &Adjust::highlights, -100, 100}, {"Shadows", &Adjust::shadows, -100, 100},
    {"Red", &Adjust::red, -100, 100},               {"Green", &Adjust::green, -100, 100},
    {"Blue", &Adjust::blue, -100, 100},             {"Hue", &Adjust::hue, -180, 180},
    {"Saturation", &Adjust::saturation, -100, 100}, {"Exposure", &Adjust::exposure, -100, 100},
    {"Gamma", &Adjust::gamma, -100, 100},
};
constexpr const char* kCurveNames[kCurveCount] = {"Curve", "CurveRed", "CurveGreen", "CurveBlue"};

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
    if (stars == 0) {
        RemoveProp(rdf, kNsXmp, "Rating");
        RemoveProp(rdf, kNsMsPhoto, "Rating");
        return;
    }
    SetSimple(rdf, kNsXmp, "xmp", "Rating", std::to_string(stars));
    static const int kPercent[6] = {0, 1, 25, 50, 75, 99};
    if (stars > 0) SetSimple(rdf, kNsMsPhoto, "MicrosoftPhoto", "Rating", std::to_string(kPercent[stars]));
    else RemoveProp(rdf, kNsMsPhoto, "Rating");
}

std::vector<XmpLine> Xmp::Describe() const
{
    pugi::xml_node rdf = FindRdf(*doc_);
    std::vector<XmpLine> out;
    if (!rdf) return out;
    const auto add = [&](const wchar_t* label, const std::string& v) {
        if (!v.empty()) out.push_back({label, Utf8ToWide(v)});
    };
    add(L"Label", Get1(rdf, kNsXmp, "Label"));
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
    // Named regions with an area (faces, pets, ...): the points are Deneb's tags, shown apart.
    if (Found f = FindProp(rdf, kNsMwgRs, "Regions"); f.elem) {
        std::vector<std::string> names;
        for (const pugi::xml_node li : RegionItems(f.elem)) {
            double x, y, w = 0, h = 0;
            if (AreaOf(li, x, y, w, h) && w <= 0 && h <= 0) continue;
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
        const pugi::xml_node area = StructOf(Child(StructOf(li), kNsMwgRs, "Area"));
        SetField(area, kNsArea, "stArea", "x", Number(x, 9));
        SetField(area, kNsArea, "stArea", "y", Number(y, 9));
        if (rw > 0 || !Field(area, kNsArea, "w").empty()) SetField(area, kNsArea, "stArea", "w", Number(rw, 9));
        if (rh > 0 || !Field(area, kNsArea, "h").empty()) SetField(area, kNsArea, "stArea", "h", Number(rh, 9));
    }
    if (RegionItems(f.elem).empty()) {
        RemoveProp(rdf, kNsMwgRs, "Regions");
        return;
    }
    if (const pugi::xml_node dims = Child(StructOf(f.elem), kNsMwgRs, "AppliedToDimensions")) {
        SetField(StructOf(dims), kNsDim, "stDim", "w", std::to_string(w));
        SetField(StructOf(dims), kNsDim, "stDim", "h", std::to_string(h));
    }
}

void Xmp::DropPixelFields()
{
    pugi::xml_node rdf = FindRdf(*doc_);
    for (const char* name : {"Orientation", "ImageWidth", "ImageLength"}) RemoveProp(rdf, kNsTiff, name);
    for (const char* name : {"PixelXDimension", "PixelYDimension"}) RemoveProp(rdf, kNsExif, name);
}

bool Xmp::Adjustment(AdjustSet& out) const
{
    out = {};
    pugi::xml_node rdf = FindRdf(*doc_);
    if (!rdf) return false;
    for (const AdjustField& f : kAdjustFields)
        if (const std::string v = Get1(rdf, kNsDeneb, f.name); !v.empty()) out.base.*f.member = std::clamp(std::atoi(v.c_str()), f.lo, f.hi);
    for (uint32_t c = 0; c < kCurveCount; ++c)
        if (const std::string v = Get1(rdf, kNsDeneb, kCurveNames[c]); !v.empty()) {
            Curve curve;
            if (ParseCurve(Utf8ToWide(v), curve) && !curve.IsIdentity()) out.curves[c] = curve;
        }
    return !out.Empty();
}

void Xmp::SetAdjustment(const AdjustSet& set)
{
    pugi::xml_node rdf = FindRdf(*doc_);
    for (const AdjustField& f : kAdjustFields) {
        const int v = set.base.*f.member;
        if (v) SetSimple(rdf, kNsDeneb, "deneb", f.name, std::to_string(v));
        else RemoveProp(rdf, kNsDeneb, f.name);
    }
    for (uint32_t c = 0; c < kCurveCount; ++c) {
        if (!set.curves[c].Empty() && !set.curves[c].IsIdentity()) SetSimple(rdf, kNsDeneb, "deneb", kCurveNames[c], CurvePoints(set.curves[c]));
        else RemoveProp(rdf, kNsDeneb, kCurveNames[c]);
    }
}

std::vector<XmpTag> Xmp::Tags() const
{
    std::vector<XmpTag> out;
    pugi::xml_node rdf = FindRdf(*doc_);
    Found f = rdf ? FindProp(rdf, kNsMwgRs, "Regions") : Found{};
    if (!f.elem) return out;
    for (const pugi::xml_node li : RegionItems(f.elem)) {
        double x, y, w = 0, h = 0;
        if (!AreaOf(li, x, y, w, h) || w > 0 || h > 0) continue;
        out.push_back({std::clamp(x, 0.0, 1.0), std::clamp(y, 0.0, 1.0), Utf8ToWide(Field(StructOf(li), kNsMwgRs, "Name"))});
    }
    return out;
}

void Xmp::SetTags(const std::vector<XmpTag>& tags, uint32_t w, uint32_t h)
{
    pugi::xml_node rdf = FindRdf(*doc_);
    Found f = FindProp(rdf, kNsMwgRs, "Regions");
    // The regions that are not points stay, copied in front of the tags.
    std::vector<pugi::xml_node> keep;
    if (f.elem)
        for (const pugi::xml_node li : RegionItems(f.elem)) {
            double x, y, rw = 0, rh = 0;
            if (!AreaOf(li, x, y, rw, rh) || rw > 0 || rh > 0) keep.push_back(li);
        }
    pugi::xml_node d = f ? f.desc : FirstDesc(rdf);
    if (tags.empty() && keep.empty()) {
        RemoveProp(rdf, kNsMwgRs, "Regions");
        return;
    }
    const std::string mwg = PrefixFor(d, kNsMwgRs, "mwg-rs") + ":", area = PrefixFor(d, kNsArea, "stArea") + ":",
                      dim = PrefixFor(d, kNsDim, "stDim") + ":", r = RdfPrefix(rdf);
    pugi::xml_node regions = f.elem ? d.insert_child_before((mwg + "Regions").c_str(), f.elem) : d.append_child((mwg + "Regions").c_str());
    regions.append_attribute((r + "parseType").c_str()) = "Resource";
    pugi::xml_node applied = regions.append_child((mwg + "AppliedToDimensions").c_str());
    applied.append_attribute((dim + "w").c_str()) = w;
    applied.append_attribute((dim + "h").c_str()) = h;
    applied.append_attribute((dim + "unit").c_str()) = "pixel";
    pugi::xml_node bag = regions.append_child((mwg + "RegionList").c_str()).append_child((r + "Bag").c_str());
    for (const pugi::xml_node li : keep) bag.append_copy(li);
    for (const XmpTag& t : tags) {
        pugi::xml_node li = bag.append_child((r + "li").c_str());
        li.append_attribute((r + "parseType").c_str()) = "Resource";
        if (!t.label.empty()) li.append_child((mwg + "Name").c_str()).text() = WideToUtf8(t.label).c_str();
        pugi::xml_node a = li.append_child((mwg + "Area").c_str());
        a.append_attribute((area + "x").c_str()) = Number(t.x, 9).c_str();
        a.append_attribute((area + "y").c_str()) = Number(t.y, 9).c_str();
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

// TIFF: tag 700 (XMLPacket) of the first directory.
void TiffSpot(const uint8_t* d, size_t n, Spot& s)
{
    if (n < 16) return;
    const bool le = d[0] == 'I';
    const auto u16 = [&](size_t o) { return le ? ReadLE16(d + o) : ReadBE16(d + o); };
    const auto u32 = [&](size_t o) { return le ? ReadLE32(d + o) : ReadBE32(d + o); };
    const auto u64 = [&](size_t o) { return le ? (uint64_t(ReadLE32(d + o + 4)) << 32) | ReadLE32(d + o) : (uint64_t(ReadBE32(d + o)) << 32) | ReadBE32(d + o + 4); };
    const uint16_t magic = u16(2);
    const bool big = magic == 43;
    if (magic != 42 && !big) return;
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

} // namespace

bool ReadXmpSidecar(const std::wstring& path, std::string& out)
{
    for (const std::wstring& name : {XmpSidecarOf(path), DirectoryOf(path) + L"\\" + StemOf(path) + L".xmp"}) {
        Buffer b;
        std::string err;
        if (GetFileAttributesW(name.c_str()) == INVALID_FILE_ATTRIBUTES || !ReadWholeFile(name, b, err)) continue;
        out.assign(reinterpret_cast<const char*>(b.data()), b.size());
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

std::string ReadXmpPacket(const std::wstring& path, bool* sidecar)
{
    if (sidecar) *sidecar = false;
    MappedFile f(path);
    if (f.data) {
        std::string p = FindXmpPacket(f.data, f.size, path);
        if (!p.empty()) return p;
    }
    std::string p;
    if (ReadXmpSidecar(path, p) && sidecar) *sidecar = true;
    if (f.data) TakeFitsTags(f.data, f.size, p);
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
    for (FitsTag& t : fits) tags.push_back({t.x, t.y, std::move(t.label)});
    xmp.SetTags(tags, w, h);
    packet = xmp.Serialize(0);
}

std::wstring XmpSidecarOf(const std::wstring& path) { return path + L".xmp"; }

void CarrySidecar(const std::wstring& from, const std::wstring& to, bool copy)
{
    const std::wstring side = XmpSidecarOf(from);
    if (GetFileAttributesW(side.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    if (to.empty()) {  // to the Recycle Bin with its file
        std::wstring list = side + L'\0';  // double NUL ended
        SHFILEOPSTRUCTW op{};
        op.wFunc = FO_DELETE;
        op.pFrom = list.c_str();
        op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
        SHFileOperationW(&op);
        return;
    }
    const std::wstring target = XmpSidecarOf(to);
    if (copy) CopyFileW(side.c_str(), target.c_str(), FALSE);
    else MoveFileExW(side.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED);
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
} // namespace

bool WriteXmp(const std::wstring& path, const Xmp& xmpIn, std::string& err)
{
    Xmp xmp = xmpIn;
    xmp.Touch();
    if (IsFitsName(path)) {
        // The point tags into the file's REGION table; what else there is (a rating, an adjustment, ...) into the
        // sidecar, which is not made for nothing.
        std::vector<FitsTag> tags;
        for (XmpTag& t : xmp.Tags()) tags.push_back({t.x, t.y, std::move(t.label)});
        uint32_t w = 0, h = 0;
        const FitsTagsWrite r = WriteFitsTags(path, tags, w, h, err);
        if (r == FitsTagsWrite::Failed) return false;
        if (r == FitsTagsWrite::Written) {
            xmp.SetTags({}, w, h);
            std::string old;
            if (xmp.Bare() && !ReadXmpSidecar(path, old)) return true;
            const std::string s = xmp.Serialize(0);
            return WriteFileSafely(XmpSidecarOf(path), err, [&](const std::wstring& tmp) { return WriteWholeFile(tmp, s.data(), s.size(), err); });
        }
        err.clear();
    }
    const FileFormat format = XmpInsideFile(path) ? FormatOf(path) : FileFormat::Unknown;
    if (format != FileFormat::JPEG && format != FileFormat::PNG && format != FileFormat::WEBP && format != FileFormat::TIFF) {
        const std::string s = xmp.Serialize(0);
        return WriteFileSafely(XmpSidecarOf(path), err, [&](const std::wstring& tmp) { return WriteWholeFile(tmp, s.data(), s.size(), err); });
    }
    Spot s;
    size_t n = 0;
    std::string inPlace;
    uint32_t crc = 0;
    {
        MappedFile f(path);
        if (!f.data) {
            err = "cannot open the file";
            return false;
        }
        n = f.size;
        s = FindSpot(f.data, f.size, format);
        if (s.found && s.inPlace) inPlace = xmp.SerializeTo(s.size);
        if (!inPlace.empty() && format == FileFormat::PNG) {  // the chunk's CRC: its type and data, with the new text
            crc = uint32_t(crc32(0, f.data + s.unitAt + 4, uInt(s.at - s.unitAt - 4)));
            crc = uint32_t(crc32(crc, reinterpret_cast<const Bytef*>(inPlace.data()), uInt(inPlace.size())));
        }
        if (inPlace.empty() && format != FileFormat::TIFF) {
            const std::string packet = NewPacket(xmp, format);
            std::vector<Piece> pieces;
            if (!XmpPieces(format, f.data, f.size, s, &packet, pieces, err)) return false;
            return WritePieces(path, f.size, pieces, err);
        }
    }
    if (inPlace.empty()) return TiffWriteXmp(path, xmp.Serialize(kNewPadding), err);  // a new first directory
    if (!WriteAt(path, s.at, inPlace.data(), inPlace.size(), err)) return false;
    if (format == FileFormat::PNG) {
        const std::string c = BE32(crc);
        return WriteAt(path, s.unitEnd - 4, c.data(), 4, err);
    }
    (void)n;
    return true;
}

} // namespace deneb
