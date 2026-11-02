# Runs only the new, hash-identified offline test entry. Never use this runner
# for older candidates lacking that entry. Keeps all extracted files/evidence.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Archive,
    [Parameter(Mandatory)][string]$ExpectedExecutableSha256,
    [Parameter(Mandatory)][string]$EvidenceRoot
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$root = [IO.Path]::GetFullPath($EvidenceRoot)
$build = [IO.Path]::GetFullPath((Join-Path $repo 'build')).TrimEnd('\') + '\'
if (!$root.StartsWith($build, [StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $root)) {
    throw 'Use a fresh evidence directory inside this checkout build directory.'
}
New-Item -ItemType Directory -Path $root | Out-Null
$extract = Join-Path $root 'extracted'
[IO.Compression.ZipFile]::ExtractToDirectory([IO.Path]::GetFullPath($Archive), $extract)
$exe = Join-Path $extract 'ST-Sync\stsync_desktop.exe'
$exeHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $exe).Hash
if ($exeHash -ne $ExpectedExecutableSha256) { throw 'Extracted executable differs from the reviewed offline-entry build.' }
$poison = Join-Path $root 'inherited-synthetic-state'
New-Item -ItemType Directory -Path $poison | Out-Null
$poisonSettings = Join-Path $poison 'settings.ini'
$poisonProfile = Join-Path $poison 'profile.json'
Set-Content -LiteralPath $poisonSettings -Value '[synthetic]preserve=1' -Encoding utf8
Set-Content -LiteralPath $poisonProfile -Value '{"synthetic":"must-not-load"}' -Encoding utf8
$before = @($poisonSettings, $poisonProfile | ForEach-Object {
    [pscustomobject]@{path=$_;sha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $_).Hash}
})
function Invoke-Isolated {
    param([string[]]$Arguments, [string]$Tag)
    $start = [Diagnostics.ProcessStartInfo]::new($exe)
    $start.UseShellExecute = $false
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.WorkingDirectory = $root
    $start.Environment['PATH'] = (Split-Path $exe -Parent) + ';' + $env:SystemRoot + '\System32'
    $start.Environment['QT_QPA_PLATFORM'] = 'windows'
    $start.Environment['QT_PLUGIN_PATH'] = Split-Path $exe -Parent
    $start.Environment['QT_QPA_PLATFORM_PLUGIN_PATH'] = Join-Path (Split-Path $exe -Parent) 'platforms'
    $start.Environment['STSYNC_SETTINGS_FILE'] = $poisonSettings
    $start.Environment['STSYNC_RUN_STORE_DIR'] = Join-Path $poison 'run-store'
    $start.Environment['STSYNC_NATIVE_IDENTITY_FILE'] = Join-Path $poison 'identity'
    $start.Environment['APPDATA'] = Join-Path $root 'appdata'
    $start.Environment['LOCALAPPDATA'] = Join-Path $root 'local-appdata'
    $start.Environment['npm_config_offline'] = 'true'
    $start.Environment['GIT_ALLOW_PROTOCOL'] = 'file'
    foreach ($argument in $Arguments) { $start.ArgumentList.Add($argument) }
    $process = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (!$process.WaitForExit(90000)) {
            $process.Kill($true)
            throw "Offline package check timed out: $Tag"
        }
        $stdout.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $root "$Tag.stdout.txt") -Encoding utf8
        $stderr.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $root "$Tag.stderr.txt") -Encoding utf8
        return $process.ExitCode
    } finally { $process.Dispose() }
}
$report = Join-Path $root 'offline-self-check.txt'
$runs = Join-Path $root 'runs'
$code = Invoke-Isolated -Tag 'offline' -Arguments @('--offline-self-check-root', $runs,
    '--self-check', $report, '--no-onboarding', '--demo', '--motion', 'on')
if ($code -ne 0 -or !(Test-Path -LiteralPath $report)) { throw "Offline package self-check failed: $code" }
$bootstrapFile = @(Get-ChildItem -LiteralPath $runs -Filter bootstrap.json -Recurse)
if ($bootstrapFile.Count -ne 1) { throw 'Expected exactly one fresh bootstrap record.' }
$bootstrap = Get-Content -LiteralPath $bootstrapFile[0].FullName -Raw | ConvertFrom-Json
if (!$bootstrap.networkDisabledBeforeWindow -or $bootstrap.profileExistedBeforeWindow -or
    !$bootstrap.profile.StartsWith($bootstrap.root, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Bootstrap isolation assertion failed.'
}
$rejectedRoot = Join-Path $root 'rejected-run'
$negative = Invoke-Isolated -Tag 'refused-profile-override' -Arguments @(
    '--offline-self-check-root', $rejectedRoot, '--self-check', (Join-Path $root 'rejected.txt'),
    '--profile-file', $poisonProfile)
if ($negative -ne 2 -or (Test-Path -LiteralPath $rejectedRoot)) { throw 'Unsafe option was not rejected before bootstrap.' }
foreach ($item in $before) {
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $item.path).Hash -ne $item.sha256) {
        throw 'Inherited synthetic state was modified.'
    }
}
[ordered]@{
    archiveSha256=(Get-FileHash -Algorithm SHA256 -LiteralPath $Archive).Hash
    executableSha256=$exeHash
    executable=$exe
    report=$report
    bootstrap=$bootstrap
    selfCheckExitCode=$code
    forbiddenOverrideExitCode=$negative
    inheritedSyntheticStateUnchanged=$true
    oldCandidateExecuted=$false
} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $root 'package-result.json') -Encoding utf8
Write-Host "Offline package verification passed: $root"
