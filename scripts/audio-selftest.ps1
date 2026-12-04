<#
.SYNOPSIS
    Verifies LoomAudioEngine + AudioDeviceManager actually open a real device.

.DESCRIPTION
    Runs `Loom.exe --audio-selftest`, which builds a standalone
    Sine -> Gain -> Output graph, opens the system's default audio device,
    runs it for ~2 seconds, and reports AUDIO_SELFTEST PASS/FAIL to both
    stdout and loom.log.

    This is the live-device counterpart to the offline deterministic render
    test (Source/Nodes/NodeProcessorTests.cpp, run via scripts/test.ps1),
    which proves the DSP is numerically correct but never touches
    AudioDeviceManager. Between the two: DSP correctness is verified
    offline (§2.3's actual CI-safe gate), and real device I/O is verified
    here — neither one requires a human to listen for the app to be
    considered working.

.PARAMETER Config
    Debug or Release. Default Release.

.PARAMETER SkipBuild
    Run the existing binary without rebuilding.

.EXAMPLE
    .\scripts\audio-selftest.ps1
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')] [string] $Config = 'Release',
    [ValidateSet('ninja', 'vs')]      [string] $Generator = 'ninja',
    [switch] $SkipBuild
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'lib\LoomRun.ps1')

# Runs a snapshot copy with its own log, so other agents' builds and runs
# don't collide with this one (scripts/lib/LoomRun.ps1).
$run = Invoke-LoomBuildAndSnapshot -Config $Config -Generator $Generator -SkipBuild:$SkipBuild -Tag 'audio'
$logPath = $run.Log

Write-Host "`n=== Running audio self-test ===" -ForegroundColor Cyan
Write-Host "    $($run.Exe)`n" -ForegroundColor DarkGray

# Loom.exe is a GUI-subsystem binary (juce_add_gui_app links /SUBSYSTEM:WINDOWS),
# so PowerShell won't wait on it or capture its exit code without this.
Set-LoomRunEnv $run
try {
    $proc = Start-Process -FilePath $run.Exe -ArgumentList '--audio-selftest' -NoNewWindow -Wait -PassThru `
                          -RedirectStandardOutput (Join-Path $run.Dir 'stdout.txt') `
                          -RedirectStandardError (Join-Path $run.Dir 'stderr.txt')
    $code = $proc.ExitCode
}
finally { Clear-LoomRunEnv }

Write-Host "`n--- loom.log ---" -ForegroundColor Cyan
if (Test-Path $logPath) { Get-Content $logPath } else { Write-Host '(no log written)' }
$stdout = Join-Path $run.Dir 'stdout.txt'
if ((Test-Path $stdout) -and (Get-Item $stdout).Length -gt 0) {
    Write-Host "`n--- stdout ---" -ForegroundColor Cyan
    Get-Content $stdout
}

if ($code -eq 0) {
    Write-Host "`n=== Audio self-test PASSED ===" -ForegroundColor Green
    Remove-Item $run.Exe -Force -ErrorAction SilentlyContinue
} else {
    Write-Host "`n=== Audio self-test FAILED (exit $code) ===" -ForegroundColor Red
}

exit $code
