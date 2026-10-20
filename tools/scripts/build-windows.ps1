# ST-Sync Windows build helper.
#
# Loads the Visual Studio environment that matches the Qt 6.11.2 MSVC 2022
# package, then configures, builds and tests the requested preset.
#
# Usage:
#   pwsh -File tools/scripts/build-windows.ps1                     # preset windows-msvc
#   pwsh -File tools/scripts/build-windows.ps1 -Preset core-only    # no Qt needed
#   pwsh -File tools/scripts/build-windows.ps1 -Preset windows-msvc -SkipTests

[CmdletBinding()]
param(
    [string]$Preset = 'windows-msvc',
    [ValidatePattern('^[A-Za-z0-9_-]+$')]
    [string[]]$Targets = @(),
    [string]$VsDevShell = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat',
    [switch]$SkipTests
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
Set-Location $repoRoot

if (-not (Test-Path $VsDevShell)) {
    throw "Visual Studio environment script not found: $VsDevShell"
}

Write-Host "== loading MSVC environment =="
& cmd.exe /c "`"$VsDevShell`" >nul 2>&1 && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') {
        Set-Item -Path ("env:" + $matches[1]) -Value $matches[2] -ErrorAction SilentlyContinue
    }
}

# Ninja records the header dependencies of an object file from the
# /showIncludes output of cl.exe and strips those lines with the prefix stored
# in CMakeFiles/rules.ninja. cl.exe writes that prefix in the console output
# code page and CMake decodes it with a fixed code page: when the two disagree,
# the prefix is stored mis-decoded, Ninja matches nothing, every object file is
# recorded with zero header dependencies, and editing a header silently leaves a
# binary that mixes object files built against different headers. Such a binary
# crashed with heap corruption here. Running the whole toolchain with the UTF-8
# console code page keeps both sides consistent; cmake/stsync_header_dependencies.cmake
# and the dependency check below fail the run if tracking is still broken.
$consoleCodePage = 'chcp 65001 >nul && '

$cmake = (Get-Command cmake.exe -ErrorAction SilentlyContinue).Source
if (-not $cmake) {
    $cmake = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
}
if (-not (Test-Path $cmake)) {
    throw "cmake.exe not found. Provide it on PATH or adjust the script."
}
Write-Host "cmake: $cmake"

Write-Host "== configure ($Preset) =="
& cmd.exe /c "$consoleCodePage`"$cmake`" --preset $Preset"
if ($LASTEXITCODE -ne 0) { throw "configure failed with exit code $LASTEXITCODE" }

Write-Host "== build ($Preset) =="
$targetArguments = if ($Targets.Count -gt 0) { ' --target ' + ($Targets -join ' ') } else { '' }
& cmd.exe /c "$consoleCodePage`"$cmake`" --build --preset $Preset$targetArguments"
if ($LASTEXITCODE -ne 0) { throw "build failed with exit code $LASTEXITCODE" }

Write-Host "== verify header dependency tracking =="
function Get-PresetBinaryDir {
    param([string]$Name)
    $presets = Get-Content (Join-Path $repoRoot 'CMakePresets.json') -Raw | ConvertFrom-Json
    $preset = $presets.configurePresets | Where-Object { $_.name -eq $Name } | Select-Object -First 1
    if (-not $preset -or -not $preset.binaryDir) { return '' }
    return $preset.binaryDir.Replace('${sourceDir}', $repoRoot)
}

$ninja = (Get-Command ninja.exe -ErrorAction SilentlyContinue).Source
if (-not $ninja) {
    $candidate = Join-Path (Split-Path (Split-Path $cmake -Parent) -Parent) 'Ninja\ninja.exe'
    if (Test-Path $candidate) { $ninja = $candidate }
}

$binaryDir = Get-PresetBinaryDir -Name $Preset
if ($ninja -and $binaryDir -and (Test-Path $binaryDir)) {
    Push-Location $binaryDir
    try { $depsText = & $ninja -t deps 2>$null } finally { Pop-Location }
    $maxDeps = 0
    $entries = 0
    foreach ($line in @($depsText)) {
        if ($line -match '#deps (\d+)') {
            $count = [int]$matches[1]
            $entries += 1
            if ($count -gt $maxDeps) { $maxDeps = $count }
        }
    }
    if ($entries -eq 0) {
        Write-Warning "no dependency entries found in $binaryDir; skipping the dependency check"
    } elseif ($maxDeps -le 0) {
        throw ("header dependency tracking is broken: all $entries object files record 0 headers, " +
            "so an incremental build would mix object files built against different headers. " +
            "Configure and build with the same UTF-8 console code page (the script runs both " +
            "through 'chcp 65001'; configure and build must not disagree).")
    } else {
        Write-Host "dependency tracking: max $maxDeps headers per object file across $entries object files"
    }
} else {
    Write-Warning "ninja or the preset binary directory was not found; skipping the dependency check"
}

if (-not $SkipTests) {
    Write-Host "== test ($Preset) =="
    $testRun = Get-Date -Format 'yyyyMMdd-HHmmss-fff'
    $testRoot = Join-Path $repoRoot "build/evidence/windows-ctest-$Preset-$testRun"
    $testEnvironment = @{
        STSYNC_RUN_STORE_DIR = Join-Path $testRoot 'run-store'
        STSYNC_SETTINGS_FILE = Join-Path $testRoot 'settings.ini'
        APPDATA = Join-Path $testRoot 'appdata-roaming'
        LOCALAPPDATA = Join-Path $testRoot 'appdata-local'
    }
    foreach ($path in @($testEnvironment.Values | Where-Object { $_ -ne $testEnvironment.STSYNC_SETTINGS_FILE })) {
        New-Item -ItemType Directory -Force -Path $path | Out-Null
    }
    $previousEnvironment = @{}
    foreach ($name in $testEnvironment.Keys) {
        $previousEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
        [Environment]::SetEnvironmentVariable($name, $testEnvironment[$name], 'Process')
    }
    $testExitCode = 1
    try {
        & cmd.exe /c "$consoleCodePage ctest --preset $Preset"
        $testExitCode = $LASTEXITCODE
    } finally {
        foreach ($name in $previousEnvironment.Keys) {
            [Environment]::SetEnvironmentVariable($name, $previousEnvironment[$name], 'Process')
        }
    }
    if ($testExitCode -ne 0) { throw "tests failed with exit code $testExitCode" }
}

Write-Host "== done =="
