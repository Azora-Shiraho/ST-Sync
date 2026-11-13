# Explicit isolated transport diagnostic. No VSS, source data or artifact upload.
# Requires an existing MSVC developer shell. Removes only its own fresh temp dir.
$ErrorActionPreference = 'Stop'
$desktop = Split-Path $PSScriptRoot -Parent
$build = Join-Path ([IO.Path]::GetTempPath()) ('stsync-helper-lifecycle-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $build | Out-Null
Push-Location $build
try {
    $common = @("$desktop/src/runtime/owned_helper_process.cpp", "$desktop/src/runtime/helper_capture_channel.cpp", "$desktop/src/runtime/windows_private_pipe.cpp")
    & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /D_WIN32_WINNT=0x0601 /I"$desktop/src" @common "$desktop/src/runtime/owned_helper_main.cpp" /Fe:owned-helper.exe /link advapi32.lib bcrypt.lib
    if ($LASTEXITCODE -ne 0) { throw 'helper compilation failed' }
    & .\owned-helper.exe
    if ($LASTEXITCODE -ne 64) { throw 'helper accepted missing diagnostic arguments' }
    & cl.exe /nologo /std:c++20 /EHsc /W4 /WX /D_WIN32_WINNT=0x0601 /I"$desktop/src" @common "$PSScriptRoot/owned_helper_process_native_tests.cpp" /Fe:owned-helper-tests.exe /link advapi32.lib bcrypt.lib
    if ($LASTEXITCODE -ne 0) { throw 'controller compilation failed' }
    & .\owned-helper-tests.exe (Join-Path $build 'owned-helper.exe')
    if ($LASTEXITCODE -ne 0) { throw 'helper lifecycle tests failed' }
} finally {
    Pop-Location
    # Do not kill an unknown process or hide a locked-file failure.
    Remove-Item -LiteralPath $build -Recurse -Force
}
