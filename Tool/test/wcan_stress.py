#!/usr/bin/env python3
"""PC-side CAN box stress / upper-computer protocol exerciser.

Development tool for the bench firmware with CONFIG_APP_AUTH_STRESS_BYPASS=y.
It sends dual-channel batches, polls ACK results, and watches the SD quota.

Examples:
  python wcan_stress.py --host 10.155.241.135 --rate 1000 --seconds 60
  python wcan_stress.py --host 10.155.241.135 --rate 3000 --fill-percent 70
  python wcan_stress.py --host 10.155.241.135 --password secret --rate 500

No third-party packages are required.
"""

from __future__ import annotations

import argparse
import csv
import http.client
import json
import os
import sys
import time
import urllib.parse
from collections import Counter
from datetime import datetime


class Box:
    def __init__(self, host: str, port: int, password: str | None):
        self.host = host
        self.port = port
        self.conn: http.client.HTTPConnection | None = None
        self.token = ""
        self.password = password

    def connect(self) -> None:
        if self.conn is not None:
            self.conn.close()
        self.conn = http.client.HTTPConnection(self.host, self.port, timeout=8)

    def request(self, method: str, path: str, body: str | None = None,
                headers: dict[str, str] | None = None) -> tuple[int, bytes]:
        headers = dict(headers or {})
        if self.token:
            headers["Authorization"] = "Bearer " + self.token
        if body is not None:
            headers.setdefault("Content-Type", "application/x-www-form-urlencoded")
        last_error: Exception | None = None
        for _ in range(3):
            try:
                if self.conn is None:
                    self.connect()
                self.conn.request(method, path, body=body, headers=headers)
                response = self.conn.getresponse()
                data = response.read()
                if response.will_close:
                    self.conn.close()
                    self.conn = None
                return response.status, data
            except Exception as error:  # noqa: BLE001 - reconnect on any transport error
                last_error = error
                if self.conn is not None:
                    self.conn.close()
                self.conn = None
                time.sleep(0.1)
        raise RuntimeError(f"request {method} {path} failed: {last_error}")

    def get_json(self, path: str) -> dict:
        status, data = self.request("GET", path)
        if status != 200:
            raise RuntimeError(f"GET {path}: HTTP {status} {data[:160]!r}")
        return json.loads(data.decode("utf-8"))

    def post_json(self, path: str, form: dict[str, str]) -> dict:
        status, data = self.request("POST", path,
                                    urllib.parse.urlencode(form),
                                    {"Content-Type": "application/x-www-form-urlencoded"})
        if status != 200:
            raise RuntimeError(f"POST {path}: HTTP {status} {data[:160]!r}")
        return json.loads(data.decode("utf-8"))

    def login(self) -> None:
        if not self.password:
            return
        status = self.get_json("/api/auth/status")
        if not status.get("configured"):
            return
        reply = self.post_json("/api/auth/login", {"password": self.password})
        if not reply.get("ok"):
            raise RuntimeError(f"login failed: {reply}")
        self.token = reply["token"]
        print("login: admin")

    def set_bitrate(self, channel: int, bitrate: int) -> None:
        reply = self.post_json("/api/can/config", {
            "channel": str(channel),
            "bitrate": str(bitrate),
            "confirm": "1",
        })
        print(f"CAN{channel} bitrate: {reply}")


def make_frames(batch: int, sequence: int) -> list[tuple[int, int, str]]:
    frames: list[tuple[int, int, str]] = []
    for i in range(batch):
        channel = 1 + ((sequence + i) & 1)
        can_id = 0x100 + channel
        payload = bytes(((sequence + i + j) & 0xFF) for j in range(8)).hex().upper()
        frames.append((channel, can_id, payload))
    return frames


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="10.155.241.135")
    parser.add_argument("--port", type=int, default=80)
    parser.add_argument("--password", default=os.environ.get("WCAN_PASSWORD", ""))
    parser.add_argument("--rate", type=float, default=0.0,
                        help="target frames/s; 0 = as fast as possible")
    parser.add_argument("--seconds", type=float, default=60.0)
    parser.add_argument("--fill-percent", type=float, default=0.0,
                        help="stop at this SD quota usage, e.g. 70")
    parser.add_argument("--batch", type=int, default=32)
    parser.add_argument("--bitrate", type=int, default=0,
                        help="optionally set both channels before stress (e.g. 1000000)")
    parser.add_argument("--csv", default="")
    parser.add_argument("--poll-status", action="store_true",
                        help="poll the last token of each batch (adds HTTP load)")
    args = parser.parse_args()

    if args.batch < 1 or args.batch > 32:
        print("--batch must be 1..32", file=sys.stderr)
        return 2

    box = Box(args.host, args.port, args.password or None)
    box.login()
    if args.bitrate:
        box.set_bitrate(1, args.bitrate)
        box.set_bitrate(2, args.bitrate)

    info = box.get_json("/api/sd/folders")
    quota = int(info.get("quota_bytes", 0))
    start_used = int(info.get("data_bytes", 0))
    target = int(quota * args.fill_percent / 100.0) if args.fill_percent and quota else 0
    print(f"start: used={start_used} quota={quota} target={target}")

    writer = None
    csv_file = None
    if args.csv:
        csv_file = open(args.csv, "w", newline="", encoding="utf-8")
        writer = csv.writer(csv_file)
        writer.writerow(["time", "used", "quota", "batches", "accepted",
                         "acked", "error", "busy", "timeout", "rate"])

    counters = Counter()
    status_counts = Counter()
    sequence = 0
    batches = 0
    started = time.monotonic()
    next_sd = started
    next_progress = started
    last_used = start_used
    last_sd_time = started
    stop_reason = "duration"

    try:
        while True:
            now = time.monotonic()
            if args.seconds and now - started >= args.seconds:
                stop_reason = "duration"
                break
            if target and last_used >= target:
                stop_reason = "fill"
                break

            frames = make_frames(args.batch, sequence)
            form = {"confirm": "1", "count": str(len(frames))}
            for index, (channel, can_id, payload) in enumerate(frames):
                form[f"f{index}"] = f"{channel}|0x{can_id:X}|0|0|8|{payload}"

            reply = box.post_json("/api/can/tx/batch", form)
            batches += 1
            tokens = reply.get("tokens") or []
            counters["accepted"] += int(reply.get("accepted", 0))
            counters["rejected"] += len(frames) - len(tokens)

            # Poll the last token of every batch. Full 32-token polling would
            # add more HTTP load than the CAN traffic itself.
            if tokens and args.poll_status:
                token = tokens[-1]
                try:
                    status = box.get_json(f"/api/can/tx?token={token}")
                    if status.get("valid"):
                        status_counts[int(status.get("status", 3))] += 1
                        if status.get("status") == 0:
                            counters["acked"] += 1
                        elif status.get("status") == 4:
                            counters["timeout"] += 1
                        elif status.get("status") == 1:
                            counters["error"] += 1
                        elif status.get("status") == 2:
                            counters["busy"] += 1
                except Exception:
                    pass

            sequence += len(frames)

            if now >= next_sd:
                info = box.get_json("/api/sd/folders")
                used = int(info.get("data_bytes", 0))
                last_used = used
                elapsed = max(1e-6, now - last_sd_time)
                fps = (sequence - (sequence - len(frames))) / elapsed  # last batch only
                if writer is not None:
                    writer.writerow([datetime.now().isoformat(timespec="seconds"),
                                     used, quota, batches, counters["accepted"],
                                     counters["acked"], status_counts[1],
                                     status_counts[2], status_counts[4], f"{fps:.1f}"])
                next_sd = now + 5.0
                last_sd_time = now

            if now >= next_progress:
                elapsed = max(1e-6, now - started)
                print(f"t={elapsed:6.1f}s batches={batches} frames={sequence} "
                      f"rate={sequence/elapsed:7.0f}/s used={last_used} "
                      f"ack={status_counts[0]} err={status_counts[1]} "
                      f"busy={status_counts[2]} timeout={status_counts[4]}")
                next_progress = now + 10.0

            if args.rate > 0:
                desired = sequence / args.rate
                sleep_for = desired - (time.monotonic() - started)
                if sleep_for > 0:
                    time.sleep(sleep_for)

    except KeyboardInterrupt:
        stop_reason = "ctrl-c"
    finally:
        elapsed = max(1e-6, time.monotonic() - started)
        print(f"stop={stop_reason} elapsed={elapsed:.1f}s frames={sequence} "
              f"batches={batches} rate={sequence/elapsed:.1f}/s")
        print(f"accepted={counters['accepted']} rejected={counters['rejected']} "
              f"sampled_ack={status_counts[0]} err={status_counts[1]} "
              f"busy={status_counts[2]} timeout={status_counts[4]} "
              f"status={dict(sorted(status_counts.items()))}")
        # Drain the last 32 token history for a final ACK sample.
        if tokens:
            try:
                for token in tokens[-4:]:
                    status = box.get_json(f"/api/can/tx?token={token}")
                    if status.get("valid"):
                        print(f"final token={token} status={status.get('status')} "
                              f"acked={status.get('acked')} age_ms={status.get('age_ms')}")
            except Exception as error:
                print(f"final token query failed: {error}")
        if writer is not None:
            writer.writerow([datetime.now().isoformat(timespec="seconds"),
                             last_used, quota, batches, counters["accepted"],
                             counters["acked"], status_counts[1],
                             status_counts[2], status_counts[4], ""])
            csv_file.close()
        if box.conn is not None:
            box.conn.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
