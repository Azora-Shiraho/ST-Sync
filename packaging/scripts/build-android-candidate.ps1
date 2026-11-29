[CmdletBinding()]
param(
    [string]$OutputDirectory = 'build/candidates/2026-10-28',
    [string]$ApkSigner = '',
    [string]$VersionName = '',
    [int]$VersionCode = 0,
    [string]$ReleaseQaOutputDirectory = '',
    [ValidateSet('releaseQa', 'releaseQaArm64', 'releaseBetaAcceptance')]
    [string]$ReleaseQaVariant = 'releaseQa',
    [switch]$QaOnly,
    [switch]$PairedWholeBeta,
    [switch]$Offline,
    [string]$GradleExecutable = '',
    [string]$SigningDirectory = ''
)

$ErrorActionPreference = 'Stop'
if ($PairedWholeBeta -and ($VersionName -cne '0.1.2-beta.2' -or $VersionCode -ne 5)) {
    throw 'The paired-sync Beta requires explicit version 0.1.2-beta.2 and code 5.'
}
if ($ReleaseQaVariant -eq 'releaseBetaAcceptance' -and
        (-not $PairedWholeBeta -or [string]::IsNullOrWhiteSpace($ReleaseQaOutputDirectory))) {
    throw 'The isolated Beta acceptance variant requires Beta release settings and a separate output directory.'
}
if (($QaOnly -and [string]::IsNullOrWhiteSpace($ReleaseQaOutputDirectory)) -or
        ($PairedWholeBeta -and $ReleaseQaOutputDirectory -and $ReleaseQaVariant -ne 'releaseBetaAcceptance')) {
    throw 'Use the non-debuggable Beta acceptance variant for this release.'
}
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$activeSigningDirectory = Join-Path $env:LOCALAPPDATA 'ST-Sync/signing'
$activeKeystorePath = Join-Path $activeSigningDirectory 'stsync-android-release.p12'
if ([string]::IsNullOrWhiteSpace($SigningDirectory)) {
    $SigningDirectory = $activeSigningDirectory
} else {
    $SigningDirectory = (Resolve-Path -LiteralPath $SigningDirectory).Path
}
$secretsPath = Join-Path $SigningDirectory 'android-release.secrets.dpapi'
$keystorePath = Join-Path $SigningDirectory 'stsync-android-release.p12'
if (-not (Test-Path -LiteralPath $secretsPath -PathType Leaf) -or
    -not (Test-Path -LiteralPath $keystorePath -PathType Leaf)) {
    throw 'Android 发布签名材料未在本机安全目录中找到。'
}

$entropy = [Text.Encoding]::UTF8.GetBytes('ST-Sync Android release signing v1')
$plain = [Security.Cryptography.ProtectedData]::Unprotect(
    [IO.File]::ReadAllBytes($secretsPath), $entropy,
    [Security.Cryptography.DataProtectionScope]::CurrentUser)
$secrets = [Text.Encoding]::UTF8.GetString($plain) | ConvertFrom-Json
if ($secrets.keystore -ne $activeKeystorePath -or $secrets.alias -ne 'stsync-release') {
    [Array]::Clear($plain, 0, $plain.Length)
    throw 'Android 发布签名配置与本机密钥位置不一致。'
}

$names = @(
    'STSYNC_ANDROID_KEYSTORE_FILE',
    'STSYNC_ANDROID_KEY_ALIAS',
    'STSYNC_ANDROID_KEYSTORE_PASSWORD',
    'STSYNC_ANDROID_KEY_PASSWORD'
)
$previous = @{}
foreach ($name in $names) { $previous[$name] = [Environment]::GetEnvironmentVariable($name) }
try {
    $env:STSYNC_ANDROID_KEYSTORE_FILE = $keystorePath
    $env:STSYNC_ANDROID_KEY_ALIAS = $secrets.alias
    $env:STSYNC_ANDROID_KEYSTORE_PASSWORD = $secrets.storePassword
    $env:STSYNC_ANDROID_KEY_PASSWORD = $secrets.keyPassword

    if (-not [string]::IsNullOrWhiteSpace($ReleaseQaOutputDirectory)) {
        $gradleSource = Get-Content -Raw (Join-Path $repo 'apps/android/app/build.gradle.kts')
        if ([string]::IsNullOrWhiteSpace($VersionName)) {
            $versionMatch = [regex]::Match($gradleSource, 'versionName\s*=\s*providers\.gradleProperty\("stsyncVersionName"\)\.getOrElse\("([^"]+)"\)')
            if (-not $versionMatch.Success) { throw 'Unable to read the Android application version name.' }
            $VersionName = $versionMatch.Groups[1].Value
        }
        if ($VersionCode -le 0) {
            $codeMatch = [regex]::Match($gradleSource, 'versionCode\s*=\s*providers\.gradleProperty\("stsyncVersionCode"\)\.getOrElse\("(\d+)"\)')
            if (-not $codeMatch.Success) { throw 'Unable to read the Android application version code.' }
            $VersionCode = [int]$codeMatch.Groups[1].Value
        }
        $taskSuffix = $ReleaseQaVariant.Substring(0, 1).ToUpperInvariant() + $ReleaseQaVariant.Substring(1)
        Push-Location (Join-Path $repo 'apps/android')
        try {
            $gradle = if ($GradleExecutable) { $GradleExecutable } else { Join-Path (Get-Location) 'gradlew.bat' }
            if (!(Test-Path -LiteralPath $gradle -PathType Leaf)) { throw 'Provide an existing Gradle executable; no tool is installed by this script.' }
            $gradleArguments = @(
                ":app:assemble$taskSuffix", '--no-daemon', '--max-workers=2',
                "-PstsyncVersionName=$VersionName", "-PstsyncVersionCode=$VersionCode")
            if ($PairedWholeBeta) { $gradleArguments += '-PstsyncPairedWholeBeta=true' }
            if ($Offline) { $gradleArguments += '--offline' }
            & $gradle @gradleArguments
            if ($LASTEXITCODE -ne 0) { throw "Android Release QA build failed with exit code $LASTEXITCODE" }
        } finally { Pop-Location }

        $qaApk = Join-Path $repo "apps/android/app/build/outputs/apk/$ReleaseQaVariant/app-$ReleaseQaVariant.apk"
        if (-not (Test-Path -LiteralPath $qaApk -PathType Leaf)) { throw 'Signed Android Release QA APK was not produced.' }
        $qaOutput = Join-Path $repo $ReleaseQaOutputDirectory
        New-Item -ItemType Directory -Path $qaOutput -Force | Out-Null
        $qaCandidate = Join-Path $qaOutput "ST-Sync-$VersionName-Android-$ReleaseQaVariant.apk"
        if (Test-Path -LiteralPath $qaCandidate) { throw "Release QA output already exists: $qaCandidate" }
        Copy-Item -LiteralPath $qaApk -Destination $qaCandidate
        if ($QaOnly) {
            Get-Item -LiteralPath $qaCandidate | Select-Object FullName, Length
            return
        }
    }

    $candidateScript = Join-Path $PSScriptRoot 'create-android-candidate.ps1'
    $arguments = @{
        OutputDirectory = $OutputDirectory
        RequireSigned = $true
        PairedWholeBeta = $PairedWholeBeta
        Offline = $Offline
        GradleExecutable = $GradleExecutable
    }
    if (-not [string]::IsNullOrWhiteSpace($ApkSigner)) { $arguments.ApkSigner = $ApkSigner }
    if (-not [string]::IsNullOrWhiteSpace($VersionName)) { $arguments.VersionName = $VersionName }
    if ($VersionCode -gt 0) { $arguments.VersionCode = $VersionCode }
    & $candidateScript @arguments
} finally {
    foreach ($name in $names) {
        if ($null -eq $previous[$name]) {
            Remove-Item -Path "Env:$name" -ErrorAction SilentlyContinue
        } else {
            [Environment]::SetEnvironmentVariable($name, $previous[$name])
        }
    }
    [Array]::Clear($plain, 0, $plain.Length)
    $secrets = $null
    $previous = $null
}
