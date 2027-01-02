#pragma once
// Comic books: archives of pictures (.cbz, .cbr, .cb7, .cbt, and the plain .zip, .rar, .7z, .tar), opened as a file of many
// pages, one for each picture in them. The pages are in the order they are read: a folder's own pictures, then its folders one
// after another, each level sorted as Explorer sorts names ("Chapter 2" before "Chapter 10"). And OpenRaster (.ora), an
// archive too, by the merged picture in it.
#include "codec/codec.h"

namespace deneb {

// A page as it was put in the book: a file of its own.
struct ComicPage {
    std::wstring name;                   // "Chapter 1/003.jpg"
    const uint8_t* data = nullptr;       // in the book's own bytes where it is stored there as it is, else in keep
    size_t size = 0;
    std::shared_ptr<const Buffer> keep;
};

// By its extension alone: .cbz, .cbr, .cb7, .cbt, .zip, .rar, .7z, .tar.
bool IsComicName(const std::wstring& name);

// path (here and below): the book's, whose directory is then read once and kept, and its blocks (files compressed together: a
// solid .cb7) unpacked once and kept, on a thread of their own that stays ahead of the reader. Empty: it is not known (a
// stream), all is done anew at each call.
bool ReadComicPage(const uint8_t* data, size_t size, const std::wstring& path, uint32_t page, ComicPage& out, std::string& err,
                   const std::atomic<bool>* cancel = nullptr);
// The first page of a Zip book of size bytes, read through read: its directory and that page alone, however large the book is
// (Explorer's thumbnails). False for others, and what is wrong with it is to be found by reading it whole.
bool ReadFirstPage(const std::function<bool(uint64_t at, void* dst, size_t n)>& read, uint64_t size, Buffer& page, std::wstring& name);
// How many pages it has (0: it cannot be read).
uint32_t ComicPageCount(const uint8_t* data, size_t size, const std::wstring& path);
// A page's name, of a book whose directory is kept ("": it is not). Reads nothing.
std::wstring ComicPageName(const std::wstring& path, uint32_t page);
// The book being looked at ("": none): its directory stays, whatever others are opened beside it, and what other books had
// unpacked is let go.
void KeepComic(const std::wstring& path);

// opt.page of it: decoded as that picture would be from a file of its own, with its colour profile (Image::icc), its place
// in Image::page and pageCount. opt.sourcePath: path, as above.
ImagePtr DecodeComic(const uint8_t* data, size_t size, std::string& err, const DecodeOptions& opt);
// The merged picture of an OpenRaster file, or its thumbnail when a program left that out.
ImagePtr DecodeOpenRaster(const uint8_t* data, size_t size, std::string& err, const DecodeOptions& opt);

} // namespace deneb
