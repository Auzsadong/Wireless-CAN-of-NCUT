import 'dart:typed_data';

class DecodedValue {
  final String name;
  final String value;
  const DecodedValue(this.name, this.value);
}

int _u16le(Uint8List d, int o) => d[o] | (d[o + 1] << 8);
int _u16be(Uint8List d, int o) => (d[o] << 8) | d[o + 1];
int _bitsLe(Uint8List d, int start, int width) {
  var payload = 0;
  for (var i = 0; i < d.length; i++) {
    payload |= d[i] << (8 * i);
  }
  return (payload >> start) & ((1 << width) - 1);
}

const _faultLabels = [
  '测量数据未提供', '电池过温', '单体过压', '单体欠压',
  'KPE电表信号丢失', 'KPL采集板状态异常', 'HV4掉压/Relay4关断',
];

String _faultNames(int bitmap) {
  final names = <String>[];
  for (var bit = 0; bit < _faultLabels.length; bit++) {
    if (bitmap & (1 << bit) != 0) names.add(_faultLabels[bit]);
  }
  final unknown = bitmap & ~((1 << _faultLabels.length) - 1);
  if (unknown != 0) names.add('未定义故障位 0x${unknown.toRadixString(16).toUpperCase()}');
  return names.isEmpty ? '无' : names.join('、');
}

List<DecodedValue> _decodeBmsFault(Uint8List d) {
  final current = d.length >= 5 ? d[1] | (d[2] << 8) | (d[3] << 16) | (d[4] << 24) : 0;
  final recent = d.length >= 8 ? d[5] | (d[6] << 8) | (d[7] << 16) : 0;
  return [
    DecodedValue('Fault总标志', d.isNotEmpty && d[0] != 0 ? '有故障' : '无故障'),
    DecodedValue('当前故障位图', '0x${current.toRadixString(16).padLeft(8, '0').toUpperCase()}'),
    DecodedValue('当前故障项', _faultNames(current)),
    DecodedValue('最近新增故障位图', '0x${recent.toRadixString(16).padLeft(6, '0').toUpperCase()}'),
    DecodedValue('最近故障项', recent != 0 ? _faultNames(recent) : '无历史故障'),
  ];
}

List<DecodedValue> decodeFrame(String channel, int canId, bool extended, Uint8List data) {
  final out = <DecodedValue>[];
  void add(String name, Object value) => out.add(DecodedValue(name, '$value'));
  final d = data;

  if (channel == 'NW' && !extended) {
    if (canId >= 0x10 && canId <= 0x13 && d.length >= 8) {
      final tmax = d[0] - 50;
      final tmin = d[1] - 50;
      final tmaxIndex = d[2] & 0x1F;
      final tminIndex = ((d[2] >> 5) | ((d[3] & 0x03) << 3)) & 0x1F;
      final vmaxRaw = ((d[3] >> 2) | (d[4] << 6)) & 0x3FFF;
      final vminRaw = d[5] | ((d[6] & 0x3F) << 8);
      final vmaxIndex = ((d[6] >> 6) | ((d[7] & 0x07) << 2)) & 0x1F;
      final vminIndex = (d[7] >> 3) & 0x1F;
      add('采集板', 'B${canId - 0x0F}');
      add('最高温度', '$tmax °C');
      add('最低温度', '$tmin °C');
      add('最高温度通道', tmaxIndex);
      add('最低温度通道', tminIndex);
      add('最高单体电压', '${(vmaxRaw / 1000).toStringAsFixed(3)} V');
      add('最低单体电压', '${(vminRaw / 1000).toStringAsFixed(3)} V');
      add('最高电压通道', vmaxIndex);
      add('最低电压通道', vminIndex);
    } else if (canId >= 0x100 && canId <= 0x153 && d.length >= 8) {
      final board = canId & 0x0F;
      final group = (canId - 0x100) >> 4;
      if (board < 4 && group < 6) {
        final base = board * 24 + group * 4;
        for (var offset = 0; offset < 4; offset++) {
          final raw = _u16le(d, offset * 2);
          add('C${(base + offset + 1).toString().padLeft(2, '0')}',
              '${(raw / 10000).toStringAsFixed(4)} V');
        }
      }
    } else if (canId >= 0x200 && canId <= 0x203 && d.length == 8) {
      final board = canId - 0x200 + 1;
      for (var i = 0; i < 4; i++) {
        add('B$board 温度${i + 1}', '${d[i] - 50} °C');
      }
    } else if (canId >= 0x210 && canId <= 0x213 && d.length == 8) {
      final board = canId - 0x210 + 1;
      for (var i = 4; i < 8; i++) {
        add('B$board 温度${i + 1}', '${d[i] - 50} °C');
      }
    } else if (canId == 0x0E && d.length >= 8) {
      final raw = _u16le(d, 6);
      add('电流原始值', raw);
      add('电流', '${(raw * 0.02 - 650).toStringAsFixed(2)} A');
    } else if (canId == 0x1E && d.length >= 8) {
      add('累计电量原始值', _u16le(d, 0));
      add('PH', d[2]);
      add('HV4', '${(_u16le(d, 4) * 0.15).toStringAsFixed(2)} V');
      add('HV5', '${(_u16le(d, 6) * 0.15).toStringAsFixed(2)} V');
    } else if (canId == 0x99) {
      add('NW高压请求', d.length == 8 && d.every((v) => v == 0x11) ? '有效' : '无效/撤销');
    } else if (canId == 0x0D) {
      add('TID原始数据', d.map((v) => v.toRadixString(16).padLeft(2, '0')).join(' ').toUpperCase());
    } else if (canId == 0x005 && d.length >= 8) {
      add('BMS汇总 HV4', '${(_u16le(d, 0) / 10).toStringAsFixed(1)} V');
      add('BMS汇总电流', '${(d[2] / 10).toStringAsFixed(1)} A');
      add('BMS汇总电流原始值', '0x${d[2].toRadixString(16).padLeft(2, '0').toUpperCase()} (${d[2]})');
      add('BMS汇总最高温度', '${d[3]} °C');
      add('BMS汇总最高单体电压', '${(_u16le(d, 4) / 100).toStringAsFixed(2)} V');
      add('BMS汇总最低单体电压', '${(_u16le(d, 6) / 100).toStringAsFixed(2)} V');
    } else if (canId == 0x006 && d.length >= 8) {
      add('KPE', d[0]);
      add('KPL', d[1]);
      add('BMS总故障', d[2] != 0 ? '有故障' : '无故障');
      add('Relay5', d[3]);
      add('DIN3', d[4]);
      add('最低电压整数', d[5]);
      add('最高电压整数', d[6]);
    } else if (canId == 0x00B && d.length >= 8) {
      for (final v in _decodeBmsFault(d)) { add(v.name, v.value); }
    } else if (canId >= 0x300 && canId <= 0x303 && d.isNotEmpty) {
      final healthy = d.length >= 8 &&
          d[0] == 0 && d[1] == 0 && d[2] == 0 && d[3] == 0 &&
          d[4] == 0xF0 && d[5] == 0x0F && (d[6] == 0xFF || d[6] == 0x7F) && d[7] == 0;
      add('采集板状态', healthy ? '正常' : '异常');
      add('状态原始值', d.map((v) => v.toRadixString(16).padLeft(2, '0')).join(' ').toUpperCase());
    }
  }

  if (channel == 'ZC' && !extended) {
    if (canId == 0x102 && d.length == 8) {
      add('车辆指令0x11位图', '0x${d.fold<int>(0, (m, v) => m | (v == 0x11 ? 1 : 0)).toRadixString(16).padLeft(2, '0').toUpperCase()}');
      add('全0x11请求', d.every((v) => v == 0x11) ? '是' : '否');
      add('解锁命令', d.sublist(0, 7).every((v) => v == 0x11) && d[7] == 0 ? '是' : '否');
    } else if (canId == 0x201 && d.length >= 8) {
      add('总电压', '${(_u16le(d, 0) / 10).toStringAsFixed(1)} V');
      add('总电流（协议表，1 A/count）', '${d[2]} A');
      add('最高温度', '${d[3]} °C');
      add('最高单体电压', '${(_u16le(d, 4) / 100).toStringAsFixed(2)} V');
      add('最低单体电压', '${(_u16le(d, 6) / 100).toStringAsFixed(2)} V');
    } else if (canId == 0x101 && d.length == 8) {
      final mode = _bitsLe(d, 2, 2);
      final gear = _bitsLe(d, 4, 2);
      const modeNames = {0: '保留', 1: '转速控制', 2: '转矩控制', 3: '主动放电'};
      const gearNames = {0: '空挡', 1: '前进', 2: '倒车'};
      add('MCU使能', _bitsLe(d, 0, 1) != 0 ? '使能' : '关闭');
      add('控制模式', modeNames[mode] ?? '未知($mode)');
      add('档位', gearNames[gear] ?? '未知($gear)');
      add('脚刹', _bitsLe(d, 6, 1) != 0 ? '踩下' : '未踩');
      add('手刹', _bitsLe(d, 7, 1) != 0 ? '拉起' : '未拉');
      final upper = _bitsLe(d, 8, 12);
      final lower = _bitsLe(d, 20, 12);
      if (mode == 1) {
        add('转矩限值上限', '$upper Nm');
        add('转矩限值下限', '-$lower Nm');
      } else if (mode == 2) {
        add('转速限值上限', '${upper * 4} rpm');
        add('转速限值下限', '${-lower * 4} rpm');
      }
      add('目标转矩', '${_u16le(d, 4) - 5000} Nm');
      add('目标转速', '${_u16le(d, 6) - 15000} rpm');
    } else if (canId == 0x121 && d.length == 8) {
      add('电机转速', '${_u16le(d, 0) - 15000} rpm');
      add('电机转矩', '${_u16le(d, 2) - 5000} Nm');
      add('电机交流电流有效值', '${(_u16le(d, 4) * 0.1).toStringAsFixed(1)} A');
      add('允许预充电', _bitsLe(d, 52, 1) != 0 ? '是' : '否');
      add('主动放电反馈', _bitsLe(d, 53, 1) != 0 ? '有效' : '无效');
      add('IGBT使能反馈', _bitsLe(d, 54, 1) != 0 ? '使能' : '关闭');
      add('Alive计数器', _bitsLe(d, 60, 4));
    } else if (canId == 0x122 && d.length == 8) {
      add('电机温度', '${d[0] - 40} °C');
      add('MCU温度', '${d[1] - 40} °C');
      add('转矩限值上限', '${_u16le(d, 2)} Nm');
      add('转矩限值下限', '${_u16le(d, 4) - 5000} Nm');
      final grade = _bitsLe(d, 48, 4);
      const failNames = {0: '无故障', 1: '警告/降级', 2: '故障/零转矩输出', 3: '故障/MCU关断', 4: '严重故障/停车'};
      add('故障等级', failNames[grade] ?? '未定义($grade)');
      add('Alive计数器', _bitsLe(d, 60, 4));
    } else if (canId == 0x123 && d.length == 8) {
      add('DTC故障码', '0x${_u16le(d, 0).toRadixString(16).padLeft(4, '0').toUpperCase()}');
      add('直流电流', '${_u16le(d, 2) - 1000} A');
      add('直流电压', '${(_u16le(d, 4) * 0.1).toStringAsFixed(1)} V');
      add('电机循环转数', d[6]);
      add('Alive计数器', _bitsLe(d, 60, 4));
    } else if (canId == 0x006 && d.length >= 8) {
      add('KPE', d[0]);
      add('KPL', d[1]);
      add('BMS总故障', d[2] != 0 ? '有故障' : '无故障');
      add('Relay5', d[3]);
      add('DIN3', d[4]);
      add('最低电压整数', d[5]);
      add('最高电压整数', d[6]);
    } else if (canId == 0x00B && d.length >= 8) {
      for (final v in _decodeBmsFault(d)) { add(v.name, v.value); }
    } else if (canId == 0x119 && d.length >= 4) {
      const labels = ['Relay5状态', 'Relay4状态', 'Relay44输入', 'Relay55输入'];
      for (var i = 0; i < 4; i++) { add(labels[i], d[i]); }
    } else if (canId == 0x229 && d.length >= 8) {
      add('B1', d[0]);
      add('车辆指令位图', '0x${d.sublist(1).fold<int>(0, (m, v) => m | v).toRadixString(16).padLeft(2, '0').toUpperCase()}');
    }
  }
  return out;
}
