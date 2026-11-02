[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Serial,
    [ValidateSet('Snapshot','TapText','TapDescription','Back','ScrollDown','ScrollUp')][string]$Action='Snapshot',
    [string]$Text='',
    [ValidateSet('stsync.android.uiverify20261102','stsync.android')][string]$PackageName='stsync.android.uiverify20261102',
    [string]$EvidenceRoot=''
)
$ErrorActionPreference='Stop'
$OutputEncoding=[Console]::OutputEncoding=[Text.UTF8Encoding]::new()
$package=$PackageName
$adb='D:\Android\Sdk\platform-tools\adb.exe'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
. (Join-Path $repo 'tools/scripts/assert-isolated-path.ps1')
$root=if ($EvidenceRoot) { $EvidenceRoot } else { Join-Path $repo 'build/evidence/formal-ui-20261102' }
$root=Assert-IsolatedPath -Path $root -AllowedRoot (Join-Path $repo 'build')
function Run([string[]]$arguments) {
    $result=& $adb -s $Serial @arguments 2>&1
    if ($LASTEXITCODE) { throw ($result -join ' ') }
    return $result
}
function Read-Ui {
    Run @('shell','uiautomator','dump','/data/local/tmp/stsync-formal-ui-20261102.xml') | Out-Null
    $text=(Run @('shell','cat','/data/local/tmp/stsync-formal-ui-20261102.xml')) -join "`n"
    [xml]$ui=$text
    if (!@($ui.SelectNodes('//node') | Where-Object package -eq $package).Count) { throw 'The dedicated normal application is not foreground; no input sent.' }
    return $ui
}
$ui=Read-Ui
if ($Action -in @('TapText','TapDescription')) {
    $nodes=@($ui.SelectNodes('//node') | Where-Object { $_.package -eq $package -and $(if ($Action -eq 'TapText') { $_.text -eq $Text } else { $_.'content-desc' -eq $Text }) })
    if ($nodes.Count -ne 1) { throw "Expected one visible exact target '$Text', got $($nodes.Count)" }
    $bounds=[regex]::Match($nodes[0].bounds,'^\[(\d+),(\d+)\]\[(\d+),(\d+)\]$')
    if (!$bounds.Success) { throw 'Invalid observed bounds' }
    $x=([int]$bounds.Groups[1].Value+[int]$bounds.Groups[3].Value)/2
    $y=([int]$bounds.Groups[2].Value+[int]$bounds.Groups[4].Value)/2
    Run @('shell','input','tap',[string][int]$x,[string][int]$y) | Out-Null
} elseif ($Action -eq 'Back') { Run @('shell','input','keyevent','4') | Out-Null }
elseif ($Action -eq 'ScrollDown') { Run @('shell','input','swipe','540','1700','540','650','350') | Out-Null }
elseif ($Action -eq 'ScrollUp') { Run @('shell','input','swipe','540','650','540','1700','350') | Out-Null }
if ($Action -ne 'Snapshot') { $ui=Read-Ui }
$tag='phone-'+(Get-Date -Format 'HHmmss-fff')
$ui.Save((Join-Path $root ($tag+'.xml')))
# Native redirection preserves the screenshot bytes on PowerShell 7.4+.
& $adb -s $Serial exec-out screencap -p > (Join-Path $root ($tag+'.png'))
if ($LASTEXITCODE) { throw 'Screenshot failed' }
$ui.SelectNodes('//node') | Where-Object { $_.package -eq $package -and ($_.text -or $_.'content-desc') } | ForEach-Object {
    [pscustomobject]@{text=$_.text;description=$_.'content-desc';bounds=$_.bounds;clickable=$_.clickable}
} | ConvertTo-Json -Compress
Write-Host "Evidence: $tag"
