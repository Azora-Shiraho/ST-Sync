#Requires -Version 7.0
# Phone acceptance for protocol section 14: the Windows probe serves a dedicated
# shared directory, the phone reads the manifest, receives and verifies staged
# content, then the run interrupts the phone process and (optionally) the network
# to prove the task records and retry path. Everything lives under repository
# build: dedicated identity, sample directory, share, task store and the
# application private staging area. ADB is used for development verification only.
# Example:
#   pwsh -File tools/android/acceptance-native-push.ps1 -Serial 505d3612 -PhoneAddress 192.168.0.125 -InstallApk
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Serial,
    [Parameter(Mandatory)][string]$PhoneAddress,
    [string]$Pin = "",
    [int]$Port = 0,
    [string]$EvidenceRoot = "build/evidence/android-push-20261019",
    [string]$BuildDir = "build/agent-transfer",
    [string]$Adb = "D:/Android/Sdk/platform-tools/adb.exe",
    [string]$Package = "stsync.android",
    [switch]$AdbForward,
    [int]$LargeFileMiB = 32,
    [string]$RunLabel = "run1",
    [int]$ProbeHoldSeconds = 300,
    [switch]$InstallApk,
    [switch]$ExerciseNetworkSwitch,
    [switch]$ExerciseActiveCancel,
    [switch]$MaterialFixtures,
    [switch]$SettingsOnly,
    [string]$SettingsFixturePath = '',
    [switch]$SkipRecovery,
    [switch]$AppendEvidence,
    [switch]$ResetPhoneStaging,
    [switch]$RecoveryOnly,
    [switch]$RecoveryFinal
)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "../..")).Path
$evidence = [IO.Path]::GetFullPath((Join-Path $repo $EvidenceRoot))
$buildPrefix = (Join-Path $repo "build") + [IO.Path]::DirectorySeparatorChar
if (-not $evidence.StartsWith($buildPrefix, [StringComparison]::OrdinalIgnoreCase)) { throw "EvidenceRoot must be inside repository build." }
if ((Test-Path -LiteralPath $evidence) -and -not $AppendEvidence) { throw "Use a fresh evidence directory." }
New-Item -ItemType Directory -Force $evidence | Out-Null
$probe = Join-Path $repo ($BuildDir + "/apps/desktop/tools/stsync_native_probe.exe")
if (-not (Test-Path -LiteralPath $probe)) { throw "Missing probe: $probe" }
$identity = Join-Path $evidence "windows.identity"
$sampleRoot = Join-Path $evidence "share-sample"
$taskStore = Join-Path $evidence "tasks"
$taskStoreQuery = Join-Path $evidence "tasks-query"
$savedPath = $env:PATH
$checks = [Collections.Generic.List[string]]::new()
$processes = [Collections.Generic.List[Diagnostics.Process]]::new()
$script:snapshot = 0
# Per-invocation shell-owned files avoid collisions and shared-storage permissions.
$script:remoteEvidence = "/data/local/tmp/stsync-push-" + [guid]::NewGuid().ToString("N")
$script:restoreWifi = $false
$script:ForwardedLocalPort = 0
$script:RemotePort = 0
function Check([bool]$Ok, [string]$Name) {
    $line = $(if ($Ok) { "[通过] " } else { "[失败] " }) + $Name
    $checks.Add($line)
    $checks | Set-Content -LiteralPath (Join-Path $evidence ("checks-" + $RunLabel + ".txt")) -Encoding utf8
    $checks | Set-Content -LiteralPath (Join-Path $evidence "checks.txt") -Encoding utf8
    Write-Host $line
    if (-not $Ok) { throw $Name }
}
function Adb-Run([string[]]$Arguments) {
    $result = & $Adb -s $Serial @Arguments 2>&1
    if ($LASTEXITCODE -ne 0) { throw ("adb " + ($Arguments -join " ") + " failed: " + (($result | Out-String).Trim())) }
    return $result
}
function Start-App {
    & $Adb -s $Serial shell am force-stop $Package 2>&1 | Out-Null
    $activity = if ($Package -eq "stsync.android") { $Package + "/.MainActivity" }
        else { $Package + "/stsync.android.MainActivity" }
    Adb-Run @("shell", "am", "start", "-W", "-n", $activity) | Out-Null
    Start-Sleep -Milliseconds 900
    Tap-Text "设备" 20
}
function Read-Ui {
    $script:snapshot++
    Adb-Run @("shell", "uiautomator", "dump", ($script:remoteEvidence + ".xml")) | Out-Null
    $path = Join-Path $evidence ("ui-" + $RunLabel + "-{0:d3}.xml" -f $script:snapshot)
    Adb-Run @("pull", ($script:remoteEvidence + ".xml"), $path) | Out-Null
    return [xml](Get-Content -LiteralPath $path -Raw)
}
function Ui-Texts([xml]$Ui) { return @($Ui.SelectNodes("//node[@text!='']") | ForEach-Object { $_.text }) }
function Ui-Has([xml]$Ui, [string]$Pattern) { foreach ($text in (Ui-Texts $Ui)) { if ($text -like $Pattern) { return $true } } return $false }
function Find-Node([xml]$Ui, [string]$Text) {
    $nodes = @($Ui.SelectNodes("//node") | Where-Object { $_.text -eq $Text -and $_.package -eq $Package })
    if ($nodes.Count -eq 0) { return $null }
    return $nodes[0]
}
function Find-DescriptionNode([xml]$Ui, [string]$Description) {
    $nodes = @($Ui.SelectNodes("//node") | Where-Object { $_.'content-desc' -eq $Description -and $_.package -eq $Package })
    if ($nodes.Count -eq 0) { return $null }
    return $nodes[0]
}
function Tap-Node($Node) {
    $bounds = [regex]::Match($Node.bounds, "^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$")
    if (-not $bounds.Success) { throw "Invalid UI bounds." }
    $tapX = ([int]$bounds.Groups[1].Value + [int]$bounds.Groups[3].Value) / 2
    $tapY = ([int]$bounds.Groups[2].Value + [int]$bounds.Groups[4].Value) / 2
    Adb-Run @("shell", "input", "tap", [string][int]$tapX, [string][int]$tapY) | Out-Null
    Start-Sleep -Milliseconds 350
}
function Scroll-Down { Adb-Run @("shell", "input", "swipe", "540", "1700", "540", "700", "250") | Out-Null; Start-Sleep -Milliseconds 300 }
function Scroll-Up { Adb-Run @("shell", "input", "swipe", "540", "700", "540", "1700", "250") | Out-Null; Start-Sleep -Milliseconds 300 }
function Scroll-DiagnosticsDown { Adb-Run @("shell", "input", "swipe", "540", "1400", "540", "900", "250") | Out-Null; Start-Sleep -Milliseconds 300 }
function Scroll-DiagnosticsUp { Adb-Run @("shell", "input", "swipe", "540", "900", "540", "1400", "250") | Out-Null; Start-Sleep -Milliseconds 300 }
function Find-LastNode([xml]$Ui, [string]$Text) {
    $nodes = @($Ui.SelectNodes("//node") | Where-Object { $_.text -eq $Text -and $_.package -eq $Package -and $_.enabled -ne "false" })
    if ($nodes.Count -eq 0) { return $null }
    return $nodes[$nodes.Count - 1]
}
function Tap-Text([string]$Text, [int]$TimeoutSeconds = 30) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    $swipes = 0
    while ((Get-Date) -lt $deadline) {
        $ui = Read-Ui
        # Compose exposes section titles and buttons as separate text nodes with the
        # same label; the actionable control is laid out after its title.
        $node = Find-LastNode $ui $Text
        if ($null -ne $node) {
            Tap-Node $node
            return
        }
        if ($swipes -lt 4) { $swipes++; Scroll-Down } else { Start-Sleep -Milliseconds 500 }
    }
    throw ("UI target is missing: " + $Text)
}
function Wait-Text([string]$Pattern, [int]$TimeoutSeconds = 40) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ((Get-Date) -lt $deadline) {
        $ui = Read-Ui
        if (Ui-Has $ui $Pattern) { return $ui }
        Start-Sleep -Milliseconds 600
    }
    throw ("UI text not reached: " + $Pattern)
}
function Wait-OptionalText([string]$Pattern, [int]$TimeoutSeconds = 20) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ((Get-Date) -lt $deadline) {
        $ui = Read-Ui
        if (Ui-Has $ui $Pattern) { return $ui }
        Start-Sleep -Milliseconds 500
    }
    return $null
}
function Wait-UiRegex([string]$Pattern, [int]$TimeoutSeconds = 60) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ((Get-Date) -lt $deadline) {
        $ui = Read-Ui
        $texts = (Ui-Texts $ui) -join [Environment]::NewLine
        if ($texts -match $Pattern) { return $texts }
        Start-Sleep -Milliseconds 700
    }
    return ""
}
function Read-Diagnostics {
    $ui = Read-Ui
    $texts = (Ui-Texts $ui) -join [Environment]::NewLine
    $pinMatch = [regex]::Match($texts, "本机证书指纹：([a-f0-9]{64})")
    $portMatch = [regex]::Match($texts, "端口：\s*(\d+)")
    if (-not $pinMatch.Success) {
        if (Ui-Has $ui "*设备*") {
            Tap-Text "设置"
            $null = Wait-Text "*帮助与关于*"
            Tap-Text "帮助与关于"
        }
        $null = Wait-Text "*开发诊断*"
        Tap-Text "开发诊断"
        $all = ""
        for ($attempt = 0; $attempt -lt 8; $attempt++) {
            $ui = Read-Ui
            $all += (((Ui-Texts $ui) -join [Environment]::NewLine) + [Environment]::NewLine)
            $pinMatch = [regex]::Match($all, "本机证书指纹：([a-f0-9]{64})")
            $portMatch = [regex]::Match($all, "端口：\s*(\d+)")
            if ($pinMatch.Success -and $portMatch.Success) { break }
            Start-Sleep -Milliseconds 350
        }
        for ($scroll = 0; $scroll -lt 12 -and -not ($pinMatch.Success -and $portMatch.Success); $scroll++) {
            if ($pinMatch.Success) { Scroll-DiagnosticsUp } else { Scroll-DiagnosticsDown }
            $ui = Read-Ui
            $all += (((Ui-Texts $ui) -join [Environment]::NewLine) + [Environment]::NewLine)
            $pinMatch = [regex]::Match($all, "本机证书指纹：([a-f0-9]{64})")
            $portMatch = [regex]::Match($all, "端口：\s*(\d+)")
        }
    }
    if (-not $pinMatch.Success) { throw "Android diagnostics did not report the certificate fingerprint." }
    Adb-Run @("shell", "input", "keyevent", "4") | Out-Null
    Start-Sleep -Milliseconds 500
    Adb-Run @("shell", "input", "keyevent", "4") | Out-Null
    Start-Sleep -Milliseconds 500
    Tap-Text "设备"
    $port = 0
    if ($portMatch.Success) { $port = [int]$portMatch.Groups[1].Value }
    return @{ Pin = $pinMatch.Groups[1].Value; Port = $port }
}
function Resolve-DiscoveredPort {
    # Some builds do not render the ephemeral port in diagnostics; the node always
    # publishes it through NSD, so the probe discovery result is the fallback.
    $run = Start-Probe @("--discover")
    $result = Finish-Probe $run ("discovery-" + $RunLabel + "-" + $script:snapshot) 30000
    foreach ($line in ($result.Text -split "`r?`n")) {
        $match = [regex]::Match($line, "([0-9]{1,3}(?:\.[0-9]{1,3}){3})\s+(\d+)\s*$")
        if ($match.Success -and $match.Groups[1].Value -eq $PhoneAddress) { return [int]$match.Groups[2].Value }
    }
    return 0
}
function Start-Listener {
    $ui = Read-Ui
    if (Ui-Has $ui "*已暂停*") {
        $menu = Find-DescriptionNode $ui "连接管理"
        if ($null -eq $menu) { throw "Connection management control is missing." }
        Tap-Node $menu
        $null = Wait-Text "*允许电脑连接*" 10
        Tap-Text "允许电脑连接" 10
    }
    $null = Wait-Text "*等待电脑*" 25
    # Every listener start takes a fresh ephemeral port; refresh the endpoint the
    # probe must dial instead of reusing the first round port.
    $diagnostics = Read-Diagnostics
    $script:Pin = $diagnostics.Pin
    $resolvedPort = $diagnostics.Port
    if ($resolvedPort -le 0) { $resolvedPort = Resolve-DiscoveredPort }
    if ($resolvedPort -le 0) { throw "Phone listener port discovery failed." }
    $script:RemotePort = $resolvedPort
    if ($AdbForward) {
        if ($PhoneAddress -notin @("127.0.0.1", "localhost")) {
            throw "ADB forwarding requires PhoneAddress 127.0.0.1 or localhost."
        }
        if ($script:ForwardedLocalPort -gt 0) {
            & $Adb -s $Serial forward --remove ("tcp:" + $script:ForwardedLocalPort) 2>&1 | Out-Null
        }
        $forwardResult = & $Adb -s $Serial forward tcp:0 ("tcp:" + $resolvedPort) 2>&1
        if ($LASTEXITCODE -ne 0 -or ($forwardResult -join "").Trim() -notmatch '^\d+$') {
            throw ("Could not create ADB TCP forward: " + (($forwardResult | Out-String).Trim()))
        }
        $script:ForwardedLocalPort = [int](($forwardResult -join "").Trim())
        $script:Port = $script:ForwardedLocalPort
    } else {
        $script:Port = $resolvedPort
    }
    $script:shareArgs = @("--share", $identity, $PhoneAddress, [string]$script:Port, $script:Pin, $sampleRoot, $taskStore, [string]$ProbeHoldSeconds)
}
function Start-Probe([string[]]$Arguments) {
    $info = [Diagnostics.ProcessStartInfo]::new($probe)
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = [Text.Encoding]::UTF8
    $info.StandardErrorEncoding = [Text.Encoding]::UTF8
    $codePath = Join-Path $evidence ("pairing-code-" + [guid]::NewGuid().ToString("N") + ".txt")
    $info.Environment["STSYNC_PROBE_CONFIRMATION_CODE_FILE"] = $codePath
    foreach ($argument in $Arguments) { $info.ArgumentList.Add($argument) }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    [void]$process.Start()
    $processes.Add($process)
    return @{ Process = $process; Out = $process.StandardOutput.ReadToEndAsync(); Err = $process.StandardError.ReadToEndAsync(); CodePath = $codePath }
}
function Probe-Text($Run) { return ($Run.Out.GetAwaiter().GetResult() + $Run.Err.GetAwaiter().GetResult()) }
function Finish-Probe($Run, [string]$Name, [int]$TimeoutMs = 240000) {
    if (-not $Run.Process.WaitForExit($TimeoutMs)) { $Run.Process.Kill(); $Run.Process.WaitForExit() }
    $text = Probe-Text $Run
    $text | Set-Content -LiteralPath (Join-Path $evidence ($Name + ".txt")) -Encoding utf8
    return @{ Exit = $Run.Process.ExitCode; Text = $text }
}
function Stop-Probe($Run, [string]$Name) {
    if (-not $Run.Process.HasExited) { $Run.Process.Kill(); $Run.Process.WaitForExit() }
    $text = Probe-Text $Run
    $text | Set-Content -LiteralPath (Join-Path $evidence ($Name + ".txt")) -Encoding utf8
    return @{ Exit = $Run.Process.ExitCode; Text = $text }
}
function Approve-IfPending($Run) {
    $ui = Wait-OptionalText "*连接请求*" 20
    if ($null -eq $ui) {
        $ui = Read-Ui
        if (Ui-Has $ui "*已连接*") { return }
        throw "The Android pairing request did not appear."
    }
    $deadline = (Get-Date).AddSeconds(20)
    $computerCode = ""
    while ((Get-Date) -lt $deadline -and -not (Test-Path -LiteralPath $Run.CodePath)) { Start-Sleep -Milliseconds 150 }
    if (Test-Path -LiteralPath $Run.CodePath) {
        $computerCode = ((Get-Content -LiteralPath $Run.CodePath -Raw) -replace "\s", "").ToUpperInvariant()
    }
    $phoneGroups = @($ui.SelectNodes("//node[@text!='']") | ForEach-Object {
        $bounds = [regex]::Match($_.bounds, "^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$")
        $group = ($_.text -replace "\s", "").ToUpperInvariant()
        if ($bounds.Success -and [int]$bounds.Groups[2].Value -ge 650 -and
            [int]$bounds.Groups[2].Value -le 1200 -and $group -match "^[0-9A-F]{4}$") { $group }
    })
    $phoneCode = ($phoneGroups -join "")
    if ($computerCode -notmatch "^[0-9A-F]{12}$" -or $phoneCode -ne $computerCode) {
        Tap-Text "取消" 10
        throw "Pairing confirmation codes did not match; the request was rejected."
    }
    Check $true "电脑与手机显示的配对确认码一致"
    Tap-Text "允许" 20
    $null = Wait-Text "*已连接*" 45
}
function Find-ReceiveText([string]$Pattern, [int]$TimeoutSeconds = 30) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    $swipes = 0
    while ((Get-Date) -lt $deadline) {
        $ui = Read-Ui
        $matches = @($ui.SelectNodes("//node") | Where-Object {
            $_.package -eq $Package -and $_.text -like $Pattern -and $_.enabled -ne "false"
        })
        if ($matches.Count -gt 1) { throw ("Ambiguous receive navigation target: " + $Pattern) }
        if ($matches.Count -eq 1) { return $matches[0] }
        # Derive gestures from the app's scroll container, not a fixed phone size.
        $containers = @($ui.SelectNodes("//node") | Where-Object {
            $_.package -eq $Package -and $_.scrollable -eq "true" -and $_.enabled -ne "false"
        })
        if ($containers.Count -gt 1) { throw "Ambiguous receive navigation scroll container." }
        if ($swipes -lt 12 -and $containers.Count -eq 1) {
            $bounds = [regex]::Match($containers[0].bounds, "^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$")
            if (-not $bounds.Success) { throw "Invalid receive navigation scroll bounds." }
            $left = [int]$bounds.Groups[1].Value
            $top = [int]$bounds.Groups[2].Value
            $width = [int]$bounds.Groups[3].Value - $left
            $height = [int]$bounds.Groups[4].Value - $top
            if ($width -le 0 -or $height -le 0) { throw "Empty receive navigation scroll bounds." }
            $x = [string][int]($left + $width / 2)
            $from = [string][int]($top + $height * 0.8)
            $to = [string][int]($top + $height * 0.2)
            Adb-Run @("shell", "input", "swipe", $x, $from, $x, $to, "250") | Out-Null
            $swipes++
        }
        Start-Sleep -Milliseconds 500
    }
    throw ("Receive navigation target is missing: " + $Pattern)
}
function Tap-ReceiveNode($Node) {
    # Compose text can be a child of the actual clickable row. Never tap a
    # status-only label, disabled ancestor, or an unrelated package.
    $target = $null
    for ($current = $Node; $null -ne $current -and $current.Name -eq "node"; $current = $current.ParentNode) {
        if ($current.package -ne $Package -or $current.enabled -eq "false") {
            throw "Receive navigation target is disabled or outside the app."
        }
        if ($null -eq $target -and $current.clickable -eq "true") { $target = $current }
    }
    if ($null -eq $target) { throw "Receive navigation target is not actionable." }
    Tap-Node $target
}
function Open-ReceivePage {
    $ui = Read-Ui
    $onReceive = $null -ne (Find-Node $ui "高级文件接收") -and
        $null -ne (Find-Node $ui "来源电脑")
    if (-not $onReceive) {
        $onDetail = $null -ne (Find-Node $ui "共享给这台电脑的文件夹") -or
            $null -ne (Find-Node $ui "选择文件并暂存")
        if (-not $onDetail) {
            if ($null -eq (Find-Node $ui "设备") -or $null -eq (Find-Node $ui "添加设备")) {
                throw "Expected the device list or device detail before opening receive."
            }
            # Only the connected peer row has this subtitle; the status pill
            # also says '已连接' but is not a navigation control.
            Tap-ReceiveNode (Find-ReceiveText "当前已连接" 45)
            $null = Find-ReceiveText "共享给这台电脑的文件夹" 30
        }
        Tap-ReceiveNode (Find-ReceiveText "选择文件并暂存" 45)
        # The detail page also has an '高级文件接收' section, so require the
        # receive-only source section before looking for the manifest.
        $null = Find-ReceiveText "来源电脑" 30
        $ui = Read-Ui
        if ($null -eq (Find-Node $ui "高级文件接收")) { throw "Receive page title is missing." }
    }
    $null = Find-ReceiveText "共享文件（*" 90
}
function Receive-All {
    $ui = Read-Ui
    if (Ui-Has $ui "*全选*") {
        Tap-Text "全选" 30
        $ui = Read-Ui
    }
    if (Ui-Has $ui "*已选*项*") { Tap-Text "接收" 30 }
}
function Read-PhoneRecords {
    $result = @()
    $listing = & $Adb -s $Serial shell run-as $Package ls files/receive 2>&1
    if ($LASTEXITCODE -ne 0) { return $result }
    foreach ($directory in @($listing | Where-Object { $_ -match "^[0-9a-f]{40}$" })) {
        $relative = "files/receive/" + $directory
        $jsonText = (& $Adb -s $Serial shell run-as $Package cat ($relative + "/task.json") 2>&1) -join "`n"
        if (-not $jsonText.Contains("task_id")) { continue }
        $record = $jsonText | ConvertFrom-Json
        $sha = ""
        $hashText = (& $Adb -s $Serial shell run-as $Package sha256sum ($relative + "/content.bin") 2>&1) -join " "
        $match = [regex]::Match($hashText, "([0-9a-f]{64})")
        if ($match.Success) { $sha = $match.Groups[1].Value }
        $result += [pscustomobject]@{ Path = $record.path; PeerId = $record.peer_id; State = $record.state; Received = [bool]$record.received; Size = $record.size_bytes; Digest = $record.digest; Sha256 = $sha }
    }
    return $result
}
function Current-PhoneRecords([string[]]$Paths) {
    return @(Read-PhoneRecords | Where-Object { $Paths -contains $_.Path -and $_.PeerId -eq $script:WindowsId })
}
function Wait-PhoneRecords([string[]]$Paths, [int]$TimeoutSeconds = 180) {
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while ((Get-Date) -lt $deadline) {
        $records = Current-PhoneRecords $Paths
        $verified = @($records | Where-Object { $_.Received -and $_.State -eq "verified" })
        if ($verified.Count -eq $Paths.Count) { return $records }
        Start-Sleep -Milliseconds 700
    }
    return Current-PhoneRecords $Paths
}
function Clear-AllPhoneStaging {
    # Focused recovery test: the dedicated test phone only carries acceptance
    # staging, so clearing the whole inbox guarantees the big file returns to the
    # unverified state before the interruption round.
    $listing = & $Adb -s $Serial shell run-as $Package ls files/receive 2>&1
    foreach ($directory in @($listing | Where-Object { $_ -match "^[0-9a-f]{40}$" })) {
        & $Adb -s $Serial shell run-as $Package rm -rf ("files/receive/" + $directory) 2>&1 | Out-Null
    }
    $left = @((& $Adb -s $Serial shell run-as $Package ls files/receive 2>&1) | Where-Object { $_ -match "^[0-9a-f]{40}$" })
    return ($left.Count -eq 0)
}
function Clear-CurrentPhoneStaging {
    # A repeated run with the same dedicated identity would otherwise reuse the
    # verified staging and skip every byte stream; clearing the current peer's
    # records makes each acceptance run transfer the samples again.
    $listing = & $Adb -s $Serial shell run-as $Package ls files/receive 2>&1
    foreach ($directory in @($listing | Where-Object { $_ -match "^[0-9a-f]{40}$" })) {
        $relative = "files/receive/" + $directory
        $jsonText = (& $Adb -s $Serial shell run-as $Package cat ($relative + "/task.json") 2>&1) -join "`n"
        if ($jsonText.Contains("`"peer_id`":`"" + $script:WindowsId + "`"")) {
            & $Adb -s $Serial shell run-as $Package rm -rf $relative 2>&1 | Out-Null
        }
    }
}
function Remove-PhoneRecord([string]$Path) {
    $listing = & $Adb -s $Serial shell run-as $Package ls files/receive 2>&1
    foreach ($directory in @($listing | Where-Object { $_ -match "^[0-9a-f]{40}$" })) {
        $relative = "files/receive/" + $directory
        $jsonText = (& $Adb -s $Serial shell run-as $Package cat ($relative + "/task.json") 2>&1) -join "`n"
        $record = $null
        try { $record = $jsonText | ConvertFrom-Json } catch { }
        if ($null -ne $record -and $record.path -eq $Path -and $record.peer_id -eq $script:WindowsId) {
            & $Adb -s $Serial shell run-as $Package rm -rf $relative 2>&1 | Out-Null
        }
    }
}
function Write-LocalSamples {
    $utf8 = [Text.UTF8Encoding]::new($false)
    New-Item -ItemType Directory -Force $sampleRoot | Out-Null
    if (-not $SettingsOnly) {
        New-Item -ItemType Directory -Force (Join-Path $sampleRoot "角色卡") | Out-Null
        [IO.File]::WriteAllText((Join-Path $sampleRoot "角色卡/爱丽丝.txt"), "角色卡样本内容", $utf8)
        [IO.File]::WriteAllBytes((Join-Path $sampleRoot "空文件.txt"), [byte[]]::new(0))
        $large = [byte[]]::new($LargeFileMiB * 1MB)
        $pattern = [byte[]]::new(65536)
        for ($index = 0; $index -lt $pattern.Length; $index++) { $pattern[$index] = [byte](($index * 31) % 251) }
        for ($offset = 0; $offset -lt $large.Length; $offset += $pattern.Length) {
            [Array]::Copy($pattern, 0, $large, $offset, [Math]::Min($pattern.Length, $large.Length - $offset))
        }
        [IO.File]::WriteAllBytes((Join-Path $sampleRoot "大文件.bin"), $large)
        New-Item -ItemType Directory -Force (Join-Path $sampleRoot ".git") | Out-Null
        [IO.File]::WriteAllText((Join-Path $sampleRoot ".git/config"), "ignored", $utf8)
    }
    if ($SettingsOnly) {
        $fixture = if ([string]::IsNullOrWhiteSpace($SettingsFixturePath)) {
            Join-Path $repo "tests/fixtures/materials/plugins/settings-incoming.json"
        } else { (Resolve-Path -LiteralPath $SettingsFixturePath).Path }
        if (-not (Test-Path -LiteralPath $fixture -PathType Leaf)) { throw "Settings fixture not found: $fixture" }
        Copy-Item -LiteralPath $fixture -Destination (Join-Path $sampleRoot "settings.json")
    } elseif ($MaterialFixtures) {
        $fixtureRoot = Join-Path $repo "tests/fixtures/materials"
        $copies = @{
            "settings.json" = "settings/baseline.json"
            "groups/g1.json" = "group/group.json"
            "characters/alice.png" = "plugins/card.png"
            "characters/bob.png" = "plugins/card.png"
            "group chats/c1.jsonl" = "plugins/chat.jsonl"
            "group chats/c2.jsonl" = "plugins/chat.jsonl"
            "user/files/plugin-fixture.json" = "plugins/user-file.json"
        }
        foreach ($entry in $copies.GetEnumerator()) {
            $destination = Join-Path $sampleRoot ($entry.Key -replace "/", "\")
            New-Item -ItemType Directory -Force (Split-Path $destination) | Out-Null
            Copy-Item -LiteralPath (Join-Path $fixtureRoot $entry.Value) -Destination $destination
        }
        $preset = Join-Path $sampleRoot "presets/quality.json"
        New-Item -ItemType Directory -Force (Split-Path $preset) | Out-Null
        [IO.File]::WriteAllText($preset, '{"temperature":0.7,"top_p":0.9}', $utf8)
    }
}
function Assert-SampleRecords($Records) {
    Check ($Records.Count -eq $expectedPaths.Count) ("手机隔离暂存记录数量：" + $Records.Count)
    foreach ($record in $Records) {
        $local = Join-Path $sampleRoot ($record.Path -replace "/", "\")
        $localHash = (Get-FileHash -LiteralPath $local -Algorithm SHA256).Hash.ToLowerInvariant()
        Check ($record.Received -and $record.State -eq "verified" -and $record.Sha256 -eq $localHash -and $record.Digest -eq ("sha256:" + $localHash)) ("暂存内容 SHA-256 与样本一致：" + $record.Path)
    }
}
try {
    $env:PATH = "D:/Qt/6.11.2/msvc2022_64/bin;" + $env:PATH
    Write-LocalSamples
    $expectedPaths = @(Get-ChildItem -LiteralPath $sampleRoot -Recurse -File | Where-Object { $_.FullName -notmatch "[\\/]\.git[\\/]" } | ForEach-Object { $_.FullName.Substring($sampleRoot.Length + 1).Replace("\", "/") })
    $expectedCount = if ($SettingsOnly) { 1 } elseif ($MaterialFixtures) { 11 } else { 3 }
    $materialPathsReady = if ($SettingsOnly) { $expectedPaths -contains "settings.json" } elseif ($MaterialFixtures) { @(
        "settings.json", "groups/g1.json", "characters/alice.png", "characters/bob.png",
        "group chats/c1.jsonl", "group chats/c2.jsonl", "presets/quality.json",
        "user/files/plugin-fixture.json"
    ).Where({ $expectedPaths -contains $_ }).Count -eq 8 } else { $true }
    $standardSamplesReady = $SettingsOnly -or (Get-Item (Join-Path $sampleRoot "大文件.bin")).Length -eq ($LargeFileMiB * 1MB)
    Check ($expectedPaths.Count -eq $expectedCount -and $materialPathsReady -and $standardSamplesReady) "专用样本目录已准备且位于 build 下"
    if ($InstallApk) {
        Adb-Run @("install", "-r", (Join-Path $repo "apps/android/app/build/outputs/apk/debug/app-debug.apk")) | Set-Content -LiteralPath (Join-Path $evidence "install.txt")
    }
    Check (((Adb-Run @("get-state")) -join "").Trim() -eq "device") "ADB 设备在线"
    $identityText = (& $probe --identity $identity) -join [Environment]::NewLine
    Check ($LASTEXITCODE -eq 0) "专用 Windows 身份生成"
    $identityText | Set-Content -LiteralPath (Join-Path $evidence "windows-identity.txt") -Encoding utf8
    $script:WindowsId = [regex]::Match($identityText, "设备身份：([a-f0-9]{64})").Groups[1].Value
    $windowsId = $script:WindowsId
    if ($ResetPhoneStaging) { Clear-CurrentPhoneStaging }
    Start-App
    Start-Listener
    Check ($script:Pin.Length -eq 64 -and $script:RemotePort -gt 0) ("手机本机身份与监听端口：" + $script:RemotePort)
    if (-not $RecoveryOnly) {
        $run = Start-Probe $script:shareArgs
        Approve-IfPending $run
        Open-ReceivePage
        Receive-All
        $records = Wait-PhoneRecords $expectedPaths 240
        Assert-SampleRecords $records
        Tap-Text "活动" 30
        $ui = Read-Ui
        if (Ui-Has $ui "*刷新电脑任务*") { Tap-Text "刷新电脑任务" 30 }
        else { Tap-Text "刷新" 30 }
        $taskTexts = Wait-UiRegex "ST-Sync · 手机接收与电脑传输记录已关联|已校验暂存" 60
        Check ([bool]$taskTexts) "活动页显示已校验的电脑接收任务"
        $runResult = Stop-Probe $run "share-round-1"
        $completedLines = ([regex]::Matches($runResult.Text, "文件完成")).Count
        $minimumCompleted = if ($SettingsOnly) { 1 } else { 3 }
        Check ($completedLines -ge $minimumCompleted -and $runResult.Text -match "清单应答" -and $runResult.Text -match "文件请求") ("探针记录清单与文件完成：" + $completedLines)
        $queryRun = Start-Probe @("--query-tasks", $identity, $PhoneAddress, [string]$script:Port, $script:Pin, $taskStoreQuery, "receive")
        $queryResult = Finish-Probe $queryRun "query-phone-tasks" 120000
        Check ($queryResult.Exit -eq 0 -and $queryResult.Text -match "任务查询应答" -and $queryResult.Text -match "direction=receive") "Windows 查询手机任务记录"
    }
    if ($RecoveryFinal) {
        Check (Clear-AllPhoneStaging) "手机暂存记录已清空并回到待接收"
    }
    if (-not $SkipRecovery) {
        Start-App
        Start-Listener
        if (-not $RecoveryFinal) { Remove-PhoneRecord "大文件.bin" }
        $recoveryRun = Start-Probe $script:shareArgs
        Approve-IfPending $recoveryRun
        Open-ReceivePage
        if ($ExerciseActiveCancel) {
            if ($LargeFileMiB -lt 64) { throw "Use LargeFileMiB 64 or greater for the active-cancel case." }
            Tap-Text "大文件.bin" 30
            Tap-Text "接收" 30
            $null = Wait-Text "*正在接收*" 40
            Start-Sleep -Milliseconds 250
            Tap-Text "取消接收" 30
            $cancelledUi = Wait-Text "*接收中断，可重试*" 30
            Check ([bool]$cancelledUi) "正式接收页面显示中断项可重试"
            Start-Sleep -Milliseconds 350
            $interrupted = Stop-Probe $recoveryRun "share-round-cancelled"
            Check ($interrupted.Text -match "接收方已取消" -or $interrupted.Text -match "文件未完成") "电脑端记录接收方主动取消"
        } else {
            Receive-All
            # The sample keeps the transfer in flight; waiting for the UI progress line
            # would race a fast link, so stop mid-stream after a fixed window.
            $interruptDelayMs = if ($RecoveryFinal) { 900 } else { 500 }
            Start-Sleep -Milliseconds $interruptDelayMs
            Adb-Run @("shell", "am", "force-stop", $Package) | Out-Null
            Start-Sleep -Milliseconds 600
            $interrupted = Finish-Probe $recoveryRun "share-round-interrupted" 90000
            Check ($interrupted.Exit -ne 0) "手机进程异常退出使会话中断"
        }
        $interruptedRecord = $null
        for ($wait = 0; $wait -lt 25; $wait++) {
            $candidate = @(Current-PhoneRecords @("大文件.bin") | Where-Object { $_.Path -eq "大文件.bin" }) | Select-Object -First 1
            if ($null -ne $candidate -and -not $candidate.Received -and $candidate.State -ne "verified") { $interruptedRecord = $candidate; break }
            Start-Sleep -Milliseconds 400
        }
        Check ($null -ne $interruptedRecord -and $interruptedRecord.State -eq "interrupted") ("未校验文件保持待恢复：state=" + $(if ($interruptedRecord) { $interruptedRecord.State } else { "missing" }))
        if ($RecoveryFinal) {
            $interruptedText = Get-Content -LiteralPath (Join-Path $evidence "share-round-interrupted.txt") -Raw
            Check ($interruptedText -match "块确认" -and $interruptedText -match "大文件.bin") "中断前已进入 64 KiB 逐块传输"
        }
        Start-App
        Start-Listener
        $recoveryRun2 = Start-Probe $script:shareArgs
        Approve-IfPending $recoveryRun2
        Open-ReceivePage
        Receive-All
        $recovered = Wait-PhoneRecords @("大文件.bin") 240
        $recoveryResult = Stop-Probe $recoveryRun2 "share-round-recovered"
        Check ($recoveryResult.Text -match "文件完成" -and $recoveryResult.Text -match "大文件.bin") "重连后重新服务并完成"
        $largeRecord = @($recovered | Where-Object { $_.Path -eq "大文件.bin" }) | Select-Object -First 1
        $sampleHash = (Get-FileHash -LiteralPath (Join-Path $sampleRoot "大文件.bin") -Algorithm SHA256).Hash.ToLowerInvariant()
        Check ($null -ne $largeRecord -and $largeRecord.Received -and $largeRecord.Sha256 -eq $sampleHash) "恢复后大文件校验一致"
        if ($RecoveryFinal) {
            $recoveredText = Get-Content -LiteralPath (Join-Path $evidence "share-round-recovered.txt") -Raw
            Check ($recoveredText -match "块确认：task=\S+ transferred=65536/33554432") "恢复后从起点块 0 重新传输"
            Check ($recoveredText -match "文件完成" -and $recoveredText -match "大文件.bin") "恢复轮服务端记录文件完成"
            Check ($largeRecord.Received -and $largeRecord.State -eq "verified") "恢复后 task.json received=true 且 verified"
        }
    }
    if ($ExerciseNetworkSwitch) {
        $script:restoreWifi = $true
        Start-App
        Start-Listener
        Remove-PhoneRecord "大文件.bin"
        $networkRun = Start-Probe $script:shareArgs
        Approve-IfPending $networkRun
        Open-ReceivePage
        Receive-All
        Start-Sleep -Milliseconds 500
        Adb-Run @("shell", "svc", "wifi", "disable") | Out-Null
        $dropped = Finish-Probe $networkRun "share-round-network-drop" 90000
        Check ($dropped.Exit -ne 0) "切网后会话中断"
        Adb-Run @("shell", "svc", "wifi", "enable") | Out-Null
        $restored = $false
        for ($attempt = 0; $attempt -lt 40; $attempt++) {
            $addresses = (& $Adb -s $Serial shell ip -4 addr show wlan0 2>&1) -join "`n"
            if ($addresses.Contains("inet " + $PhoneAddress + "/")) { $restored = $true; break }
            Start-Sleep -Milliseconds 500
        }
        Check $restored "Wi-Fi 恢复到指定测试网络"
        $script:restoreWifi = $false
        Start-Sleep -Seconds 2
        Start-App
        Start-Listener
        $networkRetry = Start-Probe $script:shareArgs
        Approve-IfPending $networkRetry
        Open-ReceivePage
        Receive-All
        $networkRecovered = Wait-PhoneRecords @("大文件.bin") 240
        $networkResult = Stop-Probe $networkRetry "share-round-network-retry"
        Check ($networkResult.Text -match "文件完成") "网络恢复后有限重试完成接收"
        $networkRecord = @($networkRecovered | Where-Object { $_.Path -eq "大文件.bin" }) | Select-Object -First 1
        $sampleHash = (Get-FileHash -LiteralPath (Join-Path $sampleRoot "大文件.bin") -Algorithm SHA256).Hash.ToLowerInvariant()
        Check ($null -ne $networkRecord -and $networkRecord.Received -and $networkRecord.Sha256 -eq $sampleHash) "网络恢复后大文件校验一致"
    }
    Adb-Run @("shell", "screencap", "-p", ($script:remoteEvidence + ".png")) | Out-Null
    Adb-Run @("pull", ($script:remoteEvidence + ".png"), (Join-Path $evidence "phone.png")) | Out-Null
    $summary = [ordered]@{ generated = (Get-Date).ToString("s"); serial = $Serial; package = $Package; run = $RunLabel; checks = $checks.Count; result = "passed" }
    ($summary | ConvertTo-Json -Depth 3) | Set-Content -LiteralPath (Join-Path $evidence ("summary-" + $RunLabel + ".json")) -Encoding utf8
    try { & $probe --forget $identity $windowsId | Out-Null } catch { }
    Write-Host ("通过 {0} 项；证据：{1}" -f $checks.Count, $evidence)
} finally {
    if ($script:restoreWifi) { try { Adb-Run @("shell", "svc", "wifi", "enable") | Out-Null } catch { } }
    foreach ($process in $processes) { if (-not $process.HasExited) { $process.Kill(); $process.WaitForExit() } }
    if ($script:ForwardedLocalPort -gt 0) {
        try { & $Adb -s $Serial forward --remove ("tcp:" + $script:ForwardedLocalPort) 2>&1 | Out-Null } catch { }
    }
    try { Adb-Run @("shell", "logcat", "-d", "-s", "STSYNC-NATIVE:W") | Set-Content -LiteralPath (Join-Path $evidence "android-push-log.txt") } catch { }
    # Delete only this invocation's generated temporary evidence files.
    try { Adb-Run @("shell", "rm", "-f", ($script:remoteEvidence + ".xml"), ($script:remoteEvidence + ".png")) | Out-Null } catch { }
    $env:PATH = $savedPath
}
