[CmdletBinding()]
param(
    [string]$PythonExe,
    [string]$XeSS = (Join-Path $PSScriptRoot 'sdk\XeSS-SDK-3.0.2')
)

$ErrorActionPreference = 'Stop'
if (-not $PythonExe) { $PythonExe = 'python.exe' }
$PythonExe = (Get-Command -Name $PythonExe -CommandType Application -ErrorAction Stop).Source
$root = $PSScriptRoot
if (-not (Test-Path -LiteralPath (Join-Path $XeSS 'inc\xess\xess_d3d12.h'))) {
    throw 'Extract XeSS SDK 3.0.2 under sdk or use -XeSS to specify its directory.'
}
$build = Join-Path $root 'build\Release'
$packages = Join-Path $root 'build\packages'
New-Item -ItemType Directory -Force -Path $packages | Out-Null
$archive = Join-Path $packages 'zlib-1.4.tar.gz'
if (-not (Test-Path -LiteralPath $archive)) {
    Invoke-WebRequest -Uri 'https://zlib.net/zlib-1.4.tar.gz' -OutFile $archive
}

$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No Visual Studio C++ x64 toolchain' }
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64 -no_logo' | Out-Host
$env:VSLANG = '1033'
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
& $cmake -S $root -B $build -G Ninja '-DCMAKE_BUILD_TYPE=Release' "-DSG_AOT_PYTHON:FILEPATH=$PythonExe" "-DSG_XESS_SDK:PATH=$XeSS"
if ($LASTEXITCODE) { throw 'CMake configuration failed' }
& $cmake --build $build --parallel 6
if ($LASTEXITCODE) { throw 'Build failed' }
foreach ($file in 'SixGuns-PC.exe','libxess.dll','libxess_fg.dll','libxell.dll','XeSS-LICENSE.txt','XeSS-third-party-programs.txt') {
    Copy-Item -LiteralPath (Join-Path $build $file) -Destination $root
}
Copy-Item -LiteralPath (Join-Path $build 'deps\zlib-1.4\LICENSE') -Destination (Join-Path $root 'zlib-LICENSE.txt')
Write-Host "Built $root\SixGuns-PC.exe"
