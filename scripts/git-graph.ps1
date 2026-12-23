<#
.SYNOPSIS
    Run git-graph on this repository, which uses SHA-256 object IDs.
.DESCRIPTION
    git-graph reads repositories through libgit2, which rejects SHA-256 ones ("unknown object
    format 'sha256'"). This keeps a disposable SHA-1 copy of the history inside the Git directory,
    runs git-graph on that and prints the real commit IDs. The repository itself is only read.
.EXAMPLE
    pwsh -File ./scripts/git-graph.ps1 --style round -n 20
#>
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)

$repo   = Split-Path $PSScriptRoot -Parent
$gitDir = git -C $repo rev-parse --path-format=absolute --git-common-dir
if ($LASTEXITCODE -ne 0) { throw 'Not a Git repository.' }
$mirror = "$gitDir/git-graph-mirror"
$stamp  = "$mirror/source-refs"

function Read-Marks([string] $Path) {
    $marks = @{}
    foreach ($line in [IO.File]::ReadAllLines($Path)) {
        $mark, $id = $line -split ' '
        $marks[$mark] = $id
    }
    return $marks
}

# Rebuild only when HEAD, a branch or a tag moved
$headId  = git -C $repo rev-parse HEAD
$headRef = git -C $repo symbolic-ref -q HEAD
$refs    = (@("$headId $headRef") + @(git -C $repo for-each-ref '--format=%(objectname) %(refname)' refs/heads refs/remotes refs/tags)) -join "`n"
if (-not (Test-Path $stamp) -or [IO.File]::ReadAllText($stamp) -ne $refs) {
    if (Test-Path $mirror) { Remove-Item -LiteralPath $mirror -Recurse -Force }
    git init --quiet --bare --object-format=sha1 $mirror
    if ($LASTEXITCODE -ne 0) { throw 'Could not create the mirror.' }

    # cmd.exe pipes raw bytes in every PowerShell version
    $export = "git -C `"$repo`" fast-export --signed-tags=strip --signed-commits=strip `"--export-marks=$mirror/source.marks`" --branches --remotes --tags HEAD"
    $import = "git -C `"$mirror`" fast-import --quiet --force `"--export-marks=$mirror/mirror.marks`""
    cmd /d /s /c "`"$export | $import`""
    if ($LASTEXITCODE -ne 0) { throw 'Could not copy the history into the mirror.' }

    if ($headRef) {
        git -C $mirror symbolic-ref HEAD $headRef
    } else {
        $source = Read-Marks "$mirror/source.marks"
        $mark   = $source.Keys | Where-Object { $source[$_] -eq $headId }
        git -C $mirror update-ref --no-deref HEAD (Read-Marks "$mirror/mirror.marks")[$mark]
    }
    if ($LASTEXITCODE -ne 0) { throw 'Could not set HEAD in the mirror.' }
    [IO.File]::WriteAllText($stamp, $refs)
}

# Mirror commit ID -> real commit ID, in the full and the 7-digit form that git-graph prints
$source  = Read-Marks "$mirror/source.marks"
$copied  = Read-Marks "$mirror/mirror.marks"
$realIds = @{}
foreach ($mark in $source.Keys) {
    if ($copied[$mark]) {
        $realIds[$copied[$mark]] = $source[$mark]
        $realIds[$copied[$mark].Substring(0, 7)] = $source[$mark].Substring(0, 7)
    }
}

$graphArgs = @($args)
if (-not [Console]::IsOutputRedirected -and -not ($args -like '--color*') -and -not $env:NO_COLOR) {
    $graphArgs += '--color', 'always' # git-graph only sees a pipe
}
git-graph --path $mirror @graphArgs | ForEach-Object {
    [regex]::Replace($_, '(?<![0-9a-f])(?:[0-9a-f]{40}|[0-9a-f]{7})(?![0-9a-f])', {
        param($match)
        $realIds[$match.Value] ?? $match.Value
    })
}
exit $LASTEXITCODE