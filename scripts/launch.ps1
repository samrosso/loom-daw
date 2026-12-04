<#
.SYNOPSIS
    Launches an isolated Loom GUI to drive over CDP.

.DESCRIPTION
    Runs a snapshot copy with own log and WebView2 profile.
    Prints PID, CDP port and log path, then returns.
    Drive it via scripts/perf/cdp.mjs with LOOM_CDP_PORT set.
    Stop with Stop-Process -Id <pid>.

.PARAMETER Uncapped
    Disables vsync and frame limit, for benchmarks.

.PARAMETER Project
    .loomproj to open. Must be under plain %TEMP%.
    Loom.exe cannot access the Claude scratchpad.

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
    # No vsync or frame limit. Benchmarks only: burns GPU.
    [switch] $Uncapped
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'lib\LoomRun.ps1')

$run = Invoke-LoomBuildAndSnapshot -Config $Config -Generator $Generator -SkipBuild:(-not $Build) -Tag 'gui'

# Take a free OS port for WebView2.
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
