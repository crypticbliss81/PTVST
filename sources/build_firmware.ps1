# build_firmware.ps1 - builds the Tracker firmware with VST mode (CE for the Original Tracker)
#
#   powershell -ExecutionPolicy Bypass -File C:\PTVST\sources\build_firmware.ps1 [-Clean]
#
# Sources: sources\firmware\tracker-ce (a copy of the Polyend Tracker Community Edition, MIT,
# with VST mode added). Built with its own makefiles, tools only from sources\toolchain:
#   GNU Arm Embedded Toolchain 10.3-2021.10, BusyBox-w32 (sh, find, cp ...), mingw32-make (llvm-mingw).
# Result: sources\build\firmware\PolyendTracker_VST_<version>.ptf, copied to C:\PTVST\Firmware. That is an update file for the
# Tracker's own bootloader (copy it to /Firmware on the card, update from the Tracker's menu).
# Never flash it any other way. Test it in the PT Emulator first.
param([switch]$Clean)
$ErrorActionPreference = 'Stop'
$tc = "$PSScriptRoot\toolchain"
$gcc = "$tc\gcc-arm-none-eabi-10.3-2021.10\bin"
$busybox = "$tc\busybox"
$make = Get-ChildItem "$tc\llvm-mingw-*\bin\mingw32-make.exe" | Select-Object -First 1
$ce = "$PSScriptRoot\firmware\tracker-ce"
foreach ($need in "$gcc\arm-none-eabi-gcc.exe", "$busybox\busybox.exe", $make.FullName) {
    if (-not (Test-Path $need)) { throw "missing: $need" }
}
# The makefiles call Unix tools by name; BusyBox provides them as links in its own folder.
if (-not (Test-Path "$busybox\bin\sh.exe")) {
    New-Item -ItemType Directory -Force "$busybox\bin" | Out-Null
    & "$busybox\busybox.exe" --install "$busybox\bin"
}
# BusyBox first: Windows has a find.exe of its own that does something else.
$env:PATH = "$busybox\bin;$gcc;$($make.DirectoryName);$env:SystemRoot\System32"
$toolchain = ($gcc -replace '\\', '/') + '/arm-none-eabi-'
$jobs = [Environment]::ProcessorCount
if ($Clean) {
    & $make.FullName -C $ce clean TOOLCHAIN=$toolchain | Out-Host
}
& $make.FullName -C $ce original TOOLCHAIN=$toolchain NPROC=$jobs
if ($LASTEXITCODE -ne 0) { throw 'the firmware build failed' }
$out = "$PSScriptRoot\build\firmware"
New-Item -ItemType Directory -Force $out | Out-Null
$ptf = Get-ChildItem "$ce\build\PolyendTracker_*.ptf" | Sort-Object LastWriteTime | Select-Object -Last 1
# "VST" instead of "CE" keeps it apart from an official CE of the same version and from the "_EP"
# build of the PT Emulator. The Tracker lists only names that start with "PolyendTrac" and end with
# ".ptf", and the bootloader takes at most 31 characters.
$name = ($ptf.BaseName -replace '^PolyendTracker_CE_', 'PolyendTracker_VST_') + '.ptf'
if (-not $name.StartsWith('PolyendTrac')) { throw "unexpected firmware name $name" }
if ($name.Length -gt 31) { throw "$name is longer than the 31 characters the bootloader takes" }
Copy-Item $ptf.FullName "$out\$name" -Force
# The file to put onto the Tracker's card also sits at the top: C:\PTVST\Firmware (only the newest).
$top = Join-Path (Split-Path $PSScriptRoot -Parent) 'Firmware'
New-Item -ItemType Directory -Force $top | Out-Null
Get-ChildItem $top -Filter 'PolyendTracker_VST_*.ptf' | Where-Object { $_.Name -ne $name } | Remove-Item -Force
Copy-Item $ptf.FullName "$top\$name" -Force
Write-Output "Built $out\$name (copy in $top)"
