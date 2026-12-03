# WebCamDroid for Windows

A Windows desktop app plus a virtual camera, so video apps (Teams, Zoom, Meet
in Chrome or Edge, OBS, the Camera app) can use the phone as a webcam. It speaks
the same [protocol](../PROTOCOL.md) as the Linux client, so the phone app is
unchanged. There are no third-party libraries: only Win32, Media Foundation and
DirectShow from the Windows SDK, plus the JPEG decoder in [../linux/jpeg.c](../linux/jpeg.c).

| Windows | Virtual camera | Seen by |
|---------|----------------|---------|
| 11      | Media Foundation virtual camera (`MFCreateVirtualCamera`), run by Windows' Frame Server | every app, including Media Foundation and DirectShow apps |
| 10      | DirectShow capture filter | DirectShow apps (Zoom, OBS, Chrome, Skype, …); 64- and 32-bit |

```
 phone ──USB/Wi-Fi──► WebCamDroid.exe ──shared memory (NV12)──► WebCamDroidCamera.dll ──► video apps
                      (decode JPEG)      Global\ (Win 11)          in Frame Server (Win 11)
                                         Local\  (Win 10)          in each app      (Win 10)
```

The camera exists while the app's camera is on (like the Linux device). With
no phone connected, apps see a dark "no signal" frame and keep the camera open.

## Building

Visual Studio 2022 or its Build Tools, with **Desktop development with C++**
and a **Windows 11 SDK**:

```powershell
winget install Microsoft.VisualStudio.2022.BuildTools --override "--quiet --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
windows\build.ps1             # writes windows\dist
windows\build.ps1 -Installer  # also dist\WebCamDroid-<version>-setup.exe (needs: winget install JRSoftware.InnoSetup)
```

The version comes from `versionName` in `android/app/build.gradle`, like every
other part of the project. The app icon is drawn at build time from the same
Material Symbols glyph as the Ubuntu icon ([app/icon.h](app/icon.h)).

## Installing

The camera must be registered for the whole machine (Frame Server runs as a
system service), so installing needs administrator rights. Run the installer
([installer/webcamdroid.iss](installer/webcamdroid.iss)), or from a build
without Inno Setup:

```powershell
windows\dist\install.ps1   # asks for admin; copies to Program Files, registers the camera
```

Both add a Start menu shortcut, an entry in **Settings › Apps** and a
firewall rule allowing the phone's discovery broadcast (UDP 8766, for this app
only). The firewall rule is optional: the installer asks, ticked by default
(`/MERGETASKS="!firewall"` skips it in a silent install), and `install.ps1`
skips it with `-NoFirewall`. Without it, Wi‑Fi needs the phone's IP entered in
the app. Uninstall from Settings › Apps (or `uninstall.ps1`).

USB needs `adb`: `winget install Google.PlatformTools`. The app finds it in
PATH, next to the app, in the Android SDK or where winget puts it.

## Developing

| File | What it is |
|------|------------|
| [app/main.cpp](app/main.cpp) | window, settings, tray icon |
| [app/client.cpp](app/client.cpp) | connection handling (port of `linux/webcamdroid.c`), JPEG → NV12 |
| [app/vcam.cpp](app/vcam.cpp) | creates the Windows 11 virtual camera |
| [camera/mfsource.cpp](camera/mfsource.cpp) | Media Foundation media source (Windows 11) |
| [camera/dshow.cpp](camera/dshow.cpp) | DirectShow capture filter (Windows 10) |
| [common/framebuf.h](common/framebuf.h) | shared memory layout between app and camera |
| [tools/camtest.cpp](tools/camtest.cpp) | opens the camera like a video app and reports fps |

Without installing anything, the whole pipeline can be checked through the
DirectShow filter:

```powershell
build\Release\WebCamDroid.exe --dev-local     # no virtual camera; feeds the Local\ section
build\Release\camtest.exe dshow 5 frame.bmp build\Release\WebCamDroidCamera.dll
```

After installing, on Windows 11: start the camera in the app, then
`camtest list` and `camtest mf 5 frame.bmp`.

## Signing releases

Release builds are to be signed through the [SignPath Foundation](https://signpath.org/)
program for open source projects ([policy](../CODE_SIGNING_POLICY.md)), which
hasn't approved the project yet. The release workflow signs in two rounds: the app and camera DLLs first, then the
installer built from them. One-time setup:

1. Apply at [about.signpath.io/product/open-source](https://about.signpath.io/product/open-source)
   with this repository. Turn on multi-factor authentication for GitHub and SignPath.
2. In SignPath: install the SignPath GitHub App on the repository, link the
   predefined GitHub.com trusted build system to the project, and add two artifact
   configurations with the slugs `windows-binaries` and `windows-installer`,
   using [signing/windows-binaries.xml](signing/windows-binaries.xml) and
   [signing/windows-installer.xml](signing/windows-installer.xml).
3. In the GitHub repository settings: variable `SIGNPATH_ORGANIZATION_ID` and
   secret `SIGNPATH_API_TOKEN` (a SignPath user with submitter rights). If the
   project or signing policy slugs differ from `web-cam-droid` and
   `release-signing`, set `SIGNPATH_PROJECT_SLUG` and `SIGNPATH_SIGNING_POLICY_SLUG`.

Until `SIGNPATH_ORGANIZATION_ID` is set, releases publish the installer unsigned.
Once it is, the workflow refuses to publish files that aren't validly signed by
SignPath Foundation. Each signing request waits for an approver in SignPath.
