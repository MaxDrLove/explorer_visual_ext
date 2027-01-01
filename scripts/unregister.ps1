[CmdletBinding(SupportsShouldProcess)]
param()
. "$PSScriptRoot\shell.ps1"

$action = (Get-Message 'Unregister {0} and stop the preview hosts that loaded it') -f $dll
if ($PSCmdlet.ShouldProcess('HKCU\Software\Classes', $action)) {
    Invoke-ShellRegistration $false | Out-Null
    if ((Test-Path -LiteralPath $previewList) -and
        (Get-Item -LiteralPath $previewList).GetValue($previewId) -eq $previewLabel -and
        $PSCmdlet.ShouldProcess($previewList, (Get-Message 'Remove per-user preview list entry'))) {
        Remove-ItemProperty -LiteralPath $previewList -Name $previewId
        # register.ps1 may have created the key, and an empty one is of no use to anybody.
        $list = Get-Item -LiteralPath $previewList
        if (!$list.ValueCount -and !$list.SubKeyCount) { Remove-Item -LiteralPath $previewList }
    }
    Update-Shell
}
