#!/usr/bin/env pwsh
<#
.SYNOPSIS
    Generates shader validation configuration files for CSX.

.DESCRIPTION
    Generates shader-validation-vr.yaml from a Skyrim VR log using hlslkit.

.PARAMETER OutputDir
    Directory where the generated YAML files will be saved. Defaults to current directory.

.PARAMETER Force
    Force generation even if log files are not recent.

.PARAMETER LogFile
    Use a specific log file in place of the default Skyrim VR log.

.PARAMETER OutputName
    Name of the output YAML file. Defaults to "shader-validation-vr.yaml".

.EXAMPLE
    .\generate-shader-configs.ps1

.EXAMPLE
    .\generate-shader-configs.ps1 -OutputDir "custom/path" -Force

.EXAMPLE
    .\generate-shader-configs.ps1 -LogFile "C:\Path\To\CSX.log" -OutputName "my-validation.yaml"

.NOTES
    Prerequisites:
    1. Install the repository-pinned hlslkit requirements
    2. For automatic detection (default mode):
       a. In Skyrim VR:
          - Clear the disk cache (CSX menu -> Advanced -> Clear Disk Cache)
          - Set log level to Debug or Trace (CSX menu -> Advanced -> Log Level)
          - Enable disk cache if not already enabled
          - Run the game and wait for shader compilation to complete.
       b. The log files should be recent (generated after clearing cache)
    3. For direct log file processing:
       - Use -LogFile parameter to specify the path to a CSX log file
       - Use -OutputName to specify the name of the generated config file
#>

param(
    [Parameter(Mandatory=$false)]
    [string]$OutputDir = ".",

    [Parameter(Mandatory=$false)]
    [switch]$Force,

    [Parameter(Mandatory=$false)]
    [string]$LogFile,

    [Parameter(Mandatory=$false)]
    [string]$OutputName = "shader-validation-vr.yaml"
)

# Check if hlslkit is installed
try {
    $null = Get-Command "hlslkit-generate" -ErrorAction Stop
    Write-Host "hlslkit-generate found" -ForegroundColor Green
} catch {
    Write-Error "hlslkit-generate not found. Install tools/shader-cache-requirements.txt in the shader-cache virtual environment and add its Scripts directory to PATH."
    exit 1
}

# Generate from a clean runtime trace without silently losing logger records.
# The pinned parser expects [time] [thread] [level], while current spdlog uses
# dates, level names and source locations. Normalize logger prefixes only, then
# verify the generated inventory has one entry per captured source
# compilation before replacing the requested output.
function Invoke-ShaderConfigGeneration {
    param(
        [Parameter(Mandatory=$true)]
        [string]$InputLog,

        [Parameter(Mandatory=$true)]
        [string]$OutputPath
    )

    $resolvedLog = (Resolve-Path $InputLog -ErrorAction Stop).Path
    $fullOutputPath = [IO.Path]::GetFullPath($OutputPath)
    $outputParent = [IO.Path]::GetDirectoryName($fullOutputPath)
    $temporaryLog = Join-Path ([IO.Path]::GetTempPath()) ([IO.Path]::GetRandomFileName())
    $temporaryOutput = Join-Path $outputParent ".$(Split-Path $fullOutputPath -Leaf).$([IO.Path]::GetRandomFileName()).generating"
    $temporaryBackup = "$temporaryOutput.previous"

    $compilePattern = '(?m)\bCompiling (.*?)\s+([^\s:]+:(?:Vertex|Pixel|Compute):[0-9a-fA-F]+)\s+to\s+([^\r\n]*)'
    $strictCompilePattern = '(?m)^\[(\d{2}:\d{2}:\d{2}\.\d{3})\] \[(\d+)\] \[D\] Compiling (.*?)\s+([^:]+:[^:]+:[0-9a-fA-F]+)\s+to\s+(.*)$'
    $threadPrefixPattern = '(?m)^(\[\d{2}:\d{2}:\d{2}\.\d{3}\]) \[\s*(\d+)\s*\]'
    $currentPrefixPattern = '(?m)^\[\d{4}-\d{2}-\d{2} (\d{2}:\d{2}:\d{2}\.\d{3})\] \[(trace|debug|info|warning|error|critical)\] \[\s*(\d+)\s*\] \[[^\]\r\n]+\] '
    $levelLetters = @{trace='T'; debug='D'; info='I'; warning='W'; error='E'; critical='C'}
    $utf8NoBom = [Text.UTF8Encoding]::new($false)

    try {
        $logContent = [IO.File]::ReadAllText($resolvedLog)
        $compileRecords = [regex]::Matches($logContent, $compilePattern)
        $capturedVariants = $compileRecords.Count
        if ($capturedVariants -eq 0) {
            throw "No engine-managed shader source compilations were found in $resolvedLog"
        }
        foreach ($record in $compileRecords) {
            $markers = @(($record.Groups[3].Value -split '\s+') -cmatch '^VR(?:=|$)')
            if (-not $markers.Count -or ($markers -cnotmatch '^VR(?:=1?)?$')) {
                throw "Missing or invalid VR shader marker for $($record.Groups[2].Value) in $resolvedLog"
            }
        }
        $queueStates = [regex]::Matches($logContent, '\[ShaderTiming\][^\r\n]*?remaining=(\d+)')
        if ($queueStates.Count -eq 0) {
            throw 'No shader queue-state records were found; preserve a completed log before generating an inventory'
        }
        if ($queueStates[-1].Groups[1].Value -ne '0' -or $compileRecords[-1].Index -gt $queueStates[-1].Index) {
            throw 'Shader compilation is still in progress; preserve a completed log before generating an inventory'
        }

        $normalizedLog = [regex]::Replace($logContent, $currentPrefixPattern, {
            param($match)
            '[' + $match.Groups[1].Value + '] [' + $match.Groups[3].Value + '] [' + $levelLetters[$match.Groups[2].Value] + '] '
        })
        $normalizedLog = [regex]::Replace($normalizedLog, $threadPrefixPattern, '$1 [$2]')
        $normalizedVariants = [regex]::Matches($normalizedLog, $strictCompilePattern).Count
        if ($normalizedVariants -ne $capturedVariants) {
            throw "Logger-prefix normalization retained $normalizedVariants of $capturedVariants captured shader variants"
        }
        [IO.File]::WriteAllText($temporaryLog, $normalizedLog, $utf8NoBom)

        Write-Host "Captured $capturedVariants engine-managed shader variants" -ForegroundColor Gray
        Write-Host "Running: hlslkit-generate --log <normalized temporary log> --output <validated temporary output>" -ForegroundColor Gray
        & hlslkit-generate --log $temporaryLog --output $temporaryOutput
        $generateExitCode = $LASTEXITCODE
        if ($generateExitCode -ne 0) {
            throw "hlslkit-generate failed (exit code: $generateExitCode)"
        }

        $generatedYaml = [IO.File]::ReadAllText($temporaryOutput)
        $generatedVariants = [regex]::Matches($generatedYaml, '(?m)^\s+- entry:\s').Count
        if ($generatedVariants -ne $capturedVariants) {
            throw "Generated inventory contains $generatedVariants variants, but the clean runtime capture contains $capturedVariants"
        }

        $generatedYaml = "captured_shader_variants: $capturedVariants`n$generatedYaml"
        [IO.File]::WriteAllText($temporaryOutput, $generatedYaml, $utf8NoBom)
        if ([IO.File]::Exists($fullOutputPath)) {
            [IO.File]::Replace($temporaryOutput, $fullOutputPath, $temporaryBackup)
        } else {
            [IO.File]::Move($temporaryOutput, $fullOutputPath)
        }
        Write-Host "Validated $generatedVariants generated shader variants" -ForegroundColor Green
    } finally {
        Remove-Item -LiteralPath $temporaryLog -Force -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $temporaryOutput -Force -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $temporaryBackup -Force -ErrorAction SilentlyContinue
    }
}

# Older builds retain their original filename; explicit -LogFile always takes precedence.
function Resolve-LogPath {
    param([string]$SkseDir)
    $current = Join-Path $SkseDir "CSX.log"
    $legacy = Join-Path $SkseDir "CommunityShaders.log"
    if (-not (Test-Path -LiteralPath $current -PathType Leaf) -and (Test-Path -LiteralPath $legacy -PathType Leaf)) {
        return $legacy
    }
    return $current
}

# Function to check if log file is recent and valid
function Test-LogFile {
    param([string]$LogPath)

    if (-not (Test-Path $LogPath)) {
        Write-Warning "Log file not found for Skyrim VR: $LogPath"
        return $false
    }

    $logFile = Get-Item $LogPath
    $age = (Get-Date) - $logFile.LastWriteTime

    if ($age.TotalHours -gt 24 -and -not $Force) {
        Write-Warning "Log file for Skyrim VR is older than 24 hours. Use -Force to generate anyway."
        Write-Host "Log file age: $($age.TotalHours.ToString('F1')) hours" -ForegroundColor Yellow
        return $false
    }

    # Check if log contains shader compilation activity
    $content = Get-Content $LogPath -Tail 1000 | Out-String
    if ($content -notmatch "shader|compilation|cache") {
        Write-Warning "Log file for Skyrim VR doesn't appear to contain shader compilation activity."
        if (-not $Force) {
            Write-Host "Make sure you've cleared the disk cache and run the game to trigger shader compilation." -ForegroundColor Yellow
            return $false
        }
    }

    Write-Host "Log file for Skyrim VR is valid" -ForegroundColor Green
    return $true
}

# Main script
Write-Host "CSX Configuration Generator" -ForegroundColor Cyan
Write-Host "=========================================" -ForegroundColor Cyan

# Ensure output directory exists
if (-not (Test-Path $OutputDir)) {
    New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
    Write-Host "Created output directory: $OutputDir" -ForegroundColor Green
}

if (-not $LogFile) {
    $documents = [Environment]::GetFolderPath("MyDocuments")
    $LogFile = Resolve-LogPath (Join-Path $documents "My Games/Skyrim VR/SKSE")
}
if (-not (Test-LogFile -LogPath $LogFile)) {
    Write-Error "No usable Skyrim VR shader log. Run Skyrim VR with debug logging or specify -LogFile."
    exit 1
}

$outputPath = Join-Path $OutputDir $OutputName
try {
    Invoke-ShaderConfigGeneration -InputLog $LogFile -OutputPath $outputPath
    Write-Host "Successfully generated $outputPath" -ForegroundColor Green
} catch {
    Write-Error "Error generating $OutputName`: $($_.Exception.Message)"
    exit 1
}
