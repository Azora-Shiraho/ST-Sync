# Repeatable P3/DG7 evidence. Run after the strict build and DG3 target build.
# All writes go to EvidenceRoot; ReferenceLauncher is inspected read-only.
[CmdletBinding()]
param(
    [string]$BinaryDirectory = 'build/strict-p3/apps/desktop',
    [string]$EvidenceRoot = 'build/evidence/p3-final-20261016',
    [string]$ReferenceLauncher = 'C:/RunCode/AI/SillyTavern/SillyTavern-Launcher',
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
New-Item -ItemType Directory -Force -Path $evidence | Out-Null
$binary = (Resolve-Path $BinaryDirectory).Path
$launcher = (Resolve-Path -LiteralPath $ReferenceLauncher).Path
$referenceSt = Join-Path $launcher 'SillyTavern'
function Run-Evidence([string]$Program, [string[]]$Arguments, [string]$Label, [int]$Timeout = 180000) {
    $start = [Diagnostics.ProcessStartInfo]::new($Program)
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.WorkingDirectory = $repo
    $start.Environment['PATH'] = $QtBin + ';' + $env:PATH
    $start.Environment['STSYNC_SETTINGS_FILE'] = Join-Path $evidence 'settings.ini'
    $start.Environment['STSYNC_LAUNCHER_REFERENCE'] = $launcher
    foreach ($argument in $Arguments) { $start.ArgumentList.Add($argument) }
    $process = [Diagnostics.Process]::Start($start)
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit($Timeout)) {
        $process.Kill($true)
        throw "$Label timed out"
    }
    $stdout.GetAwaiter().GetResult() | Set-Content -Encoding utf8 (Join-Path $evidence "$Label.stdout.txt")
    $stderr.GetAwaiter().GetResult() | Set-Content -Encoding utf8 (Join-Path $evidence "$Label.stderr.txt")
    $result = $process.ExitCode
    $process.Dispose()
    if ($result -ne 0) { throw "$Label failed: exit $result" }
    Write-Host "$Label : passed"
}
$exe = Join-Path $binary 'stsync_desktop.exe'
Run-Evidence $exe @('--no-onboarding', '--verify-install', (Join-Path $evidence 'dg7-install.txt'),
    '--verify-install-root', (Join-Path $evidence 'install'), '--verify-mirror',
    ('file:///' + $referenceSt.Replace('\', '/'))) 'dg7' 600000
Run-Evidence $exe @('--no-onboarding', '--verify-plugins', (Join-Path $evidence 'plugins.txt'),
    '--verify-plugins-root', $referenceSt) 'plugins'
Run-Evidence (Join-Path $binary 'stsync_sync_tests.exe') @() 'sync-tests'
foreach ($round in 1..2) {
    Run-Evidence (Join-Path $binary 'tools/stsync_dg3_acceptance.exe') @('--work', (Join-Path $evidence "dg3-$round"), '--keep') "dg3-$round"
    if (-not (Test-Path -LiteralPath (Join-Path $evidence "dg3-$round/dg3-report.txt"))) {
        throw "DG3 round $round did not write to the requested evidence directory"
    }
}
$fingerprints = foreach ($round in 1..2) {
    Get-Content -LiteralPath (Join-Path $evidence "dg3-$round.stdout.txt") |
        Where-Object { $_ -like '结论指纹=*' }
}
if ($fingerprints.Count -ne 2 -or $fingerprints[0] -ne $fingerprints[1]) {
    throw 'DG3 fingerprints differ or are missing'
}
foreach ($theme in 'light', 'dark') {
    Run-Evidence $exe @('--no-onboarding', '--demo', '--page', 'sync', '--theme', $theme,
        '--scale', $(if ($theme -eq 'dark') { '1.5' } else { '1' }),
        '--motion', 'off', '--capture', (Join-Path $evidence "sync-$theme.png"),
        '--capture-delay', '1800', '--exit-after', '3000') "window-$theme"
}
Write-Host "Evidence: $evidence"
