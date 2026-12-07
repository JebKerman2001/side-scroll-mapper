#!/usr/bin/env python3
"""Per-application side-scroll mouse remapper for KDE Plasma 6 (Wayland)."""

import json
import logging
import signal
import sys
from pathlib import Path

import dbus
import dbus.mainloop.glib
import dbus.service
import evdev
from evdev import InputDevice, UInput, ecodes
from gi.repository import GLib

CONFIG_PATH = Path.home() / ".config" / "side-scroll-mapper" / "config.json"
BUS_NAME = "org.sidescrollmapper.Daemon"
OBJECT_PATH = "/org/sidescrollmapper/Daemon"
INTERFACE_NAME = "org.sidescrollmapper.Daemon"
VIRTUAL_MOUSE_NAME = "Side Scroll Virtual Mouse"
VIRTUAL_KEY_NAME = "Side Scroll Virtual Keyboard"

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s [%(levelname)s] %(message)s",
)
log = logging.getLogger("side-scroll-mapper")


class Config:
    """Loads and hot-reloads JSON configuration."""

    def __init__(self, path: Path):
        self.path = path
        self.mtime = 0.0
        self.data = {}
        self.reload(force=True)

    def reload(self, force: bool = False) -> None:
        try:
            st = self.path.stat()
        except FileNotFoundError:
            if force:
                log.warning("Config not found at %s; using defaults", self.path)
            return
        if not force and st.st_mtime == self.mtime:
            return
        try:
            with self.path.open("r", encoding="utf-8") as fh:
                self.data = json.load(fh)
            self.mtime = st.st_mtime
            log.info("Loaded config from %s", self.path)
        except Exception as exc:
            log.error("Failed to load config %s: %s", self.path, exc)

    @property
    def vendor_id(self) -> int | None:
        val = str(self.data.get("device_vendor", "")).strip()
        return int(val, 16) if val else None

    @property
    def product_id(self) -> int | None:
        val = str(self.data.get("device_product", "")).strip()
        return int(val, 16) if val else None

    @property
    def fast_scroll_multiplier(self) -> int:
        return int(self.data.get("fast_scroll_multiplier", 10))

    @property
    def invert_fast_scroll(self) -> bool:
        return bool(self.data.get("invert_fast_scroll", False))

    @property
    def invert_satisfactory(self) -> bool:
        return bool(self.data.get("invert_satisfactory", False))

    @property
    def satisfactory_alt_delay_ms(self) -> int:
        return int(self.data.get("satisfactory_alt_delay_ms", 20))

    @property
    def satisfactory_alt_hold_ms(self) -> int:
        return int(self.data.get("satisfactory_alt_hold_ms", 80))

    def classify_window(self, cls: str, name: str, caption: str) -> str:
        """Return 'satisfactory', 'passthrough', or 'fast_scroll'."""
        hay_class = f"{cls} {name}".lower()
        hay_title = caption.lower()

        sat = self.data.get("satisfactory_match", {})
        for pat in sat.get("classes", []):
            if pat.lower() in hay_class:
                return "satisfactory"
        for pat in sat.get("titles", []):
            if pat.lower() in hay_title:
                return "satisfactory"

        for pat in self.data.get("passthrough_classes", []):
            if pat.lower() in hay_class:
                return "passthrough"
        for pat in self.data.get("passthrough_titles", []):
            if pat.lower() in hay_title:
                return "passthrough"

        return "fast_scroll"


class SideScrollMapper(dbus.service.Object):
    """D-Bus service and evdev/UInput remapper."""

    def __init__(self, bus, config: Config, loop: GLib.MainLoop):
        super().__init__(bus, OBJECT_PATH)
        self.config = config
        self.loop = loop

        self.window_cls = ""
        self.window_name = ""
        self.window_caption = ""
        self.mode = "fast_scroll"

        self.dev: InputDevice | None = None
        self.vmouse: UInput | None = None
        self.vkey: UInput | None = None
        self.io_watch_id: int | None = None
        self.reconnect_timer_id: int | None = None

        self.alt_held = False
        self.alt_release_timer_id: int | None = None
        self.pending_wheel_timers: list[int] = []

        self.vkey = UInput(
            {ecodes.EV_KEY: [ecodes.KEY_LEFTALT]},
            name=VIRTUAL_KEY_NAME,
        )
        self._try_connect()

    def _update_mode(self) -> None:
        new_mode = self.config.classify_window(
            self.window_cls, self.window_name, self.window_caption
        )
        if new_mode != self.mode:
            log.info(
                "Mode: %s -> %s (class=%r, name=%r, caption=%r)",
                self.mode,
                new_mode,
                self.window_cls,
                self.window_name,
                self.window_caption,
            )
            if self.mode == "satisfactory" and new_mode != "satisfactory":
                self._release_alt()
            self.mode = new_mode

    @dbus.service.method(INTERFACE_NAME, in_signature="sss", out_signature="")
    def ActiveWindowChanged(self, cls: str, name: str, caption: str) -> None:
        self.config.reload()
        self.window_cls = str(cls)
        self.window_name = str(name)
        self.window_caption = str(caption)
        self._update_mode()

    @dbus.service.method(INTERFACE_NAME, in_signature="", out_signature="s")
    def ReloadConfig(self) -> str:
        self.config.reload(force=True)
        self._update_mode()
        log.info("Reloaded config via D-Bus; active mode=%s", self.mode)
        return self.mode

    @dbus.service.method(INTERFACE_NAME, in_signature="", out_signature="s")
    def GetStatus(self) -> str:
        dev_path = self.dev.path if self.dev is not None else "disconnected"
        return (
            f"mode={self.mode} device={dev_path} "
            f"class={self.window_cls!r} name={self.window_name!r} "
            f"caption={self.window_caption!r}"
        )

    @dbus.service.method(INTERFACE_NAME, in_signature="", out_signature="s")
    def GetStatusJson(self) -> str:
        dev_path = self.dev.path if self.dev is not None else "disconnected"
        return json.dumps(
            {
                "mode": self.mode,
                "device": dev_path,
                "class": self.window_cls,
                "name": self.window_name,
                "caption": self.window_caption,
            }
        )

    def _find_device(self) -> InputDevice | None:
        vendor = self.config.vendor_id
        product = self.config.product_id
        for path in sorted(evdev.list_devices()):
            try:
                cand = InputDevice(path)
                if cand.name == VIRTUAL_MOUSE_NAME:
                    cand.close()
                    continue
                if vendor is not None and cand.info.vendor != vendor:
                    cand.close()
                    continue
                if product is not None and cand.info.product != product:
                    cand.close()
                    continue
                rel_caps = cand.capabilities().get(ecodes.EV_REL, [])
                if ecodes.REL_HWHEEL in rel_caps:
                    return cand
                cand.close()
            except Exception:
                continue
        return None

    def _try_connect(self) -> bool:
        if self.dev is not None:
            self.reconnect_timer_id = None
            return False

        cand = self._find_device()
        if cand is None:
            if self.reconnect_timer_id is None:
                self.reconnect_timer_id = GLib.timeout_add_seconds(2, self._try_connect)
            return True

        try:
            cand.grab()
            self.vmouse = UInput.from_device(cand, name=VIRTUAL_MOUSE_NAME)
            self.dev = cand
            self.io_watch_id = GLib.io_add_watch(
                cand.fd,
                GLib.IO_IN | GLib.IO_HUP | GLib.IO_ERR,
                self._on_device_io,
            )
            log.info(
                "Grabbed mouse %s (%s, %04x:%04x)",
                cand.path,
                cand.name,
                cand.info.vendor,
                cand.info.product,
            )
            self.reconnect_timer_id = None
            return False
        except Exception as exc:
            log.error("Failed to grab %s: %s", cand.path, exc)
            try:
                cand.close()
            except Exception:
                pass
            self._cleanup_mouse()
            if self.reconnect_timer_id is None:
                self.reconnect_timer_id = GLib.timeout_add_seconds(2, self._try_connect)
            return True

    def _cleanup_mouse(self) -> None:
        self._release_alt()
        if self.io_watch_id is not None:
            GLib.source_remove(self.io_watch_id)
            self.io_watch_id = None
        if self.dev is not None:
            try:
                self.dev.ungrab()
            except Exception:
                pass
            try:
                self.dev.close()
            except Exception:
                pass
            self.dev = None
        if self.vmouse is not None:
            try:
                self.vmouse.close()
            except Exception:
                pass
            self.vmouse = None

    def _on_device_io(self, _fd: int, condition: int) -> bool:
        if condition & (GLib.IO_HUP | GLib.IO_ERR):
            log.warning("Mouse disconnected; scheduling reconnect")
            self._cleanup_mouse()
            self.reconnect_timer_id = GLib.timeout_add_seconds(2, self._try_connect)
            return False

        if self.dev is None:
            return False

        try:
            for ev in self.dev.read():
                self._handle_event(ev)
        except BlockingIOError:
            pass
        except OSError as exc:
            log.warning("Mouse read error (%s); scheduling reconnect", exc)
            self._cleanup_mouse()
            self.reconnect_timer_id = GLib.timeout_add_seconds(2, self._try_connect)
            return False
        return True

    def _handle_event(self, ev) -> None:
        if self.vmouse is None:
            return

        if ev.type != ecodes.EV_REL or ev.code not in (
            ecodes.REL_HWHEEL,
            ecodes.REL_HWHEEL_HI_RES,
        ):
            self.vmouse.write_event(ev)
            return

        if self.mode == "passthrough":
            self.vmouse.write_event(ev)
            return

        if self.mode == "fast_scroll":
            sign = -1 if self.config.invert_fast_scroll else 1
            mult = self.config.fast_scroll_multiplier
            target_code = (
                ecodes.REL_WHEEL
                if ev.code == ecodes.REL_HWHEEL
                else ecodes.REL_WHEEL_HI_RES
            )
            self.vmouse.write(ecodes.EV_REL, target_code, ev.value * mult * sign)
            return

        # Satisfactory mode: Alt + Mouse Wheel
        if ev.code == ecodes.REL_HWHEEL_HI_RES or ev.value == 0:
            return

        val = -ev.value if self.config.invert_satisfactory else ev.value
        self._trigger_satisfactory_wheel(val)

    def _emit_wheel_tick(self, val: int) -> bool:
        if self.vmouse is not None:
            self.vmouse.write(ecodes.EV_REL, ecodes.REL_WHEEL, val)
            self.vmouse.write(ecodes.EV_REL, ecodes.REL_WHEEL_HI_RES, val * 120)
            self.vmouse.syn()
        return False

    def _trigger_satisfactory_wheel(self, val: int) -> None:
        if self.vkey is None:
            return

        if not self.alt_held:
            self.vkey.write(ecodes.EV_KEY, ecodes.KEY_LEFTALT, 1)
            self.vkey.syn()
            self.alt_held = True
            tid = GLib.timeout_add(
                self.config.satisfactory_alt_delay_ms,
                self._on_delayed_wheel,
                val,
            )
            self.pending_wheel_timers.append(tid)
        else:
            self._emit_wheel_tick(val)

        if self.alt_release_timer_id is not None:
            GLib.source_remove(self.alt_release_timer_id)
        self.alt_release_timer_id = GLib.timeout_add(
            self.config.satisfactory_alt_hold_ms,
            self._on_release_alt_timeout,
        )

    def _on_delayed_wheel(self, val: int) -> bool:
        self._emit_wheel_tick(val)
        return False

    def _on_release_alt_timeout(self) -> bool:
        self.alt_release_timer_id = None
        self._release_alt()
        return False

    def _release_alt(self) -> None:
        for tid in self.pending_wheel_timers:
            try:
                GLib.source_remove(tid)
            except Exception:
                pass
        self.pending_wheel_timers.clear()

        if self.alt_release_timer_id is not None:
            try:
                GLib.source_remove(self.alt_release_timer_id)
            except Exception:
                pass
            self.alt_release_timer_id = None

        if self.alt_held and self.vkey is not None:
            self.vkey.write(ecodes.EV_KEY, ecodes.KEY_LEFTALT, 0)
            self.vkey.syn()
            self.alt_held = False

    def shutdown(self) -> None:
        log.info("Shutting down side-scroll-mapper")
        if self.reconnect_timer_id is not None:
            GLib.source_remove(self.reconnect_timer_id)
            self.reconnect_timer_id = None
        self._cleanup_mouse()
        if self.vkey is not None:
            try:
                self.vkey.close()
            except Exception:
                pass
            self.vkey = None


def main() -> int:
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    _bus_name = dbus.service.BusName(BUS_NAME, bus)

    config = Config(CONFIG_PATH)
    loop = GLib.MainLoop()
    mapper = SideScrollMapper(bus, config, loop)

    def handle_signal(_signum, _frame):
        GLib.idle_add(lambda: (mapper.shutdown(), loop.quit(), False)[2])

    signal.signal(signal.SIGTERM, handle_signal)
    signal.signal(signal.SIGINT, handle_signal)

    try:
        loop.run()
    finally:
        mapper.shutdown()
    return 0


if __name__ == "__main__":
    sys.exit(main())
