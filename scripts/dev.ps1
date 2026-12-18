<#
.SYNOPSIS
    Live UI session: Vite hot reload plus the Control API.

.DESCRIPTION
    Starts Vite if needed, then Loom on it.
    Edits under ui/src show without a relaunch.
    The Control API is forced on, default discovery file.
    Prints PIDs. Stop both with Stop-Process when done.
    -Build builds first. -Cdp adds a debugging port.
    -Project opens a .loomproj under plain %TEMP%.
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')] [string] $Config = 'Release',
    [switch] $Build,
    [string] $Project,
    [switch] $Cdp
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'lib\LoomRun.ps1')

$devUrl = 'http://localhost:5173/'
$uiDir = Join-Path $script:LoomRepoRoot 'ui'
$node = @('C:\Program Files\nodejs\node.exe', "$env:LOCALAPPDATA\Programs\nodejs\node.exe") |
        Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $node) { throw 'node.exe not found' }
$viteJs = Join-Path $uiDir 'node_modules\vite\bin\vite.js'
if (-not (Test-Path $viteJs)) { throw 'ui/node_modules missing. Run scripts\build.ps1 once.' }

function Test-DevServer {
    try { (Invoke-WebRequest -Uri $devUrl -UseBasicParsing -TimeoutSec 2).StatusCode -eq 200 } catch { $false }
}

$run = Invoke-LoomBuildAndSnapshot -Config $Config -SkipBuild:(-not $Build) -Tag 'dev'

$vite = $null
if (Test-DevServer) {
    Write-Host 'Vite dev server already running, reusing it' -ForegroundColor DarkGray
} else {
    $viteLog = Join-Path $run.Dir 'vite.log'
    $vite = Start-Process -FilePath $node -ArgumentList "`"$viteJs`"" -WorkingDirectory $uiDir `
            -WindowStyle Hidden -PassThru -RedirectStandardOutput $viteLog -RedirectStandardError "$viteLog.err"
    $deadline = (Get-Date).AddSeconds(30)
    while (-not (Test-DevServer)) {
        if ((Get-Date) -gt $deadline -or $vite.HasExited) { throw "Vite did not start. See $viteLog" }
        Start-Sleep -Milliseconds 300
    }
}

$launchArgs = @()
if ($Project) { $launchArgs += "`"$Project`"" }

Set-LoomRunEnv $run
$env:LOOM_UI_DEV_URL = $devUrl
$env:LOOM_CONTROL_API = '1'
$port = $null
if ($Cdp) {
    $listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, 0)
    $listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
    $env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS = "--remote-debugging-port=$port"
}
try {
    $proc = if ($launchArgs) { Start-Process -FilePath $run.Exe -ArgumentList $launchArgs -PassThru }
            else             { Start-Process -FilePath $run.Exe -PassThru }
}
finally {
    Clear-LoomRunEnv
    foreach ($v in 'LOOM_UI_DEV_URL', 'LOOM_CONTROL_API', 'WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS') {
        Remove-Item "Env:\$v" -ErrorAction SilentlyContinue
    }
}

# A stale file from an earlier run must not count.
$discovery = Join-Path $env:APPDATA 'Loom\control-api.json'
$apiReady = $false
$deadline = (Get-Date).AddSeconds(30)
while (-not $apiReady -and (Get-Date) -lt $deadline -and -not $proc.HasExited) {
    Start-Sleep -Milliseconds 300
    if (-not (Test-Path $discovery) -or (Get-Item $discovery).LastWriteTime -lt $proc.StartTime) { continue }
    try {
        $info = Get-Content $discovery -Raw | ConvertFrom-Json
        $tcp = New-Object System.Net.Sockets.TcpClient
        $tcp.Connect('127.0.0.1', [int]$info.port); $tcp.Close()
        $apiReady = $true
    } catch { }
}
if (-not $apiReady) { Write-Warning "Control API not answering after 30s. See $($run.Log)" }

Write-Host 'Loom dev session launched' -ForegroundColor Green
Write-Host "    loom pid  $($proc.Id)"
if ($vite) { Write-Host "    vite pid  $($vite.Id)" }
Write-Host "    ui        $devUrl (hot reload)"
Write-Host "    api       $discovery"
if ($port) { Write-Host "    cdp port  $port" }
Write-Host "    log       $($run.Log)"
