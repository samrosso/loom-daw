<#
.SYNOPSIS
    Shared helpers that let several agents build, test and launch Loom at once.

.DESCRIPTION
    Dot-source it: . (Join-Path $PSScriptRoot 'lib\LoomRun.ps1')

    Several Claude sessions often share this working tree. Without these
    helpers they collide in four ways:

      1. Two ninja runs in the same build\ directory corrupt each other.
      2. A test run holds build\...\Loom.exe open, so the next link fails
         with LNK1104.
      3. --run-tests launched while any Loom GUI is open forwarded its
         command line to that GUI and exited 0: a false "Tests passed".
      4. Every run appended to the one %APPDATA%\Loom\loom.log.

    The fixes:

      - Enter-LoomLock / Exit-LoomLock: a named, cross-process mutex. A
        second build waits for the first instead of colliding. The mutex is
        released by Windows if the holder dies, so a killed agent never
        leaves it stuck.
      - New-LoomSnapshot: copies Loom.exe into its own %TEMP%\LoomRuns\<id>
        folder, taken while the build lock is held so it is never a
        half-linked binary. Tests and launches run the copy, so linking is
        never blocked and runs proceed in parallel.
      - Set-LoomRunEnv: a per-run log file (LOOM_LOG_FILE), a per-run
        WebView2 profile (LOOM_WEBVIEW2_DATA_DIR) and
        LOOM_ALLOW_SECOND_INSTANCE, read by Main.cpp, DebugLogging.cpp and
        MainComponent.cpp. LOOM_NO_QUIT_PROMPT skips the unsaved-changes
        prompt, so a script's CloseMainWindow() actually closes Loom.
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

# Acquires the named lock, waiting as long as it takes up to TimeoutMinutes.
# Re-entrant within one script: test.ps1 holds Build while calling build.ps1.
# Returns the mutex; pass it to Exit-LoomLock in a finally block.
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

# Copies Loom.exe into a fresh run folder and returns that folder's info:
# @{ Dir; Exe; Log }. Call it while holding the Build lock.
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

# Deletes run folders older than two days. A folder whose exe is still
# running fails to delete and is simply skipped.
function Remove-OldLoomRuns {
    if (-not (Test-Path $script:LoomRunsRoot)) { return }
    $cutoff = (Get-Date).AddDays(-2)
    Get-ChildItem -Path $script:LoomRunsRoot -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.LastWriteTime -lt $cutoff } |
        ForEach-Object { try { Remove-Item $_.FullName -Recurse -Force -ErrorAction Stop } catch {} }
}

# Sets the env vars a snapshot run reads. Child processes inherit them,
# including the plugin sandbox and scanner workers.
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

# Builds (unless SkipBuild) and snapshots under one hold of the Build lock,
# so the snapshot is exactly the binary this script built.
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
