<#
.SYNOPSIS
    Lets several agents build, test and launch concurrently.

.DESCRIPTION
    Dot-source it: . (Join-Path $PSScriptRoot 'lib\LoomRun.ps1')

    Prevents shared-tree collisions:
      - A named mutex serializes builds.
      - Runs use exe snapshots, so linking never blocks.
      - Each run gets its own log and WebView2 profile.
      - A second instance is allowed, without quit prompts.
#>

$script:LoomScriptsDir = Split-Path -Parent $PSScriptRoot
$script:LoomRepoRoot   = Split-Path -Parent $script:LoomScriptsDir
$script:LoomRunsRoot   = Join-Path $env:TEMP 'LoomRuns'
$script:LoomLockInfo = Join-Path $env:TEMP 'LoomLocks'

function Get-LoomBuildDir {
    param([string] $Generator = 'ninja')
    if ($Generator -eq 'ninja') { Join-Path $script:LoomRepoRoot 'build' } else { Join-Path $script:LoomRepoRoot 'build-vs' }
}

function Find-LoomExe {
    param([string] $Config = 'Release', [string] $Generator = 'ninja')
    $buildDir = Get-LoomBuildDir -Generator $Generator
    $exe = Get-ChildItem -Path $buildDir -Filter 'Loom.exe' -Recurse -ErrorAction SilentlyContinue |
           Where-Object { $_.FullName -like "*\$Config\*" } | Select-Object -First 1
    if (-not $exe) { throw "Loom.exe ($Config) not found under $buildDir. Build first." }
    $exe
}

# Blocks up to TimeoutMinutes. Re-entrant within one script.
# Pass the mutex to Exit-LoomLock in a finally block.
function Enter-LoomLock {
    param(
        [Parameter(Mandatory)] [ValidateSet('Build')] [string] $Name,
        [int] $TimeoutMinutes = 60
    )

    $mutex = New-Object System.Threading.Mutex($false, "Global\Loom$Name")
    $infoFile = Join-Path $script:LoomLockInfo "$Name.txt"
    $deadline = (Get-Date).AddMinutes($TimeoutMinutes)
    $acquired = $false
    $announced = $false

    while (-not $acquired) {
        try { $acquired = $mutex.WaitOne(15000) }
        catch [System.Threading.AbandonedMutexException] { $acquired = $true }

        if ($acquired) { break }
        if ((Get-Date) -gt $deadline) {
            $mutex.Dispose()
            throw "Timed out after $TimeoutMinutes min waiting for the Loom $Name lock."
        }
        if (-not $announced) {
            $holder = if (Test-Path $infoFile) { Get-Content $infoFile -Raw } else { 'unknown holder' }
            Write-Host "    waiting for Loom $Name lock, held by: $($holder.Trim())" -ForegroundColor Yellow
            $announced = $true
        }
    }

    New-Item -ItemType Directory -Force -Path $script:LoomLockInfo | Out-Null
    $caller = (Get-PSCallStack | Select-Object -Skip 1 -First 1).ScriptName
    Set-Content -Path $infoFile -Value "pid $PID, $(Split-Path -Leaf $caller), since $(Get-Date -Format 'HH:mm:ss')" -ErrorAction SilentlyContinue
    $mutex
}

function Exit-LoomLock {
    param([System.Threading.Mutex] $Mutex)
    if (-not $Mutex) { return }
    try { $Mutex.ReleaseMutex() } catch {}
    $Mutex.Dispose()
}

# Returns @{ Dir; Exe; Log }. Hold the Build lock.
function New-LoomSnapshot {
    param([Parameter(Mandatory)] [System.IO.FileInfo] $Exe, [string] $Tag = 'run')

    Remove-OldLoomRuns
    $id  = "{0}-{1}-{2}" -f $Tag, (Get-Date -Format 'yyyyMMdd-HHmmss'), $PID
    $dir = Join-Path $script:LoomRunsRoot $id
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $copy = Join-Path $dir 'Loom.exe'
    Copy-Item -Path $Exe.FullName -Destination $copy
    [pscustomobject]@{ Dir = $dir; Exe = $copy; Log = (Join-Path $dir 'loom.log') }
}

# Deletes runs over two days old. Running ones are skipped.
function Remove-OldLoomRuns {
    if (-not (Test-Path $script:LoomRunsRoot)) { return }
    $cutoff = (Get-Date).AddDays(-2)
    Get-ChildItem -Path $script:LoomRunsRoot -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.LastWriteTime -lt $cutoff } |
        ForEach-Object { try { Remove-Item $_.FullName -Recurse -Force -ErrorAction Stop } catch {} }
}

# Child processes inherit these, including plugin workers.
function Set-LoomRunEnv {
    param([Parameter(Mandatory)] $Run)
    $env:LOOM_LOG_FILE              = $Run.Log
    $env:LOOM_WEBVIEW2_DATA_DIR     = Join-Path $Run.Dir 'WebView2'
    $env:LOOM_ALLOW_SECOND_INSTANCE = '1'
    $env:LOOM_NO_QUIT_PROMPT        = '1'
}

function Clear-LoomRunEnv {
    foreach ($v in 'LOOM_LOG_FILE', 'LOOM_WEBVIEW2_DATA_DIR', 'LOOM_ALLOW_SECOND_INSTANCE', 'LOOM_NO_QUIT_PROMPT') {
        Remove-Item "Env:\$v" -ErrorAction SilentlyContinue
    }
}

# One lock hold, so the snapshot matches this build.
function Invoke-LoomBuildAndSnapshot {
    param(
        [string] $Config = 'Release',
        [string] $Generator = 'ninja',
        [switch] $SkipBuild,
        [string] $Tag = 'run'
    )
    $lock = Enter-LoomLock -Name Build
    try {
        if (-not $SkipBuild) {
            & (Join-Path $script:LoomScriptsDir 'build.ps1') -Config $Config -Generator $Generator
            if ($LASTEXITCODE -ne 0 -and $null -ne $LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
        }
        New-LoomSnapshot -Exe (Find-LoomExe -Config $Config -Generator $Generator) -Tag $Tag
    }
    finally { Exit-LoomLock $lock }
}
