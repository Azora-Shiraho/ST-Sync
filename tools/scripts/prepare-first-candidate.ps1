# Freeze exact verified artifacts and sidecar documentation; never run or publish them.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$AndroidProductionArchive,
    [Parameter(Mandatory)][ValidatePattern('^[0-9a-fA-F]{64}$')][string]$ExpectedAndroidSha256
)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
. (Join-Path $PSScriptRoot 'assert-isolated-path.ps1')
$build=Join-Path $repo 'build'
$root=Assert-IsolatedPath -Path (Join-Path $build 'delivery/0.1.1-windows-android-code3-frozen-20261103') -AllowedRoot $build
$windows=Assert-IsolatedPath -Path (Join-Path $build 'candidates/2026-11-03-install-worker-hover-final/ST-Sync-0.1.1-Windows-x64-portable.zip') -AllowedRoot $build
$android=Assert-IsolatedPath -Path $AndroidProductionArchive -AllowedRoot $build
$expectedWindows='1a63cb1b4ff1050e72cf6cbfa9d2b9616910765673f5f8c0dc2778bd94c78d8a'
$expectedAndroid='3cae5607946ca3eaa31f3448f011e0cfd79698a7f2f63f6f45658109ff047662'
if ($ExpectedAndroidSha256 -ne $expectedAndroid -or
    (Get-FileHash -LiteralPath $windows).Hash -ne $expectedWindows -or
    (Get-FileHash -LiteralPath $android).Hash -ne $expectedAndroid) { throw 'Candidate identity mismatch.' }
if (Test-Path -LiteralPath $root) { throw 'Frozen delivery already exists; do not overwrite it.' }
$audit=Join-Path $build 'evidence/release-freeze-20261103'
$copyDocs=[ordered]@{
    'docs/shared/Windows便携版使用说明.md'='Windows使用说明.md'
    'docs/release/0.1.1-Windows首版候选说明.md'='候选说明与验证矩阵.md'
    'docs/release/0.1.1-组件许可与签名核查.md'='组件许可与签名核查.md'
    'docs/release/0.1.1-清理候选清单.md'='清理候选清单.md'
    'docs/release/0.1.1-清理候选清单.json'='清理候选清单.json'
}
$reports=@('package-audit.json','qt-components.json','apksigner.txt','apk-badging.txt','zipalign.txt','elf-16kb.txt','tool-results.json')
foreach ($source in $copyDocs.Keys) { if (!(Test-Path -LiteralPath (Join-Path $repo $source))) { throw "Missing documentation: $source" } }
foreach ($name in $reports + @('SillyTavern-embedded-LICENSE.txt')) { if (!(Test-Path -LiteralPath (Join-Path $audit $name))) { throw "Missing audit evidence: $name" } }
New-Item -ItemType Directory -Path $root,(Join-Path $root 'windows'),(Join-Path $root 'android'),(Join-Path $root 'audit'),(Join-Path $root 'licenses') | Out-Null
Copy-Item -LiteralPath $windows -Destination (Join-Path $root 'windows/ST-Sync-0.1.1-Windows-x64-portable.zip')
Copy-Item -LiteralPath $android -Destination (Join-Path $root 'android/ST-Sync-0.1.1-code3-Android-signed.apk')
foreach ($source in $copyDocs.Keys) {
    $text=Get-Content -LiteralPath (Join-Path $repo $source) -Raw -Encoding utf8
    if ($source.EndsWith('.md')) {
        $text=$text.Replace('../shared/Windows便携版使用说明.md','Windows使用说明.md').Replace('../release/0.1.1-Windows首版候选说明.md','候选说明与验证矩阵.md')
        $text=$text.Replace('0.1.1-组件许可与签名核查.md','组件许可与签名核查.md').Replace('0.1.1-清理候选清单.md','清理候选清单.md')
        $text=$text.Replace('../验收证据/','https://github.com/Azora-Shiraho/ST-Sync/blob/7da1cafd5ee33d228ba6b8a2507b9eb4bca7ac20/docs/验收证据/')
    }
    [IO.File]::WriteAllText((Join-Path $root $copyDocs[$source]),$text,[Text.UTF8Encoding]::new($false))
}
foreach ($name in $reports) { Copy-Item -LiteralPath (Join-Path $audit $name) -Destination (Join-Path $root ('audit/'+$name)) }
Copy-Item -LiteralPath (Join-Path $audit 'SillyTavern-embedded-LICENSE.txt') -Destination (Join-Path $root 'licenses/SillyTavern-LICENSE.txt')
$package=Join-Path $build 'evidence/hover-scoped-20261103-2/extracted/ST-Sync'
foreach ($name in @('NODE-LICENSE.txt','GIT-LICENSE.txt')) { Copy-Item -LiteralPath (Join-Path $package $name) -Destination (Join-Path $root ('licenses/'+$name)) }
[IO.File]::WriteAllText((Join-Path $root 'README.md'),"# ST-Sync 0.1.1 本地冻结候选`n`n最终两包及摘要见candidate-manifest.json和SHA256SUMS.txt。仅承诺Windows便携版＋Android内置宿主局域网的新装范围，升级未保证。`n`n许可材料尚未闭合，尚未批准正式发布；先阅读[候选说明](候选说明与验证矩阵.md)、[Windows说明](Windows使用说明.md)和[许可核查](组件许可与签名核查.md)。licenses侧车不是完整许可通过声明。清理清单仅提案，没有删除授权。`n",[Text.UTF8Encoding]::new($false))
$files=@(Get-ChildItem -LiteralPath $root -Recurse -File | Sort-Object FullName | ForEach-Object {
    [ordered]@{path=$_.FullName.Substring($root.Length+1).Replace('\','/');bytes=$_.Length;sha256=(Get-FileHash -LiteralPath $_.FullName).Hash.ToLowerInvariant()}
})
$manifest=[ordered]@{
    version='0.1.1';status='frozen-local-candidate-license-incomplete-not-published'
    documentationHeadAtPreparation=(& git -C $repo rev-parse HEAD);documentationPendingReview=$true
    windowsCodeCommit='be8e79b79c9c3b3dc449c7ffec04f7c612286b5f'
    androidSourceCommit='fd7784bf9ec67282b38ba9ef4503f4602e42c1f3'
    evidenceCommit='7da1cafd5ee33d228ba6b8a2507b9eb4bca7ac20'
    androidVersionCode=3;finalPairJointVerified=$true
    jointScope='same synthetic card: Windows to phone verified deployment, then phone to Windows byte-identical staging'
    windowsReturnedCardRedeployed=$false;oldBinaryUpgradeVerified=$false
    licenseReviewComplete=$false;windowsAuthenticodeSigned=$false
    releaseApproved=$false;cleanupExecuted=$false
    remainingGates=@('project license selection','Qt distribution path and notices','embedded Android component source and notices','other runtime redistribution inventory','documentation review and explicit publication approval')
    files=$files
}
$manifest | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $root 'candidate-manifest.json') -Encoding utf8
$checksummedFiles=@(Get-ChildItem -LiteralPath $root -Recurse -File | Sort-Object FullName)
$checksumLines=@($checksummedFiles | ForEach-Object { "$( (Get-FileHash -LiteralPath $_.FullName).Hash.ToLowerInvariant() )  $($_.FullName.Substring($root.Length+1).Replace('\','/'))" })
$checksumLines | Set-Content -LiteralPath (Join-Path $root 'SHA256SUMS.txt') -Encoding utf8
if ((Get-FileHash -LiteralPath (Join-Path $root 'windows/ST-Sync-0.1.1-Windows-x64-portable.zip')).Hash -ne $expectedWindows -or
    (Get-FileHash -LiteralPath (Join-Path $root 'android/ST-Sync-0.1.1-code3-Android-signed.apk')).Hash -ne $expectedAndroid) { throw 'Copied artifact mismatch.' }
Write-Host "Frozen local delivery prepared: $root"
