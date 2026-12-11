// DenebThumb.dll - Explorer thumbnail provider (IThumbnailProvider) for formats Windows cannot preview:
// JPH/HTJ2K, JPEG 2000, JPEG XL, QOI, EXR, JPEG-LS, PNM/PFM, TGA, PSD, HDR and image files inside .gz; and for
// JPEG, PNG, WebP and TIFF where Deneb is the default app, with a badge for their EXIF and point tags (badge.h).
// Registered per user by "Deneb.exe --register-thumbnails" (or regsvr32 DenebThumb.dll).
// Explorer runs it in its isolated thumbnail host (dllhost.exe), fed through IInitializeWithStream.
#include "thumbnail.h"
#include "thumb/badge.h"
#include "thumb/thumbreg.h"

#include <windows.h>
#include <objidl.h>
#include <shlobj.h>
#include <thumbcache.h>

#include <atomic>
#include <new>
#include <vector>

using namespace deneb;

namespace {
HMODULE g_module = nullptr;
std::atomic<long> g_objects{0};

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
        const uint64_t size = st.cbSize.QuadPart;
        if (size == 0 || size > (uint64_t(2) << 30)) return E_FAIL;
        try {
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
            std::string err;
            const ThumbMarks marks = ReadThumbMarks(data.data(), data.size(), name);
            ImagePtr img = DecodeForThumbnail(data.data(), data.size(), cx, err, name);
            data.Clear();
            if (!img) return E_FAIL;
            std::vector<uint32_t> px;
            uint32_t w = 0, h = 0;
            bool hasAlpha = false;
            MakeThumbnailBGRA(*img, cx, px, w, h, hasAlpha);
            DrawThumbBadge(px, w, h, marks);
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

class Factory final : public IClassFactory {
public:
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
        if (outer) return CLASS_E_NOAGGREGATION;
        auto* p = new (std::nothrow) ThumbProvider;
        if (!p) return E_OUTOFMEMORY;
        const HRESULT hr = p->QueryInterface(riid, ppv);
        p->Release();
        return hr;
    }
    IFACEMETHODIMP LockServer(BOOL) override { return S_OK; }
};
Factory g_factory;

std::wstring ModulePath()
{
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(g_module, buf, DWORD(std::size(buf)));
    return std::wstring(buf, n);
}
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
    if (clsid != kThumbnailClsid) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(riid, ppv);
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
