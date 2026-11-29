[CmdletBinding()]
param(
    [string]$OutputDirectory = 'build/candidates/2026-10-28',
    [string]$ApkSigner = '',
    [string]$VersionName = '',
    [int]$VersionCode = 0,
    [switch]$RequireSigned,
    [switch]$PairedWholeBeta,
    [switch]$Offline,
    [string]$GradleExecutable = ''
)

$ErrorActionPreference = 'Stop'
if ($PairedWholeBeta -and (-not $RequireSigned -or $VersionName -cne '0.1.2-beta.2' -or $VersionCode -ne 5)) {
    throw 'The paired-sync Beta requires release signing and explicit version 0.1.2-beta.2 with code 5.'
}
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$android = Join-Path $repo 'apps/android'
$output = Join-Path $repo $OutputDirectory
New-Item -ItemType Directory -Path $output -Force | Out-Null
$gradleSource = Get-Content -Raw (Join-Path $android 'app/build.gradle.kts')
if ([string]::IsNullOrWhiteSpace($VersionName)) {
    $versionMatch = [regex]::Match($gradleSource, 'versionName\s*=\s*providers\.gradleProperty\("stsyncVersionName"\)\.getOrElse\("([^"]+)"\)')
    if (-not $versionMatch.Success) { throw 'Unable to read the Android application version name.' }
    $VersionName = $versionMatch.Groups[1].Value
}
if ($VersionName -notmatch '^[A-Za-z0-9][A-Za-z0-9._-]{0,39}$') { throw 'Invalid Android version name.' }
if ($VersionCode -le 0) {
    $codeMatch = [regex]::Match($gradleSource, 'versionCode\s*=\s*providers\.gradleProperty\("stsyncVersionCode"\)\.getOrElse\("(\d+)"\)')
    if (-not $codeMatch.Success) { throw 'Unable to read the Android application version code.' }
    $VersionCode = [int]$codeMatch.Groups[1].Value
}

$names = @(
    'STSYNC_ANDROID_KEYSTORE_FILE',
    'STSYNC_ANDROID_KEY_ALIAS',
    'STSYNC_ANDROID_KEYSTORE_PASSWORD',
    'STSYNC_ANDROID_KEY_PASSWORD'
)
$missing = @($names | Where-Object { [string]::IsNullOrWhiteSpace([Environment]::GetEnvironmentVariable($_)) })
$storePath = [Environment]::GetEnvironmentVariable('STSYNC_ANDROID_KEYSTORE_FILE')
if (-not [string]::IsNullOrWhiteSpace($storePath) -and -not (Test-Path -LiteralPath $storePath -PathType Leaf)) {
    $missing += 'STSYNC_ANDROID_KEYSTORE_FILE (文件路径不存在)'
}
if ($RequireSigned -and $missing.Count -gt 0) {
    throw ('Release 签名配置不完整：' + ($missing -join '、'))
}

Push-Location $android
try {
    $gradleArguments = @(':app:assembleRelease', '--no-daemon', '--max-workers=2', "-PstsyncVersionName=$VersionName", "-PstsyncVersionCode=$VersionCode")
    if ($PairedWholeBeta) { $gradleArguments += '-PstsyncPairedWholeBeta=true' }
    if ($Offline) { $gradleArguments += '--offline' }
    $gradle = if ($GradleExecutable) { $GradleExecutable } else { Join-Path $android 'gradlew.bat' }
    if (!(Test-Path -LiteralPath $gradle -PathType Leaf)) { throw 'Provide an existing Gradle executable; no tool is installed by this script.' }
    & $gradle @gradleArguments
    if ($LASTEXITCODE -ne 0) { throw "Android Release build failed with exit code $LASTEXITCODE" }
} finally { Pop-Location }

$apk = Join-Path $android 'app/build/outputs/apk/release/app-release.apk'
if (-not (Test-Path -LiteralPath $apk -PathType Leaf)) {
    $apk = Join-Path $android 'app/build/outputs/apk/release/app-release-unsigned.apk'
}
if (-not (Test-Path -LiteralPath $apk -PathType Leaf)) { throw 'Release APK output was not produced.' }

$signingSuffix = if ($missing.Count -eq 0) { 'signed' } else { 'unsigned' }
$candidate = Join-Path $output "ST-Sync-$VersionName-Android-$signingSuffix.apk"
if (Test-Path -LiteralPath $candidate) { throw "Candidate already exists; choose a new output directory: $candidate" }
Copy-Item -LiteralPath $apk -Destination $candidate
$sdkRoot = $env:ANDROID_SDK_ROOT
if ([string]::IsNullOrWhiteSpace($sdkRoot)) { $sdkRoot = $env:ANDROID_HOME }
if ([string]::IsNullOrWhiteSpace($ApkSigner) -and -not [string]::IsNullOrWhiteSpace($sdkRoot)) {
    $ApkSigner = Get-ChildItem -LiteralPath (Join-Path $sdkRoot 'build-tools') -Filter apksigner.bat -Recurse -File |
        Sort-Object { [version]$_.Directory.Name } -Descending | Select-Object -First 1 -ExpandProperty FullName
}
if ($RequireSigned -and [string]::IsNullOrWhiteSpace($ApkSigner)) {
    throw '签名候选构建需要 Android SDK 的 apksigner。'
}
$signature = '签名工具未找到，未核对 APK 证书。'
if (-not [string]::IsNullOrWhiteSpace($ApkSigner)) {
    if (-not (Test-Path -LiteralPath $ApkSigner -PathType Leaf)) { throw "apksigner not found: $ApkSigner" }
    $signatureOutput = & $ApkSigner verify --verbose --print-certs $candidate 2>&1
    $signatureExit = $LASTEXITCODE
    if ($signingSuffix -eq 'signed') {
        if ($signatureExit -ne 0) { throw "Signed candidate verification failed with exit code $signatureExit." }
        $signatureDetails = @(
            foreach ($entry in (($signatureOutput -join "`n") -split '[\r\n;]+')) {
                $value = $entry.Trim()
                if ($value -match '^(Signer #1 certificate DN:|Signer #1 certificate SHA-256 digest:|Signer #1 key algorithm:|Signer #1 key size \(bits\):)') {
                    $value
                }
            }
        )
        $signature = '证书校验通过。' + ($signatureDetails -join '；')
    } else {
        if ($signatureExit -eq 0) { throw 'The candidate is signed although release signing inputs are incomplete.' }
        $signature = 'apksigner 未验证签名，候选包保持未签名。'
    }
}
$sha256 = (Get-FileHash -LiteralPath $candidate -Algorithm SHA256).Hash.ToLowerInvariant()
$note = @(
    '# ST-Sync Android 候选包',
    '',
    "版本：$VersionName（versionCode $VersionCode）。",
    '交付类型：Android Release APK；ABI：arm64-v8a、x86_64。',
    "候选文件：$(Split-Path -Leaf $candidate)",
    '',
    '发布签名状态：' + $(if ($missing.Count -eq 0) { 'Release 签名配置已提供。' } else { '未签名，不能作为发布安装包分发。' }),
    '签名核对：' + $signature,
    "SHA-256：$sha256",
    $(if ($missing.Count -eq 0) { '' } else { '签名阻塞项：' + ($missing -join '、') }),
    '',
    $(if ($PairedWholeBeta) {
        '发布包仅用于最终分发；集中实机验收使用同签名、非调试的独立应用标识，不接触已安装发行版的资料。'
    } else {
        'Release 候选不含调试入口。真机资料适配检查使用独立 layoutQa 包与隔离数据，不清理 Termux 或酒馆资料。'
    })
) -join "`n"
Set-Content -LiteralPath (Join-Path $output "Android-$VersionName-候选说明.md") -Value $note -Encoding utf8
Get-Item -LiteralPath $candidate | Select-Object FullName, Length
if ($missing.Count -gt 0) { Write-Warning ('Release 签名待提供：' + ($missing -join '、')) }
