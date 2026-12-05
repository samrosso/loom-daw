<#
.SYNOPSIS
UI performance harness over CDP on a synthetic graph.

.DESCRIPTION
Does not build. Run build.ps1 or `npm run build` first.
The graph is never saved. The launched Loom is killed.
Results go to build\perf\<Label>.

.PARAMETER Chains
7-node effect chains, each with an LFO. 12 = 98 nodes.

.PARAMETER Label
Output folder under build\perf.

.PARAMETER Trace
Also record and summarize a devtools trace via trace.mjs.

.PARAMETER TraceMode
visible by default. Also hidden or field-off.

.PARAMETER Shots
"before" or "after": parity screenshots instead of benchmarking.

.PARAMETER FieldShots
Like -Shots, with the Signal Field drawing.

.PARAMETER Scales
With -FieldShots: field scales, quoted "0.5,0.75,1". "-" keeps build default.

.PARAMETER Only
Scenario prefixes to run, quoted: -Only "03,06".

.PARAMETER Verify
Run verify-live.mjs and verify-renders.mjs checks instead. Sets exit code.

.PARAMETER Drag
Pointer latency run via drag-latency.mjs. Hard 9.5 s budget.

.PARAMETER DragScenario
With -Drag: "node" by default, or "pan".

.PARAMETER Playing
With -Drag: start playback before the gesture.

.PARAMETER Toggles
With -Drag, quoted "NO_FIELD,NO_BG". Names: NO_FIELD, NO_WIRES_CANVAS, NO_OVERLAY,
NO_BG, NO_MINIMAP, NO_EDGES, NO_PROFILE, NO_TRACE, REACT.
Exported as LOOM_<name>=1.

.PARAMETER FastStart
With -Drag: ASIO startup eats the budget.
Temporarily blanks the audio device in %APPDATA%\Loom\Settings.xml.
Restored byte for byte after exit.
#>
param(
    [int]$Chains = 12,
    [string]$Label = "run",
    [switch]$Trace,
    [ValidateSet("visible", "hidden", "field-off")][string]$TraceMode = "visible",
    [switch]$Verify,
    [string]$Only = "",
    [string]$Shots = "",
    [string]$FieldShots = "",
    [string]$Scales = "-",
    [ValidateSet("light", "heavy")][string]$Recipe = "light",
    [switch]$Drag,
    [ValidateSet("node", "pan")][string]$DragScenario = "node",
    [switch]$Playing,
    [string]$Toggles = "",
    [switch]$FastStart
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$exe = Join-Path $root 'build\Loom_artefacts\Release\Loom.exe'
$node = 'C:\Program Files\nodejs\node.exe'
if (-not (Test-Path $exe)) { throw "Loom.exe not found at $exe. Build first." }
if (Get-Process Loom -ErrorAction SilentlyContinue) { throw 'A Loom process is already running. Close it first: WebView2 would reuse its browser process and ignore the debugging port.' }

$out = Join-Path $root "build\perf\$Label"
New-Item -ItemType Directory -Force $out | Out-Null

# Wait for a previous WebView2 to release the port.
for ($i = 0; $i -lt 30; $i++) {
    $c = New-Object System.Net.Sockets.TcpClient
    try { $c.Connect('127.0.0.1', 9222); $c.Close(); Start-Sleep -Milliseconds 500 } catch { break }
}

$env:WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS = '--remote-debugging-port=9222'
$settingsPath = Join-Path $env:APPDATA 'Loom\Settings.xml'
$settingsBackup = $null
if ($FastStart -and (Test-Path $settingsPath)) {
    $settingsBackup = Join-Path $out 'Settings.orig.xml'
    Copy-Item $settingsPath $settingsBackup -Force
    $xml = [System.IO.File]::ReadAllText($settingsPath) -replace 'audioOutputDeviceName="[^"]*"', 'audioOutputDeviceName=""' -replace 'audioDeviceType="[^"]*"', 'audioDeviceType=""'
    [System.IO.File]::WriteAllText($settingsPath, $xml, (New-Object System.Text.UTF8Encoding($false)))
}
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$proc = Start-Process $exe -PassThru
# PowerShell 5.1 treats native stderr as terminating under 'Stop'.
$ErrorActionPreference = 'Continue'
$verifyExit = 0
$toggleEnv = @()
$nodeProc = $null
try {
    if ($Drag) {
        $sentinel = Join-Path $out "drag-$DragScenario.done"
        Remove-Item $sentinel -ErrorAction SilentlyContinue
        foreach ($t in ($Toggles -split ',' | Where-Object { $_ })) {
            $n = $t.Trim().ToUpper(); if (-not $n.StartsWith('LOOM_')) { $n = "LOOM_$n" }
            Set-Item "Env:$n" '1'; $toggleEnv += $n
        }
        $script = Join-Path $PSScriptRoot 'drag-latency.mjs'
        $nodeArgs = "`"$script`" $DragScenario $(if ($Playing) { 1 } else { 0 }) `"$out`" $Chains `"$sentinel`""
        $nodeProc = Start-Process $node -ArgumentList $nodeArgs -NoNewWindow -PassThru -RedirectStandardOutput (Join-Path $out "drag-$DragScenario.txt") -RedirectStandardError (Join-Path $out "drag-$DragScenario.err.txt")
        $budgetMs = 9500; $status = 'ok'
        while (-not (Test-Path $sentinel)) {
            if ($nodeProc.HasExited) { $status = "node exited $($nodeProc.ExitCode) before finishing"; break }
            if ($sw.ElapsedMilliseconds -gt $budgetMs) { $status = 'TIMEOUT (budget exceeded)'; break }
            Start-Sleep -Milliseconds 25
        }
        $wallMs = $sw.ElapsedMilliseconds
        Stop-Process -Id $proc.Id -ErrorAction SilentlyContinue
        if ($status -eq 'TIMEOUT (budget exceeded)') { Stop-Process -Id $nodeProc.Id -ErrorAction SilentlyContinue }
        else { $null = $nodeProc.WaitForExit(40000) }
        "DRAG RUN $DragScenario $(if ($Playing) { 'playing' } else { 'stopped' }) toggles=[$Toggles] status=$status launch-to-kill wall=${wallMs}ms (budget ${budgetMs}ms)"
        Get-Content (Join-Path $out "drag-$DragScenario.txt")
        $errTxt = Get-Content (Join-Path $out "drag-$DragScenario.err.txt") -ErrorAction SilentlyContinue
        if ($errTxt) { "--- stderr ---"; $errTxt | Select-Object -First 15 }
        exit 0
    }
    if ($Shots) {
        & $node (Join-Path $PSScriptRoot 'shots.mjs') (Join-Path $root 'build\perf\step2-shots') $Shots *> (Join-Path $out 'shots.txt')
        Get-Content (Join-Path $out 'shots.txt')
        exit $LASTEXITCODE
    }
    if ($FieldShots) {
        & $node (Join-Path $PSScriptRoot 'shots-field.mjs') (Join-Path $root 'build\perf\step3-shots') $FieldShots $Scales *> (Join-Path $out 'shots.txt')
        Get-Content (Join-Path $out 'shots.txt')
        exit $LASTEXITCODE
    }
    if ($Verify) {
        & $node (Join-Path $PSScriptRoot 'verify-live.mjs') *> (Join-Path $out 'verify-live.txt')
        $verifyExit = $LASTEXITCODE
        Get-Content (Join-Path $out 'verify-live.txt')
        # Same Loom, graph kept: now count React renders across every live-data node kind.
        & $node (Join-Path $PSScriptRoot 'verify-renders.mjs') *> (Join-Path $out 'verify-renders.txt')
        if ($LASTEXITCODE -ne 0) { $verifyExit = $LASTEXITCODE }
        Get-Content (Join-Path $out 'verify-renders.txt')
        exit $verifyExit
    }
    & $node (Join-Path $PSScriptRoot 'profile.mjs') $Chains $out $Recipe $Only *> (Join-Path $out 'console.txt')
    if ($LASTEXITCODE -ne 0) { Write-Warning "profile.mjs exited $LASTEXITCODE; partial results follow" }
    if ($Trace) {
        & $node (Join-Path $PSScriptRoot 'trace.mjs') $out 1 trace $TraceMode *> (Join-Path $out 'trace.txt')
        Get-Content (Join-Path $out 'trace.txt') | Select-Object -First 30
    }
}
finally {
    Stop-Process -Id $proc.Id -ErrorAction SilentlyContinue
    if ($nodeProc -and -not $nodeProc.HasExited) { Stop-Process -Id $nodeProc.Id -ErrorAction SilentlyContinue }
    foreach ($n in $toggleEnv) { Remove-Item "Env:$n" -ErrorAction SilentlyContinue }
    if ($settingsBackup) {
        $null = $proc.WaitForExit(5000)
        Copy-Item $settingsBackup $settingsPath -Force
    }
    Remove-Item Env:\WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS -ErrorAction SilentlyContinue
}

$results = Get-Content (Join-Path $out 'results.json') -Raw | ConvertFrom-Json
foreach ($r in $results) {
    if ($r.graph) { "graph: $($r.graph.nodes) nodes, $($r.graph.edges) edges"; continue }
    if ($r.audio) { "audio: recipe $($r.audio.recipe), cpu $($r.audio.audioCpuLoad), xruns $($r.audio.xruns), native tick $($r.audio.uiTickMs)ms, buffer $($r.audio.bufferSize) @ $($r.audio.sampleRate)"; continue }
    if ($r.skipped) { continue }
    if ($r.stillness) { "dom stillness (2s, .react-flow__nodes): $($r.stillness.mutations) mutations on $($r.stillness.elements) elements"; continue }
    if ($r.aborted) { "ABORTED: $($r.aborted)"; continue }
    if ($null -ne $r.edgesWithSignal) { "edges carrying signal: $($r.edgesWithSignal)"; continue }
    '{0,-26} fps {1,5}  p50 {2,6}ms  p95 {3,6}ms  busy {4,6}%  script {5,5}%  commits/s {6,6}  fibers/s {7,7}  dom {8}' -f $r.scenario, $r.fps, $r.frameP50ms, $r.frameP95ms, $r.mainThreadBusyPct, $r.scriptPct, $r.reactCommitsPerSec, $r.fibersRenderedPerSec, $r.domNodes
    if ($r.fibersRenderedPerSec -gt 0 -and $r.scenario -match 'playing') {
        $r.topComponents | Select-Object -First 15 | ForEach-Object { "      $_" }
    }
}




