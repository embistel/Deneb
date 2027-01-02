// Comic books (comic.h): the pages of an archive in reading order, and each page's bytes.
#include "codec/comic.h"

#include "codec/archive.h"

#include <windows.h>
#include <shlwapi.h>

#include <algorithm>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace deneb {

namespace {

constexpr size_t kBooks = 6;  // directories kept (the book looked at beside these)

// Files compressed together, unpacked in the background: each is there as soon as the thread is past it.
struct Block {
    std::mutex m;
    std::condition_variable cv;
    std::unordered_map<size_t, std::shared_ptr<const Buffer>> files;  // by entry
    bool done = false;
    std::string err;
    std::atomic<bool> cancel{false};
};

struct Book {
    std::wstring path;  // lower case; empty: not kept
    uint64_t size = 0;
    FILETIME written{};
    std::shared_ptr<Archive> archive;
    std::vector<size_t> pages;  // entries of the archive
    std::mutex m;               // blocks
    std::map<int32_t, std::shared_ptr<Block>> blocks;

    void LetGo()
    {
        std::lock_guard lk(m);
        for (auto& [i, b] : blocks) b->cancel = true;  // (its thread has it too, and ends by itself)
        blocks.clear();
    }
    ~Book() { LetGo(); }
};
using BookPtr = std::shared_ptr<Book>;

std::mutex g_mutex;           // the two below
std::vector<BookPtr> g_books;  // the last used first
std::wstring g_kept;          // KeepComic's

// Is one of the files Deneb shows (and so a page): not a folder, an archive in the archive, or what macOS and others add.
bool IsPage(const ArchiveEntry& e)
{
    if (!e.size || e.name.empty() || e.name.back() == L'/') return false;
    if (e.name.rfind(L"__MACOSX/", 0) == 0) return false;
    const std::wstring name = FileNameOf(e.name);
    if (name.empty() || name[0] == L'.') return false;
    const std::wstring ext = ExtensionOf(name);
    return ext != L"gz" && ext != L"zst" && !IsComicName(name) && IsSupportedFileName(name);
}

// Folder by folder, as Explorer sorts names: a folder's own files before the folders in it.
struct PageOrder {
    size_t entry = 0;
    std::vector<std::wstring> parts;

    static int Compare(const std::wstring& a, const std::wstring& b)
    {
        if (const int c = StrCmpLogicalW(a.c_str(), b.c_str())) return c;
        return a.compare(b);  // ("01" and "1", "A" and "a": always the same way round)
    }
    bool operator<(const PageOrder& o) const
    {
        for (size_t i = 0;; ++i) {
            const bool file = i + 1 == parts.size(), otherFile = i + 1 == o.parts.size();
            if (file != otherFile) return file;
            const int c = Compare(parts[i], o.parts[i]);
            if (c) return c < 0;
            if (file) return entry < o.entry;
        }
    }
};

std::vector<size_t> PagesOf(const Archive& a)
{
    std::vector<PageOrder> order;
    const auto& entries = a.Entries();
    for (size_t i = 0; i < entries.size(); ++i) {
        if (!IsPage(entries[i])) continue;
        PageOrder p;
        p.entry = i;
        const std::wstring& n = entries[i].name;
        for (size_t at = 0;;) {
            const size_t end = n.find(L'/', at);
            p.parts.push_back(n.substr(at, end == std::wstring::npos ? end : end - at));
            if (end == std::wstring::npos) break;
            at = end + 1;
        }
        order.push_back(std::move(p));
    }
    std::stable_sort(order.begin(), order.end());
    std::vector<size_t> pages;
    pages.reserve(order.size());
    for (const PageOrder& p : order) pages.push_back(p.entry);
    return pages;
}

BookPtr OpenBook(const uint8_t* data, size_t size, const std::wstring& path, std::string& err)
{
    std::wstring key = ToLower(path);
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!key.empty() && !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) key.clear();
    const auto same = [&](const BookPtr& b) {
        return b->path == key && b->size == size && !CompareFileTime(&b->written, &fa.ftLastWriteTime);
    };
    const auto kept = [&]() -> BookPtr {  // (g_mutex held)
        const auto it = std::find_if(g_books.begin(), g_books.end(), same);
        if (it == g_books.end()) return nullptr;
        std::rotate(g_books.begin(), it, it + 1);
        return g_books.front();
    };
    if (!key.empty()) {
        std::lock_guard lk(g_mutex);
        if (BookPtr b = kept()) return b;
    }
    const double t0 = NowMs();
    auto book = std::make_shared<Book>();
    book->archive = Archive::Open(data, size, err);
    if (!book->archive) return nullptr;
    book->pages = PagesOf(*book->archive);
    if (book->pages.empty()) { err = Format("no pictures in this %s file", book->archive->Kind()); return nullptr; }
    if (key.empty()) return book;
    book->path = key;
    book->size = size;
    book->written = fa.ftLastWriteTime;
    std::vector<BookPtr> gone;  // (let go after the lock)
    std::lock_guard lk(g_mutex);
    if (BookPtr b = kept()) return b;  // another thread's, meanwhile
    Log("book %s: %s, %zu pages of %zu files in %.1f ms", WideToUtf8(FileNameOf(path)).c_str(), book->archive->Kind(), book->pages.size(),
        book->archive->Entries().size(), NowMs() - t0);
    for (auto it = g_books.begin(); it != g_books.end();) {  // the same file as it was
        if ((*it)->path == key) { gone.push_back(*it); it = g_books.erase(it); }
        else ++it;
    }
    g_books.insert(g_books.begin(), book);
    for (size_t i = g_books.size(); g_books.size() > kBooks && i-- > 1;)
        if (g_books[i]->path != g_kept) { gone.push_back(g_books[i]); g_books.erase(g_books.begin() + ptrdiff_t(i)); }
    return book;
}

// All pages of a block, one after another, into b.
void UnpackPages(const std::shared_ptr<Block>& b, const std::shared_ptr<const Archive>& archive, const std::wstring& path, size_t size, int32_t block,
                 const std::vector<bool>& wanted)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const double t0 = NowMs();
    std::string err;
    uint64_t held = 0;
    bool full = false;
    try {
        const uint64_t most = FreeMemory() / 3;
        const MappedFile f(path);
        if (!f.data || f.size != size) err = "cannot open the file";
        else
            archive->UnpackBlock(f.data, f.size, block, [&](size_t i) { return bool(wanted[i]); }, [&](size_t i, Buffer&& bytes) {
                held += bytes.size();
                full = held > most;  // (what is not held is unpacked by itself, each time)
                if (!full) {
                    auto file = std::make_shared<Buffer>(std::move(bytes));
                    std::lock_guard lk(b->m);
                    b->files.emplace(i, std::move(file));
                }
                b->cv.notify_all();
                return !full && !b->cancel;
            }, err, &b->cancel);
    } catch (const std::exception& ex) {
        err = ex.what();
    }
    if (!b->cancel)
        Log("unpacked block %d of %s: %zu pages, %.0f MB in %.0f ms%s%s%s", block, WideToUtf8(FileNameOf(path)).c_str(), b->files.size(), double(held) / 1048576.0,
            NowMs() - t0, full ? " (as far as the memory goes)" : "", err.empty() ? "" : ": ", err.c_str());
    {
        std::lock_guard lk(b->m);
        b->done = true;
        b->err = err;
    }
    b->cv.notify_all();
}

bool ReadEntry(const uint8_t* data, size_t size, const std::wstring& path, Book& book, size_t entry, bool first, ComicPage& out, std::string& err,
               const std::atomic<bool>* cancel)
{
    const ArchiveEntry& e = book.archive->Entries()[entry];
    out.name = e.name;
    out.keep.reset();
    if (!e.cannot.empty()) { err = e.cannot; return false; }
    if (e.direct) {
        out.data = book.archive->Direct(data, size, entry);
        out.size = size_t(e.size);
        if (!out.data) err = "the archive is damaged";
        return out.data != nullptr;
    }
    if (e.block >= 0 && !book.path.empty()) {
        std::shared_ptr<Block> b;
        {
            std::lock_guard lk(book.m);
            const auto it = book.blocks.find(e.block);
            if (it != book.blocks.end()) b = it->second;
            else if (!first) {  // (a book that is only passed by, its first page shown: no more of it than that)
                b = book.blocks[e.block] = std::make_shared<Block>();
                std::vector<bool> wanted(book.archive->Entries().size(), false);
                for (const size_t p : book.pages) wanted[p] = book.archive->Entries()[p].block == e.block;
                std::thread(UnpackPages, b, std::shared_ptr<const Archive>(book.archive), path, size, e.block, std::move(wanted)).detach();
            }
        }
        if (b) {
            std::unique_lock lk(b->m);
            for (;;) {
                if (const auto it = b->files.find(entry); it != b->files.end()) {
                    out.keep = it->second;
                    out.data = out.keep->data();
                    out.size = out.keep->size();
                    return true;
                }
                if (b->done || b->cancel) break;
                if (cancel && *cancel) { err = "cancelled"; return false; }
                b->cv.wait_for(lk, std::chrono::milliseconds(20));
            }
            if (!b->err.empty() && !b->cancel) { err = b->err; return false; }
        }
    }
    auto bytes = std::make_shared<Buffer>();
    if (!book.archive->Unpack(data, size, entry, *bytes, err, cancel)) return false;
    out.data = bytes->data();
    out.size = bytes->size();
    out.keep = std::move(bytes);
    return true;
}

// A picture out of an archive, decoded as a file of its own.
ImagePtr DecodeInner(const ComicPage& p, std::string& err, const DecodeOptions& opt)
{
    DecodeOptions o = opt;
    o.page = 0;
    o.bands = 0;
    o.sourcePath.clear();  // (nothing lies next to it, and its parts are not to be read from the archive as from a file)
    o.tilesFromFile = o.tilesWhenLarge = false;
    o.preview = nullptr;
    ImagePtr img = DecodeMemory(p.data, p.size, FileNameOf(p.name), err, o);
    if (!img) return nullptr;
    img->animated = false;  // its first frame: the frames would be read from a file
    img->frameCount = 0;
    if (img->icc.empty()) {  // what the loader reads from a picture's file
        SourceMeta meta;
        meta.wantExif = false;
        ReadSourceMeta(p.data, p.size, p.name, meta, 0);
        const bool jpeg = p.size >= 2 && p.data[0] == 0xFF && p.data[1] == 0xD8;
        if (jpeg && meta.icc.empty() && !meta.exif.empty()) img->exifSpace = ExifColorSpace(meta.exif.data(), meta.exif.size());
        img->icc = std::move(meta.icc);
    }
    return img;
}

} // namespace

bool IsComicName(const std::wstring& name)
{
    const std::wstring ext = ExtensionOf(name);
    for (const wchar_t* e : {L"cbz", L"cbr", L"cb7", L"cbt", L"zip", L"rar", L"7z", L"tar"})
        if (ext == e) return true;
    return false;
}

bool ReadComicPage(const uint8_t* data, size_t size, const std::wstring& path, uint32_t page, ComicPage& out, std::string& err,
                   const std::atomic<bool>* cancel)
{
    const BookPtr book = OpenBook(data, size, path, err);
    if (!book) return false;
    if (page >= book->pages.size()) { err = Format("no page %u: it has %zu", page + 1, book->pages.size()); return false; }
    return ReadEntry(data, size, path, *book, book->pages[page], page == 0, out, err, cancel);
}

bool ReadFirstPage(const std::function<bool(uint64_t at, void* dst, size_t n)>& read, uint64_t size, Buffer& page, std::wstring& name)
{
    constexpr size_t kTail = size_t(256) << 10;  // (the directory of some thousand files)
    if (size < 4 * kTail || size > (uint64_t(8) << 30)) return false;
    // As much memory as the file is large, of which no more is ever touched than what is read into it here.
    Buffer file(size_t{size});
    uint8_t* const d = file.data();
    const size_t n = file.size(), tail = n - kTail;
    if (!read(0, d, 512) || !Archive::Is(d, 512) || d[0] != 'P' || !read(tail, d + tail, kTail)) return false;
    size_t end = n - 22;
    while (end > n - 22 - 65535 && ReadLE32(d + end) != 0x06054B50u) --end;
    if (ReadLE32(d + end) != 0x06054B50u) return false;
    const uint64_t dir = uint64_t(ReadLE32(d + end + 12)) + 76;  // (76: Zip64's own records, which may be between)
    if (dir > end) return false;
    if (end - dir < tail && !read(end - dir, d + (end - dir), tail - size_t(end - dir))) return false;
    std::string err;
    const std::shared_ptr<Archive> a = Archive::Open(d, n, err);
    if (!a) return false;
    const std::vector<size_t> pages = PagesOf(*a);
    if (pages.empty()) return false;
    const ArchiveEntry& e = a->Entries()[pages[0]];
    if (e.at >= n || e.packed > n) return false;
    const size_t at = size_t(e.at), want = size_t(std::min<uint64_t>(n - at, e.packed + 30 + 2 * 65535));
    if (!read(at, d + at, want) || !a->Unpack(d, n, pages[0], page, err)) return false;
    name = FileNameOf(e.name);
    return true;
}

uint32_t ComicPageCount(const uint8_t* data, size_t size, const std::wstring& path)
{
    std::string err;
    const BookPtr book = OpenBook(data, size, path, err);
    return book ? uint32_t(book->pages.size()) : 0;
}

std::wstring ComicPageName(const std::wstring& path, uint32_t page)
{
    const std::wstring key = ToLower(path);
    std::lock_guard lk(g_mutex);
    for (const BookPtr& b : g_books)
        if (b->path == key) return page < b->pages.size() ? b->archive->Entries()[b->pages[page]].name : std::wstring();
    return {};
}

void KeepComic(const std::wstring& path)
{
    std::wstring key = IsComicName(path) ? ToLower(path) : std::wstring();
    std::vector<BookPtr> others;
    {
        std::lock_guard lk(g_mutex);
        if (key == g_kept) return;
        g_kept = std::move(key);
        for (const BookPtr& b : g_books)
            if (b->path != g_kept) others.push_back(b);
    }
    for (const BookPtr& b : others) b->LetGo();
}

ImagePtr DecodeComic(const uint8_t* data, size_t size, std::string& err, const DecodeOptions& opt)
{
    const BookPtr book = OpenBook(data, size, opt.sourcePath, err);
    if (!book) return nullptr;
    const uint32_t count = uint32_t(book->pages.size());
    if (opt.page >= count) { err = Format("no page %u: it has %u", opt.page + 1, count); return nullptr; }
    ComicPage p;
    const double t0 = NowMs();
    if (!ReadEntry(data, size, opt.sourcePath, *book, book->pages[opt.page], opt.page == 0, p, err, opt.cancel)) return nullptr;
    const double inflateMs = NowMs() - t0;
    ImagePtr img = DecodeInner(p, err, opt);
    if (!img) return nullptr;
    img->inflateMs += inflateMs;
    img->page = opt.page;
    img->pageCount = count;
    if (count > 1) img->details += (img->details.empty() ? "" : ", ") + Format("page %u/%u", opt.page + 1, count);
    return img;
}

ImagePtr DecodeOpenRaster(const uint8_t* data, size_t size, std::string& err, const DecodeOptions& opt)
{
    const std::shared_ptr<Archive> a = Archive::Open(data, size, err);
    if (!a) return nullptr;
    for (const wchar_t* name : {L"mergedimage.png", L"Thumbnails/thumbnail.png"}) {
        const auto& entries = a->Entries();
        const auto it = std::find_if(entries.begin(), entries.end(), [&](const ArchiveEntry& e) { return !_wcsicmp(e.name.c_str(), name); });
        if (it == entries.end()) continue;
        Buffer bytes;
        if (!a->Unpack(data, size, size_t(it - entries.begin()), bytes, err, opt.cancel)) continue;
        ComicPage p;
        p.name = name;
        p.data = bytes.data();
        p.size = bytes.size();
        ImagePtr img = DecodeInner(p, err, opt);
        if (!img) continue;
        img->format = "OpenRaster";
        img->details = name[0] == L'm' ? "its merged picture" : "its thumbnail (no merged picture in it)";
        return img;
    }
    if (err.empty()) err = "no merged picture in this OpenRaster file";
    return nullptr;
}

} // namespace deneb
