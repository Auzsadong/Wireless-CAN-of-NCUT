"""CanRecordV1 / WDC1 transport decoding for the ESP32 WebSocket stream."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Iterable

WDC_MAGIC = b"WD"
WDC_VERSION = 1
RECORD_BYTES = 24
MAX_RECORDS_PER_BATCH = 170


@dataclass(frozen=True, slots=True)
class CanFrame:
    channel: int
    extended: bool
    rtr: bool
    dlc: int
    can_id: int
    timestamp_us: int
    data: bytes

    @property
    def logical_type(self) -> str:
        return "EXT" if self.extended else "STD"

    @property
    def data_hex(self) -> str:
        return self.data.hex(" ").upper()


@dataclass(frozen=True, slots=True)
class FrameBatch:
    seq: int
    frames: tuple[CanFrame, ...]


def parse_wdc_batch(payload: bytes) -> FrameBatch | None:
    """Decode one binary WebSocket message (WDC1 batch).

    Layout: 'W' 'D' version(1) count(1) seq(le16) reserved(2)
            count * 24-byte CanRecordV1.
    """
    if len(payload) < 8 or payload[:2] != WDC_MAGIC:
        return None
    if payload[2] != WDC_VERSION:
        return None
    count = payload[3]
    if count > MAX_RECORDS_PER_BATCH:
        return None
    expected = 8 + count * RECORD_BYTES
    if len(payload) < expected:
        return None
    seq = payload[4] | (payload[5] << 8)
    frames: list[CanFrame] = []
    for index in range(count):
        offset = 8 + index * RECORD_BYTES
        raw = payload[offset : offset + RECORD_BYTES]
        channel = raw[0]
        if channel not in (1, 2):
            continue
        frame_type = raw[1]
        flags = raw[2]
        dlc = min(raw[3], 8)
        can_id = int.from_bytes(raw[4:8], "little")
        timestamp_us = int.from_bytes(raw[8:16], "little")
        frames.append(
            CanFrame(
                channel=channel,
                extended=bool(frame_type & 0x01),
                rtr=bool(flags & 0x01),
                dlc=dlc,
                can_id=can_id,
                timestamp_us=timestamp_us,
                data=bytes(raw[16 : 16 + dlc]),
            )
        )
    return FrameBatch(seq=seq, frames=tuple(frames))


def iter_channel(frames: Iterable[CanFrame], channel: int) -> Iterable[CanFrame]:
    return (frame for frame in frames if frame.channel == channel)
