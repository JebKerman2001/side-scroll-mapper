#!/usr/bin/env bash
set -euo pipefail

systemctl --user stop side-scroll-mapper.service >/dev/null 2>&1 || true
systemctl --user disable side-scroll-mapper.service >/dev/null 2>&1 || true

rm -f "${HOME}/.local/bin/side-scroll-mapper"
rm -f "${HOME}/.local/bin/side-scroll-gui"
rm -f "${HOME}/.local/bin/side-scroll-mapper.py"
rm -f "${HOME}/.local/bin/side-scroll-gui.py"
rm -f "${HOME}/.config/systemd/user/side-scroll-mapper.service"
rm -f "${HOME}/.local/share/applications/side-scroll-mapper.desktop"
rm -rf "${HOME}/.local/share/kwin/scripts/side-scroll-watcher"

systemctl --user daemon-reload
update-desktop-database "${HOME}/.local/share/applications" >/dev/null 2>&1 || true

if command -v kwriteconfig6 >/dev/null 2>&1; then
    kwriteconfig6 --file kwinrc --group Plugins --key side-scroll-watcherEnabled false
fi
if command -v qdbus-qt6 >/dev/null 2>&1; then
    qdbus-qt6 org.kde.KWin /KWin reconfigure >/dev/null 2>&1 || true
fi

echo "Uninstalled side-scroll-mapper user files."
echo "Note: ~/.config/side-scroll-mapper/config.json was kept; remove it manually if desired."
