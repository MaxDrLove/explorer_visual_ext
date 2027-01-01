[CmdletBinding(SupportsShouldProcess)]
param()
. "$PSScriptRoot\shell.ps1"

$action = (Get-Message 'Unregister {0} and stop the preview hosts that loaded it') -f $dll
if ($PSCmdlet.ShouldProcess('HKCU\Software\Classes', $action)) {
    Invoke-ShellRegistration $false | Out-Null
    foreach ($entry in $previewEntries) {
        if ((Get-PreviewEntry $entry) -eq $entry.Label -and
            $PSCmdlet.ShouldProcess($previewList, (Get-Message 'Remove per-user preview list entry'))) {
            Remove-PreviewEntry $entry
        }
    }
    Update-Shell
}
