<#
.SYNOPSIS
    Screenshots every node family, node editor, dock tab and dialog.

.DESCRIPTION
    Launches Loom with LOOM_SHOT=1, which mounts ui/src/ShotDirector.tsx.
    The director steps through the scenes and logs "SHOT <name> x y w h"
    per scene. This script tails the run's loom.log, captures the window on
    each cue (PrintWindow, as screenshot.ps1 does) and crops to the rect.

    Output: build\shots\<name>.png, plus build\shots\sheet-nodes-NN.png
    contact sheets of the node crops, six per sheet.

    The run starts a new, empty project in the launched snapshot. It never
    touches the user's open Loom or project files.

.PARAMETER Out
    Output folder. Default: <repo>\build\shots (gitignored).

.EXAMPLE
    .\scripts\shots.ps1
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')] [string] $Config = 'Release',
    [string] $Out,
    [int] $TimeoutSec = 300,
    # Which scenes: "1" for all, or one named set ("timesig": odd time
    # signatures on the Arrangement panel, its menu and Settings; "meter": the Meter node's
    # views with synthetic data).
    [string] $Set = '1',
    # Rebuild the contact sheets from the crops already in $Out.
    [switch] $SheetsOnly
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $repoRoot 'build\shots' }
Add-Type -AssemblyName System.Drawing
$count = 0
if ($SheetsOnly) { Get-ChildItem $Out -Filter 'sheet-*.png' | Remove-Item -Force; $count = 1 } else {
if (Test-Path $Out) { Get-ChildItem $Out -Filter *.png | Remove-Item -Force }
New-Item -ItemType Directory -Force -Path $Out | Out-Null

. (Join-Path $PSScriptRoot 'lib\LoomRun.ps1')
$run = Invoke-LoomBuildAndSnapshot -Config $Config -SkipBuild -Tag 'shots'

Add-Type -AssemblyName System.Drawing
if (-not ('LoomShotWin32' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public class LoomShotWin32 {
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr hWnd, IntPtr hdcBlt, uint nFlags);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
'@
}
[void][LoomShotWin32]::SetProcessDPIAware()

function Get-WindowBitmap([IntPtr] $hwnd) {
    $rect = New-Object LoomShotWin32+RECT
    [void][LoomShotWin32]::GetWindowRect($hwnd, [ref]$rect)
    $bmp = New-Object System.Drawing.Bitmap ($rect.Right - $rect.Left), ($rect.Bottom - $rect.Top)
    $gfx = [System.Drawing.Graphics]::FromImage($bmp)
    $hdc = $gfx.GetHdc()
    [void][LoomShotWin32]::PrintWindow($hwnd, $hdc, 2)
    $gfx.ReleaseHdc($hdc)
    $gfx.Dispose()
    $bmp
}

$env:LOOM_SHOT = $Set
Set-LoomRunEnv $run
try     { $proc = Start-Process -FilePath $run.Exe -PassThru }
finally { Clear-LoomRunEnv; Remove-Item Env:\LOOM_SHOT -ErrorAction SilentlyContinue }

$deadline = (Get-Date).AddSeconds($TimeoutSec)
$hwnd = [IntPtr]::Zero
$seen = 0
$offset = $null
try {
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 100
        $proc.Refresh()
        if ($proc.HasExited) { throw "Loom exited early with code $($proc.ExitCode)" }
        if ($hwnd -eq [IntPtr]::Zero) {
            if (-not ((Test-Path $run.Log) -and (Select-String -Path $run.Log -Pattern 'Startup: UI ready' -Quiet))) { continue }
            if ($proc.MainWindowHandle -ne [IntPtr]::Zero -and [LoomShotWin32]::IsWindowVisible($proc.MainWindowHandle)) { $hwnd = $proc.MainWindowHandle }
            continue
        }
        if (-not (Test-Path $run.Log)) { continue }
        $lines = @(Get-Content $run.Log | Where-Object { $_ -match '\bSHOT' })
        if ($lines.Count -le $seen) { continue }
        $new = $lines[$seen..($lines.Count - 1)]
        $seen = $lines.Count
        $done = $false
        foreach ($line in $new) {
            if ($line -match 'SHOT-DONE(.*)') { if ($Matches[1].Trim()) { Write-Warning $Matches[1].Trim() }; $done = $true; break }
            if ($line -match 'SHOT-SIZE (.*)') { Write-Host "  in-node heights $($Matches[1])"; continue }
            if ($line -match 'SHOT-VIEW (\d+) (\d+)') { $view = @([int]$Matches[1], [int]$Matches[2]); continue }
            if ($line -notmatch 'SHOT (\S+) (-?\d+) (-?\d+) (\d+) (\d+)') { continue }
            $name = $Matches[1]
            $x = [int]$Matches[2]; $y = [int]$Matches[3]; $w = [int]$Matches[4]; $h = [int]$Matches[5]
            $bmp = Get-WindowBitmap $hwnd
            if (-not $offset) {
                $ox = [int](($bmp.Width - $view[0]) / 2)
                $offset = @($ox, [Math]::Max(0, $bmp.Height - $view[1] - $ox))
            }
            $pad = 12
            $cx = [Math]::Max(0, $x + $offset[0] - $pad); $cy = [Math]::Max(0, $y + $offset[1] - $pad)
            $cw = [Math]::Min($bmp.Width - $cx, $w + 2 * $pad); $ch = [Math]::Min($bmp.Height - $cy, $h + 2 * $pad)
            if ($cw -le 0 -or $ch -le 0) { Write-Warning "$name off screen"; $bmp.Dispose(); continue }
            $crop = $bmp.Clone((New-Object System.Drawing.Rectangle $cx, $cy, $cw, $ch), $bmp.PixelFormat)
            $crop.Save((Join-Path $Out "$name.png"), [System.Drawing.Imaging.ImageFormat]::Png)
            $crop.Dispose(); $bmp.Dispose()
            $count++
        }
        if ($done) { break }
    }
}
finally {
    if (-not $proc.HasExited) {
        $proc.CloseMainWindow() | Out-Null
        Start-Sleep -Milliseconds 1500
        if (-not $proc.HasExited) { $proc.Kill() }
    }
}
}

# Contact sheets: six node crops per sheet, 3 x 2 cells of 700 x 560.
$cellW = 700; $cellH = 560; $font = New-Object System.Drawing.Font 'Segoe UI', 14, ([System.Drawing.GraphicsUnit]::Pixel)
$nodes = @(Get-ChildItem $Out -Filter 'node-*.png' | Sort-Object Name)
for ($s = 0; $s * 6 -lt $nodes.Count; $s++) {
    $sheet = New-Object System.Drawing.Bitmap ($cellW * 3), ($cellH * 2)
    $g = [System.Drawing.Graphics]::FromImage($sheet)
    $g.Clear([System.Drawing.Color]::FromArgb(40, 40, 40))
    $g.InterpolationMode = 'HighQualityBicubic'
    for ($i = 0; $i -lt 6 -and $s * 6 + $i -lt $nodes.Count; $i++) {
        $f = $nodes[$s * 6 + $i]
        $img = [System.Drawing.Image]::FromFile($f.FullName)
        # 1.0, not 1: [Math]::Min(1, x) binds the int overload and rounds k.
        $k = [Math]::Min(1.0, [Math]::Min(($cellW - 8.0) / $img.Width, ($cellH - 28.0) / $img.Height))
        $gx = ($i % 3) * $cellW + 4; $gy = [Math]::Floor($i / 3) * $cellH + 24
        $g.DrawImage($img, $gx, $gy, [int]($img.Width * $k), [int]($img.Height * $k))
        $g.DrawString($f.BaseName, $font, [System.Drawing.Brushes]::White, $gx, $gy - 22)
        $img.Dispose()
    }
    $g.Dispose()
    $sheet.Save((Join-Path $Out ('sheet-nodes-{0:D2}.png' -f ($s + 1))), [System.Drawing.Imaging.ImageFormat]::Png)
    $sheet.Dispose()
}

Write-Host "Captured $count scene(s) to $Out" -ForegroundColor Green
if ($count -eq 0) { exit 1 }
