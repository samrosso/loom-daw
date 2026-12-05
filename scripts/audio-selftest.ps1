<#
.SYNOPSIS
    Verifies a real audio device opens and runs.

.DESCRIPTION
    Plays Sine -> Gain -> Output for about 2 seconds.
    Reports AUDIO_SELFTEST PASS/FAIL to stdout and loom.log.
    DSP correctness is covered offline by test.ps1.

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

# Runs a snapshot copy with its own log.
# Other agents' runs don't collide.
$run = Invoke-LoomBuildAndSnapshot -Config $Config -Generator $Generator -SkipBuild:$SkipBuild -Tag 'audio'
$logPath = $run.Log

Write-Host "`n=== Running audio self-test ===" -ForegroundColor Cyan
Write-Host "    $($run.Exe)`n" -ForegroundColor DarkGray

# GUI-subsystem exe: PowerShell won't wait without this.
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
