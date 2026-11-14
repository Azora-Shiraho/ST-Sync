[CmdletBinding()]
param(
    [string]$BuildDirectory = 'build/windows-msvc-release',
    [string]$OutputDirectory = 'build/candidates/2026-10-28',
    [string]$Version = '',
    [string]$CodeCommit = ''
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
Set-Location $repo
if (-not $Version) {
    $versionMatch = [regex]::Match((Get-Content -Raw (Join-Path $repo 'CMakeLists.txt')),
        '(?m)^\s*VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)\s*$')
    if (-not $versionMatch.Success) { throw 'Unable to read the Windows application version.' }
    $Version = $versionMatch.Groups[1].Value
}
if ($Version -notmatch '^\d+\.\d+\.\d+(?:-[0-9A-Za-z]+(?:[.-][0-9A-Za-z]+)*)?$') {
    throw 'Invalid package version.'
}
if ($CodeCommit -and $CodeCommit -cnotmatch '^[0-9a-f]{40}$') {
    throw 'CodeCommit must identify the exact build source commit.'
}
$output = Join-Path $repo $OutputDirectory
$build = Join-Path $repo $BuildDirectory
$app = Join-Path $build 'apps/desktop/stsync_desktop.exe'
# The controller only launches this exact sibling image, never a PATH lookup.
$helperName = 'stsync_owned_helper_diagnostic.exe'
$helper = Join-Path $build ('apps/desktop/' + $helperName)
$qtDeploy = 'D:\Qt\6.11.2\msvc2022_64\bin\windeployqt.exe'
$vcRoot = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC'
$nodeRoot = Join-Path $repo 'build/components/windows-node24/node-v24.22.1-win-x64'
$vcTools = Get-ChildItem (Join-Path $vcRoot 'Tools/MSVC') -Directory |
    Where-Object { $_.Name -match '^\d+\.\d+\.\d+$' } |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
$vcRedist = Get-ChildItem (Join-Path $vcRoot 'Redist/MSVC') -Directory |
    Where-Object { $_.Name -match '^\d+\.\d+\.\d+$' } |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
$crtDirectory = if ($vcRedist) { Join-Path $vcRedist.FullName 'x64/Microsoft.VC143.CRT' } else { '' }
if ($vcTools) { $env:VCToolsInstallDir = $vcTools.FullName.TrimEnd('\') + '\' }
if ($vcRedist) { $env:VCToolsRedistDir = $vcRedist.FullName.TrimEnd('\') + '\' }
$env:VCINSTALLDIR = $vcRoot.TrimEnd('\') + '\'
if (-not (Test-Path -LiteralPath (Join-Path $nodeRoot 'node.exe') -PathType Leaf)) {
    throw "Pinned Windows Node.js 24.22.1 runtime is missing: $nodeRoot"
}
$nodeVersion = & (Join-Path $nodeRoot 'node.exe') --version
if ($LASTEXITCODE -ne 0 -or $nodeVersion.Trim() -ne 'v24.22.1') {
    throw "Unexpected packaged Node.js version: $nodeVersion"
}
$gitExe = (Get-Command git.exe -ErrorAction Stop).Source
$gitRoot = Split-Path -Parent (Split-Path -Parent $gitExe)

foreach ($required in @($app, $helper, $qtDeploy, (Join-Path $nodeRoot 'npm.cmd'),
        (Join-Path $gitRoot 'cmd/git.exe'), (Join-Path $crtDirectory 'vcruntime140.dll'),
        (Join-Path $crtDirectory 'msvcp140.dll'))) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Required package component is missing: $required"
    }
}
New-Item -ItemType Directory -Path $output -Force | Out-Null
$stage = Join-Path $output ('.windows-portable-stage-' + [guid]::NewGuid().ToString('N'))
$outputFull = [IO.Path]::GetFullPath($output).TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
$stageFull = [IO.Path]::GetFullPath($stage)
if (-not $stageFull.StartsWith($outputFull, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Package staging path escaped the output directory.'
}
$appDirectory = Join-Path $stage 'ST-Sync'
New-Item -ItemType Directory -Path $appDirectory -Force | Out-Null
Copy-Item -LiteralPath $app -Destination $appDirectory
Copy-Item -LiteralPath $helper -Destination $appDirectory
# Fail closed rather than producing a desktop-only package that cannot capture.
foreach ($source in @($app, $helper)) {
    $destination = Join-Path $appDirectory ([IO.Path]::GetFileName($source))
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $source).Hash -ne
            (Get-FileHash -Algorithm SHA256 -LiteralPath $destination).Hash) {
        throw "Packaged executable differs from its build output: $destination"
    }
}

& $qtDeploy --release --compiler-runtime --no-translations (Join-Path $appDirectory 'stsync_desktop.exe')
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed with exit code $LASTEXITCODE" }
Copy-Item -Path (Join-Path $crtDirectory '*.dll') -Destination $appDirectory -Force
foreach ($runtimeName in @('vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $appDirectory $runtimeName) -PathType Leaf)) {
        throw "The Windows package is missing the MSVC runtime: $runtimeName"
    }
}

$runtime = Join-Path $appDirectory 'runtime'
$nodeDestination = Join-Path $runtime 'nodejs'
$gitDestination = Join-Path $runtime 'git'
New-Item -ItemType Directory -Path $runtime -Force | Out-Null
Copy-Item -LiteralPath $nodeRoot -Destination $nodeDestination -Recurse
Copy-Item -LiteralPath $gitRoot -Destination $gitDestination -Recurse

$readme = @'
# ST-Sync Windows 候选包

交付类型：Windows x64 便携 ZIP。解压后运行 `stsync_desktop.exe`，首次启动按界面选择酒馆资料目录。

包内包含同目录的独立快照捕获 helper、Qt 运行组件、MSVC 运行库、Node.js 24.22.1/npm 与 Git。程序从包内运行目录调用 Node.js 与 Git。

## 已有资料同步

角色卡、聊天、世界书、预设 JSON、`user/files` 独立文件、设置和已识别的群组资料使用接收暂存与逐文件事务。预设与用户文件保留原始字节；设置字段和群组关联按应用界面核对。这条逐资料同步流程不承诺迁移插件运行状态、外部数据库或浏览器状态。

## 完整状态接续候选

本开发候选另包含完整实例目录与受支持浏览器状态的接续实现，不等同于上述逐资料同步。浏览器状态导出仅覆盖受支持候选的草稿及相关缓存，不包括任意网页、扩展或全部浏览器数据。复制插件目录不等于插件已适配或可运行；实例之外的数据目录、外部数据库与未知写入方仍不属于已验证范围。

Windows 真实快照、源实例恢复及电脑到手机完整接续尚未验收，生产能力保持关闭。本包的生成、Linux 编译或 Android 隔离欢迎页启动均不能证明完整接续可用，也不表示 Beta 已正式发布。请勿据此替换在用实例或删除备份。

本包为解压即用的便携包，不包含安装器。配置、设备身份和任务记录保存在 Windows 用户数据目录；酒馆资料保存在所选酒馆目录。升级前关闭应用，解压新版到独立目录并启动；应用会读取现有配置，酒馆资料保留在原目录。
'@
Set-Content -LiteralPath (Join-Path $appDirectory '使用说明.md') -Value $readme -Encoding utf8
Copy-Item -LiteralPath (Join-Path $nodeRoot 'LICENSE') -Destination (Join-Path $appDirectory 'NODE-LICENSE.txt') -ErrorAction SilentlyContinue
Copy-Item -LiteralPath (Join-Path $gitRoot 'LICENSE.txt') -Destination (Join-Path $appDirectory 'GIT-LICENSE.txt') -ErrorAction SilentlyContinue

# This inventory identifies the actual staged bytes, not a runtime qualification.
# The historical offline verifier only authenticates the main executable; new
# capture acceptance must also compare the helper identity from this inventory.
$componentInventory = @('stsync_desktop.exe', $helperName) | ForEach-Object {
    $component = Get-Item -LiteralPath (Join-Path $appDirectory $_)
    [ordered]@{ name = $_; bytes = $component.Length;
        sha256 = (Get-FileHash -Algorithm SHA256 -LiteralPath $component.FullName).Hash.ToLowerInvariant() }
}
$inventory = [ordered]@{ schema = 1; version = $version; components = @($componentInventory);
    runtimeValidated = $false }
# The caller supplies the actual build identity; packaging HEAD is not evidence.
if ($CodeCommit) { $inventory.codeCommit = $CodeCommit }
$inventory | ConvertTo-Json -Depth 5 |
    Set-Content -LiteralPath (Join-Path $appDirectory 'capture-components.json') -Encoding utf8

$archive = Join-Path $output "ST-Sync-$version-Windows-x64-portable.zip"
if (Test-Path -LiteralPath $archive) {
    throw "Candidate already exists; select a new output directory: $archive"
}
Compress-Archive -LiteralPath $appDirectory -DestinationPath $archive -CompressionLevel Optimal
$stageResolved = (Resolve-Path -LiteralPath $stage).Path
if (-not $stageResolved.StartsWith($outputFull, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Resolved package staging path escaped the output directory; cleanup was stopped.'
}
Remove-Item -LiteralPath $stageResolved -Recurse -Force
Get-Item -LiteralPath $archive | Select-Object FullName, Length
