<#
.SYNOPSIS
    Launches Loom, screenshots its window, prints the log, and closes it.

.DESCRIPTION
    Non-interactive visual check for milestones whose acceptance criteria are
    "look at the window" — M0's bridge round trip, and later the node canvas
    and plugin device UI.

    Capture goes through PrintWindow(PW_RENDERFULLCONTENT), which asks the
    window to render itself into our device context. Graphics.CopyFromScreen
    would read whatever pixels are physically on top instead: a background
    process cannot reliably raise a window, so an occluding window ends up in
    the shot rather than Loom.

.PARAMETER Config
    Debug or Release. Default Release.

.PARAMETER Out
    Output PNG path. Default: <repo>/build/screenshot.png (gitignored).

.PARAMETER SettleMs
    How long to wait after the window appears, so the WebView can load the
    bundle and settle. Default 7000.

.PARAMETER KeepOpen
    Leave the app running instead of closing it.

.EXAMPLE
    .\scripts\screenshot.ps1
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')] [string] $Config = 'Release',
    [ValidateSet('ninja', 'vs')]      [string] $Generator = 'ninja',
    [string] $Out,
    [int]    $SettleMs = 7000,
    [switch] $KeepOpen,
    # Where this run's loom.log goes. Default: its %TEMP%\LoomRuns folder.
    [string] $LogFile
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$buildDir = if ($Generator -eq 'ninja') { Join-Path $repoRoot 'build' } else { Join-Path $repoRoot 'build-vs' }

if (-not $Out) { $Out = Join-Path $buildDir 'screenshot.png' }

# Launch a snapshot copy as an allowed second instance, with its own log and
# WebView2 profile. A Loom GUI already open (the user's or another agent's)
# no longer swallows this launch (scripts/lib/LoomRun.ps1).
. (Join-Path $PSScriptRoot 'lib\LoomRun.ps1')
$run = Invoke-LoomBuildAndSnapshot -Config $Config -Generator $Generator -SkipBuild -Tag 'shot'
if ($LogFile) { $run.Log = $LogFile }

Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public class LoomWin32 {
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left, Top, Right, Bottom; }

    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr hWnd, IntPtr hdcBlt, uint nFlags);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
'@

[void][LoomWin32]::SetProcessDPIAware()

$logPath = $run.Log
if (Test-Path $logPath) { Remove-Item $logPath -Force }

Write-Host "Launching $($run.Exe)" -ForegroundColor Cyan
Set-LoomRunEnv $run
try     { $proc = Start-Process -FilePath $run.Exe -PassThru }
finally { Clear-LoomRunEnv }

# Skips the splash: the main window shows once ready.
$deadline = (Get-Date).AddSeconds(30)
$hwnd = [IntPtr]::Zero
while ((Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 300
    $proc.Refresh()
    if ($proc.HasExited) { throw "Loom exited early with code $($proc.ExitCode)" }
    $ready = (Test-Path $logPath) -and (Select-String -Path $logPath -Pattern 'Startup: UI ready' -Quiet)
    if ($ready -and $proc.MainWindowHandle -ne [IntPtr]::Zero -and [LoomWin32]::IsWindowVisible($proc.MainWindowHandle)) {
        $hwnd = $proc.MainWindowHandle
        break
    }
}
if ($hwnd -eq [IntPtr]::Zero) { throw 'No visible Loom window appeared within 30s' }

Start-Sleep -Milliseconds $SettleMs

$rect = New-Object LoomWin32+RECT
if (-not [LoomWin32]::GetWindowRect($hwnd, [ref]$rect)) { throw 'GetWindowRect failed' }
$w = $rect.Right - $rect.Left
$h = $rect.Bottom - $rect.Top
if ($w -le 0 -or $h -le 0) { throw "Bad window rect: ${w}x${h}" }

$bmp = New-Object System.Drawing.Bitmap $w, $h
$gfx = [System.Drawing.Graphics]::FromImage($bmp)
$hdc = $gfx.GetHdc()
$ok  = [LoomWin32]::PrintWindow($hwnd, $hdc, 2)   # PW_RENDERFULLCONTENT
$gfx.ReleaseHdc($hdc)
$gfx.Dispose()
if (-not $ok) { Write-Warning 'PrintWindow reported failure; the image may be blank.' }

# A single flat colour across the sample grid means the capture failed, not
# that the page is empty. Worth saying out loud, since a blank PNG is easy to
# mistake for a broken app.
$colours = @{}
for ($x = 10; $x -lt $w - 10; $x += [Math]::Max(1, [int]($w / 24))) {
    for ($y = 10; $y -lt $h - 10; $y += [Math]::Max(1, [int]($h / 24))) {
        $colours[$bmp.GetPixel($x, $y).ToArgb()] = $true
    }
}

New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Out) | Out-Null
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()

Write-Host "Captured ${w}x${h}, $($colours.Keys.Count) distinct sampled colours" -ForegroundColor DarkGray
if ($colours.Keys.Count -le 2) { Write-Warning 'Image looks blank — capture probably failed, not the app.' }
Write-Host "Saved $Out" -ForegroundColor Green

Write-Host "`n--- loom.log ---" -ForegroundColor Cyan
if (Test-Path $logPath) { Get-Content $logPath } else { Write-Host '(no log written)' }

if (-not $KeepOpen) {
    $proc.CloseMainWindow() | Out-Null
    Start-Sleep -Milliseconds 1500
    if (-not $proc.HasExited) { $proc.Kill() }
}
