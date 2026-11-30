#!/bin/sh
# Removes the WebCamDroid desktop app completely:   ./uninstall.sh
# (the app, its settings, the login item and the virtual camera).
cd "$(dirname "$0")"

# Quit it if it's running.
pkill -f "$HOME/.local/bin/webcamdroid-gui" 2>/dev/null
pkill -x webcamdroid 2>/dev/null

make -s uninstall PREFIX="$HOME/.local" >/dev/null 2>&1
rm -rf "$HOME/.config/webcamdroid"
rm -f "$HOME/.config/autostart/com.webcamdroid.WebCamDroid.desktop"
echo "App removed."

if [ -e /etc/udev/rules.d/70-webcamdroid.rules ] || [ -e /etc/modprobe.d/webcamdroid.conf ]; then
    echo "Removing the virtual camera (needs your password)..."
    ./setup.sh --remove
fi
echo "WebCamDroid is uninstalled."
