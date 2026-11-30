#!/bin/sh
# Builds the WebCamDroid .deb package for Ubuntu/Debian:   linux/packaging/build-deb.sh
# Output: linux/dist/webcamdroid_<version>_<arch>.deb
# Env: VERSION (default: from webcamdroid-gui), MAINTAINER (default below).
set -e
umask 022   # packaged files and directories must not be group/world-writable
HERE=$(cd "$(dirname "$0")" && pwd)
LINUX=$(dirname "$HERE")
cd "$LINUX"

VERSION=${VERSION:-$(sed -n 's/^VERSION = "\(.*\)"$/\1/p' webcamdroid-gui)}
# Set MAINTAINER to your name and email before publishing.
MAINTAINER=${MAINTAINER:-"WebCamDroid <maintainer@example.com>"}
ARCH=$(dpkg --print-architecture)
APP_ID=com.webcamdroid.WebCamDroid
OUT="$LINUX/dist"
ROOT=$(mktemp -d)
chmod 755 "$ROOT"
trap 'rm -rf "$ROOT"' EXIT

echo "Building webcamdroid $VERSION ($ARCH)"
make -s clean >/dev/null
make -s CFLAGS="-O2 -Wall -Wextra -D_FORTIFY_SOURCE=2 -fstack-protector-strong" >/dev/null

# Files
install -Dm755 -s webcamdroid "$ROOT/usr/bin/webcamdroid"
install -Dm755 webcamdroid-gui "$ROOT/usr/bin/webcamdroid-gui"
install -Dm755 setup.sh "$ROOT/usr/share/webcamdroid/setup.sh"
install -Dm644 "data/icons/hicolor/scalable/apps/$APP_ID.svg" "$ROOT/usr/share/icons/hicolor/scalable/apps/$APP_ID.svg"
for s in off live; do
    install -Dm644 "data/icons/hicolor/scalable/status/$APP_ID-$s-symbolic.svg" \
        "$ROOT/usr/share/icons/hicolor/scalable/status/$APP_ID-$s-symbolic.svg"
done
mkdir -p "$ROOT/usr/share/applications"
sed 's|@BINDIR@|/usr/bin|' "data/$APP_ID.desktop.in" > "$ROOT/usr/share/applications/$APP_ID.desktop"
chmod 644 "$ROOT/usr/share/applications/$APP_ID.desktop"
# License, as Debian expects it.
install -d "$ROOT/usr/share/doc/webcamdroid"
{
    cat "$LINUX/../LICENSE"
    printf '\nThe app icons use Material Symbols by Google, licensed under the Apache\n'
    printf 'License 2.0: https://github.com/google/material-design-icons\n'
} > "$ROOT/usr/share/doc/webcamdroid/copyright"
chmod 644 "$ROOT/usr/share/doc/webcamdroid/copyright"
# Virtual camera config (module options, load at boot, udev rule) from setup.sh.
sh setup.sh --write-config "$ROOT/usr/lib"
find "$ROOT/usr/lib" -type f -exec chmod 644 {} +

# Minimum glibc, from the symbols the binary actually uses.
GLIBC=$(objdump -T webcamdroid | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sed 's/GLIBC_//' | sort -Vu | tail -1)

# Package metadata
mkdir -p "$ROOT/DEBIAN"
for f in postinst prerm postrm; do install -m755 "$HERE/debian/$f" "$ROOT/DEBIAN/$f"; done
cat > "$ROOT/DEBIAN/control" <<CONTROL
Package: webcamdroid
Version: $VERSION
Architecture: $ARCH
Maintainer: $MAINTAINER
Installed-Size: $(du -sk "$ROOT/usr" | cut -f1)
Depends: libc6 (>= $GLIBC), python3, python3-gi, gir1.2-gtk-4.0 (>= 4.12), gir1.2-adw-1 (>= 1.5), kmod, udev
Recommends: adb
Suggests: v4l2loopback-dkms
Section: video
Priority: optional
Description: Use your Android phone as a webcam
 Desktop app and virtual camera for the WebCamDroid Android app. It receives
 the phone's camera over USB or Wi-Fi and provides a webcam named
 "WebCamDroid" that Zoom, Teams, Meet, OBS and browsers can use.
CONTROL

mkdir -p "$OUT"
DEB="$OUT/webcamdroid_${VERSION}_${ARCH}.deb"
dpkg-deb --root-owner-group -Zxz --build "$ROOT" "$DEB" >/dev/null
make -s clean >/dev/null
echo "Built $DEB ($(du -h "$DEB" | cut -f1))"
