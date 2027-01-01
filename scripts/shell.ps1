$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\messages.ps1"
if (![Environment]::Is64BitProcess) { throw (Get-Message 'Run from 64-bit PowerShell.') }
$dist = Join-Path (Split-Path $PSScriptRoot -Parent) 'dist'
$dll = (Resolve-Path -LiteralPath (Join-Path $dist 'explorer_visual_ext.dll')).Path
$previewId = '{df07c70c-fe85-4c71-95bc-26a3657a2b03}'
$previewLabel = 'Explorer Visual Preview'
$previewList = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\PreviewHandlers'

function Test-LoadsDll($process) {
    try { return [bool]($process.Modules | Where-Object { $_.ModuleName -eq 'explorer_visual_ext.dll' }) }
    catch { return $true }   # an unreadable host is stopped too: a loaded old DLL would stay locked
}

# Returns how many preview hosts were stopped.
function Invoke-ShellRegistration([bool]$Install) {
    $session = (Get-Process -Id $PID).SessionId
    # Hosts of other preview handlers keep running, so their panes in open Explorer windows keep working.
    $hosts = @(Get-Process -Name prevhost -ErrorAction SilentlyContinue |
        Where-Object { $_.SessionId -eq $session -and (Test-LoadsDll $_) })
    $hosts | ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }
    $options = if ($Install) { '/s' } else { '/u /s' }
    $process = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" `
        -ArgumentList "$options `"$dll`"" -Wait -PassThru
    if ($process.ExitCode) { throw ((Get-Message 'regsvr32 failed ({0}): {1}') -f $process.ExitCode, $dll) }
    return $hosts.Count
}

function Update-Shell {
    $process = Start-Process -FilePath "$env:SystemRoot\System32\ie4uinit.exe" -ArgumentList '-show' -Wait -PassThru
    if ($process.ExitCode) { throw ((Get-Message 'ie4uinit failed ({0}).') -f $process.ExitCode) }
}
