// deneb-tojph: converts Luciora frame images (Scan###_Frm###.bmp / .bmp.gz / .png / .tif, 8/16-bit gray) to
// lossless HTJ2K .jph with nvJPEG2000, using Luciora's Htj2kCodec settings (reversible 5/3, 64x64 code
// blocks, RPCL, 4096x4096 tiles, raw J2K codestream in jph boxes), so Luciora reads the result natively.
//
//   deneb-tojph <root> [--apply] [--delete-originals] [--all-names] [--log <csv>] [--limit N]
//
//   (default)            dry run: scan and report what would be converted
//   --apply              write <name>.jph next to each original (temp file + rename, original timestamps)
//   --delete-originals   after a verified conversion, delete the original (only with --apply)
//   --all-names          not only Scan###_Frm### files (careful: recipes reference images by name)
//
// Every .jph is decoded again with OpenJPH (an independent decoder) and must match the original pixels
// exactly before it is kept; nothing is deleted otherwise. Existing .jph files are verified, not rewritten.
#include "codec/codec.h"
#include "codec/nvj2k.h"

#include <windows.h>
#include <cuda_runtime_api.h>
#include <nvjpeg2k.h>

#include <algorithm>
#include <map>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cwctype>
#include <deque>
#include <mutex>
#include <regex>
#include <string>
#include <thread>
#include <vector>

using namespace deneb;

namespace {
struct Job {
    std::wstring src, dst;
    uint64_t srcBytes = 0;
};

bool IsFrameName(const std::wstring& name)
{
    // Same rule as Luciora's FindScanFrames: "^Scan<n>_Frm<n>.<ext>".
    static const std::wregex re(L"^Scan\\d+_Frm\\d+\\..+$", std::regex::icase);
    return std::regex_match(name, re);
}

// "X.bmp.gz" -> "X.jph", "X.bmp" -> "X.jph"
std::wstring JphName(const std::wstring& path)
{
    std::wstring p = path;
    const std::wstring low = ToLower(p);
    for (const wchar_t* w : {L".gz", L".zst"})
        if (low.size() > 3 && low.ends_with(w)) { p.resize(p.size() - wcslen(w)); break; }
    const size_t dot = p.find_last_of(L'.'), slash = p.find_last_of(L"\\/");
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) p.resize(dot);
    return p + L".jph";
}

bool Candidate(const std::wstring& name, bool allNames)
{
    std::wstring low = ToLower(name);
    if (low.ends_with(L".gz")) low.resize(low.size() - 3);
    const bool imageExt = low.ends_with(L".bmp") || low.ends_with(L".png") || low.ends_with(L".tif") || low.ends_with(L".tiff");
    return imageExt && (allNames || IsFrameName(name));
}

void Scan(const std::wstring& dir, bool allNames, std::vector<Job>& jobs, uint64_t& skippedJph)
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    std::vector<std::wstring> subdirs;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring p = dir + L"\\" + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) subdirs.push_back(p);
        } else if (Candidate(name, allNames)) {
            jobs.push_back({p, JphName(p), (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow});
        } else if (ToLower(name).ends_with(L".jph")) {
            ++skippedJph;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    for (const auto& s : subdirs) Scan(s, allNames, jobs, skippedJph);
}

// ---------------------------------------------------------------- nvJPEG2000 encoder (Luciora settings)
class Encoder {
public:
    bool Init(std::string& err)
    {
        if (cudaSetDevice(0) != cudaSuccess || cudaFree(nullptr) != cudaSuccess) { err = "CUDA unavailable"; return false; }
        if (cudaStreamCreateWithFlags(&stream_, cudaStreamNonBlocking) != cudaSuccess ||
            nvjpeg2kEncoderCreateSimple(&enc_) != NVJPEG2K_STATUS_SUCCESS ||
            nvjpeg2kEncodeStateCreate(enc_, &state_) != NVJPEG2K_STATUS_SUCCESS ||
            nvjpeg2kEncodeParamsCreate(&params_) != NVJPEG2K_STATUS_SUCCESS) {
            err = "nvJPEG2000 encoder init failed";
            return false;
        }
        return true;
    }
    bool Encode(const Image& img, std::vector<uint8_t>& file, std::string& err)
    {
        const uint32_t w = img.width, h = img.height;
        const uint32_t prec = img.type == PixelType::U8 ? 8 : img.bitDepth;
        const size_t bps = BytesPerSample(img.type), rowBytes = size_t(w) * bps, bytes = rowBytes * h;
        if (cap_ < bytes) {
            if (dev_) cudaFree(dev_);
            dev_ = nullptr;
            cap_ = 0;
            if (cudaMalloc(&dev_, bytes) != cudaSuccess) { err = "out of GPU memory"; return false; }
            cap_ = bytes;
        }
        if (cudaMemcpyAsync(dev_, img.pixels.data(), bytes, cudaMemcpyHostToDevice, stream_) != cudaSuccess) { err = "upload failed"; return false; }
        nvjpeg2kImageComponentInfo_t comp{w, h, uint8_t(prec), 0};
        nvjpeg2kEncodeConfig_t cfg;
        std::memset(&cfg, 0, sizeof(cfg));
        cfg.stream_type = NVJPEG2K_STREAM_J2K;
        cfg.color_space = NVJPEG2K_COLORSPACE_GRAY;
        cfg.rsiz = NVJPEG2K_RSIZ_HT;
        cfg.image_width = w;
        cfg.image_height = h;
        constexpr uint32_t kTile = 4096;
        if (w > kTile || h > kTile) {
            cfg.enable_tiling = 1;
            cfg.tile_width = std::min(w, kTile);
            cfg.tile_height = std::min(h, kTile);
        }
        cfg.num_components = 1;
        cfg.image_comp_info = &comp;
        cfg.prog_order = NVJPEG2K_RPCL;
        cfg.num_layers = 1;
        cfg.mct_mode = 0;
        const uint32_t minSide = std::min(cfg.enable_tiling ? cfg.tile_width : w, cfg.enable_tiling ? cfg.tile_height : h);
        uint32_t res = 1;
        while (res < 6 && (minSide >> res) >= 1) ++res;
        cfg.num_resolutions = res;
        cfg.code_block_w = 64;
        cfg.code_block_h = 64;
        cfg.encode_modes = NVJPEG2K_MODE_HT;
        cfg.irreversible = 0;
        if (nvjpeg2kEncodeParamsSetEncodeConfig(params_, &cfg) != NVJPEG2K_STATUS_SUCCESS) { err = "encode config rejected"; return false; }
        void* planes[1] = {dev_};
        size_t pitches[1] = {rowBytes};
        nvjpeg2kImage_t in{planes, pitches, bps == 2 ? NVJPEG2K_UINT16 : NVJPEG2K_UINT8, 1};
        if (nvjpeg2kEncode(enc_, state_, params_, &in, stream_) != NVJPEG2K_STATUS_SUCCESS) { err = "encode failed"; return false; }
        size_t len = 0;
        if (nvjpeg2kEncodeRetrieveBitstream(enc_, state_, nullptr, &len, stream_) != NVJPEG2K_STATUS_SUCCESS || !len) { err = "no bitstream"; return false; }
        // Box header identical to Luciora's JphFileHeader (signature, ftyp 'jph ', jp2h(ihdr, colr grey), jp2c).
        file.clear();
        auto put32 = [&](uint32_t v) { file.push_back(uint8_t(v >> 24)); file.push_back(uint8_t(v >> 16)); file.push_back(uint8_t(v >> 8)); file.push_back(uint8_t(v)); };
        auto type = [&](const char* t) { file.insert(file.end(), t, t + 4); };
        put32(12); type("jP  "); put32(0x0D0A870A);
        put32(20); type("ftyp"); type("jph "); put32(0); type("jph ");
        put32(8 + 22 + 15); type("jp2h");
        put32(22); type("ihdr"); put32(h); put32(w);
        file.push_back(0); file.push_back(1); file.push_back(uint8_t(prec - 1)); file.push_back(7); file.push_back(0); file.push_back(0);
        put32(15); type("colr"); file.push_back(1); file.push_back(0); file.push_back(0); put32(17);
        put32(uint32_t(len + 8)); type("jp2c");
        const size_t header = file.size();
        file.resize(header + len);
        if (nvjpeg2kEncodeRetrieveBitstream(enc_, state_, file.data() + header, &len, stream_) != NVJPEG2K_STATUS_SUCCESS ||
            cudaStreamSynchronize(stream_) != cudaSuccess) {
            err = "bitstream retrieval failed";
            return false;
        }
        file.resize(header + len);
        return true;
    }

private:
    cudaStream_t stream_ = nullptr;
    nvjpeg2kEncoder_t enc_ = nullptr;
    nvjpeg2kEncodeState_t state_ = nullptr;
    nvjpeg2kEncodeParams_t params_ = nullptr;
    void* dev_ = nullptr;
    size_t cap_ = 0;
};

bool SamePixels(const Image& a, const Image& b)
{
    if (a.width != b.width || a.height != b.height || a.type != b.type || a.channels != b.channels) return false;
    return std::memcmp(a.pixels.data(), b.pixels.data(), a.TotalBytes()) == 0;
}

// Eligible: what Luciora's .jph reader takes (one unsigned gray component, 8..16 bits); BMP only with an
// identity gray palette (otherwise the stored indices would change meaning).
bool Eligible(const Image& img, std::string& why)
{
    // Verification compares against Deneb's decode of the original, so only accept files that decode is
    // known to capture completely (otherwise a lossy conversion would still "verify").
    if (img.srcChannels != 1) { why = "not single-channel gray"; return false; }
    if (img.type == PixelType::F32) { why = "float samples"; return false; }
    const std::string& f = img.format;
    auto has = [&](const char* s) { return img.details.find(s) != std::string::npos; };
    if (f.rfind("BMP", 0) == 0) {
        if (img.decoder != "Deneb" || img.details.find("8-bit gray") != 0) { why = "BMP is not 8-bit with an identity gray palette (" + img.details + ")"; return false; }
    } else if (f.rfind("PNG", 0) == 0) {
        if (img.decoder != "libspng" || has("palette") || has("animated")) { why = "PNG palette/animated (" + img.details + ")"; return false; }
    } else if (f.rfind("TIFF", 0) == 0) {
        if (img.decoder.rfind("libtiff", 0) != 0 || img.decoder == "libtiff (RGBA)" || has("page ") || has("min-is-white") || has("extra samples")) {
            why = "TIFF layout not converted losslessly (" + img.details + ", " + img.decoder + ")";
            return false;
        }
    } else {
        why = "format " + f + " not handled";
        return false;
    }
    return true;
}

void CopyTimes(const std::wstring& from, const std::wstring& to)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(from.c_str(), GetFileExInfoStandard, &a)) return;
    HANDLE h = CreateFileW(to.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFileTime(h, &a.ftCreationTime, &a.ftLastAccessTime, &a.ftLastWriteTime);
    CloseHandle(h);
}

std::string Csv(const std::wstring& s)
{
    std::string u = WideToUtf8(s);
    std::string r = "\"";
    for (char c : u) r += c == '"' ? std::string("\"\"") : std::string(1, c);
    return r + "\"";
}
}

int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        fprintf(stderr, "usage: deneb-tojph <root> [--apply] [--delete-originals] [--all-names] [--log <csv>] [--limit N]\n");
        return 2;
    }
    std::wstring root = argv[1], logPath;
    bool apply = false, del = false, allNames = false;
    size_t limit = SIZE_MAX;
    for (int i = 2; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--apply") apply = true;
        else if (a == L"--delete-originals") del = true;
        else if (a == L"--all-names") allNames = true;
        else if (a == L"--log" && i + 1 < argc) logPath = argv[++i];
        else if (a == L"--limit" && i + 1 < argc) limit = size_t(_wtoll(argv[++i]));
    }
    if (del && !apply) { fprintf(stderr, "--delete-originals needs --apply\n"); return 2; }
    // Long unattended runs: keep the PC from sleeping, and stay out of the way of interactive work.
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);

    std::vector<Job> jobs;
    uint64_t existingJph = 0;
    const double tScan = NowMs();
    Scan(root, allNames, jobs, existingJph);
    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.src < b.src; });
    {
        std::map<std::wstring, std::pair<uint64_t, uint64_t>> byExt;
        for (const auto& j : jobs) {
            std::wstring low = ToLower(FileNameOf(j.src));
            std::wstring ext = ExtensionOf(low);
            if (ext == L"gz") ext = ExtensionOf(low.substr(0, low.size() - 3)) + L".gz";
            byExt[ext].first++;
            byExt[ext].second += j.srcBytes;
        }
        for (const auto& [e, v] : byExt)
            printf("  .%-8s %8llu files %10.1f GB\n", WideToUtf8(e).c_str(), static_cast<unsigned long long>(v.first), v.second / 1e9);
    }
    if (jobs.size() > limit) jobs.resize(limit);
    uint64_t total = 0;
    for (const auto& j : jobs) total += j.srcBytes;
    printf("%zu candidate files, %.2f GB, scanned in %.1f s (%llu .jph already present)\n", jobs.size(), total / 1e9,
        (NowMs() - tScan) / 1000, static_cast<unsigned long long>(existingJph));

    FILE* log = nullptr;
    if (!logPath.empty()) {
        log = _wfopen(logPath.c_str(), L"ab");
        if (log) fprintf(log, "status,source,target,source_bytes,jph_bytes,width,height,bits,detail\n");
    }

    Encoder enc;
    std::string err;
    if (!enc.Init(err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }

    // Pipeline: CPU threads read + decode the originals; this thread encodes on the GPU, verifies and writes.
    struct Decoded {
        size_t index;
        ImagePtr img;
        std::string err;
    };
    std::mutex m;
    std::condition_variable cv;
    std::deque<Decoded> ready;
    std::atomic<size_t> next{0};
    const size_t workers = 3, maxQueue = 4;
    std::vector<std::thread> threads;
    for (size_t w = 0; w < workers; ++w)
        threads.emplace_back([&] {
            for (;;) {
                const size_t i = next.fetch_add(1);
                if (i >= jobs.size()) return;
                Decoded d{i, nullptr, {}};
                {
                    DecodeOptions opt;
                    opt.computeStats = false;
                    d.img = DecodeFile(jobs[i].src, d.err, opt);
                }
                std::unique_lock lk(m);
                cv.wait(lk, [&] { return ready.size() < maxQueue; });
                ready.push_back(std::move(d));
                cv.notify_all();
            }
        });

    uint64_t done = 0, converted = 0, skipped = 0, failed = 0, deleted = 0, inBytes = 0, outBytes = 0;
    std::vector<uint8_t> file;
    const double t0 = NowMs();
    for (size_t k = 0; k < jobs.size(); ++k) {
        Decoded d;
        {
            std::unique_lock lk(m);
            cv.wait(lk, [&] { return !ready.empty(); });
            d = std::move(ready.front());
            ready.pop_front();
            cv.notify_all();
        }
        const Job& j = jobs[d.index];
        std::string status, detail;
        uint64_t jphBytes = 0;
        if (!d.img) {
            status = "failed";
            detail = "decode: " + d.err;
        } else if (std::string why; !Eligible(*d.img, why)) {
            status = "skipped";
            detail = why;
        } else {
            const bool exists = GetFileAttributesW(j.dst.c_str()) != INVALID_FILE_ATTRIBUTES;
            Buffer verifyBytes;
            if (exists) {
                // A .jph is already there (an earlier run or Luciora): keep it only if it matches exactly.
                std::string e2;
                ImagePtr back = DecodeFile(j.dst, e2, DecodeOptions{CpuGpu::ForceCpu, nullptr, false});
                if (back && SamePixels(*d.img, *back)) {
                    status = "verified-existing";
                    WIN32_FILE_ATTRIBUTE_DATA a;
                    if (GetFileAttributesExW(j.dst.c_str(), GetFileExInfoStandard, &a)) jphBytes = (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
                } else {
                    status = "failed";
                    detail = "existing .jph differs from the original; left untouched";
                }
            } else if (!enc.Encode(*d.img, file, err)) {
                status = "failed";
                detail = "encode: " + err;
            } else {
                // Independent check: OpenJPH decodes the new file, pixels must be identical.
                std::string e2;
                ImagePtr back = DecodeMemory(file.data(), file.size(), L"x.jph", e2, DecodeOptions{CpuGpu::ForceCpu, nullptr, false});
                if (!back || !SamePixels(*d.img, *back)) {
                    status = "failed";
                    detail = "verification mismatch";
                } else if (!apply) {
                    status = "dry-run";
                    jphBytes = file.size();
                } else {
                    const std::wstring tmp = j.dst + L".tmp";
                    if (!WriteWholeFile(tmp, file.data(), file.size(), err) || !MoveFileExW(tmp.c_str(), j.dst.c_str(), MOVEFILE_WRITE_THROUGH)) {
                        DeleteFileW(tmp.c_str());
                        status = "failed";
                        detail = "write: " + err;
                    } else {
                        CopyTimes(j.src, j.dst);
                        status = "converted";
                        jphBytes = file.size();
                    }
                }
            }
            if (del && (status == "converted" || status == "verified-existing")) {
                // Re-read what is on disk once more before the original goes.
                std::string e3;
                ImagePtr disk = DecodeFile(j.dst, e3, DecodeOptions{CpuGpu::ForceCpu, nullptr, false});
                if (disk && SamePixels(*d.img, *disk) && DeleteFileW(j.src.c_str())) {
                    ++deleted;
                    status += "+deleted";
                } else {
                    detail = "original kept (re-check or delete failed)";
                }
            }
        }
        if (status.rfind("converted", 0) == 0 || status.rfind("verified", 0) == 0 || status == "dry-run") {
            ++converted;
            inBytes += j.srcBytes;
            outBytes += jphBytes;
        } else if (status == "skipped") {
            ++skipped;
        } else {
            ++failed;
        }
        ++done;
        if (log) {
            fprintf(log, "%s,%s,%s,%llu,%llu,%u,%u,%u,%s\n", status.c_str(), Csv(j.src).c_str(), Csv(j.dst).c_str(),
                static_cast<unsigned long long>(j.srcBytes), static_cast<unsigned long long>(jphBytes), d.img ? d.img->width : 0,
                d.img ? d.img->height : 0, d.img ? d.img->bitDepth : 0, Csv(Utf8ToWide(detail)).c_str());
            fflush(log);
        }
        if (status == "failed" || status == "skipped" || done % 50 == 0 || done == jobs.size()) {
            const double s = (NowMs() - t0) / 1000;
            printf("[%llu/%zu] ok %llu skip %llu fail %llu | %.2f GB -> %.2f GB (%.1f%%) | %.1f files/s%s%s\n",
                static_cast<unsigned long long>(done), jobs.size(), static_cast<unsigned long long>(converted),
                static_cast<unsigned long long>(skipped), static_cast<unsigned long long>(failed), inBytes / 1e9, outBytes / 1e9,
                inBytes ? 100.0 * outBytes / inBytes : 0.0, done / std::max(s, 0.001),
                (status == "failed" || status == "skipped") ? "  " : "", (status == "failed" || status == "skipped") ? (status + ": " + WideToUtf8(j.src) + " - " + detail).c_str() : "");
            fflush(stdout);
        }
    }
    for (auto& t : threads) t.join();
    if (log) fclose(log);
    printf("DONE: %llu converted/verified, %llu skipped, %llu failed, %llu originals deleted; %.2f GB -> %.2f GB (saved %.2f GB)\n",
        static_cast<unsigned long long>(converted), static_cast<unsigned long long>(skipped), static_cast<unsigned long long>(failed),
        static_cast<unsigned long long>(deleted), inBytes / 1e9, outBytes / 1e9, (double(inBytes) - double(outBytes)) / 1e9);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), failed ? 1 : 0);
    return 0;
}
