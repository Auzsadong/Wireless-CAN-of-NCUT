import 'dart:math' as math;
import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';

import 'curves.dart';
import 'settings.dart';
import 'store.dart';
import 'theme.dart';

String fmt(num? value, String unit, [int digits = 1]) {
  if (value == null) return '--';
  return '${value.toStringAsFixed(digits)} $unit';
}

class DashboardPage extends StatelessWidget {
  final SignalStore store;
  final AppSettings settings;
  final ValueListenable<int> revision;
  final ScrollController? controller;
  const DashboardPage({super.key, required this.store, required this.settings, required this.revision, this.controller});

  double? get speed {
    final rpm = store.number(settings.can1Bus, 0x121, '电机转速');
    if (rpm == null) return null;
    return rpm.abs() * settings.tireCircumferenceM * 60 / (1000 * settings.gearRatio);
  }

  @override
  Widget build(BuildContext context) {
    return ValueListenableBuilder<int>(
      valueListenable: revision,
      builder: (_, __, ___) {
        final fault = store.text(settings.can1Bus, 0x006, 'BMS总故障') ?? '无故障';
        return ListView(
          controller: controller,
          primary: false,
          physics: const ClampingScrollPhysics(),
          padding: const EdgeInsets.all(12),
      children: [
        Panel(
          child: Row(children: [
            SizedBox(
              width: 150,
              height: 150,
              child: CustomPaint(painter: _GaugePainter(speed ?? 0)),
            ),
            const SizedBox(width: 14),
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  SizedBox(
                    height: 36,
                    width: double.infinity,
                    child: FittedBox(
                      fit: BoxFit.scaleDown,
                      alignment: Alignment.centerLeft,
                      child: Text(
                        '${(speed ?? 0).toStringAsFixed(1)} km/h',
                        maxLines: 1,
                        softWrap: false,
                        style: const TextStyle(fontSize: 28, fontWeight: FontWeight.w700, color: WcanColors.accent),
                      ),
                    ),
                  ),
                  const SizedBox(height: 4),
                  TinyLabel('车速 · ${(speed ?? 0).toStringAsFixed(0)} / 80'),
                  const SizedBox(height: 12),
                  Row(children: [
                    _pill('档位', store.text(settings.can1Bus, 0x101, '档位') ?? '--'),
                    const SizedBox(width: 8),
                    _pill('模式', store.text(settings.can1Bus, 0x101, '控制模式') ?? '--'),
                  ]),
                  const SizedBox(height: 8),
                  Row(children: [
                    _pill('脚刹', store.text(settings.can1Bus, 0x101, '脚刹') ?? '--'),
                    const SizedBox(width: 8),
                    _pill('BMS', fault),
                  ]),
                ],
              ),
            )
          ]),
        ),
        const SizedBox(height: 10),
        GridView.count(
          crossAxisCount: 2,
          shrinkWrap: true,
          physics: const NeverScrollableScrollPhysics(),
          mainAxisSpacing: 8,
          crossAxisSpacing: 8,
          childAspectRatio: 1.9,
          children: [
            _metric('电机转速', fmt(store.number(settings.can1Bus, 0x121, '电机转速'), 'rpm', 0)),
            _metric('电机转矩', fmt(store.number(settings.can1Bus, 0x121, '电机转矩'), 'Nm', 0)),
            _metric('直流电压', fmt(store.number(settings.can1Bus, 0x123, '直流电压'), 'V')),
            _metric('直流电流', fmt(store.number(settings.can1Bus, 0x123, '直流电流'), 'A', 0)),
            _metric('电机温度', fmt(store.number(settings.can1Bus, 0x122, '电机温度'), '°C', 0)),
            _metric('控制器温度', fmt(store.number(settings.can1Bus, 0x122, 'MCU温度'), '°C', 0)),
            _metric('电池包电压', fmt(store.number(settings.can2Bus, 0x005, 'BMS汇总 HV4'), 'V')),
            _metric('电池包电流', fmt(store.number(settings.can2Bus, 0x005, 'BMS汇总电流'), 'A')),
          ],
        ),
        const SizedBox(height: 10),
        Panel(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            const Text('整车状态', style: TextStyle(fontSize: 15, fontWeight: FontWeight.w700)),
            const SizedBox(height: 8),
            _row('MCU使能', store.text(settings.can1Bus, 0x101, 'MCU使能') ?? '--'),
            _row('目标转矩', store.text(settings.can1Bus, 0x101, '目标转矩') ?? '--'),
            _row('目标转速', store.text(settings.can1Bus, 0x101, '目标转速') ?? '--'),
            _row('允许预充电', store.text(settings.can1Bus, 0x121, '允许预充电') ?? '--'),
            _row('故障等级', store.text(settings.can1Bus, 0x122, '故障等级') ?? '--'),
            _row('总帧数', '${store.totalFrames}'),
          ]),
        )
      ],
        );
      },
    );
  }

  static Widget _pill(String label, String value) {
    return Expanded(
      child: Container(
        padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 6),
        decoration: BoxDecoration(
          color: WcanColors.panelAlt,
          borderRadius: BorderRadius.circular(7),
          border: Border.all(color: WcanColors.line),
        ),
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
          Text(label, style: const TextStyle(fontSize: 10, color: WcanColors.dim)),
          Text(value, maxLines: 1, overflow: TextOverflow.ellipsis,
              style: const TextStyle(fontSize: 12, color: WcanColors.text, fontWeight: FontWeight.w600)),
        ]),
      ),
        );
  }

  static Widget _metric(String label, String value) {
    return Panel(
      padding: const EdgeInsets.all(10),
      child: Column(crossAxisAlignment: CrossAxisAlignment.start, mainAxisAlignment: MainAxisAlignment.center, children: [
        Text(label, style: const TextStyle(color: WcanColors.muted, fontSize: 11)),
        const SizedBox(height: 4),
        Text(value, style: const TextStyle(fontSize: 17, fontWeight: FontWeight.w700)),
      ]),
    );
  }

  static Widget _row(String label, String value) => Padding(
        padding: const EdgeInsets.symmetric(vertical: 4),
        child: Row(children: [
          Expanded(child: Text(label, style: const TextStyle(color: WcanColors.muted, fontSize: 12))),
          Text(value, style: const TextStyle(fontSize: 12, fontWeight: FontWeight.w600)),
        ]),
      );
}

class _GaugePainter extends CustomPainter {
  final double speed;
  _GaugePainter(this.speed);

  @override
  void paint(Canvas canvas, Size size) {
    final center = Offset(size.width / 2, size.height / 2);
    final radius = math.min(size.width, size.height) / 2 - 8;
    final rect = Rect.fromCircle(center: center, radius: radius);
    canvas.drawArc(rect, math.pi * 0.75, math.pi * 1.5, false,
        Paint()..color = WcanColors.line..style = PaintingStyle.stroke..strokeWidth = 8);
    final ratio = (speed / 80).clamp(0.0, 1.0);
    canvas.drawArc(rect, math.pi * 0.75, math.pi * 1.5 * ratio, false,
        Paint()..color = WcanColors.accent..style = PaintingStyle.stroke..strokeWidth = 8..strokeCap = StrokeCap.round);
    final tp = TextPainter(
      text: TextSpan(
        text: '${speed.toStringAsFixed(0)}',
        style: const TextStyle(color: WcanColors.text, fontSize: 30, fontWeight: FontWeight.w700),
      ),
      textDirection: TextDirection.ltr,
    )..layout();
    tp.paint(canvas, center - Offset(tp.width / 2, tp.height / 2 + 4));
    final sub = TextPainter(
      text: const TextSpan(text: 'km/h', style: TextStyle(color: WcanColors.muted, fontSize: 10)),
      textDirection: TextDirection.ltr,
    )..layout();
    sub.paint(canvas, center + Offset(-sub.width / 2, 22));
  }

  @override
  bool shouldRepaint(covariant _GaugePainter old) => old.speed != speed;
}
