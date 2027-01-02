#include "browsethumbs.h"

#include "adjust.h"
#include "codec/codec.h"
#include "codec/comic.h"
#include "thumbnail.h"
#include "util.h"
#include "xmp.h"

#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <cmath>

namespace deneb {

namespace {

constexpr size_t kBudget = 96u << 20;            // thumbnails kept in memory
constexpr size_t kKeep = kBudget / 10 * 8;       // ... down to this when over it
constexpr uint64_t kLargestDecode = 1ull << 30;  // larger files get no thumbnail of Deneb's own (the shell's, if any)

std::atomic<uint64_t> g_serial{1};

// A page of a multi-page file, "path|N" (loader.h's PageSource): the file, and N.
std::wstring PageFile(const std::wstring& source, uint32_t& page)
{
    page = 0;
    const size_t bar = source.rfind(L'|');
    if (bar == std::wstring::npos || bar + 1 >= source.size()) return source;
    for (size_t i = bar + 1; i < source.size(); ++i)
        if (source[i] < L'0' || source[i] > L'9') return source;
    page = uint32_t(_wtoi(source.c_str() + bar + 1));
    return source.substr(0, bar);
}

size_t BytesOf(const Thumb& t) { return t.bgra.size() * sizeof(uint32_t) + sizeof(Thumb); }

// Area average of premultiplied BGRA (top-down) down to side pixels on its long side.
void FitTo(std::vector<uint32_t>& px, uint32_t& w, uint32_t& h, uint32_t side)
{
    if (w <= side && h <= side) return;
    const double s = double(side) / std::max(w, h);
    const uint32_t nw = std::max(1u, uint32_t(std::lround(w * s))), nh = std::max(1u, uint32_t(std::lround(h * s)));
    std::vector<uint32_t> out(size_t(nw) * nh);
    for (uint32_t y = 0; y < nh; ++y) {
        const uint32_t y0 = uint32_t(uint64_t(y) * h / nh), y1 = std::max(y0 + 1, uint32_t(uint64_t(y + 1) * h / nh));
        for (uint32_t x = 0; x < nw; ++x) {
            const uint32_t x0 = uint32_t(uint64_t(x) * w / nw), x1 = std::max(x0 + 1, uint32_t(uint64_t(x + 1) * w / nw));
            uint32_t sum[4] = {};
            for (uint32_t sy = y0; sy < y1; ++sy)
                for (uint32_t sx = x0; sx < x1; ++sx) {
                    const uint32_t p = px[size_t(sy) * w + sx];
                    for (int c = 0; c < 4; ++c) sum[c] += (p >> (8 * c)) & 0xFF;
                }
            const uint32_t n = (y1 - y0) * (x1 - x0);
            uint32_t q = 0;
            for (int c = 0; c < 4; ++c) q |= ((sum[c] + n / 2) / n) << (8 * c);
            out[size_t(y) * nw + x] = q;
        }
    }
    px.swap(out);
    w = nw;
    h = nh;
}

// The bitmap the shell gave as premultiplied BGRA, top-down. Its alpha may be none at all (a JPEG's: all 0) or
// straight; both made what the window draws.
bool ReadBitmap(HBITMAP bmp, std::vector<uint32_t>& out, uint32_t& w, uint32_t& h)
{
    BITMAP bm{};
    if (!GetObjectW(bmp, sizeof bm, &bm) || bm.bmWidth <= 0 || !bm.bmHeight) return false;
    w = uint32_t(bm.bmWidth);
    h = uint32_t(std::abs(bm.bmHeight));
    if (w > 8192 || h > 8192) return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = LONG(w);
    bi.bmiHeader.biHeight = -LONG(h);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    out.assign(size_t(w) * h, 0);
    HDC dc = GetDC(nullptr);
    const int got = GetDIBits(dc, bmp, 0, h, out.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (got != int(h)) return false;
    bool anyAlpha = false, straight = false;
    for (uint32_t p : out) {
        const uint32_t a = p >> 24;
        if (a) anyAlpha = true;
        if ((p & 0xFF) > a || ((p >> 8) & 0xFF) > a || ((p >> 16) & 0xFF) > a) straight = true;
    }
    if (!anyAlpha) {
        for (uint32_t& p : out) p |= 0xFF000000u;
    } else if (straight) {
        for (uint32_t& p : out) {
            const uint32_t a = p >> 24;
            uint32_t q = a << 24;
            for (int c = 0; c < 3; ++c) q |= ((((p >> (8 * c)) & 0xFF) * a + 127) / 255) << (8 * c);
            p = q;
        }
    }
    return true;
}

// Explorer's thumbnail of the file: from its cache alone (cacheOnly), or made by the shell when the cache has none
// (it is in the cache from then on).
bool ShellThumb(const std::wstring& path, uint32_t px, bool cacheOnly, Thumb& out)
{
    if (path.find(L'|') != std::wstring::npos) return false;  // a page after the first: the shell knows the file's alone
    IShellItemImageFactory* factory = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&factory))) || !factory) return false;
    int flags = SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK;
    if (cacheOnly) flags |= SIIGBF_INCACHEONLY;
    HBITMAP bmp = nullptr;
    const HRESULT hr = factory->GetImage(SIZE{int(px), int(px)}, SIIGBF(flags), &bmp);
    factory->Release();
    if (FAILED(hr) || !bmp) return false;
    const bool ok = ReadBitmap(bmp, out.bgra, out.width, out.height);
    DeleteObject(bmp);
    if (!ok) return false;
    FitTo(out.bgra, out.width, out.height, px);
    out.explorer = true;
    return true;
}

// A thumbnail of an image decoded already (only read: its min / max are known).
bool ThumbOfImage(Image& img, uint32_t px, Thumb& out)
{
    try {
        bool alpha = false;
        MakeThumbnailBGRA(img, px, out.bgra, out.width, out.height, alpha);
    } catch (...) {
        return false;
    }
    if (!out.width || !out.height || out.bgra.size() != size_t(out.width) * out.height) return false;
    out.explorer = false;
    return true;
}

// Deneb's own decoders (CPU), for what the shell has no thumbnail of.
bool DenebThumb(const std::wstring& source, uint32_t px, Thumb& out)
{
    uint32_t page = 0;
    const std::wstring path = PageFile(source, page);
    MappedFile f(path);
    // A later page is a part of its file: not the whole file's size (a stack of pages over 1 GiB), only its own
    // pixels count (DecodeForThumbnail).
    // Nor is a TIFF read whole when an overview will do.
    // (A comic book's first page too is a part of its file.)
    if (!f.data || !f.size || (!page && f.size > kLargestDecode && !IsComicName(path) && !TiffThumbIsCheap(f.data, f.size, 0, TiffThumbSide(px)))) return false;
    std::string err;
    try {
        ImagePtr img = DecodeForThumbnail(f.data, f.size, px, err, path, page);
        if (!img) return false;
        bool alpha = false;
        MakeThumbnailBGRA(*img, px, out.bgra, out.width, out.height, alpha);
    } catch (...) {
        return false;
    }
    if (!out.width || !out.height || out.bgra.size() != size_t(out.width) * out.height) return false;
    out.explorer = false;
    return true;
}

void ReadInfo(const std::wstring& path, ThumbFileInfo& info)
{
    info = ThumbFileInfo{};
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) {
        info.bytes = (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
        info.written = (uint64_t(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
    }
    const std::string packet = ReadXmpPacket(path);
    Xmp xmp;
    if (!packet.empty() && xmp.Parse(packet)) {
        info.rating = xmp.Rating();
        info.label = xmp.Label();
        AdjustSet set;
        if (xmp.Adjustment(set) && (!set.base.IsIdentity() || set.HasCurve())) {
            info.colorKept = true;
            if (!set.base.IsIdentity()) info.colorText = AdjustText(set.base);
            const std::wstring curve = CurveText(set.curves);
            if (!curve.empty()) info.colorText += (info.colorText.empty() ? L"" : L" ") + curve;
        }
    }
    info.read = true;
}

// The rows shown first, then outwards from the focus, up to span rows away; f(i) true stops it (and this returns
// true).
template <class F>
bool VisitNear(int n, int first, int last, int focus, int span, F&& f)
{
    if (n <= 0) return false;
    if (first >= 0)
        for (int i = std::max(first, 0); i <= std::min(last, n - 1); ++i)
            if (f(size_t(i))) return true;
    const int c = std::clamp(focus, 0, n - 1);
    for (int d = 0; d <= span; ++d) {
        const bool ahead = c + d < n, behind = d && c - d >= 0;
        if (!ahead && c - d < 0) break;
        if (ahead && f(size_t(c + d))) return true;
        if (behind && f(size_t(c - d))) return true;
    }
    return false;
}

struct Com {
    bool ok = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
    ~Com() { if (ok) CoUninitialize(); }
};

} // namespace

uint64_t NewThumbSerial()
{
    return g_serial.fetch_add(1);
}

ThumbCache::~ThumbCache()
{
    {
        std::lock_guard lk(m_);
        stop_ = true;
    }
    quickCv_.notify_all();
    slowCv_.notify_all();
    // The process exits right after: never wait on the shell or a decode.
    if (quick_.joinable()) quick_.detach();
    for (std::thread& t : slow_)
        if (t.joinable()) t.detach();
}

void ThumbCache::Start(HWND notify, UINT message)
{
    std::lock_guard lk(m_);
    notify_ = notify;
    message_ = message;
    if (started_) return;
    started_ = true;
    quick_ = std::thread([this] { QuickRun(); });
    while (int(slow_.size()) < makers_) slow_.emplace_back([this, n = int(slow_.size())] { SlowRun(n); });
}

void ThumbCache::SetMakers(int makers)
{
    {
        std::lock_guard lk(m_);
        if (makers == makers_) return;
        makers_ = makers;
        while (started_ && int(slow_.size()) < makers_) slow_.emplace_back([this, n = int(slow_.size())] { SlowRun(n); });
    }
    slowCv_.notify_all();
}

void ThumbCache::SetList(const std::vector<std::wstring>& files, uint32_t px)
{
    {
        std::lock_guard lk(m_);
        px = std::clamp(px, 16u, 512u);
        if (px != px_) {
            px_ = px;
            ++gen_;
            for (auto& [key, e] : entries_) {
                e.thumb.reset();
                e.looked = e.inCache = e.failed = e.swept = false;
            }
            bytes_ = 0;
        }
        list_ = files;
        keys_.resize(files.size());
        for (size_t i = 0; i < files.size(); ++i) keys_[i] = ToLower(files[i]);
        std::unordered_map<std::wstring, Entry> kept;
        kept.reserve(files.size());
        for (const std::wstring& key : keys_) {
            auto it = entries_.find(key);
            if (it != entries_.end()) kept.emplace(key, std::move(it->second));
            else kept.emplace(key, Entry{});
        }
        entries_.swap(kept);
        at_.resize(files.size());
        bytes_ = 0;
        for (size_t i = 0; i < files.size(); ++i) {
            Entry& e = entries_[keys_[i]];
            e.index = i;
            at_[i] = &e;
        }
        for (const auto& [key, e] : entries_)
            if (e.thumb) bytes_ += BytesOf(*e.thumb);
        focus_ = std::clamp(focus_, 0, std::max(0, int(files.size()) - 1));
        first_ = last_ = -1;
        sweep_ = 0;
    }
    quickCv_.notify_all();
    slowCv_.notify_all();
}

void ThumbCache::SetFocus(int index, int first, int last)
{
    {
        std::lock_guard lk(m_);
        if (index == focus_ && first == first_ && last == last_) return;
        focus_ = index;
        first_ = first;
        last_ = last;
    }
    quickCv_.notify_all();
    slowCv_.notify_all();
}

std::shared_ptr<const Thumb> ThumbCache::Get(const std::wstring& path)
{
    const std::wstring key = ToLower(path);
    std::lock_guard lk(m_);
    auto it = entries_.find(key);
    return it == entries_.end() ? nullptr : it->second.thumb;
}

bool ThumbCache::Failed(const std::wstring& path)
{
    const std::wstring key = ToLower(path);
    std::lock_guard lk(m_);
    auto it = entries_.find(key);
    return it != entries_.end() && it->second.failed;
}

bool ThumbCache::Info(const std::wstring& path, ThumbFileInfo& out)
{
    const std::wstring key = ToLower(path);
    std::lock_guard lk(m_);
    auto it = entries_.find(key);
    if (it == entries_.end() || !it->second.info.read) return false;
    out = it->second.info;
    return true;
}

void ThumbCache::Forget(const std::wstring& path)
{
    const std::wstring key = ToLower(path);
    {
        std::lock_guard lk(m_);
        auto it = entries_.find(key);
        if (it == entries_.end()) return;
        Entry& e = it->second;
        if (e.thumb) bytes_ -= std::min(bytes_, BytesOf(*e.thumb));
        e.thumb.reset();
        e.looked = e.inCache = e.failed = e.swept = e.coming = false;
        e.info.read = false;
        ++e.epoch;
        ++e.infoEpoch;
    }
    quickCv_.notify_all();
    slowCv_.notify_all();
}

void ThumbCache::ForgetInfo(const std::wstring& path)
{
    const std::wstring key = ToLower(path);
    {
        std::lock_guard lk(m_);
        auto it = entries_.find(key);
        if (it == entries_.end()) return;
        it->second.info.read = false;
        ++it->second.infoEpoch;
    }
    quickCv_.notify_all();
}

void ThumbCache::Counts(size_t& ready, size_t& total)
{
    std::lock_guard lk(m_);
    ready = 0;
    total = at_.size();
    for (const Entry* e : at_)
        if (e->thumb || (e->looked && e->inCache)) ++ready;
}

int ThumbCache::Distance(size_t i) const
{
    if (first_ >= 0 && int(i) >= first_ && int(i) <= last_) return 0;
    return std::abs(int(i) - focus_);
}

void ThumbCache::Notify(size_t i)
{
    if (!notify_ || first_ < 0 || int(i) < first_ - 2 || int(i) > last_ + 2) return;
    if (!posted_.exchange(true, std::memory_order_relaxed))
        if (!PostMessageW(notify_, message_, 0, 0)) posted_.store(false, std::memory_order_relaxed);
}

void ThumbCache::Evict()
{
    if (bytes_ <= kBudget) return;
    std::vector<std::pair<int, size_t>> held;  // (distance, index)
    for (size_t i = 0; i < at_.size(); ++i)
        if (at_[i]->thumb) held.emplace_back(Distance(i), i);
    std::sort(held.begin(), held.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [d, i] : held) {
        if (bytes_ <= kKeep || d == 0) break;
        Entry& e = *at_[i];
        bytes_ -= std::min(bytes_, BytesOf(*e.thumb));
        e.thumb.reset();  // (looked and inCache stay: the quick thread takes it from Explorer's cache again)
    }
}

bool ThumbCache::RoomFor(size_t i) const
{
    const int d = Distance(i);
    if (d == 0 || bytes_ < kKeep) return true;
    for (size_t k = 0; k < at_.size(); ++k)
        if (at_[k]->thumb && Distance(k) > d) return true;  // (that one goes for it)
    return false;
}

void ThumbCache::ChangeReach(int reach)
{
    {
        std::lock_guard lk(m_);
        if (reach == reach_) return;
        reach_ = reach;
    }
    quickCv_.notify_all();
    slowCv_.notify_all();
}

void ThumbCache::Retry()
{
    bool any = false;
    {
        std::lock_guard lk(m_);
        for (Entry* e : at_)
            if (e->coming) {
                e->coming = false;
                any = true;
            }
    }
    if (any) slowCv_.notify_all();
}

ThumbCache::Job ThumbCache::NextQuick(size_t& at)
{
    Job job = Job::None;
    VisitNear(int(at_.size()), first_, last_, focus_, reach_, [&](size_t i) {
        Entry& e = *at_[i];
        if (!e.busy && !e.thumb && !e.failed && (!e.looked || e.inCache)) job = Job::Look;
        else if (!e.infoBusy && !e.info.read) job = Job::Info;
        else return false;
        at = i;
        return true;
    });
    return job;
}

ThumbCache::Job ThumbCache::NextSlow(size_t& at)
{
    Job job = Job::None;
    VisitNear(int(at_.size()), first_, last_, focus_, reach_, [&](size_t i) {
        const Entry& e = *at_[i];
        if (e.busy || e.thumb || e.failed || !e.looked || e.inCache || e.coming) return false;
        if (RoomFor(i)) job = Job::Make;
        at = i;
        return true;  // (no room for this one: none for those farther away)
    });
    if (job != Job::None || !sweepAll_) return job;
    while (sweep_ < at_.size()) {
        Entry& e = *at_[sweep_];
        if (e.swept || e.busy) {
            ++sweep_;
            continue;
        }
        if (e.thumb || e.failed || (e.looked && e.inCache)) {
            e.swept = true;
            ++sweep_;
            continue;
        }
        at = sweep_++;
        return Job::Sweep;
    }
    return Job::None;
}

void ThumbCache::QuickRun()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    Com com;
    for (;;) {
        Job job = Job::None;
        size_t i = 0;
        std::wstring path, key;
        uint32_t px = 0, epoch = 0;
        uint64_t gen = 0;
        {
            std::unique_lock lk(m_);
            quickCv_.wait(lk, [&] { return stop_ || (job = NextQuick(i)) != Job::None; });
            if (stop_) return;
            path = list_[i];
            key = keys_[i];
            px = px_;
            gen = gen_;
            Entry& e = *at_[i];
            if (job == Job::Info) {
                e.infoBusy = true;
                epoch = e.infoEpoch;
            } else {
                e.busy = true;
                epoch = e.epoch;
            }
        }
        if (job == Job::Info) {
            ThumbFileInfo info;
            ReadInfo(path, info);
            std::lock_guard lk(m_);
            auto it = entries_.find(key);
            if (it == entries_.end()) continue;
            Entry& e = it->second;
            e.infoBusy = false;
            if (e.infoEpoch != epoch) continue;
            e.info = std::move(info);
            Notify(e.index);
        } else {
            auto thumb = std::make_shared<Thumb>();
            const bool ok = ShellThumb(path, px, true, *thumb);
            std::lock_guard lk(m_);
            auto it = entries_.find(key);
            if (it == entries_.end()) continue;
            Entry& e = it->second;
            e.busy = false;
            if (e.epoch != epoch || gen != gen_) continue;
            e.looked = true;
            e.inCache = ok;
            if (!ok) {
                slowCv_.notify_one();  // the slow thread makes it
                continue;
            }
            thumb->serial = g_serial.fetch_add(1);
            bytes_ += BytesOf(*thumb);
            e.thumb = std::move(thumb);
            Notify(e.index);
            Evict();
        }
    }
}

void ThumbCache::SlowRun(int maker)
{
    // Windows' background mode: the lowest CPU, I/O and memory priority; Deneb's decoders on this thread alone.
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    SetThreadSerial(true);
    Com com;
    for (;;) {
        Job job = Job::None;
        size_t i = 0;
        std::wstring path, key;
        uint32_t px = 0, epoch = 0;
        uint64_t gen = 0;
        bool roomy = false;
        {
            std::unique_lock lk(m_);
            slowCv_.wait(lk, [&] {
                if (stop_ || (maker < makers_ && (job = NextSlow(i)) != Job::None)) return true;
                if (maker == 0 && made_ >= 100) Log("thumbnails: %u made in %.0f ms by %d threads", made_, NowMs() - madeFrom_, makers_);
                if (maker == 0) made_ = 0;
                return false;
            });
            if (stop_) return;
            if (!made_++) madeFrom_ = NowMs();
            path = list_[i];
            key = keys_[i];
            px = px_;
            gen = gen_;
            Entry& e = *at_[i];
            e.busy = true;
            epoch = e.epoch;
            roomy = bytes_ < kKeep;
        }
        auto thumb = std::make_shared<Thumb>();
        // An image the source has decoded already (a page the loader read): from it, nothing decoded again; one it is
        // decoding: when it has it (Retry).
        std::shared_ptr<Image> decoded;
        const int from = source_ ? source_(path, decoded) : 0;
        if (from < 0) {
            std::lock_guard lk(m_);
            auto it = entries_.find(key);
            if (it != entries_.end()) {
                it->second.busy = false;
                it->second.coming = it->second.epoch == epoch && gen == gen_;
            }
            continue;
        }
        // Made by the shell: in Explorer's cache from then on. Deneb's own, kept in memory alone: in the background
        // pass only while there is room for it (else when it comes near).
        bool shell = !decoded && ShellThumb(path, px, false, *thumb);
        bool made = shell || (decoded ? ThumbOfImage(*decoded, px, *thumb)
                                      : (job == Job::Make || roomy) && DenebThumb(path, px, *thumb));
        const bool tried = shell || decoded || job == Job::Make || roomy;
        decoded.reset();
        {
            std::lock_guard lk(m_);
            auto it = entries_.find(key);
            if (it == entries_.end()) continue;
            Entry& e = it->second;
            e.busy = false;
            if (e.epoch != epoch || gen != gen_) continue;
            e.looked = true;
            e.inCache = shell;
            e.swept = true;
            if (!made) {
                e.failed = tried;
                continue;
            }
            const bool keep = job == Job::Make || Distance(e.index) <= reach_ || bytes_ + BytesOf(*thumb) <= kKeep;
            if (keep) {
                thumb->serial = g_serial.fetch_add(1);
                bytes_ += BytesOf(*thumb);
                e.thumb = std::move(thumb);
                Notify(e.index);
                Evict();
            }
        }
        if (job == Job::Sweep) Sleep(2);  // gently: a file at a time, with room between
    }
}

} // namespace deneb
