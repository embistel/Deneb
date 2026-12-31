#pragma once
// The file extensions Deneb opens, in groups. codec.cpp opens them, shell.cpp associates them with Deneb (Deneb.exe
// --register and deneb_config's File types page), and cmake/msix.cmake declares them in the Store package's manifest:
// it reads the L"..." entries of kExtensions[] from this file.
#include <iterator>

namespace deneb {

inline constexpr const wchar_t* kExtensions[] = {
    // JPEG 2000 family (HTJ2K first: the reason Deneb exists)
    L"jph", L"jhc", L"j2c", L"j2k", L"jpc", L"jp2", L"jpx", L"jpf",
    // modern formats
    L"jxl", L"avif", L"avifs", L"heic", L"heif", L"hif", L"webp", L"qoi", L"jxr", L"wdp", L"hdp", L"jls",
    // classic
    L"jpg", L"jpeg", L"jpe", L"jfif", L"png", L"apng", L"gif", L"bmp", L"dib", L"tif", L"tiff",
    L"exr", L"hdr", L"pic", L"psd", L"ora", L"tga", L"dds", L"ico", L"cur",
    L"pbm", L"pgm", L"ppm", L"pnm", L"pam", L"pfm",
    // astronomy (fz: fpack's tile-compressed FITS)
    L"fit", L"fits", L"fts", L"fz",
    // medical imaging
    L"dcm", L"dicom",
    // comic books: archives of pictures (codec/comic.h; a plain .zip, .rar, .7z or .tar opens too, when it is given: those
    // are not Deneb's to be listed in a folder or associated with)
    L"cbz", L"cbr", L"cb7", L"cbt",
    // vector, drawn to pixels when opened (svgz: gzip around an SVG)
    L"svg", L"svgz",
    // camera raw (LibRaw, with WIC fallback)
    L"dng", L"cr2", L"cr3", L"crw", L"nef", L"nrw", L"arw", L"srf", L"sr2",
    L"orf", L"ori", L"rw2", L"rwl", L"raf", L"pef", L"ptx", L"srw",
    L"iiq", L"cap", L"3fr", L"fff", L"mrw", L"mdc", L"x3f",
    L"mef", L"mos", L"erf", L"dcr", L"kdc", L"k25", L"sti", L"bay", L"ari",
    nullptr,
};

// kExtensions in the groups deneb_config's File types page shows: a name, and how many of the list's entries in turn.
struct ExtensionGroup {
    const wchar_t* name;
    int count;
};

inline constexpr ExtensionGroup kExtensionGroups[] = {
    {L"JPEG 2000", 8},
    {L"Modern formats", 12},
    {L"Photos and pictures", 11},
    {L"HDR, layers, textures and icons", 9},
    {L"Netpbm", 6},
    {L"Astronomy", 4},
    {L"Medical imaging", 2},
    {L"Comic books", 4},
    {L"Vector", 2},
    {L"Camera RAW", 33},
};

constexpr int ExtensionGroupsTotal()
{
    int n = 0;
    for (const ExtensionGroup& g : kExtensionGroups) n += g.count;
    return n;
}
static_assert(ExtensionGroupsTotal() + 1 == int(std::size(kExtensions)), "kExtensionGroups must cover kExtensions");

} // namespace deneb
