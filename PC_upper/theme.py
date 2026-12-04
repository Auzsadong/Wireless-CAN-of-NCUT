"""Calm, high contrast visual language for the live CAN dashboard."""

from __future__ import annotations

from PySide6.QtGui import QColor

BG = "#0b111a"
BG_DEEP = "#080d14"
PANEL = "#131d29"
PANEL_ALT = "#1a2836"
LINE = "#304255"
LINE_SOFT = "#253444"
TEXT = "#f2f7fa"
MUTED = "#a5b8c6"
DIM = "#8195a5"
ACCENT = "#60d5c1"
ACCENT_BLUE = "#69bff2"
AMBER = "#f4bc64"
RED = "#f07780"
GREEN = "#70d6a0"


def color(hex_value: str, alpha: int | None = None) -> QColor:
    value = QColor(hex_value)
    if alpha is not None:
        value.setAlpha(alpha)
    return value


STYLESHEET = f"""
* {{
    outline: none;
}}
QMainWindow, QWidget#root {{
    background: {BG};
    color: {TEXT};
}}
QWidget {{
    font-family: "Segoe UI", "Microsoft YaHei UI", sans-serif;
    font-size: 13px;
    color: {TEXT};
}}
QLabel#brand {{
    color: {TEXT};
    font-family: "Bahnschrift SemiBold", "Segoe UI", sans-serif;
    font-size: 23px;
    font-weight: 700;
}}
QLabel#brandSub {{
    color: {MUTED};
    font-size: 11px;
    letter-spacing: 1px;
}}
QLabel#sectionHeading {{
    color: {TEXT};
    font-size: 17px;
    font-weight: 700;
}}
QLabel#sectionTitle {{
    color: {MUTED};
    font-family: "Bahnschrift", "Segoe UI", sans-serif;
    font-size: 12px;
    letter-spacing: 2px;
}}
QLabel#muted {{
    color: {MUTED};
    font-size: 12px;
}}
QLabel#tiny {{
    color: {DIM};
    font-size: 11px;
}}
QLabel#value {{
    color: {TEXT};
    font-family: "Bahnschrift SemiBold", "Consolas", monospace;
    font-size: 28px;
    letter-spacing: 1px;
}}
QLabel#unit {{
    color: {MUTED};
    font-family: "Bahnschrift", "Consolas", monospace;
    font-size: 12px;
}}
QLabel#cardTitle {{
    color: {MUTED};
    font-family: "Bahnschrift", "Segoe UI", sans-serif;
    font-size: 12px;
}}
QLabel#signalKey {{
    color: {MUTED};
    font-size: 11px;
}}
QLabel#signalValue {{
    color: {TEXT};
    font-family: "Bahnschrift SemiBold", "Consolas", monospace;
    font-size: 13px;
}}
QLabel#cellName {{
    color: {DIM};
    font-family: "Bahnschrift", "Consolas", monospace;
    font-size: 9px;
}}
QLabel#cellValue {{
    color: {TEXT};
    font-family: "Bahnschrift SemiBold", "Consolas", monospace;
    font-size: 11px;
}}
QFrame#panel {{
    background: {PANEL};
    border: 1px solid {LINE_SOFT};
    border-radius: 10px;
}}
QTabWidget#mainTabs::pane {{
    background: transparent;
    border: none;
    top: -1px;
}}
QTabBar::tab {{
    background: transparent;
    color: {MUTED};
    border: none;
    border-bottom: 2px solid transparent;
    padding: 9px 20px;
    margin-right: 4px;
    font-size: 15px;
    font-weight: 600;
}}
QTabBar::tab:hover {{
    color: {TEXT};
}}
QTabBar::tab:selected {{
    color: {ACCENT};
    border-bottom: 2px solid {ACCENT};
}}
QTableWidget#rawTable, QTableView#rawTable, QTableWidget#healthTable {{
    background: {PANEL};
    alternate-background-color: {PANEL_ALT};
    border: 1px solid {LINE_SOFT};
    border-radius: 8px;
    color: {TEXT};
    gridline-color: {LINE_SOFT};
    selection-background-color: {LINE};
    selection-color: {TEXT};
}}
QHeaderView::section {{
    background: {PANEL_ALT};
    color: {MUTED};
    border: none;
    border-bottom: 1px solid {LINE};
    padding: 5px 7px;
    font-size: 11px;
}}
QFrame#panelAccent {{
    background: {PANEL};
    border: 1px solid {LINE};
    border-radius: 10px;
}}
QFrame#metric {{
    background: {PANEL_ALT};
    border: 1px solid {LINE_SOFT};
    border-radius: 10px;
}}
QFrame#hero {{
    background: {PANEL};
    border: 1px solid {LINE};
    border-radius: 14px;
}}
QFrame#connectionPill {{
    background: {PANEL_ALT};
    border: 1px solid {LINE};
    border-radius: 14px;
}}
QPushButton {{
    background: {PANEL_ALT};
    border: 1px solid {LINE};
    border-radius: 9px;
    color: {TEXT};
    padding: 9px 15px;
    font-size: 13px;
}}
QPushButton:hover {{
    border-color: {ACCENT};
    color: {ACCENT};
}}
QPushButton:pressed {{
    background: #162a34;
}}
QPushButton#ghost {{
    background: transparent;
    color: {MUTED};
}}
QLineEdit, QComboBox, QDoubleSpinBox, QSpinBox, QDateTimeEdit {{
    background: {BG_DEEP};
    border: 1px solid {LINE};
    border-radius: 6px;
    color: {TEXT};
    padding: 7px 9px;
    selection-background-color: {ACCENT};
    selection-color: {BG_DEEP};
}}
QLineEdit:focus, QComboBox:focus, QDoubleSpinBox:focus, QSpinBox:focus, QDateTimeEdit:focus {{
    border-color: {ACCENT};
}}
QComboBox::drop-down {{
    border: none;
    width: 20px;
}}
QComboBox QAbstractItemView {{
    background: {PANEL_ALT};
    border: 1px solid {LINE};
    color: {TEXT};
    selection-background-color: {LINE};
}}
QDialog {{
    background: {BG};
}}
QCheckBox {{
    color: {TEXT};
    spacing: 8px;
}}
QScrollBar:vertical {{
    background: transparent;
    width: 8px;
    margin: 2px;
}}
QScrollArea#dashboardScroll {{
    background: transparent;
    border: none;
}}
QWidget#dashboardContent {{
    background: transparent;
}}
QWidget#dashboardColumn {{
    background: transparent;
}}
QScrollArea#dashboardScroll > QWidget > QWidget {{
    background: transparent;
}}
QScrollBar::handle:vertical {{
    background: {LINE};
    border-radius: 4px;
    min-height: 30px;
}}
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {{
    height: 0;
}}
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {{
    background: transparent;
}}
QToolTip {{
    background: {PANEL_ALT};
    color: {TEXT};
    border: 1px solid {LINE};
    padding: 6px;
}}
"""
