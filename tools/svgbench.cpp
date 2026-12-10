// deneb-svgbench: lunasvg alone, outside Deneb's decoder (src/codec/svg.cpp): parsing, a thumbnail, a 4K frame and a
// zoomed-in frame, whole and cut into bands on several threads, next to Direct2D's SVG renderer on the GPU.
//   deneb-svgbench <file.svg>... [--runs N] [--threads T] [--bands B] [--png dir] [--dwrite] [--d2d]
// Per file, the best of N runs (ms):
//   parse      Document::loadFromData
//   layout     the first updateLayout after it (lunasvg lays out lazily; fonts are resolved here)
//   thumb      a 256-px thumbnail rendered straight at that size, and "open": parse + layout + thumbnail
//   4K         the whole document fitted into 3840 x 2160, on one thread and in bands on T threads
//   zoom       a 3840 x 2160 view of the middle of the document at 8 times that scale, likewise
//   diff       pixels of the banded 4K frame that differ from the one-thread frame / the largest difference of a
//              channel (0/0: bands are exact)
// --bands B: bands a frame is cut into (default: one per thread). Every band walks the whole document, so more
//            bands only pay off where filling pixels is the cost.
// --dwrite: gives lunasvg the fonts of the test set (asking DirectWrite for the file of each family) and times it.
//           Without it text is not drawn: Deneb's lunasvg (ports/lunasvg) does not scan the system fonts.
// --d2d: instead, the 4K and zoomed frames through Direct2D's SVG renderer on the GPU (document made, first frame,
//        best frame; with --png: <name>_4k_d2d.png). It draws only a subset of SVG: no text, masks, patterns.
// --png dir: writes <name>_256.png and <name>_4k.png (the banded frame) for a look at them.
// Test set: tools/make_svgset.py. SVGBENCH_STUB compiles the same program without lunasvg (for the size it adds).
#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef SVGBENCH_STUB
#include <d2d1_3.h>
#include <d3d11.h>
#include <dwrite.h>
#include <lunasvg.h>
#include <shlwapi.h>
#include <wrl/client.h>
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "shlwapi.lib")
#endif

namespace {

double NowMs()
{
    static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) * 1000.0 / double(freq.QuadPart);
}

double PrivateMb()
{
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
    return double(pmc.PrivateUsage) / (1 << 20);
}

// Workers that stay around between frames, as the viewer's pool does: fn(i) for i in [0, n), taken one at a time.
class Pool {
public:
    explicit Pool(unsigned threads)
    {
        for (unsigned i = 1; i < threads; ++i) workers_.emplace_back([this] { Work(); });
    }
    ~Pool()
    {
        { std::lock_guard lk(m_); stop_ = true; }
        cv_.notify_all();
        for (auto& t : workers_) t.join();
    }
    void Run(size_t n, const std::function<void(size_t)>& fn)
    {
        {
            std::lock_guard lk(m_);
            fn_ = &fn;
            count_ = n;
            next_ = 0;
            pending_ = n;
            ++generation_;
        }
        cv_.notify_all();
        Drain();
        std::unique_lock lk(m_);
        done_.wait(lk, [&] { return pending_ == 0; });
        fn_ = nullptr;
    }

private:
    void Drain()
    {
        for (;;) {
            const std::function<void(size_t)>* fn;
            size_t i;
            {
                std::lock_guard lk(m_);
                if (!fn_ || next_ >= count_) return;
                fn = fn_;
                i = next_++;
            }
            (*fn)(i);
            std::lock_guard lk(m_);
            if (--pending_ == 0) done_.notify_all();
        }
    }
    void Work()
    {
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock lk(m_);
                cv_.wait(lk, [&] { return stop_ || generation_ != seen; });
                if (stop_) return;
                seen = generation_;
            }
            Drain();
        }
    }
    std::vector<std::thread> workers_;
    std::mutex m_;
    std::condition_variable cv_, done_;
    const std::function<void(size_t)>* fn_ = nullptr;
    size_t count_ = 0, next_ = 0, pending_ = 0;
    uint64_t generation_ = 0;
    bool stop_ = false;
};

bool ReadFile(const wchar_t* path, std::string& out)
{
    FILE* f = _wfopen(path, L"rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    out.resize(size_t(n));
    const bool ok = fread(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    return ok;
}

std::string Narrow(const std::wstring& w)
{
    std::string s(size_t(WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), int(s.size()), nullptr, nullptr);
    return s;
}

std::wstring Stem(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    const size_t dot = name.find_last_of(L'.');
    return dot == std::wstring::npos ? name : name.substr(0, dot);
}

// A view of a document: scale, then the top-left corner of the frame (in frame pixels).
struct View {
    int width = 0, height = 0;
    double scale = 1, x = 0, y = 0;
};

#ifndef SVGBENCH_STUB
using Doc = lunasvg::Document;

std::unique_ptr<Doc> Parse(const std::string& data) { return Doc::loadFromData(data.data(), data.size()); }

// Rows [y0, y1) of the view into premultiplied BGRA (lunasvg's ARGB32, little-endian).
void RenderRows(const Doc& doc, const View& v, int y0, int y1, uint32_t* pixels)
{
    uint32_t* rows = pixels + size_t(y0) * v.width;
    std::memset(rows, 0, size_t(y1 - y0) * v.width * 4);
    lunasvg::Bitmap band(reinterpret_cast<uint8_t*>(rows), v.width, y1 - y0, v.width * 4);
    doc.render(band, lunasvg::Matrix(float(v.scale), 0, 0, float(v.scale), float(-v.x), float(-v.y - y0)));
}

bool WritePng(const std::vector<uint32_t>& pixels, const View& v, const std::string& path)
{
    std::vector<uint32_t> copy = pixels;
    lunasvg::Bitmap b(reinterpret_cast<uint8_t*>(copy.data()), v.width, v.height, v.width * 4);
    return b.writeToPng(path);
}

// The file of the font DirectWrite picks for a family (as Windows knows it: localized names, per-user fonts), empty
// when there is none: the other way to give lunasvg its fonts, one family at a time instead of a scan of them all.
std::wstring FontFileOf(IDWriteFontCollection* fonts, const wchar_t* family, bool bold, bool italic)
{
    UINT32 index = 0, count = 1, length = 0, keySize = 0;
    BOOL exists = FALSE;
    IDWriteFontFamily* fam = nullptr;
    IDWriteFont* font = nullptr;
    IDWriteFontFace* face = nullptr;
    IDWriteFontFile* file = nullptr;
    IDWriteFontFileLoader* loader = nullptr;
    IDWriteLocalFontFileLoader* local = nullptr;
    const void* key = nullptr;
    std::wstring path;
    if (SUCCEEDED(fonts->FindFamilyName(family, &index, &exists)) && exists && SUCCEEDED(fonts->GetFontFamily(index, &fam)) &&
        SUCCEEDED(fam->GetFirstMatchingFont(bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, &font)) &&
        SUCCEEDED(font->CreateFontFace(&face)) && SUCCEEDED(face->GetFiles(&count, &file)) && file &&
        SUCCEEDED(file->GetReferenceKey(&key, &keySize)) && SUCCEEDED(file->GetLoader(&loader)) &&
        SUCCEEDED(loader->QueryInterface(__uuidof(IDWriteLocalFontFileLoader), reinterpret_cast<void**>(&local))) &&
        SUCCEEDED(local->GetFilePathLengthFromKey(key, keySize, &length))) {
        path.resize(length + 1);
        if (SUCCEEDED(local->GetFilePathFromKey(key, keySize, path.data(), length + 1))) path.resize(length);
        else path.clear();
    }
    for (IUnknown* p : {static_cast<IUnknown*>(local), static_cast<IUnknown*>(loader), static_cast<IUnknown*>(file),
                        static_cast<IUnknown*>(face), static_cast<IUnknown*>(font), static_cast<IUnknown*>(fam)})
        if (p) p->Release();
    return path;
}

// --dwrite: what resolving a few families through DirectWrite and handing their files to lunasvg costs.
void TimeDirectWrite()
{
    double t0 = NowMs();
    IDWriteFactory* factory = nullptr;
    IDWriteFontCollection* fonts = nullptr;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&factory))) ||
        FAILED(factory->GetSystemFontCollection(&fonts, FALSE))) {
        printf("DirectWrite: no system font collection\n");
        return;
    }
    printf("DirectWrite factory + system font collection (%u families): %.2f ms\n", fonts->GetFontFamilyCount(), NowMs() - t0);
    struct Want { const wchar_t* family; bool bold, italic; };
    const Want wants[] = {{L"Segoe UI", false, false}, {L"Segoe UI", true, false}, {L"Malgun Gothic", false, false},
                          {L"맑은 고딕", true, false}, {L"Consolas", false, false}, {L"Arial", false, true}};
    std::vector<std::wstring> paths;
    t0 = NowMs();
    for (const Want& w : wants) paths.push_back(FontFileOf(fonts, w.family, w.bold, w.italic));
    printf("6 lookups (family, weight, style -> file): %.2f ms\n", NowMs() - t0);
    t0 = NowMs();
    int added = 0;
    for (size_t i = 0; i < paths.size(); ++i)
        added += !paths[i].empty() && lunasvg_add_font_face_from_file(Narrow(wants[i].family).c_str(), wants[i].bold, wants[i].italic,
            Narrow(paths[i]).c_str());
    printf("handed to lunasvg (%d of 6 added): %.2f ms\n", added, NowMs() - t0);
    for (size_t i = 0; i < paths.size(); ++i)
        printf("  %s%s%s -> %s\n", Narrow(wants[i].family).c_str(), wants[i].bold ? " bold" : "", wants[i].italic ? " italic" : "", Narrow(paths[i]).c_str());
    fonts->Release();
    factory->Release();
}

// --d2d: the same frames through Direct2D's SVG renderer on the GPU, for what a GPU renderer changes. It draws a
// subset of SVG (no text, masks, patterns, style sheets), so only documents within it compare. A frame's time runs
// until the GPU has finished it.
using Microsoft::WRL::ComPtr;

struct D2dRenderer {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Query> query;
    ComPtr<ID2D1DeviceContext5> dc;
    ComPtr<ID2D1Bitmap1> target;
    int width = 0, height = 0;

    bool Init(int w, int h)
    {
        width = w;
        height = h;
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<ID2D1Factory1> factory;
        ComPtr<ID2D1Device> d2d;
        ComPtr<ID2D1DeviceContext> base;
        D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
        D2D1_FACTORY_OPTIONS fo{};
        const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                   D3D11_SDK_VERSION, &device, nullptr, &context)) &&
               SUCCEEDED(device->CreateQuery(&qd, &query)) && SUCCEEDED(device.As(&dxgi)) &&
               SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory1), &fo, reinterpret_cast<void**>(factory.GetAddressOf()))) &&
               SUCCEEDED(factory->CreateDevice(dxgi.Get(), &d2d)) &&
               SUCCEEDED(d2d->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_ENABLE_MULTITHREADED_OPTIMIZATIONS, &base)) &&
               SUCCEEDED(base.As(&dc)) &&
               SUCCEEDED(dc->CreateBitmap(D2D1::SizeU(UINT32(w), UINT32(h)), nullptr, 0, &bp, &target));
    }
    ComPtr<ID2D1SvgDocument> Load(const std::string& data, float w, float h)
    {
        ComPtr<IStream> stream;
        stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(data.data()), UINT(data.size())));
        ComPtr<ID2D1SvgDocument> doc;
        if (stream) dc->CreateSvgDocument(stream.Get(), D2D1::SizeF(w, h), &doc);
        return doc;
    }
    // Milliseconds until the GPU has drawn the view (negative: Direct2D failed).
    double Draw(ID2D1SvgDocument* doc, const View& v)
    {
        const double t0 = NowMs();
        dc->SetTarget(target.Get());
        dc->BeginDraw();
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        dc->SetTransform(D2D1::Matrix3x2F(float(v.scale), 0, 0, float(v.scale), float(-v.x), float(-v.y)));
        dc->DrawSvgDocument(doc);
        if (FAILED(dc->EndDraw())) return -1;
        context->End(query.Get());
        context->Flush();
        BOOL done = FALSE;
        while (context->GetData(query.Get(), &done, sizeof(done), 0) != S_OK || !done) SwitchToThread();
        return NowMs() - t0;
    }
    bool Read(const View& v, std::vector<uint32_t>& pixels)
    {
        const D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        ComPtr<ID2D1Bitmap1> cpu;
        D2D1_MAPPED_RECT map{};
        if (FAILED(dc->CreateBitmap(D2D1::SizeU(UINT32(width), UINT32(height)), nullptr, 0, &bp, &cpu)) ||
            FAILED(cpu->CopyFromBitmap(nullptr, target.Get(), nullptr)) || FAILED(cpu->Map(D2D1_MAP_OPTIONS_READ, &map)))
            return false;
        pixels.resize(size_t(v.width) * v.height);
        for (int y = 0; y < v.height; ++y) std::memcpy(pixels.data() + size_t(y) * v.width, map.bits + size_t(y) * map.pitch, size_t(v.width) * 4);
        cpu->Unmap();
        return true;
    }
};
#else
struct Doc {
    float width() const { return 1000; }
    float height() const { return 500; }
    void updateLayout() {}
};
std::unique_ptr<Doc> Parse(const std::string& data) { return data.empty() ? nullptr : std::make_unique<Doc>(); }
void RenderRows(const Doc&, const View& v, int y0, int y1, uint32_t* pixels)
{
    std::memset(pixels + size_t(y0) * v.width, 0, size_t(y1 - y0) * v.width * 4);
}
bool WritePng(const std::vector<uint32_t>&, const View&, const std::string&) { return false; }
#endif

void RenderWhole(const Doc& doc, const View& v, std::vector<uint32_t>& pixels)
{
    pixels.resize(size_t(v.width) * v.height);
    RenderRows(doc, v, 0, v.height, pixels.data());
}

void RenderBands(const Doc& doc, const View& v, std::vector<uint32_t>& pixels, Pool& pool, int bandCount)
{
    pixels.resize(size_t(v.width) * v.height);
    const int bands = std::max(1, std::min(bandCount, v.height / 16));
    pool.Run(size_t(bands), [&](size_t i) {
        const int y0 = int(int64_t(v.height) * int64_t(i) / bands), y1 = int(int64_t(v.height) * int64_t(i + 1) / bands);
        if (y1 > y0) RenderRows(doc, v, y0, y1, pixels.data());
    });
}

template <typename F>
double Best(int runs, F&& f)
{
    double best = 1e30;
    for (int i = 0; i < runs; ++i) {
        const double t0 = NowMs();
        f();
        best = std::min(best, NowMs() - t0);
    }
    return best;
}

View Fit(double w, double h, int boxW, int boxH)
{
    View v;
    v.scale = std::min(boxW / w, boxH / h);
    v.width = std::max(1, int(std::lround(w * v.scale)));
    v.height = std::max(1, int(std::lround(h * v.scale)));
    return v;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    int runs = 5;
    unsigned threads = std::max(1u, std::thread::hardware_concurrency() - 1);
    int bands = 0;
    std::wstring pngDir;
    bool dwrite = false, d2d = false;
    std::vector<std::wstring> files;
    for (int i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--runs") && i + 1 < argc) runs = std::max(1, _wtoi(argv[++i]));
        else if (!wcscmp(argv[i], L"--threads") && i + 1 < argc) threads = unsigned(std::max(1, _wtoi(argv[++i])));
        else if (!wcscmp(argv[i], L"--bands") && i + 1 < argc) bands = std::max(1, _wtoi(argv[++i]));
        else if (!wcscmp(argv[i], L"--png") && i + 1 < argc) pngDir = argv[++i];
        else if (!wcscmp(argv[i], L"--dwrite")) dwrite = true;
        else if (!wcscmp(argv[i], L"--d2d")) d2d = true;
        else files.push_back(argv[i]);
    }
    if (files.empty()) {
        fprintf(stderr, "usage: deneb-svgbench <file.svg>... [--runs N] [--threads T] [--bands B] [--png dir] [--dwrite] [--d2d]\n");
        return 2;
    }
#ifndef SVGBENCH_STUB
    if (dwrite) TimeDirectWrite();
    if (d2d) {
        double t0 = NowMs();
        D2dRenderer gpu;
        if (!gpu.Init(3840, 2160)) { printf("Direct2D: no device\n"); return 1; }
        printf("Direct2D device, context and a 3840 x 2160 target: %.1f ms, %d runs\n", NowMs() - t0, runs);
        printf("file\tdoc\tfirst\t4K\tzoom\n");
        for (const std::wstring& path : files) {
            std::string data;
            const std::string name = Narrow(Stem(path));
            if (!ReadFile(path.c_str(), data)) { printf("%s\tcannot read\n", name.c_str()); continue; }
            std::unique_ptr<Doc> ref = Parse(data);  // for the size, as the CPU frames have it
            if (!ref || !(ref->width() > 0 && ref->height() > 0)) { printf("%s\tno size\n", name.c_str()); continue; }
            const double w = ref->width(), h = ref->height();
            ref.reset();
            t0 = NowMs();
            ComPtr<ID2D1SvgDocument> doc = gpu.Load(data, float(w), float(h));
            const double docMs = NowMs() - t0;
            if (!doc) { printf("%s\tDirect2D cannot load it\n", name.c_str()); continue; }
            const View fit = Fit(w, h, 3840, 2160);
            View zoom;
            zoom.width = 3840;
            zoom.height = 2160;
            zoom.scale = fit.scale * 8;
            zoom.x = (w * zoom.scale - zoom.width) / 2;
            zoom.y = (h * zoom.scale - zoom.height) / 2;
            const double first = gpu.Draw(doc.Get(), fit);
            const double fitMs = Best(runs, [&] { gpu.Draw(doc.Get(), fit); });
            std::vector<uint32_t> px;
            if (!pngDir.empty() && gpu.Read(fit, px)) WritePng(px, fit, Narrow(pngDir) + "\\" + name + "_4k_d2d.png");
            const double zoomMs = Best(runs, [&] { gpu.Draw(doc.Get(), zoom); });
            printf("%s\t%.2f\t%.1f\t%.1f\t%.1f\n", name.c_str(), docMs, first, fitMs, zoomMs);
            fflush(stdout);
        }
        return 0;
    }
#endif
    if (!bands) bands = int(threads);
    Pool pool(threads);
    printf("lunasvg %s, %d runs, %u threads, %d bands\n",
#ifndef SVGBENCH_STUB
        LUNASVG_VERSION_STRING,
#else
        "(stub)",
#endif
        runs, threads, bands);
    printf("file\tKB\tsize\tparse\tlayout\tdocMB\tthumb\topen\t4K\t4K-T\tzoom\tzoom-T\tdiff\n");
    for (const std::wstring& path : files) {
        std::string data;
        if (!ReadFile(path.c_str(), data)) { printf("%s\tcannot read\n", Narrow(Stem(path)).c_str()); continue; }
        const std::string name = Narrow(Stem(path));

        const double mem0 = PrivateMb();
        double t0 = NowMs();
        std::unique_ptr<Doc> doc = Parse(data);
        const double parseFirst = NowMs() - t0;
        if (!doc) { printf("%s\tparse failed\n", name.c_str()); continue; }
        t0 = NowMs();
        doc->updateLayout();
        const double layoutFirst = NowMs() - t0;
        const double docMb = PrivateMb() - mem0;
        const double w = doc->width(), h = doc->height();
        if (!(w > 0 && h > 0)) { printf("%s\tno size\n", name.c_str()); continue; }

        // Each figure is printed as soon as it is known: a document that takes minutes still leaves its first ones.
        auto out = [](const char* fmt, double v) { printf(fmt, v); fflush(stdout); };
        std::vector<uint32_t> px, whole, banded;
        const double parse = std::min(parseFirst, Best(runs, [&] { Parse(data); }));
        printf("%s\t%.0f\t%.0fx%.0f\t%.2f\t%.2f\t%.1f", name.c_str(), data.size() / 1024.0, w, h, parse, layoutFirst, docMb);
        fflush(stdout);
        const View thumb = Fit(w, h, 256, 256);
        out("\t%.2f", Best(runs, [&] { RenderWhole(*doc, thumb, px); }));
        if (!pngDir.empty()) WritePng(px, thumb, Narrow(pngDir) + "\\" + name + "_256.png");
        // A thumbnail as the Explorer handler would make it: a document of its own each time.
        out("\t%.2f", Best(runs, [&] {
            std::unique_ptr<Doc> d = Parse(data);
            d->updateLayout();
            RenderWhole(*d, thumb, px);
        }));

        const View fit = Fit(w, h, 3840, 2160);
        out("\t%.1f", Best(runs, [&] { RenderWhole(*doc, fit, whole); }));
        out("\t%.1f", Best(runs, [&] { RenderBands(*doc, fit, banded, pool, bands); }));
        size_t diff = 0;
        int maxDiff = 0;
        for (size_t i = 0; i < whole.size(); ++i) {
            if (whole[i] == banded[i]) continue;
            ++diff;
            for (int c = 0; c < 32; c += 8) maxDiff = std::max(maxDiff, std::abs(int((whole[i] >> c) & 255) - int((banded[i] >> c) & 255)));
        }
        if (!pngDir.empty()) WritePng(banded, fit, Narrow(pngDir) + "\\" + name + "_4k.png");

        View zoom;
        zoom.width = 3840;
        zoom.height = 2160;
        zoom.scale = fit.scale * 8;
        zoom.x = (w * zoom.scale - zoom.width) / 2;
        zoom.y = (h * zoom.scale - zoom.height) / 2;
        out("\t%.1f", Best(runs, [&] { RenderWhole(*doc, zoom, whole); }));
        out("\t%.1f", Best(runs, [&] { RenderBands(*doc, zoom, banded, pool, bands); }));
        if (!pngDir.empty()) WritePng(banded, zoom, Narrow(pngDir) + "\\" + name + "_zoom.png");
        printf("\t%zu/%d\n", diff, maxDiff);
        fflush(stdout);
    }
    PROCESS_MEMORY_COUNTERS pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc));
    printf("peak working set %.0f MB\n", double(pmc.PeakWorkingSetSize) / (1 << 20));
    return 0;
}
