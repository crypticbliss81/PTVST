# Local PTVST update packages. No separate executable is needed.
# Create: .\patcher.ps1 -Package <folder> -CreatePackage -Files 'sources/src/model.cpp', ...
# Apply:  .\patcher.ps1 -Package <folder> [-WhatIf]
[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [Parameter(Mandatory = $true)][string]$Package,
    [switch]$CreatePackage,
    [string[]]$Files
)
$ErrorActionPreference = 'Stop'
$projectRoot = [IO.Path]::GetFullPath((Split-Path $PSScriptRoot -Parent))
$packageRoot = [IO.Path]::GetFullPath($Package)

function Resolve-PtvstFile([string]$Relative) {
    if ([string]::IsNullOrWhiteSpace($Relative) -or [IO.Path]::IsPathRooted($Relative)) {
        throw 'Package entries must be relative paths.'
    }
    $normal = $Relative.Replace('\', '/')
    if ($normal -match '(^|/)\.\.?(/|$)' -or $normal.Contains(':')) { throw 'Invalid package path.' }
    if ($normal -notmatch '^(sources/(src|licenses)/|sources/[^/]+\.ps1$|PTVST\.vst3/Contents/|README\.md$|handoff\.md$|sources/ROADMAP\.md$)') {
        throw "Unsupported project file: $Relative"
    }
    $full = [IO.Path]::GetFullPath((Join-Path $projectRoot $normal))
    if (!$full.StartsWith($projectRoot + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Path is outside the project.'
    }
    return $full
}

if ($CreatePackage) {
    if (!$Files.Count) { throw 'Specify the files to include with -Files.' }
    if (Test-Path -LiteralPath $packageRoot) { throw 'The package folder already exists.' }
    foreach ($entry in $Files) {
        $source = Resolve-PtvstFile $entry
        if (!(Test-Path -LiteralPath $source -PathType Leaf)) { throw "File not found: $entry" }
    }
    if ($PSCmdlet.ShouldProcess($packageRoot, 'Create update package')) {
        New-Item -ItemType Directory -Path $packageRoot | Out-Null
        foreach ($entry in $Files) {
            $source = Resolve-PtvstFile $entry
            $dest = Join-Path (Join-Path $packageRoot 'files') $entry
            New-Item -ItemType Directory -Force -Path (Split-Path $dest -Parent) | Out-Null
            Copy-Item -LiteralPath $source -Destination $dest
        }
        @{ format = 1; files = @($Files) } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $packageRoot 'manifest.json') -Encoding UTF8
    }
    return
}

$manifest = Get-Content -LiteralPath (Join-Path $packageRoot 'manifest.json') -Raw | ConvertFrom-Json
if ($manifest.format -ne 1 -or !$manifest.files.Count) { throw 'Invalid package manifest.' }
$entries = @($manifest.files | Select-Object -Unique)
if ($entries.Count -ne $manifest.files.Count) { throw 'Duplicate package entries.' }
foreach ($entry in $entries) {
    $null = Resolve-PtvstFile $entry
    if (!(Test-Path -LiteralPath (Join-Path (Join-Path $packageRoot 'files') $entry) -PathType Leaf)) {
        throw "Package file not found: $entry"
    }
}
if ($PSCmdlet.ShouldProcess($projectRoot, 'Apply package and back up existing files')) {
    $backup = Join-Path $projectRoot ('sources/backup/patch_' + (Get-Date -Format 'yyyyMMdd_HHmmss_fff'))
    New-Item -ItemType Directory -Path $backup | Out-Null
    $saved = @()
    foreach ($entry in $entries) {
        $dest = Resolve-PtvstFile $entry
        if (Test-Path -LiteralPath $dest -PathType Leaf) {
            $old = Join-Path (Join-Path $backup 'files') $entry
            New-Item -ItemType Directory -Force -Path (Split-Path $old -Parent) | Out-Null
            Copy-Item -LiteralPath $dest -Destination $old
            $saved += $entry
        }
    }
    @{ format = 1; files = @($saved) } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $backup 'manifest.json') -Encoding UTF8
    foreach ($entry in $entries) {
        $dest = Resolve-PtvstFile $entry
        New-Item -ItemType Directory -Force -Path (Split-Path $dest -Parent) | Out-Null
        Copy-Item -LiteralPath (Join-Path (Join-Path $packageRoot 'files') $entry) -Destination $dest -Force
    }
    Write-Output "Update applied. Previous files are in $backup"
}
