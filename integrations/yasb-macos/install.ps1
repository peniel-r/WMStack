<#
.SYNOPSIS
    Install or switch the WMStack macOS Monochrome skin for YASB v2.1+.
.PARAMETER Theme
    Visual preset to apply: 'Dark' (translucent dark macOS glass, default),
    'Light' (translucent light silver frost), or 'NotchBlack' (opaque pure black bar).
.PARAMETER YasbConfigDir
    Target YASB configuration directory. Defaults to "$env:USERPROFILE\.config\yasb".
.PARAMETER WMStackPath
    Optional explicit path to wmstack.exe if it is not on PATH.
.PARAMETER NoBackup
    Skip backing up existing config.yaml and styles.css before installing.
.PARAMETER NoReload
    Do not run `yasbc reload` after writing files.
.PARAMETER RestoreLatestBackup
    Restore the most recent backup from <YasbConfigDir>\backups.
.EXAMPLE
    pwsh -File ./integrations/yasb-macos/install.ps1
    pwsh -File ./integrations/yasb-macos/install.ps1 -Theme Light
    pwsh -File ./integrations/yasb-macos/install.ps1 -RestoreLatestBackup
#>
[CmdletBinding()]
param(
    [ValidateSet('Dark', 'Light', 'NotchBlack')]
    [string] $Theme = 'Dark',
    [string] $YasbConfigDir = (Join-Path $env:USERPROFILE '.config\yasb'),
    [string] $WMStackPath,
    [switch] $NoBackup,
    [switch] $NoReload,
    [switch] $RestoreLatestBackup
)

$ErrorActionPreference = 'Stop'
$skinDir = $PSScriptRoot
$repoRoot = Split-Path -Parent (Split-Path -Parent $skinDir)

if ($RestoreLatestBackup) {
    $backupRoot = Join-Path $YasbConfigDir 'backups'
    if (-not (Test-Path $backupRoot)) {
        throw "No backups folder found at $backupRoot."
    }
    $latest = Get-ChildItem -Path $backupRoot -Directory | Sort-Object Name -Descending | Select-Object -First 1
    if (-not $latest) {
        throw "No backup snapshots found in $backupRoot."
    }
    foreach ($file in @('config.yaml', 'styles.css')) {
        $src = Join-Path $latest.FullName $file
        if (Test-Path $src) {
            Copy-Item -Path $src -Destination (Join-Path $YasbConfigDir $file) -Force
        }
    }
    Write-Host "==> Restored YASB config from $($latest.FullName)" -ForegroundColor Green
    if (-not $NoReload) {
        $yasbc = Get-Command yasbc.exe -ErrorAction SilentlyContinue
        if ($yasbc -and (Get-Process yasb -ErrorAction SilentlyContinue)) {
            & $yasbc.Source reload | Out-Null
        }
    }
    return
}

# Resolve wmstack.exe and wmstackc.exe if not already on PATH
$wmCmd = 'wmstack.exe'
$wmcCmd = 'wmstackc.exe'
if ($WMStackPath) {
    $resolved = (Resolve-Path $WMStackPath).Path
    $wmCmd = $resolved -replace '\\', '/'
    $siblingCtl = Join-Path (Split-Path -Parent $resolved) 'wmstackc.exe'
    if (Test-Path $siblingCtl) {
        $wmcCmd = $siblingCtl -replace '\\', '/'
    }
} else {
    if (-not (Get-Command wmstack.exe -ErrorAction SilentlyContinue)) {
        foreach ($c in @((Join-Path $env:LOCALAPPDATA 'Programs\wmstack\wmstack.exe'), (Join-Path $repoRoot 'zig-out\bin\wmstack.exe'))) {
            if (Test-Path $c) { $wmCmd = $c -replace '\\', '/'; break }
        }
    }
    if (-not (Get-Command wmstackc.exe -ErrorAction SilentlyContinue)) {
        foreach ($c in @((Join-Path $env:LOCALAPPDATA 'Programs\wmstack\wmstackc.exe'), (Join-Path $repoRoot 'zig-out\bin\wmstackc.exe'))) {
            if (Test-Path $c) { $wmcCmd = $c -replace '\\', '/'; break }
        }
    }
}

if (-not (Test-Path $YasbConfigDir)) {
    New-Item -ItemType Directory -Path $YasbConfigDir -Force | Out-Null
}

$destConfig = Join-Path $YasbConfigDir 'config.yaml'
$destStyles = Join-Path $YasbConfigDir 'styles.css'

if (-not $NoBackup -and ((Test-Path $destConfig) -or (Test-Path $destStyles))) {
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $backupDir = Join-Path $YasbConfigDir "backups\backup-$stamp"
    New-Item -ItemType Directory -Path $backupDir -Force | Out-Null
    if (Test-Path $destConfig) { Copy-Item -Path $destConfig -Destination (Join-Path $backupDir 'config.yaml') -Force }
    if (Test-Path $destStyles) { Copy-Item -Path $destStyles -Destination (Join-Path $backupDir 'styles.css') -Force }
    Write-Host "==> Backed up previous YASB config to $backupDir" -ForegroundColor Cyan
}

# Read base config & styles
$configText = [System.IO.File]::ReadAllText((Join-Path $skinDir 'config.yaml'), [System.Text.Encoding]::UTF8)
$stylesText = [System.IO.File]::ReadAllText((Join-Path $skinDir 'styles.css'), [System.Text.Encoding]::UTF8)

if ($wmcCmd -ne 'wmstackc.exe') {
    $quotedCtl = if ($wmcCmd -match '\s') { "`"$wmcCmd`"" } else { $wmcCmd }
    $configText = $configText.Replace('wmstackc.exe', $quotedCtl)
}
if ($wmCmd -ne 'wmstack.exe') {
    $quoted = if ($wmCmd -match '\s') { "`"$wmCmd`"" } else { $wmCmd }
    $configText = $configText.Replace('wmstack.exe', $quoted)
}

$presetFile = switch ($Theme) {
    'Dark'       { Join-Path $skinDir 'themes\dark-glass.css' }
    'Light'      { Join-Path $skinDir 'themes\light-frost.css' }
    'NotchBlack' { Join-Path $skinDir 'themes\notch-black.css' }
}
$presetRoot = [System.IO.File]::ReadAllText($presetFile, [System.Text.Encoding]::UTF8).Trim()

# Swap the leading :root { ... } block in styles.css with the chosen theme preset
$rootRegex = [regex]'(?s):root\s*\{.*?\}'
$stylesOut = $rootRegex.Replace($stylesText, $presetRoot, 1)

if ($Theme -eq 'Light') {
    $configText = $configText.Replace('dark_mode: true', 'dark_mode: false')
    $configText = $configText.Replace('border_color: "#38383C"', 'border_color: "#CECED4"')
}

$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($destConfig, $configText, $utf8NoBom)
[System.IO.File]::WriteAllText($destStyles, $stylesOut, $utf8NoBom)

Write-Host "==> Installed WMStack macOS Monochrome skin ($Theme) to $YasbConfigDir" -ForegroundColor Green

if (-not $NoReload) {
    $yasbc = Get-Command yasbc.exe -ErrorAction SilentlyContinue
    if ($yasbc -and (Get-Process yasb -ErrorAction SilentlyContinue)) {
        & $yasbc.Source reload | Out-Null
        Write-Host "==> Reloaded running YASB instance" -ForegroundColor Green
    }
}
