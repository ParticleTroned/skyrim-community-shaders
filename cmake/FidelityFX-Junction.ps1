param(
    [Parameter(Mandatory)] [string] $Path,
    [Parameter(Mandatory)] [string] $Target
)

$ErrorActionPreference = 'Stop'
try {
    New-Item -ItemType Junction -Path $Path -Target $Target | Out-Null
} catch {
    # A concurrent configure can win the race. CMake verifies the target.
    if (-not (Test-Path -LiteralPath $Path)) {
        throw
    }
}
