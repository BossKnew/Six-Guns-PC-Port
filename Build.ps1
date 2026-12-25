[CmdletBinding()]
param(
    [string]$PythonExe,
    [string]$XeSS = (Join-Path $PSScriptRoot 'sdk\XeSS-SDK-3.0.2')
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'tools\toolchain.ps1')
$PythonExe = Resolve-SixGunsPython $PythonExe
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
$bin = Initialize-SixGunsToolchain
$cmake = Join-Path $bin 'cmake.exe'
& $cmake -S $root -B $build -G Ninja '-DCMAKE_BUILD_TYPE=Release' "-DSG_AOT_PYTHON:FILEPATH=$PythonExe" "-DSG_XESS_SDK:PATH=$XeSS"
if ($LASTEXITCODE) { throw 'CMake configuration failed' }
& $cmake --build $build --parallel 6
if ($LASTEXITCODE) { throw 'Build failed' }
foreach ($file in 'SixGuns-PC.exe','libxess.dll','libxess_fg.dll','libxell.dll','XeSS-LICENSE.txt','XeSS-third-party-programs.txt') {
    Copy-Item -LiteralPath (Join-Path $build $file) -Destination $root
}
Copy-Item -LiteralPath (Join-Path $build 'deps\zlib-1.4\LICENSE') -Destination (Join-Path $root 'zlib-LICENSE.txt')
Write-Host "Built $root\SixGuns-PC.exe"
