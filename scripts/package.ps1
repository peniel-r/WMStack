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
    $buildArgs = @('build', '-Drelease=true', "-Doptimize=$Optimize", "-Dsanitize=$($Sanitize.ToString().ToLowerInvariant())", '--prefix', $stage)
    if ($Target) { $buildArgs += "-Dtarget=$Target" }
    Write-Host '==> Zig build (release)' -ForegroundColor Cyan
    & $zig @buildArgs
    if ($LASTEXITCODE -ne 0) { throw "zig build failed ($LASTEXITCODE)." }
    $version = ([regex]::Match((Get-Content build.zig.zon -Raw), '\.version\s*=\s*"([^"]+)"')).Groups[1].Value
    $arch = if ($Target -match '^aarch64') { 'aarch64' } else { 'x86_64' }
    $name = "wmstack-$version-windows-$arch"
    $pkg = Join-Path $stage $name
    New-Item -ItemType Directory $pkg | Out-Null
    Copy-Item (Join-Path $stage 'bin/wmstack.exe') $pkg
    if (Test-Path (Join-Path $stage 'bin/wmstackc.exe')) {
        Copy-Item (Join-Path $stage 'bin/wmstackc.exe') $pkg
    }
    Copy-Item (Join-Path $stage 'bin/icons') $pkg -Recurse
    Set-Content (Join-Path $pkg 'VERSION') $version
    foreach ($f in 'README.md', 'LICENSE') { Copy-Item $f $pkg }
    # Example config (installed by zig build), third-party licenses, and optional integrations
    Copy-Item (Join-Path $stage 'wmstack.example.toml') $pkg
    Copy-Item (Join-Path $stage 'licenses') $pkg -Recurse
    if (Test-Path (Join-Path $project 'integrations')) {
        Copy-Item (Join-Path $project 'integrations') $pkg -Recurse
    }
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
            if (($p -split ';') -notcontains $dest) {
                $newPath = if ([string]::IsNullOrEmpty($p)) { $dest } else { "$($p.TrimEnd(';'));$dest" }
                [Environment]::SetEnvironmentVariable('Path', $newPath, 'User')
                Write-Host "==> Added $dest to user PATH" -ForegroundColor Green
            }
        }
        if (-not $NoShortcut) {
            $programs = [Environment]::GetFolderPath('Programs')
            $lnk = Join-Path $programs 'WMStack.lnk'
            $shell = New-Object -ComObject WScript.Shell
            try {
                $shortcut = $shell.CreateShortcut($lnk)
                $shortcut.TargetPath = Join-Path $dest 'wmstack.exe'
                $shortcut.WorkingDirectory = $dest
                $shortcut.Description = 'WMStack zone-based stacking window manager'
                $shortcut.Save()
            } finally {
                [void][Runtime.InteropServices.Marshal]::ReleaseComObject($shell)
            }
            Write-Host "==> Created Start menu shortcut $lnk" -ForegroundColor Green
        }
        Write-Host "==> Installed to $dest" -ForegroundColor Green
    }
} finally {
    Remove-Item $stage -Recurse -Force -ErrorAction Ignore
}

