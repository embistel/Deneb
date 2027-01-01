# Deneb: Installing

**English** | [한국어](install.ko.md) · [README](../README.md)

What the installer does, and how to install silently, use the portable zip, upgrade and uninstall.

## What it needs

- Windows 10 or 11, x64. A test build for Windows 11 on ARM64 is among the [releases](https://github.com/embistel/Deneb/releases) (marked arm64); it
  has not been tried on a real ARM64 PC yet.
- A processor with AVX2: Intel's 4th-generation Core (Haswell, 2013) and later, AMD's Excavator (2015) and Ryzen. Some Pentium, Celeron and
  Atom processors lack it; Deneb and its installer say so and stop.
- A graphics card or processor graphics with Direct3D 11. An NVIDIA card decodes some formats faster, but nothing needs one.

## The installer

Run `DenebSetup-<version>.exe` from [Releases](https://github.com/embistel/Deneb/releases).

- Per-user install into `%LOCALAPPDATA%\Programs\Deneb`; no administrator rights needed.
- "Install and associate image files" makes Deneb the default viewer for types no other program has claimed yet
  (`.jph`, `.j2c`, …) and adds it to "Open with" for the rest (`.jpg`, `.png`, …). Windows does not let programs take
  over a default another app already owns; for those, right-click a file → Open with → Choose another app → Deneb → Always,
  or in Windows' Default apps → Set defaults by app → Deneb → Manage, which lists every type Deneb opens. When camera RAW
  files (`.cr2`, `.nef`, `.arw`, `.dng`, …) open in another app, the installer offers to open Default apps at the end.
- To change later which types are Deneb's: Settings ... > *File types* has a tick for every type Deneb opens,
  in groups, with the app a double-click opens it in now. Apply links a ticked type as the installer does, and takes
  Deneb off an unticked one, giving back the default it had before; a later install or `--register` leaves it off.
  A type another app was chosen for, or that Windows asks about, only you can give to Deneb: the page's
  *Default apps* button opens Deneb's page in Windows' Default apps.
- `.gz`: you can choose to have double-clicking a `.gz` open Deneb when no other program owns `.gz` (for `*.bmp.gz`
  frames). Either way, every `.gz` gets an "Open with Deneb" context-menu entry; a `.gz` that is not an image shows an error.
- Explorer thumbnails are installed in both modes. Where another program (or Windows) already has a thumbnail handler for a type, it is kept unless Deneb is the default app for that type; a default set later takes effect the next time Deneb runs. JPEG, PNG and JPEG XR are the exception: Deneb's handler passes each file to Windows' own and makes the thumbnail only when Windows cannot, or when the file is HDR (a PQ / HLG PNG, a float JPEG XR), which Windows shows as its raw signal.
- AI upscaling is optional and left out unless you tick *Also install AI upscaling* (about 15 MB more): zoomed in from 150 %
  up, a small neural network draws what is on screen finer (`U`, or `G` step by step), and *Save resized as* and *Save to* can
  enlarge files with it from 200 % up. It takes a fast graphics card. Left
  out, Deneb installs nothing of it and its menus, keys and settings do not show it. To add it or to take it away, run
  the installer again. The Microsoft Store version comes without it.

## SmartScreen and Defender

- The executables are not code-signed; if SmartScreen warns, choose "More info → Run anyway". Windows knows an unsigned
  program only by its file, so each new version starts without a reputation, and Defender or Smart App Control may stop
  one that is just out. Check that the file's SHA-256 (`Get-FileHash DenebSetup-<version>.exe`) is the one shown on the
  release page, and please [open an issue](https://github.com/embistel/Deneb/issues) with the name of the detection.

## Silent install

- Silent install: `DenebSetup-<version>.exe /S` (`/noassoc`: no associations, `/nogz`: leave `.gz` alone, `/upscale`: with AI
  upscaling; `/assoc`, `/gz` and `/noupscale` are their opposites). Without these, the first install associates and leaves
  AI upscaling out, and a later one keeps what is there now, with the desktop shortcut.

## Portable

Portable use: put `Deneb.exe` and the DLLs in one folder; `Deneb.exe --register` / `--unregister` (associations),
`--register-thumbnails` / `--unregister-thumbnails` (Explorer thumbnails). Run the two that undo it before you delete the
folder. The portable zip comes without AI upscaling.

## Upgrading and uninstalling

- An upgrade ends Explorer's thumbnail host if it still holds the previous `DenebThumb.dll` (it keeps a DLL it loaded
  for as long as it runs), so new thumbnails come from the new version; Explorer starts another host by itself.
- Uninstall: Settings → Apps → Deneb image viewer, or `Uninstall.exe` in the install folder (`%LOCALAPPDATA%\Programs\Deneb`). It is a small program that only removes Deneb; up to 1.3.1 a full copy named `DenebSetup.exe` stayed there instead, and installing 1.4.0 or later removes it.
