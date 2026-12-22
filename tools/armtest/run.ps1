# Tests Deneb on a Windows on ARM64 PC (run.cmd starts it): the SIMD code and the files' pixels against what the x64
# build made of them, the integrated GPU's paths against the CPU's, the window drawn through Direct3D, and times. The
# report goes to report\ and report.zip beside this file. Nothing is installed and no setting is changed.
#   -Quick      no times
#   -Build x64  the x64 programs instead of the ARM64 ones (emulated on ARM64; on an x64 PC, a check of this script)
param([switch]$Quick, [ValidateSet('arm64', 'x64')][string]$Build = 'arm64')

$ErrorActionPreference = 'Stop'
$kit = Split-Path -Parent $MyInvocation.MyCommand.Path
$bin = Join-Path $kit $Build
$samples = Join-Path $kit 'samples'
$report = Join-Path $kit 'report'
$work = Join-Path $kit 'work'
foreach ($d in $report, $work) { if (Test-Path $d) { Remove-Item -Recurse -Force $d }; New-Item -ItemType Directory $d | Out-Null }
$log = Join-Path $report 'report.txt'
$env:APPDATA = Join-Path $work 'settings'  # Deneb.exe keeps its settings here while this runs, not with the user's
New-Item -ItemType Directory $env:APPDATA | Out-Null
$script:bad = 0

function Say([string]$text, [string]$colour = 'Gray') { Write-Host $text -ForegroundColor $colour; Add-Content -Path $log -Value $text -Encoding UTF8 }
function Title([string]$text) { Say ''; Say "== $text" 'Cyan' }
function Good([string]$text) { Say "ok    $text" 'Green' }
function Bad([string]$text) { $script:bad++; Say "BAD   $text" 'Red' }

# A program's exit code and output; one that hangs is stopped (code 'timeout').
function Run([string]$exe, [string[]]$arguments, [int]$seconds = 180) {
    $i = New-Object System.Diagnostics.ProcessStartInfo
    $i.FileName = $exe
    $i.Arguments = ($arguments | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join ' '
    $i.UseShellExecute = $false; $i.CreateNoWindow = $true
    $i.RedirectStandardOutput = $true; $i.RedirectStandardError = $true
    $i.StandardOutputEncoding = [Text.Encoding]::UTF8; $i.StandardErrorEncoding = [Text.Encoding]::UTF8
    $r = @{ code = ''; out = ''; ms = 0 }
    try { $p = [Diagnostics.Process]::Start($i) } catch { $r.code = 'does not start: ' + $_.Exception.InnerException.Message; return $r }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $o = $p.StandardOutput.ReadToEndAsync(); $e = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit($seconds * 1000)) { $p.Kill(); $r.code = 'timeout'; return $r }
    $r.ms = $clock.ElapsedMilliseconds
    $r.out = ($o.Result + $e.Result).Trim()
    $r.code = if ($p.ExitCode -lt 0) { '0x{0:X8}' -f $p.ExitCode } else { "$($p.ExitCode)" }  # (a crash: an exception's code)
    return $r
}

$cli = Join-Path $bin 'deneb-cli.exe'
$test = Join-Path $bin 'deneb-simdtest.exe'
$entries = [IO.File]::ReadAllText((Join-Path $kit 'expected\samples.json')) | ConvertFrom-Json

# How far two files of pixels are apart: @{same; text; most; share of the samples}
function Apart([string]$a, [string]$b, [string]$type) {
    $size = if ($type -match '16') { '2' } elseif ($type -match '32') { '4' } else { '1' }
    $r = Run $test @('raw', $a, $b, $size)
    $most = if ($r.out -match 'at most (\S+)') { [double]::Parse($Matches[1], [Globalization.CultureInfo]::InvariantCulture) } else { [double]::PositiveInfinity }
    $share = if ($r.out -match '^(\d+) of (\d+) samples') { [double]$Matches[1] / [Math]::Max(1, [double]$Matches[2]) } else { 1.0 }
    return @{ same = ($r.code -eq '0'); text = $r.out; most = $most; share = $share }
}

Title "This PC ($Build programs)"
$caps = Run $cli @('gpucaps')
$caps.out | Set-Content (Join-Path $report 'gpucaps.txt') -Encoding UTF8
Say $caps.out
if ($caps.code -ne '0') { Bad "gpucaps: $($caps.code)" }

Title 'SIMD: every intrinsic against x64'
$want = Get-Content (Join-Path $kit 'expected\simdops.txt')
$got = Run (Join-Path $bin 'deneb-simdops.exe') @()
$have = $got.out -split "`r?`n"
$wrong = @(for ($i = 0; $i -lt [Math]::Max($want.Count, $have.Count); $i++) { if ($want[$i] -ne $have[$i]) { "$($want[$i])  |  $($have[$i])" } })
if ($got.code -eq '0' -and -not $wrong) { Good "$($want.Count) lines the same" } else { Bad "exit $($got.code), $($wrong.Count) of $($want.Count) lines differ"; $wrong | Select-Object -First 20 | ForEach-Object { Say "      $_" } }

Title 'SIMD: the kernels against x64'
$r = Run $test @('write', (Join-Path $work 'simdtest.bin'))
if ($r.code -ne '0') { Bad "deneb-simdtest write: $($r.code) $($r.out)" }
else {
    $r = Run $test @('compare', (Join-Path $kit 'expected\simdtest.bin'), (Join-Path $work 'simdtest.bin'))
    if ($r.code -eq '0') { Good $r.out } else { Bad $r.out }
}

Title 'Files on the CPU against x64'
$emulated = Join-Path $kit 'x64\deneb-cli.exe'
$right = 0
foreach ($e in $entries) {
    $f = Join-Path $samples $e.file
    $r = Run $cli @('hash', $f, '--cpu', '--no-igpu') 600
    $p = ($r.out -split "`r?`n")[-1] -split "`t"
    if ($e.error) {
        if ($r.code -eq '1' -and $p[0] -eq 'FAIL') { $right++ } else { Bad "$($e.file) ($($e.from)): x64 refuses it, here exit $($r.code) $($r.out)" }
        continue
    }
    if ($r.code -eq '0' -and $p[0] -eq $e.sha256) { $right++; continue }
    if ($r.code -ne '0') { Bad "$($e.file) ($($e.from)): exit $($r.code) $($r.out)"; continue }
    # Different pixels: by how much, against the x64 program here.
    $a = Join-Path $work 'here.raw'; $b = Join-Path $work 'x64.raw'
    $null = Run $cli @('dump', $f, $a, '--cpu', '--no-igpu') 600
    $x = Run $emulated @('dump', $f, $b, '--cpu', '--no-igpu') 900
    if ($x.code -ne '0') { Bad "$($e.file) ($($e.from)): other pixels than x64 (by how much: the x64 program ended with $($x.code))"; continue }
    $d = Apart $a $b $e.type
    if ($d.most -le $e.tolerance -or $d.share -le $e.few) { $right++; Say "      $($e.file) ($($e.from)): near enough: $($d.text)" }
    else { Bad "$($e.file) ($($e.from)): $($d.text)" }
}
if ($right -eq $entries.Count) { Good "$right files" } else { Say "      $right of $($entries.Count) files right" }

Title 'Files on the GPU against the CPU'
# What the viewer itself would do (--igpu-auto), and where that is not the CPU, its pixels against the CPU's. A lossy JPEG
# from a driver's engine may be a few steps away; what x64 PCs show is in the report of the same script there.
$say = $true
$types = '.jpg', '.jpeg', '.jxl', '.avif', '.heic', '.heif', '.jph', '.j2k', '.jp2', '.exr', '.dng', '.nef', '.cr2', '.cr3', '.arw', '.raf', '.rw2', '.orf'
foreach ($e in $entries) {
    if ($e.error -or $types -notcontains [IO.Path]::GetExtension($e.file)) { continue }
    $f = Join-Path $samples $e.file
    foreach ($way in '--igpu-auto', '--igpu') {
        $a = Join-Path $work 'gpu.raw'; $b = Join-Path $work 'cpu.raw'
        $g = Run $cli @('dump', $f, $a, $way) 600
        $lines = $g.out -split "`r?`n"
        if ($say) { $lines | Where-Object { $_ -match '^iGPU' } | ForEach-Object { Say "      $_" }; $say = $false }
        if ($g.code -ne '0') {
            if ($way -eq '--igpu' -and $g.code -eq '1') { Say "      $($e.file) $way`: $($lines[-1])" } else { Bad "$($e.file) $way`: exit $($g.code) $($lines[-1])" }
            continue
        }
        $info = $lines[-1] -split "`t"
        $c = Run $cli @('dump', $f, $b, '--cpu', '--no-igpu') 600
        $d = Apart $a $b $info[3]
        Say ("      {0} {1}: {2}; {3}" -f $e.file, $way, $info[6], $d.text)
    }
}

Title 'The window through Direct3D and through GDI'
$deneb = Join-Path $bin 'Deneb.exe'
foreach ($e in ($entries | Where-Object { -not $_.error -and $_.file -match '^0\d\d\.(png|jpg|tif|jxl|exr|webp)$' } | Select-Object -First 10)) {
    foreach ($way in 'd3d', 'gdi') {
        $png = Join-Path $report ("shot-{0}-{1}.png" -f $e.file, $way)
        $r = Run $deneb (@((Join-Path $samples $e.file), '--shot', $png, '--size', '960x640', '--info') + @(if ($way -eq 'gdi') { '--gdi' })) 120
        if ($r.code -ne '0' -or -not (Test-Path $png)) { Bad "$($e.file) $way`: exit $($r.code) $($r.out)" }
    }
}
Good 'pictures in report\shot-*.png: look at them'

if (-not $Quick) {
    Title 'Times (ms, best of 5: ARM64, the integrated GPU as the viewer uses it, x64 emulated)'
    foreach ($e in ($entries | Where-Object { -not $_.error } | Sort-Object mb -Descending | Group-Object { [IO.Path]::GetExtension($_.file) } | ForEach-Object { $_.Group[0] } | Sort-Object file)) {
        $f = Join-Path $samples $e.file
        $times = foreach ($w in @(@($cli, '--cpu', '--no-igpu'), @($cli, '--igpu-auto'), @($emulated, '--cpu', '--no-igpu'))) {
            $r = Run $w[0] (@('bench', $f, '5') + $w[1..($w.Count - 1)]) 300
            if ($r.out -match 'best ([\d.]+) ms') { $Matches[1] } else { "($($r.code))" }
        }
        Say ("      {0,-10} {1,6} MB {2,-16} {3,9} {4,9} {5,9}" -f $e.file, $e.mb, $e.size, $times[0], $times[1], $times[2])
    }
    Title 'Start-up: the first picture (Deneb.exe --log, three times)'
    $trace = Join-Path $env:TEMP 'deneb.log'
    $first = $entries | Where-Object { $_.file -match '\.jpg$' -and -not $_.error } | Sort-Object mb -Descending | Select-Object -First 1
    for ($i = 1; $i -le 3; $i++) {
        if (Test-Path $trace) { Remove-Item $trace }
        $p = Start-Process $deneb -ArgumentList '--log', ('"' + (Join-Path $samples $first.file) + '"') -PassThru
        Start-Sleep -Seconds 4
        if ($p.HasExited) { Bad "Deneb.exe ended by itself: exit $($p.ExitCode)" } else { $null = $p.CloseMainWindow(); if (-not $p.WaitForExit(5000)) { $p.Kill(); Bad 'Deneb.exe did not close' } }
        if (Test-Path $trace) { Copy-Item $trace (Join-Path $report "startup-$i.log") } else { Bad 'no deneb.log' }
    }
    Say "      the steps are in report\startup-*.log"
}

Title 'Result'
if ($script:bad) { Say "$($script:bad) BAD: see above" 'Red' } else { Good 'everything as on x64' }
Remove-Item -Recurse -Force $work
$zip = Join-Path $kit 'report.zip'
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path $report -DestinationPath $zip
Write-Host "`nThe report: $zip"
exit [int]($script:bad -gt 0)
