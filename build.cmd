@echo off
rem Deneb build: Visual Studio 2022 (MSVC + bundled CMake/Ninja) + vcpkg.
rem   build.cmd            configure (first time) and build Release into build\release
rem   build.cmd clean      wipe build\release first
rem   build.cmd msix       also build the Microsoft Store package (build\release\Deneb-<version>-x64.msix)
rem VCPKG_ROOT must point at a vcpkg clone (defaults to D:\Dev\vcpkg when present).
rem Note: vcvars64.bat overwrites VCPKG_ROOT with Visual Studio's bundled vcpkg, so the choice is saved first.
setlocal
set "ROOT=%~dp0"
rem The console in UTF-8 while this runs, its code page put back after. Ninja learns which headers a source
rem includes from cl's /showIncludes lines, matched by a prefix CMake writes into the build folder. A localised
rem Visual Studio translates that prefix; cl writes it in the code page of the console that builds, CMake in the
rem code page of the console that configured. When the two differ (PowerShell is UTF-8, a Korean cmd window 949),
rem nothing matches and header edits rebuild nothing, so stale objects with an old layout of a class get linked.
for /f "tokens=2 delims=:" %%c in ('chcp') do set "DENEB_CP=%%c"
chcp 65001 >nul
call :build %*
set "DENEB_RC=%ERRORLEVEL%"
if defined DENEB_CP chcp %DENEB_CP:.=% >nul
exit /b %DENEB_RC%

:build
set "DENEB_VCPKG=%VCPKG_ROOT%"
if "%DENEB_VCPKG%"=="" if exist "D:\Dev\vcpkg\vcpkg.exe" set "DENEB_VCPKG=D:\Dev\vcpkg"
if "%DENEB_VCPKG%"=="" (echo VCPKG_ROOT is not set & exit /b 1)

for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if "%VSDIR%"=="" (echo Visual Studio with C++ tools not found & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "VCPKG_ROOT=%DENEB_VCPKG%"

if /i "%1"=="clean" rmdir /s /q "%ROOT%build\release" 2>nul
rem A build folder configured before this ran in UTF-8: written again in UTF-8, and ninja's header lists (empty
rem where the prefix did not match) dropped, so every source is compiled once more and its headers recorded.
if exist "%ROOT%build\release\build.ninja" if not exist "%ROOT%build\release\deneb-utf8-deps" (
    echo Build folder configured in another code page: configuring it again
    del /q "%ROOT%build\release\.ninja_deps" 2>nul
    cmake -S "%ROOT%." -B "%ROOT%build\release" || exit /b 1
)
if not exist "%ROOT%build\release\build.ninja" (
    cmake -S "%ROOT%." -B "%ROOT%build\release" -G Ninja -DCMAKE_BUILD_TYPE=Release ^
        -DCMAKE_TOOLCHAIN_FILE="%DENEB_VCPKG%\scripts\buildsystems\vcpkg.cmake" || exit /b 1
)
echo The build folder is configured and built in UTF-8 (build.cmd).> "%ROOT%build\release\deneb-utf8-deps"
cmake --build "%ROOT%build\release" || exit /b 1
if /i "%1"=="msix" cmake --build "%ROOT%build\release" --target msix || exit /b 1
echo.
echo Built: %ROOT%build\release\Deneb.exe
exit /b 0
