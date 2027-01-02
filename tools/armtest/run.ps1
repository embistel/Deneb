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

# The report is sent to others: paths in it do not name the user.
function Plain([string]$text) { return $text.Replace($kit, '.').Replace($env:USERPROFILE, '~') }
function Say([string]$text, [string]$colour = 'Gray') { $text = Plain $text; Write-Host $text -ForegroundColor $colour; Add-Content -Path $log -Value $text -Encoding UTF8 }
function Title([string]$text) { Say ''; Say "== $text" 'Cyan' }
function Good([string]$text) { Say "ok    $text" 'Green' }
function Bad([string]$text) { $script:bad++; Say "BAD   $text" 'Red' }

# Where a program crashed, from Windows' event log: " in d3d11.dll+0x1234" (Windows writes it a moment later).
function Where-Crashed([int]$id, [datetime]$since) {
    for ($i = 0; $i -lt 10; $i++) {
        $all = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; ProviderName = 'Application Error'; StartTime = $since } -ErrorAction SilentlyContinue)
        foreach ($x in $all) {
            $v = @($x.Properties | ForEach-Object { "$($_.Value)" })
            # (the process and the offset: hexadecimal text, or numbers on a newer Windows)
            if ($v.Count -gt 8 -and $v[8] -in "$id", ('{0:x}' -f $id), ('0x{0:x}' -f $id)) {
                $at = if ($x.Properties[7].Value -is [string]) { $v[7] -replace '^(0x)?0*', '' } else { '{0:x}' -f $x.Properties[7].Value }
                return " in $($v[3]) $($v[4])+0x$at"
            }
        }
        Start-Sleep -Milliseconds 500
    }
    return ''
}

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
    if ($p.ExitCode -lt 0) { $r.code += Where-Crashed $p.Id $p.StartTime }
    return $r
}

$cli = Join-Path $bin 'deneb-cli.exe'
$test = Join-Path $bin 'deneb-simdtest.exe'
$entries = [IO.File]::ReadAllText((Join-Path $kit 'expected\samples.json')) | ConvertFrom-Json

# How far two files of pixels are apart: @{same; text; most; share of the samples}
# How far apart two dumps are: the largest difference, and the share of the samples more than $step apart.
function Apart([string]$a, [string]$b, [string]$type, [int]$step = 0) {
    $size = if ($type -match '16') { '2' } elseif ($type -match '32') { '4' } else { '1' }
    $r = Run $test @('raw', $a, $b, $size, "$step")
    $most = if ($r.out -match 'at most (\S+)') { [double]::Parse($Matches[1], [Globalization.CultureInfo]::InvariantCulture) } else { [double]::PositiveInfinity }
    $over = 1.0
    if ($r.out -match '^(\d+) of (\d+) samples') {
        $all = [Math]::Max(1, [double]$Matches[2]); $over = [double]$Matches[1] / $all
        if ($r.out -match ', (\d+) by more than') { $over = [double]$Matches[1] / $all }
    }
    return @{ text = $r.out; most = $most; over = $over }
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
# The x64 program here, emulated: for the times, and for how far a file is off. It needs AVX2, which not every version of
# Windows on ARM64 emulates: it then ends at once, or asks for a processor that has it.
$emulated = Join-Path $kit 'x64\deneb-cli.exe'
$x = Run $emulated @('hash', (Join-Path $samples $entries[0].file), '--cpu', '--no-igpu') 60
$emulates = $x.code -eq '0'
Say "      the x64 program here: $(if ($emulates) { 'runs' } else { "does not run ($($x.code))" })"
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
    # Different pixels: by how much, against x64's own where they are in expected\, or the x64 program's here.
    $a = Join-Path $work 'here.raw'; $b = Join-Path $kit "expected\$($e.file).raw"
    $null = Run $cli @('dump', $f, $a, '--cpu', '--no-igpu') 600
    if (-not (Test-Path $b)) {
        if (-not $emulates) { Bad "$($e.file) ($($e.from)): other pixels than x64, and no way here to say by how much"; continue }
        $b = Join-Path $work 'x64.raw'
        $null = Run $emulated @('dump', $f, $b, '--cpu', '--no-igpu') 900
    }
    $d = Apart $a $b $e.type
    if ($d.most -le $e.tolerance) { $right++; Say "      $($e.file) ($($e.from)): near enough: $($d.text)" }
    else { Bad "$($e.file) ($($e.from)): $($d.text)" }
}
if ($right -eq $entries.Count) { Good "$right files" } else { Say "      $right of $($entries.Count) files right" }

Title 'Saving against x64'
# The same file, byte for byte; a lossy one may differ where a library's NEON code rounds in its own way: then its size and
# its pixels are held against those of x64's file, and a lossless one's pixels against x64's.
$saves = [IO.File]::ReadAllText((Join-Path $kit 'expected\saves.json')) | ConvertFrom-Json
$same = 0; $near = 0
foreach ($s in $saves) {
    $to = Join-Path $work ('save-' + $s.file); $what = "$($s.source) as $($s.file.Substring($s.source.Length + 1))"
    $r = Run $cli (@('encode', (Join-Path $samples $s.source), $to) + @($s.options)) 600
    if ($s.error) { if ($r.code -eq '1') { $same++ } else { Bad "$what`: x64 refuses it, here exit $($r.code) $($r.out)" }; continue }
    if ($r.code -ne '0') { Bad "$what`: exit $($r.code) $($r.out)"; continue }
    if ((Get-FileHash $to -Algorithm SHA256).Hash -eq $s.sha256) { $same++; Remove-Item $to; continue }
    $p = ((Run $cli @('hash', $to, '--cpu', '--no-igpu') 600).out -split "`r?`n")[-1] -split "`t"
    $size = '{0:+0.00;-0.00;0.00}% in size' -f (100.0 * ((Get-Item $to).Length - $s.bytes) / $s.bytes)
    if ($p[0] -eq $s.pixels) { $near++; Say "      $what`: other bytes ($size), the same pixels"; Remove-Item $to; continue }
    $b = Join-Path $kit "expected\saves\$($s.file)"
    if (-not (Test-Path $b)) { Bad "$what`: lossless, and other pixels than x64's file"; continue }
    $null = Run $cli @('dump', $to, (Join-Path $work 'here.raw'), '--cpu', '--no-igpu') 600
    $null = Run $cli @('dump', $b, (Join-Path $work 'x64.raw'), '--cpu', '--no-igpu') 600
    $d = Apart (Join-Path $work 'here.raw') (Join-Path $work 'x64.raw') $p[3] 2
    $line = "$what`: $size, $($d.text)"
    if ([Math]::Abs((Get-Item $to).Length - $s.bytes) -le 0.01 * $s.bytes -and $d.over -le 0.01) { $near++; Say "      $line" } else { Bad $line }
    Remove-Item $to
}
if ($same + $near -eq $saves.Count) { Good "$same of $($saves.Count) the same file or refusal, $near near enough" }

Title 'The same file ten times, on every thread'
# ARM64 may show one thread's writes to another in another order than x64: what a missing barrier breaks, it breaks now and
# then, in a few pixels. So any difference between two decodes is wrong, however small.
$steady = 0
$largest = @($entries | Where-Object { -not $_.error } | Group-Object { [IO.Path]::GetExtension($_.file) } | ForEach-Object { $_.Group | Sort-Object mb -Descending | Select-Object -First 1 })
foreach ($e in $largest) {
    $r = Run $cli (@('hash') + @((Join-Path $samples $e.file)) * 10 + @('--cpu', '--no-igpu')) 900
    $kinds = @($r.out -split "`r?`n" | ForEach-Object { ($_ -split "`t")[0] } | Group-Object)
    if ($r.code -eq '0' -and $kinds.Count -eq 1 -and $kinds[0].Count -eq 10) { $steady++ } else { Bad "$($e.file) ($($e.from)): exit $($r.code), $($kinds.Count) different results: $(($kinds | ForEach-Object { $_.Count }) -join ' + ')" }
}
if ($steady -eq $largest.Count) { Good "$steady files the same every time" } else { Say "      $steady of $($largest.Count) files the same every time" }

Title 'Files on the GPU against the CPU'
# What the viewer itself would do (--igpu-auto) and the integrated GPU asked for (--igpu), the pixels against the CPU's.
# How far apart they may be is what each path says of itself in src/codec: AV1, HEVC, HTJ2K and OpenEXR none; lossy JPEG
# XL 2 levels; a driver's JPEG engine has an IDCT of its own (Intel's 3 levels: 8 here for one not known yet). Camera RAW
# with its lens corrected on the GPU is up to 400 of 65535 off at edges on x64 too (expected\x64-report.txt): 1200 here. An
# X-Trans file is developed on the GPU, its colours matched to the camera's picture, which the CPU's way does not do: held
# against the x64 PC's GPU instead. Where two directions are as good as each other a GPU's rounding picks one, and a pixel
# is far off: of camera RAW, one sample in a thousand may be.
function Allowed([string]$file, [string]$decoder) {
    if ($decoder -match 'LibRaw') { return 1200 }
    if ($decoder -notmatch 'GPU|engine') { return 0 }
    if ($file -match 'jpe?g$|tif$') { return 8 }
    if ($file -match 'jxl$') { return 2 }
    return 0
}
$onGpu = 0; $say = $true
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
            # (Windows' renderer for ARM64, 10.0.26100, crashes itself on the colour HTJ2K shader, its largest: it zeroes its
            # own stack. Only a crash inside it is let pass, and only where it was asked for: Deneb does not use it.)
            if ($env:DENEB_IGPU_TEST -eq 'warp' -and $g.code -match ' in d3d10warp\.dll ') { Say "      $($e.file) $way`: Windows' renderer crashed: $($g.code)" }
            elseif ($way -eq '--igpu' -and $g.code -eq '1') { Say "      $($e.file) $way`: $($lines[-1])" } else { Bad "$($e.file) $way`: exit $($g.code) $($lines[-1])" }
            continue
        }
        $info = $lines[-1] -split "`t"
        # (asked for the GPU alone, Deneb's decoder said no; Windows' own, which knows some of the types too, opened it then)
        if ($way -eq '--igpu' -and $info[6] -eq 'Windows Imaging Component') { Say "      $($e.file) $way`: not on this GPU"; continue }
        $theirs = Join-Path $kit "expected\$($e.file).gpu.raw"
        if (Test-Path $theirs) { $b = $theirs } else { $null = Run $cli @('dump', $f, $b, '--cpu', '--no-igpu') 600 }
        $most = Allowed $e.file $info[6]
        $d = Apart $a $b $info[3] $most
        $line = "{0} {1}: {2}; {3}{4}" -f $e.file, $way, $info[6], $d.text, $(if (Test-Path $theirs) { ' (x64 GPU)' })
        # ("GPU Bayer" says how the window will draw it; here only its lens is corrected on the GPU, if it is: not the CPU's pixels)
        if ($info[6] -match 'GPU|engine' -and ($info[6] -notmatch 'GPU Bayer' -or $d.most -gt 0)) { $onGpu++ }
        if ($d.most -le $most -or ($info[6] -match 'LibRaw' -and $d.over -le 1e-3)) { Say "      $line" } else { Bad "$line ($most allowed)" }
    }
}

Say "      $onGpu decodes went to the GPU"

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

Title 'Upscaling (DenebUpscale.dll): its networks as compute shaders on this GPU'
# A view at 400 % drawn by the filter and by the network. The same program for x64, where it runs, draws it on the same GPU:
# what is left between the two is the shaders' input, which the processor makes ready.
$trace = Join-Path $env:TEMP 'deneb.log'
$e = $entries | Where-Object { -not $_.error -and $_.file -match '\.(jpg|png)$' -and $_.type -match '8' } | Sort-Object mb -Descending | Select-Object -First 1
$view = @((Join-Path $samples $e.file), '--size', '320x240', '--zoom', '4', '--upscale', '--log', '--status-panel', 'off')
function Upscaled([string]$exe, [string]$png) {
    if (Test-Path $trace) { Remove-Item $trace }
    $r = Run $exe ($view + @('--shot', $png)) 300
    $did = @(if (Test-Path $trace) { Get-Content $trace -Encoding UTF8 | Where-Object { $_ -match '(upscale .*(done|failed))|(upscale failed)|(upscale: )' } })
    return @{ code = $r.code; out = $r.out; lines = $did; done = [bool]($did -match 'upscale \d+x\d+ at .*: done') }
}
$here = Join-Path $report 'upscaled.png'
$r = Upscaled $deneb $here
$r.lines | ForEach-Object { Say "      $_" }
if ($r.code -ne '0' -or -not $r.done) { Bad "$($e.file): exit $($r.code) $($r.out)" }
else {
    Good "$($e.file) upscaled: report\upscaled.png"
    if ($emulates) {
        $there = Join-Path $work 'upscaled-x64.png'
        $x = Upscaled (Join-Path $kit 'x64\Deneb.exe') $there
        if ($x.code -eq '0' -and $x.done) {
            foreach ($p in $here, $there) { $null = Run $cli @('dump', $p, "$p.raw", '--cpu', '--no-igpu') }
            $d = Apart "$here.raw" "$there.raw" 'u8' 2
            Remove-Item "$here.raw"
            if ($d.over -le 0.001) { Good "as the x64 program draws it: $($d.text)" } else { Bad "other than the x64 program draws it: $($d.text)" }
        } else { Say "      the x64 program does not upscale here: exit $($x.code)" }
    }
}

if (-not $Quick) {
    Title 'Times (ms, best of 5: ARM64, the integrated GPU as the viewer uses it, x64 emulated)'
    foreach ($e in ($entries | Where-Object { -not $_.error } | Sort-Object mb -Descending | Group-Object { [IO.Path]::GetExtension($_.file) } | ForEach-Object { $_.Group[0] } | Sort-Object file)) {
        $f = Join-Path $samples $e.file
        $times = foreach ($w in @(@($cli, '--cpu', '--no-igpu'), @($cli, '--igpu-auto'), @($emulated, '--cpu', '--no-igpu'))) {
            if ($w[0] -eq $emulated -and -not $emulates) { '-'; continue }
            $r = Run $w[0] (@('bench', $f, '5') + $w[1..($w.Count - 1)]) 300
            if ($r.out -match 'best ([\d.]+) ms') { $Matches[1] } else { "($($r.code))" }
        }
        Say ("      {0,-10} {1,6} MB {2,-16} {3,9} {4,9} {5,9}" -f $e.file, $e.mb, $e.size, $times[0], $times[1], $times[2])
    }
    Title 'Saving: times (ms, best of 5, the encoder alone: ARM64, x64 emulated)'
    $largestSave = ($saves | Where-Object { -not $_.error } | Sort-Object bytes -Descending | Select-Object -First 1).source
    foreach ($s in ($saves | Where-Object { $_.source -eq $largestSave -and -not $_.error })) {
        $times = foreach ($c in $cli, $emulated) {
            if ($c -eq $emulated -and -not $emulates) { '-'; continue }
            $r = Run $c (@('encode', (Join-Path $samples $s.source), (Join-Path $work ('time-' + $s.file)), '--repeat=5') + @($s.options)) 600
            if ($r.out -match 'encode ([\d.]+) ms') { $Matches[1] } else { "($($r.code))" }
        }
        Say ("      {0,-22} {1,9} {2,9}" -f $s.file, $times[0], $times[1])
    }
    Title 'Start-up: the first picture (Deneb.exe --log, three times)'
    $trace = Join-Path $env:TEMP 'deneb.log'
    $first = $entries | Where-Object { $_.file -match '\.jpg$' -and -not $_.error } | Sort-Object mb -Descending | Select-Object -First 1
    for ($i = 1; $i -le 3; $i++) {
        if (Test-Path $trace) { Remove-Item $trace }
        $p = Start-Process $deneb -ArgumentList '--log', ('"' + (Join-Path $samples $first.file) + '"') -PassThru
        Start-Sleep -Seconds 4
        if ($p.HasExited) { Bad "Deneb.exe ended by itself: exit $($p.ExitCode)" } else { $null = $p.CloseMainWindow(); if (-not $p.WaitForExit(5000)) { $p.Kill(); Bad 'Deneb.exe did not close' } }
        if (Test-Path $trace) { Plain (Get-Content $trace -Raw -Encoding UTF8) | Set-Content (Join-Path $report "startup-$i.log") -Encoding UTF8 } else { Bad 'no deneb.log' }
    }
    Say "      the steps are in report\startup-*.log"
}

Title 'Result'
if ($script:bad) { Say "$($script:bad) BAD: see above" 'Red' }
elseif ($onGpu) { Good 'everything as on x64, the GPU within its limits; the window''s pictures are for the eye' }
else { Good 'everything as on x64 on the CPU; no file went to the GPU, so its paths are not tested' }
Remove-Item -Recurse -Force $work
$zip = Join-Path $kit 'report.zip'
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path $report -DestinationPath $zip
Write-Host "`nThe report: $zip"
exit [int]($script:bad -gt 0)
