# SPDX-License-Identifier: GPL-3.0-or-later

[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [ValidateSet("start", "status", "stop")]
    [string] $Action = "status",
    [string] $GhidraInstallDir,
    [string] $GhidraUserExtensionsDir,
    [string] $JavaHome,
    [string] $ProjectDirectory,
    [ValidatePattern("^[A-Za-z0-9_.-]+$")]
    [string] $ProjectName = "SkyrimVRMcp",
    [string] $ProgramPath,
    [switch] $SkipAnalysis,
    [ValidateSet("analyze-headless", "pyghidra-headless")]
    [string] $LauncherMode = "analyze-headless",
    [ValidatePattern('^[^\\/:*?"<>|]+$')]
    [string] $ProgramName = "SkyrimVR.exe",
    [ValidateRange(1, 65535)]
    [int] $Port = 8080,
    [ValidateRange(1, 3600)]
    [int] $ReadyTimeoutSeconds = 30,
    [ValidateRange(1, 300)]
    [int] $StopTimeoutSeconds = 30,
    [string] $StateDirectory,
    [switch] $NoExit,
    [switch] $Compact
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$repositoryRoot = Split-Path -Parent $PSScriptRoot
$loopbackHost = "127.0.0.1"
$endpoint = "http://${loopbackHost}:$Port/mcp"

function Resolve-ExistingDirectory {
    param(
        [Parameter(Mandatory = $true)][string] $Path,
        [Parameter(Mandatory = $true)][string] $Description
    )

    $item = Get-Item -LiteralPath $Path -ErrorAction Stop
    if (-not $item.PSIsContainer) {
        throw "$Description is not a directory: $Path"
    }
    return $item.FullName
}

function Get-UnresolvedFullPath([string] $Path) {
    return $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
}

function Assert-ChildPath {
    param(
        [Parameter(Mandatory = $true)][string] $Parent,
        [Parameter(Mandatory = $true)][string] $Candidate
    )

    $parentPrefix = [IO.Path]::GetFullPath($Parent).TrimEnd(
        [IO.Path]::DirectorySeparatorChar,
        [IO.Path]::AltDirectorySeparatorChar
    ) + [IO.Path]::DirectorySeparatorChar
    $candidatePath = [IO.Path]::GetFullPath($Candidate)
    if (-not $candidatePath.StartsWith(
        $parentPrefix,
        [StringComparison]::OrdinalIgnoreCase
    )) {
        throw "Controller path escapes its state directory: $candidatePath"
    }
}

function Write-AtomicJson {
    param(
        [Parameter(Mandatory = $true)][string] $Path,
        [Parameter(Mandatory = $true)] $Value
    )

    $parent = Split-Path -Parent $Path
    $temporaryPath = Join-Path $parent (
        [IO.Path]::GetFileName($Path) + ".partial-$PID"
    )
    Assert-ChildPath -Parent $parent -Candidate $temporaryPath
    $Value |
        ConvertTo-Json -Depth 20 |
        Set-Content -LiteralPath $temporaryPath -Encoding utf8
    Move-Item -LiteralPath $temporaryPath -Destination $Path -Force
}

function Get-DefaultStateDirectory {
    if ($env:LOCALAPPDATA) {
        return Join-Path $env:LOCALAPPDATA "CommunityShaders\GhidraMCP\port-$Port"
    }
    return Join-Path $repositoryRoot ".git\csx-tools\ghidra-mcp\port-$Port"
}

function Resolve-JavaHome([string] $RequestedJavaHome) {
    $candidate = $RequestedJavaHome
    if (-not $candidate) {
        $candidate = $env:GHIDRA_JAVA_HOME
    }
    if (-not $candidate) {
        $candidate = $env:JAVA_HOME
    }
    if (-not $candidate) {
        $javaCommand = Get-Command java -ErrorAction Stop
        $candidate = Split-Path -Parent (Split-Path -Parent $javaCommand.Source)
    }

    $resolved = Resolve-ExistingDirectory -Path $candidate -Description "Java home"
    $javaName = if ($env:OS -eq "Windows_NT") { "java.exe" } else { "java" }
    $javaExecutable = Join-Path $resolved "bin\$javaName"
    if (-not (Test-Path -LiteralPath $javaExecutable -PathType Leaf)) {
        throw "Java executable was not found under $resolved."
    }
    return $resolved
}

function Resolve-GhidraExtensionDirectory {
    param(
        [Parameter(Mandatory = $true)][string] $GhidraRoot,
        [string] $RequestedDirectory
    )

    if ($RequestedDirectory) {
        $candidate = Resolve-ExistingDirectory `
            -Path $RequestedDirectory `
            -Description "GhidrAssistMCP extension"
    } elseif ($env:OS -eq "Windows_NT" -and $env:APPDATA) {
        $profileName = Split-Path -Leaf $GhidraRoot
        $candidate = Join-Path `
            $env:APPDATA `
            "ghidra\$profileName\Extensions\GhidrAssistMCP"
        $candidate = Resolve-ExistingDirectory `
            -Path $candidate `
            -Description "GhidrAssistMCP extension"
    } else {
        throw "Pass -GhidraUserExtensionsDir on this platform."
    }

    $serverScript = Join-Path $candidate "ghidra_scripts\GAMCPStartServerScript.java"
    if (-not (Test-Path -LiteralPath $serverScript -PathType Leaf)) {
        throw "GAMCPStartServerScript.java was not found under $candidate."
    }
    return $candidate
}

function Get-McpResponseJson([string] $Content) {
    $trimmed = $Content.Trim()
    if ($trimmed.StartsWith("{")) {
        return $trimmed | ConvertFrom-Json -Depth 30
    }

    foreach ($line in $trimmed -split "`r?`n") {
        if ($line.StartsWith("data:")) {
            $payload = $line.Substring(5).Trim()
            if ($payload.StartsWith("{")) {
                return $payload | ConvertFrom-Json -Depth 30
            }
        }
    }
    throw "The MCP endpoint returned an unrecognized response."
}

function Test-LoopbackPort {
    $client = [Net.Sockets.TcpClient]::new()
    try {
        $connect = $client.ConnectAsync($loopbackHost, $Port)
        if (-not $connect.Wait(250)) {
            return $false
        }
        return $client.Connected
    } catch {
        return $false
    } finally {
        $client.Dispose()
    }
}

function Test-GhidrAssistEndpoint {
    if (-not (Test-LoopbackPort)) {
        return [pscustomobject][ordered]@{
            ready = $false
            serverName = $null
            protocolVersion = $null
            binaryListReady = $false
            activeProgram = $null
            error = "The loopback endpoint is not listening."
        }
    }

    $headers = @{
        Accept = "application/json, text/event-stream"
        "Content-Type" = "application/json"
    }
    $body = @{
        jsonrpc = "2.0"
        id = [DateTime]::UtcNow.Ticks
        method = "initialize"
        params = @{
            protocolVersion = "2025-03-26"
            capabilities = @{}
            clientInfo = @{
                name = "CSXGhidraMCPControl"
                version = "1.0"
            }
        }
    } | ConvertTo-Json -Depth 10 -Compress

    try {
        $response = Invoke-WebRequest `
            -UseBasicParsing `
            -Method Post `
            -Uri $endpoint `
            -Headers $headers `
            -Body $body `
            -TimeoutSec 3
        $json = Get-McpResponseJson -Content $response.Content
        $serverName = [string] $json.result.serverInfo.name
        $sessionHeader = $response.Headers["Mcp-Session-Id"]
        $sessionId = if ($sessionHeader -is [array]) {
            [string] $sessionHeader[0]
        } else {
            [string] $sessionHeader
        }

        $binaryListReady = $false
        $activeProgram = $null
        $capabilityError = $null
        if ($sessionId) {
            try {
                $sessionHeaders = @{
                    Accept = "application/json, text/event-stream"
                    "Content-Type" = "application/json"
                    "Mcp-Session-Id" = $sessionId
                    "MCP-Protocol-Version" = [string] $json.result.protocolVersion
                }
                Invoke-WebRequest `
                    -UseBasicParsing `
                    -Method Post `
                    -Uri $endpoint `
                    -Headers $sessionHeaders `
                    -Body '{"jsonrpc":"2.0","method":"notifications/initialized","params":{}}' `
                    -TimeoutSec 3 | Out-Null
                $catalogResponse = Invoke-WebRequest `
                    -UseBasicParsing `
                    -Method Post `
                    -Uri $endpoint `
                    -Headers $sessionHeaders `
                    -Body '{"jsonrpc":"2.0","id":"program-tool","method":"tools/list","params":{}}' `
                    -TimeoutSec 10
                $catalog = Get-McpResponseJson -Content $catalogResponse.Content
                $toolNames = @($catalog.result.tools | ForEach-Object name)
                $programListTool = if ('list_open_programs' -in $toolNames) {
                    'list_open_programs'
                } elseif ('list_binaries' -in $toolNames) {
                    'list_binaries'
                } else {
                    throw 'The MCP catalog exposes no supported program-list tool.'
                }
                $callBody = @{
                    jsonrpc = "2.0"
                    id = [DateTime]::UtcNow.Ticks
                    method = "tools/call"
                    params = @{
                        name = $programListTool
                        arguments = @{}
                    }
                } | ConvertTo-Json -Depth 10 -Compress
                $callResponse = Invoke-WebRequest `
                    -UseBasicParsing `
                    -Method Post `
                    -Uri $endpoint `
                    -Headers $sessionHeaders `
                    -Body $callBody `
                    -TimeoutSec 10
                $callJson = Get-McpResponseJson -Content $callResponse.Content
                $isErrorProperty = $callJson.result.PSObject.Properties["isError"]
                if ($isErrorProperty -and [bool] $isErrorProperty.Value) {
                    throw "$programListTool returned an MCP tool error."
                }
                $text = [string](@(
                    $callJson.result.content |
                        Where-Object type -eq "text" |
                        Select-Object -First 1
                )[0].text)
                $entries = @([regex]::Matches(
                    $text,
                    '(?ms)^\s*(?<ordinal>\d+)\.\s*(?<name>.+?)(?<active>\s+\[ACTIVE\])?\s*\r?\n(?<details>.*?)(?=^\s*\d+\.|\z)'
                ))
                $activeEntries = @($entries | Where-Object {
                        $_.Groups['active'].Success
                    })
                if ($activeEntries.Count -ne 1) {
                    throw "$programListTool did not report exactly one active program: $text"
                }
                $entry = $activeEntries[0]
                $pathMatch = [regex]::Match(
                    $entry.Groups['details'].Value,
                    '(?m)^\s*Executable Path:\s*(?<path>.+?)\s*$'
                )
                if (-not $pathMatch.Success) {
                    throw "$programListTool did not identify the active executable path: $text"
                }
                $projectPathMatch = [regex]::Match(
                    $entry.Groups['details'].Value,
                    '(?m)^\s*Project Path:\s*(?<path>.+?)\s*$'
                )
                $activeProgram = [pscustomobject][ordered]@{
                    name = $entry.Groups['name'].Value.Trim()
                    path = $pathMatch.Groups['path'].Value.Trim()
                    projectPath = $(if ($projectPathMatch.Success) {
                            $projectPathMatch.Groups['path'].Value.Trim()
                        } else { $null })
                }
                $binaryListReady = $true
            } catch {
                $capabilityError = $_.Exception.Message
            } finally {
                try {
                    Invoke-WebRequest `
                        -UseBasicParsing `
                        -Method Delete `
                        -Uri $endpoint `
                        -Headers @{ "Mcp-Session-Id" = $sessionId } `
                        -TimeoutSec 3 | Out-Null
                } catch {
                    # Session cleanup is best-effort after identity has been proven.
                }
            }
        } else {
            $capabilityError = "The MCP endpoint did not return a session ID."
        }

        return [pscustomobject][ordered]@{
            ready = $serverName -eq "ghidrassistmcp" -and $binaryListReady
            serverName = $serverName
            protocolVersion = [string] $json.result.protocolVersion
            binaryListReady = $binaryListReady
            activeProgram = $activeProgram
            error = $capabilityError
        }
    } catch {
        return [pscustomobject][ordered]@{
            ready = $false
            serverName = $null
            protocolVersion = $null
            binaryListReady = $false
            activeProgram = $null
            error = $_.Exception.Message
        }
    }
}

function Get-ListenerPid {
    $owners = @()
    if (Get-Command Get-NetTCPConnection -ErrorAction SilentlyContinue) {
        try {
            $owners = @(
                Get-NetTCPConnection `
                    -State Listen `
                    -LocalPort $Port `
                    -ErrorAction Stop |
                    Where-Object LocalAddress -In @("127.0.0.1", "::1") |
                    Select-Object -ExpandProperty OwningProcess -Unique
            )
            if ($owners.Count -eq 1) {
                return [int] $owners[0]
            }
        } catch {
            $owners = @()
        }
    }

    if ($env:OS -eq "Windows_NT") {
        $pattern = (
            "^\s*TCP\s+(127\.0\.0\.1|\[::1\]):$Port\s+" +
            ".*LISTENING\s+(?<pid>\d+)\s*$"
        )
        $owners = @(
            netstat -ano |
                ForEach-Object {
                    if ($_ -match $pattern) {
                        [int] $Matches.pid
                    }
                } |
                Sort-Object -Unique
        )
        if ($owners.Count -eq 1) {
            return [int] $owners[0]
        }
    }
    return $null
}

function Get-TrackedProcess($Session) {
    if ($null -eq $Session -or $null -eq $Session.processId) {
        return $null
    }

    try {
        $process = Get-Process -Id ([int] $Session.processId) -ErrorAction Stop
        $actualStart = $process.StartTime.ToUniversalTime()
        $expectedValue = $Session.processStartUtc
        $expectedStart = if ($expectedValue -is [DateTime]) {
            $expectedValue.ToUniversalTime()
        } elseif ($expectedValue -is [DateTimeOffset]) {
            $expectedValue.UtcDateTime
        } else {
            [DateTimeOffset]::Parse(
                [string] $expectedValue,
                [Globalization.CultureInfo]::InvariantCulture,
                [Globalization.DateTimeStyles]::RoundtripKind
            ).UtcDateTime
        }
        if ([Math]::Abs(($actualStart - $expectedStart).TotalSeconds) -gt 1) {
            return $null
        }
        return $process
    } catch {
        return $null
    }
}

function Test-DescendantProcess {
    param(
        [Parameter(Mandatory = $true)][int] $ProcessId,
        [Parameter(Mandatory = $true)][int] $AncestorProcessId
    )

    if ($ProcessId -eq $AncestorProcessId) {
        return $true
    }
    if ($env:OS -ne "Windows_NT") {
        return $null
    }

    $current = $ProcessId
    for ($depth = 0; $depth -lt 12; $depth++) {
        try {
            $record = Get-CimInstance `
                -ClassName Win32_Process `
                -Filter "ProcessId = $current" `
                -ErrorAction Stop
        } catch {
            return $null
        }
        if ($null -eq $record -or [int] $record.ParentProcessId -le 0) {
            return $false
        }
        $current = [int] $record.ParentProcessId
        if ($current -eq $AncestorProcessId) {
            return $true
        }
    }
    return $false
}

function Read-Session([string] $SessionFile) {
    if (-not (Test-Path -LiteralPath $SessionFile -PathType Leaf)) {
        return $null
    }
    return Get-Content -LiteralPath $SessionFile -Raw | ConvertFrom-Json
}

function Get-OptionalProperty {
    param(
        $Value,
        [Parameter(Mandatory = $true)][string] $Name
    )

    if ($null -eq $Value) {
        return $null
    }
    $property = $Value.PSObject.Properties[$Name]
    if ($null -eq $property) {
        return $null
    }
    return $property.Value
}

function Test-SavedListenerBinding {
    param(
        $Session,
        [Parameter(Mandatory = $true)][int] $ListenerProcessId
    )

    $savedProcessId = Get-OptionalProperty `
        -Value $Session `
        -Name "listenerProcessId"
    $savedStartValue = Get-OptionalProperty `
        -Value $Session `
        -Name "listenerProcessStartUtc"
    if ($null -eq $savedProcessId -or $null -eq $savedStartValue) {
        return $null
    }
    if ([int] $savedProcessId -ne $ListenerProcessId) {
        return $false
    }

    try {
        $listener = Get-Process -Id $ListenerProcessId -ErrorAction Stop
        $savedStart = if ($savedStartValue -is [DateTime]) {
            $savedStartValue.ToUniversalTime()
        } elseif ($savedStartValue -is [DateTimeOffset]) {
            $savedStartValue.UtcDateTime
        } else {
            [DateTimeOffset]::Parse(
                [string] $savedStartValue,
                [Globalization.CultureInfo]::InvariantCulture,
                [Globalization.DateTimeStyles]::RoundtripKind
            ).UtcDateTime
        }
        return [Math]::Abs((
            $listener.StartTime.ToUniversalTime() - $savedStart
        ).TotalSeconds) -le 1
    } catch {
        return $false
    }
}

function Save-ListenerBinding {
    param(
        [Parameter(Mandatory = $true)] $Session,
        [Parameter(Mandatory = $true)][int] $ListenerProcessId
    )

    $listener = Get-Process -Id $ListenerProcessId -ErrorAction Stop
    $Session | Add-Member `
        -NotePropertyName listenerProcessId `
        -NotePropertyValue $ListenerProcessId `
        -Force
    $Session | Add-Member `
        -NotePropertyName listenerProcessStartUtc `
        -NotePropertyValue $listener.StartTime.ToUniversalTime().ToString("o") `
        -Force
    Write-AtomicJson -Path $sessionFile -Value $Session
    return Read-Session -SessionFile $sessionFile
}

function New-StatusResult {
    param(
        [Parameter(Mandatory = $true)][string] $State,
        [Parameter(Mandatory = $true)][bool] $Ok,
        $Session,
        $Process,
        $Probe,
        [string[]] $Warnings = @(),
        [string[]] $Errors = @()
    )

    $listenerPid = Get-ListenerPid
    $ownedListener = $null
    $listenerOwnershipSource = $null
    if ($listenerPid -and $Process) {
        $ownedListener = Test-SavedListenerBinding `
            -Session $Session `
            -ListenerProcessId $listenerPid
        if ($null -ne $ownedListener) {
            $listenerOwnershipSource = "session-binding"
        } else {
            $ownedListener = Test-DescendantProcess `
                -ProcessId $listenerPid `
                -AncestorProcessId $Process.Id
            $listenerOwnershipSource = "process-ancestry"
            if ($ownedListener -eq $true) {
                $Session = Save-ListenerBinding `
                    -Session $Session `
                    -ListenerProcessId $listenerPid
                $listenerOwnershipSource = "process-ancestry-captured"
            }
        }
    }
    $resultErrors = [Collections.Generic.List[string]]::new()
    foreach ($errorMessage in $Errors) {
        $resultErrors.Add($errorMessage)
    }
    $effectiveOk = $Ok
    if ($Probe.ready -and $Process -and $ownedListener -ne $true) {
        $effectiveOk = $false
        $resultErrors.Add(
            "The MCP listener could not be proven to belong to the managed Ghidra process tree."
        )
    }
    $expectedProgramPath = $script:expectedProgramPath
    $expectedProgramSha256 = $script:expectedProgramSha256
    $recordedProgramSha256 = if ($Session) {
        Get-OptionalProperty -Value $Session -Name "programSha256"
    } else { $null }
    $artifactMatchesImport = $null
    if ($expectedProgramSha256 -and $recordedProgramSha256) {
        $artifactMatchesImport = $expectedProgramSha256.Equals(
            [string] $recordedProgramSha256,
            [StringComparison]::OrdinalIgnoreCase
        )
        if (-not $artifactMatchesImport) {
            $effectiveOk = $false
            $resultErrors.Add(
                "The current artifact SHA-256 differs from the imported Ghidra program."
            )
        }
    }
    $activeProgramPath = if ($Probe.activeProgram) {
        [string] $Probe.activeProgram.path
    } else { $null }
    if ($env:OS -eq "Windows_NT" -and
        $activeProgramPath -match '^/[A-Za-z]:[/\\]') {
        # Ghidra stores drive paths with the leading slash from a file URI.
        $activeProgramPath = $activeProgramPath.Substring(1)
    }
    $activeProgramSha256 = if ($Probe.activeProgram) {
        [string] (Get-OptionalProperty -Value $Probe.activeProgram -Name "sha256")
    } else { $null }
    $programHashVerified = $false
    $programHashVerificationSource = $null
    if ($expectedProgramSha256 -and $activeProgramSha256) {
        $programHashVerified = $activeProgramSha256.Equals(
            $expectedProgramSha256,
            [StringComparison]::OrdinalIgnoreCase
        )
        $programHashVerificationSource = "active-program-metadata"
    } elseif ($expectedProgramPath -and $expectedProgramSha256 -and
        $ownedListener -eq $true -and $artifactMatchesImport -eq $true -and
        (Test-Path -LiteralPath $expectedProgramPath -PathType Leaf) -and
        (Test-SessionArtifactMatchesExpected -Session $Session) -and
        $Probe.activeProgram -and
        [string] $Probe.activeProgram.name -eq [string] $Session.programName) {
        # list_binaries omits hashes; bind the owned import to its artifact receipt.
        $programHashVerified = $true
        $programHashVerificationSource = "managed-import-receipt"
    }
    $programMatchesExpectation = $null
    if ($expectedProgramPath -and $Probe.binaryListReady) {
        $programMatchesExpectation = $Probe.binaryListReady -and
            $artifactMatchesImport -ne $false -and
            $activeProgramPath -and
            [IO.Path]::GetFullPath($activeProgramPath).Equals(
                [IO.Path]::GetFullPath($expectedProgramPath),
                [StringComparison]::OrdinalIgnoreCase
            ) -and
            (-not $expectedProgramSha256 -or $programHashVerified)
        if (-not $programMatchesExpectation) {
            $effectiveOk = $false
            $resultErrors.Add(
                "The active Ghidra program does not match the expected artifact."
            )
        }
    }

    return [pscustomobject][ordered]@{
        schemaVersion = 1
        ok = $effectiveOk
        action = $Action
        state = $State
        managed = $null -ne $Process
        endpoint = $endpoint
        endpointReady = [bool] $Probe.ready
        serverName = $Probe.serverName
        binaryListReady = [bool] $Probe.binaryListReady
        processId = $(if ($Process) { $Process.Id } else { $null })
        listenerProcessId = $listenerPid
        listenerOwnedBySession = $ownedListener
        listenerOwnershipSource = $listenerOwnershipSource
        project = $(if ($Session) {
            [pscustomobject][ordered]@{
                directory = $Session.projectDirectory
                name = $Session.projectName
                program = $Session.programName
                programPath = $Session.programPath
                programSha256 = Get-OptionalProperty -Value $Session -Name "programSha256"
                launcherMode = Get-OptionalProperty -Value $Session -Name "launcherMode"
                mode = $Session.mode
            }
        } else { $null })
        activeProgram = $Probe.activeProgram
        expectedProgram = $(if ($expectedProgramPath) {
            [pscustomobject][ordered]@{
                path = $expectedProgramPath
                sha256 = $expectedProgramSha256
            }
        } else { $null })
        programMatchesExpectation = $programMatchesExpectation
        artifactMatchesImport = $artifactMatchesImport
        programHashVerificationSource = $programHashVerificationSource
        artifactRefresh = $(if ($Session) {
            Get-OptionalProperty -Value $Session -Name "artifactRefresh"
        } else { $null })
        logs = $(if ($Session) {
            [pscustomobject][ordered]@{
                stdout = $Session.stdoutLog
                stderr = $Session.stderrLog
                exitReceipt = $Session.exitReceipt
            }
        } else { $null })
        warnings = @(
            $Warnings |
                Where-Object { -not [string]::IsNullOrWhiteSpace($_) }
        )
        errors = @($resultErrors)
    }
}

function Wait-ForReady {
    param(
        [Parameter(Mandatory = $true)] $Session,
        [Parameter(Mandatory = $true)][int] $TimeoutSeconds
    )

    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    $lastProbe = Test-GhidrAssistEndpoint
    while (-not $lastProbe.ready -and [DateTime]::UtcNow -lt $deadline) {
        $process = Get-TrackedProcess -Session $Session
        if (-not $process) {
            break
        }
        Start-Sleep -Milliseconds 500
        $lastProbe = Test-GhidrAssistEndpoint
    }
    return $lastProbe
}

function Test-SessionArtifactMatchesExpected {
    param([Parameter(Mandatory = $true)] $Session)

    if (-not $script:expectedProgramPath) {
        return $true
    }

    $recordedPath = Get-OptionalProperty -Value $Session -Name "programPath"
    if ([string]::IsNullOrWhiteSpace([string] $recordedPath) -or
        -not [IO.Path]::GetFullPath([string] $recordedPath).Equals(
            [IO.Path]::GetFullPath($script:expectedProgramPath),
            [StringComparison]::OrdinalIgnoreCase
        )) {
        return $false
    }

    if (-not $script:expectedProgramSha256) {
        return $true
    }

    $recordedSha256 = Get-OptionalProperty -Value $Session -Name "programSha256"
    return -not [string]::IsNullOrWhiteSpace([string] $recordedSha256) -and
        $script:expectedProgramSha256.Equals(
            [string] $recordedSha256,
            [StringComparison]::OrdinalIgnoreCase
        )
}

function Complete-Command($Result) {
    $Result | ConvertTo-Json -Depth 20 -Compress:$Compact
    if (-not $Result.ok -and -not $NoExit) {
        exit 2
    }
}

$programPathExplicit = $PSBoundParameters.ContainsKey("ProgramPath")
$resolvedStateDirectory = if ($StateDirectory) {
    Get-UnresolvedFullPath $StateDirectory
} else {
    Get-DefaultStateDirectory
}
$sessionFile = Join-Path $resolvedStateDirectory "session.json"
$launchFile = Join-Path $resolvedStateDirectory "launch.json"
$completionFile = Join-Path $resolvedStateDirectory "session.complete"
$stdoutLog = Join-Path $resolvedStateDirectory "headless.stdout.log"
$stderrLog = Join-Path $resolvedStateDirectory "headless.stderr.log"
$exitReceipt = Join-Path $resolvedStateDirectory "exit.json"

try {
    $session = Read-Session -SessionFile $sessionFile
    if ($Action -eq "start" -and $session) {
        if (-not $PSBoundParameters.ContainsKey("GhidraInstallDir")) {
            $GhidraInstallDir = Get-OptionalProperty `
                -Value $session `
                -Name "ghidraInstallDir"
        }
        if (-not $PSBoundParameters.ContainsKey("GhidraUserExtensionsDir")) {
            $GhidraUserExtensionsDir = Get-OptionalProperty `
                -Value $session `
                -Name "ghidraUserExtensionsDir"
        }
        if (-not $PSBoundParameters.ContainsKey("JavaHome")) {
            $JavaHome = Get-OptionalProperty -Value $session -Name "javaHome"
        }
        if (-not $PSBoundParameters.ContainsKey("ProjectDirectory")) {
            $ProjectDirectory = Get-OptionalProperty `
                -Value $session `
                -Name "projectDirectory"
        }
        if (-not $PSBoundParameters.ContainsKey("ProjectName")) {
            $savedProjectName = Get-OptionalProperty `
                -Value $session `
                -Name "projectName"
            if ($savedProjectName) {
                $ProjectName = $savedProjectName
            }
        }
        if (-not $PSBoundParameters.ContainsKey("LauncherMode")) {
            $savedLauncherMode = Get-OptionalProperty -Value $session -Name "launcherMode"
            if ($savedLauncherMode) {
                $LauncherMode = $savedLauncherMode
            }
        }
        if (-not $PSBoundParameters.ContainsKey("ProgramPath")) {
            $ProgramPath = Get-OptionalProperty `
                -Value $session `
                -Name "programPath"
        }
        if (-not $PSBoundParameters.ContainsKey("ProgramName")) {
            $savedProgramName = Get-OptionalProperty `
                -Value $session `
                -Name "programName"
            if ($savedProgramName) {
                $ProgramName = $savedProgramName
            }
        }
    }
    $script:expectedProgramPath = if ($ProgramPath) {
        (Get-Item -LiteralPath $ProgramPath -ErrorAction Stop).FullName
    } elseif ($session) {
        Get-OptionalProperty -Value $session -Name "programPath"
    } else { $null }
    $script:expectedProgramSha256 = if (
        $script:expectedProgramPath -and
        (Test-Path -LiteralPath $script:expectedProgramPath -PathType Leaf)
    ) {
        (Get-FileHash -LiteralPath $script:expectedProgramPath -Algorithm SHA256).Hash
    } elseif ($session) {
        Get-OptionalProperty -Value $session -Name "programSha256"
    } else { $null }
    $trackedProcess = Get-TrackedProcess -Session $session
    $probe = Test-GhidrAssistEndpoint
    $artifactRefresh = $null

    if ($Action -eq "status") {
        if ($trackedProcess -and $probe.ready) {
            Complete-Command (New-StatusResult `
                -State "ready" `
                -Ok $true `
                -Session $session `
                -Process $trackedProcess `
                -Probe $probe)
        } elseif ($trackedProcess) {
            Complete-Command (New-StatusResult `
                -State "starting" `
                -Ok $true `
                -Session $session `
                -Process $trackedProcess `
                -Probe $probe)
        } elseif ($probe.ready) {
            Complete-Command (New-StatusResult `
                -State "external_ready" `
                -Ok $true `
                -Session $null `
                -Process $null `
                -Probe $probe `
                -Warnings @("A GhidrAssistMCP server is ready but is not owned by this controller."))
        } else {
            Complete-Command (New-StatusResult `
                -State "stopped" `
                -Ok $true `
                -Session $session `
                -Process $null `
                -Probe $probe)
        }
        return
    }

    if ($Action -eq "stop") {
        if (-not $trackedProcess) {
            $warnings = if ($probe.ready) {
                @("The live endpoint is unmanaged and was left running.")
            } else {
                @()
            }
            Complete-Command (New-StatusResult `
                -State $(if ($probe.ready) { "external_ready" } else { "already_stopped" }) `
                -Ok $true `
                -Session $session `
                -Process $null `
                -Probe $probe `
                -Warnings $warnings)
            return
        }

        Set-Content -LiteralPath $completionFile -Value "" -Encoding ascii
        $deadline = [DateTime]::UtcNow.AddSeconds($StopTimeoutSeconds)
        do {
            Start-Sleep -Milliseconds 500
            $trackedProcess = Get-TrackedProcess -Session $session
        } while ($trackedProcess -and [DateTime]::UtcNow -lt $deadline)

        $probe = Test-GhidrAssistEndpoint
        if ($trackedProcess) {
            Complete-Command (New-StatusResult `
                -State "stop_timeout" `
                -Ok $false `
                -Session $session `
                -Process $trackedProcess `
                -Probe $probe `
                -Errors @("Ghidra did not stop within $StopTimeoutSeconds seconds; it was not terminated."))
        } else {
            Complete-Command (New-StatusResult `
                -State "stopped" `
                -Ok (-not $probe.ready) `
                -Session $session `
                -Process $null `
                -Probe $probe `
                -Errors $(if ($probe.ready) {
                    @("The managed process stopped, but another GhidrAssistMCP server still owns the endpoint.")
                } else { @() }))
        }
        return
    }

    if ($trackedProcess -and $PSBoundParameters.ContainsKey("LauncherMode") -and
        $LauncherMode -ne (Get-OptionalProperty -Value $session -Name "launcherMode")) {
        throw "Stop the managed Ghidra session before changing its launcher mode."
    }

    if ($trackedProcess -and $programPathExplicit -and
        -not (Test-SessionArtifactMatchesExpected -Session $session)) {
        $artifactRefresh = [pscustomobject][ordered]@{
            action = "graceful-reimport"
            requestedUtc = [DateTime]::UtcNow.ToString("o")
            previous = [pscustomobject][ordered]@{
                path = Get-OptionalProperty -Value $session -Name "programPath"
                sha256 = Get-OptionalProperty -Value $session -Name "programSha256"
            }
            requested = [pscustomobject][ordered]@{
                path = $script:expectedProgramPath
                sha256 = $script:expectedProgramSha256
            }
        }
        Set-Content -LiteralPath $completionFile -Value "" -Encoding ascii
        $deadline = [DateTime]::UtcNow.AddSeconds($StopTimeoutSeconds)
        do {
            Start-Sleep -Milliseconds 500
            $trackedProcess = Get-TrackedProcess -Session $session
            $probe = Test-GhidrAssistEndpoint
        } while (($trackedProcess -or $probe.ready) -and [DateTime]::UtcNow -lt $deadline)

        if ($trackedProcess) {
            Complete-Command (New-StatusResult `
                -State "refresh_timeout" `
                -Ok $false `
                -Session $session `
                -Process $trackedProcess `
                -Probe $probe `
                -Errors @(
                    "The managed Ghidra session did not stop within " +
                    "$StopTimeoutSeconds seconds for an artifact refresh; it was not terminated."
                ))
            return
        }
        if ($probe.ready) {
            Complete-Command (New-StatusResult `
                -State "refresh_endpoint_busy" `
                -Ok $false `
                -Session $session `
                -Process $null `
                -Probe $probe `
                -Errors @(
                    "The managed Ghidra process stopped, but another server " +
                    "still owns the endpoint; the new artifact was not imported."
                ))
            return
        }

        $session = $null
    }

    if ($trackedProcess) {
        if (-not $probe.ready) {
            $probe = Wait-ForReady `
                -Session $session `
                -TimeoutSeconds $ReadyTimeoutSeconds
            $trackedProcess = Get-TrackedProcess -Session $session
        }
        Complete-Command (New-StatusResult `
            -State $(if ($probe.ready) { "ready" } else { "starting" }) `
            -Ok ($null -ne $trackedProcess) `
            -Session $session `
            -Process $trackedProcess `
            -Probe $probe `
            -Warnings $(if (-not $probe.ready -and $trackedProcess) {
                @("Ghidra is still importing or analyzing; inspect the logs and call status again.")
            } else { @() }))
        return
    }

    if ($probe.ready) {
        Complete-Command (New-StatusResult `
            -State "external_ready" `
            -Ok $false `
            -Session $null `
            -Process $null `
            -Probe $probe `
            -Errors @("Port $Port already hosts an unmanaged GhidrAssistMCP server; refusing to claim it."))
        return
    }
    $unmanagedListenerPid = Get-ListenerPid
    if ($unmanagedListenerPid) {
        throw (
            "Port $Port is already owned by PID $unmanagedListenerPid, but it " +
            "did not identify as GhidrAssistMCP."
        )
    }

    if (-not $GhidraInstallDir) {
        throw "Start requires -GhidraInstallDir."
    }
    $resolvedGhidraRoot = Resolve-ExistingDirectory `
        -Path $GhidraInstallDir `
        -Description "Ghidra installation"
    $analyzeHeadlessName = if ($LauncherMode -eq "pyghidra-headless") {
        if ($env:OS -eq "Windows_NT") { "pyghidraRun.bat" } else { "pyghidraRun" }
    } else {
        if ($env:OS -eq "Windows_NT") { "analyzeHeadless.bat" } else { "analyzeHeadless" }
    }
    $analyzeHeadless = Join-Path `
        $resolvedGhidraRoot `
        "support\$analyzeHeadlessName"
    if (-not (Test-Path -LiteralPath $analyzeHeadless -PathType Leaf)) {
        throw "Ghidra headless launcher was not found: $analyzeHeadless"
    }

    $resolvedJavaHome = Resolve-JavaHome -RequestedJavaHome $JavaHome
    $extensionDirectory = Resolve-GhidraExtensionDirectory `
        -GhidraRoot $resolvedGhidraRoot `
        -RequestedDirectory $GhidraUserExtensionsDir
    $controllerScriptDirectory = Join-Path $repositoryRoot "tools\ghidra_scripts"
    $controllerServerScript = Join-Path `
        $controllerScriptDirectory `
        "CSXGAMCPStartServerScript.java"
    if (-not (Test-Path -LiteralPath $controllerServerScript -PathType Leaf)) {
        throw "The controller's Ghidra server adapter was not found: $controllerServerScript"
    }

    New-Item -ItemType Directory -Path $resolvedStateDirectory -Force | Out-Null
    $resolvedStateDirectory = Resolve-ExistingDirectory `
        -Path $resolvedStateDirectory `
        -Description "Ghidra MCP state directory"
    foreach ($ownedPath in @(
        $launchFile,
        $completionFile,
        $stdoutLog,
        $stderrLog,
        $exitReceipt
    )) {
        Assert-ChildPath -Parent $resolvedStateDirectory -Candidate $ownedPath
        if (Test-Path -LiteralPath $ownedPath) {
            Remove-Item -LiteralPath $ownedPath -Force
        }
    }

    $resolvedProjectDirectory = if ($ProjectDirectory) {
        Get-UnresolvedFullPath $ProjectDirectory
    } else {
        Join-Path $resolvedStateDirectory "projects"
    }
    New-Item -ItemType Directory -Path $resolvedProjectDirectory -Force | Out-Null
    $resolvedProjectDirectory = Resolve-ExistingDirectory `
        -Path $resolvedProjectDirectory `
        -Description "Ghidra project directory"
    $projectFile = Join-Path $resolvedProjectDirectory "$ProjectName.gpr"
    $projectExists = Test-Path -LiteralPath $projectFile -PathType Leaf
    $resolvedProgramPath = $null
    $resolvedProgramSha256 = $null
    if ($ProgramPath) {
        $resolvedProgramPath = (Get-Item -LiteralPath $ProgramPath -ErrorAction Stop).FullName
        if (-not (Test-Path -LiteralPath $resolvedProgramPath -PathType Leaf)) {
            throw "Program is not a file: $resolvedProgramPath"
        }
        if (-not $PSBoundParameters.ContainsKey("ProgramName")) {
            $ProgramName = Split-Path -Leaf $resolvedProgramPath
        }
        $resolvedProgramSha256 = (
            Get-FileHash -LiteralPath $resolvedProgramPath -Algorithm SHA256
        ).Hash
    }
    if (-not $projectExists -and -not $resolvedProgramPath) {
        throw "The project does not exist; first start requires -ProgramPath."
    }

    $savedProgramPath = Get-OptionalProperty -Value $session -Name "programPath"
    $savedProgramSha256 = Get-OptionalProperty -Value $session -Name "programSha256"
    $refreshProgram = $projectExists -and $programPathExplicit -and (
        -not $savedProgramPath -or
        -not $savedProgramSha256 -or
        -not $resolvedProgramPath.Equals(
            [string] $savedProgramPath,
            [StringComparison]::OrdinalIgnoreCase
        ) -or
        -not $resolvedProgramSha256.Equals(
            [string] $savedProgramSha256,
            [StringComparison]::OrdinalIgnoreCase
        )
    )
    $mode = if (-not $projectExists -or $refreshProgram) { "import" } else { "process" }
    $arguments = [Collections.Generic.List[string]]::new()
    if ($LauncherMode -eq "pyghidra-headless") {
        $arguments.Add("--headless")
    }
    $arguments.Add($resolvedProjectDirectory)
    $arguments.Add($ProjectName)
    if ($mode -eq "import") {
        $arguments.Add("-import")
        $arguments.Add($resolvedProgramPath)
        if ($projectExists) {
            $arguments.Add("-overwrite")
        }
    } else {
        $arguments.Add("-process")
        $arguments.Add($ProgramName)
    }
    if ($mode -eq "process" -or $SkipAnalysis) {
        $arguments.Add("-noanalysis")
    }
    $arguments.Add("-scriptPath")
    $arguments.Add($controllerScriptDirectory)
    $arguments.Add("-postScript")
    $arguments.Add("CSXGAMCPStartServerScript.java")
    $arguments.Add("host=$loopbackHost")
    $arguments.Add("port=$Port")
    $arguments.Add("wait=true")
    $arguments.Add("completion_file=$completionFile")

    $launch = [ordered]@{
        schemaVersion = 1
        launcher = $analyzeHeadless
        launcherMode = $LauncherMode
        arguments = @($arguments)
        javaHome = $resolvedJavaHome
        workingDirectory = $repositoryRoot
        stdoutLog = $stdoutLog
        stderrLog = $stderrLog
        exitReceipt = $exitReceipt
    }
    Write-AtomicJson -Path $launchFile -Value $launch

    $hostScript = Join-Path $PSScriptRoot "ghidra-mcp-headless-host.ps1"
    $powerShell = Get-Command pwsh -ErrorAction Stop
    $startInfo = [Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = $powerShell.Source
    $startInfo.WorkingDirectory = $repositoryRoot
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    # Headless launchers must see EOF instead of waiting for console input.
    $startInfo.RedirectStandardInput = $true
    foreach ($argument in @(
        "-NoLogo",
        "-NoProfile",
        "-NonInteractive",
        "-File",
        $hostScript,
        "-LaunchFile",
        $launchFile
    )) {
        $null = $startInfo.ArgumentList.Add($argument)
    }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $startInfo
    if (-not $process.Start()) {
        throw "Unable to start the Ghidra headless host."
    }
    $process.StandardInput.Close()

    $session = [ordered]@{
        schemaVersion = 1
        processId = $process.Id
        processStartUtc = $process.StartTime.ToUniversalTime().ToString("o")
        startedUtc = [DateTime]::UtcNow.ToString("o")
        endpoint = $endpoint
        ghidraInstallDir = $resolvedGhidraRoot
        ghidraUserExtensionsDir = $extensionDirectory
        javaHome = $resolvedJavaHome
        projectDirectory = $resolvedProjectDirectory
        projectName = $ProjectName
        programPath = $resolvedProgramPath
        programSha256 = $resolvedProgramSha256
        artifactRefresh = $artifactRefresh
        programName = $ProgramName
        launcherMode = $LauncherMode
        mode = $mode
        completionFile = $completionFile
        stdoutLog = $stdoutLog
        stderrLog = $stderrLog
        exitReceipt = $exitReceipt
    }
    Write-AtomicJson -Path $sessionFile -Value $session
    $session = Read-Session -SessionFile $sessionFile

    $probe = Wait-ForReady `
        -Session $session `
        -TimeoutSeconds $ReadyTimeoutSeconds
    $trackedProcess = Get-TrackedProcess -Session $session
    if ($probe.ready) {
        $listenerPid = Get-ListenerPid
        if ($listenerPid) {
            $session = Save-ListenerBinding `
                -Session $session `
                -ListenerProcessId $listenerPid
        }
    }
    $state = if ($probe.ready) {
        "ready"
    } elseif ($trackedProcess) {
        "starting"
    } else {
        "failed"
    }
    $errors = if ($state -eq "failed") {
        @("Ghidra exited before the MCP endpoint became ready; inspect the logs.")
    } else {
        @()
    }
    $warnings = if ($state -eq "starting") {
        @("Ghidra is still importing or analyzing; inspect the logs and call status again.")
    } else {
        @()
    }
    Complete-Command (New-StatusResult `
        -State $state `
        -Ok ($state -ne "failed") `
        -Session $session `
        -Process $trackedProcess `
        -Probe $probe `
        -Warnings $warnings `
        -Errors $errors)
} catch {
    Complete-Command ([pscustomobject][ordered]@{
        schemaVersion = 1
        ok = $false
        action = $Action
        state = "error"
        endpoint = $endpoint
        warnings = @()
        errors = @($_.Exception.Message)
    })
}
