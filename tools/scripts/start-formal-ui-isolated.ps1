[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$EvidenceRoot,
    [string]$Executable='',
    [string]$ExpectedSha256='8a6db631e23b623f390ffc4151952aef3bb72fed77ee750eeee04c1004cd1add',
    [string]$InitialScale='',
    [switch]$Resume
)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
. (Join-Path $PSScriptRoot 'assert-isolated-path.ps1')
$root=[IO.Path]::GetFullPath($EvidenceRoot)
$prefix=[IO.Path]::GetFullPath((Join-Path $repo 'build')).TrimEnd('\')+'\'
$root=Assert-IsolatedPath -Path $root -AllowedRoot $prefix
if (!$root.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) -or (!$Resume -and (Test-Path -LiteralPath $root))) { throw 'Use a fresh checkout build directory, or explicitly resume this fixture.' }
$exe=if ($Executable) { [IO.Path]::GetFullPath($Executable) } else { Join-Path $repo 'build/evidence/phase2-20261102/package-run/extracted/ST-Sync/stsync_desktop.exe' }
$exe=Assert-IsolatedPath -Path $exe -AllowedRoot $prefix
if (!$exe.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) -or (Get-FileHash -LiteralPath $exe).Hash -ne $ExpectedSha256) { throw 'Unexpected candidate.' }
$profile=Join-Path $root 'settings/profile.json'
$null=Assert-IsolatedPath -Path $profile -AllowedRoot $root
$instanceCount=0
if ($Resume) {
    if (!(Test-Path (Join-Path $root 'launch.json')) -or !(Test-Path -LiteralPath $profile)) { throw 'Missing prior fixture launch.' }
    $state=Get-Content -LiteralPath $profile -Raw | ConvertFrom-Json
    $instanceCount=Assert-IsolatedProfile -State $state -AllowedRoot $root
} else {
New-Item -ItemType Directory -Path $root,(Join-Path $root 'settings'),(Join-Path $root 'pc-share'),(Join-Path $root 'pc-receive') | Out-Null
[IO.File]::WriteAllText((Join-Path $root 'pc-share/pc-ui.txt'),"Synthetic formal UI Windows sample`n",[Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllBytes((Join-Path $root 'pc-share/pc-ui.bin'),[byte[]](0..255)*16)
[ordered]@{schema_version=1;profile_id='formal-ui';display_name='Synthetic UI';data_space_root=(Join-Path $root 'pc-receive');launcher_root='';created_utc='2026-11-02T00:00:00Z';updated_utc='2026-11-02T00:00:00Z';instances=@();scope=@{kind='tavern';tavern_relative_path='';extras=@();exclusions=@()};mappings=@()} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $profile -Encoding utf8
}
$start=[Diagnostics.ProcessStartInfo]::new($exe)
$start.UseShellExecute=$false
$start.WorkingDirectory=$root
$start.ArgumentList.Add('--profile-file'); $start.ArgumentList.Add($profile)
$start.ArgumentList.Add('--no-onboarding')
if ($InitialScale) {
    if ($InitialScale -notin @('1.0','1.5')) { throw 'Only the stated appearance test scales are allowed.' }
    $start.ArgumentList.Add('--scale'); $start.ArgumentList.Add($InitialScale)
}
$environment=@{STSYNC_SETTINGS_FILE=(Join-Path $root 'settings/settings.ini');STSYNC_RUN_STORE_DIR=(Join-Path $root 'settings/run-store');STSYNC_NATIVE_IDENTITY_FILE=(Join-Path $root 'settings/identity.dpapi');STSYNC_DATA_DIR=(Join-Path $root 'settings/data');TEMP=(Join-Path $root 'temp');TMP=(Join-Path $root 'temp');APPDATA=(Join-Path $root 'appdata');LOCALAPPDATA=(Join-Path $root 'local-appdata')}
$environment['npm_config_cache']=Join-Path $root 'npm-cache'
$environment['npm_config_userconfig']=Join-Path $root 'settings/npm-user.npmrc'
$environment['npm_config_globalconfig']=Join-Path $root 'settings/npm-global.npmrc'
foreach ($key in $environment.Keys) { $start.Environment[$key]=$environment[$key] }
foreach ($path in $environment.Values) { $null=Assert-IsolatedPath -Path $path -AllowedRoot $root }
foreach ($path in @('pc-share','pc-receive')) { $null=Assert-IsolatedPath -Path (Join-Path $root $path) -AllowedRoot $root }
New-Item -ItemType Directory -Path $environment.TEMP -Force | Out-Null
$start.Environment['PATH']=(Split-Path $exe)+';'+$env:SystemRoot+'\System32'
$start.Environment['npm_config_update_notifier']='false'
$start.Environment['GIT_CONFIG_NOSYSTEM']='1'
$start.Environment['GIT_TERMINAL_PROMPT']='0'
$process=[Diagnostics.Process]::Start($start)
$receipt=if ($Resume) { 'restart-launch.json' } else { 'launch.json' }
[ordered]@{pid=$process.Id;executable=$exe;executableSha256=(Get-FileHash -LiteralPath $exe).Hash;profileBeforeWindow=$profile;environment=$environment;workingDirectory=$root;validatedInstances=$instanceCount} | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $root $receipt) -Encoding utf8
Write-Host "Isolated normal UI launched; PID $($process.Id), evidence $root"
