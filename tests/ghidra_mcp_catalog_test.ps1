$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$controller = Join-Path $PSScriptRoot '..\tools\ghidra-mcp-control.ps1'
$parseErrors = $null
$syntax = [Management.Automation.Language.Parser]::ParseFile(
    $controller, [ref] $null, [ref] $parseErrors)
if ($parseErrors.Count) { throw 'Controller parse failed.' }
foreach ($name in @('Get-McpResponseJson', 'Test-GhidrAssistEndpoint')) {
    $definition = $syntax.Find({
        param($node)
        $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name
    }, $true)
    . ([scriptblock]::Create($definition.Extent.Text))
}

$endpoint = 'http://127.0.0.1:8080/mcp'
function Test-LoopbackPort { return $true }
function Invoke-WebRequest {
    param($Method, $Uri, $Headers, $Body, $TimeoutSec, [switch] $UseBasicParsing)
    if ($Method -eq 'Delete') {
        $script:closed++
        return
    }
    $request = $Body | ConvertFrom-Json
    switch ($request.method) {
        'initialize' {
            return [pscustomobject]@{
                Headers = @{ 'Mcp-Session-Id' = 'test-session' }
                Content = '{"result":{"serverInfo":{"name":"ghidrassistmcp"},"protocolVersion":"2025-11-25"}}'
            }
        }
        'notifications/initialized' { return }
        'tools/list' {
            if ($Headers['MCP-Protocol-Version'] -ne '2025-11-25') {
                throw 'Negotiated protocol version was not retained.'
            }
            return [pscustomobject]@{ Content = (@{
                result = @{ tools = @($script:names | ForEach-Object { @{ name = $_ } }) }
            } | ConvertTo-Json -Depth 6 -Compress) }
        }
        'tools/call' {
            $script:called = $request.params.name
            $listing = "Open Programs:`n`n1. Target.exe [ACTIVE]`n   Project Path: /Target.exe`n   Executable Path: /samples/Target.exe`n"
            return [pscustomobject]@{ Content = (@{
                result = @{ isError = $script:toolError; content = @(@{ type = 'text'; text = $listing }) }
            } | ConvertTo-Json -Depth 6 -Compress) }
        }
        default { throw "Unexpected operation $($request.method)" }
    }
}

$cases = @(
    @{ names = @('list_open_programs'); expected = 'list_open_programs'; toolError = $false },
    @{ names = @('list_binaries'); expected = 'list_binaries'; toolError = $false },
    @{ names = @('list_binaries', 'list_open_programs'); expected = 'list_open_programs'; toolError = $false },
    @{ names = @('eval_python'); expected = $null; toolError = $false },
    @{ names = @('list_open_programs'); expected = 'list_open_programs'; toolError = $true }
)
foreach ($case in $cases) {
    $script:names = $case.names
    $script:toolError = $case.toolError
    $script:closed = 0
    $script:called = $null
    $result = Test-GhidrAssistEndpoint
    if ($script:called -ne $case.expected -or $script:closed -ne 1) {
        throw "Wrong tool or session cleanup for $($case.names -join ',')."
    }
    $expectedReady = $null -ne $case.expected -and -not $case.toolError
    if ($result.ready -ne $expectedReady) {
        throw "Wrong readiness for $($case.names -join ','): $($result.error)"
    }
    if ($expectedReady -and ($result.activeProgram.name -ne 'Target.exe' -or
            $result.activeProgram.projectPath -ne '/Target.exe')) {
        throw 'Program identity was not preserved.'
    }
}
Write-Output 'Passed five Ghidra MCP catalog/readiness cases.'
