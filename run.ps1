<#
.SYNOPSIS
    Build (unless -NoBuild) and run WMStack. Requires Zig 0.17.1.
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'ReleaseSafe', 'ReleaseFast', 'ReleaseSmall')]
    [string] $Optimize = 'ReleaseFast',
    [string] $BuildDir = 'zig-out',
    [string] $ZigPath,
    [switch] $NoBuild
)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
if (-not $NoBuild) {
    & (Join-Path $PSScriptRoot 'build.ps1') -Optimize $Optimize -BuildDir $BuildDir -ZigPath:$ZigPath
}
$exe = Join-Path (Resolve-Path $BuildDir) 'bin/wmstack.exe'
if (-not (Test-Path $exe)) { throw "Not found: $exe (build first)." }
& $exe
