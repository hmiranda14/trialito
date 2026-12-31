# Builds everything with the installed Visual Studio. Usage: ./build.ps1 [-Target name]
param([string]$Target = 'all', [string]$Config = 'Release')
$ErrorActionPreference = 'Stop'
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$cm = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake"
$env:Path = "$cm\CMake\bin;$cm\Ninja;$env:Path"
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$out = "$PSScriptRoot\build"
if (-not (Test-Path "$out\build.ninja")) { cmake -S $PSScriptRoot -B $out -G Ninja "-DCMAKE_BUILD_TYPE=$Config" | Out-Null }
cmake --build $out --target $Target
exit $LASTEXITCODE

