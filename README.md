# Side Scroll Mapper

Per-application horizontal scroll-wheel remapper and PyQt6 configuration GUI for **KDE Plasma 6 (Wayland)**.

Turns a mouse's side scroll wheel (`REL_HWHEEL` / `REL_HWHEEL_HI_RES`) into:
- **Fast vertical scroll** (default `10x` speed) in browsers, file managers, documents, and general apps that do not benefit from horizontal scrolling.
- **Native horizontal passthrough** in apps that use side scrolling (video editors, audio/image editors, spreadsheets, code editors, terminals, and web equivalents matched by window title).
- **Game-specific hotbar switching** (for example, `Alt + Mouse Wheel` in **Satisfactory**).

## How It Works

1. A lightweight **KWin 6 script** (`kwin-script/`) listens for `workspace.windowActivated` and sends the active window's `resourceClass`, `resourceName`, and `caption` over the session D-Bus (`org.sidescrollmapper.Daemon`).
2. The **Python `evdev` + `UInput` daemon** (`side-scroll-mapper.py`) grabs the physical mouse, forwards all normal buttons/movement/vertical wheel events untouched, and remaps `REL_HWHEEL` / `REL_HWHEEL_HI_RES` based on the active window's mode.
3. The **PyQt6 GUI** (`side-scroll-gui.py`) displays live status (service state, active mode, grabbed device, current window), lets you start/stop/restart the service, add the last focused app to passthrough in one click, and edit all rules with instant D-Bus reload.

## Requirements

- Linux with **KDE Plasma 6 (Wayland)** (`kwriteconfig6`, `qdbus-qt6`)
- Python 3.10+
- System packages (Fedora package names shown):
  - `python3-evdev`
  - `python3-dbus`
  - `python3-gobject`
  - `python3-pyqt6` (required for the GUI)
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
- `fast_scroll_multiplier`: Vertical scroll multiplier in fast-scroll mode (default `10`).
- `invert_fast_scroll` / `invert_satisfactory`: Flip scroll direction per mode.
- `satisfactory_alt_delay_ms` / `satisfactory_alt_hold_ms`: Timing for `KEY_LEFTALT` press-before-wheel and hold duration.
- `passthrough_classes` / `passthrough_titles`: Case-insensitive substring matches against window class/name and window title.
- `satisfactory_match`: Window class/title matches for Satisfactory mode.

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
