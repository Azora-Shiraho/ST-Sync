# ST-Sync JNI verification, one command for the whole JVM-side check.
#
# It loads the Visual Studio environment, configures and builds the JNI bridge
# with STSYNC_BUILD_JNI=ON, compiles tests/jni/java with javac and runs
# stsync.bridge.JniVerification against the shared fixtures.
#
# Usage:
#   pwsh -File tests/jni/run-jni-verification.ps1
#   pwsh -File tests/jni/run-jni-verification.ps1 -SkipBuild          # reuse the built library
#   pwsh -File tests/jni/run-jni-verification.ps1 -JavaHome 'C:\Program Files\BellSoft\LibericaJDK-21'
#   pwsh -File tests/jni/run-jni-verification.ps1 -CheckAndroidWiring  # also configure the Android
#                                                                      # cpp entry point (host wiring
#                                                                      # check only, not an NDK build)
#
# Logs are written to <repo>/build/evidence/jni/ (configure.log, build.log,
# javac.log, verify.log, system-info.log). The script exits with the exit code
# of the verification program: 0 means every check passed.

[CmdletBinding()]
param(
    [string]$RepoRoot = '',
    [string]$JavaHome = '',
    [string]$BuildDir = '',
    [string]$VsDevShell = '',
    [string]$CMake = '',
    [string]$Ninja = '',
    [switch]$SkipConfigure,
    [switch]$SkipBuild,
    [switch]$CheckAndroidWiring
)

$ErrorActionPreference = 'Stop'

# The fixtures and the log contain UTF-8 text that includes Chinese characters.
$utf8 = New-Object System.Text.UTF8Encoding($false)
[Console]::OutputEncoding = $utf8
$OutputEncoding = $utf8

if (-not $RepoRoot) {
    $RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
}
$RepoRoot = (Resolve-Path $RepoRoot).Path
if (-not $BuildDir) {
    $BuildDir = Join-Path $RepoRoot 'build\evidence\jni\cmake-build'
}
$EvidenceDir = Join-Path $RepoRoot 'build\evidence\jni'
New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null
$ClassesDir = Join-Path $EvidenceDir 'classes'
Write-Host "repo      : $RepoRoot"
Write-Host "build dir : $BuildDir"
Write-Host "evidence  : $EvidenceDir"

$script:Failures = New-Object System.Collections.Generic.List[string]

function Write-Log {
    param([string]$Path, [string]$Text)
    [System.IO.File]::WriteAllText($Path, $Text, (New-Object System.Text.UTF8Encoding($false)))
}

function Invoke-Logged {
    param([string]$Label, [string]$LogPath, [scriptblock]$Action, [string]$Note = '', [switch]$Direct)
    Write-Host "== $Label =="
    if ($Direct) {
        # Native compiler output must retain its console for /showIncludes.
        Start-Transcript -LiteralPath $LogPath -Force | Out-Null
        try {
            & $Action
            $code = $LASTEXITCODE
        } finally { Stop-Transcript | Out-Null }
        if ($code -ne 0) { throw "$Label failed with exit code $code (log: $LogPath)" }
        return
    }
    $output = & $Action 2>&1 | Out-String
    $code = $LASTEXITCODE
    $header = "[$Label] exit code $code" + $(if ($Note) { "`n$Note" } else { '' }) +
        "`n" + ('-' * 72) + "`n"
    Write-Log -Path $LogPath -Text ($header + $output)
    if ($code -ne 0) {
        Write-Host $output
        throw "$Label failed with exit code $code (log: $LogPath)"
    }
    return $output
}

function Find-FirstExisting {
    param([string[]]$Candidates)
    foreach ($candidate in $Candidates) {
        if ($candidate -and (Test-Path $candidate)) {
            return (Resolve-Path $candidate).Path
        }
    }
    return ''
}

# ---------------------------------------------------------------- toolchain ---

if (-not $JavaHome) {
    if ($env:JAVA_HOME -and (Test-Path (Join-Path $env:JAVA_HOME 'include\jni.h'))) {
        $JavaHome = $env:JAVA_HOME
    } else {
        $javac = Get-Command javac.exe -ErrorAction SilentlyContinue
        if ($javac) {
            $JavaHome = Split-Path (Split-Path $javac.Source -Parent) -Parent
        }
    }
}
if (-not $JavaHome -or -not (Test-Path (Join-Path $JavaHome 'include\jni.h'))) {
    throw "JDK with JNI headers not found. Pass -JavaHome <jdk directory> or set JAVA_HOME."
}
$JavaHome = (Resolve-Path $JavaHome).Path
$Javac = Join-Path $JavaHome 'bin\javac.exe'
$Java = Join-Path $JavaHome 'bin\java.exe'
$JvmImport = Join-Path $JavaHome 'lib\jvm.lib'
if (-not (Test-Path $JvmImport)) {
    throw "JVM import library not found: $JvmImport"
}

$vsCandidates = @(
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat',
    'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat'
)
if ($VsDevShell) {
    $vsCandidates = @($VsDevShell) + $vsCandidates
}
$VsDevShell = Find-FirstExisting -Candidates $vsCandidates
if (-not $VsDevShell) {
    throw "vcvars64.bat not found. Pass -VsDevShell <path>."
}

$vsRoots = @(
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools',
    'C:\Program Files\Microsoft Visual Studio\2022\Community',
    'C:\Program Files\Microsoft Visual Studio\2022\Professional',
    'C:\Program Files\Microsoft Visual Studio\2022\Enterprise',
    'C:\Program Files\Microsoft Visual Studio\18\Community'
)
$cmakeCandidates = @()
$ninjaCandidates = @()
$cmakeOnPath = Get-Command cmake.exe -ErrorAction SilentlyContinue
if ($cmakeOnPath) { $cmakeCandidates += $cmakeOnPath.Source }
$ninjaOnPath = Get-Command ninja.exe -ErrorAction SilentlyContinue
if ($ninjaOnPath) { $ninjaCandidates += $ninjaOnPath.Source }
foreach ($root in $vsRoots) {
    $cmakeCandidates += (Join-Path $root 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe')
    $ninjaCandidates += (Join-Path $root 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe')
}
if (-not $CMake) { $CMake = Find-FirstExisting -Candidates $cmakeCandidates }
if (-not $Ninja) { $Ninja = Find-FirstExisting -Candidates $ninjaCandidates }
if (-not $CMake) { throw "cmake.exe not found. Pass -CMake <path>." }
if (-not $Ninja) { throw "ninja.exe not found. Pass -Ninja <path>." }

Write-Host "JDK       : $JavaHome"
Write-Host "vcvars    : $VsDevShell"
Write-Host "cmake     : $CMake"
Write-Host "ninja     : $Ninja"

# --------------------------------------------------------- MSVC environment ---

Write-Host '== loading the MSVC environment =='
& cmd.exe /c "`"$VsDevShell`" >nul 2>&1 && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') {
        Set-Item -Path ("env:" + $matches[1]) -Value $matches[2] -ErrorAction SilentlyContinue
    }
}
$cl = Get-Command cl.exe -ErrorAction SilentlyContinue
if (-not $cl) {
    throw 'cl.exe is not available after loading the MSVC environment.'
}

# -------------------------------------------------------------- system info ---

$systemInfo = New-Object System.Collections.Generic.List[string]
$systemInfo.Add("timestamp        : " + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz'))
$systemInfo.Add("os               : " + [System.Environment]::OSVersion.VersionString)
$systemInfo.Add("powershell       : " + $PSVersionTable.PSVersion.ToString())
$systemInfo.Add("java home        : " + $JavaHome)
$systemInfo.Add("java             : " + ((& $Java -version 2>&1 | Out-String).Trim()))
$systemInfo.Add("javac            : " + ((& $Javac -version 2>&1 | Out-String).Trim()))
$systemInfo.Add("vcvars           : " + $VsDevShell)
$systemInfo.Add("cl               : " + ((& cl.exe 2>&1 | Select-Object -First 1) -join ' '))
$systemInfo.Add("cmake            : " + ((& $CMake --version 2>&1 | Select-Object -First 1) -join ' '))
$systemInfo.Add("ninja            : " + ((& $Ninja --version 2>&1 | Select-Object -First 1) -join ' '))
$systemInfo.Add("android sdk      : " + ($(if ($env:ANDROID_HOME -or $env:ANDROID_SDK_ROOT) { 'present in the environment' } else { 'not installed on this host' })))
$systemInfo.Add("android ndk      : outside JVM verification scope")
$systemInfo.Add("kotlinc/gradle   : outside JVM verification scope")
Write-Log -Path (Join-Path $EvidenceDir 'system-info.log') -Text ($systemInfo -join [Environment]::NewLine)
Write-Host ($systemInfo -join [Environment]::NewLine)

# ------------------------------------------------------------ native build ---

$libraryName = if ($IsWindows -or $env:OS -eq 'Windows_NT') { 'stsync_jni.dll' } else { 'libstsync_jni.so' }
$library = ''

if (-not $SkipBuild) {
    if (-not $SkipConfigure) {
        Invoke-Logged -Label 'configure (STSYNC_BUILD_JNI=ON)' `
            -LogPath (Join-Path $EvidenceDir 'configure.log') `
            -Direct -Note ("cmake -S $RepoRoot -B $BuildDir -G Ninja -DSTSYNC_BUILD_JNI=ON " +
                   "-DSTSYNC_JAVA_HOME=$JavaHome") -Action {
            & cmd.exe /c "chcp 65001 >nul && `"$CMake`" -S `"$RepoRoot`" -B `"$BuildDir`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DSTSYNC_BUILD_DESKTOP=OFF -DSTSYNC_BUILD_TESTS=OFF -DSTSYNC_BUILD_JNI=ON -DSTSYNC_WARNINGS_AS_ERRORS=OFF `"-DSTSYNC_JAVA_HOME=$($JavaHome -replace '\\', '/')`" `"-DCMAKE_MAKE_PROGRAM=$Ninja`""
        }
    }
    Invoke-Logged -Label 'build stsync_jni' -LogPath (Join-Path $EvidenceDir 'build.log') `
        -Direct -Note "cmake --build $BuildDir" -Action {
        & cmd.exe /c "chcp 65001 >nul && `"$CMake`" --build `"$BuildDir`""
    }
    $deps = & $Ninja -C $BuildDir -t deps
    $counts = @($deps | ForEach-Object { if ($_ -match '#deps (\d+)') { [int]$matches[1] } })
    if ($LASTEXITCODE -ne 0 -or $counts.Count -eq 0 -or ($counts | Measure-Object -Maximum).Maximum -le 0) {
        throw 'JNI header dependency tracking is missing or empty; use a fresh build directory.'
    }
    Write-Log -Path (Join-Path $EvidenceDir 'header-dependencies.log') -Text ($deps -join "`n")
    Write-Host ("dependency tracking: {0} objects, max {1} headers" -f $counts.Count, ($counts | Measure-Object -Maximum).Maximum)
}

$library = Get-ChildItem -Path $BuildDir -Recurse -Filter $libraryName -File -ErrorAction SilentlyContinue |
    Sort-Object LastWriteTime -Descending |
    Select-Object -First 1
if (-not $library) {
    throw "Native library $libraryName not found under $BuildDir. Run without -SkipBuild."
}
$library = $library.FullName
$libraryStamp = (Get-Item $library)
Write-Host ("native library : {0} ({1} bytes, {2})" -f $library, $libraryStamp.Length,
    $libraryStamp.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss'))

# ------------------------------------------------- android cpp entry wiring ---
#
# This is a host wiring check for apps/android/app/src/main/cpp/CMakeLists.txt:
# it proves the repository-root resolution and the core/protocol/jni
# subdirectory wiring. It is not an Android build and it does not use the NDK.

if ($CheckAndroidWiring) {
    $wiringSource = Join-Path $RepoRoot 'apps\android\app\src\main\cpp'
    $wiringBuild = Join-Path $EvidenceDir 'android-wiring-build'
    Invoke-Logged -Label 'android cpp entry wiring (host compiler, not an NDK build)' `
        -LogPath (Join-Path $EvidenceDir 'android-cmake-wiring.log') `
        -Direct -Note ("cmake -S $wiringSource -B $wiringBuild -G Ninja`n" +
               "note: hosted compiler check of the Android entry point wiring only") -Action {
        & cmd.exe /c "chcp 65001 >nul && `"$CMake`" -S `"$wiringSource`" -B `"$wiringBuild`" -G Ninja -DCMAKE_BUILD_TYPE=Release `"-DSTSYNC_JAVA_HOME=$($JavaHome -replace '\\', '/')`" `"-DCMAKE_MAKE_PROGRAM=$Ninja`""
        if ($LASTEXITCODE -eq 0) {
            & cmd.exe /c "chcp 65001 >nul && `"$CMake`" --build `"$wiringBuild`""
        }
    }
    $wiringDeps = & $Ninja -C $wiringBuild -t deps
    $wiringCounts = @($wiringDeps | ForEach-Object { if ($_ -match '#deps (\d+)') { [int]$matches[1] } })
    if ($LASTEXITCODE -ne 0 -or $wiringCounts.Count -eq 0 -or
        ($wiringCounts | Measure-Object -Maximum).Maximum -le 0) {
        throw 'Android host wiring header dependencies are empty; use a fresh wiring build directory.'
    }
    Write-Log -Path (Join-Path $EvidenceDir 'android-wiring-dependencies.log') -Text ($wiringDeps -join "`n")
}

# -------------------------------------------------------------- java build ---

if (-not ([IO.Path]::GetFullPath($ClassesDir)).StartsWith(
    (Join-Path $RepoRoot 'build') + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Class output must remain inside repository build.'
}
Remove-Item -LiteralPath $ClassesDir -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $ClassesDir | Out-Null
$javaSources = Get-ChildItem -Path (Join-Path $RepoRoot 'tests\jni\java') -Recurse -Filter *.java |
    Select-Object -ExpandProperty FullName
if (-not $javaSources) {
    throw 'No Java sources found under tests/jni/java.'
}
Invoke-Logged -Label 'javac' -LogPath (Join-Path $EvidenceDir 'javac.log') -Note (
    "javac $($JavaHome)\bin\javac.exe -encoding UTF-8 -d $ClassesDir`n" +
    "sources: $($javaSources.Count) file(s) under tests/jni/java") -Action {
    & $Javac -encoding UTF-8 -d $ClassesDir $javaSources
} | Out-Null

# ---------------------------------------------------------------- java run ---

Write-Host '== run stsync.bridge.JniVerification =='
$fixtures = Join-Path $RepoRoot 'tests\fixtures'
$verifyLog = Join-Path $EvidenceDir 'verify.log'
$runOutput = & $Java '-Dfile.encoding=UTF-8' '-Dsun.stdout.encoding=UTF-8' '-Dsun.stderr.encoding=UTF-8' `
    -cp $ClassesDir stsync.bridge.JniVerification --dll $library --fixtures $fixtures 2>&1 | Out-String
$runCode = $LASTEXITCODE
$verifyHeader = "java -cp $ClassesDir stsync.bridge.JniVerification --dll $library " +
    "--fixtures $fixtures`n" + ('-' * 72) + "`n"
Write-Log -Path $verifyLog -Text ($verifyHeader + $runOutput + "`n" + ('-' * 72) +
    "`nexit code: $runCode`n")
Write-Host $runOutput

$summary = ($runOutput -split "`r?`n" | Where-Object { $_ -match '^summary:|^RESULT:' }) -join ' | '
if ($runCode -eq 0) {
    Write-Host "JNI verification passed ($summary)"
    Write-Host "logs: $EvidenceDir"
    exit 0
}
Write-Host "JNI verification failed with exit code $runCode ($summary)"
Write-Host "log: $verifyLog"
exit $runCode
