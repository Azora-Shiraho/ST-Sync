# Fail closed before fixture reads, writes or launches. Never follows reparse points.
function Assert-IsolatedPath {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$Path,
        [Parameter(Mandatory)][string]$AllowedRoot
    )
    function Normalize-LocalPath([string]$Value) {
        if ($Value -notmatch '^[A-Za-z]:[\\/]') { throw 'Only absolute local drive paths are accepted.' }
        foreach ($part in ($Value.Substring(3) -split '[\\/]')) {
            if ($part -notin @('.','..') -and $part -ne $part.TrimEnd(' ','.')) { throw 'Ambiguous Windows path segment.' }
        }
        $full=[IO.Path]::GetFullPath($Value).TrimEnd('\')
        if ($full -match '[~]' -or $full.Substring(2).Contains(':')) { throw 'Path aliases and alternate streams are not accepted.' }
        foreach ($part in $full.Substring(3).Split('\')) {
            if ($part -ne $part.TrimEnd(' ','.')) { throw 'Ambiguous Windows path segment.' }
        }
        if ($full.Equals('C:\RunCode',[StringComparison]::OrdinalIgnoreCase) -or
            $full.StartsWith('C:\RunCode\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Protected RunCode path rejected.' }
        return $full
    }
    $allowed=Normalize-LocalPath $AllowedRoot
    $candidate=Normalize-LocalPath $Path
    if (!$candidate.Equals($allowed,[StringComparison]::OrdinalIgnoreCase) -and
        !$candidate.StartsWith($allowed+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Path is outside the isolated fixture root.' }
    # Check every existing ancestor, including the allowed root, before using it.
    # Rejecting all reparse points also rejects junction/symlink targets outside
    # the fixture without opening or enumerating the target directory.
    $drive=[IO.Path]::GetPathRoot($candidate)
    $current=$drive
    foreach ($part in $candidate.Substring($drive.Length).Split('\')) {
        $current=Join-Path $current $part
        $item=$null
        try { $item=Get-Item -LiteralPath $current -Force -ErrorAction Stop }
        catch [System.Management.Automation.ItemNotFoundException] { }
        if ($null -ne $item -and ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'Reparse point rejected before target traversal.' }
    }
    return $candidate
}
