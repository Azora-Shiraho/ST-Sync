#Requires -Version 7.0
# Windows loopback acceptance for protocol section 14: one local node serves a
# dedicated shared directory, the other behaves like the phone (per-chunk
# task_status acknowledgement and a verified task_result after file_end), then
# the two nodes exercise cancellation, retry, task queries, revocation and a
# range change. All credentials, samples and evidence stay under repository
# build; no user data is read or written.
# Example:
#   pwsh -File tools/scripts/acceptance-native-share.ps1
[CmdletBinding()]
param(
    [string]$BuildDir = "build/agent-transfer",
    [string]$EvidenceRoot = "build/evidence/native-share-20261019",
    [string]$QtBin = "D:/Qt/6.11.2/msvc2022_64/bin",
    [string]$OpenSsl = "C:/Program Files/Git/usr/bin/openssl.exe",
    [switch]$SkipUnitCases
)
$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "../..")).Path
$evidence = [IO.Path]::GetFullPath((Join-Path $repo $EvidenceRoot))
$buildPrefix = (Join-Path $repo "build") + [IO.Path]::DirectorySeparatorChar
if (-not $evidence.StartsWith($buildPrefix, [StringComparison]::OrdinalIgnoreCase)) { throw "EvidenceRoot must be inside repository build." }
if (Test-Path -LiteralPath $evidence) { throw "Use a fresh evidence directory." }
New-Item -ItemType Directory $evidence | Out-Null
$acceptance = Join-Path $repo ($BuildDir + "/apps/desktop/tools/stsync_native_acceptance.exe")
$unitTests = Join-Path $repo ($BuildDir + "/apps/desktop/stsync_desktop_tests.exe")
foreach ($binary in @($acceptance, $unitTests)) {
    if (-not (Test-Path -LiteralPath $binary)) {
        throw ("Missing binary: " + $binary + ". Build it first: pwsh -File tools/scripts/build-windows.ps1 -Preset windows-msvc-agent-transfer -SkipTests -Targets stsync_native_acceptance,stsync_desktop_tests")
    }
}
$checks = [Collections.Generic.List[string]]::new()
function Check([bool]$Ok, [string]$Name) {
    $line = $(if ($Ok) { "[通过] " } else { "[失败] " }) + $Name
    $checks.Add($line)
    $checks | Set-Content -LiteralPath (Join-Path $evidence "checks.txt") -Encoding utf8
    Write-Host $line
    if (-not $Ok) { throw $Name }
}
$savedPath = $env:PATH
try {
    $env:PATH = $QtBin + ";" + $env:PATH
    foreach ($peer in @("a", "b")) {
        & $OpenSsl req -x509 -newkey rsa:2048 -nodes -keyout (Join-Path $evidence ($peer + ".key")) -out (Join-Path $evidence ($peer + ".pem")) -days 2 -subj ("/CN=stsync-loopback-" + $peer) 2> (Join-Path $evidence ($peer + "-generation.txt"))
        if ($LASTEXITCODE -ne 0) { throw "Fixture certificate generation failed." }
    }
    if (-not $SkipUnitCases) {
        $unitOutput = & $unitTests native_
        $unitText = $unitOutput -join [Environment]::NewLine
        $unitText | Set-Content -LiteralPath (Join-Path $evidence "runtime-tests.txt") -Encoding utf8
        Check ($LASTEXITCODE -eq 0 -and -not ($unitText -match "\[fail\]")) "原生共享记录、共享源与任务记录单元用例通过"
    }
    $nativeOutput = & $acceptance (Join-Path $evidence "a.pem") (Join-Path $evidence "a.key") (Join-Path $evidence "b.pem") (Join-Path $evidence "b.key") (Join-Path $evidence "credentials")
    $nativeText = $nativeOutput -join [Environment]::NewLine
    $nativeText | Set-Content -LiteralPath (Join-Path $evidence "native-share.txt") -Encoding utf8
    Check ($LASTEXITCODE -eq 0 -and -not ($nativeText -match "\[失败\]")) "§14 回环双节点验收通过"
    $passed = ([regex]::Matches($nativeText, "\[通过\]")).Count
    Check ($passed -ge 60) ("回环双节点验收项数：" + $passed)
    $section = @($nativeOutput | Where-Object { $_ -like "*§14*" })
    Check ($section.Count -ge 30) ("§14 覆盖项数：" + $section.Count)
    foreach ($topic in @("清单", "文件块", "取消", "任务查询", "撤销", "更换")) {
        $covered = @($section | Where-Object { $_.Contains($topic) }).Count -gt 0
        Check $covered ("§14 覆盖：" + $topic)
    }
    $summary = [ordered]@{
        generated = (Get-Date).ToString("s")
        build = $BuildDir
        evidence = $evidence
        checks = $checks.Count
        loopback_items = $passed
        section14_items = $section.Count
        result = "passed"
    }
    ($summary | ConvertTo-Json -Depth 3) | Set-Content -LiteralPath (Join-Path $evidence "summary.json") -Encoding utf8
    Write-Host ("通过 {0} 项；证据：{1}" -f $checks.Count, $evidence)
} finally {
    # Test-only plaintext provisioning keys are no longer needed after DPAPI import.
    foreach ($peer in @("a", "b")) {
        $fixtureKey = Join-Path $evidence ($peer + ".key")
        if (Test-Path -LiteralPath $fixtureKey) { Remove-Item -LiteralPath $fixtureKey }
    }
    $env:PATH = $savedPath
}
