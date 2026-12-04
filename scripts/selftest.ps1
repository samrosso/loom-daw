<#
.SYNOPSIS
    Drives the frontend self-test (ui/src/SelfTestPanel.tsx) and reports pass/fail.

.DESCRIPTION
    Sets LOOM_SELFTEST=1, which MainComponent.cpp turns into a ?selftest=1 URL
    flag; the frontend then runs a scripted sequence of real bridge calls
    (addNode, connectEdge, setParam, duplicateNode, moveNode, undo, redo,
    disconnectEdge, removeNode) and reports each step's result both on-screen
    and via the logMessage native function, so this script can verify by
    grepping loom.log rather than reading a screenshot.

    This exercises the actual JS -> native function -> ProjectController ->
    GraphModel/ProjectState -> response -> store -> React path — the same
    code a real drag/connect/delete gesture drives — not a bypass of it.
    What it does NOT cover: literal mouse drag-and-drop from the palette and
    keyboard-driven delete, which rely on React Flow's own tested onDrop/
    deleteKeyCode handling rather than custom code of ours.

.PARAMETER Config
    Debug or Release. Default Release.

.EXAMPLE
    .\scripts\selftest.ps1
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')] [string] $Config = 'Release',
    [ValidateSet('ninja', 'vs')]      [string] $Generator = 'ninja'
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot

# This run's own log, so a parallel agent's Loom can't interleave lines.
$logPath = Join-Path $env:TEMP "LoomRuns\selftest-$PID.log"
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $logPath) | Out-Null
if (Test-Path $logPath) { Remove-Item $logPath -Force }

$env:LOOM_SELFTEST = '1'
try
{
    & (Join-Path $PSScriptRoot 'screenshot.ps1') -Config $Config -Generator $Generator `
        -Out (Join-Path $repoRoot 'build\selftest.png') -SettleMs 20000 -LogFile $logPath
}
finally
{
    Remove-Item Env:\LOOM_SELFTEST -ErrorAction SilentlyContinue
}

$summaryLine = if (Test-Path $logPath) { Select-String -Path $logPath -Pattern 'SELFTEST (PASS|FAIL)' | Select-Object -Last 1 }

Write-Host "`n=== Self-test result ===" -ForegroundColor Cyan

if (-not $summaryLine)
{
    Write-Host 'No SELFTEST line found in $logPath — the frontend self-test did not complete.' -ForegroundColor Red
    Write-Host 'Check build\selftest.png and the log above for where it got stuck.'
    exit 1
}

Write-Host $summaryLine.Line

if ($summaryLine.Line -match 'SELFTEST PASS')
{
    Write-Host 'Self-test PASSED' -ForegroundColor Green
    exit 0
}
else
{
    Write-Host 'Self-test FAILED' -ForegroundColor Red
    exit 1
}
