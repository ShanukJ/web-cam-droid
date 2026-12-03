# Contributing to WebCamDroid

Thanks for helping! Bug reports, fixes, new desktop platforms and documentation
improvements are all welcome. By taking part you agree to follow the
[Code of Conduct](CODE_OF_CONDUCT.md).

## Ground rules

- **No third-party dependencies.** The Android app uses only Android framework
  APIs, the Linux client only libc, the Ubuntu desktop app only what Ubuntu ships
  (Python, GTK 4, libadwaita), the Windows client only the Windows SDK, and the
  macOS client only Apple's frameworks.
  (Build tools such as Inno Setup for the Windows installer or XcodeGen for the
  macOS project are fine.) Please
  talk to us in an issue before adding a library.
- **One phone app for every desktop.** Desktop clients (Linux, Windows and
  macOS) all speak the protocol in [PROTOCOL.md](PROTOCOL.md). Changes
  to the protocol must stay backward compatible, so an older phone app keeps
  working with a newer desktop and vice versa, and must update PROTOCOL.md.
- **Test on real hardware.** Camera and video behavior varies between phones.
  Say which phone and desktop you tested on in your pull request.

## Project layout

| Folder | What it is | Language |
|--------|------------|----------|
| [android/](android/) | Phone app: camera, JPEG encoder, TCP server, background service | Java |
| [linux/](linux/) | `webcamdroid` client and JPEG decoder, `webcamdroid-gui` desktop app, packaging | C, Python |
| [windows/](windows/) | Windows desktop app, virtual camera DLL, installer ([windows/README.md](windows/README.md)) | C++ |
| [macos/](macos/) | macOS app and Camera Extension ([macos/README.md](macos/README.md)) | Swift |
| [PROTOCOL.md](PROTOCOL.md) | Wire protocol between the phone and every desktop client | — |

## Building and running

**Android** (JDK 17 and the Android SDK; `adb` for installing):

```sh
cd android
./gradlew assembleDebug
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

A debug build can't update a release build from GitHub (different signing
keys). Uninstall the release app first, or build a release with your own key
(see [RELEASING.md](RELEASING.md#android-signing)).

**Linux** (gcc and make; GTK 4 and libadwaita Python bindings for the desktop app):

```sh
cd linux
make                      # builds the webcamdroid client
./setup.sh                # once: creates the virtual camera (needs sudo)
./webcamdroid --usb       # stream from the phone into /dev/video10
./webcamdroid-gui         # or run the desktop app from the source tree
./webcamdroid --snapshot /tmp/frame.ppm   # quick connection test, no virtual camera needed
```

`linux/packaging/build-deb.sh` builds the `.deb` package.

**Windows** (Visual Studio 2022 or its Build Tools with the C++ workload and a
Windows 11 SDK; Inno Setup 6 for the installer):

```powershell
windows\build.ps1 -Installer                     # app, camera DLLs and dist\WebCamDroid-<version>-setup.exe
windows\build\Release\WebCamDroid.exe --dev-local   # try it without installing (DirectShow path only)
windows\build\Release\camtest.exe dshow 5 frame.bmp windows\build\Release\WebCamDroidCamera.dll
```

See [windows/README.md](windows/README.md) for how the pieces fit together.

**macOS** (Xcode; installing the camera extension needs an Apple Developer
Program team signed in to Xcode):

```sh
cd macos
./test.sh                  # unit tests, including a fake phone over localhost
./build-app.sh --install   # builds, signs, copies to /Applications and opens it
WCD_DEVICE_TEST=1 ./test.sh --filter DeviceTests   # against a real phone on USB
```

See [macos/README.md](macos/README.md) for how the pieces fit together.

## Checking your change

Pull requests run [CI](.github/workflows/ci.yml), which builds the Linux client
with warnings as errors, checks the desktop app and shell scripts, builds the
`.deb`, builds the Android app, builds the Windows app and installer and checks
that the camera DLL delivers frames, and runs the macOS tests and an unsigned
build of the macOS app. Before opening a pull request, please also:

- run the parts you changed against a real phone (USB and, if relevant, Wi‑Fi);
- for video changes, confirm a real app sees the camera (for example Chrome
  with Google Meet, or `gst-launch-1.0 v4l2src device=/dev/video10 ! autovideosink`);
- for protocol changes, test an old phone app against your desktop and the reverse.

## Pull requests

1. Fork the repository and create a branch from `main`.
2. Keep each pull request to one change, with commits that explain *why*.
3. Fill in the pull request template, including what you tested on.
4. CI must pass and a maintainer reviews before merging.

## Reporting bugs and ideas

Use the issue forms. For bugs, include your phone model and Android version,
your Linux distribution, USB or Wi‑Fi, and the output of `webcamdroid` run in a
terminal. Please report security problems privately; see [SECURITY.md](SECURITY.md).
