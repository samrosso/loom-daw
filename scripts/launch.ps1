<#
.SYNOPSIS
    Launches an isolated Loom GUI for an agent to drive over CDP.

.DESCRIPTION
    Runs a snapshot copy of Loom.exe (scripts/lib/LoomRun.ps1) as an allowed
    second instance, with its own loom.log, its own WebView2 profile and a
    free remote-debugging port. Several agents can each run one, next to the
    user's own Loom, and build\ stays free to relink.

    Prints PID, CDP port and log path, then returns. Drive it with a node
    script importing scripts/perf/cdp.mjs, with LOOM_CDP_PORT set to the
    printed port. Stop it with Stop-Process -Id <pid> when done.

.PARAMETER Uncapped
    Disables vsync and the frame-rate limit, for frame-time benchmarks
    that need numbers above the display refresh.

.PARAMETER Project
    Optional .loomproj to open at launch. Must live under plain %TEMP%,
    not the Claude scratchpad, which Loom.exe cannot read or write.

.EXAMPLE
    .\scripts\launch.ps1
    $env:LOOM_CDP_PORT = '<port>'; node my-check.mjs
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')] [string] $Config = 'Release',
    [ValidateSet('ninja', 'vs')]      [string] $Generator = 'ninja',
    [switch] $Build,
    [string] $Project,
    # Lift vsync and the frame-rate limit, so perf runs can measure above
    # the display refresh. Benchmarks only: it burns GPU for nothing.
    [switch] $Uncapped
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'lib\LoomRun.ps1')

$run = Invoke-LoomBuildAndSnapshot -Config $Config -Generator $Generator -SkipBuild:(-not $Build) -Tag 'gui'

# Ask the OS for a free port, then hand it to WebView2.
$listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, 0)
$listener.Start()
$port = $listener.LocalEndpoint.Port
$listener.Stop()

$launchArgs = @()
if ($Project) { $launchArgs += "`"$Project`"" }

Set-LoomRunEnv $run
$browserArgs = "--remote-debugging-port=$port"
if ($Uncapped) { $browserArgs += ' --disable-gpu-vsync --disable-frame-rate-limit' }
$env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS = $browserArgs
try {
    $proc = if ($launchArgs) { Start-Process -FilePath $run.Exe -ArgumentList $launchArgs -PassThru }
            else             { Start-Process -FilePath $run.Exe -PassThru }
}
finally {
    Clear-LoomRunEnv
    Remove-Item Env:\WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS -ErrorAction SilentlyContinue
}

Write-Host "Loom launched" -ForegroundColor Green
Write-Host "    pid      $($proc.Id)"
Write-Host "    cdp port $port   (set LOOM_CDP_PORT=$port for scripts/perf/cdp.mjs)"
Write-Host "    log      $($run.Log)"
