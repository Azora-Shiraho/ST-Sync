# Synthetic schema-1 compatibility across separate processes. This is not a
# substitute for executing an old application during a real package upgrade.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$EvidenceRoot,
    [string]$QtBin = 'D:\Qt\6.11.2\msvc2022_64\bin'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$root = [IO.Path]::GetFullPath($EvidenceRoot)
$build = [IO.Path]::GetFullPath((Join-Path $repo 'build')).TrimEnd('\') + '\'
if (!$root.StartsWith($build, [StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $root)) {
    throw 'Use a fresh evidence directory inside this checkout build directory.'
}
$exe = Join-Path $repo 'build\strict-p3\apps\desktop\stsync_desktop_tests.exe'
if (!(Test-Path -LiteralPath $exe) -or !(Test-Path -LiteralPath (Join-Path $QtBin 'Qt6Core.dll'))) {
    throw 'Build the strict desktop tests with the existing Qt installation first.'
}
New-Item -ItemType Directory -Path $root | Out-Null
$fixture = Join-Path $root 'synthetic legacy state'
$results = @()
foreach ($stage in @('fail', 'recover', 'verify', 'verify')) {
    $tag = '{0}-{1}' -f $results.Count, $stage
    $start = [Diagnostics.ProcessStartInfo]::new($exe)
    $start.UseShellExecute = $false
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.WorkingDirectory = $root
    # Tool discovery needs existing Node/npm paths. Every command execution is
    # injected, and the helper enables the offline policy before Qt startup.
    $start.Environment['PATH'] = "$QtBin;C:\Program Files\nodejs;$env:SystemRoot\System32"
    $start.Environment['APPDATA'] = Join-Path $root 'appdata'
    $start.Environment['LOCALAPPDATA'] = Join-Path $root 'local-appdata'
    $start.Environment['TEMP'] = $root
    $start.Environment['TMP'] = $root
    foreach ($arg in @('--release-state-fixture', $fixture, $stage)) { $start.ArgumentList.Add($arg) }
    $process = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (!$process.WaitForExit(30000)) { $process.Kill($true); throw "Fixture timed out: $tag" }
        $stdout.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $root "$tag.stdout.txt") -Encoding utf8
        $stderr.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $root "$tag.stderr.txt") -Encoding utf8
        if ($process.ExitCode -ne 0) { throw "Fixture failed: $tag, exit $($process.ExitCode)" }
        $results += [pscustomobject]@{stage=$stage;pid=$process.Id;exitCode=$process.ExitCode}
        Get-ChildItem -LiteralPath $fixture -Recurse -File | ForEach-Object {
            [pscustomobject]@{path=$_.FullName.Substring($fixture.Length);sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash}
        } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $root "$tag.files.json") -Encoding utf8
    } finally { $process.Dispose() }
}
[ordered]@{
    testExecutable=$exe
    testExecutableSha256=(Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash
    fixture=$fixture
    stages=$results
    oldCandidateExecuted=$false
    realDependenciesExecuted=$false
    scope='Frozen schema-1 profile/run intent, injected dependency failure, fresh-process retry, retained local files, repeated completed-state reads.'
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $root 'release-state-result.json') -Encoding utf8
Write-Host "Synthetic release-state verification passed: $root"
