# Collect immutable local candidates and user documentation; never run them.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$AndroidProductionArchive,
    [Parameter(Mandatory)][ValidatePattern('^[0-9a-fA-F]{64}$')][string]$ExpectedAndroidSha256
)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$root=Join-Path $repo 'build/delivery/0.1.1-windows-android-code3-20261102'
if (Test-Path -LiteralPath $root) { throw 'Delivery directory already exists; do not overwrite it.' }
$windows=Join-Path $repo 'build/candidates/2026-11-02-formal-ui-wrap-fix/ST-Sync-0.1.1-Windows-x64-portable.zip'
$expectedWindows='6976802c0e0e74a91510f9cff56f22d67ccb2648bf8d1ed1fc829ed75bbf1b2f'
if ((Get-FileHash -LiteralPath $windows).Hash -ne $expectedWindows -or
    (Get-FileHash -LiteralPath $AndroidProductionArchive).Hash -ne $ExpectedAndroidSha256) { throw 'Candidate identity mismatch.' }
New-Item -ItemType Directory -Path $root,(Join-Path $root 'windows'),(Join-Path $root 'android') | Out-Null
Copy-Item -LiteralPath $windows -Destination (Join-Path $root 'windows/ST-Sync-0.1.1-Windows-x64-portable.zip')
Copy-Item -LiteralPath $AndroidProductionArchive -Destination (Join-Path $root 'android/ST-Sync-0.1.1-code3-Android-signed.apk')
Copy-Item -LiteralPath (Join-Path $repo 'docs/shared/Windows便携版使用说明.md') -Destination (Join-Path $root 'Windows使用说明.md')
$notes=Get-Content -LiteralPath (Join-Path $repo 'docs/release/0.1.1-Windows首版候选说明.md') -Raw -Encoding utf8
$notes=$notes.Replace('../shared/Windows便携版使用说明.md','Windows使用说明.md')
# Repository evidence links stay readable when copied outside the repository.
$notes=$notes.Replace('../验收证据/','../../../docs/验收证据/')
$notes | Set-Content -LiteralPath (Join-Path $root '候选说明与验证矩阵.md') -Encoding utf8
$guide=Get-Content -LiteralPath (Join-Path $root 'Windows使用说明.md') -Raw -Encoding utf8
$guide.Replace('../release/0.1.1-Windows首版候选说明.md','候选说明与验证矩阵.md') | Set-Content -LiteralPath (Join-Path $root 'Windows使用说明.md') -Encoding utf8
'生产包名签名候选，versionCode 3；尚未安装或完成最终双端联调，不要自动覆盖已有应用。QA APK 未纳入。' | Set-Content -LiteralPath (Join-Path $root 'android/安装前说明.txt') -Encoding utf8
$files=Get-ChildItem -LiteralPath $root -Recurse -File | ForEach-Object {
    [ordered]@{path=$_.FullName.Substring($root.Length+1).Replace('\','/');bytes=$_.Length;sha256=(Get-FileHash -LiteralPath $_.FullName).Hash.ToLowerInvariant()}
}
$files | ForEach-Object { "$($_.sha256)  $($_.path)" } | Set-Content -LiteralPath (Join-Path $root 'SHA256SUMS.txt') -Encoding utf8
[ordered]@{version='0.1.1';status='local-new-install-candidate-not-published';sourceHead=(& git -C $repo rev-parse HEAD);windowsFeatureCommit='38c87338e008b76c29faaf69c3bdf8b9b36b1345';androidSourceCommit='fd7784bf9ec67282b38ba9ef4503f4602e42c1f3';androidVersionCode=3;androidCurrentProductionCandidateAvailable=$true;finalPairJointVerified=$false;oldBinaryUpgradeVerified=$false;files=@($files)} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $root 'candidate-manifest.json') -Encoding utf8
Write-Host "Local candidate delivery prepared: $root"
