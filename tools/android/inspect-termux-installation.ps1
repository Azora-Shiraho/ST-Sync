param(
    [Parameter(Mandatory = $true)][string]$Serial,
    [Parameter(Mandatory = $true)][string]$EvidenceDirectory,
    [string]$Adb = 'D:\Tools\Android\platform-tools\adb.exe'
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath($EvidenceDirectory)
if (Test-Path -LiteralPath $root) { throw 'Evidence directory must be new.' }
New-Item -ItemType Directory -Path $root | Out-Null
function Read-Device([string[]]$Arguments) {
    $output = & $Adb -s $Serial @Arguments 2>&1
    if ($LASTEXITCODE -ne 0) { throw "ADB query failed: $Arguments" }
    return ($output -join "`n")
}
$user = (Read-Device @('shell', 'am', 'get-current-user')).Trim()
if ($user -notmatch '^\d+$') { throw 'Invalid Android user identifier.' }
$packages = Read-Device @('shell', 'pm', 'list', 'packages', '--user', $user)
if ($packages -notmatch '(?m)^package:android\s*$') { throw 'Package inventory is incomplete or unavailable.' }
$packages | Set-Content -LiteralPath (Join-Path $root 'packages.txt') -Encoding UTF8
$metadata = [ordered]@{
    serial = $Serial
    capturedAt = [DateTimeOffset]::UtcNow.ToString('o')
    androidUser = $user
    model = (Read-Device @('shell', 'getprop', 'ro.product.model')).Trim()
    sdk = (Read-Device @('shell', 'getprop', 'ro.build.version.sdk')).Trim()
    fingerprint = (Read-Device @('shell', 'getprop', 'ro.build.fingerprint')).Trim()
    emulator = (Read-Device @('shell', 'getprop', 'ro.kernel.qemu')).Trim()
    termuxInstalledForUser = [bool]($packages -match '(?m)^package:com\.termux\s*$')
    scope = 'shell package inventory for the current Android user; independent of application package visibility'
}
$metadata | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $root 'installation.json') -Encoding UTF8
$metadata | ConvertTo-Json
