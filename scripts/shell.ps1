$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\messages.ps1"
if (![Environment]::Is64BitProcess) { throw (Get-Message 'Run from 64-bit PowerShell.') }
$dist = Join-Path (Split-Path $PSScriptRoot -Parent) 'dist'
# Each registration installs the build into its own folder here, so the next build never meets a DLL that Explorer still
# has loaded (the preview hosts are stopped, but Explorer itself keeps thumbnail handlers in memory).
$installRoot = Join-Path $env:LOCALAPPDATA 'ExplorerVisualExt\app'
$thumbnailId = '{b459dbb1-9434-4830-b508-0ba628a167a9}'
$previewId = '{df07c70c-fe85-4c71-95bc-26a3657a2b03}'
$previewLabel = 'Explorer Visual Preview'
$folderId = '{f51b31d6-1bd2-445c-a89a-d5689f271e29}'
$folderLabel = 'Explorer Visual Folder Preview'
$previewList = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\PreviewHandlers'
# The Preview pane only hosts handlers that are listed in the per-user PreviewHandlers key.
$previewEntries = @(
    @{ Id = $previewId; Label = $previewLabel },
    @{ Id = $folderId; Label = $folderLabel }
)

function Get-PreviewEntry($Entry) {
    if (Test-Path -LiteralPath $previewList) { return (Get-Item -LiteralPath $previewList).GetValue($Entry.Id) }
    return $null
}

function Add-PreviewEntry($Entry) {
    if (!(Test-Path -LiteralPath $previewList)) { New-Item -Path $previewList | Out-Null }
    New-ItemProperty -LiteralPath $previewList -Name $Entry.Id -PropertyType String -Value $Entry.Label -Force | Out-Null
}

# Removes an entry this product wrote, and the list itself when that leaves it empty (register.ps1 may have created it).
function Remove-PreviewEntry($Entry) {
    if ((Get-PreviewEntry $Entry) -ne $Entry.Label) { return }
    Remove-ItemProperty -LiteralPath $previewList -Name $Entry.Id
    $list = Get-Item -LiteralPath $previewList
    if (!$list.ValueCount -and !$list.SubKeyCount) { Remove-Item -LiteralPath $previewList }
}

function Test-LoadsDll($process) {
    try { return [bool]($process.Modules | Where-Object { $_.ModuleName -eq 'explorer_visual_ext.dll' }) }
    catch { return $true }   # an unreadable host is stopped too: a loaded old DLL would stay locked
}

# SHA-256 of a file as upper-case hex. Not Get-FileHash: under -WhatIf Windows PowerShell 5.1 only prints what it would do.
function Get-Sha256([string]$Path) {
    $algorithm = [Security.Cryptography.SHA256]::Create()
    $stream = [IO.File]::OpenRead($Path)
    try { return [BitConverter]::ToString($algorithm.ComputeHash($stream)).Replace('-', '') }
    finally { $stream.Dispose(); $algorithm.Dispose() }
}

# The folder this build installs into: <product version>-<first 8 hex digits of the DLL's SHA-256>.
function Get-InstallFolder {
    foreach ($name in 'explorer_visual_ext.dll', 'eve-cli.exe') {
        if (!(Test-Path -LiteralPath (Join-Path $dist $name))) {
            throw ((Get-Message 'dist\{0} is missing. Run scripts\build.ps1 first.') -f $name)
        }
    }
    $built = Join-Path $dist 'explorer_visual_ext.dll'
    $version = (Get-Item -LiteralPath $built).VersionInfo.ProductVersion
    if (!$version) { $version = '0' }
    $hash = (Get-Sha256 $built).Substring(0, 8).ToLowerInvariant()
    return Join-Path $installRoot "$version-$hash"
}

# Copies the binaries into $Folder. A file that is already there with the same content stays, so a DLL that is loaded is
# never overwritten.
function Copy-Build([string]$Folder) {
    $null = New-Item -ItemType Directory -Force -Path $Folder
    foreach ($name in 'explorer_visual_ext.dll', 'eve-cli.exe') {
        $from = Join-Path $dist $name
        $to = Join-Path $Folder $name
        if ((Test-Path -LiteralPath $to) -and (Get-Sha256 $to) -eq (Get-Sha256 $from)) { continue }
        Copy-Item -LiteralPath $from -Destination $to -Force
    }
}

# Removes every installed build except $Keep. A folder whose DLL Explorer still has loaded survives until a later
# registration finds it free.
function Remove-OldBuilds([string]$Keep) {
    if (!(Test-Path -LiteralPath $installRoot)) { return }
    Get-ChildItem -LiteralPath $installRoot -Directory |
        Where-Object { $_.FullName -ne $Keep } |
        ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force -ErrorAction SilentlyContinue }
    if (!$Keep -and !(Get-ChildItem -LiteralPath $installRoot -Force)) { Remove-Item -LiteralPath $installRoot -ErrorAction SilentlyContinue }
}

# The DLL the thumbnail class is registered with, when that file still exists.
function Get-RegisteredServer {
    $key = "HKCU:\Software\Classes\CLSID\$thumbnailId\InprocServer32"
    if (!(Test-Path -LiteralPath $key)) { return $null }
    $path = (Get-Item -LiteralPath $key).GetValue('')
    if ($path -and (Test-Path -LiteralPath $path -PathType Leaf)) { return $path }
    return $null
}

# Returns how many preview hosts were stopped.
function Invoke-ShellRegistration([bool]$Install, [string]$Server) {
    $session = (Get-Process -Id $PID).SessionId
    # Hosts of other preview handlers keep running, so their panes in open Explorer windows keep working.
    $hosts = @(Get-Process -Name prevhost -ErrorAction SilentlyContinue |
        Where-Object { $_.SessionId -eq $session -and (Test-LoadsDll $_) })
    $hosts | ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }
    $options = if ($Install) { '/s' } else { '/u /s' }
    $process = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" `
        -ArgumentList "$options `"$Server`"" -Wait -PassThru
    if ($process.ExitCode) { throw ((Get-Message 'regsvr32 failed ({0}): {1}') -f $process.ExitCode, $Server) }
    return $hosts.Count
}

function Update-Shell {
    $process = Start-Process -FilePath "$env:SystemRoot\System32\ie4uinit.exe" -ArgumentList '-show' -Wait -PassThru
    if ($process.ExitCode) { throw ((Get-Message 'ie4uinit failed ({0}).') -f $process.ExitCode) }
}
