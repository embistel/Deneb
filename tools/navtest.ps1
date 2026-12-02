# Drives a running Deneb window with real key messages and reports what the log says.
#   pwsh tools/navtest.ps1 <image in a folder> [-Steps N] [-IntervalMs ms]
param([string]$Image, [int]$Steps = 6, [int]$IntervalMs = 250)
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class W32 {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string title);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
}
"@
$exe = Join-Path $PSScriptRoot "..\build\release\Deneb.exe"
$log = Join-Path $env:TEMP "deneb.log"
Remove-Item $log -ErrorAction SilentlyContinue
$p = Start-Process $exe -ArgumentList "`"$Image`"", "--log" -PassThru
Start-Sleep -Milliseconds 2500
$h = [W32]::FindWindow("DenebViewer", $null)
$WM_KEYDOWN = 0x100; $WM_KEYUP = 0x101
function Send-Key([int]$vk) { [W32]::PostMessage($h, $WM_KEYDOWN, [IntPtr]$vk, [IntPtr]0) | Out-Null; [W32]::PostMessage($h, $WM_KEYUP, [IntPtr]$vk, [IntPtr]0) | Out-Null }
for ($i = 0; $i -lt $Steps; $i++) { Send-Key 0x22; Start-Sleep -Milliseconds $IntervalMs }   # PageDown
for ($i = 0; $i -lt 2; $i++) { Send-Key 0x21; Start-Sleep -Milliseconds $IntervalMs }        # PageUp
Stop-Process -Id $p.Id -Force
Get-Content $log | Select-String -Pattern "navigate|first paint|GPU display"
