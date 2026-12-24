# build_windows.ps1 - builds PTVST.vst3 (and with -Tests the test host)
#
#   powershell -ExecutionPolicy Bypass -File C:\PTVST\sources\build_windows.ps1 [-Tests] [-DebugBuild]
#
# Compiler: llvm-mingw from sources\toolchain (nothing installed). Static C++ runtime,
# the plugin needs only Windows system DLLs. Result: C:\PTVST\PTVST.vst3 (VST3 bundle).
param([switch]$Tests, [switch]$DebugBuild, [switch]$NoStandalone)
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
$sources = Get-ChildItem (Join-Path $src 'src') -Filter *.cpp
$objs = @()
$warn = 0
$jobs = @()
foreach ($s in $sources) {
    $o = Join-Path $obj ($s.BaseName + '.o')
    $objs += $o
    $jobs += Start-Job -ScriptBlock {
        param($cxx, $flags, $in, $out)
        $r = & $cxx @flags -c $in -o $out 2>&1 | Out-String
        [pscustomobject]@{ File = $in; Code = $LASTEXITCODE; Out = $r }
    } -ArgumentList $cxx, $flags, $s.FullName, $o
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
$libs = @('-luser32', '-lgdi32', '-lmsimg32', '-lole32', '-lshell32', '-luuid', '-lwinmm', '-lcomdlg32')
$out = & $cxx @ldflags @objs -o $dll @libs 2>&1 | Out-String
if ($out.Trim()) { Write-Host $out.Trim() }
if ($LASTEXITCODE -ne 0) { Write-Host 'LINK FAILED' -ForegroundColor Red; exit 1 }
if ($out -match 'warning:') { $warn += ([regex]::Matches($out, 'warning:')).Count }
Copy-Item (Join-Path $src 'licenses\*') (Join-Path $bundle 'Contents\Resources') -Force

# The standalone host shares the editor, transport, audio engine and project code.
if (-not $NoStandalone) {
$appObjs = $objs | Where-Object { (Split-Path $_ -Leaf) -ne 'plugin.o' }
$exe = Join-Path $root 'PTVST.exe'
$out = & $cxx @flags -static -municode -mwindows '-Wl,--no-insert-timestamp' (Join-Path $src 'standalone\main.cpp') @appObjs -o $exe @libs 2>&1 | Out-String
if ($out.Trim()) { Write-Host $out.Trim() }
if ($LASTEXITCODE -ne 0) { Write-Host 'STANDALONE LINK FAILED' -ForegroundColor Red; exit 1 }
if ($out -match 'warning:') { $warn += ([regex]::Matches($out, 'warning:')).Count }
}

# ---- test host ----
if ($Tests) {
    $th = Join-Path $src 'build\test\host_test.exe'
    New-Item -ItemType Directory -Force (Split-Path $th) | Out-Null
    $tsrc = @((Join-Path $src 'tests\host_test.cpp'), (Join-Path $src 'src\model.cpp'),
              (Join-Path $src 'src\ce_format.cpp'), (Join-Path $src 'src\project_io.cpp'),
              (Join-Path $src 'src\tracker_link.cpp'), (Join-Path $src 'src\screens.cpp'))
    $out = & $cxx @flags -static @tsrc -o $th -luser32 -lgdi32 -lole32 -lshell32 -luuid -lwinmm 2>&1 | Out-String
    if ($out.Trim()) { Write-Host $out.Trim() }
    if ($LASTEXITCODE -ne 0) { Write-Host 'TEST BUILD FAILED' -ForegroundColor Red; exit 1 }
    if ($out -match 'warning:') { $warn += ([regex]::Matches($out, 'warning:')).Count }
}

$size = [math]::Round((Get-Item $dll).Length / 1KB)
Write-Host "built $dll ($size KB), $warn warnings"
if (-not $NoStandalone) { Write-Host "built $exe" }
