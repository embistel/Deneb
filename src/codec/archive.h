#pragma once
// The files inside an archive: Zip, 7z, Tar and RAR, told by their signatures, read from the file in memory (mapped). For
// comic books (codec/comic.h). Zip, 7z and Tar are read here, with the decompressors Deneb has anyway (libdeflate, liblzma,
// zstd); RAR's headers too, and its files that are stored. One RAR compressed is unpacked by Windows' own archive library
// (archiveint.dll, the libarchive its tar.exe and File Explorer use): not by a decompressor of Deneb's.
#include "util.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace deneb {

struct ArchiveEntry {
    std::wstring name;      // as stored, '/' between its folders ("Chapter 1/003.jpg")
    uint64_t size = 0;      // unpacked
    uint64_t at = 0;        // where its data lies in the file (a Zip's: its local header); in a block: its place in what that unpacks to
    uint64_t packed = 0;    // the bytes it takes there
    uint16_t method = 0;    // Zip's compression method (0: stored)
    int32_t block = -1;     // >= 0: compressed in one run with others (Archive::UnpackBlock)
    uint32_t order = 0;     // a RAR's: which of its file headers
    bool direct = false;    // its bytes lie in the file as they are
    std::string cannot;     // why it cannot be read ("needs a password"); empty: it can
};

class Archive {
public:
    virtual ~Archive() = default;
    // The archive in data by its directory (nothing unpacked but a 7z's own compressed directory). Null, with err, when it
    // is none of these, damaged, or its very names are encrypted.
    static std::shared_ptr<Archive> Open(const uint8_t* data, size_t size, std::string& err);
    // Whether data begins as one of these does.
    static bool Is(const uint8_t* data, size_t size);

    const std::vector<ArchiveEntry>& Entries() const { return entries_; }
    // "Zip", "7z", "Tar", "RAR"
    virtual const char* Kind() const = 0;
    // Where the bytes of a direct one lie in the archive (entry.size of them); null: damaged, or not direct.
    virtual const uint8_t* Direct(const uint8_t* data, size_t size, size_t entry) const;
    // One file unpacked. data, size: the archive again, the same bytes Open was given. One in a block: all before it in the block
    // is unpacked too, and let go. Any thread, several at once.
    virtual bool Unpack(const uint8_t* data, size_t size, size_t entry, Buffer& out, std::string& err,
                        const std::atomic<bool>* cancel = nullptr) const = 0;
    // The files of a block in the order they lie in it, each given as it is unpacked (those want is false for are passed over);
    // file returns false to end it there (true is returned).
    virtual bool UnpackBlock(const uint8_t* data, size_t size, int32_t block, const std::function<bool(size_t entry)>& want,
                             const std::function<bool(size_t entry, Buffer&& bytes)>& file, std::string& err,
                             const std::atomic<bool>* cancel = nullptr) const = 0;

protected:
    std::vector<ArchiveEntry> entries_;
};

} // namespace deneb
