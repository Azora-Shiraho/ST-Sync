#Requires -Version 7.0
# Foreground Android/Windows interoperability acceptance on a dedicated identity.
# Requires an unlocked phone with ST-Sync network access allowed. Uses ADB only
# for development installation, UI operation and evidence collection.
# Example: ./tools/android/acceptance-native-android.ps1 -Serial 505d3612 -PhoneAddress 192.168.0.125
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Serial,
    [Parameter(Mandatory)][string]$PhoneAddress,
    [string]$EvidenceRoot = 'build/evidence/android-native',
    [string]$Adb = 'D:/Android/Sdk/platform-tools/adb.exe',
    [switch]$InstallApk,
    [switch]$ExerciseNetworkSwitch
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$evidence = [IO.Path]::GetFullPath((Join-Path $repo $EvidenceRoot))
if (-not $evidence.StartsWith((Join-Path $repo 'build') + [IO.Path]::DirectorySeparatorChar,
    [StringComparison]::OrdinalIgnoreCase)) { throw 'EvidenceRoot must be inside repository build.' }
if (Test-Path -LiteralPath $evidence) { throw 'Use a fresh evidence directory.' }
New-Item -ItemType Directory $evidence | Out-Null
$probe = Join-Path $repo 'build/strict-p3/apps/desktop/tools/stsync_native_probe.exe'
$identity = Join-Path $evidence 'windows.identity'
$savedPath = $env:PATH
$env:PATH = 'D:/Qt/6.11.2/msvc2022_64/bin;' + $env:PATH
$script:checks = [Collections.Generic.List[string]]::new()
$script:processes = [Collections.Generic.List[Diagnostics.Process]]::new()
$script:snapshot = 0
$script:restoreWifi = $false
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
function Read-Ui {
    $script:snapshot++
    Adb-Run @('shell','uiautomator','dump','/sdcard/stsync-acceptance.xml') | Out-Null
    $path = Join-Path $evidence ("ui-{0:d3}.xml" -f $script:snapshot)
    Adb-Run @('pull','/sdcard/stsync-acceptance.xml',$path) | Out-Null
    return [xml](Get-Content -LiteralPath $path -Raw)
}
function Tap-Text([xml]$Ui, [string]$Text) {
    $nodes = @($Ui.SelectNodes('//node') | Where-Object { $_.text -eq $Text -and $_.package -eq 'stsync.android' })
    if ($nodes.Count -ne 1) { throw "UI target is missing or ambiguous: $Text" }
    $bounds = [regex]::Match($nodes[0].bounds, '^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$')
    if (-not $bounds.Success) { throw 'Invalid UI bounds.' }
    $x = ([int]$bounds.Groups[1].Value + [int]$bounds.Groups[3].Value) / 2
    $y = ([int]$bounds.Groups[2].Value + [int]$bounds.Groups[4].Value) / 2
    Adb-Run @('shell','input','tap',[string][int]$x,[string][int]$y) | Out-Null
}
function Launch-Node {
    Adb-Run @('shell','am','force-stop','stsync.android') | Out-Null
    Adb-Run @('shell','am','start','-W','-n','stsync.android/.MainActivity','--ez','stsync.diagnostics','true') | Out-Null
    $ui = Read-Ui
    Tap-Text $ui '启动原生验证节点'
    for ($i = 0; $i -lt 5; $i++) {
        $ui = Read-Ui
        $texts = @($ui.SelectNodes('//node[@text!=""]') | ForEach-Object { $_.text }) -join "`n"
        $portMatch = [regex]::Match($texts, '端口：(\d+)')
        $pinMatch = [regex]::Match($texts, '本机证书指纹：([a-f0-9]{64})')
        if ($portMatch.Success -and $pinMatch.Success) {
            return @{ Port = $portMatch.Groups[1].Value; Pin = $pinMatch.Groups[1].Value }
        }
    }
    throw 'Android node did not start; inspect UI snapshots and network policy.'
}
function Start-Probe([string[]]$Arguments) {
    $info = [Diagnostics.ProcessStartInfo]::new($probe)
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = [Text.Encoding]::UTF8
    $info.StandardErrorEncoding = [Text.Encoding]::UTF8
    foreach ($arg in $Arguments) { $info.ArgumentList.Add($arg) }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    [void]$process.Start()
    $script:processes.Add($process)
    return @{ Process = $process; Out = $process.StandardOutput.ReadToEndAsync(); Err = $process.StandardError.ReadToEndAsync() }
}
function Finish-Probe($Run, [string]$Name, [bool]$Success) {
    if (-not $Run.Process.WaitForExit(65000)) { throw "Probe timeout: $Name" }
    $output = $Run.Out.GetAwaiter().GetResult() + $Run.Err.GetAwaiter().GetResult()
    $output | Set-Content -LiteralPath (Join-Path $evidence "$Name.txt") -Encoding utf8
    Check (($Run.Process.ExitCode -eq 0) -eq $Success) $Name
    return $output
}
function Connect-Probe([string]$Name, [string]$Confirmation = '', [bool]$Success = $true, [string]$Pin = '') {
    if (-not $Pin) { $Pin = $script:node.Pin }
    $run = Start-Probe @('--connect',$identity,$PhoneAddress,$script:node.Port,$Pin)
    if ($Confirmation) {
        $ui = Read-Ui
        $texts = @($ui.SelectNodes('//node[@text!=""]') | ForEach-Object { $_.text }) -join "`n"
        Check ($texts.Contains("对端证书指纹：$script:windowsPin")) "$Name 指纹核对"
        Tap-Text $ui $Confirmation
    }
    Finish-Probe $run $Name $Success | Out-Null
}
try {
    if ($InstallApk) {
        Adb-Run @('install','-r',(Join-Path $repo 'apps/android/app/build/outputs/apk/debug/app-debug.apk')) |
            Set-Content (Join-Path $evidence 'install.txt')
    }
    $identityText = & $probe --identity $identity
    Check ($LASTEXITCODE -eq 0) '专用 Windows 身份生成'
    $identityText | Set-Content (Join-Path $evidence 'windows-identity.txt')
    $script:windowsPin = [regex]::Match(($identityText -join "`n"), '本机证书指纹：([a-f0-9]{64})').Groups[1].Value
    $windowsId = [regex]::Match(($identityText -join "`n"), '设备身份：([a-f0-9]{64})').Groups[1].Value
    $script:node = Launch-Node
    $originalPin = $script:node.Pin
    $report = Adb-Run @('shell','run-as','stsync.android','cat','files/on-device-check.txt')
    $report | Set-Content (Join-Path $evidence 'on-device-check.txt')
    Check (($report -join "`n") -match 'total: (?<count>\d+), passed: \k<count>, failed: 0' -and [int]$matches['count'] -ge 327) '当前共享样本设备侧全部通过'
    Connect-Probe '错误指纹被拒绝' '' $false ('0' * 64)
    Connect-Probe '手机拒绝首次配对' '拒绝配对' $false
    Connect-Probe '跨端 TLS 双方确认和探测' '确认配对'
    Connect-Probe '持久配对免重复确认重连'
    $denied = Start-Probe @('--manifest',$identity,$PhoneAddress,$script:node.Port,$script:node.Pin)
    Finish-Probe $denied '已连接设备未获目录授权时拒绝读取' $false | Out-Null
    $identityText = & $probe --identity $identity
    $peerId = [regex]::Match(($identityText -join "`n"), '对端设备：([a-f0-9]{64})').Groups[1].Value
    Check ($peerId.Length -eq 64) 'Windows 配对回执可重读'
    $script:node = Launch-Node
    Check ($script:node.Pin -eq $originalPin) 'Android 进程重启保持 Keystore 身份'
    Connect-Probe 'Android 重启及监听端口变化后认证重连'
    & $probe --forget $identity $peerId
    Check ($LASTEXITCODE -eq 0) '电脑端撤销配对'
    $run = Start-Probe @('--connect-unconfirmed',$identity,$PhoneAddress,$script:node.Port,$script:node.Pin)
    Check (-not $run.Process.WaitForExit(3000)) '单方缺失回执时未确认会话保持等待'
    $run.Process.Kill(); $run.Process.WaitForExit()
    $identityText = & $probe --identity $identity
    Check (($identityText -join "`n").Contains('配对数量：0')) '确认丢失不写入电脑配对回执'
    Connect-Probe '电脑单方回执丢失后重新确认'
    $ui = Read-Ui
    Tap-Text $ui ('撤销配对 ' + $windowsId.Substring(0,12))
    $script:node = Launch-Node
    Connect-Probe '手机撤销后拒绝旧回执自动授权' '拒绝配对' $false
    Connect-Probe '手机撤销后双方重新配对' '确认配对'
    if ($ExerciseNetworkSwitch) {
        $wifi = (Adb-Run @('shell','settings','get','global','wifi_on')) -join ''
        if ($wifi.Trim() -ne '1') { throw 'Network switch acceptance requires Wi-Fi initially enabled.' }
        $run = Start-Probe @('--monitor',$identity,$PhoneAddress,$script:node.Port,$script:node.Pin)
        Check (-not $run.Process.WaitForExit(3000)) '切网前认证会话持续探测'
        $script:restoreWifi = $true
        Adb-Run @('shell','svc','wifi','disable') | Out-Null
        $output = Finish-Probe $run 'Wi-Fi 断开后会话失效' $false
        Check ($output.Contains('原生身份、双方确认与会话探测完成。')) '断网前已取得真实探测应答'
        Adb-Run @('shell','svc','wifi','enable') | Out-Null
        $restored = $false
        for ($i = 0; $i -lt 30; $i++) {
            $addresses = (Adb-Run @('shell','ip','-4','addr','show','wlan0')) -join "`n"
            if ($addresses.Contains("inet $PhoneAddress/")) { $restored = $true; break }
            Start-Sleep -Milliseconds 500
        }
        Check $restored 'Wi-Fi 恢复到指定测试网络'
        $script:restoreWifi = $false
        # An assigned address does not imply the route and TLS listener are
        # immediately ready. Keep each failed attempt as evidence and retry
        # within a fixed budget, always creating a fresh authenticated session.
        $reconnected = $false
        for ($attempt = 1; $attempt -le 3; $attempt++) {
            $retry = Start-Probe @('--connect',$identity,$PhoneAddress,$script:node.Port,$script:node.Pin)
            if (-not $retry.Process.WaitForExit(20000)) { $retry.Process.Kill(); $retry.Process.WaitForExit() }
            $retryOutput = $retry.Out.GetAwaiter().GetResult() + $retry.Err.GetAwaiter().GetResult()
            $retryOutput | Set-Content (Join-Path $evidence "network-reconnect-$attempt.txt")
            "attempt=$attempt exit=$($retry.Process.ExitCode)" | Add-Content (Join-Path $evidence 'network-reconnect-attempts.txt')
            if ($retry.Process.ExitCode -eq 0) { $reconnected = $true; break }
            Start-Sleep -Milliseconds 500
        }
        Check $reconnected '网络恢复后有限重试保持身份并重新认证'
    }
    $discovery = Start-Probe @('--discover')
    if (-not $discovery.Process.WaitForExit(20000)) { throw 'Discovery timeout.' }
    $found = $discovery.Out.GetAwaiter().GetResult()
    $found | Set-Content (Join-Path $evidence 'discovery.txt')
    $discoveryOk = $discovery.Process.ExitCode -eq 0 -and $found.Contains("$PhoneAddress $($script:node.Port)")
    "实际发现：$discoveryOk" | Set-Content (Join-Path $evidence 'discovery-result.txt')
    Check $discoveryOk 'NSD 实际发现地址与当前监听端口一致'
    Adb-Run @('shell','screencap','-p','/sdcard/stsync-acceptance.png') | Out-Null
    Adb-Run @('pull','/sdcard/stsync-acceptance.png',(Join-Path $evidence 'phone.png')) | Out-Null
    $ui = Read-Ui
    Tap-Text $ui ('撤销配对 ' + $windowsId.Substring(0,12))
    & $probe --forget $identity $peerId
    Check ($LASTEXITCODE -eq 0) '清理双方专用测试配对并保留设备身份'
    Write-Host ("通过 {0} 项；实际发现 {1}。证据：{2}" -f $script:checks.Count,$discoveryOk,$evidence)
} finally {
    if ($script:restoreWifi) { Adb-Run @('shell','svc','wifi','enable') | Out-Null }
    foreach ($process in $script:processes) { if (-not $process.HasExited) { $process.Kill(); $process.WaitForExit() } }
    Adb-Run @('shell','logcat','-d','-s','STSYNC-NATIVE:W') |
        Set-Content (Join-Path $evidence 'android-native-log.txt')
    $env:PATH = $savedPath
}
