# Repeatable P4a receive and task-recovery acceptance.
# Build the strict desktop and network tools first. All writes use EvidenceRoot
# or the desktop self-check's dedicated temporary roots.
[CmdletBinding()]
param(
    [string]$LegacyRepository = '../ST-Android同步',
    [string]$BinaryDirectory = 'build/strict-p3/apps/desktop',
    [string]$EvidenceRoot = 'build/evidence/p4a-receive',
    [string]$QtBin = 'D:/Qt/6.11.2/msvc2022_64/bin'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location $repo
$evidence = [IO.Path]::GetFullPath((Join-Path $repo $EvidenceRoot))
if (-not $evidence.StartsWith((Join-Path $repo 'build') + [IO.Path]::DirectorySeparatorChar,
                             [StringComparison]::OrdinalIgnoreCase)) {
    throw 'EvidenceRoot must be inside this repository build directory.'
}
New-Item -ItemType Directory -Force $evidence | Out-Null
$legacy = (Resolve-Path -LiteralPath $LegacyRepository).Path
$binary = (Resolve-Path -LiteralPath $BinaryDirectory).Path
$networkArguments = @{
    LegacyRepository = $legacy
    BinaryDirectory = Join-Path $binary 'tools'
    EvidenceRoot = $EvidenceRoot
    QtBin = $QtBin
}
& (Join-Path $PSScriptRoot 'acceptance-network.ps1') @networkArguments
$report = Join-Path $evidence 'desktop-self-check.txt'
$start = [Diagnostics.ProcessStartInfo]::new((Join-Path $binary 'stsync_desktop.exe'))
$start.UseShellExecute = $false
$start.CreateNoWindow = $true
$start.RedirectStandardOutput = $true
$start.RedirectStandardError = $true
$start.WorkingDirectory = $repo
$start.Environment['PATH'] = $QtBin + ';' + $env:PATH
$start.Environment['QT_QPA_PLATFORM'] = 'windows'
$start.Environment['STSYNC_SETTINGS_FILE'] = Join-Path $evidence 'settings.ini'
$start.Environment['STSYNC_LEGACY_REFERENCE'] = $legacy
foreach ($argument in @('--no-onboarding', '--demo', '--motion', 'on', '--self-check', $report)) {
    $start.ArgumentList.Add($argument)
}
$process = [Diagnostics.Process]::Start($start)
$stdout = $process.StandardOutput.ReadToEndAsync()
$stderr = $process.StandardError.ReadToEndAsync()
if (-not $process.WaitForExit(240000)) {
    $process.Kill($true)
    throw 'P4a desktop acceptance timed out'
}
$stdout.GetAwaiter().GetResult() | Set-Content -Encoding utf8 (Join-Path $evidence 'window.stdout.txt')
$stderr.GetAwaiter().GetResult() | Set-Content -Encoding utf8 (Join-Path $evidence 'window.stderr.txt')
$result = $process.ExitCode
$process.Dispose()
if ($result -ne 0) { throw "P4a desktop acceptance failed: exit $result" }
Get-ChildItem (Join-Path $repo 'build/evidence/desktop/p4a-receive-*.png') |
    Copy-Item -Destination $evidence
Get-Content $report
