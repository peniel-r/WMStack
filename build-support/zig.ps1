function Resolve-WMStackZig([string] $Project, [string] $ZigPath) {
    # Preserve process PATH priorities while admitting tools installed since launch.
    foreach ($scope in 'Machine', 'User') {
        $persisted = [Environment]::GetEnvironmentVariable('Path', $scope)
        if (-not $persisted) { continue }
        $known = $env:PATH -split ';' | Where-Object { $_ }
        foreach ($entry in ($persisted -split ';' | Where-Object { $_ })) {
            if ($known -notcontains $entry) {
                $env:PATH = "$env:PATH;$entry"
                $known += $entry
            }
        }
    }

    if (-not $ZigPath) {
        $architecture = switch ([System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture) {
            'X64' { 'x86_64' }
            'Arm64' { 'aarch64' }
        }
        if ($architecture) {
            $localZig = Join-Path $Project "build/tools/zig-$architecture-windows-0.17.1/zig.exe"
            if (Test-Path -LiteralPath $localZig -PathType Leaf) { $ZigPath = $localZig }
        }
        if (-not $ZigPath) { $ZigPath = 'zig' }
    }
    $compiler = Get-Command $ZigPath -CommandType Application -ErrorAction SilentlyContinue
    if (-not $compiler) {
        throw "Zig 0.17.1 is required. Supply -ZigPath with its executable, or install the official archive from https://ziglang.org/download/ and add its directory to PATH."
    }
    $version = (& $compiler.Source version | Out-String).Trim()
    if ($LASTEXITCODE -ne 0) { throw "zig version failed ($LASTEXITCODE) at '$($compiler.Source)'." }
    if ($version -ne '0.17.1') {
        throw "Zig 0.17.1 is required; found '$version' at '$($compiler.Source)'. Supply -ZigPath with the official 0.17.1 executable or update PATH."
    }
    return $compiler.Source
}

