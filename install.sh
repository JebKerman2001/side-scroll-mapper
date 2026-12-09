#!/usr/bin/env bash
set -euo pipefail

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

BIN_DIR="${HOME}/.local/bin"
CONFIG_DIR="${HOME}/.config/side-scroll-mapper"
KWIN_DIR="${HOME}/.local/share/kwin/scripts/side-scroll-watcher"
SYSTEMD_DIR="${HOME}/.config/systemd/user"
APPS_DIR="${HOME}/.local/share/applications"

mkdir -p "$BIN_DIR" "$CONFIG_DIR" "$KWIN_DIR/contents/code" "$SYSTEMD_DIR" "$APPS_DIR"

make -C "$REPO_DIR" daemon
install -m 755 "$REPO_DIR/build/side-scroll-mapper" "$BIN_DIR/side-scroll-mapper"

GUI_BUILT=false
if command -v cmake >/dev/null 2>&1 && command -v g++ >/dev/null 2>&1 && pkg-config --exists Qt6Widgets Qt6DBus 2>/dev/null; then
    make -C "$REPO_DIR" gui
    install -m 755 "$REPO_DIR/build/side-scroll-gui" "$BIN_DIR/side-scroll-gui"
    sed "s|@HOME@|${HOME}|g" "$REPO_DIR/side-scroll-mapper.desktop.in" > "$APPS_DIR/side-scroll-mapper.desktop"
    update-desktop-database "$APPS_DIR" >/dev/null 2>&1 || true
    GUI_BUILT=true
fi

if [[ ! -f "$CONFIG_DIR/config.json" ]]; then
    install -m 644 "$REPO_DIR/config.example.json" "$CONFIG_DIR/config.json"
    echo "Created default config at $CONFIG_DIR/config.json"
else
    echo "Keeping existing config at $CONFIG_DIR/config.json"
fi

install -m 644 "$REPO_DIR/kwin-script/metadata.json" "$KWIN_DIR/metadata.json"
install -m 644 "$REPO_DIR/kwin-script/contents/code/main.js" "$KWIN_DIR/contents/code/main.js"
install -m 644 "$REPO_DIR/systemd/side-scroll-mapper.service" "$SYSTEMD_DIR/side-scroll-mapper.service"

if command -v kwriteconfig6 >/dev/null 2>&1; then
    kwriteconfig6 --file kwinrc --group Plugins --key side-scroll-watcherEnabled true
fi
if command -v qdbus-qt6 >/dev/null 2>&1; then
    qdbus-qt6 org.kde.KWin /KWin reconfigure >/dev/null 2>&1 || true
fi

systemctl --user daemon-reload
systemctl --user enable side-scroll-mapper.service

echo
echo "Daemon built and installed to $BIN_DIR/side-scroll-mapper."
if [[ "$GUI_BUILT" == "true" ]]; then
    echo "GUI built and installed to $BIN_DIR/side-scroll-gui."
else
    echo "GUI build skipped (missing g++, cmake, or Qt6Widgets/Qt6DBus dev headers)."
    echo "To build the native C++/Qt6 GUI on Fedora, run:"
    echo "  sudo dnf install -y gcc-c++ cmake qt6-qtbase-devel && $REPO_DIR/install.sh"
fi
