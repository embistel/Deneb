# Opens a folder in Explorer with extra-large icons (thumbnails), captures the window to PNG, closes it.
#   powershell -STA -File tools/capture_explorer.ps1 -Folder <dir> -Out <png> [-WaitMs 6000]
param([string]$Folder, [string]$Out, [int]$WaitMs = 6000, [int]$Width = 1180, [int]$Height = 560, [int]$IconSize = 256)
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class ExCap {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern bool MoveWindow(IntPtr h, int x, int y, int w, int hh, bool repaint);
}
"@
$full = (Resolve-Path $Folder).Path
Start-Process explorer.exe -ArgumentList "`"$full`""
$shell = New-Object -ComObject Shell.Application
$win = $null
for ($i = 0; $i -lt 40 -and -not $win; $i++) {
    Start-Sleep -Milliseconds 250
    foreach ($w in $shell.Windows()) {
        try { if ($w.Document.Folder.Self.Path -eq $full) { $win = $w } } catch {}
    }
}
if (-not $win) { Write-Error "Explorer window not found"; exit 1 }
$h = [IntPtr]$win.HWND
[ExCap]::MoveWindow($h, 60, 60, $Width, $Height, $true) | Out-Null
$win.Document.CurrentViewMode = 1      # icons
$win.Document.IconSize = $IconSize           # extra large -> thumbnails
Start-Sleep -Milliseconds $WaitMs
$r = New-Object ExCap+RECT
[ExCap]::GetWindowRect($h, [ref]$r) | Out-Null
$bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$hdc = $g.GetHdc()
[ExCap]::PrintWindow($h, $hdc, 2) | Out-Null
$g.ReleaseHdc($hdc)
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
$win.Quit()
"captured $($bmp.Width)x$($bmp.Height)"
