[CmdletBinding(SupportsShouldProcess)]
param()
. "$PSScriptRoot\shell.ps1"

# The registered copy is the installed one (or a build registered in place by an older version); a missing file falls back
# to the built DLL, which can still remove the keys.
$server = Get-RegisteredServer
if (!$server) {
    $built = Join-Path $dist 'explorer_visual_ext.dll'
    if (Test-Path -LiteralPath $built) { $server = $built }
}
$action = (Get-Message 'Unregister {0} and stop the preview hosts that loaded it') -f $server
if ($PSCmdlet.ShouldProcess('HKCU\Software\Classes', $action)) {
    if ($server) { Invoke-ShellRegistration $false $server | Out-Null }
    foreach ($entry in $previewEntries) {
        if ((Get-PreviewEntry $entry) -eq $entry.Label -and
            $PSCmdlet.ShouldProcess($previewList, (Get-Message 'Remove per-user preview list entry'))) {
            Remove-PreviewEntry $entry
        }
    }
    Update-Shell
    Remove-OldBuilds $null
}
