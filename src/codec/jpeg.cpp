// JPEG (libjpeg-turbo: 8/12-bit and lossless up to 16-bit, EXIF orientation) and JPEG-LS (CharLS).
//
// Large baseline JPEGs are decoded in horizontal strips on several threads. With restart markers (DRI) that
// fall on MCU-row boundaries, each strip starts at its own restart and decodes only its rows. Without them
// the entropy-coded data can only be walked from the start, so each strip uses TurboJPEG's partial
// decompression: rows above it are Huffman-decoded but get no IDCT, upsampling or colour conversion.
// The strips are front-loaded to balance that skipped work. Output is identical to a one-pass decode.
// Progressive JPEGs get a quick preview from their first (DC) scans while the full decode runs.
#include "codec/codec.h"
#include "cmyk.h"
#include "codec/igpu.h"
#include "codec/jpegtune.h"
#include "codec/nvj2k.h"
#include "codec/nvjpg.h"
#include "util.h"

#include <windows.h>

#include <cstdio>  // jpeglib.h needs FILE
#include <jpeglib.h>
#include <turbojpeg.h>
#include <charls/charls.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <csetjmp>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <vector>

namespace deneb {

namespace {
// EXIF orientation from APP1 (1 when absent).
int ExifOrientation(const uint8_t* d, size_t n)
{
    size_t p = 2;
    while (p + 4 <= n && d[p] == 0xFF) {
        const uint8_t m = d[p + 1];
        if (m == 0xDA || m == 0xD9) break;
        const uint16_t len = ReadBE16(d + p + 2);
        if (m == 0xE1 && len >= 16 && p + 2 + len <= n && !std::memcmp(d + p + 4, "Exif\0\0", 6)) {
            const uint8_t* t = d + p + 10;
            const size_t tn = len - 8;
            const bool le = t[0] == 'I';
            auto r16 = [&](size_t o) { return le ? ReadLE16(t + o) : ReadBE16(t + o); };
            auto r32 = [&](size_t o) { return le ? ReadLE32(t + o) : ReadBE32(t + o); };
            uint32_t ifd = r32(4);
            if (ifd + 2 > tn) return 1;
            uint16_t count = r16(ifd);
            for (uint16_t i = 0; i < count; ++i) {
                size_t e = ifd + 2 + size_t(i) * 12;
                if (e + 12 > tn) break;
                if (r16(e) == 0x0112) {
                    int o = r16(e + 8);
                    return o >= 1 && o <= 8 ? o : 1;
                }
            }
            return 1;
        }
        p += 2 + len;
    }
    return 1;
}

// Strip start rows for parallel decoding, aligned to iMCU rows. A strip starting at fraction s of the
// image first pays h*s for entropy-decoding the rows above it (h = entropy share of the decode time),
// so strip k gets T - h*s_k of the remaining rows, T = h / (1 - (1 - h)^n), and all strips finish
// together. The last bound is the image height.
std::vector<int> StripBounds(int height, int align, int n, double h)
{
    std::vector<int> b{0};
    const double t = h / (1.0 - std::pow(1.0 - h, n));
    double s = 0;
    for (int k = 1; k < n; ++k) {
        s += t - h * s;
        const int y = int(std::lround(s * height / align)) * align;
        if (y <= b.back()) continue;
        if (y >= height) break;
        b.push_back(y);
    }
    b.push_back(height);
    return b;
}

// Share of a libjpeg-turbo decode spent in Huffman decoding, which grows with the bit rate.
double EntropyShare(double bitsPerPixel) { return std::clamp(0.12 + 0.09 * bitsPerPixel, 0.15, 0.6); }

// DENEB_JPEG_THREADS sets both strip counts below (1 = one-pass decode, for testing); 0 when not set.
int JpegThreadsOverride()
{
    static const int n = [] {
        const char* e = std::getenv("DENEB_JPEG_THREADS");
        return std::max(0, e ? std::atoi(e) : 0);
    }();
    return n;
}

// Strips cut anywhere, the fixed rule: one a physical core of the fastest kind, 12 at most (measured best on the
// 32-thread Xeon). The strips are sized for cores of one speed, so one on a slower core (a hybrid CPU's E-core, a
// core's second thread) holds up the rest, and past a few strips the rows above that each decodes again are most of
// what more strips add: more power, which a laptop pays in clock speed. On an i9-14900HX (8 P-cores, 16 E-cores) a
// 45 MP JPEG without restart markers took 148 ms in 12 strips and 128 ms in 8, with 1.46 and 1.08 s of CPU time.
// With EnableJpegStripTuning the count is learned instead, starting from this (jpegtune.cpp).
int JpegThreads()
{
    const int v = JpegThreadsOverride();
    return v > 0 ? v : int(std::min({12u, PerformanceCores(), MaxThreads()}));
}

// The most strips now: 12, within MaxThreads(); 1 on a thread whose ParallelFor runs serially, where strips would only
// repeat the Huffman decoding one after another.
int MostStrips()
{
    const int v = JpegThreadsOverride();
    return v > 0 ? v : ThreadSerial() ? 1 : int(std::min(12u, MaxThreads()));
}

// Restart-marker strips repeat no work, so they use every thread Deneb may.
int RestartThreads()
{
    const int v = JpegThreadsOverride();
    return v > 0 ? v : int(MaxThreads());
}

// A single-scan baseline JPEG with restart markers can be cut at any restart that starts an MCU row: the
// strip's decoder reads the original headers, with the SOF height patched to the strip's, followed by the
// entropy-coded data from that restart on. Strips start only at every 8th restart interval, where the
// marker numbers (RST0..RST7) run as a fresh scan expects them. When the upsampling reads the chroma rows
// above and below (4:2:0, 4:4:0), a strip starts one boundary early and skips those rows, and ends one MCU
// row late, so every row sees the same neighbours as in a one-pass decode.
struct RestartLayout {
    size_t entropy = 0;    // first byte of the entropy-coded data
    size_t sofHeight = 0;  // offset of the SOF height field
    int mcusPerRow = 0, mcuRows = 0, mcuHeight = 0, interval = 0;
    bool context = false;  // the upsampling reads the neighbouring MCU rows
};

bool ParseRestartLayout(const uint8_t* d, size_t n, RestartLayout& L)
{
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
    int w = 0, h = 0, nf = 0, hmax = 1, vmax = 1, dri = 0, vs[4] = {};
    size_t p = 2;
    while (p + 4 <= n) {
        if (d[p] != 0xFF) return false;
        const uint8_t m = d[p + 1];
        if (m == 0xFF) { ++p; continue; }  // fill byte
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD9)) return false;  // no standalone marker belongs here
        const size_t len = ReadBE16(d + p + 2);
        if (len < 2 || p + 2 + len > n) return false;
        const uint8_t* s = d + p + 4;
        if (m == 0xC0 || m == 0xC1) {  // baseline or extended sequential, Huffman-coded
            nf = len >= 8 ? s[5] : 0;
            if (nf != 1 && nf != 3 && nf != 4) return false;
            if (len != 8 + 3 * size_t(nf) || s[0] != 8) return false;
            h = ReadBE16(s + 1);
            w = ReadBE16(s + 3);
            for (int i = 0; i < nf; ++i) {
                const int hs = s[7 + 3 * i] >> 4;
                vs[i] = s[7 + 3 * i] & 15;
                if (hs < 1 || hs > 4 || vs[i] < 1 || vs[i] > 4) return false;
                hmax = std::max(hmax, hs);
                vmax = std::max(vmax, vs[i]);
            }
            if (nf == 1 && (hmax != 1 || vmax != 1)) return false;
            L.sofHeight = p + 5;
        } else if (m >= 0xC2 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            return false;  // progressive, lossless or arithmetic-coded
        } else if (m == 0xDD) {
            dri = len == 4 ? ReadBE16(s) : 0;
        } else if (m == 0xDA) {
            if (!nf || !w || !h || !dri || s[0] != nf) return false;  // one scan holding every component
            L.entropy = p + 2 + len;
            L.mcusPerRow = (w + 8 * hmax - 1) / (8 * hmax);
            L.mcuHeight = 8 * vmax;
            L.mcuRows = (h + L.mcuHeight - 1) / L.mcuHeight;
            L.interval = dri;
            for (int i = 0; i < nf; ++i) L.context |= vs[i] < vmax;
            return true;
        }
        p += 2 + len;
    }
    return false;
}

// Where restart strips can start: every stepIntervals-th restart interval (a multiple of 8 that begins an MCU row),
// stepRows MCU rows apart; granules of them in the image.
struct RestartSteps {
    uint64_t intervals = 1, rows = 1, granules = 0;
};
RestartSteps StepsOf(const RestartLayout& L)
{
    RestartSteps r;
    const uint64_t interval = uint64_t(L.interval), perRow = uint64_t(L.mcusPerRow);
    r.intervals = std::lcm(uint64_t(8), perRow / std::gcd(interval, perRow));
    r.rows = r.intervals * interval / perRow;
    r.granules = (uint64_t(L.mcuRows) + r.rows - 1) / r.rows;
    return r;
}

// True when DecodeRestartStrips8 can take the file (from its headers: the markers themselves are checked as it
// decodes).
bool RestartStripsFit(const uint8_t* d, size_t n)
{
    RestartLayout L;
    return ParseRestartLayout(d, n, L) && RestartThreads() >= 2 && StepsOf(L).granules >= 4;
}

// A decode's request to stop (cancel may be null). Seen once, it stands for every strip of the decode: the flag may be
// taken back meanwhile (the file wanted again), and half of the strips would go on for nothing.
struct Stop {
    const std::atomic<bool>* cancel = nullptr;
    std::atomic<bool> seen{false};
    explicit Stop(const std::atomic<bool>* c) : cancel(c) {}
    bool Now()
    {
        if (seen.load(std::memory_order_relaxed)) return true;
        if (!cancel || !cancel->load(std::memory_order_relaxed)) return false;
        seen = true;
        return true;
    }
};

enum class RowsEnd { Good, Bad, Cancelled };  // how a decode of some rows ended

// Decodes rows [skip, skip + rows) of an 8-bit lossy JPEG whose stream is head (may be empty: a restart strip's patched
// headers) followed by d[from..n), to the same pixels as tj3Decompress8 with a cropping region of those rows. TurboJPEG
// takes all the data and does all the work in one call that cannot be stopped: seconds for a gigapixel one. Here libjpeg
// is given the data in pieces, and stop is looked at before each and between the rows, a few ms apart.
// strict: Bad on any warning and when the data ends early (a restart strip is then decoded the other way); else, as
// with TurboJPEG, what a damaged or cut file holds is shown, and only an error without a warning before it is Bad.
RowsEnd DecodeRows(const std::vector<uint8_t>& head, const uint8_t* d, size_t n, size_t from, int skip, int rows,
                   uint8_t* dst, int pitch, int pf, bool strict, Stop& stop, std::string& why)
{
    static constexpr size_t kPiece = size_t(512) << 10;
    enum { kError = 1, kCancelled = 2 };
    struct Err { jpeg_error_mgr pub; jmp_buf jb; bool warned; char msg[JMSG_LENGTH_MAX]; };
    struct Src { jpeg_source_mgr pub; const uint8_t* rest; size_t left; Stop* stop; bool strict; };
    Err err{};
    Src src{};
    jpeg_decompress_struct ci{};
    std::vector<JSAMPROW> rowp(static_cast<size_t>(rows));
    for (int i = 0; i < rows; ++i) rowp[size_t(i)] = dst + size_t(i) * size_t(pitch);
    ci.err = jpeg_std_error(&err.pub);
    err.pub.error_exit = [](j_common_ptr c) {
        Err* e = reinterpret_cast<Err*>(c->err);
        c->err->format_message(c, e->msg);
        longjmp(e->jb, kError);
    };
    err.pub.emit_message = [](j_common_ptr c, int level) { if (level < 0) reinterpret_cast<Err*>(c->err)->warned = true; };
    err.pub.output_message = [](j_common_ptr) {};
    if (const int r = setjmp(err.jb)) {
        jpeg_destroy_decompress(&ci);
        if (r == kCancelled) return RowsEnd::Cancelled;
        why = err.msg;
        return !strict && err.warned ? RowsEnd::Good : RowsEnd::Bad;
    }
    jpeg_create_decompress(&ci);
    ci.mem->max_memory_to_use = 0;  // (as TurboJPEG: a progressive one's coefficients all in memory)
    src.pub.next_input_byte = head.data();
    src.pub.bytes_in_buffer = head.size();
    src.rest = d + from;
    src.left = n - from;
    src.stop = &stop;
    src.strict = strict;
    src.pub.init_source = [](j_decompress_ptr) {};
    src.pub.fill_input_buffer = [](j_decompress_ptr c) -> boolean {
        static const JOCTET kEnd[2] = {0xFF, JPEG_EOI};
        Src* s = reinterpret_cast<Src*>(c->src);
        Err* e = reinterpret_cast<Err*>(c->err);
        if (s->stop->Now()) longjmp(e->jb, kCancelled);
        if (s->left) {
            s->pub.next_input_byte = s->rest;
            s->pub.bytes_in_buffer = std::min(s->left, kPiece);
            s->rest += s->pub.bytes_in_buffer;
            s->left -= s->pub.bytes_in_buffer;
            return TRUE;
        }
        e->warned = true;  // ran off the end of the file
        if (s->strict) longjmp(e->jb, kError);
        s->pub.next_input_byte = kEnd;
        s->pub.bytes_in_buffer = 2;
        return TRUE;
    };
    src.pub.skip_input_data = [](j_decompress_ptr c, long count) {
        if (count <= 0) return;
        while (size_t(count) > c->src->bytes_in_buffer) {
            count -= long(c->src->bytes_in_buffer);
            c->src->fill_input_buffer(c);
        }
        c->src->next_input_byte += count;
        c->src->bytes_in_buffer -= size_t(count);
    };
    src.pub.resync_to_restart = jpeg_resync_to_restart;
    src.pub.term_source = [](j_decompress_ptr) {};
    ci.src = &src.pub;
    jpeg_read_header(&ci, TRUE);
    // What tj3Decompress8 sets: accurate integer IDCT, fancy upsampling.
    ci.out_color_space = pf == TJPF_GRAY ? JCS_GRAYSCALE : pf == TJPF_CMYK ? JCS_CMYK : JCS_EXT_RGBA;
    ci.dct_method = JDCT_ISLOW;
    ci.do_fancy_upsampling = TRUE;
    jpeg_start_decompress(&ci);
    if (uint64_t(skip) + uint64_t(rows) > ci.output_height || uint64_t(ci.output_width) * uint64_t(ci.output_components) > uint64_t(pitch)) {
        jpeg_destroy_decompress(&ci);
        why = "not the size its header said";
        return RowsEnd::Bad;
    }
    bool good = skip == 0 || int(jpeg_skip_scanlines(&ci, JDIMENSION(skip))) == skip;
    while (good && int(ci.output_scanline) < skip + rows) {
        if (stop.Now()) longjmp(err.jb, kCancelled);
        good = jpeg_read_scanlines(&ci, rowp.data() + (ci.output_scanline - JDIMENSION(skip)),
                                   JDIMENSION(skip + rows) - ci.output_scanline) > 0;
    }
    // (the rows below are the next strip's; at the image's end TurboJPEG goes on to the end of the data)
    if (good && !strict && ci.output_scanline == ci.output_height) jpeg_finish_decompress(&ci);
    good = good && !(strict && err.warned);
    jpeg_destroy_decompress(&ci);
    if (!good) why = "rows missing";
    return good ? RowsEnd::Good : RowsEnd::Bad;
}

// Decodes an 8-bit lossy JPEG into dst in strips cut at restart markers. False when the file has none
// that fit, or on any trouble: the caller then decodes it the other way, unless stop was seen.
bool DecodeRestartStrips8(const uint8_t* d, size_t n, int h, uint8_t* dst, int pitch, int pf,
                          Stop& stop)
{
    const double t0 = NowMs();
    RestartLayout L;
    if (!ParseRestartLayout(d, n, L)) return false;
    const int threads = RestartThreads();
    const uint64_t mcus = uint64_t(L.mcusPerRow) * uint64_t(L.mcuRows);
    const uint64_t intervals = (mcus + uint64_t(L.interval) - 1) / uint64_t(L.interval);
    // Strip boundaries: restart intervals that start an MCU row and whose number is a multiple of 8.
    const RestartSteps steps = StepsOf(L);
    const uint64_t stepIntervals = steps.intervals, stepRows = steps.rows, granules = steps.granules;
    if (threads < 2 || granules < 4) return false;

    // Find the restart markers in chunks: count them all, and keep where every 8th interval starts.
    struct Chunk { size_t count = 0; int first = -1, last = -1; bool ordered = true; size_t end = SIZE_MAX; std::vector<size_t> starts; };
    const size_t begin = L.entropy;
    const size_t nChunks = std::clamp<size_t>((n - begin) >> 22, 1, size_t(threads) * 4);
    const size_t span = (n - begin + nChunks - 1) / nChunks;
    std::vector<Chunk> chunks(nChunks);
    ParallelFor(nChunks, [&](size_t c) {
        Chunk& k = chunks[c];
        const uint8_t* q = d + begin + c * span;
        const uint8_t* e = d + std::min(n, begin + (c + 1) * span);
        while (q < e && (q = static_cast<const uint8_t*>(std::memchr(q, 0xFF, size_t(e - q)))) != nullptr) {
            if (stop.Now()) return;
            const size_t p = size_t(q++ - d);
            if (p + 1 >= n) break;
            const uint8_t m = d[p + 1];
            if (m == 0x00 || m == 0xFF) continue;  // stuffed byte or fill
            if (m < 0xD0 || m > 0xD7) { k.end = p; break; }
            const int r = m - 0xD0;
            if (k.first < 0) k.first = r;
            else if (r != ((k.last + 1) & 7)) k.ordered = false;
            k.last = r;
            ++k.count;
            if (r == 7) k.starts.push_back(p + 2);
        }
    });
    if (stop.seen) return false;
    std::vector<size_t> starts{begin};  // starts[j]: first byte of restart interval 8j
    size_t count = 0, end = SIZE_MAX;
    int last = -1;
    for (const Chunk& k : chunks) {
        if (k.count) {
            if (!k.ordered || k.first != ((last + 1) & 7)) return false;
            last = k.last;
            count += k.count;
            starts.insert(starts.end(), k.starts.begin(), k.starts.end());
        }
        if (k.end != SIZE_MAX) { end = k.end; break; }
    }
    if (end == SIZE_MAX || d[end + 1] != 0xD9 || count + 1 != intervals) return false;
    const double tScan = NowMs();

    const size_t strips = size_t(std::min<uint64_t>(granules, uint64_t(threads) * 4));
    std::atomic<bool> ok{true};
    ParallelFor(strips, [&](size_t s) {
        if (!ok || stop.Now()) return;
        const uint64_t g0 = granules * s / strips, g1 = granules * (s + 1) / strips;
        const uint64_t ga = L.context && g0 > 0 ? g0 - 1 : g0;  // one boundary early for the rows above
        const uint64_t rowA = ga * stepRows, row0 = g0 * stepRows;
        const uint64_t row1 = std::min<uint64_t>(g1 * stepRows, uint64_t(L.mcuRows));
        const uint64_t rowC = std::min<uint64_t>(row1 + (L.context ? 1 : 0), uint64_t(L.mcuRows));
        const size_t j = size_t(ga * stepIntervals / 8);
        if (j >= starts.size()) { ok = false; return; }
        const int top = int(rowA) * L.mcuHeight;
        const int height = rowC == uint64_t(L.mcuRows) ? h - top : int(rowC - rowA) * L.mcuHeight;
        const int y0 = int(row0) * L.mcuHeight, y1 = std::min(h, int(row1) * L.mcuHeight);
        std::vector<uint8_t> head(d, d + L.entropy);
        head[L.sofHeight] = uint8_t(height >> 8);
        head[L.sofHeight + 1] = uint8_t(height);
        std::string why;
        if (DecodeRows(head, d, n, starts[j], y0 - top, y1 - y0, dst + size_t(y0) * size_t(pitch), pitch, pf, true, stop,
                       why) == RowsEnd::Bad)
            ok = false;
    });
    if (stop.seen) return false;
    Log("jpeg restart strips: %zu strips on %d threads, %zu restarts found in %.1f ms, decoded in %.1f ms%s", strips,
        threads, count, tScan - t0, NowMs() - tScan, ok ? "" : " (failed: decoding again without them)");
    return ok;
}

// Decodes an 8-bit lossy JPEG into dst in strips; false (with err) if any strip failed or stop
// was seen (err "cancelled"). samplesPerPixel: the
// components' samples a pixel has after the subsampling (1.5 for 4:2:0), which the strip count's learning weighs by.
bool DecodeStrips8(const uint8_t* data, size_t size, int w, int h, int mcuH, double samplesPerPixel, uint8_t* dst,
                   int pitch, int pf, std::string& err, Stop& stop)
{
    if (DecodeRestartStrips8(data, size, h, dst, pitch, pf, stop)) return true;
    if (stop.seen) { err = "cancelled"; return false; }
    const double t0 = NowMs();
    const double bpp = double(size) * 8.0 / (double(w) * h), share = EntropyShare(bpp);
    const bool fixed = JpegThreadsOverride() > 0;
    const jpegtune::Choice choice = fixed ? jpegtune::Choice{MostStrips()}
                                          : jpegtune::Choose(JpegThreads(), MostStrips(), ThreadLimited());
    const std::vector<int> b = StripBounds(h, mcuH, choice.strips, share);
    const size_t strips = b.size() - 1;
    std::vector<std::string> errs(strips);
    std::atomic<bool> ok{true};
    // Whether the decode ran alone: the CPU cycles of the process against those of the strips (a learned decode only).
    const bool learn = choice.state >= 0;
    ULONG64 process0 = 0, process1 = 0;
    std::atomic<uint64_t> own{0};
    if (learn) QueryProcessCycleTime(GetCurrentProcess(), &process0);
    const double t1 = NowMs();
    ParallelFor(strips, [&](size_t k) {
        ULONG64 c0 = 0, c1 = 0;
        if (learn) QueryThreadCycleTime(GetCurrentThread(), &c0);
        const RowsEnd r = DecodeRows({}, data, size, 0, b[k], b[k + 1] - b[k], dst + size_t(b[k]) * size_t(pitch), pitch, pf,
                                     false, stop, errs[k]);
        if (r == RowsEnd::Bad) ok = false;
        else errs[k].clear();  // (what a damaged file holds, as it is)
        if (learn) {
            QueryThreadCycleTime(GetCurrentThread(), &c1);
            own += c1 - c0;
        }
    });
    if (stop.seen) { err = "cancelled"; return false; }  // (nothing to learn from)
    const double ms = NowMs() - t1;
    if (learn) QueryProcessCycleTime(GetCurrentProcess(), &process1);
    const double others = double(process1 - process0) - double(own.load());
    const bool alone = ok && others < double(own.load()) / 6;
    jpegtune::Finish(choice, ms, double(w) * h * samplesPerPixel / 1e6, share, alone);
    const JpegStripDecode last = LastJpegStripDecode();
    Log("jpeg strips: %zu at %.2f bits a pixel, decoded in %.1f ms (%.1f in all)%s%s%s%s", strips, bpp, ms, NowMs() - t0,
        learn ? " for " : "", last.state.c_str(), choice.trial ? ", a trial" : "",
        !learn ? "" : alone ? "" : Format(", not counted: %.0f%% more cycles elsewhere", 100 * others / std::max(1.0, double(own.load()))).c_str());
    if (!ok) for (const auto& e : errs) if (!e.empty()) { err = "JPEG: " + e; break; }
    return ok;
}
}

int JpegOrientation(const uint8_t* d, size_t n) { return ExifOrientation(d, n); }

bool WantsJpegPreview(const uint8_t* d, size_t n)
{
    // Progressive (SOF2) and at least 4 MP: the one-pass decode takes long enough to be worth a preview.
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
    size_t p = 2;
    while (p + 9 < n && d[p] == 0xFF) {
        const uint8_t m = d[p + 1];
        if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7) || m == 0x01) { p += 2; continue; }
        const uint16_t len = ReadBE16(d + p + 2);
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC)
            return m == 0xC2 && d[p + 4] == 8 && uint64_t(ReadBE16(d + p + 5)) * ReadBE16(d + p + 7) >= 4000000;
        if (m == 0xDA || m == 0xD9) return false;
        p += 2 + size_t(len);
    }
    return false;
}

bool DecodeJpegPreview(const uint8_t* data, size_t size, Image& out, std::string& err, const std::atomic<bool>* cancel)
{
    if (std::string no; DecodeJpegDc(data, size, out, no, cancel)) return true;
    if (cancel && *cancel) { err = "cancelled"; return false; }
    // (libjpeg gives something of a file cut short in it, too)
    struct ErrMgr { jpeg_error_mgr pub; jmp_buf jb; };
    ErrMgr jerr{};
    jpeg_decompress_struct ci{};
    ci.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = [](j_common_ptr c) { longjmp(reinterpret_cast<ErrMgr*>(c->err)->jb, 1); };
    jerr.pub.output_message = [](j_common_ptr) {};
    std::vector<JSAMPROW> rows;
    if (setjmp(jerr.jb)) {
        jpeg_destroy_decompress(&ci);
        err = "JPEG preview failed";
        return false;
    }
    jpeg_create_decompress(&ci);
    jpeg_mem_src(&ci, data, static_cast<unsigned long>(size));
    jpeg_read_header(&ci, TRUE);
    const bool gray = ci.jpeg_color_space == JCS_GRAYSCALE;
    if (!ci.progressive_mode || ci.data_precision != 8 || (!gray && ci.jpeg_color_space != JCS_YCbCr)) {
        jpeg_destroy_decompress(&ci);
        return false;
    }
    ci.buffered_image = TRUE;
    ci.scale_num = 1;
    ci.scale_denom = 8;  // DC only: each 8x8 block becomes one pixel
    ci.out_color_space = gray ? JCS_GRAYSCALE : JCS_EXT_RGBA;
    ci.do_fancy_upsampling = FALSE;
    jpeg_start_decompress(&ci);
    // Read scans until every component has its DC coefficients (often one interleaved scan).
    auto haveDc = [&] {
        for (int c = 0; c < ci.num_components; ++c)
            if (ci.coef_bits[c][0] < 0) return false;
        return true;
    };
    while (!haveDc()) {
        const int r = jpeg_consume_input(&ci);
        if (r == JPEG_SUSPENDED || r == JPEG_REACHED_EOI) break;
    }
    if (!haveDc()) { jpeg_destroy_decompress(&ci); err = "JPEG preview: no DC scan"; return false; }
    jpeg_start_output(&ci, ci.input_scan_number);
    out.Allocate(ci.output_width, ci.output_height, gray ? 1 : 3, PixelType::U8, 8);
    rows.resize(ci.output_height);
    for (uint32_t y = 0; y < ci.output_height; ++y) rows[y] = out.Row(y);
    while (ci.output_scanline < ci.output_height)
        jpeg_read_scanlines(&ci, rows.data() + ci.output_scanline, ci.output_height - ci.output_scanline);
    out.scale = 8;
    out.fullWidth = ci.image_width;
    out.fullHeight = ci.image_height;
    jpeg_destroy_decompress(&ci);  // the rest of the file is the full decode's business
    const int o = ExifOrientation(data, size);
    ApplyOrientation(out, o);
    out.orientation = o;
    if (o >= 5) std::swap(out.fullWidth, out.fullHeight);
    out.format = "JPEG";
    out.decoder = "libjpeg-turbo (DC preview)";
    return true;
}

bool JpegColorSize(const uint8_t* data, size_t size, uint32_t& width, uint32_t& height)
{
    tjhandle tj = tj3Init(TJINIT_DECOMPRESS);
    if (!tj) return false;
    bool ok = tj3DecompressHeader(tj, data, size) == 0 && tj3Get(tj, TJPARAM_PRECISION) == 8 && tj3Get(tj, TJPARAM_LOSSLESS) != 1;
    if (ok) {
        const int cs = tj3Get(tj, TJPARAM_COLORSPACE);
        ok = cs == TJCS_YCbCr || cs == TJCS_RGB;
        width = uint32_t(tj3Get(tj, TJPARAM_JPEGWIDTH));
        height = uint32_t(tj3Get(tj, TJPARAM_JPEGHEIGHT));
    }
    tj3Destroy(tj);
    return ok;
}

bool DecodeJpegScaled(const uint8_t* data, size_t size, int scale, Image& out, uint32_t& width, uint32_t& height,
                      std::string& err)
{
    tjhandle tj = tj3Init(TJINIT_DECOMPRESS);
    if (!tj) { err = "TurboJPEG init failed"; return false; }
    bool ok = false;
    if (tj3DecompressHeader(tj, data, size) != 0) {
        err = std::string("JPEG: ") + tj3GetErrorStr(tj);
    } else if (tj3Get(tj, TJPARAM_PRECISION) != 8 || tj3Get(tj, TJPARAM_LOSSLESS) == 1) {
        err = "JPEG: not 8-bit lossy";
    } else {
        const int cs = tj3Get(tj, TJPARAM_COLORSPACE);
        const int w = tj3Get(tj, TJPARAM_JPEGWIDTH), h = tj3Get(tj, TJPARAM_JPEGHEIGHT);
        const tjscalingfactor factor{1, scale};
        if (cs != TJCS_YCbCr && cs != TJCS_RGB) {
            err = "JPEG: not colour";
        } else if (w < 64 || h < 64 || tj3SetScalingFactor(tj, factor) != 0) {
            err = "JPEG: too small";
        } else {
            out.Allocate(uint32_t(TJSCALED(w, factor)), uint32_t(TJSCALED(h, factor)), 3, PixelType::U8, 8);
            const int r = tj3Decompress8(tj, data, size, out.pixels.data(), int(out.RowBytes()), TJPF_RGB);
            ok = r == 0 || tj3GetErrorCode(tj) == TJERR_WARNING;
            if (!ok) err = std::string("JPEG: ") + tj3GetErrorStr(tj);
            width = uint32_t(w);
            height = uint32_t(h);
        }
    }
    tj3Destroy(tj);
    return ok;
}

bool DecodeJpegThumbnail(const uint8_t* data, size_t size, uint32_t thumbSize, Image& out, std::string& err)
{
    // A large progressive one from its DC: libjpeg would take memory for all of its coefficients first.
    if (std::string no; WantsJpegPreview(data, size) && DecodeJpegDc(data, size, out, no)) {
        if (std::max(out.width, out.height) >= thumbSize) { out.scale = 1; out.fullWidth = out.fullHeight = 0; return true; }
        out = Image();
    }
    tjhandle tj = tj3Init(TJINIT_DECOMPRESS);
    if (!tj) { err = "TurboJPEG init failed"; return false; }
    bool ok = false;
    if (tj3DecompressHeader(tj, data, size) == 0 && tj3Get(tj, TJPARAM_PRECISION) == 8 && tj3Get(tj, TJPARAM_LOSSLESS) != 1) {
        const int w = tj3Get(tj, TJPARAM_JPEGWIDTH), h = tj3Get(tj, TJPARAM_JPEGHEIGHT);
        const int cs = tj3Get(tj, TJPARAM_COLORSPACE);
        const bool gray = cs == TJCS_GRAY;
        const bool cmyk = cs == TJCS_CMYK || cs == TJCS_YCCK;
        const int pf = gray ? TJPF_GRAY : cmyk ? TJPF_CMYK : TJPF_RGBA;
        // The largest reduction whose long side still covers the thumbnail (DCT scaling: no full-size buffer).
        tjscalingfactor factor{1, 1};
        for (const int d : {8, 4, 2}) {
            const tjscalingfactor f{1, d};
            if (uint32_t(TJSCALED(std::max(w, h), f)) >= thumbSize) { factor = f; break; }
        }
        if (tj3SetScalingFactor(tj, factor) == 0) {
            const int sw = TJSCALED(w, factor), sh = TJSCALED(h, factor);
            out.Allocate(uint32_t(sw), uint32_t(sh), gray ? 1 : 3, PixelType::U8, 8);
            const int r = tj3Decompress8(tj, data, size, out.pixels.data(), int(out.RowBytes()), pf);
            if (r == 0 || tj3GetErrorCode(tj) == TJERR_WARNING) {
                ok = true;
                if (cmyk) {  // a thumbnail is RGB: the inks (stored inverted, as Adobe writes them) through the file's profile
                    InvertCmykSamples(out);
                    SourceMeta meta;
                    ReadSourceMeta(data, size, L"cmyk.jpg", meta);
                    out.cmyk = CmykTable::For(meta.icc.data(), meta.icc.size());
                    if (const auto rgb = CmykToRgbImage(out)) out.pixels = std::move(rgb->pixels);
                    out.cmyk.reset();
                }
                out.format = "JPEG";
                out.decoder = "libjpeg-turbo";
                out.details = "1/" + std::to_string(factor.denom) + " scale";
                out.orientation = ExifOrientation(data, size);
                ApplyOrientation(out, out.orientation);
            } else {
                err = std::string("JPEG: ") + tj3GetErrorStr(tj);
            }
        }
    }
    tj3Destroy(tj);
    return ok;
}

bool DecodeJpeg(const uint8_t* data, size_t size, Image& out, std::string& err, const std::atomic<bool>* cancel)
{
    Stop stop(cancel);
    if (stop.Now()) { err = "cancelled"; return false; }
    const double t0 = NowMs();
    tjhandle tj = tj3Init(TJINIT_DECOMPRESS);
    if (!tj) { err = "TurboJPEG init failed"; return false; }
    bool ok = false;
    if (tj3DecompressHeader(tj, data, size) == 0) {
        const int w = tj3Get(tj, TJPARAM_JPEGWIDTH), h = tj3Get(tj, TJPARAM_JPEGHEIGHT);
        const int prec = tj3Get(tj, TJPARAM_PRECISION);
        const int cs = tj3Get(tj, TJPARAM_COLORSPACE);
        const bool lossless = tj3Get(tj, TJPARAM_LOSSLESS) == 1;
        const bool gray = cs == TJCS_GRAY;
        const bool cmyk = cs == TJCS_CMYK || cs == TJCS_YCCK;
        // TJPF_RGBA (unlike RGBX) guarantees the 4th sample is the maximum value: no alpha fill pass.
        const int pf = gray ? TJPF_GRAY : cmyk ? TJPF_CMYK : TJPF_RGBA;
        const PixelType type = prec <= 8 ? PixelType::U8 : PixelType::U16;
        out.Allocate(uint32_t(w), uint32_t(h), gray ? 1 : 3, type, uint32_t(prec));
        const int pitch = int(out.RowBytes() / BytesPerSample(type));
        const int subsamp = tj3Get(tj, TJPARAM_SUBSAMP);
        const bool strips = prec <= 8 && !lossless && tj3Get(tj, TJPARAM_PROGRESSIVE) != 1 && subsamp >= 0 &&
                            uint64_t(w) * uint64_t(h) >= 2000000 && MostStrips() > 1;
        // One pass over a large one (progressive, or on one thread): through libjpeg's own interface too, to be stopped.
        const bool own = !strips && prec <= 8 && !lossless && uint64_t(w) * uint64_t(h) >= 2000000;
        int r = -1;
        if (own) {
            const RowsEnd end = DecodeRows({}, data, size, 0, 0, h, out.pixels.data(), pitch, pf, false, stop, err);
            ok = end == RowsEnd::Good;
            r = ok ? 0 : -1;
            err = ok ? std::string() : end == RowsEnd::Cancelled ? "cancelled" : "JPEG: " + err;
        } else if (strips) {
            // Samples a pixel: 1 gray, else luma plus two chroma blocks for each MCU's luma blocks (1.5 for 4:2:0).
            const double samples = gray ? 1.0 : 1.0 + 128.0 / (tjMCUWidth[subsamp] * tjMCUHeight[subsamp]);
            ok = DecodeStrips8(data, size, w, h, tjMCUHeight[subsamp], samples, out.pixels.data(), pitch, pf, err,
                               stop);
            r = ok ? 0 : -1;
        } else if (prec <= 8) r = tj3Decompress8(tj, data, size, out.pixels.data(), pitch, pf);
        // (lossless too: libjpeg-turbo decodes 9 to 12 bits of either kind in its 12-bit samples, 13 to 16 in 16-bit)
        else if (prec <= 12) r = tj3Decompress12(tj, data, size, reinterpret_cast<short*>(out.pixels.data()), pitch, pf);
        else r = tj3Decompress16(tj, data, size, reinterpret_cast<unsigned short*>(out.pixels.data()), pitch, pf);
        if (r == 0 || (!strips && !own && tj3GetErrorCode(tj) == TJERR_WARNING)) {
            ok = true;
            if (cmyk) {  // kept as inks (cmyk.h): stored inverted, as Adobe writes them; drawn through the file's profile
                InvertCmykSamples(out);
                SourceMeta meta;
                ReadSourceMeta(data, size, L"cmyk.jpg", meta);
                out.cmyk = CmykTable::For(meta.icc.data(), meta.icc.size());
            }
            out.format = lossless ? "JPEG (lossless)" : prec > 8 ? "JPEG (12-bit)" : "JPEG";
            out.decoder = "libjpeg-turbo";
            if (cmyk) out.details = cs == TJCS_YCCK ? "CMYK (YCCK)" : "CMYK";
            out.orientation = ExifOrientation(data, size);
            ApplyOrientation(out, out.orientation);
        } else if (stop.seen) {
            Log("jpeg %dx%d: not wanted any more, given up after %.1f ms", w, h, NowMs() - t0);
        } else if (!strips && !own) {
            err = std::string("JPEG: ") + tj3GetErrorStr(tj);
        }
    } else {
        err = std::string("JPEG: ") + tj3GetErrorStr(tj);
    }
    tj3Destroy(tj);
    return ok;
}

bool DecodeJpegUnmarkedRgb(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    // (TurboJPEG keeps the colour space it read: only libjpeg's own interface lets it be set before the decode)
    struct ErrMgr { jpeg_error_mgr pub; jmp_buf jb; char msg[JMSG_LENGTH_MAX]; };
    ErrMgr jerr{};
    jpeg_decompress_struct ci{};
    ci.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = [](j_common_ptr c) {
        ErrMgr* e = reinterpret_cast<ErrMgr*>(c->err);
        c->err->format_message(c, e->msg);
        longjmp(e->jb, 1);
    };
    jerr.pub.output_message = [](j_common_ptr) {};
    std::vector<JSAMPROW> rows;
    if (setjmp(jerr.jb)) {
        jpeg_destroy_decompress(&ci);
        err = std::string("JPEG: ") + jerr.msg;
        return false;
    }
    jpeg_create_decompress(&ci);
    jpeg_mem_src(&ci, data, static_cast<unsigned long>(size));
    jpeg_read_header(&ci, TRUE);
    // libjpeg's guess for these is YCbCr (for a lossless JPEG already RGB; 'R','G','B' IDs say RGB themselves).
    const jpeg_component_info* k = ci.comp_info;
    const bool unmarked = ci.num_components == 3 && !ci.saw_JFIF_marker && !ci.saw_Adobe_marker &&
                          ci.jpeg_color_space == JCS_YCbCr && ci.data_precision == 8 &&
                          !(k[0].component_id == 1 && k[1].component_id == 2 && k[2].component_id == 3);
    if (!unmarked) {
        jpeg_destroy_decompress(&ci);
        return false;
    }
    ci.jpeg_color_space = JCS_RGB;
    ci.out_color_space = JCS_EXT_RGBA;  // what DecodeJpeg's TJPF_RGBA gives: the 4th sample at its maximum
    ci.dct_method = JDCT_ISLOW;
    ci.do_fancy_upsampling = TRUE;
    jpeg_start_decompress(&ci);
    out.Allocate(ci.output_width, ci.output_height, 3, PixelType::U8, 8);
    rows.resize(ci.output_height);
    for (uint32_t y = 0; y < ci.output_height; ++y) rows[y] = out.Row(y);
    while (ci.output_scanline < ci.output_height)
        jpeg_read_scanlines(&ci, rows.data() + ci.output_scanline, ci.output_height - ci.output_scanline);
    jpeg_destroy_decompress(&ci);
    out.format = "JPEG";
    out.decoder = "libjpeg-turbo";
    out.details = "RGB-coded";
    return true;
}

namespace {
std::atomic<bool> g_gpuGates{true};  // SetJpegGpuGates
}

void SetJpegGpuGates(bool on)
{
    g_gpuGates = on;
}

std::string JpegGpuWhyNot(const uint8_t* data, size_t size, bool memory)
{
    // Where the GPU is faster, measured in the viewer (i9-14900HX, RTX 4060 Laptop): a baseline JPEG from 8 MP
    // (below, the CPU's strips are as quick: 6 MP 17 ms either way; 12 MP 34 ms against 27), a progressive one
    // from 1 MP (one thread on the CPU: 1 MP 11 ms against 6, 24 MP 273 against 113). Never a baseline JPEG with
    // restart markers the CPU's restart strips can cut at (cameras write them, and Deneb's own JPEGs have one an
    // MCU row), given 4 threads: those take 3 to 6 times less on the CPU at every size (12 MP 7 ms against 21,
    // 100 MP 44 against 176, a 393 MP 4:4:4 121 against 719), and still no more on 4 cores alone (100 MP 164,
    // 393 MP 448).
    constexpr uint64_t kLeastBaseline = 8000000, kLeastProgressive = 1000000;
    tjhandle tj = tj3Init(TJINIT_DECOMPRESS);
    if (!tj) return "no JPEG decoder";
    std::string why;
    if (tj3DecompressHeader(tj, data, size) != 0) {
        why = "its header cannot be read";
    } else {
        const int cs = tj3Get(tj, TJPARAM_COLORSPACE);
        const uint64_t px = uint64_t(tj3Get(tj, TJPARAM_JPEGWIDTH)) * uint64_t(tj3Get(tj, TJPARAM_JPEGHEIGHT));
        const bool progressive = tj3Get(tj, TJPARAM_PROGRESSIVE) == 1;
        if (tj3Get(tj, TJPARAM_PRECISION) != 8 || tj3Get(tj, TJPARAM_LOSSLESS) == 1) why = "a 12-bit or lossless JPEG";
        else if (cs != TJCS_YCbCr && cs != TJCS_GRAY) why = "a CMYK or RGB-coded JPEG";
        else if (g_gpuGates && px < (progressive ? kLeastProgressive : kLeastBaseline))
            why = progressive ? "under 1 MP, as fast on the CPU" : "under 8 MP, as fast on the CPU";
        else if (g_gpuGates && !progressive && RestartThreads() >= 4 && RestartStripsFit(data, size))
            why = "restart markers, faster in strips on the CPU";
        if (why.empty() && memory) {
            const uint64_t w = uint64_t(tj3Get(tj, TJPARAM_JPEGWIDTH)), h = uint64_t(tj3Get(tj, TJPARAM_JPEGHEIGHT));
            const int ss = tj3Get(tj, TJPARAM_SUBSAMP);
            const bool gray = cs == TJCS_GRAY;
            uint64_t samples = w * h;
            if (!gray && ss >= 0 && ss < TJ_NUMSAMP) {  // the chroma planes, by the MCU's size against the 8x8 block
                const uint64_t sx = uint64_t(tjMCUWidth[ss] / 8), sy = uint64_t(tjMCUHeight[ss] / 8);
                samples += 2 * ((w + sx - 1) / sx) * ((h + sy - 1) / sy);
            } else if (!gray) {
                samples *= 3;
            }
            why = nvjpg::MemoryWhyNot(w, h, samples, gray ? 1 : 3);
        }
    }
    tj3Destroy(tj);
    return why;
}

std::string JpegIgpuWhyNot(const uint8_t* data, size_t size)
{
    // What the engine decodes, measured on an Intel UHD Graphics (Raptor Lake): baseline 4:2:0, 4:2:2 and gray
    // JPEGs, restart markers or not, odd sizes, up to 16384 pixels each way. 4:4:4 and 16400 across it never answers,
    // 20000 across and 16400 high it refuses. Under 2 MP the CPU decodes in one pass, in a few ms.
    constexpr uint64_t kLeast = 2000000;
    constexpr int kMostSide = 16384;
    tjhandle tj = tj3Init(TJINIT_DECOMPRESS);
    if (!tj) return "no JPEG decoder";
    std::string why;
    if (tj3DecompressHeader(tj, data, size) != 0) {
        why = "its header cannot be read";
    } else {
        const int w = tj3Get(tj, TJPARAM_JPEGWIDTH), h = tj3Get(tj, TJPARAM_JPEGHEIGHT);
        const int cs = tj3Get(tj, TJPARAM_COLORSPACE), ss = tj3Get(tj, TJPARAM_SUBSAMP);
        if (tj3Get(tj, TJPARAM_PRECISION) != 8 || tj3Get(tj, TJPARAM_LOSSLESS) == 1) why = "a 12-bit or lossless JPEG";
        else if (tj3Get(tj, TJPARAM_PROGRESSIVE) == 1) why = "progressive (the engine decodes baseline JPEGs)";
        else if (tj3Get(tj, TJPARAM_ARITHMETIC) == 1) why = "arithmetic-coded";
        else if (cs != TJCS_YCbCr && cs != TJCS_GRAY) why = "a CMYK or RGB-coded JPEG";
        else if (cs == TJCS_YCbCr && ss != TJSAMP_420 && ss != TJSAMP_422) why = "4:4:4 or other chroma the engine does not decode";
        else if (w > kMostSide || h > kMostSide) why = "over 16384 pixels across or high";
        else if (g_gpuGates && uint64_t(w) * uint64_t(h) < kLeast) why = "under 2 MP, as fast on the CPU";
        else if (g_gpuGates && RestartThreads() >= 4 && RestartStripsFit(data, size))
            why = "restart markers, faster in strips on the CPU";
    }
    tj3Destroy(tj);
    return why;
}

bool IsGpuJpegDecoder(const std::string& decoder)
{
    return decoder == "nvJPEG (GPU)" || decoder == igpu::kDecoderName || decoder.rfind("libtiff + ", 0) == 0;  // (a TIFF's JPEG tiles)
}

bool DecodeJpegGpu(const uint8_t* data, size_t size, Image& out, std::string& err, bool wait, CpuGpu path)
{
    auto oriented = [&] {
        out.format = "JPEG";
        out.orientation = ExifOrientation(data, size);
        ApplyOrientation(out, out.orientation);
        return true;
    };
    auto mpix = [&] { return double(out.width) * out.height / 1e6; };
    std::string igWhy;
    bool cpu = false;  // the CPU chosen for the image on screen
    if (path != CpuGpu::ForceGpu) {
        if (path == CpuGpu::ForceIgpu && igpu::GetState() != igpu::State::Ready) {
            igpu::StartInit();
            igpu::WaitReady(30000);
        }
        if (igpu::GetState() == igpu::State::Ready) {
            igWhy = JpegIgpuWhyNot(data, size);
            // A neighbour read ahead goes to the engine whenever it is free: the CPU is then the image on screen's
            // alone. The image on screen to the decoder fastest for it in this power state (igpu::ForScreen), its time
            // noted for that (the CPU's by the caller, DecodeMemory).
            if (igWhy.empty() && path == CpuGpu::Auto && wait) {
                igpu::ScreenDecodeBegins();
                const bool nv = nvj2k::GetState() == nvj2k::State::Ready && JpegGpuWhyNot(data, size).empty();
                std::string why;
                const igpu::Decoder d = igpu::ForScreen(nv, &why);
                if (d == igpu::Decoder::Nvjpeg) igWhy = "the image on screen to nvJPEG, " + why;
                if (d == igpu::Decoder::Cpu) {
                    igWhy = "the image on screen to the CPU, " + why;
                    cpu = true;
                }
            }
            if (!igWhy.empty()) igpu::Unclaim();  // (not one for the engine: neighbours may have it)
            const double t0 = NowMs();
            if (igWhy.empty() && igpu::Decode(data, size, out, igWhy, path == CpuGpu::ForceIgpu ? -1 : wait ? 40 : 0)) {
                igpu::ScreenDecodeDone(igpu::Decoder::Engine, NowMs() - t0, mpix());
                return oriented();
            }
            igpu::Unclaim();
        }
        if (path == CpuGpu::ForceIgpu) {
            err = igWhy.empty() ? "the iGPU's JPEG engine is unavailable (" + igpu::StatusText() + ")" : igWhy;
            return false;
        }
    }
    if (cpu) {
        err = igWhy;
        return false;
    }
    err = JpegGpuWhyNot(data, size, true);
    const double t0 = NowMs();
    if (err.empty() && nvjpg::Decode(data, size, out, err, wait)) {
        igpu::ScreenDecodeDone(igpu::Decoder::Nvjpeg, NowMs() - t0, mpix());
        return oriented();
    }
    if (!igWhy.empty()) err = err.empty() ? "iGPU: " + igWhy : "iGPU: " + igWhy + "; nvJPEG: " + err;
    return false;
}

void WarmUpJpegGpu()
{
    // A 256x256 4:2:0 JPEG, made here: what a camera's photo takes on the GPU, at a sliver of its size.
    constexpr int kSide = 256;
    std::vector<uint8_t> rgb(size_t(kSide) * kSide * 3);
    for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = uint8_t((i * 7) ^ (i >> 9));
    tjhandle tj = tj3Init(TJINIT_COMPRESS);
    if (!tj) {
        nvjpg::MarkWarm();
        return;
    }
    unsigned char* jpeg = nullptr;
    size_t n = 0;
    tj3Set(tj, TJPARAM_SUBSAMP, TJSAMP_420);
    tj3Set(tj, TJPARAM_QUALITY, 90);
    if (tj3Compress8(tj, rgb.data(), kSide, 0, kSide, TJPF_RGB, &jpeg, &n) == 0) {
        Image img;
        std::string err;
        nvjpg::Decode(jpeg, n, img, err, false);
    }
    tj3Free(jpeg);
    tj3Destroy(tj);
    nvjpg::MarkWarm();
}

bool DecodeJpegLS(const uint8_t* data, size_t size, Image& out, std::string& err)
{
    try {
        charls::jpegls_decoder dec(data, size, true);
        const charls::frame_info fi = dec.frame_info();
        const uint32_t nc = uint32_t(fi.component_count);
        if (nc < 1 || nc > 4) { err = "JPEG-LS: unsupported component count"; return false; }
        const PixelType type = fi.bits_per_sample <= 8 ? PixelType::U8 : PixelType::U16;
        const size_t bps = BytesPerSample(type);
        std::vector<uint8_t> tmp(dec.destination_size());
        dec.decode(tmp);
        out.Allocate(fi.width, fi.height, nc, type, uint32_t(fi.bits_per_sample));
        const bool planar = dec.interleave_mode() == charls::interleave_mode::none && nc > 1;
        const size_t plane = size_t(fi.width) * fi.height * bps;
        const uint32_t ch = out.channels;
        ParallelRange(fi.height, 32, [&](size_t y0, size_t y1) {
            for (size_t y = y0; y < y1; ++y) {
                uint8_t* row = out.Row(uint32_t(y));
                for (uint32_t x = 0; x < fi.width; ++x)
                    for (uint32_t c = 0; c < ch; ++c) {
                        uint8_t* dp = row + (size_t(x) * ch + c) * bps;
                        if (c >= nc) {  // alpha pad
                            if (bps == 1) *dp = 255;
                            else *reinterpret_cast<uint16_t*>(dp) = uint16_t((1u << fi.bits_per_sample) - 1);
                            continue;
                        }
                        const uint8_t* sp = planar ? tmp.data() + c * plane + (y * fi.width + x) * bps
                                                   : tmp.data() + ((y * fi.width + x) * nc + c) * bps;
                        std::memcpy(dp, sp, bps);
                    }
            }
        });
        out.format = "JPEG-LS";
        out.decoder = "CharLS";
        out.details = dec.near_lossless() == 0 ? "lossless" : Format("near-lossless %d", dec.near_lossless());
        return true;
    } catch (const std::exception& e) {
        err = std::string("JPEG-LS: ") + e.what();
        return false;
    }
}

} // namespace deneb
