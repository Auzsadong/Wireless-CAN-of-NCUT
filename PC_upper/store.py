"""Compatibility-aware signal cache built on top of the validated CAN_upper parser."""

from __future__ import annotations

import re
import time
from dataclasses import dataclass

from frames import CanFrame
from protocol import DecodedValue, decode_frame

_NUMBER_RE = re.compile(r"[-+]?\d+(?:\.\d+)?")
_CELL_RE = re.compile(r"^C(\d{2})$")


@dataclass(frozen=True, slots=True)
class SignalValue:
    text: str
    bus: str
    can_id: int
    extended: bool
    updated_at: float

    def age(self, now: float | None = None) -> float:
        return (time.monotonic() if now is None else now) - self.updated_at


class SignalStore:
    def __init__(self) -> None:
        self.signals: dict[tuple[str, int, bool, str], SignalValue] = {}
        self.cells: dict[int, float] = {}
        self.last_seen: dict[tuple[str, int, bool], float] = {}
        self.last_frame_at: float = 0.0
        self.total_frames: int = 0
        self.unknown_batches: int = 0
        self.last_seq: int | None = None
        self.seq_gaps: int = 0

    def clear(self) -> None:
        self.signals.clear()
        self.cells.clear()
        self.last_seen.clear()
        self.last_frame_at = 0.0
        self.total_frames = 0
        self.last_seq = None
        self.seq_gaps = 0

    def ingest(self, frame: CanFrame, bus: str) -> list[DecodedValue]:
        self.total_frames += 1
        self.last_frame_at = time.monotonic()
        self.last_seen[(bus, frame.can_id, frame.extended)] = self.last_frame_at
        try:
            values = decode_frame(
                bus, frame.can_id, frame.extended, frame.data
            )
        except Exception:
            # A malformed vendor frame must never kill the live terminal.
            self.unknown_batches += 1
            return []
        now = self.last_frame_at
        for item in values:
            self.signals[(bus, frame.can_id, frame.extended, item.name)] = SignalValue(
                text=item.value,
                bus=bus,
                can_id=frame.can_id,
                extended=frame.extended,
                updated_at=now,
            )
            if bus == "NW":
                match = _CELL_RE.match(item.name)
                if match:
                    number = self.number(item.value)
                    if number is not None:
                        self.cells[int(match.group(1))] = number
        return values

    def note_batch_seq(self, seq: int) -> None:
        if self.last_seq is not None:
            expected = (self.last_seq + 1) & 0xFFFF
            if seq != expected and seq != self.last_seq:
                self.seq_gaps += 1
        self.last_seq = seq

    def get(
        self,
        bus: str,
        can_id: int,
        name: str,
        extended: bool = False,
    ) -> SignalValue | None:
        return self.signals.get((bus, can_id, extended, name))

    def text(
        self,
        bus: str,
        can_id: int,
        name: str,
        extended: bool = False,
        fallback: str = "--",
    ) -> str:
        item = self.get(bus, can_id, name, extended)
        return item.text if item is not None else fallback

    def number(
        self,
        value: str | SignalValue | None,
    ) -> float | None:
        if value is None:
            return None
        text = value.text if isinstance(value, SignalValue) else value
        match = _NUMBER_RE.search(text)
        if match is None:
            return None
        try:
            return float(match.group(0))
        except ValueError:
            return None

    def signal_number(
        self,
        bus: str,
        can_id: int,
        name: str,
        extended: bool = False,
    ) -> float | None:
        return self.number(self.get(bus, can_id, name, extended))

    def first_signal(
        self,
        candidates: tuple[tuple[str, int, str, bool], ...],
    ) -> SignalValue | None:
        for bus, can_id, name, extended in candidates:
            item = self.get(bus, can_id, name, extended)
            if item is not None:
                return item
        return None

    def age(self, now: float | None = None) -> float:
        if self.last_frame_at <= 0.0:
            return float("inf")
        return (time.monotonic() if now is None else now) - self.last_frame_at

    def frame_age(
        self,
        bus: str,
        can_id: int,
        extended: bool = False,
        now: float | None = None,
    ) -> float | None:
        seen = self.last_seen.get((bus, can_id, extended))
        if seen is None:
            return None
        return (time.monotonic() if now is None else now) - seen

    def cell_range(self) -> tuple[float | None, float | None]:
        if not self.cells:
            return None, None
        values = list(self.cells.values())
        return min(values), max(values)
