# Dedicated, already-installed recovery QA package only. Never installs or
# operates a production/previous QA package. No ADB tunnel or network changes.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Serial,
    [Parameter(Mandatory)][string]$PhoneAddress,
    [Parameter(Mandatory)][string]$InstallReceipt,
    [Parameter(Mandatory)][string]$EvidenceRoot
)
$ErrorActionPreference='Stop'
$OutputEncoding=[Console]::OutputEncoding=[Text.UTF8Encoding]::new()
$package='stsync.android.recoveryqa20261102'
$adb='D:\Android\Sdk\platform-tools\adb.exe'
$receipt=Get-Content -LiteralPath $InstallReceipt -Raw | ConvertFrom-Json
if ($receipt.package -ne $package -or $receipt.serial -ne $Serial -or !$receipt.absentBeforeInstall -or !$receipt.installedByThisRun) {
    throw 'Require this run successful first-install receipt for the exact QA package and device.'
}
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$root=[IO.Path]::GetFullPath($EvidenceRoot)
$prefix=[IO.Path]::GetFullPath((Join-Path $repo 'build')).TrimEnd('\')+'\'
if (!$root.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $root)) { throw 'Use a fresh build evidence directory.' }
if ($PhoneAddress -notmatch '^192\.168\.\d{1,3}\.\d{1,3}$') { throw 'Use the confirmed private Wi-Fi endpoint.' }
New-Item -ItemType Directory -Path $root | Out-Null
$probe=Join-Path $repo 'build/strict-p3/apps/desktop/tools/stsync_native_probe.exe'
$desktop=Join-Path $repo 'build/evidence/phase2-20261102/package-run/extracted/ST-Sync/stsync_desktop.exe'
if ((Get-FileHash -LiteralPath $desktop -Algorithm SHA256).Hash -ne '8a6db631e23b623f390ffc4151952aef3bb72fed77ee750eeee04c1004cd1add') { throw 'Unexpected candidate executable.' }
$identity=Join-Path $root 'windows/identity.dpapi'
$profile=Join-Path $root 'windows/profile.json'
$share=Join-Path $root 'pc-share'
$receive=Join-Path $root 'pc-receive'
New-Item -ItemType Directory -Path (Split-Path $identity),$share,(Join-Path $receive 'user/files') | Out-Null
[IO.File]::WriteAllText((Join-Path $share 'pc.txt'),"Synthetic Windows sample`n",[Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllBytes((Join-Path $share 'pc.bin'),[byte[]](0..255)*16)
$protected=Join-Path $receive 'user/files/phone.txt'
[IO.File]::WriteAllText($protected,"Synthetic Windows local modification: preserve`n")
$protectedHash=(Get-FileHash -LiteralPath $protected).Hash
[ordered]@{schema_version=1;profile_id='redmi-qa';display_name='Synthetic Redmi QA';data_space_root=$share;launcher_root='';created_utc='2026-11-02T00:00:00Z';updated_utc='2026-11-02T00:00:00Z';instances=@();scope=@{kind='tavern';tavern_relative_path='';extras=@();exclusions=@()};mappings=@()} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $profile -Encoding utf8
$checks=[Collections.Generic.List[string]]::new()
$processes=[Collections.Generic.List[Diagnostics.Process]]::new()
$runs=[Collections.Generic.List[object]]::new()
$status=$null
function Check([bool]$ok,[string]$name) {
    $checks.Add("$ok $name"); $checks | Set-Content (Join-Path $root 'checks.txt') -Encoding utf8
    if (!$ok) { throw $name }; Write-Host "PASS $name"
}
function Adb([string[]]$arguments) {
    $output=& $adb -s $Serial @arguments 2>&1
    if ($LASTEXITCODE) { throw ('ADB failed: '+($arguments -join ' ')+': '+($output -join ' ')) }
    return $output
}
function Command([string]$name,[string[]]$extra=@()) {
    Adb (@('shell','am','start','-W','-n',"$package/stsync.android.RecoveryQaActivity",'--es','qa.command',$name)+$extra) | Out-Null
}
function Status([switch]$AllowError) {
    $text=(Adb @('shell','run-as',$package,'cat','files/recoveryqa/status.json')) -join "`n"
    $s=$text | ConvertFrom-Json
    if ($s.package -ne $package -or !$s.root.EndsWith("/$package/files")) { throw 'Unexpected QA storage root.' }
    if ($s.error -and !$AllowError) { throw $s.error }
    $text | Set-Content (Join-Path $root 'phone-status.json') -Encoding utf8
    return $s
}
function Wait-Status([scriptblock]$predicate,[string]$name) {
    $timer=[Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 30) {
        $s=Status
        if (& $predicate $s) { return $s }
        Start-Sleep -Milliseconds 400
    }
    throw "Timed out: $name"
}
function Launch([string]$exe,[string[]]$arguments,[string]$tag) {
    $p=[Diagnostics.ProcessStartInfo]::new($exe)
    $p.UseShellExecute=$false; $p.RedirectStandardOutput=$true; $p.RedirectStandardError=$true
    $p.WorkingDirectory=$root
    $p.Environment['PATH']='D:\Qt\6.11.2\msvc2022_64\bin;'+(Split-Path $desktop)+';'+$env:SystemRoot+'\System32'
    $p.Environment['STSYNC_SETTINGS_FILE']=Join-Path $root 'windows/settings.ini'
    $p.Environment['STSYNC_RUN_STORE_DIR']=Join-Path $root 'windows/run-store'
    $p.Environment['STSYNC_NATIVE_IDENTITY_FILE']=$identity
    $p.Environment['STSYNC_DATA_DIR']=Join-Path $root 'windows/data'
    $p.Environment['STSYNC_PROBE_CONFIRMATION_CODE_FILE']=Join-Path $root "$tag.code"
    foreach ($arg in $arguments) { $p.ArgumentList.Add($arg) }
    $child=[Diagnostics.Process]::Start($p); $processes.Add($child)
    $run=@{p=$child;out=$child.StandardOutput.ReadToEndAsync();err=$child.StandardError.ReadToEndAsync();tag=$tag}
    $runs.Add($run)
    return $run
}
function Finish($run) {
    if (!$run.p.WaitForExit(45000)) { $run.p.Kill($true); throw "Process timed out: $($run.tag)" }
    $text=$run.out.GetAwaiter().GetResult()+$run.err.GetAwaiter().GetResult()
    $text | Set-Content (Join-Path $root ($run.tag+'.txt')) -Encoding utf8
    Check ($run.p.ExitCode -eq 0) $run.tag
    return $text
}
try {
    Check (((Adb @('shell','pm','path',$package)) -join '') -match 'base.apk') 'dedicated-package-present'
    Command 'start'
    $status=Wait-Status {param($s) $s.port -gt 0} 'phone-listener'
    $pin=$status.fingerprint
    Check ($pin -match '^[0-9a-f]{64}$' -and $status.peers.Count -eq 0) 'new-phone-identity-no-pairs'
    $null=Finish (Launch $probe @('--identity',$identity) 'windows-identity')
    # Retain the failed cold-pair evidence separately. The Redmi clock was
    # about two seconds behind the new Windows certificate NotBefore; age the
    # fixture naturally without changing clocks or weakening certificate checks.
    Start-Sleep -Seconds 10
    $window=Launch $desktop @('--profile-file',$profile,'--no-onboarding','--exit-after','240000') 'candidate-window'
    $provider=Launch $probe @('--share',$identity,$PhoneAddress,[string]$status.port,$pin,$share,(Join-Path $root 'pc-tasks')) 'windows-to-phone'
    $status=Wait-Status {param($s) !!$s.pendingPeer} 'pair-request'
    $deadline=[DateTime]::UtcNow.AddSeconds(15)
    $codeFile=Join-Path $root 'windows-to-phone.code'
    while (!(Test-Path -LiteralPath $codeFile) -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 100 }
    $code=(Get-Content -LiteralPath $codeFile -Raw).Trim()
    Check (($code -replace '\s','') -eq ($status.confirmationCode -replace '\s','')) 'pairing-codes-match'
    Command 'approve' @('--es','qa.peer',$status.pendingPeer,'--es','qa.code',($status.confirmationCode -replace '\s',''))
    $status=Wait-Status {param($s) !!$s.connectedPeer} 'connected'
    # NativePush requests its initial manifest on attachment. An extra refresh
    # races that request and can clear the entries just before receive.
    $null=Wait-Status {param($s) $s.entries.Count -eq 2 -and $s.manifest -like '清单已就绪*'} 'two-file-manifest'
    Command 'receive'
    $null=Finish $provider
    $null=Wait-Status {param($s) @($s.tasks | Where-Object state -eq 'verified').Count -eq 2} 'verified-phone-tasks'
    foreach ($record in (Adb @('shell','run-as',$package,'ls','files/receive'))) {
        if ($record -notmatch '^[a-f0-9]{40}$') { continue }
        $task=((Adb @('shell','run-as',$package,'cat',"files/receive/$record/task.json")) -join "`n") | ConvertFrom-Json
        Check ($task.path -in @('pc.txt','pc.bin') -and $task.received) ('phone-verified-'+$task.path)
        $actual=((Adb @('shell','run-as',$package,'sha256sum',"files/receive/$record/content.bin")) -join ' ').Split(' ')[0]
        Check ($actual -eq (Get-FileHash (Join-Path $share $task.path)).Hash.ToLowerInvariant()) ('phone-digest-'+$task.path)
    }
    Command 'share'
    $null=Finish (Launch $probe @('--receive',$identity,$PhoneAddress,[string]$status.port,$pin,$receive) 'phone-to-windows')
    foreach ($name in @('phone.txt','phone.bin')) {
        $tasks=@(Get-ChildItem $receive -Recurse -Filter task.json | ForEach-Object { $j=Get-Content $_.FullName -Raw | ConvertFrom-Json; if ($j.path -eq "user/files/$name") { [pscustomobject]@{j=$j;dir=$_.DirectoryName} } })
        Check ($tasks.Count -eq 1 -and $tasks[0].j.received) ('windows-verified-'+$name)
        $actual=(Get-FileHash (Join-Path $tasks[0].dir 'content.bin')).Hash.ToLowerInvariant()
        $expected=((Adb @('shell','run-as',$package,'sha256sum',"files/embedded/data/default-user/user/files/$name")) -join ' ').Split(' ')[0]
        Check ($actual -eq $expected) ('windows-digest-'+$name)
    }
    Check ((Get-FileHash -LiteralPath $protected).Hash -eq $protectedHash) 'windows-local-file-preserved-by-staging'
    $local=((Adb @('shell','run-as',$package,'cat','files/embedded/data/default-user/user/files/pc.txt')) -join "`n")
    Check ($local -eq 'Synthetic local modification: preserve') 'phone-local-file-preserved-by-staging'
    Adb @('shell','am','force-stop',$package) | Out-Null
    Command 'start'
    $status=Wait-Status {param($s) $s.port -gt 0 -and $s.tasks.Count -eq 2} 'restart-persisted-tasks'
    Check ($status.fingerprint -eq $pin -and $status.peers.Count -eq 1) 'restart-keeps-test-identity-and-pair'
    $null=Finish (Launch $probe @('--manifest',$identity,$PhoneAddress,[string]$status.port,$pin) 'reconnect-after-restart')
    Check $true 'bidirectional-transfer-and-restart-complete'
} finally {
    foreach ($process in $processes) { if (!$process.HasExited) { $process.Kill($true); $process.WaitForExit() } }
    foreach ($run in $runs) {
        ($run.out.GetAwaiter().GetResult()+$run.err.GetAwaiter().GetResult()) | Set-Content (Join-Path $root ($run.tag+'.txt')) -Encoding utf8
    }
    $qaProcessId=(Adb @('shell','pidof',$package)) -join ''
    if ($qaProcessId -match '^\d+$') {
        Adb @('logcat','-d',"--pid=$qaProcessId",'-s','STSYNC-NATIVE:W') | Set-Content (Join-Path $root 'qa-network-log.txt') -Encoding utf8
    }
    try {
        $status=Status -AllowError
        if ($status.peers.Count -eq 1) {
            Command 'revoke'
            $status=Wait-Status {param($s) $s.peers.Count -eq 0} 'revoke'
            Check ($status.peers.Count -eq 0) 'phone-test-pair-revoked'
        }
        $idText=Finish (Launch $probe @('--identity',$identity) 'identity-before-cleanup')
        $match=[regex]::Match($idText,'对端设备：([^\s]+)')
        if ($match.Success) { $null=Finish (Launch $probe @('--forget',$identity,$match.Groups[1].Value) 'windows-test-pair-revoked') }
        Command 'stop'
    } catch { $_ | Out-String | Set-Content (Join-Path $root 'cleanup-warning.txt') }
    # Only this explicit new package was authorized for removal.
    $uninstall=Adb @('uninstall',$package)
    Check (($uninstall -join '') -match 'Success') 'dedicated-test-package-uninstalled'
    Check (!((Adb @('shell','pm','list','packages',$package)) -join '')) 'dedicated-test-package-absent'
}
