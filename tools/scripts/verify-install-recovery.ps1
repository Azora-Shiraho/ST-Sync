# Focused, single-worker Windows verification using unchanged baseline archives.
# No dependency installation, network download, application launch or user state.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BaselineBuild,
    [string]$QtRoot = 'D:\Qt\6.11.2\msvc2022_64'
)
$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$output = Join-Path $repoRoot 'build\install-recovery-focused'
$vsRoot = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools'
$vcvars = Join-Path $vsRoot 'VC\Auxiliary\Build\vcvars64.bat'
$cmake = Join-Path $vsRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$ninja = Join-Path $vsRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
foreach ($required in @($vcvars, $cmake, $ninja, "$QtRoot\bin\moc.exe",
                       "$BaselineBuild\core\stsync_core.lib", "$BaselineBuild\protocol\stsync_protocol.lib")) {
    if (!(Test-Path -LiteralPath $required)) { throw "Required existing tool/archive missing: $required" }
}
& cmd.exe /c "`"$vcvars`" >nul 2>&1 && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path ("env:" + $matches[1]) -Value $matches[2] -ErrorAction SilentlyContinue }
}
$env:PATH = "$QtRoot\bin;$env:PATH"
New-Item -ItemType Directory -Force -Path $output | Out-Null
Start-Transcript -LiteralPath (Join-Path $output 'verification.txt') -Force | Out-Null
$changedFiles = @(& git -C $repoRoot -c core.quotepath=false diff --name-only) +
                @(& git -C $repoRoot -c core.quotepath=false ls-files --others --exclude-standard)
$sourceFiles = @($changedFiles | Sort-Object -Unique | Where-Object {
    $_ -match '(\.(cpp|hpp|ps1|cmake)|CMakeLists\.txt)$'
})
$manifest = [ordered]@{
    baseCommit = (& git -C $repoRoot rev-parse HEAD)
    recordedUtc = [DateTime]::UtcNow.ToString('o')
    files = @($sourceFiles | ForEach-Object {
        [ordered]@{ path = $_; sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $repoRoot $_)).Hash }
    })
}
$manifest | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $output 'source-manifest.json') -Encoding utf8
Get-FileHash -Algorithm SHA256 -LiteralPath "$BaselineBuild\core\stsync_core.lib", "$BaselineBuild\protocol\stsync_protocol.lib" |
    Format-List | Out-File -LiteralPath (Join-Path $output 'baseline-archives.txt') -Encoding utf8
& cmd.exe /c "chcp 65001 >nul && `"$cmake`" -S `"$repoRoot\tools\verification\install-recovery`" -B `"$output`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=cl -DCMAKE_MAKE_PROGRAM=`"$ninja`" -DCMAKE_PREFIX_PATH=`"$QtRoot`" -DSTSYNC_BASELINE_BUILD=`"$BaselineBuild`""
if ($LASTEXITCODE -ne 0) { throw 'Focused configure failed' }
& cmd.exe /c "chcp 65001 >nul && `"$cmake`" --build `"$output`" --parallel 1"
if ($LASTEXITCODE -ne 0) { throw 'Focused build failed' }
& (Join-Path $output 'install_recovery_tests.exe') install_recovery
if ($LASTEXITCODE -ne 0) { throw 'Install recovery tests failed' }
Stop-Transcript | Out-Null
