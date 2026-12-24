# test_windows.ps1 - builds PTVST with the test host and runs the test groups
#
#   powershell -ExecutionPolicy Bypass -File C:\PTVST\sources\test_windows.ps1 [-Nur editor,state] [-NoBuild] [-Projekte <Ordner>]
#
# Groups: factory, process, state, editor, files, project, menu, screens, midi, song, link, hardware, lifetime. Output and editor
# screenshots (PNG) go to sources\build\test\out. The last line must read "N checks, all ok".
# files/project also read the real Tracker projects in -Projekte (default C:\tracker backup\Projects),
# only reading, never writing. Without that folder those parts are skipped.
# link runs the Tracker connection against a simulated Tracker; hardware only looks for a real one
# and never sends it anything. The firmware has its own test: tests\firmware_test.ps1 (emulator).
param([string]$Nur = '', [switch]$NoBuild, [string]$Projekte = 'C:\tracker backup\Projects')
$ErrorActionPreference = 'Stop'
$src = $PSScriptRoot
if (-not $NoBuild) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $src 'build_windows.ps1') -Tests
    if ($LASTEXITCODE -ne 0) { Write-Host 'build failed'; exit 1 }
}
$out = Join-Path $src 'build\test\out'
New-Item -ItemType Directory -Force $out | Out-Null
Get-ChildItem $out -Filter *.bmp -ErrorAction SilentlyContinue | Remove-Item -Force
$dll = Join-Path (Split-Path $src -Parent) 'PTVST.vst3\Contents\x86_64-win\PTVST.vst3'
$exe = Join-Path $src 'build\test\host_test.exe'
$args2 = @($dll, $out)
if ($Nur) { $args2 += $Nur }
$env:PTVST_LOG_DIR = Split-Path $out -Parent      # plugin log of the test run: build\test\ptvst.log
$env:PTVST_SETTINGS_DIR = Split-Path $out -Parent # settings.ini of the test run, not the user's
if (Test-Path -LiteralPath $Projekte) { $env:PTVST_TEST_PROJECTS = $Projekte }
& $exe @args2 | Tee-Object -FilePath (Join-Path $src 'build\test\test.log')
$code = $LASTEXITCODE

# BMP -> PNG for viewing
Add-Type -AssemblyName System.Drawing
Get-ChildItem $out -Filter *.bmp | ForEach-Object {
    $img = [System.Drawing.Image]::FromFile($_.FullName)
    $img.Save([IO.Path]::ChangeExtension($_.FullName, '.png'), [System.Drawing.Imaging.ImageFormat]::Png)
    $img.Dispose()
    Remove-Item $_.FullName -Force
}
exit $code
