function Resolve-SixGunsPython {
    param([string]$PythonExe)
    if (-not $PythonExe) { $PythonExe = 'python.exe' }
    return (Get-Command -Name $PythonExe -CommandType Application -ErrorAction Stop).Source
}

function Initialize-SixGunsToolchain {
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'No Visual Studio C++ x64 toolchain' }
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64 -no_logo' | Out-Host
    $env:VSLANG = '1033'
    return Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
}
