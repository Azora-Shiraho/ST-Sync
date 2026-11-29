# Windows release host only. Makes local artifacts; no install, launch or upload.
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [ValidatePattern('^[0-9a-f]{40}$')] [string]$CodeCommit,
    [Parameter(Mandatory)] [string]$PublishedWindowsZip,
    [Parameter(Mandatory)] [string]$PublishedAndroidApk,
    [Parameter(Mandatory)] [string]$GradleExecutable,
    [Parameter(Mandatory)] [string]$Aapt,
    [Parameter(Mandatory)] [string]$ApkSigner,
    [string]$Python = 'python.exe',
    [string]$SigningDirectory = ''
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path
Push-Location $repo
try {
    $head = & git rev-parse --verify HEAD
    if ($LASTEXITCODE -ne 0 -or $head -cne $CodeCommit) { throw 'Use the exact committed Beta checkout.' }
    $dirty = & git status --porcelain --untracked-files=no
    if ($LASTEXITCODE -ne 0 -or $dirty) { throw 'Tracked source must match the Beta commit.' }
    function Get-IsolatedReference([string]$Path, [string]$Digest) {
        $file = Get-Item -LiteralPath $Path
        $inside = [IO.Path]::GetFullPath((Join-Path $repo 'build')) + [IO.Path]::DirectorySeparatorChar
        if ($file.PSIsContainer -or -not $file.FullName.StartsWith($inside, [StringComparison]::OrdinalIgnoreCase) -or
            (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash -ine $Digest) {
            throw 'An exact published reference file inside this clone build directory is required.'
        }
        return $file.FullName
    }
    $windowsReference = Get-IsolatedReference $PublishedWindowsZip 'f2254b8b8cefdd73cc7cfadb5459360544399f41df63daf05437164dc36b68b1'
    $androidReference = Get-IsolatedReference $PublishedAndroidApk '3cae5607946ca3eaa31f3448f011e0cfd79698a7f2f63f6f45658109ff047662'
    $GradleExecutable = (Get-Item -LiteralPath $GradleExecutable).FullName
    $Aapt = (Get-Item -LiteralPath $Aapt).FullName
    $ApkSigner = (Get-Item -LiteralPath $ApkSigner).FullName
    if ([string]::IsNullOrWhiteSpace($SigningDirectory)) {
        $SigningDirectory = Join-Path $env:LOCALAPPDATA 'ST-Sync/signing'
    }
    foreach ($file in @('android-release.secrets.dpapi', 'stsync-android-release.p12')) {
        if (-not (Test-Path -LiteralPath (Join-Path $SigningDirectory $file) -PathType Leaf)) {
            throw 'Android release signing inputs must already be available to this Windows account.'
        }
    }
    $qtDeploy = 'D:\Qt\6.11.2\msvc2022_64\bin\windeployqt.exe'
    if (-not (Test-Path -LiteralPath $qtDeploy -PathType Leaf)) { throw 'Qt 6.11.2 MSVC deployment tool is required.' }
    foreach ($asset in @('embedded-components.json', 'candidate-baseline.json', 'candidate-overlay.zip', 'candidate-sources.zip', 'npm.zip', 'embedded-tavern.zip')) {
        if (-not (Test-Path -LiteralPath (Join-Path 'apps/android/app/src/main/assets' $asset) -PathType Leaf)) {
            throw 'Prepare the pinned Android runtime assets in this isolated checkout first.'
        }
    }
    $build = 'build/windows-msvc-beta'
    $stage = 'build/paired-beta-0.1.2-beta.2'
    if ((Test-Path -LiteralPath $build) -or (Test-Path -LiteralPath $stage)) {
        throw 'Use fresh output directories in a fresh isolated checkout.'
    }
    $deploy = Join-Path $stage 'qt-check'
    $publish = Join-Path $stage 'windows'
    $androidRelease = Join-Path $stage 'android'
    $isolatedAndroid = Join-Path $stage 'isolated-android'
    $androidProof = Join-Path $stage 'android-materials'
    New-Item -ItemType Directory -Path $deploy -Force | Out-Null

    & (Join-Path $repo 'tools/scripts/build-windows.ps1') -Preset 'windows-msvc-beta' `
        -Targets @('stsync_desktop', 'stsync_owned_helper_diagnostic') -SkipTests
    $desktop = Join-Path $build 'apps/desktop/stsync_desktop.exe'
    $helper = Join-Path $build 'apps/desktop/stsync_owned_helper_diagnostic.exe'
    Copy-Item -LiteralPath $desktop -Destination $deploy
    & $qtDeploy --release --no-translations --no-compiler-runtime --no-system-d3d-compiler `
        --no-system-dxc-compiler (Join-Path $deploy 'stsync_desktop.exe')
    if ($LASTEXITCODE -ne 0) { throw 'Could not identify the exact desktop Qt runtime.' }
    & $Python (Join-Path $PSScriptRoot 'stage_windows_paired_beta.py') --published-runtime $windowsReference `
        --deployed-runtime $deploy --desktop $desktop --helper $helper --output $publish --code-commit $CodeCommit
    if ($LASTEXITCODE -ne 0) { throw 'Windows package verification failed.' }

    & (Join-Path $PSScriptRoot 'build-android-candidate.ps1') -PairedWholeBeta -VersionName '0.1.2-beta.2' `
        -VersionCode 5 -GradleExecutable $GradleExecutable -ApkSigner $ApkSigner -OutputDirectory $androidRelease `
        -ReleaseQaVariant 'releaseBetaAcceptance' -ReleaseQaOutputDirectory $isolatedAndroid `
        -SigningDirectory $SigningDirectory -Offline
    & $Python (Join-Path $PSScriptRoot 'verify_android_paired_beta.py') --stable $androidReference `
        --beta (Join-Path $androidRelease 'ST-Sync-0.1.2-beta.2-Android-signed.apk') `
        --acceptance (Join-Path $isolatedAndroid 'ST-Sync-0.1.2-beta.2-Android-releaseBetaAcceptance.apk') `
        --output $androidProof --source-commit $CodeCommit --aapt $Aapt --apksigner $ApkSigner
    if ($LASTEXITCODE -ne 0) { throw 'Android package verification failed.' }
    Write-Host 'PAIRED_BETA_ARTIFACTS_READY (runtime acceptance and publication are pending)'
}
finally { Pop-Location }
