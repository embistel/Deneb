# Does Windows Defender let people download this release? To be run before a release is published and again some hours
# after it (docs/dev/release.md).
#
#   powershell -ExecutionPolicy Bypass -File tools\avcheck.ps1                what build\release and build\release-arm64 hold of this version
#   powershell -ExecutionPolicy Bypass -File tools\avcheck.ps1 -Files a.exe   this file
#   ... -Minutes 0                                                            once (for files the cloud knows already)
#
# It looks twice, 5 minutes apart: Defender's cloud lets a file it has never seen through and judges it some minutes later;
# -Minutes 20 goes on looking, every 4 minutes. (The setup
# of 1.8.1 built again passed at once and after 3 minutes, and was stopped after 7.)
# Each file is copied to a folder of its own and checked in two ways:
#   scan      MpCmdRun, by the signatures on this PC
#   download  IAttachmentExecute::Save, which browsers call for a finished download: this one asks Defender's cloud
# The second is the one that counts: the first setup of 1.8.1 passed the scan and was stopped in the browser as
# Trojan:Win32/Wacatac.B!ml. Exit code: 0 nothing found, 1 something was stopped, 2 the check could not be made.
param([string[]]$Files, [int]$Minutes = 5, [string]$Url = 'https://github.com/embistel/Deneb/releases/download/')
$ErrorActionPreference = 'Stop'

function Stop-Check($why) { Write-Host "NOT CHECKED: $why" -ForegroundColor Red; exit 2 }

# Without these a file passes because nothing looked at it.
$state = Get-MpComputerStatus
if (-not $state.RealTimeProtectionEnabled) { Stop-Check 'real-time protection is off' }
if ((Get-MpPreference).MAPSReporting -eq 0) { Stop-Check 'cloud-delivered protection is off' }
$mp = Get-ChildItem "$env:ProgramData\Microsoft\Windows Defender\Platform\4.*\MpCmdRun.exe" -ErrorAction SilentlyContinue |
    Sort-Object { [version]($_.Directory.Name -replace '-.*') } | Select-Object -Last 1 -ExpandProperty FullName
if (-not $mp) { $mp = "$env:ProgramFiles\Windows Defender\MpCmdRun.exe" }
$maps = (& $mp -ValidateMapsConnection | Out-String)
if ($LASTEXITCODE -ne 0) {
    # Without administrator rights some versions of Defender refuse to try (0x80070005), but still say when the cloud last
    # answered: within a day is good enough.
    $last = [datetime]::MinValue
    $said = [regex]::Match($maps, 'Last Successful MAPS connection: \[([^\]]+)\]').Groups[1].Value
    if ($maps -notmatch '0x80070005' -or -not [datetime]::TryParse($said, [ref]$last) -or ((Get-Date) - $last).TotalHours -gt 24) {
        Stop-Check "no connection to Defender's cloud"
    }
    "Defender's cloud last answered $($last.ToString('yyyy-MM-dd HH:mm')) (a new try needs administrator rights)"
}

$root = Split-Path $PSScriptRoot
$version = [regex]::Match([IO.File]::ReadAllText("$root\CMakeLists.txt"), 'project\(Deneb VERSION ([\d.]+)').Groups[1].Value
$items = if ($Files) { $Files | ForEach-Object { @{ Path = $_; Name = [IO.Path]::GetFileName($_) } } } else {
    $b = "$root\build\release"
    @{ Path = "$b\DenebSetup-$version.exe"; Name = "DenebSetup-$version.exe" }
    @{ Path = "$b\Deneb-$version-portable.zip"; Name = "Deneb-$version-portable.zip" }
    @{ Path = "$b\DenebUninstall.exe"; Name = 'Uninstall.exe' }  # under the names they are installed with
    'Deneb.exe', 'deneb_config.exe', 'DenebThumb.dll', 'DenebUpscale.dll' | ForEach-Object { @{ Path = "$b\$_"; Name = $_ } }
    $a = "$root\build\release-arm64"  # the ARM64 ones, which are released with them
    @{ Path = "$a\DenebSetup-$version-arm64.exe"; Name = "DenebSetup-$version-arm64.exe" }
    @{ Path = "$a\Deneb-$version-arm64-portable.zip"; Name = "Deneb-$version-arm64-portable.zip" }
    @{ Path = "$a\DenebUninstall.exe"; Name = 'Uninstall.exe' }
    'Deneb.exe', 'deneb_config.exe', 'DenebThumb.dll', 'DenebUpscale.dll' | ForEach-Object { @{ Path = "$a\$_"; Name = $_ } }
}
foreach ($i in $items) { if (-not (Test-Path -LiteralPath $i.Path)) { Stop-Check "$($i.Path) is not there" } }

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
[ComImport, Guid("73DB1241-1E85-4581-8E4F-A81E1D0F8C57"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IAttachmentExecute {
    [PreserveSig] int SetClientTitle([MarshalAs(UnmanagedType.LPWStr)] string title);
    [PreserveSig] int SetClientGuid(ref Guid guid);
    [PreserveSig] int SetLocalPath([MarshalAs(UnmanagedType.LPWStr)] string path);
    [PreserveSig] int SetFileName([MarshalAs(UnmanagedType.LPWStr)] string name);
    [PreserveSig] int SetSource([MarshalAs(UnmanagedType.LPWStr)] string source);
    [PreserveSig] int SetReferrer([MarshalAs(UnmanagedType.LPWStr)] string referrer);
    [PreserveSig] int CheckPolicy();
    [PreserveSig] int Prompt(IntPtr window, int prompt, out int action);
    [PreserveSig] int Save();
}
public static class Download {
    public static int Check(string path, string url) {
        var a = (IAttachmentExecute)Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("4125DD96-E03A-4103-8F70-E0597D803B9C")));
        var client = new Guid("0B7F3A52-6C1D-4E0A-9A53-7D1D5B0E5A11");
        a.SetClientGuid(ref client);
        a.SetLocalPath(path);
        a.SetSource(url);
        return a.Save();
    }
}
'@

$work = Join-Path $env:TEMP ('deneb-avcheck-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
"Deneb $version, Defender signatures $($state.AntivirusSignatureVersion)"
$start = Get-Date
$n = 0
do {
    $stopped = 0
    "after $([int]((Get-Date) - $start).TotalMinutes) min ($(Get-Date -Format 'yyyy-MM-dd HH:mm'))"
    foreach ($i in $items) {
        $dir = New-Item -ItemType Directory (Join-Path $work ($n++))
        $copy = Join-Path $dir.FullName $i.Name
        $scan = 'STOPPED'; $download = 'STOPPED'; $sha = '-'
        try {
            Copy-Item -LiteralPath $i.Path $copy
            $sha = (Get-FileHash -LiteralPath $copy -Algorithm SHA256).Hash.ToLower().Substring(0, 12)
            & $mp -Scan -ScanType 3 -File $copy -DisableRemediation | Out-Null
            if ($LASTEXITCODE -eq 0) { $scan = 'ok' }
            $hr = [Download]::Check($copy, "${Url}v$version/$($i.Name)")
            Start-Sleep -Milliseconds 1500  # a file found bad goes a moment later
            if ($hr -eq 0 -and (Test-Path -LiteralPath $copy)) { $download = 'ok' }
        } catch { Write-Host "  $($_.Exception.Message)" }  # (reading a file Defender has stopped fails)
        if ($scan -ne 'ok' -or $download -ne 'ok') { $stopped++ }
        '  {0,-30} {1,-13} scan {2,-8} download {3}' -f $i.Name, $sha, $scan, $download
        Remove-Item -Recurse -Force $dir.FullName -ErrorAction SilentlyContinue
    }
    $left = $start.AddMinutes($Minutes) - (Get-Date)
    if (-not $stopped -and $left.TotalSeconds -gt 0) { Start-Sleep -Seconds ([Math]::Min(240, [Math]::Ceiling($left.TotalSeconds))) }
} until ($stopped -or $left.TotalSeconds -le 0)
Get-MpThreatDetection | Where-Object { ($_.Resources -join ' ') -like "*$work*" } | ForEach-Object {
    '  found: ' + (Get-MpThreat -ThreatID $_.ThreatID).ThreatName + ' in ' + (($_.Resources | Select-Object -First 1) -replace '^.*\\')
}
Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
if ($stopped) { Write-Host "$stopped STOPPED: do not publish (docs/dev/release.md)" -ForegroundColor Red; exit 1 }
'all let through'
exit 0
