"""Shared extraction of numeric curve values from the decoded signal store."""

from __future__ import annotations

from settings import AppSettings
from store import SignalStore


def curve_values(store: SignalStore, settings: AppSettings) -> dict[str, float | None]:
    vehicle_bus = settings.can1_bus
    battery_bus = settings.can2_bus
    rpm = store.signal_number(vehicle_bus, 0x121, "电机转速")
    speed = None
    if rpm is not None:
        speed = (
            abs(rpm)
            * settings.tire_circumference_m
            * 60.0
            / (1000.0 * settings.gear_ratio)
        )
    pack_voltage = store.signal_number(battery_bus, 0x005, "BMS汇总 HV4")
    if pack_voltage is None:
        pack_voltage = store.signal_number(vehicle_bus, 0x201, "总电压")
    pack_current = store.signal_number(battery_bus, 0x005, "BMS汇总电流")
    if pack_current is None:
        pack_current = store.signal_number(
            vehicle_bus,
            0x201,
            "总电流（G474固件换算，0.1 A/count，回绕）",
        )
    soc = None
    if pack_voltage is not None:
        span = max(0.01, settings.battery_max_v - settings.battery_min_v)
        soc = max(
            0.0,
            min(100.0, (pack_voltage - settings.battery_min_v) / span * 100.0),
        )
    cell_max = store.signal_number(battery_bus, 0x005, "BMS汇总最高单体电压")
    cell_min = store.signal_number(battery_bus, 0x005, "BMS汇总最低单体电压")
    if cell_max is None or cell_min is None:
        low_cell, high_cell = store.cell_range()
        cell_min = cell_min if cell_min is not None else low_cell
        cell_max = cell_max if cell_max is not None else high_cell
    cell_delta = (
        max(0.0, cell_max - cell_min)
        if cell_max is not None and cell_min is not None
        else None
    )
    dc_voltage = store.signal_number(vehicle_bus, 0x123, "直流电压")
    dc_current = store.signal_number(vehicle_bus, 0x123, "直流电流")
    brake_item = store.get(vehicle_bus, 0x101, "脚刹")
    hand_item = store.get(vehicle_bus, 0x101, "手刹")
    brake = None
    if brake_item is not None or hand_item is not None:
        brake = 1.0 if (
            (brake_item is not None and brake_item.text == "踩下")
            or (hand_item is not None and hand_item.text == "拉起")
        ) else 0.0
    return {
        "speed": speed,
        "motor_rpm": rpm,
        "torque": store.signal_number(vehicle_bus, 0x121, "电机转矩"),
        "dc_voltage": dc_voltage,
        "dc_current": dc_current,
        "dc_power": (
            dc_voltage * dc_current / 1000.0
            if dc_voltage is not None and dc_current is not None
            else None
        ),
        "motor_temp": store.signal_number(vehicle_bus, 0x122, "电机温度"),
        "mcu_temp": store.signal_number(vehicle_bus, 0x122, "MCU温度"),
        "pack_voltage": pack_voltage,
        "pack_current": pack_current,
        "soc": soc,
        "cell_max": cell_max,
        "cell_min": cell_min,
        "cell_delta": cell_delta,
        "bms_temp": store.signal_number(battery_bus, 0x005, "BMS汇总最高温度"),
        "brake": brake,
    }
