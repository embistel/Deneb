# Microsoft Store package (MSIX)

`build.cmd msix` builds `build\release\Deneb-<version>-x64.msix` next to the installer and portable zip
(`build.cmd arm64 msix`: `build\release-arm64\Deneb-<version>-arm64.msix`).
The package is unsigned: the Microsoft Store signs MSIX submissions itself, so no code-signing certificate is needed.

| File | What it is |
|---|---|
| `AppxManifest.xml.in` | Manifest template. `cmake/msix.cmake` fills in the identity, the version and the file types. |
| `Assets/*.png` | Logos at several scales and target sizes. Regenerate with `python tools/make_msix_assets.py`, which derives them from the icon master `res/Deneb_256.png` (the image `res/deneb.ico` is built from by `tools/make_icon.py`). |
| `../../cmake/msix.cmake` | Lays out `build\release\msix\`, builds `resources.pri` (makepri) and packs the `.msix` (makeappx). |

AI upscaling (`DenebUpscale.dll`), an option of the installer, is not in the package: the Store offers no such choice, and
Deneb shows nothing of it where the DLL is missing.

The file types come from the source, so they cannot drift from the viewer:

- `kExtensions` in `src/codec/extensions.h` sets the types Deneb opens.
- `src/thumb/thumbreg.cpp` sets which of those get the Explorer thumbnail handler (`DenebThumb.dll`, declared as a COM surrogate server).
- `.gz` is declared on its own, with a thumbnail handler.

## Package identity

The manifest's identity must match Partner Center's *Product identity* page for the reserved name, or the upload is refused. The name **Deneb** is reserved (Store ID `9NQHWDGNBTGL`, <https://apps.microsoft.com/detail/9NQHWDGNBTGL>), and `CMakeLists.txt` carries its values as the defaults:

| CMake cache variable | Value | Partner Center field |
|---|---|---|
| `DENEB_MSIX_NAME` | `Luciora.Deneb` | Package/Identity/Name |
| `DENEB_MSIX_PUBLISHER` | `CN=218A62DC-082E-4329-97EE-29DC9F313E00` | Package/Identity/Publisher |
| `DENEB_MSIX_PUBLISHER_NAME` | `Luciora` | Package/Properties/PublisherDisplayName |

The package family name follows from these: `Luciora.Deneb_5qaxatkbgnvby`. Its last part is computed from the Publisher value: the first 8 bytes of SHA-256 over the UTF-16LE string, in Crockford base32. That makes it a check on a Publisher value copied by hand.

A build folder configured before these defaults keeps its old cache values. Set them there once, from a Developer PowerShell for VS 2022 in the repo root:

```powershell
cmake -B build\release -DDENEB_MSIX_NAME=Luciora.Deneb "-DDENEB_MSIX_PUBLISHER=CN=218A62DC-082E-4329-97EE-29DC9F313E00" -DDENEB_MSIX_PUBLISHER_NAME=Luciora
```

Then run `build.cmd msix`. The package version is the project version plus `.0`, because the Store requires the fourth part to be 0.

## How the Store version differs

- **Windows 11 only:** see [Launch overhead](#launch-overhead). Windows 10 has the installer and the portable version.
- **Settings:** in `%APPDATA%\Deneb`, the same files the installed version uses.
- **Default app:** a packaged app cannot make itself the default viewer. Windows lists Deneb under *Open with* and *Default apps*, and the user chooses it there. The installer's rule of taking unowned types, and taking `.gz` only on request, does not apply.
- **Register commands:** `--register`, `--unregister`, `--register-thumbnails` and `--unregister-thumbnails` only show a note in the packaged app. `deneb_config.exe`'s *File types* page shows the state and leads to Windows' *Default apps*. The packaged app writes nothing to the registry.
- **Log file:** `--log` writes `%TEMP%\deneb.log`, as elsewhere.

## Testing locally (changes system settings: do it deliberately)

Each option changes a system setting, so choose one on purpose:

- **Unpacked:** turn on Developer Mode (*Settings > Update & Security > For developers*), then register the layout without signing:
  ```powershell
  Add-AppxPackage -Register build\release\msix\AppxManifest.xml
  ```
- **Signed `.msix`:**
  - Sign it with a self-signed certificate whose subject equals `DENEB_MSIX_PUBLISHER`.
  - Trust that certificate in *Local Machine > Trusted People*.
  - Install with `Add-AppxPackage`.

**Clean thumbnail test:** the per-user installer registers the same thumbnail CLSID.
- Before testing, run `Deneb.exe --unregister-thumbnails` from the installed copy.
- Afterwards, run `--register-thumbnails` to restore it.

Remove the test package afterwards:

```powershell
Get-AppxPackage Luciora.Deneb | Remove-AppxPackage
```

**Things to check:**
- Double-click and *Open with* for each file type.
- Thumbnails: `IShellItemImageFactory::GetImage` with `SIIGBF_THUMBNAILONLY` on fresh file copies, then check which process loaded `DenebThumb.dll`.
  - **Tested 2026-12-03 with the installed copy's registration removed.**
  - **Working:** `.jph` (8 samples), `.exr`, `.qoi` and `.gz`.
    - The package's `DenebThumb.dll` serves them, in its own `dllhost.exe` surrogate.
    - No `Registry.dat` is needed.
    - It works even when another app is the user's default (UserChoice) for the type.
  - **`.jxl`: Windows never called Deneb's handler.** Microsoft Photos also declares `.jxl` as a package, and with two packages declaring the type, Deneb's handler was not chosen.
  - **`.tga`: fixed.** It used to fail: the handler only gets a stream, and TGA has no signature. The handler now takes the file name from `IStream::Stat` as an extension hint. Verified through both the package surrogate and the per-user thumbnail host.
- Taskbar and Start icons.
- Launch time: `deneb-viewbench --progid <AppX ProgID> --file <image>`.
  - This opens the file through the package's file-type class, as an Explorer double-click does.
  - To find the ProgID, look in `HKCU\Software\Classes\.jpg\OpenWithProgids` for the `AppX...` entry whose `Application\AppUserModelID` starts with the package family name.
  - `--aumid` (`IApplicationActivationManager::ActivateForFile`) fails with 0x80270254 for full-trust packaged apps.
  - Appx cmdlets need Windows PowerShell (`powershell.exe`); they do not load in PowerShell 7 on Windows 10.

## Launch overhead

**Measured 2026-12-31:** Windows 11 (26300), test packages registered in Developer Mode, 2 MP JPEG. Each launch went through `ShellExecuteEx` with the file-type class, as Explorer does (`deneb-viewbench --progid`), and was timed until Deneb's window appeared (median of 9 to 12, the variants in turn).

| Launch path | Window appears | Needs `unvirtualizedResources` |
|---|---|---|
| Unpackaged copy, through a file-type class too | 174 ms | - |
| MSIX, `win32App` (**what the build makes**) | 236-242 ms | no |
| MSIX, packaged classic app, default | 262-268 ms | no |
| ... file system write virtualization disabled | 236 ms | yes |
| ... registry write virtualization disabled | 261 ms | yes |
| ... both disabled | 229-240 ms | yes |
| ... only `%APPDATA%\Deneb` excluded | 268 ms | yes |

**Windows 10 22H2 (19045), 2026-12-03, median of 5:** installed copy 153-161 ms, packaged classic app 450 ms, with both kinds of write virtualization disabled 255 ms.

**What the numbers show:**
- The packaged process runs as fast as the installed one once it starts. The extra time is all package activation, spent before `Deneb.exe` runs.
- **`uap10:RuntimeBehavior="win32App"`** has no container and no write virtualization, so it is as fast as the capability would make it, without the capability.
  - It needs Windows 11 (`MinVersion` 10.0.22000.0). Windows 10 19045 refuses it: `win32App` must omit `EntryPoint`, but that version's manifest validator requires `EntryPoint` whenever `Executable` is set.
  - Windows gives the package's identity to `Deneb.exe` only, not to what it starts by its path (`deneb_config.exe`). `IsPackaged` (`src/util.h`) therefore also looks for `AppxManifest.xml` beside the program.
- **`unvirtualizedResources` was refused** by the Store on 2026-12-25 (policy 10.6.3) for the packaged classic app with write virtualization disabled. Microsoft documents it for certain PC games and packages with external location only.
- **A packaged classic app would also need a fix:** without an earlier `%APPDATA%\Deneb`, its settings go to a private folder, and there saving a colour preset fails (`MoveFileEx`, error 17).
- **Store installs** may add a licence check at launch. A Developer Mode registration does not have one.

## Before submitting

1. **Certification check:** run the Windows App Certification Kit (`appcertui.exe` in the Windows SDK) on the installed package.
2. **Upload:** upload the `.msix` in Partner Center.
3. **Restricted capabilities:** each needs a reason in Partner Center (*Submission options*), at most 500 characters; what is longer is cut off there and goes into *Notes for certification*.
   - **`runFullTrust`**, for example: *"Deneb is a Win32 desktop image viewer (Direct3D 11). It runs as a full-trust desktop app and provides an Explorer thumbnail handler for image formats Windows cannot preview."*
   - Removing the package leaves `%APPDATA%\Deneb` (settings, shortcuts, colour presets) in place, as the uninstaller of the unpackaged version does too.
4. **Store listing:**
   - Screenshots: `docs/images` has them.
   - Description.
   - Privacy policy: Deneb collects and sends no data. A short statement on the GitHub page is enough if one is asked for.
   - Age rating questionnaire.
