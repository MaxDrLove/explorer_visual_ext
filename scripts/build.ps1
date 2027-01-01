[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\messages.ps1"
$root = Split-Path $PSScriptRoot -Parent
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (!(Test-Path -LiteralPath $vswhere)) { throw (Get-Message 'Install Visual Studio Build Tools with Desktop development with C++.') }
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw (Get-Message 'The MSVC x64 toolchain was not found.') }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$oldPath = $env:Path
$oldEncoding = [Console]::OutputEncoding
Push-Location $root
try {
    # Keep the localized /showIncludes prefix identical in CMake and Ninja: `chcp` switches the console's input and output
    # code pages together, which [Console]::OutputEncoding alone does not. Without it CMake records a garbled prefix on
    # non-English Windows, Ninja tracks no header dependencies and an edited header does not rebuild what includes it.
    [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
    if (!(Get-Command ninja -ErrorAction SilentlyContinue)) {
        $env:Path += ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
    }
    $command = 'call "{0}" >nul && chcp 65001 >nul && cmake --preset x64-release && cmake --build --preset x64-release && ctest --preset x64-release && cmake --install build\x64-release --prefix dist' -f $vcvars
    & $env:ComSpec /d /c $command
    if ($LASTEXITCODE) { throw ((Get-Message 'Build, test or install failed ({0}).') -f $LASTEXITCODE) }
    & (Join-Path $root 'dist\eve-cli.exe') icons (Join-Path $root 'dist\icons') | Out-Null
    if ($LASTEXITCODE) { throw ((Get-Message 'Build, test or install failed ({0}).') -f $LASTEXITCODE) }
} finally {
    [Console]::OutputEncoding = $oldEncoding
    Pop-Location
    $env:Path = $oldPath
}
