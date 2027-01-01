# Maintainer helper: packs the runtime files into build\release\explorer_visual_ext-v<version>-win-x64.zip and writes its .sha256.
#   .\scripts\build.ps1
#   .\scripts\package.ps1
# The zip mirrors the repository layout (dist, scripts, docs), so the README commands work from the extracted folder.
[CmdletBinding()]
param([switch]$AllowDirty)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$root = Split-Path $PSScriptRoot -Parent
$dist = Join-Path $root 'dist'
$cmake = Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw
if ($cmake -notmatch 'project\(explorer_visual_ext VERSION (\d+\.\d+\.\d+)') { throw 'Cannot read the version from CMakeLists.txt.' }
$version = $Matches[1]
foreach ($binary in 'explorer_visual_ext.dll', 'eve-cli.exe') {
    $path = Join-Path $dist $binary
    if (!(Test-Path -LiteralPath $path)) { throw "dist\$binary is missing. Run scripts\build.ps1 first." }
    $built = (Get-Item -LiteralPath $path).VersionInfo.ProductVersion
    if ($built -ne $version) { throw "dist\$binary is version $built but CMakeLists.txt says $version. Run scripts\build.ps1 first." }
}
if (!$AllowDirty -and (git -C $root status --porcelain)) { throw 'The working tree has uncommitted changes. Commit them, or pass -AllowDirty.' }

$name = "explorer_visual_ext-v$version-win-x64"
$out = Join-Path $root 'build\release'
$stage = Join-Path $out $name
if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out -Recurse -Force }
$null = New-Item -ItemType Directory -Path (Join-Path $stage 'dist'), (Join-Path $stage 'scripts')
Copy-Item -LiteralPath (Join-Path $root 'LICENSE'), (Join-Path $root 'README.md') -Destination $stage
Copy-Item -LiteralPath (Join-Path $root 'docs') -Destination $stage -Recurse
Copy-Item -LiteralPath (Join-Path $dist 'explorer_visual_ext.dll'), (Join-Path $dist 'eve-cli.exe'), (Join-Path $dist 'licenses') `
    -Destination (Join-Path $stage 'dist') -Recurse
foreach ($script in 'register.ps1', 'unregister.ps1', 'clear-thumbcache.ps1', 'shell.ps1', 'messages.ps1', 'fr.psd1') {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $script) -Destination (Join-Path $stage 'scripts')
}

# Most users run Windows PowerShell 5.1. -WhatIf checks the layout and the handler manifest without touching the registry.
$powershell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
& $powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $stage 'scripts\register.ps1') -WhatIf | Out-Null
if ($LASTEXITCODE) { throw 'The packaged register.ps1 fails from the extracted layout.' }

$zip = Join-Path $out "$name.zip"
[IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, [IO.Compression.CompressionLevel]::Optimal, $true)
$hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
[IO.File]::WriteAllText("$zip.sha256", "$hash  $name.zip`n")
Write-Output ('{0} ({1:N1} MiB)' -f $zip, ((Get-Item -LiteralPath $zip).Length / 1MB))
Write-Output "SHA-256 $hash"
