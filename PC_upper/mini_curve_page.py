"""Small-multiple live curves: each curve gets its own Y axis and chart card."""

from __future__ import annotations

import math
import time
from bisect import bisect_left
from collections import deque

from PySide6.QtCore import QPointF, QRectF, Qt, QTimer, Signal
from PySide6.QtGui import QColor, QFont, QFontMetrics, QPainter, QPainterPath, QPen
from PySide6.QtWidgets import (
    QComboBox,
    QFrame,
    QGridLayout,
    QHBoxLayout,
    QLabel,
    QPushButton,
    QScrollArea,
    QSizePolicy,
    QVBoxLayout,
    QWidget,
)

import theme
from curve_page import CurvePicker
from curve_specs import (
    SERIES_BY_KEY,
    CurveSpec,
    build_catalog,
    spec_value,
)
from curve_values import curve_values
from settings import AppSettings
from store import SignalStore

MAX_CURVES = 10


def _nice_step(span: float, target_ticks: int = 4) -> float:
    if span <= 0 or not math.isfinite(span):
        return 1.0
    raw = span / max(1, target_ticks)
    exponent = math.floor(math.log10(raw))
    fraction = raw / (10.0 ** exponent)
    if fraction <= 1.0:
        nice = 1.0
    elif fraction <= 2.0:
        nice = 2.0
    elif fraction <= 5.0:
        nice = 5.0
    else:
        nice = 10.0
    return nice * (10.0 ** exponent)


def _format_value(value: float, span: float) -> str:
    magnitude = max(abs(value), abs(span), 1e-9)
    if magnitude >= 1000:
        return f"{value:.0f}"
    if magnitude >= 100:
        return f"{value:.1f}"
    if magnitude >= 10:
        return f"{value:.2f}"
    return f"{value:.3f}"


class MiniCurveChart(QWidget):
    x_zoom_requested = Signal(float, float)

    def __init__(self, spec: CurveSpec, data: deque[tuple[float, float]], parent=None) -> None:
        super().__init__(parent)
        self.spec = spec
        self._data = data
        self._view_start = time.time() - 30.0
        self._view_end = time.time()
        self._auto_y = True
        self._y_limits = (0.0, 1.0)
        self._mouse_pos: QPointF | None = None
        self._hover_inside = False
        self.setMouseTracking(True)
        self.setMinimumHeight(160)
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)

    def set_view(self, start: float, end: float) -> None:
        self._view_start = start
        self._view_end = end
        self.update()

    def set_auto_y(self) -> None:
        self._auto_y = True
        self.update()

    def _plot_rect(self) -> QRectF:
        return QRectF(
            48,
            8,
            max(40.0, self.width() - 48 - 10),
            max(50.0, self.height() - 8 - 30),
        )

    def _x_to_px(self, plot: QRectF, timestamp: float) -> float:
        span = max(1e-9, self._view_end - self._view_start)
        return plot.left() + (timestamp - self._view_start) / span * plot.width()

    def _px_to_x(self, plot: QRectF, x: float) -> float:
        span = max(1e-9, self._view_end - self._view_start)
        return self._view_start + (x - plot.left()) / max(1.0, plot.width()) * span

    def _y_to_px(self, plot: QRectF, value: float) -> float:
        low, high = self._y_limits
        return plot.bottom() - (value - low) / max(1e-9, high - low) * plot.height()

    def _visible(self) -> list[tuple[float, float]]:
        return [
            (timestamp, value)
            for timestamp, value in self._data
            if self._view_start <= timestamp <= self._view_end
        ]

    def _auto_limits(self) -> tuple[float, float]:
        values = [value for _t, value in self._visible()]
        if not values:
            return (0.0, 1.0)
        low, high = min(values), max(values)
        if self.spec.digital:
            return (0.0, 1.0)
        if abs(high - low) < 1e-9:
            delta = max(abs(high) * 0.08, 1.0)
            return (low - delta, high + delta)
        margin = (high - low) * 0.1
        return (low - margin, high + margin)

    def paintEvent(self, _event) -> None:
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        plot = self._plot_rect()
        if self._auto_y:
            self._y_limits = self._auto_limits()

        painter.setPen(QPen(theme.color(theme.LINE_SOFT), 1))
        painter.setBrush(Qt.BrushStyle.NoBrush)
        painter.drawRect(plot)

        x_step = _nice_step(self._view_end - self._view_start, 4)
        x = math.ceil(self._view_start / x_step) * x_step
        while x <= self._view_end + x_step * 0.1:
            px = self._x_to_px(plot, x)
            painter.setPen(QPen(theme.color(theme.LINE_SOFT, 100), 1, Qt.PenStyle.DotLine))
            painter.drawLine(QPointF(px, plot.top()), QPointF(px, plot.bottom()))
            painter.setPen(theme.color(theme.DIM))
            painter.setFont(QFont("Bahnschrift", 8))
            painter.drawText(
                QRectF(px - 28, plot.bottom() + 5, 56, 12),
                Qt.AlignmentFlag.AlignCenter,
                time.strftime("%H:%M:%S", time.localtime(x)),
            )
            x += x_step

        low, high = self._y_limits
        y_step = _nice_step(high - low, 3)
        value = math.ceil(low / y_step) * y_step
        while value <= high + y_step * 0.1:
            py = self._y_to_px(plot, value)
            painter.setPen(QPen(theme.color(theme.LINE_SOFT, 80), 1, Qt.PenStyle.DotLine))
            painter.drawLine(QPointF(plot.left(), py), QPointF(plot.right(), py))
            painter.setPen(theme.color(theme.DIM))
            painter.setFont(QFont("Bahnschrift", 8))
            painter.drawText(
                QRectF(2, py - 7, plot.left() - 6, 14),
                Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter,
                f"{value:.2f}" if abs(high - low) < 100 else f"{value:.0f}",
            )
            value += y_step

        data = self._visible()
        if data:
            path = QPainterPath()
            previous_y: float | None = None
            for index, (timestamp, value) in enumerate(data):
                x = self._x_to_px(plot, timestamp)
                y = self._y_to_px(plot, value)
                if index == 0:
                    path.moveTo(QPointF(x, y))
                elif self.spec.digital and previous_y is not None:
                    path.lineTo(QPointF(x, previous_y))
                    path.lineTo(QPointF(x, y))
                else:
                    path.lineTo(QPointF(x, y))
                previous_y = y
            painter.setClipRect(plot)
            painter.setPen(
                QPen(theme.color(self.spec.color), 1.8, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap)
            )
            painter.drawPath(path)
            painter.setClipping(False)

        painter.setPen(theme.color(theme.DIM))
        painter.setFont(QFont("Bahnschrift", 8))
        painter.drawText(
            QRectF(plot.left(), self.height() - 14, plot.width(), 12),
            Qt.AlignmentFlag.AlignLeft,
            "X 滚轮缩放时间 · 左 Y 滚轮缩放",
        )

        if self._hover_inside and self._mouse_pos is not None and data:
            hover = self._px_to_x(plot, self._mouse_pos.x())
            nearest = min(data, key=lambda item: abs(item[0] - hover))
            px = self._x_to_px(plot, nearest[0])
            py = self._y_to_px(plot, nearest[1])
            painter.setPen(QPen(theme.color(theme.TEXT, 120), 1, Qt.PenStyle.DashLine))
            painter.drawLine(QPointF(px, plot.top()), QPointF(px, plot.bottom()))
            painter.setPen(QPen(theme.color(theme.BG), 2))
            painter.setBrush(theme.color(self.spec.color))
            painter.drawEllipse(QPointF(px, py), 3.5, 3.5)
            text = f"{time.strftime('%H:%M:%S', time.localtime(nearest[0]))}  {nearest[1]:.3f} {self.spec.unit}"
            metrics = QFontMetrics(QFont("Segoe UI", 9))
            width = metrics.horizontalAdvance(text) + 12
            bx = min(px + 8, self.width() - width - 4)
            by = max(plot.top() + 4, self._mouse_pos.y() - 22)
            painter.setPen(QPen(theme.color(theme.LINE), 1))
            painter.setBrush(theme.color(theme.PANEL_ALT, 240))
            painter.drawRoundedRect(QRectF(bx, by, width, 18), 4, 4)
            painter.setPen(theme.color(self.spec.color))
            painter.setFont(QFont("Segoe UI", 9))
            painter.drawText(QRectF(bx + 6, by, width - 12, 18), Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignVCenter, text)

    def wheelEvent(self, event) -> None:
        plot = self._plot_rect()
        pos = event.position()
        delta = event.angleDelta().y()
        if delta == 0:
            return
        factor = 0.82 if delta > 0 else 1.22
        if pos.y() > plot.bottom():
            self.x_zoom_requested.emit(self._px_to_x(plot, pos.x()), factor)
        elif pos.x() < plot.left():
            low, high = self._y_limits
            span = max(1e-9, high - low)
            ratio = (plot.bottom() - pos.y()) / max(1.0, plot.height())
            anchor = low + ratio * span
            new_span = max(1e-9, span * factor)
            self._y_limits = (anchor - ratio * new_span, anchor - ratio * new_span + new_span)
            self._auto_y = False
            self.update()
        event.accept()

    def mouseMoveEvent(self, event) -> None:
        plot = self._plot_rect()
        self._hover_inside = plot.contains(event.position())
        self._mouse_pos = event.position() if self._hover_inside else None
        self.update()
        super().mouseMoveEvent(event)

    def leaveEvent(self, event) -> None:
        self._hover_inside = False
        self._mouse_pos = None
        self.update()
        super().leaveEvent(event)


class MiniCurvePanel(QFrame):
    def __init__(self, spec: CurveSpec, data: deque[tuple[float, float]], parent=None) -> None:
        super().__init__(parent)
        self.setObjectName("panel")
        self.spec = spec
        self._data = data
        layout = QVBoxLayout(self)
        layout.setContentsMargins(10, 8, 10, 8)
        layout.setSpacing(3)
        header = QHBoxLayout()
        title = QLabel(f"{spec.label}  [{spec.unit}]" if spec.unit else spec.label)
        title.setStyleSheet(f"color:{spec.color};font-size:12px;font-weight:600;")
        self.value_label = QLabel("--")
        self.value_label.setStyleSheet(
            f"color:{theme.TEXT};font-family:'Bahnschrift SemiBold','Consolas';font-size:18px;"
        )
        header.addWidget(title)
        header.addStretch(1)
        if spec.digital:
            badge = QLabel("0/1 方波")
            badge.setStyleSheet(f"color:{theme.AMBER};font-size:10px;")
            header.addWidget(badge)
        header.addWidget(self.value_label)
        layout.addLayout(header)
        self.chart = MiniCurveChart(spec, data)
        layout.addWidget(self.chart, 1)
        self.setMinimumHeight(215)

    def append(self, timestamp: float, value: float, ordered: bool = False) -> None:
        if ordered and self._data and timestamp <= self._data[-1][0]:
            if abs(timestamp - self._data[-1][0]) <= 1e-6:
                self._data[-1] = (timestamp, value)
            else:
                index = bisect_left(self._data, (timestamp, float("-inf")))
                if index < len(self._data) and abs(self._data[index][0] - timestamp) <= 1e-6:
                    self._data[index] = (timestamp, value)
                else:
                    self._data.insert(index, (timestamp, value))
                    if len(self._data) > 24000:
                        self._data.popleft()
        else:
            self._data.append((timestamp, value))
        while len(self._data) > 1 and timestamp - self._data[0][0] > 2400.0:
            self._data.popleft()
        self.value_label.setText(f"{value:.3f} {self.spec.unit}")

    def set_view(self, start: float, end: float) -> None:
        self.chart.set_view(start, end)

    def set_auto_y(self) -> None:
        self.chart.set_auto_y()


class CurvePage(QWidget):
    WINDOWS = ((15, "15 s"), (30, "30 s"), (60, "1 min"), (300, "5 min"),
               (600, "10 min"), (1800, "30 min"))

    def __init__(self, store: SignalStore, settings: AppSettings, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.store = store
        self.settings = settings
        self._paused = False
        self._auto_x = True
        self._window_s = 30.0
        self._view_start = time.time() - self._window_s
        self._view_end = time.time()
        self._last_signal_keys: tuple | None = None
        self._data: dict[str, deque[tuple[float, float]]] = {}
        self._panels: dict[str, MiniCurvePanel] = {}
        self._grid_specs: list[CurveSpec] = []
        self._build_ui()
        self._timer = QTimer(self)
        self._timer.setInterval(100)
        self._timer.timeout.connect(self._sample)
        self._timer.start()
        self._catalog_timer = QTimer(self)
        self._catalog_timer.setInterval(1000)
        self._catalog_timer.timeout.connect(self._maybe_refresh_catalog)
        self._catalog_timer.start()
        self._maybe_refresh_catalog(force=True)
        self._picker.set_selected(["speed", "pack_voltage", "brake"])
        self._apply_selection()

    def set_settings(self, settings: AppSettings) -> None:
        self.settings = settings
        self._maybe_refresh_catalog(force=True)

    def _build_ui(self) -> None:
        outer = QVBoxLayout(self)
        outer.setContentsMargins(0, 4, 0, 0)
        outer.setSpacing(10)

        header = QFrame()
        header.setObjectName("hero")
        header_layout = QVBoxLayout(header)
        header_layout.setContentsMargins(14, 9, 14, 9)
        header_layout.setSpacing(6)
        title_row = QHBoxLayout()
        title = QLabel("实时曲线分析")
        title.setObjectName("sectionHeading")
        hint = QLabel("每条曲线一张小表 · 最多 10 条 · 各自 Y 自适应 · 0/1 方波")
        hint.setObjectName("tiny")
        title_row.addWidget(title)
        title_row.addStretch(1)
        title_row.addWidget(hint)
        header_layout.addLayout(title_row)
        controls = QHBoxLayout()
        controls.setSpacing(8)
        controls.addWidget(self._label("时间窗"))
        self.window_combo = QComboBox()
        for seconds, label in self.WINDOWS:
            self.window_combo.addItem(label, seconds)
        self.window_combo.setCurrentIndex(1)
        self.window_combo.currentIndexChanged.connect(self._window_changed)
        controls.addWidget(self.window_combo)
        controls.addStretch(1)
        self.pause_button = QPushButton("暂停")
        self.pause_button.clicked.connect(self._toggle_pause)
        auto_button = QPushButton("全部自适应 Y")
        auto_button.clicked.connect(self._auto_y)
        follow_button = QPushButton("跟随最新")
        follow_button.clicked.connect(self._follow)
        clear_button = QPushButton("清空")
        clear_button.clicked.connect(self._clear)
        for button in (self.pause_button, auto_button, follow_button, clear_button):
            controls.addWidget(button)
        header_layout.addLayout(controls)
        outer.addWidget(header)

        body = QHBoxLayout()
        body.setSpacing(10)
        self._picker = CurvePicker()
        self._picker.selection_changed.connect(self._apply_selection)
        body.addWidget(self._picker)

        content = QWidget()
        content.setObjectName("dashboardContent")
        self._grid = QGridLayout(content)
        self._grid.setContentsMargins(0, 0, 0, 0)
        self._grid.setHorizontalSpacing(8)
        self._grid.setVerticalSpacing(8)
        scroll = QScrollArea()
        scroll.setObjectName("dashboardScroll")
        scroll.setWidgetResizable(True)
        scroll.setFrameShape(QFrame.Shape.NoFrame)
        scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        scroll.viewport().setAutoFillBackground(False)
        scroll.setWidget(content)
        body.addWidget(scroll, 1)
        outer.addLayout(body, 1)

    @staticmethod
    def _label(text: str) -> QLabel:
        label = QLabel(text)
        label.setObjectName("cardTitle")
        return label

    def _maybe_refresh_catalog(self, force: bool = False) -> None:
        keys = tuple(sorted(self.store.signals.keys()))
        if not force and keys == self._last_signal_keys:
            return
        self._last_signal_keys = keys
        catalog = build_catalog(self.store, self.settings)
        self._picker.update_catalog(catalog)
        self._apply_selection()

    def _apply_selection(self) -> None:
        specs = self._picker.selected_specs()
        if [spec.key for spec in specs] == [spec.key for spec in self._grid_specs]:
            return
        for spec in specs:
            self._data.setdefault(spec.key, deque(maxlen=24000))
        self._grid_specs = specs
        self._panels = {}
        while self._grid.count():
            item = self._grid.takeAt(0)
            widget = item.widget()
            if widget is not None:
                widget.deleteLater()
        for index, spec in enumerate(specs):
            panel = MiniCurvePanel(spec, self._data[spec.key])
            panel.chart.x_zoom_requested.connect(self._zoom_x)
            panel.set_view(self._view_start, self._view_end)
            self._panels[spec.key] = panel
            self._grid.addWidget(panel, index // 2, index % 2)

    def _sample(self) -> None:
        if self._paused:
            return
        now = time.time()
        specs = self._grid_specs
        if not specs:
            return
        curated = curve_values(self.store, self.settings)
        for spec in specs:
            if spec.key in SERIES_BY_KEY:
                value = curated.get(spec.key)
            else:
                value = spec_value(spec, self.store, self.settings)
            if value is None or not math.isfinite(value):
                continue
            panel = self._panels.get(spec.key)
            if panel is not None:
                panel.append(now, float(value))
        if self._auto_x:
            self._view_end = now
            self._view_start = now - self._window_s
        for panel in self._panels.values():
            panel.set_view(self._view_start, self._view_end)

    def _window_changed(self) -> None:
        self._window_s = float(self.window_combo.currentData() or 30)
        self._follow()

    def _zoom_x(self, anchor: float, factor: float) -> None:
        old_span = self._view_end - self._view_start
        new_span = max(1.0, min(10800.0, old_span * factor))
        ratio = (anchor - self._view_start) / max(1e-9, old_span)
        self._view_start = anchor - ratio * new_span
        self._view_end = self._view_start + new_span
        self._auto_x = False
        for panel in self._panels.values():
            panel.set_view(self._view_start, self._view_end)

    def _follow(self) -> None:
        self._auto_x = True
        self._view_end = time.time()
        self._view_start = self._view_end - self._window_s
        for panel in self._panels.values():
            panel.set_view(self._view_start, self._view_end)

    def _auto_y(self) -> None:
        for panel in self._panels.values():
            panel.set_auto_y()

    def _toggle_pause(self) -> None:
        self._paused = not self._paused
        self.pause_button.setText("继续" if self._paused else "暂停")

    def _clear(self) -> None:
        for data in self._data.values():
            data.clear()
        for panel in self._panels.values():
            panel.value_label.setText("--")
            panel.chart.update()
