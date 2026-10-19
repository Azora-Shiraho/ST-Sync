[CmdletBinding()]
param([string]$EvidenceRoot = 'build/evidence/ui-matrix', [string]$QtBin = 'D:/Qt/6.11.2/msvc2022_64/bin',
    [Parameter(Mandatory)][ValidateSet(1, 1.25, 1.5, 2)][double]$SystemScale)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$evidence = [IO.Path]::GetFullPath((Join-Path $repo $EvidenceRoot))
if (-not $evidence.StartsWith((Join-Path $repo 'build') + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) { throw 'Evidence must be inside repository build.' }
if (Test-Path -LiteralPath $evidence) { throw 'Use a fresh evidence directory.' }
New-Item -ItemType Directory $evidence | Out-Null
$scales = @($SystemScale.ToString([Globalization.CultureInfo]::InvariantCulture))
foreach ($scale in $scales) {
    $directory = Join-Path $evidence ('dpr-' + $scale)
    New-Item -ItemType Directory $directory | Out-Null
    $start = [Diagnostics.ProcessStartInfo]::new((Join-Path $repo 'build/strict-p3/apps/desktop/stsync_desktop.exe'))
    $start.UseShellExecute = $false
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.WorkingDirectory = $repo
    $start.Environment['PATH'] = $QtBin + ';' + $env:PATH
    $start.Environment['QT_QPA_PLATFORM'] = 'windows'
    $start.Environment['QT_ENABLE_HIGHDPI_SCALING'] = '1'
    $start.Environment.Remove('QT_SCALE_FACTOR') | Out-Null
    $start.Environment.Remove('QT_SCREEN_SCALE_FACTORS') | Out-Null
    $start.Environment['STSYNC_UI_EXPECTED_DPR'] = $scale
    $start.Environment['STSYNC_SETTINGS_FILE'] = Join-Path $directory 'settings.ini'
    $start.Environment['STSYNC_NATIVE_IDENTITY_FILE'] = Join-Path $directory 'identity'
    foreach ($argument in @('--no-onboarding', '--visual-check', $directory)) { $start.ArgumentList.Add($argument) }
    $process = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(120000)) { $process.Kill($true); throw 'UI matrix timed out.' }
        $stdout.GetAwaiter().GetResult() | Set-Content -Encoding utf8 (Join-Path $directory 'stdout.txt')
        $stderr.GetAwaiter().GetResult() | Set-Content -Encoding utf8 (Join-Path $directory 'stderr.txt')
        if ($process.ExitCode -ne 0) { throw "UI matrix failed for scale $scale; inspect $directory/checks.txt" }
    } finally { $process.Dispose() }
}
