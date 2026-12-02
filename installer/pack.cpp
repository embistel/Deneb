// deneb-pack: appends a zstd-compressed file payload to the setup stub.
//   deneb-pack <stub.exe> <out.exe> <version> <source>=<installed name> ...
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
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_nbWorkers, 8);  // ignored when zstd is built without threads
    const size_t clen = ZSTD_compress2(cctx, comp.data(), comp.size(), raw.data(), raw.size());
    ZSTD_freeCCtx(cctx);
    if (ZSTD_isError(clen)) { fprintf(stderr, "zstd: %s\n", ZSTD_getErrorName(clen)); return 1; }
    std::vector<uint8_t> stub;
    if (!ReadAll(argv[1], stub)) { fprintf(stderr, "cannot read stub\n"); return 1; }
    std::ofstream out(argv[2], std::ios::binary);
    out.write(reinterpret_cast<const char*>(stub.data()), std::streamsize(stub.size()));
    out.write(reinterpret_cast<const char*>(comp.data()), std::streamsize(clen));
    const uint64_t off = stub.size(), len = clen;
    out.write("DENEBPK1", 8);
    out.write(reinterpret_cast<const char*>(&off), 8);
    out.write(reinterpret_cast<const char*>(&len), 8);
    if (!out) { fprintf(stderr, "write failed\n"); return 1; }
    printf("%s: %zu files, %zu -> %zu bytes payload\n", argv[2], size_t(count), raw.size(), clen);
    return 0;
}
