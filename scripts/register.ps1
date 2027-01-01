[CmdletBinding(SupportsShouldProcess)]
param([switch]$IncludePreviewList)
. "$PSScriptRoot\shell.ps1"

$kWindowsNativeBlocklist = @(
    '.zip','.rar','.7z','.tar','.gz','.tgz','.bz2','.tbz2','.xz','.txz','.zst','.tzst','.cab','.iso','.lzh','.lha',
    '.jpg','.jpeg','.png','.bmp','.dib','.gif','.tif','.tiff','.ico','.webp','.jxr','.wdp','.hdp',
    '.txt','.rtf','.pdf','.xps','.oxps','.html','.htm','.mht','.mhtml','.xml','.ini','.log',
    '.ttf','.otf','.ttc','.fon'
)
$data = & (Join-Path $dist 'eve-cli.exe') list-handlers --json
if ($LASTEXITCODE) { throw (Get-Message 'Cannot verify the active handlers and configuration.') }
$manifest = $data | ConvertFrom-Json
if ($manifest.blocked -isnot [array] -or (Compare-Object $kWindowsNativeBlocklist $manifest.blocked)) {
    throw (Get-Message 'Native blocklists disagree. Registration refused.')
}
$handlers = @($manifest.handlers.PSObject.Properties)
if ($handlers.Count -ne 5) { throw (Get-Message 'Unexpected handler list.') }
foreach ($handler in $handlers) {
    if ($handler.Name -notmatch '^[A-Za-z0-9]+Handler$' -or $handler.Value -isnot [array]) {
        throw (Get-Message 'Invalid handler descriptor.')
    }
    foreach ($ext in $handler.Value) {
        if ($ext -notmatch '^\.[a-z0-9]+$' -or $ext -in $kWindowsNativeBlocklist) {
            throw ((Get-Message 'Forbidden file extension: {0}') -f $ext)
        }
    }
}
if ($IncludePreviewList -and (Test-Path -LiteralPath $previewList)) {
    $old = (Get-Item -LiteralPath $previewList).GetValue($previewId)
    if ($null -ne $old -and $old -ne $previewLabel) { throw (Get-Message 'A different preview handler owns the CLSID.') }
}
$action = (Get-Message 'Register {0} and stop current-session prevhost') -f $dll
if ($PSCmdlet.ShouldProcess('HKCU\Software\Classes', $action)) {
    Invoke-ShellRegistration $true
    if ($IncludePreviewList -and $PSCmdlet.ShouldProcess($previewList, (Get-Message 'Add optional per-user preview entry'))) {
        if (!(Test-Path -LiteralPath $previewList)) { New-Item -Path $previewList | Out-Null }
        New-ItemProperty -LiteralPath $previewList -Name $previewId -PropertyType String -Value $previewLabel -Force | Out-Null
    }
    Update-Shell
}
