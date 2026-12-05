<#
.SYNOPSIS
    Builds Release Loom.exe and the Inno Setup installer.

.DESCRIPTION
    Builds with -Ship, then checks no source paths remain.
    Rejects MSVC runtime DLL imports, to need no redistributable.
    Writes third-party notices, installer, portable zip and checksums.
    Output goes to build\installer.
    The next build.ps1 without -Ship relinks a dev exe.
    Needs Inno Setup 6.3 or later:
        winget install --id JRSoftware.InnoSetup -e
    release.yml signs between steps using -ExePath and -ChecksumsOnly.

.EXAMPLE
    .\scripts\package.ps1
    .\scripts\package.ps1 -SkipBuild
    .\scripts\package.ps1 -ExePath signed\Loom.exe
    .\scripts\package.ps1 -ChecksumsOnly
#>
[CmdletBinding()]
param(
    [switch] $SkipBuild,
    # Package this exe, e.g. a signed copy.
    # Implies -SkipBuild. The ship check still runs.
    [string] $ExePath,
    # Only rewrite SHA256SUMS.txt for the assets already in build\installer.
    [switch] $ChecksumsOnly
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot

function Write-Step($msg) { Write-Host "`n=== $msg ===" -ForegroundColor Cyan }
function Write-Info($msg) { Write-Host "    $msg" -ForegroundColor DarkGray }

# --- Version ---------------------------------------------------------------
$cmakeLists = Get-Content (Join-Path $repoRoot 'CMakeLists.txt') -Raw
if ($cmakeLists -notmatch 'project\s*\(\s*Loom\s+VERSION\s+([0-9.]+)') { throw 'Could not read the version from CMakeLists.txt' }
$version = $Matches[1]

$outDir   = Join-Path $repoRoot 'build\installer'
$setup    = Join-Path $outDir "Loom-$version-Setup.exe"
$portable = Join-Path $outDir "Loom-$version-portable.zip"

function Write-Checksums {
    $sums = foreach ($f in @($setup, $portable)) {
        if (-not (Test-Path $f)) { throw "Release asset not found: $f" }
        $hash = (Get-FileHash $f -Algorithm SHA256).Hash.ToLower()
        "$hash  $(Split-Path -Leaf $f)"
    }
    # LF and no BOM, for `sha256sum -c`.
    [System.IO.File]::WriteAllText((Join-Path $outDir 'SHA256SUMS.txt'), (($sums -join "`n") + "`n"))
}

if ($ChecksumsOnly) {
    Write-Checksums
    Write-Info "checksums rewritten for $version"
    exit 0
}

# --- Build -----------------------------------------------------------------
if ($ExePath) {
    $exe = (Resolve-Path $ExePath).Path
}
else {
    if (-not $SkipBuild) {
        & (Join-Path $PSScriptRoot 'build.ps1') -Config Release -Ship
        if ($LASTEXITCODE -ne 0) { throw "build.ps1 failed (exit $LASTEXITCODE)" }
    }
    $exe = Join-Path $repoRoot 'build\Loom_artefacts\Release\Loom.exe'
    if (-not (Test-Path $exe)) { throw "Release Loom.exe not found at $exe. Run without -SkipBuild." }
}

# --- Ship check ------------------------------------------------------------
# Dev builds embed source tree and fixture paths.
# That would leak folders and allow UI overrides.
Write-Step 'Checking Loom.exe is a ship build'
$treePath = ($repoRoot -replace '\\', '/')
$exeText  = [System.Text.Encoding]::GetEncoding(28591).GetString([System.IO.File]::ReadAllBytes($exe))
if ($exeText.IndexOf($treePath, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
    throw "Loom.exe contains the source tree path $treePath. Build it with build.ps1 -Ship, or run without -SkipBuild."
}
Write-Info 'no source tree path inside'

Write-Info "version $version"

# --- Dependency check ------------------------------------------------------
Write-Step 'Checking Loom.exe dependencies'

$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$vsRoot  = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$dumpbin = Get-ChildItem (Join-Path $vsRoot 'VC\Tools\MSVC') -Recurse -Filter dumpbin.exe |
           Where-Object { $_.FullName -match 'Hostx64\\x64' } | Select-Object -First 1
if (-not $dumpbin) { throw 'dumpbin.exe not found in the MSVC toolset.' }

$imports = & $dumpbin.FullName /nologo /dependents $exe | ForEach-Object { $_.Trim() } | Where-Object { $_ -match '\.dll$' }

# Imports must ship with Windows 10+.
$forbidden = $imports | Where-Object { $_ -match '^(msvcp|vcruntime|concrt|ucrtbased|WebView2Loader)' }
if ($forbidden) {
    throw "Loom.exe imports DLLs a clean PC lacks: $($forbidden -join ', '). Check CMAKE_MSVC_RUNTIME_LIBRARY in CMakeLists.txt."
}
Write-Info "$($imports.Count) imports, all part of Windows"

# --- Third-party notices ---------------------------------------------------
Write-Step 'Writing third-party notices'

$nodeExe = @(
    (Get-Command node.exe -ErrorAction SilentlyContinue).Source,
    'C:\Program Files\nodejs\node.exe',
    "$env:LOCALAPPDATA\Programs\nodejs\node.exe"
) | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $nodeExe) { throw 'node.exe not found.' }

$notices = Join-Path $repoRoot 'build\THIRD_PARTY_NOTICES.txt'
& $nodeExe (Join-Path $PSScriptRoot 'third-party-notices.mjs') $notices
if ($LASTEXITCODE -ne 0) { throw "third-party-notices.mjs failed (exit $LASTEXITCODE)" }

# --- Installer -------------------------------------------------------------
Write-Step 'Compiling installer'

$isccCandidates = @(
    (Get-Command ISCC.exe -ErrorAction SilentlyContinue).Source,
    "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
    "$env:ProgramFiles\Inno Setup 6\ISCC.exe",
    "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
) | Where-Object { $_ -and (Test-Path $_) }
$iscc = $isccCandidates | Select-Object -First 1
if (-not $iscc) {
    throw "ISCC.exe (Inno Setup 6) not found. Install it with: winget install --id JRSoftware.InnoSetup -e"
}
Write-Info $iscc

$isccArgs = @("/DSourceExe=$exe", "/DAppVersion=$version", "/DNoticesFile=$notices", '/Q')
$icon = Join-Path $repoRoot 'build\Loom_artefacts\JuceLibraryCode\icon.ico'
if (Test-Path $icon) { $isccArgs += "/DIconFile=$icon" }
$isccArgs += (Join-Path $repoRoot 'installer\Loom.iss')

$previous = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
try {
    & $iscc @isccArgs
    if ($LASTEXITCODE -ne 0) { throw "ISCC failed (exit $LASTEXITCODE)" }
}
finally { $ErrorActionPreference = $previous }

if (-not (Test-Path $setup)) { throw "Installer not found at $setup" }

# --- Portable zip and checksums ----------------------------------------------
# Library licences and AGPL text must travel with binaries.
Write-Step 'Writing release assets'
$staging = Join-Path $outDir 'portable'
if (Test-Path $staging) { Remove-Item $staging -Recurse -Force }
New-Item -ItemType Directory -Path $staging | Out-Null
Copy-Item $exe (Join-Path $staging 'Loom.exe')
Copy-Item (Join-Path $repoRoot 'LICENSE') (Join-Path $staging 'LICENSE.txt')
Copy-Item $notices (Join-Path $staging 'THIRD_PARTY_NOTICES.txt')
if (Test-Path $portable) { Remove-Item $portable -Force }
Compress-Archive -Path (Join-Path $staging '*') -DestinationPath $portable
Remove-Item $staging -Recurse -Force

Write-Checksums

Write-Step 'Release assets ready'
foreach ($f in @($setup, $portable, (Join-Path $outDir 'SHA256SUMS.txt'))) {
    Write-Host "    $f" -ForegroundColor Green
}
