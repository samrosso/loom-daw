<#
.SYNOPSIS
    Checks the UI stylesheets and components against the CSS conventions.

.DESCRIPTION
    Fails (exit 1) on anything that bypasses the design tokens or the shared
    primitives (docs/agents/conventions.md, "CSS conventions"):

      - a hex, rgb() or rgba() color in a stylesheet other than tokens.css
      - a literal font-size, or a z-index of 10 and up, outside tokens.css
      - !important anywhere but the documented minimap overrides
      - a native <select> or checkbox in a component outside ui/src/lib/
      - a hex color literal in a component, outside the three palette files
        (portColors.ts, nodeColor.ts, trackColors.ts) and a color input's
        default value

    And against the flat look (conventions.md, "Flat look"):

      - a gap, padding or margin of 2-40px not on the --loom-space-* scale
      - a border-radius other than --loom-radius, --loom-radius-full or 0
      - a color alpha off the steps .1 .2 .35 .5 .7 .85
      - a box-shadow that blurs: only inset lines, 0 0 0 Npx rings and
        --loom-shadow-overlay are allowed
      - text-shadow, drop-shadow() or backdrop-filter in a stylesheet
      - a gradient or a dashed border outside the selectors listed below
      - a retired token (radius-sm/md/lg/xs, font-size-2xs/2xl,
        shadow-popup/dialog/dropdown) anywhere in ui/src

    Also prints counts of the shared classes in use, so a drift shows up in
    a diff of the output. Plain text parsing, no node or build needed.

.EXAMPLE
    .\scripts\css-audit.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$styles = Join-Path $repoRoot 'ui\src\styles'
$src = Join-Path $repoRoot 'ui\src'
$failures = New-Object System.Collections.Generic.List[string]

function Add-Failure([string] $rule, $match) {
    $rel = $match.Path.Substring($repoRoot.Length + 1)
    $failures.Add(("{0}: {1}:{2}: {3}" -f $rule, $rel, $match.LineNumber, $match.Line.Trim()))
}

$sheets = @(Get-ChildItem $styles -Filter *.css | Where-Object Name -ne 'tokens.css') + @(Get-Item (Join-Path $src 'index.css'))

foreach ($m in Select-String -Path $sheets.FullName -Pattern '#[0-9a-fA-F]{3,8}\b|rgba?\(') {
    if ($m.Line -match '^\s*(/\*|\*)') { continue }
    Add-Failure 'raw color' $m
}
foreach ($m in Select-String -Path $sheets.FullName -Pattern 'font-size:\s*[0-9.]') { Add-Failure 'raw font-size' $m }
foreach ($m in Select-String -Path $sheets.FullName -Pattern 'z-index:\s*[0-9]{2,}') { Add-Failure 'raw z-index' $m }
foreach ($m in Select-String -Path $sheets.FullName -Pattern '!important') {
    if ($m.Line -match '^\s*(/\*|\*)|without !important') { continue }
    if ($m.Path -like '*panels.css' -and $m.Line -match 'margin-bottom') { continue }
    Add-Failure '!important' $m
}

# --- Flat look -------------------------------------------------------------

# The rule a line belongs to: the nearest selector line above it.
$sheetLines = @{}
function Get-Selector($match) {
    if (-not $sheetLines.ContainsKey($match.Path)) { $sheetLines[$match.Path] = Get-Content $match.Path }
    $lines = $sheetLines[$match.Path]
    for ($i = $match.LineNumber - 1; $i -ge 0; $i--) {
        if ($lines[$i] -match '^\s*([^\s/*][^{]*)\{\s*$') { return $Matches[1].Trim() }
    }
    return ''
}

foreach ($m in Select-String -Path $sheets.FullName -Pattern '^\s*(gap|row-gap|column-gap|padding(-[a-z-]+)?|margin(-[a-z-]+)?)\s*:\s*([^;]+);') {
    foreach ($tok in ($m.Matches[0].Groups[4].Value -split '\s+')) {
        if ($tok -match '^-?(\d*\.?\d+)(px|rem)$') {
            $px = [double]$Matches[1] * $(if ($Matches[2] -eq 'rem') { 16 } else { 1 })
            if ($px -ge 2 -and $px -le 40) { Add-Failure 'off-scale spacing' $m; break }
        }
    }
}
foreach ($m in Select-String -Path $sheets.FullName -Pattern 'border(-[a-z]+)*-radius:\s*([^;]+);') {
    if ($m.Matches[0].Groups[2].Value -notmatch '^((var\(--loom-radius(-full)?\)|0|inherit)\s*)+$') { Add-Failure 'radius' $m }
}
$alphaSteps = '.1', '.2', '.35', '.5', '.7', '.85'
foreach ($m in Select-String -Path $sheets.FullName -Pattern 'oklch\((?:[^()]|\([^()]*\))*?/\s*(0?\.\d+)\s*\)' -AllMatches) {
    foreach ($mm in $m.Matches) {
        if ($alphaSteps -notcontains ($mm.Groups[1].Value -replace '^0', '')) { Add-Failure 'alpha step' $m; break }
    }
}
foreach ($m in Select-String -Path $sheets.FullName -Pattern 'box-shadow:\s*([^;]+);') {
    $v = $m.Matches[0].Groups[1].Value
    if ($v -match '^(none|var\(--loom-shadow-overlay\))$') { continue }
    $parts = $v -split ',\s*(?![^()]*\))'
    $bad = $parts | Where-Object { $_ -notmatch '^\s*inset\b' -and $_ -notmatch '^\s*0 0 0 [\d.]+px\b' }
    if ($bad) { Add-Failure 'blurred shadow' $m }
}
foreach ($m in Select-String -Path $sheets.FullName -Pattern 'text-shadow|drop-shadow\(|backdrop-filter') {
    if ($m.Line -match '^\s*(/\*|\*)') { continue }
    Add-Failure 'glow or blur' $m
}

# Functional only: a progress fill, a 1px line drawn as an image, a hatch
# for an off or detached clip, the tree guide lines, the hue slider.
$gradientOk = '.clips-node__live--count::after', '.clips-node__playhead', '.midi-to-control-node__bar--bipolar',
    '.palette__tree-row', '.editor-panel .sequencer-editor__scroll', '.arrangement-lane--detached .arrangement-lane__cells',
    '.arrangement-clip--off'
foreach ($m in Select-String -Path $sheets.FullName -Pattern '^\s*(?![/*])[^/]*gradient\(') {
    if ($m.Line -match '^\s*(/\*|\*)') { continue }
    if ($gradientOk -notcontains (Get-Selector $m)) { Add-Failure 'gradient' $m }
}
# Dashed means empty or not real yet: an empty slot or picker, a
# placeholder, a ghost or guide line, a linked or frozen node. Never a button.
$dashedOk = '.waveform-placeholder', '.plugin-device-node--empty', '.plugin-device-node__picker-trigger',
    '.sequencer-lane__bar--ghost', '.sequencer-lane__zero', '.sequencer-editor__guide', '.tunnel-node--linked',
    '.sampler-node__picker-trigger', '.react-flow__node.node--frozen .node-box', '.drum-kit-node__pad:focus-visible',
    '.drum-kit-node__pad--empty', '.settings-dialog__placeholder', '.settings-dialog__dashed-note'
foreach ($m in Select-String -Path $sheets.FullName -Pattern '^\s*[a-z-]+\s*:[^;]*\b(dashed|dotted)\b') {
    if ($m.Line -match '^\s*(/\*|\*)') { continue }
    if ($dashedOk -notcontains (Get-Selector $m)) { Add-Failure 'dashed' $m }
}
$allUi = @(Get-ChildItem $src -Recurse -Include *.css, *.ts, *.tsx)
foreach ($m in Select-String -Path $allUi.FullName -Pattern '--loom-(radius-(xs|sm|md|lg)|font-size-2x[sl]|shadow-(popup|dialog|dropdown))\b|"(radius-(xs|sm|md|lg)|font-size-2x[sl])"') {
    Add-Failure 'retired token' $m
}

# Canvas painting follows the same steps: a literal alpha in tokenColor(),
# globalAlpha or an *ALPHA/*Alpha constant, and a literal px size in a
# ctx.font. Dynamic alphas (0.3 + 0.7 * level) are not literals of this
# shape; the wire glows (LiveWires.ts, LevelEdge.tsx) are exempt, as is the
# arrangement grid's zoom fade ladder (lowercase alpha: keys).
$canvasFiles = @(Get-ChildItem $src -Recurse -Include *.ts, *.tsx | Where-Object Name -notmatch '^(SelfTestPanel|ShotDirector\.tsx|LiveWires\.ts|LevelEdge\.tsx)')
foreach ($m in Select-String -CaseSensitive -Path $canvasFiles.FullName -Pattern 'tokenColor\([^()]*,\s*(0?\.\d+)\)|globalAlpha\s*=\s*(0?\.\d+);|(?:ALPHA|[a-z]Alpha)\s*[=:]\s*(0?\.\d+)\s*[;,}]' -AllMatches) {
    if ($m.Line -match '^\s*(//|\*)') { continue }
    foreach ($mm in $m.Matches) {
        $a = @(@($mm.Groups[1].Value, $mm.Groups[2].Value, $mm.Groups[3].Value) | Where-Object { $_ })[0] -replace '^0', ''
        if ($alphaSteps -notcontains $a) { Add-Failure 'canvas alpha step' $m; break }
    }
}
foreach ($m in Select-String -Path $canvasFiles.FullName -Pattern '\.font\s*=\s*`[^`]*\b\d+px') {
    Add-Failure 'canvas font size' $m
}

$components = Get-ChildItem $src -Recurse -Include *.tsx, *.ts |
    Where-Object { $_.FullName -notlike (Join-Path $src 'lib\*') -or $_.Name -notmatch '^(Select|Checkbox|Switch|SearchableSelect)\.tsx$' }

foreach ($m in Select-String -CaseSensitive -Path $components.FullName -Pattern '<select\b|type="checkbox"') {
    if ($m.Line -match '^\s*(//|\*)') { continue }
    Add-Failure 'native control' $m
}

$paletteFiles = 'portColors.ts', 'nodeColor.ts', 'trackColors.ts'
foreach ($m in Select-String -Path $components.FullName -Pattern '"#[0-9a-fA-F]{3,8}"') {
    if ($paletteFiles -contains (Split-Path $m.Path -Leaf)) { continue }
    if ($m.Line -match '^\s*(//|\*)') { continue }
    # A color <input> needs a hex default, and a palette filter compares one.
    if ($m.Line -match 'defaultValue=|value=\{currentColor|NODE_COLOR_PALETTE\.filter') { continue }
    Add-Failure 'hex in component' $m
}

$shared = 'field-input', 'panel-button', 'chip-button', 'ghost-button', 'status-banner', 'truncate-fill', 'popup-menu', 'port-handle', '<Select', '<Switch', '<Checkbox'
Write-Host 'Shared primitives in use:'
foreach ($s in $shared) {
    $n = (Select-String -CaseSensitive -Path $components.FullName -Pattern ([regex]::Escape($s)) -AllMatches | ForEach-Object { $_.Matches.Count } | Measure-Object -Sum).Sum
    Write-Host ("  {0,-14} {1}" -f $s.Trim('"', ' ', '<'), [int]$n)
}

if ($failures.Count -gt 0) {
    Write-Host ''
    Write-Host ("CSS AUDIT FAIL: {0} finding(s)" -f $failures.Count)
    $failures | ForEach-Object { Write-Host "  $_" }
    exit 1
}
Write-Host 'CSS AUDIT PASS'
