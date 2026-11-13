# Run in an already configured MSVC developer shell. No downloads or user data.
param([string]$BuildDirectory = '')
$ErrorActionPreference = 'Stop'
$desktop = Split-Path $PSScriptRoot -Parent
if (!$BuildDirectory) { $BuildDirectory = Join-Path ([IO.Path]::GetTempPath()) ('stsync-private-pipe-' + [guid]::NewGuid().ToString('N')) }
New-Item -ItemType Directory -Path $BuildDirectory -Force | Out-Null
Push-Location $BuildDirectory
try {
    & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /D_WIN32_WINNT=0x0601 /I"$desktop/src" "$desktop/src/runtime/windows_private_pipe.cpp" "$desktop/src/runtime/helper_capture_channel.cpp" "$PSScriptRoot/windows_private_pipe_native_tests.cpp" /Fe:private-pipe-tests.exe /link advapi32.lib bcrypt.lib
    if ($LASTEXITCODE -ne 0) { throw 'Windows native private pipe compilation failed' }
    & .\private-pipe-tests.exe
    if ($LASTEXITCODE -ne 0) { throw 'Windows native private pipe tests failed' }
} finally { Pop-Location }
