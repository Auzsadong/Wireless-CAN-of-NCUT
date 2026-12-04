"""Raw frame traffic and link diagnostics page.

Uses a lightweight QAbstractTableModel/QTableView. Rebuilding a QTableWidget
with hundreds of rows at the pseudo-data rate stalls the Qt main thread.
"""

from __future__ import annotations

import csv
import time
from collections import deque
from typing import Callable

from PySide6.QtCore import QAbstractTableModel, QModelIndex, QTimer, Qt
from PySide6.QtGui import QBrush, QFont
from PySide6.QtWidgets import (
    QAbstractItemView,
    QCheckBox,
    QFileDialog,
    QFrame,
    QHBoxLayout,
    QHeaderView,
    QLabel,
    QLineEdit,
    QPushButton,
    QTableView,
    QTableWidget,
    QTableWidgetItem,
    QVBoxLayout,
    QWidget,
)

import theme
from frames import CanFrame

MAX_SHOW = 500


class RawFrameModel(QAbstractTableModel):
    HEADERS = ("时间", "总线", "CAN ID", "类型", "DLC", "数据")

    def __init__(self, parent=None) -> None:
        super().__init__(parent)
        self._rows: list[tuple[float, str, CanFrame]] = []
        self._started = time.monotonic()

    def rowCount(self, parent=QModelIndex()) -> int:
        return 0 if parent.isValid() else len(self._rows)

    def columnCount(self, parent=QModelIndex()) -> int:
        return 0 if parent.isValid() else len(self.HEADERS)

    def headerData(self, section, orientation, role=Qt.ItemDataRole.DisplayRole):
        if role != Qt.ItemDataRole.DisplayRole:
            return None
        if orientation == Qt.Orientation.Horizontal:
            return self.HEADERS[section] if 0 <= section < len(self.HEADERS) else None
        return None

    def data(self, index: QModelIndex, role=Qt.ItemDataRole.DisplayRole):
        if not index.isValid() or not (0 <= index.row() < len(self._rows)):
            return None
        received_at, bus, frame = self._rows[index.row()]
        if role == Qt.ItemDataRole.DisplayRole:
            elapsed = max(0.0, received_at - self._started)
            stamp = (
                f"{int(elapsed // 3600):02d}:"
                f"{int(elapsed // 60) % 60:02d}:"
                f"{elapsed % 60:06.3f}"
            )
            values = (
                stamp,
                bus,
                f"0x{frame.can_id:0{8 if frame.extended else 3}X}",
                "扩展" if frame.extended else "标准",
                str(frame.dlc),
                frame.data_hex,
            )
            return values[index.column()] if 0 <= index.column() < len(values) else ""
        if role == Qt.ItemDataRole.TextAlignmentRole:
            if index.column() in (1, 2, 3, 4, 5):
                return int(Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignVCenter)
        if role == Qt.ItemDataRole.ForegroundRole:
            if index.column() == 5:
                return QBrush(theme.color(theme.TEXT))
            return QBrush(theme.color(theme.MUTED if index.column() in (0, 4) else theme.TEXT))
        return None

    def set_rows(self, rows: list[tuple[float, str, CanFrame]]) -> None:
        self.beginResetModel()
        self._rows = rows
        self.endResetModel()

    def set_started(self, started: float) -> None:
        self._started = started


class RawPage(QWidget):
    def __init__(
        self,
        frames: deque[tuple[float, str, CanFrame]],
        stats_provider: Callable[[], dict],
        health_provider: Callable[[], list[tuple[str, str]]],
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self._frames = frames
        self._stats_provider = stats_provider
        self._health_provider = health_provider
        self._paused = False
        self._started = time.monotonic()
        self._model = RawFrameModel(self)
        self._model.set_started(self._started)
        self._build_ui()

        self._timer = QTimer(self)
        self._timer.setInterval(500)
        self._timer.timeout.connect(self.refresh)
        self._timer.start()

    def _build_ui(self) -> None:
        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 4, 0, 0)
        layout.setSpacing(12)

        header = QFrame()
        header.setObjectName("hero")
        header_layout = QVBoxLayout(header)
        header_layout.setContentsMargins(14, 10, 14, 10)
        header_layout.setSpacing(8)

        title_row = QHBoxLayout()
        title = QLabel("原始报文 / 诊断")
        title.setObjectName("sectionHeading")
        self.summary_label = QLabel("等待数据")
        self.summary_label.setObjectName("tiny")
        title_row.addWidget(title)
        title_row.addStretch(1)
        title_row.addWidget(self.summary_label)
        header_layout.addLayout(title_row)

        self.rate_labels: dict[str, QLabel] = {}
        rate_row = QHBoxLayout()
        rate_row.setSpacing(22)
        for key, label in (
            ("can1_rate", "CAN1"),
            ("can2_rate", "CAN2"),
            ("total", "总帧数"),
            ("web_drop", "网页流丢弃"),
            ("seq_gap", "序号缺口"),
            ("firmware", "固件"),
        ):
            box = QVBoxLayout()
            box.setSpacing(0)
            name = QLabel(label)
            name.setObjectName("cardTitle")
            value = QLabel("—")
            value.setObjectName("signalValue")
            self.rate_labels[key] = value
            box.addWidget(name)
            box.addWidget(value)
            rate_row.addLayout(box)
        rate_row.addStretch(1)
        header_layout.addLayout(rate_row)

        toolbar = QHBoxLayout()
        toolbar.setSpacing(8)
        self.filter_edit = QLineEdit()
        self.filter_edit.setPlaceholderText("筛选总线 / ID / 数据，例如 0x121、ZC、11 22…")
        self.filter_edit.setClearButtonEnabled(True)
        self.filter_edit.textChanged.connect(self.refresh)
        self.pause_box = QCheckBox("暂停刷新")
        self.pause_box.toggled.connect(self._set_paused)
        clear_button = QPushButton("清空")
        clear_button.clicked.connect(self._clear)
        export_button = QPushButton("导出 CSV…")
        export_button.clicked.connect(self._export)
        toolbar.addWidget(self.filter_edit, 1)
        toolbar.addWidget(self.pause_box)
        toolbar.addWidget(clear_button)
        toolbar.addWidget(export_button)
        header_layout.addLayout(toolbar)
        layout.addWidget(header)

        self.table = QTableView()
        self.table.setObjectName("rawTable")
        self.table.setModel(self._model)
        self.table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SelectionMode.SingleSelection)
        self.table.setAlternatingRowColors(True)
        self.table.setShowGrid(False)
        self.table.verticalHeader().setVisible(False)
        self.table.verticalHeader().setDefaultSectionSize(22)
        self.table.setFont(QFont("Consolas", 10))
        header_view = self.table.horizontalHeader()
        header_view.setSectionResizeMode(0, QHeaderView.ResizeMode.Fixed)
        header_view.setSectionResizeMode(1, QHeaderView.ResizeMode.Fixed)
        header_view.setSectionResizeMode(2, QHeaderView.ResizeMode.Fixed)
        header_view.setSectionResizeMode(3, QHeaderView.ResizeMode.Fixed)
        header_view.setSectionResizeMode(4, QHeaderView.ResizeMode.Fixed)
        header_view.setSectionResizeMode(5, QHeaderView.ResizeMode.Stretch)
        self.table.setColumnWidth(0, 105)
        self.table.setColumnWidth(1, 58)
        self.table.setColumnWidth(2, 92)
        self.table.setColumnWidth(3, 58)
        self.table.setColumnWidth(4, 45)
        layout.addWidget(self.table, 1)

        health = QFrame()
        health.setObjectName("panel")
        health_layout = QVBoxLayout(health)
        health_layout.setContentsMargins(12, 8, 12, 9)
        health_layout.setSpacing(4)
        health_title = QLabel("关键帧健康度")
        health_title.setObjectName("sectionTitle")
        health_layout.addWidget(health_title)
        self.health_table = QTableWidget(0, 2)
        self.health_table.setObjectName("healthTable")
        self.health_table.setHorizontalHeaderLabels(["关键帧", "最近接收"])
        self.health_table.verticalHeader().setVisible(False)
        self.health_table.setEditTriggers(QTableWidget.EditTrigger.NoEditTriggers)
        self.health_table.horizontalHeader().setSectionResizeMode(0, QHeaderView.ResizeMode.Stretch)
        self.health_table.horizontalHeader().setSectionResizeMode(1, QHeaderView.ResizeMode.ResizeToContents)
        self.health_table.setMaximumHeight(205)
        health_layout.addWidget(self.health_table)
        layout.addWidget(health)

    def _set_paused(self, paused: bool) -> None:
        self._paused = paused
        if not paused:
            self.refresh()

    def refresh(self) -> None:
        tabs = getattr(self.window(), "tabs", None)
        if (
            self._paused
            or not self.isVisible()
            or (tabs is not None and tabs.currentWidget() is not self)
        ):
            return
        stats = self._stats_provider()
        self.rate_labels["can1_rate"].setText(str(stats.get("can1_rate", "—")))
        self.rate_labels["can2_rate"].setText(str(stats.get("can2_rate", "—")))
        self.rate_labels["total"].setText(str(stats.get("total", "—")))
        self.rate_labels["web_drop"].setText(str(stats.get("web_drop", "—")))
        self.rate_labels["seq_gap"].setText(str(stats.get("seq_gap", "—")))
        self.rate_labels["firmware"].setText(str(stats.get("firmware", "—")))
        self.summary_label.setText(
            f"缓存 {len(self._frames)} / 5000 · 显示最新 {MAX_SHOW} 条"
        )

        needle = self.filter_edit.text().strip().casefold()
        records = list(self._frames)
        if needle:
            records = [item for item in records if needle in self._row_text(item).casefold()]
        records = records[-MAX_SHOW:]
        self._model.set_rows(records)

        health = self._health_provider()
        self.health_table.setUpdatesEnabled(False)
        self.health_table.setRowCount(len(health))
        for row, (label, value) in enumerate(health):
            self.health_table.setItem(row, 0, QTableWidgetItem(label))
            item = QTableWidgetItem(value)
            if value.startswith("MISSING") or value.startswith("STALE"):
                item.setForeground(QBrush(theme.color(theme.RED)))
            elif value.startswith("OK"):
                item.setForeground(QBrush(theme.color(theme.GREEN)))
            self.health_table.setItem(row, 1, item)
        self.health_table.setUpdatesEnabled(True)

    @staticmethod
    def _row_text(item: tuple[float, str, CanFrame]) -> str:
        _received_at, bus, frame = item
        return (
            f"{bus} 0x{frame.can_id:X} "
            f"{'ext' if frame.extended else 'std'} "
            f"{frame.data_hex}"
        )

    def _clear(self) -> None:
        self._frames.clear()
        self._model.set_rows([])
        self.summary_label.setText("已清空")

    def _export(self) -> None:
        if not self._frames:
            return
        path, _ = QFileDialog.getSaveFileName(
            self,
            "导出原始报文",
            f"wcan_raw_{time.strftime('%Y%m%d_%H%M%S')}.csv",
            "CSV files (*.csv)",
        )
        if not path:
            return
        with open(path, "w", newline="", encoding="utf-8-sig") as handle:
            writer = csv.writer(handle)
            writer.writerow(
                ["received_s", "bus", "channel", "can_id", "extended", "rtr", "dlc", "data"]
            )
            for received_at, bus, frame in self._frames:
                writer.writerow(
                    [
                        f"{received_at - self._started:.6f}",
                        bus,
                        frame.channel,
                        f"0x{frame.can_id:X}",
                        int(frame.extended),
                        int(frame.rtr),
                        frame.dlc,
                        frame.data_hex,
                    ]
                )
