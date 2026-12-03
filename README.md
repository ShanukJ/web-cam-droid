# WebCamDroid

[![CI](https://github.com/ShanukJ/web-cam-droid/actions/workflows/ci.yml/badge.svg)](https://github.com/ShanukJ/web-cam-droid/actions/workflows/ci.yml)
[![Latest release](https://img.shields.io/github/v/release/ShanukJ/web-cam-droid)](https://github.com/ShanukJ/web-cam-droid/releases/latest)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

Use an Android phone as a webcam on **Ubuntu**, **Windows** or **macOS**, over a
USB cable or Wi‑Fi. The phone's camera shows up as a normal camera named
**WebCamDroid** in Zoom, Google Meet, Microsoft Teams, OBS, browsers and other
video apps.

- **Small and dependency-free.** Each app uses only what its platform provides:
  a 33 KB Android app, a 45 KB C client on Linux, and native apps on Windows and macOS.
- **USB or Wi‑Fi.** Plug in the phone, or let the desktop find it on your network.
- **Keeps working in the background.** On the phone with the screen off, on the
  desktop from the tray or menu bar.
- **Live controls.** Switch front and back cameras, mirror or flip the picture,
  pick 720p or 1080p.

## Contents

- [How it works](#how-it-works)
- [Install](#install): [phone](#phone-android-7) · [Ubuntu](#ubuntu-2404-or-newer) · [Windows](#windows-10-or-11) · [macOS](#macos-13-or-newer)
- [Use](#use)
- [Troubleshooting](#troubleshooting)
- [Performance](#performance)
- [For developers](#for-developers)
- [Security](#security) · [Code signing](#code-signing) · [Contributing](#contributing) · [License](#license)

## How it works

```
  Android phone                                Desktop
┌────────────────────────────┐  USB (adb)  ┌────────────────────────────────┐
│ Camera2 → JPEG → TCP 8765  ├──── or ────►│ WebCamDroid app → virtual      ├──► Zoom, Meet, Teams,
│ UDP discovery beacon 8766  │   Wi‑Fi     │ camera "WebCamDroid"           │    OBS, browsers…
└────────────────────────────┘             └────────────────────────────────┘
```

The phone app captures with Camera2, encodes JPEG and serves the frames over
TCP. The desktop app receives them and feeds a virtual camera:

| Desktop | Virtual camera |
|---------|----------------|
| Ubuntu  | v4l2loopback device (`/dev/video10`) |
| Windows 11 | Media Foundation virtual camera |
| Windows 10 | DirectShow capture filter |
| macOS 13+  | CoreMediaIO Camera Extension |

The phone app is the same for every desktop. They all speak the small protocol
in [PROTOCOL.md](PROTOCOL.md).

## Install

You need the phone app and the app for your desktop. Downloads are on the
[Releases](https://github.com/ShanukJ/web-cam-droid/releases/latest) page.

| Platform | Download | Notes |
|----------|----------|-------|
| Android 7+ | `webcamdroid-<version>.apk` | |
| Ubuntu 24.04+ | `webcamdroid_<version>_amd64.deb` | sets up the virtual camera too |
| Windows 10 or 11 (x64) | `WebCamDroid-<version>-setup.exe` | not code-signed yet |
| macOS 13+ | build from source | see [macOS](#macos-13-or-newer) |

For **USB**, turn on USB debugging on the phone (Settings → About phone → tap
Build number seven times, then Settings → Developer options → USB debugging),
and install `adb` on the desktop as described below. Wi‑Fi needs neither.

### Phone (Android 7+)

Download `webcamdroid-<version>.apk` on the phone and open it. The first time,
Android asks you to allow installing apps from that source. Or install it from
a computer: `adb install webcamdroid-<version>.apk`.

### Ubuntu (24.04 or newer)

Download `webcamdroid_<version>_amd64.deb`, then install it from a terminal:

```sh
cd ~/Downloads
sudo apt install ./webcamdroid_*_amd64.deb
```

Keep the `./`. Without it, apt looks for a package of that name online and says
"Unable to locate package".

The package installs the app and sets up the virtual camera, with no other steps
and no reboot. apt also installs `adb` for USB. Open **WebCamDroid** from your app grid. To remove it:
`sudo apt remove webcamdroid`.

If the install says the `v4l2loopback` module is missing (older kernels), run
`sudo apt install v4l2loopback-dkms`, then reboot.

**From source:** `cd linux && ./install.sh` builds and installs it for your
user. Remove it with `./uninstall.sh`.

### Windows (10 or 11)

Download `WebCamDroid-<version>-setup.exe` and run it. It installs the app and
the virtual camera for all users, so it asks for administrator rights. It also
offers to let the app through Windows Firewall so it can find the phone on
Wi‑Fi (ticked by default). Open **WebCamDroid** from the Start menu. Remove it
from **Settings › Apps**.

The installer isn't code-signed yet (see [Code signing](#code-signing)), so
Windows SmartScreen warns about it: choose **More info › Run anyway**.

For USB, also install `adb`:

```powershell
winget install Google.PlatformTools
```

To build it yourself, see [windows/README.md](windows/README.md).

### macOS (13 or newer)

There's no download for macOS yet: releases need Apple's Developer ID signing
and notarization, which aren't set up. You can build it yourself. You need
Xcode, and an [Apple Developer Program](https://developer.apple.com/programs/)
team signed in to Xcode (Settings → Accounts). Apple allows camera extensions
only for paid teams.

```sh
brew install android-platform-tools     # adb, for USB
git clone https://github.com/ShanukJ/web-cam-droid.git
cd web-cam-droid/macos
./build-app.sh --install                # builds, signs, copies to /Applications and opens it
```

The first time it opens, macOS asks you to:

1. **Allow the camera extension** in System Settings → General → Login Items &
   Extensions → Camera Extensions. The app's settings show a button that opens it.
2. **Allow camera access.** Sending the picture to the virtual camera counts as
   using a camera.
3. **Allow Local Network access**, for Wi‑Fi.

macOS only installs camera extensions from apps in `/Applications`, which is why
`--install` copies the app there. More in [macos/README.md](macos/README.md).

## Use

1. Open **WebCamDroid** on the phone. It shows its Wi‑Fi IP and a camera preview.
2. Open **WebCamDroid** on the desktop and press **Start**.
3. In your video app, choose the camera named **WebCamDroid**.

With a USB cable and USB debugging on, the desktop opens the phone app for you.
Over Wi‑Fi it finds the phone by itself, as long as both are on the same network.

### The desktop app

The desktop app shows a live preview, and on all three platforms you can:

- switch the phone between its front and back cameras;
- mirror or flip the picture, live, without disturbing a call;
- choose USB, Wi‑Fi or automatic connection, and a fixed phone IP for Wi‑Fi;
- set the resolution and frame rate.

Closing the window keeps the camera running. An icon in the top bar (Ubuntu),
notification area (Windows) or menu bar (macOS) shows whether the camera is
live, and has a menu to show the window, start or stop the camera, switch
cameras, and quit.

| | Ubuntu | Windows | macOS |
|---|---|---|---|
| Start the camera when the app opens | ✓ | ✓ | ✓ |
| Start at login | ✓ | ✓ | |
| Resolution and frame rate while live | locked | locked | change restarts the stream |

On Ubuntu and Windows, resolution and frame rate lock while the camera is on,
because changing the format would break the picture in apps already using it.
Turn on **Start at Login** and **Start Camera When App Opens** to have the camera
always available, with no window, from the moment you log in. On Ubuntu
desktops without a tray, closing the window quits instead, so the camera is
never left running invisibly.

If the phone disconnects (app closed, cable pulled, Wi‑Fi drop), video apps keep
the camera open on a "no signal" picture, and the picture returns as soon as the
phone is back.

### On the phone

WebCamDroid keeps running in the background after you open it once. You can
leave the app, lock the phone or turn the screen off, and the webcam keeps
working over both USB and Wi‑Fi. A notification shows the status ("Waiting for
desktop" or "Streaming to …") and has **Switch camera** and **Stop** buttons.
Tap it to reopen the app.

- While the app is off screen and no desktop is connected, the camera is closed
  to save battery. It opens as soon as a desktop connects.
- **Stop**, in the app or the notification, ends it completely. The desktop sees
  that it was stopped on purpose and won't reopen it over USB until you open the
  app yourself.
- **Switch camera** toggles front and back. **Dim screen** turns the display
  almost off while the app is open; tap the screen to undo it.
- If your phone's battery saver closes WebCamDroid in the background, set it to
  "Don't optimize" or "Manage manually" in the phone's battery settings.

### From the terminal (Linux)

The `webcamdroid` program that does the video work on Ubuntu also runs on its own:

```sh
webcamdroid                       # automatic: USB if plugged in, else Wi-Fi
webcamdroid --usb                 # USB only
webcamdroid --wifi                # Wi-Fi only, find the phone automatically
webcamdroid --wifi 192.168.1.81   # Wi-Fi, fixed IP
webcamdroid -s 1920x1080          # 1080p (default 1280x720, 30 fps)
webcamdroid --rotate180           # phone mounted upside down
webcamdroid --snapshot test.ppm   # save one frame and exit (connection test)
```

## Troubleshooting

**All platforms**

- **Phone not found over Wi‑Fi**: check that both devices are on the same
  network. Some routers block broadcasts ("client/AP isolation"); then enter the
  IP shown in the phone app as the phone's IP in the desktop app.
- **USB "waiting for phone"**: turn on USB debugging and accept the prompt on the
  phone. `adb devices` should list the phone.
- **Low frame rate in the dark**: the phone lowers the frame rate to get a
  brighter picture in low light. Add more light.

**Ubuntu**

- **"No virtual camera device found"**: run `linux/setup.sh`, or reinstall the package.
- **Wi‑Fi with `ufw` enabled**: allow the discovery beacon with `sudo ufw allow 8766/udp`.
- **Camera missing in Teams, Meet or a browser**: the camera must be on in
  WebCamDroid. The device only counts as a camera while something feeds it
  (`exclusive_caps=1`, which Chrome needs). When the camera starts, WebCamDroid
  re-announces the device so open apps refresh their camera list. That needs the
  udev rule from `setup.sh`, so re-run it if you set up an older version. In
  Teams, reopen Settings → Devices.
- **Missing in PipeWire-based apps** (for example OBS's "PipeWire camera"
  source): PipeWire doesn't re-check devices it already knows. Restart it while
  the camera is on: `systemctl --user restart wireplumber`.

**Windows**

- **SmartScreen blocks the installer**: choose **More info › Run anyway** (the
  installer isn't code-signed yet).
- **Phone not found over Wi‑Fi**: if you unticked the firewall option while
  installing, Windows blocks the phone's discovery broadcast. Run the installer
  again with the option ticked, or enter the phone's IP in the app.
- **Camera missing in an app**: the camera exists only while it's on in
  WebCamDroid. Start it, then reopen the app's camera settings.

**macOS**

- **The app says "Move the app to Applications"**: run `./build-app.sh --install`,
  or copy `macos/dist/WebCamDroid.app` to `/Applications`.
- **"Waiting for your approval"**: allow WebCamDroid in System Settings → General →
  Login Items & Extensions → Camera Extensions.
- **Video apps show "Waiting for the phone…"**: the extension is working but gets
  no picture. Start the camera in WebCamDroid, and check that camera access is on
  in System Settings → Privacy & Security → Camera.

## Performance

Measured on a Huawei YAL-L21 (Android 10) with Ubuntu (kernel 7.0), using Chrome
`getUserMedia` and a GStreamer `v4l2src` consumer:

| Link | Size | Delivered to apps | Bandwidth | PC CPU (1 core) |
|------|------|-------------------|-----------|-----------------|
| USB  | 1280×720  | 29.6 fps | 14 Mbit/s | ~10% |
| Wi‑Fi | 1280×720  | 29.7 fps | 14 Mbit/s | ~10% |
| USB  | 1920×1080 | 29.8 fps | 32 Mbit/s | ~18% |
| Wi‑Fi | 1920×1080 | 29.6 fps | 36 Mbit/s | ~23% |
| USB, phone in background, screen off | 1280×720 | 29.4 fps (60 s) | 14 Mbit/s | ~10% |
| Wi‑Fi, phone in background, screen off | 1280×720 | 29.4 fps (60 s) | 14 Mbit/s | ~10% |

With the phone idle in the background and the screen off, a desktop connects and
gets its first frame in about 1.4 s over Wi‑Fi (including discovery) and 0.5 s
over USB. The Linux JPEG decoder's output is bit-identical to libjpeg's "islow"
decoder for 4:2:0, 4:2:2, 4:4:4 and grayscale images.

## For developers

| Folder | What it is | Language | Details |
|--------|------------|----------|---------|
| [android/](android/) | Phone app: Camera2 capture, JPEG encoding, TCP server, discovery beacon, background service | Java | |
| [linux/](linux/) | `webcamdroid` client and JPEG decoder, GTK 4 desktop app, `.deb` packaging | C, Python | |
| [windows/](windows/) | Desktop app, virtual camera DLL, installer | C++ | [windows/README.md](windows/README.md) |
| [macos/](macos/) | Desktop app, Camera Extension | Swift | [macos/README.md](macos/README.md) |
| [PROTOCOL.md](PROTOCOL.md) | Wire protocol between the phone and every desktop client | | |

- **Building and testing:** see [CONTRIBUTING.md](CONTRIBUTING.md).
- **Making a release:** see [RELEASING.md](RELEASING.md).
- **Adding another desktop client:** the phone side stays the same. Connect over
  USB (`adb forward tcp:8765 tcp:8765`) or Wi‑Fi (listen for the UDP 8766 beacon),
  follow [PROTOCOL.md](PROTOCOL.md), decode the JPEG frames (`linux/jpeg.c` is
  portable C; the Windows client reuses it), and feed the platform's virtual camera.

## Security

The video stream isn't encrypted: while the phone app runs, any device on the
same network can watch it. Use trusted networks or USB, and stop the app when
you're done. To report a vulnerability, see [SECURITY.md](SECURITY.md).

## Code signing

The Android app is signed with the project's release key. Code signing for the
Windows releases is planned through the [SignPath Foundation](https://signpath.org/)
program for open source projects, which hasn't approved the project yet. Until
then the Windows installer and the files it installs are unsigned. See the
[code signing policy](CODE_SIGNING_POLICY.md).

## Contributing

Contributions are welcome, from bug reports to new features. See
[CONTRIBUTING.md](CONTRIBUTING.md) for how to build, test and send a pull
request, and follow the [Code of Conduct](CODE_OF_CONDUCT.md).

## License

WebCamDroid is released under the [MIT License](LICENSE). The app icons use
[Material Symbols](https://github.com/google/material-design-icons) by Google
(Apache License 2.0).

---

<p align="center">
  Supported by<br>
  <a href="https://github.com/wireappsltd">
    <img src="https://avatars.githubusercontent.com/u/80209263?s=128&v=4" alt="WireApps" width="64" height="64"><br>
    WireApps
  </a>
</p>
