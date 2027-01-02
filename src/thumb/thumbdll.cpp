// DenebThumb.dll - Explorer thumbnail provider (IThumbnailProvider) for formats Windows cannot preview:
// JPH/HTJ2K, JPEG 2000, JPEG XL, QOI, EXR, JPEG-LS, PNM/PFM, TGA, PSD, HDR, FITS, comic books (their first page), OpenRaster
// and image files inside .gz.
// And JPEG, PNG and JPEG XR, which Windows previews: each file goes to Windows' handler first (ThumbnailDelegate), and
// Deneb makes the thumbnail only when it fails (a JPEG of 65501..65535 px a side, 12-bit, lossless) or when the file
// is HDR (a PQ / HLG PNG, a float JPEG XR: HdrHeader), which Windows shows as its raw signal.
// Explorer runs it in its isolated thumbnail host (dllhost.exe), fed through IInitializeWithStream.
// Also Explorer's badge, two icon overlays (IShellIconOverlayIdentifier, badge.h): the info sign on a file with
// EXIF, with a "+" when its XMP has point tags. Those run inside Explorer itself, on any image file it shows; it
// finds them in HKLM only ("Deneb.exe --explorer-badge on", thumbreg.h).
// Registered per user by "Deneb.exe --register-thumbnails" (or regsvr32 DenebThumb.dll).
#include "thumbnail.h"
#include "codec/codec.h"
#include "codec/comic.h"
#include "thumb/badge.h"
#include "thumb/thumbreg.h"
#include "util.h"

#include <windows.h>
#include <objidl.h>
#include <shlobj.h>
#include <thumbcache.h>

#include <atomic>
#include <new>
#include <string>
#include <vector>

using namespace deneb;

namespace {
HMODULE g_module = nullptr;
std::atomic<long> g_objects{0};

// The thumbnail of another handler (clsid: a CLSID string), fed the same stream, as Explorer would have asked it.
HRESULT DelegateThumbnail(const std::wstring& clsidText, IStream* stream, UINT cx, HBITMAP* bmp, WTS_ALPHATYPE* alpha)
{
    CLSID clsid{};
    if (FAILED(CLSIDFromString(clsidText.c_str(), &clsid)) || clsid == kThumbnailClsid) return E_FAIL;
    IInitializeWithStream* init = nullptr;
    HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&init));
    if (FAILED(hr)) return hr;
    LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    IThumbnailProvider* provider = nullptr;
    hr = init->Initialize(stream, STGM_READ);
    if (SUCCEEDED(hr)) hr = init->QueryInterface(IID_PPV_ARGS(&provider));
    if (SUCCEEDED(hr)) {
        hr = provider->GetThumbnail(cx, bmp, alpha);
        provider->Release();
    }
    init->Release();
    if (SUCCEEDED(hr) && !*bmp) hr = E_FAIL;
    if (FAILED(hr) && *bmp) {
        DeleteObject(*bmp);
        *bmp = nullptr;
    }
    return hr;
}

class ThumbProvider final : public IInitializeWithStream, public IThumbnailProvider {
public:
    ThumbProvider() { ++g_objects; }
    ~ThumbProvider()
    {
        if (stream_) stream_->Release();
        --g_objects;
    }

    // IUnknown
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IInitializeWithStream) *ppv = static_cast<IInitializeWithStream*>(this);
        else if (riid == IID_IThumbnailProvider) *ppv = static_cast<IThumbnailProvider*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ULONG(++ref_); }
    IFACEMETHODIMP_(ULONG) Release() override
    {
        const long r = --ref_;
        if (r == 0) delete this;
        return ULONG(r);
    }

    // IInitializeWithStream
    IFACEMETHODIMP Initialize(IStream* stream, DWORD) override
    {
        if (stream_) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        if (!stream) return E_INVALIDARG;
        stream_ = stream;
        stream_->AddRef();
        return S_OK;
    }

    // IThumbnailProvider
    IFACEMETHODIMP GetThumbnail(UINT cx, HBITMAP* phbmp, WTS_ALPHATYPE* alpha) override
    {
        if (!phbmp || !alpha || !stream_) return E_INVALIDARG;
        *phbmp = nullptr;
        // The calling (Explorer) thread decodes too, and libjxl's workers take its priority: all threads of a
        // thumbnail at the pool workers' low priority (mixed priorities slow down parallel requests).
        struct LowPriority {
            const int old = GetThreadPriority(GetCurrentThread());
            const bool lowered = old != THREAD_PRIORITY_ERROR_RETURN && old > THREAD_PRIORITY_LOWEST &&
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
            ~LowPriority() { if (lowered) SetThreadPriority(GetCurrentThread(), old); }
        } lowPriority;
        // The stream's name (the file name, from Explorer) lets formats without a signature (TGA) be
        // recognised by extension; content detection still decides everything else.
        STATSTG st{};
        std::wstring name;
        if (SUCCEEDED(stream_->Stat(&st, STATFLAG_DEFAULT))) {
            if (st.pwcsName) name = st.pwcsName;
            CoTaskMemFree(st.pwcsName);
        } else if (FAILED(stream_->Stat(&st, STATFLAG_NONAME))) {
            return E_FAIL;
        }
        // JPEG, PNG, JPEG XR: Windows' thumbnail, as without Deneb, unless Windows cannot make one, or (PNG, JPEG XR)
        // the file is HDR, which Windows shows as its raw signal: then Deneb's, tone-mapped, and Windows' if that fails.
        const uint64_t size = st.cbSize.QuadPart;
        const std::wstring ext = ExtensionOf(name), delegate = ThumbnailDelegate(ext);
        const bool hdr = !delegate.empty() && (ext == L"png" || ext == L"jxr" || ext == L"wdp" || ext == L"hdp") && HdrStream(size);
        if (!delegate.empty() && !hdr && SUCCEEDED(DelegateThumbnail(delegate, stream_, cx, phbmp, alpha))) return S_OK;
        const HRESULT hr = OwnThumbnail(name, size, cx, phbmp, alpha);
        if (FAILED(hr) && hdr && SUCCEEDED(DelegateThumbnail(delegate, stream_, cx, phbmp, alpha))) return S_OK;
        return hr;
    }

private:
    // Whether the file's header says HDR (HdrHeader): its first 64 KB, more when a chunk before a PNG's image data
    // goes past them (up to 4 MB).
    bool HdrStream(uint64_t size) noexcept
    try {
        std::vector<uint8_t> head;
        size_t want = size_t(std::min<uint64_t>(size, 64u << 10));
        for (int pass = 0; pass < 2 && want > head.size(); ++pass) {
            const size_t have = head.size();
            head.resize(want);
            LARGE_INTEGER at{};
            at.QuadPart = LONGLONG(have);
            ULONG got = 0;
            if (FAILED(stream_->Seek(at, STREAM_SEEK_SET, nullptr)) ||
                FAILED(stream_->Read(head.data() + have, ULONG(want - have), &got)))
                return false;
            head.resize(have + got);
            size_t need = 0;
            if (HdrHeader(head.data(), head.size(), need)) return true;
            if (need <= head.size() || need > (4u << 20) || need > size) return false;
            want = need;
        }
        return false;
    } catch (...) {
        return false;
    }

    // The image drawn at the thumbnail's size, as Explorer wants it.
    static HRESULT ToBitmap(Image& img, UINT cx, HBITMAP* phbmp, WTS_ALPHATYPE* alpha)
    {
        std::vector<uint32_t> px;
        uint32_t w = 0, h = 0;
        bool hasAlpha = false;
        MakeThumbnailBGRA(img, cx, px, w, h, hasAlpha);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = LONG(w);
        bi.bmiHeader.biHeight = -LONG(h);
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp || !bits) return E_OUTOFMEMORY;
        std::memcpy(bits, px.data(), px.size() * 4);
        *phbmp = bmp;
        *alpha = hasAlpha ? WTSAT_ARGB : WTSAT_RGB;
        return S_OK;
    }

    // Deneb's own thumbnail: the whole file read, decoded for the size and drawn (MakeThumbnailBGRA).
    HRESULT OwnThumbnail(const std::wstring& name, uint64_t size, UINT cx, HBITMAP* phbmp, WTS_ALPHATYPE* alpha)
    {
        if (size == 0) return E_FAIL;
        try {
            std::string err;
            ImagePtr img;
            const auto part = [this](uint64_t at, void* dst, size_t n) {
                LARGE_INTEGER to{};
                to.QuadPart = LONGLONG(at);
                if (FAILED(stream_->Seek(to, STREAM_SEEK_SET, nullptr))) return false;
                for (size_t done = 0; done < n;) {
                    ULONG got = 0;
                    if (FAILED(stream_->Read(static_cast<uint8_t*>(dst) + done, ULONG(std::min<size_t>(n - done, 64u << 20)), &got)) || !got) return false;
                    done += got;
                }
                return true;
            };
            if (size >= (uint64_t(8) << 20) && (ExtensionOf(name) == L"tif" || ExtensionOf(name) == L"tiff")) {
                // An overview of a large TIFF, of any size: only its part of the file read.
                img = DecodeTiffForThumbnail(part, size, cx, err, name);
                if (img) return ToBitmap(*img, cx, phbmp, alpha);
            }
            if (IsComicName(name)) {  // a comic book's first page, without the rest of it
                Buffer page;
                std::wstring inner;
                if (ReadFirstPage(part, size, page, inner)) {
                    img = DecodeForThumbnail(page.data(), page.size(), cx, err, inner);
                    if (img) return ToBitmap(*img, cx, phbmp, alpha);
                }
            }
            if (size > (uint64_t(2) << 30)) return E_FAIL;
            Buffer data(static_cast<size_t>(size));  // not zero-filled first: the read writes every byte
            LARGE_INTEGER zero{};
            stream_->Seek(zero, STREAM_SEEK_SET, nullptr);
            size_t done = 0;
            while (done < data.size()) {
                ULONG got = 0;
                const ULONG want = ULONG(std::min<size_t>(data.size() - done, 64u << 20));
                if (FAILED(stream_->Read(data.data() + done, want, &got)) || got == 0) break;
                done += got;
            }
            if (done != data.size()) return E_FAIL;
            img = DecodeForThumbnail(data.data(), data.size(), cx, err, name);
            data.Clear();
            return img ? ToBitmap(*img, cx, phbmp, alpha) : E_FAIL;
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        } catch (...) {
            return E_FAIL;
        }
    }

private:
    std::atomic<long> ref_{1};
    IStream* stream_ = nullptr;
};

std::wstring ModulePath()
{
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(g_module, buf, DWORD(std::size(buf)));
    return std::wstring(buf, n);
}

// One of the badge's two overlays: Explorer asks each whether a file is one of its own (IsMemberOf) and draws the
// first that says yes over the file's icon, at the size of the view. Their icons are this DLL's (res/thumb.rc).
class Overlay final : public IShellIconOverlayIdentifier {
public:
    explicit Overlay(OverlayMark mark) : mark_(mark) { ++g_objects; }
    ~Overlay() { --g_objects; }

    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IShellIconOverlayIdentifier) *ppv = static_cast<IShellIconOverlayIdentifier*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ULONG(++ref_); }
    IFACEMETHODIMP_(ULONG) Release() override
    {
        const long r = --ref_;
        if (r == 0) delete this;
        return ULONG(r);
    }

    IFACEMETHODIMP IsMemberOf(LPCWSTR path, DWORD attrib) override
    {
        // attrib: the file's attributes (FILE_ATTRIBUTE_*), not SFGAO flags.
        if (attrib & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE)) return S_FALSE;
        return FileOverlay(path) == mark_ ? S_OK : S_FALSE;
    }
    IFACEMETHODIMP GetOverlayInfo(LPWSTR iconFile, int cchMax, int* index, DWORD* flags) override
    {
        if (!iconFile || !index || !flags) return E_POINTER;
        const std::wstring dll = ModulePath();
        if (dll.empty() || int(dll.size()) >= cchMax) return E_FAIL;
        wcscpy_s(iconFile, size_t(cchMax), dll.c_str());
        *index = mark_ == OverlayMark::InfoPlus ? 1 : 0;  // the order of the icons in res/thumb.rc
        *flags = ISIOI_ICONFILE | ISIOI_ICONINDEX;
        return S_OK;
    }
    // Low (0 is the highest): a cloud's sync state or the like goes first when a file has another overlay too.
    IFACEMETHODIMP GetPriority(int* priority) override
    {
        if (!priority) return E_POINTER;
        *priority = 90;
        return S_OK;
    }

private:
    std::atomic<long> ref_{1};
    const OverlayMark mark_;
};

// What each class of this DLL makes: the thumbnail provider, or one of the badge's overlays.
enum class Kind { Thumbnail, Info, InfoPlus };

class Factory final : public IClassFactory {
public:
    explicit Factory(Kind kind) : kind_(kind) {}
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) { *ppv = this; return S_OK; }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return 2; }
    IFACEMETHODIMP_(ULONG) Release() override { return 1; }
    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        IUnknown* p = nullptr;
        if (kind_ == Kind::Thumbnail) p = static_cast<IInitializeWithStream*>(new (std::nothrow) ThumbProvider);
        else p = new (std::nothrow) Overlay(kind_ == Kind::Info ? OverlayMark::Info : OverlayMark::InfoPlus);
        if (!p) return E_OUTOFMEMORY;
        const HRESULT hr = p->QueryInterface(riid, ppv);
        p->Release();
        return hr;
    }
    IFACEMETHODIMP LockServer(BOOL) override { return S_OK; }

private:
    const Kind kind_;
};
Factory g_thumbnails(Kind::Thumbnail), g_info(Kind::Info), g_infoPlus(Kind::InfoPlus);
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        DisableThreadLibraryCalls(module);
        // Thumbnails for a big folder may keep every core busy for a while: let the user's programs go first.
        // When nothing else wants the CPU this changes nothing.
        SetWorkerPriority(THREAD_PRIORITY_LOWEST);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv)
{
    if (clsid == kThumbnailClsid) return g_thumbnails.QueryInterface(riid, ppv);
    if (clsid == kOverlayInfoClsid) return g_info.QueryInterface(riid, ppv);
    if (clsid == kOverlayInfoPlusClsid) return g_infoPlus.QueryInterface(riid, ppv);
    return CLASS_E_CLASSNOTAVAILABLE;
}

// Never unload: the codecs keep a worker thread pool alive for the lifetime of the host process.
STDAPI DllCanUnloadNow() { return S_FALSE; }

STDAPI DllRegisterServer()
{
    std::wstring report;
    return RegisterThumbnailProvider(ModulePath(), report) ? S_OK : E_FAIL;
}

STDAPI DllUnregisterServer()
{
    UnregisterThumbnailProvider();
    return S_OK;
}
