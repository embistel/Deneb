# Captures the top-level window of a process to PNG with PrintWindow (no screen access needed).
#   pwsh tools/capture_window.ps1 -Exe <path> -Out <png> [-Args ...] [-DelayMs 1500] [-Close]
param([string]$Exe, [string]$Out, [string[]]$Args = @(), [int]$DelayMs = 1500, [switch]$Close)
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class Cap {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
}
"@
$p = if ($Args.Count) { Start-Process $Exe -ArgumentList $Args -PassThru } else { Start-Process $Exe -PassThru }
Start-Sleep -Milliseconds $DelayMs
$p.Refresh()
$h = $p.MainWindowHandle
$r = New-Object Cap+RECT
[Cap]::GetWindowRect($h, [ref]$r) | Out-Null
$bmp = New-Object System.Drawing.Bitmap ([Math]::Max(1, $r.R - $r.L)), ([Math]::Max(1, $r.B - $r.T))
$g = [System.Drawing.Graphics]::FromImage($bmp)
$hdc = $g.GetHdc()
[Cap]::PrintWindow($h, $hdc, 2) | Out-Null   # PW_RENDERFULLCONTENT
$g.ReleaseHdc($hdc)
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
"captured $($bmp.Width)x$($bmp.Height) title='$($p.MainWindowTitle)'"
if ($Close) { [Cap]::PostMessage($h, 0x0010, [IntPtr]0, [IntPtr]0) | Out-Null; Start-Sleep -Milliseconds 500; if (!$p.HasExited) { $p.Kill() } }
