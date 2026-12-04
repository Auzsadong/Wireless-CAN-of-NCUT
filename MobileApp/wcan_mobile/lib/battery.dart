import 'package:flutter/material.dart';
import 'package:flutter/foundation.dart';

import 'board_api.dart';
import 'dashboard.dart';
import 'settings.dart';
import 'store.dart';
import 'theme.dart';

class BatteryPage extends StatelessWidget {
  final SignalStore store;
  final AppSettings settings;
  final ValueListenable<int> revision;
  final ScrollController? controller;
  final BoardApi api;
  const BatteryPage({super.key, required this.store, required this.settings, required this.revision, this.controller, required this.api});

  double? get pack => store.number(settings.can2Bus, 0x005, 'BMS汇总 HV4');
  double? get current => store.number(settings.can2Bus, 0x005, 'BMS汇总电流');
  double get soc {
    final v = pack;
    if (v == null) return 0;
    return ((v - settings.batteryMinV) / (settings.batteryMaxV - settings.batteryMinV) * 100).clamp(0, 100);
  }

  @override
  Widget build(BuildContext context) {
    return ValueListenableBuilder<int>(
      valueListenable: revision,
      builder: (_, __, ___) {
        final cells = List.generate(96, (i) => store.cells[i + 1]);
        final hi = store.cellMax();
        final lo = store.cellMin();
        return ListView(
          controller: controller,
          primary: false,
          physics: const ClampingScrollPhysics(),
          padding: const EdgeInsets.all(12),
      children: [
        Panel(
          child: Row(children: [
            Container(
              width: 76,
              height: 120,
              decoration: BoxDecoration(
                border: Border.all(color: WcanColors.accent, width: 2),
                borderRadius: BorderRadius.circular(8),
              ),
              padding: const EdgeInsets.all(5),
              child: Align(
                alignment: Alignment.bottomCenter,
                child: FractionallySizedBox(
                  heightFactor: soc / 100,
                  widthFactor: 0.85,
                  child: Container(
                    decoration: BoxDecoration(
                      color: soc > 20 ? WcanColors.accent.withOpacity(0.35) : WcanColors.red.withOpacity(0.35),
                      borderRadius: BorderRadius.circular(4),
                    ),
                  ),
                ),
              ),
            ),
            const SizedBox(width: 14),
            Expanded(
              child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
                Text('${soc.toStringAsFixed(0)}%', style: const TextStyle(fontSize: 30, fontWeight: FontWeight.w700)),
                const SizedBox(height: 2),
                const Text('SOC 估算 · 非 BMS SOC', style: TextStyle(color: WcanColors.amber, fontSize: 10)),
                const SizedBox(height: 10),
                Text(fmt(pack, 'V'), style: const TextStyle(fontSize: 18, fontWeight: FontWeight.w700)),
                Text('${fmt(current, 'A')} · ${fmt((pack ?? 0) * (current ?? 0) / 1000, 'kW')}',
                    style: const TextStyle(color: WcanColors.muted, fontSize: 12)),
              ]),
            )
          ]),
        ),
        const SizedBox(height: 10),
        Align(
          alignment: Alignment.centerRight,
          child: OutlinedButton.icon(
            onPressed: () => showDialog(
              context: context,
              builder: (_) => ChargeDialog(settings: settings, api: api),
            ),
            icon: const Icon(Icons.power_settings_new, size: 17),
            label: const Text('充电控制'),
          ),
        ),
        const SizedBox(height: 10),
        GridView.count(
          crossAxisCount: 2,
          shrinkWrap: true,
          physics: const NeverScrollableScrollPhysics(),
          mainAxisSpacing: 8,
          crossAxisSpacing: 8,
          childAspectRatio: 2.2,
          children: [
            _card('最高单体', fmt(hi, 'V', 3)),
            _card('最低单体', fmt(lo, 'V', 3)),
            _card('单体压差', fmt(hi != null && lo != null ? hi - lo : null, 'V', 3)),
            _card('BMS 最高温度', fmt(store.number(settings.can2Bus, 0x005, 'BMS汇总最高温度'), '°C', 0)),
          ],
        ),
        const SizedBox(height: 10),
        Panel(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            const Text('96 节单体电压', style: TextStyle(fontSize: 15, fontWeight: FontWeight.w700)),
            const SizedBox(height: 8),
            GridView.builder(
              shrinkWrap: true,
              physics: const NeverScrollableScrollPhysics(),
              itemCount: 96,
              gridDelegate: const SliverGridDelegateWithFixedCrossAxisCount(
                crossAxisCount: 8, mainAxisSpacing: 3, crossAxisSpacing: 3, childAspectRatio: 1.1),
              itemBuilder: (context, index) {
                final value = cells[index];
                Color color = WcanColors.dim;
                if (value != null) {
                  if (value <= settings.cellMinV + 0.03) color = WcanColors.red;
                  else if (value >= settings.cellMaxV - 0.03) color = WcanColors.amber;
                  else color = WcanColors.accent;
                }
                return Container(
                  decoration: BoxDecoration(
                    color: WcanColors.panelAlt,
                    borderRadius: BorderRadius.circular(4),
                    border: Border.all(color: color.withOpacity(0.5)),
                  ),
                  child: Column(mainAxisAlignment: MainAxisAlignment.center, children: [
                    Text('${index + 1}', style: const TextStyle(fontSize: 8, color: WcanColors.dim)),
                    Text(value?.toStringAsFixed(3) ?? '--',
                        style: TextStyle(fontSize: 8, color: color, fontFamily: 'monospace')),
                  ]),
                );
              },
            ),
          ]),
        ),
        const SizedBox(height: 10),
        Panel(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            const Text('BMS 汇总', style: TextStyle(fontSize: 15, fontWeight: FontWeight.w700)),
            const SizedBox(height: 8),
            _row('最高单体汇总', store.text(settings.can2Bus, 0x005, 'BMS汇总最高单体电压') ?? '--'),
            _row('最低单体汇总', store.text(settings.can2Bus, 0x005, 'BMS汇总最低单体电压') ?? '--'),
            _row('总故障', store.text(settings.can2Bus, 0x006, 'BMS总故障') ?? '--'),
            _row('当前故障项', store.text(settings.can2Bus, 0x00B, '当前故障项') ?? '--'),
            _row('采集板状态', store.text(settings.can2Bus, 0x300, '采集板状态') ?? '--'),
          ]),
        ),
        const SizedBox(height: 10),
        Panel(
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            const Text('温度通道', style: TextStyle(fontSize: 15, fontWeight: FontWeight.w700)),
            const SizedBox(height: 8),
            Wrap(spacing: 6, runSpacing: 6, children: [
              for (var i = 1; i <= 32; i++)
                Builder(builder: (_) {
                  final key = store.temperatures.keys.where((k) => k.endsWith('温度${((i - 1) % 8) + 1}')).toList();
                  final value = key.isEmpty ? null : store.temperatures[key[i < 8 ? 0 : 0]];
                  return Container(
                    padding: const EdgeInsets.symmetric(horizontal: 6, vertical: 4),
                    decoration: BoxDecoration(color: WcanColors.panelAlt, borderRadius: BorderRadius.circular(4)),
                    child: Text('T$i ${value?.toStringAsFixed(0) ?? '--'}',
                        style: const TextStyle(fontSize: 10, color: WcanColors.muted)),
                  );
                }),
            ])
          ]),
        ),
      ],
        );
      },
    );
  }

  static Widget _card(String label, String value) => Panel(
        padding: const EdgeInsets.all(10),
        child: Column(crossAxisAlignment: CrossAxisAlignment.start, mainAxisAlignment: MainAxisAlignment.center, children: [
          Text(label, style: const TextStyle(color: WcanColors.muted, fontSize: 11)),
          const SizedBox(height: 4),
          Text(value, style: const TextStyle(fontSize: 18, fontWeight: FontWeight.w700)),
        ]),
      );

  static Widget _row(String a, String b) => Padding(
        padding: const EdgeInsets.symmetric(vertical: 4),
        child: Row(children: [
          Expanded(child: Text(a, style: const TextStyle(fontSize: 12, color: WcanColors.muted))),
          Flexible(child: Text(b, textAlign: TextAlign.right, style: const TextStyle(fontSize: 12))),
        ]),
      );
}

class ChargeDialog extends StatefulWidget {
  final AppSettings settings;
  final BoardApi api;
  const ChargeDialog({super.key, required this.settings, required this.api});
  @override
  State<ChargeDialog> createState() => _ChargeDialogState();
}

class _ChargeDialogState extends State<ChargeDialog> {
  final password = TextEditingController();
  late final api = widget.api;
  String status = '输入 ESP32 管理员密码';
  bool busy = false;

  @override
  void initState() {
    super.initState();
    if (api.loggedIn) {
      status = '管理员已登录，可直接发送充电控制';
    }
  }

  Future<void> run(bool on) async {
    setState(() => busy = true);
    if (!api.loggedIn) {
      final error = await api.login(password.text);
      if (error != null) {
        setState(() { busy = false; status = '登录失败：$error'; });
        return;
      }
    }
    final error = await api.setCharging(on);
    setState(() {
      busy = false;
      status = error == null ? (on ? '已发送充电上电命令' : '已发送充电下电命令') : '发送失败：$error';
    });
  }

  @override
  Widget build(BuildContext context) {
    return AlertDialog(
      title: const Text('充电控制'),
      content: Column(mainAxisSize: MainAxisSize.min, children: [
        const Text('NW 0x099 · 需要管理员密码，密码不保存', style: TextStyle(color: WcanColors.amber, fontSize: 11)),
        const SizedBox(height: 10),
        TextField(controller: password, obscureText: true, decoration: const InputDecoration(labelText: '管理员密码')),
        const SizedBox(height: 10),
        Text(status, style: const TextStyle(color: WcanColors.muted, fontSize: 11)),
      ]),
      actions: [
        TextButton(onPressed: busy ? null : () => run(false), child: const Text('充电下电')),
        FilledButton(onPressed: busy ? null : () => run(true), child: const Text('充电上电')),
      ],
    );
  }
}
