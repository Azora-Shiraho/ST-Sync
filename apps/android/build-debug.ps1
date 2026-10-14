# ST-Sync Android debug build helper.
#
# Purpose: build the Android debug package of apps/android, including the shared
# native library libstsync_jni.so, which is compiled from ../jni, ../core and
# ../protocol through app/src/main/cpp/CMakeLists.txt.
#
# Usage:
#   pwsh -File apps/android/build-debug.ps1
#   pwsh -File apps/android/build-debug.ps1 -JavaHome 'C:\Program Files\BellSoft\LibericaJDK-21'
#   pwsh -File apps/android/build-debug.ps1 -AndroidSdk 'C:\Users\<user>\AppData\Local\Android\Sdk'
#   pwsh -File apps/android/build-debug.ps1 -Task externalNativeBuildDebug
#   pwsh -File apps/android/build-debug.ps1 -GenerateWrapper
#
# Prerequisites (each is checked before Gradle runs; a missing one prints a
# clear message and exits with code 2):
#   * JDK 21: -JavaHome, then JAVA_HOME, then javac on PATH.
#   * Android SDK: -AndroidSdk, then ANDROID_HOME, then ANDROID_SDK_ROOT, then
#     sdk.dir in local.properties. The SDK must contain platforms/ and an NDK
#     under ndk/ (ANDROID_NDK_HOME / ANDROID_NDK_ROOT are accepted as well).
#   * Gradle wrapper: gradlew.bat (gradlew on Linux/macOS) plus
#     gradle/wrapper/gradle-wrapper.jar. Only gradle-wrapper.properties is
#     checked in; -GenerateWrapper creates the rest with Gradle from PATH.
#
# Result: runs the requested Gradle task (default :app:assembleDebug), prints the
# produced APK path when it exists, and exits with the Gradle exit code.

[CmdletBinding()]
param(
    [string]$JavaHome = '',
    [string]$AndroidSdk = '',
    [string]$Task = 'assembleDebug',
    [string]$GradleVersion = '8.11.1',
    [switch]$GenerateWrapper
)

$ErrorActionPreference = 'Stop'
$utf8 = New-Object System.Text.UTF8Encoding($false)
[Console]::OutputEncoding = $utf8
$OutputEncoding = $utf8

$ProjectDir = (Resolve-Path $PSScriptRoot).Path
if (-not (Test-Path (Join-Path $ProjectDir 'settings.gradle.kts'))) {
    throw "settings.gradle.kts not found in $ProjectDir; run this script from the repository copy."
}

function Fail-Prerequisite {
    param([string]$Message)
    Write-Host "build-debug: $Message" -ForegroundColor Red
    exit 2
}

function Resolve-JavaHome {
    param([string]$Explicit)
    $candidates = @()
    if ($Explicit) { $candidates += $Explicit }
    if ($env:JAVA_HOME) { $candidates += $env:JAVA_HOME }
    $javac = Get-Command javac.exe -ErrorAction SilentlyContinue
    if (-not $javac) { $javac = Get-Command javac -ErrorAction SilentlyContinue }
    if ($javac) { $candidates += (Split-Path (Split-Path $javac.Source -Parent) -Parent) }
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path (Join-Path $candidate 'bin\javac.exe'))) {
            return (Resolve-Path $candidate).Path
        }
        if ($candidate -and (Test-Path (Join-Path $candidate 'bin/javac'))) {
            return (Resolve-Path $candidate).Path
        }
    }
    return ''
}

function Resolve-AndroidSdk {
    param([string]$Explicit)
    $candidates = @()
    if ($Explicit) { $candidates += $Explicit }
    if ($env:ANDROID_HOME) { $candidates += $env:ANDROID_HOME }
    if ($env:ANDROID_SDK_ROOT) { $candidates += $env:ANDROID_SDK_ROOT }
    $localProperties = Join-Path $ProjectDir 'local.properties'
    if (Test-Path $localProperties) {
        foreach ($line in Get-Content $localProperties) {
            if ($line -match '^\s*sdk\.dir\s*=\s*(.+?)\s*$') {
                # java.util.Properties escapes separators as \\, \: and \=.
                $candidates += ($matches[1] -replace '\\(.)', '$1')
            }
        }
    }
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path $candidate)) {
            return (Resolve-Path $candidate).Path
        }
    }
    return ''
}

function Test-Ndk {
    param([string]$Sdk)
    if ($env:ANDROID_NDK_HOME -and (Test-Path $env:ANDROID_NDK_HOME)) { return $true }
    if ($env:ANDROID_NDK_ROOT -and (Test-Path $env:ANDROID_NDK_ROOT)) { return $true }
    $ndkDir = Join-Path $Sdk 'ndk'
    if (-not (Test-Path $ndkDir)) { return $false }
    $installed = Get-ChildItem -Path $ndkDir -Directory -ErrorAction SilentlyContinue
    return ($installed.Count -gt 0)
}

Write-Host "project : $ProjectDir"

# ------------------------------------------------------------------- JDK 21 ---

$JavaHome = Resolve-JavaHome -Explicit $JavaHome
if (-not $JavaHome) {
    Fail-Prerequisite 'JDK not found. Pass -JavaHome <jdk directory> or set JAVA_HOME.'
}
$JavaExe = Join-Path $JavaHome 'bin\java.exe'
if (-not (Test-Path $JavaExe)) { $JavaExe = Join-Path $JavaHome 'bin/java' }
$javaVersion = (& $JavaExe -version 2>&1 | Select-Object -First 1) -join ' '
if ($javaVersion -notmatch 'version "(?<major>\d+)') {
    Fail-Prerequisite "cannot read the JDK version from: $javaVersion"
}
$javaMajor = [int]$matches['major']
if ($javaMajor -lt 17) {
    Fail-Prerequisite "JDK 21 is required for this project, found major version $javaMajor ($javaVersion)."
}
Write-Host "jdk     : $JavaHome (major $javaMajor) - $javaVersion"
if ($javaMajor -ne 21) {
    Write-Host "build-debug: note: gradle.properties and the verification records were produced with JDK 21." -ForegroundColor Yellow
}

# -------------------------------------------------------------- Android SDK ---

$AndroidSdk = Resolve-AndroidSdk -Explicit $AndroidSdk
if (-not $AndroidSdk) {
    Fail-Prerequisite ('Android SDK not found. Pass -AndroidSdk <sdk directory>, set ANDROID_HOME ' +
        'or ANDROID_SDK_ROOT, or write sdk.dir into apps/android/local.properties.')
}
if (-not (Test-Path (Join-Path $AndroidSdk 'platforms'))) {
    Fail-Prerequisite "the Android SDK at $AndroidSdk has no platforms/ directory; install an SDK platform."
}
if (-not (Test-Ndk -Sdk $AndroidSdk)) {
    Fail-Prerequisite ("no Android NDK found. Install one through the SDK manager (ndk/<version> under " +
        "$AndroidSdk) or set ANDROID_NDK_HOME.")
}
if (-not (Test-Path (Join-Path $AndroidSdk 'cmake'))) {
    Write-Host 'build-debug: note: the SDK has no cmake/ directory; Gradle needs an SDK CMake for externalNativeBuild.' -ForegroundColor Yellow
}
Write-Host "sdk     : $AndroidSdk"

# ------------------------------------------------------------------ Gradle ---

$isWindowsHost = ($IsWindows -or $env:OS -eq 'Windows_NT')
$gradlew = Join-Path $ProjectDir $(if ($isWindowsHost) { 'gradlew.bat' } else { 'gradlew' })
$wrapperJar = Join-Path $ProjectDir 'gradle/wrapper/gradle-wrapper.jar'

if ($GenerateWrapper -or -not (Test-Path $gradlew) -or -not (Test-Path $wrapperJar)) {
    $gradle = Get-Command gradle -ErrorAction SilentlyContinue
    if (-not $gradle) {
        Fail-Prerequisite ('the Gradle wrapper is incomplete and Gradle is not on PATH. Install Gradle or ' +
            'open apps/android in Android Studio once, then rerun this script (or pass -GenerateWrapper ' +
            'after installing Gradle).')
    }
    Write-Host "gradle  : generating the wrapper with $($gradle.Source) (version $GradleVersion)"
    Push-Location $ProjectDir
    try {
        & $gradle.Source wrapper --gradle-version $GradleVersion
        if ($LASTEXITCODE -ne 0) {
            Fail-Prerequisite "gradle wrapper failed with exit code $LASTEXITCODE"
        }
    } finally {
        Pop-Location
    }
}
if (-not (Test-Path $gradlew)) {
    Fail-Prerequisite "Gradle wrapper not found at $gradlew"
}
Write-Host "wrapper : $gradlew"

# ------------------------------------------------------------------ Gradle run ---

$env:JAVA_HOME = $JavaHome
$env:ANDROID_HOME = $AndroidSdk
if (-not $env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT = $AndroidSdk }

$gradleTask = ":app:$Task"
Write-Host "== gradlew $gradleTask =="
Push-Location $ProjectDir
try {
    & $gradlew $gradleTask --no-daemon
    $code = $LASTEXITCODE
} finally {
    Pop-Location
}

if ($code -eq 0) {
    $apkRoot = Join-Path $ProjectDir 'app/build/outputs/apk'
    $apks = Get-ChildItem -Path $apkRoot -Recurse -Filter *.apk -File -ErrorAction SilentlyContinue
    if ($apks) {
        foreach ($apk in $apks) {
            Write-Host ("apk     : {0} ({1} bytes)" -f $apk.FullName, $apk.Length)
        }
    } else {
        Write-Host "build-debug: task $gradleTask succeeded; no APK was produced for this task."
    }
}
Write-Host "build-debug: exit code $code"
exit $code