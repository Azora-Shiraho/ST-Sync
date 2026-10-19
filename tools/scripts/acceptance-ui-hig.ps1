# ST-Sync desktop HIG acceptance evidence.
#
# Runs the real native windows and records evidence for the structural interface
# rework: per-page screenshots (1024x680 and 1440x1000, light/dark, 100%/150%
# text scale), the task area collapsed and expanded, the connection / receive /
# first-run dialogs, and the existing control/window matrix. The screenshots are
# OS window captures; pixel checks verify theme, text-scale, task-area and dialog
# differences instead of only checking that files exist.
#
# Usage:
#   pwsh -File tools/scripts/acceptance-ui-hig.ps1 -SystemScale 1.5
#   pwsh -File tools/scripts/acceptance-ui-hig.ps1 -SystemScale 1.5 -EvidenceRoot build/evidence/ui-hig-20261019
#
# The evidence directory must be fresh and inside the repository build tree.

[CmdletBinding()]
param(
    [string]$EvidenceRoot = '',
    [string]$QtBin = 'D:/Qt/6.11.2/msvc2022_64/bin',
    [string]$Preset = 'windows-msvc-agent-ui',
    [Parameter(Mandatory)]
    [ValidateSet(1, 1.25, 1.5, 2)]
    [double]$SystemScale
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
if ([string]::IsNullOrWhiteSpace($EvidenceRoot)) {
    $EvidenceRoot = 'build/evidence/ui-hig-' + (Get-Date -Format 'yyyy-MM-dd')
}
$evidence = [IO.Path]::GetFullPath((Join-Path $repo $EvidenceRoot))
$buildRoot = Join-Path $repo 'build'
if (-not $evidence.StartsWith($buildRoot + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Evidence must be inside the repository build directory.'
}
if (Test-Path -LiteralPath $evidence) { throw 'Use a fresh evidence directory.' }
New-Item -ItemType Directory -Path $evidence -Force | Out-Null

$exe = Join-Path $repo 'build/agent-ui/apps/desktop/stsync_desktop.exe'
if ($Preset -ne 'windows-msvc-agent-ui') {
    $binaryDirectory = switch ($Preset) {
        'windows-msvc-strict' { 'strict-p3' }
        'windows-msvc' { 'windows-msvc-release' }
        default { $Preset -replace '^windows-msvc-', '' }
    }
    $exe = Join-Path $repo ('build/' + $binaryDirectory + '/apps/desktop/stsync_desktop.exe')
}
if (-not (Test-Path -LiteralPath $exe)) {
    throw "Desktop binary not found: $exe. Build it with tools/scripts/build-windows.ps1 -Preset $Preset first."
}

$checks = [Collections.Generic.List[string]]::new()
$failures = [Collections.Generic.List[string]]::new()
function Add-Check {
    param([bool]$Ok, [string]$Name, [string]$Detail = '')
    $line = '{0} {1}{2}' -f ($(if ($Ok) { '[通过]' } else { '[失败]' })), $Name,
        ($(if ([string]::IsNullOrEmpty($Detail)) { '' } else { ' — ' + $Detail }))
    $checks.Add($line)
    if ($Ok) { Write-Host $line } else { Write-Host $line -ForegroundColor Red; $failures.Add($line) }
}

$runCounter = 0
function Invoke-Desktop {
    param([string[]]$Arguments, [string]$Tag, [int]$TimeoutMs = 240000)
    $script:runCounter += 1
    $directory = Join-Path $evidence ('run-' + ('{0:d2}' -f $script:runCounter) + '-' + $Tag)
    New-Item -ItemType Directory -Path $directory -Force | Out-Null
    $start = [Diagnostics.ProcessStartInfo]::new($exe)
    $start.UseShellExecute = $false
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.WorkingDirectory = $repo
    $start.Environment['PATH'] = $QtBin + ';' + $env:PATH
    $start.Environment['QT_QPA_PLATFORM'] = 'windows'
    $start.Environment['QT_ENABLE_HIGHDPI_SCALING'] = '1'
    $start.Environment.Remove('QT_SCALE_FACTOR') | Out-Null
    $start.Environment.Remove('QT_SCREEN_SCALE_FACTORS') | Out-Null
    $start.Environment['STSYNC_UI_EXPECTED_DPR'] = $SystemScale.ToString([Globalization.CultureInfo]::InvariantCulture)
    $start.Environment['APPDATA'] = Join-Path $directory 'appdata'
    $start.Environment['LOCALAPPDATA'] = Join-Path $directory 'local-appdata'
    $start.Environment['STSYNC_SETTINGS_FILE'] = Join-Path $directory 'settings.ini'
    $start.Environment['STSYNC_NATIVE_IDENTITY_FILE'] = Join-Path $directory 'identity'
    foreach ($argument in $Arguments) { $start.ArgumentList.Add($argument) }
    $process = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit($TimeoutMs)) {
            $process.Kill($true)
            throw "Desktop run $Tag timed out after $TimeoutMs ms."
        }
        $text = $stdout.GetAwaiter().GetResult()
        $errorText = $stderr.GetAwaiter().GetResult()
        $text | Set-Content -Encoding utf8 (Join-Path $directory 'stdout.txt')
        $errorText | Set-Content -Encoding utf8 (Join-Path $directory 'stderr.txt')
        return [pscustomobject]@{ ExitCode = $process.ExitCode; Stdout = $text }
    } finally { $process.Dispose() }
}

Add-Type -AssemblyName System.Drawing
function Read-Raster {
    param([string]$Path)
    $bitmap = [System.Drawing.Bitmap]::new($Path)
    try {
        $width = $bitmap.Width; $height = $bitmap.Height
        $rect = [System.Drawing.Rectangle]::new(0, 0, $width, $height)
        $data = $bitmap.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly,
            [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        try {
            $bytes = New-Object byte[] ($data.Stride * $height)
            [Runtime.InteropServices.Marshal]::Copy($data.Scan0, $bytes, 0, $bytes.Length)
            return [pscustomobject]@{ Bytes = $bytes; Width = $width; Height = $height; Stride = $data.Stride }
        } finally { $bitmap.UnlockBits($data) }
    } finally { $bitmap.Dispose() }
}
function Get-RasterStats {
    param($Raster, [int]$Step = 6, [int]$Top = 0, [int]$Bottom = -1, [int]$Left = 0, [int]$Right = -1)
    $height = if ($Bottom -lt 0) { $Raster.Height - 1 } else { [Math]::Min($Bottom, $Raster.Height - 1) }
    $width = if ($Right -lt 0) { $Raster.Width - 1 } else { [Math]::Min($Right, $Raster.Width - 1) }
    $unique = [Collections.Generic.HashSet[int]]::new()
    $sum = 0.0; $dark = 0; $count = 0
    for ($y = $Top; $y -le $height; $y += $Step) {
        for ($x = $Left; $x -le $width; $x += $Step) {
            $index = $y * $Raster.Stride + $x * 4
            $blue = $Raster.Bytes[$index]; $green = $Raster.Bytes[$index + 1]; $red = $Raster.Bytes[$index + 2]
            $null = $unique.Add(($red -shl 16) -bor ($green -shl 8) -bor $blue)
            $luma = 0.2126 * $red + 0.7152 * $green + 0.0722 * $blue
            $sum += $luma
            if ($luma -lt 120) { $dark++ }
            $count++
        }
    }
    if ($count -eq 0) { return [pscustomobject]@{ Unique = 0; Luma = 0.0; Dark = 0 } }
    return [pscustomobject]@{ Unique = $unique.Count; Luma = $sum / $count; Dark = $dark }
}
function Get-MeanAbsDiff {
    param($First, $Second)
    if ($First.Width -ne $Second.Width -or $First.Height -ne $Second.Height) { return -1.0 }
    $total = 0.0; $count = 0
    for ($y = 0; $y -lt $First.Height; $y += 8) {
        for ($x = 0; $x -lt $First.Width; $x += 8) {
            $index = $y * $First.Stride + $x * 4
            for ($channel = 0; $channel -lt 3; $channel++) {
                $total += [Math]::Abs([int]$First.Bytes[$index + $channel] - [int]$Second.Bytes[$index + $channel])
            }
            $count += 3
        }
    }
    if ($count -eq 0) { return 0.0 }
    return $total / $count
}

# --------------------------------------------------- control/window matrix
$matrix = Join-Path $evidence 'matrix'
$matrixRun = Invoke-Desktop -Arguments @('--no-onboarding', '--visual-check', $matrix) -Tag 'matrix' -TimeoutMs 240000
Add-Check ($matrixRun.ExitCode -eq 0) '既有控件/窗口矩阵进程退出码为 0' ('exit=' + $matrixRun.ExitCode)
$matrixChecks = Join-Path $matrix 'checks.txt'
if (Test-Path -LiteralPath $matrixChecks) {
    $lines = Get-Content -LiteralPath $matrixChecks -Encoding utf8
    $failedItems = @($lines | Where-Object { $_ -match '^\[失败\]' })
    $passedItems = @($lines | Where-Object { $_ -match '^\[通过\]' })
    Add-Check ($failedItems.Count -eq 0) '既有 209 项控件/窗口矩阵全部通过' ('通过 ' + $passedItems.Count + '，失败 ' + $failedItems.Count)
    foreach ($item in $failedItems) { Add-Check $false ('矩阵失败项 ' + $item) }
    Add-Check ($passedItems.Count -ge 200) '矩阵断言数量未减少' ('通过 ' + $passedItems.Count)
} else {
    Add-Check $false '矩阵 checks.txt 存在'
}

# ------------------------------------------------------- interaction self-check
$selfCheckFile = Join-Path $evidence 'self-check.txt'
$selfCheckRun = Invoke-Desktop -Arguments @('--no-onboarding', '--demo', '--motion', 'on', '--self-check', $selfCheckFile) -Tag 'self-check' -TimeoutMs 240000
Add-Check ($selfCheckRun.ExitCode -eq 0) '交互自检进程退出码为 0' ('exit=' + $selfCheckRun.ExitCode)
if (Test-Path -LiteralPath $selfCheckFile) {
    $selfLines = Get-Content -LiteralPath $selfCheckFile -Encoding utf8
    $selfFailed = @($selfLines | Where-Object { $_ -match '^\[失败\]' })
    $selfPassed = @($selfLines | Where-Object { $_ -match '^\[通过\]' })
    Add-Check ($selfFailed.Count -eq 0) '交互自检全部通过' ('通过 ' + $selfPassed.Count + '，失败 ' + $selfFailed.Count)
    Add-Check ($selfPassed.Count -ge 55) '交互自检断言数量保持' ('通过 ' + $selfPassed.Count)
    foreach ($item in $selfFailed) { Add-Check $false ('自检失败项 ' + $item) }
}

# ------------------------------------------------- real-window page/dialog shots
$shots = Join-Path $evidence 'shots'
New-Item -ItemType Directory -Path $shots -Force | Out-Null
$themes = @('light', 'dark')
$scales = @(100, 150)
$pages = @('tavern', 'install', 'sync', 'settings', 'logs')
foreach ($theme in $themes) {
    foreach ($textScale in $scales) {
        $size = if ($textScale -ge 150) { '1440x1000' } else { '1024x680' }
        $sizeArguments = @('--window-size', $size)
        foreach ($page in $pages) {
            $name = "$theme-text$textScale-$size-$page-collapsed"
            $path = Join-Path $shots ($name + '.png')
            $run = Invoke-Desktop -Arguments (@('--no-onboarding', '--theme', $theme, '--scale', ('{0:0.0}' -f ($textScale / 100.0)),
                    $sizeArguments[0], $sizeArguments[1], '--page', $page, '--capture', $path,
                    '--capture-delay', '1400', '--exit-after', '2200')) -Tag $name -TimeoutMs 60000
            Add-Check ($run.ExitCode -eq 0 -and (Test-Path -LiteralPath $path)) ('逐页截图 ' + $name)
        }
        $name = "$theme-text$textScale-$size-sync-expanded"
        $path = Join-Path $shots ($name + '.png')
        $run = Invoke-Desktop -Arguments (@('--no-onboarding', '--theme', $theme, '--scale', ('{0:0.0}' -f ($textScale / 100.0)),
                $sizeArguments[0], $sizeArguments[1], '--page', 'sync', '--tasks', '--capture', $path,
                '--capture-delay', '1400', '--exit-after', '2200')) -Tag $name -TimeoutMs 60000
        Add-Check ($run.ExitCode -eq 0 -and (Test-Path -LiteralPath $path)) ('任务区展开截图 ' + $name)
        foreach ($dialog in @(
                @{ Key = 'connection'; Arguments = @('--open-connection') },
                @{ Key = 'receive'; Arguments = @('--open-receive') },
                @{ Key = 'setup'; Arguments = @('--open-setup') })) {
            $name = "$theme-text$textScale-$size-$($dialog.Key)"
            $path = Join-Path $shots ($name + '.png')
            $run = Invoke-Desktop -Arguments (@('--no-onboarding', '--theme', $theme, '--scale', ('{0:0.0}' -f ($textScale / 100.0)),
                    $sizeArguments[0], $sizeArguments[1], '--page', 'sync') + $dialog.Arguments + @('--capture', $path,
                    '--capture-delay', '1500', '--exit-after', '2400')) -Tag $name -TimeoutMs 60000
            Add-Check ($run.ExitCode -eq 0 -and (Test-Path -LiteralPath $path)) ('对话框截图 ' + $name)
        }
    }
}

# --------------------------------------------------------------- pixel checks
$stats = @{}
foreach ($theme in $themes) {
    foreach ($textScale in $scales) {
        $size = if ($textScale -ge 150) { '1440x1000' } else { '1024x680' }
        foreach ($page in @('tavern', 'sync', 'settings', 'logs')) {
            $key = "$theme-text$textScale-$size-$page-collapsed"
            $path = Join-Path $shots ($key + '.png')
            if (-not (Test-Path -LiteralPath $path)) { continue }
            $raster = Read-Raster $path
            $stats[$key] = Get-RasterStats -Raster $raster
            Add-Check ($raster.Width -gt 900 -and $raster.Height -gt 500) ('截图覆盖真实窗口 ' + $key) ('px=' + $raster.Width + 'x' + $raster.Height)
            Add-Check ($stats[$key].Unique -gt 40) ('截图不是纯色 ' + $key) ('颜色数=' + $stats[$key].Unique)
        }
    }
}
foreach ($textScale in $scales) {
    $size = if ($textScale -ge 150) { '1440x1000' } else { '1024x680' }
    foreach ($page in @('tavern', 'sync', 'settings')) {
        $lightKey = "light-text$textScale-$size-$page-collapsed"
        $darkKey = "dark-text$textScale-$size-$page-collapsed"
        if ($stats.ContainsKey($lightKey) -and $stats.ContainsKey($darkKey)) {
            Add-Check (($stats[$lightKey].Luma - $stats[$darkKey].Luma) -gt 40) ('浅色/深色主题亮度差异 ' + $page + ' text' + $textScale) (
                'light=' + [Math]::Round($stats[$lightKey].Luma, 1) + ' dark=' + [Math]::Round($stats[$darkKey].Luma, 1))
        }
    }
}
$tavern100 = Read-Raster (Join-Path $shots 'light-text100-1024x680-tavern-collapsed.png')
$tavern150 = Read-Raster (Join-Path $shots 'light-text150-1440x1000-tavern-collapsed.png')
$inner100 = Get-RasterStats -Raster $tavern100 -Step 2 -Top ([int]($tavern100.Height * 0.15)) -Bottom ([int]($tavern100.Height * 0.9)) -Left ([int]($tavern100.Width * 0.3)) -Right ([int]($tavern100.Width * 0.95))
$inner150 = Get-RasterStats -Raster $tavern150 -Step 2 -Top ([int]($tavern150.Height * 0.15)) -Bottom ([int]($tavern150.Height * 0.9)) -Left ([int]($tavern150.Width * 0.3)) -Right ([int]($tavern150.Width * 0.95))
Add-Check ($inner150.Dark -gt $inner100.Dark) '150% 文字缩放使文字像素增大' ('text100=' + $inner100.Dark + ' text150=' + $inner150.Dark)
$collapsed = Read-Raster (Join-Path $shots 'light-text100-1024x680-sync-collapsed.png')
$expanded = Read-Raster (Join-Path $shots 'light-text100-1024x680-sync-expanded.png')
Add-Check ((Get-MeanAbsDiff $collapsed $expanded) -gt 1.0) '任务区折叠与展开截图存在实际差异' (
    '平均差=' + [Math]::Round((Get-MeanAbsDiff $collapsed $expanded), 2))
$connection = Read-Raster (Join-Path $shots 'light-text100-1024x680-connection.png')
$receive = Read-Raster (Join-Path $shots 'light-text100-1024x680-receive.png')
$setup = Read-Raster (Join-Path $shots 'light-text100-1024x680-setup.png')
foreach ($pair in @(@('connection', $connection), @('receive', $receive), @('setup', $setup))) {
    $name = $pair[0]; $raster = $pair[1]
    $statsDialog = Get-RasterStats -Raster $raster
    Add-Check ($statsDialog.Unique -gt 40 -and $statsDialog.Dark -gt 50) ('对话框为真实渲染且含文字 ' + $name) (
        '颜色数=' + $statsDialog.Unique + ' 文字像素=' + $statsDialog.Dark)
}

# --------------------------------------------------------------- review file
$summary = @()
$summary += '# 电脑端 HIG 结构修复验收记录'
$summary += ''
$summary += '- 日期：' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss')
$summary += '- 构建预设：' + $Preset
$summary += '- 桌面二进制：' + $exe
$summary += '- 系统缩放：' + $SystemScale + '（STSYNC_UI_EXPECTED_DPR 与真实窗口像素比例一致）'
$summary += '- 页面：1024×680 与 1440×1000、浅/深色、100%/150% 文字缩放；任务区折叠与展开；连接/接收/首次设置对话框'
$summary += ''
$summary += '## 自动检查'
$summary += ''
foreach ($line in $checks) { $summary += '- ' + $line }
$summary += ''
$summary += '## 目视复核'
$summary += ''
$summary += '（逐张复核后记录：页头层级、任务区不遮挡内容、同步窄窗返回、对话框主次操作、150% 无截断、仍需修复的问题。）'
$summary += ''
Set-Content -LiteralPath (Join-Path $evidence 'review.md') -Value ($summary -join [Environment]::NewLine) -Encoding utf8
Set-Content -LiteralPath (Join-Path $evidence 'checks.txt') -Value ($checks -join [Environment]::NewLine) -Encoding utf8

if ($failures.Count -gt 0) {
    Write-Host ('HIG 验收失败：' + $failures.Count + ' 项') -ForegroundColor Red
    foreach ($failure in $failures) { Write-Host $failure -ForegroundColor Red }
    exit 1
}
Write-Host 'HIG 验收通过。'
exit 0
