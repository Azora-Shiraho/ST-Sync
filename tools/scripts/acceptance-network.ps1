# Windows P4a read-only compatibility and P4b TLS prerequisite evidence.
# Build stsync_legacy_acceptance and stsync_tls_acceptance first with the strict preset.
[CmdletBinding()]
param(
    [string]$LegacyRepository = '../ST-Android同步',
    [string]$BinaryDirectory = 'build/strict-p3/apps/desktop/tools',
    [string]$EvidenceRoot = 'build/evidence/network-acceptance',
    [string]$QtBin = 'D:/Qt/6.11.2/msvc2022_64/bin',
    [string]$OpenSsl = 'C:/Program Files/Git/usr/bin/openssl.exe'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
Set-Location $repo
$evidence = [IO.Path]::GetFullPath((Join-Path $repo $EvidenceRoot))
if (-not $evidence.StartsWith((Join-Path $repo 'build') + [IO.Path]::DirectorySeparatorChar,
                            [StringComparison]::OrdinalIgnoreCase)) {
    throw 'EvidenceRoot must be inside this repository build directory.'
}
New-Item -ItemType Directory -Force $evidence | Out-Null
$legacy = (Resolve-Path -LiteralPath $LegacyRepository).Path
$binary = (Resolve-Path -LiteralPath $BinaryDirectory).Path
$fixture = Join-Path $repo 'tools/fixtures/legacy-agent.cjs'
$savedPath = $env:PATH
try {
    $env:PATH = $QtBin + ';' + $env:PATH
    & (Join-Path $binary 'stsync_legacy_acceptance.exe') $legacy $fixture (Join-Path $evidence 'legacy') > (Join-Path $evidence 'legacy.txt')
    if ($LASTEXITCODE -ne 0) { throw 'Legacy compatibility verification failed' }
    $cert = Join-Path $evidence 'cert.pem'
    $key = Join-Path $evidence 'key.pem'
    & $OpenSsl req -x509 -newkey rsa:2048 -nodes -keyout $key -out $cert -days 2 -subj '/CN=localhost' -addext 'subjectAltName=DNS:localhost,IP:127.0.0.1' 2> (Join-Path $evidence 'certificate-generation.txt')
    if ($LASTEXITCODE -ne 0) { throw 'Ephemeral certificate generation failed' }
    & (Join-Path $binary 'stsync_tls_acceptance.exe') $cert $key > (Join-Path $evidence 'tls.txt')
    if ($LASTEXITCODE -ne 0) { throw 'TLS prerequisite verification failed' }
    Get-Content (Join-Path $evidence 'legacy.txt')
    Get-Content (Join-Path $evidence 'tls.txt')
} finally {
    $env:PATH = $savedPath
}
