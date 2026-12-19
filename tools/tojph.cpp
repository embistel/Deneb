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
        if ((img.decoder != "libspng" && img.decoder != "libdeflate") || has("palette") || has("animated")) { why = "PNG palette/animated (" + img.details + ")"; return false; }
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

// Bounded blocking queue between pipeline stages.
template <typename T>
class Queue {
public:
    explicit Queue(size_t cap) : cap_(cap) {}
    void Push(T v)
    {
        std::unique_lock lk(m_);
        cv_.wait(lk, [&] { return q_.size() < cap_; });
        q_.push_back(std::move(v));
        cv_.notify_all();
    }
    bool Pop(T& v)
    {
        std::unique_lock lk(m_);
        cv_.wait(lk, [&] { return !q_.empty() || closed_; });
        if (q_.empty()) return false;
        v = std::move(q_.front());
        q_.pop_front();
        cv_.notify_all();
        return true;
    }
    void Close()
    {
        std::lock_guard lk(m_);
        closed_ = true;
        cv_.notify_all();
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<T> q_;
    size_t cap_;
    bool closed_ = false;
};

uint64_t FileSize(const std::wstring& p)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    return GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) ? (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow : 0;
}

// Write + FlushFileBuffers: the data is on the device before the original can go.
bool WriteDurable(const std::wstring& path, const std::vector<uint8_t>& data, std::string& err, bool flush = true)
{
    // flush=false: write-through (data goes to the medium as it is written, no per-file cache-flush command,
    // which costs ~150 ms each on a big HDD).
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN | (flush ? 0 : FILE_FLAG_WRITE_THROUGH), nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = Format("create failed (error %lu)", GetLastError()); return false; }
    size_t done = 0;
    bool ok = true;
    while (done < data.size() && ok) {
        DWORD put = 0;
        ok = WriteFile(h, data.data() + done, DWORD(std::min<size_t>(data.size() - done, size_t(64) << 20)), &put, nullptr) && put;
        done += put;
    }
    if (flush) ok = ok && FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) err = Format("write failed (error %lu)", GetLastError());
    return ok;
}

// Unbuffered read-back (bypasses the file cache) compared byte for byte with what was written.
bool ReadBackEquals(const std::wstring& path, const std::vector<uint8_t>& expect)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    constexpr size_t kChunk = size_t(8) << 20;  // multiple of any sector size
    uint8_t* buf = static_cast<uint8_t*>(VirtualAlloc(nullptr, kChunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    size_t at = 0;
    bool ok = buf != nullptr;
    while (ok) {
        DWORD got = 0;
        if (!ReadFile(h, buf, DWORD(kChunk), &got, nullptr)) { ok = false; break; }
        if (got == 0) break;
        if (at + got > expect.size() || std::memcmp(buf, expect.data() + at, got) != 0) ok = false;
        at += got;
    }
    if (buf) VirtualFree(buf, 0, MEM_RELEASE);
    CloseHandle(h);
    return ok && at == expect.size();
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
    uint64_t phaseMB = 2048;
    for (int i = 2; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--apply") apply = true;
        else if (a == L"--delete-originals") del = true;
        else if (a == L"--all-names") allNames = true;
        else if (a == L"--log" && i + 1 < argc) logPath = argv[++i];
        else if (a == L"--limit" && i + 1 < argc) limit = size_t(_wtoll(argv[++i]));
        else if (a == L"--phase-mb" && i + 1 < argc) phaseMB = uint64_t(std::max(16LL, _wtoll(argv[++i])));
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
        const bool fresh = GetFileAttributesW(logPath.c_str()) == INVALID_FILE_ATTRIBUTES;
        log = _wfopen(logPath.c_str(), L"ab");
        if (log && fresh) fprintf(log,"status,source,target,source_bytes,jph_bytes,width,height,bits,detail\n");
    }

    Encoder enc;
    std::string err;
    if (!enc.Init(err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
    SetParallelFileReads(false);  // one sequential reader keeps a spinning disk streaming

    // Pipeline: read (1 thread, sequential) -> decode (3) -> GPU encode (this thread) -> verify/write/delete (3).
    struct Item {
        size_t index = 0;
        Buffer raw;
        ImagePtr img;
        std::vector<uint8_t> jph;
        bool existing = false;
        uint32_t w = 0, h = 0, bits = 0;
        std::string status, detail;
    };
    using ItemPtr = std::unique_ptr<Item>;
    // Per-stage time (ms, summed over threads) to see where a run spends its time.
    std::atomic<double> tRead{0}, tDecode{0}, tEncode{0}, tVerify{0}, tWrite{0}, tReadBack{0}, tDelete{0};
    auto add = [](std::atomic<double>& a, double v) { double c = a.load(); while (!a.compare_exchange_weak(c, c + v)) {} };
    Queue<ItemPtr> readQ(6), encQ(4), finQ(4);
    std::atomic<size_t> decodersLeft{3}, finishersLeft{3};

    // Disk phases: the reader reads one batch (~2 GB), then waits until the writer has written, flushed,
    // read back and committed that batch. A spinning disk then streams instead of seeking between the
    // originals and the new files.
    const uint64_t kPhaseBytes = phaseMB << 20;
    std::mutex phaseM;
    std::condition_variable phaseCv;
    size_t committedBatches = 0;
    std::vector<size_t> batchSizes;
    std::thread reader([&] {
        size_t i = 0;
        for (size_t b = 0; i < jobs.size(); ++b) {
            size_t n = 0;
            uint64_t bytes = 0;
            while (i + n < jobs.size() && (n == 0 || (bytes + jobs[i + n].srcBytes <= kPhaseBytes && n < 256))) bytes += jobs[i + n++].srcBytes;
            {
                std::lock_guard lk(phaseM);
                batchSizes.push_back(n);
            }
            phaseCv.notify_all();
            const double phaseStart = NowMs();
            uint64_t phaseBytes = 0;
            // Two readers: the drive gets a small queue to reorder (many ~7 MB files read faster this way).
            std::atomic<size_t> nextFile{i};
            std::atomic<uint64_t> readBytes{0};
            const size_t end = i + n;
            auto readFiles = [&] {
                size_t k;
                while ((k = nextFile.fetch_add(1)) < end) {
                    auto it = std::make_unique<Item>();
                    it->index = k;
                    const Job& j = jobs[k];
                    DeleteFileW((j.dst + L".tmp").c_str());  // leftover of an interrupted run
                    it->existing = GetFileAttributesW(j.dst.c_str()) != INVALID_FILE_ATTRIBUTES;
                    std::string err2;
                    const double tr = NowMs();
                    if (!ReadWholeFile(j.src, it->raw, err2)) { it->status = "failed"; it->detail = "read: " + err2; }
                    add(tRead, NowMs() - tr);
                    readBytes += it->raw.size();
                    readQ.Push(std::move(it));
                }
            };
            std::thread second(readFiles);
            readFiles();
            second.join();
            phaseBytes = readBytes;
            i = end;
            const double readDone = NowMs();
            std::unique_lock lk(phaseM);
            phaseCv.wait(lk, [&] { return committedBatches > b; });
            printf("    batch %zu: %zu files, read %.2f GB in %.1f s (%.0f MB/s, read+queue), then %.1f s until committed\n", b, n,
                phaseBytes / 1e9, (readDone - phaseStart) / 1000, phaseBytes / 1e6 / std::max(0.001, (readDone - phaseStart) / 1000),
                (NowMs() - readDone) / 1000);
            fflush(stdout);
        }
        readQ.Close();
    });
    std::vector<std::thread> decoders;
    for (int d = 0; d < 3; ++d)
        decoders.emplace_back([&] {
            ItemPtr it;
            while (readQ.Pop(it)) {
                if (it->status.empty()) {
                    std::string e;
                    DecodeOptions opt;
                    opt.computeStats = false;
                    opt.j2kPath = CpuGpu::ForceCpu;
                    const double td = NowMs();
                    it->img = DecodeMemory(it->raw.data(), it->raw.size(), FileNameOf(jobs[it->index].src), e, opt);
                    add(tDecode, NowMs() - td);
                    it->raw.Clear();
                    std::string why;
                    if (!it->img) { it->status = "failed"; it->detail = "decode: " + e; }
                    else if (!Eligible(*it->img, why)) { it->status = "skipped"; it->detail = why; }
                }
                encQ.Push(std::move(it));
            }
            if (--decodersLeft == 0) encQ.Close();
        });

    uint64_t done = 0, converted = 0, skipped = 0, failed = 0, deleted = 0, inBytes = 0, outBytes = 0;
    const double t0 = NowMs();

    // Stage 4a (3 threads): verification. Stage 4b (1 thread): sequential writes + batched commits.
    Queue<ItemPtr> writeQ(8);
    std::atomic<size_t> verifiersLeft{3};
    std::vector<std::thread> verifiers;
    for (int f = 0; f < 3; ++f)
        verifiers.emplace_back([&] {
            ItemPtr it;
            while (finQ.Pop(it)) {
                const Job& j = jobs[it->index];
                if (it->status.empty() && it->existing) {
                    // A .jph is already there (earlier run or Luciora): keep it only if it matches exactly.
                    std::string e2;
                    ImagePtr back = DecodeFile(j.dst, e2, DecodeOptions{CpuGpu::ForceCpu, nullptr, false});
                    if (back && SamePixels(*it->img, *back)) it->status = "verified-existing";
                    else { it->status = "failed"; it->detail = "existing .jph differs from the original; both kept"; }
                } else if (it->status.empty()) {
                    // Independent check: OpenJPH decodes the new codestream, pixels must be identical.
                    std::string e2;
                    const double tv = NowMs();
                    ImagePtr back = DecodeMemory(it->jph.data(), it->jph.size(), L"x.jph", e2, DecodeOptions{CpuGpu::ForceCpu, nullptr, false});
                    add(tVerify, NowMs() - tv);
                    if (!back || !SamePixels(*it->img, *back)) { it->status = "failed"; it->detail = "verification mismatch"; }
                    else it->status = apply ? "verified" : "dry-run";
                }
                if (it->img) { it->w = it->img->width; it->h = it->img->height; it->bits = it->img->bitDepth; }
                it->img.reset();  // only the encoded bytes are needed from here on
                writeQ.Push(std::move(it));
            }
            if (--verifiersLeft == 0) writeQ.Close();
        });

    auto record = [&](Item& it, uint64_t jphBytes) {
        const Job& j = jobs[it.index];
        const bool ok = it.status.rfind("converted", 0) == 0 || it.status.rfind("verified", 0) == 0 || it.status == "dry-run";
        if (ok) { ++converted; inBytes += j.srcBytes; outBytes += jphBytes; if (it.status.ends_with("+deleted")) ++deleted; }
        else if (it.status == "skipped") ++skipped;
        else ++failed;
        ++done;
        if (log) {
            fprintf(log, "%s,%s,%s,%llu,%llu,%u,%u,%u,%s\n", it.status.c_str(), Csv(j.src).c_str(), Csv(j.dst).c_str(),
                static_cast<unsigned long long>(j.srcBytes), static_cast<unsigned long long>(jphBytes), it.w, it.h, it.bits,
                Csv(Utf8ToWide(it.detail)).c_str());
            fflush(log);
        }
        if (!ok || done % 200 == 0 || done == jobs.size()) {
            const double s = (NowMs() - t0) / 1000;
            const double rate = inBytes / 1e6 / std::max(s, 0.001);
            uint64_t left = 0;
            for (size_t k = it.index + 1; k < jobs.size(); ++k) left += jobs[k].srcBytes;
            printf("[%llu/%zu] ok %llu skip %llu fail %llu | %.2f GB -> %.2f GB (%.1f%%) | %.1f files/s, %.0f MB/s, ~%.1f h left%s%s\n",
                static_cast<unsigned long long>(done), jobs.size(), static_cast<unsigned long long>(converted),
                static_cast<unsigned long long>(skipped), static_cast<unsigned long long>(failed), inBytes / 1e9, outBytes / 1e9,
                inBytes ? 100.0 * outBytes / inBytes : 0.0, done / std::max(s, 0.001), rate, rate > 0 ? left / 1e6 / rate / 3600 : 0.0,
                ok ? "" : "  ", ok ? "" : (it.status + ": " + WideToUtf8(j.src) + " - " + it.detail).c_str());
            if (done % 1000 == 0)
                printf("    stage seconds: read %.0f decode %.0f encode %.0f verify %.0f write %.0f commit(flush+read-back) %.0f delete %.0f\n",
                    tRead / 1000, tDecode / 1000, tEncode / 1000, tVerify / 1000, tWrite / 1000, tReadBack / 1000, tDelete / 1000);
            fflush(stdout);
        }
    };

    std::thread writer([&] {
        std::vector<ItemPtr> pending;
        size_t batch = 0;
        auto processBatch = [&] {
            // 1) Sequential writes of the whole batch (no per-file flush).
            const double wStart = NowMs();
            uint64_t wBytes = 0;
            std::vector<ItemPtr> written;
            for (auto& it : pending) {
                const Job& j = jobs[it->index];
                if (it->status == "verified") {
                    const std::wstring tmp = j.dst + L".tmp";
                    std::string we;
                    const double tw = NowMs();
                    const bool ok = WriteDurable(tmp, it->jph, we, false) && MoveFileExW(tmp.c_str(), j.dst.c_str(), 0);
                    add(tWrite, NowMs() - tw);
                    if (ok) {
                        CopyTimes(j.src, j.dst);
                        wBytes += it->jph.size();
                        written.push_back(std::move(it));
                    } else {
                        DeleteFileW(tmp.c_str());
                        it->status = "failed";
                        it->detail = "write: " + (we.empty() ? std::string("rename failed") : we);
                        record(*it, 0);
                    }
                    continue;
                }
                uint64_t jphBytes = it->status == "dry-run" ? it->jph.size() : 0;
                if (it->status == "verified-existing") {
                    jphBytes = FileSize(j.dst);
                    if (del) {
                        if (DeleteFileW(j.src.c_str())) it->status += "+deleted";
                        else it->detail = Format("original kept (delete failed, error %lu)", GetLastError());
                    }
                }
                record(*it, jphBytes);
            }
            const double cStart = NowMs();
            // 2) Commit: each new file is flushed to the device and read back unbuffered (from the disk, not
            //    the cache); only then is its original deleted.
            std::mutex recordMutex;
            std::atomic<size_t> nextW{0};
            auto commitFiles = [&] {
                size_t k;
                while ((k = nextW.fetch_add(1)) < written.size()) {
                auto& w = written[k];
                const Job& j = jobs[w->index];
                const double tb = NowMs();
                // Written with write-through: read it back unbuffered (from the medium) and compare.
                const bool good = ReadBackEquals(j.dst, w->jph);
                add(tReadBack, NowMs() - tb);
                if (!good) {
                    w->status = "failed";
                    w->detail = "flush/read-back of the written .jph failed; original kept";
                } else {
                    w->status = "converted";
                    if (del) {
                        const double tx = NowMs();
                        const bool gone = DeleteFileW(j.src.c_str()) != 0;
                        add(tDelete, NowMs() - tx);
                        if (gone) w->status += "+deleted";
                        else w->detail = Format("original kept (delete failed, error %lu)", GetLastError());
                    }
                }
                std::lock_guard lk(recordMutex);
                record(*w, good ? w->jph.size() : 0);
                }
            };
            std::thread secondCommitter(commitFiles);  // two unbuffered read-backs in flight
            commitFiles();
            secondCommitter.join();
            printf("    batch %zu: wrote %.2f GB in %.1f s, read-back+delete %.1f s\n", batch, wBytes / 1e9,
                (cStart - wStart) / 1000, (NowMs() - cStart) / 1000);
            pending.clear();
            {
                std::lock_guard lk(phaseM);
                ++committedBatches;
            }
            phaseCv.notify_all();
            ++batch;
        };
        auto batchComplete = [&] {
            std::lock_guard lk(phaseM);
            return batch < batchSizes.size() && pending.size() == batchSizes[batch];
        };
        ItemPtr it;
        while (writeQ.Pop(it)) {
            pending.push_back(std::move(it));
            if (batchComplete()) processBatch();
        }
        if (!pending.empty()) processBatch();
    });

    // GPU stage.
    ItemPtr it;
    while (encQ.Pop(it)) {
        const bool needEncode = it->status.empty() && !it->existing;
        const double te = NowMs();
        const bool encoded = !needEncode || enc.Encode(*it->img, it->jph, err);
        if (needEncode) add(tEncode, NowMs() - te);
        if (!encoded) {
            it->status = "failed";
            it->detail = "encode: " + err;
        }
        finQ.Push(std::move(it));
    }
    finQ.Close();
    reader.join();
    for (auto& t : decoders) t.join();
    for (auto& t : verifiers) t.join();
    writer.join();
    if (log) fclose(log);
    printf("DONE: %llu converted/verified, %llu skipped, %llu failed, %llu originals deleted; %.2f GB -> %.2f GB (saved %.2f GB) in %.1f h\n",
        static_cast<unsigned long long>(converted), static_cast<unsigned long long>(skipped), static_cast<unsigned long long>(failed),
        static_cast<unsigned long long>(deleted), inBytes / 1e9, outBytes / 1e9, (double(inBytes) - double(outBytes)) / 1e9,
        (NowMs() - t0) / 3600000.0);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), failed ? 1 : 0);
    return 0;
}
