<#
.SYNOPSIS
    Build WMStack and package it as dist\wmstack-<version>-windows-<arch>.zip (+ .sha256).
#>
[CmdletBinding()]
param(
    [string] $Target,
    [string] $OutputDir,
    [ValidateSet('Debug', 'ReleaseSafe', 'ReleaseFast', 'ReleaseSmall')]
    [string] $Optimize = 'ReleaseFast',
    [bool] $Sanitize = $false,
    [string] $ZigPath,
    [switch] $Install,
    [string] $InstallDir,
    [switch] $NoPath,
    [switch] $NoShortcut
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$project = Split-Path -Parent $PSScriptRoot
if (-not $OutputDir) { $OutputDir = Join-Path $project 'dist' }
$OutputDir = [IO.Path]::GetFullPath($OutputDir)
Set-Location $project
. (Join-Path $project 'build-support/zig.ps1')
$zig = Resolve-WMStackZig -Project $project -ZigPath $ZigPath
New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
$stage = Join-Path $OutputDir ('.wmstack-stage-' + [guid]::NewGuid().ToString('N'))
try {
    $args = @('build', '-Drelease=true', "-Doptimize=$Optimize", "-Dsanitize=$($Sanitize.ToString().ToLowerInvariant())", '--prefix', $stage)
    if ($Target) { $args += "-Dtarget=$Target" }
    Write-Host '==> Zig build (release)' -ForegroundColor Cyan
    & $zig @args
    if ($LASTEXITCODE -ne 0) { throw "zig build failed ($LASTEXITCODE)." }
    $version = ([regex]::Match((Get-Content build.zig.zon -Raw), '\.version\s*=\s*"([^"]+)"')).Groups[1].Value
    $arch = if ($Target -match '^aarch64') { 'aarch64' } else { 'x86_64' }
    $name = "wmstack-$version-windows-$arch"
    $pkg = Join-Path $stage $name
    New-Item -ItemType Directory $pkg | Out-Null
    Copy-Item (Join-Path $stage 'bin/wmstack.exe') $pkg
    Set-Content (Join-Path $pkg 'VERSION') $version
    foreach ($f in 'README.md', 'LICENSE') { Copy-Item $f $pkg }
    $zip = Join-Path $OutputDir "$name.zip"
    Remove-Item $zip -ErrorAction Ignore
    Compress-Archive -Path $pkg -DestinationPath $zip
    $hash = ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([IO.File]::ReadAllBytes($zip))) -replace '-','').ToLowerInvariant()
    "$hash  $name.zip" | Set-Content "$zip.sha256"
    Write-Host "==> Wrote $zip" -ForegroundColor Green
    if ($Install) {
        $dest = if ($InstallDir) { $InstallDir } else { Join-Path $env:LOCALAPPDATA 'Programs\wmstack' }
        New-Item -ItemType Directory $dest -Force | Out-Null
        Copy-Item (Join-Path $pkg '*') $dest -Recurse -Force
        if (-not $NoPath) {
            $p = [Environment]::GetEnvironmentVariable('Path', 'User')
            if (($p -split ';') -notcontains $dest) { [Environment]::SetEnvironmentVariable('Path', "$p;$dest", 'User') }
        }
        Write-Host "==> Installed to $dest" -ForegroundColor Green
    }
} finally {
    Remove-Item $stage -Recurse -Force -ErrorAction Ignore
}

