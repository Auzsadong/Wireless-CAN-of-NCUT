"""Small parser regression tests; no GUI or network required."""

from __future__ import annotations

import struct
import unittest

from frames import parse_wdc_batch
from store import SignalStore


def make_batch(frames: list[tuple[int, int, bytes]]) -> bytes:
    payload = bytearray(b"WD\x01")
    payload.append(len(frames))
    payload += struct.pack("<H", 7)
    payload += b"\x00\x00"
    for channel, can_id, data in frames:
        payload += bytes((channel, 0, 0, len(data)))
        payload += struct.pack("<I", can_id)
        payload += struct.pack("<Q", 123456)
        payload += data.ljust(8, b"\x00")[:8]
    return bytes(payload)


class StreamParserTest(unittest.TestCase):
    def test_wdc_batch_and_validated_decoder(self) -> None:
        data = struct.pack("<HHH", 16000, 5200, 1234) + bytes((0x33, 0))
        batch = parse_wdc_batch(make_batch([(1, 0x121, data)]))
        self.assertIsNotNone(batch)
        assert batch is not None
        self.assertEqual(batch.seq, 7)
        self.assertEqual(len(batch.frames), 1)
        self.assertEqual(batch.frames[0].channel, 1)
        self.assertFalse(batch.frames[0].extended)
        self.assertEqual(batch.frames[0].can_id, 0x121)

        store = SignalStore()
        store.ingest(batch.frames[0], "ZC")
        self.assertEqual(store.text("ZC", 0x121, "电机转速"), "1000 rpm")
        self.assertEqual(store.text("ZC", 0x121, "电机转矩"), "200 Nm")

    def test_bms_cells_and_voltage(self) -> None:
        bms = struct.pack("<HBBHH", 3500, 120, 45, 330, 320)
        cells = struct.pack("<HHHH", 33000, 33010, 33020, 33030)
        batch = parse_wdc_batch(
            make_batch([(2, 0x005, bms), (2, 0x100, cells)])
        )
        self.assertIsNotNone(batch)
        assert batch is not None
        store = SignalStore()
        for frame in batch.frames:
            store.ingest(frame, "NW")
        self.assertEqual(store.text("NW", 0x005, "BMS汇总 HV4"), "350.0 V")
        self.assertEqual(store.cells[1], 3.3)
        self.assertEqual(store.cells[4], 3.303)

    def test_rejects_short_batch(self) -> None:
        self.assertIsNone(parse_wdc_batch(b"WD\x01\x02\x00\x00\x00\x00"))


if __name__ == "__main__":
    unittest.main()
