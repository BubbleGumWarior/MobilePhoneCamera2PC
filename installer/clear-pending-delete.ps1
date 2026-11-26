# Run by the installer (elevated). Cancels a "delete at next restart" that an earlier uninstall may
# have queued for the camera DLL; otherwise it would delete the freshly installed DLL on reboot.
# Entries in PendingFileRenameOperations come in pairs: source, target ("" = delete).
param([Parameter(Mandatory)][string]$Path, [switch]$DryRun)
$key = "HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager"
$name = "PendingFileRenameOperations"
$ops = (Get-Item $key).GetValue($name)
if (-not $ops) { exit 0 }
$keep = New-Object System.Collections.Generic.List[string]
$removed = 0
for ($i = 0; $i + 1 -lt $ops.Count; $i += 2) {
    $source = $ops[$i] -replace '^\*\d+', ''        # optional "*1" flag prefix
    $source = $source -replace '^\\\?\?\\', ''       # \??\ prefix
    if ($ops[$i + 1] -eq "" -and [string]::Equals($source, $Path, [StringComparison]::OrdinalIgnoreCase)) {
        $removed++
        continue
    }
    $keep.Add($ops[$i]); $keep.Add($ops[$i + 1])
}
if ($DryRun) {
    "would remove $removed entr$(if ($removed -eq 1) { 'y' } else { 'ies' }); $($keep.Count / 2) other operation(s) kept"
    exit 0
}
if ($removed -eq 0) { exit 0 }
if ($keep.Count -gt 0) {
    Set-ItemProperty -Path $key -Name $name -Value ([string[]]$keep) -Type MultiString
} else {
    Remove-ItemProperty -Path $key -Name $name
}
