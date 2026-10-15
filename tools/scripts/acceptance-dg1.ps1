# ST-Sync DG1 acceptance entry script.
#
# Configures and builds the DG1 tools on their own (apps/desktop/tools), generates
# the fixed directory fixture under build/, runs the acceptance runner against it
# and checks that two runs of the same fixture reach the same conclusions.
#
# Usage:
#   pwsh -File tools/scripts/acceptance-dg1.ps1
#   pwsh -File tools/scripts/acceptance-dg1.ps1 -SkipBuild
#   pwsh -File tools/scripts/acceptance-dg1.ps1 -RemoveFixture
#
# Parameters:
#   -FixtureRoot    fixture root, default build/dg1-fixtures (only written under the
#                   repository build directory)
#   -ReportPath     acceptance report, default build/evidence/desktop/dg1-acceptance.txt
#   -ProfileDir     directory used by the profile round trip,
#                   default build/evidence/desktop/dg1-profile
#   -BuildDir       standalone CMake build directory, default build/dg1-tools
#   -VsDevShell     vcvars batch file, default the MSVC 2022 BuildTools path used by
#                   tools/scripts/build-windows.ps1
#   -SkipBuild      use the binaries already present in -BuildDir
#   -RemoveFixture  remove the fixture at the end (resets the deny entry first)
#
# Exit code: the acceptance runner's own code, so a failed must-pass item makes
# this script fail as well. Two runs whose conclusion fingerprints differ also
# fail the script.
#
# The console code page is switched to UTF-8 for every external command and the
# build output is never piped: Ninja reads the /showIncludes prefix that cl.exe
# writes in the console code page, and a pipe between the two would break the
# header dependency records.

[CmdletBinding()]
param(
    [string]$FixtureRoot = 'build/dg1-fixtures',
    [string]$ReportPath = 'build/evidence/desktop/dg1-acceptance.txt',
    [string]$ProfileDir = 'build/evidence/desktop/dg1-profile',
    [string]$BuildDir = 'build/dg1-tools',
    [string]$VsDevShell = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat',
    [switch]$SkipBuild,
    [switch]$RemoveFixture
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
Set-Location $repoRoot

function Get-AbsolutePath {
    param([string]$Path)
    if ([System.IO.Path]::IsPathRooted($Path)) { return $Path }
    return (Join-Path $repoRoot $Path)
}

$fixturePath = Get-AbsolutePath $FixtureRoot
$reportFile = Get-AbsolutePath $ReportPath
$profilePath = Get-AbsolutePath $ProfileDir
$buildPath = Get-AbsolutePath $BuildDir
$secondReport = Join-Path $buildPath 'dg1-acceptance-second.txt'

# Every external command runs through cmd.exe with the UTF-8 console code page.
$consoleCodePage = 'chcp 65001 >nul && '

if (-not $SkipBuild) {
    if (-not (Test-Path $VsDevShell)) {
        throw "Visual Studio environment script not found: $VsDevShell"
    }
    Write-Host '== loading MSVC environment =='
    & cmd.exe /c "`"$VsDevShell`" >nul 2>&1 && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') {
            Set-Item -Path ("env:" + $matches[1]) -Value $matches[2] -ErrorAction SilentlyContinue
        }
    }
}

$cmake = (Get-Command cmake.exe -ErrorAction SilentlyContinue).Source
if (-not $cmake) {
    $cmake = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
}
if (-not (Test-Path $cmake)) {
    throw 'cmake.exe not found. Provide it on PATH or adjust the script.'
}
$ninja = (Get-Command ninja.exe -ErrorAction SilentlyContinue).Source
if (-not $ninja) {
    $candidate = Join-Path (Split-Path (Split-Path $cmake -Parent) -Parent) 'Ninja\ninja.exe'
    if (Test-Path $candidate) { $ninja = $candidate }
}

$fixtureTool = Join-Path $buildPath 'stsync_dg1_fixture.exe'
$acceptanceTool = Join-Path $buildPath 'stsync_dg1_acceptance.exe'

if (-not $SkipBuild) {
    Write-Host "cmake: $cmake"
    Write-Host '== configure DG1 tools (standalone) =='
    Write-Host "cmake -S apps/desktop/tools -B $buildPath -G Ninja -DSTSYNC_DG1_STANDALONE=ON"
    & cmd.exe /c "$consoleCodePage`"$cmake`" -S apps/desktop/tools -B `"$buildPath`" -G Ninja -DSTSYNC_DG1_STANDALONE=ON -DCMAKE_BUILD_TYPE=Release"
    if ($LASTEXITCODE -ne 0) { throw "configure failed with exit code $LASTEXITCODE" }

    Write-Host '== build DG1 tools =='
    & cmd.exe /c "$consoleCodePage`"$cmake`" --build `"$buildPath`""
    if ($LASTEXITCODE -ne 0) { throw "build failed with exit code $LASTEXITCODE" }

    # Ninja records the header dependencies of every object file from the
    # /showIncludes output of cl.exe. All zero means an incremental build would mix
    # object files built against different headers, so it is treated as a failure.
    if ($ninja -and (Test-Path $buildPath)) {
        Write-Host '== verify header dependency tracking =='
        Push-Location $buildPath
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
            Write-Warning "no dependency entries found in $buildPath; skipping the dependency check"
        } elseif ($maxDeps -le 0) {
            throw ("header dependency tracking is broken: all $entries object files record 0 headers; " +
                'configure and build with the same UTF-8 console code page (this script runs both through chcp 65001).')
        } else {
            Write-Host "dependency tracking: max $maxDeps headers per object file across $entries object files"
        }
    }
}

foreach ($tool in @($fixtureTool, $acceptanceTool)) {
    if (-not (Test-Path $tool)) { throw "tool not found: $tool (build it first or drop -SkipBuild)" }
}

Write-Host '== generate DG1 fixture =='
Write-Host "$fixtureTool --root $fixturePath --clean"
& cmd.exe /c "$consoleCodePage`"$fixtureTool`" --root `"$fixturePath`" --clean"
if ($LASTEXITCODE -ne 0) { throw "fixture generation failed with exit code $LASTEXITCODE" }

Write-Host '== run DG1 acceptance (first run) =='
& cmd.exe /c "$consoleCodePage`"$acceptanceTool`" --fixture `"$fixturePath`" --report `"$reportFile`" --profile-dir `"$profilePath`""
$firstExit = $LASTEXITCODE

if (-not (Test-Path $reportFile)) { throw "acceptance report not written: $reportFile" }
$firstFingerprint = (Select-String -Path $reportFile -Pattern '^结论指纹=(.+)$').Matches.Groups[1].Value
if (-not $firstFingerprint) { throw "conclusion fingerprint not found in $reportFile" }

# Second run from a freshly generated fixture: the conclusions must be identical.
Write-Host '== run DG1 acceptance (second run, regenerated fixture) =='
& cmd.exe /c "$consoleCodePage`"$fixtureTool`" --root `"$fixturePath`" --clean" > $null
if ($LASTEXITCODE -ne 0) { throw "fixture regeneration failed with exit code $LASTEXITCODE" }
& cmd.exe /c "$consoleCodePage`"$acceptanceTool`" --fixture `"$fixturePath`" --report `"$secondReport`" --profile-dir `"$profilePath`""
$secondExit = $LASTEXITCODE

if (-not (Test-Path $secondReport)) { throw "second acceptance report not written: $secondReport" }
$secondFingerprint = (Select-String -Path $secondReport -Pattern '^结论指纹=(.+)$').Matches.Groups[1].Value
Remove-Item -Force $secondReport -ErrorAction SilentlyContinue

if ($firstFingerprint -ne $secondFingerprint) {
    throw ("two runs reached different conclusions: first=$firstFingerprint second=$secondFingerprint")
}
if ($firstExit -ne $secondExit) {
    throw "two runs returned different exit codes: first=$firstExit second=$secondExit"
}

Write-Host ''
Write-Host '== DG1 acceptance summary =='
Select-String -Path $reportFile -Pattern '^(必过项|仅记录项|结论指纹|结论)[=：]' | ForEach-Object { $_.Line }
Write-Host "报告：$reportFile"
Write-Host "样本：$fixturePath"
Write-Host "两次运行结论一致，结论指纹=$firstFingerprint"

if ($RemoveFixture) {
    Write-Host '== remove fixture =='
    # The unreadable scenario carries a deny entry, so access is reset first.
    & cmd.exe /c "icacls `"$fixturePath`" /reset /T /C /Q >nul 2>&1"
    if (Test-Path $fixturePath) { Remove-Item -Recurse -Force $fixturePath }
}

exit $firstExit
