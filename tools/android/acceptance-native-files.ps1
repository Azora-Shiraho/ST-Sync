# Development-only phone-to-PC staging acceptance. The phone must already grant
# the dedicated sample folder to this dedicated Windows identity. No ADB tunnel.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$IdentityPath,
    [Parameter(Mandatory)][string]$PhoneAddress,
    [Parameter(Mandatory)][int]$Port,
    [string]$EvidenceRoot = 'build/evidence/native-files',
    [string]$SourceRoot = 'build/evidence/connection-ui-20261019/source'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$evidence = [IO.Path]::GetFullPath((Join-Path $repo $EvidenceRoot))
$identity = [IO.Path]::GetFullPath($IdentityPath)
$source = [IO.Path]::GetFullPath((Join-Path $repo $SourceRoot))
$build = (Join-Path $repo 'build') + [IO.Path]::DirectorySeparatorChar
foreach ($path in @($evidence, $identity, $source)) {
    if (-not $path.StartsWith($build, [StringComparison]::OrdinalIgnoreCase)) { throw 'All test paths must be under repository build.' }
}
if (Test-Path -LiteralPath $evidence) { throw 'Use a fresh evidence directory.' }
New-Item -ItemType Directory $evidence | Out-Null
$destination = Join-Path $evidence 'receive'
New-Item -ItemType Directory $destination | Out-Null
$probe = Join-Path $repo 'build/strict-p3/apps/desktop/tools/stsync_native_probe.exe'
$savedPath = $env:PATH
$env:PATH = 'D:/Qt/6.11.2/msvc2022_64/bin;' + $env:PATH
$checks = [Collections.Generic.List[string]]::new()
function Check([bool]$Ok, [string]$Name) {
    $line = $(if ($Ok) { '[通过] ' } else { '[失败] ' }) + $Name
    $checks.Add($line); $checks | Set-Content (Join-Path $evidence 'checks.txt') -Encoding utf8
    Write-Host $line
    if (-not $Ok) { throw $Name }
}
function Start-Probe([string]$Mode) {
    $info = [Diagnostics.ProcessStartInfo]::new($probe)
    $info.UseShellExecute = $false; $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true; $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = [Text.Encoding]::UTF8; $info.StandardErrorEncoding = [Text.Encoding]::UTF8
    foreach ($argument in @($Mode, $identity, $PhoneAddress, [string]$Port, '-')) { $info.ArgumentList.Add($argument) }
    if ($Mode -eq '--receive') { $info.ArgumentList.Add($destination) }
    $process = [Diagnostics.Process]::Start($info)
    return @{ Process = $process; Out = $process.StandardOutput.ReadToEndAsync(); Err = $process.StandardError.ReadToEndAsync() }
}
function Finish-Probe($Run, [string]$Name) {
    if (-not $Run.Process.WaitForExit(100000)) { $Run.Process.Kill(); $Run.Process.WaitForExit(); throw 'Probe timed out.' }
    $output = $Run.Out.GetAwaiter().GetResult() + $Run.Err.GetAwaiter().GetResult()
    $output | Set-Content (Join-Path $evidence "$Name.txt") -Encoding utf8
    $exitCode = $Run.Process.ExitCode; $Run.Process.Dispose()
    Check ($exitCode -eq 0) $Name
    return $output
}
try {
    $listing = Finish-Probe (Start-Probe '--manifest') '当前授权范围清单'
    Check ($listing.Contains('清单条目：3') -and $listing.Contains('核对样本.txt') -and -not $listing.Contains('.git/')) '中文与空文件入清单且默认排除生效'
    $interrupted = Start-Probe '--receive'
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $pending = $null
    while ($watch.ElapsedMilliseconds -lt 60000 -and -not $interrupted.Process.HasExited) {
        $records = @(Get-ChildItem $destination -Recurse -Force -Filter task.json)
        foreach ($record in $records) {
            $task = Get-Content -LiteralPath $record.FullName -Raw | ConvertFrom-Json
            if ($task.path -eq 'large.bin' -and -not $task.received) {
                $temporary = @(Get-ChildItem $record.DirectoryName -Force | Where-Object { $_.Name -ne 'task.json' -and $_.Length -ge 65536 })
                if ($temporary.Count -gt 0) { $pending = $record.FullName; break }
            }
        }
        if ($pending) { break }
        Start-Sleep -Milliseconds 5
    }
    if (-not $interrupted.Process.HasExited) { $interrupted.Process.Kill(); $interrupted.Process.WaitForExit() }
    ($interrupted.Out.GetAwaiter().GetResult() + $interrupted.Err.GetAwaiter().GetResult()) |
        Set-Content (Join-Path $evidence 'interrupted.txt') -Encoding utf8
    $interrupted.Process.Dispose()
    $interrupted = $null
    Check ([bool]$pending) '大文件传输中进程异常退出并保留接收记录'
    Check (-not (Get-Content -LiteralPath $pending -Raw | ConvertFrom-Json).received) '未校验文件保持待恢复'
    Finish-Probe (Start-Probe '--receive') '重新认证并恢复全部暂存' | Out-Null
    $records = @(Get-ChildItem $destination -Recurse -Force -Filter task.json)
    Check ($records.Count -eq 3) '恢复复用同一批任务身份'
    foreach ($record in $records) {
        $task = Get-Content -LiteralPath $record.FullName -Raw | ConvertFrom-Json
        $content = Join-Path $record.DirectoryName 'content.bin'
        $original = Join-Path $source $task.path
        Check ($task.received -and (Get-FileHash -LiteralPath $content).Hash -eq (Get-FileHash -LiteralPath $original).Hash) ("完整暂存校验：" + $task.path)
    }
    $record = $records[0]
    $task = Get-Content -LiteralPath $record.FullName -Raw | ConvertFrom-Json
    $content = Join-Path $record.DirectoryName 'content.bin'
    $written = (Get-Item -LiteralPath $content).LastWriteTimeUtc
    $task.received = $false
    $task | ConvertTo-Json -Compress | Set-Content -LiteralPath $record.FullName -Encoding utf8
    Finish-Probe (Start-Probe '--receive') '确认记录丢失后查询实际内容并恢复' | Out-Null
    Check ((Get-Content -LiteralPath $record.FullName -Raw | ConvertFrom-Json).received -and
        (Get-Item -LiteralPath $content).LastWriteTimeUtc -eq $written) '已校验内容复用且接收记录修复'
    Check (-not (Test-Path (Join-Path $destination 'large.bin'))) '接收结果保留隔离暂存且未部署'
} finally {
    if ($interrupted -and -not $interrupted.Process.HasExited) { $interrupted.Process.Kill(); $interrupted.Process.WaitForExit() }
    $env:PATH = $savedPath
}
