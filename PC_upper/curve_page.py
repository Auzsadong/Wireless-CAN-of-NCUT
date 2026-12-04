"""Multi-curve live analysis: up to 10 series, one adaptive normalized Y axis."""

from __future__ import annotations

import math
import time
from collections import deque

from PySide6.QtCore import QPointF, QRectF, Qt, QTimer, Signal
from PySide6.QtGui import QBrush, QColor, QFont, QFontMetrics, QPainter, QPainterPath, QPen
from PySide6.QtWidgets import (
    QComboBox,
    QFrame,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QListWidget,
    QListWidgetItem,
    QPushButton,
    QSizePolicy,
    QVBoxLayout,
    QWidget,
)

import theme
from curve_specs import (
    SERIES,
    SERIES_BY_KEY,
    CurveSpec,
    build_catalog,
    spec_value,
)
from settings import AppSettings
from store import SignalStore

MAX_CURVES = 10
SERIES_BY_KEY = SERIES_BY_KEY
SERIES = SERIES


def _nice_step(span: float, target_ticks: int = 6) -> float:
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


class CurvePicker(QFrame):
    selection_changed = Signal()

    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.setObjectName("panel")
        self.setMinimumWidth(250)
        self.setMaximumWidth(310)
        self._catalog: dict[str, CurveSpec] = {}
        self._selected: list[str] = []
        self._updating = False

        layout = QVBoxLayout(self)
        layout.setContentsMargins(10, 9, 10, 9)
        layout.setSpacing(6)
        self.title = QLabel("曲线选择 0 / 10")
        self.title.setObjectName("sectionTitle")
        layout.addWidget(self.title)
        self.search = QLineEdit()
        self.search.setPlaceholderText("搜索信号、ID、单位…")
        self.search.setClearButtonEnabled(True)
        self.search.textChanged.connect(self._filter)
        layout.addWidget(self.search)
        self.list = QListWidget()
        self.list.setObjectName("curveList")
        self.list.itemChanged.connect(self._item_changed)
        layout.addWidget(self.list, 1)

    def update_catalog(self, specs: list[CurveSpec]) -> None:
        self._updating = True
        selected = set(self._selected)
        self._catalog = {spec.key: spec for spec in specs}
        self.list.clear()
        for spec in specs:
            item = QListWidgetItem(f"{spec.label}  [{spec.unit}]" if spec.unit else spec.label)
            item.setData(Qt.ItemDataRole.UserRole, spec.key)
            item.setForeground(QBrush(theme.color(spec.color)))
            item.setFlags(
                Qt.ItemFlag.ItemIsEnabled
                | Qt.ItemFlag.ItemIsUserCheckable
                | Qt.ItemFlag.ItemIsSelectable
            )
            item.setCheckState(
                Qt.CheckState.Checked if spec.key in selected else Qt.CheckState.Unchecked
            )
            self.list.addItem(item)
        self._selected = [key for key in selected if key in self._catalog]
        self._updating = False
        self._refresh_title()
        self._filter(self.search.text())

    def set_selected(self, keys: list[str]) -> None:
        self._updating = True
        selected = set(keys[:MAX_CURVES])
        for index in range(self.list.count()):
            item = self.list.item(index)
            key = item.data(Qt.ItemDataRole.UserRole)
            item.setCheckState(
                Qt.CheckState.Checked if key in selected else Qt.CheckState.Unchecked
            )
        self._selected = [key for key in self._catalog if key in selected]
        self._updating = False
        self._refresh_title()
        self.selection_changed.emit()

    def selected_specs(self) -> list[CurveSpec]:
        return [self._catalog[key] for key in self._selected if key in self._catalog]

    def _item_changed(self, item: QListWidgetItem) -> None:
        if self._updating:
            return
        key = item.data(Qt.ItemDataRole.UserRole)
        checked = item.checkState() == Qt.CheckState.Checked
        if checked and key not in self._selected:
            if len(self._selected) >= MAX_CURVES:
                self._updating = True
                item.setCheckState(Qt.CheckState.Unchecked)
                self._updating = False
                return
            self._selected.append(key)
        elif not checked and key in self._selected:
            self._selected.remove(key)
        self._refresh_title()
        self.selection_changed.emit()

    def _refresh_title(self) -> None:
        self.title.setText(f"曲线选择 {len(self._selected)} / {MAX_CURVES}")

    def _filter(self, text: str) -> None:
        needle = text.strip().casefold()
        for index in range(self.list.count()):
            item = self.list.item(index)
            item.setHidden(bool(needle) and needle not in item.text().casefold())


class MultiCurveChart(QWidget):
    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.setMouseTracking(True)
        self.setFocusPolicy(Qt.FocusPolicy.StrongFocus)
        self.setMinimumHeight(440)
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)

        self._specs: list[CurveSpec] = []
        self._data: dict[str, deque[tuple[float, float]]] = {}
        self._normalized = True
        self._window_s = 30.0
        self._auto_x = True
        self._view_start = time.time() - self._window_s
        self._view_end = time.time()
        self._y_limits = (0.0, 100.0)
        self._auto_y = True
        self._paused = False
        self._mouse_pos: QPointF | None = None
        self._hover_inside = False

    # ------------------------------------------------------------------ API
    def set_specs(self, specs: list[CurveSpec]) -> None:
        self._specs = list(specs)[:MAX_CURVES]
        for spec in self._specs:
            self._data.setdefault(spec.key, deque(maxlen=24000))
        self._auto_y = True
        self.update()

    def set_series(self, key_a: str | None, key_b: str | None) -> None:
        specs = [SERIES_BY_KEY[key] for key in (key_a, key_b) if key in SERIES_BY_KEY]
        self.set_specs(specs)

    def set_scale_mode(self, normalized: bool) -> None:
        self._normalized = bool(normalized)
        self._auto_y = True
        self.update()

    def append(self, timestamp: float, values: dict[str, float | None]) -> None:
        if self._paused:
            return
        for key, value in values.items():
            if value is None or not math.isfinite(value):
                continue
            bucket = self._data.get(key)
            if bucket is None:
                bucket = deque(maxlen=24000)
                self._data[key] = bucket
            bucket.append((timestamp, float(value)))
            while bucket and timestamp - bucket[0][0] > 2400.0:
                bucket.popleft()
        if self._auto_x:
            self._view_end = timestamp
            self._view_start = timestamp - self._window_s
        self.update()

    def set_paused(self, paused: bool) -> None:
        self._paused = paused
        self.update()

    def clear(self) -> None:
        for bucket in self._data.values():
            bucket.clear()
        self._auto_x = True
        self._auto_y = True
        now = time.time()
        self._view_start = now - self._window_s
        self._view_end = now
        self.update()

    def set_auto_y(self) -> None:
        self._auto_y = True
        self.update()

    def set_window(self, seconds: float) -> None:
        self._window_s = max(1.0, min(10800.0, float(seconds)))
        self._auto_x = True
        now = time.time()
        self._view_end = now
        self._view_start = now - self._window_s
        self.update()

    def follow_latest(self) -> None:
        self._auto_x = True
        self._view_end = time.time()
        self._view_start = self._view_end - self._window_s
        self.update()

    def set_view_range(self, start: float, end: float) -> None:
        if end <= start:
            return
        self._view_start = float(start)
        self._view_end = float(end)
        self._auto_x = False
        self._auto_y = True
        self.update()

    # --------------------------------------------------------------- geometry
    def _plot_rect(self) -> QRectF:
        return QRectF(
            82,
            34,
            max(80.0, self.width() - 82 - 22),
            max(80.0, self.height() - 34 - 48),
        )

    def _x_to_px(self, plot: QRectF, timestamp: float) -> float:
        span = max(1e-9, self._view_end - self._view_start)
        return plot.left() + (timestamp - self._view_start) / span * plot.width()

    def _px_to_x(self, plot: QRectF, x: float) -> float:
        span = max(1e-9, self._view_end - self._view_start)
        return self._view_start + (x - plot.left()) / max(1, plot.width()) * span

    def _y_to_px(self, plot: QRectF, normalized: float) -> float:
        return plot.bottom() - normalized * plot.height()

    def _visible(self, spec: CurveSpec) -> list[tuple[float, float]]:
        return [
            (t, value)
            for t, value in self._data.get(spec.key, ())
            if self._view_start <= t <= self._view_end
        ]

    @staticmethod
    def _range(values: list[float]) -> tuple[float, float]:
        if not values:
            return (0.0, 1.0)
        low, high = min(values), max(values)
        if abs(high - low) < 1e-9:
            delta = max(abs(high) * 0.05, 1.0)
            return (low - delta, high + delta)
        margin = (high - low) * 0.1
        return (low - margin, high + margin)

    def _axis_limits(self) -> tuple[float, float]:
        if self._normalized:
            return (0.0, 1.0)
        values: list[float] = []
        for spec in self._specs:
            values.extend(value for _t, value in self._visible(spec))
        if not values:
            return (0.0, 1.0)
        return self._range(values)

    def _normalized_value(self, spec: CurveSpec, value: float) -> float:
        if not self._normalized:
            low, high = self._y_limits
            return (value - low) / max(1e-9, high - low)
        values = [v for _t, v in self._visible(spec)]
        if not values:
            return 0.5
        low, high = self._range(values)
        if spec.digital:
            low, high = 0.0, 1.0
        return (value - low) / max(1e-9, high - low)

    # --------------------------------------------------------------- paint
    def paintEvent(self, _event) -> None:
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        painter.fillRect(self.rect(), theme.color(theme.BG))
        plot = self._plot_rect()
        if self._auto_y:
            self._y_limits = self._axis_limits()

        self._paint_grid(painter, plot)
        self._paint_curves(painter, plot)
        self._paint_axis_titles(painter, plot)
        self._paint_hover(painter, plot)
        self._paint_hints(painter, plot)

    def _paint_grid(self, painter: QPainter, plot: QRectF) -> None:
        painter.setPen(QPen(theme.color(theme.LINE_SOFT), 1))
        painter.setBrush(Qt.BrushStyle.NoBrush)
        painter.drawRect(plot)

        x_step = _nice_step(self._view_end - self._view_start, 7)
        x = math.ceil(self._view_start / x_step) * x_step
        while x <= self._view_end + x_step * 0.2:
            px = self._x_to_px(plot, x)
            painter.setPen(QPen(theme.color(theme.LINE_SOFT, 120), 1, Qt.PenStyle.DotLine))
            painter.drawLine(QPointF(px, plot.top()), QPointF(px, plot.bottom()))
            painter.setPen(theme.color(theme.DIM))
            painter.setFont(QFont("Bahnschrift", 10))
            painter.drawText(
                QRectF(px - 34, plot.bottom() + 8, 68, 16),
                Qt.AlignmentFlag.AlignCenter,
                time.strftime("%H:%M:%S", time.localtime(x)),
            )
            x += x_step

        low, high = self._y_limits
        span = high - low
        y_step = _nice_step(span, 6)
        value = math.ceil(low / y_step) * y_step
        while value <= high + y_step * 0.2:
            normalized = (value - low) / max(1e-9, span)
            py = self._y_to_px(plot, normalized)
            painter.setPen(QPen(theme.color(theme.LINE_SOFT, 100), 1, Qt.PenStyle.DotLine))
            painter.drawLine(QPointF(plot.left(), py), QPointF(plot.right(), py))
            painter.setPen(theme.color(theme.MUTED))
            painter.setFont(QFont("Bahnschrift", 10))
            label = f"{value * 100:.0f}%" if self._normalized else _format_value(value, span)
            painter.drawText(
                QRectF(4, py - 8, plot.left() - 10, 16),
                Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter,
                label,
            )
            value += y_step

    def _paint_curves(self, painter: QPainter, plot: QRectF) -> None:
        painter.save()
        painter.setClipRect(plot)
        for spec in self._specs:
            data = self._visible(spec)
            if not data:
                continue
            path = QPainterPath()
            previous_y: float | None = None
            for index, (timestamp, value) in enumerate(data):
                x = self._x_to_px(plot, timestamp)
                y = self._y_to_px(plot, self._normalized_value(spec, value))
                if index == 0:
                    path.moveTo(QPointF(x, y))
                elif spec.digital and previous_y is not None:
                    path.lineTo(QPointF(x, previous_y))
                    path.lineTo(QPointF(x, y))
                else:
                    path.lineTo(QPointF(x, y))
                previous_y = y
            pen = QPen(theme.color(spec.color), 1.8, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap)
            painter.setPen(pen)
            painter.setBrush(Qt.BrushStyle.NoBrush)
            painter.drawPath(path)
        painter.restore()

    def _paint_axis_titles(self, painter: QPainter, plot: QRectF) -> None:
        painter.setFont(QFont("Bahnschrift", 10))
        painter.setPen(theme.color(theme.MUTED))
        painter.drawText(
            QRectF(4, 7, plot.left() - 8, 18),
            Qt.AlignmentFlag.AlignLeft,
            "归一化 (%)" if self._normalized else "原始值",
        )
        painter.drawText(
            QRectF(plot.right() - 160, plot.bottom() + 25, 160, 16),
            Qt.AlignmentFlag.AlignRight,
            "X axis: time",
        )

    def _paint_hints(self, painter: QPainter, plot: QRectF) -> None:
        painter.setFont(QFont("Bahnschrift", 9))
        painter.setPen(theme.color(theme.DIM))
        painter.drawText(
            QRectF(plot.left(), self.height() - 18, plot.width(), 14),
            Qt.AlignmentFlag.AlignLeft,
            "wheel on X: zoom time   ·   wheel on Y: zoom axis   ·   hover for values",
        )
        status = []
        if self._auto_x:
            status.append("FOLLOW")
        if self._auto_y:
            status.append("AUTO Y")
        if self._paused:
            status.append("PAUSED")
        if status:
            painter.setPen(theme.color(theme.ACCENT, 180))
            painter.drawText(
                QRectF(plot.right() - 250, plot.top() + 8, 240, 16),
                Qt.AlignmentFlag.AlignRight,
                " · ".join(status),
            )
        if not self._specs:
            painter.setPen(theme.color(theme.MUTED))
            painter.setFont(QFont("Segoe UI", 11))
            painter.drawText(plot, Qt.AlignmentFlag.AlignCenter, "从左侧选择曲线")

    def _paint_hover(self, painter: QPainter, plot: QRectF) -> None:
        if not self._hover_inside or self._mouse_pos is None or not self._specs:
            return
        hover_x = self._px_to_x(plot, self._mouse_pos.x())
        entries: list[tuple[CurveSpec, float, float]] = []
        for spec in self._specs:
            data = self._visible(spec)
            if not data:
                continue
            nearest = min(data, key=lambda item: abs(item[0] - hover_x))
            entries.append((spec, nearest[0], nearest[1]))
        if not entries:
            return
        snap_x = self._x_to_px(plot, entries[0][1])
        painter.setPen(QPen(theme.color(theme.TEXT, 120), 1, Qt.PenStyle.DashLine))
        painter.drawLine(QPointF(snap_x, plot.top()), QPointF(snap_x, plot.bottom()))
        lines: list[tuple[QColor, str]] = [
            (theme.color(theme.MUTED), time.strftime("%H:%M:%S", time.localtime(entries[0][1])))
        ]
        for spec, timestamp, value in entries:
            px = self._x_to_px(plot, timestamp)
            py = self._y_to_px(plot, self._normalized_value(spec, value))
            painter.setBrush(theme.color(spec.color))
            painter.setPen(QPen(theme.color(theme.BG), 2))
            painter.drawEllipse(QPointF(px, py), 3.8, 3.8)
            lines.append(
                (theme.color(spec.color), f"{spec.label}: {_format_value(value, 1.0)} {spec.unit}")
            )
        font = QFont("Segoe UI", 10)
        metrics = QFontMetrics(font)
        box_width = min(360, max(160, max(metrics.horizontalAdvance(text) for _c, text in lines) + 18))
        box_height = min(plot.height() - 16, 10 + len(lines) * 19)
        bx = snap_x + 14
        if bx + box_width > self.width() - 8:
            bx = snap_x - box_width - 14
        by = max(plot.top() + 8, min(self._mouse_pos.y() - box_height / 2, plot.bottom() - box_height - 8))
        box = QRectF(bx, by, box_width, box_height)
        painter.setPen(QPen(theme.color(theme.LINE), 1))
        painter.setBrush(theme.color(theme.PANEL_ALT, 245))
        painter.drawRoundedRect(box, 7, 7)
        painter.setFont(font)
        for index, (color, text) in enumerate(lines):
            painter.setPen(color)
            painter.drawText(
                QRectF(box.left() + 9, box.top() + 5 + index * 19, box.width() - 18, 18),
                Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignVCenter,
                text,
            )

    # --------------------------------------------------------------- events
    def wheelEvent(self, event) -> None:
        plot = self._plot_rect()
        pos = event.position()
        delta = event.angleDelta().y()
        if delta == 0:
            return
        factor = 0.82 if delta > 0 else 1.22
        if pos.x() < plot.left() and plot.top() <= pos.y() <= plot.bottom():
            self._zoom_y(plot, pos.y(), factor)
        elif pos.y() > plot.bottom():
            self._zoom_x(plot, pos.x(), factor)
        else:
            self._zoom_x(plot, pos.x(), factor)
        event.accept()
        self.update()

    def _zoom_x(self, plot: QRectF, pixel_x: float, factor: float) -> None:
        anchor = self._px_to_x(plot, max(plot.left(), min(plot.right(), pixel_x)))
        old_span = self._view_end - self._view_start
        new_span = max(1.0, min(10800.0, old_span * factor))
        ratio = (anchor - self._view_start) / max(1e-9, old_span)
        self._view_start = anchor - ratio * new_span
        self._view_end = self._view_start + new_span
        self._auto_x = False

    def _zoom_y(self, plot: QRectF, pixel_y: float, factor: float) -> None:
        low, high = self._y_limits
        span = max(1e-9, high - low)
        ratio = (plot.bottom() - pixel_y) / max(1.0, plot.height())
        anchor = low + ratio * span
        new_span = max(1e-9, span * factor)
        new_low = anchor - ratio * new_span
        self._y_limits = (new_low, new_low + new_span)
        self._auto_y = False

    def mouseMoveEvent(self, event) -> None:
        plot = self._plot_rect()
        pos = event.position()
        inside = plot.contains(pos)
        self._hover_inside = inside
        self._mouse_pos = pos if inside else None
        self.update()
        super().mouseMoveEvent(event)

    def leaveEvent(self, event) -> None:
        self._hover_inside = False
        self._mouse_pos = None
        self.update()
        super().leaveEvent(event)


RealtimeChart = MultiCurveChart


class CurvePage(QWidget):
    WINDOWS = ((15, "15 s"), (30, "30 s"), (60, "60 s"), (120, "2 min"),
               (300, "5 min"), (1800, "30 min"), (10800, "3 h"))

    def __init__(self, store: SignalStore, settings: AppSettings, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.store = store
        self.settings = settings
        self._paused = False
        self._last_catalog = 0.0
        self._build_ui()
        self._timer = QTimer(self)
        self._timer.setInterval(100)
        self._timer.timeout.connect(self._sample)
        self._timer.start()
        self._catalog_timer = QTimer(self)
        self._catalog_timer.setInterval(1000)
        self._catalog_timer.timeout.connect(self._refresh_catalog)
        self._catalog_timer.start()
        self._refresh_catalog()
        self._picker.set_selected(["speed", "pack_voltage", "brake"])
        self._selection_changed()

    def set_settings(self, settings: AppSettings) -> None:
        self.settings = settings
        self._refresh_catalog()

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
        hint = QLabel("最多 10 条曲线 · 统一归一化 Y 轴 · 0/1 信号方波")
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
        controls.addWidget(self._label("Y 模式"))
        self.scale_combo = QComboBox()
        self.scale_combo.addItem("归一化（每曲线自适应）", True)
        self.scale_combo.addItem("原始值（同单位时用）", False)
        self.scale_combo.currentIndexChanged.connect(self._scale_changed)
        controls.addWidget(self.scale_combo)
        controls.addStretch(1)
        self.pause_button = QPushButton("暂停")
        self.pause_button.clicked.connect(self._toggle_pause)
        auto_button = QPushButton("自适应 Y")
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
        self._picker.selection_changed.connect(self._selection_changed)
        body.addWidget(self._picker)
        self.chart = MultiCurveChart()
        body.addWidget(self.chart, 1)
        outer.addLayout(body, 1)

        self._picker.set_selected(["speed", "pack_voltage", "brake"])
        self._selection_changed()

    @staticmethod
    def _label(text: str) -> QLabel:
        label = QLabel(text)
        label.setObjectName("cardTitle")
        return label

    def _refresh_catalog(self) -> None:
        catalog = build_catalog(self.store, self.settings)
        self._picker.update_catalog(catalog)
        self._selection_changed()

    def _selection_changed(self) -> None:
        self.chart.set_specs(self._picker.selected_specs())

    def _sample(self) -> None:
        if self._paused:
            return
        values: dict[str, float | None] = {}
        for spec in self._picker.selected_specs():
            values[spec.key] = spec_value(spec, self.store, self.settings)
        if values:
            self.chart.append(time.time(), values)

    def _window_changed(self) -> None:
        self.chart.set_window(float(self.window_combo.currentData() or 30))

    def _scale_changed(self) -> None:
        self.chart.set_scale_mode(bool(self.scale_combo.currentData()))

    def _toggle_pause(self) -> None:
        self._paused = not self._paused
        self.pause_button.setText("继续" if self._paused else "暂停")
        self.chart.set_paused(self._paused)

    def _auto_y(self) -> None:
        self.chart.set_auto_y()

    def _follow(self) -> None:
        self.chart.follow_latest()

    def _clear(self) -> None:
        self.chart.clear()
