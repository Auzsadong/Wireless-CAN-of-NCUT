"""Custom-painted dashboard widgets: gauge, battery, cell map, cards."""

from __future__ import annotations

import math

from PySide6.QtCore import QPointF, QRectF, QSize, Qt
from PySide6.QtGui import QColor, QFont, QFontMetrics, QPainter, QPainterPath, QPen, QPolygonF
from PySide6.QtWidgets import (
    QFrame,
    QGridLayout,
    QHBoxLayout,
    QLabel,
    QSizePolicy,
    QVBoxLayout,
    QWidget,
)

import theme


def _font(family: str, size: int, weight: int = QFont.Weight.Normal) -> QFont:
    font = QFont(family, size)
    font.setWeight(weight)
    return font


class MetricCard(QFrame):
    def __init__(self, title: str, unit: str = "", parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.setObjectName("metric")
        self.setMinimumHeight(86)
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Fixed)
        layout = QVBoxLayout(self)
        layout.setContentsMargins(12, 9, 12, 9)
        layout.setSpacing(2)

        self.title_label = QLabel(title.upper())
        self.title_label.setObjectName("cardTitle")
        layout.addWidget(self.title_label)

        value_row = QHBoxLayout()
        value_row.setSpacing(5)
        value_row.setContentsMargins(0, 0, 0, 0)
        self.value_label = QLabel("--")
        self.value_label.setObjectName("value")
        self.unit_label = QLabel(unit)
        self.unit_label.setObjectName("unit")
        self.unit_label.setAlignment(Qt.AlignmentFlag.AlignBottom)
        value_row.addWidget(self.value_label, 0, Qt.AlignmentFlag.AlignBottom)
        value_row.addWidget(self.unit_label, 0, Qt.AlignmentFlag.AlignBottom)
        value_row.addStretch(1)
        layout.addLayout(value_row)

        self.subtitle_label = QLabel("等待数据")
        self.subtitle_label.setObjectName("tiny")
        layout.addWidget(self.subtitle_label)

    def set_value(
        self,
        value: str,
        subtitle: str | None = None,
        tone: str = "normal",
        unit: str | None = None,
    ) -> None:
        self.value_label.setText(value)
        if unit is not None:
            self.unit_label.setText(unit)
        if subtitle is not None:
            self.subtitle_label.setText(subtitle)
        colors = {
            "normal": theme.TEXT,
            "accent": theme.ACCENT,
            "amber": theme.AMBER,
            "red": theme.RED,
            "muted": theme.MUTED,
        }
        self.value_label.setStyleSheet(f"color:{colors.get(tone, theme.TEXT)};")


class SpeedGauge(QWidget):
    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self._speed: float | None = None
        self._max = 160.0
        self.setMinimumSize(330, 285)
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)

    def sizeHint(self) -> QSize:
        return QSize(360, 300)

    def set_speed(self, speed: float | None, maximum: float) -> None:
        self._speed = speed
        self._max = max(20.0, float(maximum))
        self.update()

    def paintEvent(self, _event) -> None:
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)

        width = self.width()
        height = self.height()
        center = QPointF(width / 2.0, height * 0.55)
        radius = min(width * 0.40, height * 0.40)
        arc_rect = QRectF(
            center.x() - radius, center.y() - radius, radius * 2, radius * 2
        )
        start = 210.0
        sweep = -240.0
        speed = max(0.0, min(self._speed or 0.0, self._max))
        fraction = speed / self._max

        # arc background
        painter.setPen(
            QPen(theme.color(theme.LINE), max(5.0, radius * 0.035), Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap)
        )
        painter.drawArc(arc_rect, int(start * 16), int(sweep * 16))

        # arc value
        if self._speed is not None and fraction > 0.001:
            color = theme.AMBER if fraction > 0.82 else theme.ACCENT
            painter.setPen(
                QPen(
                    theme.color(color),
                    max(5.0, radius * 0.035),
                    Qt.PenStyle.SolidLine,
                    Qt.PenCapStyle.RoundCap,
                )
            )
            painter.drawArc(arc_rect, int(start * 16), int(sweep * fraction * 16))

        # ticks and labels
        tick_count = 8
        for index in range(tick_count + 1):
            ratio = index / tick_count
            angle = math.radians(start + sweep * ratio)
            outer = center + QPointF(math.cos(angle), -math.sin(angle)) * radius
            inner = center + QPointF(math.cos(angle), -math.sin(angle)) * (radius - 9)
            painter.setPen(
                QPen(
                    theme.color(theme.MUTED if index % 2 else theme.TEXT),
                    1.4 if index % 2 else 2.0,
                )
            )
            painter.drawLine(inner, outer)
            if index % 2 == 0:
                label_radius = radius - 27
                point = center + QPointF(
                    math.cos(angle), -math.sin(angle)
                ) * label_radius
                painter.setFont(_font("Bahnschrift", 11))
                painter.setPen(theme.color(theme.MUTED))
                value = int(round(self._max * ratio))
                text = str(value)
                metrics = QFontMetrics(painter.font())
                painter.drawText(
                    QRectF(
                        point.x() - 20,
                        point.y() - 8,
                        40,
                        16,
                    ),
                    Qt.AlignmentFlag.AlignCenter,
                    text,
                )

        # needle
        needle_angle = math.radians(start + sweep * fraction)
        needle_tip = center + QPointF(
            math.cos(needle_angle), -math.sin(needle_angle)
        ) * (radius - 18)
        painter.setPen(
            QPen(
                theme.color(theme.AMBER if fraction > 0.82 else theme.ACCENT),
                2.2,
                Qt.PenStyle.SolidLine,
                Qt.PenCapStyle.RoundCap,
            )
        )
        painter.drawLine(center, needle_tip)
        painter.setBrush(theme.color(theme.PANEL_ALT))
        painter.setPen(QPen(theme.color(theme.ACCENT), 1.5))
        painter.drawEllipse(center, 5.5, 5.5)

        # digital
        painter.setPen(theme.color(theme.TEXT))
        painter.setFont(_font("Bahnschrift SemiBold", 32, QFont.Weight.Bold))
        value_text = "--" if self._speed is None else f"{speed:.0f}"
        painter.drawText(
            QRectF(center.x() - 90, center.y() + 18, 180, 38),
            Qt.AlignmentFlag.AlignCenter,
            value_text,
        )
        painter.setPen(theme.color(theme.MUTED))
        painter.setFont(_font("Bahnschrift", 11))
        painter.drawText(
            QRectF(center.x() - 70, center.y() + 54, 140, 16),
            Qt.AlignmentFlag.AlignCenter,
            "KM/H  ·  ESTIMATED",
        )
        painter.setFont(_font("Bahnschrift", 11))
        painter.setPen(theme.color(theme.DIM))
        painter.drawText(
            QRectF(0, 4, width, 14),
            Qt.AlignmentFlag.AlignCenter,
            "VEHICLE SPEED",
        )


class BatteryIcon(QWidget):
    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self._percent: float | None = None
        self._voltage = "--"
        self._current = "--"
        self._charging = False
        self.setMinimumHeight(118)
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Fixed)

    def sizeHint(self) -> QSize:
        return QSize(380, 120)

    def set_state(
        self,
        percent: float | None,
        voltage: str,
        current: str,
        charging: bool,
    ) -> None:
        self._percent = percent
        self._voltage = voltage
        self._current = current
        self._charging = charging
        self.update()

    def paintEvent(self, _event) -> None:
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        w = self.width()
        h = self.height()
        body = QRectF(18, 23, max(80, w - 56), max(42, h - 60))
        cap = QRectF(body.right(), body.center().y() - 10, 10, 20)

        painter.setPen(QPen(theme.color(theme.LINE), 1.5))
        painter.setBrush(theme.color(theme.BG_DEEP))
        painter.drawRoundedRect(cap, 2, 2)
        painter.drawRoundedRect(body, 9, 9)

        inner = body.adjusted(5, 5, -5, -5)
        painter.setPen(Qt.PenStyle.NoPen)
        painter.setBrush(theme.color(theme.LINE_SOFT))
        painter.drawRoundedRect(inner, 5, 5)

        if self._percent is not None:
            pct = max(0.0, min(100.0, self._percent))
            if pct > 55:
                fill_color = theme.GREEN
            elif pct > 25:
                fill_color = theme.AMBER
            else:
                fill_color = theme.RED
            width = max(0.0, inner.width() * pct / 100.0)
            if width > 2:
                clip = QPainterPath()
                clip.addRoundedRect(inner, 5, 5)
                painter.save()
                painter.setClipPath(clip)
                painter.setBrush(theme.color(fill_color))
                painter.drawRect(QRectF(inner.left(), inner.top(), width, inner.height()))
                painter.restore()
        else:
            fill_color = theme.DIM

        # segmentation marks
        painter.setPen(QPen(theme.color(theme.BG, 190), 1.0))
        for index in range(1, 10):
            x = inner.left() + inner.width() * index / 10.0
            painter.drawLine(QPointF(x, inner.top()), QPointF(x, inner.bottom()))

        if self._charging:
            painter.setBrush(theme.color(theme.BG_DEEP))
            painter.setPen(QPen(theme.color(theme.AMBER), 1.0))
            cx = inner.center().x()
            cy = inner.center().y()
            bolt = QPolygonF(
                [
                    QPointF(cx - 5, cy - 13),
                    QPointF(cx + 6, cy - 13),
                    QPointF(cx + 1, cy - 2),
                    QPointF(cx + 8, cy - 2),
                    QPointF(cx - 5, cy + 14),
                    QPointF(cx - 1, cy + 3),
                    QPointF(cx - 7, cy + 3),
                ]
            )
            painter.drawPolygon(bolt)

        pct_text = "--" if self._percent is None else f"{self._percent:.0f}%"
        painter.setPen(theme.color(theme.TEXT))
        painter.setFont(_font("Bahnschrift SemiBold", 26, QFont.Weight.Bold))
        painter.drawText(
            QRectF(body.left() + 14, body.top() + 5, body.width() - 28, body.height() - 10),
            Qt.AlignmentFlag.AlignVCenter | Qt.AlignmentFlag.AlignLeft,
            pct_text,
        )
        painter.setFont(_font("Bahnschrift", 11))
        painter.setPen(theme.color(theme.MUTED if not self._charging else theme.AMBER))
        painter.drawText(
            QRectF(body.left() + 14, body.bottom() - 18, body.width() - 28, 14),
            Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignVCenter,
            "ESTIMATED SOC" if not self._charging else "CHARGING",
        )
        painter.setFont(_font("Bahnschrift", 11))
        painter.setPen(theme.color(theme.MUTED))
        painter.drawText(
            QRectF(0, 0, w - 20, 16),
            Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter,
            f"{self._voltage}   {self._current}",
        )


class CellMap(QWidget):
    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self._cells: dict[int, float] = {}
        self.setMinimumHeight(135)
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)

    def sizeHint(self) -> QSize:
        return QSize(420, 150)

    def set_cells(self, cells: dict[int, float]) -> None:
        self._cells = dict(cells)
        self.update()

    @staticmethod
    def _interpolate(a: str, b: str, t: float) -> QColor:
        ca, cb = QColor(a), QColor(b)
        return QColor(
            int(ca.red() + (cb.red() - ca.red()) * t),
            int(ca.green() + (cb.green() - ca.green()) * t),
            int(ca.blue() + (cb.blue() - ca.blue()) * t),
        )

    def paintEvent(self, _event) -> None:
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        w = self.width()
        h = self.height()
        left, top = 12, 8
        cols, rows = 12, 8
        gap = 3
        cell_w = (w - left * 2 - gap * (cols - 1)) / cols
        cell_h = (h - top - 30 - gap * (rows - 1)) / rows

        values = list(self._cells.values())
        low = min(values) if values else 0.0
        high = max(values) if values else 0.0
        span = high - low

        for index in range(1, 97):
            row = (index - 1) // cols
            col = (index - 1) % cols
            rect = QRectF(
                left + col * (cell_w + gap),
                top + row * (cell_h + gap),
                cell_w,
                cell_h,
            )
            value = self._cells.get(index)
            if value is None:
                painter.setBrush(theme.color(theme.LINE_SOFT))
                painter.setPen(Qt.PenStyle.NoPen)
            else:
                ratio = 0.5 if span <= 1e-9 else (value - low) / span
                color = self._interpolate(theme.RED, theme.GREEN, max(0.0, min(1.0, ratio)))
                painter.setBrush(color)
                painter.setPen(Qt.PenStyle.NoPen)
            painter.drawRoundedRect(rect, 2.2, 2.2)
            if value is not None and value == low:
                painter.setPen(QPen(theme.color(theme.AMBER), 1.2))
                painter.setBrush(Qt.BrushStyle.NoBrush)
                painter.drawRoundedRect(rect, 2.2, 2.2)
            if value is not None and value == high:
                painter.setPen(QPen(theme.color(theme.ACCENT_BLUE), 1.2))
                painter.setBrush(Qt.BrushStyle.NoBrush)
                painter.drawRoundedRect(rect, 2.2, 2.2)

        painter.setPen(theme.color(theme.DIM))
        painter.setFont(_font("Bahnschrift", 11))
        if values:
            text = (
                f"CELL VOLTAGE MAP   ·   MIN {low:.3f} V   ·   MAX {high:.3f} V"
                f"   ·   Δ {max(0.0, span):.3f} V"
            )
        else:
            text = "CELL VOLTAGE MAP   ·   WAITING FOR BMS 0x100–0x153"
        painter.drawText(
            QRectF(left, h - 20, w - left * 2, 14),
            Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignVCenter,
            text,
        )


class FaultBanner(QFrame):
    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.setObjectName("panelAccent")
        self.setFixedHeight(48)
        layout = QHBoxLayout(self)
        layout.setContentsMargins(12, 7, 12, 7)
        layout.setSpacing(9)
        self.dot = QLabel("●")
        self.dot.setStyleSheet(f"color:{theme.GREEN};font-size:14px;")
        self.text_label = QLabel("NO ACTIVE FAULT")
        self.text_label.setObjectName("tiny")
        layout.addWidget(self.dot)
        layout.addWidget(self.text_label, 1)
        self.set_fault("", False)

    def set_fault(self, text: str, active: bool, warning: bool = False) -> None:
        if active:
            color = theme.RED if not warning else theme.AMBER
            self.dot.setStyleSheet(f"color:{color};font-size:14px;")
            self.text_label.setStyleSheet(f"color:{color};font-size:12px;")
            self.text_label.setText(text or "FAULT")
            self.setStyleSheet(
                f"QFrame#panelAccent{{background:{theme.PANEL};border:1px solid {color};border-radius:10px;}}"
            )
        else:
            self.dot.setStyleSheet(f"color:{theme.GREEN};font-size:14px;")
            self.text_label.setStyleSheet(f"color:{theme.MUTED};font-size:12px;")
            self.text_label.setText("NO ACTIVE FAULT")
            self.setStyleSheet(
                f"QFrame#panelAccent{{background:{theme.PANEL};border:1px solid {theme.LINE_SOFT};border-radius:10px;}}"
            )


class SignalPanel(QFrame):
    """Compact key/value rows for fields that do not deserve a large card."""

    def __init__(
        self,
        title: str,
        fields: list[tuple[str, str]],
        columns: int = 3,
        source: str = "",
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self.setObjectName("panel")
        self._fields = fields
        self._value_labels: dict[str, QLabel] = {}
        layout = QVBoxLayout(self)
        layout.setContentsMargins(12, 9, 12, 9)
        layout.setSpacing(5)

        heading = QHBoxLayout()
        title_label = QLabel(title)
        title_label.setObjectName("sectionTitle")
        heading.addWidget(title_label)
        heading.addStretch(1)
        if source:
            source_label = QLabel(source)
            source_label.setObjectName("tiny")
            heading.addWidget(source_label)
        layout.addLayout(heading)

        grid = QGridLayout()
        grid.setHorizontalSpacing(18)
        grid.setVerticalSpacing(3)
        for index, (key, label) in enumerate(fields):
            row = QWidget()
            row_layout = QHBoxLayout(row)
            row_layout.setContentsMargins(0, 0, 0, 0)
            row_layout.setSpacing(8)
            key_label = QLabel(label)
            key_label.setObjectName("signalKey")
            value_label = QLabel("--")
            value_label.setObjectName("signalValue")
            value_label.setAlignment(Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter)
            value_label.setToolTip(key)
            row_layout.addWidget(key_label, 1)
            row_layout.addWidget(value_label)
            self._value_labels[key] = value_label
            grid.addWidget(row, index // columns, index % columns)
        layout.addLayout(grid)

    def set_values(self, values: dict[str, str]) -> None:
        for key, _label in self._fields:
            text = values.get(key) or "--"
            label = self._value_labels[key]
            label.setText(text)
            if text == "--":
                label.setStyleSheet(f"color:{theme.DIM};")
            elif any(
                marker in text
                for marker in ("故障", "异常", "关断", "失败", "MISSING", "STALE")
            ):
                label.setStyleSheet(f"color:{theme.RED};")
            elif any(marker in text for marker in ("启用", "正常", "允许", "前进", "踩下", "拉起", "OK")):
                label.setStyleSheet(f"color:{theme.ACCENT};")
            else:
                label.setStyleSheet(f"color:{theme.TEXT};")


class CellGrid(QFrame):
    """96 individual cell values, not just a color map."""

    @staticmethod
    def _interpolate(a: str, b: str, t: float) -> QColor:
        ca, cb = QColor(a), QColor(b)
        return QColor(
            int(ca.red() + (cb.red() - ca.red()) * t),
            int(ca.green() + (cb.green() - ca.green()) * t),
            int(ca.blue() + (cb.blue() - ca.blue()) * t),
        )

    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.setObjectName("panel")
        self._values: dict[int, QLabel] = {}
        self._tiles: dict[int, QFrame] = {}
        outer = QVBoxLayout(self)
        outer.setContentsMargins(12, 9, 12, 9)
        outer.setSpacing(5)

        grid = QGridLayout()
        grid.setHorizontalSpacing(4)
        grid.setVerticalSpacing(4)
        for index in range(1, 97):
            tile = QFrame()
            tile.setObjectName("cellTile")
            tile.setToolTip(f"C{index:02d}")
            tile_layout = QVBoxLayout(tile)
            tile_layout.setContentsMargins(4, 2, 4, 2)
            tile_layout.setSpacing(0)
            name = QLabel(f"C{index:02d}")
            name.setObjectName("cellName")
            value = QLabel("--")
            value.setObjectName("cellValue")
            value.setAlignment(Qt.AlignmentFlag.AlignCenter)
            tile_layout.addWidget(name)
            tile_layout.addWidget(value)
            self._values[index] = value
            self._tiles[index] = tile
            grid.addWidget(tile, (index - 1) // 12, (index - 1) % 12)
        outer.addLayout(grid)

    def set_cells(
        self,
        cells: dict[int, float],
        range_low: float | None = None,
        range_high: float | None = None,
    ) -> None:
        actual = list(cells.values())
        actual_low = min(actual) if actual else None
        actual_high = max(actual) if actual else None
        low = range_low if range_low is not None else actual_low
        high = range_high if range_high is not None else actual_high
        span = (high - low) if low is not None and high is not None else 0.0
        for index, label in self._values.items():
            value = cells.get(index)
            tile = self._tiles[index]
            if value is None:
                label.setText("--")
                label.setStyleSheet(f"color:{theme.DIM};")
                tile.setStyleSheet(
                    f"QFrame#cellTile{{background:{theme.PANEL_ALT};border:1px solid {theme.LINE_SOFT};border-radius:4px;}}"
                )
                continue
            label.setText(f"{value:.3f}")
            label.setStyleSheet(f"color:{theme.TEXT};")
            border = theme.LINE_SOFT
            if actual_low is not None and actual_high is not None:
                if value == actual_low:
                    border = theme.AMBER
                elif value == actual_high:
                    border = theme.ACCENT_BLUE
            ratio = 0.5 if span <= 1e-9 else max(0.0, min(1.0, (value - low) / span))
            color = self._interpolate(theme.RED, theme.GREEN, ratio)
            tile.setStyleSheet(
                "QFrame#cellTile{"
                f"background:rgba({color.red()},{color.green()},{color.blue()},48);"
                f"border:1px solid {border};border-radius:4px;"
                "}"
            )


class ConnectionBadge(QFrame):
    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.setObjectName("connectionPill")
        layout = QHBoxLayout(self)
        layout.setContentsMargins(10, 4, 12, 4)
        layout.setSpacing(7)
        self.dot = QLabel("●")
        self.dot.setFixedWidth(12)
        self.state_label = QLabel("OFFLINE")
        self.state_label.setStyleSheet("font-size:12px;letter-spacing:1px;")
        self.detail_label = QLabel("")
        self.detail_label.setObjectName("tiny")
        layout.addWidget(self.dot)
        layout.addWidget(self.state_label)
        layout.addWidget(self.detail_label)
        self.set_state("offline", "")

    def set_state(self, state: str, detail: str = "") -> None:
        if state in ("online", "connected"):
            color = theme.GREEN
            text = "LINKED"
        elif state in ("connecting",):
            color = theme.AMBER
            text = "LINKING"
        else:
            color = theme.RED
            text = "OFFLINE"
        self.dot.setStyleSheet(f"color:{color};font-size:14px;")
        self.state_label.setText(text)
        self.state_label.setStyleSheet(
            f"color:{color};font-size:12px;letter-spacing:1px;"
        )
        self.detail_label.setText(detail)
