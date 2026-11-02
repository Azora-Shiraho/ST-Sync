[CmdletBinding()]
param([Parameter(Mandatory)][string]$EvidenceRoot)
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot 'assert-isolated-path.ps1')
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$root=Assert-IsolatedPath -Path $EvidenceRoot -AllowedRoot (Join-Path $repo 'build')
if (Test-Path -LiteralPath $root) { throw 'Use a fresh fixture root.' }
New-Item -ItemType Directory -Path $root | Out-Null
$results=@()
foreach ($case in @(
    @{path=(Join-Path $root 'new/sub/file.txt');pass=$true;label='fresh child'},
    @{path=(Join-Path $root 'new/../file.txt');pass=$true;label='normalized child'},
    @{path='C:\RunCode';pass=$false;label='protected root'},
    @{path='c:/runcode/child';pass=$false;label='case and slash'},
    @{path='C:\safe\..\RunCode\data';pass=$false;label='normalized protected target'},
    @{path=(Join-Path $root '..\outside');pass=$false;label='escaped fixture'},
    @{path=(Join-Path $root 'ambiguous.\data');pass=$false;label='trailing dot alias'},
    @{path=(Join-Path $root 'file:stream');pass=$false;label='alternate stream'},
    @{path='\\?\C:\RunCode\data';pass=$false;label='device alias'}
)) {
    $accepted=$false
    try { $null=Assert-IsolatedPath -Path $case.path -AllowedRoot $root; $accepted=$true } catch {}
    if ($accepted -ne $case.pass) { throw "Path guard failed: $($case.label)" }
    $results += [ordered]@{case=$case.label;passed=$true;accepted=$accepted}
}
$target=Join-Path $root 'synthetic-junction-target'
$link=Join-Path $root 'junction'
New-Item -ItemType Directory -Path $target | Out-Null
New-Item -ItemType Junction -Path $link -Target $target | Out-Null
try {
    foreach ($path in @($link,(Join-Path $link 'future-child'))) {
        $rejected=$false
        try { $null=Assert-IsolatedPath -Path $path -AllowedRoot $root } catch { $rejected=$true }
        if (!$rejected) { throw 'Junction traversal was accepted.' }
        $results += [ordered]@{case='junction or junction ancestor';passed=$true;accepted=$false}
    }
} finally {
    # Remove this junction itself, never recurse into its target.
    Remove-Item -LiteralPath $link -Force
}
$results | ConvertTo-Json | Set-Content (Join-Path $root 'path-guard-results.json') -Encoding utf8
Write-Host "Path guard: $($results.Count) passed; no protected path opened."
