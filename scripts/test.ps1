<#
.SYNOPSIS
    Builds Loom and runs unit tests headlessly.

.DESCRIPTION
    Runs a snapshot copy with --run-tests in %TEMP%\LoomRuns.
    Prints the summary and every "!!!" failure line.
    The run folder keeps stdout.txt and loom.log.

.PARAMETER Config
    Debug or Release. Default Release.

.PARAMETER SkipBuild
    Run the existing binary without rebuilding.

.EXAMPLE
    .\scripts\test.ps1
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')] [string] $Config = 'Release',
    [ValidateSet('ninja', 'vs')]      [string] $Generator = 'ninja',
    [switch] $SkipBuild,
    # Comma-separated juce::UnitTest names to run instead of the whole suite.
    [string] $Filter = '',
    # Force parallel rendering with N threads or "auto".
    [string] $RenderThreads = ''
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'lib\LoomRun.ps1')

# Build and snapshot under one lock hold, then run.
# Others can relink build\ while tests run.
$run = Invoke-LoomBuildAndSnapshot -Config $Config -Generator $Generator -SkipBuild:$SkipBuild -Tag 'test'

Write-Host "`n=== Running unit tests ===" -ForegroundColor Cyan
Write-Host "    $($run.Exe)`n" -ForegroundColor DarkGray

# GUI-subsystem exe: needs Start-Process -Wait for exit code.
# stdout carries the summary and failures.
$testArg = if ($Filter) { "--run-tests=$Filter" } else { '--run-tests' }
if ($RenderThreads) { $testArg = "$testArg --render-threads=$RenderThreads" }
$stdout = Join-Path $run.Dir 'stdout.txt'
Set-LoomRunEnv $run
try {
    $proc = Start-Process -FilePath $run.Exe -ArgumentList $testArg -NoNewWindow -Wait -PassThru `
                          -RedirectStandardOutput $stdout -RedirectStandardError (Join-Path $run.Dir 'stderr.txt')
    $code = $proc.ExitCode
}
finally { Clear-LoomRunEnv }

$out = if (Test-Path $stdout) { Get-Content $stdout } else { @() }
$out | Where-Object { $_ -match '^(Unit tests:|!!! |Rendering with )' } | ForEach-Object { Write-Host $_ }

# No summary means nothing ran: crash or bad filter.
$summary = $out | Where-Object { $_ -match '^Unit tests:' } | Select-Object -Last 1
if (-not $summary -and $code -eq 0) { $code = 2 }

Write-Host "    run folder: $($run.Dir)" -ForegroundColor DarkGray
if ($code -eq 0) {
    Write-Host "`n=== Tests passed ===" -ForegroundColor Green
    Remove-Item $run.Exe -Force -ErrorAction SilentlyContinue
} elseif (-not $summary) {
    Write-Host "`n=== Tests FAILED: no summary line, nothing ran (exit $($proc.ExitCode)) ===" -ForegroundColor Red
} else {
    Write-Host "`n=== Tests FAILED (exit $code) ===" -ForegroundColor Red
}

exit $code
