<#
.SYNOPSIS
    Builds Loom, then runs its juce::UnitTest suite headlessly.

.DESCRIPTION
    Runs `Loom.exe --run-tests`, which drives juce::UnitTestRunner and exits
    non-zero if any test fails. Runs a snapshot copy of Loom.exe in
    %TEMP%\LoomRuns\test-<id>, so other agents can build and test meanwhile.
    Prints the "Unit tests:" summary and every "!!!" failure line itself.
    The run folder keeps stdout.txt and this run's own loom.log.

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
    # Render every test graph through this many threads ("auto" or N), forced parallel.
    [string] $RenderThreads = ''
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'lib\LoomRun.ps1')

# Build and snapshot Loom.exe under one hold of the build lock, then run the
# copy. Other agents can relink build\ while this suite runs, and a Loom GUI
# left open no longer swallows the launch (scripts/lib/LoomRun.ps1).
$run = Invoke-LoomBuildAndSnapshot -Config $Config -Generator $Generator -SkipBuild:$SkipBuild -Tag 'test'

Write-Host "`n=== Running unit tests ===" -ForegroundColor Cyan
Write-Host "    $($run.Exe)`n" -ForegroundColor DarkGray

# Loom.exe is a GUI-subsystem binary (juce_add_gui_app links /SUBSYSTEM:WINDOWS),
# so PowerShell does not wait on it and $LASTEXITCODE is never populated.
# Start-Process -Wait -PassThru waits and hands back the real exit code.
# stdout goes to the run folder: it carries the summary and every failure.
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

# No summary line means nothing ran (crash, or a filter matching no suite).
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
