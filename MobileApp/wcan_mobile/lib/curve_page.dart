import 'dart:async';

import 'package:flutter/material.dart';

import 'curves.dart';
import 'settings.dart';
import 'store.dart';
import 'theme.dart';

class CurvePage extends StatefulWidget {
  final SignalStore store;
  final AppSettings settings;
  const CurvePage({super.key, required this.store, required this.settings});
  @override
  State<CurvePage> createState() => _CurvePageState();
}

class _CurvePageState extends State<CurvePage> {
  late List<CurveSeries> selected = defaultCurves(widget.settings);
  final Map<String, List<({double t, double v})>> data = {};
  Timer? timer;
  bool paused = false;
  int windowSeconds = 30;
  double end = DateTime.now().millisecondsSinceEpoch / 1000;

  @override
  void initState() {
    super.initState();
    timer = Timer.periodic(const Duration(milliseconds: 100), (_) => sample());
  }

  @override
  void dispose() {
    timer?.cancel();
    super.dispose();
  }

  void sample() {
    if (paused) return;
    final now = DateTime.now().millisecondsSinceEpoch / 1000;
    for (final series in selected) {
      final value = series.value(widget.store, widget.settings);
      if (value == null) continue;
      final list = data.putIfAbsent(series.key, () => []);
      list.add((t: now, v: value));
      while (list.isNotEmpty && now - list.first.t > 2400) list.removeAt(0);
    }
    if (mounted) setState(() => end = now);
  }

  Future<void> pickCurves() async {
    final catalog = curveCatalog(widget.store, widget.settings);
    final chosen = <String>{...selected.map((e) => e.key)};
    final result = await showModalBottomSheet<List<String>>(
      context: context,
      isScrollControlled: true,
      backgroundColor: WcanColors.panel,
      builder: (context) {
        var filter = '';
        return StatefulBuilder(builder: (context, setModal) {
          final filtered = catalog.where((e) => e.label.toLowerCase().contains(filter.toLowerCase())).toList();
          return SizedBox(
            height: MediaQuery.of(context).size.height * 0.78,
            child: Column(children: [
              Padding(
                padding: const EdgeInsets.fromLTRB(14, 12, 14, 6),
                child: Row(children: [
                  Text('选择曲线 ${chosen.length}/10', style: const TextStyle(fontSize: 16, fontWeight: FontWeight.w700)),
                  const Spacer(),
                  TextButton(onPressed: () => Navigator.pop(context, chosen.toList()), child: const Text('完成')),
                ]),
              ),
              Padding(
                padding: const EdgeInsets.symmetric(horizontal: 14),
                child: TextField(
                  decoration: const InputDecoration(hintText: '搜索信号 / ID / 单位'),
                  onChanged: (v) => setModal(() => filter = v),
                ),
              ),
              const SizedBox(height: 6),
              Expanded(child: ListView.builder(
                itemCount: filtered.length,
                itemBuilder: (context, index) {
                  final item = filtered[index];
                  final checked = chosen.contains(item.key);
                  return CheckboxListTile(
                    value: checked,
                    dense: true,
                    activeColor: WcanColors.accent,
                    title: Text(item.label, style: TextStyle(color: item.color, fontSize: 12)),
                    subtitle: Text(item.unit, style: const TextStyle(color: WcanColors.dim, fontSize: 10)),
                    onChanged: (value) {
                      setModal(() {
                        if (value == true) {
                          if (chosen.length < 10) chosen.add(item.key);
                        } else {
                          chosen.remove(item.key);
                        }
                      });
                    },
                  );
                },
              )),
            ]),
          );
        });
      },
    );
    if (result == null) return;
    setState(() {
      selected = catalog.where((e) => result.contains(e.key)).toList();
    });
  }

  @override
  Widget build(BuildContext context) {
    final start = end - windowSeconds;
    return Column(children: [
      Container(
        padding: const EdgeInsets.fromLTRB(12, 8, 8, 8),
        child: Row(children: [
          const Text('实时曲线', style: TextStyle(fontSize: 16, fontWeight: FontWeight.w700)),
          const Spacer(),
          DropdownButton<int>(
            value: windowSeconds,
            underline: const SizedBox(),
            dropdownColor: WcanColors.panelAlt,
            items: const [
              DropdownMenuItem(value: 15, child: Text('15 s')),
              DropdownMenuItem(value: 30, child: Text('30 s')),
              DropdownMenuItem(value: 60, child: Text('1 min')),
              DropdownMenuItem(value: 300, child: Text('5 min')),
              DropdownMenuItem(value: 600, child: Text('10 min')),
            ],
            onChanged: (v) => setState(() => windowSeconds = v ?? 30),
          ),
          IconButton(
            onPressed: () => setState(() => paused = !paused),
            icon: Icon(paused ? Icons.play_arrow : Icons.pause),
            tooltip: paused ? '继续' : '暂停',
          ),
          IconButton(onPressed: pickCurves, icon: const Icon(Icons.tune), tooltip: '选择曲线'),
        ]),
      ),
      Expanded(
        child: selected.isEmpty
            ? const Center(child: Text('选择曲线开始显示'))
            : ListView.separated(
                padding: const EdgeInsets.fromLTRB(12, 0, 12, 12),
                itemCount: selected.length,
                separatorBuilder: (_, __) => const SizedBox(height: 8),
                itemBuilder: (context, index) {
                  final series = selected[index];
                  return Panel(
                    child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
                      Row(children: [
                        Container(width: 8, height: 8, decoration: BoxDecoration(color: series.color, shape: BoxShape.circle)),
                        const SizedBox(width: 6),
                        Text('${series.label}  [${series.unit}]',
                            style: TextStyle(color: series.color, fontSize: 12, fontWeight: FontWeight.w600)),
                        const Spacer(),
                        Text(
                          data[series.key]?.isNotEmpty == true
                              ? '${data[series.key]!.last.v.toStringAsFixed(3)} ${series.unit}'
                              : '--',
                          style: const TextStyle(fontSize: 16, fontWeight: FontWeight.w700),
                        ),
                      ]),
                      const SizedBox(height: 4),
                      MiniChart(series: series, points: data[series.key] ?? const [], start: start, end: end),
                    ]),
                  );
                },
              ),
      ),
    ]);
  }
}
