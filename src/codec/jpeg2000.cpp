// JPEG 2000 family: JPH (HTJ2K file, 15444-15), JP2/JPX boxes, raw J2K/J2C/JHC codestreams.
// Routing: nvJPEG2000 on the GPU when ready; else for a lossless HT codestream the integrated GPU with OpenJPH
// (codec/j2kgpu.h) when it is up; OpenJPH for HT codestreams on the CPU; OpenJPEG otherwise.
#include "codec/codec.h"
#include "codec/j2kgpu.h"
#include "codec/nvj2k.h"

#include <openjph/ojph_codestream.h>
#include <openjph/ojph_file.h>
#include <openjph/ojph_mem.h>
#include <openjph/ojph_params.h>
#include <openjpeg.h>

#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

namespace deneb {

namespace {
struct J2kInfo {
    const uint8_t* cs = nullptr;
    size_t csSize = 0;
    bool isBox = false;
    char brand[5] = {0};
    bool ht = false;
    uint32_t width = 0, height = 0, nc = 0;
    uint32_t xsiz = 0, ysiz = 0, xo = 0, yo = 0;  // reference grid (SIZ)
    uint32_t prec[16] = {}, dx[16] = {}, dy[16] = {};
    bool sgnd[16] = {};
    uint32_t tileW = 0, tileH = 0, tilesX = 1, tilesY = 1;
    int enumcs = 0;
    bool palette = false;
    bool reversible = false;
    int levels = 0;
};

bool ParseCodestream(const uint8_t* d, size_t n, J2kInfo& info, std::string& err)
{
    if (n < 4 || d[0] != 0xFF || d[1] != 0x4F) { err = "JPEG 2000: missing SOC marker"; return false; }
    size_t p = 2;
    while (p + 4 <= n) {
        if (d[p] != 0xFF) { err = "JPEG 2000: bad marker"; return false; }
        const uint8_t m = d[p + 1];
        if (m == 0x90 || m == 0x93 || m == 0xD9) break;  // SOT / SOD / EOC: end of main header
        const uint16_t len = ReadBE16(d + p + 2);
        if (len < 2 || p + 2 + len > n) { err = "JPEG 2000: truncated header"; return false; }
        const uint8_t* s = d + p + 4;
        if (m == 0x51 && len >= 38) {  // SIZ
            const uint16_t rsiz = ReadBE16(s);
            const uint32_t xsiz = ReadBE32(s + 2), ysiz = ReadBE32(s + 6), xo = ReadBE32(s + 10), yo = ReadBE32(s + 14);
            info.tileW = ReadBE32(s + 18);
            info.tileH = ReadBE32(s + 22);
            const uint32_t xto = ReadBE32(s + 26), yto = ReadBE32(s + 30);
            info.nc = ReadBE16(s + 34);
            // ISO 15444-1 A.5.1: the image and the first tile start inside the reference grid. Checked here, before
            // the sizes allocate anything (OpenJPH checks them only once it reads the stream).
            if (xsiz <= xo || ysiz <= yo || !info.tileW || !info.tileH || xto > xo || yto > yo ||
                uint64_t(xto) + info.tileW <= xo || uint64_t(yto) + info.tileH <= yo || !info.nc || info.nc > 16384) {
                err = "JPEG 2000: bad SIZ (image or tile outside the grid)";
                return false;
            }
            info.width = xsiz - xo;
            info.height = ysiz - yo;
            info.xsiz = xsiz; info.ysiz = ysiz; info.xo = xo; info.yo = yo;
            if (info.tileW) info.tilesX = (xsiz - xto + info.tileW - 1) / info.tileW;
            if (info.tileH) info.tilesY = (ysiz - yto + info.tileH - 1) / info.tileH;
            if (rsiz & 0x4000) info.ht = true;
            for (uint32_t c = 0; c < std::min<uint32_t>(info.nc, 16) && 38 + 3 * c + 2 < len; ++c) {
                const uint8_t ssiz = s[36 + 3 * c];
                info.sgnd[c] = (ssiz & 0x80) != 0;
                info.prec[c] = (ssiz & 0x7F) + 1;
                info.dx[c] = s[37 + 3 * c];
                info.dy[c] = s[38 + 3 * c];
            }
        } else if (m == 0x50) {  // CAP: Part 15 capabilities
            info.ht = true;
        } else if (m == 0x52 && len >= 12) {  // COD
            info.levels = s[5];
            const uint8_t cbStyle = s[8];
            info.reversible = s[9] == 1;
            if (cbStyle & 0x40) info.ht = true;
        }
        p += 2 + len;
    }
    if (!info.width || !info.height || !info.nc) { err = "JPEG 2000: missing SIZ"; return false; }
    return true;
}

bool ParseBoxes(const uint8_t* d, size_t n, J2kInfo& info, std::string& err)
{
    size_t p = 0;
    auto walk = [&](auto&& self, size_t begin, size_t end, bool top) -> bool {
        size_t q = begin;
        while (q + 8 <= end) {
            uint64_t len = ReadBE32(d + q);
            const uint8_t* type = d + q + 4;
            size_t hdr = 8;
            if (len == 1) {
                if (q + 16 > end) return false;
                len = (uint64_t(ReadBE32(d + q + 8)) << 32) | ReadBE32(d + q + 12);
                hdr = 16;
            } else if (len == 0) {
                len = end - q;
            }
            if (len < hdr || q + len > end) len = end - q;  // tolerate a short last box
            const uint8_t* body = d + q + hdr;
            const size_t blen = size_t(len - hdr);
            if (!std::memcmp(type, "ftyp", 4) && blen >= 4) {
                std::memcpy(info.brand, body, 4);
            } else if (!std::memcmp(type, "jp2h", 4)) {
                self(self, q + hdr, q + size_t(len), false);
            } else if (!std::memcmp(type, "colr", 4) && blen >= 7 && body[0] == 1) {
                info.enumcs = int(ReadBE32(body + 3));
            } else if (!std::memcmp(type, "pclr", 4)) {
                info.palette = true;
            } else if (!std::memcmp(type, "jp2c", 4) && top && !info.cs) {
                info.cs = body;
                info.csSize = blen;
            }
            q += size_t(len);
        }
        return true;
    };
    walk(walk, p, n, true);
    if (!info.cs) { err = "JPEG 2000: no codestream box"; return false; }
    return true;
}

PixelType ChooseType(uint32_t prec, bool sgnd) { return sgnd || prec > 16 ? PixelType::F32 : prec > 8 ? PixelType::U16 : PixelType::U8; }

// ---------------------------------------------------------------- OpenJPH (HT, CPU)
// Decodes one codestream into `out` at (ox, oy). `out` is already allocated (type/channels from SIZ).
bool OjphDecodeInto(ojph::infile_base& in, Image& out, uint32_t ox, uint32_t oy, const std::atomic<bool>* cancel,
    std::string& err, uint32_t skipLevels = 0)
{
    try {
        ojph::codestream cs;
        cs.read_headers(&in);
        if (skipLevels) cs.restrict_input_resolution(skipLevels, skipLevels);
        ojph::param_siz siz = cs.access_siz();
        const uint32_t nc = siz.get_num_components();
        const uint32_t w = siz.get_recon_width(0), h = siz.get_recon_height(0);
        if (ox + w > out.width || oy + h > out.height) { err = "OpenJPH: tile outside image"; return false; }
        const uint32_t srcCh = std::min<uint32_t>(out.srcChannels, nc);
        const PixelType type = out.type;
        cs.set_planar(false);
        cs.create();
        const uint32_t ch = out.channels;
        const size_t bps = BytesPerSample(type);
        const int64_t maxv = type == PixelType::U8 ? 255 : 65535;
        for (uint32_t y = 0; y < h; ++y) {
            if (cancel && (y & 63) == 0 && cancel->load()) { cs.close(); return false; }
            uint8_t* row = out.Row(oy + y) + size_t(ox) * ch * bps;
            for (uint32_t c = 0; c < nc; ++c) {
                ojph::ui32 comp = 0;
                ojph::line_buf* line = cs.pull(comp);
                if (comp >= srcCh) continue;
                const bool is64 = (line->flags & ojph::line_buf::LFT_64BIT) != 0;
                const bool isFloat = (line->flags & ojph::line_buf::LFT_INTEGER) == 0 && (line->flags & ojph::line_buf::LFT_32BIT);
                if (type == PixelType::F32) {
                    float* dp = reinterpret_cast<float*>(row) + comp;
                    for (uint32_t x = 0; x < w; ++x)
                        dp[size_t(x) * ch] = is64 ? float(line->i64[x]) : isFloat ? line->f32[x] : float(line->i32[x]);
                } else if (type == PixelType::U16) {
                    uint16_t* dp = reinterpret_cast<uint16_t*>(row) + comp;
                    if (is64) for (uint32_t x = 0; x < w; ++x) dp[size_t(x) * ch] = uint16_t(std::clamp<int64_t>(line->i64[x], 0, maxv));
                    else for (uint32_t x = 0; x < w; ++x) dp[size_t(x) * ch] = uint16_t(std::clamp<int32_t>(line->i32[x], 0, int32_t(maxv)));
                } else {
                    uint8_t* dp = row + comp;
                    const int32_t* sp = line->i32;
                    if (ch == 1) for (uint32_t x = 0; x < w; ++x) dp[x] = uint8_t(std::clamp<int32_t>(sp[x], 0, 255));
                    else for (uint32_t x = 0; x < w; ++x) dp[size_t(x) * ch] = uint8_t(std::clamp<int32_t>(sp[x], 0, 255));
                }
            }
            if (out.srcChannels == 3) {  // opaque padding channel
                for (uint32_t x = 0; x < w; ++x) {
                    uint8_t* px = row + (size_t(x) * 4 + 3) * bps;
                    if (type == PixelType::U8) *px = 255;
                    else if (type == PixelType::U16) *reinterpret_cast<uint16_t*>(px) = uint16_t((1u << out.bitDepth) - 1);
                    else *reinterpret_cast<float*>(px) = 1.0f;
                }
            }
        }
        cs.close();
        return true;
    } catch (const std::exception& e) {
        err = std::string("OpenJPH: ") + e.what();
    } catch (...) {
        err = "OpenJPH: decode failed";
    }
    return false;
}

bool OjphDecodeInto(const uint8_t* data, size_t size, Image& out, uint32_t ox, uint32_t oy, const std::atomic<bool>* cancel,
    std::string& err, uint32_t skipLevels = 0)
{
    ojph::mem_infile in;
    in.open(data, size);
    return OjphDecodeInto(in, out, ox, oy, cancel, err, skipLevels);
}

// Splits a multi-tile codestream into one standalone codestream per tile so tiles decode in parallel.
// Each tile keeps its absolute reference-grid position (image offset = tile origin), so code-block and
// precinct partitions and the wavelet parity are unchanged: the result is bit-identical.
// Nothing is copied: a tile is a list of segments, small rewritten headers in `owned` and tile-part
// bodies referenced in place in the original codestream.
struct TileStream {
    struct Seg {
        bool owned;
        size_t off, n;
    };
    std::vector<uint8_t> owned;
    std::vector<Seg> segs;
    uint32_t x0 = 0, y0 = 0;    // tile origin relative to the image origin
    uint32_t ax0 = 0, ay0 = 0;  // tile origin in the reference grid
};

// OpenJPH input over a TileStream's segments.
class SegmentInfile final : public ojph::infile_base {
public:
    // base, baseSize: the whole codestream the segments not owned are in.
    SegmentInfile(const TileStream& t, const uint8_t* base, size_t baseSize) : base_(base), baseSize_(baseSize)
    {
        size_t at = 0;
        for (const auto& sg : t.segs) {
            ptr_.push_back(sg.owned ? t.owned.data() + sg.off : base + sg.off);
            owned_.push_back(sg.owned);
            len_.push_back(sg.n);
            start_.push_back(at);
            at += sg.n;
        }
        total_ = at;
    }
    // A code block's bytes where they are (ports/openjph: OpenJPH then copies none), when they lie in one segment of the
    // codestream's own bytes, with the bytes OpenJPH's block decoder reads around them inside the codestream too.
    const ojph::ui8* deneb_direct(size_t size, size_t before, size_t after) override
    {
        if (pos_ >= total_) return nullptr;
        const size_t i = size_t(std::upper_bound(start_.begin(), start_.end(), pos_) - start_.begin()) - 1;
        const size_t in = pos_ - start_[i];
        if (owned_[i] || len_[i] - in < size) return nullptr;
        const uint8_t* p = ptr_[i] + in;
        const size_t at = size_t(p - base_);
        if (at < before || baseSize_ - at < size + after) return nullptr;
        pos_ += size;
        return p;
    }
    size_t read(void* dst, size_t size) override
    {
        size_t done = 0;
        auto* d = static_cast<uint8_t*>(dst);
        while (done < size && pos_ < total_) {
            const size_t i = size_t(std::upper_bound(start_.begin(), start_.end(), pos_) - start_.begin()) - 1;
            const size_t in = pos_ - start_[i], k = std::min(size - done, len_[i] - in);
            std::memcpy(d + done, ptr_[i] + in, k);
            done += k;
            pos_ += k;
        }
        return done;
    }
    int seek(ojph::si64 offset, enum infile_base::seek origin) override
    {
        const ojph::si64 base = origin == OJPH_SEEK_SET ? 0 : origin == OJPH_SEEK_CUR ? ojph::si64(pos_) : ojph::si64(total_);
        const ojph::si64 np = base + offset;
        if (np < 0 || np > ojph::si64(total_)) return -1;
        pos_ = size_t(np);
        return 0;
    }
    ojph::si64 tell() override { return ojph::si64(pos_); }
    bool eof() override { return pos_ >= total_; }

private:
    const uint8_t* base_;
    size_t baseSize_;
    std::vector<const uint8_t*> ptr_;
    std::vector<char> owned_;
    std::vector<size_t> len_, start_;
    size_t total_ = 0, pos_ = 0;
};

bool SplitTiles(const uint8_t* d, size_t n, std::vector<TileStream>& tiles)
{
    if (n < 4 || ReadBE16(d) != 0xFF4F) return false;
    size_t p = 2, sizPos = 0, sizLen = 0, firstSot = 0;
    std::vector<std::pair<size_t, size_t>> keep;  // main-header segments copied verbatim
    while (p + 4 <= n) {
        const uint16_t m = ReadBE16(d + p);
        if (m == 0xFF90) { firstSot = p; break; }
        const uint16_t len = ReadBE16(d + p + 2);
        if (len < 2 || p + 2 + len > n) return false;
        if (m == 0xFF51) { sizPos = p; sizLen = 2u + len; }
        else if (m == 0xFF60) return false;                 // PPM: packet headers live in the main header
        else if (m != 0xFF55 && m != 0xFF57) keep.emplace_back(p, 2u + len);  // drop TLM / PLM (lengths change)
        p += 2 + len;
    }
    if (!sizPos || !firstSot || sizLen < 40) return false;
    const uint8_t* s = d + sizPos + 4;
    const uint32_t xsiz = ReadBE32(s + 2), ysiz = ReadBE32(s + 6), xo = ReadBE32(s + 10), yo = ReadBE32(s + 14);
    const uint32_t xt = ReadBE32(s + 18), yt = ReadBE32(s + 22), xto = ReadBE32(s + 26), yto = ReadBE32(s + 30);
    if (!xt || !yt) return false;
    const uint32_t tilesX = (xsiz - xto + xt - 1) / xt, tilesY = (ysiz - yto + yt - 1) / yt;
    const size_t count = size_t(tilesX) * tilesY;
    if (count < 2 || count > 65535) return false;
    std::vector<std::vector<std::pair<size_t, size_t>>> parts(count);
    p = firstSot;
    while (p + 12 <= n) {
        const uint16_t m = ReadBE16(d + p);
        if (m == 0xFFD9) break;
        if (m != 0xFF90 || ReadBE16(d + p + 2) != 10) return false;
        const uint16_t isot = ReadBE16(d + p + 4);
        uint32_t psot = ReadBE32(d + p + 6);
        if (psot == 0) psot = uint32_t(n - p - ((n >= 2 && ReadBE16(d + n - 2) == 0xFFD9) ? 2 : 0));
        if (isot >= count || psot < 14 || p + psot > n) return false;
        parts[isot].emplace_back(p, psot);
        p += psot;
    }
    tiles.resize(count);
    for (size_t t = 0; t < count; ++t) {
        if (parts[t].empty()) return false;
        const uint32_t tx = uint32_t(t % tilesX), ty = uint32_t(t / tilesX);
        const uint32_t x0 = std::max(xto + tx * xt, xo), y0 = std::max(yto + ty * yt, yo);
        const uint32_t x1 = std::min(xto + (tx + 1) * xt, xsiz), y1 = std::min(yto + (ty + 1) * yt, ysiz);
        TileStream& ts = tiles[t];
        auto& b = ts.owned;
        // Owned header: SOC + rewritten SIZ + the other main-header markers.
        b.reserve(sizLen + 64 + parts[t].size() * 12);
        b.push_back(0xFF); b.push_back(0x4F);
        const size_t sizAt = b.size();
        b.insert(b.end(), d + sizPos, d + sizPos + sizLen);
        auto put32 = [&](size_t off, uint32_t v) { b[off] = uint8_t(v >> 24); b[off + 1] = uint8_t(v >> 16); b[off + 2] = uint8_t(v >> 8); b[off + 3] = uint8_t(v); };
        const size_t f = sizAt + 4;  // start of SIZ fields after marker + length + Rsiz(2)
        put32(f + 2, x1); put32(f + 6, y1); put32(f + 10, x0); put32(f + 14, y0);
        put32(f + 18, x1 - x0); put32(f + 22, y1 - y0); put32(f + 26, x0); put32(f + 30, y0);
        for (auto [off, len] : keep) b.insert(b.end(), d + off, d + off + len);
        ts.segs.push_back({true, 0, b.size()});
        // Tile-parts: 12-byte SOT copied (Isot -> 0), body referenced in place.
        for (auto [off, len] : parts[t]) {
            const size_t at = b.size();
            b.insert(b.end(), d + off, d + off + 12);
            b[at + 4] = 0; b[at + 5] = 0;
            ts.segs.push_back({true, at, 12});
            ts.segs.push_back({false, off + 12, len - 12});
        }
        const size_t eoc = b.size();
        b.push_back(0xFF); b.push_back(0xD9);
        ts.segs.push_back({true, eoc, 2});
        tiles[t].x0 = x0 - xo;
        tiles[t].y0 = y0 - yo;
        tiles[t].ax0 = x0;
        tiles[t].ay0 = y0;
    }
    return true;
}

bool DecodeOpenJph(const J2kInfo& info, Image& out, std::string& err, const std::atomic<bool>* cancel)
{
    const uint32_t nc = info.nc;
    if (nc == 0 || nc > 16) { err = "OpenJPH: bad component count"; return false; }
    uint32_t prec = 0;
    bool sgnd = false;
    for (uint32_t c = 0; c < nc; ++c) {
        if (info.dx[c] != 1 || info.dy[c] != 1) { err = "OpenJPH: subsampled components"; return false; }
        prec = std::max(prec, info.prec[c]);
        sgnd |= info.sgnd[c];
    }
    out.Allocate(info.width, info.height, std::min<uint32_t>(nc, 4), ChooseType(prec, sgnd), std::min<uint32_t>(prec, 16));
    std::vector<TileStream> tiles;
    if (info.tilesX * info.tilesY > 1 && SplitTiles(info.cs, info.csSize, tiles)) {
        std::atomic<bool> failed{false};
        std::string firstErr;
        std::mutex em;
        ParallelFor(tiles.size(), [&](size_t t) {
            if (failed) return;
            std::string e;
            SegmentInfile in(tiles[t], info.cs, info.csSize);
            if (!OjphDecodeInto(in, out, tiles[t].x0, tiles[t].y0, cancel, e)) {
                std::lock_guard lk(em);
                if (firstErr.empty()) firstErr = e;
                failed = true;
            }
        });
        if (!failed) {
            out.decoder = Format("OpenJPH (CPU, %zu tiles parallel)", tiles.size());
            return true;
        }
        if (cancel && cancel->load()) return false;
        Log("tile-parallel OpenJPH failed (%s), decoding sequentially", firstErr.c_str());
    }
    if (!OjphDecodeInto(info.cs, info.csSize, out, 0, 0, cancel, err)) return false;
    out.decoder = "OpenJPH (CPU)";
    return true;
}

// ---------------------------------------------------------------- OpenJPEG (classic + HT, CPU, multi-threaded)
struct MemStream {
    const uint8_t* d;
    size_t n, pos;
};
OPJ_SIZE_T OpjRead(void* buf, OPJ_SIZE_T nb, void* u)
{
    auto* m = static_cast<MemStream*>(u);
    if (m->pos >= m->n) return OPJ_SIZE_T(-1);
    size_t k = std::min<size_t>(nb, m->n - m->pos);
    std::memcpy(buf, m->d + m->pos, k);
    m->pos += k;
    return k;
}
OPJ_OFF_T OpjSkip(OPJ_OFF_T nb, void* u)
{
    auto* m = static_cast<MemStream*>(u);
    if (nb < 0) {
        OPJ_OFF_T back = std::min<OPJ_OFF_T>(-nb, OPJ_OFF_T(m->pos));
        m->pos -= size_t(back);
        return -back;
    }
    OPJ_OFF_T k = std::min<OPJ_OFF_T>(nb, OPJ_OFF_T(m->n - m->pos));
    m->pos += size_t(k);
    return k;
}
OPJ_BOOL OpjSeek(OPJ_OFF_T nb, void* u)
{
    auto* m = static_cast<MemStream*>(u);
    if (nb < 0 || size_t(nb) > m->n) return OPJ_FALSE;
    m->pos = size_t(nb);
    return OPJ_TRUE;
}
void OpjError(const char* msg, void* u)
{
    auto* s = static_cast<std::string*>(u);
    if (s->empty()) *s = msg;
    while (!s->empty() && (s->back() == '\n' || s->back() == '\r')) s->pop_back();
}
void OpjQuiet(const char*, void*) {}

bool DecodeOpenJpeg(const uint8_t* data, size_t size, bool isBox, Image& out, std::string& err, uint32_t reduce = 0)
{
    MemStream ms{data, size, 0};
    opj_stream_t* stream = opj_stream_create(1 << 20, OPJ_TRUE);
    opj_stream_set_user_data(stream, &ms, nullptr);
    opj_stream_set_user_data_length(stream, size);
    opj_stream_set_read_function(stream, OpjRead);
    opj_stream_set_skip_function(stream, OpjSkip);
    opj_stream_set_seek_function(stream, OpjSeek);
    opj_codec_t* codec = opj_create_decompress(isBox ? OPJ_CODEC_JP2 : OPJ_CODEC_J2K);
    std::string msg;
    opj_set_error_handler(codec, OpjError, &msg);
    opj_set_warning_handler(codec, OpjQuiet, nullptr);
    opj_set_info_handler(codec, OpjQuiet, nullptr);
    opj_dparameters_t params;
    opj_set_default_decoder_parameters(&params);
    params.cp_reduce = reduce;
    opj_image_t* img = nullptr;
    // (one thread: on the calling thread, no pool of its own: at the caller's priority)
    const int threads = int(MaxThreads());
    bool ok = opj_setup_decoder(codec, &params) && opj_codec_set_threads(codec, threads > 1 ? threads : 0) &&
              opj_read_header(stream, codec, &img) && opj_decode(codec, stream, img) && opj_end_decompress(codec, stream);
    if (ok && img && img->numcomps > 0) {
        const uint32_t w = reduce ? img->comps[0].w : img->x1 - img->x0, h = reduce ? img->comps[0].h : img->y1 - img->y0;
        const uint32_t nc = std::min<uint32_t>(img->numcomps, 4);
        uint32_t prec = 0;
        bool sgnd = false;
        for (uint32_t c = 0; c < nc; ++c) {
            prec = std::max<uint32_t>(prec, img->comps[c].prec);
            sgnd |= img->comps[c].sgnd != 0;
            if (!img->comps[c].data) ok = false;
        }
        if (ok) {
            const PixelType type = ChooseType(prec, sgnd);
            out.Allocate(w, h, nc, type, std::min<uint32_t>(prec, 16));
            const bool sycc = img->color_space == OPJ_CLRSPC_SYCC && nc >= 3;
            const uint32_t ch = out.channels;
            const float maxv = float((1u << std::min<uint32_t>(prec, 16)) - 1);
            ParallelRange(h, 16, [&](size_t y0, size_t y1) {
                for (size_t y = y0; y < y1; ++y) {
                    uint8_t* row = out.Row(uint32_t(y));
                    for (uint32_t x = 0; x < w; ++x) {
                        float v[4] = {0, 0, 0, 0};
                        for (uint32_t c = 0; c < nc; ++c) {
                            const opj_image_comp_t& cp = img->comps[c];
                            uint32_t sx = std::min<uint32_t>(x / std::max<uint32_t>(1, cp.dx), cp.w - 1);
                            uint32_t sy = std::min<uint32_t>(uint32_t(y) / std::max<uint32_t>(1, cp.dy), cp.h - 1);
                            v[c] = float(cp.data[size_t(sy) * cp.w + sx]);
                        }
                        if (sycc) {
                            const float off = float(1u << (prec - 1));
                            float Y = v[0], cb = v[1] - off, cr = v[2] - off;
                            v[0] = Y + 1.402f * cr;
                            v[1] = Y - 0.344136f * cb - 0.714136f * cr;
                            v[2] = Y + 1.772f * cb;
                        }
                        if (nc == 3) v[3] = type == PixelType::F32 ? 1.0f : maxv;
                        for (uint32_t c = 0; c < ch; ++c) {
                            if (type == PixelType::U8) row[size_t(x) * ch + c] = uint8_t(std::clamp(v[c], 0.0f, 255.0f) + (sycc ? 0.5f : 0));
                            else if (type == PixelType::U16)
                                reinterpret_cast<uint16_t*>(row)[size_t(x) * ch + c] = uint16_t(std::clamp(v[c], 0.0f, 65535.0f) + (sycc ? 0.5f : 0));
                            else reinterpret_cast<float*>(row)[size_t(x) * ch + c] = v[c];
                        }
                    }
                }
            });
        }
    }
    if (!ok && err.empty()) err = "OpenJPEG: " + (msg.empty() ? std::string("decode failed") : msg);
    if (img) opj_image_destroy(img);
    opj_destroy_codec(codec);
    opj_stream_destroy(stream);
    if (ok) out.decoder = "OpenJPEG (CPU)";
    return ok;
}

bool CpuDecode(const uint8_t* data, size_t size, const J2kInfo& info, Image& out, std::string& err, const std::atomic<bool>* cancel)
{
    // DENEB_J2K_CPU=openjpeg forces OpenJPEG for HT streams (benchmarking).
    static const bool s_forceOpj = [] {
        const char* v = std::getenv("DENEB_J2K_CPU");
        return v && !_stricmp(v, "openjpeg");
    }();
    if (info.ht && !info.palette && !s_forceOpj) {
        if (DecodeOpenJph(info, out, err, cancel)) return true;
        if (cancel && cancel->load()) return false;
    }
    std::string e2;
    if (DecodeOpenJpeg(data, size, info.isBox, out, e2)) return true;
    if (err.empty()) err = e2;
    return false;
}

// From the headers alone: an HT codestream the integrated GPU's hybrid may take (codec/j2kgpu.h; it checks the rest
// once OpenJPH has read the codestream).
bool IgpuCandidate(const J2kInfo& info)
{
    if (!info.ht || info.palette || !info.reversible || info.levels < 1 || (info.nc != 1 && info.nc != 3)) return false;
    uint32_t prec = 0;
    for (uint32_t c = 0; c < info.nc; ++c) {
        if (info.sgnd[c] || info.prec[c] > 16 || info.dx[c] != 1 || info.dy[c] != 1) return false;
        prec = std::max(prec, info.prec[c]);
    }
    const uint64_t px = uint64_t(info.width) * info.height;
    const uint64_t rowBytes = (uint64_t(info.width) * (info.nc == 3 ? 4 : 1) * (prec > 8 ? 2 : 1) + 3) & ~uint64_t(3);
    return px >= j2kgpu::kMinPixels && uint64_t(info.tilesX) * info.tilesY <= j2kgpu::kMaxTiles &&
           rowBytes * info.height <= j2kgpu::kMaxBytes;
}

std::string Describe(const J2kInfo& info)
{
    std::string s = info.reversible ? "lossless" : "lossy";
    if (info.levels) s += Format(", %d levels", info.levels);
    if (info.tilesX * info.tilesY > 1) s += Format(", %ux%u tiles", info.tilesX, info.tilesY);
    return s;
}

struct Race {
    std::mutex m;
    std::condition_variable cv;
    std::atomic<bool> gpuWon{false}, cpuDone{false};
    bool gpuFinished = false;
    Image gpuImage;
    std::string gpuErr;
    Buffer input;
};
}

bool DecodeJpeg2000(const uint8_t* data, size_t size, Image& out, std::string& err, const DecodeOptions& opt)
{
    J2kInfo info;
    info.isBox = size >= 12 && ReadBE32(data) == 12 && !std::memcmp(data + 4, "jP  ", 4);
    if (info.isBox) {
        if (!ParseBoxes(data, size, info, err)) return false;
    } else {
        info.cs = data;
        info.csSize = size;
    }
    if (!ParseCodestream(info.cs, info.csSize, info, err)) return false;

    std::string fmt;
    if (info.isBox) {
        if (!std::memcmp(info.brand, "jph ", 4)) fmt = "HTJ2K (JPH)";
        else if (!std::memcmp(info.brand, "jpx ", 4)) fmt = info.ht ? "HTJ2K (JPX)" : "JPEG 2000 (JPX)";
        else fmt = info.ht ? "HTJ2K (JP2)" : "JPEG 2000 (JP2)";
    } else {
        fmt = info.ht ? "HTJ2K (codestream)" : "JPEG 2000 (codestream)";
    }
    auto finish = [&](bool ok) {
        if (ok) {
            out.format = fmt;
            std::string d = Describe(info);
            out.details = out.details.empty() ? d : d + ", " + out.details;
            if (info.enumcs == 17 || out.srcChannels <= 2) out.isGray = out.srcChannels <= 2;
        }
        return ok;
    };

    bool gpuEligible = nvj2k::Compiled() && opt.j2kPath != CpuGpu::ForceCpu && info.nc <= 4 && !info.palette;
    for (uint32_t c = 0; c < std::min<uint32_t>(info.nc, 16) && gpuEligible; ++c)
        if (info.sgnd[c] || info.prec[c] > 16) gpuEligible = false;
    if (info.nc < 3)
        for (uint32_t c = 0; c < info.nc && gpuEligible; ++c)
            if (info.dx[c] != 1 || info.dy[c] != 1) gpuEligible = false;

    if (opt.j2kPath == CpuGpu::ForceGpu && gpuEligible) {
        nvj2k::StartInit();
        nvj2k::WaitReady(30000);
        return finish(nvj2k::Decode(data, size, out, err));
    }
    // The integrated GPU's hybrid (OpenJPH's block decoding on the CPU's threads, the wavelet on the iGPU): the same
    // pixels as OpenJPH's. 1 decoded, -1 cancelled, 0 not (iwhy: why).
    const bool igpu = opt.igpu && opt.j2kPath != CpuGpu::ForceCpu && opt.j2kPath != CpuGpu::ForceGpu && IgpuCandidate(info);
    std::string iwhy;
    auto viaIgpu = [&](int waitMs) {
        std::string w;
        switch (j2kgpu::Decode(info.cs, info.csSize, out, waitMs, opt.cancel, w)) {
        case j2kgpu::Result::Done: return 1;
        case j2kgpu::Result::Cancelled: return -1;
        case j2kgpu::Result::Declined:
            Log("HTJ2K: not for the iGPU (%s)", w.c_str());
            iwhy = "the iGPU did not take it: " + w;
            return 0;
        case j2kgpu::Result::Failed:
            Log("HTJ2K: the iGPU's part failed (%s), decoding with OpenJPH alone", w.c_str());
            iwhy = "the iGPU's part failed: " + w;
            return 0;
        }
        return 0;
    };
    auto cpuAfterIgpu = [&](const std::string& nvWhy) {
        const bool ok = CpuDecode(data, size, info, out, err, opt.cancel);
        if (ok) {
            const std::string w = nvWhy.empty() ? iwhy : iwhy.empty() ? nvWhy : nvWhy + "; " + iwhy;
            if (!w.empty()) out.decoderWhy = w;
        }
        return finish(ok);
    };
    if (opt.j2kPath == CpuGpu::ForceIgpu && igpu) {
        j2kgpu::StartInit();
        j2kgpu::WaitReady(30000);
        const int r = viaIgpu(-1);
        if (r != 0) return r > 0 && finish(true);
        return cpuAfterIgpu({});
    }
    // The image on screen as the iGPU's engine starts (25-70 ms, after Deneb's first frame): waited for, not sent to a
    // CPU decode up to ten times as long.
    if (igpu && opt.gpuWait && j2kgpu::GetState() == j2kgpu::State::Starting) j2kgpu::WaitReady(300);
    const bool igpuUp = igpu && j2kgpu::GetState() == j2kgpu::State::Ready;
    // Why the CPU decodes an image the GPU could (the info panel says it): set before CpuDecode, which keeps it.
    std::string why;
    if (gpuEligible) {
        nvj2k::State st = nvj2k::GetState();
        if (st != nvj2k::State::Ready && igpuUp) {  // (the image on screen waits a moment for a neighbour's decode)
            const int r = viaIgpu(opt.gpuWait ? 100 : 0);
            if (r != 0) return r > 0 && finish(true);
        }
        if (st == nvj2k::State::Ready) {
            std::string gerr;
            if (nvj2k::Decode(data, size, out, gerr, nullptr, !opt.gpuIfFree)) return finish(true);
            if (gerr == nvj2k::kBusy) {  // a page read in the background: the next decoder free takes it
                why = gerr;
            } else {
                Log("GPU decode failed (%s), using CPU", gerr.c_str());
                why = "the GPU decoder failed: " + gerr;
            }
            if (igpuUp) {
                const int r = viaIgpu(opt.gpuWait ? 100 : 0);
                if (r != 0) return r > 0 && finish(true);
            }
        } else if (st == nvj2k::State::Initializing && uint64_t(info.width) * info.height >= (uint64_t(2) << 20)) {
            // GPU still warming up: race the CPU decoder against GPU init + decode, take whichever finishes
            // first. (The decoder never starts CUDA itself; the app does that after its first frame.)
            auto race = std::make_shared<Race>();
            race->input.Resize(size);
            std::memcpy(race->input.data(), data, size);
            std::thread([race] {
                bool ok = false;
                if (nvj2k::WaitReady(15000) && !race->cpuDone)
                    ok = nvj2k::Decode(race->input.data(), race->input.size(), race->gpuImage, race->gpuErr, &race->cpuDone);
                std::lock_guard lk(race->m);
                if (ok && !race->cpuDone) race->gpuWon = true;
                race->gpuFinished = true;
                race->cv.notify_all();
            }).detach();
            std::string cerr;
            bool cpuOk = CpuDecode(data, size, info, out, cerr, &race->gpuWon);
            std::unique_lock lk(race->m);
            if (cpuOk && !race->gpuWon) {
                race->cpuDone = true;
                Log("J2K race: CPU won");
                out.decoderWhy = "the GPU decoder was still starting, and the CPU was done first";
                return finish(true);
            }
            race->cpuDone = true;  // stop a GPU decode that has not started yet
            race->cv.wait(lk, [&] { return race->gpuFinished; });
            if (race->gpuWon) {
                Log("J2K race: GPU won");
                out = std::move(race->gpuImage);
                return finish(true);
            }
            if (cpuOk) {
                out.decoderWhy = "the GPU decoder was still starting";
                return finish(true);
            }
            err = cerr.empty() ? race->gpuErr : cerr;
            return false;
        } else if (st == nvj2k::State::NotStarted || st == nvj2k::State::Initializing) {
            // Opened at launch (or with a neighbour read ahead then): CUDA starts only after the first frame, and the
            // CPU has the image sooner than the GPU decoder could start and decode it.
            why = "the GPU decoder starts after the first frame";
        } else if (st == nvj2k::State::Unavailable) {
            why = "the GPU decoder is not available: " + nvj2k::StatusText();
        }
    } else if (igpuUp) {
        const int r = viaIgpu(opt.gpuWait ? 100 : 0);
        if (r != 0) return r > 0 && finish(true);
    }
    return cpuAfterIgpu(why);
}


namespace {
bool ParseJ2k(const uint8_t* data, size_t size, J2kInfo& info, std::string& err)
{
    info.isBox = size >= 12 && ReadBE32(data) == 12 && !std::memcmp(data + 4, "jP  ", 4);
    if (info.isBox) {
        if (!ParseBoxes(data, size, info, err)) return false;
    } else {
        info.cs = data;
        info.csSize = size;
    }
    return ParseCodestream(info.cs, info.csSize, info, err);
}

uint32_t CeilDiv(uint32_t a, uint32_t b) { return (a + b - 1) / b; }
}

bool Jpeg2000ForIgpu(const uint8_t* data, size_t size)
{
    if (j2kgpu::GetState() != j2kgpu::State::Ready) return false;
    J2kInfo info;
    std::string err;
    return ParseJ2k(data, size, info, err) && IgpuCandidate(info);
}

bool DecodeJpeg2000Preview(const uint8_t* data, size_t size, uint32_t maxDim, Image& out, std::string& err)
{
    J2kInfo info;
    if (!ParseJ2k(data, size, info, err)) return false;
    uint32_t k = 0;
    while (k < uint32_t(info.levels) && (std::max(info.width, info.height) >> k) > maxDim) ++k;
    if (k == 0) return false;
    const uint32_t f = 1u << k;
    bool subsampled = false;
    uint32_t prec = 0;
    bool sgnd = false;
    for (uint32_t c = 0; c < std::min<uint32_t>(info.nc, 16); ++c) {
        subsampled |= info.dx[c] != 1 || info.dy[c] != 1;
        prec = std::max(prec, info.prec[c]);
        sgnd |= info.sgnd[c];
    }
    bool ok = false;
    if (info.ht && !info.palette && !subsampled && info.nc <= 16) {
        const uint32_t rw = CeilDiv(info.xsiz, f) - CeilDiv(info.xo, f), rh = CeilDiv(info.ysiz, f) - CeilDiv(info.yo, f);
        out.Allocate(rw, rh, std::min<uint32_t>(info.nc, 4), ChooseType(prec, sgnd), std::min<uint32_t>(prec, 16));
        std::vector<TileStream> tiles;
        if (info.tilesX * info.tilesY > 1 && SplitTiles(info.cs, info.csSize, tiles)) {
            std::atomic<bool> failed{false};
            ParallelFor(tiles.size(), [&](size_t t) {
                std::string e;
                const uint32_t ox = CeilDiv(tiles[t].ax0, f) - CeilDiv(info.xo, f), oy = CeilDiv(tiles[t].ay0, f) - CeilDiv(info.yo, f);
                SegmentInfile in(tiles[t], info.cs, info.csSize);
                if (!failed && !OjphDecodeInto(in, out, ox, oy, nullptr, e, k)) failed = true;
            });
            ok = !failed;
        }
        if (!ok) ok = OjphDecodeInto(info.cs, info.csSize, out, 0, 0, nullptr, err, k);
    }
    if (!ok) ok = DecodeOpenJpeg(data, size, info.isBox, out, err, k);
    if (!ok) return false;
    out.scale = f;
    out.fullWidth = info.width;
    out.fullHeight = info.height;
    out.isGray = out.srcChannels <= 2;
    out.decoder = Format("preview 1/%u", f);
    return true;
}

} // namespace deneb
