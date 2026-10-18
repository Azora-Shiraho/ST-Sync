# Dedicated native runtime and real-window verification. Build strict targets
# stsync_desktop and stsync_native_acceptance before invoking this script.
[CmdletBinding()]
param(
    [string]$EvidenceRoot = 'build/evidence/p4b-window',
    [string]$QtBin = 'D:/Qt/6.11.2/msvc2022_64/bin'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$evidence = [IO.Path]::GetFullPath((Join-Path $repo $EvidenceRoot))
if (-not $evidence.StartsWith((Join-Path $repo 'build') + [IO.Path]::DirectorySeparatorChar,
    [StringComparison]::OrdinalIgnoreCase)) { throw 'EvidenceRoot must be inside repository build.' }
if (Test-Path -LiteralPath $evidence) { throw 'Use a fresh P4b evidence directory.' }
New-Item -ItemType Directory $evidence | Out-Null
& (Join-Path $PSScriptRoot 'acceptance-native.ps1') -EvidenceRoot (Join-Path $EvidenceRoot 'runtime') -QtBin $QtBin
$report = Join-Path $evidence 'desktop-self-check.txt'
$start = [Diagnostics.ProcessStartInfo]::new((Join-Path $repo 'build/strict-p3/apps/desktop/stsync_desktop.exe'))
$start.UseShellExecute = $false
$start.CreateNoWindow = $true
$start.RedirectStandardOutput = $true
$start.RedirectStandardError = $true
$start.WorkingDirectory = $repo
$start.Environment['PATH'] = $QtBin + ';' + $env:PATH
$start.Environment['QT_QPA_PLATFORM'] = 'windows'
$start.Environment['STSYNC_SETTINGS_FILE'] = Join-Path $evidence 'settings.ini'
$start.Environment.Remove('STSYNC_LEGACY_REFERENCE') | Out-Null
foreach ($argument in @('--no-onboarding', '--demo', '--motion', 'on', '--self-check', $report)) {
    $start.ArgumentList.Add($argument)
}
$process = [Diagnostics.Process]::Start($start)
try {
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit(240000)) {
        $process.Kill($true)
        throw 'P4b window verification timed out.'
    }
    $stdout.GetAwaiter().GetResult() | Set-Content -Encoding utf8 (Join-Path $evidence 'window.stdout.txt')
    $stderr.GetAwaiter().GetResult() | Set-Content -Encoding utf8 (Join-Path $evidence 'window.stderr.txt')
    if ($process.ExitCode -ne 0) { throw "P4b window verification failed: $($process.ExitCode)" }
} finally { $process.Dispose() }
Get-ChildItem (Join-Path $repo 'build/evidence/desktop/p4b-connect-*.png') | Copy-Item -Destination $evidence
Get-Content -LiteralPath $report
