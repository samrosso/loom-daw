<#
.SYNOPSIS
    Builds Loom: Vite frontend, then CMake/MSVC backend.

.DESCRIPTION
    Resolves node, npm and MSVC by absolute path.
    None are on PATH on this machine.

.PARAMETER Config
    Debug or Release. Default Release.

.PARAMETER Generator
    ninja by default, or vs. vs is slower.
    Use it if the vcvars import fails.

.PARAMETER SkipFrontend
    Skip Vite. Otherwise it runs only when ui/ changed.

.PARAMETER Clean
    Delete the build directory and ui/dist first.

.PARAMETER Only
    Compile just these .cpp files, repo-relative.
    No frontend, no link. Needs ninja.

.PARAMETER Reconfigure
    Force CMake configure. CMakeLists.txt edits don't need it.

.PARAMETER Ship
    Distribution build, LOOM_SHIP=ON: embedded UI only.
    package.ps1 passes it. Flipping it recompiles and relinks.

.EXAMPLE
    .\scripts\build.ps1
    .\scripts\build.ps1 -Config Debug -Clean
    .\scripts\build.ps1 -Only Source/Graph/GraphModel.cpp,Source/App/ProjectController.cpp
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')] [string] $Config = 'Release',
    [ValidateSet('ninja', 'vs')]      [string] $Generator = 'ninja',
    [switch] $SkipFrontend,
    [switch] $Clean,
    [string[]] $Only = @(),
    [switch] $Reconfigure,
    [switch] $Ship
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$uiDir    = Join-Path $repoRoot 'ui'

function Write-Step($msg) { Write-Host "`n=== $msg ===" -ForegroundColor Cyan }
function Write-Info($msg) { Write-Host "    $msg" -ForegroundColor DarkGray }

# Fails on exit code, not stderr.
# PowerShell 5.1 turns native stderr into terminating errors.
# npm and cmake warn on stderr despite exiting 0.
function Invoke-Native {
    param(
        [Parameter(Mandatory)] [string]   $Exe,
        [string[]] $Arguments = @(),
        [string]   $What = 'command'
    )

    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $Exe @Arguments
        if ($LASTEXITCODE -ne 0) { throw "$What failed (exit $LASTEXITCODE)" }
    }
    finally { $ErrorActionPreference = $previous }
}

# --- Locate node/npm -------------------------------------------------------
# Prefer PATH, else the standard install.
function Resolve-Tool($name, [string[]] $candidates) {
    $onPath = Get-Command $name -ErrorAction SilentlyContinue
    if ($onPath) { return $onPath.Source }
    foreach ($c in $candidates) { if (Test-Path $c) { return $c } }
    throw "Could not find '$name'. Looked on PATH and at: $($candidates -join ', ')"
}

$npmExe = Resolve-Tool 'npm' @(
    'C:\Program Files\nodejs\npm.cmd',
    "$env:LOCALAPPDATA\Programs\nodejs\npm.cmd"
)
$nodeExe = Resolve-Tool 'node' @(
    'C:\Program Files\nodejs\node.exe',
    "$env:LOCALAPPDATA\Programs\nodejs\node.exe"
)

# Vite spawns `node`, so its directory must be on PATH.
$nodeDir = Split-Path -Parent $nodeExe
if ($env:PATH -notlike "*$nodeDir*") { $env:PATH = "$nodeDir;$env:PATH" }

Write-Info "node $(& $nodeExe --version)  ($nodeExe)"

# --- Locate the MSVC toolchain --------------------------------------------
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { throw "vswhere.exe not found at $vswhere. Is Visual Studio (or Build Tools) installed?" }

$vsRoot = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsRoot) { throw 'No Visual Studio installation with the C++ x64 toolset was found.' }
Write-Info "MSVC   $vsRoot"

# --- Build lock ------------------------------------------------------------
# Waits for other agents' builds in this shared directory.
. (Join-Path $PSScriptRoot 'lib\LoomRun.ps1')
$buildLock = Enter-LoomLock -Name Build
try {

# --- Clean -----------------------------------------------------------------
$buildDir = if ($Generator -eq 'ninja') { Join-Path $repoRoot 'build' } else { Join-Path $repoRoot 'build-vs' }

if ($Clean) {
    Write-Step 'Cleaning'
    foreach ($d in @($buildDir, (Join-Path $uiDir 'dist'))) {
        if (Test-Path $d) { Remove-Item $d -Recurse -Force; Write-Info "removed $d" }
    }
}

# --- -Only: object targets ---------------------------------------------------
# Ninja object: CMakeFiles/Loom.dir/<Config>/<source path>.obj.
$onlyTargets = @()
if ($Only.Count -gt 0) {
    if ($Generator -ne 'ninja') { throw '-Only needs the ninja generator.' }
    foreach ($item in ($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_.Trim() })) {
        $full = if ([System.IO.Path]::IsPathRooted($item)) { $item } else { Join-Path $repoRoot $item }
        if (-not (Test-Path $full -PathType Leaf)) { throw "-Only: no such file: $item" }
        $rel = (Resolve-Path $full).Path.Substring($repoRoot.Length).TrimStart('\', '/') -replace '\\', '/'
        if ($rel -notmatch '\.cpp$') { throw "-Only takes .cpp files. For a header, pass a .cpp that includes it: $item" }
        $onlyTargets += "CMakeFiles/Loom.dir/$Config/$rel.obj"
    }
    $SkipFrontend = $true
}

# --- Frontend --------------------------------------------------------------
# Vite reruns only when ui/ is newer than output.
$distIndex = Join-Path $uiDir 'dist\index.html'
if (-not $SkipFrontend -and -not $Clean -and (Test-Path $distIndex)) {
    $inputs = @(Get-ChildItem -Path $uiDir -File -ErrorAction SilentlyContinue)
    foreach ($sub in 'src', 'public') {
        $p = Join-Path $uiDir $sub
        if (Test-Path $p) { $inputs += Get-ChildItem -Path $p -File -Recurse -ErrorAction SilentlyContinue }
    }
    $newest = ($inputs | Measure-Object -Property LastWriteTimeUtc -Maximum).Maximum
    if ($newest -and $newest -le (Get-Item $distIndex).LastWriteTimeUtc) {
        Write-Info 'ui/dist is current, skipping Vite'
        $SkipFrontend = $true
    }
}

if (-not $SkipFrontend) {
    Write-Step 'Building frontend (Vite)'

    Push-Location $uiDir
    try {
        # `npm ci` needs a lockfile. Fresh clones lack one.
        $lockFile   = Join-Path $uiDir 'package-lock.json'
        $nodeModules = Join-Path $uiDir 'node_modules'

        if (-not (Test-Path $nodeModules)) {
            if (Test-Path $lockFile) {
                Write-Info 'node_modules missing -> npm ci'
                Invoke-Native $npmExe @('ci', '--no-fund', '--no-audit') 'npm ci'
            } else {
                Write-Info 'no lockfile -> npm install'
                Invoke-Native $npmExe @('install', '--no-fund', '--no-audit') 'npm install'
            }
        }

        Invoke-Native $npmExe @('run', 'build') 'vite build'
    }
    finally { Pop-Location }
}

# --- Backend ---------------------------------------------------------------
Write-Step "Building backend ($Config, $Generator)"

if ($Generator -eq 'ninja') {
    # vcvars64.bat only exports into cmd. Re-import its environment.
    $vcvars = Join-Path $vsRoot 'VC\Auxiliary\Build\vcvars64.bat'
    if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }

    Write-Info 'importing MSVC environment (vcvars64)'
    $envDump = & "$env:ComSpec" /c "`"$vcvars`" >nul 2>&1 && set"
    if ($LASTEXITCODE -ne 0) { throw "vcvars64.bat failed ($LASTEXITCODE)" }

    foreach ($line in $envDump) {
        if ($line -match '^([^=]+)=(.*)$') {
            Set-Item -Path "Env:$($Matches[1])" -Value $Matches[2] -ErrorAction SilentlyContinue
        }
    }
    # vcvars prepends its own node-less PATH; re-assert ours.
    if ($env:PATH -notlike "*$nodeDir*") { $env:PATH = "$nodeDir;$env:PATH" }

    # Prefer this Visual Studio's Ninja. No machine-specific paths.
    $vsNinja = Join-Path $vsRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
    $ninjaArgs = if (Test-Path $vsNinja) { @("-DCMAKE_MAKE_PROGRAM=$($vsNinja -replace '\\', '/')") } else { @() }

    $configurePreset = 'windows-x64'
    $buildPreset     = $Config.ToLower()
} else {
    $configurePreset = 'windows-x64-vs'
    $buildPreset     = "vs-$($Config.ToLower())"
}

Push-Location $repoRoot
try {
    # Configure only when needed. Ninja reruns CMake itself.
    $configured = (Test-Path (Join-Path $buildDir 'CMakeCache.txt')) -and
                  (($Generator -ne 'ninja') -or (Test-Path (Join-Path $buildDir 'build.ninja')))

    # Header dependency self-check.
    # French cl prints /showIncludes with a UTF-8 non-breaking space.
    # CMake once cached a cp850 byte for that prefix.
    # Ninja then recorded no header deps, leaving stale objects.
    # VSLANG=1033 does not help: no English resources installed.
    # On zero deps: re-detect compiler, reconfigure and clean.
    $ninjaExe = $null
    if ($Generator -eq 'ninja' -and $configured) {
        $cacheLine = Select-String -Path (Join-Path $buildDir 'CMakeCache.txt') -Pattern '^CMAKE_MAKE_PROGRAM:\w+=(.+)$' |
                     Select-Object -First 1
        if ($cacheLine) { $ninjaExe = $cacheLine.Matches[0].Groups[1].Value }
    }
    function Test-ZeroDeps {
        if (-not $ninjaExe -or -not (Test-Path $ninjaExe)) { return $false }
        $ninjaFile = Join-Path $buildDir "build-$Config.ninja"
        if (-not (Test-Path $ninjaFile)) { return $false }
        Push-Location $buildDir
        try {
            $previous = $ErrorActionPreference
            $ErrorActionPreference = 'Continue'
            # Collect fully first: stopping the pipe sets exit code -1.
            # Source/ only: some JUCE objects include nothing.
            $dump = & $ninjaExe -f "build-$Config.ninja" -t deps 2>$null
            $zero = $dump | Where-Object { $_ -match '^CMakeFiles/Loom\.dir/[^/]+/Source/.*\.obj: #deps 0, .*\(VALID\)' } |
                    Select-Object -First 1
            $ErrorActionPreference = $previous
            return [bool]$zero
        }
        finally { Pop-Location }
    }
    $depsMigration = Test-ZeroDeps
    if ($depsMigration) {
        Write-Host '    objects with zero recorded header deps: re-detecting the compiler and rebuilding this config once' -ForegroundColor Yellow
        Get-ChildItem (Join-Path $buildDir 'CMakeFiles') -Directory |
            Where-Object { $_.Name -match '^\d+\.\d+' } | Remove-Item -Recurse -Force
    }

    # LOOM_SHIP is cached: reconfigure when it disagrees with -Ship.
    $wantShip = if ($Ship) { 'ON' } else { 'OFF' }
    $haveShip = 'OFF'
    if ($configured) {
        $shipLine = Select-String -Path (Join-Path $buildDir 'CMakeCache.txt') -Pattern '^LOOM_SHIP:\w+=(.+)$' |
                    Select-Object -First 1
        if ($shipLine) { $haveShip = $shipLine.Matches[0].Groups[1].Value.ToUpper() }
    }
    $shipChanged = $haveShip -ne $wantShip
    if ($shipChanged -and $configured) { Write-Info "LOOM_SHIP $haveShip -> $wantShip" }

    if ($Clean -or $Reconfigure -or $depsMigration -or $shipChanged -or -not $configured) {
        Invoke-Native 'cmake' (@('--preset', $configurePreset, "-DLOOM_SHIP=$wantShip") + $ninjaArgs) 'cmake configure'
        if ($depsMigration) {
            Push-Location $buildDir
            try { Invoke-Native $ninjaExe @('-f', "build-$Config.ninja", '-t', 'clean') 'ninja clean' }
            finally { Pop-Location }
        }
    } else {
        Write-Info 'already configured, skipping cmake configure (-Reconfigure forces it)'
    }

    # A killed ninja can leave .ninja_deps damaged.
    # Every build then recompiles about 250 objects.
    # recompact heals it and is cheap on healthy logs.
    if ($Generator -eq 'ninja' -and (Test-Path (Join-Path $buildDir '.ninja_deps'))) {
        $cacheLine = Select-String -Path (Join-Path $buildDir 'CMakeCache.txt') -Pattern '^CMAKE_MAKE_PROGRAM:\w+=(.+)$' |
                     Select-Object -First 1
        $ninjaExe = if ($cacheLine) { $cacheLine.Matches[0].Groups[1].Value } else { $null }
        if ($ninjaExe -and (Test-Path $ninjaExe)) {
            Push-Location $buildDir
            try {
                $previous = $ErrorActionPreference
                $ErrorActionPreference = 'Continue'
                $recompact = & $ninjaExe -f "build-$Config.ninja" -t recompact 2>&1 | Out-String
                $ErrorActionPreference = $previous
                if ($recompact -match 'premature end of file') {
                    Write-Host '    repaired a torn .ninja_deps (objects it hid get rebuilt once)' -ForegroundColor Yellow
                }
            }
            finally { Pop-Location }
        }
    }

    if ($onlyTargets.Count -gt 0) {
        Write-Info "compiling only: $($Only -join ', ')"
        Invoke-Native 'cmake' (@('--build', '--preset', $buildPreset, '--target') + $onlyTargets) 'cmake build'
    } else {
        Invoke-Native 'cmake' @('--build', '--preset', $buildPreset) 'cmake build'
    }
    if ($depsMigration -and (Test-ZeroDeps)) {
        Write-Host '    WARNING: objects still record zero header deps after the rebuild; header edits will not trigger recompiles' -ForegroundColor Red
    }
}
finally { Pop-Location }

if ($onlyTargets.Count -gt 0) {
    Write-Step 'Compile succeeded (no link)'
    return
}

# --- Report ----------------------------------------------------------------
$exe = Get-ChildItem -Path $buildDir -Filter 'Loom.exe' -Recurse -ErrorAction SilentlyContinue |
       Where-Object { $_.FullName -like "*$Config*" } | Select-Object -First 1
if (-not $exe) {
    $exe = Get-ChildItem -Path $buildDir -Filter 'Loom.exe' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
}

Write-Step 'Build succeeded'
if ($exe) { Write-Host "    $($exe.FullName)" -ForegroundColor Green }

}
finally { Exit-LoomLock $buildLock }
