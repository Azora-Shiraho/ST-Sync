# ST-Sync local verification entry point.
#
# One command that runs the checks required before handing over a change, so
# every agent runs the same set locally instead of relying on GitHub Actions.
#
# Usage:
#   pwsh -File tools/scripts/verify.ps1                  # -Scope core (default)
#   pwsh -File tools/scripts/verify.ps1 -Scope desktop
#   pwsh -File tools/scripts/verify.ps1 -Scope docs
#   pwsh -File tools/scripts/verify.ps1 -Scope all
#
# Scopes:
#   core     core-only build and tests, protocol fixture drift check, JNI verification
#   desktop  windows-msvc build and tests (needs Qt), plus the docs link check
#   docs     relative Markdown link check over tracked files
#   all      core + desktop + docs
#
# Android builds and device acceptance are not covered; use the scripts under
# tools/android/ for those.
#
# Output: build/evidence/verify-<scope>-<timestamp>/ with one log per step and
# summary.json (commit, branch, dirty state, per-step result). Exit code 0 means
# every step passed.

[CmdletBinding()]
param(
    [ValidateSet('core', 'desktop', 'docs', 'all')]
    [string]$Scope = 'core'
)

$ErrorActionPreference = 'Stop'
# Decode git and child output as UTF-8 so non-ASCII paths survive.
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$OutputEncoding = [Text.UTF8Encoding]::new($false)
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
Set-Location $repoRoot

$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$evidenceDir = Join-Path $repoRoot "build/evidence/verify-$Scope-$stamp"
New-Item -ItemType Directory -Force -Path $evidenceDir | Out-Null

$pwshExe = (Get-Process -Id $PID).Path
$steps = [System.Collections.Generic.List[object]]::new()

function Invoke-Step {
    param([string]$Name, [scriptblock]$Body)
    $log = Join-Path $evidenceDir "$Name.log"
    Write-Host "== $Name =="
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $ok = $false
    $message = ''
    try {
        $ok = [bool](& $Body $log)
    } catch {
        $message = $_.Exception.Message
        Add-Content -Path $log -Value "ERROR: $message" -Encoding utf8
    }
    $watch.Stop()
    $steps.Add([ordered]@{
        name    = $Name
        ok      = $ok
        seconds = [math]::Round($watch.Elapsed.TotalSeconds, 1)
        log     = (Resolve-Path -Relative $log)
        message = $message
    })
    Write-Host ("-- {0}: {1}" -f $Name, $(if ($ok) { 'passed' } else { 'FAILED' }))
}

function Invoke-ChildScript {
    param([string]$Log, [string]$Script, [string[]]$Arguments = @())
    & $pwshExe -NoProfile -File $Script @Arguments *>&1 |
        Tee-Object -FilePath $Log | Out-Host
    return ($LASTEXITCODE -eq 0)
}

function Get-FixtureState {
    $diff = git -c core.quotepath=false status --porcelain -- tests/fixtures/protocol
    $content = git diff --no-color -- tests/fixtures/protocol
    return (($diff + $content) -join "`n")
}

$runCore = $Scope -in @('core', 'all')
$runDesktop = $Scope -in @('desktop', 'all')
$runDocs = $Scope -in @('docs', 'desktop', 'all')

if ($runCore) {
    Invoke-Step 'core-build-test' {
        param($log)
        Invoke-ChildScript -Log $log -Script 'tools/scripts/build-windows.ps1' -Arguments @('-Preset', 'core-only')
    }

    Invoke-Step 'protocol-fixture-drift' {
        param($log)
        $emitter = Get-ChildItem -Path 'build/core-only' -Recurse -Filter 'stsync_emit_protocol_fixtures.exe' -ErrorAction SilentlyContinue |
            Select-Object -First 1
        if (-not $emitter) { throw 'stsync_emit_protocol_fixtures.exe not found under build/core-only' }
        $before = Get-FixtureState
        & $emitter.FullName 'tests/fixtures/protocol' *>&1 | Tee-Object -FilePath $log | Out-Host
        if ($LASTEXITCODE -ne 0) { return $false }
        $after = Get-FixtureState
        if ($before -ne $after) {
            Add-Content -Path $log -Value "protocol fixtures changed after regeneration; commit the regenerated files:`n$(git status --porcelain -- tests/fixtures/protocol)" -Encoding utf8
            return $false
        }
        return $true
    }

    Invoke-Step 'jni-boundary' {
        param($log)
        Invoke-ChildScript -Log $log -Script 'tests/jni/run-jni-verification.ps1'
    }
}

if ($runDesktop) {
    Invoke-Step 'desktop-build-test' {
        param($log)
        Invoke-ChildScript -Log $log -Script 'tools/scripts/build-windows.ps1' -Arguments @('-Preset', 'windows-msvc')
    }
}

if ($runDocs) {
    Invoke-Step 'docs-links' {
        param($log)
        $broken = [System.Collections.Generic.List[string]]::new()
        $files = git -c core.quotepath=false ls-files -- '*.md'
        $linkPattern = [regex]'\]\(([^)\s]+)(?:\s+"[^"]*")?\)'
        $fencePattern = [regex]'(?s)```.*?```'
        foreach ($file in $files) {
            $text = Get-Content -LiteralPath $file -Raw -Encoding utf8
            if (-not $text) { continue }
            $text = $fencePattern.Replace($text, '')
            foreach ($match in $linkPattern.Matches($text)) {
                $target = $match.Groups[1].Value
                if ($target -match '^[a-zA-Z][a-zA-Z0-9+.-]*:' -or $target.StartsWith('#')) { continue }
                $pathPart = [Uri]::UnescapeDataString(($target -split '#')[0])
                if (-not $pathPart) { continue }
                $resolved = [IO.Path]::Combine($repoRoot, [IO.Path]::GetDirectoryName($file), $pathPart)
                if (-not (Test-Path -LiteralPath $resolved)) { $broken.Add("${file}: $target") }
            }
        }
        $report = if ($broken.Count) { $broken -join "`n" } else { 'no broken relative links' }
        Set-Content -Path $log -Value "checked $(@($files).Count) files`n$report" -Encoding utf8
        if ($broken.Count) { $broken | ForEach-Object { Write-Host "  broken: $_" } }
        return ($broken.Count -eq 0)
    }
}

$allOk = -not ($steps | Where-Object { -not $_.ok })
$summary = [ordered]@{
    scope    = $Scope
    ok       = $allOk
    started  = $stamp
    commit   = (git rev-parse HEAD)
    branch   = (git rev-parse --abbrev-ref HEAD)
    dirty    = [bool](git status --porcelain)
    steps    = $steps
}
$summaryPath = Join-Path $evidenceDir 'summary.json'
$summary | ConvertTo-Json -Depth 4 | Set-Content -Path $summaryPath -Encoding utf8

Write-Host ("== verify ({0}): {1} ==" -f $Scope, $(if ($allOk) { 'passed' } else { 'FAILED' }))
Write-Host "summary: $summaryPath"
exit $(if ($allOk) { 0 } else { 1 })
