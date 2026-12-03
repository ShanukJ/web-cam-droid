; WebCamDroid installer (Inno Setup 6). Build it with: windows\build.ps1 -Installer
; Installs for all users: the app, the virtual camera (registered machine-wide,
; because Windows 11's Frame Server service loads it) and a Start menu shortcut.
; It asks before adding a firewall rule for Wi-Fi discovery (on by default; skip it
; in a silent install with /MERGETASKS="!firewall"). Uninstalling removes all of it.

#define AppExe     AddBackslash(SourcePath) + "..\dist\WebCamDroid.exe"
#define AppVersion GetStringFileInfo(AppExe, "ProductVersion")
#if AppVersion == ""
  #error Build the app first (windows\build.ps1): dist\WebCamDroid.exe is missing
#endif
#define FirewallRule "WebCamDroid (phone discovery)"

[Setup]
AppId={{32B35EB2-B326-4BF9-82BD-37C9100445E8}
AppName=WebCamDroid
AppVersion={#AppVersion}
AppVerName=WebCamDroid {#AppVersion}
AppPublisher=WebCamDroid
AppPublisherURL=https://github.com/ShanukJ/web-cam-droid
AppSupportURL=https://github.com/ShanukJ/web-cam-droid/issues
VersionInfoVersion={#AppVersion}
DefaultDirName={autopf}\WebCamDroid
DisableProgramGroupPage=yes
DisableDirPage=auto
PrivilegesRequired=admin
UsedUserAreasWarning=no
; x64 Windows 10 or 11. Not Windows on ARM: its Frame Server can't load an x64 DLL.
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0
LicenseFile=..\..\LICENSE
SetupIconFile=..\build\app.ico
UninstallDisplayIcon={app}\WebCamDroid.exe
UninstallDisplayName=WebCamDroid
OutputDir=..\dist
OutputBaseFilename=WebCamDroid-{#AppVersion}-setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
; Close a running WebCamDroid before replacing it (it quits when asked). Video apps
; and Frame Server may hold the camera DLL; that is replaced at the next restart.
CloseApplications=yes
CloseApplicationsFilter=WebCamDroid.exe
RestartApplications=no

[Tasks]
Name: desktopicon; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
; Changes the system's firewall, so the user decides. Without it, Wi-Fi works only with
; the phone's IP typed into the app; USB is unaffected.
Name: firewall; Description: "Allow WebCamDroid through Windows Firewall to find your phone on Wi-Fi (incoming UDP port 8766, for this app only)"; GroupDescription: "Wi-Fi:"

[Files]
Source: "..\dist\WebCamDroid.exe"; DestDir: "{app}"; Flags: ignoreversion
; 64-bit camera: Frame Server (Windows 11) and 64-bit apps (Windows 10).
Source: "..\dist\WebCamDroidCamera.dll"; DestDir: "{app}"; Flags: ignoreversion regserver restartreplace uninsrestartdelete 64bit
; 32-bit camera: 32-bit DirectShow apps on Windows 10.
Source: "..\dist\x86\WebCamDroidCamera.dll"; DestDir: "{app}\x86"; Flags: ignoreversion regserver restartreplace uninsrestartdelete 32bit

[Icons]
Name: "{autoprograms}\WebCamDroid"; Filename: "{app}\WebCamDroid.exe"; Comment: "Use your Android phone as a webcam"
Name: "{autodesktop}\WebCamDroid"; Filename: "{app}\WebCamDroid.exe"; Tasks: desktopicon

[Registry]
; Created by the app, not by us; listed so uninstalling removes them (for the installing user).
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: none; ValueName: "WebCamDroid"; Flags: dontcreatekey uninsdeletevalue
Root: HKCU; Subkey: "Software\WebCamDroid"; Flags: dontcreatekey uninsdeletekey

[Run]
; The phone announces itself by UDP broadcast on port 8766; allow it for this app only,
; if the user chose to. The old rule is always removed first, so unticking the task
; when reinstalling or updating takes the rule away.
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""{#FirewallRule}"""; Flags: runhidden waituntilterminated
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""{#FirewallRule}"" dir=in action=allow program=""{app}\WebCamDroid.exe"" protocol=UDP localport=8766 profile=any"; Flags: runhidden waituntilterminated; StatusMsg: "Allowing phone discovery through the firewall..."; Tasks: firewall
Filename: "{app}\WebCamDroid.exe"; Description: "{cm:LaunchProgram,WebCamDroid}"; Flags: nowait postinstall skipifsilent runasoriginaluser

[UninstallRun]
Filename: "{sys}\taskkill.exe"; Parameters: "/f /im WebCamDroid.exe"; Flags: runhidden waituntilterminated; RunOnceId: "StopApp"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""{#FirewallRule}"""; Flags: runhidden waituntilterminated; RunOnceId: "RemoveFirewallRule"
