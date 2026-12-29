# Drives a Deneb window with made-up game controller reports (WM_APP + 15: wParam X Y Z, lParam Rx Ry Rz, 16 bits
# each, wParam's bit 48 a joystick's) and captures what it shows, a PNG a step in OutDir, then prints what --log said
# (deneb.log goes to OutDir) and the controller keys Deneb.ini ends with. Deneb runs on a Deneb.ini of its own in
# OutDir\appdata, so yours is never touched; the settings are changed there as deneb_config does (kConfigChanged).
#   powershell tools/controllertest.ps1 -Image <file> -OutDir <folder> [-Exe build\release\Deneb.exe]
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
    [StructLayout(LayoutKind.Sequential)] public struct COPYDATA { public IntPtr id; public int size; public IntPtr data; }
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr w, ref COPYDATA cd);
    // As deneb_config tells the open windows: the settings file, then the keys written, a line each.
    public static IntPtr Tell(IntPtr h, string text) {
        COPYDATA cd = new COPYDATA();
        cd.id = (IntPtr)0x434E4244;
        cd.size = text.Length * 2;
        cd.data = Marshal.StringToHGlobalUni(text);
        try { return SendMessage(h, 0x004A, IntPtr.Zero, ref cd); } finally { Marshal.FreeHGlobal(cd.data); }
    }
}
"@
[SM]::SetProcessDPIAware() | Out-Null
New-Item -ItemType Directory -Force $OutDir | Out-Null
$env:TEMP = $OutDir; $env:TMP = $OutDir   # deneb.log goes here, not into the shared temp folder
$env:APPDATA = Join-Path $OutDir "appdata"  # and Deneb.ini (its defaults: the 3D mouse on, joysticks off)
$ini = Join-Path $env:APPDATA "Deneb\Deneb.ini"
Remove-Item $ini -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force (Split-Path $ini) | Out-Null   # (Deneb makes it only when it writes a setting)
# A file from before the handle axes: the 3D mouse's saturation on its tilt forward, which Deneb moves to the push down.
Set-Content -Encoding ASCII $ini "[View]`r`n3d-mouse-saturation=rx`r`n"
Remove-Item (Join-Path $OutDir "deneb.log") -ErrorAction SilentlyContinue
$p = Start-Process $Exe -ArgumentList "`"$Image`"", "--log", "--no-activate" -PassThru
$h = [IntPtr]::Zero
for ($i = 0; $i -lt 60 -and $h -eq [IntPtr]::Zero -and !$p.HasExited; $i++) {  # its window, up to 15 s
    Start-Sleep -Milliseconds 250
    $p.Refresh()
    $h = $p.MainWindowHandle
}
if ($h -eq [IntPtr]::Zero) { Write-Error "Deneb's window did not come"; if (!$p.HasExited) { $p.Kill() }; exit 1 }
Start-Sleep -Milliseconds 3000  # the image on screen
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
    # Each as an Int64 before it is shifted: an Int32 shifted into its sign bit would fill the upper bits with ones.
    [Int64]($x -band 0xFFFF) -bor ([Int64]($y -band 0xFFFF) -shl 16) -bor ([Int64]($z -band 0xFFFF) -shl 32)
}
function Cap([int]$x, [int]$y, [int]$z, [int]$ms, [int]$rx = 0, [int]$ry = 0, [int]$rz = 0, [switch]$Joy) {
    $w = [IntPtr]((Pack $x $y $z) -bor $(if ($Joy) { [Int64]1 -shl 48 } else { 0 }))
    $l = [IntPtr](Pack $rx $ry $rz)
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -lt $ms) { [SM]::PostMessage($h, 0x8000 + 15, $w, $l) | Out-Null; Start-Sleep -Milliseconds 8 }
    [SM]::PostMessage($h, 0x8000 + 15, [IntPtr]$(if ($Joy) { [Int64]1 -shl 48 } else { 0 }), [IntPtr]0) | Out-Null   # back at rest
}
# Writes [View] keys into the test Deneb.ini and tells the window, as deneb_config's Apply does.
Add-Type -Namespace W -Name Ini -MemberDefinition '[DllImport("kernel32.dll", CharSet = CharSet.Unicode)] public static extern bool WritePrivateProfileString(string s, string k, string v, string f);'
function Config([hashtable]$keys) {
    foreach ($k in $keys.Keys) { [W.Ini]::WritePrivateProfileString("View", $k, $keys[$k], $ini) | Out-Null }
    [SM]::Tell($h, $ini + "`n" + (($keys.Keys | ForEach-Object { $_ }) -join "`n")) | Out-Null
}
function Key([int]$vk) { [SM]::PostMessage($h, 0x100, [IntPtr]$vk, [IntPtr]0) | Out-Null; [SM]::PostMessage($h, 0x101, [IntPtr]$vk, [IntPtr]0) | Out-Null }

Shot "0-start"
Cap 0 0 350 500;                 Shot "1-zoom-in"
Cap 350 0 0 300;                 Shot "2-pan-right"
Key 0x4A;                        Shot "3-panel-J"
Cap 0 0 0 500 0 0 -350;          Shot "4-twist-cw"        # twisted clockwise: hue up
Cap 0 0 350 400;                 Shot "5-push-down"       # pushed down: more saturated, no zoom
Cap 300 0 0 400;                 Shot "6-x-in-J"          # pushed right: the R G B handle right
Cap 0 0 0 400 0 300 0;           Shot "7-tilt-right"      # tilted right: the handle right too
Cap 250 -250 0 400 -120 120 0;   Shot "8-push-and-tilt"   # pushed and tilted up and right together: added up
Key 0x4A;                        Shot "8-J-closed"
Cap 0 0 0 400 0 0 -350;          Shot "9-twist-no-panel"  # no panel: the twist does nothing
Key 0x42;                        Shot "10-panel-B"
Cap 200 -200 0 500;              Shot "11-B-handle"
Key 0x42;                        Shot "12-B-closed"
Cap 350 0 0 300 -Joy;            Shot "13-joy-off"        # joysticks are off: nothing
Config @{ "joystick" = "on"; "joystick-pan-x" = "-x"; "3d-mouse" = "off" }
Cap 350 0 0 300 -Joy;            Shot "14-joy-pan-left"   # X reversed: the view goes left
Cap 0 0 350 400;                 Shot "15-3d-off"         # the 3D mouse is off: nothing
Cap 0 0 -350 400 -Joy;           Shot "16-joy-zoom-in"    # the right trigger (Z down): in
Key 0x4A;                        Shot "17-panel-J"
Cap 0 0 0 500 350 0 0 -Joy;      Shot "18-joy-hue"        # the right stick right: hue clockwise
Cap 0 0 0 300 0 -350 0 -Joy;     Shot "19-joy-sat"        # the right stick up: more saturated
Key 0x4A
[SM]::PostMessage($h, 0x0112, [IntPtr]0x1B40, [IntPtr]0) | Out-Null   # Settings > 3D mouse: on again
Cap 0 0 350 300;                 Shot "20-3d-on-again"
[SM]::PostMessage($h, 0x0010, [IntPtr]0, [IntPtr]0) | Out-Null
Start-Sleep -Milliseconds 800
if (!$p.HasExited) { $p.Kill() }
Get-Content (Join-Path $OutDir "deneb.log") | Select-String -Pattern "3D mouse|joystick|controllers|adjust press|tool . open|tool .. open"
Get-Content $ini | Select-String -Pattern "^(3d-mouse|joystick)"
