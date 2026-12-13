#pragma once
// XMP: a photo's own metadata as XML (Adobe's Extensible Metadata Platform). Deneb reads it from the file (JPEG
// APP1, PNG iTXt, TIFF tag 700, WebP XMP chunk, AVIF / HEIF mime item, JPEG XL xml box, JPEG 2000 uuid box) or,
// without one there, from the sidecar name.ext.xmp next to it; it shows the usual fields after the EXIF, and keeps
// three things of its own there: the star rating (xmp:Rating, as Windows, Lightroom and Bridge read it), the
// whole-image adjustment kept instead of changing the pixels (Deneb's namespace), and the point tags (MWG regions
// that are points). It writes them into JPEG, PNG, WebP and TIFF files (the pixels are never touched) and into the
// sidecar for every other format.
#include "adjust.h"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pugi { class xml_document; }

namespace deneb {

class Buffer;

constexpr size_t kXmpPadding = 4096;  // whitespace a new packet gets: later changes fit in place

struct XmpLine {
    std::wstring label, value;  // "Keywords", "sunset, beach"
};

// A point tag: a spot of the image normalised (0..1) to the whole image as Deneb shows it unturned (EXIF
// orientation applied, as other programs show the photo; MWG regions are of that image), with a short label.
struct XmpTag {
    double x = 0, y = 0;
    std::wstring label;
    bool operator==(const XmpTag&) const = default;
};

class Xmp {
public:
    Xmp();
    Xmp(const Xmp& o);
    Xmp& operator=(const Xmp& o);
    ~Xmp();

    // false: the packet is not XMP (the object is left empty, as a new one).
    bool Parse(const std::string& packet);
    // The packet, in <?xpacket?>, with padding bytes of whitespace before its end (room to change it in place).
    std::string Serialize(size_t padding) const;
    // Exactly size bytes (padded), or empty when it does not fit in them.
    std::string SerializeTo(size_t size) const;

    int Rating() const;          // xmp:Rating: 1..5 stars, 0 none, -1 rejected
    void SetRating(int stars);   // 0: none (removed); also MicrosoftPhoto:Rating, which Windows reads too
    // The usual fields, a line each when present: label, title, caption, keywords, creator, rights, location, the
    // dates, the program, what tells of editing (the edit history, the file it was derived from, Camera Raw develop
    // settings, IPTC's digital source type), named regions (faces and the like).
    std::vector<XmpLine> Describe() const;
    // Deneb's whole-image adjustment kept here (tone, light, colour, curves); false when there is none.
    bool Adjustment(AdjustSet& out) const;
    void SetAdjustment(const AdjustSet& set);  // an empty set: removed
    // The point tags: the MWG regions that are points (no width or height). Regions with an area (faces, ...)
    // are left as they are by SetTags. w x h: the image, written as the regions' AppliedToDimensions.
    std::vector<XmpTag> Tags() const;
    void SetTags(const std::vector<XmpTag>& tags, uint32_t w, uint32_t h);
    // xmp:MetadataDate (and the toolkit name): set on every write.
    void Touch();
    bool Empty() const;  // no property at all
    bool Bare() const;   // nothing but what Touch writes (xmp:MetadataDate)
    // Every MWG region (point tags and areas) moved by map: its centre x, y and size w, h (0 for a point),
    // normalised, in and out; false leaves it out. The regions' AppliedToDimensions become w x h.
    void MapRegions(const std::function<bool(double& x, double& y, double& w, double& h)>& map, uint32_t w, uint32_t h);
    // What describes the pixels as they were (tiff:Orientation, the sizes): gone, for pixels written anew.
    void DropPixelFields();

private:
    std::unique_ptr<pugi::xml_document> doc_;
};

// The XMP packet of a file in memory (data: the whole file, or at least its headers), as it is stored; empty when
// it has none. format: the file's name, for the formats that cannot be told from their bytes.
std::string FindXmpPacket(const uint8_t* data, size_t size, const std::wstring& name);
// The file's packet, or its sidecar's when the file has none (sidecar: which it was). Reads only the headers.
std::string ReadXmpPacket(const std::wstring& path, bool* sidecar = nullptr);
// A FITS file keeps its point tags in a REGION table (codec/fits.cpp): they become packet's point tags (packet: its
// sidecar's XMP, or empty). Nothing for any other file. data: the whole file.
void TakeFitsTags(const uint8_t* data, size_t size, std::string& packet);
std::wstring XmpSidecarOf(const std::wstring& path);  // path + ".xmp"
// The sidecar's packet (name.ext.xmp, else name.xmp, as other programs name it); false when there is none.
bool ReadXmpSidecar(const std::wstring& path, std::string& out);
// Whether Deneb writes a file's XMP into the file itself (JPEG, PNG, WebP, TIFF) rather than into the sidecar.
bool XmpInsideFile(const std::wstring& path);
// Writes xmp for path: into the file's own packet when it has room for it (in place: only those bytes change),
// else the file is written again round its pixels (through a temporary file; a TIFF gets a new first directory at
// its end); other formats: the sidecar. A FITS file takes the point tags into its REGION table (WriteFitsTags), the
// rest going to the sidecar (only when there is some, or a sidecar already). err: why not.
bool WriteXmp(const std::wstring& path, const Xmp& xmp, std::string& err);
// A JPEG, PNG or WebP file in memory (as an encoder made it) with xmp as its XMP, in place of what it had; null:
// without XMP. false (err) when it is none of those formats.
bool EmbedXmp(Buffer& file, const Xmp* xmp, std::string& err);
// The sidecar of a file moved, copied or renamed goes with it (copy: a copy of it); deleted: to the Recycle Bin.
// Nothing when the file has none.
void CarrySidecar(const std::wstring& from, const std::wstring& to, bool copy);

// Writes XMP on a thread of its own, a file at a time: what is put for a file while it waits replaces what was
// waiting (quick changes, one write). done: on that thread, after each write.
class XmpWriter {
public:
    using Done = std::function<void(const std::wstring& path, bool ok, const std::string& err)>;
    explicit XmpWriter(Done done);
    ~XmpWriter();  // writes what is waiting, then stops
    XmpWriter(const XmpWriter&) = delete;
    XmpWriter& operator=(const XmpWriter&) = delete;
    void Put(const std::wstring& path, const Xmp& xmp);
    // Until what was put for path (empty: for every file) is written: before the file is moved, renamed, saved
    // over or deleted.
    void Wait(const std::wstring& path = {});
    bool Pending(const std::wstring& path) const;

private:
    void Run();
    Done done_;
    mutable std::mutex m_;
    std::condition_variable cv_, idle_;
    std::map<std::wstring, std::pair<std::wstring, Xmp>> queue_;  // by the path in lower case: the path, its XMP
    std::wstring busy_;                                           // the file being written (lower case)
    bool stop_ = false;
    std::thread thread_;
};

} // namespace deneb
