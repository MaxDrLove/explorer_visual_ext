[CmdletBinding(SupportsShouldProcess)]
param()
. "$PSScriptRoot\shell.ps1"

# Checked first: list-handlers below runs dist\eve-cli.exe.
$folder = Get-InstallFolder
$server = Join-Path $folder 'explorer_visual_ext.dll'
$kWindowsNativeBlocklist = @(
    '.jpg','.jpeg','.png','.bmp','.dib','.gif','.tif','.tiff','.webp','.jxr','.wdp','.hdp',
    '.pdf','.xps','.oxps','.mht','.mhtml','.xml','.log',
    '.ttf','.otf','.ttc','.fon'
)
$data = & (Join-Path $dist 'eve-cli.exe') list-handlers --json
if ($LASTEXITCODE) { throw (Get-Message 'Cannot verify the active handlers and configuration.') }
$manifest = $data | ConvertFrom-Json
if ($manifest.blocked -isnot [array] -or (Compare-Object $kWindowsNativeBlocklist $manifest.blocked)) {
    throw (Get-Message 'Native blocklists disagree. Registration refused.')
}
$handlers = @($manifest.handlers.PSObject.Properties)
if ($handlers.Count -lt 8) { throw (Get-Message 'Unexpected handler list.') }
foreach ($handler in $handlers) {
    if ($handler.Name -notmatch '^[A-Za-z0-9]+Handler$' -or $handler.Value -isnot [array]) {
        throw (Get-Message 'Invalid handler descriptor.')
    }
    foreach ($ext in $handler.Value) {
        # Letters, digits, "_", "+" and "-" (.c++, .code-workspace); a separator would address a deeper registry key.
        if ($ext -notmatch '^\.[a-z0-9_+-]+$' -or $ext -in $kWindowsNativeBlocklist) {
            throw ((Get-Message 'Forbidden file extension: {0}') -f $ext)
        }
    }
}
foreach ($entry in $previewEntries) {
    $old = Get-PreviewEntry $entry
    if ($null -ne $old -and $old -ne $entry.Label) { throw (Get-Message 'A different preview handler owns the CLSID.') }
}
$action = (Get-Message 'Register {0} and stop the preview hosts that loaded it') -f $server
if ($PSCmdlet.ShouldProcess('HKCU\Software\Classes', $action)) {
    Copy-Build $folder
    # Labeled type icons for extensions Windows shows as a blank page; registration only uses the files that exist.
    $cli = Join-Path $folder 'eve-cli.exe'
    & $cli icons (Join-Path $folder 'icons') | Out-Null
    if ($LASTEXITCODE) { throw (Get-Message 'Cannot generate the file-type icons.') }
    $stopped = Invoke-ShellRegistration $true $server
    # Without its entry in the list Explorer shows the thumbnail instead of the preview.
    if ($PSCmdlet.ShouldProcess($previewList, (Get-Message 'Add per-user preview list entry'))) {
        foreach ($entry in $previewEntries) {
            # "folders": false in config.json keeps the folder preview out of the list (the DLL drops its keys).
            if ($entry.Id -eq $folderId -and $manifest.folders -eq $false) { Remove-PreviewEntry $entry }
            else { Add-PreviewEntry $entry }
        }
    }
    Update-Shell
    # The entries now point at this folder; the builds installed earlier can go.
    Remove-OldBuilds $folder
    # Explorer keeps the preview host window it made for each folder window and does not replace it when that host dies.
    if ($stopped) { Write-Warning (Get-Message 'Close and reopen the Explorer windows that were showing previews: their preview host was stopped.') }
}
