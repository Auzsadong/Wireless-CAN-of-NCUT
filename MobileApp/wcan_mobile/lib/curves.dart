import 'dart:math' as math;
import 'package:flutter/material.dart';

import 'settings.dart';
import 'store.dart';
import 'theme.dart';

class CurveSeries {
  final String key;
  final String label;
  final String unit;
  final Color color;
  final bool digital;
  final double? Function(SignalStore, AppSettings) value;

  const CurveSeries({
    required this.key,
    required this.label,
    required this.unit,
    required this.color,
    required this.value,
    this.digital = false,
  });
}

double? _num(SignalStore s, String bus, int id, String name) => s.number(bus, id, name);

List<CurveSeries> curatedSeries(AppSettings settings) {
  return [
    CurveSeries(key: 'speed', label: '车速', unit: 'km/h', color: WcanColors.palette[0], value: (s, cfg) {
      final rpm = _num(s, cfg.can1Bus, 0x121, '电机转速');
      return rpm == null ? null : rpm.abs() * cfg.tireCircumferenceM * 60 / (1000 * cfg.gearRatio);
    }),
    CurveSeries(key: 'motor_rpm', label: '电机转速', unit: 'rpm', color: WcanColors.palette[1], value: (s, cfg) => _num(s, cfg.can1Bus, 0x121, '电机转速')),
    CurveSeries(key: 'torque', label: '电机转矩', unit: 'Nm', color: WcanColors.palette[2], value: (s, cfg) => _num(s, cfg.can1Bus, 0x121, '电机转矩')),
    CurveSeries(key: 'dc_voltage', label: '直流电压', unit: 'V', color: WcanColors.palette[3], value: (s, cfg) => _num(s, cfg.can1Bus, 0x123, '直流电压')),
    CurveSeries(key: 'dc_current', label: '直流电流', unit: 'A', color: WcanColors.palette[4], value: (s, cfg) => _num(s, cfg.can1Bus, 0x123, '直流电流')),
    CurveSeries(key: 'dc_power', label: '直流功率', unit: 'kW', color: WcanColors.palette[5], value: (s, cfg) {
      final v = _num(s, cfg.can1Bus, 0x123, '直流电压');
      final i = _num(s, cfg.can1Bus, 0x123, '直流电流');
      return v == null || i == null ? null : v * i / 1000;
    }),
    CurveSeries(key: 'motor_temp', label: '电机温度', unit: '°C', color: WcanColors.palette[6], value: (s, cfg) => _num(s, cfg.can1Bus, 0x122, '电机温度')),
    CurveSeries(key: 'mcu_temp', label: '控制器温度', unit: '°C', color: WcanColors.palette[7], value: (s, cfg) => _num(s, cfg.can1Bus, 0x122, 'MCU温度')),
    CurveSeries(key: 'pack_voltage', label: '电池包电压', unit: 'V', color: WcanColors.palette[0], value: (s, cfg) => _num(s, cfg.can2Bus, 0x005, 'BMS汇总 HV4')),
    CurveSeries(key: 'pack_current', label: '电池包电流', unit: 'A', color: WcanColors.palette[1], value: (s, cfg) => _num(s, cfg.can2Bus, 0x005, 'BMS汇总电流')),
    CurveSeries(key: 'soc', label: '估算电量', unit: '%', color: WcanColors.palette[4], value: (s, cfg) {
      final v = _num(s, cfg.can2Bus, 0x005, 'BMS汇总 HV4');
      return v == null ? null : ((v - cfg.batteryMinV) / (cfg.batteryMaxV - cfg.batteryMinV) * 100).clamp(0, 100);
    }),
    CurveSeries(key: 'cell_max', label: '最高单体', unit: 'V', color: WcanColors.palette[6], value: (s, cfg) => s.cellMax()),
    CurveSeries(key: 'cell_min', label: '最低单体', unit: 'V', color: WcanColors.palette[7], value: (s, cfg) => s.cellMin()),
    CurveSeries(key: 'cell_delta', label: '单体压差', unit: 'V', color: WcanColors.palette[3], value: (s, cfg) {
      final hi = s.cellMax();
      final lo = s.cellMin();
      return hi == null || lo == null ? null : hi - lo;
    }),
    CurveSeries(key: 'bms_temp', label: 'BMS 最高温度', unit: '°C', color: WcanColors.palette[9], value: (s, cfg) => _num(s, cfg.can2Bus, 0x005, 'BMS汇总最高温度')),
    CurveSeries(key: 'brake', label: '制动输入', unit: '0/1', color: WcanColors.palette[2], digital: true, value: (s, cfg) {
      final foot = s.text(cfg.can1Bus, 0x101, '脚刹');
      final hand = s.text(cfg.can1Bus, 0x101, '手刹');
      if (foot == null && hand == null) return null;
      return (foot == '踩下' || hand == '拉起') ? 1 : 0;
    }),
  ];
}

List<CurveSeries> curveCatalog(SignalStore store, AppSettings settings) {
  final result = curatedSeries(settings);
  final known = result.map((e) => e.key).toSet();
  var index = result.length;
  for (final field in store.numericFields()) {
    final key = 'raw:${field.bus}:${field.canId}:${field.name}';
    if (known.contains(key)) continue;
    final isDigital = field.name.contains('状态') ||
        field.name.contains('输入') ||
        field.name.contains('使能') ||
        field.name.contains('故障') ||
        field.name.contains('脚刹') ||
        field.name.contains('手刹') ||
        field.value == '0' ||
        field.value == '1';
    final unitMatch = RegExp(r'([A-Za-z%°]+)\s*$').firstMatch(field.value);
    result.add(CurveSeries(
      key: key,
      label: '${field.bus} ${field.canId.toRadixString(16).toUpperCase()} ${field.name}',
      unit: isDigital ? '0/1' : (unitMatch?.group(1) ?? ''),
      color: WcanColors.palette[index % WcanColors.palette.length],
      digital: isDigital,
      value: (s, cfg) => s.number(field.bus, field.canId, field.name),
    ));
    known.add(key);
    index++;
  }
  return result;
}

List<CurveSeries> defaultCurves(AppSettings settings) {
  final all = curatedSeries(settings);
  final wanted = {'speed', 'pack_voltage', 'brake'};
  return all.where((e) => wanted.contains(e.key)).toList();
}

class MiniChart extends StatelessWidget {
  final CurveSeries series;
  final List<({double t, double v})> points;
  final double start;
  final double end;
  final double height;
  const MiniChart({super.key, required this.series, required this.points, required this.start, required this.end, this.height = 180});

  @override
  Widget build(BuildContext context) {
    return SizedBox(
      height: height,
      child: CustomPaint(
        painter: _MiniChartPainter(series, points, start, end),
        size: Size.infinite,
      ),
    );
  }
}

class _MiniChartPainter extends CustomPainter {
  final CurveSeries series;
  final List<({double t, double v})> points;
  final double start;
  final double end;
  _MiniChartPainter(this.series, this.points, this.start, this.end);

  @override
  void paint(Canvas canvas, Size size) {
    const left = 42.0, right = 8.0, top = 8.0, bottom = 24.0;
    final plot = Rect.fromLTRB(left, top, size.width - right, size.height - bottom);
    final line = Paint()
      ..color = WcanColors.line
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1;
    canvas.drawRect(plot, line);
    if (points.isEmpty) {
      final empty = TextPainter(
        text: const TextSpan(text: '等待数据', style: TextStyle(color: WcanColors.dim, fontSize: 12)),
        textDirection: TextDirection.ltr,
      )..layout();
      empty.paint(canvas, plot.center - Offset(empty.width / 2, empty.height / 2));
      return;
    }
    final visible = points.where((p) => p.t >= start && p.t <= end).toList();
    if (visible.isEmpty) return;
    var low = visible.map((e) => e.v).reduce(math.min);
    var high = visible.map((e) => e.v).reduce(math.max);
    if (series.digital) { low = 0; high = 1; }
    if ((high - low).abs() < 1e-9) { low -= 1; high += 1; }
    final pad = (high - low) * 0.1;
    low -= pad; high += pad;

    final grid = Paint()..color = WcanColors.line.withOpacity(0.45);
    for (var i = 0; i <= 3; i++) {
      final y = plot.top + plot.height * i / 3;
      canvas.drawLine(Offset(plot.left, y), Offset(plot.right, y), grid);
      final value = high - (high - low) * i / 3;
      _text(canvas, value.abs() > 100 ? value.toStringAsFixed(0) : value.toStringAsFixed(2),
          Offset(4, y - 6), WcanColors.dim, 9);
    }

    final path = Path();
    double? previousY;
    for (var i = 0; i < visible.length; i++) {
      final p = visible[i];
      final x = plot.left + (p.t - start) / (end - start) * plot.width;
      final y = plot.bottom - (p.v - low) / (high - low) * plot.height;
      if (i == 0) {
        path.moveTo(x, y);
      } else if (series.digital && previousY != null) {
        path.lineTo(x, previousY);
        path.lineTo(x, y);
      } else {
        path.lineTo(x, y);
      }
      previousY = y;
    }
    final paint = Paint()
      ..color = series.color
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.8;
    canvas.save();
    canvas.clipRect(plot);
    canvas.drawPath(path, paint);
    canvas.restore();

    final last = visible.last;
    _text(canvas, '${last.v.toStringAsFixed(2)} ${series.unit}', Offset(plot.right - 120, plot.top - 2), series.color, 10);
  }

  void _text(Canvas canvas, String text, Offset offset, Color color, double size) {
    final painter = TextPainter(
      text: TextSpan(text: text, style: TextStyle(color: color, fontSize: size)),
      textDirection: TextDirection.ltr,
    )..layout();
    painter.paint(canvas, offset);
  }

  @override
  bool shouldRepaint(covariant _MiniChartPainter old) =>
      old.points != points || old.start != start || old.end != end;
}
