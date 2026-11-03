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

# Validate saved synthetic profiles without opening or starting any instance.
function Assert-IsolatedProfile {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)]$State,
        [Parameter(Mandatory)][string]$AllowedRoot
    )
    $root=Assert-IsolatedPath -Path $AllowedRoot -AllowedRoot $AllowedRoot
    if ($State.schema_version -ne 1 -or $State.profile_id -isnot [string] -or $State.profile_id -ne 'formal-ui') { throw 'Only schema-1 synthetic UI profiles may be resumed.' }
    if ($State.instances -isnot [Array] -or $State.mappings -isnot [Array]) { throw 'Synthetic profile collections must be JSON arrays.' }
    if ($State.launcher_root -isnot [string] -or $State.launcher_root -or @($State.mappings).Count -ne 0) { throw 'Synthetic profile must not contain launcher or external mappings.' }
    if ($State.data_space_root -isnot [string] -or [string]::IsNullOrWhiteSpace($State.data_space_root)) { throw 'Synthetic data space must be a nonempty JSON string.' }
    $space=Assert-IsolatedPath -Path $State.data_space_root -AllowedRoot $root
    function Resolve-SyntheticRelative([string]$Base,$Relative) {
        if ($Relative -isnot [string] -or [string]::IsNullOrWhiteSpace($Relative)) { throw 'Synthetic relative path must be a nonempty JSON string.' }
        if ($Relative -match '^[\\/]|:' -or
            @($Relative -split '[\\/]' | Where-Object { $_ -in @('.','..','') }).Count) {
            throw 'Instance and scope paths must be nonempty relative paths without traversal.'
        }
        return Assert-IsolatedPath -Path (Join-Path $Base $Relative) -AllowedRoot $root
    }
    $ids=[Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($instance in $State.instances) {
        foreach ($field in @('instance_id','relative_path','entry_relative_path','data_relative_path')) {
            if ($instance.$field -isnot [string] -or [string]::IsNullOrWhiteSpace($instance.$field)) { throw "Synthetic instance $field must be a nonempty JSON string." }
        }
        if (!$ids.Add($instance.instance_id)) { throw 'Synthetic instance identity is duplicated.' }
        $directory=Resolve-SyntheticRelative $space $instance.relative_path
        $null=Resolve-SyntheticRelative $directory $instance.entry_relative_path
        # Require an explicit data root so startup cannot fall back to a saved
        # tavern configuration that chooses some other directory.
        $null=Resolve-SyntheticRelative $space $instance.data_relative_path
        if ($instance.launcher_relative_path -isnot [string] -or $instance.launcher_relative_path) { throw 'Launcher instances are outside this direct-install fixture.' }
    }
    if ($State.scope.tavern_relative_path -isnot [string] -or $State.scope.extras -isnot [Array]) { throw 'Synthetic scope requires a JSON path string and extras array.' }
    # Only the original empty-instance fixture may have an explicitly empty scope.
    if ($State.scope.tavern_relative_path -ne '' -or @($State.instances).Count) { $null=Resolve-SyntheticRelative $space $State.scope.tavern_relative_path }
    foreach ($extra in $State.scope.extras) { $null=Resolve-SyntheticRelative $space $extra }
    return @($State.instances).Count
}
