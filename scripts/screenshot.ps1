<#
.SYNOPSIS
    Launches Loom, screenshots it, prints the log, closes.

.DESCRIPTION
    Captures with PrintWindow, not CopyFromScreen.
    Occluding windows would otherwise appear in the shot.

.PARAMETER Config
    Debug or Release. Default Release.

.PARAMETER Out
    Output PNG. Default <repo>/build/screenshot.png.

.PARAMETER SettleMs
    Wait after the window appears. Default 7000.

.PARAMETER KeepOpen
    Leave the app running.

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

# Snapshot copy with own log and WebView2 profile.
# An already open Loom cannot swallow this launch.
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

# One flat color means capture failed. Warn about it.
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
