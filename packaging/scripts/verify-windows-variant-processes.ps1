[CmdletBinding()]
param([string]$CandidateDirectory='build/delivery/0.1.1-windows-variants-20261103',
      [string]$EvidenceDirectory='build/evidence/windows-variants-20261103',
      [switch]$ProbeOnly,
      [switch]$SelfCheckOnly)
$ErrorActionPreference='Stop'
if ($ProbeOnly -and $SelfCheckOnly) {throw 'ProbeOnly and SelfCheckOnly are mutually exclusive.'}
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
. (Join-Path $repo 'tools/scripts/assert-isolated-path.ps1')
$build=Join-Path $repo 'build'
$candidates=Assert-IsolatedPath -Path (Join-Path $repo $CandidateDirectory) -AllowedRoot $build
$evidence=Assert-IsolatedPath -Path (Join-Path $repo $EvidenceDirectory) -AllowedRoot $build
if (Test-Path -LiteralPath $evidence) {if (!$ProbeOnly) {throw 'Choose a new evidence directory.'}}
elseif ($ProbeOnly) {throw 'ProbeOnly requires existing package evidence.'}
else {New-Item -ItemType Directory -Path $evidence | Out-Null}
$manifestPath=Assert-IsolatedPath -Path (Join-Path $candidates 'candidate-manifest.json') -AllowedRoot $candidates
$manifest=Get-Content $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
if (@($manifest.windows).Count -ne 2 -or @($manifest.windows.variant | Sort-Object -Unique).Count -ne 2) {throw 'Expected exactly two variants.'}
$approvedExe='704df284df0b1c8572d08e570bcc3a11b0cee4f62a452eb92ddf353114c6fb6f'
foreach ($variant in $manifest.windows) {
    if ($variant.variant -notin @('with-environment','without-environment') -or $variant.executableSha256 -ne $approvedExe) {throw 'Unexpected candidate identity.'}
    $archive=Assert-IsolatedPath -Path (Join-Path $candidates $variant.path) -AllowedRoot $candidates
    if ((Get-FileHash $archive).Hash.ToLowerInvariant() -ne $variant.sha256) {throw 'Archive hash mismatch.'}
}
$resultPath=Assert-IsolatedPath -Path (Join-Path $evidence 'process-verification.json') -AllowedRoot $evidence
$checks=@()
if ($ProbeOnly) {$checks=@((Get-Content $resultPath -Raw -Encoding UTF8 | ConvertFrom-Json).windows)}
function Start-IsolatedCheck([string]$Executable,[string[]]$Arguments,[string]$Run,[string]$ToolPath='') {
    $null=Assert-IsolatedPath -Path $Run -AllowedRoot $evidence
    New-Item -ItemType Directory -Path $Run | Out-Null
    $start=[Diagnostics.ProcessStartInfo]::new($Executable)
    $start.UseShellExecute=$false;$start.WorkingDirectory=$Run;$start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
    foreach ($argument in $Arguments) {$start.ArgumentList.Add($argument)}
    foreach ($key in @($start.Environment.Keys)) {
        if ($key -match '^(NODE_|NPM_CONFIG_|GIT_|STSYNC_)') {$start.Environment.Remove($key) | Out-Null}
    }
    foreach ($key in @('TEMP','TMP','APPDATA','LOCALAPPDATA','HOME','USERPROFILE','ProgramFiles','ProgramFiles(x86)')) {
        $directory=Join-Path $Run ($key -replace '[()]','')
        New-Item -ItemType Directory -Path $directory -Force | Out-Null
        $start.Environment[$key]=$directory
    }
    $start.Environment['STSYNC_SETTINGS_FILE']=Join-Path $Run 'settings.ini'
    $start.Environment['STSYNC_RUN_STORE_DIR']=Join-Path $Run 'run-store'
    $start.Environment['STSYNC_NATIVE_IDENTITY_FILE']=Join-Path $Run 'identity.dpapi'
    $start.Environment['PATH']=$ToolPath+';'+$env:SystemRoot+'\System32'
    $start.Environment['GIT_CONFIG_NOSYSTEM']='1';$start.Environment['GIT_CONFIG_GLOBAL']=Join-Path $Run 'gitconfig'
    $start.Environment['npm_config_cache']=Join-Path $Run 'npm-cache'
    $start.Environment['npm_config_userconfig']=Join-Path $Run 'npmrc'
    $start.Environment['npm_config_globalconfig']=Join-Path $Run 'npm-globalrc'
    $start.Environment['npm_config_update_notifier']='false'
    $process=[Diagnostics.Process]::Start($start)
    $out=$process.StandardOutput.ReadToEndAsync();$err=$process.StandardError.ReadToEndAsync()
    if (!$process.WaitForExit(90000)) {$process.Kill();throw 'Isolated check timed out.'}
    [IO.File]::WriteAllText((Join-Path $Run 'stdout.txt'),$out.GetAwaiter().GetResult(),[Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $Run 'stderr.txt'),$err.GetAwaiter().GetResult(),[Text.UTF8Encoding]::new($false))
    return $process.ExitCode
}
if (!$ProbeOnly) { foreach ($variant in $manifest.windows) {
    $archive=Join-Path $candidates $variant.path
    if ((Get-FileHash $archive).Hash.ToLowerInvariant() -ne $variant.sha256) {throw 'Archive hash mismatch.'}
    $package=Assert-IsolatedPath -Path (Join-Path $evidence $variant.variant) -AllowedRoot $evidence
    Expand-Archive -LiteralPath $archive -DestinationPath $package
    $app=Assert-IsolatedPath -Path (Join-Path $package 'ST-Sync') -AllowedRoot $package
    $exe=Assert-IsolatedPath -Path (Join-Path $app 'stsync_desktop.exe') -AllowedRoot $app
    if ((Get-FileHash $exe).Hash.ToLowerInvariant() -ne $variant.executableSha256) {throw 'Unexpected EXE.'}
    $run=Join-Path $evidence ($variant.variant+'-offline')
    $code=Start-IsolatedCheck $exe @('--offline-self-check-root',(Join-Path $run 'runs'),'--self-check',(Join-Path $run 'self-check.txt'),'--no-onboarding','--demo') $run
    $lines=Get-Content (Join-Path $run 'self-check.txt') -Encoding UTF8
    $checks+=[ordered]@{variant=$variant.variant;exitCode=$code;passed=@($lines | Where-Object {$_ -match '^\[通过\]'}).Count;failed=@($lines | Where-Object {$_ -match '^\[失败\]'}).Count;failures=@($lines | Where-Object {$_ -match '^\[失败\]'})}
} }
if ($SelfCheckOnly) {
    [ordered]@{windows=$checks;scope='Offline UI self-check only; no locator probe compilation or external tool run.'} |
        ConvertTo-Json -Depth 5 | Set-Content $resultPath -Encoding UTF8
    Get-Content $resultPath
    if (@($checks | Where-Object {$_.passed -ne 35 -or $_.failed -ne 0 -or $_.exitCode -ne 0}).Count) {
        throw 'One or more offline candidate checks failed.'
    }
    exit
}
# Compile only the isolated locator probe, using installed tools; no application rebuild.
$vs='C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
& cmd.exe /c "`"$vs`" >nul 2>&1 && set" | ForEach-Object {if ($_ -match '^([^=]+)=(.*)$') {Set-Item ('env:'+$matches[1]) $matches[2] -ErrorAction SilentlyContinue}}
Push-Location $evidence
try {
    & cl.exe /nologo /std:c++20 /utf-8 /EHsc /O2 /MD "/I$repo/apps/desktop/src" "$repo/packaging/tests/environment_probe.cpp" "$repo/apps/desktop/src/engine/toolchain.cpp" /Fe:environment_probe.exe *> (Join-Path $evidence 'probe-build.txt')
    if ($LASTEXITCODE -ne 0) {throw 'Locator probe compilation failed.'}
} finally {Pop-Location}
$toolRoot=Join-Path $evidence 'with-environment/ST-Sync/runtime'
$null=Assert-IsolatedPath -Path $toolRoot -AllowedRoot $evidence
$toolPath=(Join-Path $toolRoot 'nodejs')+';'+(Join-Path $toolRoot 'git/cmd')+';'+(Join-Path $toolRoot 'git/mingw64/bin')+';'+(Join-Path $toolRoot 'git/usr/bin')
$probe=Join-Path $evidence 'environment_probe.exe'
$suffix=if ($ProbeOnly) {'-'+[guid]::NewGuid().ToString('N')}else{''}
$present=Start-IsolatedCheck $probe @('present',$toolRoot) (Join-Path $evidence ('external-tools-present'+$suffix)) $toolPath
$absent=Start-IsolatedCheck $probe @('absent',$toolRoot) (Join-Path $evidence ('external-tools-absent'+$suffix))
[ordered]@{windows=$checks;externalToolsPresentExit=$present;externalToolsAbsentExit=$absent;missingToolQueryUsesExplicitSearchRoots=$true;androidReinstalled=$false;realTavernRun=$false} | ConvertTo-Json -Depth 5 | Set-Content (Join-Path $evidence 'process-verification.json') -Encoding UTF8
Get-Content (Join-Path $evidence 'process-verification.json')
if ($present -ne 0 -or $absent -ne 0 -or @($checks | Where-Object {$_.passed -ne 35 -or $_.failed -ne 0 -or $_.exitCode -ne 0}).Count) {throw 'One or more variant checks failed.'}
