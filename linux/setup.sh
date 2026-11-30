#!/bin/sh
# One-time setup: create the virtual camera device that webcamdroid writes into.
#
# Uses v4l2loopback, a kernel module that Ubuntu ships signed for its own
# kernels (package linux-modules-extra / linux-main-modules-v4l2loopback-*).
# Nothing is downloaded or compiled.
#
#   ./setup.sh                    load now and on every boot
#   ./setup.sh --remove           undo
#   ./setup.sh --write-config DIR write the config files under DIR (used to build the .deb)
#
# The .deb package ships these config files in /usr/lib; a manual setup puts them in /etc.
set -e

NR=10
LABEL="WebCamDroid"
OPTS="devices=1 video_nr=$NR card_label=$LABEL exclusive_caps=1"
PKG_RULE=/usr/lib/udev/rules.d/70-webcamdroid.rules

# Writes the three config files under $1 (/etc, or <package root>/usr/lib).
write_config() {
    mkdir -p "$1/modules-load.d" "$1/modprobe.d" "$1/udev/rules.d"
    # Load the module on every boot, with our options.
    echo "v4l2loopback" > "$1/modules-load.d/webcamdroid.conf"
    echo "options v4l2loopback $OPTS" > "$1/modprobe.d/webcamdroid.conf"
    # With exclusive_caps=1 the device only reports "capture" while webcamdroid is
    # writing to it, but udev probes it once at creation and records it as an
    # output device. Chrome/Teams/Meet (and PipeWire) trust that record and hide
    # the camera. Tell udev it is a camera, and let webcamdroid re-announce it.
    cat > "$1/udev/rules.d/70-webcamdroid.rules" <<EOF
# WebCamDroid: list the v4l2loopback device as a camera, and let the user's
# webcamdroid re-announce it once it is feeding frames (see setup.sh).
SUBSYSTEM=="video4linux", ATTR{name}=="$LABEL", ENV{ID_V4L_CAPABILITIES}=":capture:", RUN+="/bin/chmod 0666 /sys\$devpath/uevent"
EOF
}

if [ "$1" = "--write-config" ]; then
    write_config "$2"
    exit 0
fi

if [ "$(id -u)" -ne 0 ]; then
    exec sudo "$0" "$@"
fi

if [ "$1" = "--remove" ]; then
    rm -f /etc/modules-load.d/webcamdroid.conf /etc/modprobe.d/webcamdroid.conf /etc/udev/rules.d/70-webcamdroid.rules
    udevadm control --reload 2>/dev/null || true
    modprobe -r v4l2loopback 2>/dev/null || true
    echo "Removed. /dev/video$NR is gone."
    exit 0
fi

if ! modinfo v4l2loopback >/dev/null 2>&1; then
    echo "The v4l2loopback module is not installed for kernel $(uname -r)."
    echo "On Ubuntu install it with:  sudo apt install v4l2loopback-dkms"
    exit 1
fi

# The .deb already provides the config in /usr/lib; otherwise write it to /etc.
[ -e "$PKG_RULE" ] || write_config /etc

# Load now. If it is already loaded (e.g. by OBS) with other options, reload it.
if lsmod | grep -q '^v4l2loopback'; then
    if [ ! -e /dev/video$NR ]; then
        modprobe -r v4l2loopback || {
            echo "v4l2loopback is in use by another program; close it (OBS?) and run again."
            exit 1
        }
        modprobe v4l2loopback $OPTS
    fi
else
    modprobe v4l2loopback $OPTS
fi

udevadm control --reload
udevadm trigger --action=change --subsystem-match=video4linux --attr-match=name="$LABEL"
udevadm settle

echo "Virtual camera ready: /dev/video$NR ($LABEL)."
