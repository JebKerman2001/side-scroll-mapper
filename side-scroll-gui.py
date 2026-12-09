#!/usr/bin/env python3
"""PyQt6 GUI for configuring and monitoring side-scroll-mapper."""

import configparser
import json
import site
import subprocess
import sys
from pathlib import Path

# Prefer distro-packaged PyQt6 so Qt6 uses the native KDE Plasma 6 platform theme.
for _sp in reversed(site.getsitepackages()):
    if (Path(_sp) / "PyQt6").is_dir():
        if _sp in sys.path:
            sys.path.remove(_sp)
        sys.path.insert(0, _sp)

import dbus
from PyQt6.QtCore import Qt, QTimer
from PyQt6.QtWidgets import (
    QAbstractItemView,
    QApplication,
    QCheckBox,
    QComboBox,
    QDialog,
    QDialogButtonBox,
    QFormLayout,
    QGroupBox,
    QHBoxLayout,
    QHeaderView,
    QLabel,
    QLineEdit,
    QListWidget,
    QMainWindow,
    QMessageBox,
    QPushButton,
    QSpinBox,
    QStackedWidget,
    QTableWidget,
    QTableWidgetItem,
    QTabWidget,
    QVBoxLayout,
    QWidget,
)

CONFIG_PATH = Path.home() / ".config" / "side-scroll-mapper" / "config.json"
SERVICE_NAME = "side-scroll-mapper.service"
BUS_NAME = "org.sidescrollmapper.Daemon"
OBJECT_PATH = "/org/sidescrollmapper/Daemon"
INTERFACE_NAME = "org.sidescrollmapper.Daemon"

ACTIONS = [
    ("modifier_wheel", "Modifier + Mouse Wheel"),
    ("fast_scroll", "Fast Vertical Scroll"),
    ("keys", "Key Press (Left / Right)"),
    ("passthrough", "Native Side Scroll"),
    ("default", "Default (Keep normal scroll)"),
]

SIDE_BUTTON_ACTIONS = [
    ("passthrough", "Passthrough (KDE / App default)"),
    ("key", "Key / Combo"),
    ("disabled", "Disabled"),
]

MODIFIERS = [
    ("KEY_LEFTALT", "Alt (Left)"),
    ("KEY_LEFTCTRL", "Ctrl (Left)"),
    ("KEY_LEFTSHIFT", "Shift (Left)"),
    ("KEY_LEFTMETA", "Super / Meta (Left)"),
]


def _migrate_legacy_config(data: dict) -> dict:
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
    return data


def _read_kde_button_rebinds() -> str:
    """Read KDE System Settings [ButtonRebinds][Mouse] without modifying it."""
    path = Path.home() / ".config" / "kcminputrc"
    if not path.is_file():
        return "None detected (all side buttons follow app defaults)"
    cp = configparser.ConfigParser(interpolation=None, strict=False)
    try:
        cp.read(path, encoding="utf-8")
    except Exception:
        return "Unavailable"
    if not cp.has_section("ButtonRebinds][Mouse"):
        return "None detected (all side buttons follow app defaults)"
    items = dict(cp.items("ButtonRebinds][Mouse"))
    b1 = items.get("extrabutton1", "")
    b2 = items.get("extrabutton2", "")
    parts = []
    if b1:
        parts.append(f"Back={b1}")
    if b2:
        parts.append(f"Forward={b2}")
    if not parts:
        return "None detected"
    return f"{', '.join(parts)} (Passthrough preserves these; overrides suppress raw button)"


def _format_rule_details(rule: dict) -> str:
    action = rule.get("action", "fast_scroll")
    inv = " (inverted)" if rule.get("invert") else ""
    if action == "modifier_wheel":
        mod = rule.get("modifier", "KEY_LEFTALT").replace("KEY_LEFT", "")
        scroll_desc = f"{mod.title()} + Wheel{inv}"
    elif action == "fast_scroll":
        scroll_desc = f"{rule.get('multiplier', 10)}x vertical{inv}"
    elif action == "keys":
        left = rule.get("key_left", "") or "-"
        right = rule.get("key_right", "") or "-"
        scroll_desc = f"{left} / {right}"
    elif action == "default":
        scroll_desc = "Default scroll"
    else:
        scroll_desc = "Native horizontal scroll"

    btn_parts = []
    for key_prefix, label in (("btn_side", "Back"), ("btn_extra", "Fwd")):
        b_act = rule.get(f"{key_prefix}_action", "passthrough")
        if b_act == "key":
            btn_parts.append(f"{label}: {rule.get(f'{key_prefix}_key', '') or '?'}")
        elif b_act == "disabled":
            btn_parts.append(f"{label}: Disabled")
    if btn_parts:
        return f"{scroll_desc} | {', '.join(btn_parts)}"
    return scroll_desc


class PatternListWidget(QWidget):
    """Editable list of substring patterns with Add / Remove controls."""

    def __init__(self, placeholder: str, parent: QWidget | None = None):
        super().__init__(parent)
        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)

        self.list_widget = QListWidget()
        self.list_widget.setSelectionMode(QListWidget.SelectionMode.ExtendedSelection)
        layout.addWidget(self.list_widget)

        controls = QHBoxLayout()
        self.input_edit = QLineEdit()
        self.input_edit.setPlaceholderText(placeholder)
        self.input_edit.returnPressed.connect(self.add_from_input)
        controls.addWidget(self.input_edit)

        add_btn = QPushButton("Add")
        add_btn.clicked.connect(self.add_from_input)
        controls.addWidget(add_btn)

        remove_btn = QPushButton("Remove Selected")
        remove_btn.clicked.connect(self.remove_selected)
        controls.addWidget(remove_btn)

        layout.addLayout(controls)

    def set_items(self, items: list[str]) -> None:
        self.list_widget.clear()
        for item in sorted({str(x).strip() for x in items if str(x).strip()}, key=str.lower):
            self.list_widget.addItem(item)

    def items(self) -> list[str]:
        return [
            self.list_widget.item(i).text().strip()
            for i in range(self.list_widget.count())
            if self.list_widget.item(i).text().strip()
        ]

    def add_item(self, value: str) -> bool:
        cleaned = value.strip()
        if not cleaned:
            return False
        existing = {x.lower() for x in self.items()}
        if cleaned.lower() in existing:
            return False
        self.list_widget.addItem(cleaned)
        self.list_widget.sortItems(Qt.SortOrder.AscendingOrder)
        return True

    def add_from_input(self) -> None:
        if self.add_item(self.input_edit.text()):
            self.input_edit.clear()

    def remove_selected(self) -> None:
        for item in self.list_widget.selectedItems():
            self.list_widget.takeItem(self.list_widget.row(item))


class RuleEditorDialog(QDialog):
    """Dialog to create or edit a per-app side-scroll profile."""

    def __init__(self, rule: dict | None = None, parent: QWidget | None = None):
        super().__init__(parent)
        self.setWindowTitle("App Profile")
        self.resize(500, 480)

        data = rule or {
            "name": "",
            "classes": [],
            "titles": [],
            "action": "modifier_wheel",
            "modifier": "KEY_LEFTALT",
            "invert": False,
            "multiplier": 10,
            "delay_ms": 20,
            "hold_ms": 80,
            "key_left": "",
            "key_right": "",
            "btn_side_action": "passthrough",
            "btn_side_key": "",
            "btn_extra_action": "passthrough",
            "btn_extra_key": "",
        }

        layout = QVBoxLayout(self)
        form = QFormLayout()

        self.name_edit = QLineEdit(data.get("name", ""))
        self.name_edit.setPlaceholderText("e.g. Satisfactory, Firefox, Blender")
        form.addRow("Profile Name:", self.name_edit)

        self.classes_edit = QLineEdit(", ".join(data.get("classes", [])))
        self.classes_edit.setPlaceholderText("Comma-separated classes (e.g. steam_app_526870)")
        form.addRow("Window Classes:", self.classes_edit)

        self.titles_edit = QLineEdit(", ".join(data.get("titles", [])))
        self.titles_edit.setPlaceholderText("Comma-separated title substrings (optional)")
        form.addRow("Window Titles:", self.titles_edit)

        self.action_combo = QComboBox()
        for key, label in ACTIONS:
            self.action_combo.addItem(label, key)
        idx = self.action_combo.findData(data.get("action", "modifier_wheel"))
        self.action_combo.setCurrentIndex(max(0, idx))
        form.addRow("Action:", self.action_combo)

        layout.addLayout(form)

        self.stack = QStackedWidget()
        layout.addWidget(self.stack)

        # Page 0: modifier_wheel
        mod_page = QWidget()
        mod_form = QFormLayout(mod_page)
        self.mod_combo = QComboBox()
        for key, label in MODIFIERS:
            self.mod_combo.addItem(label, key)
        midx = self.mod_combo.findData(data.get("modifier", "KEY_LEFTALT"))
        self.mod_combo.setCurrentIndex(max(0, midx))
        mod_form.addRow("Modifier Key:", self.mod_combo)

        self.mod_delay_spin = QSpinBox()
        self.mod_delay_spin.setRange(0, 200)
        self.mod_delay_spin.setSuffix(" ms")
        self.mod_delay_spin.setValue(int(data.get("delay_ms", 20)))
        mod_form.addRow("Press Delay:", self.mod_delay_spin)

        self.mod_hold_spin = QSpinBox()
        self.mod_hold_spin.setRange(20, 500)
        self.mod_hold_spin.setSuffix(" ms")
        self.mod_hold_spin.setValue(int(data.get("hold_ms", 80)))
        mod_form.addRow("Release Hold:", self.mod_hold_spin)

        self.mod_invert_cb = QCheckBox("Invert wheel direction")
        self.mod_invert_cb.setChecked(bool(data.get("invert", False)))
        mod_form.addRow("", self.mod_invert_cb)
        self.stack.addWidget(mod_page)

        # Page 1: fast_scroll
        fast_page = QWidget()
        fast_form = QFormLayout(fast_page)
        self.fast_mult_spin = QSpinBox()
        self.fast_mult_spin.setRange(1, 50)
        self.fast_mult_spin.setValue(int(data.get("multiplier", 10)))
        fast_form.addRow("Scroll Multiplier:", self.fast_mult_spin)

        self.fast_invert_cb = QCheckBox("Invert scroll direction")
        self.fast_invert_cb.setChecked(bool(data.get("invert", False)))
        fast_form.addRow("", self.fast_invert_cb)
        self.stack.addWidget(fast_page)

        # Page 2: keys
        keys_page = QWidget()
        keys_form = QFormLayout(keys_page)
        self.key_left_edit = QLineEdit(data.get("key_left", ""))
        self.key_left_edit.setPlaceholderText("e.g. KEY_PAGEUP or KEY_LEFTCTRL+KEY_TAB")
        keys_form.addRow("Scroll Left Key:", self.key_left_edit)

        self.key_right_edit = QLineEdit(data.get("key_right", ""))
        self.key_right_edit.setPlaceholderText("e.g. KEY_PAGEDOWN or KEY_LEFTCTRL+KEY_LEFTSHIFT+KEY_TAB")
        keys_form.addRow("Scroll Right Key:", self.key_right_edit)
        self.stack.addWidget(keys_page)

        # Page 3: passthrough
        pass_page = QWidget()
        pass_layout = QVBoxLayout(pass_page)
        pass_layout.addWidget(QLabel("Forwards native horizontal scroll events unchanged."))
        pass_layout.addStretch()
        self.stack.addWidget(pass_page)

        # Page 4: default
        def_page = QWidget()
        def_layout = QVBoxLayout(def_page)
        def_layout.addWidget(QLabel("Uses normal default/passthrough side-scroll behavior (ideal for side-button-only profiles)."))
        def_layout.addStretch()
        self.stack.addWidget(def_page)

        self.action_combo.currentIndexChanged.connect(self.stack.setCurrentIndex)
        self.stack.setCurrentIndex(self.action_combo.currentIndex())

        # Side Buttons group
        btn_group = QGroupBox("Side Buttons (Optional Per-App Override)")
        btn_form = QFormLayout(btn_group)
        self.btn_side_combo, self.btn_side_edit = self._build_side_button_row(
            data.get("btn_side_action", "passthrough"),
            data.get("btn_side_key", ""),
        )
        btn_row_w1 = QWidget()
        btn_row_l1 = QHBoxLayout(btn_row_w1)
        btn_row_l1.setContentsMargins(0, 0, 0, 0)
        btn_row_l1.addWidget(self.btn_side_combo)
        btn_row_l1.addWidget(self.btn_side_edit)
        btn_form.addRow("Back (BTN_SIDE):", btn_row_w1)

        self.btn_extra_combo, self.btn_extra_edit = self._build_side_button_row(
            data.get("btn_extra_action", "passthrough"),
            data.get("btn_extra_key", ""),
        )
        btn_row_w2 = QWidget()
        btn_row_l2 = QHBoxLayout(btn_row_w2)
        btn_row_l2.setContentsMargins(0, 0, 0, 0)
        btn_row_l2.addWidget(self.btn_extra_combo)
        btn_row_l2.addWidget(self.btn_extra_edit)
        btn_form.addRow("Forward (BTN_EXTRA):", btn_row_w2)

        layout.addWidget(btn_group)

        buttons = QDialogButtonBox(
            QDialogButtonBox.StandardButton.Ok | QDialogButtonBox.StandardButton.Cancel
        )
        buttons.accepted.connect(self._on_accept)
        buttons.rejected.connect(self.reject)
        layout.addWidget(buttons)

    @staticmethod
    def _build_side_button_row(action_val: str, key_val: str) -> tuple[QComboBox, QLineEdit]:
        combo = QComboBox()
        for key, label in SIDE_BUTTON_ACTIONS:
            combo.addItem(label, key)
        idx = combo.findData(action_val)
        combo.setCurrentIndex(max(0, idx))

        edit = QLineEdit(key_val)
        edit.setPlaceholderText("e.g. KEY_F1 or KEY_LEFTCTRL+KEY_Z")
        edit.setEnabled(combo.currentData() == "key")
        combo.currentIndexChanged.connect(
            lambda _i, c=combo, e=edit: e.setEnabled(c.currentData() == "key")
        )
        return combo, edit

    def _on_accept(self) -> None:
        if not self.name_edit.text().strip():
            QMessageBox.warning(self, "Validation", "Profile Name cannot be empty.")
            return
        if not self.classes_edit.text().strip() and not self.titles_edit.text().strip():
            QMessageBox.warning(
                self, "Validation", "Enter at least one Window Class or Window Title."
            )
            return
        self.accept()

    def get_rule(self) -> dict:
        action = self.action_combo.currentData()
        invert = (
            self.mod_invert_cb.isChecked()
            if action == "modifier_wheel"
            else self.fast_invert_cb.isChecked()
        )
        return {
            "name": self.name_edit.text().strip(),
            "classes": [x.strip() for x in self.classes_edit.text().split(",") if x.strip()],
            "titles": [x.strip() for x in self.titles_edit.text().split(",") if x.strip()],
            "action": action,
            "modifier": self.mod_combo.currentData(),
            "invert": invert,
            "multiplier": self.fast_mult_spin.value(),
            "delay_ms": self.mod_delay_spin.value(),
            "hold_ms": self.mod_hold_spin.value(),
            "key_left": self.key_left_edit.text().strip(),
            "key_right": self.key_right_edit.text().strip(),
            "btn_side_action": self.btn_side_combo.currentData(),
            "btn_side_key": self.btn_side_edit.text().strip(),
            "btn_extra_action": self.btn_extra_combo.currentData(),
            "btn_extra_key": self.btn_extra_edit.text().strip(),
        }


class SideScrollWindow(QMainWindow):
    """Main configuration and live-status window."""

    def __init__(self):
        super().__init__()
        self.setWindowTitle("Side Scroll Mapper")
        self.resize(680, 720)

        self.config_data: dict = {}
        self.app_rules: list[dict] = []
        self.last_external_class = ""
        self.bus = dbus.SessionBus()

        central = QWidget()
        self.setCentralWidget(central)
        root = QVBoxLayout(central)

        root.addWidget(self._build_status_group())
        root.addWidget(self._build_default_group())
        root.addWidget(self._build_tabs(), stretch=1)
        root.addLayout(self._build_action_bar())

        self.load_config()
        self.refresh_status()

        self.poll_timer = QTimer(self)
        self.poll_timer.timeout.connect(self.refresh_status)
        self.poll_timer.start(1000)

    def _build_status_group(self) -> QGroupBox:
        group = QGroupBox("Live Status & Service")
        layout = QVBoxLayout(group)

        form = QFormLayout()
        self.service_label = QLabel("unknown")
        self.mode_label = QLabel("unknown")
        self.device_label = QLabel("unknown")
        self.window_label = QLabel("-")
        self.window_label.setWordWrap(True)
        self.kde_rebinds_label = QLabel(_read_kde_button_rebinds())
        self.kde_rebinds_label.setWordWrap(True)

        form.addRow("Service:", self.service_label)
        form.addRow("Active Mode:", self.mode_label)
        form.addRow("Mouse Device:", self.device_label)
        form.addRow("Active Window:", self.window_label)
        form.addRow("KDE Settings:", self.kde_rebinds_label)
        layout.addLayout(form)

        btn_row = QHBoxLayout()
        for label, action in (("Start", "start"), ("Stop", "stop"), ("Restart", "restart")):
            btn = QPushButton(label)
            btn.clicked.connect(lambda _checked, act=action: self._run_systemctl(act))
            btn_row.addWidget(btn)

        self.add_last_profile_btn = QPushButton("Add Last App Profile...")
        self.add_last_profile_btn.setEnabled(False)
        self.add_last_profile_btn.clicked.connect(self._add_last_app_profile)
        btn_row.addWidget(self.add_last_profile_btn)

        self.add_last_pass_btn = QPushButton("Add Last App to Passthrough")
        self.add_last_pass_btn.setEnabled(False)
        self.add_last_pass_btn.clicked.connect(self._add_last_app_passthrough)
        btn_row.addWidget(self.add_last_pass_btn)

        layout.addLayout(btn_row)
        return group

    def _build_default_group(self) -> QGroupBox:
        group = QGroupBox("Default Fast Scroll (All Other Apps)")
        form = QFormLayout(group)

        self.multiplier_spin = QSpinBox()
        self.multiplier_spin.setRange(1, 50)
        form.addRow("Fast scroll multiplier:", self.multiplier_spin)

        self.invert_fast_cb = QCheckBox("Invert fast scroll direction")
        form.addRow("", self.invert_fast_cb)

        return group

    def _build_tabs(self) -> QTabWidget:
        tabs = QTabWidget()

        # Tab 1: Unified App Profiles
        profiles_tab = QWidget()
        p_layout = QVBoxLayout(profiles_tab)

        self.rules_table = QTableWidget(0, 4)
        self.rules_table.setHorizontalHeaderLabels(["Profile", "Match", "Action", "Details"])
        self.rules_table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.rules_table.setSelectionMode(QAbstractItemView.SelectionMode.SingleSelection)
        self.rules_table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.rules_table.horizontalHeader().setSectionResizeMode(QHeaderView.ResizeMode.Stretch)
        self.rules_table.doubleClicked.connect(self._edit_selected_rule)
        p_layout.addWidget(self.rules_table)

        p_btns = QHBoxLayout()
        for text, slot in (
            ("Add Profile", self._add_rule),
            ("Edit Profile", self._edit_selected_rule),
            ("Remove Profile", self._remove_selected_rule),
            ("Move Up", lambda: self._move_selected_rule(-1)),
            ("Move Down", lambda: self._move_selected_rule(1)),
        ):
            btn = QPushButton(text)
            btn.clicked.connect(slot)
            p_btns.addWidget(btn)
        p_layout.addLayout(p_btns)
        tabs.addTab(profiles_tab, "App Profiles")

        # Tab 2: Passthrough Apps (Native Horizontal Scroll)
        pass_tab = QWidget()
        pass_layout = QVBoxLayout(pass_tab)
        pass_layout.addWidget(QLabel("Window Classes (native horizontal scroll):"))
        self.passthrough_classes_list = PatternListWidget("Window class (e.g. kdenlive, code)")
        pass_layout.addWidget(self.passthrough_classes_list)

        pass_layout.addWidget(QLabel("Window Titles / Web Apps (native horizontal scroll):"))
        self.passthrough_titles_list = PatternListWidget("Title substring (e.g. google sheets)")
        pass_layout.addWidget(self.passthrough_titles_list)
        tabs.addTab(pass_tab, "Passthrough Apps")

        return tabs

    def _build_action_bar(self) -> QHBoxLayout:
        row = QHBoxLayout()
        row.addStretch()

        revert_btn = QPushButton("Revert")
        revert_btn.clicked.connect(self.load_config)
        row.addWidget(revert_btn)

        save_btn = QPushButton("Save & Apply")
        save_btn.setDefault(True)
        save_btn.clicked.connect(self.save_and_apply)
        row.addWidget(save_btn)

        return row

    def _refresh_rules_table(self) -> None:
        action_labels = dict(ACTIONS)
        self.rules_table.setRowCount(len(self.app_rules))
        for row, rule in enumerate(self.app_rules):
            matches = ", ".join(rule.get("classes", []) + rule.get("titles", []))
            action = rule.get("action", "fast_scroll")
            cells = [
                rule.get("name", ""),
                matches,
                action_labels.get(action, action),
                _format_rule_details(rule),
            ]
            for col, text in enumerate(cells):
                self.rules_table.setItem(row, col, QTableWidgetItem(text))

    def _add_rule(self, preset: dict | None = None) -> None:
        dlg = RuleEditorDialog(preset, self)
        if dlg.exec() == QDialog.DialogCode.Accepted:
            self.app_rules.append(dlg.get_rule())
            self._refresh_rules_table()
            self.statusBar().showMessage("Profile added - click Save & Apply to activate", 4000)

    def _edit_selected_rule(self) -> None:
        row = self.rules_table.currentRow()
        if row < 0 or row >= len(self.app_rules):
            return
        dlg = RuleEditorDialog(self.app_rules[row], self)
        if dlg.exec() == QDialog.DialogCode.Accepted:
            self.app_rules[row] = dlg.get_rule()
            self._refresh_rules_table()
            self.rules_table.selectRow(row)
            self.statusBar().showMessage("Profile updated - click Save & Apply to activate", 4000)

    def _remove_selected_rule(self) -> None:
        row = self.rules_table.currentRow()
        if row < 0 or row >= len(self.app_rules):
            return
        del self.app_rules[row]
        self._refresh_rules_table()

    def _move_selected_rule(self, delta: int) -> None:
        row = self.rules_table.currentRow()
        target = row + delta
        if row < 0 or target < 0 or target >= len(self.app_rules):
            return
        self.app_rules[row], self.app_rules[target] = (
            self.app_rules[target],
            self.app_rules[row],
        )
        self._refresh_rules_table()
        self.rules_table.selectRow(target)

    def _get_dbus_proxy(self):
        obj = self.bus.get_object(BUS_NAME, OBJECT_PATH)
        return dbus.Interface(obj, INTERFACE_NAME)

    def _run_systemctl(self, action: str) -> None:
        res = subprocess.run(
            ["systemctl", "--user", action, SERVICE_NAME],
            capture_output=True,
            text=True,
        )
        if res.returncode != 0:
            QMessageBox.warning(
                self,
                "Service Error",
                f"systemctl --user {action} failed:\n{res.stderr.strip()}",
            )
        else:
            self.statusBar().showMessage(f"Service {action} completed", 3000)
        self.refresh_status()

    def _add_last_app_profile(self) -> None:
        if not self.last_external_class:
            return
        preset = {
            "name": self.last_external_class,
            "classes": [self.last_external_class],
            "titles": [],
            "action": "modifier_wheel",
            "modifier": "KEY_LEFTALT",
            "invert": False,
            "multiplier": 10,
            "delay_ms": 20,
            "hold_ms": 80,
            "key_left": "",
            "key_right": "",
        }
        self._add_rule(preset)

    def _add_last_app_passthrough(self) -> None:
        if not self.last_external_class:
            return
        added = self.passthrough_classes_list.add_item(self.last_external_class)
        if added:
            self.statusBar().showMessage(
                f"Added '{self.last_external_class}' - click Save & Apply to activate",
                4000,
            )
        else:
            self.statusBar().showMessage(
                f"'{self.last_external_class}' is already in Passthrough Apps",
                3000,
            )

    def refresh_status(self) -> None:
        svc_res = subprocess.run(
            ["systemctl", "--user", "is-active", SERVICE_NAME],
            capture_output=True,
            text=True,
        )
        svc_state = svc_res.stdout.strip() or svc_res.stderr.strip() or "unknown"
        self.service_label.setText(svc_state)

        try:
            proxy = self._get_dbus_proxy()
            data = json.loads(str(proxy.GetStatusJson()))
            self.mode_label.setText(data.get("mode", "unknown"))
            self.device_label.setText(data.get("device", "disconnected"))
            cls = data.get("class", "")
            caption = data.get("caption", "")
            self.window_label.setText(f"{cls or '-'}  |  {caption or '-'}")

            low_cls = cls.lower()
            if cls and "side-scroll-gui" not in low_cls and "side-scroll-mapper" not in low_cls:
                self.last_external_class = cls
                self.add_last_profile_btn.setText(f"Add '{cls}' Profile...")
                self.add_last_profile_btn.setEnabled(True)
                self.add_last_pass_btn.setText(f"Add '{cls}' to Passthrough")
                self.add_last_pass_btn.setEnabled(True)
        except Exception:
            self.mode_label.setText("unavailable")
            self.device_label.setText("-")
            self.window_label.setText("-")

    def load_config(self) -> None:
        try:
            with CONFIG_PATH.open("r", encoding="utf-8") as fh:
                self.config_data = _migrate_legacy_config(json.load(fh))
        except Exception as exc:
            QMessageBox.critical(self, "Load Error", f"Failed to read {CONFIG_PATH}:\n{exc}")
            return

        self.multiplier_spin.setValue(int(self.config_data.get("fast_scroll_multiplier", 10)))
        self.invert_fast_cb.setChecked(bool(self.config_data.get("invert_fast_scroll", False)))

        self.app_rules = [dict(r) for r in self.config_data.get("app_rules", [])]
        self._refresh_rules_table()

        self.passthrough_classes_list.set_items(self.config_data.get("passthrough_classes", []))
        self.passthrough_titles_list.set_items(self.config_data.get("passthrough_titles", []))
        self.statusBar().showMessage("Loaded configuration", 2500)

    def save_and_apply(self) -> None:
        updated = {
            "device_vendor": self.config_data.get("device_vendor", ""),
            "device_product": self.config_data.get("device_product", ""),
            "fast_scroll_multiplier": self.multiplier_spin.value(),
            "invert_fast_scroll": self.invert_fast_cb.isChecked(),
            "app_rules": self.app_rules,
            "passthrough_classes": self.passthrough_classes_list.items(),
            "passthrough_titles": self.passthrough_titles_list.items(),
        }

        try:
            CONFIG_PATH.parent.mkdir(parents=True, exist_ok=True)
            with CONFIG_PATH.open("w", encoding="utf-8") as fh:
                json.dump(updated, fh, indent=2)
                fh.write("\n")
            self.config_data = updated
        except Exception as exc:
            QMessageBox.critical(self, "Save Error", f"Failed to write {CONFIG_PATH}:\n{exc}")
            return

        try:
            proxy = self._get_dbus_proxy()
            mode = str(proxy.ReloadConfig())
            self.statusBar().showMessage(f"Saved and applied (mode: {mode})", 4000)
        except Exception:
            self.statusBar().showMessage("Saved config (daemon not running)", 4000)
        self.refresh_status()


def main() -> int:
    app = QApplication(sys.argv)
    app.setApplicationName("side-scroll-gui")
    app.setDesktopFileName("side-scroll-mapper")

    win = SideScrollWindow()
    win.show()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
