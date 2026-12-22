// deneb-pack: puts the files to install, zstd-compressed, into a copy of the setup stub as its resource "PAYLOAD".
// (Up to 1.7.10 they were appended after the program's last section: 98 % of the file was data no part of the program
// accounted for, which virus scanners take for a dropper, and a code signature, which goes at the end, hid it.)
//   deneb-pack <stub.exe> <out.exe> <version> <source>=<installed name> ...
#include <windows.h>
#include <imagehlp.h>
#include <zstd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static bool ReadAll(const std::string& path, std::vector<uint8_t>& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

// The payload as RCDATA "PAYLOAD" of `exe`. A virus scanner may hold a program just written for a moment: tried again.
static bool AddPayload(const char* exe, std::vector<uint8_t>& data)
{
    for (int i = 0; i < 20; ++i) {
        if (i) Sleep(250);
        HANDLE h = BeginUpdateResourceA(exe, FALSE);
        if (!h) continue;
        const bool put = UpdateResourceA(h, MAKEINTRESOURCEA(10) /* RT_RCDATA */, "PAYLOAD", MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL),
            data.data(), DWORD(data.size()));
        if (EndUpdateResourceA(h, !put) && put) return true;
    }
    return false;
}

// The header's checksum, as the linker's /RELEASE writes it: the resource changed the file.
static bool SetChecksum(const char* exe)
{
    DWORD was = 0, sum = 0;
    if (MapFileAndCheckSumA(exe, &was, &sum) != CHECKSUM_SUCCESS) return false;
    std::fstream f(exe, std::ios::binary | std::ios::in | std::ios::out);
    uint32_t pe = 0;
    f.seekg(0x3C);
    f.read(reinterpret_cast<char*>(&pe), 4);
    f.seekp(std::streamoff(pe) + 24 + 64);
    f.write(reinterpret_cast<const char*>(&sum), 4);
    return bool(f);
}

int main(int argc, char** argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: deneb-pack <stub.exe> <out.exe> <version> <src>=<name> ...\n");
        return 2;
    }
    std::vector<uint8_t> raw;
    auto put = [&](const void* p, size_t n) { raw.insert(raw.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); };
    const std::string version = argv[3];
    const uint16_t vl = uint16_t(version.size());
    put(&vl, 2);
    put(version.data(), vl);
    const uint32_t count = uint32_t(argc - 4);
    put(&count, 4);
    for (int i = 4; i < argc; ++i) {
        std::string spec = argv[i];
        const size_t eq = spec.find('=');
        if (eq == std::string::npos) { fprintf(stderr, "bad spec %s\n", spec.c_str()); return 2; }
        const std::string src = spec.substr(0, eq), name = spec.substr(eq + 1);
        std::vector<uint8_t> data;
        if (!ReadAll(src, data)) { fprintf(stderr, "cannot read %s\n", src.c_str()); return 1; }
        const uint16_t nl = uint16_t(name.size());
        const uint64_t size = data.size();
        put(&nl, 2);
        put(name.data(), nl);
        put(&size, 8);
        put(data.data(), data.size());
        printf("  %-36s %10llu bytes\n", name.c_str(), static_cast<unsigned long long>(size));
    }
    std::vector<uint8_t> comp(ZSTD_compressBound(raw.size()));
    ZSTD_CCtx* cctx = ZSTD_createCCtx();
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, 19);
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_checksumFlag, 1);  // a damaged download is told, not installed
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_nbWorkers, 8);  // ignored when zstd is built without threads
    const size_t clen = ZSTD_compress2(cctx, comp.data(), comp.size(), raw.data(), raw.size());
    ZSTD_freeCCtx(cctx);
    if (ZSTD_isError(clen)) { fprintf(stderr, "zstd: %s\n", ZSTD_getErrorName(clen)); return 1; }
    comp.resize(clen);
    if (!CopyFileA(argv[1], argv[2], FALSE)) { fprintf(stderr, "cannot copy the stub to %s\n", argv[2]); return 1; }
    if (!AddPayload(argv[2], comp) || !SetChecksum(argv[2])) {
        fprintf(stderr, "cannot add the payload to %s (error %lu)\n", argv[2], GetLastError());
        DeleteFileA(argv[2]);
        return 1;
    }
    printf("%s: %zu files, %zu -> %zu bytes payload\n", argv[2], size_t(count), raw.size(), clen);
    return 0;
}
