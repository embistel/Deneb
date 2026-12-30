// deneb-viewbench: how long does an image viewer take to put a picture on the screen?
//
// Launches a viewer on a test image and watches the primary monitor through DXGI Desktop Duplication
// until the image's marker (a flat block of pure colour in its centre, made by tools/make_benchset.py)
// shows up. A time is the present timestamp of the first desktop frame showing the marker, measured
// from just before CreateProcess, so it covers process start-up, decoding and display. Optionally it
// then steps through the folder with a key and times each step the same way.
//
//   deneb-viewbench --cmd "<command line>" --color magenta [--kill a.exe,b.exe] [--timeout 15000]
//                   [--nav N --key next|right|space --dwell 1200 --colors magenta,green,cyan]
//                   [--aumid <AppUserModelID> | --progid <file-type class>  --file <path>] [--snap fail.bmp] [--snap-ok seen.bmp] [--min-cells 4]
//                   [--settle ms]   go on after the marker is seen until the picture round it has not changed for that long,
//                              and list its changes: for a viewer that shows a coarse picture first
//                   [--keep]   leave the viewer running afterwards (the caller closes it, e.g. a viewer that treats
//                              being terminated as a crash)
//
// Prints one JSON line. A black window covers the primary monitor while it runs, so nothing else on
// the screen can look like a marker and the viewer opens in front of a known background.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

struct Color { const wchar_t* name; int r, g, b; };
const Color kColors[] = {
    {L"magenta", 1, 0, 1}, {L"green", 0, 1, 0}, {L"cyan", 0, 1, 1}, {L"yellow", 1, 1, 0}, {L"blue", 0, 0, 1}, {L"red", 1, 0, 0},
};

const Color* FindColor(const std::wstring& n)
{
    for (const Color& c : kColors)
        if (_wcsicmp(c.name, n.c_str()) == 0) return &c;
    return nullptr;
}

inline bool Match(const uint8_t* bgra, const Color& c)
{
    auto ok = [](int v, int t) { return t ? v >= 190 : v <= 70; };
    return ok(bgra[2], c.r) && ok(bgra[1], c.g) && ok(bgra[0], c.b);
}

double g_qpcFreq = 1;
LONGLONG Qpc() { LARGE_INTEGER v; QueryPerformanceCounter(&v); return v.QuadPart; }
double Ms(LONGLONG from, LONGLONG to) { return double(to - from) * 1000.0 / g_qpcFreq; }

// ------------------------------------------------------------------ desktop duplication
class Duplicator {
public:
    bool Init(HMONITOR monitor, std::string& err)
    {
        dup_.Reset(); staging_.Reset(); ctx_.Reset(); dev_.Reset();
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) { err = "CreateDXGIFactory1 failed"; return false; }
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
            ComPtr<IDXGIOutput> out;
            for (UINT o = 0; adapter->EnumOutputs(o, &out) != DXGI_ERROR_NOT_FOUND; ++o) {
                DXGI_OUTPUT_DESC d{};
                out->GetDesc(&d);
                if (d.Monitor != monitor) continue;
                const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
                if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &fl, 1, D3D11_SDK_VERSION, &dev_, nullptr, &ctx_))) {
                    err = "D3D11CreateDevice failed";
                    return false;
                }
                ComPtr<IDXGIOutput1> out1;
                out.As(&out1);
                HRESULT hr = out1->DuplicateOutput(dev_.Get(), &dup_);
                if (FAILED(hr)) { err = "DuplicateOutput failed (hr " + std::to_string(unsigned(hr)) + ")"; return false; }
                DXGI_OUTDUPL_DESC dd{};
                dup_->GetDesc(&dd);
                width_ = dd.ModeDesc.Width;
                height_ = dd.ModeDesc.Height;
                D3D11_TEXTURE2D_DESC td{};
                td.Width = width_; td.Height = height_; td.MipLevels = 1; td.ArraySize = 1;
                td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(dev_->CreateTexture2D(&td, nullptr, &staging_))) { err = "staging texture failed"; return false; }
                monitor_ = monitor;
                return true;
            }
        }
        err = "primary output not found";
        return false;
    }

    // 1: a new desktop image is in the staging texture (present time in qpc); 0: nothing new; -1: error.
    int Next(UINT timeoutMs, LONGLONG& qpc)
    {
        DXGI_OUTDUPL_FRAME_INFO fi{};
        ComPtr<IDXGIResource> res;
        HRESULT hr = dup_->AcquireNextFrame(timeoutMs, &fi, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) return 0;
        if (hr == DXGI_ERROR_ACCESS_LOST) {
            std::string err;
            return Init(monitor_, err) ? 0 : -1;
        }
        if (FAILED(hr)) return -1;
        int r = 0;
        if (fi.LastPresentTime.QuadPart != 0) {
            ComPtr<ID3D11Texture2D> tex;
            res.As(&tex);
            ctx_->CopyResource(staging_.Get(), tex.Get());
            qpc = fi.LastPresentTime.QuadPart;
            r = 1;
        }
        dup_->ReleaseFrame();
        return r;
    }

    struct Scan { int fullCells = 0; int changed = 0; };

    // Counts 32x32 cells that are (almost) entirely the marker colour, and coarse samples that differ
    // from the baseline (to time when the viewer's window first appears).
    Scan Analyse(const Color* c, const std::vector<uint32_t>* baseline)
    {
        Scan s;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return s;
        const uint8_t* base = static_cast<const uint8_t*>(m.pData);
        if (c) {
            for (UINT cy = 0; cy + 32 <= height_; cy += 32)
                for (UINT cx = 0; cx + 32 <= width_; cx += 32) {
                    int hits = 0;
                    for (UINT y = cy + 2; y < cy + 32; y += 4) {
                        const uint8_t* row = base + size_t(y) * m.RowPitch;
                        for (UINT x = cx + 2; x < cx + 32; x += 4) hits += Match(row + size_t(x) * 4, *c);
                    }
                    if (hits >= 56) ++s.fullCells;
                }
        }
        if (baseline && !baseline->empty()) {
            size_t i = 0;
            for (UINT y = 8; y < height_; y += 16) {
                const uint8_t* row = base + size_t(y) * m.RowPitch;
                for (UINT x = 8; x < width_; x += 16, ++i) {
                    const uint32_t v = *reinterpret_cast<const uint32_t*>(row + size_t(x) * 4), b = (*baseline)[i];
                    const int d = std::abs(int(v & 255) - int(b & 255)) + std::abs(int((v >> 8) & 255) - int((b >> 8) & 255)) +
                                  std::abs(int((v >> 16) & 255) - int((b >> 16) & 255));
                    s.changed += d > 48;
                }
            }
        }
        ctx_->Unmap(staging_.Get(), 0);
        return s;
    }

    // The middle of the marker's cells, then every second pixel of the 1600x900 of the screen round it.
    bool MarkerMiddle(const Color& c, UINT& mx, UINT& my)
    {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        uint64_t sx = 0, sy = 0, n = 0;
        for (UINT y = 4; y < height_; y += 8) {
            const uint8_t* row = static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch;
            for (UINT x = 4; x < width_; x += 8)
                if (Match(row + size_t(x) * 4, c)) { sx += x; sy += y; ++n; }
        }
        ctx_->Unmap(staging_.Get(), 0);
        if (n) { mx = UINT(sx / n); my = UINT(sy / n); }
        return n > 0;
    }
    std::vector<uint32_t> Around(UINT mx, UINT my)
    {
        std::vector<uint32_t> v;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return v;
        const UINT x0 = mx > 800 ? mx - 800 : 0, y0 = my > 450 ? my - 450 : 0;
        for (UINT y = y0; y < std::min(height_, y0 + 900); y += 2) {
            const uint8_t* row = static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch;
            for (UINT x = x0; x < std::min(width_, x0 + 1600); x += 2) v.push_back(*reinterpret_cast<const uint32_t*>(row + size_t(x) * 4));
        }
        ctx_->Unmap(staging_.Get(), 0);
        return v;
    }

    std::vector<uint32_t> Samples()
    {
        std::vector<uint32_t> v;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return v;
        const uint8_t* base = static_cast<const uint8_t*>(m.pData);
        for (UINT y = 8; y < height_; y += 16) {
            const uint8_t* row = base + size_t(y) * m.RowPitch;
            for (UINT x = 8; x < width_; x += 16) v.push_back(*reinterpret_cast<const uint32_t*>(row + size_t(x) * 4));
        }
        ctx_->Unmap(staging_.Get(), 0);
        return v;
    }

    // Quarter-size 24-bit BMP of the last captured frame (for checking what the harness saw).
    void SaveBmp(const std::wstring& path)
    {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
        const UINT w = width_ / 4, h = height_ / 4, stride = (w * 3 + 3) & ~3u;
        std::vector<uint8_t> px(size_t(stride) * h);
        for (UINT y = 0; y < h; ++y) {
            const uint8_t* src = static_cast<const uint8_t*>(m.pData) + size_t(y * 4) * m.RowPitch;
            uint8_t* dst = px.data() + size_t(h - 1 - y) * stride;
            for (UINT x = 0; x < w; ++x) std::memcpy(dst + x * 3, src + size_t(x) * 16, 3);
        }
        ctx_->Unmap(staging_.Get(), 0);
        BITMAPFILEHEADER bf{};
        BITMAPINFOHEADER bi{};
        bi.biSize = sizeof(bi); bi.biWidth = LONG(w); bi.biHeight = LONG(h); bi.biPlanes = 1; bi.biBitCount = 24;
        bf.bfType = 0x4D42; bf.bfOffBits = sizeof(bf) + sizeof(bi); bf.bfSize = DWORD(bf.bfOffBits + px.size());
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"wb") == 0 && f) {
            fwrite(&bf, sizeof(bf), 1, f); fwrite(&bi, sizeof(bi), 1, f); fwrite(px.data(), 1, px.size(), f);
            fclose(f);
        }
    }

private:
    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<IDXGIOutputDuplication> dup_;
    ComPtr<ID3D11Texture2D> staging_;
    HMONITOR monitor_ = nullptr;
    UINT width_ = 0, height_ = 0;
};

// ------------------------------------------------------------------ black backdrop window
HWND g_backdrop = nullptr;
DWORD g_backdropThread = 0;

bool ForceForeground(HWND h)
{
    for (int attempt = 0; attempt < 5 && GetForegroundWindow() != h; ++attempt) {
        // A zero-length mouse move makes this process the source of the last input event, which is one
        // of the conditions under which Windows lets SetForegroundWindow through.
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_MOVE;
        SendInput(1, &in, sizeof(in));
        const DWORD fg = GetWindowThreadProcessId(GetForegroundWindow(), nullptr), me = GetCurrentThreadId();
        if (fg && fg != me) AttachThreadInput(me, fg, TRUE);
        SetForegroundWindow(h);
        BringWindowToTop(h);
        if (fg && fg != me) AttachThreadInput(me, fg, FALSE);
        if (GetForegroundWindow() != h) SwitchToThisWindow(h, TRUE);
        if (GetForegroundWindow() != h) Sleep(50);
    }
    return GetForegroundWindow() == h;
}

void BackdropThread(RECT rc, HANDLE ready)
{
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"DenebViewBenchBackdrop";
    RegisterClassW(&wc);
    g_backdrop = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"viewbench", WS_POPUP | WS_VISIBLE, rc.left, rc.top,
        rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, wc.hInstance, nullptr);
    ForceForeground(g_backdrop);
    SetEvent(ready);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    DestroyWindow(g_backdrop);
}

// ------------------------------------------------------------------ processes
std::vector<std::wstring> Split(const std::wstring& s, wchar_t sep)
{
    std::vector<std::wstring> out;
    size_t a = 0;
    while (a <= s.size()) {
        size_t b = s.find(sep, a);
        if (b == std::wstring::npos) b = s.size();
        if (b > a) out.push_back(s.substr(a, b - a));
        a = b + 1;
    }
    return out;
}

void KillByName(const std::vector<std::wstring>& names)
{
    if (names.empty()) return;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{sizeof(pe)};
    std::vector<HANDLE> waits;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        for (const std::wstring& n : names)
            if (_wcsicmp(pe.szExeFile, n.c_str()) == 0) {
                if (HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID)) {
                    TerminateProcess(h, 1);
                    waits.push_back(h);
                }
            }
    }
    CloseHandle(snap);
    for (HANDLE h : waits) { WaitForSingleObject(h, 5000); CloseHandle(h); }
}

DWORD ProcessOfWindow(HWND h) { DWORD pid = 0; GetWindowThreadProcessId(h, &pid); return pid; }

bool ProcessNameIn(DWORD pid, const std::vector<std::wstring>& names)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    wchar_t buf[MAX_PATH];
    DWORD n = MAX_PATH;
    bool r = false;
    if (QueryFullProcessImageNameW(h, 0, buf, &n)) {
        const wchar_t* base = wcsrchr(buf, L'\\');
        base = base ? base + 1 : buf;
        for (const std::wstring& s : names) r |= _wcsicmp(base, s.c_str()) == 0;
    }
    CloseHandle(h);
    return r;
}

// Largest visible top-level window of the viewer (by pid or by executable name).
HWND FindViewerWindow(DWORD pid, const std::vector<std::wstring>& names)
{
    struct Ctx { DWORD pid; const std::vector<std::wstring>* names; HWND best; LONG area; } ctx{pid, &names, nullptr, 0};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        if (!IsWindowVisible(h) || h == g_backdrop) return TRUE;
        const DWORD p = ProcessOfWindow(h);
        if (p != c->pid && !ProcessNameIn(p, *c->names)) return TRUE;
        RECT r;
        GetWindowRect(h, &r);
        const LONG a = (r.right - r.left) * (r.bottom - r.top);
        if (a > c->area) { c->area = a; c->best = h; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.best;
}

WORD KeyCode(const std::wstring& k)
{
    if (k == L"right") return VK_RIGHT;
    if (k == L"space") return VK_SPACE;
    if (k == L"down") return VK_DOWN;
    return VK_NEXT;
}

void PressKey(WORD vk)
{
    INPUT in[2]{};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = vk;
    if (vk == VK_RIGHT || vk == VK_NEXT || vk == VK_DOWN) in[0].ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
    in[1] = in[0];
    in[1].ki.dwFlags |= KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

std::string Narrow(const std::wstring& w)
{
    std::string s;
    for (wchar_t c : w) s += (c == L'"' || c == L'\\') ? '_' : char(c < 128 ? c : '?');
    return s;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_qpcFreq = double(f.QuadPart);

    std::wstring cmd, aumid, progId, file, colorName = L"magenta", key = L"next", colorsArg = L"magenta,green,cyan", snap, snapOk;
    std::vector<std::wstring> kill;
    int timeout = 15000, nav = 0, dwell = 1200, minCells = 4, acceptDialogs = 0, settle = 0;
    bool keep = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return i + 1 < argc ? argv[++i] : L""; };
        if (a == L"--cmd") cmd = next();
        else if (a == L"--aumid") aumid = next();
        else if (a == L"--progid") progId = next();
        else if (a == L"--file") file = next();
        else if (a == L"--color") colorName = next();
        else if (a == L"--kill") kill = Split(next(), L',');
        else if (a == L"--timeout") timeout = _wtoi(next().c_str());
        else if (a == L"--nav") nav = _wtoi(next().c_str());
        else if (a == L"--key") key = next();
        else if (a == L"--dwell") dwell = _wtoi(next().c_str());
        else if (a == L"--colors") colorsArg = next();
        else if (a == L"--snap") snap = next();
        else if (a == L"--snap-ok") snapOk = next();
        else if (a == L"--min-cells") minCells = _wtoi(next().c_str());
        else if (a == L"--accept-dialogs") acceptDialogs = _wtoi(next().c_str());
        else if (a == L"--settle") settle = _wtoi(next().c_str());
        else if (a == L"--keep") keep = true;
    }
    const Color* color = FindColor(colorName);
    std::vector<const Color*> cycle;
    for (const std::wstring& n : Split(colorsArg, L',')) if (const Color* c = FindColor(n)) cycle.push_back(c);
    if ((cmd.empty() && aumid.empty() && progId.empty()) || !color || cycle.empty()) {
        fwprintf(stderr, L"usage: deneb-viewbench --cmd \"<command line>\" --color magenta [--kill a.exe] [--nav N --key next]\n");
        return 2;
    }

    KillByName(kill);

    const HMONITOR primary = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(primary, &mi);
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread ui([&] { g_backdropThread = GetCurrentThreadId(); BackdropThread(mi.rcMonitor, ready); });
    WaitForSingleObject(ready, 5000);

    Duplicator dup;
    std::string err;
    if (!dup.Init(primary, err)) {
        printf("{\"error\":\"%s\"}\n", err.c_str());
        PostThreadMessageW(g_backdropThread, WM_QUIT, 0, 0);
        ui.join();
        return 1;
    }
    // Let the backdrop settle, then take the baseline.
    LONGLONG t = 0;
    const LONGLONG settleEnd = Qpc() + LONGLONG(g_qpcFreq * 0.6);
    while (Qpc() < settleEnd) dup.Next(50, t);
    std::vector<uint32_t> baseline = dup.Samples();
    const int preCells = dup.Analyse(color, nullptr).fullCells;
    const bool backdropForeground = GetForegroundWindow() == g_backdrop;

    // Launch, as Explorer would (SW_SHOWNORMAL through STARTUPINFO).
    DWORD pid = 0;
    HANDLE proc = nullptr;
    const LONGLONG t0 = Qpc();
    HRESULT activateHr = S_OK;
    if (!aumid.empty()) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        ComPtr<IApplicationActivationManager> aam;
        ComPtr<IShellItem> item;
        ComPtr<IShellItemArray> items;
        activateHr = CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&aam));
        if (SUCCEEDED(activateHr)) activateHr = SHCreateItemFromParsingName(file.c_str(), nullptr, IID_PPV_ARGS(&item));
        if (SUCCEEDED(activateHr)) activateHr = SHCreateShellItemArrayFromShellItem(item.Get(), IID_PPV_ARGS(&items));
        if (SUCCEEDED(activateHr)) activateHr = aam->ActivateForFile(aumid.c_str(), items.Get(), L"open", &pid);
    } else if (!progId.empty()) {
        // Open the file through a file-type class, as Explorer does on double-click once that class is the
        // default (an MSIX package's AppX... ProgID activates the packaged app through DelegateExecute).
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_CLASSNAME | SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        sei.lpClass = progId.c_str();
        sei.lpVerb = L"open";
        sei.lpFile = file.c_str();
        sei.nShow = SW_SHOWNORMAL;
        if (ShellExecuteExW(&sei)) {
            proc = sei.hProcess;
            if (proc) pid = GetProcessId(proc);
        } else {
            activateHr = HRESULT_FROM_WIN32(GetLastError());
        }
    } else {
        STARTUPINFOW si{sizeof(si)};
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_SHOWNORMAL;
        PROCESS_INFORMATION pi{};
        std::wstring line = cmd;
        if (CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            pid = pi.dwProcessId;
            proc = pi.hProcess;
            CloseHandle(pi.hThread);
        }
    }
    const LONGLONG tLaunched = Qpc();

    double windowMs = -1, visibleMs = -1;
    const LONGLONG deadline = t0 + LONGLONG(g_qpcFreq * timeout / 1000.0);
    LONGLONG nextAccept = t0 + LONGLONG(g_qpcFreq * 3.0);
    while (Qpc() < deadline) {
        // Setup runs only: confirm a first-run dialog with Enter, but only when the viewer has the focus.
        if (acceptDialogs > 0 && Qpc() > nextAccept) {
            const HWND fg = GetForegroundWindow();
            if (fg && fg != g_backdrop && (ProcessOfWindow(fg) == pid || ProcessNameIn(ProcessOfWindow(fg), kill))) {
                PressKey(VK_RETURN);
                --acceptDialogs;
            }
            nextAccept = Qpc() + LONGLONG(g_qpcFreq * 2.5);
        }
        const int r = dup.Next(50, t);
        if (r < 0) break;
        if (r == 0) continue;
        const auto s = dup.Analyse(color, windowMs < 0 ? &baseline : nullptr);
        if (windowMs < 0 && s.changed > 40) windowMs = Ms(t0, t);
        if (s.fullCells >= minCells) {
            visibleMs = Ms(t0, t);
            if (!snapOk.empty()) dup.SaveBmp(snapOk);
            break;
        }
    }
    if (!snap.empty() && visibleMs < 0) dup.SaveBmp(snap);

    // What the marker was first seen in may be a coarse picture (a preview, a thumbnail): every change of the screen round it
    // from there on, each with its mean difference (of 255) from the last one and its own detail (the mean step from one
    // pixel to the next, which a coarse picture has little of).
    struct Later { double ms; std::vector<uint32_t> px; double diff, detail; };
    std::vector<Later> later;
    UINT mx = 0, my = 0;
    if (visibleMs >= 0 && settle > 0 && dup.MarkerMiddle(*color, mx, my)) {
        later.push_back({visibleMs, dup.Around(mx, my), 0, 0});
        LONGLONG still = Qpc() + LONGLONG(g_qpcFreq * settle / 1000.0);
        while (Qpc() < still && Qpc() < deadline && later.size() < 60) {
            const int r = dup.Next(50, t);
            if (r < 0) break;
            if (r == 0) continue;
            std::vector<uint32_t> px = dup.Around(mx, my);
            if (px == later.back().px) continue;
            later.push_back({Ms(t0, t), std::move(px), 0, 0});
            still = Qpc() + LONGLONG(g_qpcFreq * settle / 1000.0);
        }
        const std::vector<uint32_t>& last = later.back().px;
        for (Later& l : later) {
            uint64_t sum = 0, steps = 0;
            auto apart = [](uint32_t a, uint32_t b) {
                int d = 0;
                for (int k = 0; k < 24; k += 8) d += std::abs(int((a >> k) & 255) - int((b >> k) & 255));
                return uint64_t(d);
            };
            for (size_t i = 0; i < last.size() && i < l.px.size(); ++i) sum += apart(l.px[i], last[i]);
            for (size_t i = 1; i < l.px.size(); ++i) steps += apart(l.px[i], l.px[i - 1]);
            const double n = double(std::max<size_t>(1, last.size()) * 3);
            l.diff = double(sum) / n;
            l.detail = double(steps) / n;
        }
    }

    std::vector<double> steps;
    bool viewerForeground = false;
    if (visibleMs >= 0 && nav > 0) {
        // Let the viewer settle (and prefetch, if it does) before each step, like a person reading.
        auto idle = [&](int ms) {
            const LONGLONG end = Qpc() + LONGLONG(g_qpcFreq * ms / 1000.0);
            while (Qpc() < end) dup.Next(20, t);
        };
        idle(dwell);
        HWND fg = GetForegroundWindow();
        if (fg == g_backdrop || !fg || (ProcessOfWindow(fg) != pid && !ProcessNameIn(ProcessOfWindow(fg), kill))) {
            if (HWND w = FindViewerWindow(pid, kill)) ForceForeground(w);
            idle(300);
            fg = GetForegroundWindow();
        }
        viewerForeground = fg && fg != g_backdrop && (ProcessOfWindow(fg) == pid || ProcessNameIn(ProcessOfWindow(fg), kill));
        // Keys go to whatever has the focus: never type into some other application.
        if (!viewerForeground) nav = 0;
        size_t start = 0;
        for (size_t i = 0; i < cycle.size(); ++i) if (cycle[i] == color) start = i;
        const WORD vk = KeyCode(key);
        for (int step = 1; step <= nav; ++step) {
            const Color* want = cycle[(start + size_t(step)) % cycle.size()];
            const HWND now = GetForegroundWindow();
            if (!now || now == g_backdrop || (ProcessOfWindow(now) != pid && !ProcessNameIn(ProcessOfWindow(now), kill))) break;
            const LONGLONG tk = Qpc();
            PressKey(vk);
            double ms = -1;
            const LONGLONG dl = tk + LONGLONG(g_qpcFreq * 10.0);
            while (Qpc() < dl) {
                const int r = dup.Next(50, t);
                if (r < 0) break;
                if (r == 0) continue;
                if (dup.Analyse(want, nullptr).fullCells >= minCells) { ms = Ms(tk, t); break; }
            }
            steps.push_back(ms);
            if (ms < 0) {
                if (!snap.empty()) dup.SaveBmp(snap);
                break;
            }
            if (step < nav) idle(dwell);
        }
    }

    if (proc) {
        if (!keep) { TerminateProcess(proc, 0); WaitForSingleObject(proc, 5000); }
        CloseHandle(proc);
    }
    if (!keep) KillByName(kill);
    PostThreadMessageW(g_backdropThread, WM_QUIT, 0, 0);
    ui.join();

    if (FAILED(activateHr)) printf("{\"activate_hr\":\"0x%08lX\",", static_cast<unsigned long>(activateHr)); else printf("{");
    printf("\"launch_ms\":%.1f,\"window_ms\":%.1f,\"visible_ms\":%.1f,\"pre_cells\":%d,\"backdrop_fg\":%s,\"viewer_fg\":%s,\"pid\":%lu,\"nav_ms\":[",
        Ms(t0, tLaunched), windowMs, visibleMs, preCells, backdropForeground ? "true" : "false", viewerForeground ? "true" : "false", pid);
    for (size_t i = 0; i < steps.size(); ++i) printf("%s%.1f", i ? "," : "", steps[i]);
    printf("]");
    if (settle > 0) {
        printf(",\"changes\":[");
        for (size_t i = 0; i < later.size(); ++i) printf("%s[%.1f,%.2f,%.2f]", i ? "," : "", later[i].ms, later[i].diff, later[i].detail);
        printf("]");
    }
    printf("}\n");
    return visibleMs >= 0 ? 0 : 3;
}
