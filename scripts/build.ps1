<#
.SYNOPSIS
    Builds Loom end to end: frontend (Vite) then backend (CMake/MSVC).

.DESCRIPTION
    Self-contained. Resolves node/npm and the MSVC toolchain by absolute path
    rather than relying on PATH, because on this machine neither node, npm, nor
    ninja is on PATH in any scope (process, User, or Machine).

.PARAMETER Config
    Debug or Release. Default Release.

.PARAMETER Generator
    ninja (default) or vs. The vs path needs no MSVC environment import but is
    slower; use it if the vcvars import fails.

.PARAMETER SkipFrontend
    Skip the Vite build. Without it, the Vite build still runs only when a
    file under ui/ is newer than ui/dist/index.html.

.PARAMETER Clean
    Delete the build directory (and ui/dist) first.

.PARAMETER Only
    Compile just these .cpp files (paths relative to the repo root), with
    no frontend build and no link. The quick "does my edit compile" check:
    one object takes 10 to 30 s, a full incremental build several minutes
    once a widely included header changed. Needs the ninja generator.

.PARAMETER Reconfigure
    Run the CMake configure step even though build\ is already configured.
    Not needed after editing CMakeLists.txt: ninja reruns CMake by itself
    when a CMake input changes.

.PARAMETER Ship
    Build for distribution (CMake LOOM_SHIP=ON): the exe serves only its
    embedded UI and holds no path from this machine. scripts/package.ps1
    passes it. The setting is cached, so every run sets it to match this
    switch; flipping it recompiles about ten files and relinks.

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

# Runs a native executable and fails on its exit code rather than its stderr.
#
# Windows PowerShell 5.1 wraps every stderr line from a native command in an
# ErrorRecord, so with $ErrorActionPreference = 'Stop' a tool that merely warns
# (npm and cmake both do) aborts the script despite exiting 0. Scope the
# preference down for the call and judge success by $LASTEXITCODE, which is
# what actually indicates failure.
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
# Prefer PATH if it happens to be set up; fall back to the standard install.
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

# Vite spawns `node` as a child, so the directory must be on PATH for the
# duration of this script even though we invoke npm by absolute path.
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
# Other agents share this build directory. Wait for theirs to finish instead
# of running two ninja/vite builds into the same outputs (scripts/lib/LoomRun.ps1).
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
# Ninja names each object after its source path, under the target's
# per-config folder: Source/App/X.cpp -> CMakeFiles/Loom.dir/Release/Source/App/X.cpp.obj.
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
# Vite only reruns when something under ui/ is newer than the last output.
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
        # `npm ci` needs a lockfile; on a fresh clone there isn't one yet.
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
    # Ninja needs the MSVC environment. vcvars64.bat only exports into a cmd
    # session, so run it and re-import the resulting environment here.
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

    # Use the Ninja that ships with this Visual Studio install, so the preset
    # holds no machine-specific path. Fall back to a ninja on PATH.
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
    # Configure only when build\ has never been configured, or on request.
    # Ninja itself reruns CMake whenever CMakeLists.txt or another CMake
    # input changes, so the unconditional configure only cost time.
    $configured = (Test-Path (Join-Path $buildDir 'CMakeCache.txt')) -and
                  (($Generator -ne 'ninja') -or (Test-Path (Join-Path $buildDir 'build.ninja')))

    # Header dependency tracking self-check. This machine's Build Tools are
    # French: cl /showIncludes prints "Remarque : inclusion du fichier :" with
    # a UTF-8 non-breaking space (C2 A0). The tree's first configure cached
    # that prefix with a lone cp850 byte (FF) instead, so ninja's
    # msvc_deps_prefix never matched and it recorded zero header deps for
    # every object (found 2026-12-01): a header edit left stale objects
    # behind. VSLANG=1033 does not help, no English cl resources are
    # installed. If any Loom object holds zero recorded deps, drop CMake's
    # cached compiler detection so it re-reads the prefix, reconfigure, and
    # clean this config so every object is rebuilt and its deps recorded.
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
            # Collect the whole dump before filtering: stopping the pipe early
            # leaves $LASTEXITCODE at -1, which callers read as a failed build.
            # Only Source/ objects: JUCE's juce_core_CompilationTime.cpp
            # legitimately includes nothing.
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

    # LOOM_SHIP is cached: reconfigure whenever the cache disagrees with -Ship,
    # so a dev build after scripts/package.ps1 gets the overrides back.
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

    # A ninja killed mid-write (an agent's tool timeout, most likely) can
    # leave .ninja_deps damaged. Seen on 2026-11-30: ninja 1.13 printed
    # "premature end of file; recovering" on every build, yet the damage
    # stayed, so every record appended after it was unreadable. Each object
    # recorded since then looked out of date, and every build recompiled
    # ~250 objects, JUCE modules included, whatever had changed.
    # -t recompact rewrites the log from its readable records, which healed
    # it; on a healthy log it costs well under a second.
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
