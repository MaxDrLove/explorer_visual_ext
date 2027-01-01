[CmdletBinding(SupportsShouldProcess, ConfirmImpact='High')]
param()
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\messages.ps1"
$directory = Join-Path $env:LOCALAPPDATA 'Microsoft\Windows\Explorer'
$files = @(Get-ChildItem -LiteralPath $directory -File -Filter 'thumbcache_*.db' -Force |
    Where-Object { $_.Name -match '^thumbcache_[a-z0-9_]+\.db$' -and !($_.Attributes -band [IO.FileAttributes]::ReparsePoint) })
if (!$files.Count) { Write-Output (Get-Message 'No thumbnail databases found.'); return }
$action = (Get-Message 'Restart Explorer and clear {0} thumbnail databases') -f $files.Count
if (!$PSCmdlet.ShouldProcess($directory, $action)) { return }
$session = (Get-Process -Id $PID).SessionId
$shells = @(Get-Process -Name explorer -ErrorAction SilentlyContinue | Where-Object SessionId -eq $session)
try {
    foreach ($shell in $shells) {
        Stop-Process -Id $shell.Id -Force -Confirm:$false
        if (!$shell.WaitForExit(5000)) { throw ((Get-Message 'Explorer PID {0} is still running.') -f $shell.Id) }
    }
    foreach ($file in $files) { Remove-Item -LiteralPath $file.FullName -Force -Confirm:$false }
} finally {
    if ($shells.Count -and !(Get-Process -Name explorer -ErrorAction SilentlyContinue | Where-Object SessionId -eq $session)) {
        Start-Process -FilePath "$env:SystemRoot\explorer.exe"
    }
}
