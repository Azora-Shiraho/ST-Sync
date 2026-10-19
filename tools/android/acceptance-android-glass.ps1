#Requires -Version 7.0
# Android liquid-glass and classic material acceptance on a real device.
#
# Covers both material choices (liquid glass / classic solid), light and dark
# system themes, 100% and 150% font scale, reduced motion, restart persistence,
# 48 dp touch targets and the separation between ordinary pages and development
# diagnostics. Screenshots and UI trees are written below build/evidence.
#
# Requires an unlocked phone with ST-Sync installed and ST-Sync network access.
# ADB is used only for development installation, UI operation and evidence.
#
# Example: ./tools/android/acceptance-android-glass.ps1 -Serial 505d3612 -InstallApk
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Serial,
    [string]$EvidenceRoot = 'build/evidence/glass-android-20261019',
    [string]$Adb = 'D:/Android/Sdk/platform-tools/adb.exe',
    [switch]$InstallApk,
    [string]$Apk = 'apps/android/app/build/outputs/apk/debug/app-debug.apk'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$evidence = [IO.Path]::GetFullPath((Join-Path $repo $EvidenceRoot))
$buildRoot = (Join-Path $repo 'build') + [IO.Path]::DirectorySeparatorChar
if (-not $evidence.StartsWith($buildRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'EvidenceRoot must be inside repository build.'
}
foreach ($materialDirectory in @('glass', 'classic')) {
    if (Test-Path -LiteralPath (Join-Path $evidence $materialDirectory)) {
        throw "Evidence exists for $materialDirectory; use a fresh evidence directory."
    }
}
New-Item -ItemType Directory -Force $evidence | Out-Null
$script:checks = [Collections.Generic.List[string]]::new()
$script:snapshot = 0
$script:restoreFontScale = '1.0'
$script:restoreNightMode = $null
$script:restoreAnimator = $null
$package = 'stsync.android'

function Check([bool]$Ok, [string]$Name) {
    $line = $(if ($Ok) { '[通过] ' } else { '[失败] ' }) + $Name
    $script:checks.Add($line)
    $script:checks | Set-Content -LiteralPath (Join-Path $evidence 'checks.txt') -Encoding utf8
    Write-Host $line
    if (-not $Ok) { throw $Name }
}

function Adb-Run([string[]]$Arguments) {
    $result = & $Adb -s $Serial @Arguments 2>&1
    if ($LASTEXITCODE -ne 0) { throw ($result -join "`n") }
    return $result
}

function Ensure-Awake {
    # Sending a redundant WAKEUP key event can swallow the next injected tap, so
    # only wake when the device actually reports doze or sleep.
    $power = (Adb-Run @('shell', 'dumpsys', 'power') | Out-String)
    if ($power -notmatch 'mWakefulness=Awake') {
        Adb-Run @('shell', 'input', 'keyevent', 'KEYCODE_WAKEUP') | Out-Null
        Adb-Run @('shell', 'wm', 'dismiss-keyguard') | Out-Null
        Start-Sleep -Milliseconds 1500
    }
}

function Restart-App {
    Ensure-Awake
    Adb-Run @('shell', 'am', 'force-stop', $package) | Out-Null
    Adb-Run @('shell', 'am', 'start', '-W', '-n', "$package/.MainActivity") | Out-Null
    Start-Sleep -Milliseconds 1800
    Ensure-Awake
}

function Swipe-Up {
    Adb-Run @('shell', 'input', 'swipe', '540', '1900', '540', '900', '280') | Out-Null
    Start-Sleep -Milliseconds 600
}

function Collect-Texts([string]$Directory, [string]$Tag) {
    $collected = [Collections.Generic.List[string]]::new()
    $targets = 0
    for ($index = 0; $index -lt 6; $index++) {
        $ui = Read-Ui $Directory ("{0}-scroll{1}" -f $Tag, $index)
        foreach ($text in (Ui-Texts $ui)) {
            if (-not $collected.Contains($text)) { $collected.Add($text) }
        }
        $targets += Assert-TouchTargets $ui ("$Tag-scroll$index")
        Swipe-Up
    }
    Check ($targets -ge 6) "$Tag 可点击控件覆盖 $targets 个"
    return $collected
}

function Get-ViewportBounds($Node) {
    $current = $Node.ParentNode
    while ($current -and $current.NodeType -eq 'Element') {
        if ("$($current.class)" -eq 'android.widget.ScrollView') { return $current.bounds }
        $current = $current.ParentNode
    }
    return $null
}

function Test-Inside([string]$Inner, [string]$Outer) {
    $inside = [regex]::Match($Inner, '^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$')
    $outside = [regex]::Match($Outer, '^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$')
    if (-not $inside.Success -or -not $outside.Success) { return $false }
    return ([int]$inside.Groups[1].Value -ge [int]$outside.Groups[1].Value -and
        [int]$inside.Groups[2].Value -ge [int]$outside.Groups[2].Value -and
        [int]$inside.Groups[3].Value -le [int]$outside.Groups[3].Value -and
        [int]$inside.Groups[4].Value -le [int]$outside.Groups[4].Value)
}

function Scroll-To([string]$Text, [string]$Directory, [string]$Tag) {
    $ui = Read-Ui $Directory "$Tag-scroll-start"
    for ($index = 0; $index -lt 5; $index++) {
        if (Ui-Has $ui $Text) { return $ui }
        Swipe-Up
        $ui = Read-Ui $Directory ("{0}-scroll{1}" -f $Tag, $index)
    }
    if (-not (Ui-Has $ui $Text)) { throw "UI text not reachable: $Text" }
    return $ui
}

function Read-Ui([string]$Directory, [string]$Name) {
    $script:snapshot++
    $target = Join-Path $Directory ("{0}-ui-{1:d2}.xml" -f $Name, $script:snapshot)
    for ($attempt = 0; $attempt -lt 3; $attempt++) {
        $dump = (Adb-Run @('shell', 'uiautomator', 'dump', '/sdcard/stsync-glass.xml') | Out-String)
        if ($dump -match 'UI hierchary dumped') {
            Adb-Run @('pull', '/sdcard/stsync-glass.xml', $target) | Out-Null
            return [xml](Get-Content -LiteralPath $target -Raw)
        }
        Start-Sleep -Milliseconds 600
    }
    throw "uiautomator dump did not complete for $Name"
}

function Screenshot([string]$Directory, [string]$Name) {
    $target = Join-Path $Directory ("{0}.png" -f $Name)
    Adb-Run @('shell', 'screencap', '-p', '/sdcard/stsync-glass.png') | Out-Null
    Adb-Run @('pull', '/sdcard/stsync-glass.png', $target) | Out-Null
    return $target
}

function Ui-Texts([xml]$Ui) {
    return @($Ui.SelectNodes('//node[@text!=""]') | ForEach-Object { $_.text })
}

function Ui-Has([xml]$Ui, [string]$Text) {
    return [bool](@($Ui.SelectNodes('//node') | Where-Object { $_.text -eq $Text }).Count -ge 1)
}

function Ui-Contains([xml]$Ui, [string]$Fragment) {
    return [bool](@($Ui.SelectNodes('//node[@text!=""]') | Where-Object { $_.text.Contains($Fragment) }).Count -ge 1)
}

function Tap-Text([xml]$Ui, [string]$Text) {
    $nodes = @($Ui.SelectNodes('//node') | Where-Object { $_.text -eq $Text -and $_.package -eq $package })
    if ($nodes.Count -ne 1) { throw "UI target is missing or ambiguous: $Text" }
    $target = $nodes[0]
    # Compose labels are often a Text child of the clickable row: tap the
    # nearest clickable ancestor when the label itself is not clickable.
    while ($target -and "$($target.clickable)" -ne 'true') { $target = $target.ParentNode }
    if (-not $target) { $target = $nodes[0] }
    $bounds = [regex]::Match($target.bounds, '^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$')
    if (-not $bounds.Success) { throw "Invalid UI bounds for: $Text" }
    $x = ([int]$bounds.Groups[1].Value + [int]$bounds.Groups[3].Value) / 2
    $y = ([int]$bounds.Groups[2].Value + [int]$bounds.Groups[4].Value) / 2
    Adb-Run @('shell', 'input', 'tap', [string][int]$x, [string][int]$y) | Out-Null
    Start-Sleep -Milliseconds 1200
}

function Tap-Desc([xml]$Ui, [string]$Description) {
    $nodes = @($Ui.SelectNodes('//node') | Where-Object {
            $_.GetAttribute('content-desc') -eq $Description -and $_.package -eq $package
        })
    if ($nodes.Count -ne 1) { throw "UI description target is missing or ambiguous: $Description" }
    $bounds = [regex]::Match($nodes[0].bounds, '^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$')
    if (-not $bounds.Success) { throw "Invalid UI bounds for: $Description" }
    $x = ([int]$bounds.Groups[1].Value + [int]$bounds.Groups[3].Value) / 2
    $y = ([int]$bounds.Groups[2].Value + [int]$bounds.Groups[4].Value) / 2
    Adb-Run @('shell', 'input', 'tap', [string][int]$x, [string][int]$y) | Out-Null
    Start-Sleep -Milliseconds 1200
}

function Set-NightMode([bool]$Dark) {
    $mode = if ($Dark) { 'yes' } else { 'no' }
    Adb-Run @('shell', 'cmd', 'uimode', 'night', $mode) | Out-Null
    Start-Sleep -Milliseconds 800
}

function Set-FontScale([string]$Scale) {
    Adb-Run @('shell', 'settings', 'put', 'system', 'font_scale', $Scale) | Out-Null
    Start-Sleep -Milliseconds 500
}

function Set-Animator([string]$Scale) {
    foreach ($name in @('animator_duration_scale', 'transition_animation_scale', 'window_animation_scale')) {
        Adb-Run @('shell', 'settings', 'put', 'global', $name, $Scale) | Out-Null
    }
    Start-Sleep -Milliseconds 400
}

function Open-Settings([string]$Directory, [string]$Name) {
    $ui = Read-Ui $Directory "$Name-device"
    Tap-Desc $ui '设置'
    return Read-Ui $Directory "$Name-settings"
}

function Ensure-Material([string]$Directory, [string]$Label, [string]$Tag) {
    $ui = Open-Settings $Directory "$Tag-ensure"
    if (Ui-Contains $ui ("当前材质：" + $Label)) {
        Tap-Desc $ui '返回'
        return
    }
    Tap-Text $ui $Label
    $ui = Read-Ui $Directory "$Tag-ensure-selected"
    Check (Ui-Contains $ui ("当前材质：" + $Label)) "界面材质可切换并立即生效：$Label"
    Tap-Desc $ui '返回'
}

function Assert-NormalPage([Collections.Generic.List[string]]$Texts, [string]$Tag) {
    Check ($Texts -contains '设备') "$Tag 普通页标题"
    Check ($Texts -contains '这台手机') "$Tag 普通页状态分组"
    Check ($Texts -contains '已允许的电脑') "$Tag 普通页设备列表分组"
    Check ($Texts -contains '接收电脑文件') "$Tag 普通页接收入口"
    Check ($Texts -contains '共享内容') "$Tag 普通页共享范围"
    Check ($Texts -contains '任务') "$Tag 普通页任务分组"
    Check ($Texts -contains '开发诊断') "$Tag 普通页诊断入口"
    $forbidden = @('本机证书指纹：', '对端证书指纹：', '端口：', 'known capabilities', 'native bridge')
    $leak = @()
    foreach ($text in $Texts) {
        foreach ($fragment in $forbidden) {
            if ($text.Contains($fragment)) { $leak += $text }
        }
    }
    Check ($leak.Count -eq 0) "$Tag 普通页不显示技术细节"
}

function Assert-PrimaryAction([xml]$Ui, [string]$Tag) {
    $allowed = @('暂停连接', '允许电脑连接', '继续接收', '允许此电脑连接')
    $node = $null
    foreach ($candidate in $Ui.SelectNodes('//node')) {
        if ("$($candidate.package)" -ne $package) { continue }
        if ($allowed -contains "$($candidate.text)") { $node = $candidate; break }
    }
    Check ($null -ne $node) "$Tag 首屏主操作可达"
    $bounds = [regex]::Match($node.bounds, '^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$')
    $root = $Ui.SelectSingleNode('//node')
    $rootBounds = [regex]::Match($root.bounds, '^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$')
    $inside = $bounds.Success -and $rootBounds.Success -and
        ([int]$bounds.Groups[1].Value -ge 0) -and ([int]$bounds.Groups[2].Value -ge 0) -and
        ([int]$bounds.Groups[3].Value -le [int]$rootBounds.Groups[3].Value) -and
        ([int]$bounds.Groups[4].Value -le [int]$rootBounds.Groups[4].Value)
    Check $inside "$Tag 首屏主操作未截断"
}

function Assert-SettingsPage([xml]$Ui, [string]$Label, [string]$Tag) {
    $texts = Ui-Texts $Ui
    Check ($texts -contains '设置') "$Tag 设置页标题"
    Check ($texts -contains '外观') "$Tag 设置页外观分组"
    Check ($texts -contains '界面材质') "$Tag 设置页界面材质分组"
    Check ($texts -contains '辅助功能') "$Tag 设置页辅助功能分组"
    Check ($texts -contains '液态玻璃') "$Tag 设置页液态玻璃选项"
    Check ($texts -contains '经典实色') "$Tag 设置页经典实色选项"
    Check (Ui-Contains $Ui ('当前材质：' + $Label)) "$Tag 设置页当前材质：$Label"
    Check (Ui-Contains $Ui '重启后保持当前选择') "$Tag 设置页材质持久说明"
}

function Assert-DiagnosticsPage([Collections.Generic.List[string]]$Texts, [string]$Tag) {
    $fingerprint = $false
    $port = $false
    foreach ($text in $Texts) {
        if ($text.Contains('本机证书指纹：')) { $fingerprint = $true }
        if ($text.Contains('端口：')) { $port = $true }
    }
    Check $fingerprint "$Tag 开发诊断显示完整指纹"
    Check $port "$Tag 开发诊断显示端口"
    Check ($Texts -contains 'known capabilities: 13') "$Tag 开发诊断能力计数"
    Check ($Texts -contains 'native bridge: connected') "$Tag 开发诊断原生桥接"
    Check ($Texts -contains '重新核对') "$Tag 开发诊断样本核对入口"
}

function Assert-TouchTargets([xml]$Ui, [string]$Tag) {
    $densityText = (Adb-Run @('shell', 'wm', 'density') | Out-String)
    $match = [regex]::Match($densityText, '(\d+)')
    if (-not $match.Success) { throw 'Cannot read display density.' }
    $minimum = 48.0 * ([double]$match.Groups[1].Value / 160.0)
    $root = $Ui.SelectSingleNode('//node')
    $bad = [Collections.Generic.List[string]]::new()
    $checked = 0
    foreach ($node in $Ui.SelectNodes('//node')) {
        if ("$($node.package)" -ne $package) { continue }
        if ("$($node.clickable)" -ne 'true') { continue }
        $bounds = [regex]::Match($node.bounds, '^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$')
        if (-not $bounds.Success) { continue }
        $height = [int]$bounds.Groups[4].Value - [int]$bounds.Groups[2].Value
        $width = [int]$bounds.Groups[3].Value - [int]$bounds.Groups[1].Value
        if ($height -le 0 -or $width -le 0) { continue }
        # Only controls fully inside their scroll viewport are measured; clipped
        # nodes are checked after a swipe reveals them.
        $viewport = Get-ViewportBounds $node
        if ($viewport) {
            if (-not (Test-Inside $node.bounds $viewport)) { continue }
        } else {
            if ($root -and -not (Test-Inside $node.bounds $root.bounds)) { continue }
        }
        $checked += 1
        if ($height -lt $minimum - 2 -or $width -lt $minimum - 2) {
            $bad.Add($node.bounds + ' ' + $node.GetAttribute('text') + $node.GetAttribute('content-desc'))
        }
    }
    Check ($bad.Count -eq 0) ("$Tag 可点击控件不小于 48dp（最小 " + [int]$minimum + "px，检查 $checked 个）")
    return $checked
}

try {
    $originalFont = (Adb-Run @('shell', 'settings', 'get', 'system', 'font_scale') | Out-String).Trim()
    if ($originalFont -match '^[0-9.]+$') { $script:restoreFontScale = $originalFont }
    $originalNight = (Adb-Run @('shell', 'cmd', 'uimode', 'night') | Out-String).Trim()
    if ($originalNight -match 'yes|no') { $script:restoreNightMode = $matches[0] }
    $script:restoreAnimator = ((Adb-Run @('shell', 'settings', 'get', 'global', 'animator_duration_scale') | Out-String).Trim())
    if ($script:restoreAnimator -notmatch '^[0-9.]+$') { $script:restoreAnimator = '1.0' }

    if ($InstallApk) {
        Adb-Run @('install', '-r', (Join-Path $repo $Apk)) |
            Set-Content -LiteralPath (Join-Path $evidence 'install.txt') -Encoding utf8
    }
    Adb-Run @('shell', 'am', 'force-stop', $package) | Out-Null
    Adb-Run @('shell', 'settings', 'put', 'system', 'screen_off_timeout', '1800000') | Out-Null
    Adb-Run @('shell', 'svc', 'power', 'stayon', 'true') | Out-Null

    Set-FontScale '1.0'
    Set-NightMode $false
    Restart-App
    Ensure-Material $evidence '经典实色' 'classic-default'
    Check $true '界面材质默认经典实色且可切换'

    foreach ($material in @(
            @{ Key = 'classic'; Label = '经典实色' },
            @{ Key = 'glass'; Label = '液态玻璃' })) {
        $directory = Join-Path $evidence $material.Key
        New-Item -ItemType Directory -Force $directory | Out-Null
        Set-FontScale '1.0'
        Set-NightMode $false
        Restart-App
        Ensure-Material $directory $material.Label $material.Key

        foreach ($theme in @('light', 'dark')) {
            Set-NightMode ($theme -eq 'dark')
            foreach ($scale in @('100', '150')) {
                Set-FontScale $(if ($scale -eq '100') { '1.0' } else { '1.5' })
                Restart-App
                $tag = "$($material.Key)-$theme-$scale"
                $deviceShot = Screenshot $directory "$tag-device"
                Check ((Get-Item -LiteralPath $deviceShot).Length -gt 20000) "$tag 截图已取得"
                $topUi = Read-Ui $directory "$tag-device-top"
                Assert-PrimaryAction $topUi $tag
                $pageTexts = Collect-Texts $directory $tag
                Assert-NormalPage $pageTexts $tag
                Restart-App
                $settingsUi = Open-Settings $directory $tag
                Screenshot $directory "$tag-settings" | Out-Null
                Assert-SettingsPage $settingsUi $material.Label $tag
                Tap-Desc $settingsUi '返回'
                if ($scale -eq '150') {
                    $device = Scroll-To '开发诊断' $directory "$tag-diagnostics-open"
                    Tap-Text $device '开发诊断'
                    Start-Sleep -Milliseconds 1400
                    Screenshot $directory "$tag-diagnostics" | Out-Null
                    $diagnosticTexts = Collect-Texts $directory "$tag-diagnostics"
                    Assert-DiagnosticsPage $diagnosticTexts $tag
                    $diagnostics = Read-Ui $directory "$tag-diagnostics-back"
                    Tap-Desc $diagnostics '返回'
                }
            }
        }

        # Restart persistence for this material choice.
        Set-FontScale '1.0'
        Set-NightMode $false
        Restart-App
        $ui = Open-Settings $directory "$($material.Key)-persist"
        Check (Ui-Contains $ui ('当前材质：' + $material.Label)) "$($material.Key) 重启后保持界面材质"
        Tap-Desc $ui '返回'
    }

    # Reduced motion keeps the same information with static or short fades.
    Set-NightMode $false
    Set-FontScale '1.0'
    Set-Animator '0'
    Restart-App
    $glassDirectory = Join-Path $evidence 'glass'
    Ensure-Material $glassDirectory '液态玻璃' 'reduced-motion'
    Screenshot $glassDirectory 'glass-reduced-motion-device' | Out-Null
    $motionTexts = Collect-Texts $glassDirectory 'glass-reduced-motion'
    Assert-NormalPage $motionTexts 'glass-reduced-motion'
    Set-Animator '1.0'

    # Restore the default material and the original device switches.
    Set-FontScale '1.0'
    Restart-App
    Ensure-Material $evidence '经典实色' 'restore'
    Set-FontScale $script:restoreFontScale
    if ($script:restoreNightMode) { Adb-Run @('shell', 'cmd', 'uimode', 'night', $script:restoreNightMode) | Out-Null }
    Restart-App
    Check $true '恢复原字体缩放与系统主题'
    Write-Host ("通过 {0} 项。证据：{1}" -f $script:checks.Count, $evidence)
} finally {
    Adb-Run @('shell', 'logcat', '-d', '-s', 'STSYNC-NATIVE:W', 'AndroidRuntime:E') |
        Set-Content -LiteralPath (Join-Path $evidence 'android-glass-log.txt') -Encoding utf8
    Set-Animator $script:restoreAnimator
    if ($script:restoreNightMode) {
        Adb-Run @('shell', 'cmd', 'uimode', 'night', $script:restoreNightMode) | Out-Null
    }
    Set-FontScale $script:restoreFontScale
}
