[CmdletBinding(SupportsShouldProcess)]
param([switch]$IncludePreviewList)
. "$PSScriptRoot\shell.ps1"

$action = (Get-Message 'Unregister {0} and stop current-session prevhost') -f $dll
if ($PSCmdlet.ShouldProcess('HKCU\Software\Classes', $action)) {
    Invoke-ShellRegistration $false
    if ($IncludePreviewList -and (Test-Path -LiteralPath $previewList) -and
        (Get-Item -LiteralPath $previewList).GetValue($previewId) -eq $previewLabel -and
        $PSCmdlet.ShouldProcess($previewList, (Get-Message 'Remove optional per-user preview entry'))) {
        Remove-ItemProperty -LiteralPath $previewList -Name $previewId
    }
    Update-Shell
}
