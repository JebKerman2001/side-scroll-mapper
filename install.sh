#!/usr/bin/env bash
set -euo pipefail

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

BIN_DIR="${HOME}/.local/bin"
CONFIG_DIR="${HOME}/.config/side-scroll-mapper"
KWIN_DIR="${HOME}/.local/share/kwin/scripts/side-scroll-watcher"
SYSTEMD_DIR="${HOME}/.config/systemd/user"
APPS_DIR="${HOME}/.local/share/applications"

mkdir -p "$BIN_DIR" "$CONFIG_DIR" "$KWIN_DIR/contents/code" "$SYSTEMD_DIR" "$APPS_DIR"

install -m 755 "$REPO_DIR/side-scroll-mapper.py" "$BIN_DIR/side-scroll-mapper.py"
install -m 755 "$REPO_DIR/side-scroll-gui.py" "$BIN_DIR/side-scroll-gui.py"

if [[ ! -f "$CONFIG_DIR/config.json" ]]; then
    install -m 644 "$REPO_DIR/config.example.json" "$CONFIG_DIR/config.json"
    echo "Created default config at $CONFIG_DIR/config.json"
else
    echo "Keeping existing config at $CONFIG_DIR/config.json"
fi

install -m 644 "$REPO_DIR/kwin-script/metadata.json" "$KWIN_DIR/metadata.json"
install -m 644 "$REPO_DIR/kwin-script/contents/code/main.js" "$KWIN_DIR/contents/code/main.js"

install -m 644 "$REPO_DIR/systemd/side-scroll-mapper.service" "$SYSTEMD_DIR/side-scroll-mapper.service"

sed "s|@HOME@|${HOME}|g" "$REPO_DIR/side-scroll-mapper.desktop.in" > "$APPS_DIR/side-scroll-mapper.desktop"
update-desktop-database "$APPS_DIR" >/dev/null 2>&1 || true

if command -v kwriteconfig6 >/dev/null 2>&1; then
    kwriteconfig6 --file kwinrc --group Plugins --key side-scroll-watcherEnabled true
fi
if command -v qdbus-qt6 >/dev/null 2>&1; then
    qdbus-qt6 org.kde.KWin /KWin reconfigure >/dev/null 2>&1 || true
fi

systemctl --user daemon-reload
systemctl --user enable side-scroll-mapper.service

echo
echo "User-space installation complete."
echo
echo "Next: ensure python3-evdev is installed and your user has uaccess permission on your mouse:"
echo "  1. Find your mouse USB vendor:product ID with 'lsusb' or '/proc/bus/input/devices'."
echo "  2. Run (replace VENDOR and PRODUCT with your 4-hex-digit IDs):"
echo "     echo 'SUBSYSTEM==\"input\", KERNEL==\"event*\", ATTRS{idVendor}==\"VENDOR\", ATTRS{idProduct}==\"PRODUCT\", TAG+=\"uaccess\"' | sudo tee /etc/udev/rules.d/70-side-scroll-mouse-uaccess.rules"
echo "     sudo udevadm control --reload-rules && sudo udevadm trigger --subsystem-match=input"
echo "  3. Start the service:"
echo "     systemctl --user start side-scroll-mapper.service"
