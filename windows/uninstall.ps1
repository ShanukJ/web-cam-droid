<#
.SYNOPSIS
    Removes everything install.ps1 set up. Asks for administrator rights.
#>
$ErrorActionPreference = 'Continue'

$principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    $p = Start-Process powershell.exe -Verb RunAs -Wait -PassThru `
        -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`""
    exit $p.ExitCode
}

$dir = Join-Path $env:ProgramFiles 'WebCamDroid'
Get-Process WebCamDroid -ErrorAction SilentlyContinue | Stop-Process -Force

foreach ($r in @(
        @("$env:SystemRoot\System32\regsvr32.exe", "$dir\WebCamDroidCamera.dll"),
        @("$env:SystemRoot\SysWOW64\regsvr32.exe", "$dir\x86\WebCamDroidCamera.dll"))) {
    if ((Test-Path $r[0]) -and (Test-Path $r[1])) {
        Start-Process $r[0] -ArgumentList "/u /s `"$($r[1])`"" -Wait
    }
}

Get-NetFirewallRule -DisplayName 'WebCamDroid (phone discovery)' -ErrorAction SilentlyContinue | Remove-NetFirewallRule
Remove-Item (Join-Path $env:ProgramData 'Microsoft\Windows\Start Menu\Programs\WebCamDroid.lnk') -Force -ErrorAction SilentlyContinue
Remove-Item 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\WebCamDroid' -Recurse -Force -ErrorAction SilentlyContinue
# The login item and settings of the user running this.
Remove-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' WebCamDroid -ErrorAction SilentlyContinue
Remove-Item 'HKCU:\Software\WebCamDroid' -Recurse -Force -ErrorAction SilentlyContinue

# Files in use (the DLL inside Frame Server or a video app) go at the next restart.
Add-Type -Namespace Wcd -Name Native -MemberDefinition @'
[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern bool MoveFileEx(string from, string to, int flags);
'@
Get-ChildItem $dir -Recurse -File -ErrorAction SilentlyContinue | ForEach-Object {
    $file = $_.FullName
    try { Remove-Item $file -Force -ErrorAction Stop }
    catch { [Wcd.Native]::MoveFileEx($file, $null, 4) | Out-Null }   # MOVEFILE_DELAY_UNTIL_REBOOT
}
Remove-Item $dir -Recurse -Force -ErrorAction SilentlyContinue
Write-Host 'WebCamDroid is removed.'
