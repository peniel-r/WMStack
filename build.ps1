<#
.SYNOPSIS
    Build wmstack using Zig 0.17.1 (Git is optional).
.PARAMETER Release
    Build and validate a release zip and SHA256 file in dist.
.PARAMETER Install
    Build the release package (as -Release) and copy it to -InstallDir, add that folder to the
    user PATH and create a Start menu shortcut.
.PARAMETER InstallDir
    Install location for -Install. Defaults to %LOCALAPPDATA%\Programs\wmstack.
.PARAMETER NoPath
    With -Install: do not add the install directory to the user PATH.
.PARAMETER NoShortcut
    With -Install: do not create a Start menu shortcut.
.PARAMETER BuildDir
    Development installation prefix. Defaults to zig-out; cannot be used with -Release or -Install.
.PARAMETER ZigPath
    Compiler executable. Defaults to the local build/tools toolchain, then PATH.
.EXAMPLE
    pwsh -File ./build.ps1 -Optimize Debug
    pwsh -File ./build.ps1 -Release
    pwsh -File ./build.ps1 -Install
    pwsh -File ./build.ps1 -BuildDir build/dev -ZigPath C:\tools\zig\zig.exe
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'ReleaseSafe', 'ReleaseFast', 'ReleaseSmall')]
    [string] $Optimize = 'ReleaseFast',
    [switch] $Release,
    [switch] $Install,
    [ValidateNotNullOrEmpty()]
    [string] $InstallDir,
    [switch] $NoPath,
    [switch] $NoShortcut,
    [string] $Target,
    [bool] $Sanitize = $false,
    [ValidateNotNullOrEmpty()]
    [Alias('Prefix')]
    [string] $BuildDir = 'zig-out',
    [ValidateNotNullOrEmpty()]
    [string] $ZigPath
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$project = $PSScriptRoot
Set-Location $project

if (-not $Install -and ($InstallDir -or $NoPath -or $NoShortcut)) {
    throw '-InstallDir, -NoPath and -NoShortcut require -Install.'
}
if ($Release -or $Install) {
    if ($PSBoundParameters.ContainsKey('BuildDir')) {
        throw '-BuildDir is a development install prefix and cannot be combined with -Release or -Install.'
    }
    $packageArgs = @{ Sanitize = $Sanitize; Optimize = $Optimize }
    if ($Target) { $packageArgs.Target = $Target }
    if ($ZigPath) { $packageArgs.ZigPath = $ZigPath }
    if ($Install) { $packageArgs.Install = $true }
    if ($InstallDir) { $packageArgs.InstallDir = $InstallDir }
    if ($NoPath) { $packageArgs.NoPath = $true }
    if ($NoShortcut) { $packageArgs.NoShortcut = $true }
    & (Join-Path $project 'scripts/package.ps1') @packageArgs
    return
}
. (Join-Path $project 'build-support/zig.ps1')
$zig = Resolve-WMStackZig -Project $project -ZigPath $ZigPath
$prefix = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDir)
$buildArgs = @('build', "-Doptimize=$Optimize", "-Dsanitize=$($Sanitize.ToString().ToLowerInvariant())", '--prefix', $prefix)
if ($Target) { $buildArgs += "-Dtarget=$Target" }
Write-Host "==> Zig build ($Optimize)" -ForegroundColor Cyan
& $zig @buildArgs
if ($LASTEXITCODE -ne 0) { throw "zig build failed ($LASTEXITCODE)." }
Write-Host "==> Done: $prefix/bin (run with pwsh -File ./run.ps1 -BuildDir `"$prefix`")" -ForegroundColor Green

