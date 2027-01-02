// Deneb - fast GPU image viewer for Luciora.
//   Deneb.exe <image>          open an image (double-click target)
//   Deneb.exe --register [--gz] per-user file associations (HKCU); --gz: also .gz double-click if unowned
//   Deneb.exe --unregister     remove them         (--quiet: no message box)
//   Deneb.exe --register-thumbnails / --unregister-thumbnails   Explorer thumbnails (DenebThumb.dll)
//   Deneb.exe --explorer-badge on|off   Explorer's EXIF / point-tag badge (icon overlays: HKLM, asks for admin rights)
//   --log                      write timings to %TEMP%\deneb.log (also DENEB_LOG=1)
//   --vram-budget <MB>         video memory one image may keep for this run (Deneb.ini vram-budget, default 128)
//   --list-keys                every deneb_keys.ini item and its default keys to standard output (deneb_config.exe)
// The Microsoft Store (MSIX) build declares its file types and thumbnails in AppxManifest.xml instead, so the
// register commands only explain that there (IsPackaged, util.h).
#include "app.h"
#include "codec/bandmath.h"
#include "shell.h"
#include "thumb/thumbreg.h"
#include "util.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using namespace deneb;

// Minimal CommandLineToArgvW (quotes + backslash rules) so shell32.dll is not loaded at start-up.
static std::vector<std::wstring> SplitCommandLine(const wchar_t* cl)
{
    constexpr wchar_t kBackslash = 0x5C, kQuote = 0x22, kTab = 0x09;
    std::vector<std::wstring> args;
    const wchar_t* p = cl;
    while (*p) {
        while (*p == L' ' || *p == kTab) ++p;
        if (!*p) break;
        std::wstring a;
        bool quoted = false;
        while (*p && (quoted || (*p != L' ' && *p != kTab))) {
            if (*p == kBackslash) {
                size_t n = 0;
                while (*p == kBackslash) { ++n; ++p; }
                if (*p == kQuote) {
                    a.append(n / 2, kBackslash);
                    if (n % 2) { a += kQuote; ++p; }
                } else {
                    a.append(n, kBackslash);
                }
            } else if (*p == kQuote) {
                if (quoted && p[1] == kQuote) { a += kQuote; p += 2; continue; }
                quoted = !quoted;
                ++p;
            } else {
                a += *p++;
            }
        }
        args.push_back(std::move(a));
    }
    return args;
}

static bool IsRegisterCommand(const std::wstring& a)
{
    return a == L"--register" || a == L"--unregister" || a == L"--register-thumbnails" || a == L"--unregister-thumbnails";
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    const std::vector<std::wstring> argv = SplitCommandLine(GetCommandLineW());
    const int argc = int(argv.size());
    std::wstring path;
    bool log = false;
    ShotOptions shot;
    const char* env = std::getenv("DENEB_LOG");
    if (env && *env && *env != '0') log = true;
    bool quiet = false, gz = false;
    for (const auto& a : argv) {
        quiet |= a == L"--quiet";
        gz |= a == L"--gz";
    }
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--list-keys") return App::ListKeys();
        if (IsRegisterCommand(a) && IsPackaged()) {
            if (!quiet)
                MessageBoxW(nullptr,
                    L"This copy of Deneb is a Microsoft Store package: Windows sets up its file types and "
                    L"Explorer thumbnails, so there is nothing to register.\n\n"
                    L"To make Deneb the default viewer: Settings > Apps > Default apps > Deneb, or right-click an image > "
                    L"Open with > Choose another app > Deneb > Always.",
                    L"Deneb", MB_ICONINFORMATION);
            return 0;
        }
        if (a == L"--register" || a == L"--unregister") {
            std::wstring report;
            bool ok = a == L"--register" ? RegisterShell(report, gz) : UnregisterShell(report);
            if (!quiet) MessageBoxW(nullptr, report.c_str(), L"Deneb", ok ? MB_ICONINFORMATION : MB_ICONWARNING);
            return ok ? 0 : 1;
        }
        if (a == L"--explorer-badge") {
            const bool on = !(i + 1 < argc && argv[i + 1] == L"off");
            bool elevated = false;
            for (const auto& b : argv) elevated |= b == L"--elevated";
            if (IsPackaged()) {
                if (!quiet) MessageBoxW(nullptr, L"The Explorer badge needs the installed version of Deneb (DenebSetup), not the Microsoft Store package.", L"Deneb", MB_ICONINFORMATION);
                return 1;
            }
            wchar_t buf[MAX_PATH * 4];
            const std::wstring exe(buf, GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf))));
            long s = SetExplorerBadge(on, DirectoryOf(exe) + L"\\DenebThumb.dll");
            if (s == ERROR_ACCESS_DENIED && !elevated) {
                // Again as administrator: Windows asks the user (UAC).
                const std::wstring params = std::wstring(L"--explorer-badge ") + (on ? L"on" : L"off") + L" --elevated --quiet";
                SHELLEXECUTEINFOW se{sizeof(se)};
                se.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
                se.lpVerb = L"runas";
                se.lpFile = exe.c_str();
                se.lpParameters = params.c_str();
                se.nShow = SW_HIDE;
                if (ShellExecuteExW(&se) && se.hProcess) {
                    WaitForSingleObject(se.hProcess, INFINITE);
                    DWORD code = 1;
                    GetExitCodeProcess(se.hProcess, &code);
                    CloseHandle(se.hProcess);
                    s = code == 0 ? ERROR_SUCCESS : long(code);
                } else {
                    s = long(GetLastError());  // ERROR_CANCELLED: the user said no
                }
            }
            if (elevated) return int(s);
            if (!quiet) {
                std::wstring msg;
                if (s == ERROR_SUCCESS && on)
                    msg = L"The Explorer badge is on: the info sign on images with EXIF, with a + when they have point tags.\n\n"
                          L"Explorer shows it once it restarts (sign out and in, or restart Windows).";
                else if (s == ERROR_SUCCESS)
                    msg = L"The Explorer badge is off (Explorer drops it once it restarts).";
                else if (s == ERROR_CANCELLED)
                    msg = L"Nothing changed: the Explorer badge needs administrator rights.";
                else
                    msg = L"The Explorer badge could not be changed (error " + std::to_wstring(s) + L").";
                MessageBoxW(nullptr, msg.c_str(), L"Deneb", s == ERROR_SUCCESS ? MB_ICONINFORMATION : MB_ICONWARNING);
            }
            return s == ERROR_SUCCESS ? 0 : 1;
        }
        if (a == L"--register-thumbnails" || a == L"--unregister-thumbnails") {
            std::wstring report = L"Explorer thumbnails removed.";
            bool ok = true;
            if (a == L"--register-thumbnails") {
                wchar_t buf[MAX_PATH * 4];
                std::wstring exe(buf, GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf))));
                ok = RegisterThumbnailProvider(DirectoryOf(exe) + L"\\DenebThumb.dll", report);
            } else {
                UnregisterThumbnailProvider();
            }
            if (!quiet) MessageBoxW(nullptr, report.c_str(), L"Deneb", ok ? MB_ICONINFORMATION : MB_ICONWARNING);
            return ok ? 0 : 1;
        }
        if (a == L"--quiet" || a == L"--gz") continue;
        if (a == L"--log") { log = true; continue; }
        auto next = [&]() -> std::wstring { return i + 1 < argc ? argv[++i] : std::wstring(); };
        if (a == L"--shot") { shot.out = next(); continue; }
        if (a == L"--size") { std::wstring v = next(); swscanf(v.c_str(), L"%dx%d", &shot.width, &shot.height); continue; }
        if (a == L"--zoom") { shot.zoom = _wtof(next().c_str()); continue; }
        if (a == L"--at") { std::wstring v = next(); swscanf(v.c_str(), L"%lf,%lf", &shot.cx, &shot.cy); continue; }
        if (a == L"--channel") { shot.channel = uint32_t(_wtoi(next().c_str())); continue; }
        // --stretch full|minmax|stf: the display stretch (App::Stretching). Until 1.7.2 it was --levels
        // full|auto|stretch, and --auto-levels min..max: those still do.
        if (a == L"--stretch" || a == L"--levels") {
            const std::wstring m = next();
            shot.stretch = m == L"full" ? 0 : m == L"minmax" || m == L"auto" ? 1 : m == L"stf" || m == L"stretch" ? 2 : -1;
            continue;
        }
        if (a == L"--auto-levels") { shot.stretch = 1; continue; }
        if (a == L"--bayer") {
            const std::wstring m = next();
            static const wchar_t* const kNames[] = {L"file", L"rggb", L"grbg", L"gbrg", L"bggr"};
            shot.bayer = !_wcsicmp(m.c_str(), L"off") ? -1 : -2;
            for (int i = 0; i < 5; ++i)
                if (!_wcsicmp(m.c_str(), kNames[i])) shot.bayer = i;
            continue;
        }
        if (a == L"--info") { shot.info = true; continue; }
        if (a == L"--bands") {
            std::string e;
            ParseBandPick(WideToUtf8(next()), shot.bands, e);
            continue;
        }
        if (a == L"--debug-info") { shot.info = shot.debugInfo = true; continue; }  // the panel with its debug section
        if (a == L"--help-overlay") {  // [1..3]: the page of the quick help
            const bool page = i + 1 < argc && argv[i + 1].size() == 1 && argv[i + 1][0] >= L'1' && argv[i + 1][0] <= L'3';
            shot.help = page ? _wtoi(next().c_str()) : 1;
            continue;
        }
        if (a == L"--copy") { shot.copy = true; continue; }
        if (a == L"--copy-view") { shot.view = true; continue; }  // the picture Ctrl+Shift+C copies, in place of the window
        if (a == L"--gdi") { shot.gdi = true; continue; }
        if (a == L"--filter") { shot.filter = next(); continue; }
        if (a == L"--background") { shot.background = next(); continue; }
        if (a == L"--grid") { shot.grid = next(); continue; }
        if (a == L"--zoom-in") { shot.zoomIn = next(); continue; }
        if (a == L"--upscale") { shot.upscale = true; continue; }
        if (a == L"--status-panel") { shot.statusPanel = next(); continue; }
        if (a == L"--status-style") { shot.statusStyle = next(); continue; }
        if (a == L"--adjust-style") { shot.adjustStyle = next(); continue; }
        if (a == L"--navigator") { shot.navigator = next(); continue; }
        if (a == L"--fit-width") { shot.fitWidth = true; continue; }
        if (a == L"--continuous") { shot.continuous = next(); continue; }
        if (a == L"--title-bar") { shot.titleBar = next(); continue; }
        if (a == L"--fit-upscale") { shot.fitUpscale = next(); continue; }
        if (a == L"--pointer-value") { shot.pointerValue = next(); continue; }
        if (a == L"--gpu-codec") { shot.gpuCodec = next(); continue; }
        if (a == L"--igpu") { shot.igpu = next(); continue; }
        if (a == L"--raw-develop") { shot.rawDevelop = next(); continue; }
        if (a == L"--lens") { shot.lens = next(); continue; }
        if (a == L"--camera-color") { shot.cameraColor = next(); continue; }
        if (a == L"--fits-auto-color") { shot.fitsAutoColor = next(); continue; }
        if (a == L"--vram-budget") { shot.vramBudgetMB = uint32_t(_wtoi(next().c_str())); continue; }
        if (a == L"--hdr-display") {
            const std::wstring v = next();
            shot.managedDisplay = v == L"acm" || (swscanf(v.c_str(), L"%f,%f", &shot.hdrPeak, &shot.hdrWhite) > 0 && shot.hdrPeak > 0);
            continue;
        }
        if (a == L"--roi") { std::wstring v = next(); swscanf(v.c_str(), L"%d,%d,%d,%d", &shot.roi[0], &shot.roi[1], &shot.roi[2], &shot.roi[3]); continue; }
        if (a == L"--crop") { std::wstring v = next(); swscanf(v.c_str(), L"%d,%d,%d,%d", &shot.crop[0], &shot.crop[1], &shot.crop[2], &shot.crop[3]); continue; }
        // The adjustment (of the --roi selection when there is one): --adjust B,C (B,C,S,T: saturation and temperature
        // as earlier versions had them), --tone-levels BP,SH,R,MC,WP,HL (the levels strip: BP, WP in 1/10000, R in 1/1000,
        // the rest -100..100), --rgb R,G,B, --hue HUE,SAT, --color S,T (saturation, temperature); --light HI,SH and
        // --exposure EX,GA, the H and X squares of 1.7, are made levels.
        if (a == L"--adjust" || a == L"--light" || a == L"--rgb" || a == L"--hue" || a == L"--color" || a == L"--exposure" ||
            a == L"--tone-levels") {
            const std::wstring v = next();
            int x[6] = {};
            const int n = swscanf(v.c_str(), L"%d,%d,%d,%d,%d,%d", &x[0], &x[1], &x[2], &x[3], &x[4], &x[5]);
            Adjust& j = shot.adjust;
            if (a == L"--adjust" && n >= 2) {
                j.brightness = x[0]; j.contrast = x[1];
                if (n >= 4) { j.saturation = x[2]; SetTemperature(j, x[3]); }
            } else if (a == L"--tone-levels" && n == 6) {
                j.white = std::clamp(x[4], kLevelsGap, kLevelsMaxWhite);
                j.black = std::clamp(x[0], 0, j.white - kLevelsGap);
                j.shadow = x[1]; j.mid = std::clamp(x[2], kMidMin, kMidMax); j.midContrast = x[3]; j.highlight = x[5];
            } else if (a == L"--exposure" && n == 2) {
                LevelsFromExposure(j, x[0], x[1]);
            } else if (a == L"--light" && n == 2) {
                LevelsFromLight(j, x[0], x[1]);
            } else if (a == L"--rgb" && n == 3) {
                j.red = x[0]; j.green = x[1]; j.blue = x[2];
            } else if (a == L"--hue" && n == 2) {
                j.hue = x[0]; j.saturation = x[1];
            } else if (a == L"--color" && n == 2) {
                j.saturation = x[0]; SetTemperature(j, x[1]);
            } else {
                continue;
            }
            shot.hasAdjust = true;
            continue;
        }
        if (a == L"--roi-adjust") { shot.roiAdjusts.push_back(next()); continue; }
        if (a == L"--roi-curve") { shot.roiCurves.push_back(next()); continue; }
        if (a == L"--save-as") { shot.saveAs = next(); continue; }
        if (a == L"--save-shot-at") { shot.saveShotAt = _wtof(next().c_str()); continue; }
        if (a == L"--resize") { shot.resize = next(); continue; }
        if (a == L"--resize-fit") { shot.resizeFit = next(); continue; }
        if (a == L"--resize-with") { shot.resizeWith = next(); continue; }
        if (a == L"--save-xmp") { shot.saveXmp = true; continue; }
        if (a == L"--save-tag") { shot.saveTag = true; continue; }
        if (a == L"--quality") { shot.quality = uint32_t(_wtoi(next().c_str())); continue; }
        if (a == L"--page") { shot.page = uint32_t(_wtoi(next().c_str())); continue; }
        if (a == L"--page-row") { shot.pageRow = true; continue; }
        if (a == L"--orient") { shot.orient = _wtoi(next().c_str()); continue; }
        if (a == L"--colormap") {
            const std::wstring m = next();
            shot.colorMap = m == L"viridis" ? 1 : m == L"inferno" ? 2 : m == L"helix" ? 3 : m == L"terrain" ? 4 : m == L"gray" ? 0 : _wtoi(m.c_str());
            continue;
        }
        if (a == L"--relief") { shot.relief = std::max(0.0f, float(_wtof(next().c_str()))); continue; }  // (auto: 0)
        if (a == L"--color-bar") { shot.colorBar = true; continue; }
        if (a == L"--colormap-shape") { shot.mapShape = float(_wtof(next().c_str())); continue; }
        if (a == L"--preset") { shot.preset = next(); continue; }
        if (a == L"--curve") { shot.curves[0] = next(); continue; }
        if (a == L"--curve-r") { shot.curves[1] = next(); continue; }
        if (a == L"--curve-g") { shot.curves[2] = next(); continue; }
        if (a == L"--curve-b") { shot.curves[3] = next(); continue; }
        if (a == L"--curve-k") { shot.curves[4] = next(); continue; }  // a CMYK picture's K
        if (a == L"--tool") { shot.tool = next(); continue; }
        if (a == L"--curve-mask") { shot.curveMask = next(); continue; }
        if (a == L"--panel-hover") { shot.panelHover = next(); continue; }
        if (a == L"--tool-hover") { shot.toolHover = next(); continue; }
        if (a == L"--tool-bar") { shot.noToolBar = next() == L"off"; continue; }
        if (a == L"--tool-bar-edge" || a == L"--file-slider" || a == L"--frame-slider") {
            const std::wstring e = next();
            const int at = a == L"--tool-bar-edge" ? 0 : a == L"--file-slider" ? 1 : 2;
            shot.edges[at] = e == L"left" ? 0 : e == L"right" ? 1 : e == L"top" ? 2 : e == L"bottom" ? 3 : -1;
            continue;
        }
        if (a == L"--point-tags") { shot.noTags = next() == L"off"; continue; }
        if (a == L"--profile") { std::wstring v = next(); swscanf(v.c_str(), L"%d,%d", &shot.profile[0], &shot.profile[1]); continue; }
        if (a == L"--mouse") { std::wstring v = next(); swscanf(v.c_str(), L"%d,%d", &shot.mouse[0], &shot.mouse[1]); continue; }
        if (a == L"--curve-overlay") { shot.tool = L"c"; continue; }  // as earlier versions named it
        if (a == L"--auto-color") { shot.autoColor = true; continue; }
        if (a == L"--display-profile") { shot.displayProfile = next(); continue; }
        if (a == L"--color-management") { shot.colorManagement = next(); continue; }
        if (a == L"--display-colors") { shot.displayColors = next(); continue; }
        if (a == L"--out-of-gamut") { shot.outOfGamut = next(); continue; }
        if (a == L"--clip-high") { shot.clipHighOn = true; shot.clipHigh = _wtof(next().c_str()); continue; }
        if (a == L"--clip-low") { shot.clipLowOn = true; shot.clipLow = _wtof(next().c_str()); continue; }
        if (a == L"--no-activate") { shot.noActivate = true; continue; }
        if (a == L"--adjust-overlay") {  // as earlier versions named --tool b ("roi" after it: the panel speaks of --roi anyway)
            shot.tool = L"b";
            if (i + 1 < argc && argv[i + 1] == L"roi") ++i;
            continue;
        }
        if (!a.empty() && a[0] != L'-' && path.empty()) path = a;
    }
    EnableLog(log);
    if (!path.empty()) {
        wchar_t full[MAX_PATH * 4];
        DWORD n = GetFullPathNameW(path.c_str(), DWORD(std::size(full)), full, nullptr);
        if (n && n < std::size(full)) path.assign(full, n);
    }
    // Explorer thumbnails for file types the user made Deneb the default for after installing (the installer
    // registers only the types free at that time). Well after start-up, off the UI thread.
    if (shot.out.empty()) {
        std::thread([] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
            Sleep(3000);
            if (IsPackaged()) return;  // its manifest has them
            if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
                RefreshThumbnailProvider();
                CoUninitialize();
            }
        }).detach();
    }
    static App app;  // static: the process terminates without running destructors
    if (!shot.out.empty()) {
        wchar_t full[MAX_PATH * 4];
        DWORD n = GetFullPathNameW(shot.out.c_str(), DWORD(std::size(full)), full, nullptr);
        if (n && n < std::size(full)) shot.out.assign(full, n);
    }
    return app.Run(path, shot);
}
