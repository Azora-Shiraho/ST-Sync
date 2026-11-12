# Explicit existing Node executable only; no download, no user ST instance.
param([Parameter(Mandatory=$true)][string]$NodeExecutable)
$ErrorActionPreference = 'Stop'
$desktop = Split-Path $PSScriptRoot -Parent
$root = Split-Path (Split-Path $desktop -Parent) -Parent
$child = Join-Path $root 'integrations/sillytavern/tests/windows-private-channel-native-child.mjs'
$build = Join-Path ([IO.Path]::GetTempPath()) ('stsync-pipe-node-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $build | Out-Null
Push-Location $build
try {
    & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /D_WIN32_WINNT=0x0601 /I"$desktop/src" "$desktop/src/runtime/windows_private_pipe.cpp" "$PSScriptRoot/windows_private_pipe_node_interop.cpp" /Fe:private-pipe-node.exe /link advapi32.lib bcrypt.lib
    if ($LASTEXITCODE -ne 0) { throw 'Native Node interop compile failed' }
    & .\private-pipe-node.exe $NodeExecutable $child
    if ($LASTEXITCODE -ne 0) { throw "Native Node interop failed: $LASTEXITCODE" }
} finally {
    Pop-Location
    Remove-Item -LiteralPath $build -Recurse -Force
}
