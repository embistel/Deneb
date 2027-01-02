#pragma once
// XMP: a photo's own metadata as XML (Adobe's Extensible Metadata Platform). Deneb reads it from the file (JPEG
// APP1, PNG iTXt, TIFF tag 700, WebP XMP chunk, AVIF / HEIF mime item, JPEG XL xml box, JPEG 2000 uuid box) or,
// without one there, from a sidecar next to it; a camera RAW the other way round: its sidecar first, else the
// camera's own packet in it. It shows the usual fields after the EXIF, and keeps four things of its own there: the
// star rating (xmp:Rating, as Windows, Lightroom, Bridge and darktable read it), the colour label (xmp:Label), the
// whole-image adjustment kept instead of changing the pixels (Deneb's namespace, and as Camera Raw settings that
// Lightroom and darktable take), and the point tags (MWG regions that are points). It writes them into JPEG, PNG,
// WebP and TIFF files (the pixels are never touched) and into the sidecar for every other format.
//
// Sidecars: name.ext.xmp (darktable's, digiKam's) and name.xmp (Lightroom's, Bridge's, Capture One's; darktable
// takes its rating and label on import). Deneb reads the newer of the two (the adjustment and point tags from the
// other when the newer has none: darktable's, new at its import, does not carry them) and writes its own fields into
// each that is there, never the rest of either (darktable's history, Lightroom's develop settings); a new one is name.xmp
// for a camera RAW, name.ext.xmp for any other file. name.xmp is a RAW's when one of that name is beside it (a
// JPEG shot with it does not take it).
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

// A tag: a spot of the image, or a rectangle round its centre x, y, normalised (0..1) to the whole image as Deneb
// shows it unturned (EXIF orientation applied), with a short label. (The MWG means the image as stored, before that
// turn: Deneb's own tags have been kept as shown since they came, and stay so.)
struct XmpTag {
    double x = 0, y = 0;
    std::wstring label;
    double w = 0, h = 0;  // both 0: a point
    bool IsArea() const { return w > 0 && h > 0; }
    bool operator==(const XmpTag&) const = default;
};

// An area another program keeps (a region with a Type: a face, a pet), where it is on the image as shown.
struct XmpArea {
    double x = 0, y = 0, w = 0, h = 0;  // the centre and the size, as XmpTag
    std::wstring name, type;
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

    // xmp:Rating: 1..5 stars, 0 none, -1 rejected. SetRating also sets MicrosoftPhoto:Rating, which Windows reads
    // too. None is xmp:Rating 0 where the packet had one (the XMP specification's "unrated", and what LightCraft writes:
    // it keeps a rating a sidecar no longer states), else no xmp:Rating.
    int Rating() const;
    void SetRating(int stars);
    // The colour label as Lightroom and Bridge name it ("Red", "Yellow", "Green", "Blue", "Purple"); empty: none
    // (removed, as LightCraft does). xmp:Label, but in darktable's own sidecar its darktable:colorlabels (0..4 for
    // those five; the first of several): darktable writes the labels there and leaves an xmp:Label as it was,
    // which it would read in their place the next time it reads the file, so there the label is written as
    // colorlabels and an xmp:Label is taken out.
    std::wstring Label() const;
    void SetLabel(const std::wstring& label);
    // The usual fields, a line each when present: label, title, caption, keywords, creator, rights, location, the
    // dates, the program, what tells of editing (the edit history, the file it was derived from, Camera Raw develop
    // settings, IPTC's digital source type), named regions (faces and the like).
    std::vector<XmpLine> Describe() const;
    // Deneb's whole-image adjustment kept here (tone, light, colour, curves); false when there is none.
    bool Adjustment(AdjustSet& out) const;
    // An empty set: removed. Also written as Camera Raw settings (crs:, what Lightroom and Camera Raw apply, and
    // darktable's Lightroom import takes): the saturation as Saturation, and every step that acts on each channel
    // alone (the curves, the levels with their exposure, the tone, the R G B balance) as one point curve per channel
    // (ToneCurvePV2012, and its Red / Green / Blue when the channels differ). The hue turn has no place there.
    // Deneb's own fields: Brightness, Contrast, ContrastPivot, the levels' three handles (ToneBlackPoint /
    // ToneBlackShadow, ToneMidRatio / ToneMidContrast, ToneWhitePoint / ToneWhiteHighlight), Red Green Blue, Hue,
    // Saturation; Highlights, Shadows, Exposure and Gamma of 1.7 and earlier are read as levels.
    // Never over develop settings another program wrote: they are left as they are, and these are not written.
    // cameraRaw false (a CMYK picture: its curves and balance are of the inks' light, not R G B): Deneb's own fields
    // alone, and Camera Raw settings Deneb wrote before are taken out.
    void SetAdjustment(const AdjustSet& set, bool cameraRaw = true);
    // The original: the adjustment kept here before the one there is now (deneb:Original, a structure of the same
    // fields; no other program applies it), to go back to. The one there is now is none beside itself: an Original
    // that says the same goes, here and in SetAdjustment. SetOriginal of an empty set: removed.
    bool Original(AdjustSet& out) const;
    void SetOriginal(const AdjustSet& set);
    // The Camera Raw settings are Deneb's own (written with the adjustment, unchanged since).
    bool DenebCameraRaw() const;
    // Deneb's own fields (rating, label, the adjustment with its Camera Raw settings, the original, the point tags) as from has
    // them, the rest of this packet left as it is: what is written into a sidecar another program keeps too.
    void TakeOwnFields(const Xmp& from);
    // The adjustment and the point tags from older where this packet has none: a sidecar another program made
    // anew beside Deneb's (darktable's at its import) does not have them.
    void FillOwnFields(const Xmp& older);
    // The tags: the MWG regions that are points (no width or height) and the areas that say no Type. Those with one
    // (Face, Pet, Focus, BarCode) are what other programs found: SetTags leaves them as they are, and leaves what
    // else a tag's region says (a description, ...) in it. w x h: the image, written as the regions'
    // AppliedToDimensions (not beside other programs' areas, whose place it tells of).
    std::vector<XmpTag> Tags() const;
    void SetTags(const std::vector<XmpTag>& tags, uint32_t w, uint32_t h);
    // Other programs' areas on the image as shown, w x h, which its file's orientation (EXIF-style; 1: none, or not
    // known) turned so. They are of the image as stored, as the MWG has it, unless the file says otherwise
    // (AppliedToDimensions); one whose place cannot be told is left out, and the camera's focus (Type Focus).
    std::vector<XmpArea> Areas(int orientation, uint32_t w, uint32_t h) const;
    // Those areas put where they are on the image as shown (their turn undone, as MapRegions and a file written
    // upright take them), and back to what a file holds whose orientation tag is orientation.
    void AreasAsShown(int orientation, uint32_t w, uint32_t h);
    void AreasAsStored(int orientation);
    // xmp:MetadataDate (and the toolkit name): set on every write.
    void Touch();
    bool Empty() const;  // no property at all
    bool Bare() const;   // nothing but what Touch writes (xmp:MetadataDate)
    // Every MWG region (tags and other programs' areas) moved by map: its centre x, y and size w, h (0 for a
    // point), normalised, in and out; false leaves it out. The regions' AppliedToDimensions become w x h.
    void MapRegions(const std::function<bool(double& x, double& y, double& w, double& h)>& map, uint32_t w, uint32_t h);
    // What describes the pixels as they were (tiff:Orientation, the sizes): gone, for pixels written anew.
    void DropPixelFields();

private:
    std::unique_ptr<pugi::xml_document> doc_;
};

// The XMP packet of a file in memory (data: the whole file, or at least its headers), as it is stored; empty when
// it has none. format: the file's name, for the formats that cannot be told from their bytes. Not a camera RAW's
// (XmpOfFile takes that after its sidecar).
std::string FindXmpPacket(const uint8_t* data, size_t size, const std::wstring& name);
// The packet Deneb takes for the file at path (data: the whole file, or at least its headers; name: its name, for
// the formats told by it): a camera RAW's sidecar, else the packet in the RAW (the camera's, with its rating); any
// other file's own packet, else its sidecar; with both, the own packet with the rating and label of a sidecar written
// after the file (TakeNewerSidecar). sidecar: the sidecar it came from, or whose fields it took; empty when none.
// sidecarLater: that sidecar is not looked for now (it costs a look at the folder, which the first frame does not wait
// for): true when the packet is the file's own.
std::string XmpOfFile(const uint8_t* data, size_t size, const std::wstring& path, const std::wstring& name, std::wstring* sidecar,
                      bool* sidecarLater = nullptr);
// packet (the own packet of the file at path) with the rating and label of a sidecar written after the file (programs
// that never write into a file keep them beside it: darktable, LightCraft). from: that sidecar. False when there is
// none.
bool TakeNewerSidecar(const std::wstring& path, std::string& packet, std::wstring* from);
// The same from the file on disk (sidecar: which it was). Reads only the headers.
std::string ReadXmpPacket(const std::wstring& path, bool* sidecar = nullptr);
// A FITS file keeps its point tags in a REGION table (codec/fits.cpp): they become packet's point tags (packet: its
// sidecar's XMP, or empty). Nothing for any other file. data: the whole file.
void TakeFitsTags(const uint8_t* data, size_t size, std::string& packet);
// The sidecars of path that are there, the newest first: name.ext.xmp, and name.xmp unless a camera RAW of that name
// beside it has it (path being no RAW itself).
std::vector<std::wstring> XmpSidecarsOf(const std::wstring& path);
// The sidecar Deneb reads and writes for path: the newest there, else the one it would make (name.xmp for a camera
// RAW, else name.ext.xmp).
std::wstring XmpSidecarOf(const std::wstring& path);
bool HasXmpSidecar(const std::wstring& path);
// The newest sidecar's packet (from: which), with an older one's adjustment and point tags where it has none;
// false when there is none.
bool ReadXmpSidecar(const std::wstring& path, std::string& out, std::wstring* from = nullptr);
// Whether Deneb writes a file's XMP into the file itself (JPEG, PNG, WebP, TIFF) rather than into the sidecar.
bool XmpInsideFile(const std::wstring& path);
// Update: Deneb's own fields go into each sidecar there (the rest of it kept: another program's). Replace: the
// packet is the whole of it (new pixels written: nothing else in it holds).
enum class XmpWrite { Update, Replace };
// Writes xmp for path: into the file's own packet when it has room for it (in place: only those bytes change),
// else the file is written again round its pixels (through a temporary file; a TIFF gets a new first directory at
// its end), and Deneb's own fields into each sidecar there (another program's: when how is Update, only those fields
// go into the file's packet then); other formats: the sidecars (how), or a new one. A FITS file takes the point tags
// into its REGION table (WriteFitsTags), the rest going to the sidecar (only when there is some, or a sidecar
// already). err: why not.
bool WriteXmp(const std::wstring& path, const Xmp& xmp, std::string& err, XmpWrite how = XmpWrite::Update);
// A JPEG, PNG or WebP file in memory (as an encoder made it) with xmp as its XMP, in place of what it had; null:
// without XMP. false (err) when it is none of those formats.
bool EmbedXmp(Buffer& file, const Xmp* xmp, std::string& err);
// The sidecars of a file moved, copied or renamed go with it (copy: a copy of them), each named as it was
// (name.ext.xmp or name.xmp); deleted: to the Recycle Bin. A name.xmp that another file of the same name beside it
// may read too (IMG_1.JPG beside IMG_1.CR2) stays, a copy of it going along. Nothing when the file has none.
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
