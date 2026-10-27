[CmdletBinding()]
param(
    [string]$BuildDirectory = 'build/windows-msvc-release',
    [string]$OutputDirectory = 'build/candidates/2026-10-27'
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
Set-Location $repo
$output = Join-Path $repo $OutputDirectory
$build = Join-Path $repo $BuildDirectory
$app = Join-Path $build 'apps/desktop/stsync_desktop.exe'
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

foreach ($required in @($app, $qtDeploy, (Join-Path $nodeRoot 'npm.cmd'),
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

交付类型：Windows x64 便携 ZIP。解压后运行 `stsync_desktop.exe`，首次启动按界面完成酒馆位置配置。

包内包含 Qt 运行组件、MSVC 运行库、Node.js 24.22.1/npm 与 Git。程序从包内运行目录调用 Node.js 与 Git。

角色卡、单人聊天、世界书和设置文件按逐文件事务处理。设置支持基于共同快照合并，凭据与设备偏好保留目标端值；群组定义、成员关联及已列出的群聊文件按关联计划成组写入，群聊引用不完整时保持待处理。设置同字段冲突由用户选择。卡片、聊天与设置中的插件附属字段随原文件保留；预设、独立用户文件、插件目录、数据库和浏览器数据保持待适配。

本包为解压即用的便携包，不包含安装器。首次启动按界面配置酒馆目录。候选包还需在干净 Windows 用户目录检查首次启动、配置保存、任务迁移、升级后用户资料保留及卸载/删除程序时的用户资料处理，之后再进入发布流程。
'@
Set-Content -LiteralPath (Join-Path $appDirectory '使用说明.md') -Value $readme -Encoding utf8
Copy-Item -LiteralPath (Join-Path $nodeRoot 'LICENSE') -Destination (Join-Path $appDirectory 'NODE-LICENSE.txt') -ErrorAction SilentlyContinue
Copy-Item -LiteralPath (Join-Path $gitRoot 'LICENSE.txt') -Destination (Join-Path $appDirectory 'GIT-LICENSE.txt') -ErrorAction SilentlyContinue

$version = '0.1.0'
$archive = Join-Path $output "ST-Sync-$version-Windows-x64-portable.zip"
if (Test-Path -LiteralPath $archive) {
    $archiveFull = [IO.Path]::GetFullPath($archive)
    if (-not $archiveFull.StartsWith($outputFull, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Candidate archive path escaped the output directory.'
    }
    Remove-Item -LiteralPath $archiveFull -Force
}
Compress-Archive -LiteralPath $appDirectory -DestinationPath $archive -CompressionLevel Optimal
$stageResolved = (Resolve-Path -LiteralPath $stage).Path
if (-not $stageResolved.StartsWith($outputFull, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Resolved package staging path escaped the output directory; cleanup was stopped.'
}
Remove-Item -LiteralPath $stageResolved -Recurse -Force
Get-Item -LiteralPath $archive | Select-Object FullName, Length
