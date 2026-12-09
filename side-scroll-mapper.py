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

MODIFIER_KEYS = [
    ecodes.KEY_LEFTALT,
    ecodes.KEY_LEFTCTRL,
    ecodes.KEY_LEFTSHIFT,
    ecodes.KEY_LEFTMETA,
]

VIRTUAL_KEYS = (
    MODIFIER_KEYS
    + [
        ecodes.KEY_PAGEUP,
        ecodes.KEY_PAGEDOWN,
        ecodes.KEY_HOME,
        ecodes.KEY_END,
        ecodes.KEY_LEFT,
        ecodes.KEY_RIGHT,
        ecodes.KEY_UP,
        ecodes.KEY_DOWN,
        ecodes.KEY_TAB,
        ecodes.KEY_LEFTBRACE,
        ecodes.KEY_RIGHTBRACE,
        ecodes.KEY_MINUS,
        ecodes.KEY_EQUAL,
        ecodes.KEY_PREVIOUSSONG,
        ecodes.KEY_NEXTSONG,
        ecodes.KEY_VOLUMEDOWN,
        ecodes.KEY_VOLUMEUP,
        ecodes.KEY_MUTE,
        ecodes.KEY_PLAYPAUSE,
        ecodes.KEY_INSERT,
        ecodes.KEY_DELETE,
        ecodes.KEY_BACKSPACE,
        ecodes.KEY_ENTER,
        ecodes.KEY_SPACE,
        ecodes.KEY_ESC,
        ecodes.KEY_RIGHTALT,
        ecodes.KEY_RIGHTCTRL,
        ecodes.KEY_RIGHTSHIFT,
        ecodes.KEY_COMMA,
        ecodes.KEY_DOT,
        ecodes.KEY_SLASH,
        ecodes.KEY_SEMICOLON,
        ecodes.KEY_APOSTROPHE,
        ecodes.KEY_BACKSLASH,
        ecodes.KEY_GRAVE,
    ]
    + [getattr(ecodes, f"KEY_F{n}") for n in range(1, 13)]
    + [getattr(ecodes, f"KEY_{d}") for d in range(10)]
    + [getattr(ecodes, f"KEY_{c}") for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZ"]
)

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s [%(levelname)s] %(message)s",
)
log = logging.getLogger("side-scroll-mapper")


def parse_key_combo(spec: str) -> list[int]:
    """Parse 'KEY_LEFTCTRL+KEY_TAB' or 'KEY_PAGEUP' into evdev keycodes."""
    codes: list[int] = []
    for part in str(spec).split("+"):
        token = part.strip().upper()
        if not token:
            continue
        if not token.startswith("KEY_"):
            token = f"KEY_{token}"
        code = getattr(ecodes, token, None)
        if isinstance(code, int):
            codes.append(code)
    return codes


class Config:
    """Loads, migrates, and hot-reloads JSON configuration."""

    def __init__(self, path: Path):
        self.path = path
        self.mtime = 0.0
        self.data: dict = {}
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
                loaded = json.load(fh)
            self._migrate_legacy(loaded)
            self.data = loaded
            self.mtime = st.st_mtime
            log.info("Loaded config from %s", self.path)
        except Exception as exc:
            log.error("Failed to load config %s: %s", self.path, exc)

    @staticmethod
    def _migrate_legacy(data: dict) -> None:
        if "app_rules" not in data and "satisfactory_match" in data:
            sat = data.get("satisfactory_match", {})
            data["app_rules"] = [
                {
                    "name": "Satisfactory",
                    "classes": sat.get("classes", []),
                    "titles": sat.get("titles", []),
                    "action": "modifier_wheel",
                    "modifier": "KEY_LEFTALT",
                    "invert": bool(data.get("invert_satisfactory", False)),
                    "multiplier": 1,
                    "delay_ms": int(data.get("satisfactory_alt_delay_ms", 20)),
                    "hold_ms": int(data.get("satisfactory_alt_hold_ms", 80)),
                    "key_left": "",
                    "key_right": "",
                }
            ]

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

    def _default_scroll_rule(self, hay_class: str, hay_title: str) -> dict:
        for pat in self.data.get("passthrough_classes", []):
            if pat and pat.lower() in hay_class:
                return {"name": "Passthrough", "action": "passthrough"}
        for pat in self.data.get("passthrough_titles", []):
            if pat and pat.lower() in hay_title:
                return {"name": "Passthrough", "action": "passthrough"}
        return {
            "name": "Default",
            "action": "fast_scroll",
            "multiplier": self.fast_scroll_multiplier,
            "invert": self.invert_fast_scroll,
        }

    def match_rule(self, cls: str, name: str, caption: str) -> dict:
        """Return matching rule dict for the active window."""
        hay_class = f"{cls} {name}".lower()
        hay_title = caption.lower()

        for rule in self.data.get("app_rules", []):
            matched = any(
                pat.lower() in hay_class for pat in rule.get("classes", []) if pat
            ) or any(
                pat.lower() in hay_title for pat in rule.get("titles", []) if pat
            )
            if matched:
                if rule.get("action") == "default":
                    base = self._default_scroll_rule(hay_class, hay_title)
                    merged = dict(rule)
                    merged["action"] = base["action"]
                    if "multiplier" in base:
                        merged["multiplier"] = base["multiplier"]
                    if "invert" in base:
                        merged["invert"] = base["invert"]
                    return merged
                return rule

        return self._default_scroll_rule(hay_class, hay_title)


class SideScrollMapper(dbus.service.Object):
    """D-Bus service and evdev/UInput remapper."""

    def __init__(self, bus, config: Config, loop: GLib.MainLoop):
        super().__init__(bus, OBJECT_PATH)
        self.config = config
        self.loop = loop

        self.window_cls = ""
        self.window_name = ""
        self.window_caption = ""
        self.active_rule: dict = self.config.match_rule("", "", "")

        self.dev: InputDevice | None = None
        self.vmouse: UInput | None = None
        self.vkey: UInput | None = None
        self.io_watch_id: int | None = None
        self.reconnect_timer_id: int | None = None

        self.held_modifier: int | None = None
        self.held_button_keys: dict[int, list[int]] = {}
        self.modifier_release_timer_id: int | None = None
        self.pending_wheel_timers: list[int] = []

        self.vkey = UInput(
            {ecodes.EV_KEY: VIRTUAL_KEYS},
            name=VIRTUAL_KEY_NAME,
        )
        self._try_connect()

    def _format_mode(self, rule: dict | None = None) -> str:
        r = rule or self.active_rule
        action = r.get("action", "fast_scroll")
        name = r.get("name", "")
        if name and name not in ("Default", "Passthrough"):
            return f"{name} ({action})"
        return action

    def _update_mode(self) -> None:
        new_rule = self.config.match_rule(
            self.window_cls, self.window_name, self.window_caption
        )
        old_mode = self._format_mode(self.active_rule)
        new_mode = self._format_mode(new_rule)
        if new_mode != old_mode or new_rule != self.active_rule:
            log.info(
                "Mode: %s -> %s (class=%r, name=%r, caption=%r)",
                old_mode,
                new_mode,
                self.window_cls,
                self.window_name,
                self.window_caption,
            )
            if self.held_modifier is not None:
                self._release_modifier()
            self._release_all_button_keys()
            self.active_rule = new_rule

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
        mode = self._format_mode()
        log.info("Reloaded config via D-Bus; active mode=%s", mode)
        return mode

    @dbus.service.method(INTERFACE_NAME, in_signature="", out_signature="s")
    def GetStatus(self) -> str:
        dev_path = self.dev.path if self.dev is not None else "disconnected"
        return (
            f"mode={self._format_mode()} device={dev_path} "
            f"class={self.window_cls!r} name={self.window_name!r} "
            f"caption={self.window_caption!r}"
        )

    @dbus.service.method(INTERFACE_NAME, in_signature="", out_signature="s")
    def GetStatusJson(self) -> str:
        dev_path = self.dev.path if self.dev is not None else "disconnected"
        return json.dumps(
            {
                "mode": self._format_mode(),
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
        self._release_modifier()
        self._release_all_button_keys()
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

    def _release_button_keys(self, btn_code: int) -> None:
        codes = self.held_button_keys.pop(btn_code, [])
        if codes and self.vkey is not None:
            for code in reversed(codes):
                self.vkey.write(ecodes.EV_KEY, code, 0)
            self.vkey.syn()

    def _release_all_button_keys(self) -> None:
        for btn_code in list(self.held_button_keys):
            self._release_button_keys(btn_code)

    def _handle_side_button(self, ev) -> None:
        if ev.value == 2:
            return
        if ev.code == ecodes.BTN_SIDE:
            action = self.active_rule.get("btn_side_action", "passthrough")
            spec = self.active_rule.get("btn_side_key", "")
        else:
            action = self.active_rule.get("btn_extra_action", "passthrough")
            spec = self.active_rule.get("btn_extra_key", "")

        if action == "passthrough":
            self.vmouse.write_event(ev)
            return
        if action == "disabled":
            return
        if action == "key":
            if ev.value == 1:
                self._release_button_keys(ev.code)
                codes = parse_key_combo(spec)
                if codes and self.vkey is not None:
                    for code in codes:
                        self.vkey.write(ecodes.EV_KEY, code, 1)
                    self.vkey.syn()
                    self.held_button_keys[ev.code] = codes
            elif ev.value == 0:
                self._release_button_keys(ev.code)

    def _handle_event(self, ev) -> None:
        if self.vmouse is None:
            return

        if ev.type == ecodes.EV_KEY and ev.code in (ecodes.BTN_SIDE, ecodes.BTN_EXTRA):
            self._handle_side_button(ev)
            return

        if ev.type != ecodes.EV_REL or ev.code not in (
            ecodes.REL_HWHEEL,
            ecodes.REL_HWHEEL_HI_RES,
        ):
            self.vmouse.write_event(ev)
            return

        action = self.active_rule.get("action", "fast_scroll")

        if action == "passthrough":
            self.vmouse.write_event(ev)
            return

        if action == "fast_scroll":
            sign = -1 if self.active_rule.get("invert", False) else 1
            mult = int(self.active_rule.get("multiplier", self.config.fast_scroll_multiplier))
            target_code = (
                ecodes.REL_WHEEL
                if ev.code == ecodes.REL_HWHEEL
                else ecodes.REL_WHEEL_HI_RES
            )
            self.vmouse.write(ecodes.EV_REL, target_code, ev.value * mult * sign)
            return

        if ev.code == ecodes.REL_HWHEEL_HI_RES or ev.value == 0:
            return

        if action == "modifier_wheel":
            val = -ev.value if self.active_rule.get("invert", False) else ev.value
            mod_name = str(self.active_rule.get("modifier", "KEY_LEFTALT")).upper()
            mod_code = getattr(ecodes, mod_name, ecodes.KEY_LEFTALT)
            delay_ms = int(self.active_rule.get("delay_ms", 20))
            hold_ms = int(self.active_rule.get("hold_ms", 80))
            self._trigger_modifier_wheel(mod_code, val, delay_ms, hold_ms)
            return

        if action == "keys":
            spec = (
                self.active_rule.get("key_left", "")
                if ev.value < 0
                else self.active_rule.get("key_right", "")
            )
            self._tap_key_combo(spec)

    def _tap_key_combo(self, spec: str) -> None:
        if self.vkey is None:
            return
        codes = parse_key_combo(spec)
        if not codes:
            return
        for code in codes:
            self.vkey.write(ecodes.EV_KEY, code, 1)
        self.vkey.syn()
        for code in reversed(codes):
            self.vkey.write(ecodes.EV_KEY, code, 0)
        self.vkey.syn()

    def _emit_wheel_tick(self, val: int) -> bool:
        if self.vmouse is not None:
            self.vmouse.write(ecodes.EV_REL, ecodes.REL_WHEEL, val)
            self.vmouse.write(ecodes.EV_REL, ecodes.REL_WHEEL_HI_RES, val * 120)
            self.vmouse.syn()
        return False

    def _trigger_modifier_wheel(
        self, mod_code: int, val: int, delay_ms: int, hold_ms: int
    ) -> None:
        if self.vkey is None:
            return

        if self.held_modifier != mod_code:
            self._release_modifier()
            self.vkey.write(ecodes.EV_KEY, mod_code, 1)
            self.vkey.syn()
            self.held_modifier = mod_code
            tid = GLib.timeout_add(delay_ms, self._on_delayed_wheel, val)
            self.pending_wheel_timers.append(tid)
        else:
            self._emit_wheel_tick(val)

        if self.modifier_release_timer_id is not None:
            GLib.source_remove(self.modifier_release_timer_id)
        self.modifier_release_timer_id = GLib.timeout_add(
            hold_ms,
            self._on_release_modifier_timeout,
        )

    def _on_delayed_wheel(self, val: int) -> bool:
        self._emit_wheel_tick(val)
        return False

    def _on_release_modifier_timeout(self) -> bool:
        self.modifier_release_timer_id = None
        self._release_modifier()
        return False

    def _release_modifier(self) -> None:
        for tid in self.pending_wheel_timers:
            try:
                GLib.source_remove(tid)
            except Exception:
                pass
        self.pending_wheel_timers.clear()

        if self.modifier_release_timer_id is not None:
            try:
                GLib.source_remove(self.modifier_release_timer_id)
            except Exception:
                pass
            self.modifier_release_timer_id = None

        if self.held_modifier is not None and self.vkey is not None:
            self.vkey.write(ecodes.EV_KEY, self.held_modifier, 0)
            self.vkey.syn()
            self.held_modifier = None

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
