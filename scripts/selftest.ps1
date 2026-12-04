<#
.SYNOPSIS
    Runs the frontend self-test and reports pass/fail.

.DESCRIPTION
    LOOM_SELFTEST=1 runs ui/src/SelfTestPanel.tsx's bridge call sequence.
    Results are grepped from loom.log.
    Not covered: palette drag-and-drop and keyboard delete.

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

# Own log, so parallel Looms can't interleave.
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
