<#
.SYNOPSIS
UI performance harness. Launches the built Loom.exe with WebView2 remote
debugging on, builds a synthetic heavy graph over CDP, and measures frame
rate and main-thread cost across idle/playing/pan/zoom scenarios.

.DESCRIPTION
Does not build. Run .\scripts\build.ps1 (or `npm run build` in ui/ for a
frontend-only change) first. The graph is synthetic and never saved; the
app starts on a blank unsaved project, so autosave cannot fire. The Loom
process this script launches is killed at the end.

Results land in build\perf\<Label>\results.json plus one .cpuprofile per
scenario. A one-line-per-scenario summary is printed. Each line also carries
React commits and rendered component fibers per second (counted through a fake
React DevTools hook, see profile.mjs), and the playing scenarios list their top
rendering components.

.PARAMETER Chains
Number of 7-node effect chains (plus one LFO each) to add. 12 gives the
98-node baseline graph.

.PARAMETER Label
Output folder name under build\perf.

.PARAMETER Trace
Also record a devtools timeline trace of the playing graph (trace.mjs) and
print its main-thread breakdown.

.PARAMETER TraceMode
With -Trace: "visible" (default) traces as is. "hidden" first hides the signal
field canvas and the React Flow renderer and turns the field's shader draw into
a no-op, so the trace shows only what is left of the main-thread cost.
"field-off" keeps the graph visible and only stops the shader draw.

.PARAMETER Shots
Instead of the benchmark, build the graph, play it and write visual parity
screenshots (shots.mjs) to build\perf\step2-shots\<Shots>-*.png. Pass "before"
or "after".

.PARAMETER FieldShots
Like -Shots but for the Signal Field with the field drawing (shots-field.mjs):
writes <FieldShots>-<view>.png to build\perf\step3-shots, one set per entry of
-Scales. Pass "before" or "after".

.PARAMETER Scales
With -FieldShots: comma-separated field resolution scales applied through
window.__loomSignalField.tune, quoted: -Scales "0.5,0.75,1". "-" leaves the
build as is, for a build that predates the tune API.

.PARAMETER Only
Comma-separated scenario number prefixes to run, quoted so PowerShell does not
split it: -Only "03,06". The graph
is always built and played; other scenarios are skipped.

.PARAMETER Verify
Run only the checks instead of the benchmark. verify-live.mjs builds a small
graph with real signal, plays it, and samples the live overlay's debug API
(window.__loomLiveOverlay) to assert that every category of tick-rate visual
keeps changing: the Meter node and Mixer dB meters, the compressor GR gauge, the
Filter spectrum, LFO, Custom Curve and piano roll playheads, the knob modulation
dot, the wire layer's levels, and the Meter node's Spectrum/Scope/Goniometer/
Loudness/Correlation views. It also checks that .react-flow__nodes sees zero DOM
mutations during playback, that the toolbar's time and beat indicator still move,
and that a docked editor panel still draws its playhead through the DOM fallback.
verify-renders.mjs then adds one of each live-data node kind and asserts the UI
commits almost no React renders while playing, for every Meter view. Prints
PASS or FAIL per item and sets the exit code, so later steps can re-run it
after touching how live data flows.

.PARAMETER Drag
Pointer-to-canvas latency run (drag-latency.mjs) instead of the benchmark. Builds
the graph in-page (-Chains, default 12 = 98 nodes), fits the view, optionally
plays, then drives a sinusoidal mouse gesture over CDP at about 8 ms cadence for
~2.5 s on a node header (-DragScenario node) or on empty pane (pan). An in-page
recorder reports input-to-rAF, DOM position age, spatial lag, rAF interval, queue
delay and handler sync time; a CDP trace gives EventLatency per event type and
stage, main-thread task time per frame and GPU busy time; a CPU profile gives the
top JS self/inclusive functions (source-mapped). Results print and land in
build\perf\<Label>\drag-<scenario>.json (+ .cpuprofile). The whole run, Loom launch
to Loom kill, has a hard 9.5 s budget and the measured wall time is printed;
Loom is killed as soon as the last CDP call is done (trace parsing happens after).

.PARAMETER DragScenario
With -Drag: "node" (drag a node by its header, default) or "pan" (drag empty pane).

.PARAMETER Playing
With -Drag: start transport playback before the gesture (default is stopped).

.PARAMETER Toggles
With -Drag: comma-separated A/B switches, quoted: -Toggles "NO_FIELD,NO_BG". Names:
NO_FIELD (signal field drawArrays becomes a no-op), NO_WIRES_CANVAS (.live-wires
hidden), NO_OVERLAY (.live-overlay hidden), NO_BG (.react-flow__background hidden),
NO_MINIMAP (.react-flow__minimap hidden), NO_EDGES (.react-flow__edges hidden),
plus NO_PROFILE / NO_TRACE to skip the CPU profile / trace (both perturb timing).
REACT adds the React commit/fiber counter (one extra reload of the empty app,
about 0.7 s). They are exported as LOOM_<name>=1 for the run. LOOM_DRAG_SECONDS
and LOOM_DRAG_CADENCE_MS in the environment override the gesture length and spacing.

.PARAMETER FastStart
With -Drag: Loom itself needs 4.6 s (ASIO device configured in Settings.xml) to 6-8 s
(ASIO, measured) before its window and the debugging port exist, which leaves too little of
the 10 s budget. This temporarily blanks audioOutputDeviceName/audioDeviceType in
%APPDATA%\Loom\Settings.xml so Loom opens the default device instead, and restores the
file byte for byte (backup in build\perf\<Label>\Settings.orig.xml) after Loom exits.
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

# Wait for any WebView2 process from a previous run to release the port.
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
# PowerShell 5.1 turns any native stderr line into a terminating error under 'Stop'.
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




