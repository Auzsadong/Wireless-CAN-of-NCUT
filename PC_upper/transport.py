"""The only network dependency of the terminal: Qt's WebSocket client."""

from __future__ import annotations

import json
import time

from PySide6.QtCore import QObject, QTimer, QUrl, Signal
from PySide6.QtNetwork import QAbstractSocket, QNetworkProxy
from PySide6.QtWebSockets import QWebSocket

# The board is a direct LAN/AP device. System HTTP proxies break Qt WebSocket
# connections on some Windows setups ("proxy type is invalid").
QNetworkProxy.setApplicationProxy(QNetworkProxy(QNetworkProxy.ProxyType.NoProxy))


class EspWebSocket(QObject):
    connected = Signal()
    disconnected = Signal()
    status_changed = Signal(str, str)  # state, detail
    info_received = Signal(dict)
    stats_received = Signal(dict)
    batch_received = Signal(bytes)

    def __init__(self, url: str, parent: QObject | None = None) -> None:
        super().__init__(parent)
        self._url = url
        self._manual_close = False
        self._ws = QWebSocket("", parent=self)
        self._ws.connected.connect(self._on_connected)
        self._ws.disconnected.connect(self._on_disconnected)
        self._ws.textMessageReceived.connect(self._on_text)
        self._ws.binaryMessageReceived.connect(self._on_binary)
        self._ws.errorOccurred.connect(self._on_error)

        self._retry = QTimer(self)
        self._retry.setSingleShot(True)
        self._retry.setInterval(2000)
        self._retry.timeout.connect(self.open)
        self._retry.start(0)

        self._last_binary = 0.0
        self._have_binary = False
        self._idle_watchdog = QTimer(self)
        self._idle_watchdog.setInterval(1000)
        self._idle_watchdog.timeout.connect(self._check_idle)
        self._idle_watchdog.start()

    @property
    def url(self) -> str:
        return self._url

    def set_url(self, url: str) -> None:
        if url == self._url:
            return
        self._url = url
        self.reconnect()

    def open(self) -> None:
        if self._ws.state() in (
            QAbstractSocket.SocketState.ConnectedState,
            QAbstractSocket.SocketState.ConnectingState,
        ):
            return
        self._manual_close = False
        self.status_changed.emit("connecting", self._url)
        self._ws.open(QUrl(self._url))

    def reconnect(self) -> None:
        self._manual_close = True
        self._retry.stop()
        self._ws.close()
        self._manual_close = False
        self._retry.start(0)

    def close(self) -> None:
        self._manual_close = True
        self._retry.stop()
        self._ws.close()

    def _on_connected(self) -> None:
        self._manual_close = False
        self._last_binary = time.monotonic()
        self._have_binary = False
        self.status_changed.emit("online", self._url)
        self.connected.emit()

    def _check_idle(self) -> None:
        if not self._have_binary:
            return
        if self._ws.state() != QAbstractSocket.SocketState.ConnectedState:
            return
        if time.monotonic() - self._last_binary < 10.0:
            return
        # Server or link can half-die while TCP still looks open. Force a
        # reconnect rather than showing "connected" with a frozen frame list.
        self.status_changed.emit("stale", self._url)
        self.reconnect()

    def _on_disconnected(self) -> None:
        self.status_changed.emit("offline", self._url)
        self.disconnected.emit()
        if not self._manual_close:
            self._retry.start(2000)

    def _on_error(self, _error: QAbstractSocket.SocketError) -> None:
        self.status_changed.emit("error", self._ws.errorString())
        if not self._manual_close and self._ws.state() != QAbstractSocket.SocketState.ConnectedState:
            self._retry.start(2000)

    def _on_text(self, message: str) -> None:
        try:
            payload = json.loads(message)
        except ValueError:
            return
        if not isinstance(payload, dict):
            return
        kind = payload.get("type")
        if kind == "info":
            self.info_received.emit(payload)
        elif kind == "stats":
            self.stats_received.emit(payload)

    def _on_binary(self, message) -> None:
        self._last_binary = time.monotonic()
        self._have_binary = True
        self.batch_received.emit(bytes(message))
