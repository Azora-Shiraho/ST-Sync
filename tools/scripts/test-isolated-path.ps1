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
# Round-trip JSON to match exactly what the Resume launcher parses. Validate
# every instance, including inactive ones, without running an entry point.
$base=[ordered]@{
    schema_version=1;profile_id='formal-ui';data_space_root=(Join-Path $root 'material');launcher_root='';mappings=@()
    instances=@(
        @{instance_id='first';relative_path='first';entry_relative_path='server.js';data_relative_path='first/data';launcher_relative_path='';active=$true},
        @{instance_id='second';relative_path='second';entry_relative_path='server.js';data_relative_path='second/data';launcher_relative_path='';active=$false}
    )
    scope=@{tavern_relative_path='first';extras=@('additional');exclusions=@()}
}
$baseJson=$base|ConvertTo-Json -Depth 8
$cases=@(
    @{name='two contained instances';pass=$true;change={param($s)}},
    @{name='empty profile still accepted';pass=$true;change={param($s) $s.instances=@()}},
    @{name='original empty fixture scope accepted';pass=$true;change={param($s) $s.instances=@();$s.scope.tavern_relative_path=''}},
    @{name='inactive instance traversal';pass=$false;change={param($s) $s.instances[1].relative_path='../../outside'}},
    @{name='absolute protected instance';pass=$false;change={param($s) $s.instances[0].relative_path='C:\RunCode\tavern'}},
    @{name='entry traversal';pass=$false;change={param($s) $s.instances[0].entry_relative_path='../server.js'}},
    @{name='external data root';pass=$false;change={param($s) $s.data_space_root=Split-Path $s.data_space_root -Parent|Split-Path -Parent}},
    @{name='data traversal';pass=$false;change={param($s) $s.instances[0].data_relative_path='../../outside'}},
    @{name='implicit data fallback refused';pass=$false;change={param($s) $s.instances[0].data_relative_path=''}},
    @{name='scope traversal';pass=$false;change={param($s) $s.scope.tavern_relative_path='../outside'}},
    @{name='extra traversal';pass=$false;change={param($s) $s.scope.extras=@('../outside')}},
    @{name='mapping remains refused';pass=$false;change={param($s) $s.mappings=@(@{mapping_id='outside'})}},
    @{name='duplicate instance identity';pass=$false;change={param($s) $s.instances[1].instance_id='first'}},
    @{name='non-array instances';pass=$false;change={param($s) $s.instances=$s.instances[0]}}
)
foreach ($case in $cases) {
    $state=$baseJson|ConvertFrom-Json
    & $case.change $state
    $accepted=$false
    try { $count=Assert-IsolatedProfile -State $state -AllowedRoot $root; $accepted=$true } catch {}
    if ($accepted -ne $case.pass) { throw "Profile guard failed: $($case.name)" }
    if ($accepted -and $count -ne @($state.instances).Count) { throw 'Validated instance count mismatch.' }
    $results += [ordered]@{case=$case.name;passed=$true;accepted=$accepted}
}
# Malformed JSON must never become a valid path through PowerShell coercion.
$invalidValues=@(
    @{name='number';value=123}, @{name='array';value=@('contained')},
    @{name='object';value=[pscustomobject]@{path='contained'}},
    @{name='null';value=$null}, @{name='empty';value=''},
    @{name='whitespace';value='  '}, @{name='boolean';value=$false}
)
foreach ($bad in $invalidValues) {
    foreach ($field in @('instance_id','relative_path','entry_relative_path','data_relative_path','scope-path','scope-extra','data-space')) {
        $state=$baseJson|ConvertFrom-Json
        switch ($field) {
            'scope-path' { $state.scope.tavern_relative_path=$bad.value }
            'scope-extra' { $state.scope.extras=[object[]]::new(1); $state.scope.extras[0]=$bad.value }
            'data-space' { $state.data_space_root=$bad.value }
            default { $state.instances[1].$field=$bad.value }
        }
        # Serialize malformed values too, preserving their actual JSON types.
        $state=$state|ConvertTo-Json -Depth 8|ConvertFrom-Json
        $rejected=$false
        try { $null=Assert-IsolatedProfile -State $state -AllowedRoot $root } catch { $rejected=$true }
        if (!$rejected) { throw "Malformed JSON accepted: $field / $($bad.name)" }
        $results += [ordered]@{case="JSON $field rejects $($bad.name)";passed=$true;accepted=$false}
    }
}
foreach ($badExtras in @(123,[pscustomobject]@{path='contained'},$null)) {
    $state=$baseJson|ConvertFrom-Json
    $state.scope.extras=$badExtras
    $rejected=$false
    try { $null=Assert-IsolatedProfile -State $state -AllowedRoot $root } catch { $rejected=$true }
    if (!$rejected) { throw 'Non-array scope extras accepted.' }
    $results += [ordered]@{case='scope extras must be an array';passed=$true;accepted=$false}
}
# One real, local junction exercises a nested data target in an otherwise valid
# saved profile. Its target is disposable fixture data, never a protected path.
$nested=Join-Path $root 'material/second/data'
New-Item -ItemType Directory -Path (Split-Path $nested) -Force | Out-Null
New-Item -ItemType Junction -Path $nested -Target $target | Out-Null
try {
    $rejected=$false
    try { $null=Assert-IsolatedProfile -State ($baseJson|ConvertFrom-Json) -AllowedRoot $root } catch { $rejected=$true }
    if (!$rejected) { throw 'Inactive instance data junction was accepted.' }
    $results += [ordered]@{case='inactive data junction';passed=$true;accepted=$false}
} finally { Remove-Item -LiteralPath $nested -Force }
$results | ConvertTo-Json | Set-Content (Join-Path $root 'path-guard-results.json') -Encoding utf8
Write-Host "Path guard: $($results.Count) passed; no protected path opened."
