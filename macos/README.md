# WebCamDroid for macOS

A native macOS client (Swift, SwiftUI, macOS 13+) for the WebCamDroid phone app.
It speaks the same [protocol](../PROTOCOL.md) as the Linux client, so the phone
app needs no changes.

The app connects to the phone, shows a live preview, and feeds a **Camera
Extension** named **WebCamDroid** that FaceTime, Zoom, Meet, Teams, OBS and
browsers can pick like any webcam.

## Features

- **USB** through `adb` (`brew install android-platform-tools`). The app also opens
  WebCamDroid on the phone when it isn't running, as on Linux.
- **Wi‑Fi** by automatic discovery (the phone's UDP beacon on port 8766) or a fixed IP.
- **Automatic** mode: USB when a phone is plugged in with USB debugging on, otherwise Wi‑Fi.
- Live preview with resolution and fps readout, front/back camera switching,
  mirror and upside-down, and a menu bar icon. Closing the window keeps the app running.
- Settings are remembered between launches.
- The **WebCamDroid** virtual camera (1280×720 or 1920×1080, 30 fps), with mirror and
  upside-down applied to what apps receive. While the phone is away it shows a
  "Waiting for the phone" picture, so apps keep the camera open.

## Build and run

Needs Xcode, and an Apple Developer Program team signed in to Xcode
(Settings → Accounts): Apple allows the System Extension capability that every
macOS camera extension needs only for paid teams.

```sh
cd macos
./build-app.sh --install  # builds, signs, copies to /Applications and opens it
./test.sh                 # unit tests, including a fake phone over localhost
WCD_DEVICE_TEST=1 ./test.sh --filter DeviceTests   # against a real phone on USB
```

On first launch macOS asks you to allow the camera extension once
(System Settings → General → Login Items & Extensions → Camera Extensions), and to
allow camera and Local Network access. macOS only installs camera extensions from
apps in `/Applications`, which is why `--install` copies it there.

The team comes from `DEVELOPMENT_TEAM`, or from your Apple Development certificate.
`UNSIGNED=1 ./build-app.sh` builds without signing (used by CI; that build can't
install the camera).

`WebCamDroid.xcodeproj` is generated from `project.yml` with
[XcodeGen](https://github.com/yonaskolb/XcodeGen) (`brew install xcodegen`, then
`xcodegen generate`). The generated project is committed, so building doesn't
need XcodeGen; regenerate it after editing `project.yml`.

## Layout

```
project.yml                generates WebCamDroid.xcodeproj (app + camera extension)
Package.swift              WebCamDroidCore package and its tests
Sources/WebCamDroidCore/   the connection to the phone, no UI
  WireProtocol.swift       hello/OK lines, beacon, 12-byte frame header
  Sockets.swift            non-blocking TCP client, UDP beacon listener
  ADB.swift                adb discovery, forward, launch app
  Streamer.swift           connect/reconnect loop (USB, Wi-Fi), frame delivery, stats
Sources/WebCamDroid/       the SwiftUI app
  WebCamDroidApp.swift     app, menu bar icon
  AppModel.swift           settings and state
  ContentView.swift        preview, settings, virtual camera status
  FramePipeline.swift      JPEG decode, scale, mirror/flip, into IOSurface pixel buffers
  CameraSink.swift         pushes frames into the extension's sink stream (CoreMediaIO)
  ExtensionInstaller.swift installs/updates the camera extension
CameraExtension/           the Camera Extension (system extension)
  ExtensionProvider.swift  device with a source stream (video apps) and a sink stream (the app)
Config/                    Info.plists and entitlements
Tests/WebCamDroidCoreTests/
build-app.sh, test.sh
```

## How the virtual camera works

The app keeps the connection to the phone. It decodes each JPEG once, draws it
into a BGRA IOSurface pixel buffer at the output size (mirrored or flipped as
set), and enqueues it on the extension's **sink** stream. The extension runs a
30 fps timer on its **source** stream, which video apps read: it sends the newest
frame from the app, scaled to the format the video app chose, or the
"Waiting for the phone" picture when no frame arrived in the last second.

For builds other people can install, the app also needs Developer ID signing and
notarization; a release workflow for that is still to do.
