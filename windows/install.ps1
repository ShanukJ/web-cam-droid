<#
.SYNOPSIS
    Installs WebCamDroid for all users: copies it to Program Files, registers
    the virtual camera, allows phone discovery through the firewall (unless
    -NoFirewall is given) and adds a Start menu shortcut. Asks for
    administrator rights.

.DESCRIPTION
    Run it from the folder build.ps1 creates (windows\dist), or from the
    windows folder after building. Remove everything again with uninstall.ps1.
#>
param(
    [string] $Source = $PSScriptRoot,
    # Don't add the firewall rule for Wi-Fi discovery (then enter the phone's IP in the app).
    [switch] $NoFirewall
)
$ErrorActionPreference = 'Stop'

$principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    $argList = "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Source `"$Source`""
    if ($NoFirewall) { $argList += ' -NoFirewall' }
    $p = Start-Process powershell.exe -Verb RunAs -ArgumentList $argList -Wait -PassThru
    exit $p.ExitCode
}

# Files: next to this script (dist folder), or in the CMake build folders.
function Find-File([string[]] $candidates) {
    foreach ($c in $candidates) { if (Test-Path $c) { return (Resolve-Path $c).Path } }
    throw "Not found: $($candidates[0]). Build first with build.ps1."
}
$exe   = Find-File @("$Source\WebCamDroid.exe", "$Source\build\Release\WebCamDroid.exe")
$dll64 = Find-File @("$Source\WebCamDroidCamera.dll", "$Source\build\Release\WebCamDroidCamera.dll")
$dll32 = @("$Source\x86\WebCamDroidCamera.dll", "$Source\build32\Release\WebCamDroidCamera.dll") |
    Where-Object { Test-Path $_ } | Select-Object -First 1
$uninstaller = Find-File @("$Source\uninstall.ps1", "$PSScriptRoot\uninstall.ps1")

$dir = Join-Path $env:ProgramFiles 'WebCamDroid'
$version = (Get-Item $exe).VersionInfo.ProductVersion
Write-Host "Installing WebCamDroid $version to $dir"

# The app holds the camera; Frame Server and video apps may hold the DLL.
Get-Process WebCamDroid -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 300

# A DLL that is loaded can't be overwritten, but it can be renamed out of the way.
function Copy-Replacing([string] $from, [string] $to) {
    New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
    if (Test-Path $to) {
        try { Remove-Item $to -Force }
        catch {
            $old = "$to.old-$([DateTime]::Now.Ticks)"
            Move-Item $to $old -Force
            Write-Host "  $([IO.Path]::GetFileName($to)) is in use; the old copy is removed after a restart."
        }
    }
    Copy-Item $from $to -Force
}
Get-ChildItem $dir -Recurse -Filter '*.old-*' -ErrorAction SilentlyContinue | ForEach-Object {
    Remove-Item $_.FullName -Force -ErrorAction SilentlyContinue
}

Copy-Replacing $exe "$dir\WebCamDroid.exe"
Copy-Replacing $dll64 "$dir\WebCamDroidCamera.dll"
if ($dll32) { Copy-Replacing $dll32 "$dir\x86\WebCamDroidCamera.dll" }
Copy-Item $uninstaller "$dir\uninstall.ps1" -Force

# Register the camera. 64-bit for Frame Server (Windows 11) and 64-bit apps; 32-bit for
# 32-bit DirectShow apps on Windows 10.
function Register([string] $regsvr32, [string] $dll) {
    $p = Start-Process $regsvr32 -ArgumentList "/s `"$dll`"" -Wait -PassThru
    if ($p.ExitCode) { throw "Registering $dll failed (regsvr32 exit code $($p.ExitCode))." }
}
Register "$env:SystemRoot\System32\regsvr32.exe" "$dir\WebCamDroidCamera.dll"
if ($dll32 -and (Test-Path "$env:SystemRoot\SysWOW64\regsvr32.exe")) {
    Register "$env:SystemRoot\SysWOW64\regsvr32.exe" "$dir\x86\WebCamDroidCamera.dll"
}

# Wi-Fi discovery: the phone broadcasts on UDP 8766.
$rule = 'WebCamDroid (phone discovery)'
Get-NetFirewallRule -DisplayName $rule -ErrorAction SilentlyContinue | Remove-NetFirewallRule
if (-not $NoFirewall) {
    New-NetFirewallRule -DisplayName $rule -Description 'Lets WebCamDroid find your phone on the local network.' `
        -Direction Inbound -Action Allow -Program "$dir\WebCamDroid.exe" -Protocol UDP -LocalPort 8766 `
        -Profile Any | Out-Null
}

# Start menu shortcut, for all users.
$lnk = Join-Path $env:ProgramData 'Microsoft\Windows\Start Menu\Programs\WebCamDroid.lnk'
$shell = New-Object -ComObject WScript.Shell
$s = $shell.CreateShortcut($lnk)
$s.TargetPath = "$dir\WebCamDroid.exe"
$s.WorkingDirectory = $dir
$s.Description = 'Use your Android phone as a webcam'
$s.Save()

# Settings > Apps lists it, with Uninstall.
$key = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\WebCamDroid'
New-Item $key -Force | Out-Null
$uninstall = "powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$dir\uninstall.ps1`""
@{
    DisplayName = 'WebCamDroid'; DisplayVersion = $version; Publisher = 'WebCamDroid'
    DisplayIcon = "$dir\WebCamDroid.exe"; InstallLocation = $dir
    UninstallString = $uninstall; URLInfoAbout = 'https://github.com/ShanukJ/web-cam-droid'
}.GetEnumerator() | ForEach-Object { Set-ItemProperty $key $_.Key $_.Value }
Set-ItemProperty $key NoModify 1 -Type DWord
Set-ItemProperty $key NoRepair 1 -Type DWord

Write-Host 'WebCamDroid is installed. Open it from the Start menu.'
