// The SIMD kernels of src/ over made-up pictures, their pixels written to a file: built for x64 (AVX2) and for ARM64
// (NEON), the two files must be the same.
//   deneb-simdtest write <out.bin>       every case's pixels; "write <out.bin> 3 16" the third of 16 parts, for a slow
//                                        emulator (the parts' files one after the other are the whole file's cases)
//   deneb-simdtest compare <a> <b>       the cases that differ: how many samples, and by how much at most
//   deneb-simdtest raw <a> <b> 1|2|4 [<step>]   the same of two files of pixels (deneb-cli dump): 8-bit, 16-bit or float
//                                        samples; and how many are more than <step> apart
// What goes in is random but the same everywhere: every code, NaN and values out of range among the floats, widths that
// leave a rest after the vectors, windows, zooms and channels as the viewer uses them. A colour managed view goes through
// tables made with the C runtime's pow, whose last bit is not the same in the two runtimes: a step of 1 in 255 there is
// listed, and taken as the same.
#include "adjust.h"
#include "clipboard.h"
#include "gdiview.h"
#include "image.h"
#include "upscale/net.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <string>
#include <vector>

using namespace deneb;

namespace {

struct Random {
    uint64_t s;
    uint64_t Next()
    {
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
};

const char* TypeName(PixelType t) { return t == PixelType::U8 ? "u8" : t == PixelType::U16 ? "u16" : "f32"; }

Image Make(uint32_t w, uint32_t h, uint32_t srcCh, PixelType t, bool awkward = false)
{
    Image img;
    img.Shape(w, h, srcCh, t, t == PixelType::U8 ? 8 : t == PixelType::U16 ? 16 : 32);
    img.isGray = srcCh < 3;
    const size_t n = size_t(w) * h * img.channels, bytes = n * BytesPerSample(t);
    std::vector<uint8_t> px(bytes);
    Random r{uint64_t(w) * 1000003 + h * 101 + srcCh * 7 + uint64_t(t)};
    for (size_t i = 0; i < n; ++i) {
        const uint64_t v = r.Next();
        // Half noise, half smooth: a sum that overflows or a rounding that goes the other way shows in one or the other.
        const size_t y = i / (size_t(w) * img.channels), x = i % (size_t(w) * img.channels) / img.channels;
        const double smooth = 0.5 + 0.5 * std::sin(double(x) * 0.031) * std::cos(double(y) * 0.017);
        const double f = v & 1 ? double(v >> 40) / double(1 << 24) : std::floor(smooth * 65536.0) / 65536.0;
        if (t == PixelType::U8) px[i] = uint8_t(std::min(255.0, f * 256.0));
        else if (t == PixelType::U16) { const uint16_t u = uint16_t(std::min(65535.0, f * 65536.0)); std::memcpy(&px[i * 2], &u, 2); }
        else {
            float o = float(std::floor(f * 1048576.0) / 1048576.0 * 1.5 - 0.25);
            if (awkward && (v >> 8 & 63) == 0) {
                static const uint32_t odd[] = {0x7FC00000u, 0x7F800000u, 0xFF800000u, 0x80000000u, 0x00000001u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x3F800000u};
                std::memcpy(&o, &odd[v >> 16 & 7], 4);
            }
            std::memcpy(&px[i * 4], &o, 4);
        }
    }
    img.pixels.Resize(bytes);
    std::memcpy(img.pixels.data(), px.data(), bytes);
    return img;
}

// ---- the file: "name\n", then the kind of sample (1, 2: codes; 4: floats), the bytes and their count

struct Writer {
    FILE* f;
    int part = 0, parts = 1;
    int cases = 0, turn = 0;
    bool Mine() { return turn++ % parts == part; }  // whether the next case is this part's
    void Put(const std::string& name, const void* p, size_t bytes, uint32_t sample)
    {
        const uint64_t n = bytes;
        fprintf(f, "%s\n", name.c_str());
        fwrite(&sample, 4, 1, f);
        fwrite(&n, 8, 1, f);
        fwrite(p, 1, bytes, f);
        ++cases;
    }
};

const PixelType kTypes[] = {PixelType::U8, PixelType::U16, PixelType::F32};

void Views(Writer& w)
{
    struct Window { float lo, hi; } windows[] = {{0, 1}, {0.1f, 0.63f}, {0.7f, 0.2f}};
    for (PixelType t : kTypes)
        for (uint32_t ch : {1u, 2u, 3u, 4u}) {
            const Image img = Make(613, 211, ch, t, true);
            const float full = t == PixelType::U8 ? 255.0f : t == PixelType::U16 ? 65535.0f : 1.0f;
            for (double zoom : {0.21, 0.5, 0.83, 1.0, 1.7, 5.3})
                for (uint32_t mode : {0u, 1u, 3u, 4u})
                    for (int win = 0; win < 3; ++win) {
                        if (mode > ch || (win && mode == 3) || !w.Mine()) continue;
                        ViewState v;
                        v.originX = -17.3;
                        v.originY = 5.6;
                        v.zoom = zoom;
                        v.channelMode = mode;
                        for (int c = 0; c < 4; ++c) {
                            const bool own = win == 1;  // a window for each channel
                            v.lo[c] = windows[win].lo * full * (own ? 1.0f + 0.1f * float(c) : 1.0f);
                            v.hi[c] = windows[win].hi * full * (own ? 1.0f - 0.05f * float(c) : 1.0f);
                        }
                        if (win == 1) { v.mid[0] = 0.3f; v.mid[1] = 0.35f; v.mid[2] = 0.6f; }
                        for (ZoomFilter filter : {ZoomFilter::CatmullRom, ZoomFilter::Nearest}) {
                            v.filter = filter;
                            std::vector<uint32_t> out;
                            RenderViewBGRA(img, v, 317, 97, 0x202428, out);
                            w.Put(Format("view %s x%u zoom %.2f channel %u window %d filter %d", TypeName(t), ch, zoom, mode, win, int(filter)),
                                  out.data(), out.size() * 4, 1);
                        }
                        if (zoom == 1.0) {
                            std::vector<uint8_t> rgb;
                            RenderDisplay8(img, v, rgb);
                            w.Put(Format("copy %s x%u channel %u window %d", TypeName(t), ch, mode, win), rgb.data(), rgb.size(), 1);
                        }
                    }
        }
    // Colour managed: PQ, HLG and scRGB light, wide primaries.
    struct { const char* name; uint8_t primaries, transfer; float nits; } colours[] = {
        {"PQ", 9, 16, 0}, {"HLG", 9, 18, 0}, {"scRGB", 1, 8, 80}, {"BT.2020 SDR", 9, 1, 0}, {"P3 PQ", 12, 16, 0}};
    for (const auto& c : colours)
        for (PixelType t : {PixelType::U16, PixelType::F32}) {
            if (!w.Mine()) continue;
            Image img = Make(613, 211, 4, t);
            img.color.primaries = c.primaries;
            img.color.transfer = c.transfer;
            img.color.linearNits = c.nits;
            for (double zoom : {0.4, 1.0, 2.3}) {
                ViewState v;
                v.zoom = zoom;
                for (int k = 0; k < 4; ++k) v.hi[k] = t == PixelType::U16 ? 65535.0f : 1.0f;
                std::vector<uint32_t> out;
                RenderViewBGRA(img, v, 317, 97, 0x202428, out);
                w.Put(Format("view %s %s zoom %.1f", c.name, TypeName(t), zoom), out.data(), out.size() * 4, 1);
            }
        }
    if (!w.Mine()) return;
    const Image img = Make(1021, 37, 3, PixelType::U8);
    std::vector<uint8_t> rgb, bits(size_t(1024) * 3 * 37);
    ViewState v;
    RenderDisplay8(img, v, rgb);
    FillDib24(rgb.data(), 1021, 37, bits.data());
    w.Put("copy as a bitmap", bits.data(), bits.size(), 1);
}

void Reductions(Writer& w)
{
    for (PixelType t : kTypes)
        for (uint32_t ch : {1u, 2u, 4u}) {
            if (!w.Mine()) continue;
            const Image img = Make(1231, 243, ch, t);
            const size_t px = ch * BytesPerSample(t), pitch = 1231 * px;
            for (uint32_t f : {2u, 4u}) {
                const uint32_t dw = (1231 + f - 1) / f, dh = (243 + f - 1) / f;
                std::vector<uint8_t> out(size_t(dw) * dh * px);
                ReduceBlock(t, ch, f, img.pixels.data(), pitch, 1231, 243, out.data(), dw * px);
                w.Put(Format("mean %s x%u by %u", TypeName(t), ch, f), out.data(), out.size(), uint32_t(BytesPerSample(t)));
                ShrinkBlock(t, ch, f, img.pixels.data(), pitch, 1231, 243, 0, 0, dw, dh, out.data(), dw * px);
                w.Put(Format("shrink %s x%u by %u", TypeName(t), ch, f), out.data(), out.size(), uint32_t(BytesPerSample(t)));
            }
            if (ch == 2) continue;
            const ImagePtr little = ResizeImage(img, 517, 101);
            w.Put(Format("resize %s x%u", TypeName(t), ch), little->pixels.data(), little->pixels.size(), uint32_t(BytesPerSample(t)));
        }
}

void Adjustments(Writer& w)
{
    struct { const char* name; AdjustSet set; } sets[7];
    sets[0].name = "tone";
    sets[0].set.base.brightness = 23, sets[0].set.base.contrast = -31;
    sets[1].name = "colour";
    sets[1].set.base.red = 40, sets[1].set.base.green = -12, sets[1].set.base.blue = -28, sets[1].set.base.hue = 37, sets[1].set.base.saturation = 45;
    sets[2].name = "black and white";
    sets[2].set.base.black = 1200, sets[2].set.base.white = 8300;
    sets[3].name = "levels";
    sets[3].set.base.mid = 370, sets[3].set.base.midContrast = 40, sets[3].set.base.shadow = 25, sets[3].set.base.highlight = -35;
    sets[4].name = "all";
    sets[4].set.base = sets[1].set.base;
    sets[4].set.base.brightness = -14, sets[4].set.base.contrast = 52, sets[4].set.base.black = 300, sets[4].set.base.mid = 610;
    sets[5].name = "contrast up";
    sets[5].set.base.contrast = 90, sets[5].set.base.pivot = 3100;
    sets[6].name = "saturation down";
    sets[6].set.base.saturation = -100, sets[6].set.base.brightness = 5;
    for (const auto& s : sets)
        for (PixelType t : kTypes)
            for (uint32_t ch : {1u, 2u, 3u, 4u}) {
                if (!w.Mine()) continue;
                Image img = Make(331, 57, ch, t, true);
                ApplyAdjust(img, s.set);
                w.Put(Format("adjust %s %s x%u", s.name, TypeName(t), ch), img.pixels.data(), img.pixels.size(), uint32_t(BytesPerSample(t)));
            }
}

// The upscaler's weights, a byte each in the file, as the halves its shaders read: groups with a rest after the vectors too.
void Weights(Writer& w)
{
    if (!w.Mine()) return;
    Random r{77};
    std::vector<uint8_t> file{'D', 'N', 'U', 'P'};
    const auto put = [&](const void* p, size_t n) { file.insert(file.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); };
    const uint32_t each[] = {37, 50, 2, 5}, groups = 64, blocks = uint32_t(std::size(each));
    put(&blocks, 4);
    for (const uint32_t e : each) { const uint32_t size = e * groups | 1u << 31; put(&size, 4); }
    for (const uint32_t e : each) {
        put(&e, 4);
        for (uint32_t g = 0; g < groups; ++g) {
            float scaleAndBias[8];
            for (float& f : scaleAndBias) f = float(double(r.Next() >> 40) / double(1 << 24) * std::ldexp(1.0, -int(r.Next() % 24)) * (r.Next() & 1 ? 1 : -1));
            put(scaleAndBias, sizeof scaleAndBias);
            for (uint32_t i = 0; i < (e - 1) * 4; ++i) file.push_back(uint8_t(r.Next() >> 32));
        }
    }
    UpscaleWeights out;
    std::string err;
    if (!ReadWeights(file.data(), file.size(), out, err)) { fprintf(stderr, "the upscaler's weights: %s\n", err.c_str()); return; }
    w.Put("the upscaler's weights", out.half.data(), out.half.size() * 2, 2);
}

struct Case { uint32_t sample; std::vector<uint8_t> data; };

bool Read(const char* path, std::map<std::string, Case>& out)
{
    FILE* f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return false; }
    char name[256];
    while (fgets(name, sizeof name, f)) {
        name[strcspn(name, "\n")] = 0;
        Case c;
        uint64_t n = 0;
        if (fread(&c.sample, 4, 1, f) != 1 || fread(&n, 8, 1, f) != 1 || n > (1ull << 32)) break;
        c.data.resize(size_t(n));
        if (fread(c.data.data(), 1, c.data.size(), f) != c.data.size()) break;
        out[name] = std::move(c);
    }
    fclose(f);
    return !out.empty();
}

struct Difference { size_t samples = 0, count = 0, over = 0; double most = 0; };

Difference Differ(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, uint32_t sample, double step = 0)
{
    Difference d;
    d.count = a.size() / sample;
    for (size_t i = 0; i < d.count; ++i) {
        double x, y;
        if (sample == 1) x = a[i], y = b[i];
        else if (sample == 2) { uint16_t u, v; std::memcpy(&u, &a[i * 2], 2); std::memcpy(&v, &b[i * 2], 2); x = u, y = v; }
        else {
            float u, v;
            std::memcpy(&u, &a[i * 4], 4);
            std::memcpy(&v, &b[i * 4], 4);
            if (std::isnan(u) && std::isnan(v)) continue;
            x = u, y = v;
        }
        if (x == y) continue;  // (-0 for 0 too)
        ++d.samples;
        const double by = std::abs(x - y);
        d.most = std::isnan(by) ? INFINITY : std::max(d.most, by);
        d.over += !(by <= step);
    }
    return d;
}

int CompareRaw(const char* pathA, const char* pathB, uint32_t sample, double step)
{
    std::vector<uint8_t> v[2];
    const char* path[2] = {pathA, pathB};
    for (int k = 0; k < 2; ++k) {
        FILE* f = fopen(path[k], "rb");
        if (!f) { fprintf(stderr, "cannot open %s\n", path[k]); return 2; }
        _fseeki64(f, 0, SEEK_END);
        v[k].resize(size_t(_ftelli64(f)));
        _fseeki64(f, 0, SEEK_SET);
        const size_t got = fread(v[k].data(), 1, v[k].size(), f);
        fclose(f);
        if (got != v[k].size()) { fprintf(stderr, "cannot read %s\n", path[k]); return 2; }
    }
    if (v[0].size() != v[1].size()) { printf("%zu and %zu bytes\n", v[0].size(), v[1].size()); return 1; }
    const Difference d = Differ(v[0], v[1], sample, step);
    printf("%zu of %zu samples differ, at most %.9g", d.samples, d.count, d.most);
    if (step > 0) printf(", %zu by more than %.9g", d.over, step);
    printf("\n");
    return d.samples ? 1 : 0;
}

int Compare(const char* pathA, const char* pathB)
{
    std::map<std::string, Case> a, b;
    if (!Read(pathA, a) || !Read(pathB, b)) return 2;
    int same = 0, close = 0, differ = 0;
    for (const auto& [name, ca] : a) {
        const auto it = b.find(name);
        if (it == b.end() || it->second.data.size() != ca.data.size()) { printf("%s: not in both\n", name.c_str()); ++differ; continue; }
        const Case& cb = it->second;
        if (ca.data == cb.data) { ++same; continue; }
        const Difference d = Differ(ca.data, cb.data, ca.sample);
        if (!d.samples) { ++same; continue; }  // (a NaN's bits, or -0 for 0)
        const bool pow = d.most <= 1 && ca.sample == 1 && (name.find("PQ") != std::string::npos || name.find("HLG") != std::string::npos ||
                                                           name.find("scRGB") != std::string::npos || name.find("BT.2020") != std::string::npos);
        ++(pow ? close : differ);
        printf("%s: %zu of %zu samples, at most %.9g\n", name.c_str(), d.samples, d.count, d.most);
    }
    for (const auto& [name, cb] : b)
        if (!a.count(name)) { printf("%s: not in both\n", name.c_str()); ++differ; }
    printf("%d cases the same, %d within the tables' last bit, %d not\n", same, close, differ);
    return differ ? 1 : 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 4 && !strcmp(argv[1], "compare")) return Compare(argv[2], argv[3]);
    if ((argc == 5 || argc == 6) && !strcmp(argv[1], "raw"))
        return CompareRaw(argv[2], argv[3], argv[4][0] == '4' ? 4 : argv[4][0] == '2' ? 2 : 1, argc == 6 ? atof(argv[5]) : 0);
    if ((argc != 3 && argc != 5) || strcmp(argv[1], "write")) { fprintf(stderr, "deneb-simdtest write <out.bin> [<part> <parts>] | compare <a> <b> | raw <a> <b> 1|2|4 [<step>]\n"); return 2; }
    Writer w{fopen(argv[2], "wb")};
    if (!w.f) { fprintf(stderr, "cannot write %s\n", argv[2]); return 2; }
    if (argc == 5) w.parts = std::max(1, atoi(argv[4])), w.part = atoi(argv[3]) - 1;
    Views(w);
    Reductions(w);
    Adjustments(w);
    Weights(w);
    fclose(w.f);
    printf("%d cases\n", w.cases);
    return 0;
}
