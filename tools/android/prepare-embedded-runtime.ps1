# Default APK keeps Node/npm and downloads the pinned Tavern source on first use.
# Pass -IncludeTavern for the optional offline bundle.
# Requires Python 3 and GNU patch on PATH for the pinned candidate asset generator.
# Missing tools fail preparation; do not substitute a stock bundle.
param([switch]$IncludeTavern)
$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$components = Join-Path $repo 'build/components'
$node = Join-Path $components 'node24'
New-Item -ItemType Directory -Force $node | Out-Null
$archive = Join-Path $node 'runtime.zip'
if (!(Test-Path -LiteralPath $archive)) {
    Invoke-WebRequest 'https://github.com/fogtape/nodejs-mobile/releases/download/v24.22.1-0/nodejs-mobile-android-24.22.1-0.zip' -OutFile $archive
}
if ((Get-FileHash -LiteralPath $archive).Hash -ne 'd6fd9f610fe5d81fede8f0d400c5a62723247725a19831835f15abf4f0604250') { throw 'Runtime checksum mismatch.' }
& tar.exe -xf $archive -C $node
if ($LASTEXITCODE) { throw 'Runtime extraction failed.' }
$commit = '82b64a45c34facbc98ff4b9f33c067d3ccab6a17'
$tavern = Join-Path $components 'tavern'
New-Item -ItemType Directory -Force $tavern | Out-Null
$sourceArchive = Join-Path $tavern "source-$commit.zip"
if (!(Test-Path -LiteralPath $sourceArchive)) {
    Invoke-WebRequest "https://codeload.github.com/SillyTavern/SillyTavern/zip/$commit" -OutFile $sourceArchive
}
$source = Join-Path $tavern "SillyTavern-$commit"
if ((Get-FileHash -LiteralPath $sourceArchive).Hash -ne 'a3feec14b1f729f9de691d8e247bb8b1c10114d097d7725520d729edb975c25b') { throw 'Source checksum mismatch.' }
if (Test-Path -LiteralPath $source) { Remove-Item -LiteralPath $source -Recurse -Force }
& {
    & tar.exe -xf $sourceArchive -C $tavern
    if ($LASTEXITCODE) { throw 'Source extraction failed.' }
}
$assets = Join-Path $repo 'apps/android/app/src/main/assets'
New-Item -ItemType Directory -Force $assets | Out-Null
$bundle = Join-Path $tavern 'embedded-tavern.zip'
$packagedBundle = Join-Path $assets 'embedded-tavern.zip'
if ($IncludeTavern) {
    Push-Location $source
    try {
        & npm.cmd ci --omit=dev --ignore-scripts --os=android --cpu=x64 --no-audit --no-fund
        if ($LASTEXITCODE) { throw 'Dependency preparation failed.' }
    } finally { Pop-Location }
    & tar.exe -a -cf $bundle -C $source .
    if ($LASTEXITCODE) { throw 'Component packaging failed.' }
    Copy-Item -LiteralPath $bundle -Destination $packagedBundle
} elseif (Test-Path -LiteralPath $packagedBundle) {
    # Remove only the generated asset, never user instances or source caches.
    Remove-Item -LiteralPath $packagedBundle -Force
}
$npmSource = Join-Path $env:ProgramFiles 'nodejs/node_modules/npm'
$npmPackage = Get-Content -LiteralPath (Join-Path $npmSource 'package.json') -Raw | ConvertFrom-Json
if ($npmPackage.version -ne '11.6.2') { throw "Expected the pinned npm 11.6.2 package; found $($npmPackage.version)." }
$npmBundle = Join-Path $components 'npm-runtime.zip'
if (Test-Path -LiteralPath $npmBundle) { Remove-Item -LiteralPath $npmBundle -Force }
Compress-Archive -Path (Join-Path $npmSource '*') -DestinationPath $npmBundle -CompressionLevel Optimal
$npmDigest = (Get-FileHash -LiteralPath $npmBundle -Algorithm SHA256).Hash
Copy-Item -LiteralPath $npmBundle -Destination (Join-Path $repo 'apps/android/app/src/main/assets/npm.zip')
# Preserve the candidate's offline qualification while shipping verified patch bytes.
$candidateOutput = Join-Path $components ("candidate-assets-" + [guid]::NewGuid().ToString('N'))
& python (Join-Path $PSScriptRoot 'prepare-continuity-assets.py') --source-tree $source --output-dir $candidateOutput
if ($LASTEXITCODE) { throw 'Candidate asset preparation failed.' }
foreach ($name in @('candidate-baseline.json', 'candidate-overlay.zip', 'candidate-sources.zip')) {
    Copy-Item -LiteralPath (Join-Path $candidateOutput $name) -Destination (Join-Path $assets $name)
}
$candidateManifest = Get-Content -Raw -LiteralPath (Join-Path $candidateOutput 'candidate-manifest.json') | ConvertFrom-Json
[ordered]@{
    candidate = $candidateManifest
    node = '24.22.1'; mobile = '24.22.1-0'; sourceCommit = $commit
    npm = $npmPackage.version; npmDigest = $npmDigest
    runtimeDigest = (Get-FileHash -LiteralPath $archive).Hash
    sourceDigest = (Get-FileHash -LiteralPath $sourceArchive).Hash
    lockDigest = (Get-FileHash -LiteralPath (Join-Path $source 'package-lock.json')).Hash
    distribution = $(if ($IncludeTavern) { 'bundled' } else { 'download' })
    bundleDigest = $(if ($IncludeTavern) { (Get-FileHash -LiteralPath $bundle).Hash } else { '' })
} | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $tavern 'component-manifest.json') -Encoding UTF8
Copy-Item -LiteralPath (Join-Path $tavern 'component-manifest.json') -Destination (Join-Path $repo 'apps/android/app/src/main/assets/embedded-components.json')
