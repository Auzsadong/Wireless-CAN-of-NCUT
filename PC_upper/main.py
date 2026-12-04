"""WCAN PC data terminal: live ESP32 WebSocket -> validated CAN_upper decoders."""

from __future__ import annotations

import argparse
import re
import sys
import time
from collections import Counter, deque
from pathlib import Path

from PySide6.QtCore import QTimer, Qt
from PySide6.QtGui import QFont, QIcon, QPixmap
from PySide6.QtWidgets import (
    QApplication,
    QFrame,
    QGridLayout,
    QHBoxLayout,
    QLabel,
    QMainWindow,
    QPushButton,
    QScrollArea,
    QSizePolicy,
    QTabWidget,
    QVBoxLayout,
    QWidget,
)

import theme
from board_api import BoardApi
from charge_panel import ChargeControl
from mini_curve_page import CurvePage
from demo import DemoFeed
from frames import parse_wdc_batch
from history import HistoryPage
from raw_page import RawPage
from settings import AppSettings
from settings_dialog import SettingsDialog
from store import SignalStore
from transport import EspWebSocket
from widgets import (
    BatteryIcon,
    CellGrid,
    ConnectionBadge,
    FaultBanner,
    MetricCard,
    SignalPanel,
    SpeedGauge,
)

_NUMBER_RE = re.compile(r"^\s*([-+]?\d+(?:\.\d+)?)\s*(.*?)\s*$")

# Additional fields available in the validated CAN_upper decoder but not
# represented by the first dashboard cards.
VEHICLE_EXTRA_FIELDS = [
    (0x101, "目标转矩", "目标转矩"),
    (0x101, "目标转速", "目标转速"),
    (0x101, "转矩限值上限", "转矩上限"),
    (0x101, "转矩限值下限", "转矩下限"),
    (0x101, "转速限值上限", "转速上限"),
    (0x101, "转速限值下限", "转速下限"),
    (0x101, "Demand Limit 上/下限原始值", "Demand 原始"),
    (0x121, "电机交流电流有效值", "电机交流电流"),
    (0x121, "允许预充电", "允许预充电"),
    (0x121, "主动放电反馈", "主动放电"),
    (0x121, "IGBT使能反馈", "IGBT 使能"),
    (0x121, "Alive计数器", "电机 Alive"),
    (0x122, "转矩限值上限", "转矩上限"),
    (0x122, "转矩限值下限", "转矩下限"),
    (0x122, "故障等级", "电机故障等级"),
    (0x122, "Alive计数器", "温度 Alive"),
    (0x123, "DTC故障码", "DTC 故障码"),
    (0x123, "电机循环转数", "电机循环数"),
    (0x123, "Alive计数器", "直流 Alive"),
    (0x119, "Relay5状态", "Relay5"),
    (0x119, "Relay4状态", "Relay4"),
    (0x119, "Relay44输入", "Relay44 输入"),
    (0x119, "Relay55输入", "Relay55 输入"),
    (0x102, "车辆指令0x11位图", "车辆指令位图"),
    (0x102, "全0x11请求", "全 0x11 请求"),
    (0x102, "解锁命令", "解锁命令"),
    (0x229, "B1", "车辆 B1"),
    (0x229, "车辆指令位图", "车辆状态位图"),
    (0x006, "KPE", "KPE"),
    (0x006, "KPL", "KPL"),
    (0x006, "Relay5", "BMS Relay5"),
    (0x006, "DIN3", "DIN3"),
    (0x006, "最低电压整数", "最低电压整数"),
    (0x006, "最高电压整数", "最高电压整数"),
    (0x00B, "当前故障项", "ZC 当前故障"),
    (0x00B, "最近故障项", "ZC 最近故障"),
]

BMS_EXTRA_FIELDS = [
    (0x005, "BMS汇总电流原始值", "电流原始值"),
    (0x005, "BMS汇总最高温度", "最高温度"),
    (0x005, "BMS汇总最高单体电压", "最高单体"),
    (0x005, "BMS汇总最低单体电压", "最低单体"),
    (0x00E, "电流原始值", "电表电流原始"),
    (0x00E, "电流", "电表电流"),
    (0x01E, "累计电量原始值", "累计电量原始"),
    (0x01E, "PH", "PH"),
    (0x01E, "HV4", "HV4"),
    (0x01E, "HV5", "HV5"),
    (0x00D, "TID原始数据", "TID"),
    (0x00B, "当前故障位图", "当前故障位图"),
    (0x00B, "当前故障项", "当前故障项"),
    (0x00B, "最近新增故障位图", "最近故障位图"),
    (0x00B, "最近故障项", "最近故障项"),
    (0x006, "KPE", "KPE"),
    (0x006, "KPL", "KPL"),
    (0x006, "BMS总故障", "BMS 总故障"),
    (0x006, "Relay5", "BMS Relay5"),
    (0x006, "DIN3", "BMS DIN3"),
    (0x300, "采集板状态", "B1 采集板状态"),
    (0x301, "采集板状态", "B2 采集板状态"),
    (0x302, "采集板状态", "B3 采集板状态"),
    (0x303, "采集板状态", "B4 采集板状态"),
]

ZC_BMS_FIELDS = [
    (0x201, "总电压", "总电压"),
    (0x201, "总电流（协议表，1 A/count）", "总电流（协议表）"),
    (0x201, "总电流（G474固件换算，0.1 A/count，回绕）", "总电流（G474）"),
    (0x201, "最高温度", "最高温度"),
    (0x201, "最高单体电压", "最高单体电压"),
    (0x201, "最低单体电压", "最低单体电压"),
]

BOARD_FIELDS = [
    (0x10, "采集板", "采集板"),
    (0x10, "最高温度", "最高温度"),
    (0x10, "最低温度", "最低温度"),
    (0x10, "最高温度通道", "最高温度通道"),
    (0x10, "最低温度通道", "最低温度通道"),
    (0x10, "最高单体电压", "最高单体"),
    (0x10, "最低单体电压", "最低单体"),
    (0x10, "最高电压通道", "最高电压通道"),
    (0x10, "最低电压通道", "最低电压通道"),
]

HEALTH_SPECS = [
    ("vehicle", 0x101, "整车控制请求"),
    ("vehicle", 0x121, "电机反馈"),
    ("vehicle", 0x122, "电机温度/限扭"),
    ("vehicle", 0x123, "直流侧/DTC"),
    ("vehicle", 0x119, "继电器/输入"),
    ("vehicle", 0x201, "BMS 汇总 ZC"),
    ("vehicle", 0x229, "车辆状态"),
    ("battery", 0x005, "BMS 汇总 NW"),
    ("battery", 0x006, "BMS 状态"),
    ("battery", 0x00B, "BMS 故障"),
    ("battery", 0x00E, "电表电流"),
    ("battery", 0x01E, "电表累计/HV"),
    ("battery", 0x010, "采集板 B1 汇总"),
    ("battery", 0x011, "采集板 B2 汇总"),
    ("battery", 0x012, "采集板 B3 汇总"),
    ("battery", 0x013, "采集板 B4 汇总"),
    ("battery", 0x300, "B1 状态"),
]

CD_FIELDS = [
    (101, "Tmax B1", "Tmax B1"),
    (102, "Tmax B2", "Tmax B2"),
    (103, "Tmax B3", "Tmax B3"),
    (109, "Tmax B4", "Tmax B4"),
    (201, "B1 最高单体电压", "B1 最高单体"),
    (202, "B2 最高单体电压", "B2 最高单体"),
    (203, "B3 最高单体电压", "B3 最高单体"),
    (204, "B4 最高单体电压", "B4 最高单体"),
    (301, "B1 最低单体电压", "B1 最低单体"),
    (302, "B2 最低单体电压", "B2 最低单体"),
    (303, "B3 最低单体电压", "B3 最低单体"),
    (304, "B4 最低单体电压", "B4 最低单体"),
    (401, "HV4", "HV4"),
    (402, "充电电流", "充电电流"),
    (402, "充电电流原始值（回绕编码）", "充电电流原始"),
    (0x1806E5F4, "BMS充电许可", "BMS 充电许可"),
    (0x99, "充电请求", "充电请求"),
]


def field_key(can_id: int, name: str) -> str:
    return f"{can_id:03X}:{name}"


def split_measurement(text: str) -> tuple[str, str]:
    match = _NUMBER_RE.match(text or "")
    if match is None:
        return (text or "--", "")
    return match.group(1), match.group(2)


class MainWindow(QMainWindow):
    def __init__(
        self,
        settings: AppSettings,
        auto_connect: bool = True,
        demo: bool = False,
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self.settings = settings
        self.store = SignalStore()
        self._auto_connect = auto_connect
        self._demo = demo
        self.demo_feed = None
        self.raw_frames: deque[tuple[float, str, object]] = deque(maxlen=5000)
        self.board_api = BoardApi(settings.http_base, self)
        self._counts = Counter()
        self._rates = {1: 0, 2: 0}
        self._web_dropped = 0
        self._connection_state = "offline"
        self._firmware = "—"
        self._transport: EspWebSocket | None = None

        self.setWindowTitle("WCAN · 无线 CAN 监控台")
        self.setMinimumSize(1240, 800)
        self.resize(1460, 900)
        self._set_window_icon()

        self._build_ui()
        self._apply_settings_to_labels()

        if demo:
            self.demo_feed = DemoFeed(self)
            self.demo_feed.frame_ready.connect(self._on_demo_frame)
            self._connection_state = "online"
            self._firmware = "demo"
            self.connection_badge.set_state("online", "DEMO DATA")
            self.footer_link.setText("DEMO")
            self.footer_rate.setText("DEMO · synthetic frames · no bus TX")
        elif auto_connect:
            self._transport = EspWebSocket(settings.ws_url, self)
            self._transport.connected.connect(self._on_connected)
            self._transport.disconnected.connect(self._on_disconnected)
            self._transport.status_changed.connect(self._on_transport_status)
            self._transport.info_received.connect(self._on_info)
            self._transport.stats_received.connect(self._on_stats)
            self._transport.batch_received.connect(self._on_batch)

        self._ui_timer = QTimer(self)
        self._ui_timer.setInterval(150)
        self._ui_timer.timeout.connect(self._refresh)
        self._ui_timer.start()

        self._rate_timer = QTimer(self)
        self._rate_timer.setInterval(1000)
        self._rate_timer.timeout.connect(self._refresh_rates)
        self._rate_timer.start()

        self._refresh()

    # ------------------------------------------------------------------ icon
    def _set_window_icon(self) -> None:
        pix = QPixmap(64, 64)
        pix.fill(theme.color(theme.BG))
        from PySide6.QtGui import QPainter, QPen

        painter = QPainter(pix)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        painter.setPen(QPen(theme.color(theme.ACCENT), 4))
        painter.drawRoundedRect(8, 8, 48, 48, 14, 14)
        painter.setPen(QPen(theme.color(theme.ACCENT), 3))
        painter.drawLine(20, 34, 30, 21)
        painter.drawLine(30, 21, 30, 43)
        painter.drawLine(30, 43, 44, 43)
        painter.end()
        self.setWindowIcon(QIcon(pix))

    # -------------------------------------------------------------------- UI
    def _build_ui(self) -> None:
        root = QWidget()
        root.setObjectName("root")
        self.setCentralWidget(root)
        outer = QVBoxLayout(root)
        outer.setContentsMargins(24, 20, 24, 18)
        outer.setSpacing(16)

        outer.addWidget(self._build_header())

        self.tabs = QTabWidget()
        self.tabs.setObjectName("mainTabs")
        self.tabs.setDocumentMode(True)
        self.tabs.addTab(
            self._make_scroll_page(self._build_vehicle_column()), "整车"
        )
        self.tabs.addTab(
            self._make_scroll_page(self._build_battery_column()), "电池"
        )
        self.curve_page = CurvePage(self.store, self.settings)
        self.tabs.addTab(self.curve_page, "实时曲线")
        self.history_page = HistoryPage(self.settings, self)
        self.tabs.addTab(self.history_page, "历史回放")
        self.raw_page = RawPage(
            self.raw_frames,
            stats_provider=self._raw_stats,
            health_provider=self._health_rows,
        )
        self.tabs.addTab(self.raw_page, "原始报文 / 诊断")
        outer.addWidget(self.tabs, 1)

        outer.addWidget(self._build_footer())
        self.tabs.currentChanged.connect(lambda _index: self._refresh())

    def _make_scroll_page(self, layout: QVBoxLayout) -> QScrollArea:
        content = QWidget()
        content.setObjectName("dashboardContent")
        content.setAutoFillBackground(False)
        layout.setContentsMargins(4, 4, 4, 4)
        content.setLayout(layout)
        scroll = QScrollArea()
        scroll.setObjectName("dashboardScroll")
        scroll.setWidgetResizable(True)
        scroll.setFrameShape(QFrame.Shape.NoFrame)
        scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        scroll.verticalScrollBar().setStyleSheet(
            "QScrollBar:vertical{background:#0b111a;border:none;width:8px;margin:2px;}"
            "QScrollBar::handle:vertical{background:#304255;border-radius:4px;min-height:30px;}"
            "QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical{height:0;}"
            "QScrollBar::add-page:vertical,QScrollBar::sub-page:vertical{background:transparent;}"
        )
        scroll.viewport().setAutoFillBackground(False)
        scroll.setWidget(content)
        return scroll

    def _build_header(self) -> QWidget:
        frame = QFrame()
        frame.setObjectName("hero")
        frame.setFixedHeight(90)
        layout = QHBoxLayout(frame)
        layout.setContentsMargins(20, 10, 18, 10)
        layout.setSpacing(14)

        brand_box = QVBoxLayout()
        brand_box.setSpacing(0)
        brand = QLabel("WCAN  /  无线 CAN 监控台")
        brand.setObjectName("brand")
        sub = QLabel("整车状态  ·  电池管理  ·  实时链路")
        sub.setObjectName("brandSub")
        brand_box.addWidget(brand)
        brand_box.addWidget(sub)
        layout.addLayout(brand_box)

        layout.addSpacing(18)

        self.connection_badge = ConnectionBadge()
        layout.addWidget(self.connection_badge)

        layout.addStretch(1)

        rate_box = QHBoxLayout()
        rate_box.setSpacing(8)
        self.can1_rate, self.can1_bus, self.can1_rate_value = self._build_rate_block("CAN1")
        self.can2_rate, self.can2_bus, self.can2_rate_value = self._build_rate_block("CAN2")
        rate_box.addWidget(self.can1_rate)
        rate_box.addWidget(self.can2_rate)
        layout.addLayout(rate_box)

        self.settings_button = QPushButton("设置")
        self.settings_button.setObjectName("ghost")
        self.settings_button.setCursor(Qt.CursorShape.PointingHandCursor)
        self.settings_button.clicked.connect(self._open_settings)
        layout.addWidget(self.settings_button)

        self.reconnect_button = QPushButton("重连")
        self.reconnect_button.setObjectName("ghost")
        self.reconnect_button.setCursor(Qt.CursorShape.PointingHandCursor)
        self.reconnect_button.clicked.connect(self._reconnect)
        layout.addWidget(self.reconnect_button)
        return frame

    def _build_rate_block(self, title: str) -> tuple[QFrame, QLabel, QLabel]:
        frame = QFrame()
        frame.setObjectName("metric")
        frame.setFixedWidth(126)
        frame.setFixedHeight(56)
        layout = QVBoxLayout(frame)
        layout.setContentsMargins(10, 5, 10, 5)
        layout.setSpacing(0)
        top = QHBoxLayout()
        top.setSpacing(4)
        name = QLabel(title)
        name.setObjectName("cardTitle")
        bus = QLabel("—")
        bus.setObjectName("tiny")
        top.addWidget(name)
        top.addStretch(1)
        top.addWidget(bus)
        layout.addLayout(top)
        value = QLabel("0 f/s")
        value.setStyleSheet(
            f"color:{theme.TEXT};font-family:'Bahnschrift SemiBold','Consolas';font-size:17px;"
        )
        layout.addWidget(value)
        return frame, bus, value

    def _build_vehicle_column(self) -> QVBoxLayout:
        column = QVBoxLayout()
        column.setSpacing(12)

        column.addWidget(self._section_heading("01  整车运行", "车速与驱动状态"))

        hero = QFrame()
        hero.setObjectName("hero")
        hero.setMinimumHeight(320)
        hero.setMaximumHeight(340)
        hero_layout = QHBoxLayout(hero)
        hero_layout.setContentsMargins(12, 8, 14, 8)
        hero_layout.setSpacing(10)

        self.speed_gauge = SpeedGauge()
        hero_layout.addWidget(self.speed_gauge, 3)

        side = QVBoxLayout()
        side.setSpacing(8)
        self.gear_card = MetricCard("档位", "")
        self.mode_card = MetricCard("控制模式", "")
        side.addWidget(self.gear_card)
        side.addWidget(self.mode_card)
        info_box = QFrame()
        info_box.setObjectName("panelAccent")
        info_layout = QVBoxLayout(info_box)
        info_layout.setContentsMargins(12, 9, 12, 9)
        info_layout.setSpacing(3)
        info_title = QLabel("驱动请求")
        info_title.setObjectName("cardTitle")
        self.drive_request = QLabel("等待整车 CAN")
        self.drive_request.setObjectName("muted")
        info_layout.addWidget(info_title)
        info_layout.addWidget(self.drive_request)
        info_layout.addStretch(1)
        side.addWidget(info_box, 1)
        hero_layout.addLayout(side, 2)

        column.addWidget(hero, 0)

        grid = QGridLayout()
        grid.setHorizontalSpacing(10)
        grid.setVerticalSpacing(10)
        self.motor_rpm_card = MetricCard("电机转速", "rpm")
        self.torque_card = MetricCard("电机转矩", "Nm")
        self.dc_voltage_card = MetricCard("直流电压", "V")
        self.dc_current_card = MetricCard("直流电流", "A")
        self.motor_temp_card = MetricCard("电机温度", "°C")
        self.mcu_temp_card = MetricCard("控制器温度", "°C")
        self.brake_card = MetricCard("制动输入", "")
        self.power_card = MetricCard("直流功率", "kW")
        cards = (
            self.motor_rpm_card,
            self.torque_card,
            self.dc_voltage_card,
            self.dc_current_card,
            self.motor_temp_card,
            self.mcu_temp_card,
            self.brake_card,
            self.power_card,
        )
        for index, card in enumerate(cards):
            grid.addWidget(card, index // 2, index % 2)
        column.addWidget(self._section_heading("02  动力系统", "电机 · 直流母线 · 温度"))
        column.addLayout(grid)

        column.addWidget(self._section_heading("04  车辆状态", "控制请求 · 继电器 · 车辆输入"))
        vehicle_fields = [
            (field_key(can_id, name), label)
            for can_id, name, label in VEHICLE_EXTRA_FIELDS
        ]
        self.vehicle_extra_panel = SignalPanel(
            "整车状态明细",
            vehicle_fields,
            columns=2,
            source=f"{self.settings.can1_bus} 0x101/0x121/0x122/0x123/0x119/0x102/0x229/0x006",
        )
        column.addWidget(self.vehicle_extra_panel)

        self.vehicle_fault = FaultBanner()
        column.addWidget(self.vehicle_fault)

        column.addWidget(self._section_heading("06  通信完整性", "关键帧接收状态"))
        health_fields = [
            (f"{role}:{can_id:03X}", f"{label} 0x{can_id:03X}")
            for role, can_id, label in HEALTH_SPECS
        ]
        self.health_panel = SignalPanel(
            "关键帧健康度",
            health_fields,
            columns=2,
            source="最近接收时间",
        )
        column.addWidget(self.health_panel)
        return column

    def _build_battery_column(self) -> QVBoxLayout:
        column = QVBoxLayout()
        column.setSpacing(12)
        column.addWidget(self._section_heading("03  电池管理", "电池包与单体电压"))
        self.charge_panel = ChargeControl(self.board_api)
        self.charge_panel.set_channel(self._nw_channel())
        column.addWidget(self.charge_panel)

        pack = QFrame()
        pack.setObjectName("hero")
        pack_layout = QVBoxLayout(pack)
        pack_layout.setContentsMargins(14, 11, 14, 12)
        pack_layout.setSpacing(6)

        heading = QHBoxLayout()
        title = QLabel("电池包概览")
        title.setObjectName("sectionTitle")
        self.bms_source = QLabel("BMS · WAITING")
        self.bms_source.setObjectName("tiny")
        heading.addWidget(title)
        heading.addStretch(1)
        heading.addWidget(self.bms_source)
        pack_layout.addLayout(heading)

        self.battery_icon = BatteryIcon()
        pack_layout.addWidget(self.battery_icon)

        grid = QGridLayout()
        grid.setHorizontalSpacing(8)
        grid.setVerticalSpacing(8)
        self.soc_card = MetricCard("估算电量", "%")
        self.pack_voltage_card = MetricCard("电池包电压", "V")
        self.pack_current_card = MetricCard("电池包电流", "A")
        self.cell_delta_card = MetricCard("单体压差", "V")
        self.cell_max_card = MetricCard("最高单体", "V")
        self.cell_min_card = MetricCard("最低单体", "V")
        self.battery_temp_card = MetricCard("最高温度", "°C")
        self.bms_state_card = MetricCard("BMS 状态", "")
        battery_cards = (
            self.soc_card,
            self.pack_voltage_card,
            self.pack_current_card,
            self.cell_delta_card,
            self.cell_max_card,
            self.cell_min_card,
            self.battery_temp_card,
            self.bms_state_card,
        )
        for index, card in enumerate(battery_cards):
            grid.addWidget(card, index // 2, index % 2)
        pack_layout.addLayout(grid)
        pack_layout.addWidget(self._battery_fault())
        column.addWidget(pack, 0)

        cell_panel = QFrame()
        cell_panel.setObjectName("panel")
        cell_layout = QVBoxLayout(cell_panel)
        cell_layout.setContentsMargins(12, 9, 12, 9)
        cell_layout.setSpacing(3)
        cell_title = QHBoxLayout()
        title2 = QLabel("96 节单体电压")
        title2.setObjectName("sectionTitle")
        self.cell_count_label = QLabel("0 / 96")
        self.cell_count_label.setObjectName("tiny")
        cell_title.addWidget(title2)
        cell_title.addStretch(1)
        cell_title.addWidget(self.cell_count_label)
        cell_layout.addLayout(cell_title)
        self.cell_map = CellGrid()
        cell_layout.addWidget(self.cell_map)
        column.addWidget(cell_panel, 0)

        column.addWidget(self._section_heading("05  电池明细", "单体汇总 · 采集板 · 温度 · 故障"))
        bms_extra_fields = [
            (field_key(can_id, name), label)
            for can_id, name, label in BMS_EXTRA_FIELDS
        ]
        self.bms_extra_panel = SignalPanel(
            "BMS 明细",
            bms_extra_fields,
            columns=2,
            source=f"{self.settings.can2_bus} 0x005/0x006/0x00B/0x00E/0x01E/0x300",
        )
        column.addWidget(self.bms_extra_panel)

        zc_bms_fields = [
            (field_key(can_id, name), label)
            for can_id, name, label in ZC_BMS_FIELDS
        ]
        self.zc_bms_panel = SignalPanel(
            "BMS 汇总 · ZC",
            zc_bms_fields,
            columns=2,
            source=f"{self.settings.can1_bus} 0x201",
        )
        column.addWidget(self.zc_bms_panel)

        board_fields: list[tuple[str, str]] = []
        for board_index in range(4):
            can_id = 0x10 + board_index
            for _id, name, label in BOARD_FIELDS:
                board_fields.append(
                    (field_key(can_id, name), f"B{board_index + 1} {label}")
                )
        self.board_panel = SignalPanel(
            "采集板汇总",
            board_fields,
            columns=2,
            source=f"{self.settings.can2_bus} 0x10–0x13",
        )
        column.addWidget(self.board_panel)

        temperature_fields: list[tuple[str, str]] = []
        for frame_id in (*range(0x200, 0x204), *range(0x210, 0x214)):
            board_index = (frame_id & 0x0F) + 1
            start = 1 if frame_id < 0x210 else 5
            for temp_index in range(start, start + 4):
                temperature_fields.append(
                    (
                        field_key(frame_id, f"B{board_index} 温度{temp_index}"),
                        f"B{board_index} 温度{temp_index}",
                    )
                )
        self.temperature_panel = SignalPanel(
            "采集板温度",
            temperature_fields,
            columns=4,
            source=f"{self.settings.can2_bus} 0x200–0x203 / 0x210–0x213",
        )
        column.addWidget(self.temperature_panel)

        cd_fields = [
            (field_key(can_id, name), label)
            for can_id, name, label in CD_FIELDS
        ]
        self.cd_panel = SignalPanel(
            "充电侧 CD 明细",
            cd_fields,
            columns=2,
            source="CD 扩展帧",
        )
        self.cd_panel.setVisible("CD" in (self.settings.can1_bus, self.settings.can2_bus))
        column.addWidget(self.cd_panel)
        return column

    @staticmethod
    def _section_heading(title: str, description: str) -> QWidget:
        heading = QWidget()
        row = QHBoxLayout(heading)
        row.setContentsMargins(2, 2, 2, 0)
        title_label = QLabel(title)
        title_label.setObjectName("sectionHeading")
        detail_label = QLabel(description)
        detail_label.setObjectName("tiny")
        row.addWidget(title_label)
        row.addStretch(1)
        row.addWidget(detail_label)
        return heading

    def _battery_fault(self) -> QWidget:
        self.battery_fault_banner = FaultBanner()
        return self.battery_fault_banner

    def _build_footer(self) -> QWidget:
        footer = QFrame()
        footer.setObjectName("panelAccent")
        footer.setFixedHeight(36)
        layout = QHBoxLayout(footer)
        layout.setContentsMargins(11, 2, 11, 2)
        layout.setSpacing(16)
        self.footer_link = QLabel("OFFLINE")
        self.footer_link.setObjectName("tiny")
        self.footer_last = QLabel("last frame —")
        self.footer_last.setObjectName("tiny")
        self.footer_drop = QLabel("web drop 0")
        self.footer_drop.setObjectName("tiny")
        self.footer_gap = QLabel("seq gap 0")
        self.footer_gap.setObjectName("tiny")
        self.footer_fw = QLabel("fw —")
        self.footer_fw.setObjectName("tiny")
        self.footer_rate = QLabel("UI 10 Hz · no send")
        self.footer_rate.setObjectName("tiny")
        for label in (
            self.footer_link,
            self.footer_last,
            self.footer_drop,
            self.footer_gap,
            self.footer_fw,
        ):
            layout.addWidget(label)
        layout.addStretch(1)
        layout.addWidget(self.footer_rate)
        return footer

    # --------------------------------------------------------------- settings
    def _apply_settings_to_labels(self) -> None:
        self.can1_bus.setText(self.settings.can1_bus)
        self.can2_bus.setText(self.settings.can2_bus)
        self.speed_gauge.set_speed(None, self.settings.speed_max_kmh)
        if hasattr(self, "cd_panel"):
            self.cd_panel.setVisible(
                "CD" in (self.settings.can1_bus, self.settings.can2_bus)
            )
        if hasattr(self, "charge_panel"):
            self.charge_panel.set_channel(self._nw_channel())

    def _nw_channel(self) -> int | None:
        if self.settings.can1_bus == "NW":
            return 1
        if self.settings.can2_bus == "NW":
            return 2
        return None

    def _raw_stats(self) -> dict:
        return {
            "can1_rate": f"{self._rates[1]} f/s",
            "can2_rate": f"{self._rates[2]} f/s",
            "total": str(self.store.total_frames),
            "web_drop": str(self._web_dropped),
            "seq_gap": str(self.store.seq_gaps),
            "firmware": self._firmware,
        }

    def _health_rows(self) -> list[tuple[str, str]]:
        rows: list[tuple[str, str]] = []
        for role, can_id, label in HEALTH_SPECS:
            bus = self.settings.can1_bus if role == "vehicle" else self.settings.can2_bus
            age = self.store.frame_age(bus, can_id)
            if age is None:
                value = "MISSING"
            elif age > 2.0:
                value = f"STALE {age:.1f}s"
            else:
                value = f"OK {age:.1f}s"
            rows.append((f"{label} 0x{can_id:03X}", value))
        return rows

    def _open_settings(self) -> None:
        dialog = SettingsDialog(self.settings, self)
        if dialog.exec() != SettingsDialog.DialogCode.Accepted:
            return
        new_settings = dialog.result_settings()
        new_settings.save()
        host_changed = new_settings.host != self.settings.host
        mapping_changed = (
            new_settings.can1_bus != self.settings.can1_bus
            or new_settings.can2_bus != self.settings.can2_bus
        )
        self.settings = new_settings
        self.board_api.set_base(new_settings.http_base)
        if host_changed:
            self.board_api.clear_token()
        if hasattr(self, "history_page"):
            self.history_page.set_settings(new_settings)
        if hasattr(self, "curve_page"):
            self.curve_page.set_settings(new_settings)
        self._apply_settings_to_labels()
        if mapping_changed:
            self.store.clear()
        if host_changed and self._transport is not None:
            self._transport.set_url(new_settings.ws_url)
            self._transport.reconnect()
        elif mapping_changed:
            self.store.clear()

    def _reconnect(self) -> None:
        if self._transport is not None:
            self._transport.reconnect()

    # --------------------------------------------------------------- transport
    def _on_connected(self) -> None:
        self._connection_state = "online"
        self.connection_badge.set_state("online", self.settings.host)
        self.footer_link.setText("LINKED")

    def _on_disconnected(self) -> None:
        self._connection_state = "offline"
        self.connection_badge.set_state("offline", self.settings.host)
        self.footer_link.setText("OFFLINE")

    def _on_transport_status(self, state: str, detail: str) -> None:
        self._connection_state = state
        if state == "connecting":
            self.connection_badge.set_state("connecting", self.settings.host)
            self.footer_link.setText("LINKING")
        elif state == "error":
            self.connection_badge.set_state("offline", "retry")
            self.footer_link.setText(f"ERROR · {detail[:48]}")
        elif state == "offline":
            self.footer_link.setText("OFFLINE")
        elif state == "online":
            self.footer_link.setText("LINKED")

    def _on_info(self, payload: dict) -> None:
        firmware = str(payload.get("fw") or "—")
        self._firmware = firmware
        self.footer_fw.setText(f"fw {firmware}")
        self.connection_badge.set_state("online", f"{self.settings.host} · v{payload.get('version','?')}")

    def _on_stats(self, payload: dict) -> None:
        try:
            self._web_dropped = int(payload.get("dropped", self._web_dropped))
        except (TypeError, ValueError):
            pass
        self.footer_drop.setText(f"web drop {self._web_dropped}")

    def _on_demo_frame(self, frame, bus: str) -> None:
        self.store.ingest(frame, bus)
        self.raw_frames.append((time.monotonic(), bus, frame))
        self._counts[frame.channel] += 1

    def _on_batch(self, payload: bytes) -> None:
        batch = parse_wdc_batch(payload)
        if batch is None:
            return
        self.store.note_batch_seq(batch.seq)
        for frame in batch.frames:
            bus = self.settings.bus_for_channel(frame.channel)
            self.store.ingest(frame, bus)
            self.raw_frames.append((time.monotonic(), bus, frame))
            self._counts[frame.channel] += 1

    # ------------------------------------------------------------------ rates
    def _refresh_rates(self) -> None:
        self._rates = {1: self._counts[1], 2: self._counts[2]}
        self._counts.clear()
        self.can1_rate_value.setText(f"{self._rates[1]} f/s")
        self.can2_rate_value.setText(f"{self._rates[2]} f/s")

    # ------------------------------------------------------------------ values
    @staticmethod
    def _value_text(item) -> tuple[str, str]:
        if item is None:
            return "--", ""
        return split_measurement(item.text)

    def _curve_value(self, key: str) -> float | None:
        vehicle_bus = self.settings.can1_bus
        battery_bus = self.settings.can2_bus
        rpm = self.store.signal_number(vehicle_bus, 0x121, "电机转速")
        speed = None
        if rpm is not None:
            speed = (
                abs(rpm)
                * self.settings.tire_circumference_m
                * 60.0
                / (1000.0 * self.settings.gear_ratio)
            )
        pack_voltage = self.store.signal_number(
            battery_bus, 0x005, "BMS汇总 HV4"
        )
        if pack_voltage is None:
            pack_voltage = self.store.signal_number(vehicle_bus, 0x201, "总电压")
        pack_current = self.store.signal_number(
            battery_bus, 0x005, "BMS汇总电流"
        )
        if pack_current is None:
            pack_current = self.store.signal_number(
                vehicle_bus,
                0x201,
                "总电流（G474固件换算，0.1 A/count，回绕）",
            )
        soc = None
        if pack_voltage is not None:
            span = max(0.01, self.settings.battery_max_v - self.settings.battery_min_v)
            soc = max(
                0.0,
                min(100.0, (pack_voltage - self.settings.battery_min_v) / span * 100.0),
            )
        cell_max = self.store.signal_number(
            battery_bus, 0x005, "BMS汇总最高单体电压"
        )
        cell_min = self.store.signal_number(
            battery_bus, 0x005, "BMS汇总最低单体电压"
        )
        if cell_max is None or cell_min is None:
            low_cell, high_cell = self.store.cell_range()
            cell_min = cell_min if cell_min is not None else low_cell
            cell_max = cell_max if cell_max is not None else high_cell
        cell_delta = (
            max(0.0, cell_max - cell_min)
            if cell_max is not None and cell_min is not None
            else None
        )
        dc_voltage = self.store.signal_number(vehicle_bus, 0x123, "直流电压")
        dc_current = self.store.signal_number(vehicle_bus, 0x123, "直流电流")
        bms_temp = self.store.signal_number(
            battery_bus, 0x005, "BMS汇总最高温度"
        )
        values = {
            "speed": speed,
            "motor_rpm": rpm,
            "torque": self.store.signal_number(vehicle_bus, 0x121, "电机转矩"),
            "dc_voltage": dc_voltage,
            "dc_current": dc_current,
            "dc_power": (
                dc_voltage * dc_current / 1000.0
                if dc_voltage is not None and dc_current is not None
                else None
            ),
            "motor_temp": self.store.signal_number(vehicle_bus, 0x122, "电机温度"),
            "mcu_temp": self.store.signal_number(vehicle_bus, 0x122, "MCU温度"),
            "pack_voltage": pack_voltage,
            "pack_current": pack_current,
            "soc": soc,
            "cell_max": cell_max,
            "cell_min": cell_min,
            "cell_delta": cell_delta,
            "bms_temp": bms_temp,
        }
        return values.get(key)

    def _refresh(self) -> None:
        now_age = self.store.age()
        active_index = self.tabs.currentIndex() if hasattr(self, "tabs") else 0
        # Only the vehicle/battery pages need the full 10 Hz card refresh.
        # Curve, history and raw pages have their own update timers; rebuilding
        # 96 cell tiles + ~100 hidden labels here was the source of UI stalls.
        if active_index not in (0, 1):
            self._refresh_footer(now_age)
            return
        fresh = now_age < 2.5
        vehicle_bus = self.settings.can1_bus
        battery_bus = self.settings.can2_bus

        # speed: ZC 0x121 motor rpm -> wheel km/h
        rpm_item = self.store.get(vehicle_bus, 0x121, "电机转速")
        rpm = self.store.number(rpm_item)
        speed: float | None = None
        if rpm is not None:
            speed = (
                abs(rpm)
                * self.settings.tire_circumference_m
                * 60.0
                / (1000.0 * self.settings.gear_ratio)
            )
        self.speed_gauge.set_speed(speed, self.settings.speed_max_kmh)

        gear_item = self.store.get(vehicle_bus, 0x101, "档位")
        mode_item = self.store.get(vehicle_bus, 0x101, "控制模式")
        self.gear_card.set_value(
            gear_item.text if gear_item else "--",
            "ZC 0x101" if gear_item else "等待 0x101",
            "accent" if gear_item else "muted",
        )
        self.mode_card.set_value(
            mode_item.text if mode_item else "--",
            "ZC 0x101" if mode_item else "等待 0x101",
            "normal" if mode_item else "muted",
        )

        target_torque = self.store.get(vehicle_bus, 0x101, "目标转矩")
        target_speed = self.store.get(vehicle_bus, 0x101, "目标转速")
        if target_torque or target_speed:
            self.drive_request.setText(
                f"{target_torque.text if target_torque else '—'}  ·  "
                f"{target_speed.text if target_speed else '—'}"
            )
        else:
            self.drive_request.setText("等待整车 CAN")

        self._set_measure(self.motor_rpm_card, self.store.get(vehicle_bus, 0x121, "电机转速"))
        self._set_measure(self.torque_card, self.store.get(vehicle_bus, 0x121, "电机转矩"))
        dc_voltage_item = self.store.get(vehicle_bus, 0x123, "直流电压")
        dc_current_item = self.store.get(vehicle_bus, 0x123, "直流电流")
        self._set_measure(self.dc_voltage_card, dc_voltage_item)
        self._set_measure(self.dc_current_card, dc_current_item)
        self._set_measure(self.motor_temp_card, self.store.get(vehicle_bus, 0x122, "电机温度"))
        self._set_measure(self.mcu_temp_card, self.store.get(vehicle_bus, 0x122, "MCU温度"))

        brake = self.store.get(vehicle_bus, 0x101, "脚刹")
        hand = self.store.get(vehicle_bus, 0x101, "手刹")
        if brake or hand:
            brake_text = "刹车" if (brake and brake.text == "踩下") or (hand and hand.text == "拉起") else "松开"
            self.brake_card.set_value(
                brake_text,
                "脚刹/手刹",
                "amber" if brake_text == "刹车" else "normal",
            )
        else:
            self.brake_card.set_value("--", "等待 0x101", "muted")

        voltage = self.store.number(dc_voltage_item)
        current = self.store.number(dc_current_item)
        if voltage is not None and current is not None:
            self.power_card.set_value(f"{voltage * current / 1000.0:.1f}", "V × A", "accent")
        else:
            self.power_card.set_value("--", "等待直流侧", "muted")

        # battery / BMS
        pack_voltage_item = self.store.first_signal(
            (
                (battery_bus, 0x005, "BMS汇总 HV4", False),
                (vehicle_bus, 0x201, "总电压", False),
            )
        )
        pack_current_item = self.store.first_signal(
            (
                (battery_bus, 0x005, "BMS汇总电流", False),
                (vehicle_bus, 0x201, "总电流（G474固件换算，0.1 A/count，回绕）", False),
                (vehicle_bus, 0x201, "总电流（协议表，1 A/count）", False),
            )
        )
        pack_voltage = self.store.number(pack_voltage_item)
        pack_current = self.store.number(pack_current_item)
        soc: float | None = None
        if pack_voltage is not None:
            low = self.settings.battery_min_v
            high = self.settings.battery_max_v
            soc = max(0.0, min(100.0, (pack_voltage - low) / max(0.01, high - low) * 100.0))
        charging = bool(pack_current is not None and pack_current < -0.1)
        self.battery_icon.set_state(
            soc,
            f"{pack_voltage:.1f} V" if pack_voltage is not None else "-- V",
            f"{pack_current:+.1f} A" if pack_current is not None else "-- A",
            charging,
        )
        self.bms_source.setText(
            f"BMS · {battery_bus} 0x005 / 0x00B" if pack_voltage_item else "BMS · WAITING"
        )

        self._set_measure(self.soc_card, None, override=(
            f"{soc:.0f}" if soc is not None else "--", "%", "ESTIMATED · NOT BMS SOC"
        ))
        self._set_measure(self.pack_voltage_card, pack_voltage_item)
        self._set_measure(self.pack_current_card, pack_current_item)

        cell_max = self.store.signal_number(battery_bus, 0x005, "BMS汇总最高单体电压")
        cell_min = self.store.signal_number(battery_bus, 0x005, "BMS汇总最低单体电压")
        if cell_max is None or cell_min is None:
            low_cell, high_cell = self.store.cell_range()
            cell_min = cell_min if cell_min is not None else low_cell
            cell_max = cell_max if cell_max is not None else high_cell
        if cell_max is not None and cell_min is not None:
            delta = max(0.0, cell_max - cell_min)
            self.cell_max_card.set_value(f"{cell_max:.3f}", "SUMMARY / CELLS", "normal")
            self.cell_min_card.set_value(f"{cell_min:.3f}", "SUMMARY / CELLS", "normal")
            self.cell_delta_card.set_value(
                f"{delta:.3f}",
                "MAX − MIN",
                "amber" if delta > 0.08 else "accent",
            )
        else:
            for card in (self.cell_max_card, self.cell_min_card, self.cell_delta_card):
                card.set_value("--", "等待 BMS", "muted")

        temp_item = self.store.first_signal(
            (
                (battery_bus, 0x005, "BMS汇总最高温度", False),
                (battery_bus, 0x010, "最高温度", False),
            )
        )
        self._set_measure(self.battery_temp_card, temp_item)

        bms_fault = self.store.get(battery_bus, 0x006, "BMS总故障")
        bms_state = self.store.get(battery_bus, 0x300, "采集板状态")
        if bms_fault is not None:
            self.bms_state_card.set_value(
                "FAULT" if bms_fault.text == "有故障" else "OK",
                "0x006",
                "red" if bms_fault.text == "有故障" else "accent",
            )
        elif bms_state is not None:
            self.bms_state_card.set_value(
                bms_state.text,
                "0x300",
                "accent" if bms_state.text == "正常" else "amber",
            )
        else:
            self.bms_state_card.set_value("--", "等待 BMS", "muted")

        self.cell_map.set_cells(
            self.store.cells,
            self.settings.cell_min_v,
            self.settings.cell_max_v,
        )
        self.cell_count_label.setText(f"{len(self.store.cells)} / 96")

        self.vehicle_extra_panel.set_values(
            self._collect_fields(VEHICLE_EXTRA_FIELDS, vehicle_bus)
        )
        self.bms_extra_panel.set_values(
            self._collect_fields(BMS_EXTRA_FIELDS, battery_bus)
        )
        self.zc_bms_panel.set_values(
            self._collect_fields(ZC_BMS_FIELDS, vehicle_bus)
        )

        board_values: dict[str, str] = {}
        for board_index in range(4):
            can_id = 0x10 + board_index
            for _id, name, _label in BOARD_FIELDS:
                item = self.store.get(battery_bus, can_id, name)
                board_values[field_key(can_id, name)] = item.text if item else "--"
        self.board_panel.set_values(board_values)

        temperature_values: dict[str, str] = {}
        for frame_id in (*range(0x200, 0x204), *range(0x210, 0x214)):
            board_index = (frame_id & 0x0F) + 1
            start = 1 if frame_id < 0x210 else 5
            for temp_index in range(start, start + 4):
                name = f"B{board_index} 温度{temp_index}"
                item = self.store.get(battery_bus, frame_id, name)
                temperature_values[field_key(frame_id, name)] = (
                    item.text if item else "--"
                )
        self.temperature_panel.set_values(temperature_values)

        if self.cd_panel.isVisible():
            self.cd_panel.set_values(self._collect_fields(CD_FIELDS, "CD", True))

        health_values: dict[str, str] = {}
        for role, can_id, _label in HEALTH_SPECS:
            bus = vehicle_bus if role == "vehicle" else battery_bus
            age = self.store.frame_age(bus, can_id)
            health_values[f"{role}:{can_id:03X}"] = (
                "MISSING"
                if age is None
                else (f"STALE {age:.1f}s" if age > 2.0 else f"OK {age:.1f}s")
            )
        self.health_panel.set_values(health_values)

        # faults: keep vehicle and battery sources separate
        battery_faults: list[str] = []
        bms_fault_item = self.store.get(battery_bus, 0x00B, "当前故障项")
        if bms_fault_item and not self._is_clear(bms_fault_item.text):
            battery_faults.append(f"BMS {bms_fault_item.text}")
        if bms_fault is not None and bms_fault.text == "有故障":
            battery_faults.append("BMS 0x006 总故障")
        vehicle_faults: list[str] = []
        vehicle_grade = self.store.get(vehicle_bus, 0x122, "故障等级")
        if vehicle_grade and not self._is_clear(vehicle_grade.text):
            vehicle_faults.append(f"MCU {vehicle_grade.text}")
        vehicle_bms_fault = self.store.get(vehicle_bus, 0x00B, "当前故障项")
        if vehicle_bms_fault and not self._is_clear(vehicle_bms_fault.text):
            vehicle_faults.append(f"BMS {vehicle_bms_fault.text}")
        self.vehicle_fault.set_fault(" · ".join(vehicle_faults), bool(vehicle_faults))
        self.battery_fault_banner.set_fault(
            " · ".join(battery_faults), bool(battery_faults)
        )

        # footer
        self._refresh_footer(now_age)

    def _refresh_footer(self, now_age: float) -> None:
        fresh = now_age < 2.5
        if self._connection_state in ("online", "connecting"):
            self.footer_last.setText(
                f"last frame {'now' if fresh else f'{now_age:.1f}s ago'}"
            )
        else:
            self.footer_last.setText("last frame —")
        self.footer_gap.setText(f"seq gap {self.store.seq_gaps}")
        self.footer_fw.setText(f"fw {self._firmware}")

    def _collect_fields(self, specs, bus: str, extended: bool = False) -> dict[str, str]:
        values: dict[str, str] = {}
        for can_id, name, _label in specs:
            item = self.store.get(bus, can_id, name, extended)
            values[field_key(can_id, name)] = item.text if item else "--"
        return values

    @staticmethod
    def _is_clear(text: str) -> bool:
        return text.strip() in ("", "无", "无故障", "无历史故障", "无故障。")

    def _set_measure(self, card: MetricCard, item, override=None) -> None:
        if override is not None:
            value, unit, subtitle = override
            card.set_value(value, subtitle, "muted" if value == "--" else "normal", unit)
            return
        value, unit = self._value_text(item)
        if item is None:
            card.set_value("--", "等待数据", "muted")
            return
        card.set_value(
            value,
            "LIVE" if self.store.age() < 2.5 else "STALE",
            "normal" if self.store.age() < 2.5 else "muted",
            unit,
        )

    # ----------------------------------------------------------------- close
    def closeEvent(self, event) -> None:
        self._ui_timer.stop()
        self._rate_timer.stop()
        if self._transport is not None:
            self._transport.close()
        if hasattr(self, "history_page"):
            self.history_page.shutdown()
        super().closeEvent(event)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="WCAN vehicle/BMS data terminal")
    parser.add_argument("--host", default=None, help="ESP32 host or ws:// URL")
    parser.add_argument("--no-connect", action="store_true", help="UI-only debug mode")
    parser.add_argument("--demo", action="store_true", help="Run with synthetic CAN frames")
    args = parser.parse_args(argv)

    settings = AppSettings.load()
    if args.host:
        settings.host = args.host
        settings.normalise()

    app = QApplication(sys.argv[:1])
    app.setApplicationName("WCAN PC Upper")
    app.setStyle("Fusion")
    app.setStyleSheet(theme.STYLESHEET)

    window = MainWindow(
        settings,
        auto_connect=not args.no_connect and not args.demo,
        demo=args.demo,
    )
    window.show()
    return app.exec()


if __name__ == "__main__":
    raise SystemExit(main())
