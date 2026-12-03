<#
.SYNOPSIS
    Builds WebCamDroid for Windows: the app, the 64-bit camera DLL and the
    32-bit camera DLL (for 32-bit DirectShow apps on Windows 10).

.DESCRIPTION
    Needs Visual Studio 2022 or its Build Tools with the "Desktop development
    with C++" workload and a Windows 11 SDK. Output goes to windows\dist.

    -Installer also builds dist\WebCamDroid-<version>-setup.exe with Inno Setup 6
    (winget install JRSoftware.InnoSetup).

    -PackageOnly builds just the installer from what is already in dist. The
    release workflow uses it after signing the app and DLLs there.
#>
param(
    [ValidateSet('Release', 'Debug')] [string] $Config = 'Release',
    [switch] $Installer,
    [switch] $PackageOnly
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$dist = "$here\dist"

function Find-CMake {
    $cmd = Get-Command cmake -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        $c = Join-Path "$vs" 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
        if ($vs -and (Test-Path $c)) { return $c }
    }
    throw 'CMake not found. Install Visual Studio 2022 (or Build Tools) with the C++ workload.'
}

function Find-Iscc {
    $candidates = @(
        (Get-Command iscc -ErrorAction SilentlyContinue).Source,
        "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
        "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe")
    $found = $candidates | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
    if (-not $found) { throw 'Inno Setup 6 not found. Install it with: winget install JRSoftware.InnoSetup' }
    return $found
}

function Invoke-CMake([string] $cmake, [string[]] $cmakeArgs) {
    & $cmake @cmakeArgs
    if ($LASTEXITCODE) { throw "cmake $($cmakeArgs -join ' ') failed" }
}

if (-not $PackageOnly) {
    $cmake = Find-CMake
    Invoke-CMake $cmake @('-S', $here, '-B', "$here\build", '-G', 'Visual Studio 17 2022', '-A', 'x64')
    Invoke-CMake $cmake @('--build', "$here\build", '--config', $Config, '--', '/nologo', '/v:minimal')
    Invoke-CMake $cmake @('-S', $here, '-B', "$here\build32", '-G', 'Visual Studio 17 2022', '-A', 'Win32', '-DWCD_CAMERA_ONLY=ON')
    Invoke-CMake $cmake @('--build', "$here\build32", '--config', $Config, '--', '/nologo', '/v:minimal')

    New-Item -ItemType Directory -Force "$dist\x86" | Out-Null
    Copy-Item "$here\build\$Config\WebCamDroid.exe", "$here\build\$Config\WebCamDroidCamera.dll" $dist -Force
    Copy-Item "$here\build32\$Config\WebCamDroidCamera.dll" "$dist\x86" -Force
    Copy-Item "$here\install.ps1", "$here\uninstall.ps1" $dist -Force
    Write-Host "Built into $dist"
}

if ($Installer -or $PackageOnly) {
    $iscc = Find-Iscc
    Get-ChildItem $dist -Filter 'WebCamDroid-*-setup.exe' -ErrorAction SilentlyContinue | Remove-Item -Force
    & $iscc /Q "$here\installer\webcamdroid.iss"
    if ($LASTEXITCODE) { throw 'Building the installer failed' }
    Write-Host "Installer: $((Get-ChildItem $dist -Filter 'WebCamDroid-*-setup.exe').FullName)"
}
