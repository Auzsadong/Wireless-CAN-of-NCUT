"""Persistent settings for the WCAN PC data terminal."""

from __future__ import annotations

import json
import os
from dataclasses import asdict, dataclass, fields
from pathlib import Path

BUS_CHOICES = ("ZC", "NW", "CD")
DEFAULT_SETTINGS_PATH = (
    Path(os.environ.get("LOCALAPPDATA", str(Path.home()))) / "PC_upper" / "settings.json"
)


def _clamp(value: float, low: float, high: float, fallback: float) -> float:
    try:
        number = float(value)
    except (TypeError, ValueError):
        return fallback
    if number != number:  # NaN
        return fallback
    return max(low, min(high, number))


@dataclass
class AppSettings:
    host: str = "192.168.4.1"
    can1_bus: str = "ZC"
    can2_bus: str = "NW"
    gear_ratio: float = 8.0
    tire_circumference_m: float = 1.9
    speed_max_kmh: float = 160.0
    battery_min_v: float = 360.0
    battery_max_v: float = 400.0
    cell_min_v: float = 3.2
    cell_max_v: float = 4.2

    def __post_init__(self) -> None:
        self.normalise()

    def normalise(self) -> None:
        self.host = str(self.host or "192.168.4.1").strip() or "192.168.4.1"
        self.can1_bus = self.can1_bus if self.can1_bus in BUS_CHOICES else "ZC"
        self.can2_bus = self.can2_bus if self.can2_bus in BUS_CHOICES else "NW"
        self.gear_ratio = _clamp(self.gear_ratio, 0.1, 100.0, 8.0)
        self.tire_circumference_m = _clamp(
            self.tire_circumference_m, 0.1, 10.0, 1.9
        )
        self.speed_max_kmh = _clamp(self.speed_max_kmh, 20.0, 400.0, 160.0)
        self.battery_min_v = _clamp(self.battery_min_v, 0.0, 2000.0, 360.0)
        self.battery_max_v = _clamp(self.battery_max_v, 0.0, 2000.0, 400.0)
        if self.battery_max_v <= self.battery_min_v:
            self.battery_min_v = 360.0
            self.battery_max_v = 400.0
        self.cell_min_v = _clamp(self.cell_min_v, 0.0, 10.0, 3.2)
        self.cell_max_v = _clamp(self.cell_max_v, 0.0, 10.0, 4.2)
        if self.cell_max_v <= self.cell_min_v:
            self.cell_min_v = 3.2
            self.cell_max_v = 4.2

    @property
    def ws_url(self) -> str:
        host = self.host.strip().rstrip("/")
        if host.startswith("ws://") or host.startswith("wss://"):
            return host if host.endswith("/ws") else f"{host}/ws"
        return f"ws://{host}/ws"

    @property
    def http_base(self) -> str:
        host = self.host.strip().rstrip("/")
        if host.startswith("ws://"):
            host = host[5:]
        elif host.startswith("wss://"):
            host = host[6:]
        if host.startswith("http://") or host.startswith("https://"):
            base = host
        else:
            base = f"http://{host}"
        if base.endswith("/ws"):
            base = base[:-3]
        return base.rstrip("/")

    def bus_for_channel(self, channel: int) -> str:
        return self.can1_bus if int(channel) == 1 else self.can2_bus

    def save(self, path: Path = DEFAULT_SETTINGS_PATH) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(
            json.dumps(asdict(self), ensure_ascii=False, indent=2),
            encoding="utf-8",
        )

    @classmethod
    def load(cls, path: Path = DEFAULT_SETTINGS_PATH) -> "AppSettings":
        if not path.exists():
            return cls()
        try:
            raw = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return cls()
        if not isinstance(raw, dict):
            return cls()
        allowed = {item.name for item in fields(cls)}
        return cls(**{key: value for key, value in raw.items() if key in allowed})
