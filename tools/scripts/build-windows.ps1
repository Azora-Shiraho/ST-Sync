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
    [string]$VsDevShell = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat',
    [switch]$SkipTests,
    [switch]$Reconfigure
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

$cmake = (Get-Command cmake.exe -ErrorAction SilentlyContinue).Source
if (-not $cmake) {
    $cmake = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
}
if (-not (Test-Path $cmake)) {
    throw "cmake.exe not found. Provide it on PATH or adjust the script."
}
Write-Host "cmake: $cmake"

if ($Reconfigure -or $true) {
    Write-Host "== configure ($Preset) =="
    & $cmake --preset $Preset
    if ($LASTEXITCODE -ne 0) { throw "configure failed with exit code $LASTEXITCODE" }
}

Write-Host "== build ($Preset) =="
& $cmake --build --preset $Preset
if ($LASTEXITCODE -ne 0) { throw "build failed with exit code $LASTEXITCODE" }

if (-not $SkipTests) {
    Write-Host "== test ($Preset) =="
    & $cmake --build --preset $Preset --target stsync_emit_protocol_fixtures 2>$null
    & ctest --preset $Preset
    if ($LASTEXITCODE -ne 0) { throw "tests failed with exit code $LASTEXITCODE" }
}

Write-Host "== done =="