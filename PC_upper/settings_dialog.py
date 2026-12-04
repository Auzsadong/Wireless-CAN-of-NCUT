"""Connection and display calibration dialog."""

from __future__ import annotations

from PySide6.QtCore import Qt
from PySide6.QtWidgets import (
    QComboBox,
    QDialog,
    QDialogButtonBox,
    QDoubleSpinBox,
    QFormLayout,
    QLabel,
    QLineEdit,
    QVBoxLayout,
    QWidget,
)

import theme
from settings import AppSettings, BUS_CHOICES


class SettingsDialog(QDialog):
    def __init__(self, settings: AppSettings, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.setWindowTitle("Terminal Settings")
        self.setMinimumWidth(430)
        self._settings = settings

        outer = QVBoxLayout(self)
        outer.setContentsMargins(20, 18, 20, 16)
        outer.setSpacing(12)

        title = QLabel("CONNECTION & CALIBRATION")
        title.setObjectName("sectionTitle")
        outer.addWidget(title)

        form = QFormLayout()
        form.setHorizontalSpacing(18)
        form.setVerticalSpacing(10)
        form.setLabelAlignment(Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter)

        self.host_edit = QLineEdit(settings.host)
        self.host_edit.setPlaceholderText("192.168.4.1")
        form.addRow("ESP32 host", self.host_edit)

        self.can1_combo = QComboBox()
        self.can2_combo = QComboBox()
        for combo in (self.can1_combo, self.can2_combo):
            combo.addItems(BUS_CHOICES)
        self.can1_combo.setCurrentText(settings.can1_bus)
        self.can2_combo.setCurrentText(settings.can2_bus)
        form.addRow("CAN1 logical bus", self.can1_combo)
        form.addRow("CAN2 logical bus", self.can2_combo)

        self.gear_spin = self._spin(0.1, 100.0, settings.gear_ratio, 2, " : 1")
        self.tire_spin = self._spin(0.1, 10.0, settings.tire_circumference_m, 3, " m")
        self.speed_spin = self._spin(20.0, 400.0, settings.speed_max_kmh, 0, " km/h")
        form.addRow("Final drive ratio", self.gear_spin)
        form.addRow("Tire circumference", self.tire_spin)
        form.addRow("Speed gauge max", self.speed_spin)

        self.battery_min_spin = self._spin(0.0, 2000.0, settings.battery_min_v, 1, " V")
        self.battery_max_spin = self._spin(0.0, 2000.0, settings.battery_max_v, 1, " V")
        self.cell_min_spin = self._spin(0.0, 10.0, settings.cell_min_v, 3, " V")
        self.cell_max_spin = self._spin(0.0, 10.0, settings.cell_max_v, 3, " V")
        form.addRow("Battery empty at", self.battery_min_spin)
        form.addRow("Battery full at", self.battery_max_spin)
        form.addRow("Cell empty at", self.cell_min_spin)
        form.addRow("Cell full at", self.cell_max_spin)

        outer.addLayout(form)

        note = QLabel(
            "车速由 ZC 0x121 电机转速按传动比/轮胎周长换算；"
            "电量由电池包总电压在空/满电压之间估算，单体电压范围用于单体显示标定；"
            "都不是 BMS 真实 SOC。"
        )
        note.setObjectName("tiny")
        note.setWordWrap(True)
        outer.addWidget(note)

        buttons = QDialogButtonBox(
            QDialogButtonBox.StandardButton.Cancel
            | QDialogButtonBox.StandardButton.Ok
        )
        buttons.button(QDialogButtonBox.StandardButton.Ok).setText("保存并重连")
        buttons.button(QDialogButtonBox.StandardButton.Cancel).setText("取消")
        buttons.accepted.connect(self._accept_if_valid)
        buttons.rejected.connect(self.reject)
        outer.addWidget(buttons)

    @staticmethod
    def _spin(low: float, high: float, value: float, decimals: int, suffix: str) -> QDoubleSpinBox:
        spin = QDoubleSpinBox()
        spin.setRange(low, high)
        spin.setDecimals(decimals)
        spin.setSingleStep(0.1 if decimals else 1.0)
        spin.setValue(value)
        spin.setSuffix(suffix)
        return spin

    def _accept_if_valid(self) -> None:
        if self.battery_max_spin.value() <= self.battery_min_spin.value():
            self.battery_max_spin.setFocus()
            self.battery_max_spin.setStyleSheet(f"border:1px solid {theme.RED};")
            return
        if self.cell_max_spin.value() <= self.cell_min_spin.value():
            self.cell_max_spin.setFocus()
            self.cell_max_spin.setStyleSheet(f"border:1px solid {theme.RED};")
            return
        self.accept()

    def result_settings(self) -> AppSettings:
        return AppSettings(
            host=self.host_edit.text().strip() or "192.168.4.1",
            can1_bus=self.can1_combo.currentText(),
            can2_bus=self.can2_combo.currentText(),
            gear_ratio=self.gear_spin.value(),
            tire_circumference_m=self.tire_spin.value(),
            speed_max_kmh=self.speed_spin.value(),
            battery_min_v=self.battery_min_spin.value(),
            battery_max_v=self.battery_max_spin.value(),
            cell_min_v=self.cell_min_spin.value(),
            cell_max_v=self.cell_max_spin.value(),
        )
