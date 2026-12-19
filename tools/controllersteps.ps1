# Drives a Deneb window with made-up game controller reports and keys, on a folder of its own, for the actions that
# step and the zooms that go smoothly: a 3D mouse's tilt through the images (once for a light push, on while held, no
# image changed by a pan's cross-talk), a joystick's right stick, a twist through an animation's frames and a TIFF's
# pages, a zoom key held (a step, then a smooth zoom held at 100% a moment) and the cap's zoom past 100%. It prints
# what --log said at each step and the controller keys Deneb.ini ends with. The folder (twelve PNGs, an animated GIF,
# a five-page TIFF) is made in OutDir\set with Python's Pillow; Deneb runs on a Deneb.ini of its own in OutDir\appdata.
#   powershell tools/controllersteps.ps1 -OutDir <folder> [-Exe build\release\Deneb.exe]
param([string]$OutDir, [string]$Exe = (Join-Path $PSScriptRoot "..\build\release\Deneb.exe"))
$Folder = Join-Path $OutDir "set"
New-Item -ItemType Directory -Force $Folder | Out-Null
@"
import sys, colorsys
from PIL import Image, ImageDraw
out = sys.argv[1]
def frame(i, n, label):
    r, g, b = colorsys.hsv_to_rgb(i / n, 0.6, 0.9)
    im = Image.new("RGB", (640, 480), (int(r * 255), int(g * 255), int(b * 255)))
    d = ImageDraw.Draw(im)
    d.rectangle([20 + i * 40, 200, 60 + i * 40, 280], fill=(0, 0, 0))
    d.text((30, 30), label, fill=(0, 0, 0))
    return im
for i in range(12):
    frame(i, 12, f"image {i + 1}").save(f"{out}/a{i + 1:02d}.png")
frames = [frame(i, 10, f"frame {i + 1}").convert("P", palette=Image.ADAPTIVE) for i in range(10)]
frames[0].save(f"{out}/anim.gif", save_all=True, append_images=frames[1:], duration=100, loop=0)
pages = [frame(i, 5, f"page {i + 1}") for i in range(5)]
pages[0].save(f"{out}/pages.tif", save_all=True, append_images=pages[1:], compression="tiff_lzw")
"@ | python - $Folder
if (!(Test-Path (Join-Path $Folder "pages.tif"))) { Write-Error "the test folder was not made (Python with Pillow?)"; exit 1 }
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class ST {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [StructLayout(LayoutKind.Sequential)] public struct COPYDATA { public IntPtr id; public int size; public IntPtr data; }
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr w, ref COPYDATA cd);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] public static extern bool WritePrivateProfileString(string s, string k, string v, string f);
    public static IntPtr Tell(IntPtr h, string text) {
        COPYDATA cd = new COPYDATA();
        cd.id = (IntPtr)0x434E4244;
        cd.size = text.Length * 2;
        cd.data = Marshal.StringToHGlobalUni(text);
        try { return SendMessage(h, 0x004A, IntPtr.Zero, ref cd); } finally { Marshal.FreeHGlobal(cd.data); }
    }
}
"@
[ST]::SetProcessDPIAware() | Out-Null
New-Item -ItemType Directory -Force $OutDir | Out-Null
$env:TEMP = $OutDir; $env:TMP = $OutDir
$env:APPDATA = Join-Path $OutDir "appdata"
$ini = Join-Path $env:APPDATA "Deneb\Deneb.ini"
Remove-Item $ini -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force (Split-Path $ini) | Out-Null   # (Deneb makes it only when it writes a setting)
Remove-Item (Join-Path $OutDir "deneb.log") -ErrorAction SilentlyContinue
$p = Start-Process $Exe -ArgumentList "`"$(Join-Path $Folder 'a01.png')`"", "--log", "--no-activate" -PassThru
$h = [IntPtr]::Zero
for ($i = 0; $i -lt 60 -and $h -eq [IntPtr]::Zero -and !$p.HasExited; $i++) { Start-Sleep -Milliseconds 250; $p.Refresh(); $h = $p.MainWindowHandle }
if ($h -eq [IntPtr]::Zero) { Write-Error "no window"; exit 1 }
Start-Sleep -Milliseconds 2500
function Shot([string]$name) {
    Start-Sleep -Milliseconds 300
    $r = New-Object ST+RECT
    [ST]::GetWindowRect($h, [ref]$r) | Out-Null
    $bmp = New-Object System.Drawing.Bitmap ([Math]::Max(1, $r.R - $r.L)), ([Math]::Max(1, $r.B - $r.T))
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $hdc = $g.GetHdc()
    [ST]::PrintWindow($h, $hdc, 2) | Out-Null
    $g.ReleaseHdc($hdc)
    $bmp.Save((Join-Path $OutDir "$name.png"), [System.Drawing.Imaging.ImageFormat]::Png)
}
function Pack([int]$x, [int]$y, [int]$z) { [Int64]($x -band 0xFFFF) -bor ([Int64]($y -band 0xFFFF) -shl 16) -bor ([Int64]($z -band 0xFFFF) -shl 32) }
function Rep([int]$x, [int]$y, [int]$z, [int]$rx = 0, [int]$ry = 0, [int]$rz = 0, [switch]$Joy) {
    $w = [IntPtr]((Pack $x $y $z) -bor $(if ($Joy) { [Int64]1 -shl 48 } else { 0 }))
    [ST]::PostMessage($h, 0x8000 + 15, $w, [IntPtr](Pack $rx $ry $rz)) | Out-Null
}
function Cap([int]$x, [int]$y, [int]$z, [int]$ms, [int]$rx = 0, [int]$ry = 0, [int]$rz = 0, [switch]$Joy) {
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -lt $ms) { Rep $x $y $z $rx $ry $rz -Joy:$Joy; Start-Sleep -Milliseconds 8 }
    Rep 0 0 0 -Joy:$Joy
}
function Mark([string]$text) { $script:marks += "$text" ; Write-Output "== $text" }
function Key([int]$vk) { [ST]::PostMessage($h, 0x100, [IntPtr]$vk, [IntPtr]1) | Out-Null; [ST]::PostMessage($h, 0x101, [IntPtr]$vk, [IntPtr]0xC0000001) | Out-Null }
function HoldKey([int]$vk, [int]$ms) {
    [ST]::PostMessage($h, 0x100, [IntPtr]$vk, [IntPtr]1) | Out-Null
    Start-Sleep -Milliseconds 500   # the OS' repeat delay
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -lt $ms) { [ST]::PostMessage($h, 0x100, [IntPtr]$vk, [IntPtr]0x40000001) | Out-Null; Start-Sleep -Milliseconds 33 }
    [ST]::PostMessage($h, 0x101, [IntPtr]$vk, [IntPtr]0xC0000001) | Out-Null
}
function Config([hashtable]$kv) {
    foreach ($k in $kv.Keys) { [ST]::WritePrivateProfileString("View", $k, $kv[$k], $ini) | Out-Null }
    [ST]::Tell($h, "$ini`n" + (($kv.Keys) -join "`n")) | Out-Null
}
$log = Join-Path $OutDir "deneb.log"
function LogFrom([int]$n) { $l = @(Get-Content $log); $l[$n..($l.Count - 1)] }
function LogLen { @(Get-Content $log).Count }

$n = LogLen; Write-Output "== 1. a light tilt right (Ry 120, 150 ms): one image on"
Cap 0 0 0 150 0 120 0; Start-Sleep -Milliseconds 1500
LogFrom $n | Select-String "navigate|moving|at rest|browse" | ForEach-Object { $_.Line }

$n = LogLen; Write-Output "== 2. tilted right and held (Ry 250, 1 s): on and on, the list up"
Rep 0 0 0 0 250 0; Start-Sleep -Milliseconds 600; Shot "2-browsing"; Cap 0 0 0 400 0 250 0; Start-Sleep -Milliseconds 1500
LogFrom $n | Select-String "navigate|at rest" | ForEach-Object { $_.Line }
Shot "2-after"

$n = LogLen; Write-Output "== 3. tilted left (Ry -300, 600 ms): back"
Cap 0 0 0 600 0 -300 0; Start-Sleep -Milliseconds 1500
LogFrom $n | Select-String "navigate|at rest" | ForEach-Object { $_.Line }

$n = LogLen; Write-Output "== 4. pushed sideways with a little tilt (X 300, Ry 100, 500 ms): a pan, no image changes"
Cap 300 0 0 500 0 100 0; Start-Sleep -Milliseconds 800
LogFrom $n | Select-String "navigate|moving|at rest" | ForEach-Object { $_.Line }

$n = LogLen; Write-Output "== 5. joystick on; its right stick across (Rx 300, 400 ms): images on"
Config @{ "joystick" = "on" }; Start-Sleep -Milliseconds 300
Cap 0 0 0 400 300 0 0 -Joy; Start-Sleep -Milliseconds 1500
LogFrom $n | Select-String "navigate|moving|at rest" | ForEach-Object { $_.Line }

$n = LogLen; Write-Output "== 6. anim.gif; twisted clockwise (Rz -250, 800 ms): frames on; then back (Rz 250, 400 ms)"
Key 0x23; Start-Sleep -Milliseconds 1200; Key 0x25; Start-Sleep -Milliseconds 1500
Cap 0 0 0 800 0 0 -250; Start-Sleep -Milliseconds 500; Shot "6-frames"
Cap 0 0 0 400 0 0 250; Start-Sleep -Milliseconds 500
LogFrom $n | Select-String "navigate|frame|at rest" | ForEach-Object { $_.Line }

$n = LogLen; Write-Output "== 7. pages.tif; twisted clockwise (Rz -200, 700 ms): pages on; then on past the last"
Key 0x27; Start-Sleep -Milliseconds 1500
Cap 0 0 0 700 0 0 -200; Start-Sleep -Milliseconds 600
Cap 0 0 0 1500 0 0 -300; Start-Sleep -Milliseconds 600; Shot "7-pages"
LogFrom $n | Select-String "navigate|page ->|at rest|toast" | ForEach-Object { $_.Line }

$n = LogLen; Write-Output "== 8. Minus twice, then Plus held 1.5 s past its repeat delay: a step, then smooth, held at 100% a moment"
Key 0xBD; Start-Sleep -Milliseconds 200; Key 0xBD; Start-Sleep -Milliseconds 300
HoldKey 0xBB 1500; Start-Sleep -Milliseconds 400
LogFrom $n | Select-String "zoom key" | ForEach-Object { $_.Line }

$n = LogLen; Write-Output "== 9. Minus to under 100%, the cap pushed down (Z 350, 600 ms): held at 100%"
for ($i = 0; $i -lt 5; $i++) { Key 0xBD; Start-Sleep -Milliseconds 150 }
Start-Sleep -Milliseconds 300
Cap 0 0 350 600; Start-Sleep -Milliseconds 500
LogFrom $n | Select-String "moving|at rest" | ForEach-Object { $_.Line }

$n = LogLen; Write-Output "== 10. Plus tapped: one step (no smooth zoom)"
Key 0xBB; Start-Sleep -Milliseconds 400
LogFrom $n | Select-String "zoom key" | ForEach-Object { $_.Line }
Shot "10-end"

[ST]::PostMessage($h, 0x0010, [IntPtr]0, [IntPtr]0) | Out-Null
Start-Sleep -Milliseconds 1500
if (!$p.HasExited) { $p.Kill() }
Write-Output "== ini"
Get-Content $ini | Select-String "^(3d-mouse|joystick)" | ForEach-Object { $_.Line }
