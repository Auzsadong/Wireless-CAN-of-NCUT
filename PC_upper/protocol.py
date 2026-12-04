"""BMS CAN payload decoders ported from the G474_BMS firmware."""

from __future__ import annotations

from dataclasses import dataclass


@dataclass(frozen=True)
class DecodedValue:
    name: str
    value: str


BMS_FAULT_LABELS = (
    "测量数据未就绪", "电池过温", "单体过压", "单体欠压",
    "KPE电表信号丢失", "KPL采集板状态异常", "HV4掉压/Relay4关断",
)


def _u16le(data: bytes, offset: int) -> int:
    return data[offset] | (data[offset + 1] << 8)


def _u16be(data: bytes, offset: int) -> int:
    return (data[offset] << 8) | data[offset + 1]


def _bits_le(data: bytes, start: int, width: int) -> int:
    payload = int.from_bytes(data, "little")
    return (payload >> start) & ((1 << width) - 1)


def _fault_names(bitmap: int) -> str:
    names = [name for bit, name in enumerate(BMS_FAULT_LABELS) if bitmap & (1 << bit)]
    unknown = bitmap & ~((1 << len(BMS_FAULT_LABELS)) - 1)
    if unknown:
        names.append(f"未定义故障位 0x{unknown:X}")
    return "、".join(names) if names else "无"


def _decode_bms_fault(data: bytes) -> list[DecodedValue]:
    current_bitmap = int.from_bytes(data[1:5], "little")
    recent_bitmap = int.from_bytes(data[5:8], "little")
    recent_items = _fault_names(recent_bitmap) if recent_bitmap else "无历史故障"
    return [
        DecodedValue("Fault总标志", "有故障" if data[0] else "无故障"),
        DecodedValue("当前故障位图", f"0x{current_bitmap:08X}"),
        DecodedValue("当前故障项", _fault_names(current_bitmap)),
        DecodedValue("最近新增故障位图", f"0x{recent_bitmap:06X}"),
        DecodedValue("最近故障项", recent_items),
    ]


def decode_frame(channel: str, can_id: int, extended: bool, data: bytes) -> list[DecodedValue]:
    """Decode supported BMS frames; unknown frames intentionally stay raw-only."""
    result: list[DecodedValue] = []

    def add(name: str, value: object) -> None:
        result.append(DecodedValue(name, str(value)))

    if channel == "CD":
        if extended and can_id in (101, 109, 102, 103) and len(data) >= 8 \
                and data[:4] == bytes((0xA5, 0x5A, 0x05, 0x82)):
            temp_names = {101: "Tmax B1", 109: "Tmax B3", 102: "Tmax B2", 103: "Tmax B4"}
            add(temp_names[can_id], f"{data[7]} °C")
        elif extended and 201 <= can_id <= 204 and len(data) >= 8 \
                and data[:4] == bytes((0xA5, 0x5A, 0x05, 0x82)):
            add(f"B{can_id - 200} 最高单体电压", f"{_u16be(data, 6) / 1000:.3f} V")
        elif extended and 301 <= can_id <= 304 and len(data) >= 8 \
                and data[:4] == bytes((0xA5, 0x5A, 0x05, 0x82)):
            add(f"B{can_id - 300} 最低单体电压", f"{_u16be(data, 6) / 1000:.3f} V")
        elif extended and can_id == 401 and len(data) >= 8 \
                and data[:4] == bytes((0xA5, 0x5A, 0x05, 0x82)):
            add("HV4", f"{_u16be(data, 6) * 0.1:.1f} V")
        elif extended and can_id == 402 and len(data) >= 8 \
                and data[:4] == bytes((0xA5, 0x5A, 0x05, 0x82)):
            raw = _u16be(data, 6)
            signed_raw = raw if raw < 0x8000 else raw - 0x10000
            add("充电电流原始值（回绕编码）", f"0x{raw:04X} ({raw})")
            add("充电电流", f"{signed_raw / 10:.1f} A")
        elif extended and can_id == 0x1806E5F4 and len(data) >= 5:
            add("BMS充电许可", "允许" if data[4] == 0 else "保护/停止充电" if data[4] == 1 else f"未知状态 {data[4]}")
        elif extended and can_id == 0x99 and len(data) >= 8:
            add("充电请求", "请求" if data[7] == 1 else "清除" if data[7] == 2 else f"状态 {data[7]}")

    if channel == "NW" and not extended:
        if 0x10 <= can_id <= 0x13 and len(data) >= 8:
            d = data
            tmax = d[0] - 50
            tmin = d[1] - 50
            tmax_index = d[2] & 0x1F
            tmin_index = ((d[2] >> 5) | ((d[3] & 0x03) << 3)) & 0x1F
            vmax_raw = ((d[3] >> 2) | (d[4] << 6)) & 0x3FFF
            vmin_raw = d[5] | ((d[6] & 0x3F) << 8)
            vmax_index = ((d[6] >> 6) | ((d[7] & 0x07) << 2)) & 0x1F
            vmin_index = (d[7] >> 3) & 0x1F
            add("采集板", f"B{can_id - 0x0F}")
            add("最高温度", f"{tmax} °C")
            add("最低温度", f"{tmin} °C")
            add("最高温度通道", tmax_index)
            add("最低温度通道", tmin_index)
            add("最高单体电压", f"{vmax_raw / 1000:.3f} V")
            add("最低单体电压", f"{vmin_raw / 1000:.3f} V")
            add("最高电压通道", vmax_index)
            add("最低电压通道", vmin_index)
        elif 0x100 <= can_id <= 0x153 and len(data) >= 8:
            board = can_id & 0x0F
            group = (can_id - 0x100) >> 4
            if board < 4 and group < 6:
                base = board * 24 + group * 4
                for offset in range(4):
                    raw = _u16le(data, offset * 2)
                    add(f"C{base + offset + 1:02d}", f"{raw / 10000:.4f} V")
        elif 0x200 <= can_id <= 0x203 and len(data) == 8:
            board = can_id - 0x200 + 1
            for index in range(4):
                add(f"B{board} 温度{index + 1}", f"{data[index] - 50} °C")
        elif 0x210 <= can_id <= 0x213 and len(data) == 8:
            board = can_id - 0x210 + 1
            for index in range(4, 8):
                add(f"B{board} 温度{index + 1}", f"{data[index] - 50} °C")
        elif can_id == 0x0E and len(data) >= 8:
            raw = _u16le(data, 6)
            add("电流原始值", raw)
            add("电流", f"{raw * 0.02 - 650:.2f} A")
        elif can_id == 0x1E and len(data) >= 8:
            add("累计电量原始值", _u16le(data, 0))
            add("PH", data[2])
            add("HV4", f"{_u16le(data, 4) * 0.15:.2f} V")
            add("HV5", f"{_u16le(data, 6) * 0.15:.2f} V")
        elif can_id == 0x99:
            add("NW高压请求", "有效" if len(data) == 8 and data == bytes([0x11] * 8) else "无效/撤销")
        elif can_id == 0x0D:
            add("TID原始数据", data.hex(" ").upper())
        elif can_id == 0x005 and len(data) >= 8:
            add("BMS汇总 HV4", f"{_u16le(data, 0) / 10:.1f} V")
            add("BMS汇总电流", f"{data[2] / 10:.1f} A")
            add("BMS汇总电流原始值", f"0x{data[2]:02X} ({data[2]})")
            add("BMS汇总最高温度", f"{data[3]} °C")
            add("BMS汇总最高单体电压", f"{_u16le(data, 4) / 100:.2f} V")
            add("BMS汇总最低单体电压", f"{_u16le(data, 6) / 100:.2f} V")
        elif can_id == 0x006 and len(data) >= 8:
            add("KPE", data[0])
            add("KPL", data[1])
            add("BMS总故障", "有故障" if data[2] else "无故障")
            add("Relay5", data[3])
            add("DIN3", data[4])
            add("最低电压整数", data[5])
            add("最高电压整数", data[6])
        elif can_id == 0x00B and len(data) >= 8:
            for value in _decode_bms_fault(data):
                add(value.name, value.value)
        elif 0x300 <= can_id <= 0x303 and len(data) >= 1:
            healthy = len(data) >= 8 and data[:6] == bytes((0, 0, 0, 0, 0xF0, 0x0F)) \
                and data[6] in (0xFF, 0x7F) and data[7] == 0
            add("采集板状态", "正常" if healthy else "异常")
            add("状态原始值", data.hex(" ").upper())

    if channel == "ZC" and not extended:
        if can_id == 0x102 and len(data) == 8:
            mask = sum((1 << index) for index, value in enumerate(data) if value == 0x11)
            add("车辆指令0x11位图", f"0x{mask:02X}")
            add("全0x11请求", "是" if data == bytes([0x11] * 8) else "否")
            add("解锁命令", "是" if data[:7] == bytes([0x11] * 7) and data[7] == 0 else "否")
        elif can_id == 0x201 and len(data) >= 8:
            add("总电压", f"{_u16le(data, 0) / 10:.1f} V")
            add("总电流（协议表，1 A/count）", f"{data[2]} A")
            add("最高温度", f"{data[3]} °C")
            add("最高单体电压", f"{_u16le(data, 4) / 100:.2f} V")
            add("最低单体电压", f"{_u16le(data, 6) / 100:.2f} V")
            # The current G474 sender stores current_a * 10 in this byte and wraps
            # to uint8, while the supplied protocol table says 1 A/count.
            add("总电流（G474固件换算，0.1 A/count，回绕）", f"{data[2] / 10:.1f} A")
        elif can_id == 0x101 and len(data) == 8:
            mode = _bits_le(data, 2, 2)
            gear = _bits_le(data, 4, 2)
            mode_names = {0: "保留", 1: "转速控制", 2: "转矩控制", 3: "主动放电"}
            gear_names = {0: "空挡", 1: "前进", 2: "倒车"}
            add("MCU使能", "使能" if _bits_le(data, 0, 1) else "关闭")
            add("故障复位请求", "有效" if _bits_le(data, 1, 1) else "无")
            add("控制模式", mode_names.get(mode, f"未知({mode})"))
            add("档位", gear_names.get(gear, f"未知({gear})"))
            add("脚刹", "踩下" if _bits_le(data, 6, 1) else "未踩")
            add("手刹", "拉起" if _bits_le(data, 7, 1) else "未拉")
            upper = _bits_le(data, 8, 12)
            lower = _bits_le(data, 20, 12)
            if mode == 1:
                add("转矩限值上限", f"{upper} Nm")
                add("转矩限值下限", f"{-lower} Nm（线上正值按负值执行）")
                add("转速限值上限", "不适用（当前为转速控制）")
                add("转速限值下限", "不适用（当前为转速控制）")
            elif mode == 2:
                add("转矩限值上限", "不适用（当前为转矩控制）")
                add("转矩限值下限", "不适用（当前为转矩控制）")
                add("转速限值上限", f"{upper * 4} rpm")
                add("转速限值下限", f"{-lower * 4} rpm（线上正值按负值执行）")
            else:
                add("Demand Limit 上/下限原始值", f"{upper} / {lower}")
                for name in ("转矩限值上限", "转矩限值下限", "转速限值上限", "转速限值下限"):
                    add(name, "不适用（当前控制模式未定义限值含义）")
            add("目标转矩", f"{_u16le(data, 4) - 5000} Nm")
            add("目标转速", f"{_u16le(data, 6) - 15000} rpm")
        elif can_id == 0x121 and len(data) == 8:
            add("电机转速", f"{_u16le(data, 0) - 15000} rpm")
            add("电机转矩", f"{_u16le(data, 2) - 5000} Nm")
            add("电机交流电流有效值", f"{_u16le(data, 4) * 0.1:.1f} A")
            add("允许预充电", "是" if _bits_le(data, 52, 1) else "否")
            add("主动放电反馈", "有效" if _bits_le(data, 53, 1) else "无效")
            add("IGBT使能反馈", "使能" if _bits_le(data, 54, 1) else "关闭")
            add("Alive计数器", _bits_le(data, 60, 4))
        elif can_id == 0x122 and len(data) == 8:
            add("电机温度", f"{data[0] - 40} °C")
            add("MCU温度", f"{data[1] - 40} °C")
            add("转矩限值上限", f"{_u16le(data, 2)} Nm")
            add("转矩限值下限", f"{_u16le(data, 4) - 5000} Nm")
            fail_grade = _bits_le(data, 48, 4)
            fail_names = {
                0: "无故障", 1: "警告/降级", 2: "故障/零转矩输出",
                3: "故障/MCU关断", 4: "严重故障/停车",
            }
            add("故障等级", fail_names.get(fail_grade, f"未定义({fail_grade})"))
            add("Alive计数器", _bits_le(data, 60, 4))
        elif can_id == 0x123 and len(data) == 8:
            add("DTC故障码", f"0x{_u16le(data, 0):04X}")
            add("直流电流", f"{_u16le(data, 2) - 1000} A")
            add("直流电压", f"{_u16le(data, 4) * 0.1:.1f} V")
            add("电机循环转数", data[6])
            add("Alive计数器", _bits_le(data, 60, 4))
        elif can_id == 0x006 and len(data) >= 8:
            add("KPE", data[0])
            add("KPL", data[1])
            add("BMS总故障", "有故障" if data[2] else "无故障")
            add("Relay5", data[3])
            add("DIN3", data[4])
            add("最低电压整数", data[5])
            add("最高电压整数", data[6])
        elif can_id == 0x00B and len(data) >= 8:
            for value in _decode_bms_fault(data):
                add(value.name, value.value)
        elif can_id == 0x119 and len(data) >= 4:
            for index, label in enumerate(("Relay5状态", "Relay4状态", "Relay44输入", "Relay55输入")):
                add(label, data[index])
        elif can_id == 0x229 and len(data) >= 8:
            add("B1", data[0])
            add("车辆指令位图", f"0x{sum((1 << i) for i, v in enumerate(data[1:], 1) if v):02X}")
        elif can_id in (0x007, 0x008, 0x009, 0x010):
            add("采集板故障帧", data.hex(" ").upper())

    return result


def decoded_text(values: list[DecodedValue]) -> str:
    return "；".join(f"{item.name}={item.value}" for item in values)
