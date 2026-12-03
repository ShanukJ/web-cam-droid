# WebCamDroid

[![CI](https://github.com/ShanukJ/web-cam-droid/actions/workflows/ci.yml/badge.svg)](https://github.com/ShanukJ/web-cam-droid/actions/workflows/ci.yml)
[![Latest release](https://img.shields.io/github/v/release/ShanukJ/web-cam-droid)](https://github.com/ShanukJ/web-cam-droid/releases/latest)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

Use an Android phone as a webcam over USB or WiFi, on Ubuntu, Windows or macOS.
There are small programs for each and no third-party libraries:

- **Android app** ([android/](android/)): plain Java with framework APIs only (about 33 KB APK, Android 7+).
  It captures with Camera2, encodes JPEG, and serves the frames over TCP.
- **Ubuntu app** ([linux/](linux/)): a GTK4/libadwaita desktop app with a live
  preview, plus the `webcamdroid` program that does the video work. That program
  is C and needs only libc (about 45 KB). It receives the frames, decodes them
  with its own built-in JPEG decoder, and writes them to a virtual camera device
  that Zoom, Meet, Teams, OBS, Chrome, Firefox and other video apps use like a
  normal webcam. The GUI uses only what Ubuntu installs by default (Python, GTK 4,
  libadwaita).
- **Windows app** ([windows/](windows/)): a Win32 desktop app with a live preview
  and a notification-area icon, plus a virtual camera DLL that every video app
  sees: a Media Foundation virtual camera on Windows 11, a DirectShow camera on
  Windows 10. C++ with only the Windows SDK; it reuses the Linux JPEG decoder.
- **macOS app** ([macos/](macos/)): a SwiftUI app with a live preview and a menu
  bar icon, plus a Camera Extension named WebCamDroid that video apps use like a
  normal webcam. Swift with only Apple's frameworks (macOS 13+).

The phone app is the same for every desktop OS. Desktop clients speak the small
protocol in [PROTOCOL.md](PROTOCOL.md), so more clients can be added without
changing the app.

```
 Android phone                                   Ubuntu PC
┌──────────────────────────┐   USB (adb) or   ┌───────────────────────────┐
│ Camera2 → JPEG → TCP 8765├─────────────────►│ webcamdroid → /dev/video10├─► Zoom / Meet / OBS
│ UDP beacon 8766 (WiFi)   │   WiFi           │ (v4l2loopback)            │
└──────────────────────────┘                  └───────────────────────────┘
```

## Setup (once)

**Phone:** download `webcamdroid-<version>.apk` from the project's GitHub
**Releases** page and open it on the phone. Android asks you to allow installing
apps from that source the first time. Or install it from a computer with
`adb install webcamdroid-<version>.apk`.

To build it yourself: `cd android && ./gradlew assembleRelease`, then
`adb install -r app/build/outputs/apk/release/app-release.apk`.

**Ubuntu (24.04 or newer):** download `webcamdroid_<version>_amd64.deb` from
the project's GitHub **Releases** page, then install it from a terminal:

```sh
cd ~/Downloads
sudo apt install ./webcamdroid_*_amd64.deb
```

Keep the `./`. Without it, apt looks for a package of that name online and says
"Unable to locate package".

That's it. The package installs the app and sets up the virtual camera, with no
other steps and no reboot. Open **WebCamDroid** from your app grid. To remove it:
`sudo apt remove webcamdroid`.

If the install says the `v4l2loopback` module is missing (older kernels), run
`sudo apt install v4l2loopback-dkms`, then reboot.

**From source instead:** `cd linux && ./install.sh` builds and installs it for
your user. Remove it with `./uninstall.sh`.

**Windows 10 or 11 (x64):** download `WebCamDroid-<version>-setup.exe` from the
**Releases** page and run it. It installs the app and the virtual camera for all
users (so it asks for administrator rights) and allows the phone's Wi‑Fi
discovery through the firewall. Open **WebCamDroid** from the Start menu. Remove
it from **Settings › Apps**. The installer isn't code-signed yet (see
[Code signing](#code-signing)), so Windows SmartScreen warns about it: choose
**More info › Run anyway**.

For USB, also install `adb`: `winget install Google.PlatformTools`. To build it
yourself, see [windows/README.md](windows/README.md).

### Making a release (maintainers)

Push a version tag and GitHub Actions builds the `.deb`, the Windows installer and
the signed APK and publishes them as a release ([.github/workflows/release.yml](.github/workflows/release.yml)).
The tag must match `versionName` in `android/app/build.gradle`. Also raise
`versionCode` there for every release, or phones won't update.

```sh
git tag v1.1.0 && git push origin v1.1.0
```

Set the repository variable `DEB_MAINTAINER` (for example `Your Name <you@example.org>`)
to put your contact in the package. To build the package locally, run
`linux/packaging/build-deb.sh`; it writes `linux/dist/webcamdroid_<version>_<arch>.deb`.

**Android signing:** release APKs are signed with a key kept outside the
repository. Gradle reads it from `~/.gradle/gradle.properties`:

```properties
webcamdroid.keystore.file=/path/to/release.jks
webcamdroid.keystore.password=...
webcamdroid.key.alias=webcamdroid
webcamdroid.key.password=...
```

CI uses the `WEBCAMDROID_KEYSTORE_FILE`, `WEBCAMDROID_KEYSTORE_PASSWORD`,
`WEBCAMDROID_KEY_ALIAS` and `WEBCAMDROID_KEY_PASSWORD` environment variables
instead, and refuses to build a release without them. Without a key, local
release builds fall back to the debug key, with a warning. Every update must be
signed with the same key, so keep a backup of the keystore and its password.

## Use

1. Open **WebCamDroid** on the phone. It shows its WiFi IP and a camera preview.
2. Open **WebCamDroid** on the PC and press **Start**.

In video apps, choose the camera named **WebCamDroid**.

The desktop app shows a live preview of exactly what video apps receive. From
it you can switch the phone between front and back cameras, mirror or flip the
picture (both apply live, without disturbing a call), choose USB, Wi‑Fi or
automatic connection, and set resolution and frame rate. Resolution and frame
rate lock while the camera is on, because changing the format would break the
picture in apps already using it.

**Background and top bar icon:** closing the window keeps the camera running.
A camera icon in the top bar (filled while live) has a menu to show the window,
start or stop the camera, switch cameras, and quit. Turn on **Start at Login** and
**Start Camera When App Opens** to have the camera always available, with no
window, from the moment you log in. On Windows the icon is in the notification
area (it shows a red dot while live). On Ubuntu it uses the built-in AppIndicator
support. On desktops without a tray, closing the window quits instead, so the
camera is never left running invisibly. **Quit** is in the icon menu, the window
menu, or Ctrl+Q.

### From the terminal

`webcamdroid` also works on its own, without the GUI:

- **USB:** if the phone is connected with USB debugging enabled, it's used
  automatically, and the client also opens the app on the phone for you.
- **WiFi:** otherwise the client finds the phone on the local network by itself.
  The phone and PC must be on the same network.

```sh
./webcamdroid                       # automatic: USB if plugged in, else Wi-Fi
./webcamdroid --usb                 # USB only
./webcamdroid --wifi                # WiFi only, auto-discover
./webcamdroid --wifi 192.168.1.81   # WiFi, fixed IP
./webcamdroid -s 1920x1080          # 1080p (default 1280x720, 30 fps)
./webcamdroid --rotate180           # phone mounted upside down
./webcamdroid --snapshot test.ppm   # save one frame and exit (connection test)
```

Leave the client running. If the phone disconnects (app closed, cable pulled,
WiFi drop), video apps keep the camera open on a "no signal" frame and the
picture returns as soon as the phone is back.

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
- In the app, **Switch camera** toggles front and back. **Dim screen** turns the
  display almost off while the app is open; tap the screen to undo it.
- If your phone's battery saver closes WebCamDroid in the background, set it to
  "Don't optimize" or "Manage manually" in the phone's battery settings. This
  wasn't needed on the tested Huawei.

## Tested

Tested on a Huawei YAL-L21 (Android 10) with Ubuntu (kernel 7.0) using Chrome
`getUserMedia` and a GStreamer `v4l2src` consumer:

| Link | Size | Delivered to apps | Bandwidth | PC CPU (1 core) |
|------|------|-------------------|-----------|-----------------|
| USB  | 1280x720  | 29.6 fps | 14 Mbit/s | ~10% |
| WiFi | 1280x720  | 29.7 fps | 14 Mbit/s | ~10% |
| USB  | 1920x1080 | 29.8 fps | 32 Mbit/s | ~18% |
| WiFi | 1920x1080 | 29.6 fps | 36 Mbit/s | ~23% |
| USB, phone in background, screen off | 1280x720 | 29.4 fps (60 s) | 14 Mbit/s | ~10% |
| WiFi, phone in background, screen off | 1280x720 | 29.4 fps (60 s) | 14 Mbit/s | ~10% |

With the phone idle in the background and the screen off, a desktop connects
and gets its first frame in about 1.4 s over Wi‑Fi (including discovery) and
0.5 s over USB.

The JPEG decoder's output is bit-identical to libjpeg's "islow" decoder for 4:2:0,
4:2:2, 4:4:4 and grayscale test images.

## Troubleshooting

- **"No virtual camera device found"**: run `./setup.sh`.
- **WiFi phone not found**: check that both devices are on the same network.
  Some routers block broadcast ("client/AP isolation"), so pass the IP shown in
  the app: `./webcamdroid --wifi <ip>`. If `ufw` is enabled, allow the beacon with
  `sudo ufw allow 8766/udp`.
- **USB "waiting for phone"**: enable USB debugging and accept the prompt on the
  phone. `adb devices` should list the phone.
- **Camera missing in Teams/Meet/a browser**: `webcamdroid` must be running.
  The device only counts as a camera while something feeds it
  (`exclusive_caps=1`, which Chrome needs). When the client starts, it
  re-announces the device so open apps refresh their camera list. That needs the
  udev rule from `setup.sh`, so re-run `./setup.sh` if you set up an older
  version. In Teams, reopen Settings → Devices.
- **Missing in PipeWire-based apps** (for example OBS's "PipeWire camera"
  source): PipeWire doesn't re-check devices it already knows. Restart it
  while `webcamdroid` is running: `systemctl --user restart wireplumber`.
- **Low frame rate in the dark**: the phone lowers the frame rate to get a
  brighter picture in low light. Add more light.

## Layout

```
android/   Android app (Gradle, Java, no dependencies)
  app/src/main/java/com/webcamdroid/
    MainActivity.java     UI, permissions, preview (binds to the service)
    StreamService.java    foreground service: owns camera/server/beacon, notification
    CameraStreamer.java   Camera2 capture → NV21 → JPEG
    FrameServer.java      TCP server, newest-frame-only sending
    Beacon.java           UDP discovery broadcast
linux/     Ubuntu client (C, libc only)
  webcamdroid-gui         desktop app and top bar icon (Python + GTK4/libadwaita + D-Bus,
                          all preinstalled on Ubuntu)
  webcamdroid.c           connection handling (USB/WiFi/auto), v4l2 output, --ui mode for the GUI
  jpeg.c / jpeg.h         baseline JPEG decoder
  packaging/build-deb.sh  builds the .deb (debian/ holds its install/remove scripts)
  install.sh              one-step install from source (build, install, virtual camera, open app)
  uninstall.sh            removes everything install.sh set up
  setup.sh                creates the v4l2loopback device
  data/                   app icon and launcher entry
windows/   Windows client (C++, Windows SDK only; see windows/README.md)
  app/                    desktop app, tray icon, connection handling (port of webcamdroid.c)
  camera/                 virtual camera DLL: Media Foundation source (11), DirectShow filter (10)
  installer/              Inno Setup script for the installer
  build.ps1               builds everything into windows/dist (-Installer for the setup .exe)
macos/     macOS client (Swift/SwiftUI app + Camera Extension, see macos/README.md)
PROTOCOL.md               wire protocol shared by all desktop clients
```

## Adding another desktop client

The phone side stays the same. A new desktop client needs to:

1. Connect over USB (`adb forward tcp:8765 tcp:8765`) or WiFi (listen for the
   UDP 8766 beacon), then follow [PROTOCOL.md](PROTOCOL.md).
2. Decode the JPEG frames. `linux/jpeg.c` is portable C and can be reused as is
   (the Windows client does).
3. Expose a virtual camera. That's the only OS-specific part: v4l2loopback on
   Linux, a Media Foundation source or DirectShow filter on Windows
   ([windows/README.md](windows/README.md)), a CoreMediaIO Camera Extension on
   macOS ([macos/README.md](macos/README.md)).

## Contributing

Contributions are welcome, from bug reports to new features. See
[CONTRIBUTING.md](CONTRIBUTING.md) for how to build, test and send a pull
request, and follow the [Code of Conduct](CODE_OF_CONDUCT.md).

## Security

The video stream isn't encrypted: while the phone app runs, any device on the
same network can watch it. Use trusted networks or USB, and stop the app when
you're done. To report a vulnerability, see [SECURITY.md](SECURITY.md).

## Code signing

Code signing for the Windows releases is planned through the
[SignPath Foundation](https://signpath.org/) program for open source projects,
which hasn't approved the project yet. Until then the Windows installer and the
files it installs are unsigned. See the [code signing policy](CODE_SIGNING_POLICY.md)
for how releases will be signed.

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
