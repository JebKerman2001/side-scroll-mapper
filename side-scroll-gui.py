#!/usr/bin/env python3
"""PyQt6 GUI for configuring and monitoring side-scroll-mapper."""

import json
import subprocess
import sys
from pathlib import Path

import dbus
from PyQt6.QtCore import Qt, QTimer
from PyQt6.QtWidgets import (
    QApplication,
    QCheckBox,
    QFormLayout,
    QGroupBox,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QListWidget,
    QMainWindow,
    QMessageBox,
    QPushButton,
    QSpinBox,
    QTabWidget,
    QVBoxLayout,
    QWidget,
)

CONFIG_PATH = Path.home() / ".config" / "side-scroll-mapper" / "config.json"
SERVICE_NAME = "side-scroll-mapper.service"
BUS_NAME = "org.sidescrollmapper.Daemon"
OBJECT_PATH = "/org/sidescrollmapper/Daemon"
INTERFACE_NAME = "org.sidescrollmapper.Daemon"


class PatternListWidget(QWidget):
    """Editable list of substring patterns with Add / Remove controls."""

    def __init__(self, placeholder: str, parent: QWidget | None = None):
        super().__init__(parent)
        layout = QVBoxLayout(self)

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
            row = self.list_widget.row(item)
            self.list_widget.takeItem(row)


class SideScrollWindow(QMainWindow):
    """Main configuration and live-status window."""

    def __init__(self):
        super().__init__()
        self.setWindowTitle("Side Scroll Mapper")
        self.resize(620, 680)

        self.config_data: dict = {}
        self.last_external_class = ""
        self.bus = dbus.SessionBus()

        central = QWidget()
        self.setCentralWidget(central)
        root = QVBoxLayout(central)

        root.addWidget(self._build_status_group())
        root.addWidget(self._build_behavior_group())
        root.addWidget(self._build_rules_tabs(), stretch=1)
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

        form.addRow("Service:", self.service_label)
        form.addRow("Current Mode:", self.mode_label)
        form.addRow("Mouse Device:", self.device_label)
        form.addRow("Active Window:", self.window_label)
        layout.addLayout(form)

        btn_row = QHBoxLayout()
        for label, action in (("Start", "start"), ("Stop", "stop"), ("Restart", "restart")):
            btn = QPushButton(label)
            btn.clicked.connect(lambda _checked, act=action: self._run_systemctl(act))
            btn_row.addWidget(btn)

        self.add_last_app_btn = QPushButton("Add Last App to Passthrough")
        self.add_last_app_btn.setEnabled(False)
        self.add_last_app_btn.clicked.connect(self._add_last_app)
        btn_row.addWidget(self.add_last_app_btn)

        layout.addLayout(btn_row)
        return group

    def _build_behavior_group(self) -> QGroupBox:
        group = QGroupBox("Scroll Behavior")
        form = QFormLayout(group)

        self.multiplier_spin = QSpinBox()
        self.multiplier_spin.setRange(1, 50)
        form.addRow("Fast scroll multiplier:", self.multiplier_spin)

        self.invert_fast_cb = QCheckBox("Invert fast scroll direction")
        form.addRow("", self.invert_fast_cb)

        self.invert_sat_cb = QCheckBox("Invert Satisfactory hotbar direction")
        form.addRow("", self.invert_sat_cb)

        self.alt_delay_spin = QSpinBox()
        self.alt_delay_spin.setRange(0, 200)
        self.alt_delay_spin.setSuffix(" ms")
        form.addRow("Satisfactory Alt delay:", self.alt_delay_spin)

        self.alt_hold_spin = QSpinBox()
        self.alt_hold_spin.setRange(20, 500)
        self.alt_hold_spin.setSuffix(" ms")
        form.addRow("Satisfactory Alt hold:", self.alt_hold_spin)

        return group

    def _build_rules_tabs(self) -> QTabWidget:
        tabs = QTabWidget()

        self.passthrough_classes_tab = PatternListWidget("Window class (e.g. kdenlive, code)")
        tabs.addTab(self.passthrough_classes_tab, "Passthrough Apps (Classes)")

        self.passthrough_titles_tab = PatternListWidget("Window title substring (e.g. google sheets)")
        tabs.addTab(self.passthrough_titles_tab, "Passthrough Titles (Web)")

        sat_tab = QWidget()
        sat_layout = QVBoxLayout(sat_tab)
        sat_layout.addWidget(QLabel("Satisfactory window classes:"))
        self.sat_classes_list = PatternListWidget("Class (e.g. steam_app_526870)")
        sat_layout.addWidget(self.sat_classes_list)
        sat_layout.addWidget(QLabel("Satisfactory window titles:"))
        self.sat_titles_list = PatternListWidget("Title substring (e.g. satisfactory)")
        sat_layout.addWidget(self.sat_titles_list)
        tabs.addTab(sat_tab, "Satisfactory Matching")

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

    def _add_last_app(self) -> None:
        if not self.last_external_class:
            return
        added = self.passthrough_classes_tab.add_item(self.last_external_class)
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
                self.add_last_app_btn.setText(f"Add '{cls}' to Passthrough")
                self.add_last_app_btn.setEnabled(True)
        except Exception:
            self.mode_label.setText("unavailable")
            self.device_label.setText("-")
            self.window_label.setText("-")

    def load_config(self) -> None:
        try:
            with CONFIG_PATH.open("r", encoding="utf-8") as fh:
                self.config_data = json.load(fh)
        except Exception as exc:
            QMessageBox.critical(self, "Load Error", f"Failed to read {CONFIG_PATH}:\n{exc}")
            return

        self.multiplier_spin.setValue(int(self.config_data.get("fast_scroll_multiplier", 10)))
        self.invert_fast_cb.setChecked(bool(self.config_data.get("invert_fast_scroll", False)))
        self.invert_sat_cb.setChecked(bool(self.config_data.get("invert_satisfactory", False)))
        self.alt_delay_spin.setValue(int(self.config_data.get("satisfactory_alt_delay_ms", 20)))
        self.alt_hold_spin.setValue(int(self.config_data.get("satisfactory_alt_hold_ms", 80)))

        self.passthrough_classes_tab.set_items(self.config_data.get("passthrough_classes", []))
        self.passthrough_titles_tab.set_items(self.config_data.get("passthrough_titles", []))

        sat = self.config_data.get("satisfactory_match", {})
        self.sat_classes_list.set_items(sat.get("classes", []))
        self.sat_titles_list.set_items(sat.get("titles", []))
        self.statusBar().showMessage("Loaded configuration", 2500)

    def save_and_apply(self) -> None:
        updated = {
            "device_vendor": self.config_data.get("device_vendor", ""),
            "device_product": self.config_data.get("device_product", ""),
            "fast_scroll_multiplier": self.multiplier_spin.value(),
            "invert_fast_scroll": self.invert_fast_cb.isChecked(),
            "invert_satisfactory": self.invert_sat_cb.isChecked(),
            "satisfactory_alt_delay_ms": self.alt_delay_spin.value(),
            "satisfactory_alt_hold_ms": self.alt_hold_spin.value(),
            "satisfactory_match": {
                "classes": self.sat_classes_list.items(),
                "titles": self.sat_titles_list.items(),
            },
            "passthrough_classes": self.passthrough_classes_tab.items(),
            "passthrough_titles": self.passthrough_titles_tab.items(),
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
