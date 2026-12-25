# build_windows.ps1 - builds PTVST.vst3 (and with -Tests the test host)
#
#   powershell -ExecutionPolicy Bypass -File C:\PTVST\sources\build_windows.ps1 [-Tests] [-DebugBuild]
#
# Compiler: llvm-mingw from sources\toolchain (nothing installed). Static C++ runtime,
# the plugin needs only Windows system DLLs. Result: C:\PTVST\PTVST.vst3 (VST3 bundle).
# and a copy of the plugin file alone, C:\PTVST\PTVST_<version>.vst3 (not with -DebugBuild).
param([switch]$Tests, [switch]$DebugBuild, [switch]$NoStandalone, [string]$ExePath)
$ErrorActionPreference = 'Stop'

$src = $PSScriptRoot
$root = Split-Path $src -Parent
$tc = Join-Path $src 'toolchain\llvm-mingw-20261202-ucrt-x86_64\bin'
$cxx = Join-Path $tc 'x86_64-w64-mingw32-clang++.exe'
$obj = Join-Path $src 'build\obj'
New-Item -ItemType Directory -Force $obj | Out-Null

$flags = @('-std=c++17', '-Wall', '-Wextra', '-Wshadow', '-DUNICODE', '-D_UNICODE', '-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX')
if ($DebugBuild) { $flags += @('-O0', '-g') } else { $flags += @('-O2') }

# ---- compile ----
# src: plugin and shared code. standalone: only for PTVST.exe (asio_host.c also for the test host).
$cc = Join-Path $tc 'x86_64-w64-mingw32-clang.exe'
$sources = @(Get-ChildItem (Join-Path $src 'src') -Filter *.cpp) + @(Get-ChildItem (Join-Path $src 'standalone') -File | Where-Object { $_.Extension -in '.c', '.cpp' })
$appOnly = @()
$objs = @()
$warn = 0
$jobs = @()
foreach ($s in $sources) {
    $own = $s.DirectoryName -like '*standalone'
    $o = Join-Path $obj ($(if ($own) { 'app_' }) + $s.BaseName + '.o')
    if ($own) { $appOnly += $o } else { $objs += $o }
    $comp = $cxx; $fl = $flags
    if ($s.Extension -eq '.c') { $comp = $cc; $fl = @('-std=c11') + ($flags | Where-Object { $_ -notlike '-std=*' }) }
    $jobs += Start-Job -ScriptBlock {
        param($cxx, $flags, $in, $out)
        $r = & $cxx @flags -c $in -o $out 2>&1 | Out-String
        [pscustomobject]@{ File = $in; Code = $LASTEXITCODE; Out = $r }
    } -ArgumentList $comp, $fl, $s.FullName, $o
}
$failed = $false
foreach ($j in $jobs) {
    $r = Receive-Job $j -Wait
    Remove-Job $j
    if ($r.Out.Trim()) { Write-Host $r.Out.Trim() }
    if ($r.Out -match 'warning:') { $warn += ([regex]::Matches($r.Out, 'warning:')).Count }
    if ($r.Code -ne 0) { $failed = $true; Write-Host "FAILED: $($r.File)" -ForegroundColor Red }
}
if ($failed) { exit 1 }

# ---- link the bundle ----
$bundle = Join-Path $root 'PTVST.vst3'
$bin = Join-Path $bundle 'Contents\x86_64-win'
New-Item -ItemType Directory -Force $bin, (Join-Path $bundle 'Contents\Resources') | Out-Null
$dll = Join-Path $bin 'PTVST.vst3'
$ldflags = @('-shared', '-static', '-Wl,--no-insert-timestamp')
if (-not $DebugBuild) { $ldflags += '-s' }
$libs = @('-luser32', '-lgdi32', '-lmsimg32', '-lole32', '-lshell32', '-luuid', '-lwinmm', '-lcomdlg32', '-lshlwapi')
$out = & $cxx @ldflags @objs -o $dll @libs 2>&1 | Out-String
if ($out.Trim()) { Write-Host $out.Trim() }
if ($LASTEXITCODE -ne 0) { Write-Host 'LINK FAILED' -ForegroundColor Red; exit 1 }
if ($out -match 'warning:') { $warn += ([regex]::Matches($out, 'warning:')).Count }
Copy-Item (Join-Path $src 'licenses\*') (Join-Path $bundle 'Contents\Resources') -Force

# The plugin also as a single file with its version in the name, to keep or pass on. Older versions stay.
$version = [regex]::Match([IO.File]::ReadAllText((Join-Path $src 'src\version.h')), 'PTVST_VERSION "([\d.]+)"').Groups[1].Value
if (-not $version) { Write-Host 'NO VERSION in version.h' -ForegroundColor Red; exit 1 }
$single = Join-Path $root "PTVST_$version.vst3"
if (-not $DebugBuild) { Copy-Item -LiteralPath $dll -Destination $single -Force }

# The standalone host shares the editor, transport, audio engine and project code.
if (-not $NoStandalone) {
$appObjs = $objs | Where-Object { (Split-Path $_ -Leaf) -ne 'plugin.o' }
$exe = if ($ExePath) { $ExePath } else { Join-Path $root 'PTVST.exe' }   # -ExePath: while the usual one is running
$res = Join-Path $obj 'app_icon.o'
$out = & (Join-Path $tc 'x86_64-w64-mingw32-windres.exe') "-DPTVST_NUMBERS=$($version.Replace('.', ',')),0" -I (Join-Path $src 'standalone') (Join-Path $src 'standalone\ptvst.rc') -o $res 2>&1 | Out-String
if ($out.Trim()) { Write-Host $out.Trim() }
if ($LASTEXITCODE -ne 0) { Write-Host 'RESOURCE FAILED' -ForegroundColor Red; exit 1 }
$out = & $cxx @flags -static -municode -mwindows '-Wl,--no-insert-timestamp' @appOnly @appObjs $res -o $exe @libs -lavrt -ladvapi32 2>&1 | Out-String
if ($out.Trim()) { Write-Host $out.Trim() }
if ($LASTEXITCODE -ne 0) { Write-Host 'STANDALONE LINK FAILED' -ForegroundColor Red; exit 1 }
if ($out -match 'warning:') { $warn += ([regex]::Matches($out, 'warning:')).Count }
}

# ---- test host ----
if ($Tests) {
    $th = Join-Path $src 'build\test\host_test.exe'
    New-Item -ItemType Directory -Force (Split-Path $th) | Out-Null
    # links the objects compiled above (same flags)
    $tsrc = @(Join-Path $src 'tests\host_test.cpp')
    foreach ($n in 'model', 'ce_format', 'project_io', 'tracker_link', 'screens', 'song_screen', 'project_export', 'module_import', 'midi_import', 'recorder', 'sample_edit', 'audio_engine', 'app_asio_host') { $tsrc += Join-Path $obj ($n + '.o') }
    $out = & $cxx @flags -static @tsrc -o $th -luser32 -lgdi32 -lole32 -lshell32 -luuid -lwinmm 2>&1 | Out-String
    if ($out.Trim()) { Write-Host $out.Trim() }
    if ($LASTEXITCODE -ne 0) { Write-Host 'TEST BUILD FAILED' -ForegroundColor Red; exit 1 }
    if ($out -match 'warning:') { $warn += ([regex]::Matches($out, 'warning:')).Count }
}

$size = [math]::Round((Get-Item $dll).Length / 1KB)
Write-Host "built $dll ($size KB), $warn warnings"
if (-not $DebugBuild) { Write-Host "copied to $single" }
if (-not $NoStandalone) { Write-Host "built $exe" }
