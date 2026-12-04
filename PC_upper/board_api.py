"""Small asynchronous client for the ESP32 admin CAN TX API.

The live data path is WebSocket; this client is only used by the explicit
charging controls on the battery page. Passwords are never persisted.
"""

from __future__ import annotations

import json
from urllib.parse import urlencode

from PySide6.QtCore import QObject, QTimer, QUrl, Signal
from PySide6.QtNetwork import QNetworkAccessManager, QNetworkReply, QNetworkRequest


class BoardApi(QObject):
    login_result = Signal(bool, str)
    tx_status = Signal(int, int, bool)  # token, status, acked
    error = Signal(str)

    def __init__(self, base_url: str, parent: QObject | None = None) -> None:
        super().__init__(parent)
        self._base = base_url.rstrip("/")
        self._token: str | None = None
        self._manager = QNetworkAccessManager(self)

    def set_base(self, base_url: str) -> None:
        self._base = base_url.rstrip("/")

    @property
    def has_token(self) -> bool:
        return bool(self._token)

    def clear_token(self) -> None:
        self._token = None

    def login(self, password: str) -> None:
        body = urlencode({"password": password}).encode("utf-8")
        request = self._form_request("/api/auth/login")
        reply = self._manager.post(request, body)
        reply.finished.connect(lambda: self._finish_login(reply))

    def _finish_login(self, reply: QNetworkReply) -> None:
        payload = self._read_json(reply)
        if payload and payload.get("ok") and payload.get("token"):
            self._token = str(payload["token"])
            self.login_result.emit(True, "管理员登录成功")
        else:
            self._token = None
            detail = (payload or {}).get("error") or f"HTTP {reply.attribute(QNetworkRequest.Attribute.HttpStatusCodeAttribute)}"
            self.login_result.emit(False, str(detail))
        reply.deleteLater()

    def send_can(
        self,
        channel: int,
        can_id: int,
        data: bytes,
        *,
        extended: bool = False,
    ) -> None:
        if not self._token:
            self.error.emit("发送需要管理员登录")
            return
        body = urlencode(
            {
                "channel": str(channel),
                "id": f"0x{can_id:X}",
                "ext": "1" if extended else "0",
                "rtr": "0",
                "dlc": str(len(data)),
                "data": data.hex(),
                "confirm": "1",
            }
        ).encode("utf-8")
        request = self._form_request("/api/can/tx", auth=True)
        reply = self._manager.post(request, body)
        reply.finished.connect(lambda: self._finish_send(reply))

    def _finish_send(self, reply: QNetworkReply) -> None:
        payload = self._read_json(reply)
        if not payload or not payload.get("ok"):
            if reply.attribute(QNetworkRequest.Attribute.HttpStatusCodeAttribute) == 401:
                self._token = None
            self.error.emit(str((payload or {}).get("error") or "发送请求失败"))
            reply.deleteLater()
            return
        token = int(payload.get("token", 0))
        reply.deleteLater()
        self._poll(token, 0)

    def _poll(self, token: int, attempt: int) -> None:
        request = self._form_request(f"/api/can/tx?token={token}", auth=True, get=True)
        reply = self._manager.get(request)
        reply.finished.connect(lambda: self._finish_poll(reply, token, attempt))

    def _finish_poll(self, reply: QNetworkReply, token: int, attempt: int) -> None:
        payload = self._read_json(reply)
        reply.deleteLater()
        if not payload or not payload.get("ok"):
            if reply.attribute(QNetworkRequest.Attribute.HttpStatusCodeAttribute) == 401:
                self._token = None
            self.error.emit("ACK 查询失败")
            return
        status = int(payload.get("status", 3))
        acked = bool(payload.get("acked", False))
        if status in (0, 1, 4) or acked or attempt >= 20:
            self.tx_status.emit(token, status, acked)
            return
        QTimer.singleShot(150, lambda: self._poll(token, attempt + 1))

    def _form_request(self, path: str, auth: bool = False, get: bool = False) -> QNetworkRequest:
        request = QNetworkRequest(QUrl(self._base + path))
        request.setHeader(
            QNetworkRequest.KnownHeaders.ContentTypeHeader,
            "application/x-www-form-urlencoded",
        )
        if auth and self._token:
            request.setRawHeader(b"Authorization", f"Bearer {self._token}".encode("ascii"))
        return request

    @staticmethod
    def _read_json(reply: QNetworkReply) -> dict | None:
        try:
            raw = bytes(reply.readAll())
            if not raw:
                return None
            value = json.loads(raw.decode("utf-8"))
            return value if isinstance(value, dict) else None
        except (ValueError, UnicodeDecodeError):
            return None
