# Run only in an approved MSVC developer shell with CMake/Ninja/Qt 6.11.2.
# Do not pipe this script or the configure/build calls through Tee-Object.
[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$Repo,
      [string]$QtBin='D:\Qt\6.11.2\msvc2022_64\bin',
      [string]$Python='python',
      [switch]$WindowsStampCandidate)
$ErrorActionPreference = 'Stop'
$Repo = (Resolve-Path $Repo).Path
$cmake = (Get-Command cmake.exe -ErrorAction Stop).Source
$ninja = (Get-Command ninja.exe -ErrorAction Stop).Source
$null = Get-Command cl.exe -ErrorAction Stop
$artifact = $PSScriptRoot
$candidateName = if ($WindowsStampCandidate) { 'stamp-copy-candidate-' } else { '' }
$candidateOption = if ($WindowsStampCandidate) { 'ON' } else { 'OFF' }
$build = Join-Path $Repo ('build\bootstrap-profile-' + $candidateName + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
$inject = Join-Path $artifact 'inject_profile.cmake'
$overlay = Join-Path $build 'profile-overlay'
$source = Join-Path $Repo 'apps\desktop\src\runtime\native_bootstrap.cpp'
$expected = '1d38cceaf882261b7bc325ba7a5645c90af72d68d2741e470d28601fb496cc6e'
$overlayArguments = @((Join-Path $artifact 'make_overlay.py'), '--source', $source, '--output', $overlay, '--expected-sha256', $expected)
if ($WindowsStampCandidate) { $overlayArguments += '--windows-stamp-candidate' }
& $Python @overlayArguments
if ($LASTEXITCODE -ne 0) { throw 'Profiling source hash guard or overlay generation failed.' }
Push-Location $Repo
try {
    # The preset preserves strict warnings and supported Qt/MSVC options.
    & cmd.exe /c "chcp 65001 >nul && `"$cmake`" --preset windows-msvc-strict -B `"$build`" -DCMAKE_PROJECT_STSync_INCLUDE=`"$inject`" -DSTSYNC_ENABLE_BOOTSTRAP_PROFILE=ON -DSTSYNC_BOOTSTRAP_PROFILE_OVERLAY_DIR=`"$overlay`" -DSTSYNC_ENABLE_WINDOWS_STAMP_COPY_CANDIDATE=$candidateOption"
    if ($LASTEXITCODE -ne 0) { throw 'Profile configure failed.' }
    & cmd.exe /c "chcp 65001 >nul && `"$cmake`" --build `"$build`" --target stsync_desktop_tests"
    if ($LASTEXITCODE -ne 0) { throw 'Profile build failed.' }
    $deps = & $ninja -C $build -t deps
    $depCounts = @($deps | ForEach-Object { if ($_ -match '#deps (\d+)') { [int]$matches[1] } })
    if ($depCounts.Count -eq 0 -or ($depCounts | Measure-Object -Maximum).Maximum -le 0) {
        throw 'Missing or invalid compiler header dependencies.'
    }
    $exe = Join-Path $build 'apps\desktop\stsync_desktop_tests.exe'
    if (-not (Test-Path $exe)) { throw 'Desktop test executable missing.' }
    $state = Join-Path $build 'profile-state'
    $environment = @{
        PATH = "$QtBin;$env:PATH"
        STSYNC_RUN_STORE_DIR = Join-Path $state 'run-store'
        STSYNC_SETTINGS_FILE = Join-Path $state 'settings.ini'
        APPDATA = Join-Path $state 'appdata-roaming'
        LOCALAPPDATA = Join-Path $state 'appdata-local'
    }
    $saved = @{}
    foreach ($key in $environment.Keys) { $saved[$key] = [Environment]::GetEnvironmentVariable($key, 'Process') }
    foreach ($dir in @($state, $environment.STSYNC_RUN_STORE_DIR, $environment.APPDATA, $environment.LOCALAPPDATA)) {
        New-Item -ItemType Directory -Path $dir -Force | Out-Null
    }
    try {
        foreach ($key in $environment.Keys) { [Environment]::SetEnvironmentVariable($key, $environment[$key], 'Process') }
        $results = @()
        foreach ($filter in @(
            'native_bootstrap_paged_index_exceeds_daily_limit_and_survives_restart',
            'native_bootstrap_space_refusal_at_each_writer_phase_never_leaves_a_complete_copy',
            'native_bootstrap_cancel_during_index_merge_retains_source_and_removes_incomplete_copy')) {
            $log = Join-Path $build ($filter + '.log')
            $stdoutLog = Join-Path $build ($filter + '.stdout.log')
            $stderrLog = Join-Path $build ($filter + '.stderr.log')
            $timer = [Diagnostics.Stopwatch]::StartNew()
            # Windows PowerShell 5.1 can treat redirected native stderr as a
            # terminating NativeCommandError. Let the process API capture the
            # two streams directly, without PowerShell error decoration.
            $process = Start-Process -FilePath $exe -ArgumentList $filter -NoNewWindow -Wait -PassThru `
                -RedirectStandardOutput $stdoutLog -RedirectStandardError $stderrLog
            $code = $process.ExitCode
            $timer.Stop()
            if ($null -eq $code) { throw "Missing test exit code. Evidence: $stdoutLog and $stderrLog" }
            $output = Get-Content -Raw $stdoutLog
            $diagnostic = Get-Content -Raw $stderrLog
            [IO.File]::WriteAllText($log, ($output + "`n" + $diagnostic), [Text.UTF8Encoding]::new($false))
            if ($output -notmatch '(?m)^1 case\(s\) executed\s*$') {
                throw "Expected exactly one executed test for $filter. Evidence: $log"
            }
            $summary = Join-Path $build ($filter + '.profile.json')
            & $Python (Join-Path $artifact 'summarize.py') $stderrLog --output $summary
            if ($LASTEXITCODE -ne 0) { throw "Profiling log validation failed: $log" }
            $results += [pscustomobject]@{ test=$filter; windows_stamp_candidate=[bool]$WindowsStampCandidate; exit_code=$code; wall_ms=$timer.ElapsedMilliseconds; log=$log; profile=$summary }
            $results | ConvertTo-Json | Set-Content -Encoding utf8 (Join-Path $build 'profile-results.json')
            Write-Host "$filter exit=$code elapsed=$($timer.ElapsedMilliseconds)ms log=$log"
        }
    } finally {
        foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key, $saved[$key], 'Process') }
    }
    Write-Host "Evidence: $build"
    if (@($results | Where-Object { $_.exit_code -ne 0 }).Count -gt 0) {
        throw 'One or more original tests failed; profiling results are diagnostic, not a passing regression.'
    }
} finally { Pop-Location }
