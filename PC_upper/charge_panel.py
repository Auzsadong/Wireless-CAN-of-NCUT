"""Explicit charging controls for the battery page (NW 0x099)."""

from __future__ import annotations

from PySide6.QtWidgets import (
    QFrame,
    QHBoxLayout,
    QInputDialog,
    QLabel,
    QLineEdit,
    QMessageBox,
    QPushButton,
    QVBoxLayout,
    QWidget,
)

import theme
from board_api import BoardApi


class ChargeControl(QFrame):
    def __init__(self, api: BoardApi, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.setObjectName("hero")
        self._api = api
        self._channel: int | None = None
        self._pending_on: bool | None = None
        self._build_ui()
        self._api.login_result.connect(self._on_login_result)
        self._api.tx_status.connect(self._on_tx_status)
        self._api.error.connect(self._on_error)

    def _build_ui(self) -> None:
        layout = QVBoxLayout(self)
        layout.setContentsMargins(14, 10, 14, 12)
        layout.setSpacing(7)

        heading = QHBoxLayout()
        title = QLabel("充电控制  ·  NW 0x099")
        title.setObjectName("sectionTitle")
        self.channel_label = QLabel("等待 NW 通道")
        self.channel_label.setObjectName("tiny")
        heading.addWidget(title)
        heading.addStretch(1)
        heading.addWidget(self.channel_label)
        layout.addLayout(heading)

        row = QHBoxLayout()
        row.setSpacing(8)
        self.on_button = QPushButton("充电上电")
        self.on_button.clicked.connect(lambda: self._request_charge(True))
        self.off_button = QPushButton("充电下电")
        self.off_button.clicked.connect(lambda: self._request_charge(False))
        self.login_button = QPushButton("登录管理员")
        self.login_button.setObjectName("ghost")
        self.login_button.clicked.connect(self._login)
        row.addWidget(self.on_button)
        row.addWidget(self.off_button)
        row.addWidget(self.login_button)
        row.addStretch(1)
        layout.addLayout(row)

        self.status_label = QLabel("未登录；充电命令需要 ESP32 管理员密码")
        self.status_label.setObjectName("tiny")
        self.status_label.setWordWrap(True)
        layout.addWidget(self.status_label)

        self._set_buttons_enabled(False)

    def set_channel(self, channel: int | None) -> None:
        self._channel = channel
        if channel is None:
            self.channel_label.setText("未映射 NW 通道")
            self.channel_label.setStyleSheet(f"color:{theme.AMBER};")
        else:
            self.channel_label.setText(f"CAN{channel} = NW")
            self.channel_label.setStyleSheet(f"color:{theme.ACCENT};")
        self._set_buttons_enabled(channel is not None)

    def _set_buttons_enabled(self, enabled: bool) -> None:
        self.on_button.setEnabled(enabled)
        self.off_button.setEnabled(enabled)

    def _request_charge(self, on: bool) -> None:
        if self._channel is None:
            self.status_label.setText("当前没有 NW 通道，检查设置里的通道映射")
            return
        action = "充电上电" if on else "充电下电"
        answer = QMessageBox.question(
            self,
            f"确认{action}",
            f"将向 CAN{self._channel}（NW）发送标准帧 0x099：\n"
            f"{'11 11 11 11 11 11 11 11' if on else '11 11 11 11 11 11 11 00'}\n\n"
            "实际高压状态以 BMS 反馈为准，继续？",
        )
        if answer != QMessageBox.StandardButton.Yes:
            return
        if not self._api.has_token:
            self._pending_on = on
            self._login()
            return
        self._send(on)

    def _login(self) -> None:
        password, ok = QInputDialog.getText(
            self,
            "管理员登录",
            "ESP32 管理员密码（只用于本次运行，不写入磁盘）：",
            QLineEdit.EchoMode.Password,
        )
        if not ok or not password:
            self.status_label.setText("已取消登录")
            self._pending_on = None
            return
        self.status_label.setText("正在登录 ESP32…")
        self._api.login(password)

    def _on_login_result(self, ok: bool, detail: str) -> None:
        if not ok:
            self.status_label.setText(f"登录失败：{detail}")
            self._pending_on = None
            return
        self.status_label.setText("管理员已登录")
        if self._pending_on is not None:
            pending = self._pending_on
            self._pending_on = None
            self._send(pending)

    def _send(self, on: bool) -> None:
        if self._channel is None:
            return
        data = bytes([0x11] * 8) if on else bytes([0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x00])
        self.status_label.setText("正在发送 0x099…")
        self._api.send_can(self._channel, 0x099, data)

    def _on_tx_status(self, _token: int, status: int, acked: bool) -> None:
        if acked or status == 0:
            self.status_label.setText("0x099 已上总线并收到 ACK")
        elif status == 1:
            self.status_label.setText(
                f"0x099 发送失败：CAN{self._channel} 无 ACK/总线错误；"
                f"确认该通道已接线、终端正常，且总线上有第二个节点 ACK"
            )
        elif status == 4:
            self.status_label.setText("0x099 发送超时")
        elif status == 2:
            self.status_label.setText("CAN 忙，稍后重试")
        else:
            self.status_label.setText(f"0x099 已入队（status={status}）")

    def _on_error(self, message: str) -> None:
        self.status_label.setText(f"充电控制：{message}")
