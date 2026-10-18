# Dedicated Windows native-session acceptance; no user data or shared ports.
[CmdletBinding()]
param(
    [string]$EvidenceRoot = 'build/evidence/native-session',
    [string]$QtBin = 'D:/Qt/6.11.2/msvc2022_64/bin',
    [string]$OpenSsl = 'C:/Program Files/Git/usr/bin/openssl.exe'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$evidence = [IO.Path]::GetFullPath((Join-Path $repo $EvidenceRoot))
if (-not $evidence.StartsWith((Join-Path $repo 'build') + [IO.Path]::DirectorySeparatorChar,
    [StringComparison]::OrdinalIgnoreCase)) { throw 'EvidenceRoot must be inside repository build.' }
# A fresh root prevents an old identity from contaminating acceptance.
if (Test-Path -LiteralPath $evidence) { throw 'Use a fresh native-session evidence directory.' }
New-Item -ItemType Directory $evidence | Out-Null
$savedPath = $env:PATH
try {
    $env:PATH = $QtBin + ';' + $env:PATH
    foreach ($peer in @('a', 'b')) {
        & $OpenSsl req -x509 -newkey rsa:2048 -nodes -keyout (Join-Path $evidence "$peer.key") -out (Join-Path $evidence "$peer.pem") -days 2 -subj "/CN=stsync-$peer" 2> (Join-Path $evidence "$peer-generation.txt")
        if ($LASTEXITCODE -ne 0) { throw 'Fixture certificate generation failed.' }
    }
    & (Join-Path $repo 'build/strict-p3/apps/desktop/tools/stsync_native_acceptance.exe') (Join-Path $evidence 'a.pem') (Join-Path $evidence 'a.key') (Join-Path $evidence 'b.pem') (Join-Path $evidence 'b.key') (Join-Path $evidence 'credentials') > (Join-Path $evidence 'native.txt')
    if ($LASTEXITCODE -ne 0) { throw 'Native-session acceptance failed.' }
    Get-Content (Join-Path $evidence 'native.txt')
} finally {
    # Test-only plaintext provisioning keys are no longer needed after DPAPI import.
    foreach ($peer in @('a', 'b')) {
        $fixtureKey = Join-Path $evidence "$peer.key"
        if (Test-Path -LiteralPath $fixtureKey) { Remove-Item -LiteralPath $fixtureKey }
    }
    $env:PATH = $savedPath
}
