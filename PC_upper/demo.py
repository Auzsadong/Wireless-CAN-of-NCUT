"""Synthetic CAN frames for UI demonstrations; never writes to a real bus."""

from __future__ import annotations

import math
import struct
from PySide6.QtCore import QObject, QTimer, Signal

from frames import CanFrame


class DemoFeed(QObject):
    frame_ready = Signal(object, str)

    def __init__(self, parent: QObject | None = None) -> None:
        super().__init__(parent)
        self._tick = 0
        self._timer = QTimer(self)
        self._timer.setInterval(120)
        self._timer.timeout.connect(self._produce)
        self._timer.start()
        self._produce()

    def _emit(self, channel: int, bus: str, can_id: int, data: bytes) -> None:
        self.frame_ready.emit(
            CanFrame(channel, False, False, len(data), can_id, 0, bytes(data)),
            bus,
        )

    def _produce(self) -> None:
        self._tick += 1
        phase = self._tick * 0.045
        rpm = 3000 + int(420 * math.sin(phase))
        torque = 180 + int(30 * math.cos(phase))
        voltage = 3800 + int(10 * math.sin(phase * 0.4))
        current = 85 + int(8 * math.sin(phase * 0.7))
        motor_temp = 50 + int(2 * math.sin(phase * 0.13))
        mcu_temp = 45 + int(2 * math.cos(phase * 0.17))

        # ZC 0x121 motor feedback
        self._emit(
            1,
            "ZC",
            0x121,
            struct.pack("<HHH", 15000 + rpm, 5000 + torque, 800 + current)
            + bytes((0x33, 0)),
        )
        self._emit(
            1,
            "ZC",
            0x122,
            bytes((motor_temp + 40, mcu_temp + 40))
            + struct.pack("<HH", 6000, 5000)
            + bytes((0x33, 0)),
        )
        self._emit(
            1,
            "ZC",
            0x123,
            struct.pack("<HHH", 0x0123, 1000 + current, voltage)
            + bytes((7, 0)),
        )
        # 0x101: torque mode, forward gear, target 200 Nm / 3000 rpm
        brake = 0x40 if (self._tick // 10) % 2 else 0
        self._emit(
            1,
            "ZC",
            0x101,
            bytes((0x08 | 0x10 | brake, 0x0C, 0x10, 0x00, 0x50, 0x14, 0x50, 0x46)),
        )
        self._emit(1, "ZC", 0x119, bytes((1, 0, 1, 0, 0, 0, 0, 0)))
        self._emit(1, "ZC", 0x006, bytes((1, 1, 0, 0, 0, 0, 0, 0)))
        self._emit(1, "ZC", 0x102, bytes([0x11] * 8))
        self._emit(1, "ZC", 0x229, bytes((1, 2, 0, 0, 0, 0, 0, 0)))
        self._emit(1, "ZC", 0x201, struct.pack("<HBBHH", voltage, current, motor_temp, 362, 358))

        # NW BMS summary
        self._emit(
            2,
            "NW",
            0x005,
            struct.pack("<HBBHH", voltage, current, motor_temp, 362, 358),
        )
        self._emit(2, "NW", 0x006, bytes((1, 1, 0, 0, 0, 0, 0, 0)))
        self._emit(2, "NW", 0x00B, bytes(8))
        self._emit(2, "NW", 0x300, bytes((0, 0, 0, 0, 0xF0, 0x0F, 0xFF, 0)))
        if self._tick % 8 == 0:
            for board in range(4):
                cells = struct.pack(
                    "<HHHH",
                    35800 + board * 8,
                    35900 + board * 8,
                    36000 + board * 8,
                    36100 + board * 8,
                )
                # Only 4 cells per frame here; the remaining groups are
                # filled below so the 96-cell page is fully populated.
                self._emit(2, "NW", 0x200 + board, bytes((75, 76, 77, 78, 79, 80, 81, 82)))
                self._emit(2, "NW", 0x210 + board, bytes((80, 81, 82, 83, 84, 85, 86, 87)))
                _ = cells
            for can_id in range(0x10, 0x14):
                self._emit(
                    2,
                    "NW",
                    can_id,
                    bytes((1, 50, 40, 2, 3, 0xE8, 0x80, 0x00)),
                )
        if self._tick % 10 == 0 or self._tick == 1:
            for index in range(96):
                board = index // 24
                group = (index % 24) // 4
                base = 35800 + index * 5
                self._emit(
                    2,
                    "NW",
                    0x100 + group * 0x10 + board,
                    struct.pack("<HHHH", base, base + 10, base + 20, base + 30),
                )
