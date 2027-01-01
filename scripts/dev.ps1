# Developer helper: configure, build and test one preset inside the MSVC x64 environment.
#   .\scripts\dev.ps1                                       x64-debug, then ctest -R visual_core_tests
#   .\scripts\dev.ps1 -Preset x64-release -Tests .           every ctest suite
#   .\scripts\dev.ps1 -BuildOnly                             build everything, run nothing
#   .\scripts\dev.ps1 -Filter tar                            build visual_core_tests only and run the tests whose name contains "tar"
#   .\scripts\dev.ps1 -Target eve-cli -BuildOnly             build one target
[CmdletBinding()]
param(
    [string]$Preset = 'x64-debug',
    [string]$Tests = 'visual_core_tests',
    [string]$Target = '',
    [string]$Filter = '',
    [switch]$BuildOnly,
    [string[]]$CMakeArgs = @()
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (!(Test-Path -LiteralPath $vswhere)) { throw 'Install Visual Studio Build Tools with Desktop development with C++.' }
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'The MSVC x64 toolchain was not found.' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
if (!(Get-Command ninja -ErrorAction SilentlyContinue)) {
    $env:Path += ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
}
$oldEncoding = [Console]::OutputEncoding
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
Push-Location $root
try {
    if ($Filter -and !$Target) { $Target = 'visual_core_tests' }
    $build = "cmake --build --preset $Preset"
    if ($Target) { $build += " --target $Target" }
    $steps = "cmake --preset $Preset $($CMakeArgs -join ' ') && $build"
    if ($Filter) {
        $steps += " && `"$root\build\$Preset\visual_core_tests.exe`" $Filter"
    } elseif (!$BuildOnly) {
        $steps += " && ctest --preset $Preset -R `"$Tests`""
    }
    & $env:ComSpec /d /c "call `"$vcvars`" >nul && chcp 65001 >nul && $steps"
    if ($LASTEXITCODE) { throw "Failed ($LASTEXITCODE)." }
} finally {
    [Console]::OutputEncoding = $oldEncoding
    Pop-Location
}
