#!/bin/sh
# Installs the WebCamDroid desktop app on Ubuntu:   ./install.sh
# Builds it, installs it for you (~/.local), sets up the virtual camera
# (asks for your password once) and opens the app.
set -e
cd "$(dirname "$0")"

step() { printf '\n\033[1m==> %s\033[0m\n' "$1"; }

step "Checking requirements"
if ! command -v cc >/dev/null 2>&1 || ! command -v make >/dev/null 2>&1; then
    echo "Build tools are missing. Install them, then run ./install.sh again:"
    echo "    sudo apt install build-essential"
    exit 1
fi
if ! python3 -c "import gi; gi.require_version('Gtk', '4.0'); gi.require_version('Adw', '1')" 2>/dev/null; then
    echo "GTK 4 / libadwaita for Python are missing. Install them, then run ./install.sh again:"
    echo "    sudo apt install python3-gi gir1.2-gtk-4.0 gir1.2-adw-1"
    exit 1
fi
echo "OK"

step "Building and installing"
make -s >/dev/null
make -s install PREFIX="$HOME/.local" >/dev/null
echo "Installed to ~/.local"

step "Setting up the virtual camera"
if { [ -e /etc/udev/rules.d/70-webcamdroid.rules ] || [ -e /usr/lib/udev/rules.d/70-webcamdroid.rules ]; } \
        && grep -qx WebCamDroid /sys/devices/virtual/video4linux/*/name 2>/dev/null; then
    echo "Already set up."
else
    echo "This needs your password once."
    ./setup.sh   # re-runs itself with sudo
fi

step "Done"
echo "Opening WebCamDroid. Later, find it in your apps as \"WebCamDroid\"."
echo "To remove it: ./uninstall.sh"
setsid "$HOME/.local/bin/webcamdroid-gui" >/dev/null 2>&1 < /dev/null &
