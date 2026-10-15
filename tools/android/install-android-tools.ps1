# ST-Sync Android 工具链准备脚本。
#
# 用途：在开发机上准备 Android SDK、NDK、SDK CMake 与 Gradle，使 apps/android
# 的 build-debug.ps1 可以直接构建调试包。所有组件下载到仓库之外的工具目录，
# 版本与 apps/android/gradle/libs.versions.toml 及 gradle-wrapper.properties
# 保持一致。
#
# 用法：
#   pwsh -File tools/android/install-android-tools.ps1
#   pwsh -File tools/android/install-android-tools.ps1 -SdkRoot 'D:\Android\Sdk'
#   pwsh -File tools/android/install-android-tools.ps1 -SkipGradle -SkipSdk
#
# 参数：
#   -SdkRoot        Android SDK 根目录，默认 D:\Android\Sdk
#   -ToolsRoot      SDK 之外的工具根目录，默认 D:\Android
#   -Platform       编译用平台，默认 android-35（对应 compileSdk 35）
#   -BuildTools     构建工具版本，默认 35.0.0
#   -Ndk            NDK 版本，默认 AGP 8.7.3 的默认值
#   -SdkCmake       SDK 内 CMake 版本，默认 3.22.1（NDK 默认，满足工程要求）
#   -GradleVersion  Gradle 版本，默认 8.11.1
#   -JavaHome       JDK 目录，默认取 JAVA_HOME，其次取 PATH 上的 javac
#   -SkipSdk        跳过 SDK 与 NDK 安装
#   -SkipGradle     跳过 Gradle 下载
#   -NoUserEnvironment  不写入用户级环境变量
#
# 结果：安装完成后打印各组件版本与路径，并以退出码 0 表示准备完成。
# 已存在的组件会被跳过，脚本可以重复执行。

[CmdletBinding()]
param(
    [string]$SdkRoot = 'D:\Android\Sdk',
    [string]$ToolsRoot = 'D:\Android',
    [string]$Platform = 'android-35',
    [string]$BuildTools = '35.0.0',
    [string]$Ndk = '27.0.12077973',
    [string]$SdkCmake = '3.22.1',
    [string]$GradleVersion = '8.11.1',
    [string]$JavaHome = '',
    [switch]$SkipSdk,
    [switch]$SkipGradle,
    [switch]$NoUserEnvironment
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$utf8 = New-Object System.Text.UTF8Encoding($false)
[Console]::OutputEncoding = $utf8
$OutputEncoding = $utf8

function Write-Step {
    param([string]$Message)
    Write-Host "== $Message" -ForegroundColor Cyan
}

function Write-Note {
    param([string]$Message)
    Write-Host "   $Message"
}

function Resolve-JavaHome {
    param([string]$Explicit)
    $candidates = @()
    if ($Explicit) { $candidates += $Explicit }
    if ($env:JAVA_HOME) { $candidates += $env:JAVA_HOME }
    $javac = Get-Command javac.exe -ErrorAction SilentlyContinue
    if (-not $javac) { $javac = Get-Command javac -ErrorAction SilentlyContinue }
    if ($javac) { $candidates += (Split-Path (Split-Path $javac.Source -Parent) -Parent) }
    $candidates += 'C:\Program Files\BellSoft\LibericaJDK-21'
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path (Join-Path $candidate 'bin\javac.exe'))) {
            return (Resolve-Path $candidate).Path
        }
    }
    return ''
}

function Get-RemoteFile {
    param([string]$Uri, [string]$Destination)
    if (Test-Path $Destination) {
        Write-Note "已存在，跳过下载: $(Split-Path $Destination -Leaf)"
        return
    }
    Write-Note "下载 $Uri"
    Invoke-WebRequest -Uri $Uri -OutFile $Destination -UseBasicParsing
    Write-Note ("完成 {0:N1} MB" -f ((Get-Item $Destination).Length / 1MB))
}

$JavaHome = Resolve-JavaHome -Explicit $JavaHome
if (-not $JavaHome) {
    Write-Host 'install-android-tools: 未找到 JDK。请设置 JAVA_HOME 或用 -JavaHome 指定。' -ForegroundColor Red
    exit 2
}
$env:JAVA_HOME = $JavaHome
Write-Step "JDK: $JavaHome"

$downloadDir = Join-Path $ToolsRoot 'downloads'
New-Item -ItemType Directory -Force -Path $downloadDir, $SdkRoot | Out-Null

if (-not $SkipSdk) {
    Write-Step 'Android SDK 命令行工具'
    $cmdlineTools = Join-Path $SdkRoot 'cmdline-tools\latest\bin\sdkmanager.bat'
    if (-not (Test-Path $cmdlineTools)) {
        $zip = Join-Path $downloadDir 'commandlinetools-win.zip'
        Get-RemoteFile -Uri 'https://dl.google.com/android/repository/commandlinetools-win-11076708_latest.zip' -Destination $zip
        $extract = Join-Path $downloadDir 'cmdline-tools-extract'
        if (Test-Path $extract) { Remove-Item -Recurse -Force $extract }
        Expand-Archive -Path $zip -DestinationPath $extract -Force
        New-Item -ItemType Directory -Force -Path (Join-Path $SdkRoot 'cmdline-tools') | Out-Null
        $target = Join-Path $SdkRoot 'cmdline-tools\latest'
        if (Test-Path $target) { Remove-Item -Recurse -Force $target }
        Move-Item -Path (Join-Path $extract 'cmdline-tools') -Destination $target
    }
    Write-Note "sdkmanager: $cmdlineTools"

    Write-Step '接受 SDK 许可'
    $answers = 1..80 | ForEach-Object { 'y' }
    $answers | & $cmdlineTools --sdk_root=$SdkRoot --licenses | Out-Null

    Write-Step '安装 SDK 组件'
    $packages = @(
        'platform-tools',
        "platforms;$Platform",
        "build-tools;$BuildTools",
        "ndk;$Ndk",
        "cmake;$SdkCmake"
    )
    & $cmdlineTools --sdk_root=$SdkRoot --install $packages
    if ($LASTEXITCODE -ne 0) {
        Write-Host "install-android-tools: sdkmanager 安装失败，退出码 $LASTEXITCODE" -ForegroundColor Red
        exit 3
    }
}

if (-not $SkipGradle) {
    Write-Step "Gradle $GradleVersion"
    $gradleDir = Join-Path $ToolsRoot "gradle-$GradleVersion"
    if (-not (Test-Path (Join-Path $gradleDir 'bin\gradle.bat'))) {
        $zip = Join-Path $downloadDir "gradle-$GradleVersion-bin.zip"
        Get-RemoteFile -Uri "https://services.gradle.org/distributions/gradle-$GradleVersion-bin.zip" -Destination $zip
        Expand-Archive -Path $zip -DestinationPath $ToolsRoot -Force
    }
    Write-Note "gradle: $(Join-Path $gradleDir 'bin\gradle.bat')"
}

if (-not $NoUserEnvironment) {
    Write-Step '写入用户级环境变量'
    $ndkDir = Join-Path $SdkRoot "ndk\$Ndk"
    [Environment]::SetEnvironmentVariable('ANDROID_HOME', $SdkRoot, 'User')
    [Environment]::SetEnvironmentVariable('ANDROID_SDK_ROOT', $SdkRoot, 'User')
    if (Test-Path $ndkDir) {
        [Environment]::SetEnvironmentVariable('ANDROID_NDK_HOME', $ndkDir, 'User')
    }
    [Environment]::SetEnvironmentVariable('JAVA_HOME', $JavaHome, 'User')
    Write-Note "ANDROID_HOME=$SdkRoot"
    Write-Note "ANDROID_NDK_HOME=$ndkDir"
    Write-Note "JAVA_HOME=$JavaHome"
}

Write-Step '核对安装结果'
$adb = Join-Path $SdkRoot 'platform-tools\adb.exe'
if (Test-Path $adb) {
    Write-Note ((& $adb version | Select-Object -First 1))
} else {
    Write-Note 'ADB: 未安装'
}
$sourceProps = Join-Path $SdkRoot "ndk\$Ndk\source.properties"
if (Test-Path $sourceProps) {
    $rev = (Select-String -Path $sourceProps -Pattern '^Pkg.Revision\s*=' | Select-Object -First 1)
    Write-Note "NDK: $Ndk ($($rev.Line.Trim()))"
} else {
    Write-Note "NDK: 未安装 ($ndkDir)"
}
$platformDir = Join-Path $SdkRoot "platforms\$Platform"
Write-Note ("platform: {0} {1}" -f $Platform, $(if (Test-Path $platformDir) { '已安装' } else { '未安装' }))
$cmakeDir = Join-Path $SdkRoot "cmake\$SdkCmake"
Write-Note ("cmake: {0} {1}" -f $SdkCmake, $(if (Test-Path $cmakeDir) { '已安装' } else { '未安装' }))
$gradleExe = Join-Path $ToolsRoot "gradle-$GradleVersion\bin\gradle.bat"
if (Test-Path $gradleExe) {
    $gradleVersion = (& $gradleExe --version 2>&1 | Select-String -Pattern '^Gradle ')
    Write-Note ("gradle: {0}" -f ($gradleVersion -join ' '))
}

Write-Host 'install-android-tools: 完成' -ForegroundColor Green
exit 0