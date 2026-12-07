# Side Scroll Mapper

Per-application horizontal scroll-wheel remapper and PyQt6 configuration GUI for **KDE Plasma 6 (Wayland)**.

Turns a mouse's side scroll wheel (`REL_HWHEEL` / `REL_HWHEEL_HI_RES`) into:
- **Fast vertical scroll** (default `10x` speed) in browsers, file managers, documents, and general apps.
- **Native horizontal passthrough** in apps that use side scrolling (video editors, audio/image editors, spreadsheets, code editors, terminals, and web equivalents matched by window title).
- **Custom per-app profiles** (`app_rules`): bind any app or game to **Modifier + Mouse Wheel** (e.g. `Alt + Wheel` for Satisfactory hotbars), **Key Press (Left / Right)** (e.g. `KEY_PAGEUP` / `KEY_PAGEDOWN`, `KEY_LEFTCTRL+KEY_TAB`), custom-speed **Fast Vertical Scroll**, or **Native Side Scroll**.

## How It Works

1. A lightweight **KWin 6 script** (`kwin-script/`) listens for `workspace.windowActivated` and sends the active window's `resourceClass`, `resourceName`, and `caption` over the session D-Bus (`org.sidescrollmapper.Daemon`).
2. The **Python `evdev` + `UInput` daemon** (`side-scroll-mapper.py`) grabs the physical mouse, forwards all normal buttons/movement/vertical wheel events untouched, and applies the matching profile or passthrough rule.
3. The **PyQt6 GUI** (`side-scroll-gui.py`) displays live status (service state, active mode, grabbed device, current window), lets you start/stop/restart the service, add the last focused app as a custom profile or passthrough app in one click, and edit all rules with instant D-Bus reload.

## Requirements

- Linux with **KDE Plasma 6 (Wayland)** (`kwriteconfig6`, `qdbus-qt6`)
- Python 3.10+
- System packages (Fedora package names shown):
  - `python3-evdev`
  - `python3-dbus`
  - `python3-gobject`
  - `python3-pyqt6` (distro package recommended so Qt6 uses native KDE Plasma 6 Breeze/Union theming instead of a pip wheel's Fusion fallback)
- Read/write access to your mouse `/dev/input/event*` node (via udev `uaccess` rule) and `/dev/uinput`.

## Installation

1. Install dependencies (Fedora example):
   ```bash
   sudo dnf install -y python3-evdev python3-dbus python3-gobject python3-pyqt6
   ```

2. Run the user-space installer:
   ```bash
   git clone https://github.com/JebKerman2001/side-scroll-mapper.git
   cd side-scroll-mapper
   ./install.sh
   ```

3. Add a udev `uaccess` rule for your mouse so the daemon can grab `/dev/input/event*` without running as root. Find your mouse's 4-digit hex vendor and product IDs via `lsusb` or `/proc/bus/input/devices`, then run:
   ```bash
   echo 'SUBSYSTEM=="input", KERNEL=="event*", ATTRS{idVendor}=="248a", ATTRS{idProduct}=="8073", TAG+="uaccess"' | sudo tee /etc/udev/rules.d/70-side-scroll-mouse-uaccess.rules
   sudo udevadm control --reload-rules
   sudo udevadm trigger --subsystem-match=input
   ```
   *(Replace `248a` and `8073` with your mouse's IDs.)*

4. Start the service:
   ```bash
   systemctl --user start side-scroll-mapper.service
   ```

5. Launch **Side Scroll Mapper** from KRunner / KDE Application Launcher, or run:
   ```bash
   ~/.local/bin/side-scroll-gui.py
   ```

## Configuration

Config is stored at `~/.config/side-scroll-mapper/config.json` (created from `config.example.json` on install):

- `device_vendor` / `device_product`: 4-hex-digit USB IDs (e.g. `"248a"`, `"8073"`), or `""` to auto-detect the first mouse advertising `REL_HWHEEL`.
- `fast_scroll_multiplier`: Default vertical scroll multiplier (default `10`).
- `invert_fast_scroll`: Flip default vertical scroll direction.
- `app_rules`: Ordered list of per-app profiles, each matching `classes` or `titles` and applying one of:
  - `modifier_wheel` (`modifier`, `delay_ms`, `hold_ms`, `invert`)
  - `fast_scroll` (`multiplier`, `invert`)
  - `keys` (`key_left`, `key_right`, e.g. `"KEY_LEFTCTRL+KEY_TAB"`)
  - `passthrough`
- `passthrough_classes` / `passthrough_titles`: Case-insensitive substring matches for apps that should keep native horizontal scrolling.

## Useful Commands

- Check live status over D-Bus:
  ```bash
  qdbus-qt6 org.sidescrollmapper.Daemon /org/sidescrollmapper/Daemon org.sidescrollmapper.Daemon.GetStatus
  ```
- View daemon logs:
  ```bash
  journalctl --user -u side-scroll-mapper.service -f
  ```
- Uninstall user-space files:
  ```bash
  ./uninstall.sh
  ```

## License

[MIT](LICENSE)
