"""Curve catalog: curated and dynamically discovered numeric CAN signals."""

from __future__ import annotations

import re
from dataclasses import dataclass

from curve_values import curve_values
from settings import AppSettings
from store import SignalStore

_NUMBER_RE = re.compile(r"[-+]?\d+(?:\.\d+)?")
_TRUE_WORDS = (
    "踩下", "拉起", "是", "有效", "使能", "有故障", "正常", "允许",
    "前进", "打开", "ON", "on",
)
_FALSE_WORDS = (
    "未踩", "未拉", "否", "无效", "关闭", "无故障", "空挡", "倒车",
    "未", "OFF", "off",
)
_DIGITAL_HINTS = (
    "状态", "输入", "使能", "请求", "故障", "脚刹", "手刹", "预充",
    "放电", "继电器", "Relay", "KPE", "KPL", "DIN", "解锁", "全0x11",
)
PALETTE = (
    "#39e0c2", "#69bff2", "#f4bc64", "#f07780", "#a7e8ff",
    "#d49bff", "#70d6a0", "#ff9d7a", "#7ce0c4", "#f0c674",
    "#ffd166", "#b8f27c", "#ff8fb1", "#8ab6ff", "#e0a7ff", "#8fe3e8",
)


@dataclass(frozen=True, slots=True)
class CurveSpec:
    key: str
    label: str
    unit: str
    color: str
    digital: bool = False


def curated_specs() -> list[CurveSpec]:
    return [
        CurveSpec("speed", "车速", "km/h", PALETTE[0]),
        CurveSpec("motor_rpm", "电机转速", "rpm", PALETTE[1]),
        CurveSpec("torque", "电机转矩", "Nm", PALETTE[2]),
        CurveSpec("dc_voltage", "直流电压", "V", PALETTE[3]),
        CurveSpec("dc_current", "直流电流", "A", PALETTE[4]),
        CurveSpec("dc_power", "直流功率", "kW", PALETTE[5]),
        CurveSpec("motor_temp", "电机温度", "°C", PALETTE[6]),
        CurveSpec("mcu_temp", "控制器温度", "°C", PALETTE[7]),
        CurveSpec("pack_voltage", "电池包电压", "V", PALETTE[8]),
        CurveSpec("pack_current", "电池包电流", "A", PALETTE[9]),
        CurveSpec("soc", "估算电量", "%", PALETTE[10]),
        CurveSpec("cell_max", "最高单体", "V", PALETTE[11]),
        CurveSpec("cell_min", "最低单体", "V", PALETTE[12]),
        CurveSpec("cell_delta", "单体压差", "V", PALETTE[13]),
        CurveSpec("bms_temp", "BMS 最高温度", "°C", PALETTE[14]),
        CurveSpec("brake", "制动输入", "0/1", PALETTE[15], digital=True),
    ]


SERIES = tuple(curated_specs())
SERIES_BY_KEY = {spec.key: spec for spec in SERIES}


def _numeric(text: str) -> tuple[float | None, bool]:
    """Return (value, is_boolean)."""
    stripped = str(text or "").strip()
    if not stripped:
        return None, False
    for word in _TRUE_WORDS:
        if word in stripped:
            return 1.0, True
    for word in _FALSE_WORDS:
        if word in stripped:
            return 0.0, True
    match = _NUMBER_RE.search(stripped)
    if match is None:
        return None, False
    try:
        return float(match.group(0)), False
    except ValueError:
        return None, False


def _unit(text: str) -> str:
    stripped = str(text or "").strip()
    if not stripped or _numeric(stripped)[1]:
        return ""
    tokens = stripped.replace("（", " ").replace("）", " ").split()
    if len(tokens) >= 2:
        candidate = tokens[-1]
        if not _NUMBER_RE.fullmatch(candidate):
            return candidate
    return ""


def _raw_key(bus: str, can_id: int, extended: bool, name: str) -> str:
    return f"raw|{bus}|{can_id:03X}|{1 if extended else 0}|{name}"


def _parse_raw_key(key: str) -> tuple[str, int, bool, str] | None:
    parts = key.split("|", 4)
    if len(parts) != 5 or parts[0] != "raw":
        return None
    try:
        return parts[1], int(parts[2], 16), parts[3] == "1", parts[4]
    except ValueError:
        return None


def build_catalog(store: SignalStore, settings: AppSettings) -> list[CurveSpec]:
    """Curated signals first, then every discovered numeric/bool signal."""
    result = list(SERIES)
    known = {spec.key for spec in result}
    index = len(result)
    for (bus, can_id, extended, name), signal in sorted(
        store.signals.items(), key=lambda item: (item[0][0], item[0][1], item[0][3])
    ):
        value, is_bool = _numeric(signal.text)
        if value is None and not is_bool:
            continue
        key = _raw_key(bus, can_id, extended, name)
        if key in known:
            continue
        digital = is_bool or any(hint in name for hint in _DIGITAL_HINTS)
        result.append(
            CurveSpec(
                key=key,
                label=f"{bus} {can_id:03X} {name}",
                unit="0/1" if digital else _unit(signal.text),
                color=PALETTE[index % len(PALETTE)],
                digital=digital,
            )
        )
        known.add(key)
        index += 1
    return result


def spec_value(spec: CurveSpec, store: SignalStore, settings: AppSettings) -> float | None:
    if spec.key in SERIES_BY_KEY:
        return curve_values(store, settings).get(spec.key)
    parsed = _parse_raw_key(spec.key)
    if parsed is None:
        return None
    bus, can_id, extended, name = parsed
    signal = store.get(bus, can_id, name, extended)
    if signal is None:
        return None
    value, _is_bool = _numeric(signal.text)
    return value
