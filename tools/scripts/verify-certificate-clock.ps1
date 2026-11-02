# Local-only regression using a fresh Windows public certificate and JDK X.509.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$EvidenceRoot)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$root=[IO.Path]::GetFullPath($EvidenceRoot)
$prefix=[IO.Path]::GetFullPath((Join-Path $repo 'build')).TrimEnd('\')+'\'
if (!$root.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $root)) { throw 'Use a fresh build evidence root.' }
New-Item -ItemType Directory -Path $root | Out-Null
$env:PATH='D:\Qt\6.11.2\msvc2022_64\bin;'+$env:PATH
$fixture=Join-Path $root 'fixture'
& (Join-Path $repo 'build/strict-p3/apps/desktop/tools/stsync_certificate_clock_check.exe') $fixture > (Join-Path $root 'generation.txt')
if ($LASTEXITCODE) { throw 'Windows certificate generation regression failed.' }
$jdk='C:\Program Files\BellSoft\LibericaJDK-21\bin'
$classes=Join-Path $root 'classes'
& (Join-Path $jdk 'javac.exe') -encoding UTF-8 -d $classes (Join-Path $repo 'apps/android/app/src/main/java/stsync/android/NativeCertificateFailure.java') (Join-Path $repo 'tools/verification/certificate-clock/CertificateClockCheck.java')
if ($LASTEXITCODE) { throw 'JVM regression compile failed.' }
& (Join-Path $jdk 'java.exe') -cp $classes stsync.android.CertificateClockCheck (Join-Path $fixture 'public-certificate.pem') > (Join-Path $root 'jvm-checks.txt')
if ($LASTEXITCODE) { throw 'JVM X.509 regression failed.' }
Get-Content (Join-Path $root 'generation.txt')
Get-Content (Join-Path $root 'jvm-checks.txt')
