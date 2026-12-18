# Drives a Deneb window with made-up 3D mouse reports (WM_APP + 15: wParam X Y Z, lParam the rotation, 16 bits each)
# and captures what it shows, a PNG a step in OutDir, then prints what --log said (deneb.log goes to OutDir).
#   powershell tools/spacemousetest.ps1 -Image <file> -OutDir <folder> [-Exe build\release\Deneb.exe]
param([string]$Image, [string]$OutDir, [string]$Exe = (Join-Path $PSScriptRoot "..\build\release\Deneb.exe"))
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class SM {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
"@
[SM]::SetProcessDPIAware() | Out-Null
New-Item -ItemType Directory -Force $OutDir | Out-Null
$env:TEMP = $OutDir; $env:TMP = $OutDir   # deneb.log goes here, not into the shared temp folder
Remove-Item (Join-Path $OutDir "deneb.log") -ErrorAction SilentlyContinue
$p = Start-Process $Exe -ArgumentList "`"$Image`"", "--log", "--no-activate" -PassThru
Start-Sleep -Milliseconds 4000
$p.Refresh()
$h = $p.MainWindowHandle
function Shot([string]$name) {
    Start-Sleep -Milliseconds 900
    $r = New-Object SM+RECT
    [SM]::GetWindowRect($h, [ref]$r) | Out-Null
    $bmp = New-Object System.Drawing.Bitmap ([Math]::Max(1, $r.R - $r.L)), ([Math]::Max(1, $r.B - $r.T))
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $hdc = $g.GetHdc()
    [SM]::PrintWindow($h, $hdc, 2) | Out-Null
    $g.ReleaseHdc($hdc)
    $bmp.Save((Join-Path $OutDir "$name.png"), [System.Drawing.Imaging.ImageFormat]::Png)
}
function Pack([int]$x, [int]$y, [int]$z) {
    [Int64](($x -band 0xFFFF) -bor (($y -band 0xFFFF) -shl 16) -bor ([Int64]($z -band 0xFFFF) -shl 32))
}
function Cap([int]$x, [int]$y, [int]$z, [int]$ms, [int]$rx = 0, [int]$ry = 0, [int]$rz = 0) {
    $w = [IntPtr](Pack $x $y $z)
    $l = [IntPtr](Pack $rx $ry $rz)
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -lt $ms) { [SM]::PostMessage($h, 0x8000 + 15, $w, $l) | Out-Null; Start-Sleep -Milliseconds 8 }
    [SM]::PostMessage($h, 0x8000 + 15, [IntPtr]0, [IntPtr]0) | Out-Null   # back at rest
}
function Key([int]$vk) { [SM]::PostMessage($h, 0x100, [IntPtr]$vk, [IntPtr]0) | Out-Null; [SM]::PostMessage($h, 0x101, [IntPtr]$vk, [IntPtr]0) | Out-Null }

Shot "0-start"
Cap 0 0 350 500;                 Shot "1-zoom-in"
Cap 350 0 0 300;                 Shot "2-pan-right"
Key 0x55;                        Shot "3-panel-U"
Cap 0 0 0 500 0 0 -350;          Shot "4-twist-cw"        # twisted clockwise: hue up
Cap 0 0 0 300 350 0 0;           Shot "5-tilt-forward"    # tilted forward: more saturated
Cap 0 -60 0 300 -300 0 0;        Shot "6-tilt-back"       # back, a little push away with it (dropped)
Cap 300 0 0 400;                 Shot "7-x-in-U"          # X alone with U open: nothing
Key 0x55;                        Shot "8-U-closed"
Cap 0 0 0 400 0 0 -350;          Shot "9-twist-no-panel"  # no panel: the twist does nothing
Key 0x42;                        Shot "10-panel-B"
Cap 200 -200 0 500;              Shot "11-B-handle"
[SM]::PostMessage($h, 0x0010, [IntPtr]0, [IntPtr]0) | Out-Null
Start-Sleep -Milliseconds 800
if (!$p.HasExited) { $p.Kill() }
Get-Content (Join-Path $OutDir "deneb.log") | Select-String -Pattern "3D mouse|adjust press|tool . open|tool .. open"
