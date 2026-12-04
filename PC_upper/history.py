"""SD card WCN historical import, streaming decode, and curve replay."""

from __future__ import annotations

import json
import os
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile
from collections import deque
from dataclasses import dataclass
from threading import Event

from PySide6.QtCore import QDateTime, QObject, Qt, QThread, QTimer, QUrl, Signal
from PySide6.QtNetwork import QNetworkAccessManager, QNetworkReply, QNetworkRequest
from PySide6.QtWidgets import (
    QComboBox,
    QDateTimeEdit,
    QDialog,
    QDialogButtonBox,
    QFileDialog,
    QCheckBox,
    QFrame,
    QGridLayout,
    QHBoxLayout,
    QLabel,
    QMessageBox,
    QProgressBar,
    QPushButton,
    QScrollArea,
    QTableWidget,
    QTableWidgetItem,
    QVBoxLayout,
    QWidget,
    QHeaderView,
)

from curve_page import SERIES, SERIES_BY_KEY, CurvePicker
from mini_curve_page import MiniCurvePanel
from curve_values import curve_values
from frames import CanFrame
from settings import AppSettings
from store import SignalStore


# --------------------------------------------------------------------------- WCN

@dataclass
class WcnHeader:
    flags: int
    record_size: int
    start_uptime_us: int
    start_unix_s: int


class WcnStreamParser:
    """Incremental parser for the 64 B WCN header + 24 B CanRecordV1 records."""

    def __init__(self) -> None:
        self._buffer = bytearray()
        self.header: WcnHeader | None = None
        self.footer_seen = False
        self.error: str | None = None
        self._first_record_us: int | None = None

    def feed(self, data: bytes) -> list[tuple[CanFrame, float]]:
        self._buffer.extend(data)
        frames: list[tuple[CanFrame, float]] = []
        if self.header is None:
            if len(self._buffer) < 64:
                return frames
            header = bytes(self._buffer[:64])
            if header[:4] != b"WCAN" or header[5] < 64:
                self.error = "not a WCAN file"
                self._buffer.clear()
                return frames
            header_size = header[5]
            if len(self._buffer) < header_size:
                return frames
            record_size = int.from_bytes(header[12:14], "little")
            if record_size != 24:
                self.error = "unsupported WCN record size"
                self._buffer.clear()
                return frames
            self.header = WcnHeader(
                flags=int.from_bytes(header[6:8], "little"),
                record_size=record_size,
                start_uptime_us=int.from_bytes(header[16:24], "little"),
                start_unix_s=int.from_bytes(header[24:32], "little"),
            )
            del self._buffer[:header_size]

        while len(self._buffer) >= 24:
            raw = bytes(self._buffer[:24])
            if raw[:4] == b"WEND":
                self.footer_seen = True
                del self._buffer[:24]
                break
            channel = raw[0]
            if channel not in (1, 2):
                # Skip malformed record and keep the stream alive.
                del self._buffer[:24]
                continue
            dlc = min(raw[3], 8)
            timestamp_us = int.from_bytes(raw[8:16], "little")
            if self._first_record_us is None:
                self._first_record_us = timestamp_us
            frame = CanFrame(
                channel=channel,
                extended=bool(raw[1] & 0x01),
                rtr=bool(raw[2] & 0x01),
                dlc=dlc,
                can_id=int.from_bytes(raw[4:8], "little"),
                timestamp_us=timestamp_us,
                data=bytes(raw[16 : 16 + dlc]),
            )
            frames.append((frame, self._epoch(timestamp_us)))
            del self._buffer[:24]
        return frames

    def _epoch(self, timestamp_us: int) -> float:
        header = self.header
        first = self._first_record_us
        if header is None or first is None:
            return timestamp_us / 1_000_000.0
        # Record timestamps come from the STM32 uptime counter, while the
        # header start uptime is ESP32-local. Anchor the record series to the
        # first record and use the header's Unix time as the wall-clock base.
        return header.start_unix_s + (timestamp_us - first) / 1_000_000.0


# ----------------------------------------------------------------------- download

class WcnDownloadWorker(QThread):
    sample_ready = Signal(float, object)
    progress = Signal(int, int, str)
    completed = Signal(str, float, float, int)
    failed = Signal(str)

    BATCH_FILES = 128
    BATCH_ATTEMPTS = 3

    def __init__(
        self,
        base_url: str,
        files: list[str],
        settings: AppSettings,
    ) -> None:
        super().__init__()
        self._base = base_url.rstrip("/")
        self._files = sorted(files)
        self._settings = settings
        self._cancel = Event()
        self._errors: list[str] = []
        self._frames_total = 0
        self._processed = 0
        self._min_time = float("inf")
        self._max_time = float("-inf")
        self._last_sample = float("-inf")
        self._wall_offset: float | None = None
        self._last_aligned = float("-inf")
        self._store = SignalStore()

    def cancel(self) -> None:
        self._cancel.set()

    def run(self) -> None:
        try:
            total = len(self._files)
            for start in range(0, total, self.BATCH_FILES):
                if self._cancel.is_set():
                    break
                batch = self._files[start : start + self.BATCH_FILES]
                self._download_batch(batch, start, total)
            self._finish()
        except Exception as error:  # network, ZIP, WCN, decode
            if self._cancel.is_set():
                self.completed.emit("已取消", 0.0, 0.0, self._frames_total)
            else:
                self.failed.emit(str(error))

    def _download_batch(self, names: list[str], start: int, total: int) -> None:
        body = urllib.parse.urlencode([("name", name) for name in names]).encode()
        request = urllib.request.Request(
            self._base + "/api/sd/download_batch",
            data=body,
            method="POST",
            headers={
                "Content-Type": "application/x-www-form-urlencoded",
                "Cache-Control": "no-store",
            },
        )
        last_error: Exception | None = None
        for attempt in range(self.BATCH_ATTEMPTS):
            if self._cancel.is_set():
                return
            temp_path = ""
            try:
                self.progress.emit(
                    self._processed,
                    total,
                    f"ZIP 批量 {start + 1}-{start + len(names)} / {total}"
                    + (f" · 重试 {attempt + 1}/{self.BATCH_ATTEMPTS}" if attempt else ""),
                )
                fd, temp_path = tempfile.mkstemp(prefix="wcan_history_", suffix=".zip")
                os.close(fd)
                with urllib.request.urlopen(request, timeout=120) as response:
                    with open(temp_path, "wb") as handle:
                        while not self._cancel.is_set():
                            chunk = response.read(65536)
                            if not chunk:
                                break
                            handle.write(chunk)
                if self._cancel.is_set():
                    return
                with zipfile.ZipFile(temp_path) as archive:
                    for info in archive.infolist():
                        if self._cancel.is_set():
                            return
                        if info.is_dir():
                            continue
                        try:
                            with archive.open(info) as stream:
                                self._consume_wcn(info.filename, stream, total)
                        except Exception as error:
                            self._errors.append(f"{info.filename}: {error}")
                return
            except urllib.error.HTTPError as error:
                try:
                    detail = error.read().decode("utf-8", errors="replace").strip()
                except Exception:
                    detail = ""
                last_error = RuntimeError(
                    f"HTTP {error.code}: {detail or error.reason}"
                )
                if attempt + 1 < self.BATCH_ATTEMPTS:
                    time.sleep(0.6)
            except Exception as error:
                last_error = error
                if attempt + 1 < self.BATCH_ATTEMPTS:
                    time.sleep(0.6)
            finally:
                if temp_path:
                    try:
                        os.unlink(temp_path)
                    except OSError:
                        pass
        for name in names:
            self._errors.append(f"{name}: {last_error}")
        self._processed += len(names)

    def _consume_wcn(self, name: str, stream, total: int) -> None:
        parser = WcnStreamParser()
        local_last = float("-inf")
        bytes_read = 0
        last_report = 0
        while not self._cancel.is_set():
            chunk = stream.read(65536)
            if not chunk:
                break
            bytes_read += len(chunk)
            for frame, epoch in parser.feed(chunk):
                raw_epoch = frame.timestamp_us / 1_000_000.0
                if self._wall_offset is None:
                    # Anchor the whole multi-file import once, using the raw
                    # 64-bit record clock. Re-anchoring per file collapses
                    # several files created within the same second.
                    self._wall_offset = epoch - raw_epoch
                    aligned = epoch
                else:
                    aligned = self._wall_offset + raw_epoch
                    if aligned < self._last_aligned - 1.0:
                        # STM32/ESP32 clock restarted; use this file's header.
                        self._wall_offset = epoch - raw_epoch
                        aligned = epoch
                self._last_aligned = aligned
                self._frames_total += 1
                self._min_time = min(self._min_time, aligned)
                self._max_time = max(self._max_time, aligned)
                self._store.ingest(
                    frame,
                    self._settings.bus_for_channel(frame.channel),
                )
                if aligned - local_last >= 0.5:
                    values = curve_values(self._store, self._settings)
                    if any(value is not None for value in values.values()):
                        self.sample_ready.emit(aligned, values)
                    local_last = aligned
            if bytes_read - last_report >= 1024 * 1024:
                last_report = bytes_read
                self.progress.emit(
                    self._processed,
                    total,
                    f"{name.rsplit('/', 1)[-1]} · {bytes_read / (1024 * 1024):.1f} MB",
                )
        self._processed += 1
        if parser.error:
            self._errors.append(f"{name}: {parser.error}")
        self.progress.emit(
            self._processed,
            total,
            f"{name.rsplit('/', 1)[-1]} · {bytes_read / (1024 * 1024):.2f} MB",
        )

    def _finish(self) -> None:
        if self._frames_total > 0:
            values = curve_values(self._store, self._settings)
            if any(value is not None for value in values.values()):
                self.sample_ready.emit(self._max_time, values)
            message = f"已导入 {self._frames_total:,} 帧"
            if self._errors:
                message += f"；跳过 {len(self._errors)} 个文件"
            self.completed.emit(
                message,
                self._min_time,
                self._max_time,
                self._frames_total,
            )
        elif self._cancel.is_set():
            self.completed.emit("已取消", 0.0, 0.0, self._frames_total)
        elif self._errors:
            self.failed.emit("；".join(self._errors[:3]))
        else:
            self.failed.emit("没有读到可绘制数据")


# --------------------------------------------------------------------- SD listing

class SdListClient(QObject):
    folders_ready = Signal(list)
    files_ready = Signal(list)
    power_cycle_ready = Signal(bool, str)
    error = Signal(str)

    def __init__(self, base_url: str, parent: QObject | None = None) -> None:
        super().__init__(parent)
        self._base = base_url.rstrip("/")
        self._manager = QNetworkAccessManager(self)

    def set_base(self, base_url: str) -> None:
        self._base = base_url.rstrip("/")

    def fetch_folders(self) -> None:
        self._get(
            "/api/sd/folders",
            lambda payload: self.folders_ready.emit(payload.get("folders", [])),
        )

    def fetch_files(self, folder: str) -> None:
        path = "/api/sd/files?folder=" + urllib.parse.quote(folder, safe="")
        self._get(path, lambda payload: self.files_ready.emit(payload.get("files", [])))

    def power_cycle(self) -> None:
        request = QNetworkRequest(QUrl(self._base + "/api/sd/power_cycle"))
        request.setHeader(QNetworkRequest.KnownHeaders.ContentTypeHeader, "application/json")
        reply = self._manager.post(request, b"{}")
        reply.finished.connect(lambda: self._power_cycle_done(reply))

    def _power_cycle_done(self, reply: QNetworkReply) -> None:
        try:
            ok = reply.error() == QNetworkReply.NetworkError.NoError
            self.power_cycle_ready.emit(ok, "" if ok else reply.errorString())
        finally:
            reply.deleteLater()

    def _get(self, path: str, callback) -> None:
        request = QNetworkRequest(QUrl(self._base + path))
        request.setRawHeader(b"Cache-Control", b"no-store")
        reply = self._manager.get(request)
        reply.finished.connect(lambda: self._finish(reply, callback))

    def _finish(self, reply: QNetworkReply, callback) -> None:
        try:
            raw = bytes(reply.readAll())
            payload = json.loads(raw.decode("utf-8"))
            if not isinstance(payload, dict):
                raise ValueError("invalid JSON")
            callback(payload)
        except Exception as error:
            self.error.emit(str(error))
        finally:
            reply.deleteLater()


# -------------------------------------------------------------------------- page

class HistoryPage(QWidget):
    WINDOW_CHOICES = ((300, "5 min"), (600, "10 min"), (1800, "30 min"),
                      (3600, "1 h"), (7200, "2 h"), (10800, "3 h"))

    def __init__(self, settings: AppSettings, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.settings = settings
        self._files: list[dict] = []
        self._folders: list[dict] = []
        self._checks: list[QCheckBox] = []
        self._batch_pending = 0
        self._batch_files: list[dict] = []
        self._batch_select_all = False
        self._worker: WcnDownloadWorker | None = None
        self._client = SdListClient(settings.http_base, self)
        self._min_time: float | None = None
        self._max_time: float | None = None
        self._selected_keys = ["speed", "pack_voltage", "brake"]
        self._data: dict[str, deque[tuple[float, float]]] = {}
        self._panels: dict[str, MiniCurvePanel] = {}
        self._grid_specs: list = []
        self._view_start = time.time() - 1800.0
        self._view_end = time.time()
        self._build_ui()
        self._refresh_grid()
        self._client.folders_ready.connect(self._folders_loaded)
        self._client.files_ready.connect(self._files_loaded)
        self._client.power_cycle_ready.connect(self._power_cycle_done)
        self._client.error.connect(self._list_error)
        self.refresh()

    def set_settings(self, settings: AppSettings) -> None:
        self.settings = settings
        self._client.set_base(settings.http_base)
        self.refresh()

    def _build_ui(self) -> None:
        outer = QVBoxLayout(self)
        outer.setContentsMargins(0, 4, 0, 0)
        outer.setSpacing(10)

        panel = QFrame()
        panel.setObjectName("hero")
        panel_layout = QVBoxLayout(panel)
        panel_layout.setContentsMargins(14, 9, 14, 9)
        panel_layout.setSpacing(7)

        title_row = QHBoxLayout()
        title = QLabel("历史数据回放")
        title.setObjectName("sectionHeading")
        hint = QLabel("从 SD 卡流式导入 .WCN，下载过程中逐步绘制")
        hint.setObjectName("tiny")
        title_row.addWidget(title)
        title_row.addStretch(1)
        title_row.addWidget(hint)
        panel_layout.addLayout(title_row)

        folder_row = QHBoxLayout()
        folder_row.setSpacing(8)
        folder_row.addWidget(self._label("文件夹"))
        self.folder_combo = QComboBox()
        self.folder_combo.setMinimumWidth(210)
        self.folder_combo.currentIndexChanged.connect(self._folder_changed)
        folder_row.addWidget(self.folder_combo)
        refresh = QPushButton("刷新")
        refresh.clicked.connect(self.refresh)
        folder_row.addWidget(refresh)
        self.sd_reset_button = QPushButton("SD 复位")
        self.sd_reset_button.setToolTip("GPIO18 断电 200 ms 后重新挂载 SD 卡")
        self.sd_reset_button.clicked.connect(self._power_cycle_sd)
        folder_row.addWidget(self.sd_reset_button)
        self.select_all_button = QPushButton("全选当前")
        self.select_all_button.clicked.connect(self._select_all)
        folder_row.addWidget(self.select_all_button)
        self.recent_button = QPushButton("最近 3 小时")
        self.recent_button.setToolTip("加载最近 3 个小时文件夹，并自动选中其中的历史文件")
        self.recent_button.clicked.connect(self._load_recent_hours)
        folder_row.addWidget(self.recent_button)
        self.download_button = QPushButton("下载并绘图")
        self.download_button.clicked.connect(self._download)
        folder_row.addWidget(self.download_button)
        self.cancel_button = QPushButton("取消")
        self.cancel_button.setEnabled(False)
        self.cancel_button.clicked.connect(self._cancel)
        folder_row.addWidget(self.cancel_button)
        folder_row.addStretch(1)
        self.status_label = QLabel("等待 SD 卡文件")
        self.status_label.setObjectName("tiny")
        folder_row.addWidget(self.status_label)
        panel_layout.addLayout(folder_row)

        self.file_table = QTableWidget(0, 5)
        self.file_table.setObjectName("rawTable")
        self.file_table.setHorizontalHeaderLabels(["选择", "文件", "文件夹", "大小", "记录数"])
        self.file_table.verticalHeader().setVisible(False)
        self.file_table.setEditTriggers(QTableWidget.EditTrigger.NoEditTriggers)
        self.file_table.setSelectionBehavior(QTableWidget.SelectionBehavior.SelectRows)
        self.file_table.horizontalHeader().setSectionResizeMode(0, QHeaderView.ResizeMode.ResizeToContents)
        self.file_table.horizontalHeader().setSectionResizeMode(1, QHeaderView.ResizeMode.Stretch)
        self.file_table.horizontalHeader().setSectionResizeMode(2, QHeaderView.ResizeMode.ResizeToContents)
        self.file_table.horizontalHeader().setSectionResizeMode(3, QHeaderView.ResizeMode.ResizeToContents)
        self.file_table.horizontalHeader().setSectionResizeMode(4, QHeaderView.ResizeMode.ResizeToContents)
        self.file_table.setMinimumHeight(120)
        self.file_table.setMaximumHeight(180)
        self.file_table.itemChanged.connect(self._selection_changed)
        panel_layout.addWidget(self.file_table)

        progress_row = QHBoxLayout()
        self.progress = QProgressBar()
        self.progress.setRange(0, 0)
        self.progress.setTextVisible(False)
        self.progress.setMaximumHeight(8)
        self.progress.setVisible(False)
        progress_row.addWidget(self.progress, 1)
        panel_layout.addLayout(progress_row)

        controls = QHBoxLayout()
        controls.setSpacing(8)
        self.curve_button = QPushButton("曲线选择…")
        self.curve_button.clicked.connect(self._open_curve_picker)
        controls.addWidget(self.curve_button)
        controls.addWidget(self._label("时间跨度"))
        self.window_combo = QComboBox()
        for seconds, label in self.WINDOW_CHOICES:
            self.window_combo.addItem(label, seconds)
        self.window_combo.setCurrentIndex(2)
        self.window_combo.currentIndexChanged.connect(self._window_changed)
        controls.addWidget(self.window_combo)
        controls.addWidget(self._label("起点"))
        self.start_edit = QDateTimeEdit()
        self.start_edit.setDisplayFormat("MM-dd HH:mm:ss")
        self.start_edit.setCalendarPopup(True)
        self.start_edit.setMinimumWidth(150)
        self.start_edit.setEnabled(False)
        controls.addWidget(self.start_edit)
        apply_button = QPushButton("应用范围")
        apply_button.clicked.connect(self._apply_range)
        controls.addWidget(apply_button)
        latest_button = QPushButton("最新")
        latest_button.clicked.connect(self._latest_range)
        controls.addWidget(latest_button)
        controls.addStretch(1)
        panel_layout.addLayout(controls)
        outer.addWidget(panel)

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
        outer.addWidget(scroll, 1)

    def _open_curve_picker(self) -> None:
        dialog = QDialog(self)
        dialog.setWindowTitle("选择历史曲线（最多 10 条）")
        dialog.resize(360, 560)
        layout = QVBoxLayout(dialog)
        picker = CurvePicker()
        picker.update_catalog(list(SERIES))
        picker.set_selected(self._selected_keys)

        def apply_selection() -> None:
            self._selected_keys = [spec.key for spec in picker.selected_specs()]
            self.curve_button.setText(f"曲线选择 ({len(self._selected_keys)})")
            self._refresh_grid()

        picker.selection_changed.connect(apply_selection)
        layout.addWidget(picker, 1)
        buttons = QDialogButtonBox(QDialogButtonBox.StandardButton.Close)
        buttons.rejected.connect(dialog.reject)
        buttons.clicked.connect(lambda _button: dialog.accept())
        layout.addWidget(buttons)
        dialog.exec()
        apply_selection()

    def _refresh_grid(self) -> None:
        specs = [SERIES_BY_KEY[key] for key in self._selected_keys if key in SERIES_BY_KEY]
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
            panel.set_view(self._view_start, self._view_end)
            self._panels[spec.key] = panel
            self._grid.addWidget(panel, index // 2, index % 2)

    def _set_view(self, start: float, end: float) -> None:
        self._view_start = start
        self._view_end = end
        for panel in self._panels.values():
            panel.set_view(start, end)

    @staticmethod
    def _label(text: str) -> QLabel:
        label = QLabel(text)
        label.setObjectName("cardTitle")
        return label

    def _window_changed(self) -> None:
        if self._min_time is not None and self._max_time is not None:
            self._apply_range()

    def refresh(self) -> None:
        self._batch_pending = 0
        self._batch_select_all = False
        self.status_label.setText("读取 SD 文件列表…")
        self._client.fetch_folders()

    def _power_cycle_sd(self) -> None:
        if self._worker is not None:
            return
        self.status_label.setText("SD 卡 GPIO18 断电重启中…")
        self._client.power_cycle()

    def _power_cycle_done(self, ok: bool, message: str) -> None:
        if ok:
            self.status_label.setText("SD 卡已断电重启，等待重新挂载…")
            QTimer.singleShot(2500, self.refresh)
        else:
            self.status_label.setText(f"SD 复位失败：{message}")

    def _folders_loaded(self, folders: list) -> None:
        self._folders = folders
        previous = self.folder_combo.currentData()
        self.folder_combo.blockSignals(True)
        self.folder_combo.clear()
        for folder in folders:
            name = folder.get("name", "")
            label = name or "根目录（旧文件）"
            self.folder_combo.addItem(f"{label} ({folder.get('files', 0)})", name)
        self.folder_combo.blockSignals(False)
        index = self.folder_combo.findData(previous)
        if index < 0:
            index = 0
        if self.folder_combo.count() == 0:
            self.folder_combo.addItem("未挂载", "")
            self.status_label.setText("未挂载 SD 卡")
            return
        self.folder_combo.setCurrentIndex(index)
        self._folder_changed()

    def _folder_changed(self) -> None:
        folder = self.folder_combo.currentData()
        if folder is None:
            return
        self._batch_pending = 0
        self._batch_select_all = False
        self.status_label.setText("读取文件列表…")
        self._client.fetch_files(str(folder))

    def _select_all(self) -> None:
        self.file_table.blockSignals(True)
        for checkbox in self._checks:
            if checkbox.isEnabled():
                checkbox.setChecked(True)
        self.file_table.blockSignals(False)
        self._selection_changed()

    def _load_recent_hours(self) -> None:
        names = sorted(
            str(folder.get("name", ""))
            for folder in self._folders
            if folder.get("name")
        )
        if not names:
            self.status_label.setText("没有可用的文件夹")
            return
        recent = names[-3:]
        self._batch_pending = len(recent)
        self._batch_files = []
        self._batch_select_all = True
        self._files = []
        self._checks = []
        self.file_table.setRowCount(0)
        self.status_label.setText("加载最近 3 个文件夹…")
        window_index = self.window_combo.findData(10800)
        if window_index >= 0:
            self.window_combo.setCurrentIndex(window_index)
        for folder in recent:
            self._client.fetch_files(folder)

    def _files_loaded(self, files: list) -> None:
        if self._batch_pending > 0:
            self._batch_files.extend(files)
            self._batch_pending -= 1
            if self._batch_pending == 0:
                self._finish_batch()
            return
        self._render_files(files, select_all=False)

    def _finish_batch(self) -> None:
        unique: dict[str, dict] = {}
        for entry in self._batch_files:
            name = str(entry.get("name", ""))
            if name:
                unique[name] = entry
        files = sorted(unique.values(), key=lambda entry: str(entry.get("name", "")))
        self._batch_files = []
        self._render_files(files, select_all=self._batch_select_all)
        self._batch_select_all = False

    def _render_files(self, files: list, select_all: bool) -> None:
        self._files = files
        self._checks = []
        self.file_table.blockSignals(True)
        self.file_table.setRowCount(len(files))
        for row, entry in enumerate(files):
            name = str(entry.get("name", ""))
            checkbox = QCheckBox()
            checkbox.setObjectName("sd-select")
            checkbox.setProperty("file_name", name)
            checkbox.setToolTip("正在写入的当前文件不可导入" if entry.get("active") else name)
            checkbox.setEnabled(not entry.get("active"))
            checkbox.stateChanged.connect(lambda _state: self._selection_changed())
            self._checks.append(checkbox)
            self.file_table.setCellWidget(row, 0, checkbox)
            self.file_table.setItem(row, 1, QTableWidgetItem(name.split("/")[-1]))
            folder = name.rsplit("/", 1)[0] if "/" in name else ""
            self.file_table.setItem(row, 2, QTableWidgetItem(folder))
            size = int(entry.get("size", 0))
            self.file_table.setItem(row, 3, QTableWidgetItem(self._fmt_bytes(size)))
            self.file_table.setItem(
                row, 4, QTableWidgetItem(f"{int(entry.get('records', 0)):,}")
            )
        self.file_table.blockSignals(False)
        if select_all:
            self._select_all()
        self.status_label.setText(f"{len(files)} 个文件 · 选择后下载")
        self.download_button.setEnabled(bool(files))
        self._selection_changed()

    def _selection_changed(self) -> None:
        count = len(self._selected_files())
        self.download_button.setText(
            f"下载并绘图 ({count})" if count else "下载并绘图"
        )
        self.download_button.setEnabled(count > 0 and self._worker is None)

    def _selected_files(self) -> list[str]:
        names: list[str] = []
        for checkbox in self._checks:
            if checkbox.isEnabled() and checkbox.isChecked():
                name = checkbox.property("file_name")
                if name:
                    names.append(str(name))
        return names

    def _download(self) -> None:
        names = sorted(self._selected_files())
        if not names:
            return
        for data in self._data.values():
            data.clear()
        for panel in self._panels.values():
            panel.value_label.setText("--")
            panel.chart.update()
        self._view_end = time.time()
        self._view_start = self._view_end - self._window_seconds()
        self._set_view(self._view_start, self._view_end)
        self._min_time = None
        self._max_time = None
        self.start_edit.setEnabled(False)
        self.download_button.setEnabled(False)
        self.cancel_button.setEnabled(True)
        self.progress.setVisible(True)
        self.progress.setRange(0, 0)
        self.status_label.setText(f"开始导入 {len(names)} 个文件…")
        self._worker = WcnDownloadWorker(self.settings.http_base, names, self.settings)
        self._worker.sample_ready.connect(self._sample_ready)
        self._worker.progress.connect(self._progress)
        self._worker.completed.connect(self._completed)
        self._worker.failed.connect(self._failed)
        self._worker.finished.connect(self._worker_done)
        self._worker.start()

    def _cancel(self) -> None:
        if self._worker is not None:
            self._worker.cancel()
            self.status_label.setText("正在取消…")

    def _worker_done(self) -> None:
        self._worker = None
        self.cancel_button.setEnabled(False)
        self.progress.setVisible(False)
        self._selection_changed()

    def _progress(self, index: int, count: int, detail: str) -> None:
        self.status_label.setText(f"[{index}/{count}] {detail}")

    def _sample_ready(self, epoch: float, values: dict) -> None:
        if self._min_time is None or epoch < self._min_time:
            self._min_time = epoch
        if self._max_time is None or epoch > self._max_time:
            self._max_time = epoch
        for spec in self._grid_specs:
            value = values.get(spec.key)
            if value is None:
                continue
            panel = self._panels.get(spec.key)
            if panel is not None:
                panel.append(epoch, float(value), ordered=True)
        self._view_end = epoch
        self._view_start = epoch - self._window_seconds()
        self._set_view(self._view_start, self._view_end)

    def _completed(self, message: str, start: float, end: float, frames: int) -> None:
        self.status_label.setText(message)
        if frames <= 0 or end <= start:
            return
        self._min_time = start
        self._max_time = end
        self.start_edit.setEnabled(True)
        self.start_edit.setDateTimeRange(
            QDateTime.fromSecsSinceEpoch(int(start)),
            QDateTime.fromSecsSinceEpoch(int(end)),
        )
        self._latest_range()

    def _failed(self, message: str) -> None:
        self.status_label.setText(f"导入失败：{message}")

    def _list_error(self, message: str) -> None:
        self.status_label.setText(f"SD 列表失败：{message}")
        if self._batch_pending > 0:
            self._batch_pending -= 1
            if self._batch_pending == 0:
                self._finish_batch()

    def _window_seconds(self) -> float:
        return float(self.window_combo.currentData() or 1800)

    def _apply_range(self) -> None:
        if self._min_time is None or self._max_time is None:
            return
        start = float(self.start_edit.dateTime().toSecsSinceEpoch())
        span = min(self._window_seconds(), 10800.0, self._max_time - self._min_time)
        start = max(self._min_time, min(start, self._max_time - span))
        self.start_edit.setDateTime(QDateTime.fromSecsSinceEpoch(int(start)))
        self._set_view(start, start + span)

    def _latest_range(self) -> None:
        if self._min_time is None or self._max_time is None:
            return
        span = min(self._window_seconds(), 10800.0, self._max_time - self._min_time)
        start = max(self._min_time, self._max_time - span)
        self.start_edit.setDateTime(QDateTime.fromSecsSinceEpoch(int(start)))
        self._set_view(start, self._max_time)

    @staticmethod
    def _fmt_bytes(value: int) -> str:
        if value >= 1024 * 1024:
            return f"{value / (1024 * 1024):.2f} MB"
        if value >= 1024:
            return f"{value / 1024:.1f} KB"
        return f"{value} B"

    def shutdown(self) -> None:
        if self._worker is not None:
            self._worker.cancel()
            self._worker.wait(1500)
            self._worker = None
