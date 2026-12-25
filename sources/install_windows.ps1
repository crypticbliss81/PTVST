# install_windows.ps1 - copies C:\PTVST\PTVST.vst3 to C:\Program Files\Common Files\VST3
#
#   powershell -ExecutionPolicy Bypass -File C:\PTVST\sources\install_windows.ps1
#
# Needs administrator rights: Windows asks (UAC). Close the DAW first, a loaded plugin
# cannot be replaced. The installed plugin logs to %LOCALAPPDATA%\PTVST\ptvst.log.
$ErrorActionPreference = 'Stop'
$bundle = Join-Path (Split-Path $PSScriptRoot -Parent) 'PTVST.vst3'
$dest = 'C:\Program Files\Common Files\VST3'
# PTVST_<version>.vst3 inside the installed bundle goes away first: the DAW would load that one instead.
$old = Join-Path $dest "PTVST.vst3\Contents\x86_64-win\PTVST_*.vst3"
$cmd = "if (Test-Path '$old') { Remove-Item -Path '$old' -Force -ErrorAction Stop }; Copy-Item -LiteralPath '$bundle' -Destination '$dest\' -Recurse -Force"
$p = Start-Process powershell -Verb RunAs -Wait -PassThru -ArgumentList '-NoProfile', '-Command', $cmd
$src = Get-Item (Join-Path $bundle 'Contents\x86_64-win\PTVST.vst3')
$dst = Get-Item (Join-Path $dest 'PTVST.vst3\Contents\x86_64-win\PTVST.vst3') -ErrorAction SilentlyContinue
if ($p.ExitCode -eq 0 -and $dst -and $dst.Length -eq $src.Length -and $dst.LastWriteTime -ge $src.LastWriteTime) {
    Write-Host "installed to $dest\PTVST.vst3"
} else {
    Write-Host 'install FAILED (DAW still open, or UAC declined?)' -ForegroundColor Red
    exit 1
}
